#include "features/cameraoffset/CameraOffset.hpp"

#include "Config.hpp"
#include "uevr/API.hpp"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace halo {

using API = uevr::API;

namespace {

constexpr const char* kTag = "[Halo-CampE-UEVR] CAMERAOFFSET:";
constexpr const char* kKeys[3] = { "VR_CameraForwardOffset", "VR_CameraRightOffset", "VR_CameraUpOffset" };

// The values only change through UEVR's menu, its shortcuts or a config load, so an occasional look is enough.
constexpr uint32_t kPeriodTicks = 32;   // ~1 s
constexpr float    kZero = 0.0005f;     // UE cm

bool cameraoffset_parse_key(const char* key, const char* val, double v) {
    (void)val;
    if (_stricmp(key, "cameraoffset") == 0) { g_cfg.camera_offset = v != 0.0 ? 1 : 0; return true; }
    return false;
}

void cameraoffset_tick() {
    static uint32_t s_wait = 0;     // ticks until the next look; 0 = look now
    static bool s_said = false;     // corrected at the last look too: a stick still held, already logged
    if (!g_cfg.enabled || g_cfg.camera_offset != 0) { s_wait = 0; s_said = false; return; }
    if (s_wait > 0) { --s_wait; return; }
    s_wait = kPeriodTicks;
    auto* p = API::get()->param();
    if (p == nullptr || p->vr == nullptr || p->vr->get_mod_value == nullptr || p->vr->set_mod_value == nullptr) return;

    float was[3]{};
    bool moved = false;
    for (int i = 0; i < 3; ++i) {
        char text[32]{};
        p->vr->get_mod_value(kKeys[i], text, sizeof(text));
        was[i] = std::strtof(text, nullptr);   // a UEVR without the setting answers nothing: zero
        if (std::fabs(was[i]) <= kZero) { was[i] = 0.0f; continue; }
        // UEVR's own setting, so its next save writes the zero to config.txt as well.
        p->vr->set_mod_value(kKeys[i], "0.000000");
        moved = true;
    }
    if (moved && !s_said)
        API::get()->log_info("%s UEVR's camera offset was forward %.2f, right %.2f, up %.2f cm -- set back to zero "
                             "(it pulls the view away from your hands and body; cameraoffset=1 allows it)",
                             kTag, was[0], was[1], was[2]);
    s_said = moved;
}

} // namespace

constinit const FeatureHooks kCameraOffsetHooks{
    .key            = "cameraoffset",
    .parse_key      = &cameraoffset_parse_key,
    .game_tick_late = &cameraoffset_tick,
    .services       = 0,
};

} // namespace halo
