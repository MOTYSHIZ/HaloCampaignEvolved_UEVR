// How and why: AimFrameProj.hpp.
#include "AimFrameProj.hpp"
#include "uevr/API.hpp"

#include <Windows.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

using namespace uevr;

namespace halo {
namespace {

constexpr size_t kMatrixBytes = sizeof(UEVR_Matrix4x4f);
// Matches past this are not the one array UEVR keeps: give up rather than write through any of them.
constexpr size_t kMaxMatches = 32;
// The runtime object is an ordinary small heap allocation. Skipping huge regions keeps the search from
// paging through the game's texture and streaming memory.
constexpr size_t kMaxRegionBytes = 256ull * 1024 * 1024;

enum State : int { kIdle, kSearching, kReady, kFailed };
std::atomic<int> s_state{kIdle};

float* s_slot[2] = {nullptr, nullptr};     // [0] left, [1] right; proven by the search
UEVR_Matrix4x4f s_real[2]{};               // UEVR's own, as last seen before a write
UEVR_Matrix4x4f s_written[2]{};            // what the zoom wants there
bool s_zoomed = false;
uint32_t s_rewrites = 0;

void api_matrix(UEVR_Eye eye, UEVR_Matrix4x4f* out) {
    API::get()->param()->vr->get_ue_projection_matrix(eye, out);
}

// Regions can be freed under a scan; a fault here means "not this one", never a crash.
bool safe_equal(const void* a, const void* b, size_t n) {
    __try {
        return std::memcmp(a, b, n) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool safe_write_float(float* p, float v) {
    __try {
        *p = v;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool safe_read_float(const float* p, float* v) {
    __try {
        *v = *p;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void scan_region(const uint8_t* base, size_t size, const void* needle, const void* skip_a, const void* skip_b,
                 std::vector<float*>& out) {
    __try {
        const uint32_t first = *static_cast<const uint32_t*>(needle);
        const uint32_t* const end = reinterpret_cast<const uint32_t*>(base + size - kMatrixBytes);
        for (const uint32_t* p = reinterpret_cast<const uint32_t*>(base); p <= end; ++p) {
            if (*p != first || std::memcmp(p, needle, kMatrixBytes) != 0) continue;
            if (p == skip_a || p == skip_b) continue;
            if (out.size() > kMaxMatches) return;
            out.push_back(reinterpret_cast<float*>(const_cast<uint32_t*>(p)));
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void search() {
    const auto started = std::chrono::steady_clock::now();
    UEVR_Matrix4x4f left{}, right{};
    api_matrix(UEVR_LEFT_EYE, &left);
    api_matrix(UEVR_RIGHT_EYE, &right);
    if (!(left.m[0][0] != 0.0f) || !(right.m[0][0] != 0.0f)) {
        API::get()->log_info("[Halo-CampE-UEVR] Aim Frame: UEVR has no projection yet; will search again");
        s_state.store(kIdle, std::memory_order_release);
        return;
    }

    std::vector<float*> found;
    found.reserve(kMaxMatches + 2);
    size_t scanned = 0;
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    const uint8_t* at = static_cast<const uint8_t*>(si.lpMinimumApplicationAddress);
    const uint8_t* const top = static_cast<const uint8_t*>(si.lpMaximumApplicationAddress);
    MEMORY_BASIC_INFORMATION mi{};
    const bool same = std::memcmp(&left, &right, kMatrixBytes) == 0;
    while (at < top && VirtualQuery(at, &mi, sizeof(mi)) == sizeof(mi) && found.size() <= kMaxMatches) {
        const bool rw = mi.State == MEM_COMMIT && mi.Type == MEM_PRIVATE && mi.Protect == PAGE_READWRITE;
        if (rw && mi.RegionSize >= kMatrixBytes && mi.RegionSize <= kMaxRegionBytes) {
            const auto* base = static_cast<const uint8_t*>(mi.BaseAddress);
            scan_region(base, mi.RegionSize, &left, &left, &right, found);
            if (!same) scan_region(base, mi.RegionSize, &right, &left, &right, found);
            scanned += mi.RegionSize;
        }
        at = static_cast<const uint8_t*>(mi.BaseAddress) + mi.RegionSize;
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();

    if (found.size() > kMaxMatches) {
        API::get()->log_info("[Halo-CampE-UEVR] Aim Frame: OFF -- over %zu copies of the projection in %.0f ms; "
                             "not writing through any of them", kMaxMatches, ms);
        s_state.store(kFailed, std::memory_order_release);
        return;
    }

    // THE PROOF. A nudge of one part in ten thousand for an instant is invisible, and only the slot the
    // API reads answers it. Each match is put back before the next is tried.
    float* slot[2] = {nullptr, nullptr};
    for (float* p : found) {
        float was = 0.0f;
        if (!safe_read_float(p, &was) || !safe_write_float(p, was * 1.0001f)) continue;
        UEVR_Matrix4x4f l{}, r{};
        api_matrix(UEVR_LEFT_EYE, &l);
        api_matrix(UEVR_RIGHT_EYE, &r);
        safe_write_float(p, was);
        if (l.m[0][0] != left.m[0][0] && slot[0] == nullptr) slot[0] = p;
        if (r.m[0][0] != right.m[0][0] && slot[1] == nullptr) slot[1] = p;
    }
    if (slot[0] == nullptr || slot[1] == nullptr) {
        API::get()->log_info("[Halo-CampE-UEVR] Aim Frame: OFF -- %zu copies of the projection found in %.0f ms "
                             "(%.1f GB searched), but the API did not answer for both eyes (left %d, right %d)",
                             found.size(), ms, (double)scanned / (1024.0 * 1024.0 * 1024.0),
                             slot[0] != nullptr, slot[1] != nullptr);
        s_state.store(kFailed, std::memory_order_release);
        return;
    }
    s_slot[0] = slot[0];
    s_slot[1] = slot[1];
    API::get()->log_info("[Halo-CampE-UEVR] Aim Frame: projection found and proven in %.0f ms (%.1f GB searched, "
                         "%zu copies, left %p, right %p)", ms, (double)scanned / (1024.0 * 1024.0 * 1024.0),
                         found.size(), (void*)slot[0], (void*)slot[1]);
    s_state.store(kReady, std::memory_order_release);
}

bool write_matrix(int eye, const UEVR_Matrix4x4f& m) {
    const float* src = &m.m[0][0];
    for (int i = 0; i < 16; ++i) {
        if (!safe_write_float(s_slot[eye] + i, src[i])) return false;
    }
    return true;
}

// The slot is UEVR's only while it holds what the API reads. Rebuilding the runtime (Save Bindings,
// Reinitialize Runtime, a lost XR session) frees it, and the old address then belongs to someone else:
// writing there would corrupt the heap. Checked before every write.
bool slot_is_live(int eye, const UEVR_Matrix4x4f& api_now) {
    return safe_equal(s_slot[eye], &api_now, kMatrixBytes);
}

void forget_slots() {
    s_slot[0] = s_slot[1] = nullptr;
    s_zoomed = false;
    s_rewrites = 0;
    API::get()->log_info("[Halo-CampE-UEVR] Aim Frame: UEVR rebuilt its runtime, so the projection it reads has "
                         "moved; searching again before the next zoom");
    s_state.store(kIdle, std::memory_order_release);
}

} // namespace

void aimframeproj_request() {
    int idle = kIdle;
    if (s_state.compare_exchange_strong(idle, kSearching, std::memory_order_acq_rel)) {
        std::thread(search).detach();
    }
}

bool aimframeproj_ready() { return s_state.load(std::memory_order_acquire) == kReady; }
bool aimframeproj_failed() { return s_state.load(std::memory_order_acquire) == kFailed; }

bool aimframeproj_set(float tan_half_h) {
    if (!aimframeproj_ready()) return false;
    {
        UEVR_Matrix4x4f now[2]{};
        api_matrix(UEVR_LEFT_EYE, &now[0]);
        api_matrix(UEVR_RIGHT_EYE, &now[1]);
        if (!slot_is_live(0, now[0]) || !slot_is_live(1, now[1])) {
            forget_slots();   // nothing to put back either: the new runtime built its own projection
            return false;
        }
    }
    if (!(tan_half_h > 0.0f)) {
        if (!s_zoomed) return true;
        s_zoomed = false;
        const bool ok = write_matrix(0, s_real[0]) && write_matrix(1, s_real[1]);
        API::get()->log_info("[Halo-CampE-UEVR] Aim Frame: UEVR's projection put back (%s, rewritten %u times)",
                             ok ? "ok" : "A WRITE FAILED", s_rewrites);
        s_rewrites = 0;
        return ok;
    }
    if (!s_zoomed) {
        api_matrix(UEVR_LEFT_EYE, &s_real[0]);
        api_matrix(UEVR_RIGHT_EYE, &s_real[1]);
    }
    for (int eye = 0; eye < 2; ++eye) {
        UEVR_Matrix4x4f m = s_real[eye];
        // The shape comes from UEVR's matrix, so pixels stay square; the off-centre terms go, so both
        // eyes share one symmetric frustum.
        const float aspect = m.m[1][1] / m.m[0][0];
        m.m[0][0] = 1.0f / tan_half_h;
        m.m[1][1] = m.m[0][0] * aspect;
        m.m[2][0] = 0.0f;
        m.m[2][1] = 0.0f;
        s_written[eye] = m;
        if (!write_matrix(eye, m)) {
            API::get()->log_info("[Halo-CampE-UEVR] Aim Frame: a write failed; OFF for this session");
            s_state.store(kFailed, std::memory_order_release);
            s_zoomed = false;
            return false;
        }
    }
    s_zoomed = true;

    // A readback proves the write landed, and the eye render is what proves it worked.
    UEVR_Matrix4x4f l{};
    api_matrix(UEVR_LEFT_EYE, &l);
    API::get()->log_info("[Halo-CampE-UEVR] Aim Frame: projection written, tan half width %.3f; API reads back "
                         "m00 %.3f (want %.3f)", tan_half_h, l.m[0][0], s_written[0].m[0][0]);
    return true;
}

void aimframeproj_tick() {
    if (!s_zoomed || !aimframeproj_ready()) return;
    for (int eye = 0; eye < 2; ++eye) {
        UEVR_Matrix4x4f now{};
        api_matrix(eye == 0 ? UEVR_LEFT_EYE : UEVR_RIGHT_EYE, &now);
        if (now.m[0][0] == s_written[eye].m[0][0]) continue;
        if (!slot_is_live(eye, now)) {
            forget_slots();
            return;
        }
        // UEVR rebuilt the projection in place. What it built is the new truth to go back to, and the
        // zoom goes on top of it.
        s_real[eye] = now;
        write_matrix(eye, s_written[eye]);
        if (++s_rewrites == 1) {
            API::get()->log_info("[Halo-CampE-UEVR] Aim Frame: UEVR rebuilt its projection under the zoom; written again");
        }
    }
}

} // namespace halo
