#include "core/SimTrace.hpp"

#include "Config.hpp"
#include "addrcascade/AddressCascade.hpp"
#include "core/UnitState.hpp"
#include "core/host/BlamDriveState.hpp"
#include "uevr/API.hpp"

#include <Windows.h>

#include <atomic>
#include <cmath>
#include <cstring>
#include <intrin.h>

using namespace uevr;

namespace halo {
namespace {

constexpr float    kCmPerWu        = 304.8f;   // Blam world unit; Blam's Y is Unreal's -Y
constexpr uint64_t kPeriodMs       = 15;       // a floor; each ray is asked about once
constexpr uint64_t kRayFreshMs     = 100;      // older than this the game thread has stopped asking
constexpr uint64_t kAnswerFreshMs  = 150;
constexpr float    kStartSkipCm    = 5.0f;     // clears the head the ray starts in
constexpr float    kMaxEyeToUnitCm = 400.0f;   // a ray that does not start at this body is not asked
constexpr float    kMaxSeatRayCm   = 5000.0f;  // the same in a vehicle, whose camera sits well behind it
constexpr int      kMaxBadAnswers  = 3;
constexpr float    kSameRayCos     = 0.966f;   // 15 deg: past this the view snapped and the answer is not this ray's
constexpr float    kSameRayCm      = 200.0f;   // the same for the start point: a teleport or respawn
constexpr float    kSameSeatRayCm  = 4000.0f;  // ... in a vehicle, which covers metres between two ticks
constexpr float    kMaxLengthCm    = 100000.0f;   // 1 km: the native test's precision is a share of the length

// bool collision_test_vector(flags, mode, start, vector, ignoreA, ignoreB, ignoreC, result)
using TestVectorFn = uint8_t(__fastcall*)(uint64_t flags, int32_t mode, const float* start, const float* vector,
                                          int32_t ignore_a, int32_t ignore_b, int32_t ignore_c, void* result);

// The flags the simulation's own aim checks pass: structure, objects and media as a round meets them.
constexpr uint64_t kAimFlags = 0x0000000100024809ull;

std::atomic<TestVectorFn> g_fn{nullptr};   // null = off
std::atomic<bool>         g_latched_off{false};

// ---- the ray: game thread -> sim thread (sequence lock, one writer) ----
constexpr uint32_t kRays = 32;
struct SentRay { Vec3 o, d; };
struct Channel {
    std::atomic<uint32_t> seq{0};
    std::atomic<float>    ray[7]{};        // origin xyz, dir xyz, length
    std::atomic<uint64_t> at{0};           // when it was asked, 0 = nothing asked
    std::atomic<uint64_t> answer{0};       // sim thread -> game thread, see below
    // GAME THREAD ONLY: the last rays by number, so an answer can be held against the ray it belongs to.
    SentRay  sent[kRays]{};
    uint32_t sent_newest = 0;
    // SIM THREAD, under s_busy.
    uint64_t last = 0;
    uint32_t answered = 0;
};
constexpr int kChannels = 3;               // one per SimRay
Channel g_ch[kChannels];

// ---- the answer: sim thread -> game thread ----
// One word, so its parts are never from different answers: bits 0..31 range (float cm), bit 32 hit,
// bits 33..37 the ray's number, bits 38..63 the low 26 bits of GetTickCount64.
constexpr int      kTimeShift = 38;
constexpr uint64_t kTickMask  = 0x3FFFFFFull;

// MJOLNIR's own libraries, any of them. A normal launch never loads one.
bool mjolnir_loaded() {
    static const wchar_t* const kNames[] = {L"mjolnir_lobby.dll", L"mjolnir_map_registry.dll",
                                            L"mjolnir_frame_times.dll"};
    for (const wchar_t* n : kNames) if (GetModuleHandleW(n) != nullptr) return true;
    return false;
}

// THE FUNCTION, found by what it is and by who calls it. The entry bytes have to match exactly one place,
// and at least two of the simulation's own aim checks -- the code that loads kAimFlags -- have to call
// that same place. Either half failing leaves the query off.
TestVectorFn resolve(uintptr_t base, int* out_sites) {
    static constexpr unsigned char kEntry[] = {
        0x4C, 0x89, 0x4C, 0x24, 0x20, 0x4C, 0x89, 0x44, 0x24, 0x18, 0x88, 0x54, 0x24, 0x10,
        0x48, 0x89, 0x4C, 0x24, 0x08, 0x55, 0x53, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57,
        0x48, 0x8D, 0xAC, 0x24, 0x00, 0x00, 0x00, 0x00, 0xB8, 0x00, 0x00, 0x00, 0x00, 0xE8,
    };
    static constexpr char kMask[] = "xxxxxxxxxxxxxx" "xxxxxxxxxxxxxxxxx" "xxxx????" "x????" "x";
    static_assert(sizeof(kEntry) == sizeof(kMask) - 1, "signature and mask must pair up");
    *out_sites = 0;
    const addrcascade::ScanResult hit =
        addrcascade::scan_signature((void*)base, addrcascade::Signature{kEntry, kMask, sizeof(kEntry)});
    if (!hit.unique()) return nullptr;

    // mov rcx, kAimFlags ... call <hit.address>, the call within the argument setup that follows.
    unsigned char lit[10] = {0x48, 0xB9};
    std::memcpy(lit + 2, &kAimFlags, sizeof(kAimFlags));
    constexpr size_t kSetup = 0x80;
    const auto* dos = (const IMAGE_DOS_HEADER*)base;
    const auto* nt = (const IMAGE_NT_HEADERS*)(base + dos->e_lfanew);   // scan_signature vetted the headers
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    for (unsigned s = 0; s < nt->FileHeader.NumberOfSections; ++s) {
        if (!(sec[s].Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        const size_t size = sec[s].Misc.VirtualSize;
        const auto* p = (const unsigned char*)(base + sec[s].VirtualAddress);
        if (size < sizeof(lit) + kSetup + 5 || IsBadReadPtr(p, size)) continue;   // other mods may split its pages
        const unsigned char* const last = p + size - (sizeof(lit) + kSetup + 5);
        for (const unsigned char* q = p; q <= last; ++q) {
            q = (const unsigned char*)std::memchr(q, 0x48, (size_t)(last - q) + 1);
            if (q == nullptr) break;
            if (std::memcmp(q, lit, sizeof(lit)) != 0) continue;
            for (size_t k = sizeof(lit); k < sizeof(lit) + kSetup; ++k) {
                if (q[k] != 0xE8) continue;
                int32_t rel = 0;
                std::memcpy(&rel, q + k + 1, sizeof(rel));
                if ((uintptr_t)(q + k + 5) + (intptr_t)rel == hit.address) { ++*out_sites; break; }
            }
        }
    }
    return *out_sites >= 2 ? (TestVectorFn)hit.address : nullptr;
}

// GAME THREAD. Decides whether the query may run; the scan happens once, at the first yes.
bool wanted() {
    if (g_latched_off.load(std::memory_order_relaxed)) return false;
    static bool s_mjolnir = false;
    static uint64_t s_checked_at = 0;
    const uint64_t now = GetTickCount64();
    if (!s_mjolnir && (s_checked_at == 0 || now - s_checked_at > 2000)) {
        s_checked_at = now;
        s_mjolnir = mjolnir_loaded();
    }
    if (!(g_cfg.aim_sim_trace >= 2 || (g_cfg.aim_sim_trace == 1 && s_mjolnir))) return false;

    static bool s_tried = false;
    if (!s_tried) {
        const HMODULE sim = GetModuleHandleA("HaloSimulation_tag_release.dll");
        if (sim == nullptr) return false;
        s_tried = true;
        int sites = 0;
        const TestVectorFn fn = resolve((uintptr_t)sim, &sites);
        if (fn != nullptr) {
            API::get()->log_info("[Halo-CampE-UEVR] SIMTRACE: the aim asks the simulation what a shot would hit "
                                 "(dll+0x%llX, named by %d of its own aim checks%s)",
                                 (unsigned long long)((uintptr_t)fn - (uintptr_t)sim), sites,
                                 s_mjolnir ? ", MJOLNIR is loaded" : "");
        } else {
            API::get()->log_info("[Halo-CampE-UEVR] SIMTRACE: the simulation's ray test was not found on this build "
                                 "(%d call sites agree) -- the aim keeps using Unreal's", sites);
        }
        g_fn.store(fn, std::memory_order_release);
    }
    return g_fn.load(std::memory_order_acquire) != nullptr;
}

void latch_off(const char* why) {
    if (g_latched_off.exchange(true)) return;
    API::get()->log_info("[Halo-CampE-UEVR] SIMTRACE: OFF for this session (%s) -- the aim keeps using Unreal's ray", why);
}

// THE SIMULATION'S OWN THREAD, and no other: elsewhere the world is being changed under the query, and its
// scratch comes from a small fixed pool handed out per thread. Proven by the player's control record: looked
// up through this thread's own thread-local block, it has to be the one the aim is using. The proof is kept
// for that block and record, because the lookup logs in dev builds.
bool on_sim_thread() {
    const auto& s = host::g_blamdrive_state;
    const uintptr_t live = s.ctl_rec->load(std::memory_order_relaxed);
    const uintptr_t tls = (uintptr_t)__readgsqword(0x58);
    uintptr_t block = 0;
    if (live == 0 || tls == 0 || !s.read_ptr(tls + (uintptr_t)*s.tls_index * 8, &block) || block == 0) return false;

    // Per thread, so a foreign thread can neither borrow the proof nor undo it.
    static thread_local uintptr_t t_block = 0, t_live = 0;
    if (block == t_block && live == t_live) return true;
    static thread_local uint64_t t_refused_at = 0;   // the hook runs ~2600 times a second: don't retry at that rate
    const uint64_t now = GetTickCount64();
    if (t_refused_at != 0 && now - t_refused_at < 500) return false;
    const char* why = nullptr;
    int index = -1;
    if (s.resolve_control_record(&why, &index) != live) { t_refused_at = now; return false; }
    t_refused_at = 0;
    t_block = block;
    t_live = live;
    return true;
}

// The query keeps its visited marks in per-thread storage, so it must never start inside another one on
// this thread, and it takes a ~180 KB frame. Both are checked before each call.
bool safe_to_call(uintptr_t fn) {
    ULONG_PTR lo = 0, hi = 0;
    GetCurrentThreadStackLimits(&lo, &hi);
    const uintptr_t here = (uintptr_t)&lo;
    if (here <= lo || here - lo < 512u * 1024u) return false;
    void* frames[48];
    const USHORT n = RtlCaptureStackBackTrace(0, 48, frames, nullptr);
    for (USHORT i = 0; i < n; ++i) {
        const uintptr_t a = (uintptr_t)frames[i];
        if (a >= fn && a < fn + 0x2000) return false;   // generous: a miss costs one skipped query
    }
    return true;
}

bool guarded_call(TestVectorFn fn, const float* start, const float* vector, int32_t ignore, void* result, bool* hit) {
    __try {
        *hit = fn(kAimFlags, 0, start, vector, ignore, -1, -1, result) != 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

} // namespace

void sim_trace_publish_ray(SimRay who, const Vec3& o, const Vec3& d, float length_cm) {
    Channel& c = g_ch[(int)who];
    if (!wanted()) { c.at.store(0, std::memory_order_release); return; }
    const float v[7] = {o.x, o.y, o.z, d.x, d.y, d.z, length_cm};
    for (float f : v) if (!std::isfinite(f)) return;
    const uint32_t s = c.seq.load(std::memory_order_relaxed);
    c.seq.store(s + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    for (int i = 0; i < 7; ++i) c.ray[i].store(v[i], std::memory_order_relaxed);
    c.sent_newest = ((s + 2) >> 1) % kRays;
    c.sent[c.sent_newest] = SentRay{o, d};
    c.seq.store(s + 2, std::memory_order_release);
    c.at.store(GetTickCount64(), std::memory_order_release);
}

bool sim_trace_latest(SimRay who, float* range_cm, bool* hit) {
    Channel& c = g_ch[(int)who];
    if (c.at.load(std::memory_order_acquire) == 0 || g_latched_off.load(std::memory_order_relaxed)) return false;
    const uint64_t a = c.answer.load(std::memory_order_acquire);
    if (a == 0) return false;
    if ((((GetTickCount64() & kTickMask) - (a >> kTimeShift)) & kTickMask) > kAnswerFreshMs) return false;
    const SentRay& was = c.sent[(a >> 33) % kRays];
    const SentRay& is = c.sent[c.sent_newest];
    const Vec3 m{is.o.x - was.o.x, is.o.y - was.o.y, is.o.z - was.o.z};
    const float moved = (who == SimRay::Foot) ? kSameRayCm : kSameSeatRayCm;
    if (was.d.x * is.d.x + was.d.y * is.d.y + was.d.z * is.d.z < kSameRayCos
        || m.x * m.x + m.y * m.y + m.z * m.z > moved * moved) return false;
    const uint32_t bits = (uint32_t)a;
    std::memcpy(range_cm, &bits, sizeof(bits));
    *hit = ((a >> 32) & 1u) != 0;
    static bool s_said[kChannels] = {};
    if (!s_said[(int)who] && *hit) {
        s_said[(int)who] = true;
        static const char* const kNames[kChannels] = {"on foot", "vehicle aim", "vehicle marker"};
        API::get()->log_info("[Halo-CampE-UEVR] SIMTRACE: ANSWERING (%s) -- first surface at %.0f cm",
                             kNames[(int)who], *range_cm);
    }
    return true;
}

namespace {

// One channel's question, put to the simulation. SIM THREAD, under s_busy. False = stop asking (faulted).
bool answer_channel(TestVectorFn fn, Channel& c, bool seated, uint32_t unit, uint64_t now) {
    const uint64_t asked = c.at.load(std::memory_order_acquire);
    if (asked == 0 || (now > asked && now - asked > kRayFreshMs) || now - c.last < kPeriodMs) return true;
    float r[7];
    const uint32_t s0 = c.seq.load(std::memory_order_acquire);
    if ((s0 & 1u) || s0 == c.answered) return true;
    for (int i = 0; i < 7; ++i) r[i] = c.ray[i].load(std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_acquire);
    if (c.seq.load(std::memory_order_relaxed) != s0) return true;
    c.last = now;
    c.answered = s0;

    // The two worlds share one origin only if the ray starts where the simulation has the body.
    const float ex = r[0] - g_unit_px.load(std::memory_order_relaxed) * kCmPerWu;
    const float ey = r[1] + g_unit_py.load(std::memory_order_relaxed) * kCmPerWu;
    const float ez = r[2] - g_unit_pz.load(std::memory_order_relaxed) * kCmPerWu;
    const float near_cm = seated ? kMaxSeatRayCm : kMaxEyeToUnitCm;
    if (!(ex * ex + ey * ey + ez * ez < near_cm * near_cm) || !(r[6] > 100.0f)) return true;

    // What the ray starts inside: the player on foot, the whole vehicle in a seat. The test looks past
    // everything attached to an ignored object, so the outermost one covers turrets, riders and held guns.
    // Riding something and being seated have to agree, or the wrong thing would be looked past: don't ask.
    const uint32_t ignore = unit_root_datum(unit);
    if (ignore == 0 || seated == (ignore == unit)) return true;

    if (!safe_to_call((uintptr_t)fn)) return true;

    const bool  cut = r[6] > kMaxLengthCm;
    const float len = (cut ? kMaxLengthCm : r[6]) - kStartSkipCm;
    const float start[3] = {(r[0] + r[3] * kStartSkipCm) / kCmPerWu, -(r[1] + r[4] * kStartSkipCm) / kCmPerWu,
                            (r[2] + r[5] * kStartSkipCm) / kCmPerWu};
    const float vec[3] = {r[3] * len / kCmPerWu, -r[4] * len / kCmPerWu, r[5] * len / kCmPerWu};

    // RESULT: type (int32 +0), fraction (float +4), hit point (3 floats +8). It writes 0x74 bytes.
    alignas(16) unsigned char res[0x400]{};
    bool hit = false;
    if (!guarded_call(fn, start, vec, (int32_t)ignore, res, &hit)) { latch_off("the ray test faulted"); return false; }
    float range = 0.0f;
    if (hit) {
        // The fraction and the point say the same thing twice. When they disagree the layout is not the
        // one measured, and neither may steer the aim.
        float f = -1.0f, pt[3] = {};
        std::memcpy(&f, res + 4, sizeof(f));
        std::memcpy(pt, res + 8, sizeof(pt));
        bool ok = std::isfinite(f) && f >= 0.0f && f <= 1.0f;
        for (int i = 0; ok && i < 3; ++i) {
            const float want = start[i] + vec[i] * f;
            ok = std::isfinite(pt[i]) && std::fabs(pt[i] - want) < 0.1f;   // ~30 cm
        }
        static int s_bad = 0;
        if (!ok) {
            if (++s_bad >= kMaxBadAnswers) { latch_off("its answers do not add up"); return false; }
            return true;
        }
        s_bad = 0;
        range = kStartSkipCm + f * len;
    } else if (cut) {
        c.answer.store(0, std::memory_order_release);   // nothing within 1 km says nothing about the rest: Unreal's ray stands
        return true;
    }
    uint32_t bits = 0;
    std::memcpy(&bits, &range, sizeof(bits));
    c.answer.store((uint64_t)bits | ((uint64_t)(hit ? 1u : 0u) << 32)
                   | ((uint64_t)((s0 >> 1) % kRays) << 33) | ((now & kTickMask) << kTimeShift), std::memory_order_release);
    return true;
}

} // namespace

void sim_trace_run() {
    // The whole cost when off: one load. g_fn is set only once something has asked.
    const TestVectorFn fn = g_fn.load(std::memory_order_acquire);
    if (fn == nullptr || g_latched_off.load(std::memory_order_relaxed)) return;

    const uint64_t now = GetTickCount64();
    bool asked = false;
    for (const Channel& c : g_ch) {
        const uint64_t at = c.at.load(std::memory_order_relaxed);
        asked = asked || (at != 0 && !(now > at && now - at > kRayFreshMs));
    }
    if (!asked || !g_unit_pvalid.load(std::memory_order_relaxed)) return;
    const uint32_t unit = g_unit_datum.load(std::memory_order_relaxed);
    if (unit == 0 || unit == 0xFFFFFFFFu) return;

    if (!on_sim_thread()) return;
    static std::atomic<bool> s_busy{false};
    if (s_busy.exchange(true, std::memory_order_acquire)) return;
    if (!unit_seated()) {
        answer_channel(fn, g_ch[(int)SimRay::Foot], false, unit, now);
    } else if (answer_channel(fn, g_ch[(int)SimRay::VehicleAim], true, unit, now)) {
        answer_channel(fn, g_ch[(int)SimRay::VehicleMarker], true, unit, now);
    }
    s_busy.store(false, std::memory_order_release);
}

} // namespace halo
