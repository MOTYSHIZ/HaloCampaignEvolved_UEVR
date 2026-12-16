#include "HeadCull.hpp"

#include "Config.hpp"
#include "addrcascade/AddressCascade.hpp"
#include "core/WorldScale.hpp"
#include "uevr/API.hpp"

#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

using namespace uevr;

namespace halo {
namespace {

// ---- THE HEAD FRUSTUM ---------------------------------------------------------------------------
//
// Planes in UE's FPlane form (doubles under LWC): outward normal (x, y, z) and w = normal . apex, so a
// sphere is outside a plane when normal . centre - w > radius. Four side planes, no near or far one:
// with half-angles under 90 degrees the four alone bound a pyramid opening forward from the apex.
// The apex sits half a metre behind the eye so things beside the head (a gun held out to the side)
// are inside it.
struct Plane { double x, y, z, w; };

struct HeadView {
    Plane     side[4];      // right, left, top, bottom
    double    eye[3];       // rendered eye, UE world cm
    double    fwd[3];       // view forward, unit
    ULONGLONG stamp_ms;     // GetTickCount64 at publish
};

// One writer (the render thread), readers on any thread: a sequence lock. Odd = being written.
std::atomic<uint32_t> g_hv_seq{0};
HeadView              g_hv{};

constexpr ULONGLONG kStaleMs = 500;   // no rendered frame for this long (paused, VR off): stock culling

bool read_head(HeadView* out) {
    for (int attempt = 0; attempt < 4; ++attempt) {
        const uint32_t s1 = g_hv_seq.load(std::memory_order_acquire);
        if (s1 == 0) return false;      // never published
        if (s1 & 1u) continue;          // mid-write
        std::memcpy(out, &g_hv, sizeof(HeadView));
        std::atomic_thread_fence(std::memory_order_acquire);
        if (g_hv_seq.load(std::memory_order_relaxed) == s1) {
            return GetTickCount64() - out->stamp_ms <= kStaleMs;
        }
    }
    return false;
}

bool sphere_in_head(const HeadView& hv, double cx, double cy, double cz, double radius) {
    for (const Plane& p : hv.side) {
        if (p.x * cx + p.y * cy + p.z * cz - p.w > radius) return false;
    }
    return true;
}

// ---- WHAT THE TICK PUBLISHES TO THE HOOKS (no g_cfg reads off the game thread) --------------------
std::atomic<bool>  g_any_on{false};       // the publisher's gate: some lane is installed and on
std::atomic<bool>  g_obj_on{false}, g_fx_on{false}, g_nia_on{false};
std::atomic<float> g_half_deg{70.0f};

// Per-lane counters since the last summary / watchdog tick.
std::atomic<uint32_t> g_obj_calls{0}, g_obj_rescued{0}, g_fx_calls{0}, g_fx_written{0},
                      g_nia_calls{0}, g_nia_written{0}, g_no_head{0};
// The Niagara lane has written the head's planes at least once (headcull_niagara_follows_head). Not the call
// count: a detour that is called but never writes (a plane count other than 6, no fresh head view) changes nothing.
std::atomic<bool> g_nia_wrote_ever{false};

// Detours in progress, so teardown can wait for them before the hooks (and their trampolines) go.
// Switching a lane off does not stop its detour: it still calls the original through the trampoline.
std::atomic<int> g_inflight{0};
struct InFlight {
    InFlight()  { g_inflight.fetch_add(1, std::memory_order_acq_rel); }
    ~InFlight() { g_inflight.fetch_sub(1, std::memory_order_acq_rel); }
    InFlight(const InFlight&) = delete;
    InFlight& operator=(const InFlight&) = delete;
};

// ---- LANE 1: OBJECT RELEVANCY -------------------------------------------------------------------
//
// float Score(Context* ctx, ObjectRecord* rec): the per-object relevancy score, -1 = cull. It culls when
// the object is past OutOfViewCullDistance and rec's "Blam saw it" byte is 0, before any other term
// (so ByUEVisibility, which only adds a bonus after that return, could never rescue it). The context
// holds one view per local player; its forward feeds the facing weight, i.e. update priority.
// The record list is rebuilt every pass and each record's seen byte rewritten from Blam's flag, so the
// byte set here lasts one pass. The head frustum knows nothing of walls: past the cull distance an
// object behind one stays relevant while it is in the frustum (headcullobj=0 is the perf A/B).
//
// ADDR-HYGIENE: guarded -- every offset below is encoded in OBJ_SIG or an OBJ_BODY pattern; a moved field fails the scan and the lane stays off.
constexpr int     OBJ_OFF_VIEWS     = 0x20;    // lea rdi, [rcx+0x20]
constexpr int     OBJ_OFF_VIEWCOUNT = 0x8E0;   // movsxd rax, [rcx+0x8e0]
constexpr int     OBJ_OFF_VIEWFWD   = 0x220;   // vfmadd231ss .., [rax+0x220]  (FVector3f)
constexpr int     OBJ_OFF_RECSEEN   = 0x0D;    // cmp byte [rec+0xd], 0
constexpr int     OBJ_OFF_RECRAD    = 0x04;    // vsubss .., [rdx+4]  (cm)
// ADDR-HYGIENE: guarded -- as above (OBJ_BODY3).
constexpr int     OBJ_OFF_RECPOS    = 0x10;    // vmovsd .., [rdx+0x10]  (FVector, cm)

constexpr unsigned char OBJ_SIG[] = {
    0x48,0x8B,0xC4,0x48,0x89,0x58,0x08,0x48,0x89,0x78,0x10,0x55,0x48,0x81,0xEC,0x00,
    0x00,0x00,0x00,0xC5,0xF8,0x29,0x70,0x00,0xC5,0xF8,0x29,0x78,0x00,0xC5,0x78,0x29,
    0x40,0x00,0xC5,0x78,0x29,0x48,0x00,0xC5,0x78,0x29,0x50,0x00,0xC5,0x78,0x29,0x58,
    0x00,0xC5,0x78,0x29,0x60,0x00,0xC5,0x78,0x29,0x6C,0x24,0x00,0x48,0x8D,0x6C,0x24,
    0x00,0x48,0x83,0xE5,0xE0,0x48,0x63,0x81,0xE0,0x08,0x00,0x00,0x48,0x8D,0x79,0x20,
    0xC5,0xFA,0x10,0x35,0x00,0x00,0x00,0x00,0xC5,0x7A,0x10,0x2D,0x00,0x00,0x00,0x00,
    0xC5,0x7A,0x10,0x05,0x00,0x00,0x00,0x00,0x4C,0x69,0xC0,0x30,0x02,0x00,0x00,0x48,
    0x8B,0xDA,0x4C,0x8D,0x49,0x20
};
// The `mov rbx,rdx` after the imul is not compared: which register keeps the record is the compiler's
// choice (the 2026-12-15 game update moved it to r11), and no offset is encoded there.
constexpr char OBJ_SIG_MASK[] =
    "xxxxxxxxxxxxxxx????xxxx?xxxx?xxxx?xxxx?xxxx?xxxx?xxxx?xxxxx?xxxx?xxxxxxxxxxxxxxxxxxx????xxxx????xxxx????xxxxxxx"
    "???" "xxxx";
static_assert(sizeof(OBJ_SIG) == sizeof(OBJ_SIG_MASK) - 1, "signature and mask must pair up");

using ObjScoreFn = float (*)(void* ctx, void* rec);
ObjScoreFn g_obj_orig = nullptr;

float hooked_obj_score(void* ctx, void* rec) {
    const InFlight in_flight;
    if (g_obj_on.load(std::memory_order_relaxed) && ctx != nullptr && rec != nullptr) {
        g_obj_calls.fetch_add(1, std::memory_order_relaxed);
        HeadView hv;
        if (read_head(&hv)) {
            auto* c = static_cast<uint8_t*>(ctx);
            auto* r = static_cast<uint8_t*>(rec);
            // Facing from the head. One local player only; split screen keeps the game's views. Written
            // only when it differs, so a pass writes it once rather than once per object.
            if (*reinterpret_cast<const int32_t*>(c + OBJ_OFF_VIEWCOUNT) == 1) {
                auto* f = reinterpret_cast<float*>(c + OBJ_OFF_VIEWS + OBJ_OFF_VIEWFWD);
                const float fx = (float)hv.fwd[0], fy = (float)hv.fwd[1], fz = (float)hv.fwd[2];
                if (f[0] != fx || f[1] != fy || f[2] != fz) { f[0] = fx; f[1] = fy; f[2] = fz; }
            }
            // "Seen" also when the head frustum holds it. Blam's own verdict is kept: this only adds.
            if (r[OBJ_OFF_RECSEEN] == 0) {
                const double* p = reinterpret_cast<const double*>(r + OBJ_OFF_RECPOS);
                const float rad = *reinterpret_cast<const float*>(r + OBJ_OFF_RECRAD);
                if (std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]) &&
                    sphere_in_head(hv, p[0], p[1], p[2], std::isfinite(rad) ? (double)rad : 0.0)) {
                    r[OBJ_OFF_RECSEEN] = 1;
                    g_obj_rescued.fetch_add(1, std::memory_order_relaxed);
                }
            }
        } else {
            g_no_head.fetch_add(1, std::memory_order_relaxed);
        }
    }
    return g_obj_orig(ctx, rec);
}

// ---- LANE 2: BLAM EFFECT CULLING ----------------------------------------------------------------
//
// void RefreshViews(Throttler* self): rebuilds the effect throttler's views, one per local player
// controller, from GetProjectionData(INDEX_NONE) and GetPlayerViewPoint. Each view is an FConvexVolume
// (Planes, then PermutedPlanes in groups of four, X/Y/Z/W rows), then the view point and its forward.
// The cull tests a requested effect against those planes when it is past NoCullRadius. After the
// refresh returns, the single player's view is rewritten from the head.
//
// The refresh addresses a view as rsi + rdi + (0xb0 + offset), rdi = index * 0x230.
// ADDR-HYGIENE: guarded -- each offset is encoded in FX_SIG or the FX_B pattern named beside it.
constexpr int     FX_OFF_VIEWS     = 0xB0;    // lea rdi, [rcx+0xb0]  (FX_SIG)
constexpr int     FX_OFF_VIEWCOUNT = 0x970;   // mov edx, [rcx+0x970]  (FX_SIG)
constexpr int     FX_OFF_PLANES    = 0x000;   // Planes inline, TInlineAllocator<6>: lea rbx,[rsi+0xb0] (FX_B6)
constexpr int     FX_OFF_PLANESHEAP = 0x0C0;  // its heap pointer, [rsi+rdi+0x170] (FX_B5)
constexpr int     FX_OFF_PLANESNUM = 0x0D0;   // num, max at +4 (= 6, FX_B4)
// ADDR-HYGIENE: guarded -- as above.
constexpr int     FX_OFF_PERM      = 0x0E0;   // PermutedPlanes inline, TInlineAllocator<8>: lea rbx,[rsi+0x190] (FX_B7)
constexpr int     FX_OFF_PERMHEAP  = 0x1E0;   // [rsi+rdi+0x290] (FX_B2)
constexpr int     FX_OFF_PERMNUM   = 0x1F0;   // num, max at +4 (= 8, FX_B3)
constexpr int     FX_OFF_POINT     = 0x200;   // FVector view point (FX_B0)
constexpr int     FX_OFF_FWD       = 0x218;   // FVector forward (FX_B1)

constexpr unsigned char FX_SIG[] = {
    0x48,0x8B,0xC4,0x55,0x53,0x56,0x57,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57,0x48,
    0x81,0xEC,0x00,0x00,0x00,0x00,0xC5,0xF8,0x29,0x70,0x00,0xC5,0xF8,0x29,0x78,0x00,
    0xC5,0x78,0x29,0x40,0x00,0xC5,0x78,0x29,0x88,0x00,0x00,0x00,0x00,0xC5,0x78,0x29,
    0x90,0x00,0x00,0x00,0x00,0xC5,0x78,0x29,0x98,0x00,0x00,0x00,0x00,0xC5,0x78,0x29,
    0xA0,0x00,0x00,0x00,0x00,0xC5,0x78,0x29,0xA8,0x00,0x00,0x00,0x00,0xC5,0x78,0x29,
    0xB0,0x00,0x00,0x00,0x00,0xC5,0x78,0x29,0xB8,0x00,0x00,0x00,0x00,0x48,0x8D,0x6C,
    0x24,0x00,0x48,0x83,0xE5,0xE0,0x48,0x8B,0x05,0x00,0x00,0x00,0x00,0x48,0x33,0xC4,
    0x48,0x89,0x85,0x00,0x00,0x00,0x00,0x8B,0x91,0x70,0x09,0x00,0x00,0x48,0x8D,0xB9,
    0xB0,0x00,0x00,0x00,0x83,0xB9,0x74,0x09,0x00,0x00,0x00,0x48,0x8B,0xF1
};
constexpr char FX_SIG_MASK[] =
    "xxxxxxxxxxxxxxxxxx????xxxx?xxxx?xxxx?xxxx????xxxx????xxxx????xxxx????xxxx????xxxx????xxxx????xxxx?xxxxxxx????xxxxxx????xxxxxxxxxxxxxxxxxxxxxxx";
static_assert(sizeof(FX_SIG) == sizeof(FX_SIG_MASK) - 1, "signature and mask must pair up");

using FxRefreshFn = uintptr_t (*)(void*, void*, void*, void*);
FxRefreshFn g_fx_orig = nullptr;

struct ArrHdr { int32_t num; int32_t max; };

// Points at a TInlineAllocator array's elements: the heap block when one is allocated, else inline.
Plane* inline_array_data(uint8_t* base, int32_t inline_off, int32_t heap_off) {
    void* heap = *reinterpret_cast<void**>(base + heap_off);
    return reinterpret_cast<Plane*>(heap != nullptr ? static_cast<uint8_t*>(heap) : base + inline_off);
}

bool write_fx_view(uint8_t* view, const HeadView& hv) {
    auto* planes_hdr = reinterpret_cast<ArrHdr*>(view + FX_OFF_PLANESNUM);
    auto* perm_hdr   = reinterpret_cast<ArrHdr*>(view + FX_OFF_PERMNUM);
    if (planes_hdr->max < 4 || perm_hdr->max < 4) return false;
    Plane* planes = inline_array_data(view, FX_OFF_PLANES, FX_OFF_PLANESHEAP);
    Plane* perm   = inline_array_data(view, FX_OFF_PERM, FX_OFF_PERMHEAP);
    for (int i = 0; i < 4; ++i) planes[i] = hv.side[i];
    planes_hdr->num = 4;
    // FConvexVolume::Init's permuted form: four planes as rows of X, Y, Z and W.
    perm[0] = Plane{hv.side[0].x, hv.side[1].x, hv.side[2].x, hv.side[3].x};
    perm[1] = Plane{hv.side[0].y, hv.side[1].y, hv.side[2].y, hv.side[3].y};
    perm[2] = Plane{hv.side[0].z, hv.side[1].z, hv.side[2].z, hv.side[3].z};
    perm[3] = Plane{hv.side[0].w, hv.side[1].w, hv.side[2].w, hv.side[3].w};
    perm_hdr->num = 4;
    auto* pt = reinterpret_cast<double*>(view + FX_OFF_POINT);
    auto* fw = reinterpret_cast<double*>(view + FX_OFF_FWD);
    for (int k = 0; k < 3; ++k) { pt[k] = hv.eye[k]; fw[k] = hv.fwd[k]; }
    return true;
}

uintptr_t hooked_fx_refresh(void* self, void* a2, void* a3, void* a4) {
    const InFlight in_flight;
    const uintptr_t ret = g_fx_orig(self, a2, a3, a4);
    if (g_fx_on.load(std::memory_order_relaxed) && self != nullptr) {
        g_fx_calls.fetch_add(1, std::memory_order_relaxed);
        auto* s = static_cast<uint8_t*>(self);
        HeadView hv;
        if (*reinterpret_cast<const int32_t*>(s + FX_OFF_VIEWCOUNT) == 1 && read_head(&hv)) {
            if (write_fx_view(s + FX_OFF_VIEWS, hv)) g_fx_written.fetch_add(1, std::memory_order_relaxed);
        }
    }
    return ret;
}

// ---- LANE 3: NIAGARA ----------------------------------------------------------------------------
//
// void FNiagaraCachedViewInfo::Init(const FWorldCachedViewInfo&): copies the four matrices and derives
// FrutumPlanes (TInlineAllocator<6>: near, far, top, bottom, left, right). FNiagaraWorldManager calls
// it for each local player's view from GetProjectionData + GetPlayerViewPoint, then culls every
// effect type with bCullByViewFrustum against those planes. After it returns, the planes become the
// head's; a zero plane is skipped by the cull (FPlane::IsValid), which is how the missing near and
// far planes are expressed. The matrices stay the game's (LOD distance reads the view origin).
//
// ADDR-HYGIENE: guarded -- the three offsets are encoded in NIA_BODY (lea rdi,[rcx+0x200];
// mov edx,[rcx+0x2d0]; lea rdx,[rbx+0x2c0]), checked inside the function the signature found.
constexpr int     NIA_OFF_PLANES     = 0x200;
constexpr int     NIA_OFF_PLANESHEAP = 0x2C0;
constexpr int     NIA_OFF_PLANESNUM  = 0x2D0;

constexpr unsigned char NIA_SIG[] = {
    0x48,0x8B,0xC4,0x53,0x48,0x81,0xEC,0x00,0x00,0x00,0x00,0xC5,0xFC,0x10,0x02,0xC5,
    0xFC,0x11,0x01,0xC5,0xFC,0x10,0x4A,0x20,0xC5,0xFC,0x11,0x49,0x20,0xC5,0xFC,0x10,
    0x42,0x40,0xC5,0xFC,0x11,0x41,0x40,0xC5,0xFC,0x10,0x4A,0x60,0xC5,0xFC,0x11,0x49,
    0x60
};
constexpr char NIA_SIG_MASK[] = "xxxxxxx????xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx";
static_assert(sizeof(NIA_SIG) == sizeof(NIA_SIG_MASK) - 1, "signature and mask must pair up");

using NiaInitFn = uintptr_t (*)(void*, const void*);
NiaInitFn g_nia_orig = nullptr;

uintptr_t hooked_nia_init(void* self, const void* world_view) {
    const InFlight in_flight;
    const uintptr_t ret = g_nia_orig(self, world_view);
    if (g_nia_on.load(std::memory_order_relaxed) && self != nullptr) {
        g_nia_calls.fetch_add(1, std::memory_order_relaxed);
        auto* s = static_cast<uint8_t*>(self);
        HeadView hv;
        const bool six = *reinterpret_cast<const int32_t*>(s + NIA_OFF_PLANESNUM) == 6;
        if (six && read_head(&hv)) {
            Plane* p = inline_array_data(s, NIA_OFF_PLANES, NIA_OFF_PLANESHEAP);
            p[0] = Plane{0, 0, 0, 0};    // near: none
            p[1] = Plane{0, 0, 0, 0};    // far: none
            p[2] = hv.side[2];           // top
            p[3] = hv.side[3];           // bottom
            p[4] = hv.side[1];           // left
            p[5] = hv.side[0];           // right
            g_nia_written.fetch_add(1, std::memory_order_relaxed);
            g_nia_wrote_ever.store(true, std::memory_order_relaxed);
        } else if (six) {
            g_no_head.fetch_add(1, std::memory_order_relaxed);
        }
    }
    return ret;
}

// ---- FINDING THE THREE FUNCTIONS ----------------------------------------------------------------

// `care`, when given, holds one bit mask per byte: only those bits are compared, and `bytes` holds the
// wanted value of those bits. It lets a pattern pin an opcode and a displacement while leaving the
// base register, which is the compiler's choice, open.
struct BodyCheck { const unsigned char* bytes; size_t size; const unsigned char* care = nullptr; };

// The OBJ, FX and NIA layout patterns, each required inside the function its signature found (by the
// OS's unwind table, see owning_function), not merely within some span after its start.
constexpr unsigned char OBJ_B0[] = {0xC4,0xE2,0x71,0xB9,0x90,0x20,0x02,0x00,0x00};   // vfmadd231ss xmm2,xmm1,[rax+0x220]
constexpr unsigned char OBJ_B1[]      = {0x80,0x78,0x0D,0x00};                       // cmp byte [any+0xd],0
constexpr unsigned char OBJ_B1_CARE[] = {0xFF,0xF8,0xFF,0xFF};                       // (rbx before 2026-12-15, r11 since)
constexpr unsigned char OBJ_B2[] = {0xC5,0xCA,0x5C,0x42,0x04};                       // vsubss xmm0,xmm6,[rdx+4]
constexpr unsigned char OBJ_B3[] = {0xC5,0x7B,0x10,0x4A,0x10};                       // vmovsd xmm9,[rdx+0x10]
constexpr BodyCheck OBJ_BODY[] = {{OBJ_B0, sizeof(OBJ_B0)}, {OBJ_B1, sizeof(OBJ_B1), OBJ_B1_CARE},
                                  {OBJ_B2, sizeof(OBJ_B2)}, {OBJ_B3, sizeof(OBJ_B3)}};

constexpr unsigned char FX_B0[] = {0xC5,0xF8,0x11,0x84,0x37,0xB0,0x02,0x00,0x00};    // vmovups [rdi+rsi+0x2b0],xmm0
constexpr unsigned char FX_B1[] = {0xC5,0x7B,0x11,0x84,0x3E,0xC8,0x02,0x00,0x00};    // vmovsd [rsi+rdi+0x2c8],xmm8
constexpr unsigned char FX_B2[] = {0x48,0x8B,0x8C,0x3E,0x90,0x02,0x00,0x00};         // mov rcx,[rsi+rdi+0x290]
constexpr unsigned char FX_B3[] = {0xC7,0x84,0x3E,0xA4,0x02,0x00,0x00,0x08,0x00,0x00,0x00};  // max 8 at +0x2a4
constexpr unsigned char FX_B4[] = {0xC7,0x84,0x3E,0x84,0x01,0x00,0x00,0x06,0x00,0x00,0x00};  // max 6 at +0x184
constexpr unsigned char FX_B5[] = {0x48,0x8B,0x8C,0x3E,0x70,0x01,0x00,0x00};         // mov rcx,[rsi+rdi+0x170]
constexpr unsigned char FX_B6[] = {0x48,0x8D,0x9E,0xB0,0x00,0x00,0x00,0x45,0x33,0xC0,0x48,0x03,0xDF};  // lea rbx,[rsi+0xb0]; xor r8d,r8d; add rbx,rdi
constexpr unsigned char FX_B7[] = {0x48,0x8D,0x9E,0x90,0x01,0x00,0x00,0x45,0x33,0xC0,0x48,0x03,0xDF};  // lea rbx,[rsi+0x190]; ...
constexpr BodyCheck FX_BODY[] = {{FX_B0, sizeof(FX_B0)}, {FX_B1, sizeof(FX_B1)}, {FX_B2, sizeof(FX_B2)},
                                 {FX_B3, sizeof(FX_B3)}, {FX_B4, sizeof(FX_B4)}, {FX_B5, sizeof(FX_B5)},
                                 {FX_B6, sizeof(FX_B6)}, {FX_B7, sizeof(FX_B7)}};

constexpr unsigned char NIA_B0[] = {0x48,0x8D,0xB9,0x00,0x02,0x00,0x00};             // lea rdi,[rcx+0x200]
constexpr unsigned char NIA_B1[] = {0x8B,0x91,0xD0,0x02,0x00,0x00};                  // mov edx,[rcx+0x2d0]
constexpr unsigned char NIA_B2[] = {0x48,0x8D,0x93,0xC0,0x02,0x00,0x00};             // lea rdx,[rbx+0x2c0]
constexpr BodyCheck NIA_BODY[] = {{NIA_B0, sizeof(NIA_B0)}, {NIA_B1, sizeof(NIA_B1)}, {NIA_B2, sizeof(NIA_B2)}};

// The function that owns `addr` as the OS unwinder sees it: its RUNTIME_FUNCTION's start, following a
// split function's chained entries (UNW_FLAG_CHAININFO, or an indirect entry) back to the part that
// begins it. 0 when the address is not in any function. FNiagaraCachedViewInfo::Init is one such split
// function: its plane code sits in a later part.
uintptr_t owning_function(uintptr_t addr) {
    DWORD64 image = 0;
    PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry((DWORD64)addr, &image, nullptr);
    for (int depth = 0; rf != nullptr && depth < 8; ++depth) {
        if (rf->UnwindData & 1u) {   // indirect: points at another RUNTIME_FUNCTION
            rf = reinterpret_cast<PRUNTIME_FUNCTION>(image + (rf->UnwindData & ~1u));
            continue;
        }
        const auto* ui = reinterpret_cast<const uint8_t*>(image + rf->UnwindData);
        if (((ui[0] >> 3) & UNW_FLAG_CHAININFO) == 0) return (uintptr_t)(image + rf->BeginAddress);
        const unsigned codes = (ui[2] + 1u) & ~1u;   // unwind codes, padded to an even count
        rf = reinterpret_cast<PRUNTIME_FUNCTION>(const_cast<uint8_t*>(ui) + 4 + codes * 2);
    }
    return 0;
}

bool body_has(uintptr_t fn, size_t span, const BodyCheck& c) {
    const size_t n = addrcascade::readable_bytes(reinterpret_cast<const void*>(fn), span);
    if (n < c.size) return false;
    const auto* p = reinterpret_cast<const unsigned char*>(fn);
    for (size_t i = 0; i + c.size <= n; ++i) {
        bool same;
        if (c.care == nullptr) {
            same = p[i] == c.bytes[0] && std::memcmp(p + i, c.bytes, c.size) == 0;
        } else {
            same = true;
            for (size_t k = 0; k < c.size && same; ++k) same = (p[i + k] & c.care[k]) == c.bytes[k];
        }
        if (same && owning_function(fn + i) == fn) return true;
    }
    return false;
}

enum Lane { LANE_OBJ = 0, LANE_FX = 1, LANE_NIA = 2, LANE_COUNT = 3 };

struct Site {
    const char*                name;
    addrcascade::Signature     sig;
    const BodyCheck*           body;
    size_t                     body_count;
    size_t                     body_span;
    void*                      detour;
    void**                     original;
    std::atomic<bool>*         on;
    std::atomic<uint32_t>*     calls;
    // Filled by the lookup thread, read by the game thread after g_scan_done.
    uintptr_t                  addr = 0;
    char                       why[96] = {};
    // Game thread only.
    int                        hook_id = -1;
    bool                       said = false;
};

Site g_sites[LANE_COUNT] = {
    {"objects", {OBJ_SIG, OBJ_SIG_MASK, sizeof(OBJ_SIG)}, OBJ_BODY, sizeof(OBJ_BODY) / sizeof(OBJ_BODY[0]),
     0x400, (void*)&hooked_obj_score, (void**)&g_obj_orig, &g_obj_on, &g_obj_calls},
    {"effects", {FX_SIG, FX_SIG_MASK, sizeof(FX_SIG)}, FX_BODY, sizeof(FX_BODY) / sizeof(FX_BODY[0]),
     0xA00, (void*)&hooked_fx_refresh, (void**)&g_fx_orig, &g_fx_on, &g_fx_calls},
    {"niagara", {NIA_SIG, NIA_SIG_MASK, sizeof(NIA_SIG)}, NIA_BODY, sizeof(NIA_BODY) / sizeof(NIA_BODY[0]),
     0x200, (void*)&hooked_nia_init, (void**)&g_nia_orig, &g_nia_on, &g_nia_calls},
};

// A Win32 thread rather than std::thread: a std::thread still joinable at static destruction calls
// std::terminate, which a process exit that skips plugin_teardown would otherwise hit.
HANDLE            g_scan_thread = nullptr;
std::atomic<bool> g_scan_started{false};
std::atomic<bool> g_scan_done{false};
std::atomic<bool> g_shut{false};

void scan_all();
DWORD WINAPI scan_thread_main(LPVOID) { scan_all(); return 0; }

void scan_all() {
    void* exe = (void*)GetModuleHandleW(nullptr);
    for (Site& s : g_sites) {
        if (g_shut.load(std::memory_order_relaxed)) break;
        const ULONGLONG t0 = GetTickCount64();
        const addrcascade::ScanResult hit = addrcascade::scan_signature(exe, s.sig);
        if (!hit.unique()) {
            sprintf_s(s.why, "%s (%zu matches)", hit.matches > 1 ? "ambiguous signature" : "not found on this build",
                      hit.matches);
            continue;
        }
        size_t i = 0;
        for (; i < s.body_count; ++i) {
            if (!body_has(hit.address, s.body_span, s.body[i])) break;
        }
        if (i < s.body_count) {
            sprintf_s(s.why, "found, but layout check %zu failed (the struct moved)", i);
            continue;
        }
        s.addr = hit.address;
        sprintf_s(s.why, "+0x%llX, %llu ms", (unsigned long long)(hit.address - (uintptr_t)exe),
                  (unsigned long long)(GetTickCount64() - t0));
    }
    g_scan_done.store(true, std::memory_order_release);
}

// ---- WATCHDOG AND SUMMARY -----------------------------------------------------------------------
// ~2 s per tick (the config poll): 30 ticks = a minute of gameplay with the lane on.
addrcascade::HookWatchdog g_wd[LANE_COUNT] = {addrcascade::HookWatchdog{30}, addrcascade::HookWatchdog{30},
                                              addrcascade::HookWatchdog{30}};
bool     g_wd_said[LANE_COUNT] = {};
bool     g_ever_called[LANE_COUNT] = {};   // the watchdog wants a latch, not a per-tick flag
uint32_t g_summary_ticks = 0;

}  // namespace

void headcull_note_view(float eye_x, float eye_y, float eye_z, float yaw_deg, float pitch_deg, float roll_deg) {
    if (!g_any_on.load(std::memory_order_relaxed)) return;
    if (!std::isfinite(eye_x) || !std::isfinite(eye_y) || !std::isfinite(eye_z) ||
        !std::isfinite(yaw_deg) || !std::isfinite(pitch_deg) || !std::isfinite(roll_deg)) return;

    constexpr double kDeg = 3.14159265358979323846 / 180.0;
    const double cp = std::cos(pitch_deg * kDeg), sp = std::sin(pitch_deg * kDeg);
    const double cy = std::cos(yaw_deg * kDeg),   sy = std::sin(yaw_deg * kDeg);
    const double cr = std::cos(roll_deg * kDeg),  sr = std::sin(roll_deg * kDeg);
    // FRotationMatrix rows: X forward, Y right, Z up.
    const double F[3] = {cp * cy, cp * sy, sp};
    const double R[3] = {sr * sp * cy - cr * sy, sr * sp * sy + cr * cy, -sr * cp};
    const double U[3] = {-(cr * sp * cy + sr * sy), cy * sr - cr * sp * sy, cr * cp};

    const double h  = (double)g_half_deg.load(std::memory_order_relaxed) * kDeg;
    const double ch = std::cos(h), sh = std::sin(h);
    // Half a REAL metre behind the eye, in world units at the player's world scale.
    const double back = 0.5 * (double)uevr_cm_per_metre_cached();
    const double A[3] = {eye_x - F[0] * back, eye_y - F[1] * back, eye_z - F[2] * back};

    HeadView v{};
    const double* side_axis[4] = {R, R, U, U};
    const double  side_sign[4] = {1.0, -1.0, 1.0, -1.0};
    for (int i = 0; i < 4; ++i) {
        const double* a = side_axis[i];
        const double nx = side_sign[i] * a[0] * ch - F[0] * sh;
        const double ny = side_sign[i] * a[1] * ch - F[1] * sh;
        const double nz = side_sign[i] * a[2] * ch - F[2] * sh;
        v.side[i] = Plane{nx, ny, nz, nx * A[0] + ny * A[1] + nz * A[2]};
    }
    v.eye[0] = eye_x; v.eye[1] = eye_y; v.eye[2] = eye_z;
    v.fwd[0] = F[0];  v.fwd[1] = F[1];  v.fwd[2] = F[2];
    v.stamp_ms = GetTickCount64();

    const uint32_t s = g_hv_seq.load(std::memory_order_relaxed);
    g_hv_seq.store(s + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    std::memcpy(&g_hv, &v, sizeof(HeadView));
    g_hv_seq.store(s + 2, std::memory_order_release);
}

void headcull_tick(bool in_gameplay) {
    if (g_shut.load(std::memory_order_relaxed)) return;
    g_half_deg.store(0.5f * g_cfg.head_cull_fov, std::memory_order_relaxed);

    const bool want[LANE_COUNT] = {g_cfg.head_cull && g_cfg.head_cull_obj, g_cfg.head_cull && g_cfg.head_cull_fx,
                                   g_cfg.head_cull && g_cfg.head_cull_nia};
    const bool any_want = want[0] || want[1] || want[2];

    if (any_want && !g_scan_started.exchange(true)) {
        g_scan_thread = CreateThread(nullptr, 0, scan_thread_main, nullptr, 0, nullptr);
        if (g_scan_thread == nullptr) {
            scan_all();   // no thread: one hitch now rather than no fix
        }
        API::get()->log_info("[Halo-CampE-UEVR] HEADCULL: looking up the culling functions (background thread)");
    }

    bool any_on = false;
    if (g_scan_done.load(std::memory_order_acquire)) {
        for (int i = 0; i < LANE_COUNT; ++i) {
            Site& s = g_sites[i];
            if (want[i] && s.hook_id < 0 && s.addr != 0) {
                const int id = API::get()->param()->functions->register_inline_hook((void*)s.addr, s.detour, s.original);
                if (id >= 0 && *s.original != nullptr) {
                    s.hook_id = id;
                    API::get()->log_info("[Halo-CampE-UEVR] HEADCULL: %s culling now follows the head (%s)", s.name, s.why);
                } else {
                    s.addr = 0;      // never retried
                    s.said = true;   // and not reported again below
                    API::get()->log_info("[Halo-CampE-UEVR] HEADCULL: %s hook FAILED (id=%d); that culling stays on the aim",
                                         s.name, id);
                }
            } else if (want[i] && s.addr == 0 && !s.said) {
                s.said = true;
                API::get()->log_info("[Halo-CampE-UEVR] HEADCULL: %s culling NOT changed -- %s; it stays on the aim camera",
                                     s.name, s.why[0] != '\0' ? s.why : "lookup failed");
            }
            const bool on = want[i] && s.hook_id >= 0;
            const bool was = s.on->exchange(on, std::memory_order_relaxed);
            if (was != on && s.hook_id >= 0) {
                API::get()->log_info("[Halo-CampE-UEVR] HEADCULL: %s lane %s", s.name,
                                     on ? "ON (head frustum)" : "off (game camera, stock)");
            }
            any_on |= on;

            // INSTALLED IS NOT RUNNING: a lane that is on through a minute of gameplay and never
            // called means the signature found the wrong function. Said once; the lane stays as is.
            g_ever_called[i] |= s.calls->exchange(0, std::memory_order_relaxed) != 0;
            if (s.hook_id >= 0 && !g_wd_said[i] && g_wd[i].tick(in_gameplay && on, g_ever_called[i])) {
                g_wd_said[i] = true;
                API::get()->log_info("[Halo-CampE-UEVR] HEADCULL: %s hook installed but NEVER CALLED after ~%u s of "
                                     "gameplay -- the lookup found the wrong function on this build",
                                     s.name, g_wd[i].counted() * 2);
            }
        }
    }
    g_any_on.store(any_on, std::memory_order_relaxed);

    if (g_cfg.head_cull_log && any_on && ++g_summary_ticks >= 5) {
        g_summary_ticks = 0;
        API::get()->log_info("[Halo-CampE-UEVR] HEADCULL: last ~10 s: objects rescued %u, effect views %u, "
                             "niagara views %u, calls without a fresh head view %u",
                             g_obj_rescued.exchange(0), g_fx_written.exchange(0), g_nia_written.exchange(0),
                             g_no_head.exchange(0));
    }
}

bool headcull_niagara_follows_head() {
    return !g_shut.load(std::memory_order_relaxed) && g_sites[LANE_NIA].hook_id >= 0 &&
           g_nia_on.load(std::memory_order_relaxed) && g_nia_wrote_ever.load(std::memory_order_relaxed) &&
           !g_wd_said[LANE_NIA];
}

void headcull_shutdown() {
    if (g_shut.exchange(true)) return;
    g_any_on.store(false, std::memory_order_relaxed);
    for (Site& s : g_sites) s.on->store(false, std::memory_order_relaxed);
    if (g_scan_thread != nullptr) {
        // A scan is ~150 ms per site and g_shut stops it between sites; 10 s is a machine in trouble.
        if (WaitForSingleObject(g_scan_thread, 10000) != WAIT_OBJECT_0) {
            API::get()->log_info("[Halo-CampE-UEVR] HEADCULL: the lookup thread did not finish within 10 s of teardown");
        }
        CloseHandle(g_scan_thread);
        g_scan_thread = nullptr;
    }
    // Let detours already inside the game's functions return before their trampolines are freed. The
    // lanes are off, so a detour now only passes through. Bounded: a thread that entered a detour but has
    // not yet counted itself is the window this cannot close.
    for (int waited_ms = 0; g_inflight.load(std::memory_order_acquire) != 0 && waited_ms < 500; ++waited_ms) {
        Sleep(1);
    }
    if (g_inflight.load(std::memory_order_acquire) != 0) {
        API::get()->log_info("[Halo-CampE-UEVR] HEADCULL: %d detour call(s) still running after 500 ms; removing the hooks anyway",
                             g_inflight.load());
    }
    for (Site& s : g_sites) {
        if (s.hook_id >= 0) {
            API::get()->param()->functions->unregister_inline_hook(s.hook_id);
            s.hook_id = -1;
        }
    }
}

}  // namespace halo
