#include "core/WeaponObject.hpp"
#include "core/config/CfgRead.hpp"

#include "Config.hpp"
#include "core/Services.hpp"
#include "core/UnitState.hpp"   // resolve_object_by_datum: the weapon object through the sim's table
#include "addrcascade/AddressCascade.hpp"
#include "palettearm/PaletteHook.hpp"   // palettehook_shared_capture: the capture record, resolved per build
#include "uevr/API.hpp"

#include <Windows.h>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

using namespace uevr;

namespace halo {

namespace {

// The node transform, as Blam stores it (the layout BlamPalette.cpp validates against the capture
// bank count): a scale, then three basis vectors and a position, 0x34 bytes.
struct NodeMatrix {
    float x, y, z;
};
struct PaletteNode {
    float      scale;      // +0x00
    NodeMatrix forward;    // +0x04
    NodeMatrix left;       // +0x10
    NodeMatrix up;         // +0x1C
    NodeMatrix position;   // +0x28
};
static_assert(sizeof(PaletteNode) == 0x34, "palette node must be 52 bytes");

bool readable(const void* p, size_t n) { return p != nullptr && !IsBadReadPtr(p, n); }

// The capture context stride (BlamPalette.cpp documents it); the copy scan below searches the shared
// render capture region for copies of the weapon's nodes. Where that region is comes from
// palettehook_shared_capture(), which reads it out of the builder on the build that is running; with
// the arm hook not installed the capture region is simply not searched.
constexpr uintptr_t CAPTURE_CTX_STRIDE     = 0x30600;

// THE RENDER CAPTURE OF OBJECT NODES (2026-09-03). Found by a read+write hardware watch on the
// pistol's slide node: the only reader outside the sim's own rebuild was VCRUNTIME memcpy, called
// from dll+0x5AEA8E inside this function. Read statically from the shipped DLL (capstone):
//   * .pdata entry 0x5ADBC0..0x5AEB15; one argument, the object DATUM in ecx (ebx = datum, bx =
//     its index into the object table, stride 24 at [table+0x10]); rdx/r8/r9 are only ever loaded
//     from memory before use and no stack argument slot is read -- a (uint32_t) signature is exact;
//   * it reads the sim TLS block through the same index constant as RVA_TLS_INDEX (0xD72730);
//   * it recurses into child objects (call to itself at +0x5AE693);
//   * at +0x5AEA4E..+0x5AEA89 it takes the capture context's bank byte, multiplies by
//     CAPTURE_CTX_STRIDE, reads the bank record's node-pool pointer at +0x24008, adds a per-object
//     offset, and memcpy's node_count x 52 bytes from the object's node block. THAT copy is what
//     BlamMeshSynchronization renders, which is why writes to the live node never showed.
// A PRE-hook applying the slide pull to the live node, for the weapon's datum only, just before
// the original runs, is what makes the pull render. rax is returned through untouched.
//
// HOW IT IS FOUND. Its 25-byte prologue starts two functions, so the prologue alone cannot find it.
// What is its own is the object-table walk right after: OBJ_CAPTURE_WALK_SIG below, the same
// tls+0x20 -> +0x50 -> index*24+0x10 chain resolve_object_by_datum() reads, so a build where that
// chain moved does not match and the hook stays off. resolve_capture_fn():
//   rung 1  the walk must match exactly once in the sim DLL; the function that owns the match (the
//           OS unwind table) must start with OBJ_CAPTURE_PROLOGUE;
//   rung 2  the recorded address, only with the prologue there and the walk right behind it;
//   else    refuse: SLIDEHOOK says so once and the hook stays off.
// Steam and Game Pass before 2026-12-15: 0x5ADBC0. Both since that update: 0x5B3A60.
// ADDR-HYGIENE: resolved -- fallback only, see the rungs above.
constexpr uintptr_t RVA_OBJ_CAPTURE = 0x5ADBC0;
constexpr unsigned char OBJ_CAPTURE_WALK_SIG[] = {
    0x41,0xBF,0x20,0x00,0x00,0x00,                  // mov r15d, 0x20
    0xC5,0xF8,0x29,0xB4,0x24,0xF0,0x00,0x00,0x00,   // vmovaps [rsp+0xf0], xmm6
    0x4C,0x8B,0x34,0x00,                            // mov r14, [tls array + index*8]  (registers vary)
    0x0F,0xB7,0xC3,                                 // movzx eax, bx            the datum's index
    0x4C,0x89,0x74,0x24,0x78,                       // mov [rsp+0x78], r14
    0x4B,0x8B,0x14,0x3E,                            // mov rdx, [r14+r15]       block + 0x20
    0x4C,0x8D,0x24,0x40,                            // lea r12, [rax+rax*2]     index * 3
    0x4C,0x89,0x65,0x58,                            // mov [rbp+0x58], r12
    0x4C,0x8B,0x42,0x50,                            // mov r8, [rdx+0x50]       the object table
    0x4B,0x8B,0x44,0xE0,0x10,                       // mov rax, [r8+r12*8+0x10] entry: index*24 + 0x10
    0xF6,0x80,0xDC,0x00,0x00,0x00,0x01,             // test byte [rax+0xdc], 1
};
constexpr char OBJ_CAPTURE_WALK_MASK[] = "xxxxxx" "xxxxxxxxx" "xxx?" "xxx" "xxxxx" "xxxx" "xxxx" "xxxx" "xxxx" "xxxxx" "xxxxxxx";
static_assert(sizeof(OBJ_CAPTURE_WALK_SIG) == sizeof(OBJ_CAPTURE_WALK_MASK) - 1, "signature and mask must pair up");
// How far into the function the walk may start (0x2A on every build measured).
constexpr size_t OBJ_CAPTURE_WALK_WITHIN = 0x60;
// Fault-injection bits (blamfault), dev builds only.
constexpr int FAULT_CAPTURE_NO_SCAN   = 0x100000;   // the walk scan finds nothing -> the recorded rung
constexpr int FAULT_CAPTURE_NO_RECORD = 0x200000;   // ...and the recorded address is refused -> not hooked
constexpr uint8_t OBJ_CAPTURE_PROLOGUE[] = {
    0x40, 0x55,                   // push rbp
    0x53, 0x56, 0x57,             // push rbx / rsi / rdi
    0x41, 0x54, 0x41, 0x55,       // push r12 / r13
    0x41, 0x56, 0x41, 0x57,       // push r14 / r15
    0x48, 0x8D, 0x6C, 0x24, 0xF8, // lea rbp, [rsp-8]
    0x48, 0x81, 0xEC, 0x08, 0x01, 0x00, 0x00,   // sub rsp, 0x108
};
using ObjCaptureFn = uint64_t (*)(uint32_t);
ObjCaptureFn g_capture_original = nullptr;
int          g_capture_hook_id  = -1;
std::atomic<uint32_t> g_capture_calls{0}, g_capture_matched{0}, g_capture_written{0};

// When the builder pose hook last ran the probe (GetTickCount64 ms, 0 = never).
std::atomic<uint64_t> g_builder_probe_ms{0};

} // namespace

std::atomic<int32_t> g_wpn_obj_index{-1};   // halo scope: Gesture.cpp publishes it
std::atomic<int32_t> g_wpn_obj_ptr_datum{-1};
std::atomic<bool>  g_slide_node_valid{false};
std::atomic<float> g_slide_wx{0}, g_slide_wy{0}, g_slide_wz{0};
std::atomic<float> g_slide_fx{0}, g_slide_fy{0}, g_slide_fz{0};
std::atomic<float> g_slide_pull{0.0f};
std::atomic<uintptr_t> g_wpn_obj_ptr{0};
std::atomic<uintptr_t> g_slide_node_addr{0};

namespace {

// ---- WEAPON OBJECT NODES (dev: wpnnodedump, wpnnodepoke). SIM THREAD.
//
// The weapon actor mirrors a Blam object (BlamObjectSynchronizationComponent::BlamObjectIndex),
// and BlamMeshSynchronization carries that object's node matrices into the UE mesh -- which is
// where the slide's continuous pose comes from under the game's own animations. Resolve the
// object through the sim's table (same resolver the grenade work used) and find its node block
// by SHAPE: the longest run of 52-byte records with a sane scale, an orthonormal basis and a
// position within reach. Logged once per object. wpnnodepoke then displaces one node of that
// run along its Y (the barrel, by the authoring convention) so the slide can be named by eye,
// the same way the arms rig was walked.
void weapon_object_nodes_probe() {
    CFG_HOOK_READ;   // off the game thread: see core/config/CfgRead.hpp
    // The palette-node slide (superseded by the native parts, slideparthide 7) is the only thing
    // this per-frame memory walk served; with native parts it only froze the game every second
    // with its readback (2026-09-06). It runs for its own debug keys, or for a non-native slide.
    // The weapon OBJECT is resolved whatever the slide does: returning here left the last weapon's
    // pointer published for as long as slidevr stayed off.
    const bool rack = service_active(SVC_RACK_AVAILABLE);   // a feature publishes the rack as available
    const bool slide_work = g_cfg.wpn_node_dump || g_cfg.wpn_node_poke >= 0 || rack;
    if (!slide_work) g_slide_node_valid.store(false, std::memory_order_relaxed);
    // Native slide mode still needs the weapon OBJECT and the legacy valid flag the slide tick
    // gates on; only the node scan and the per-second readback are skipped (the gate that skipped
    // everything killed the racks, 2026-09-06).
    const bool node_work = g_cfg.wpn_node_dump || g_cfg.wpn_node_poke >= 0 || (rack && g_cfg.slide_part_hide != 7);
    // A Blam datum is salt:index in one dword and reads NEGATIVE as int32 (measured 0xE27C000D
    // for the held pistol); only the all-ones NONE value means "no object".
    const int32_t idx = g_wpn_obj_index.load(std::memory_order_relaxed);
    if (idx == -1) { g_wpn_obj_ptr.store(0, std::memory_order_relaxed); g_wpn_obj_ptr_datum.store(-1, std::memory_order_relaxed); return; }
    const uintptr_t obj = resolve_object_by_datum((uint32_t)idx);
    static uintptr_t s_obj = 0;
    static int       s_off = -1, s_count = 0;
    if (obj == 0 || IsBadReadPtr((const void*)obj, 0x100)) { g_wpn_obj_ptr.store(0, std::memory_order_relaxed); g_wpn_obj_ptr_datum.store(-1, std::memory_order_relaxed); return; }
    g_wpn_obj_ptr.store(obj, std::memory_order_relaxed);
    g_wpn_obj_ptr_datum.store(idx, std::memory_order_relaxed);
    if (!node_work) { if (slide_work) g_slide_node_valid.store(true, std::memory_order_relaxed); return; }
    if (obj != s_obj) {
        s_obj = obj; s_off = -1; s_count = 0;
        constexpr int SPAN = 0x3000;
        if (IsBadReadPtr((const void*)obj, SPAN)) return;
        // STRICT shape: unit-length forward/left/up, mutually orthogonal, sane scale. The first
        // pass accepted a run whose "forward" was the player's world position (length ~131),
        // i.e. the record frame was 36 bytes off -- a loose test finds smooth data anywhere.
        auto unit = [](const NodeMatrix& v) {
            const float l = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
            return l > 0.95f && l < 1.05f;
        };
        auto ortho = [](const NodeMatrix& a, const NodeMatrix& b) {
            return std::fabs(a.x * b.x + a.y * b.y + a.z * b.z) < 0.1f;
        };
        // EVERY run of 3+ nodes, not the longest: the window runs past the small weapon object
        // into the next object in the table, and "longest" picked the biped's 64-node skeleton
        // at +0x2068 (positions at the player's own location). The weapon's block is the FIRST
        // short run; the target is the earliest run of 3..24 nodes, all runs logged.
        int best_off = -1, best_run = 0, runs_logged = 0;
        for (int off = 0; off + (int)sizeof(PaletteNode) <= SPAN; off += 4) {
            int run = 0;
            for (int k = 0; off + (int)sizeof(PaletteNode) * (k + 1) <= SPAN && k < 80; ++k) {
                auto* n = reinterpret_cast<const PaletteNode*>(obj + off + sizeof(PaletteNode) * k);
                if (!(n->scale > 0.2f && n->scale < 5.0f)) break;
                if (!unit(n->forward) || !unit(n->left) || !unit(n->up)) break;
                if (!ortho(n->forward, n->left) || !ortho(n->forward, n->up) || !ortho(n->left, n->up)) break;
                if (std::fabs(n->position.x) > 5000.0f || std::fabs(n->position.y) > 5000.0f ||
                    std::fabs(n->position.z) > 5000.0f) break;
                ++run;
            }
            if (run >= 3) {
                if (runs_logged < 8) {
                    ++runs_logged;
                    API::get()->log_info("[Halo-CampE-UEVR] WPNNODES: run at +0x%X, %d nodes", (unsigned)off, run);
                }
                if (best_off < 0 && run <= 24) { best_off = off; best_run = run; }
                off += (int)sizeof(PaletteNode) * run - 4;   // skip past this run
            }
        }
        s_off = best_off; s_count = best_run;
        API::get()->log_info("[Halo-CampE-UEVR] WPNNODES: object 0x%llX (index 0x%X): target run at +0x%X, %d nodes",
                             (unsigned long long)obj, (unsigned)idx, (unsigned)(best_off < 0 ? 0 : best_off), best_run);
        for (int k = 0; k < s_count && k < 24; ++k) {
            auto* n = reinterpret_cast<const PaletteNode*>(obj + s_off + sizeof(PaletteNode) * k);
            API::get()->log_info("[Halo-CampE-UEVR] WPNNODES   node %d: pos=(%.3f %.3f %.3f) fwd=(%.2f %.2f %.2f) scale=%.2f",
                                 k, n->position.x, n->position.y, n->position.z,
                                 n->forward.x, n->forward.y, n->forward.z, n->scale);
        }
    }
    // READBACK: did our last write survive to this tick, or did the game rebuild the node over
    // it? A write the game overwrites BEFORE the mesh sync reads it is invisible no matter how
    // correct it is -- "the poke worked before, now nothing" needs this to say which case.
    static NodeMatrix s_rb_last{};
    static bool       s_rb_have = false;
    const int rb_k = (g_cfg.wpn_node_poke >= 0 && g_cfg.wpn_node_poke < s_count) ? g_cfg.wpn_node_poke
                   : ((g_cfg.slide_node >= 0 && g_cfg.slide_node < s_count) ? g_cfg.slide_node : 0);
    PaletteNode* rb = (s_off >= 0 && s_count > 0)
                    ? reinterpret_cast<PaletteNode*>(obj + s_off + sizeof(PaletteNode) * rb_k) : nullptr;
    if (rb != nullptr && s_rb_have) {
        static long long s_rb_said = 0;
        const long long nowr = std::chrono::steady_clock::now().time_since_epoch().count();
        if (nowr - s_rb_said > std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::milliseconds(1000)).count()) {
            s_rb_said = nowr;
            const float dx = rb->position.x - s_rb_last.x, dy = rb->position.y - s_rb_last.y, dz = rb->position.z - s_rb_last.z;
            const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
            API::get()->log_info("[Halo-CampE-UEVR] WPNNODES readback: node %d now (%.3f %.3f %.3f), we left (%.3f %.3f %.3f), moved %.4f -> %s",
                                 rb_k, rb->position.x, rb->position.y, rb->position.z,
                                 s_rb_last.x, s_rb_last.y, s_rb_last.z, d,
                                 d < 0.0005f ? "our value SURVIVED the tick (game did not rebuild it)" : "game REBUILT it before this call");
        }
    }
    // The value this call leaves behind is recorded at every exit below.
    auto rb_record = [&]() { if (rb != nullptr) { s_rb_last = rb->position; s_rb_have = true; } };

    // ---- COPY SCAN (wpnnodecopyscan): both our writes land and the slide still does not render,
    // so the mesh sync reads a COPY of these nodes -- the arms rig renders from capture banks,
    // not the live palette, and the weapon's parts must have the same arrangement. Once a
    // second, take the live block's node 0 and node 1 positions and search the sim's shared
    // capture region and the deeper object for a matching pair 52 bytes apart. Every hit is
    // logged; with the poke armed, the copies are poked too, so the one that renders names
    // itself on screen.
    if (g_cfg.wpn_node_copy_scan && s_off >= 0 && s_count >= 2) {
        static long long s_cs_at = 0;
        static uintptr_t s_hits[8]; static int s_nhits = 0;
        const long long nowc = std::chrono::steady_clock::now().time_since_epoch().count();
        if (nowc - s_cs_at > std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::milliseconds(1000)).count()) {
            s_cs_at = nowc; s_nhits = 0;
            auto* n0 = reinterpret_cast<const PaletteNode*>(obj + s_off);
            auto* n1 = reinterpret_cast<const PaletteNode*>(obj + s_off + sizeof(PaletteNode));
            auto near3 = [](const NodeMatrix& a, const NodeMatrix& b) {
                return std::fabs(a.x - b.x) < 1e-3f && std::fabs(a.y - b.y) < 1e-3f && std::fabs(a.z - b.z) < 1e-3f;
            };
            auto scan = [&](uintptr_t base, size_t span, const char* what) {
                for (size_t off = 0; off + sizeof(PaletteNode) * 2 <= span && s_nhits < 8; off += 4) {
                    if ((off & 0xFFF) == 0 && IsBadReadPtr((const void*)(base + off), 0x1000 + sizeof(PaletteNode) * 2)) { off += 0x1000 - 4; continue; }
                    auto* c0 = reinterpret_cast<const PaletteNode*>(base + off);
                    if (c0 == n0) continue;
                    if (!near3(c0->position, n0->position)) continue;
                    auto* c1 = reinterpret_cast<const PaletteNode*>(base + off + sizeof(PaletteNode));
                    if (!near3(c1->position, n1->position)) continue;
                    s_hits[s_nhits++] = base + off;
                    API::get()->log_info("[Halo-CampE-UEVR] WPNNODES copy: %s +0x%llX (abs 0x%llX)", what, (unsigned long long)off, (unsigned long long)(base + off));
                }
            };
            scan(obj + 0x3000, 0x8000, "object");
            const uintptr_t shared = palettearm::palettehook_shared_capture();
            if (shared != 0) scan(shared, (size_t)CAPTURE_CTX_STRIDE * 2, "capture");
            if (s_nhits == 0) API::get()->log_info("[Halo-CampE-UEVR] WPNNODES copy: none found this second");
        }
        // Poke the copies too, every call, so the rendering one shows itself.
        if (g_cfg.wpn_node_poke >= 0 && g_cfg.wpn_node_poke < s_count) {
            for (int h = 0; h < s_nhits; ++h) {
                auto* c = reinterpret_cast<PaletteNode*>(s_hits[h] + sizeof(PaletteNode) * g_cfg.wpn_node_poke);
                if (IsBadWritePtr(c, sizeof(PaletteNode))) continue;
                const float a = g_cfg.wpn_node_poke_amt;
                c->position.x += c->forward.x * a; c->position.y += c->forward.y * a; c->position.z += c->forward.z * a;
            }
        }
    }

    // ---- THE SLIDE: publish its node, then apply the hand's pull along -forward. Re-applied
    // every call against the game's fresh value (the sim rebuilds node matrices from the
    // animation each tick), so it cannot compound. Published BEFORE the pull is applied, so the
    // zone the hand reaches for is the slide's rest position, not wherever it was dragged to.
    if (s_off >= 0 && rack && g_cfg.slide_node >= 0 && g_cfg.slide_node < s_count) {
        auto* n = reinterpret_cast<PaletteNode*>(obj + s_off + sizeof(PaletteNode) * g_cfg.slide_node);
        g_slide_wx.store(n->position.x, std::memory_order_relaxed);
        g_slide_wy.store(n->position.y, std::memory_order_relaxed);
        g_slide_wz.store(n->position.z, std::memory_order_relaxed);
        g_slide_fx.store(n->forward.x, std::memory_order_relaxed);
        g_slide_fy.store(n->forward.y, std::memory_order_relaxed);
        g_slide_fz.store(n->forward.z, std::memory_order_relaxed);
        g_slide_node_valid.store(true, std::memory_order_relaxed);
        g_slide_node_addr.store((uintptr_t)n, std::memory_order_relaxed);
        const float pull = g_slide_pull.load(std::memory_order_relaxed);
        if (pull > 0.0f && std::isfinite(pull) && g_capture_hook_id < 0) {   // fallback only
            n->position.x -= n->forward.x * pull;
            n->position.y -= n->forward.y * pull;
            n->position.z -= n->forward.z * pull;
            // Proof the write happens, and where: "the slide does not move" with a published
            // pull needs this line to say whether the sim side ever ran it.
            static long long s_said_at = 0;
            const long long nowt = std::chrono::steady_clock::now().time_since_epoch().count();
            if (nowt - s_said_at > std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::milliseconds(500)).count()) {
                s_said_at = nowt;
                API::get()->log_info("[Halo-CampE-UEVR] SLIDE sim: node %d at +0x%X pull=%.4f fwd=(%.2f %.2f %.2f) pos=(%.3f %.3f %.3f)",
                                     g_cfg.slide_node, (unsigned)(s_off + (int)sizeof(PaletteNode) * g_cfg.slide_node), pull,
                                     n->forward.x, n->forward.y, n->forward.z, n->position.x, n->position.y, n->position.z);
            }
        }
    } else {
        g_slide_node_valid.store(false, std::memory_order_relaxed);
        g_slide_node_addr.store(0, std::memory_order_relaxed);
    }

    if (s_off < 0 || g_cfg.wpn_node_poke < 0 || g_cfg.wpn_node_poke >= s_count) { rb_record(); return; }
    // Poke ALONG THE NODE'S OWN FORWARD, in world: these matrices are world-space (position is
    // the player's location plus the part's offset). Same non-compounding property as the pull.
    auto* n = reinterpret_cast<PaletteNode*>(obj + s_off + sizeof(PaletteNode) * g_cfg.wpn_node_poke);
    const float a = g_cfg.wpn_node_poke_amt;
    n->position.x += n->forward.x * a;
    n->position.y += n->forward.y * a;
    n->position.z += n->forward.z * a;
    static long long s_pk_said = 0;
    const long long nowp = std::chrono::steady_clock::now().time_since_epoch().count();
    if (nowp - s_pk_said > std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::milliseconds(1000)).count()) {
        s_pk_said = nowp;
        API::get()->log_info("[Halo-CampE-UEVR] WPNNODES poke: node %d of %d at +0x%X amt=%.3f obj=0x%llX",
                             g_cfg.wpn_node_poke, s_count, (unsigned)(s_off + (int)sizeof(PaletteNode) * g_cfg.wpn_node_poke),
                             a, (unsigned long long)obj);
    }
    rb_record();
}

} // namespace

void weapon_object_probe_from_builder() {
    g_builder_probe_ms.store(GetTickCount64(), std::memory_order_relaxed);
    if (!service_active(SVC_WEAPON_OBJECT)) return;
    weapon_object_nodes_probe();
}

// Called from BlamDrive's orientation hook while the service is active. Rate-limited: that hook runs
// thousands of times a second. While the builder hook runs the probe (the palette weapon owns the
// pose), this one stands down.
void weapon_object_offhook_tick() {
    static uint32_t s_wo = 0;
    if ((++s_wo & 0x3Fu) != 0u) return;
    const uint64_t last = g_builder_probe_ms.load(std::memory_order_relaxed);
    if (last != 0 && GetTickCount64() - last < 250ull) return;
    weapon_object_nodes_probe();
}

void weapon_object_rack_reset() {
    g_slide_node_valid.store(false, std::memory_order_relaxed);
    g_slide_node_addr.store(0, std::memory_order_relaxed);
    g_slide_pull.store(0.0f, std::memory_order_relaxed);
}

void weapon_object_reset() {
    weapon_object_rack_reset();
    g_wpn_obj_index.store(-1, std::memory_order_relaxed);
    g_wpn_obj_ptr.store(0, std::memory_order_relaxed);
    g_wpn_obj_ptr_datum.store(-1, std::memory_order_relaxed);
}

// ---------------------------------------------------------------- the object-node capture hook
namespace {
uint64_t hooked_capture(uint32_t datum) {
    g_capture_calls.fetch_add(1, std::memory_order_relaxed);
    const int32_t want = g_wpn_obj_index.load(std::memory_order_relaxed);
    if (want != -1 && (datum & 0xFFFFu) == ((uint32_t)want & 0xFFFFu)) {
        g_capture_matched.fetch_add(1, std::memory_order_relaxed);
        const uintptr_t addr = g_slide_node_addr.load(std::memory_order_relaxed);
        const float     pull = g_slide_pull.load(std::memory_order_relaxed);
        if (addr != 0 && pull > 0.0f && std::isfinite(pull) && !IsBadWritePtr((void*)addr, sizeof(PaletteNode))) {
            auto* n = reinterpret_cast<PaletteNode*>(addr);
            // ONCE PER REBUILD. The sim rewrites the node every tick; a second capture of the same
            // object inside one tick (a parent's recursion) finds our value already there and
            // leaves it, so the pull never compounds.
            static NodeMatrix s_last{};
            if (!(n->position.x == s_last.x && n->position.y == s_last.y && n->position.z == s_last.z)) {
                n->position.x -= n->forward.x * pull;
                n->position.y -= n->forward.y * pull;
                n->position.z -= n->forward.z * pull;
                s_last = n->position;
                g_capture_written.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }
    return (g_capture_original != nullptr) ? g_capture_original(datum) : 0ull;
}
} // namespace

namespace {

bool starts_with_capture_prologue(uintptr_t at) {
    return readable((const void*)at, sizeof(OBJ_CAPTURE_PROLOGUE)) &&
           std::memcmp((const void*)at, OBJ_CAPTURE_PROLOGUE, sizeof(OBJ_CAPTURE_PROLOGUE)) == 0;
}

// The capture function on the build that is loaded, or 0. `how` receives which rung answered, or why none did.
uintptr_t resolve_capture_fn(HMODULE sim, char* how, size_t how_size) {
    const uintptr_t base = (uintptr_t)sim;
    const addrcascade::Signature walk{OBJ_CAPTURE_WALK_SIG, OBJ_CAPTURE_WALK_MASK, sizeof(OBJ_CAPTURE_WALK_SIG)};
    addrcascade::ScanResult hit = addrcascade::scan_signature(sim, walk);
    if (addrcascade::fault(FAULT_CAPTURE_NO_SCAN)) hit = addrcascade::ScanResult{};
    const char* misplaced = "";
    if (hit.unique()) {
        DWORD64 image = 0;
        const PRUNTIME_FUNCTION entry = RtlLookupFunctionEntry((DWORD64)hit.address, &image, nullptr);
        const uintptr_t begin = (entry != nullptr && image == base) ? base + entry->BeginAddress : 0;
        if (begin != 0 && hit.address - begin <= OBJ_CAPTURE_WALK_WITHIN && starts_with_capture_prologue(begin)) {
            sprintf_s(how, how_size, "by its object-table walk, unique match%s",
                      begin == base + RVA_OBJ_CAPTURE ? "" : "; the recorded address is stale");
            return begin;
        }
        misplaced = ", not at the top of a function with this prologue";
    }
    const uintptr_t recorded = base + RVA_OBJ_CAPTURE;
    if (!addrcascade::fault(FAULT_CAPTURE_NO_RECORD) && starts_with_capture_prologue(recorded)) {
        const size_t span = addrcascade::readable_bytes((const void*)recorded, OBJ_CAPTURE_WALK_WITHIN + sizeof(OBJ_CAPTURE_WALK_SIG));
        const auto* p = (const unsigned char*)recorded;
        for (size_t i = sizeof(OBJ_CAPTURE_PROLOGUE); i + sizeof(OBJ_CAPTURE_WALK_SIG) <= span; ++i) {
            bool same = true;
            for (size_t k = 0; k < sizeof(OBJ_CAPTURE_WALK_SIG) && same; ++k) {
                same = OBJ_CAPTURE_WALK_MASK[k] != 'x' || p[i + k] == OBJ_CAPTURE_WALK_SIG[k];
            }
            if (same) {
                sprintf_s(how, how_size, "at the recorded address (the scan found %zu matches%s)", hit.matches, misplaced);
                return recorded;
            }
        }
    }
    sprintf_s(how, how_size, "its object-table walk matched %zu times%s and the recorded dll+0x%llX is not it",
              hit.matches, misplaced, (unsigned long long)RVA_OBJ_CAPTURE);
    return 0;
}

} // namespace

bool blam_capture_hook_active() { return g_capture_hook_id >= 0; }

void blam_capture_hook_tick() {
    // Only for the palette-node slide: the native rack (slideparthide 7) never reads the node this writes, so the hook
    // would sit on the sim's hot path doing nothing, at an RVA measured on one build.
    const bool want = service_active(SVC_RACK_AVAILABLE) && g_cfg.slide_hook && g_cfg.slide_part_hide != 7;
    if (!want) {
        if (g_capture_hook_id >= 0) {
            API::get()->param()->functions->unregister_inline_hook(g_capture_hook_id);
            g_capture_hook_id = -1;
            g_capture_original = nullptr;
            API::get()->log_info("[Halo-CampE-UEVR] SLIDEHOOK: removed");
        }
        return;
    }
    if (g_capture_hook_id >= 0) {
        if (g_cfg.slide_log) {
            static ULONGLONG s_said = 0;
            const ULONGLONG now = GetTickCount64();
            if (now - s_said >= 5000ull) {
                s_said = now;
                API::get()->log_info("[Halo-CampE-UEVR] SLIDEHOOK: calls=%u matched=%u wrote=%u",
                                     g_capture_calls.load(std::memory_order_relaxed),
                                     g_capture_matched.load(std::memory_order_relaxed),
                                     g_capture_written.load(std::memory_order_relaxed));
            }
        }
        return;
    }
    static bool s_refused = false;
    if (s_refused) return;
    HMODULE sim = GetModuleHandleA("HaloSimulation_tag_release.dll");
    if (sim == nullptr) return;
    // One scan of the sim DLL's code, once: a refusal is final for the session.
    char how[160] = {};
    const uintptr_t fn = resolve_capture_fn(sim, how, sizeof(how));
    if (fn == 0) {
        API::get()->log_info("[Halo-CampE-UEVR] SLIDEHOOK: NOT FOUND on this build -- %s. NOT hooking: the palette-node slide will not render its pull.", how);
        s_refused = true;
        return;
    }
    const unsigned long long rva = (unsigned long long)(fn - (uintptr_t)sim);
    void* target = (void*)fn;
    const int id = API::get()->param()->functions->register_inline_hook(target, (void*)&hooked_capture, (void**)&g_capture_original);
    if (id < 0 || g_capture_original == nullptr) {
        API::get()->log_info("[Halo-CampE-UEVR] SLIDEHOOK: register_inline_hook FAILED (id=%d) on dll+0x%llX", id, rva);
        s_refused = true;
        return;
    }
    g_capture_hook_id = id;
    API::get()->log_info("[Halo-CampE-UEVR] SLIDEHOOK: installed on dll+0x%llX id=%d (%s)", rva, id, how);
}

} // namespace halo
