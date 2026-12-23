// XrLayerBridge -- see XrLayerBridge.hpp for what this is and why it is so small.

#include "XrLayerBridge.hpp"

#include "uevr/API.hpp"

#include <windows.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>

using namespace uevr;

namespace halo {
namespace {

constexpr const char* TAG = "[XRBRIDGE]";

void logf(const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(buf, sizeof(buf), _TRUNCATE, fmt, ap);
    va_end(ap);
    API::get()->log_info("%s %s", TAG, buf);
}

// -1 not probed, 0 absent/refused, 1 available.
std::atomic<int> g_state{-1};
const HaloVrLayerApi* g_api = nullptr;
char g_status[640] = "not probed";

// GetModuleHandleW, NOT LoadLibraryW, and that distinction is the whole safety argument.
//
// If the OpenXR loader put the layer in this process, the module is already mapped and this finds
// it. If it did not, the layer is NOT SUPPOSED TO BE HERE and loading it ourselves would create
// exactly the thing the layer is designed to avoid: a DLL wrapping nothing, outside the loader's
// chain, with no instance to attach to. A LoadLibrary here would also succeed on any file that
// happened to sit on the search path under that name.
//
// So: present means the loader loaded it. Absent means the loader did not -- the XRLAYER line from
// enable_api_layer_for_this_process() says whether we asked it to -- and the correct response is to
// carry on without it.
void probe() {
    HMODULE m = GetModuleHandleW(HALOVR_LAYER_MODULE_W);
    if (m == nullptr) {
        _snprintf_s(g_status, sizeof(g_status), _TRUNCATE,
                    "layer NOT loaded in this process (%ls). The mod asks the OpenXR loader for it at "
                    "startup (see the XRLAYER line); if that line says it was enabled, the loader "
                    "declined it -- usually the OpenVR runtime, or the game running as administrator. "
                    "The compositor reticule is unavailable; the in-scene one is unaffected.",
                    HALOVR_LAYER_MODULE_W);
        logf("%s", g_status);
        g_state.store(0, std::memory_order_release);
        return;
    }

    auto get_api = (PFN_halovr_layer_get_api)GetProcAddress(m, HALOVR_LAYER_GET_API_SYM);
    if (get_api == nullptr) {
        // A module by that name without our export is not our layer, or is one so old it predates
        // the bridge. Either way the only safe move is to leave it alone.
        _snprintf_s(g_status, sizeof(g_status), _TRUNCATE,
                    "a module named %ls is loaded but does not export %s -- not our layer, or a "
                    "build that predates this bridge. Ignoring it.",
                    HALOVR_LAYER_MODULE_W, HALOVR_LAYER_GET_API_SYM);
        logf("%s", g_status);
        g_state.store(0, std::memory_order_release);
        return;
    }

    const HaloVrLayerApi* api = get_api(HALOVR_LAYER_ABI_VERSION);
    if (api == nullptr) {
        // THE VERSION-SKEW CASE. Since the plugin enables the layer from its own profile folder at
        // load, plugin and layer normally come from the same install. The case that remains is a
        // hand registration left over from v0.4.0-v0.4.2, whose registry entry can still point at an
        // older unpacked copy -- and that lands exactly here. It is a clean null and a log line
        // rather than a call into a struct whose fields have moved, which is the failure CLAUDE.md
        // records for LuaVR: "a garbage-pointer call with no dump".
        //
        // It also covers the gated case: the layer refuses when the host process is not the game.
        _snprintf_s(g_status, sizeof(g_status), _TRUNCATE,
                    "the layer is loaded but REFUSED ABI version %u. Either it is an older build "
                    "than this plugin (a leftover hand registration from v0.4.0-v0.4.2: run "
                    "apilayer\\Unregister-XrApiLayer.ps1 -All), "
                    "or it gated itself off for this process. Carrying on without it.",
                    (unsigned)HALOVR_LAYER_ABI_VERSION);
        logf("%s", g_status);
        g_state.store(0, std::memory_order_release);
        return;
    }

    // The layer agreed the version. Now check the SIZE, which is the other half of the contract --
    // but the floor is what ABI 1 SHIPPED WITH, not sizeof() of the header this plugin was built
    // against. Fields appended since are each size-checked at their own call site, so a layer
    // that ends before them is "cannot make that call", not "unsafe to touch". This used to
    // demand the full sizeof and REFUSE: on 2026-09-08 21:41 a plugin expecting 88 bytes met a
    // same-version 80-byte layer (the layer had not been redeployed with it), refused it whole,
    // and the cutscene fix silently never engaged while the log said "REFUSING" every two
    // seconds. Below the v1 floor the struct really is foreign, and that is still a refusal.
    if (api->struct_size < HALOVR_LAYER_ABI_V1_SIZE) {
        _snprintf_s(g_status, sizeof(g_status), _TRUNCATE,
                    "REFUSING the layer: it reports ABI %u but a struct of %u bytes, smaller than "
                    "the %u bytes ABI %u shipped with. Same version, different header -- one of the "
                    "two was built against a stale XrLayerAbi.h.",
                    (unsigned)api->abi_version, (unsigned)api->struct_size,
                    (unsigned)HALOVR_LAYER_ABI_V1_SIZE, (unsigned)HALOVR_LAYER_ABI_VERSION);
        logf("%s", g_status);
        g_state.store(0, std::memory_order_release);
        return;
    }

    g_api = api;
    if (api->struct_size < sizeof(HaloVrLayerApi)) {
        // Older than this plugin: everything v1 works, the appended calls report "cannot" at
        // their call sites. Say so ONCE here, with the remedy, so a player's log explains why the
        // cutscene picture still doubles when the reticule is fine.
        _snprintf_s(g_status, sizeof(g_status), _TRUNCATE,
                    "layer AVAILABLE but OLDER than this plugin (%u of %u bytes) -- %s. Reticule OK; "
                    "the appended calls (cutscene mono / screen) are unavailable until the layer in "
                    "the profile's apilayer folder is updated alongside halo_vr.dll.",
                    (unsigned)api->struct_size, (unsigned)sizeof(HaloVrLayerApi),
                    api->build_stamp != nullptr ? api->build_stamp : "(no stamp)");
    } else {
        _snprintf_s(g_status, sizeof(g_status), _TRUNCATE,
                    "layer AVAILABLE -- %s", api->build_stamp != nullptr ? api->build_stamp : "(no stamp)");
    }
    logf("%s", g_status);
    // Say it once, plainly, because the next person to read a log will want the distinction spelled
    // out rather than inferred.
    logf("attachment tier = ApiLayer. This is the SHIPPING route: no PDB, no signature, no hook. "
         "Present does not mean presenting -- watch frames_seen/layers_appended.");
    g_state.store(1, std::memory_order_release);
}

}   // namespace

bool xrbridge_available() {
    int s = g_state.load(std::memory_order_acquire);
    if (s < 0) {
        probe();
        s = g_state.load(std::memory_order_acquire);
    }
    return s == 1;
}

const HaloVrLayerApi* xrbridge_api() {
    return xrbridge_available() ? g_api : nullptr;
}

bool xrbridge_set_projection_mono(int mode) {
    const HaloVrLayerApi* api = xrbridge_api();
    if (api == nullptr) return false;
    // THE SIZE CHECK IS THE WHOLE POINT OF THIS WRAPPER. set_projection_mono was appended after ABI
    // 1 shipped, so an older layer negotiates the same version with a struct that ENDS before this
    // slot; reading it there is reading past the layer's data. A same-version, smaller struct is
    // "the call does not exist", not an error.
    constexpr size_t kNeed = offsetof(HaloVrLayerApi, set_projection_mono)
                           + sizeof(((HaloVrLayerApi*)nullptr)->set_projection_mono);
    if (api->struct_size < kNeed || api->set_projection_mono == nullptr) return false;
    return api->set_projection_mono(mode) == 1;
}

bool xrbridge_set_mono_screen(float meters, float size) {
    const HaloVrLayerApi* api = xrbridge_api();
    if (api == nullptr) return false;
    // Second append after ABI 1; a layer built between the two appends has set_projection_mono
    // but ENDS before this slot. Same check, same meaning: absent is "cannot", not an error.
    constexpr size_t kNeed = offsetof(HaloVrLayerApi, set_mono_screen)
                           + sizeof(((HaloVrLayerApi*)nullptr)->set_mono_screen);
    if (api->struct_size < kNeed || api->set_mono_screen == nullptr) return false;
    return api->set_mono_screen(meters, size) == 1;
}

bool xrbridge_set_mono_place(float up_m, float pitch_rad) {
    const HaloVrLayerApi* api = xrbridge_api();
    if (api == nullptr) return false;
    // Third append; a layer built before it ENDS at set_mono_screen. Same size check, same
    // meaning -- absent is "cannot" (older layer: the quad keeps its default placement), not error.
    constexpr size_t kNeed = offsetof(HaloVrLayerApi, set_mono_place)
                           + sizeof(((HaloVrLayerApi*)nullptr)->set_mono_place);
    if (api->struct_size < kNeed || api->set_mono_place == nullptr) return false;
    return api->set_mono_place(up_m, pitch_rad) == 1;
}

bool xrbridge_swapchain_info(XrSwapchain swapchain, uint32_t* width, uint32_t* height, uint64_t* seq,
                             uint64_t* mark) {
    const HaloVrLayerApi* api = xrbridge_api();
    if (api == nullptr) return false;
    // Fourth append. A layer built before it ends at set_mono_place: false, and the caller keeps view 0.
    constexpr size_t kNeed = offsetof(HaloVrLayerApi, swapchain_info)
                           + sizeof(((HaloVrLayerApi*)nullptr)->swapchain_info);
    if (api->struct_size < kNeed || api->swapchain_info == nullptr) return false;
    return api->swapchain_info(swapchain, width, height, seq, mark) == 1;
}

XrSpace xrbridge_hand_space(uint32_t hand, uint32_t kind) {
    const HaloVrLayerApi* api = xrbridge_api();
    if (api == nullptr) return XR_NULL_HANDLE;
    // Fifth append. A layer built before it ends at swapchain_info: no space, and the quads stay where they are.
    constexpr size_t kNeed = offsetof(HaloVrLayerApi, hand_space)
                           + sizeof(((HaloVrLayerApi*)nullptr)->hand_space);
    if (api->struct_size < kNeed || api->hand_space == nullptr) return XR_NULL_HANDLE;
    return api->hand_space(hand, kind);
}

uint32_t xrbridge_issue_flags() {
    const HaloVrLayerApi* api = xrbridge_api();
    if (api == nullptr) return 0;
    // Sixth append. A layer built before it ends at hand_space: no flags, so no warning box.
    constexpr size_t kNeed = offsetof(HaloVrLayerApi, issue_flags)
                           + sizeof(((HaloVrLayerApi*)nullptr)->issue_flags);
    if (api->struct_size < kNeed || api->issue_flags == nullptr) return 0;
    return api->issue_flags();
}

bool xrbridge_set_vd_fix_drop(bool on) {
    const HaloVrLayerApi* api = xrbridge_api();
    if (api == nullptr) return false;
    // Seventh append. A layer built before it ends at issue_flags and never drops the fix.
    constexpr size_t kNeed = offsetof(HaloVrLayerApi, set_vd_fix_drop)
                           + sizeof(((HaloVrLayerApi*)nullptr)->set_vd_fix_drop);
    if (api->struct_size < kNeed || api->set_vd_fix_drop == nullptr) return false;
    return api->set_vd_fix_drop(on ? 1 : 0) == 1;
}

bool xrbridge_set_mono_stay(bool on) {
    const HaloVrLayerApi* api = xrbridge_api();
    if (api == nullptr) return false;
    // Eighth append. A layer built before it ends at set_vd_fix_drop: its screen follows the head.
    constexpr size_t kNeed = offsetof(HaloVrLayerApi, set_mono_stay)
                           + sizeof(((HaloVrLayerApi*)nullptr)->set_mono_stay);
    if (api->struct_size < kNeed || api->set_mono_stay == nullptr) return false;
    return api->set_mono_stay(on ? 1 : 0) == 1;
}

XrViewFadeAnswer xrbridge_set_view_fade(int arm_frames, int sample, float lap_m) {
    const HaloVrLayerApi* api = xrbridge_api();
    if (api == nullptr) return XrViewFadeAnswer::Absent;
    // Ninth append. A layer built before it ends at set_mono_stay: fades stay on the game's own picture.
    constexpr size_t kNeed = offsetof(HaloVrLayerApi, set_view_fade)
                           + sizeof(((HaloVrLayerApi*)nullptr)->set_view_fade);
    if (api->struct_size < kNeed || api->set_view_fade == nullptr) return XrViewFadeAnswer::Absent;
    const int r = api->set_view_fade(arm_frames, sample, lap_m);
    return r == 1 ? XrViewFadeAnswer::Ok : (r < 0 ? XrViewFadeAnswer::Refused : XrViewFadeAnswer::Absent);
}

XrHudSplitAnswer xrbridge_set_hud_split(int arm_frames, float top, float bottom, float top_border, float bottom_border,
                                        int flags) {
    const HaloVrLayerApi* api = xrbridge_api();
    if (api == nullptr) return XrHudSplitAnswer::Absent;
    // Tenth append. A layer built before it ends at set_view_fade: the HUD stays in one piece.
    constexpr size_t kNeed = offsetof(HaloVrLayerApi, set_hud_split)
                           + sizeof(((HaloVrLayerApi*)nullptr)->set_hud_split);
    if (api->struct_size < kNeed || api->set_hud_split == nullptr) return XrHudSplitAnswer::Absent;
    const int r = api->set_hud_split(arm_frames, top, bottom, top_border, bottom_border, flags);
    return r == 1 ? XrHudSplitAnswer::Ok : (r < 0 ? XrHudSplitAnswer::Refused : XrHudSplitAnswer::Absent);
}

const char* xrbridge_status() {
    if (g_state.load(std::memory_order_acquire) < 0) return "not probed";
    if (g_api != nullptr && g_api->status != nullptr) {
        // Prefer the LAYER's own line when we have one: it carries the live counters, and a counter
        // read from the thing doing the work beats one relayed by the thing asking for it.
        return g_api->status();
    }
    return g_status;
}

}   // namespace halo
