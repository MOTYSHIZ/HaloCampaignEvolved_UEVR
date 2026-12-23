#include "core/CoreKeys.hpp"

#include "Config.hpp"
#include "DevTools.hpp"   // HALO_VR_DEV
#include "Math.hpp"   // clampf
#include "core/HandSmooth.hpp"
#include "core/reload/ReloadKeys.hpp"

#include <cstdlib>
#include <cstring>

namespace halo {

bool core_parse_key(const char* key, const char* val, double v) {
    // core/ControlsLayout: VR controls independent of the game's controller layout.
    if (_stricmp(key, "vrmapping") == 0) { g_cfg.vr_mapping = (v != 0.0); return true; }
    if (_stricmp(key, "layoutlog") == 0) { g_cfg.layout_log = (v != 0.0); return true; }
    // core/fixes/PadRoute: the game's gamepad reads go through UEVR.
    if (_stricmp(key, "padroute")  == 0) { g_cfg.pad_route  = (v != 0.0) ? 1 : 0; return true; }
    // SVC_CAMERA_BOB (core/CameraBob).
    if (_stricmp(key, "bobcancel") == 0) { g_cfg.bob_cancel = (v != 0.0); return true; }
    if (_stricmp(key, "bobtau")    == 0) { g_cfg.bob_tau    = clampf((float)v, 0.02f, 5.0f); return true; }
    if (_stricmp(key, "boblog")    == 0) { g_cfg.bob_log    = (v != 0.0); return true; }
    // SVC_UNIT_STATE / SVC_SEAT (core/UnitState): the vehicle facing read, the stick-mode seat publish,
    // and the unit publish's evidence lines.
    if (_stricmp(key, "vehfacing")      == 0) { g_cfg.veh_facing = (int)v; return true; }
    if (_stricmp(key, "vehfacingoff")   == 0) { g_cfg.veh_facing_off = (int)strtol(val, nullptr, 0); return true; }
    if (_stricmp(key, "vehlog")         == 0) { g_cfg.veh_log = (int)v; return true; }
    if (_stricmp(key, "vehseatpub")     == 0) { g_cfg.veh_seat_pub = (int)v; return true; }
    // SVC_WEAPON_OBJECT (core/WeaponObject), core/MarkerFaces, and two stabilityfixes gates on the author's
    // code (core/fixes/HostFixes): moveprobe (his movement PROBE) and stealextra (extra holster steal bits).
    if (_stricmp(key, "magrender")      == 0) { g_cfg.mag_render = (int)v; return true; }
    if (_stricmp(key, "moveprobe")      == 0) { g_cfg.move_probe     = (v != 0.0); return true; }
    if (_stricmp(key, "reloadroomanchor")     == 0) { g_cfg.room_anchor = (int)clampf((float)v, 0.0f, 1.0f); return true; }
    if (_stricmp(key, "wpnnodedump")    == 0) { g_cfg.wpn_node_dump = (v != 0.0); return true; }
    if (_stricmp(key, "wpnnodecopyscan") == 0) { g_cfg.wpn_node_copy_scan = (v != 0.0); return true; }
#if HALO_VR_DEV
    // A probe that WRITES the Blam weapon object's node matrices, i.e. the shared simulation: never
    // reachable from a player's cfg (a co-op host with it set would move parts inside the sim).
    if (_stricmp(key, "wpnnodepoke")    == 0) { g_cfg.wpn_node_poke = (int)clampf((float)v, -1.0f, 63.0f); return true; }
    if (_stricmp(key, "wpnnodepokeamt") == 0) { g_cfg.wpn_node_poke_amt = clampf((float)v, -2.0f, 2.0f); return true; }
#endif
    if (_stricmp(key, "slidenode")      == 0) { g_cfg.slide_node = (int)clampf((float)v, -1.0f, 63.0f); return true; }
    if (_stricmp(key, "markertint")         == 0) { g_cfg.marker_tint_on = (v != 0.0); return true; }
    if (_stricmp(key, "stealextra")     == 0) { g_cfg.steal_extra_mask = (int)strtol(val, nullptr, 0); return true; }
    if (_stricmp(key, "slidehook")      == 0) { g_cfg.slide_hook = (v != 0.0); return true; }
    // Core readers of what were the author's log switches, now the fork's own (core/UnitState's
    // holster evidence and core/dev's cutscene frame grab).
    if (_stricmp(key, "holsterpollthrowlog") == 0) { g_cfg.holster_throw_log = (v != 0.0); return true; }
    if (_stricmp(key, "cutscenegrab")    == 0) { g_cfg.cutscene_grab = (int)v; return true; }
    if (_stricmp(key, "driverprobe")     == 0) { g_cfg.driver_probe = (int)v; return true; }
    // AMMOPROBE (dev, core/dev/AmmoProbe).
    if (_stricmp(key, "ammoprobe")          == 0) { g_cfg.ammo_probe = (int)v; return true; }
    if (_stricmp(key, "ammoprobehook")      == 0) { g_cfg.ammo_probe_hook = (int)v; return true; }
    if (_stricmp(key, "ammoprobefake")      == 0) { g_cfg.ammo_probe_fake = (int)v; return true; }
    if (_stricmp(key, "ammoproberefresh")   == 0) { g_cfg.ammo_probe_refresh = (int)v; return true; }
    if (_stricmp(key, "ammoprobedigits")    == 0) { g_cfg.ammo_probe_digits = (int)v; return true; }
    if (_stricmp(key, "ammoprobedigitsmode") == 0) { g_cfg.ammo_probe_digits_mode = (int)v; return true; }
    if (_stricmp(key, "ammoprobedo")        == 0) { strncpy_s(g_cfg.ammo_probe_do, val, _TRUNCATE); return true; }
    if (_stricmp(key, "ammoprobemat")       == 0) { strncpy_s(g_cfg.ammo_probe_mat, val, _TRUNCATE); return true; }
    if (_stricmp(key, "reloadflashtrace")   == 0) { g_cfg.reload_flash_trace = (int)v; return true; }
    if (_stricmp(key, "ammoprobeparts")     == 0) { g_cfg.ammo_probe_parts = (int)v; return true; }
    // The palette weapon's diagnostic log switch, also read by the wrist HUD's one-shot widget log.
    if (_stricmp(key, "palettewpnlog")  == 0) { g_cfg.palette_weapon_log   = (v != 0.0); return true; }
    // The reload engine's keys (core/reload).
    if (reload_engine_parse_key(key, val, v)) return true;
    // SVC_HAND_SMOOTH (core/HandSmooth): the filter's tuning, owned by the handsmooth row.
    if (hand_smooth_parse_key(key, val, v)) return true;
    return false;
}

} // namespace halo
