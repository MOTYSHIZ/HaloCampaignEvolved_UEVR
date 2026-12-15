#include "LumenSoftware.hpp"

#include "Config.hpp"
#include "uevr/API.hpp"

using namespace uevr;

namespace halo {

// Measured 2026-12-13 (RTX 4090, 2368 x 2536 per eye, one indoor spot, the GPU's frame time): 20 to 23
// percent less graphics work in Native Stereo, AFW and Mono alike. The cost is colour: bounced light
// comes out cooler and a little darker.
//
// ONLY THE MASTER SWITCH. Setting r.Lumen.Reflections.HardwareRayTracing 0 alone, with the rest of
// Lumen on hardware, crashed the game in the same test; the master switch was flipped dozens of times
// live without one.
//
// WHY ON CHANGE AND NEVER ON A TIMER. The variable's change callback builds an
// FGlobalComponentRecreateRenderStateContext, so each write re-registers every primitive with the
// renderer. Re-applying an unchanged value would hitch every time. Nothing re-applies it after a level
// load either, and nothing needs to: no quality tier in the game's PCQuality definitions sets this
// variable, so neither the game's graphics menu nor a level load writes over it.
//
// WRITE ONLY. Console-variable reads through the plugin API return garbage on this build (see
// AimFrame.cpp frame_mono_prepare), so "off" cannot restore a value read at startup. The game's own
// value is 1 (DefaultEngine.ini: r.Lumen.HardwareRayTracing=True), and on a card without ray-tracing
// hardware the engine ignores 1 and uses software anyway, so 1 is a safe value to put back.
void lumen_software_tick() {
    static int  s_applied = 0;       // what this session last wrote: 0 = never touched / game's value
    static bool s_said_missing = false;
    const int want = g_cfg.lumen_software ? 1 : 0;
    if (want == s_applied) return;

    auto* cm = API::get()->get_console_manager();
    if (cm == nullptr) return;   // engine not up yet: try again next poll
    auto* var = cm->find_variable(L"r.Lumen.HardwareRayTracing");
    if (var == nullptr) {
        if (!s_said_missing) {
            s_said_missing = true;
            API::get()->log_info("[Halo-CampE-UEVR] LUMENSW: r.Lumen.HardwareRayTracing not found on this build; "
                                 "lumensoftware does nothing");
        }
        s_applied = want;   // never retry a missing variable every poll
        return;
    }
    var->set(want ? 0 : 1);
    s_applied = want;
    API::get()->log_info("[Halo-CampE-UEVR] LUMENSW: %s (r.Lumen.HardwareRayTracing %d)",
                         want ? "software Lumen ON" : "software Lumen off, the game's hardware ray tracing back",
                         want ? 0 : 1);
}

} // namespace halo
