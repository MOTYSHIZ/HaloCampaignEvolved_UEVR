#pragma once

// THE SHARED RELOAD ENGINE. Core machinery, running while reloadvr or slidevr is enabled.
//
// The author's gesture reload (Gesture.cpp) stays his: its state machine, its reload key, its belt and
// its seat. The engine adds to it through named hooks (features/hooks/GestureHooks.hpp, HolsterHooks.hpp,
// TwoHandHooks.hpp) and runs its own ticks: the weapon's own magazine, the well and the slide into it,
// the per-weapon reload state, the rack, the pump, the chamber and the phantom round, the hidden reload's
// display, the reload sound and animation holds.
//
// The branches read AVAILABILITY, never a feature's master key: reloadvr publishes the manual magazine
// reload (SVC_MANUAL_RELOAD_AVAILABLE), slidevr the rack (SVC_RACK_AVAILABLE). Rack alone, manual alone,
// both, or neither (the engine is off and the author's reload runs as he shipped it).

#include "Gesture.hpp"   // ReloadState
#include "Math.hpp"      // Vec3
#include "uevr/API.hpp"

#include <atomic>

namespace halo {

// ---- AVAILABILITY (core/Services.hpp). Any thread.
bool reload_manual_available();   // a feature publishes the manual magazine reload
bool reload_rack_available();     // a feature publishes the rack
bool reload_engine_active();      // either: the engine runs
// Game thread: the session is networked (co-op), checked at most every 2 s.
bool net_session_is_coop();

// ---- PUBLISHED
extern std::atomic<long long> g_am_shot_at;   // steady_clock ticks of the last shot the game's count showed (0 = none)
extern std::atomic<bool> g_slide_zone_hot;   // the off hand is inside a live rack zone (the two-handed holds must not latch)
// THE SLIDE. Once the held magazine comes inside the capture radius, it leaves the hand and
// travels into the well over reload_slide_ms, landing on the weapon's own magazine transform.
// Published for the belt-mag marker (Holster.cpp) to render: t in [0,1] while sliding, < 0
// otherwise; target = world location + UE rotator of the well (rot_valid false = keep the hand's
// rotation and slide position only, the fallback well has no orientation of its own).
extern std::atomic<float> g_reload_slide_t;
extern std::atomic<float> g_reload_slide_x, g_reload_slide_y, g_reload_slide_z;
extern std::atomic<float> g_reload_slide_pitch, g_reload_slide_yaw, g_reload_slide_roll;
extern std::atomic<bool>  g_reload_slide_rot_valid;
// The first-person pose hold the rack and the hidden reload request (the palette weapon applies it).
// Steady clock ticks, 0 = none.
extern std::atomic<long long> g_reload_pose_hold_until;
void reload_pose_hold(int ms);   // 0 clears
// RELOADPOSEFREEZE (doctrine at the Config key). TRUE while the published VR pose should be left
// exactly where it is, because a manual reload is running and the gesture would otherwise drag the
// weapon placement about. A SUB-BEHAVIOUR OF MANUAL RELOAD: false whenever reloadvr is off, whatever
// the rack is doing, and false with the key off. Asked by whoever publishes the pose, at the instant
// it would publish it, on the game thread -- the answer and the pose are then one snapshot, and no
// copy of the window can go stale between the two.
bool reload_pose_freeze_wanted();
// RELOADHOLD's window (doctrine at the Config key, definition beside reload_pose_freeze_wanted).
// The same "a manual reload is running" window, for the arm driver whose weapon the pose freeze
// above cannot reach. Published rather than asked, because its reader is the base mod's palette
// builder on the SIM thread: `busy` is the level, `edge_ticks` the steady_clock instant it last
// changed, and one read of the pair is one snapshot -- the reader derives its ramp from the age of
// that edge instead of running a clock of its own.
struct ReloadHoldWindow { bool busy; long long edge_ticks; };
void             reload_hold_window_publish();   // game thread, once a tick
void             reload_hold_note_seat();        // the magazine was just fully seated
ReloadHoldWindow reload_hold_window();           // any thread
// ---- HAPTICS (core/reload/ReloadHaptics.cpp). Hands: 0 left, 1 right.
int  reload_gun_hand();
void reload_haptic_raw(int hand, float seconds, float amp);                     // no keys: the rack keeps its own pulses
void reload_haptic_step(const char* step, int hands, float seconds, float amp); // hands: bit 1 left, bit 2 right; reloadhaptic*
void reload_rumble_tick();                                            // game thread, once a tick, after reload_hold_window_publish
void reload_rumble_set_state(uint32_t user_index, void* vibration);   // the XInputSetState callback, after UEVR's own pulse
// Render path (once per frame, from the stereo callback -- which runs on the GAME thread, measured
// 2026-11-11: same thread id as the engine tick): the weapon's ammunition frame is written to 0 while
// the hidden reload is pending, after the game's own tick has set it. A property write, no UFunction
// call (the dev build's display hunt adds some).
void gesture_render_tick();

// ---- HOOK IMPLEMENTATIONS (dispatched by src/features/FeatureList.cpp). Game thread unless noted.
void reload_engine_tick_begin(float dt, bool active);   // restore windows always, the ticks while active
// The MagHeld hook (the magazine by animation): 0 = not ours, 1 = handled this tick, 2 = the seat is ours.
int  reload_engine_ma_held(bool grip, bool have_left, const Vec3& hand_l);
// A reload tap while a magazine is gripped on the gun but not released (magazine.gripBeforeRelease): true = it released it.
bool reload_engine_ma_grip_release();
// The reload button would release a locked-back slide now (any thread): its tap is kept from the game while it holds.
bool reload_engine_bolt_release_ready();
// The AIM hand's trigger, for the grab-zone calibration's save (the XInput hook eats it while that runs).
void reload_engine_cal_input_aim(bool trigger);
void reload_engine_disabled();
void reload_engine_update_begin();
void reload_engine_timed_out();
void reload_engine_swap_cancel();
bool reload_engine_grip_held();
// The fetch hand, and the ONE SNAPSHOT rule applied to it (zonesnap). `hand_l` is IN/OUT: the
// caller passes its own live read and, with the snapshot on, gets the snapshot's fetch hand back,
// so the seat test and the belt grab measure the same instant the zones were built from. The
// difference between the two reads is kept and printed on the RELOAD held line.
bool reload_engine_fetch_pose(bool pose_ok, Vec3* hand_l, const Vec3* head_p);
void reload_engine_weapon_before_press();
bool reload_engine_press_ignored();
void reload_engine_press_accepted();
bool reload_engine_belt_grab_ok(bool belt);
void reload_engine_grabbed(const Vec3& hand);
bool reload_engine_seat(bool have_left, const Vec3& hand_l, const Vec3* hand_r_p, const Vec3* head_p);
void reload_engine_state_set(ReloadState prev, ReloadState next);
int  reload_engine_fire_suppressed();   // any thread
void reload_engine_gesture_reset();
void reload_engine_ticks(bool poses_ok, const Vec3& hpos);
// The engine switched off (both availabilities gone): every lock, record, hidden part and marker let go.
void reload_engine_released();
// Every rendered frame, game thread (the stereo view callback): a dropped magazine is put where its physics box is.
void reload_drop_frame();
// Every rendered frame, game thread (the stereo view callback), before anything placed from the gun: a gun posed from
// its own animation gets its body lock from the bones about to be drawn (reloadbodyrender).
void reload_body_frame();
// A reload is in progress: the engine runs and the magazine is out, the seat is pending, or the lock
// waits for the rack. Game thread.
bool reload_engine_reload_busy();

// THE SUPPORT HAND'S PART IN A MANUAL RELOAD, sampled once a game tick for the first-person pose build
// (Player IK, the sim thread): features/reloadvr turns it into palettearm's SupportHandAsk. Any thread.
struct ReloadHandNow {
    int   held = 0;          // what the support hand holds: 0 nothing, 1 a magazine, 2 a shell
    int   place = 0;         // halo_vr_reloads.json rack.hand: 0 free, 1 pump (the foregrip), 2 the charging-handle grip;
                             // 3 the shell going in through the load port (the hand taken along it)
    bool  on_rack = false;   // it works the rack part now (the grab, or the shotgun's support grip on the pump)
    float pull_u = 0.0f;     // how far the rack is drawn back, palette units along the barrel
    bool  no_action = false; // the game's own reload, or the pump inside a held-still weapon's shot, is playing
    int   shape = 0;         // how the fingers hold it (halo_vr_reloads.json handShape, auto resolved): 1 magazine, 2 pinch, 3 fist
    float push_u = 0.0f;     // a pinched shell going home: 0 the pinch .. 1 pushed in (eases on to 1 as it loads)
    float path_u = 0.0f;     // place 3: along the port, 0 at the door .. 1 home
    long long path_t0 = 0;   // place 3: the push's start (steady clock count, 0 = none), its length (ms), the share onto the door
    float path_ms = 0.0f, path_onto = 0.0f;
    bool  anchor_ok = false; // place 2: the gripped point of the weapon's own rack part, weapon marker frame, palette units
    float anchor[3] = {0.0f, 0.0f, 0.0f};
    float follow[12] = {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};   // place 4: the wrist's move, its own frame
    bool  follow_gun_ok = false;   // place 4 on a magazine on the gun: the wrist in the weapon marker's frame (palette units)
    uint32_t follow_gun_key = 0;   // ...worked out on this weapon (a hash of weapon_key)
    float follow_gun[12] = {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
    bool  hoff_apply = false;   // the held item's hand offset on the controller (handOffset), palette units and axes
    float hoff[12] = {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
    bool  hoff_freeze = false;  // the hold calibration's grip: the hand stays where it is
    // Frames of the game's own reloads the player chose (palettearm/PoseLibrary.hpp; -1 = the built-in shapes and grip):
    // the held item's (handPose, or the hold calibration's scrub) and the rack grip's (rack.handPose, or its calibration's).
    int   finger_pose = -1;
    int   grip_pose = -1;
    int   grip_pose2 = -1;      // the next frame of grip_pose's clip, blended toward by grip_blend (0..1); -1 = none
    float grip_blend = 0.0f;
    int   replay_pose = -1;     // the slide-grab calibration: the grip frame played whole on the arms (-1 = none)
    // The grip from the player's own hand (rack.handGrip): the wrist from the part's grip point, marker frame, palette
    // units, then its forward / left / up. And the slide-grab calibration's "your own hand": send the hand on the gun back.
    bool  hand_grip_ok = false;
    float hand_grip[12] = {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
    bool  grip_note = false;
    float grip_off[3] = {0.0f, 0.0f, 0.0f};   // the nudge on a grip from an animation (rack.handPoseOffset), marker frame, palette units
    char  pose_override[48] = {};             // a pose by name from halo_vr_handposes.json over the fingers (handPoseOverride); "" = none
};
ReloadHandNow reload_engine_hand_now();
// The rack has work now (a lock waiting, a slide locked back, an empty gun, a reload, nothing chambered). Any thread.
bool reload_engine_rack_has_work();
// A pump stroke just ended, or a magazine that is the support grip (twoHandNeedsMagazine) just seated, with the support
// grip still closed on it: the two-handed hold may take that grip although it is older than the hold's grab window
// (palettearm/TwoHand.cpp, via features_two_hand_handover).
bool reload_engine_two_hand_handover();
// The hold calibration's freeze, from the Player IK build: where the frozen wrist sits on the controller now
// (palette units and axes): position, then forward, left, up. Any thread.
void reload_engine_cal_hand_offset_note(const float note[12]);
// The slide-grab calibration's "your own hand": the free support wrist on the gun now, in the weapon marker's frame
// (palette units, then forward / left / up). Any thread.
void reload_engine_cal_grip_note(const float note[12]);
// THE SHOT TRIMMED TO ITS RECOIL (halo_vr_reloads.json shotAnimTrimMs): how much of the game's shot motion the drawn gun still takes, 1 = all
// of it, 0 = none (after the recoil, on a weapon whose rack the hand owns). Any thread.
float reload_engine_shot_recoil_gain();

// THE MAGAZINE-HOLD, BELT-SPOT AND SLIDE-GRAB CALIBRATIONS (core/reload/Engine_calib.inl), armed from the settings
// menu: "reloadcal:hold" (the magazine in the hand, for the weapon in hand), "reloadcal:belt" (where the belt magazine
// hangs, for every weapon), "reloadcal:grip" (the hand on the rack part, for the weapon in hand), "reloadcal:off".
// The status line is "reloadcal=<0 off, 1 hold, 2 belt, 3 grip>".
bool reload_engine_menu_command(const std::string& line);
std::string reload_engine_menu_status_line();
int  reload_engine_cal_mode();                 // any thread
// A calibration runs: the off hand's grip is its own, so nothing else may take it (game thread).
bool reload_engine_off_grip_owned();
// The support hand is busy with ammunition or a calibration: no two-handed hold may start (game thread).
bool reload_engine_support_hand_busy();
// The reload has the gun or the hands: a reload under way, a magazine posing the gun, the pose hold, a rack held, a
// calibration. Read from the arm build (features_pa_reload_owns_hands).
bool reload_engine_owns_hands();
void reload_engine_owns_hands_publish();   // game thread, once a tick: the answer the call above reads
// The off hand is holding something for the reload: the cover, a charge handle, a magazine on the gun or in the hand, or a
// calibration. An open cover or a magazine left out with the hand empty does not count. Any thread (published per tick).
bool reload_engine_hand_gripping();
// The game's hidden reload is running, was just sent, or is still owed to a magazine already in. Any thread.
bool reload_engine_hidden_reload_busy();
// The off hand grips a magazine still in the gun that waits for its release (magazine.pullNeedsRelease with
// gripInWell): the reload button, or the off hand's trigger, lets it come out. Any thread (published per tick).
bool reload_engine_mag_grip_locked();
// The XInput hook's sample of the off hand's trigger and stick left/right, while a calibration runs.
void reload_engine_cal_input(bool trigger, float stick_x, float stick_y);
// DEV BUILDS ONLY (an empty stub otherwise): drive the reload without hands, for headless tests.
// "drop" (the reload tap), "grab" (the fresh magazine taken, grip held), "seat" (the seat completes),
// "cancel" (the same magazine back in), "rack". Game thread.
void reload_engine_dev_step(const char* step);

// HOW EACH WEAPON RELOADS (halo_vr_reloads.json, core/reload/ReloadWeapons.hpp). init once at startup
// (writes the built-in table if the player has no file); poll from the config poll. Game thread.
void reload_weapons_init(const char* path);
void reload_weapons_poll();
// A weapon loaded by the shell: its belt pouch is open (Idle, room in the tube, a shell to load), and a
// fresh grip in it takes a shell. `grip_held` is the fetch hand's grip, already refused while two-handed.
bool reload_engine_pouch_open();
// The belt has a magazine to take: a round left for one, as the player is shown them (an unknown count says yes).
bool reload_engine_belt_stocked();
bool reload_engine_shell_grab(bool grip_held);

// The held weapon's OWN magazine mesh: the first-person gun is separate static mesh
// components on the skeleton's sockets, and one of them is the magazine. nullptr when the
// weapon has none (plasma weapons) or nothing is held. Exact per weapon, no survey.
uevr::API::UObject* reload_engine_mag_mesh(int* out_rank);   // rank 4
uevr::API::UObject* reload_engine_dev_held_mag();            // dev: the magazine copy drawn in the hand, or null
Vec3 reload_engine_mag_belt_point();
float reload_engine_mag_belt_radius();   // metres (real): the weapon's own belt reach, else reloadmagrad
// The belt magazine's turn from its plain hang (reloadmagbeltrot), as a rotation applied after the body's yaw.
Quat reload_engine_mag_belt_quat();
// THE BELT-SPOT CALIBRATION'S CARRY (Holster, the belt magazine block): while the gripped belt magazine is
// carried it rides the hand rigidly, turning with it, and the spot and turn being placed follow it. World cm
// and world rotations in; `plain_q` is the belt's plain hang (the body's yaw); anchor / yaw_cos / yaw_sin / hpos
// are the belt's own body frame. False = not carrying (place it as usual).
bool reload_engine_cal_belt_carry(const Vec3& hand_w, const Quat& hand_q, const Vec3& belt_w, const Quat& belt_q,
                                  const Quat& plain_q, const Vec3& anchor, float yaw_cos, float yaw_sin,
                                  const Vec3& hpos, Vec3* out_w, Quat* out_q);
// The belt magazine's grab zone, measured: one evidence line naming the frame of each side and
// re-deriving the drawn point's body-frame image, so the invariance is a number in the log.
void reload_engine_mag_zone_measured(float dist_m, const Vec3& hand_body, const Vec3& belt_body,
                                     const Vec3& anchor, float yaw_cos, float yaw_sin);
// The fetch hand in the belt's body frame, for the stow test (a spent magazine let go at the chest is put away).
void reload_engine_mag_stow_measured(const Vec3& hand_body, const Vec3& anchor, float yaw_cos, float yaw_sin);
bool reload_engine_mag_cands_stale(int rank);
// reloadmagpick: the rank scale, when to ask again, what may be drawn, what may latch, and the
// tick's last word on the marker. The rank passed in is the AUTHOR'S survey rank.
int  reload_engine_mag_rank(uevr::API::UObject* mesh, int his_rank);
bool reload_engine_mag_repick(const char* wk, const char* stored);
bool reload_engine_mag_pick_use(const char* wk, uevr::API::UObject* mesh, int his_rank);
bool reload_engine_mag_pick_final(uevr::API::UObject* mesh, int his_rank);
bool reload_engine_mag_resurvey(int rank);
void reload_engine_mag_drawn(uevr::API::UObject* m, bool wanted);
bool reload_engine_mag_in_hand(uevr::API::UObject* m, const Vec3& gpos, const Vec3& hpos, float pitchr, float yawr, float rollr);
// The render pass (once per frame, after the marker registry): the magazine held in the drawn hand is placed on the
// Wrist_L socket as read now (reloadheldrender).
void reload_engine_render_held();
// Dev (reloadflashtrace=1): the held magazine copy against the gun's own magazine, as the frame is drawn. Empty in release.
void reload_flash_render_trace();

} // namespace halo
