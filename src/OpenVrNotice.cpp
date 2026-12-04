// OPENVR IS UNSUPPORTED -- doctrine in OpenVrNotice.hpp.

#include "uevr/API.hpp"
#include "OpenVrNotice.hpp"
#include "MotionAimControl.hpp"   // g_frontend_active: the game's main menu is up
#include "XrTextRaster.hpp"

#include <Windows.h>
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "thirdparty/openvr.h"

using uevr::API;

namespace halo {

namespace {

typedef void* (__cdecl* Fn_GetGenericInterface)(const char*, vr::EVRInitError*);

enum class State { Unknown, NotOpenVr, Pending, Ready, Failed };

State g_state = State::Unknown;
vr::IVROverlay* g_overlay = nullptr;
vr::VROverlayHandle_t g_handle = vr::k_ulOverlayHandleInvalid;
bool g_shown = false;
uint32_t g_place_countdown = 0;

constexpr int kPanelW = 1024;
constexpr int kPanelH = 288;
constexpr float kPanelAspect = (float)kPanelH / (float)kPanelW;

const char* kText =
    "# OpenVR is not supported\n"
    "This mod needs UEVR's **OpenXR** runtime. On OpenVR the Aim Frame, the crisp reticle and the "
    "waypoint markers are missing.\n"
    "\n"
    "Close the game, choose **OpenXR** in UEVR's injector, and inject again.";

void fail(const char* why) {
    g_state = State::Failed;
    API::get()->log_error("[Halo-CampE-UEVR] OPENVR NOTICE: cannot show the in-headset notice: %s", why);
}

bool init_overlay() {
    HMODULE mod = GetModuleHandleW(L"openvr_api.dll");
    if (mod == nullptr) { fail("openvr_api.dll is not loaded"); return false; }
    auto getiface = (Fn_GetGenericInterface)GetProcAddress(mod, "VR_GetGenericInterface");
    if (getiface == nullptr) { fail("VR_GetGenericInterface missing"); return false; }

    vr::EVRInitError err = vr::VRInitError_None;
    g_overlay = (vr::IVROverlay*)getiface(vr::IVROverlay_Version, &err);
    if (g_overlay == nullptr || err != vr::VRInitError_None) { fail("IVROverlay unavailable"); return false; }

    if (g_overlay->CreateOverlay("halo_vr.openvr_unsupported", "Halo VR: OpenVR is not supported", &g_handle)
            != vr::VROverlayError_None || g_handle == vr::k_ulOverlayHandleInvalid) {
        fail("CreateOverlay failed");
        return false;
    }

    std::vector<uint8_t> pixels;
    xrtextraster::Style style;
    style.bg = 0.85f;
    if (!xrtextraster::rasterise(kText, kPanelW, kPanelH, false, style, pixels) ||
        pixels.size() < (size_t)kPanelW * kPanelH * 4) {
        fail("could not draw the panel text");
        return false;
    }
    g_overlay->SetOverlayFlag(g_handle, vr::VROverlayFlags_IsPremultiplied, true);
    if (g_overlay->SetOverlayRaw(g_handle, pixels.data(), kPanelW, kPanelH, 4) != vr::VROverlayError_None) {
        fail("SetOverlayRaw failed");
        return false;
    }
    g_overlay->SetOverlaySortOrder(g_handle, 1);   // above UEVR's screen where the two might touch
    g_state = State::Ready;
    return true;
}

// Under UEVR's virtual screen (its "Slate" overlay), same orientation, a small gap below. Falls back to
// head-relative, low and ahead, when the screen overlay is not there.
void place() {
    vr::VROverlayHandle_t slate = vr::k_ulOverlayHandleInvalid;
    vr::HmdMatrix34_t m{};
    vr::ETrackingUniverseOrigin origin = vr::TrackingUniverseStanding;
    float slate_w = 0.0f;
    uint32_t tex_w = 0, tex_h = 0;
    if (g_overlay->FindOverlay("Slate", &slate) == vr::VROverlayError_None &&
        slate != vr::k_ulOverlayHandleInvalid &&
        g_overlay->GetOverlayTransformAbsolute(slate, &origin, &m) == vr::VROverlayError_None &&
        g_overlay->GetOverlayWidthInMeters(slate, &slate_w) == vr::VROverlayError_None && slate_w > 0.05f) {
        float slate_h = slate_w * 9.0f / 16.0f;
        if (g_overlay->GetOverlayTextureSize(slate, &tex_w, &tex_h) == vr::VROverlayError_None && tex_w > 0 && tex_h > 0) {
            slate_h = slate_w * (float)tex_h / (float)tex_w;
        }
        const float panel_w = slate_w * 0.7f;
        const float panel_h = panel_w * kPanelAspect;
        const float down = slate_h * 0.5f + panel_h * 0.5f + slate_w * 0.03f;
        // Column 1 of the rotation is the overlay's up axis.
        m.m[0][3] -= m.m[0][1] * down;
        m.m[1][3] -= m.m[1][1] * down;
        m.m[2][3] -= m.m[2][1] * down;
        g_overlay->SetOverlayTransformAbsolute(g_handle, origin, &m);
        g_overlay->SetOverlayWidthInMeters(g_handle, panel_w);
        return;
    }
    vr::HmdMatrix34_t h{};
    h.m[0][0] = 1.0f; h.m[1][1] = 1.0f; h.m[2][2] = 1.0f;
    h.m[1][3] = -0.45f;
    h.m[2][3] = -1.6f;   // OpenVR: -Z is forward
    g_overlay->SetOverlayTransformTrackedDeviceRelative(g_handle, vr::k_unTrackedDeviceIndex_Hmd, &h);
    g_overlay->SetOverlayWidthInMeters(g_handle, 1.2f);
}

void hide() {
    if (!g_shown) return;
    g_shown = false;
    if (g_state == State::Ready) g_overlay->HideOverlay(g_handle);
}

} // namespace

void openvr_notice_tick() {
    if (g_state == State::NotOpenVr || g_state == State::Failed) return;

    if (g_state == State::Unknown) {
        if (!API::VR::is_runtime_ready()) return;
        if (!API::VR::is_openvr()) { g_state = State::NotOpenVr; return; }
        g_state = State::Pending;
        API::get()->log_error("[Halo-CampE-UEVR] OPENVR IS NOT SUPPORTED. UEVR is running the OpenVR runtime; this "
                              "mod needs OpenXR. The Aim Frame, the crisp reticle, the waypoint markers and the text "
                              "panel draw on the OpenXR layer and are missing. Close the game, choose OpenXR in "
                              "UEVR's injector, and inject again.");
    }

    const bool want = g_frontend_active.load(std::memory_order_relaxed);
    if (!want) { hide(); return; }

    if (g_state == State::Pending && !init_overlay()) return;

    // Re-placed about once a second: UEVR moves its screen when the player recentres or changes its settings.
    if (!g_shown || g_place_countdown == 0) {
        place();
        g_place_countdown = 30;
    } else {
        --g_place_countdown;
    }
    if (!g_shown) {
        g_overlay->ShowOverlay(g_handle);
        g_shown = true;
    }
}

} // namespace halo
