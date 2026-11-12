#include "features/reloadvr/ReloadVr.hpp"
#include "features/reloadvr/ReloadHold.hpp"   // reloadgunhold: the weapon held still under armdriver 2
#include "core/config/CfgRead.hpp"

#include "Arms.hpp"                       // arms_release_hide: the author's release path
#include "Config.hpp"
#include "core/Services.hpp"
#include "core/host/ArmsState.hpp"        // the author's hide-applied flag
#include "core/reload/ReloadEngine.hpp"   // reload_engine_reload_busy
#include "uevr/API.hpp"

namespace halo {

namespace {
bool reload_vr_enabled() { CFG_HOOK_READ; return g_cfg.reload_vr; }

// reloadhidearms=3: armhide is derived on (features_apply), so the author's arm hide pass runs, and
// this holds his sweep off except while a reload is in progress; between reloads a hide he applied is
// released through his own release path. Dispatched only while reloadvr is enabled, and only from
// inside his arms_hide_update while armhide is on: with reloadvr off none of it runs.
bool reload_vr_arm_hide_held_off() {
    static bool s_engaged = false;
    if (g_cfg.reload_hide_arms_active != 3) { s_engaged = false; return false; }
    if (reload_engine_reload_busy()) {
        if (!s_engaged) {
            s_engaged = true;
            uevr::API::get()->log_info("[Halo-CampE-UEVR] ARMHIDE reloadhidearms=3 engages: a reload is in progress");
        }
        return false;
    }
    if (s_engaged) {
        s_engaged = false;
        uevr::API::get()->log_info("[Halo-CampE-UEVR] ARMHIDE reloadhidearms=3 releases: the reload finished");
    }
    if (*host::g_arms_state.any_hidden) arms_release_hide();
    return true;
}
}  // namespace

constinit const FeatureHooks kReloadVrHooks{
    .key      = "reloadvr",
    .arm_hide_held_off = &reload_vr_arm_hide_held_off,
    // RELOADHOLD (ReloadHold.hpp): the weapon held still through a manual reload under the base
    // mod's own arm driver. Its own key, compiled default 0, so these four are dead weight until a
    // cfg turns it on; they are on this table because the hold is a sub-behaviour of this reload.
    .pa_anim_gates     = &reload_hold_pa_anim_gates,
    .pa_rig_target     = &reload_hold_pa_rig_target,
    .pa_aim_wrist_note = &reload_hold_pa_aim_wrist_note,
    .pa_aim_wrist_keep = &reload_hold_pa_aim_wrist_keep,
    .enabled  = &reload_vr_enabled,
    // No SVC_WEAPON_OBJECT: the reload reads the round count through the game's own GetMagazine
    // (core/reload/Magazine.hpp), not through the Blam weapon object the sim thread resolves.
    .services = SVC_FIRE_INPUT | SVC_MARKER_ANCHOR | SVC_HIDDEN_RELOAD | SVC_MANUAL_RELOAD_AVAILABLE,
};

} // namespace halo
