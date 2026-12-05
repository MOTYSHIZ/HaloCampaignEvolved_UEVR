// How and why: FrameView.hpp.
#include "FrameView.hpp"
#include "DevTools.hpp"

#include <Windows.h>

#include <atomic>

namespace halo {
namespace {

// The backend's C ABI (its src/FrameViewExports.hpp). struct_size first, filled by the caller; the
// backend refuses a smaller struct, so the struct may only ever grow at the end.
struct UEVRX_FrameView {
    uint32_t struct_size;
    uint32_t frame;
    int32_t  mono;
    float    zoom_tan_half_h;
    uint32_t tag;
    int32_t  valid;
};
using VersionFn   = uint32_t (*)();
using RequestFn   = int32_t (*)(int32_t, float, uint32_t);
using GetFn       = int32_t (*)(UEVRX_FrameView*);

std::atomic<int> s_state{0};   // 0 unresolved, 1 available, 2 absent
// The exports existing is not enough: the backend latches the view in its UGameViewportClient::Draw
// hook, and that hook can fail to install on a build it cannot read. Then nothing is ever latched, and
// a plugin that had already left the old route would raise the frame over an unzoomed picture. So the
// route counts as available only once one latched frame has been seen.
std::atomic<bool> s_latch_seen{false};
RequestFn s_request = nullptr;
GetFn     s_setup = nullptr;
GetFn     s_presented = nullptr;

bool resolve() {
    const int st = s_state.load(std::memory_order_acquire);
    if (st != 0) return st == 1;
    // UEVR's backend stays loaded for the life of the process, and this plugin is loaded BY it, so
    // the handle and the addresses taken from it stay valid as long as this code can run.
    HMODULE backend = GetModuleHandleW(L"UEVRBackend.dll");
    VersionFn version = backend ? reinterpret_cast<VersionFn>(GetProcAddress(backend, "uevrx_frame_view_version")) : nullptr;
    RequestFn request = backend ? reinterpret_cast<RequestFn>(GetProcAddress(backend, "uevrx_request_frame_view")) : nullptr;
    GetFn     setup = backend ? reinterpret_cast<GetFn>(GetProcAddress(backend, "uevrx_get_setup_frame_view")) : nullptr;
    GetFn     presented = backend ? reinterpret_cast<GetFn>(GetProcAddress(backend, "uevrx_get_presented_frame_view")) : nullptr;
    const bool ok = version != nullptr && request != nullptr && setup != nullptr && presented != nullptr &&
                    version() >= 1;
    if (ok) {
        s_request = request;
        s_setup = setup;
        s_presented = presented;
    }
    // Several threads may race here; they all compute the same answer, and the pointers are written
    // before the state that publishes them.
    s_state.store(ok ? 1 : 2, std::memory_order_release);
    return ok;
}

bool get(GetFn fn, FrameViewInfo* out) {
    UEVRX_FrameView v{};
    v.struct_size = sizeof(v);
    if (fn == nullptr || fn(&v) == 0 || v.valid == 0) return false;
    out->frame = v.frame;
    out->mono = v.mono != 0;
    out->zoom_tan_half_h = v.zoom_tan_half_h;
    out->tag = v.tag;
    return true;
}

} // namespace

bool frameview_available() { return resolve() && s_latch_seen.load(std::memory_order_acquire); }
bool frameview_exports_present() { return resolve(); }

bool frameview_request(int mono, float zoom_tan_half_h, uint32_t tag) {
    if (!resolve()) return false;
    return s_request(mono, zoom_tan_half_h, tag) != 0;
}

bool frameview_setup(FrameViewInfo* out) {
    if (!resolve() || !get(s_setup, out)) return false;
    if (!s_latch_seen.load(std::memory_order_relaxed)) s_latch_seen.store(true, std::memory_order_release);
    return true;
}

bool frameview_presented(FrameViewInfo* out) {
    return resolve() && get(s_presented, out);
}

#if HALO_VR_DEV
namespace {
// frame << 8 | count, one writer (the game thread), read by the submit. 32 frames is far more than the
// distance between a frame's draw and its present.
constexpr uint32_t kViewRing = 32;
std::atomic<uint64_t> s_views[kViewRing]{};
} // namespace

void frameview_dev_note_view(uint32_t frame) {
    std::atomic<uint64_t>& e = s_views[frame % kViewRing];
    const uint64_t was = e.load(std::memory_order_relaxed);
    const uint32_t n = ((uint32_t)(was >> 8) == frame) ? (uint32_t)(was & 0xFFu) + 1u : 1u;
    e.store(((uint64_t)frame << 8) | (n > 255u ? 255u : n), std::memory_order_release);
}

int frameview_dev_views_of(uint32_t frame) {
    const uint64_t v = s_views[frame % kViewRing].load(std::memory_order_acquire);
    return ((uint32_t)(v >> 8) == frame) ? (int)(v & 0xFFu) : -1;
}
#else
void frameview_dev_note_view(uint32_t) {}
int frameview_dev_views_of(uint32_t) { return -1; }
#endif

} // namespace halo
