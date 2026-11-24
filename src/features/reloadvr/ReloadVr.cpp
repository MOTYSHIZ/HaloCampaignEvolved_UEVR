#include "features/reloadvr/ReloadVr.hpp"
#include "features/reloadvr/ReloadHold.hpp"   // reloadgunhold: the weapon held still under armdriver 2
#include "core/config/CfgRead.hpp"

#include "Arms.hpp"                       // arms_release_hide: the author's release path
#include "Config.hpp"
#include "core/Services.hpp"
#include "core/host/ArmsState.hpp"        // the author's hide-applied flag
#include "core/reload/ReloadEngine.hpp"   // reload_engine_reload_busy, reload_engine_hand_now
#include "palettearm/ArmSolve.hpp"         // SupportHandAsk
#include "uevr/API.hpp"

#include <Windows.h>
#include <Xinput.h>                       // the calibrations' trigger and stick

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

// THE SUPPORT HAND UNDER PLAYER IK: what it holds and where on the gun it goes, from the engine's sample.
// The live build asks and the capture banks reuse its answer, so every bank draws one hand.
void reload_vr_pa_support_hand(bool is_capture_bank, palettearm::SupportHandAsk& ask) {
    static palettearm::SupportHandAsk s_last{};
    if (is_capture_bank) { ask = s_last; return; }
    const ReloadHandNow n = reload_engine_hand_now();
    palettearm::SupportHandAsk a{};
    a.no_action = n.no_action;
    if (n.held != 0) {
        // The weapon's own hand shape (handShape; a shell pinches by default and pushes as it goes in).
        if (n.shape == 2)      { a.shape = palettearm::HeldShape::ShellPinch; a.push_u = n.push_u; }
        else if (n.shape == 3) a.shape = palettearm::HeldShape::Handle;
        else                   a.shape = palettearm::HeldShape::Magazine;
    }
    else if (n.on_rack && n.place != 1) a.shape = palettearm::HeldShape::Handle;   // a pump keeps the gun's own grip
    a.on_rack = n.on_rack;
    if (n.place == 4) {
        a.place = 4;
        a.rel_pos = palettearm::Vec3{n.follow[0], n.follow[1], n.follow[2]};
        a.rel_basis.forward = palettearm::Vec3{n.follow[3], n.follow[4], n.follow[5]};
        a.rel_basis.left    = palettearm::Vec3{n.follow[6], n.follow[7], n.follow[8]};
        a.rel_basis.up      = palettearm::Vec3{n.follow[9], n.follow[10], n.follow[11]};
        a.gun_rel_ok = n.follow_gun_ok;
        a.gun_rel_key = n.follow_gun_key;
        if (n.follow_gun_ok) {
            a.gun_rel_pos = palettearm::Vec3{n.follow_gun[0], n.follow_gun[1], n.follow_gun[2]};
            a.gun_rel_basis.forward = palettearm::Vec3{n.follow_gun[3], n.follow_gun[4], n.follow_gun[5]};
            a.gun_rel_basis.left    = palettearm::Vec3{n.follow_gun[6], n.follow_gun[7], n.follow_gun[8]};
            a.gun_rel_basis.up      = palettearm::Vec3{n.follow_gun[9], n.follow_gun[10], n.follow_gun[11]};
        }
    }
    else if (n.place == 3) { a.place = 3; a.path_u = n.path_u; a.path_t0 = n.path_t0; a.path_ms = n.path_ms; a.path_onto = n.path_onto; }
    else if (n.place == 1) { a.place = 1; a.pull_u = n.on_rack ? n.pull_u : 0.0f; }
    else if (n.place == 2 && n.on_rack) {
        a.place = 2; a.pull_u = n.pull_u;
        a.anchor_ok = n.anchor_ok;
        if (n.anchor_ok) a.anchor = palettearm::Vec3{n.anchor[0], n.anchor[1], n.anchor[2]};
    }
    // The chosen frames of the game's own reloads: the held item's fingers, or the grip's on the rack part.
    if (n.held != 0) a.finger_pose = n.finger_pose;
    else if (n.on_rack && n.place == 2) a.finger_pose = n.grip_pose;
    a.grip_pose = n.grip_pose;
    a.grip_pose2 = n.grip_pose2;
    a.grip_blend = n.grip_blend;
    a.replay_pose = n.replay_pose;
    a.grip_note = n.grip_note;
    a.grip_off = palettearm::Vec3{n.grip_off[0], n.grip_off[1], n.grip_off[2]};
    // The pose override's fingers need a shape weight to ride on: a hand with none (the slide-grab calibration's playback)
    // takes the handle's.
    strncpy_s(a.pose_override, sizeof(a.pose_override), n.pose_override, _TRUNCATE);
    if (a.pose_override[0] != 0 && a.shape == palettearm::HeldShape::None) a.shape = palettearm::HeldShape::Handle;
    a.hand_grip_ok = n.hand_grip_ok;
    if (n.hand_grip_ok) {
        a.hand_grip_pos = palettearm::Vec3{n.hand_grip[0], n.hand_grip[1], n.hand_grip[2]};
        a.hand_grip_basis.forward = palettearm::Vec3{n.hand_grip[3], n.hand_grip[4], n.hand_grip[5]};
        a.hand_grip_basis.left    = palettearm::Vec3{n.hand_grip[6], n.hand_grip[7], n.hand_grip[8]};
        a.hand_grip_basis.up      = palettearm::Vec3{n.hand_grip[9], n.hand_grip[10], n.hand_grip[11]};
    }
    a.hoff_apply = n.hoff_apply;
    a.hoff_freeze = n.hoff_freeze;
    if (n.hoff_apply) {
        a.hoff_pos = palettearm::Vec3{n.hoff[0], n.hoff[1], n.hoff[2]};
        a.hoff_basis.forward = palettearm::Vec3{n.hoff[3], n.hoff[4], n.hoff[5]};
        a.hoff_basis.left    = palettearm::Vec3{n.hoff[6], n.hoff[7], n.hoff[8]};
        a.hoff_basis.up      = palettearm::Vec3{n.hoff[9], n.hoff[10], n.hoff[11]};
    }
    s_last = a;
    ask = a;
}

// THE CALIBRATIONS' INPUT (Engine_calib.inl): while one runs, the off hand's trigger saves it and its stick
// scrubs the hand through the game's animations (left / right a clip, up / down the clips), so both are sampled here and EATEN -- the trigger would otherwise throw a grenade,
// and the stick would walk the player away from what they are placing.
// THE SAVING PULL OUTLIVES THE CALIBRATION: the trigger press saves and ends the mode on the next game tick
// while the finger is still on it, and from that poll the trigger went to the game -- a grenade thrown with
// every save (user 2026-11-12). So it stays eaten until it is let go.
void reload_vr_xinput_cal(_XINPUT_STATE* state) {
    static bool s_eat_trig = false;
    static bool s_eat_face = false;
    static bool s_eat_aim = false;   // the aim hand's trigger, the grab-zone calibration's save
    if (state == nullptr) return;
    const int calm = reload_engine_cal_mode();
    const bool cal = calm != 0;
    if (!cal && !s_eat_trig && !s_eat_face && !s_eat_aim) return;
    const bool left = !g_cfg.aim_left_hand;
    BYTE&  trig = left ? state->Gamepad.bLeftTrigger : state->Gamepad.bRightTrigger;
    BYTE&  aim_trig = left ? state->Gamepad.bRightTrigger : state->Gamepad.bLeftTrigger;
    // THE GRAB-ZONE CALIBRATION (mode 10) saves on the AIM hand's trigger: read, and kept from the game -- through the
    // save and until it is let go, so the pull that saved never fires the gun.
    if (calm == 10 || calm == 11 || calm == 12 || calm == 13) { reload_engine_cal_input_aim(aim_trig >= 128); aim_trig = 0; s_eat_aim = true; }
    else if (s_eat_aim) { if (aim_trig < 30) s_eat_aim = false; else aim_trig = 0; }
    const WORD face = (WORD)(left ? 0xA000 : 0x5000);
    if (!cal) {
        if (trig < 30) s_eat_trig = false;   // let go: the trigger is the game's again from the next pull
        else trig = 0;
        // ...and the face button that ended a calibration (Y cancels): its press began inside it, so the rest of it
        // is not the game's either -- Y is the weapon switch (FA 2026-11-13: a cancel swapped the weapon).
        if ((state->Gamepad.wButtons & face) == 0) s_eat_face = false;
        else state->Gamepad.wButtons &= (WORD)~face;
        return;
    }
    SHORT& sx   = left ? state->Gamepad.sThumbLX : state->Gamepad.sThumbRX;
    SHORT& sy   = left ? state->Gamepad.sThumbLY : state->Gamepad.sThumbRY;
    reload_engine_cal_input(trig >= 128, (float)sx / 32767.0f, (float)sy / 32767.0f);
    s_eat_trig = true;
    trig = 0; sx = 0; sy = 0;
    // THE MAGAZINE-BY-ANIMATION CALIBRATIONS (modes 7-9) take the off hand's face buttons too (X replays, Y cancels; they
    // are read as the runtime's actions), so the game never sees them -- Y is its weapon switch, which would end the
    // calibration. As the pad reports them on this profile: left X 0x2000, left Y 0x8000; right A 0x1000, right B 0x4000.
    if (calm >= 7) { state->Gamepad.wButtons &= (WORD)~face; s_eat_face = true; }
}

bool reload_vr_menu_command(const std::string& line) { return reload_engine_menu_command(line); }
std::string reload_vr_menu_status_line() { return reload_engine_menu_status_line(); }
}  // namespace

constinit const FeatureHooks kReloadVrHooks{
    .key      = "reloadvr",
    // The magazine-hold and belt-spot calibrations: armed from the menu, their trigger and stick eaten.
    .menu_command      = &reload_vr_menu_command,
    .menu_status_line  = &reload_vr_menu_status_line,
    .xinput_after_calib_trigger = &reload_vr_xinput_cal,
    .arm_hide_held_off = &reload_vr_arm_hide_held_off,
    // RELOADHOLD (ReloadHold.hpp): the weapon held still through a manual reload under the base
    // mod's own arm driver. Its own key, compiled default 0, so these four are dead weight until a
    // cfg turns it on; they are on this table because the hold is a sub-behaviour of this reload.
    .pa_anim_gates     = &reload_hold_pa_anim_gates,
    .pa_rig_target     = &reload_hold_pa_rig_target,
    .pa_aim_wrist_note = &reload_hold_pa_aim_wrist_note,
    .pa_aim_wrist_keep = &reload_hold_pa_aim_wrist_keep,
    .pa_support_hand   = &reload_vr_pa_support_hand,
    .enabled  = &reload_vr_enabled,
    // No SVC_WEAPON_OBJECT: the reload reads the round count through the game's own GetMagazine
    // (core/reload/Magazine.hpp), not through the Blam weapon object the sim thread resolves.
    .services = SVC_FIRE_INPUT | SVC_MARKER_ANCHOR | SVC_HIDDEN_RELOAD | SVC_MANUAL_RELOAD_AVAILABLE,
};

} // namespace halo
