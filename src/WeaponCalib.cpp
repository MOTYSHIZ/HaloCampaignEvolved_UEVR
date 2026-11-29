#include "WeaponCalib.hpp"

#include "Config.hpp"
#include "Rig.hpp"
#include "UeObject.hpp"
#include "WeaponOffset.hpp"   // weapon_offset_current_class(): the equip lookup matches the palette arms'
// palettearm_weapon_owns(): which driver a capture belongs to. Header only -- this file does not
// reach into the palette folder's internals, it asks the one ownership question ArmDriver arbitrates.
#include "palettearm/PaletteArm.hpp"

#include <windows.h>

#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

using uevr::API;

namespace halo {

char g_wpn_calib_path[MAX_PATH] = {0};

namespace {

std::atomic<bool> s_held{false};

// LATCHED ON RELEASE, consumed by the capture.
//
// The first version asked "is the key held?" from inside the finish handler -- which runs BECAUSE
// the key was just released, so the answer was always no. The capture never claimed anything and
// every press fell through to write_calib_file(), silently overwriting the global calibration with
// a fit made while holding one specific weapon. Exactly the failure this feature exists to avoid.
//
// The author's own gesture has the same shape and solves it the same way: g_calib_start and
// g_calib_finish are edges latched by the poll, not states sampled later.
std::atomic<bool> s_pending{false};

} // namespace

// A short, stable key for the weapon in hand.
//
// EXTERNAL LINKAGE, not file-local: Holster.cpp renders the magazine for the weapon actually in
// hand and needs this key too, so it is declared in WeaponCalib.hpp rather than kept private.
//
// The full class is BP_<name>_WeaponActor_C. Storing the whole decorated string would work, but
// the substring matcher in WeaponOffset.cpp wants something a human can also type by hand into
// halo_vr_user.cfg, and "AssaultRifle" is that. Strip the known prefix and suffix; if the shape is
// unexpected, keep the whole name rather than guess a truncation.
std::string weapon_key() {
    auto* actor = fp_weapon_actor();
    if (actor == nullptr) return {};
    std::string n = narrow(class_name_of(actor));
    if (n.empty()) return {};

    const std::string suffix = "_WeaponActor_C";
    if (n.size() > suffix.size() && n.compare(n.size() - suffix.size(), suffix.size(), suffix) == 0) {
        n.erase(n.size() - suffix.size());
    }
    if (n.rfind("BP_", 0) == 0) n.erase(0, 3);
    return n;
}

void wpnfix_set(const std::string& key, const float q[4], const float t[3]) {
    if (key.empty()) return;

    // SEARCH THE CAPTURED ENTRIES ONLY, and this is the load-bearing half of the two-tier design.
    //
    // The table also holds the shipped baseline from halo_vr.cfg. Overwriting one of those would
    // (a) be undone within ~2 s, because the reload reparses the shipped file, and (b) worse, be
    // COPIED into the player's halo_vr_weapons.cfg by the rewrite below -- a stale duplicate of a
    // value they never chose, which then wins forever and silently defeats any future update to
    // the shipped baseline. Appending a captured entry instead leaves the baseline intact and
    // simply outranks it: the resolver takes the LAST match (Config.hpp, weapon_fix_for).
    int slot = -1;
    for (int i = 0; i < g_cfg.wpnfix_count; ++i) {
        if (!g_cfg.wpnfix[i].captured) continue;
        if (g_cfg.wpnfix[i].match[0] != 0 && key.find(g_cfg.wpnfix[i].match) != std::string::npos) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        if (g_cfg.wpnfix_count >= kMaxWeaponAdjust) {
            API::get()->log_info("[Halo-CampE-UEVR] WPNFIX: table full (%d), cannot add '%s'",
                                 kMaxWeaponAdjust, key.c_str());
            return;
        }
        slot = g_cfg.wpnfix_count++;
        strncpy_s(g_cfg.wpnfix[slot].match, sizeof(g_cfg.wpnfix[slot].match), key.c_str(), _TRUNCATE);
    }
    g_cfg.wpnfix[slot].captured = true;
    for (int i = 0; i < 4; ++i) g_cfg.wpnfix[slot].q[i] = q[i];
    for (int i = 0; i < 3; ++i) g_cfg.wpnfix[slot].t[i] = t[i];
    wpn_calib_write_file();
}

// Store a captured SUPPORT-HAND GRIP OFFSET for `key` and rewrite halo_vr_weapons.cfg.
//
// Same two-tier rule as wpnfix_set above, and for the same reason: search only the CAPTURED
// entries, so a shipped baseline is outranked rather than overwritten-and-copied into the player's
// file, where the copy would outlive the value it was copied from. weapon_grip_for() takes the LAST
// match, so appending is what makes a capture win.
void wpngrip_set(const std::string& key, float off_y, float off_z, float at_x) {
    if (key.empty()) return;

    int slot = -1;
    for (int i = 0; i < g_cfg.grip_count; ++i) {
        if (!g_cfg.wpn_grip[i].captured) continue;
        if (g_cfg.wpn_grip[i].match[0] != 0 &&
            key.find(g_cfg.wpn_grip[i].match) != std::string::npos) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        if (g_cfg.grip_count >= kMaxWeaponGrip) {
            API::get()->log_info("[Halo-CampE-UEVR] WPNGRIP: table full (%d), cannot add '%s'",
                                 kMaxWeaponGrip, key.c_str());
            return;
        }
        slot = g_cfg.grip_count++;
        strncpy_s(g_cfg.wpn_grip[slot].match, sizeof(g_cfg.wpn_grip[slot].match),
                  key.c_str(), _TRUNCATE);
    }
    g_cfg.wpn_grip[slot].captured = true;
    g_cfg.wpn_grip[slot].off_y    = off_y;
    g_cfg.wpn_grip[slot].off_z    = off_z;
    g_cfg.wpn_grip[slot].at_x     = at_x;
    wpn_calib_write_file();
}

// The same, with the zone's own size for this weapon (the support grip zone calibration).
bool wpngrip_set_zone(const std::string& key, float off_y, float off_z, float at_x, float radius_m, float min_m, float max_m) {
    if (key.empty()) return false;
    // The parser's own limits (parse_weapon_grip), so what is used now is what the next read of the file gives back.
    off_y = clampf(off_y, -50.0f, 50.0f); off_z = clampf(off_z, -50.0f, 50.0f); at_x = clampf(at_x, -200.0f, 200.0f);
    radius_m = clampf(radius_m, 0.01f, 0.5f); min_m = clampf(min_m, -1.0f, 2.0f); max_m = clampf(max_m, min_m + 0.01f, 2.5f);
    wpngrip_set(key, off_y, off_z, at_x);   // the slot, the offset, and a rewrite...
    // ...the SAME entry wpngrip_set chose (the first captured match), so the offset and the size share a line...
    for (int i = 0; i < g_cfg.grip_count; ++i) {
        WeaponGrip& g = g_cfg.wpn_grip[i];
        if (!g.captured || g.match[0] == 0 || key.find(g.match) == std::string::npos) continue;
        g.has_zone = true; g.zone_radius_m = radius_m; g.zone_min_m = min_m; g.zone_max_m = max_m;
        wpn_calib_write_file();   // ...and again with the size on the line
        return true;
    }
    return false;   // no entry: the table is full (wpngrip_set said so)
}

bool wpngrip_clear(const std::string& key) {
    if (key.empty()) return false;
    for (int i = 0; i < g_cfg.grip_count; ++i) {
        if (!g_cfg.wpn_grip[i].captured) continue;
        if (g_cfg.wpn_grip[i].match[0] == 0 ||
            key.find(g_cfg.wpn_grip[i].match) == std::string::npos) continue;
        for (int j = i; j + 1 < g_cfg.grip_count; ++j) g_cfg.wpn_grip[j] = g_cfg.wpn_grip[j + 1];
        g_cfg.wpn_grip[--g_cfg.grip_count] = WeaponGrip{};
        wpn_calib_write_file();
        return true;
    }
    return false;
}

bool wpn_calib_take_pending() { return s_pending.exchange(false, std::memory_order_relaxed); }

void wpn_calib_set_pending() { s_pending.store(true, std::memory_order_relaxed); }

// Drop the equipped weapon's per-weapon POSE delta, so it falls back to the global fit.
//
// Deliberately NOT filtered on a `captured` flag the way wpngrip_clear is: WeaponAdjust has no
// such flag, because wpnoff entries have always come from one source. Removing a hand-written
// wpnoff from halo_vr.cfg is therefore not possible here and should not be -- this rewrites the
// machine-owned file only, and a shipped entry reappears on the next reload, which is the honest
// outcome rather than a silent half-clear.
bool wpnoff_clear_current() {
    const std::string key = weapon_key();
    if (key.empty()) {
        API::get()->log_info("[Halo-CampE-UEVR] WPNCAL: nothing cleared -- no weapon in hand.");
        return false;
    }
    for (int i = 0; i < g_cfg.wpn_count; ++i) {
        if (g_cfg.wpn[i].match[0] == 0 ||
            key.find(g_cfg.wpn[i].match) == std::string::npos) continue;
        for (int j = i; j + 1 < g_cfg.wpn_count; ++j) g_cfg.wpn[j] = g_cfg.wpn[j + 1];
        g_cfg.wpn[--g_cfg.wpn_count] = WeaponAdjust{};
        wpn_calib_write_file();
        API::get()->log_info("[Halo-CampE-UEVR] WPNCAL: cleared the per-weapon pose for '%s'; it "
                             "uses the shipped pose for this weapon if there is one, otherwise the "
                             "global fit.", key.c_str());
        return true;
    }
    API::get()->log_info("[Halo-CampE-UEVR] WPNCAL: '%s' had no per-weapon pose to clear.",
                         key.c_str());
    return false;
}

int equip_anim_play_current(std::string* key_out) {
    const std::string key = weapon_key();
    if (key_out != nullptr) *key_out = key;
    if (key.empty()) return -1;
    // The same lookup the palette arms use (resolve_prefs): the full class, lower case, the FIRST
    // wpnanim line whose match it contains, its equip field if set, else the global.
    const char* cls = weapon_offset_current_class();
    std::string low = (cls != nullptr && cls[0] != 0) ? std::string(cls) : key;
    for (auto& c : low) c = (char)std::tolower((unsigned char)c);
    int mode = g_cfg.pa_equip_anim;
    for (int i = 0; i < g_cfg.wpn_anim_count; ++i) {
        const WeaponAnim& a = g_cfg.wpn_anim[i];
        if (a.match[0] == 0) continue;
        std::string m = a.match;
        for (auto& c : m) c = (char)std::tolower((unsigned char)c);
        if (low.find(m) == std::string::npos) continue;
        if (a.set & 4u) mode = (int)a.equip;
        break;
    }
    return mode != 3 ? 1 : 0;
}

bool equip_anim_set_current(bool play) {
    const std::string key = weapon_key();
    if (key.empty()) {
        API::get()->log_info("[Halo-CampE-UEVR] EQUIPANIM: nothing changed -- no weapon in hand.");
        return false;
    }
    WeaponAnim* slot = nullptr;
    for (int i = 0; i < g_cfg.wpn_anim_count; ++i)
        if (_stricmp(g_cfg.wpn_anim[i].match, key.c_str()) == 0) { slot = &g_cfg.wpn_anim[i]; break; }
    if (slot == nullptr) {
        if (!play) return true;   // nothing of this weapon's own: it already follows the global
        if (g_cfg.wpn_anim_count >= kMaxWeaponAnim) {
            API::get()->log_info("[Halo-CampE-UEVR] EQUIPANIM: no room for another wpnanim line (%d).",
                                 kMaxWeaponAnim);
            return false;
        }
        slot = &g_cfg.wpn_anim[g_cfg.wpn_anim_count++];
        *slot = WeaponAnim{};
        strncpy_s(slot->match, sizeof(slot->match), key.c_str(), _TRUNCATE);
    }
    if (play) { slot->equip = 1.0f; slot->set |= 4u; }
    else      { slot->equip = 0.0f; slot->set &= ~4u; }
    // A built-in line the player changed becomes theirs, written with the built-in fields it kept -- until it says
    // nothing beyond the built-in again, when it goes back to being one (and leaves the file).
    slot->from_weapons_file = true;
    slot->builtin = false;
    if (!play) weapon_anim_back_to_builtin(*slot);
    wpn_calib_write_file();
    const int now = equip_anim_play_current(nullptr);
    API::get()->log_info("[Halo-CampE-UEVR] EQUIPANIM: '%s' %s its equip animation%s.", key.c_str(),
                         now == 1 ? "plays" : "does not play",
                         (now == 1) != play ? " (another wpnanim line for it decides; see halo_vr_weapons.cfg)" : "");
    return true;
}

bool wpn_calib_held() { return s_held.load(std::memory_order_relaxed); }

// THE COMBINED CALIBRATION HOLD, published for other translation units.
//
// Plugin.cpp's g_calib_held lives in an ANONYMOUS namespace, so it has internal linkage and nothing
// outside that file can read it -- and reaching for it from another TU is a link error, not a
// compile one, which is a slow way to find out. This mirrors it here, where the rest of the
// calibration state already lives and the namespace is real.
//
// It covers ALL the hold sources (END, the menu mode, and the per-weapon key), because a second
// driver of the weapon has to stand down for every one of them, not just the per-weapon gesture.
std::atomic<bool> s_calib_hold_any{false};
void calib_hold_publish(bool on) { s_calib_hold_any.store(on, std::memory_order_relaxed); }
bool calib_hold_active()         { return s_calib_hold_any.load(std::memory_order_relaxed); }

void wpn_calib_poll() {
    const bool down = (g_cfg.wpn_calib_key != 0) &&
                      ((GetAsyncKeyState(g_cfg.wpn_calib_key) & 0x8000) != 0);
    s_held.store(down, std::memory_order_relaxed);
    // NO LONGER LATCHES THE CLAIM HERE, and removing it was required rather than tidy.
    //
    // The destination is now decided by the ARMED MODE at the moment the freeze began (mode 4 =
    // this weapon), latched in Plugin.cpp's calibration edge. If this still set the claim on its
    // own falling edge, then releasing Insert during a mode 1 (GLOBAL) calibration would silently
    // redirect that capture into the held weapon's delta -- the global fit would appear not to
    // save, and the reason would be a key the player was only using as a hold.
    //
    // The key itself still works: it feeds the hold through wpn_calib_held(), and Plugin.cpp only
    // consults that while a mode is armed.
}

// Rewrite halo_vr_weapons.cfg in full.
//
// Shared by the HOME capture and by END, which clears the held weapon delta and must persist that
// -- otherwise the cleared entry comes straight back on the next ~2 s config reload.
//
// Whole-file rewrite is safe precisely because this file is machine-owned, which is the same
// reasoning Config.cpp gives for keeping halo_vr_calib.cfg separate from the commented one.
void wpn_calib_write_file() {
    FILE* f = nullptr;
    if (g_wpn_calib_path[0] != 0 && fopen_s(&f, g_wpn_calib_path, "wb") == 0 && f != nullptr) {
        fprintf(f, "# halo_vr - PER-WEAPON CALIBRATION. Written by the per-weapon capture key.\r\n"
                   "# Machine-owned: this file is rewritten in full on every capture, so do not\r\n"
                   "# hand-edit the calibration lines. Hand-written wpnoff lines belong in\r\n"
                   "# halo_vr.cfg, which keeps its comments; both are loaded into the same table.\r\n"
                   "# The ONE hand-written line that belongs here is wpnanim (at the bottom): every\r\n"
                   "# wpnanim line read from this file is written back out, so it survives.\r\n"
                   "#\r\n"
                   // THE LEGEND (by request, 2026-09-17: "I wouldn't know what to put in the weapon
                   // cfg for each"). Every per-weapon line matches by a case-insensitive SUBSTRING of
                   // the weapon's class name, BP_FP_<name>_WeaponActor_C, so the short keys are the
                   // class names less that wrapping. Names from the game's own pak inventory (the 17
                   // BP_FP_*_WeaponActor blueprints); 15 of them also seen in hand in session logs.
                   // Two have no underscore before WeaponActor (NeedleRifle, SentinelBeam), which is
                   // why the keys stop short of it. Regenerate this list if a patch adds a weapon.
                   "# WHICH NAME TO USE FOR <match> in any line below. A line matches the weapon in\r\n"
                   "# hand by a case-insensitive SUBSTRING of its class name (first match wins), so\r\n"
                   "# these short keys are what to write -- the class names less the BP_ ... _WeaponActor_C\r\n"
                   "# the game wraps them in:\r\n"
                   "#   FP_AssaultRifle      Assault Rifle         FP_PlasmaPistol      Plasma Pistol\r\n"
                   "#   FP_BattleRifle       Battle Rifle          FP_PlasmaRifle_W     Plasma Rifle (see below)\r\n"
                   "#   FP_BeamRifle         Beam Rifle            FP_PlasmaRifle_Red   Brute Plasma Rifle\r\n"
                   "#   FP_EnergySword       Energy Sword          FP_RocketLauncher    Rocket Launcher\r\n"
                   "#   FP_FlakCannon        Fuel Rod Gun          FP_SentinelBeam      Sentinel Beam\r\n"
                   "#   FP_Magnum            Magnum                FP_Shotgun           Shotgun\r\n"
                   "#   FP_NeedleRifle       Needle Rifle          FP_SMG               SMG\r\n"
                   "#   FP_Needler           Needler               FP_SniperRifle       Sniper Rifle\r\n"
                   "#                                              FP_SpikeRifle        Spiker\r\n"
                   "# Because it is a substring, FP_PlasmaRifle on its own matches BOTH plasma rifles\r\n"
                   "# (BP_FP_PlasmaRifle_WeaponActor_C and BP_FP_PlasmaRifle_Red_WeaponActor_C): write\r\n"
                   "# FP_PlasmaRifle_W for the blue one alone, FP_PlasmaRifle_Red for the Brute one.\r\n"
                   "# The full class name of whatever is in hand is in the mod's log.txt\r\n"
                   "# (\"twohand: ... on BP_FP_..._WeaponActor_C\").\r\n"
                   "#\r\n"
                   "# wpnoff=<match>,<dx>,<dy>,<dz>,<dgrip>,<dyaw>,<droll>  -- DELTAS on the\r\n"
                   "# calibration in halo_vr_calib.cfg, not absolute values.\r\n"
                   "# Delete a line to send that weapon back to the plain calibration.\r\n\r\n");
        for (int i = 0; i < g_cfg.wpn_count; ++i) {
            const auto& e = g_cfg.wpn[i];
            // THE PLAYER'S ENTRIES ONLY, for the reason the wpnfix block below gives. This loop used
            // to write every entry, shipped baselines included, which is how the v0.4 shotgun test
            // line reached players' own files -- see parse_weapon_offset().
            if (e.match[0] == 0 || !e.captured) continue;
            fprintf(f, "wpnoff=%s,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f\r\n",
                    e.match, e.d_x, e.d_y, e.d_z, e.d_grip, e.d_grip_yaw, e.d_grip_roll);
        }
        // ---- THE PALETTE PER-WEAPON DELTAS, CAPTURED ONES ONLY.
        //
        // The in-memory table also holds the SHIPPED baseline parsed out of halo_vr.cfg. Writing
        // those here would copy somebody else's calibration into the player's own file, where the
        // copy outlives the value it was copied from -- so a future release that improves the
        // shipped fit would be silently overridden by a stale duplicate the player never chose.
        // Only what a capture produced belongs in a file a capture owns.
        int captured = 0;
        for (int i = 0; i < g_cfg.wpnfix_count; ++i) {
            if (g_cfg.wpnfix[i].captured && g_cfg.wpnfix[i].match[0] != 0) ++captured;
        }
        if (captured > 0) {
            // THE STAMP GOES FIRST, and it MUST: the parser scopes wpnfixver to the file it appears
            // in and resets it per file, so a line above the stamp is a line with no stamp and is
            // dropped. That is deliberate -- it is what stops a foreign file inheriting ours.
            fprintf(f, "\r\n"
                       "# PALETTE per-weapon rigid delta -- the palette weapon carry (armdriver=2,\r\n"
                       "# pawpn=1), NOT the rig path's wpnoff above. Captured by the same key.\r\n"
                       "#\r\n"
                       "# These OVERRIDE the shipped per-weapon calibration in halo_vr.cfg, weapon by\r\n"
                       "# weapon. A weapon with no line here keeps the shipped fit; DELETING THIS FILE\r\n"
                       "# puts every weapon back on the shipped fit. Updates never overwrite it.\r\n"
                       "#\r\n"
                       "# wpnfix=<match>,qx,qy,qz,qw,tx,ty,tz\r\n"
                       "#   quaternion then METRES, both in the aim controller's own frame after the\r\n"
                       "#   global pawpnyaw/pitch/roll trim, in BLAM axes (X forward, Y LEFT, Z up).\r\n"
                       "#   The rotation right-multiplies the trimmed pose; the translation is\r\n"
                       "#   carried by it, so both ride the wrist.\r\n"
                       "#\r\n"
                       "# wpnfixver stamps that convention, and must stay ABOVE the lines it covers.\r\n"
                       "# Entries under any other stamp are ignored, so a file from another fork --\r\n"
                       "# blindcowboy24's PR #1 writes wpnfix lines in UE axes -- is refused rather\r\n"
                       "# than applied in the wrong frame.\r\n"
                       "wpnfixver=%d\r\n", kWeaponFixSchema);
            for (int i = 0; i < g_cfg.wpnfix_count; ++i) {
                const auto& e = g_cfg.wpnfix[i];
                if (!e.captured || e.match[0] == 0) continue;
                fprintf(f, "wpnfix=%s,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f\r\n",
                        e.match, e.q[0], e.q[1], e.q[2], e.q[3], e.t[0], e.t[1], e.t[2]);
            }
        }

        // PER-WEAPON SCOPE TRIMS live in the same machine-owned file, for the same reason: they
        // are written by a capture gesture and rewritten in full, so they must not sit in
        // halo_vr.cfg where they would destroy its comments. See ScopeOffset.hpp.
        fprintf(f, "\r\n# wpnscope=<match>,<dzoom>,<ddist>,<dright>,<dup>,<dp>,<dy>,<dr>  -- DELTAS on\r\n"
                   "# the GLOBAL scope fit. dzoom is a plain multiplier (1.5 = 1.5x); 0 = unset.\r\n"
                   "# Delete a line to send that weapon back to the global scope fit.\r\n\r\n");
        for (int i = 0; i < g_cfg.scope_count; ++i) {
            const auto& s = g_cfg.wpn_scope[i];
            if (s.match[0] == 0) continue;
            fprintf(f, "wpnscope=%s,%.4f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f\r\n",
                    s.match, s.d_zoom, s.d_dist, s.d_right, s.d_up,
                    s.d_rot_p, s.d_rot_y, s.d_rot_r);
        }

        // ---- SUPPORT-HAND GRIP OFFSETS. CAPTURED ENTRIES ONLY.
        //
        // Unlike the wpnscope block above this filters on `captured`, because this table is the
        // two-tier kind: if a shipped baseline is ever added to halo_vr.cfg, writing every entry
        // here would copy it into the player's file and it would then outrank future updates to
        // itself. Filtering costs nothing today and removes the trap before it can be set.
        fprintf(f, "\r\n# wpngrip=<match>,<offy>,<offz>[,<atx>[,<radius>,<min>,<max>]]  -- where this weapon's\r\n"
                   "# FRONT HANDLE sits relative to its barrel, in the gun's own frame, centimetres. Lets a\r\n"
                   "# rocket launcher or sentinel beam be gripped where it actually has a handle.\r\n"
                   "# atx is the reach it was captured at: recorded for diagnosis, never applied.\r\n"
                   "# radius, min, max (metres): this weapon's own support grip zone, in place of the\r\n"
                   "# twohandradius / twohandmin / twohandmax settings; set by Calibrate support grip zone.\r\n"
                   "# Delete a line to hold that weapon like a rifle again.\r\n\r\n");
        for (int i = 0; i < g_cfg.grip_count; ++i) {
            const auto& gp = g_cfg.wpn_grip[i];
            if (gp.match[0] == 0 || !gp.captured) continue;
            if (gp.has_zone)
                fprintf(f, "wpngrip=%s,%.2f,%.2f,%.2f,%.3f,%.3f,%.3f\r\n", gp.match, gp.off_y, gp.off_z, gp.at_x,
                        gp.zone_radius_m, gp.zone_min_m, gp.zone_max_m);
            else
                fprintf(f, "wpngrip=%s,%.2f,%.2f,%.2f\r\n", gp.match, gp.off_y, gp.off_z, gp.at_x);
        }

        // ---- PER-WEAPON ANIMATION PREFERENCES (the palette arms). HAND-WRITTEN, and the only such
        // lines this file carries: by request they live here with the other per-weapon lines, so
        // the rewrite has to carry them through. Only lines parsed FROM this file are written back
        // -- one in halo_vr_user.cfg or the dev catalog stays where it was written, rather than
        // being copied here to outlive it.
        fprintf(f, "\r\n# wpnanim=<match>,<sprint>,<melee>,<equip>,<grenadetrim>,<supanim>,<meleebtn>  -- the\r\n"
                   "# palette arms' animation preferences for ONE weapon, over the globals pasprintanim /\r\n"
                   "# pameleeanim / paequipanim / pagrenadetrim / pasupanim / pameleebtnanim (see\r\n"
                   "# halo_vr_dev.cfg). <melee> is a melee from your SWING, <meleebtn> one from a BUTTON.\r\n"
                   "# <sprint>, <melee>, <equip> and <meleebtn> each take the same four values -- what the\r\n"
                   "# arms do while that animation plays:\r\n"
                   "#   0 = the whole animation with the IK on top: the free left hand JOINS it\r\n"
                   "#   1 = the gun hand only: the left hand stays on its controller (a gripping one\r\n"
                   "#       holds its rest grip on the gun)\r\n"
                   "#   2 = the whole animation and NO tracking: arms and gun eased back to the stock\r\n"
                   "#       pose for the animation's duration, back to the controllers as it ends\r\n"
                   "#   3 = no animation: gun and right hand (fingers too) held to their rest pose, the\r\n"
                   "#       left hand on its controller\r\n"
                   "# <grenadetrim> = seconds cut off the END of the throw before the left hand is walked\r\n"
                   "#   back onto the gun (0.6 = let go as the return begins; 0 = ride the whole throw).\r\n"
                   "# <supanim> = 1: the free left hand joins reloads/melees/throws at all; 0: never.\r\n"
                   "# Positional; a blank field or '-' keeps the global: wpnanim=FP_Shotgun,3 sets\r\n"
                   "# only the sprint mode, wpnanim=FP_Magnum,,2 only the melee mode,\r\n"
                   "# wpnanim=FP_RocketLauncher,2,-,3 sprint 2 and no equip animation. Hand-written\r\n"
                   "# lines here are kept across captures. Delete a line to drop that weapon's overrides.\r\n\r\n");
        for (int i = 0; i < g_cfg.wpn_anim_count; ++i) {
            const auto& a = g_cfg.wpn_anim[i];
            if (a.match[0] == 0 || !a.from_weapons_file || a.set == 0) continue;
            char line[192]; int n = sprintf_s(line, sizeof(line), "wpnanim=%s", a.match);
            const float vals[6] = { a.sprint, a.melee, a.equip, a.grenade_trim, a.sup_anim, a.melee_btn };
            int last = -1;
            for (int k = 0; k < 6; ++k) if (a.set & (1u << k)) last = k;
            for (int k = 0; k <= last && n > 0 && n < (int)sizeof(line) - 16; ++k) {
                if (a.set & (1u << k)) n += (k == 3) ? sprintf_s(line + n, sizeof(line) - n, ",%.2f", vals[k])
                                                     : sprintf_s(line + n, sizeof(line) - n, ",%d", (int)vals[k]);
                else                   n += sprintf_s(line + n, sizeof(line) - n, ",");
            }
            fprintf(f, "%s\r\n", line);
        }
        fclose(f);
    }
}

// Create halo_vr_weapons.cfg on launch IF IT DOES NOT EXIST (by request, 2026-09-17: "generate on
// launch with a comment that lists the appropriate names to use in keys for each weapon ... only
// if there is no weapons cfg present already, so that settings are not overridden"). Same rule
// as ensure_user_cfg_template(): an existing file is never touched, whatever it holds. Called
// before the tables are loaded, so the rewrite above produces the commented sections and the
// weapon-name legend with no lines under them -- the file a player opens to write their first
// wpnanim line. Nothing in it changes behaviour.
void ensure_weapons_cfg_template() {
    if (g_wpn_calib_path[0] == 0) return;
    FILE* f = nullptr;
    if (fopen_s(&f, g_wpn_calib_path, "rb") == 0 && f != nullptr) { fclose(f); return; }   // theirs: leave it
    wpn_calib_write_file();
}

bool wpn_calib_capture() {
    // ---- THE PALETTE DRIVER OWNS THIS PRESS.
    //
    // CLAIM IT BUT DO NOT CONSUME THE LATCH. Claiming (returning true) is what stops the caller
    // falling through to write_calib_file() -- under the palette driver the rig's fitted grip and
    // mount are not in the weapon's chain at all, so a press here must not rewrite the one global
    // calibration every unlisted weapon on the RIG path still depends on. Leaving the latch alone
    // is what lets palettearm's own release edge take it (wpn_calib_take_pending) whichever of the
    // two runs first this tick; it consumes the latch unconditionally, so it cannot linger and fire
    // against an unrelated END solve later -- which is the exact failure the latch exists for.
    //
    // Writing a wpnoff delta here as well would not be harmless: it is invisible while the palette
    // drives, and then moves the weapon the moment the player switches back to the rig driver.
    //
    // ...UNLESS THE PALETTE IS CARRYING THE GUN ON THE RIG'S SOLUTION (pawpnrig). Then the fitted
    // grip and mount ARE the weapon's chain and this gesture is the one that moves it, so it has to
    // save and adopt exactly as it does in rig mode -- see palettearm_weapon_calib_owns().
    if (palettearm_weapon_calib_owns()) return true;

    if (!s_pending.exchange(false, std::memory_order_relaxed)) return false;

    const std::string key = weapon_key();
    if (key.empty()) {
        API::get()->log_info("[Halo-CampE-UEVR] WPNCAL: no weapon in hand, capture ignored "
                             "(the global calibration was NOT written either)");
        return true;   // still claimed: do not let it fall through to the global write
    }

    // The DELTA against the base the config supplied. g_cfg currently holds the freshly solved
    // absolute values, and WeaponOffset has already been applying this weapon's existing delta on
    // top of that base -- so the correct new delta is measured from the base, not from whatever is
    // in g_cfg right now.
    const float dx = g_cfg.off_x - g_cfg.wpn_base_off_x;
    const float dy = g_cfg.off_y - g_cfg.wpn_base_off_y;
    const float dz = g_cfg.off_z - g_cfg.wpn_base_off_z;
    const float dg = g_cfg.grip_deg  - g_cfg.wpn_base_grip;
    const float dgy = g_cfg.grip_yaw  - g_cfg.wpn_base_grip_yaw;
    const float dgr = g_cfg.grip_roll - g_cfg.wpn_base_grip_roll;

    // Replace an existing entry for this weapon rather than appending a second one -- otherwise
    // the first match wins forever and re-calibrating appears to do nothing.
    int slot = -1;
    for (int i = 0; i < g_cfg.wpn_count; ++i) {
        if (_stricmp(g_cfg.wpn[i].match, key.c_str()) == 0) { slot = i; break; }
    }
    if (slot < 0) {
        if (g_cfg.wpn_count >= kMaxWeaponAdjust) {
            API::get()->log_info("[Halo-CampE-UEVR] WPNCAL: table full (%d), cannot add '%s'",
                                 kMaxWeaponAdjust, key.c_str());
            return true;
        }
        slot = g_cfg.wpn_count++;
    }
    // ROLL IS NOT MEASURED BY THIS GESTURE -- see Config::wpn_roll. Recording it stores whatever
    // the wrist happened to be doing, which then rotates the weapon on any session that starts
    // with a different gun in hand.
    const float dgr_store = g_cfg.wpn_roll ? dgr : 0.0f;

    // OUTLIER WARNING. A capture cannot be validated automatically -- only the player can see
    // whether the gun looks right -- but a delta far outside the plausible range is almost always
    // a bad capture, and one silently written is one that shows up weeks later as a mystery. Say
    // so at the moment it happens, when the player still remembers what they just did.
    {
        const char* why = nullptr;
        if (std::fabs(dx) > 15.0f || std::fabs(dy) > 15.0f || std::fabs(dz) > 15.0f) why = "translation over 15cm";
        else if (std::fabs(dg) > 25.0f || std::fabs(dgy) > 25.0f)                    why = "pitch/yaw over 25deg";
        // 12, not 5: several degrees of per-weapon roll is normal on this title, and a warning
        // that fires on correct captures is one that gets ignored when it matters.
        else if (g_cfg.wpn_roll && std::fabs(dgr) > 12.0f)                           why = "roll over 12deg";
        if (why != nullptr) {
            API::get()->log_info("[Halo-CampE-UEVR] WPNCAL WARNING '%s': %s -- d=(%.2f,%.2f,%.2f)cm "
                                 "grip=(%.2f,%.2f,%.2f)deg. This is almost certainly a bad capture; "
                                 "re-do it, or delete the line from halo_vr_weapons.cfg.",
                                 key.c_str(), why, dx, dy, dz, dg, dgy, dgr);
        }
    }

    auto& w = g_cfg.wpn[slot];
    strncpy_s(w.match, sizeof(w.match), key.c_str(), _TRUNCATE);
    w.d_x = dx; w.d_y = dy; w.d_z = dz;
    w.d_grip = dg; w.d_grip_yaw = dgy; w.d_grip_roll = dgr_store;
    w.captured = true;   // the player's now, even if it replaced a shipped baseline

    wpn_calib_write_file();
    API::get()->log_info("[Halo-CampE-UEVR] WPNCAL '%s': d=(%.2f,%.2f,%.2f)cm "
                         "grip=(%.2f,%.2f,%.2f)deg  [slot %d of %d]",
                         key.c_str(), dx, dy, dz, dg, dgy, dgr, slot, g_cfg.wpn_count);
    return true;
}

void wpn_calib_load() {
    if (g_wpn_calib_path[0] == 0) return;
    parse_config_file(g_wpn_calib_path);
}

} // namespace halo
