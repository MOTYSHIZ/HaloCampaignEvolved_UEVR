#pragma once

// ONE INTERFACE FOR EVERY FORK FEATURE.
//
// Each feature under src/features/<feature>/ defines exactly one FeatureHooks table and fills only
// the slots it uses. src/features/FeatureList.cpp lists every table in one explicit order and
// defines the dispatchers the author's files call at their hook points (declared per host file in
// src/features/hooks/). A dispatcher runs the non-null slots in list order, so the list order is the
// relative order of features at every hook point more than one feature uses.
//
// A slot runs on the thread and at the point its dispatcher is called from. The dispatcher
// declarations name both, and each slot below names its dispatcher.
//
// Tables hold function addresses only and are constant-initialised (constinit at the definition),
// so there is no static-initialisation order between features, the list and the dispatchers.

#include "Math.hpp"       // Vec3
#include "palettearm/PaletteMath.hpp"   // Mat3, Vec3: the palette build's weapon target and wrist slots
#include "uevr/API.h"     // UEVR_Vector3f
#include "uevr/API.hpp"   // uevr::API::UObject

#include <cstdint>
#include <cstdio>
#include <string>

struct _XINPUT_STATE;

namespace halo {

struct HeadClamp;   // core/EyeTrace.hpp
namespace palettearm { struct SupportHandAsk; }   // palettearm/ArmSolve.hpp
struct PalettePoseProvider;   // core/PalettePose.hpp
enum class HolsterSlot : int;   // Holster.hpp

struct FeatureHooks {
    // The feature's master key in the feature registry (Features.cpp).
    const char* key;

    // features_parse_key: a cfg key none of the author's parsers took. True = taken.
    bool (*parse_key)(const char* key, const char* val, double v);

    // features_game_tick_late: the late per-tick work.
    void (*game_tick_late)();

    // features_game_tick_after_offsets: per-tick work that follows the per-weapon offsets, with the
    // tick's dt.
    void (*game_tick_after_offsets)(float dt);

    // features_rig_lost: the stale rig guard just dropped the rig component and its parent.
    void (*rig_lost)();

    // features_scope_trigger_stood_down: true = the feature owns the scope, so the pane's left
    // trigger toggle stands down (the slot clears the edge state it is handed and the pane flag).
    bool (*scope_trigger_stood_down)(bool& s_down);

    // features_scope_pane_stands_down: true = the feature owns the scope, so the pane's bound
    // button toggle stands down.
    bool (*scope_pane_stands_down)();

    // features_game_tick_after_leash: per-tick work right after the HMD translation leash block.
    void (*game_tick_after_leash)();

    // features_stereo_post_eye: a clamp on the rendered eye, handed to the head-offset measurement
    // (core/EyeTrace.hpp). The first non-null clamp in list order is used.
    const HeadClamp* head_clamp;

    // features_xinput_raw_pad: the raw pad at the top of the XInput hook, after the fire input note.
    // The slot may modify the pad.
    void (*xinput_raw_pad)(_XINPUT_STATE* state);

    // features_game_tick_before_leash: per-tick work right before the HMD translation leash block.
    void (*game_tick_before_leash)();

    // features_leash_block_wanted: true = the feature needs the leash block to run even with the
    // author's leash (hmdleash) off.
    bool (*leash_block_wanted)();

    // features_leash_lateral: runs where the author's lateral leash is, with the plausible HMD pose
    // and the origin being built. True = the feature applied the lateral leash itself.
    bool (*leash_lateral)(const Vec3& hp, float& nx, float& ny, float& nz, bool& moved);

    // features_leash_vertical: runs where the author's vertical leash is. True = the feature owns the
    // origin's Y this tick (whether or not it moved it), so the vertical leash must not run.
    bool (*leash_vertical)(const Vec3& hp, const UEVR_Vector3f& so, float& ny, bool& moved);

    // features_xinput_before_brake: the pad in the XInput hook, right before the vehicle hard brake.
    void (*xinput_before_brake)(_XINPUT_STATE* state);

    // features_sim_unit_state_end: the end of the sim-thread unit state publish, with the unit.
    void (*sim_unit_state_end)(uintptr_t obj);

    // features_menu_command: one line of the settings menu's command file. True = handled.
    bool (*menu_command)(const std::string& line);

    // features_menu_status_line: the feature's line for the menu status file; empty = none.
    std::string (*menu_status_line)();

    // features_render_frame: once per rendered frame (stereo pre, eye 0), in the render pass.
    void (*render_frame)();

    // features_xinput_after_calib_trigger: the pad in the XInput hook, right after the calibration
    // menu's trigger eat.
    void (*xinput_after_calib_trigger)(_XINPUT_STATE* state);

    // features_sim_unit_state_radar: the sim-thread unit state publish, right after the throw dump
    // probe, with the unit.
    void (*sim_unit_state_radar)(uintptr_t obj);

    // features_widget_tint_mul: the gain multiplier the tint call in progress on this thread asked
    // for. The first non-null slot answers.
    float (*widget_tint_mul)();

    // features_game_tick_vehicle: the per-tick vehicle work, in palettewpn's per-tick block.
    void (*game_tick_vehicle)();

    // features_stereo_pre_eye_seat: the stereo pre callback per eye, after the aim convergence note,
    // with the engine's camera position and rotation. The slot may move the camera.
    void (*stereo_pre_eye_seat)(int index, UEVR_Vector3f* position, UEVR_Rotatorf* rotation, bool is_double);

    // features_stereo_view_override: the stereo pre callback per eye, before the view lock gate. True =
    // the slot set the view rotation itself and the callback returns. Handed a null rotation too.
    bool (*stereo_view_override)(UEVR_Rotatorf* rotation, bool is_double);

    // features_stereo_post_eye_rendered: the stereo post callback per eye, with the rendered eye, after
    // the aim convergence note.
    void (*stereo_post_eye_rendered)(int index, float ex, float ey, float ez);

    // features_xinput_note_buttons: the raw pad buttons in the XInput hook, before remapping.
    void (*xinput_note_buttons)(unsigned short buttons);

    // features_game_tick_after_blam_aim: per-tick work right after the dev aim hook's tick.
    void (*game_tick_after_blam_aim)();

    // features_holster_reset: the holster reset (level transition, menu, stand-down).
    void (*holster_reset)();

    // features_holster_mesh_sweep_period: the grenade mesh sweep period in ticks. The first non-null
    // slot answers.
    unsigned (*holster_mesh_sweep_period)();

    // features_holster_mesh_swept: a grenade mesh sweep finished; mf = the frag mesh (null = none).
    void (*holster_mesh_swept)(const void* mf);

    // features_holster_before_release: the holster tick right before its release edge, with the pouch
    // each hand is in and the hand and head poses.
    void (*holster_before_release)(HolsterSlot zone_g, HolsterSlot zone_p,
                                   const Vec3& pos, const Vec3& gpos, const Vec3& hpos);

    // features_sim_unit_state_grenades: the sim-thread unit publish, right after the unit evidence.
    void (*sim_unit_state_grenades)(uintptr_t obj);

    // features_sim_unit_state_after_radar: the sim-thread unit publish, right after the radar scan.
    void (*sim_unit_state_after_radar)(uintptr_t obj);

    // features_blam_create_before: the dev create_projectile hook, before the original call.
    void (*blam_create_before)(uintptr_t params);

    // features_blam_create_after: the dev create_projectile hook, after the original call, with its
    // return value.
    void (*blam_create_after)(uintptr_t params, uintptr_t cret);

    // features_gesture_reset: gesture_reset, after the reload engine's reset and before the melee reset.
    void (*gesture_reset)();

    // features_rig_resolve_wanted: the rig resolve gate in update(). True = resolve for this feature.
    bool (*rig_resolve_wanted)();

    // features_sim_record_written: drive_angles_impl (SIM THREAD, ~2600 calls/s), right after the aim
    // convergence bends the angles about to be written to the Blam control record.
    void (*sim_record_written)(float yaw, float pitch);

    // features_arm_driver_*: the author's arm driver arbiter (ArmDriver.cpp). A feature that adds an arm driver
    // mode names it, asks for it, reports it unavailable, tracks its own retry key, keeps it in step, notes the
    // active mode and releases with the arbiter. Called whether or not the feature is enabled: the arbiter
    // must be able to release a mode whose feature just switched off.
    const char* (*arm_driver_name)(int mode);
    int  (*arm_driver_mode_wanted)();
    bool (*arm_driver_mode_unavailable)(int wanted);
    bool (*arm_driver_key_changed)();
    void (*arm_driver_steady)(int active);
    void (*arm_driver_active)(int mode, bool switched);
    void (*arm_driver_release_all)(const char* why);

    // features_arm_hide_component: sweep_fp_meshes, per component; `enabled` is the feature's state (a hide the
    // feature applied is released even after it switched off). True = handled.
    bool (*arm_hide_component)(uevr::API::UObject* comp, bool hide, int mode, bool enabled);
    // features_arm_hide_held_off / features_arm_hide_needs_rig: arms_hide_update, while enabled.
    bool (*arm_hide_held_off)();
    bool (*arm_hide_needs_rig)();

    // palette_pose: the provider of core/PalettePose.hpp (the first non-null in list order).
    const PalettePoseProvider* palette_pose;

    // features_aim_forward: the aim derivation's palette branch, with the aim source rotation. True = the
    // forward was set (the drawn barrel); the palette's two-handed blend is then skipped. While enabled.
    bool (*aim_bore_forward)(const Quat& q_src, Vec3* fwd);

    // features_aim_reference_offset: update()'s aim reference restore (game thread). The feature may replace the saved
    // offset (degrees), its validity and the frame yaw added to it; write_frame_yaw is calib_frame_yaw_write(). True =
    // replaced. While enabled.
    bool (*aim_reference_offset)(float* yaw, float* pitch, bool* valid, float* frame_yaw, float write_frame_yaw);
    // features_aim_calibrated: update()'s Page Down store (game thread): the measured offset before the frame is
    // removed, and that frame yaw. True = the feature stored it and the author's store is skipped. While enabled.
    bool (*aim_calibrated)(float off_yaw, float off_pitch, float frame_yaw);

    // features_aim_direct_writing / _write_skipped / _written: the aim law's direct write. While enabled.
    void (*aim_direct_writing)(float wy, float wp);
    bool (*aim_direct_write_skipped)();
    void (*aim_direct_written)(float yaw, float pitch);

    // features_pose_latched: get_pose's read. True = served from a latched snapshot. While enabled.
    bool (*pose_latched)(UEVR_TrackedDeviceIndex idx, bool use_aim, uevr::API::VR::Pose* out);

    // ---- THE AUTHOR'S PLUGIN CALLBACKS (features/hooks/PluginHooks.hpp)
    // features_game_tick_after_blam_drive: update(), right after the shipping Blam aim write. While enabled.
    void (*game_tick_after_blam_drive)();
    // features_game_tick_before_vehicle: update(), after the per-weapon delta stage marker, before the vehicle hook. While enabled.
    void (*game_tick_before_vehicle)();
    // features_game_tick_after_vehicle: update(), right after the vehicle hook. While enabled.
    void (*game_tick_after_vehicle)(uint32_t tick);
    // features_game_tick_after_gestures: the engine tick, right after gesture_update. While enabled.
    void (*game_tick_after_gestures)(float dt);
    // features_engine_tick_start: the engine tick callback, after the start stage marker. While enabled.
    void (*engine_tick_start)();
    // features_engine_tick_end: the engine tick callback, after the hitch report. While enabled.
    void (*engine_tick_end)();
    // features_post_engine_tick: the post-engine tick callback. While enabled.
    void (*post_engine_tick)();
    // features_fp_weapon_live: the stick-mode detector: true = a first-person weapon is positively rendered. While enabled.
    bool (*fp_weapon_live)();
    // features_rig_parent_dropped: the PlayerController change, right after the rig parent is dropped. Always called.
    void (*rig_parent_dropped)();
    // features_rig_driver_stood_down: update(), the rig driver gate beside rig_enabled: true = the driver stands down. Always asked.
    bool (*rig_driver_stood_down)();
    // features_stereo_pre_eye_instruments: the stereo pre-callback's render pass, first. While enabled.
    void (*stereo_pre_eye_instruments)(int index);
    // features_render_refresh: the stereo pre-callback's render pass, eye 0, after the marker render place. While enabled.
    void (*render_refresh)();
    // features_stereo_pre_eye_meters: the stereo pre-callback's render pass, last. While enabled.
    void (*stereo_pre_eye_meters)(int index);
    // features_stereo_post_eye_sample: the stereo post-callback, before the eye note. While enabled.
    void (*stereo_post_eye_sample)(int index);
    // features_stereo_post_eye_late: the stereo post-callback, after the stamp publish. While enabled.
    void (*stereo_post_eye_late)(int index);
    // features_teardown: the plugin teardown, first after its log line. Always called.
    void (*teardown)();
    // features_aim_law_sampling: the XInput hook's aim law, before derive_ctrl_angles. While enabled.
    void (*aim_law_sampling)();
    // features_aim_law_sampled: the XInput hook's aim law, after the aim read. While enabled.
    void (*aim_law_sampled)(double ay, double ap);

    // features_reticule_render_publish_mode: the on-foot reticule's compositor publish: > 0 = a feature publishes
    // the reticle at render rate in that mode, and the tick publish stands down. While enabled.
    int (*reticule_render_publish_mode)();

    // features_game_tick_after_rig_driver: update(), right after the rig driver block. While enabled.
    void (*game_tick_after_rig_driver)(double aim_yaw, double aim_pitch, uint32_t tick);
    // features_stereo_post_eye_publish: the stereo post-callback, before the late instruments. While enabled.
    void (*stereo_post_eye_publish)(int index);

    // ---- THE BASE MOD'S FIRST-PERSON POSE BUILD (the SIM THREAD, armdriver 2 only). Each slot's
    // point, and why it sits where it does, is on its dispatcher in hooks/PaletteArmHooks.hpp.
    // features_pa_anim_gates: right after his animation gates are folded. RAISE ONLY. While enabled.
    void (*pa_anim_gates)(bool is_capture_bank, float& join_w, float& off_w, float& stock_w_all,
                          float& hold_w);
    // features_pa_rig_target: route (d), the rig weapon target as read, before anything consumes it. While enabled.
    void (*pa_rig_target)(bool is_capture_bank, bool have_rt, palettearm::Mat3& basis,
                          palettearm::Vec3& position);
    // features_pa_aim_wrist_note / _keep: bracketing his "the aim hand rides the gun" block. While enabled.
    void (*pa_aim_wrist_note)(bool is_aim, bool is_capture_bank, const palettearm::Vec3& wrist_target,
                              const palettearm::Mat3& desired_wrist);
    void (*pa_aim_wrist_keep)(bool is_aim, bool is_capture_bank, palettearm::Vec3& wrist_target,
                              palettearm::Mat3& desired_wrist);
    // features_pa_support_hand: once per pose build, before the support arm is placed: what a manual
    // reload asks of the support hand (what it holds, where on the gun it goes). While enabled.
    void (*pa_support_hand)(bool is_capture_bank, palettearm::SupportHandAsk& ask);

    // ---- RUNTIME STATE (every table fills these).
    // Whether the feature is enabled right now: its master key(s), read from g_cfg. Any thread.
    bool (*enabled)();
    // The core services the feature consumes (core/Services.hpp). A service runs while any enabled
    // feature declares it.
    uint32_t services;
    // Game thread, once, right after a config reload turned the feature off: release everything it
    // holds (overrides, markers, latches) so the author's code runs as if it had never been on.
    void (*released)();
};

} // namespace halo
