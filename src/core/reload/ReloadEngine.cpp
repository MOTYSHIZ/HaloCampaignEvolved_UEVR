#include "core/reload/ReloadEngine.hpp"
#include "core/registry/Features.hpp"   // features_menu_status_dirty: a calibration's end reaches the menu at once
#include "core/reload/Magazine.hpp"   // the game's own round count (GetMagazine)
#include "core/reload/AmmoModel.hpp"  // the player's own count (Engine_ammo_model.inl)
#include "core/reload/ReloadWeapons.hpp"   // how each weapon reloads by hand (Engine_weapons.inl)
#include "palettearm/PoseLibrary.hpp"
#include "palettearm/PaletteArm.hpp"        // Hand Pose Capture writes the hand pose file (palettearm_hand_pose_capture)      // the frames of the game's own reloads a hold or a grip is chosen from
#include "DevTools.hpp"                 // HALO_VR_DEV: the probes and dumps below compile out of player builds
#include "XrLayer.hpp"                  // xrlayer_reload_ring: the reload ring around the reticule (D2)
#include "XrText.hpp"                   // the calibrations tell their steps on the text panel
#include "core/reload/ReloadPrompt.hpp"  // the reload prompts: PULL / MAG / SHELL over what a stalled reload waits on
#include "core/config/CfgRead.hpp"
#include "addrcascade/AddressCascade.hpp"   // the Wwise functions found by signature when the known RVA does not hold
#include <thread>
#include "core/PalettePose.hpp"   // placement_aim_fix

#include "Gesture.hpp"
#include "HitTrace.hpp"               // hit_trace_passable_owners: a drop inside the Library's atmosphere shapes
#include "TwoHandAim.hpp"
#include "Holster.hpp"

#include "core/HiddenReload.hpp"   // g_wristhud_hide_cradle: the hidden reload hides the ammo cradle
#include "Config.hpp"
#include "core/FireInput.hpp"      // g_ft_fire_at: the reload family's fire timing
#include "Markers.hpp"            // the magwell insert marker rides the holster marker machinery
#include "Reticule.hpp"           // find_or_load_material, make_color_rt: the rack zone's see-through colour
#include "core/MarkerFaces.hpp"
#include "core/RoomTurn.hpp"       // a recenter: the snapshot waits it out
#include "core/Services.hpp"
#include "core/WeaponObject.hpp"   // the held weapon's object and the slide node
#include "core/WorldScale.hpp"     // the rack zone's reach, shown at the player's world scale
#include "core/host/GestureState.hpp"
#include "core/host/HolsterState.hpp"
#include "core/host/PluginState.hpp"     // in_menu: nothing is pressed again into a menu
#include "Math.hpp"
#include "MotionAimControl.hpp"
#include "Rig.hpp"                // fp_weapon_actor -- the mag hide walks its components
#include "UeObject.hpp"
#include "WeaponCalib.hpp"
#include "WeaponOffset.hpp"       // weapon_offset_current_class: the support grip zone's weapon (wpngrip)
#include <intrin.h>

#include <string>
#include <vector>
#include <algorithm>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <cwctype>

using uevr::API;

namespace halo {

std::atomic<bool> g_slide_zone_hot{false};   // read by TwoHand: the off hand is inside a live rack zone
std::atomic<float> g_reload_slide_t{-1.0f};
std::atomic<float> g_reload_slide_x{0.0f}, g_reload_slide_y{0.0f}, g_reload_slide_z{0.0f};
std::atomic<float> g_reload_slide_pitch{0.0f}, g_reload_slide_yaw{0.0f}, g_reload_slide_roll{0.0f};
std::atomic<bool>  g_reload_slide_rot_valid{false};
std::atomic<long long> g_reload_pose_hold_until{0};

bool reload_manual_available() { return service_active(SVC_MANUAL_RELOAD_AVAILABLE); }
bool reload_rack_available()   { return service_active(SVC_RACK_AVAILABLE); }
bool reload_engine_active()    { return service_active(SVC_MANUAL_RELOAD_AVAILABLE | SVC_RACK_AVAILABLE); }

void reload_pose_hold(int ms) {
    if (ms <= 0) { g_reload_pose_hold_until.store(0, std::memory_order_release); return; }
    const long long nowt = std::chrono::steady_clock::now().time_since_epoch().count();
    const long long span = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                               std::chrono::milliseconds(ms)).count();
    g_reload_pose_hold_until.store(nowt + span, std::memory_order_release);
}

API::UObject* load_asset_by_path(const char* path);   // Reticule.cpp (the ejected round's mesh, Engine_ammo_dump_magdrop.inl)

namespace {

// ---- THE AUTHOR'S RELOAD MACHINE, through the bridge (core/host/GestureState.hpp): every read and
// write lands on Gesture.cpp's own state, under the names the engine code has always used.
using clock_t_ = std::chrono::steady_clock;   // Gesture.cpp's clock, the same type
ReloadState& s_reload = *host::g_gesture_state.reload;
long long (*const now_ticks)() = host::g_gesture_state.now_ticks;
long long (*const ms_to_ticks)(int ms) = host::g_gesture_state.ms_to_ticks;
void (*const set_state)(ReloadState next, const char* why) = host::g_gesture_state.set_state;
const char* (*const state_name)(ReloadState s) = host::g_gesture_state.state_name;

// ---- THE ENGINE'S OWN RELOAD STATE
// The weapon whose magazine the in-flight reload belongs to (weapon_key at the Idle exit).
std::string s_reload_weapon;
// A MAGAZINE THAT IS OUT STAYS OUT ACROSS A WEAPON SWAP (from the headset, 2026-09-04): drop gun A's mag,
// swap to B, fire, swap back -- A still needs the whole reload. What the machine knew about A
// when it left the hand, by weapon key, restored when A returns.
struct WpnMem { std::string key; bool mag_out; int chamber_left; bool empty; bool lock_pending; bool true_empty; bool fwd_empty; };
WpnMem s_wpn_mem[8];
WpnMem* wpn_mem_find(const std::string& key) { for (auto& m : s_wpn_mem) if (!m.key.empty() && m.key == key) return &m; return nullptr; }
WpnMem* wpn_mem_slot(const std::string& key) { if (auto* m = wpn_mem_find(key)) return m; for (auto& m : s_wpn_mem) if (m.key.empty()) return &m; return &s_wpn_mem[0]; }
void wpn_mem_clear(const std::string& key) { if (auto* m = wpn_mem_find(key)) *m = WpnMem{}; }
bool s_restoring_mag_out = false;   // set_state must not drop a second magazine on a restore
static Vec3             s_grab_pos{};            // the fetch hand (VR room) where it took the magazine or shell
static bool             s_grab_live = true;      // false: a dev grab, which the hand must never seat on its own
// A GRIP CLOSED THROUGH A LOAD ON A WEAPON WHOSE LOADS DO NOT HAND OVER (halo_vr_reloads.json loadGripHolds false, the
// shotgun): the two-handed hold is refused until that grip opens (reload_engine_support_hand_busy).
static bool             s_load_grip_block = false;
bool s_reload_on = true;   // one release on the off edge (at a boot with reloadvr 0 there is nothing to release)
// A reload tap made while a reset's window held the tick, dropped at the next press test. Declared
// here because reload_release_windows (the reload state fragment) sets it and the press test below reads it.
bool s_reset_drop_tap = false;
// When that reset last held the tick. The drop is only for a tap that belongs to the reset: one made
// during it, or released within kResetTapMs of its end. It used to wait for the NEXT tap whenever
// that came, so every loading screen, cutscene, death or ride silently ate the player's next
// reload press, however much later ("why do i have to hit reload twice", 2026-09-24: 121 resets
// during one loading screen, then the first reload press after it did nothing).
long long s_reset_drop_at = 0;
constexpr int kResetTapMs = 300;

// ================================================================ THE SNAPSHOT (zonesnap)
//
// ONE INSTANT, ONE SEQUENCE NUMBER, EVERY DECISION. Doctrine and the measured numbers are in
// ConfigFields.inl on zonesnap. Everything the rack zone, the magazine well and their two
// markers need is sampled here, once per engine tick, before the reload state machine runs; the
// tests then read this and nothing else, so no decision can mix two moments. Declared before the
// engine's own fragments because both of them consume it (the well marker in
// Engine_mag_anim_sound.inl, the rack in Engine_rack.inl).
struct ZoneSnap {
    unsigned seq = 0;            // which snapshot this is: a consumer logs it, never re-samples
    bool  poses_ok = false;      // the head and both hands resolved: the tests may use this snapshot
    Vec3  head{};                // HMD, room metres
    Quat  head_q{};              // ...and its rotation
    Vec3  aim{};  Quat aim_q{};  // the AIMING hand, aim pose (the frame the weapon is placed on)
    Quat  aim_fix{};             // the placement's own fix on that pose, resolved once here
    Vec3  r{}, u{}, f{};         // the aim-fixed frame: right, up, forward
    Vec3  off{};  Quat off_q{};  // the OTHER hand, grip pose (the hand that racks and fetches)
    Vec3  cam{};  bool cam_ok = false;     // the game camera at this instant
    Vec3  part{}; bool part_ok = false;    // the rack part's world centre, read IN this snapshot
    void* part_key = nullptr;              // which component that centre came from (the learn key)
    Vec3  well{}; bool well_ok = false;    // the magazine component's world location, read IN this snapshot
    Vec3  well_rot{}; bool well_rot_ok = false;
    bool  wpn_ok = false; Quat wpn_q{};    // the DRAWN weapon's rotation as the placement published it (mode 2)
    float cam_travel = 0.0f;     // the camera's travel since the previous snapshot, metres (mode 3)
    // The view was recentered a moment ago: the hands are mapped with the new turn while the gun's parts, read back
    // from the engine, may still stand where the old one put them. Nothing compares the two while this is set.
    bool  turn_settling = false;
};
ZoneSnap s_snap;
// Whether the snapshot rule is in force. Off = every consumer keeps its inherited newest-value reads.
bool zone_snapshot_on() { return g_cfg.zone_snap != 0; }
// Filled by the fragments below (each owns the objects it reads).
bool sl_part_world_now(Vec3* out, void** key);
bool mag_well_world_now(Vec3* loc, Vec3* rot, bool* rot_ok);
// The room<->world pair the gesture tests share, declared here because the well marker (the
// fragment above) draws through it and it is defined in the rack fragment below.
Vec3 reload_hand_world(const Vec3& hand_room, const Vec3& head_room);
Vec3 reload_world_room(const Vec3& world, const Vec3& head_room);

// ================================================================ THE HANDS' WORLD MOTION (reloadmagthrow, reloadejectinherit)
//
// What a magazine or a round leaves WITH when it leaves the hand or the gun. Each engine tick, from the snapshot, each
// hand's frame is written down IN THE WORLD (its origin and three axes, UE cm): the room pose through the same
// room-to-world map the held magazine is placed by, at that tick's camera and view yaw. A point that rode a hand -- the
// magazine in it, the magazine well of the gun it holds -- then has a world position at each of the last few ticks, and
// its velocity is their difference over about 70 ms (the smoothing: one average over the window, at tick rate).
//
// DIFFERENCED IN THE WORLD, the result already holds the player's walking, falling and turning. Nothing is added for the
// pawn, so nothing is counted twice. The camera's travel over the same window is taken off only to clamp what is left
// (the hand's own share: a tracking glitch must not launch a magazine) and is put straight back, unclamped, so a
// magazine dropped in a fast fall still falls with the player. A snap turn or a teleport inside the window ends it there.
// Game thread; arithmetic only, no engine call.
struct HandFrame { Vec3 o{}, e[3]{}; };
struct MotionSample { long long at = 0; HandFrame aim{}, off{}; Vec3 cam{}, room_x{}; };
constexpr int kMotionRing = 8;
MotionSample s_motion[kMotionRing];
int s_motion_i = 0;
void hand_motion_sample() {
    if (!s_snap.poses_ok || !s_snap.cam_ok) return;   // a gap: the samples before it age out of the window
    if (!g_cfg.mag_drop || (g_cfg.reload_mag_throw <= 0.0f && g_cfg.reload_eject_inherit <= 0.0f)) return;
    // A recenter swings both hands about the head at once, which is not a throw: no difference is taken across it.
    if (s_snap.turn_settling) { for (MotionSample& m : s_motion) m.at = 0; return; }
    s_motion_i = (s_motion_i + 1) % kMotionRing;
    MotionSample& m = s_motion[s_motion_i];
    auto world = [](const Vec3& room) { return holster_room_to_world_at(room, s_snap.head, s_snap.cam); };
    auto frame = [&](const Vec3& p, const Quat& q, HandFrame* f) {
        f->o = world(p);
        const Vec3 ax[3] = {quat_rotate(q, Vec3{1.0f, 0.0f, 0.0f}), quat_rotate(q, Vec3{0.0f, 1.0f, 0.0f}), quat_rotate(q, Vec3{0.0f, 0.0f, 1.0f})};
        for (int i = 0; i < 3; ++i) {
            const Vec3 w = world(Vec3{p.x + ax[i].x, p.y + ax[i].y, p.z + ax[i].z});
            f->e[i] = Vec3{w.x - f->o.x, w.y - f->o.y, w.z - f->o.z};
        }
    };
    frame(s_snap.aim, s_snap.aim_q, &m.aim);
    frame(s_snap.off, s_snap.off_q, &m.off);
    const Vec3 h0 = world(s_snap.head), h1 = world(Vec3{s_snap.head.x + 1.0f, s_snap.head.y, s_snap.head.z});
    m.room_x = Vec3{h1.x - h0.x, h1.y - h0.y, h1.z - h0.z};
    m.cam = s_snap.cam;
    m.at = now_ticks();
}
// The velocity of the world point `p` (UE cm) as it rode a hand over the window ending now. aim_hand: the hand that holds
// the gun, else the other. v: UE cm/s = the camera's travel x carry_k + the hand's own share (clamped to
// reloadmagthrowmax) x hand_k. w_deg (may be null): the hand's turn, degrees a second about the world's axes, x hand_k.
// False when the window holds no two ticks to difference (tracking lost, a turn or teleport just now): the caller
// leaves the body at rest, as it was before these keys.
bool hand_motion_at(bool aim_hand, const Vec3& p, float carry_k, float hand_k, double v[3], double w_deg[3]) {
    const MotionSample& now = s_motion[s_motion_i];
    const long long nowt = now_ticks();
    auto secs = [](long long a, long long b) { return std::chrono::duration<double>(clock_t_::duration(a - b)).count(); };
    if (now.at == 0 || secs(nowt, now.at) > 0.1) return false;
    const MotionSample* old = &now;
    for (int k = 1; k < kMotionRing; ++k) {
        const MotionSample& s = s_motion[(s_motion_i - k + kMotionRing) % kMotionRing];
        const double step = s.at != 0 ? secs(old->at, s.at) : 0.0;
        if (step <= 0.0 || step > 0.08 || secs(now.at, s.at) > 0.09) break;
        // A snap turn (the room swung more than ~12 degrees in one tick) or a teleport (the camera over 80 m/s).
        const double la = std::sqrt((double)s.room_x.x * s.room_x.x + (double)s.room_x.y * s.room_x.y + (double)s.room_x.z * s.room_x.z);
        const double lb = std::sqrt((double)old->room_x.x * old->room_x.x + (double)old->room_x.y * old->room_x.y + (double)old->room_x.z * old->room_x.z);
        const double dot = (double)s.room_x.x * old->room_x.x + (double)s.room_x.y * old->room_x.y + (double)s.room_x.z * old->room_x.z;
        if (!(la > 1e-3) || !(lb > 1e-3) || dot / (la * lb) < 0.978) break;
        const double cx = old->cam.x - s.cam.x, cy = old->cam.y - s.cam.y, cz = old->cam.z - s.cam.z;
        if (std::sqrt(cx * cx + cy * cy + cz * cz) > 8000.0 * step) break;
        old = &s;
    }
    const double dt = secs(now.at, old->at);
    if (old == &now || dt < 0.015) return false;
    const HandFrame& f1 = aim_hand ? now.aim : now.off;
    const HandFrame& f0 = aim_hand ? old->aim : old->off;
    const double cm = (double)uevr_cm_per_metre();
    // Where the point sits in the hand's frame now, and so where it was when the window began. A point further from
    // the hand than an arm's reach is not riding it: the hand's own origin stands in.
    double r[3] = {(double)p.x - f1.o.x, (double)p.y - f1.o.y, (double)p.z - f1.o.z};
    if (!(r[0] * r[0] + r[1] * r[1] + r[2] * r[2] < (0.8 * cm) * (0.8 * cm))) r[0] = r[1] = r[2] = 0.0;
    double was[3] = {f0.o.x, f0.o.y, f0.o.z}, n1[3][3], n0[3][3];
    for (int i = 0; i < 3; ++i) {
        const double e1[3] = {f1.e[i].x, f1.e[i].y, f1.e[i].z}, e0[3] = {f0.e[i].x, f0.e[i].y, f0.e[i].z};
        const double l1 = e1[0] * e1[0] + e1[1] * e1[1] + e1[2] * e1[2], l0 = e0[0] * e0[0] + e0[1] * e0[1] + e0[2] * e0[2];
        if (!(l1 > 1e-6) || !(l0 > 1e-6)) return false;
        const double along = (r[0] * e1[0] + r[1] * e1[1] + r[2] * e1[2]) / l1;
        for (int c = 0; c < 3; ++c) { was[c] += along * e0[c]; n1[i][c] = e1[c] / std::sqrt(l1); n0[i][c] = e0[c] / std::sqrt(l0); }
    }
    const double carry[3] = {((double)now.cam.x - old->cam.x) / dt, ((double)now.cam.y - old->cam.y) / dt, ((double)now.cam.z - old->cam.z) / dt};
    double own[3] = {((double)f1.o.x + r[0] - was[0]) / dt - carry[0], ((double)f1.o.y + r[1] - was[1]) / dt - carry[1], ((double)f1.o.z + r[2] - was[2]) / dt - carry[2]};
    const double top = (double)std::clamp(g_cfg.reload_mag_throw_max, 1.0f, 50.0f) * cm;
    const double sp = std::sqrt(own[0] * own[0] + own[1] * own[1] + own[2] * own[2]);
    if (sp > top) for (double& c : own) c *= top / sp;
    for (int c = 0; c < 3; ++c) v[c] = carry[c] * carry_k + own[c] * hand_k;
    if (!std::isfinite(v[0]) || !std::isfinite(v[1]) || !std::isfinite(v[2])) return false;
    if (w_deg != nullptr) {
        // The turn between the two frames, M = now x old^T, as an axis times its angle. Both frames are mirrored the
        // same way by the room-to-world map, so M is a proper rotation of the world.
        double M[3][3] = {};
        for (int a = 0; a < 3; ++a) for (int b = 0; b < 3; ++b) for (int i = 0; i < 3; ++i) M[a][b] += n1[i][a] * n0[i][b];
        const double s[3] = {0.5 * (M[2][1] - M[1][2]), 0.5 * (M[0][2] - M[2][0]), 0.5 * (M[1][0] - M[0][1])};
        const double sn = std::sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
        const double ang = std::atan2(sn, 0.5 * (M[0][0] + M[1][1] + M[2][2] - 1.0));
        double rate = sn > 1e-9 ? ang / dt * (180.0 / 3.14159265358979323846) : 0.0;   // degrees a second
        if (rate > 1800.0) rate = 1800.0;   // five turns a second: past any wrist
        for (int c = 0; c < 3; ++c) { w_deg[c] = sn > 1e-9 ? s[c] / sn * rate * hand_k : 0.0; if (!std::isfinite(w_deg[c])) w_deg[c] = 0.0; }
    }
    return true;
}
// THE MAGAZINE BY ANIMATION (Engine_mag_anim.inl, included further down): what the code before it calls.
bool ma_press();
bool ma_pulling();           // Engine_mag_anim.inl: the hand has a magazine on the gun, pulling or gripping it
bool ma_grip_locked();       // Engine_mag_anim.inl: ...only gripping it, not yet released
unsigned s_ma_hide_at = 0;   // the tick a magazine was taken on the gun; its own is hidden once the drawn one is placed
void shot_kick_fire();   // below, with the belt lists: the gun hand's kick for a shot
bool cover_tick(const Vec3& hand, const Vec3& zone, float zone_r, const Vec3& up, bool grip, bool pressed);   // Engine_mag_anim.inl
bool ma_eject_on_drop();
void ma_on_seat(bool spent);
void ma_on_state(ReloadState prev, ReloadState next);
int  ma_held(bool grip, bool have_left, const Vec3& hand_l);
bool hc_belt_hint_placing();   // Engine_hint_cal.inl: the MAG or SHELL hint is being placed
bool ma_held_place(const Vec3& carried_p, const Quat& carried_q, Vec3* place, Quat* q);
bool ma_hand_follows();
bool ma_hand_busy();
bool ma_on_gun();
bool ma_cover_hand();   // the hand is lifting or shutting a cover (Engine_mag_anim.inl)
bool cover_grip_anchor(const reloadweapons::Weapon& w, float out[3], bool with_zone);
int  cover_grip_pose(const reloadweapons::Weapon& w, int* second, float* blend);   // the cover's grip frame by time (-1 none)
void ma_tick();
void ma_body_render_frame();
bool ma_fire_blocked();
bool ma_two_hand_blocked();
bool ma_well_override(Vec3* loc, Vec3* rot, bool* rot_ok);
bool ma_owns_mag_hide();
bool ma_take_spent();
void ma_reset(const char* why);
// THE CHARGE HANDLE BY ANIMATION (chargeHandle.anim, Engine_mag_anim.inl): the gun posed from the pull while the hand works it.
void rk_tick();
bool rk_posed();
void grip_zone_tube_tick();   // Engine_calib.inl
void belt_zone_tick();        // Engine_calib.inl: the belt magazine's grab zone, drawn
void stow_zone_tick();        // Engine_calib.inl: the chest stow zone, drawn
void prompt_note_rack(bool due, bool held, const Vec3& zone_room, const Vec3& aim_room, const Quat& aim_q, int aim_index,
                      const Vec3& world);   // Engine_prompt.inl: the rack's prompt state, each tick
void prompt_tick();                                               // Engine_prompt.inl: the prompt wanted now
void hint_outline_release();                                       // Engine_hint_outline.inl: every outline goes
void chl_release();                                                // Engine_chamber_round.inl: the lifted round back
void ch_hide();                                                    // Engine_chamber_round.inl: the shown chambered round
void receiver_zone_tick();    // Engine_calib.inl: the receiver's zone (port or well), drawn
// Set by reload_release_all (the manual reload switched off) around its ma_reset: the gun's hand-back must not start a
// hold of the game's reload animation then, because nothing would end it with the reload off.
bool s_ma_switching_off = false;
void ma_weapon_arrived();
bool cal_running();   // a reload calibration runs (below the calibration state)
// THE ZONE CALIBRATION (mode 10, Engine_calib.inl): the zone being moved, read live by the rack and the magazine.
bool cal_zone_rack(float* back, float* up, float* right, float* radius);
void cal_zone_rack_axes(const Vec3& f, const Vec3& r, const Vec3& u);
bool cal_zone_mag(float off[3], float* radius);
void stow_zone_now(float z[5]);   // Engine_calib.inl: the stow cylinder (right, up, back, radius, height; body frame, m)
bool stow_hand_in(bool* fresh);   // Engine_calib.inl: the fetch hand inside it this tick
bool cal_lock_back(float* cm);   // Engine_calib.inl: the locked-back calibration's distance while it runs

#include "core/reload/Engine_weapons.inl"   // halo_vr_reloads.json: how each weapon reloads by hand

#include "core/reload/Engine_mag_anim_sound.inl"   // the weapon's own magazine, the well marker, the holds, the sound

#include "core/reload/Engine_rack.inl"   // the rack, the montage, slide fire, chamber and phantom, the parts

#include "core/reload/Engine_ammo_model.inl"   // the player's own ammunition count, the trigger, the press, the counters

#include "core/reload/Engine_ammo_dump_magdrop.inl"   // the rounds probe and the dropped magazine

// ---- THE MAGAZINE-HOLD AND BELT-SPOT CALIBRATIONS (Engine_calib.inl): what the rest of the engine reads.
int  s_cal_mode = 0;              // 0 off, 1 the magazine in the hand (the weapon in hand), 2 the belt spot, 3 the slide grab
bool cal_running() { return s_cal_mode != 0; }
int  s_cal_pose = -1;             // mode 1: the hold being chosen from the pose library (-1 = the weapon's handHold / handShape)
int  s_cal_grip_pose = -1;        // mode 3: the grip being chosen (-1 = the built-in charging-handle grip)
int  s_cal_cap_pose = 0;          // mode 5 (Hand Pose Capture): the frame shown on the hand
float s_cal_item_off[3] = {0.0f, 0.0f, 0.0f};   // mode 6: the item's offset in the hand being placed (cm, the wrist's frame)
float s_cal_goff[3] = {0.0f, 0.0f, 0.0f};   // mode 3: the nudge on that grip (marker frame, palette units)
int held_pose_now(const reloadweapons::Weapon& w);   // below, beside held_hold_now: the chosen frames now
int grip_pose_now(const reloadweapons::Weapon& w);
Vec3 s_cal_belt{};                // mode 2: the belt spot as it is being placed, body frame, metres
Quat s_cal_belt_q{0.0f, 0.0f, 0.0f, 1.0f};   // mode 2: its turn from the plain hang, as it is being placed
float s_cal_belt_r = 0.15f;                    // mode 2: its grab reach as it is being sized (metres, real)
float s_belt_yc = 1.0f, s_belt_ys = 0.0f;       // the body's yaw the belt point was turned by (room = R(yaw) * body)
Vec3  s_belt_room{};                            // the belt magazine's point in the room, as last measured (Holster)
float s_belt_d = 1.0f;                          // the fetch hand's distance to it then (metres)
unsigned s_belt_tick = 0;
bool  s_belt_seen = false;
Vec3  s_stow_hand{};                            // the fetch hand in the belt's body frame (right, up, back; metres), from Holster
Vec3  s_stow_anchor{};                          // that frame's anchor in the room, and its yaw
float s_stow_yc = 1.0f, s_stow_ys = 0.0f;
unsigned s_stow_tick = 0;
bool  s_stow_seen = false;
rw::HandShape s_cal_shape = rw::HandShape::Auto;   // mode 1: how the fingers hold the calibration magazine
void cal_tick();                  // Engine_calib.inl, once a game tick from reload_engine_ticks
void cal_note_hand_body(const Vec3& hand_body, float dist_m);   // Engine_calib.inl, from the belt's measurement
bool cal_frozen_now();            // Engine_calib.inl: the hold calibration's grip is held
bool hand_offset_now(const reloadweapons::Weapon& w, float out[12]);   // Engine_calib.inl: the held item's hand offset

// ---- THE HELD MAGAZINE AS DRAWN (reload_engine_mag_in_hand). The seat test measures the magazine (or the
// shell) the player SEES against the well, not the controller: with the magazine drawn in the drawn hand it
// sits ~18 cm out along the fingers, and measuring the controller put the visible magazine that far off the
// well (field report 2026-11-12, the bullpup assault rifle: "I had to load it in front of my grip").
Vec3     s_held_draw{};           // world cm, where the held item is drawn before the slide takes it
Quat     s_held_draw_q{0.0f, 0.0f, 0.0f, 1.0f};   // and how it is turned there
unsigned s_held_draw_tick = 0;    // s_engine_tick when it was drawn
bool     s_held_draw_ok = false;
// ...AND WHERE THE FRAME DREW IT (reload_engine_render_held). The frame re-places the free-held magazine on the hand
// as it draws it, and that hand can sit well away from the tick's read of the same wrist: 16 cm for seconds while
// the game's own reload animation ran on the arms (log 2026-11-28, Needle Rifle: the magazine shown at the mouth for
// 3.5 s was refused as 17-22 cm off the insertion path). The frame publishes its move away from the tick's place,
// and the tests add it, so they judge the magazine the player sees. A move older than 100 ms is not used.
std::atomic<float> s_hd_corr[3] = {0.0f, 0.0f, 0.0f};
std::atomic<unsigned long long> s_hd_corr_ms{0};
// The frame's move, if it is fresh (100 ms).
bool held_draw_corr(Vec3* d) {
    const unsigned long long at = s_hd_corr_ms.load(std::memory_order_acquire);
    if (at == 0 || GetTickCount64() - at > 100ull) return false;
    *d = Vec3{s_hd_corr[0].load(std::memory_order_relaxed),
              s_hd_corr[1].load(std::memory_order_relaxed),
              s_hd_corr[2].load(std::memory_order_relaxed)};
    return true;
}
Vec3 held_draw_seen() {
    Vec3 p = s_held_draw;
    Vec3 d{};
    if (!held_draw_corr(&d)) return p;
    p.x += d.x; p.y += d.y; p.z += d.z;
    return p;
}
unsigned s_engine_tick = 0;       // counts reload_engine_ticks: one a game tick
// How far the held item has gone in: 0 at the mouth .. 1 home, from the slide (reload_engine_seat); when the
// last shell went in, so the hand finishes its push; and the push as published (the shell's place in the hand).
float     s_seat_progress = 0.0f;
long long s_shell_in_at = 0;
float     s_push_now = 0.0f;
// THE LOAD PORT (halo_vr_reloads.json "loadPort"): the item on its way along it, how far, and when the last one went home.
bool      s_port_active = false;
float     s_port_u = 0.0f;
long long s_port_home_at = 0;
// THE MAGAZINE INTO THE WELL, CARRIED BY THE CONTROLLER (reload_engine_mag_in_hand): the controller-to-magazine
// relation as the slide began, and the drawn hand's place on the magazine as it goes in (place 4).
bool      s_slide_rel_ok = false;
Vec3      s_slide_rel_p{};
Quat      s_slide_rel_q{0.0f, 0.0f, 0.0f, 1.0f};
std::atomic<float> s_follow[12];
// ...and, for a magazine on the gun (the magazine by animation), the same wrist ON THE GUN: where it sits in the weapon
// marker's frame (palette units and axes), so the arm places it on the drawn gun rather than on the controller.
std::atomic<float> s_follow_gun[12];
std::atomic<bool>  s_follow_gun_ok{false};
std::atomic<uint32_t> s_follow_gun_key{0};   // the weapon it was worked out on (a hash of weapon_key)
std::atomic<unsigned> s_follow_tick{0};
std::atomic<bool> s_follow_ok{false};

// The belt point for the weapon in hand: a reloadmagoffw entry if one matches, the fork's own
// reloadmagbelt otherwise (the author's reloadmagoff stays his, for his own mag marker fallback). Both the rendered mag and the grab zone read this, so what you see and
// what you reach for stay the same point. While the belt spot is being calibrated, the spot being placed.
// The reloadmagoffw entry matching `key`: "Name:x/y/z" (the spot: body frame, metres) or "Name:x/y/z/p/y/r" (and its
// turn, degrees -- what the per-weapon belt calibration writes; user 2026-11-16: the rocket launcher's big rockets hang
// better upright than the global turn holds them). Returns how many numbers it read: 0 none, 3, or 6.
int list_entry(const char* table, const std::string& key, float* v, int max);
int mag_off_w_entry(const std::string& key, float v[7]) {
    const int n = list_entry(g_cfg.reload_mag_off_w, key, v, 7);
    return n >= 7 ? 7 : n >= 6 ? 6 : n >= 3 ? 3 : 0;   // spot; and turn; and grab reach (m)
}
// A "Name:a/b/c,Name2:..." list (reloadmagoffw, shotkick): the numbers of the entry whose name is in `key` (case-insensitive),
// up to `max`. Returns how many it read, 0 = no entry (or a number that is not finite).
int list_entry(const char* table, const std::string& key, float* v, int max) {
    if (key.empty() || table == nullptr || table[0] == 0 || max <= 0) return 0;
    std::string lk = key; for (auto& ch : lk) ch = (char)tolower((unsigned char)ch);
    const std::string tbl = table;
    size_t pos = 0;
    while (pos <= tbl.size()) {
        size_t comma = tbl.find(',', pos); if (comma == std::string::npos) comma = tbl.size();
        std::string ent = tbl.substr(pos, comma - pos);
        while (!ent.empty() && (unsigned char)ent.back()  <= ' ') ent.pop_back();
        while (!ent.empty() && (unsigned char)ent.front() <= ' ') ent.erase(ent.begin());
        const size_t colon = ent.find(':');
        if (colon != std::string::npos && colon > 0) {
            std::string name = ent.substr(0, colon);
            for (auto& ch : name) ch = (char)tolower((unsigned char)ch);
            if (lk.find(name) != std::string::npos) {
                float r[7] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
                int n = sscanf_s(ent.c_str() + colon + 1, "%f/%f/%f/%f/%f/%f/%f", &r[0], &r[1], &r[2], &r[3], &r[4], &r[5], &r[6]);
                if (n < 0) n = 0;
                if (n > max) n = max;
                for (int i = 0; i < n; ++i) { if (!std::isfinite(r[i])) return 0; v[i] = r[i]; }
                return n;
            }
        }
        if (comma >= tbl.size()) break;
        pos = comma + 1;
    }
    return 0;
}
// mode 2's target: false = every weapon (reloadmagbelt / reloadmagbeltrot), true = the weapon in hand (reloadmagoffw)
bool s_cal_belt_wpn = false;

// THE SHOT KICK (user 2026-11-16: the Shotgun's and the Sniper's shots are "pretty light ... it needs to be punchier").
// The game's rumble on the gun hand is already at OpenXR's full strength for UEVR's 0.1 s; what lacks is length, and the
// heavier motor lands on the other hand. So a kick of our own on the GUN hand for each round the game's count shows
// fired, per weapon (shotkick "Name:ms/amp[/offhandamp]"; the third, on the support hand, only while it holds the gun
// two-handed). A controller haptic of ours, not the game's rumble, so the reload's rumble mute never touches it.
void shot_kick_fire() {
    float v[3] = {0.0f, 0.0f, 0.0f};
    const int n = list_entry(g_cfg.shot_kick, weapon_key(), v, 3);
    if (n < 2 || !(v[0] > 0.0f) || !(v[1] > 0.0f)) return;
    const float sec = (std::min)(v[0], 400.0f) / 1000.0f;
    const float amp = (std::min)(v[1], 1.0f);
    const int gun = reload_gun_hand();
    reload_haptic_raw(gun, sec, amp);
    if (n >= 3 && v[2] > 0.0f && two_hand_latched()) reload_haptic_raw(1 - gun, sec, (std::min)(v[2], 1.0f));
    if (g_cfg.reload_vr_log) API::get()->log_info("[Halo-CampE-UEVR] SHOTKICK %s: %.0f ms at %.2f", weapon_key().c_str(), sec * 1000.0f, amp);
}

Vec3 mag_belt_point() {
    if (s_cal_mode == 2) return s_cal_belt;
    float v[7];
    if (mag_off_w_entry(weapon_key(), v) >= 3) return Vec3{v[0], v[1], v[2]};
    return Vec3{g_cfg.reload_mag_belt[0], g_cfg.reload_mag_belt[1], g_cfg.reload_mag_belt[2]};
}

// The belt magazine's turn from its plain hang (the weapon's own reloadmagoffw turn, else reloadmagbeltrot); while
// the belt spot is being calibrated, the turn being placed.
Quat mag_belt_quat() {
    if (s_cal_mode == 2) return s_cal_belt_q;
    float v[7];
    if (mag_off_w_entry(weapon_key(), v) >= 6) return rotator_to_quat(v[3], v[4], v[5]);
    return rotator_to_quat(g_cfg.reload_mag_belt_rot[0], g_cfg.reload_mag_belt_rot[1], g_cfg.reload_mag_belt_rot[2]);
}

// The belt magazine's GRAB REACH (user 2026-11-16: per weapon, sized on the stick in the belt calibration): the weapon's
// own reloadmagoffw seventh number, else reloadmagrad; while the belt is being calibrated, the reach being sized. Real metres.
float mag_belt_radius() {
    if (s_cal_mode == 2) return s_cal_belt_r;
    float v[7];
    if (mag_off_w_entry(weapon_key(), v) >= 7 && v[6] > 0.02f) return (std::min)(v[6], 0.5f);
    return g_cfg.reload_mag_radius;
}

} // namespace

bool net_session_is_coop() { return net_is_coop(); }

#include "core/reload/Engine_hidden_display.inl"   // the hidden reload's display and gesture_render_tick()

#include "core/reload/Engine_reload_state.inl"   // the per-weapon reload state and reload_release_all()

// ================================================================ THE HOOKS

// slide_weapon_ok() && slide_chamber_ok(), sampled on the game thread for reload_engine_fire_suppressed(), which
// the input hook calls: both resolve the held weapon's table entry, which rewrites static state, may walk the
// object array on a weapon change, and reads the table that rw_poll() can replace.
std::atomic<bool> s_fs_slide_chamber{false};

void reload_engine_tick_begin(float dt, bool active) {
    s_gest_dt = dt;
    s_fs_slide_chamber.store(active && slide_weapon_ok() && slide_chamber_ok(), std::memory_order_relaxed);
    // RELOADHOLD's window, sampled here and again after am_tick below, nowhere else. Above the `active` return on
    // purpose: an engine that switches off mid-reload must close the window rather than leave it standing.
    reload_hold_window_publish();
    reload_rumble_tick();   // the game's rumble rides the same window, from the same published level
    // The manual reload family (reloadvr / slidevr, on by default). Every tick below
    // is idle-cheap on its own, but several resolve the weapon actor by reflection, so with both
    // masters off none of them runs and this function is the author's again. The two restore
    // windows (anim rate, state hold) stay outside: a window armed before a switch-off must close.
    reload_anim_rate_tick();
    reload_state_hold_tick();
    magazine_hud_reserve_tick(g_cfg.hud_reserve_scale);   // the HUD's reserve number, readable: not a reload feature
    // THE LOAD GRIP'S BLOCK ENDS WHEN THE GRIP OPENS, checked here every tick. It used to be cleared only inside
    // reload_engine_support_hand_busy(), and in a player build the only caller of that is the two-handed latch, which
    // asks only while the grip is closed: the block never saw the grip open and refused every two-handed grip, on every
    // weapon, for the rest of the session after the first load made with the grip still closed. A dev build hid it: the
    // support grip zone's tube asks every tick there, so the block always cleared.
    if (s_load_grip_block && !holster_grip_held(g_cfg.aim_left_hand)) s_load_grip_block = false;
    if (!active) {
        g_reload_weapon_off.store(false, std::memory_order_relaxed);
        g_am_reload_busy.store(false, std::memory_order_relaxed);   // nobody else lowers it once am_tick stops running
        return;
    }
    // MANUAL RELOAD PER WEAPON, for the XInput hook: a weapon whose reload is the game's gets its button untouched.
    g_reload_weapon_off.store(reload_manual_available() && rw_manual_off(), std::memory_order_relaxed);
    // THE SNAPSHOT, FIRST (zonesnap). Before the reload state machine, before the rack, before
    // the holster's belt magazine: one instant, taken once, and every decision in this tick reads
    // it instead of sampling for itself. This is also the reason it lives at the top of the tick
    // rather than inside any one test -- a test that took its own snapshot would still disagree
    // with the next test's.
    zone_snapshot_take();
    g_ak_engine_on.store(true, std::memory_order_relaxed);
    mag_dump_probe();
    anim_dump_tick();
    anim_vars_tick();
    audio_dump_tick();
    ak_mute_tick();
    anim_var_set_tick();
    anim_seq_set_tick();
    wpn_ammo_dump_tick();
    ammo_seq_tick();
    mag_drop_tick();
    // The held weapon's Blam object index, EVERY TICK, unconditionally. The per-weapon reload state
    // tracker (reloadstate) keys its records on the datum, and the hidden reload's tick refuses to judge
    // a weapon's flags on a count read through a different weapon than the tracker loaded them for:
    // both must come from the same actor in the same tick, so this publishes every tick whatever
    // reloadstate is set to. One property read a tick.
    {
        int32_t idx = -1;
        if (auto* wpn = fp_weapon_actor()) {
            auto** pc = wpn->get_property_data<API::UObject*>(L"BlamObjectSynchronization");
            if (pc != nullptr && !IsBadReadPtr(pc, sizeof(void*)) && *pc != nullptr && !IsBadReadPtr(*pc, sizeof(void*))) {
                auto* p = (*pc)->get_property_data<int32_t>(L"BlamObjectIndex");
                if (p != nullptr && !IsBadReadPtr(p, sizeof(int32_t))) idx = *p;
            }
        }
        g_wpn_obj_index.store(idx, std::memory_order_relaxed);
    }
    am_tick();
    // ...and once more: a game reload am_tick has just seen opens the gun hold this tick, not the next.
    reload_hold_window_publish();
}

void reload_engine_disabled() {
    if (s_reload_on) { s_reload_on = false; reload_release_all("manual reload switched off"); }
}

void reload_engine_update_begin() {
    s_reload_on = true;
    // The well marker and the slide exist only while the magazine is in hand; every other state
    // hides the one and resets the other.
    if (s_reload != ReloadState::MagHeld) {
        reload_well_marker_update(false, Vec3{});
        reload_slide_reset();
        s_slide_rel_ok = false;
        s_follow_ok.store(false, std::memory_order_relaxed);
    }
}

void reload_engine_timed_out() {
    // The slide bookkeeping goes the way the weapon-swap cancel below clears it, so a timed-out
    // reload does not leave a lock pending on a gun the sim never emptied.
    s_sl_lock_pending = false; s_sl_reload_due = false; s_sl_pressed_early = false; s_sl_locked_back = false; s_sl_press_pending = false; s_sl_press_due_at = 0;
    s_sl_fwd_empty = false;
}

void reload_engine_swap_cancel() {
    // ---- A WEAPON CHANGE CANCELS THE RELOAD IN FLIGHT. The gesture is a state machine and
    // nothing told it the weapon changed: pull the mag on gun A, swap to gun B, and the fire
    // suppression follows the PLAYER, not the gun -- the player could not shoot the fresh weapon
    // until he performed a gesture that belonged to the previous one. The magazine you pulled was
    // gun A's; gun B arrives in whatever state the game has it. So the reload records which
    // weapon's mag came out, and the moment a DIFFERENT non-empty weapon is in hand the state
    // returns to Idle. Non-empty on both sides on purpose: a transient empty key (weapon lowered
    // for a frame, swap animation) must not cancel a legitimate reload of the same gun.
    // reloadstate 1-3 replaces both legacy blocks below (per-weapon records, Config.hpp).
    if (g_cfg.reload_state_id != 0) reload_state_track();
    if (g_cfg.reload_state_id == 0 && s_reload != ReloadState::Idle) {
        const std::string wk = weapon_key();
        if (!wk.empty() && !s_reload_weapon.empty() && wk != s_reload_weapon) {
            // Remember the gun that left with its mag out, then cancel for the gun in hand.
            WpnMem* m = wpn_mem_slot(s_reload_weapon);
            m->key = s_reload_weapon; m->mag_out = true; m->chamber_left = s_sl_chamber_left;
            m->empty = s_sl_empty_at_drop; m->lock_pending = s_sl_lock_pending; m->true_empty = s_true_empty; m->fwd_empty = s_sl_fwd_empty;
            if (g_cfg.reload_vr_log) API::get()->log_info("[Halo-CampE-UEVR] RELOAD remembered %s: mag out, %d chambered", s_reload_weapon.c_str(), s_sl_chamber_left);
            s_sl_lock_pending = false; s_sl_reload_due = false; s_sl_pressed_early = false; s_sl_locked_back = false; s_sl_press_pending = false; s_sl_press_due_at = 0;
            s_sl_fwd_empty = false;
            set_state(ReloadState::Idle, "weapon changed, reload cancelled");
        }
    }
    // ...and a gun that comes back with its mag still out picks up where it left off.
    if (g_cfg.reload_state_id == 0) {
        static std::string s_last_key;
        const std::string wk = weapon_key();
        if (!wk.empty() && wk != s_last_key) {
            s_last_key = wk;
            if (s_reload == ReloadState::Idle) {
                if (WpnMem* m = wpn_mem_find(wk)) {
                    if (m->mag_out) {
                        s_reload_weapon = wk;
                        s_sl_chamber_left = m->chamber_left; s_sl_empty_at_drop = m->empty;
                        s_sl_lock_pending = m->lock_pending; s_true_empty = m->true_empty; s_sl_fwd_empty = m->fwd_empty;
                        s_restoring_mag_out = true;
                        set_state(ReloadState::MagOut, "weapon returned with its mag out");
                        s_restoring_mag_out = false;
                    }
                    wpn_mem_clear(wk);
                }
            }
        }
    }
}

bool reload_engine_grip_held() {
    // THE GRIP: UEVR's per-hand ACTION, with the XInput mask kept only as a fallback. The mask
    // (reloadgrip, default 0x0100 = left shoulder) was the ONLY path here, and whether a physical
    // grip produces that bit depends on the controller and the runtime -- the plugin even ships a
    // remap that puts left X on the same bit. Field report from another machine: reload stalled in
    // MAG_OUT with the trigger suppressed and two-handing never latched, together, because both
    // gated on it. Holsters never had this problem; they have always read the action.
    const bool fetch_right    = g_cfg.aim_left_hand;   // the hand that is NOT aiming fetches
#if HALO_VR_DEV
    if (s_dev_grip) return true;   // the dev driver's grab (reload_engine_dev_step)
#endif
    return holster_grip_held(fetch_right);
}

// ---- THE TWO READS THE SEAT AND GRAB PATH STILL MAKES, MEASURED (zonesnap).
//   fetch: the caller's own live read of the fetch tracker, against s_snap.off, which is the SAME
//          tracker sampled at the top of this tick. With the snapshot on this one is REPLACED and
//          the difference below is what the replacement removed.
//   aim:   the caller's hand_r, which is the aim tracker's GRIP pose (use_aim=false), against
//          s_snap.aim, which is the same tracker's AIM pose (use_aim=true). These are two
//          different quantities, not two moments -- the grip pose is what the melee detector needs
//          (the aim pose reads teleport-scale travel and would fire strikes), so this read stays
//          and the doctrine says so rather than pretending it is gone.
float s_snapdiff_fetch_cm = 0.0f;
float s_snapdiff_aim_cm   = 0.0f;

bool reload_engine_fetch_pose(bool pose_ok, Vec3* hand_l_p, const Vec3* head_p) {
    if (hand_l_p == nullptr) return false;
    // ONE SNAPSHOT for the fetch hand. This used to be the caller's live read while the belt zone,
    // the well and the rack it is tested against all came from s_snap -- the newest value of the
    // one tracker the snapshot had already sampled, compared against zones built a few
    // milliseconds earlier. Serve it from the snapshot and the whole gate is one instant.
    if (zone_snapshot_on() && s_snap.poses_ok && pose_ok) {
        const float dx = hand_l_p->x - s_snap.off.x, dy = hand_l_p->y - s_snap.off.y,
                    dz = hand_l_p->z - s_snap.off.z;
        s_snapdiff_fetch_cm = std::sqrt(dx*dx + dy*dy + dz*dz) * 100.0f;
        *hand_l_p = s_snap.off;
    } else {
        s_snapdiff_fetch_cm = 0.0f;
    }
    const Vec3& hand_l = *hand_l_p;
    // No head pose, no belt or well to measure against: the fetch hand counts as absent.
    bool have_left = (head_p != nullptr) && pose_ok;
    // DEAD-POSE GATE. get_pose passes a sleeping/glitched controller as (0,0,0) -- the room origin,
    // which sits at the head on this rig. From there the well is within 30 cm and "lifted" reads
    // +60 cm, so ONE bad frame seats the magazine: logged 2026-08-16 12:32 as a seat 164 ms after
    // a grab that was 67 cm from the well. Same rule the palette publisher applies to the aim hand.
    if (have_left) {
        const Vec3& head = *head_p;
        const float rx = hand_l.x - head.x, ry = hand_l.y - head.y, rz = hand_l.z - head.z;
        const float reach2 = rx*rx + ry*ry + rz*rz;
        const bool zero = std::fabs(hand_l.x) < 1e-6f && std::fabs(hand_l.y) < 1e-6f && std::fabs(hand_l.z) < 1e-6f;
        if (zero || !std::isfinite(reach2) || reach2 > 1.5f * 1.5f) {
            have_left = false;
            if (g_cfg.reload_vr_log) {
                static uint32_t s_dead = 0;
                if ((s_dead++ % 30u) == 0u)
                    API::get()->log_info("[Halo-CampE-UEVR] RELOAD: ignoring dead/implausible left pose (zero=%d reach=%.2fm)", (int)zero, std::sqrt(reach2));
            }
        }
    }
    return have_left;
}

// THE WEAPON BEFORE THE PRESS. The reload button reaches the game as it is pressed (reload_withhold off), so
// a press can be the game's swap as well as a tap of ours. Kept every tick the button is up (the key only when
// the actor changes: no string work per tick); compared at the tap.
static std::string s_tap_weapon_key;
static API::UObject* s_tap_weapon_actor = nullptr;   // compared, never dereferenced
void reload_engine_weapon_before_press() {
    auto* actor = fp_weapon_actor();
    if (actor == s_tap_weapon_actor && (actor == nullptr || !s_tap_weapon_key.empty())) return;
    s_tap_weapon_actor = actor;
    s_tap_weapon_key = weapon_key();
}

// THE BOLT RELEASE IS DUE (user 2026-11-24): a magazine with rounds seated and the slide or bolt locked back waiting for its
// rack, nothing holding it. The reload button then releases it instead of dropping the magazine just seated.
static bool bolt_release_ready() {
    return !weapon_in_list(g_cfg.reload_skip_weapons) && rw_held().rack.release_button && reload_rack_available() &&
           s_sl_lock_pending && !s_sl_fwd_empty && !s_sl_rack_done && !s_sl_held && s_am_have && s_am.mag_in() && s_am.mag() > 0;
}
// Published once a tick for the input thread: while it holds, the reload tap is kept from the game (Gesture.cpp), whose
// own reload would otherwise start under the release.
static std::atomic<bool> s_bolt_ready_pub{false};
bool reload_engine_bolt_release_ready() { return s_bolt_ready_pub.load(std::memory_order_relaxed); }
bool reload_engine_press_ignored() {
    ++s_rt_taps;   // reloadshotgunlog: every tap the engine saw, ignored or not
    // THE GAME TOOK THE PRESS AS A SWAP: the gun in hand is not the one the press began on (or none is up yet).
    if (!g_cfg.reload_withhold && s_tap_weapon_actor != nullptr) {
        auto* actor = fp_weapon_actor();
        const std::string wk = weapon_key();
        if (actor != s_tap_weapon_actor || wk != s_tap_weapon_key) {
            if (g_cfg.reload_vr_log || g_cfg.reload_state_log)
                API::get()->log_info("[Halo-CampE-UEVR] RELOAD tap ignored: the weapon changed during the press (%s -> %s), the game's swap took it",
                                     s_tap_weapon_key.c_str(), wk.empty() ? "(none)" : wk.c_str());
            return true;
        }
    }
    // A tap made while a reset's window held the tick (a death, a ride, a cutscene) is dropped once:
    // it belongs to the gun that went away with the body. reloadresetholds 0 restores the old path.
    if (s_reset_drop_tap) {
        s_reset_drop_tap = false;
        const long long since = now_ticks() - s_reset_drop_at;
        if (since < ms_to_ticks(kResetTapMs)) {
            if (g_cfg.reload_vr_log || g_cfg.reload_state_log)
                API::get()->log_info("[Halo-CampE-UEVR] RELOAD dropped a reload tap made during the reset's window");
            return true;
        }
        // Long after the reset: this tap is the player's, on the body they have now. Let it through.
    }
    // MANUAL RELOAD IS OFF FOR THIS WEAPON (no entry of its own, or "enabled": false): the button went to the game as it
    // was pressed (Gesture.cpp lets it through), so there is nothing for the machine to do.
    if (rw_manual_off()) return true;
    // THE BOLT RELEASE (user 2026-11-24): a magazine with rounds seated and the slide or bolt locked back waiting for its
    // rack -- the reload button releases it, as the rack would, instead of dropping the magazine just seated. Any other
    // time the button is the reload as always (chargeHandle.releaseButton false = always).
    if (bolt_release_ready()) {
        pump_haptic(0.06f, 0.9f);
        s_sl_rack_done = true;
        ak_step_sound("rack");
        am_on_rack(false);
        if (g_cfg.reload_vr_log || g_cfg.slide_log) API::get()->log_info("[Halo-CampE-UEVR] RELOAD button released the locked-back slide (%d in the magazine)", s_am.mag());
        return true;
    }
    // THE MAGAZINE BY ANIMATION takes the press for itself: an unlock, a lock back in, a pull begun by the support hand.
    if (!weapon_in_list(g_cfg.reload_skip_weapons) && ma_press()) return true;
    // NO MAGAZINE TO DROP (halo_vr_reloads.json "reloadButton": false -- the shotgun, user 2026-11-12): the
    // button does nothing; the weapon is loaded by hand from the belt.
    if (!weapon_in_list(g_cfg.reload_skip_weapons) && !rw_held().reload_button) {
        if (g_cfg.reload_vr_log) API::get()->log_info("[Halo-CampE-UEVR] RELOAD button does nothing on %s (entry '%s'): it is loaded by hand",
                                                      weapon_key().c_str(), rw_held().name.c_str());
        return true;
    }
    if (!weapon_in_list(g_cfg.reload_skip_weapons)) return false;
    // No magazine on this weapon (plasma rifle, plasma pistol, sentinel beam): nothing to
    // drop, nothing to seat, and the game's own reload does nothing to it either.
    if (g_cfg.reload_vr_log) API::get()->log_info("[Halo-CampE-UEVR] RELOAD ignored: %s has no magazine", weapon_key().c_str());
    return true;
}

void reload_engine_press_accepted() {
    s_reload_weapon = weapon_key();   // whose magazine this is (see the swap-cancel above)
    s_sl_empty_at_drop = weapon_empty_now();   // decides whether the seat wants a rack
    // No chamber (halo_vr_reloads.json "chamber": false): nothing stays to be fired with the magazine out, and nothing
    // locks back for a rack.
    const bool chamber = rw_held().chamber;
    // A slide that closed on an empty chamber (s_sl_fwd_empty) stays forward: the magazine coming out again moves nothing.
    if (!s_sl_empty_at_drop || !chamber) s_sl_fwd_empty = false;
    s_sl_locked_back = chamber && s_sl_empty_at_drop && !s_sl_fwd_empty;
    s_sl_chamber_left  = (chamber && !s_sl_empty_at_drop) ? 1 : 0;   // the one round already chambered
}

bool reload_engine_belt_grab_ok(bool belt) {
    // PLACING THE MAG / SHELL HINT: the off hand's grip carries the hint, not a magazine out of the pouch (log 2026-11-24:
    // the grip took the magazine, the hint rode the item now in the hand, and it could not be moved off it).
    if (hc_belt_hint_placing()) return false;
    // OUT OF AMMUNITION: no magazine on the belt to take (user 2026-11-28: "No mag should spawn when the player is out").
    if (!am_belt_stocked()) {
        static long long s_said_at = 0;
        if (g_cfg.reload_vr_log && now_ticks() - s_said_at > ms_to_ticks(2000)) {
            s_said_at = now_ticks();
            API::get()->log_info("[Halo-CampE-UEVR] RELOAD belt empty: shown reserve 0, no magazine to take");
        }
        return false;
    }
    // The grab. With the visible magazine on (and the holster tick alive to run its body
    // frame), the hand must take the MAG -- the point the mesh is drawn at, published by
    // Holster. Otherwise the legacy belt ring: below the head, near the body's vertical axis.
    // Y is up in this space -- the same convention quat_forward assumes for the VR frame.
    if (g_cfg.reload_mag != 0 && g_cfg.holster_enabled) return holster_mag_hand_in();
    return belt;
}

void reload_engine_grabbed(const Vec3& hand) {
    s_grab_pos = hand; s_grab_live = true;   // where the item left the belt: the travel gate measures from here
    s_slide_rearm_wait = false;
    // THE HAND KNOWS IT HAS IT (user 2026-11-15): a pulse on the hand that took it, and the weapon's grab sound if it has one.
    reload_haptic_step("grab", reload_gun_hand() ? 1 : 2, 0.05f, 0.7f);
    if (!rw_held().grab_sound.empty()) ak_post_event_named(rw_held().grab_sound, "grab");
    if (rw_shell_feed()) { am_shell_grabbed(); return; }
    // reloadpresspartial 2: a partial magazine's reload goes to the game as the fresh one leaves the belt.
    if (g_cfg.reload_press_partial == 2) {
        if (s_sl_press_pending) {
            s_sl_press_pending = false; s_sl_press_due_at = 0;
            s_sl_pressed_early = reload_press_now("fresh magazine grabbed");
        } else if (g_cfg.reload_press_at == 1 && s_sl_press_due_at == 0 && am_game_can_take_press()) {
            // ANOTHER MAGAZINE (user 2026-11-12): the one in hand was let go and a fresh one taken. It counts as
            // a new magazine, so the game reloads again -- after the chambered round was fired, that is the
            // round the first magazine's reload no longer covers.
            if (reload_press_now("another magazine grabbed")) s_sl_pressed_early = true;
        }
    }
}

// THE SEAT COMPLETES: the magazine is home. The rack lock, the press (or the wait for the rack),
// the sounds, and the state back to Idle. Called by the seat gesture, and by the dev driver.
void reload_seat_complete(long long nowt) {
    if (rw_shell_feed()) {
        // THE EMPTY LOCK ENDS WITH THE FIRST SHELL. It used to end only with a reload press, and the shotgun's
        // reload button does nothing now: a shotgun fired dry stayed locked -- trigger dead, every shell
        // refused, the record carried across swaps (field report 2026-11-12, "I think I broke it").
        hidden_lock_end("shell in");
        if (!rw_held().load_grip_holds && holster_grip_held(g_cfg.aim_left_hand)) s_load_grip_block = true;
        // ONE SHELL, ONE ROUND (user 2026-11-12: one shell in an empty shotgun filled the whole count).
        reload_slide_reset();
        am_shell_seated();
        s_shell_in_at = nowt;   // the hand finishes its push over the next quarter second
        if (!rw_held().insert_sound.empty()) ak_post_event_named(rw_held().insert_sound, "insert");
        set_state(ReloadState::Idle, "shell in");
        return;
    }
    // The fresh magazine counts at once, whether or not the game has refilled yet. The spent one, pulled out and put back
    // (the magazine by animation), goes back with the rounds it held: the state hook's reseat below.
    const bool spent = ma_take_spent();
    if (!spent) am_on_seat();
    reload_hold_note_seat();   // the magazine is fully in: armdriver 2's gun hold (reloadgunhold) starts here
    // THE MAGAZINE IS THE SUPPORT GRIP (twoHandNeedsMagazine, the Spike Rifle): a hand still closed on it as it seats is
    // already holding the gun two-handed (user 2026-11-14: "we don't want to have to insert the mag and then regrip").
    // The same handover the pump gives: the hold may take that grip although it is older than its grab window.
    const bool grip_holds = rw_held().load_grip_holds;
    if (!grip_holds && holster_grip_held(g_cfg.aim_left_hand)) s_load_grip_block = true;
    if (grip_holds && rw_held().two_hand_needs_mag && !two_hand_latched() && holster_grip_held(g_cfg.aim_left_hand))
        g_sl_two_hand_handover_until.store(now_ticks() + ms_to_ticks(300), std::memory_order_relaxed);
    reload_haptic_step("seated", 3, 0.08f, 1.0f);
    if (!rw_held().insert_sound.empty()) ak_post_event_named(rw_held().insert_sound, "insert");   // the weapon's chosen insert sound
    reload_slide_reset();
    // Locked back until racked ONLY if the gun was empty when the mag left --
    // a chambered round needs no rack, that is how a pistol works.
    const bool rack_first = reload_rack_available() && g_cfg.slide_lock_reload && slide_weapon_ok() && slide_chamber_ok() && slide_rack_available()
                            && (s_sl_empty_at_drop || weapon_in_list(g_cfg.slide_always_weapons));
    // THE SEATING HAND, STILL CLOSED, CARRIED ON TO THE SUPPORT GRIP, IS A HOLD (every weapon; log 2026-11-15, the Sniper:
    // the grip held at the foregrip for up to 7 s after a seat and never latched, because the two-handed hold takes only
    // a grip closed within its grab window and the handle only a fresh press -- "waving around" worked because the
    // player eventually opened and closed it in the zone). The hand is empty now; the grab window guards the carry
    // BEFORE the seat, while it still holds a magazine. Ends when the grip opens (reload_engine_two_hand_handover).
    // Not when a rack is due: that hand is on its way to the handle, and a latched hold would refuse the rack.
    if (grip_holds && !rack_first && !two_hand_latched() && holster_grip_held(g_cfg.aim_left_hand))
        g_sl_two_hand_handover_until.store(now_ticks() + ms_to_ticks(10000), std::memory_order_relaxed);
    if (rack_first) {
        s_sl_lock_pending = true; s_sl_lock_frame = 0; s_sl_rack_done = false;
    } else {
        s_sl_locked_back = false;   // no rack will clear it: a stale flag kept the record alive and the rack zone live
        s_sl_fwd_empty = false;
    }
    if (rack_first && g_cfg.slide_chamber) {
        // SLIDECHAMBER: the mag is in, the chamber is not. The rack ends the reload.
        if (s_sl_press_pending || s_sl_press_due_at != 0) { s_sl_press_pending = false; s_sl_press_due_at = 0; s_sl_pressed_early = reload_press_now("seat (waited)"); }
        s_sl_reload_due = true;
        if (g_cfg.reload_vr_log) API::get()->log_info("[Halo-CampE-UEVR] RELOAD seated on an empty gun: waiting for the rack");
    } else if (s_sl_pressed_early) {
        s_sl_pressed_early = false;
        if (g_cfg.reload_vr_log) API::get()->log_info("[Halo-CampE-UEVR] RELOAD seated, the game's reload already went out (at the drop, the grab or the chambered shot)");
    } else {
        s_sl_press_pending = false; s_sl_press_due_at = 0;
        reload_press_now("seat");
    }
    if (g_cfg.anim_vars) anim_vars_begin();
    audio_dump_begin();
    ak_dump("seat");
    ak_step_sound("seated");
    ma_on_seat(spent);   // the magazine by animation: the parts back, the insert plays
    if (g_cfg.anim_dump) {
        s_anim_dump_until = nowt + ms_to_ticks(2500);
        API::get()->log_info("[Halo-CampE-UEVR] ANIMDUMP begin (seat)");
    }
    set_state(ReloadState::Idle, "magazine seated, reload fired");
}

// THE LOAD PORT (halo_vr_reloads.json "loadPort"; the shotgun's shell door on TOP of the gun, user 2026-11-12: "it
// sits lower than it ought to ... when we insert the shell, force that to happen in the right position"). The well
// fallback for a gun with no magazine part put the shell a fixed distance ahead of the aim hand, low on the
// receiver. The port is read off the game's own load in the gun mesh's frame: in at the door, pushed forward to
// rest. The shell held within reach of the door is taken: over 170 ms it goes onto the door (the first 60 ms) and
// along the port home, the hand with it (Player IK draws the game's own load, place 3), and it counts on arrival.
// False when the gun cannot be found this tick (the well below takes over).
static bool port_world(const reloadweapons::Weapon& w, Vec3* mouth, Vec3* home, QD* qm, QD* qh) {
    // The gun mesh the rack parts hang on: the frame the port was recorded in. Without it, the well (no guessing).
    API::UObject* gun = s_np_src.get();
    XformD gx{};
    if (gun == nullptr || !sc_component_world(gun, &gx)) return false;
    const QD gq{gx.qx, gx.qy, gx.qz, gx.qw};
    const double sc = gx.sx > 1e-6 ? gx.sx : 1.0;
    auto put = [&](const float* p, Vec3* out) {
        const double l[3] = {p[0] * sc, p[1] * sc, p[2] * sc};
        double o[3]; qd_rot(gq, l, o);
        *out = Vec3{(float)(gx.tx + o[0]), (float)(gx.ty + o[1]), (float)(gx.tz + o[2])};
    };
    put(w.port, mouth);
    put(w.port + 3, home);
    *qm = qd_mul(gq, QD{w.port[6], w.port[7], w.port[8], w.port[9]});
    *qh = gq;
    return std::isfinite(mouth->x) && std::isfinite(home->x);
}

// The game's own push takes 4 frames at 60 fps (handrec-03 422 -> 426, ~70 ms; the part recorder ~100 ms): 350 ms
// felt slow (user 2026-11-12). The push is the weapon's loadPushMs (170 = 60 ms onto the door, 110 ms home); the share
// onto the door stays the same whatever its length. The hand stays on the door loadHoldMs after the shell is home
// (user 2026-11-13: "the left arm lingers just a bit too long on the loading door").
constexpr float kPortOnto = 60.0f / 170.0f;
static float port_ms(const reloadweapons::Weapon& w) { return w.load_push_ms < 0 ? 170.0f : (float)(std::max)(60, w.load_push_ms); }
static int   port_hold_ms(const reloadweapons::Weapon& w) { return w.load_hold_ms < 0 ? 250 : w.load_hold_ms; }

// THE RECEIVER'S REACH (halo_vr_reloads.json seatRadius, cm; else reloadseat): how near a held magazine must come to the
// well, or a shell to the load port, to go in. Metres.
static float seat_reach(const reloadweapons::Weapon& w) { return w.seat_radius > 0.0f ? w.seat_radius / 100.0f : g_cfg.reload_seat_dist; }

// THE PAWN'S MOVE THIS TICK (reloadpawnlead), world cm. The held item is placed from the drawn wrist, which has moved
// with the pawn this frame, and is anchored to the room against the camera of the last rendered view: that anchor puts it
// one frame of the pawn's movement AHEAD of the gun and hand that carry it (a shell at the shotgun's door, in a lift
// rising ~16 m/s, measured ~28 cm from the door at 56 Hz while it looked to be on it; it loaded only once raised).
// Taking this tick's pawn move off the world point before anchoring puts it back where the hand is. Zero across a gap in
// the ticks, and for a jump too large to be movement (a checkpoint, a teleport).
static Vec3 pawn_lead_cm() {
    static unsigned s_tick = ~0u, s_prev_tick = ~0u;
    static Vec3 s_prev{}, s_d{};
    if (s_tick == s_engine_tick) return s_d;
    s_tick = s_engine_tick; s_d = Vec3{};
    if (!g_cfg.reload_pawn_lead) { s_prev_tick = ~0u; return s_d; }
    Vec3 p{};
    auto* pawn = API::get()->get_local_pawn(0);
    if (pawn == nullptr || !call_ret_vec3(pawn, L"K2_GetActorLocation", &p) || !std::isfinite(p.x)) { s_prev_tick = ~0u; return s_d; }
    if (s_prev_tick != ~0u && s_engine_tick - s_prev_tick == 1u) {
        const Vec3 d{p.x - s_prev.x, p.y - s_prev.y, p.z - s_prev.z};
        if (d.x * d.x + d.y * d.y + d.z * d.z < 100.0f * 100.0f) s_d = d;
    }
    s_prev = p; s_prev_tick = s_engine_tick;
    return s_d;
}
static Vec3 held_anchor_room(const Vec3& world, const Vec3& hpos) {
    const Vec3 d = pawn_lead_cm();
    return holster_world_to_room(Vec3{world.x - d.x, world.y - d.y, world.z - d.z}, hpos);
}

// THE ITEM CLOSED IN ON THE RECEIVER (user 2026-11-18: a shell held right at the shotgun's door, "much closer than the
// receiver range", would not go in). The travel gate measures the FETCH HAND's own travel from where it left the belt,
// in the room. Bringing the gun to the shell (the natural shotgun load), or a belt close to the door, keeps that travel
// under reloadlift with the shell already at the door: the log had it 4-8 cm from the door for over two seconds with
// 4-5 cm of travel. How far the item has closed in on the receiver since the grab counts as travel too -- either the
// hand or the gun may do the moving. A grab already inside the reach still closes in by nothing, so a seat right at
// the belt stays refused. Metres; 0 before the first measurement of a grab.
static float closed_in_m(float d_now) {
    static Vec3 s_for{};
    static float s_first = -1.0f;
    if (!s_grab_live) { s_first = -1.0f; return 0.0f; }
    if (s_first < 0.0f || s_for.x != s_grab_pos.x || s_for.y != s_grab_pos.y || s_for.z != s_grab_pos.z) {
        s_for = s_grab_pos; s_first = d_now;
    }
    return s_first - d_now;
}

static bool port_seat(const reloadweapons::Weapon& w, const Vec3& held_w, bool held_drawn, bool travelled, float moved_m) {
    Vec3 M{}, Hm{}; QD qm{}, qh{};
    if (!port_world(w, &M, &Hm, &qm, &qh)) { s_port_active = false; return false; }
    const long long nowt = now_ticks();
    const float dx = held_w.x - M.x, dy = held_w.y - M.y, dz = held_w.z - M.z;
    const float d_m = std::sqrt(dx * dx + dy * dy + dz * dz) / 100.0f;
    const float jd = seat_reach(w) + reload_gate_pad_m();
    const float closed_m = closed_in_m(d_m);
    if (closed_m >= g_cfg.reload_lift && s_grab_live) travelled = true;
    reload_well_marker_update(true, M);
    if (g_cfg.reload_vr_log) {
        static uint32_t s_pl = 0;
        if ((s_pl++ % 15u) == 0u)
        {
            const Vec3 ld = pawn_lead_cm();
            API::get()->log_info("[Halo-CampE-UEVR] RELOAD held: to-port=%.0fcm moved=%.0fcm closed-in=%.0fcm (need <=%.0f, either >=%.0f) | well=load port from=%s%s | body moved %.1fcm this tick (lead %s)",
                                 d_m * 100.0f, moved_m * 100.0f, closed_m * 100.0f, jd * 100.0f, g_cfg.reload_lift * 100.0f,
                                 held_drawn ? "drawn shell" : "controller", s_port_active ? " (going in)" : "",
                                 std::sqrt(ld.x * ld.x + ld.y * ld.y + ld.z * ld.z), g_cfg.reload_pawn_lead ? "taken off" : "off");
        }
    }
    auto store_target = [](const Vec3& p, const QD& q) {
        g_reload_slide_x.store(p.x, std::memory_order_relaxed);
        g_reload_slide_y.store(p.y, std::memory_order_relaxed);
        g_reload_slide_z.store(p.z, std::memory_order_relaxed);
        float pd = 0.0f, yd = 0.0f, rd = 0.0f;
        quat_to_rotator((float)q.x, (float)q.y, (float)q.z, (float)q.w, &pd, &yd, &rd);
        g_reload_slide_pitch.store(pd, std::memory_order_relaxed);
        g_reload_slide_yaw.store(yd, std::memory_order_relaxed);
        g_reload_slide_roll.store(rd, std::memory_order_relaxed);
        g_reload_slide_rot_valid.store(true, std::memory_order_relaxed);
    };
    constexpr float kOnto = kPortOnto;
    if (s_slide_start == 0) {
        s_port_active = false; s_port_u = 0.0f; s_seat_progress = 0.0f;
        store_target(M, qm);
        if (d_m <= jd && travelled) {
            s_slide_start = nowt;
            g_reload_slide_t.store(0.0f, std::memory_order_relaxed);
            s_port_active = true;
            ak_step_sound("seat");
            if (g_cfg.reload_vr_log)
                API::get()->log_info("[Halo-CampE-UEVR] RELOAD port: at the door (%.0fcm): the hand pushes it home", d_m * 100.0f);
        }
        return true;
    }
    const float ms = (float)std::chrono::duration_cast<std::chrono::milliseconds>(clock_t_::duration(nowt - s_slide_start)).count();
    const float t = std::fmin(1.0f, ms / port_ms(w));
    const float u = t < kOnto ? 0.0f : (t - kOnto) / (1.0f - kOnto);
    Vec3 tgt = M;
    QD tq = qm;
    if (u > 0.0f) {
        tgt = Vec3{M.x + (Hm.x - M.x) * u, M.y + (Hm.y - M.y) * u, M.z + (Hm.z - M.z) * u};
        const double sgn = (qm.x * qh.x + qm.y * qh.y + qm.z * qh.z + qm.w * qh.w) < 0.0 ? -1.0 : 1.0;
        QD b{qh.x * sgn, qh.y * sgn, qh.z * sgn, qh.w * sgn};
        tq = QD{qm.x + (b.x - qm.x) * u, qm.y + (b.y - qm.y) * u, qm.z + (b.z - qm.z) * u, qm.w + (b.w - qm.w) * u};
        const double n = std::sqrt(tq.x * tq.x + tq.y * tq.y + tq.z * tq.z + tq.w * tq.w);
        if (n > 1e-9) tq = QD{tq.x / n, tq.y / n, tq.z / n, tq.w / n};
    }
    store_target(tgt, tq);
    g_reload_slide_t.store(t < kOnto ? t / kOnto : 1.0f, std::memory_order_relaxed);
    s_port_active = true;
    s_port_u = u;
    s_seat_progress = std::fmin(1.0f, t / kOnto);   // the fingers: from the pinch to the push as it reaches the door
    if (t >= 1.0f) {
        s_port_active = false;
        s_port_home_at = nowt;
        reload_seat_complete(nowt);
    }
    return true;
}

bool reload_engine_seat(bool have_left, const Vec3& hand_l, const Vec3* hand_r_p, const Vec3* head_p) {
    if (!have_left || hand_r_p == nullptr) return true;
    const Vec3& hand_r = *hand_r_p;
    const Vec3& head   = *head_p;
    if (s_snap.turn_settling) return true;   // a recenter: the gun may not have followed it yet, so nothing seats
    // THE WELL. First choice: the weapon's OWN magazine component -- the one mag_hide_apply
    // just hid is the rendered magazine sitting in its well, so its live world location IS the
    // per-weapon insert point, on every weapon, with nothing to calibrate. The seat test then
    // runs in world space (the hand goes room->world through the same transform that places
    // every holster marker). Fallback when no component resolved: the old fixed point
    // reload_well_fwd along the aim direction from the aim hand. And the LIFT GATE either
    // way: the mag must have risen since it was grabbed. Without both, the log
    // (2026-08-16 12:07) shows the reload firing 214-224 ms after the belt grab, at the hip.
    // ONE SNAPSHOT (zonesnap, doctrine in ConfigFields.inl). The magazine component's world
    // position used to be read HERE, live, while the hand poses arrived from the caller's own
    // reads and reload_well_stabilize then took a THIRD read of the aim hand for itself: three
    // moments in one 7 cm gate. With the key on the component transform comes from the tick's
    // snapshot, beside the poses it is compared against, and the head is the snapshot's too.
    const bool use_snap = zone_snapshot_on();
    const Vec3 head_s = use_snap && s_snap.poses_ok ? s_snap.head : head;
    // The aim hand arrives as the aim tracker's GRIP pose and the snapshot holds its AIM pose.
    // Measure the gap rather than assume it: if it is small the two are interchangeable here and
    // the remaining read costs nothing; if it is not, the log says so before anyone theorises.
    if (use_snap && s_snap.poses_ok) {
        const float ax = hand_r.x - s_snap.aim.x, ay = hand_r.y - s_snap.aim.y, az = hand_r.z - s_snap.aim.z;
        s_snapdiff_aim_cm = std::sqrt(ax*ax + ay*ay + az*az) * 100.0f;
    } else {
        s_snapdiff_aim_cm = 0.0f;
    }
    float join = 1e9f;
    Vec3  well_world{}; bool have_well_world = false;
    // The held item where it is DRAWN (this tick or the last), else the controller as before.
    const bool held_drawn = s_held_draw_ok && (s_engine_tick - s_held_draw_tick) <= 2u;
    const Vec3 held_w = held_drawn ? held_draw_seen() : reload_hand_world(hand_l, head_s);
    // A WEAPON LOADED THROUGH A PORT (the shotgun's shell door) takes its own path, when the gun can be found.
    {
        const auto& pw = rw_held();
        const float gx = hand_l.x - s_grab_pos.x, gy = hand_l.y - s_grab_pos.y, gz = hand_l.z - s_grab_pos.z;
        const float pmoved = std::sqrt(gx * gx + gy * gy + gz * gz);
        if (pw.have_port && port_seat(pw, held_w, held_drawn, s_grab_live && pmoved >= g_cfg.reload_lift, pmoved)) return true;
    }
    if (auto* mc = s_mag_hidden.get()) {
        Vec3 wl{};
        const bool got = use_snap ? s_snap.well_ok : call_ret_vec3(mc, L"K2_GetComponentLocation", &wl);
        if (use_snap && got) wl = s_snap.well;
        if (got) {
            well_world = wl;
            have_well_world = true;
            well_world = reload_well_stabilize(mc, well_world, head_s);
            const Vec3 hlw = held_w;
            const float wdx = hlw.x - well_world.x, wdy = hlw.y - well_world.y,
                        wdz = hlw.z - well_world.z;
            join = std::sqrt(wdx * wdx + wdy * wdy + wdz * wdz) / 100.0f;  // cm -> m
        }
    }
    if (!have_well_world) {
        Vec3 well = hand_r;
        if (use_snap && s_snap.poses_ok) {
            well = Vec3{hand_r.x + s_snap.f.x * g_cfg.reload_well_fwd,
                        hand_r.y + s_snap.f.y * g_cfg.reload_well_fwd,
                        hand_r.z + s_snap.f.z * g_cfg.reload_well_fwd};
        } else {
            const auto ridx = g_cfg.aim_left_hand ? API::VR::get_left_controller_index()
                                                  : API::VR::get_right_controller_index();
            Vec3 apos{}; Quat aq{};
            if (ridx >= 0 && get_pose(ridx, &apos, &aq, /*use_aim=*/true)) {
                const Vec3 f = quat_forward(placement_aim_fix(aq));
                well = Vec3{hand_r.x + f.x * g_cfg.reload_well_fwd,
                            hand_r.y + f.y * g_cfg.reload_well_fwd,
                            hand_r.z + f.z * g_cfg.reload_well_fwd};
            }
        }
        const float ddx = hand_l.x - well.x, ddy = hand_l.y - well.y, ddz = hand_l.z - well.z;
        join = std::sqrt(ddx * ddx + ddy * ddy + ddz * ddz);
        well_world = use_snap ? reload_hand_world(well, head_s) : holster_room_to_world(well, head_s);
    }
    reload_well_marker_update(true, well_world);
    // THE TRAVEL GATE (reloadlift). It was a LIFT: the magazine had to rise this far above where it left the
    // belt, which stopped a seat at the hip a moment after the grab. With the belt spot moved up to the chest the
    // well is often no higher than the grab, and the rifle's magazine sat 2-5 cm from the well for six seconds
    // without seating (field log 2026-11-12, 21:20). Now it must have MOVED that far from the grab point, any way.
    const float gdx = hand_l.x - s_grab_pos.x, gdy = hand_l.y - s_grab_pos.y, gdz = hand_l.z - s_grab_pos.z;
    const float moved_m = std::sqrt(gdx * gdx + gdy * gdy + gdz * gdz);
    const float closed_m = join < 1e8f ? closed_in_m(join) : 0.0f;   // the gun brought to the magazine counts (closed_in_m)
    const bool lifted = s_grab_live && (moved_m >= g_cfg.reload_lift || closed_m >= g_cfg.reload_lift);
    if (g_cfg.reload_vr_log) {
        static uint32_t s_rl = 0;
        if ((s_rl++ % 15u) == 0u)
            API::get()->log_info("[Halo-CampE-UEVR] RELOAD held: mag-to-well=%.0fcm moved=%.0fcm (need <=%.0f, >=%.0f) | snap=%u mode=%d well=%s from=%s"
                                 " | snapdiff fetch=%.1fcm (removed) aim=%.1fcm (grip vs aim pose, kept)",
                                 join * 100.0f, moved_m * 100.0f,
                                 seat_reach(rw_held()) * 100.0f, g_cfg.reload_lift * 100.0f,
                                 use_snap ? s_snap.seq : 0u, g_cfg.zone_snap,
                                 have_well_world ? "component" : "reloadwellfwd fallback",
                                 held_drawn ? "drawn magazine" : "controller",
                                 s_snapdiff_fetch_cm, s_snapdiff_aim_cm);
    }
    // THE SLIDE, in place of the old four-tick debounce. Inside the capture radius (and
    // lifted) the magazine leaves the hand and travels into the well over reload_slide_ms;
    // the reload fires when it lands. Pulling the hand well clear mid-slide aborts it back to
    // the hand. The duration IS the debounce: a one-frame tracking glitch cannot complete it.
    {
        const long long nowt = now_ticks();
        // Target transform: the weapon's magazine component when we have it (its rotation
        // is the seated mag's, so the slide ends exactly on the real one); else the fallback
        // well point with no orientation, which slides position only.
        g_reload_slide_x.store(well_world.x, std::memory_order_relaxed);
        g_reload_slide_y.store(well_world.y, std::memory_order_relaxed);
        g_reload_slide_z.store(well_world.z, std::memory_order_relaxed);
        bool rot_ok = false;
        if (have_well_world) {
            if (auto* mc = s_mag_hidden.get()) {
                // The seated magazine's own rotation, from the SAME snapshot its position came
                // from: the insert axis below is built out of it, so a second read here would put
                // the axis in a different moment than the point it passes through.
                Vec3 wrot{};
                bool grot = use_snap ? s_snap.well_rot_ok : call_ret_vec3(mc, L"K2_GetComponentRotation", &wrot);
                if (use_snap && grot) wrot = s_snap.well_rot;
                if (grot) {
                    g_reload_slide_pitch.store(wrot.x, std::memory_order_relaxed);
                    g_reload_slide_yaw.store(wrot.y,   std::memory_order_relaxed);
                    g_reload_slide_roll.store(wrot.z,  std::memory_order_relaxed);
                    rot_ok = true;
                }
            }
        }
        g_reload_slide_rot_valid.store(rot_ok, std::memory_order_relaxed);

        // THE WELL'S MOUTH (insert mode). The seat point is the seated mag's own centre,
        // inside the grip, so a radius around it only fires when the mag is nearly home.
        // The lock instead happens anywhere on the axis from reload_insert below the seat up
        // to the seat, within reload_seat_dist of the axis SIDEWAYS; the abort is sideways too.
        bool  axis_ok = false; float lateral_m = join, d_axis_cm = 0.0f;
        if (g_cfg.reload_insert_mode == 1 && have_well_world && rot_ok) {
            const Quat qs = rotator_to_quat(g_reload_slide_pitch.load(std::memory_order_relaxed),
                                            g_reload_slide_yaw.load(std::memory_order_relaxed),
                                            g_reload_slide_roll.load(std::memory_order_relaxed));
            Vec3 up = quat_rotate(qs, Vec3{0.0f, 0.0f, 1.0f});
            up = Vec3{up.x * g_cfg.reload_insert_sign, up.y * g_cfg.reload_insert_sign, up.z * g_cfg.reload_insert_sign};
            const Vec3 hw = held_w;
            const Vec3 r{hw.x - well_world.x, hw.y - well_world.y, hw.z - well_world.z};
            d_axis_cm = r.x * up.x + r.y * up.y + r.z * up.z;
            const Vec3 lat{r.x - up.x * d_axis_cm, r.y - up.y * d_axis_cm, r.z - up.z * d_axis_cm};
            lateral_m = std::sqrt(lat.x * lat.x + lat.y * lat.y + lat.z * lat.z) / 100.0f;
            axis_ok = true;
        }
        const float jd = seat_reach(rw_held()) + reload_gate_pad_m();
        const bool in_mouth = axis_ok
            ? (lateral_m <= jd && d_axis_cm >= -(reload_insert_for_weapon() + jd) * 100.0f && d_axis_cm <= jd * 100.0f)
            : (join <= jd);
        // HOW FAR THE HAND MAY DRIFT ONCE THE SLIDE HAS STARTED (reloadslidekeep). It used to be 2.5 x the
        // capture radius, so widening it meant grabbing the magazine from further away as well. The
        // controllers meet on the way up and the fetch hand is pushed off the axis, so the slide
        // aborted mid-insert. 0 = the old 2.5 x capture.
        const float keep = g_cfg.reload_slide_keep_m > 0.0f ? g_cfg.reload_slide_keep_m + reload_gate_pad_m() : jd * 2.5f;
        // DRAWN BACK OUT: past the mouth, 5 cm from the deepest the hand took it (user 2026-11-24: "near-impossible with a
        // battle rifle" to pull a magazine away once it started going in; the hand had to get the whole keep, 30 cm,
        // below the mouth while the magazine stayed on it). Sideways keeps the wide keep: the hands meet on the way up.
        if (s_slide_start != 0 && axis_ok) s_slide_dmax_cm = std::fmax(s_slide_dmax_cm, d_axis_cm);
        const float mouth_cm = -reload_insert_for_weapon() * 100.0f;
        const float back_cm = 5.0f + reload_gate_pad_m() * 100.0f;
        const bool drawn_back = axis_ok && s_slide_start != 0 && d_axis_cm < std::fmin(s_slide_dmax_cm, mouth_cm) - back_cm;
        const bool pulled_clear = axis_ok ? (lateral_m > keep || drawn_back || d_axis_cm < -(reload_insert_for_weapon() + keep) * 100.0f)
                                         : (join > keep);
        // LINED UP (reloadalign): the magazine as drawn, turned no further than that from the way it sits in the gun.
        // The drawn hand follows it in, so one taken in badly turned swung the hand round with it. Only where both
        // turns are known (the drawn magazine and the seated one); otherwise it goes in as before.
        bool aligned = true;
        float turned_deg = 0.0f;
        if (rot_ok && held_drawn && g_cfg.reload_align_deg < 179.9f) {
            const Quat qs = rotator_to_quat(g_reload_slide_pitch.load(std::memory_order_relaxed),
                                            g_reload_slide_yaw.load(std::memory_order_relaxed),
                                            g_reload_slide_roll.load(std::memory_order_relaxed));
            const Quat& qh = s_held_draw_q;
            const float d = std::fabs(qh.x * qs.x + qh.y * qs.y + qh.z * qs.z + qh.w * qs.w);
            turned_deg = 2.0f * std::acos(std::fmin(1.0f, d)) * RAD2DEG;
            aligned = turned_deg <= g_cfg.reload_align_deg;
        }

        if (s_slide_start == 0 && s_slide_rearm_wait) {
            s_seat_progress = 0.0f;
            const bool waited = nowt - s_slide_rearm_at >= ms_to_ticks(700);
            const bool inside = axis_ok && d_axis_cm > -reload_insert_for_weapon() * 100.0f && lateral_m <= jd;
            if (!in_mouth || waited || inside) {
                s_slide_rearm_wait = false;
                if (g_cfg.reload_vr_log)
                    API::get()->log_info("[Halo-CampE-UEVR] RELOAD magazine %s: it goes in again when brought back",
                                         !in_mouth ? "clear of the well" : inside ? "offered inside the well" : "waited after the let-go");
            }
        } else if (s_slide_start == 0) {
            s_seat_progress = 0.0f;
            if (in_mouth && lifted && !aligned && g_cfg.reload_vr_log) {
                static long long s_al_at = 0;
                if (nowt - s_al_at > ms_to_ticks(1000)) {
                    s_al_at = nowt;
                    API::get()->log_info("[Halo-CampE-UEVR] RELOAD at the well but turned %.0f deg from the way it goes in (reloadalign %.0f): not taken in",
                                         turned_deg, g_cfg.reload_align_deg);
                }
            }
            if (in_mouth && lifted && aligned) {
                s_slide_start = nowt;
                s_slide_dmax_cm = axis_ok ? d_axis_cm : -1e9f;
                g_reload_slide_t.store(0.0f, std::memory_order_relaxed);
                ak_step_sound("seat");
                if (g_cfg.reload_vr_log)
                    API::get()->log_info("[Halo-CampE-UEVR] RELOAD slide begins at %.0fcm, turned %.0f deg from the well", join * 100.0f, turned_deg);
            }
        } else if (pulled_clear) {
            if (g_cfg.reload_vr_log)
                API::get()->log_info("[Halo-CampE-UEVR] RELOAD slide aborted, hand pulled clear (%.0fcm between hands, %.0fcm off the axis, %.0fcm along it, keep %.0fcm)",
                                     join * 100.0f, lateral_m * 100.0f, d_axis_cm, keep * 100.0f);
            reload_slide_reset();
            s_slide_rearm_wait = true; s_slide_rearm_at = nowt;
        } else {
            const float ms = (float)std::chrono::duration_cast<std::chrono::milliseconds>(
                clock_t_::duration(nowt - s_slide_start)).count();
            bool done = false;
            if (g_cfg.reload_insert_mode == 1 && have_well_world && rot_ok) {
                // HAND-DRIVEN. The mag snaps onto the well's axis (the short blend), then sits
                // on that axis at the HAND's height below the seat; it is home when the hand
                // has pushed it within reload_insert_done of the seat.
                const float snap = std::fmin(1.0f, ms / (float)std::fmax(1, g_cfg.reload_slide_ms));
                g_reload_slide_t.store(snap, std::memory_order_relaxed);
                const Quat qs = rotator_to_quat(g_reload_slide_pitch.load(std::memory_order_relaxed),
                                                g_reload_slide_yaw.load(std::memory_order_relaxed),
                                                g_reload_slide_roll.load(std::memory_order_relaxed));
                Vec3 up = quat_rotate(qs, Vec3{0.0f, 0.0f, 1.0f});
                up = Vec3{up.x * g_cfg.reload_insert_sign, up.y * g_cfg.reload_insert_sign, up.z * g_cfg.reload_insert_sign};
                const Vec3 hw = held_w;
                const float d = (hw.x - well_world.x) * up.x + (hw.y - well_world.y) * up.y + (hw.z - well_world.z) * up.z;   // cm along the axis, negative = below the seat
                const float travel = reload_insert_for_weapon() * 100.0f;
                s_seat_progress = travel > 0.0f ? std::fmin(1.0f, std::fmax(0.0f, 1.0f + d / travel)) : 1.0f;
                float along = d; if (along > 0.0f) along = 0.0f; if (along < -travel) along = -travel;
                g_reload_slide_x.store(well_world.x + up.x * along, std::memory_order_relaxed);
                g_reload_slide_y.store(well_world.y + up.y * along, std::memory_order_relaxed);
                g_reload_slide_z.store(well_world.z + up.z * along, std::memory_order_relaxed);
                done = (d >= -g_cfg.reload_insert_done * 100.0f);
                if (g_cfg.reload_vr_log) {
                    static uint32_t s_il = 0;
                    if ((s_il++ % 15u) == 0u) API::get()->log_info("[Halo-CampE-UEVR] RELOAD insert: %.1f cm below the seat (home within %.1f)", -d, g_cfg.reload_insert_done * 100.0f);
                }
            } else {
                const float t = std::fmin(1.0f, ms / (float)std::fmax(1, g_cfg.reload_slide_ms));
                g_reload_slide_t.store(t, std::memory_order_relaxed);
                s_seat_progress = t;
                done = (t >= 1.0f);
            }
            if (done) reload_seat_complete(nowt);
        }
    }
    return true;
}

void reload_engine_dev_step(const char* step) {
#if HALO_VR_DEV
    const std::string s = step != nullptr ? step : "";
    const char* refused = nullptr;
    if (s == "drop") {
        if (s_reload != ReloadState::Idle) refused = "not idle";
        else { reload_engine_press_accepted(); set_state(ReloadState::MagOut, "dev: reload tapped, mag dropped"); }
    } else if (s == "grab") {
        if (s_reload != ReloadState::MagOut) refused = "no magazine out";
        else {
            s_dev_grip = true;
            reload_engine_grabbed(Vec3{});
            s_grab_live = false;   // the pose-driven seat never fires on its own
            set_state(ReloadState::MagHeld, "dev: grabbed from belt");
        }
    } else if (s == "seat") {
        if (s_reload != ReloadState::MagHeld) refused = "no magazine in hand";
        else { reload_seat_complete(now_ticks()); s_dev_grip = false; }
    } else if (s == "cancel") {
        s_dev_grip = false;
        if (s_reload == ReloadState::Idle) refused = "nothing to cancel";
        else set_state(ReloadState::Idle, "dev: cancelled, mag re-seated");
    } else if (s == "shell") {
        if (s_reload != ReloadState::Idle) refused = "not idle";
        else if (!rw_shell_feed()) refused = "not a weapon loaded by the shell";
        else {
            s_dev_grip = true;
            reload_engine_grabbed(Vec3{});
            s_grab_live = false;
            set_state(ReloadState::MagHeld, "dev: shell taken from the pouch");
        }
    } else if (s == "rack") {
        if (s_sl_lock_pending) s_sl_rack_done = true;
        am_on_rack();
    } else {
        refused = "unknown step";
    }
    API::get()->log_info("[Halo-CampE-UEVR] RELOAD dev step '%s'%s%s -> %s", s.c_str(), refused ? " refused: " : "", refused ? refused : "", state_name(s_reload));
    am_log_state("after the dev step");
#else
    (void)step;
#endif
}

// WHEN THE GAME'S RELOAD GOES OUT, as the magazine leaves the gun: dropped (the state hook below), or pulled out by hand
// along the weapon's own animation (Engine_mag_anim.inl).
void reload_drop_press() {
        // WHEN THE GAME'S RELOAD GOES OUT (reloadpressat 1). An empty gun: now, so the game's reload
        // runs under the fetch. A round still chambered (reloadpresspartial): now, at the fresh
        // magazine's grab, or at the seat -- the chambered round can fire until the press, because
        // the game will not fire during its own reload. A weapon that cannot fire with the magazine
        // out has no chambered shot to keep, so it is pressed now.
        if (g_cfg.reload_press_at == 1) {
            const bool empty_now = weapon_empty_now();
            const bool chamber_shot = reload_rack_available() && slide_weapon_ok() && slide_chamber_ok();   // the fire gate's own test
            if (empty_now || !chamber_shot || g_cfg.reload_press_partial == 1) {
                // Pressed early only if the press went out: a press the game had no use for (it is
                // full) must leave the seat to press again if a shot has been fired meanwhile.
                s_sl_pressed_early = reload_press_now(empty_now ? "mag drop" : "mag drop (round chambered)");
                // A FULL gun has nothing to load at the drop, so that press is refused. Its chambered round can still
                // be fired with the magazine out, and then the game has a round to load: the press waits for that
                // shot, so the game reloads under the fetch rather than after the rack (user 2026-11-13: "I end up
                // having to wait for it"). Never fired, it goes at the grab or the seat and is refused again, harmlessly.
                if (!s_sl_pressed_early && !empty_now && chamber_shot) {
                    s_sl_press_pending = true;
                    if (g_cfg.reload_vr_log) API::get()->log_info("[Halo-CampE-UEVR] RELOAD the gun is full: the press waits for the chambered shot");
                }
            } else {
                s_sl_press_pending = true;
                if (g_cfg.reload_vr_log) API::get()->log_info("[Halo-CampE-UEVR] RELOAD press waits for the %s",
                                                              g_cfg.reload_press_partial == 2 ? "fresh magazine's grab or the chambered shot" : "seat or the chambered shot");
            }
        }
}

void reload_engine_state_set(ReloadState prev, ReloadState next) {
    // A magazine with an eject animation stays on show while it plays and is hidden at its end (Engine_mag_anim.inl).
    const bool ma_eject = prev == ReloadState::Idle && next == ReloadState::MagOut && !s_restoring_mag_out && ma_eject_on_drop();
    // The weapon's own mag leaves with the state and returns with it -- Idle is the only state
    // where the gun should be showing a magazine.
    // A MAGAZINE TAKEN ON THE GUN (a grip, or a pull along its animation): the gun's own magazine stays until the one in the
    // hand has been placed, a tick on (ma_tick_body). Hidden at once, neither showed for a tick: the well seen empty for two
    // frames as the hand closed (user 2026-11-24: "the moment I grabbed it, there's this little flash").
    if (prev == ReloadState::Idle && next == ReloadState::MagHeld && ma_pulling()) s_ma_hide_at = s_engine_tick;
    else if (!ma_eject) { s_ma_hide_at = 0; mag_hide_apply(next != ReloadState::Idle); }
    // ...and on the way out it FALLS: the drop is spawned from the component just hidden.
    // The player's count follows the magazine: out with the gesture (a restore included), and back in
    // as it was when the gesture ends any way but a seat (a cancel, the watchdog, a reset).
    // ...except a magazine only gripped on the gun (gripInWell): it is still in until the button releases it (ma_grip_release).
    if (prev == ReloadState::Idle && next != ReloadState::Idle && !ma_grip_locked()) am_on_drop();
    if (prev != ReloadState::Idle && next == ReloadState::Idle) am_on_reseat();
    ma_on_state(prev, next);
    if (prev == ReloadState::Idle && next == ReloadState::MagOut && !s_restoring_mag_out) {
        if (!ma_eject) { if (!slide_parts_mag_drop()) mag_drop_spawn(); }
        ak_dump("drop");
        // THE BUTTON'S OWN SOUND (magazine.unlockSound) on a weapon whose button drops the magazine (ejectButton "drop",
        // the Fuel Rod): it played only on an "unlock" button, so a drop weapon's chosen sound never played. It replaces
        // the generic drop step, as insertSound replaces the seat's.
        if (rw_held().mag.eject_button == rw::EjectButton::Drop && !rw_held().mag.unlock_sound.empty()) ak_post_event_named(rw_held().mag.unlock_sound, "unlock");
        else ak_step_sound("drop");
        if (!rw_held().rack.cover_close.set()) ak_step_sound("open");   // a cover was opened (and sounded) before the drop
        reload_haptic_step("drop", reload_gun_hand() ? 2 : 1, 0.05f, 0.6f);
        reload_drop_press();
    }
}

int reload_engine_fire_suppressed() {
    const bool rack = reload_rack_available();
    // Slide weapons keep the trigger LIVE with the magazine out: whatever the game still has
    // loaded is the chambered round(s), and the game locks the slide back itself when they run
    // out. Everything else keeps the original suppression.
    // A shell in the hand is not a magazine out: the gun still fires what is chambered (the count's gate
    // below decides), so loading one shell at a time never takes the trigger away.
    if (g_cfg.reload_hold_fire && s_reload != ReloadState::Idle && !g_rw_shell_now.load(std::memory_order_relaxed) && !ma_grip_locked()) {
        if (!(rack && s_fs_slide_chamber.load(std::memory_order_relaxed))) return 1;
        if (s_sl_chamber_left <= 0) return 1;   // the one chambered round is spent (or never was)
    }
    // THE SLIDE: no shot with the chamber open. Dead while the slide is pulled more than a
    // third of its travel, and dead from a reload's seat until the rack completes.
    // Truly empty never fires, whatever slidevr says: the phantom re-asserts one round every tick,
    // so a trigger left live with slidevr off fired it forever; the dry stop and the hidden reload
    // promise a dead trigger too.
    if (s_true_empty) return 1;
    if (am_blocks()) return 1;   // the player's own count has no round for the next shot
    if (ma_fire_blocked()) return 1;   // the magazine is unlocked, or the hand is pulling or pushing it
    if (rack) {
        if (s_sl_lock_pending) return 1;
        if (s_sl_held && g_slide_pull.load(std::memory_order_relaxed) > g_cfg.slide_travel * 0.33f) return 1;
    }
    return 0;
}

// ---- SHOTGUNLOG (shotgun_log). Every reload value is sampled each tick and ONE line is printed on
// any tick where one of them changed, naming what changed. Read-only: it writes nothing to the game
// and touches no state but its own. Ported from the owner's play build, where it is what found the
// stale rounds pointer, the empty judge and the trigger verdict.
namespace {
struct RtSnap {
    std::string key;
    int state = -1, rounds = -1, reserve = -1, fps = -1, frame = -1;
    int lock = 0, lockedback = 0, due = 0, early = 0, presspend = 0, pressdue = 0, chamber = 0, emptydrop = 0, trueempty = 0, hidedisp = 0;
    int held = 0, racked = 0, pullmm = 0, hot = 0, pressact = 0, statehold = 0, akwin = 0;
    int everyshot = 0, pump = 0, reloadonly = 0, rack = 0, hidden = 0, coop = 0, taps = 0, presses = 0, mem = 0;
    int guard = 0, emptynow = -1, nofire = 0, reloadvr = 1;
};
RtSnap s_rt_prev;
bool   s_rt_have = false;
int    s_rt_inserts = 0, s_rt_shots = 0;
}  // namespace
void reload_trace_tick() {
    if (g_cfg.shotgun_log == 0 || (g_cfg.shotgun_log == 1 && !weapon_in_list("Shotgun"))) { s_rt_have = false; return; }
    RtSnap n;
    n.key = weapon_key();
    n.state = (int)s_reload;
    { MagazineRead m; if (magazine_held(&m) && m.magazine) { n.rounds = m.loaded; n.reserve = m.reserve; } }
    if (auto* animbp = reload_weapon_anim_instance()) {
        if (auto* p = animbp->get_property_data<uint8_t>(L"FirstPersonState")) if (!IsBadReadPtr(p, 1)) n.fps = (int)*p;
        if (auto* p = animbp->get_property_data<int32_t>(L"PrimaryAmmunition_ExplicitFrame")) if (!IsBadReadPtr(p, sizeof(int32_t))) n.frame = *p;
    }
    n.lock = s_sl_lock_pending; n.lockedback = s_sl_locked_back; n.due = s_sl_reload_due; n.early = s_sl_pressed_early;
    n.presspend = s_sl_press_pending; n.pressdue = (s_sl_press_due_at != 0); n.chamber = s_sl_chamber_left;
    n.emptydrop = s_sl_empty_at_drop; n.trueempty = s_true_empty;
    n.hidedisp = g_wristhud_hide_cradle.load(std::memory_order_relaxed);
    n.held = s_sl_held; n.racked = s_sl_racked;
    n.pullmm = ((int)(g_slide_pull.load(std::memory_order_relaxed) * 3048.0f) / 5) * 5;   // 5 mm steps
    n.hot = g_slide_zone_hot.load(std::memory_order_relaxed);
    n.pressact = reload_press_active();
    n.statehold = (s_sh_until != 0); n.akwin = (s_akm_until != 0);
    n.everyshot = g_sl_zone_every_shot.load(std::memory_order_relaxed); n.pump = g_sl_zone_pump.load(std::memory_order_relaxed);
    n.reloadonly = g_sl_zone_reload_only.load(std::memory_order_relaxed); n.rack = g_slide_rack_found;
    n.hidden = reload_hidden_mode(); n.coop = net_is_coop();
    n.taps = s_rt_taps; n.presses = s_rt_presses;
    for (auto& m : s_wpn_mem) if (!m.key.empty()) ++n.mem;
    // The datum guard (the tracker's weapon is not the one the count is read through), the empty
    // judge the drop would use now, the trigger verdict and the manual reload switch.
    const int32_t sg_idx = g_wpn_obj_index.load(std::memory_order_relaxed);
    const int32_t sg_ptr = s_rs_cur_datum;
    n.guard = (sg_ptr != -1 && sg_ptr != sg_idx) ? 1 : 0;
    n.emptynow = (int)weapon_empty_now();
    n.nofire = reload_engine_fire_suppressed();
    n.reloadvr = g_cfg.reload_vr;
    if (s_rt_have && n.presses != s_rt_prev.presses) { s_rt_inserts = 0; s_rt_shots = 0; }
    if (s_rt_have && n.key == s_rt_prev.key && n.rounds >= 0 && s_rt_prev.rounds >= 0) {
        if (n.rounds == s_rt_prev.rounds + 1) ++s_rt_inserts;
        else if (n.rounds < s_rt_prev.rounds) ++s_rt_shots;
    }
    std::string ch;
    auto cmp = [&](const char* nm, int a, int b) { if (a != b) { if (!ch.empty()) ch += ','; ch += nm; } };
    if (!s_rt_have) ch = "first";
    else {
        if (n.key != s_rt_prev.key) ch = "weapon";
        cmp("state", n.state, s_rt_prev.state); cmp("rounds", n.rounds, s_rt_prev.rounds); cmp("reserve", n.reserve, s_rt_prev.reserve);
        cmp("fps", n.fps, s_rt_prev.fps); cmp("frame", n.frame, s_rt_prev.frame);
        cmp("lock", n.lock, s_rt_prev.lock); cmp("lockedback", n.lockedback, s_rt_prev.lockedback); cmp("due", n.due, s_rt_prev.due);
        cmp("early", n.early, s_rt_prev.early); cmp("presspend", n.presspend, s_rt_prev.presspend); cmp("pressdue", n.pressdue, s_rt_prev.pressdue);
        cmp("chamber", n.chamber, s_rt_prev.chamber); cmp("emptyatdrop", n.emptydrop, s_rt_prev.emptydrop); cmp("trueempty", n.trueempty, s_rt_prev.trueempty);
        cmp("hidedisp", n.hidedisp, s_rt_prev.hidedisp); cmp("held", n.held, s_rt_prev.held); cmp("racked", n.racked, s_rt_prev.racked);
        cmp("pull", n.pullmm, s_rt_prev.pullmm); cmp("hot", n.hot, s_rt_prev.hot); cmp("press", n.pressact, s_rt_prev.pressact);
        cmp("statehold", n.statehold, s_rt_prev.statehold); cmp("akwin", n.akwin, s_rt_prev.akwin);
        cmp("everyshot", n.everyshot, s_rt_prev.everyshot); cmp("pump", n.pump, s_rt_prev.pump); cmp("reloadonly", n.reloadonly, s_rt_prev.reloadonly);
        cmp("rack", n.rack, s_rt_prev.rack); cmp("hidden", n.hidden, s_rt_prev.hidden); cmp("coop", n.coop, s_rt_prev.coop);
        cmp("tap", n.taps, s_rt_prev.taps); cmp("presssent", n.presses, s_rt_prev.presses); cmp("wpnmem", n.mem, s_rt_prev.mem);
        cmp("guard", n.guard, s_rt_prev.guard); cmp("emptynow", n.emptynow, s_rt_prev.emptynow);
        cmp("nofire", n.nofire, s_rt_prev.nofire); cmp("reloadvr", n.reloadvr, s_rt_prev.reloadvr);
    }
    if (!ch.empty()) {
        const long long nowt = now_ticks();
        const long long since = (s_sl_press_at != 0)
            ? (long long)std::chrono::duration_cast<std::chrono::milliseconds>(clock_t_::duration(nowt - s_sl_press_at)).count() : -1;
        API::get()->log_info("[Halo-CampE-UEVR] SGLOG %s [%s] state=%s rounds=%d reserve=%d fps=%d frame=%d | lock=%d lockedback=%d due=%d early=%d presspend=%d pressdue=%d "
                             "chamber=%d emptyatdrop=%d trueempty=%d hidedisp=%d | held=%d racked=%d pull=%dmm hot=%d | press=%d since=%lldms pressms=%d taps=%d presses=%d "
                             "inserts=%d shots=%d | statehold=%d akwin=%d | everyshot=%d pump=%d reloadonly=%d rack=%d always=%d chamberok=%d | hidden=%d coop=%d wpnmem=%d "
                             "| guard=%d idx=0x%08X rsdatum=0x%08X emptynow=%d nofire=%d reloadvr=%d",
                             n.key.c_str(), ch.c_str(), state_name(s_reload), n.rounds, n.reserve, n.fps, n.frame, n.lock, n.lockedback, n.due, n.early, n.presspend, n.pressdue,
                             n.chamber, n.emptydrop, n.trueempty, n.hidedisp, n.held, n.racked, n.pullmm, n.hot, n.pressact, since,
                             n.coop ? g_cfg.reload_press_ms_coop : g_cfg.reload_press_ms, n.taps, n.presses, s_rt_inserts, s_rt_shots, n.statehold, n.akwin,
                             n.everyshot, n.pump, n.reloadonly, n.rack, (int)weapon_in_list(g_cfg.slide_always_weapons), (int)slide_chamber_ok(), n.hidden, n.coop, n.mem,
                             n.guard, (unsigned)sg_idx, (unsigned)sg_ptr, n.emptynow, n.nofire, n.reloadvr);
    }
    s_rt_prev = n; s_rt_have = true;
}

void reload_engine_gesture_reset() {
    reload_state_on_reset();   // before anything below clears it: the state goes to its weapon
    ma_reset("gesture reset");
    s_port_active = false; s_port_u = 0.0f; s_port_home_at = 0;
    s_sl_reload_due = false; s_sl_pressed_early = false; s_sl_locked_back = false; s_sl_press_pending = false; s_sl_press_due_at = 0;
    s_true_empty = false; s_sl_fwd_empty = false;
    sc_teardown("reset");
    sp_teardown("reset");
    // sp_teardown clears the rack flag for the rebuild mode, but the NATIVE part is not torn down
    // here and slide_part_tick only re-finds it on a weapon or component change: after a ride or a
    // cutscene the held gun read "no rack" (no lock-back at the seat, no phantom) until a swap.
    if (s_np_have && s_np_slide.get() != nullptr) g_slide_rack_found = true;
    // ...and the WINDOWS a press opens, which the state reset above does not touch: the synthesized
    // reload press on its way to the game, the FirstPersonState hold, the animation rate clamp, the
    // Wwise mute window and the first-person pose hold. Dying mid-reload left all five running on
    // the respawned gun. reloadresetholds 0 restores the old behaviour.
    reload_release_windows("gesture reset");
}

// ---- THE SUPPORT HAND, published for the pose build (reload_engine_hand_now). One sample a tick, every
// field from this tick's state; the build eases toward it on its own clock.
static void quat_to_basis(const float q[4], float b[9]);   // the hold offset's file form (defined below)
namespace {
std::atomic<int>   s_hn_held{0};
std::atomic<int>   s_hn_place{0};
std::atomic<bool>  s_hn_rack{false};
std::atomic<float> s_hn_pull{0.0f};
std::atomic<bool>  s_hn_noact{false};
std::atomic<int>   s_hn_shape{0};
std::atomic<float> s_hn_push{0.0f};
std::atomic<float> s_hn_path{0.0f};
std::atomic<long long> s_hn_path_t0{0};
std::atomic<bool>  s_hn_hoff_apply{false}, s_hn_hoff_freeze{false};
std::atomic<float> s_hn_hoff[12];
std::atomic<bool>  s_hn_anchor_ok{false};
std::atomic<float> s_hn_ax{0.0f}, s_hn_ay{0.0f}, s_hn_az{0.0f};
std::atomic<int>   s_hn_fpose{-1}, s_hn_gpose{-1}, s_hn_replay{-1};
// THE COVER'S FRAME PAIR, one word so the reader never mixes ticks: the first frame + 1 (bits 0-23), the next frame + 1
// (24-47) and the blend toward it in 1/65535ths (48-63). Used only while its first frame is the grip_pose read with it.
std::atomic<uint64_t> s_hn_gpair{0};
std::atomic<bool>  s_hn_hgrip_ok{false}, s_hn_gnote{false};
std::atomic<float> s_hn_goff[3];
char s_hn_ovr[2][48] = {};        // the pose override's name, double-buffered for the reader on the build thread
std::atomic<int> s_hn_ovr_i{0};
std::atomic<float> s_hn_hgrip[12];

// The rack part's grip point now, in the weapon marker's frame (palette units): its socket in the gun mesh's frame
// (where the part is drawn, locked back or not, before the hand's own pull), the part's offset on it, and the
// entry's grip zone. The gun mesh's frame is the marker's with x and y swapped (handrec README).
// with_zone false: the part itself. A grip recorded from the game's animation is the wrist from the PART (the part
// recorder, or the part's rest for a clip it never saw); adding the zone moved it by the zone (3 cm on the Magnum).
void ma_body_uncomp(XformD* gx);          // the body lock taken back out (Engine_mag_anim.inl)
void ma_body_apply_point(double p[3]);
bool rack_grip_anchor(const reloadweapons::Weapon& w, float out[3], bool with_zone = true) {
    if (!s_np_have || s_np_count <= 0) return false;
    auto* src = s_np_src.get();
    if (src == nullptr) return false;
    XformD x{};
    if (!sp_socket_component(src, s_np_parts[0].bone, &x)) return false;
    const QD q{x.qx, x.qy, x.qz, x.qw};
    double o[3];
    qd_rot(q, s_np_parts[0].orig, o);
    double p[3] = {x.tx + o[0], x.ty + o[1], x.tz + o[2]};
    ma_body_apply_point(p);   // a gun posed with its body held: the part where it is drawn
    if (with_zone) { p[0] -= (double)w.rack.zone_back * 100.0; p[1] += (double)w.rack.zone_right * 100.0; p[2] += (double)w.rack.zone_up * 100.0; }
    if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) return false;
    out[0] = (float)(p[1] / 304.8); out[1] = (float)(p[0] / 304.8); out[2] = (float)(p[2] / 304.8);
    return true;
}

void reload_hand_publish() {
    const auto& w = rw_held();
    int held = 0;
    if (s_reload == ReloadState::MagHeld) held = rw_shell_feed() ? 2 : 1;
    else s_seat_progress = 0.0f;
    // A SHELL GOES HOME and the hand finishes its push for a quarter second, with nothing left in it.
    const long long since_in = now_ticks() - s_shell_in_at;
    const int  hold_ms = port_hold_ms(w);
    const bool shell_tail = held == 0 && s_shell_in_at != 0 && since_in >= 0 && since_in < ms_to_ticks(hold_ms) && rw_shell_feed();
    if (shell_tail) held = 2;
    rw::HandShape shp = w.shape;
    if (s_cal_mode == 1) { held = rw_shell_feed() ? 2 : 1; shp = s_cal_shape; }   // the calibration magazine
    if (s_cal_mode == 5) { held = 1; shp = rw::HandShape::Magazine; }               // Hand Pose Capture: the frame's fingers
    if (s_cal_mode == 6) held = rw_shell_feed() ? 2 : 1;                            // the hand offset's practice magazine
    if (shp == rw::HandShape::Auto) shp = (held == 2) ? rw::HandShape::Pinch : rw::HandShape::Magazine;
    float push = 0.0f;
    if (held != 0 && s_cal_mode != 1 && s_cal_mode != 6) push = shell_tail ? 1.0f : (s_reload == ReloadState::MagHeld ? s_seat_progress : 0.0f);
    s_push_now = push;
    s_hn_shape.store(held != 0 ? static_cast<int>(shp) : 0, std::memory_order_relaxed);
    s_hn_push.store(push, std::memory_order_relaxed);
    // The rack part is in the support hand: a grab of the part, or the support grip on a foregrip that racks.
    bool on_rack = s_sl_held || (two_hand_latched() && w.rack.support_grip_racks && reload_rack_available());
    float pull = s_sl_held ? g_slide_pull.load(std::memory_order_relaxed) * g_cfg.slide_part_sign : 0.0f;
    // A part posed by the weapon's animation (chargeHandle.anim) is already where the pull put it: its socket moved, and the
    // grip anchor below is read off that socket. The pull added on top would carry the hand back twice as far.
    if (rk_posed() && w.rack.hand == rw::Hand::Handle) pull = 0.0f;
    // THE FRAMES OF THE GAME'S OWN RELOADS the player chose (the pose library): the fingers on a held item, and the
    // hand on the rack part.
    s_hn_fpose.store(s_cal_mode == 5 ? s_cal_cap_pose : (held != 0 ? held_pose_now(w) : -1), std::memory_order_relaxed);
    s_hn_gpose.store(grip_pose_now(w), std::memory_order_relaxed);
    // The game's animation must not take the free hand: its own reload is the player's hands now, and a held-
    // still weapon's shot carries a pump the hand does itself (the shotgun: 8 cm back, half a second in).
    const long long since_shot = now_ticks() - g_ft_fire_at.load(std::memory_order_relaxed);
    // Only while the rack is ours: with it off the game's own pump plays, and the hand follows it as before.
    const bool rack_ours = reload_rack_available();
    bool no_action = reload_gestures_busy() || am_game_reloading() ||
                     (rack_ours && w.rack.hold_still && since_shot >= 0 && since_shot < ms_to_ticks(1500));
    int replay = -1;
    bool gnote = false;
    int place = rack_ours ? static_cast<int>(w.rack.hand) : 0;
    float path = 0.0f;
    // THE SHELL GOING IN THROUGH THE PORT: the hand is taken along the game's own load, and stays home for the
    // quarter second the push finishes in.
    const long long since_home = now_ticks() - s_port_home_at;
    // A push cut off any other way (a swap, a death, the feature off) leaves the port: the hand is never kept on it.
    if (s_port_active && ((s_reload != ReloadState::MagHeld && s_reload != ReloadState::MagOut) || !w.have_port)) s_port_active = false;
    if (s_port_active) { place = 3; path = s_port_u; }
    else if (s_cal_mode == 3) {
        // THE SLIDE-GRAB CALIBRATION. A chosen frame of the game's own pull is PLAYED whole -- both arms and the gun, as
        // the animation plays with the manual reload off -- so the scrub shows where in the animation it is, rather than
        // a hand pose on the part (user 2026-11-13: "I'm pretty much seeking the right frames"). The built-in grip (no
        // frame) is shown on the part as before.
        // "Your own hand" (-2): the hand stays on the controller, closed as on a handle, and the drive sends back where
        // it sits on the gun for the save.
        // Every choice sends the hand on the gun back: "your own hand" saves it, and the others' nudge follows it.
        gnote = true;
        if (s_cal_grip_pose == -2) { place = 0; on_rack = true; pull = 0.0f; }
        else if (palettearm::pose_has_palette(s_cal_grip_pose)) { place = 0; on_rack = false; no_action = false; replay = s_cal_grip_pose; }
        else { place = 2; on_rack = true; pull = 0.0f; }
    }
    else if (w.have_port && s_port_home_at != 0 && since_home >= 0 && since_home < ms_to_ticks(hold_ms)) { place = 3; path = 1.0f; }
    else if (s_reload == ReloadState::MagHeld && s_follow_ok.load(std::memory_order_relaxed) &&
             s_engine_tick - s_follow_tick.load(std::memory_order_relaxed) <= 2u) place = 4;
    // THE HAND ON A COVER it lifts or shuts rides the cover's grip, whatever chargeHandle.hand says (a cover is never racked
    // from a free hand): the gun is posed from the range and the grip anchor below is read off the cover as it moves.
    const bool cover_hand = s_cal_mode == 0 && !s_port_active && ma_cover_hand();
    if (cover_hand) { place = 2; on_rack = true; pull = 0.0f; }
    // ...in the game's own grip for this moment of the range, where the library has it (fingers and wrist both).
    int cover_pose2 = -1; float cover_blend = 0.0f;
    const int cover_pose = cover_hand ? cover_grip_pose(w, &cover_pose2, &cover_blend) : -1;
    if (cover_pose >= 0) s_hn_gpose.store(cover_pose, std::memory_order_relaxed);
    {
        uint64_t pair = 0;
        if (cover_pose >= 0 && cover_pose < 0xFFFFFF && cover_pose2 >= 0 && cover_pose2 < 0xFFFFFF && std::isfinite(cover_blend)) {
            const float b = (std::min)((std::max)(cover_blend, 0.0f), 1.0f);
            pair = (uint64_t)(cover_pose + 1) | ((uint64_t)(cover_pose2 + 1) << 24) | ((uint64_t)std::lround(b * 65535.0f) << 48);
        }
        s_hn_gpair.store(pair, std::memory_order_relaxed);
    }
    const int grip_pose = cover_pose >= 0 ? cover_pose : grip_pose_now(w);
    // THE HOLD OFFSET: while a magazine or a shell is in the hand, not on its way in, the hand sits on the controller
    // where the weapon's calibration put it (or, calibrating, where the calibration has it now).
    {
        // The whole hold, the well and the door included: the place blends over it, so dropping the offset when the
        // magazine starts in made the hand leave it in front of the face (review 2026-11-13).
        const bool holding = s_reload == ReloadState::MagHeld || s_cal_mode == 1 || s_cal_mode == 6;
        float h[12];
        const bool have = holding && hand_offset_now(w, h);
        s_hn_hoff_apply.store(have, std::memory_order_relaxed);
        if (have) for (int i = 0; i < 12; ++i) s_hn_hoff[i].store(h[i], std::memory_order_relaxed);
        s_hn_hoff_freeze.store(s_cal_mode == 1 && cal_frozen_now(), std::memory_order_relaxed);
    }
    // THE GRIP ON THIS WEAPON'S OWN RACK PART (rack.hand handle): where the part's grip point is now, so the hand is on
    // the Magnum's slide (locked back or not) rather than where the rifle's handle would be.
    bool aok = false; float anc[3] = {0.0f, 0.0f, 0.0f};
    if (place == 2 && on_rack) {
        const bool zone = palettearm::pose_at(grip_pose) == nullptr;   // a recorded grip: from the part
        aok = cover_hand ? cover_grip_anchor(w, anc, zone) : rack_grip_anchor(w, anc, zone);
        if (!aok) place = 0;   // the part cannot be found: the hand stays on the controller, closed on it
        static std::string s_anc_said;
        if (aok && g_cfg.reload_vr_log && s_anc_said != w.name) {
            s_anc_said = w.name;
            API::get()->log_info("[Halo-CampE-UEVR] RELOAD grip on the %s's rack part at (%.2f %.2f %.2f) cm in the gun's frame",
                                 w.name.c_str(), anc[1] * 304.8f, anc[0] * 304.8f, anc[2] * 304.8f);
        }
    }
    s_hn_path.store(path, std::memory_order_relaxed);
    s_hn_path_t0.store(place == 3 ? s_slide_start : 0, std::memory_order_relaxed);
    s_hn_anchor_ok.store(aok, std::memory_order_relaxed);
    s_hn_ax.store(anc[0], std::memory_order_relaxed); s_hn_ay.store(anc[1], std::memory_order_relaxed); s_hn_az.store(anc[2], std::memory_order_relaxed);
    s_hn_held.store(held, std::memory_order_relaxed);
    s_hn_place.store(place, std::memory_order_relaxed);
    s_hn_rack.store(on_rack, std::memory_order_relaxed);
    s_hn_pull.store(std::isfinite(pull) ? pull : 0.0f, std::memory_order_relaxed);
    s_hn_noact.store(no_action, std::memory_order_relaxed);
    s_hn_replay.store(replay, std::memory_order_relaxed);
    s_hn_gnote.store(gnote, std::memory_order_relaxed);
    // THE GRIP FROM THE PLAYER'S OWN HAND (rack.handGrip), where no frame is chosen; not while the calibration shows its own.
    const bool hg = s_cal_mode != 3 && w.rack.have_hand_grip && grip_pose < 0;
    if (hg) {
        float b[9];
        quat_to_basis(w.rack.hand_grip + 3, b);
        s_hn_hgrip[0].store(w.rack.hand_grip[0] / 304.8f, std::memory_order_relaxed);
        s_hn_hgrip[1].store(w.rack.hand_grip[1] / 304.8f, std::memory_order_relaxed);
        s_hn_hgrip[2].store(w.rack.hand_grip[2] / 304.8f, std::memory_order_relaxed);
        for (int i = 0; i < 9; ++i) s_hn_hgrip[3 + i].store(b[i], std::memory_order_relaxed);
    }
    s_hn_hgrip_ok.store(hg, std::memory_order_relaxed);
    // THE NUDGE on a grip from an animation or the built-in one (rack.handPoseOffset), or the calibration's own.
    float go[3] = {0.0f, 0.0f, 0.0f};
    if (s_cal_mode == 3) { if (s_cal_grip_pose != -2) for (int i = 0; i < 3; ++i) go[i] = s_cal_goff[i]; }
    else if (!hg && w.rack.have_hand_pose_off) for (int i = 0; i < 3; ++i) go[i] = w.rack.hand_pose_off[i] / 304.8f;
    for (int i = 0; i < 3; ++i) s_hn_goff[i].store(std::isfinite(go[i]) ? go[i] : 0.0f, std::memory_order_relaxed);
    // THE POSE OVERRIDE: the held item's (handPoseOverride) or the rack grip's (rack.handPoseOverride), and in their
    // calibrations too, so the hand is placed with the fingers it will have. Not while capturing (that shows the frame).
    const char* ovr = "";
    if (s_cal_mode != 5) {
        if (held != 0 && !w.hand_pose_override.empty()) ovr = w.hand_pose_override.c_str();
        else if ((on_rack || s_cal_mode == 3) && !w.rack.hand_pose_override.empty()) ovr = w.rack.hand_pose_override.c_str();
    }
    if (const int cur = s_hn_ovr_i.load(std::memory_order_relaxed); std::strcmp(s_hn_ovr[cur], ovr) != 0) {
        strncpy_s(s_hn_ovr[cur ^ 1], sizeof(s_hn_ovr[0]), ovr, _TRUNCATE);
        s_hn_ovr_i.store(cur ^ 1, std::memory_order_release);
    }
}
}  // namespace

ReloadHandNow reload_engine_hand_now() {
    ReloadHandNow n;
    if (!reload_engine_active()) return n;
    n.held = s_hn_held.load(std::memory_order_relaxed);
    n.place = s_hn_place.load(std::memory_order_relaxed);
    n.on_rack = s_hn_rack.load(std::memory_order_relaxed);
    n.pull_u = s_hn_pull.load(std::memory_order_relaxed);
    n.no_action = s_hn_noact.load(std::memory_order_relaxed);
    n.shape = s_hn_shape.load(std::memory_order_relaxed);
    n.push_u = s_hn_push.load(std::memory_order_relaxed);
    n.path_u = s_hn_path.load(std::memory_order_relaxed);
    n.anchor_ok = s_hn_anchor_ok.load(std::memory_order_relaxed);
    n.anchor[0] = s_hn_ax.load(std::memory_order_relaxed); n.anchor[1] = s_hn_ay.load(std::memory_order_relaxed); n.anchor[2] = s_hn_az.load(std::memory_order_relaxed);
    if (n.place == 4) {
        for (int i = 0; i < 12; ++i) n.follow[i] = s_follow[i].load(std::memory_order_relaxed);
        n.follow_gun_ok = s_follow_gun_ok.load(std::memory_order_relaxed);
        if (n.follow_gun_ok) {
            for (int i = 0; i < 12; ++i) n.follow_gun[i] = s_follow_gun[i].load(std::memory_order_relaxed);
            n.follow_gun_key = s_follow_gun_key.load(std::memory_order_relaxed);
        }
    }
    n.path_t0 = s_hn_path_t0.load(std::memory_order_relaxed);
    n.path_ms = port_ms(rw_held()); n.path_onto = kPortOnto;
    n.hoff_apply = s_hn_hoff_apply.load(std::memory_order_relaxed);
    if (n.hoff_apply) for (int i = 0; i < 12; ++i) n.hoff[i] = s_hn_hoff[i].load(std::memory_order_relaxed);
    n.hoff_freeze = s_hn_hoff_freeze.load(std::memory_order_relaxed);
    n.finger_pose = s_hn_fpose.load(std::memory_order_relaxed);
    n.grip_pose = s_hn_gpose.load(std::memory_order_relaxed);
    {
        const uint64_t pair = s_hn_gpair.load(std::memory_order_relaxed);
        const int first = (int)(pair & 0xFFFFFF) - 1;
        if (pair != 0 && first == n.grip_pose) {
            n.grip_pose2 = (int)((pair >> 24) & 0xFFFFFF) - 1;
            n.grip_blend = (float)(pair >> 48) / 65535.0f;
        }
    }
    n.replay_pose = s_hn_replay.load(std::memory_order_relaxed);
    n.grip_note = s_hn_gnote.load(std::memory_order_relaxed);
    for (int i = 0; i < 3; ++i) n.grip_off[i] = s_hn_goff[i].load(std::memory_order_relaxed);
    strncpy_s(n.pose_override, sizeof(n.pose_override), s_hn_ovr[s_hn_ovr_i.load(std::memory_order_acquire)], _TRUNCATE);
    n.hand_grip_ok = s_hn_hgrip_ok.load(std::memory_order_relaxed);
    if (n.hand_grip_ok) for (int i = 0; i < 12; ++i) n.hand_grip[i] = s_hn_hgrip[i].load(std::memory_order_relaxed);
    return n;
}

void reload_flash_trace_tick();   // dev: the magazine parts frame by frame around a magazine state change
void reload_engine_ticks(bool poses_ok, const Vec3& hpos) {
    // A SHELL LET GO goes back to the pouch: the gesture's "grip released" leaves a magazine weapon
    // waiting at the belt (MagOut), but a shell weapon has no magazine out to wait for. The same for a
    // record restored as MagOut on a weapon that now loads by the shell.
    if (s_reload == ReloadState::MagOut && rw_shell_feed()) {
        // Let go while it was being pushed along the port: the push was already the hand's, so it goes home.
        if (s_port_active) { s_port_active = false; s_port_home_at = now_ticks(); reload_seat_complete(now_ticks()); }
        else set_state(ReloadState::Idle, "shell let go");
    }
    // The rack, the pump, the chamber and the rest of the reload's own ticks ride with it, not with
    // melee: switching melee off must not switch the slide off. They keep their pose gate.
    if (poses_ok) {
        slide_update(hpos);
        slide_montage_tick();
        anim_state_probe_tick();
        slide_fire_tick();
        shot_trim_tick();
        hidden_reload_tick();
        slide_chamber_tick();
        slide_copy_tick();
        slide_part_tick();
        slide_node_write_tick();
        reload_trace_tick();
    }
    // Per-weapon reload state: re-hide a magazine that is out on whichever actor renders the weapon
    // now, and mirror the live state into its record. Before the melee-off return, so switching melee
    // off never stops the reload state from saving.
    mag_hide_enforce();
    reload_state_mirror();
    ++s_engine_tick;
    cal_tick();
    ma_tick();   // the magazine by animation: plays advance, a grab on the magazine in the gun
    rk_tick();   // the charge handle by animation: the gun posed from the pull, and played home after the release
    // A handover belongs to the grip that was closed when it was given: the hold asks only while the hand is in its zone,
    // so a grip opened anywhere else is noticed here.
    if (g_sl_two_hand_handover_until.load(std::memory_order_relaxed) != 0 && !holster_grip_held(g_cfg.aim_left_hand))
        g_sl_two_hand_handover_until.store(0, std::memory_order_relaxed);
    reload_engine_owns_hands_publish();
    s_bolt_ready_pub.store(bolt_release_ready(), std::memory_order_relaxed);
    grip_zone_tube_tick();   // the support grip's two-handed zone, drawn (Show grab zones, and its calibration)
    belt_zone_tick();        // the belt magazine's grab zone, drawn (Show grab zones, and the belt calibration)
    stow_zone_tick();        // the chest stow zone, drawn (Show grab zones with a spent magazine in hand, and its calibration)
    receiver_zone_tick();    // the receiver's zone, drawn (Show grab zones with one in hand, and its calibration)
    prompt_tick();           // the reload prompts (reloadprompts): PULL / MAG / SHELL over what the reload waits on
    reload_hand_publish();
    reload_flash_trace_tick();
}

void reload_engine_released() {
    reload_release_all("manual reload and rack switched off");
    hint_outline_release();   // the outlines and the lifted round go back too (Fable review 2026-11-24)
    chl_release();
    ch_hide();
    s_reload_on = false;
    ak_engine_released();   // the Wwise detours stand down, an open mute window closes, an adopted emitter goes back
    // The state went Idle above with the engine already off, so its state hook did not run: the magazine
    // comes back, and the well marker, the slide into the well, the rack parts and the holds let go here.
    mag_hide_apply(false);
    reload_well_marker_update(false, Vec3{});
    reload_slide_reset();
    sc_teardown("released");
    sp_teardown("released");
    mag_drop_release();
    g_slide_zone_hot.store(false, std::memory_order_relaxed);
    g_reload_pose_hold_until.store(0, std::memory_order_release);
    // ...and this round's windows: the port push, the shot trim, the slide held forward after a rack.
    s_port_active = false; s_port_home_at = 0;
    g_shot_cut_at.store(0, std::memory_order_relaxed);
    s_sl_fwd_until = 0;
}

// ---- THE BELT MAGAZINE (Holster.cpp's hooks)

Vec3 reload_engine_mag_belt_point() { return mag_belt_point(); }
float reload_engine_mag_belt_radius() { return mag_belt_radius(); }
Quat reload_engine_mag_belt_quat() { return mag_belt_quat(); }

// ---- HOW EACH WEAPON RELOADS (halo_vr_reloads.json, Engine_weapons.inl)

void reload_weapons_init(const char* path) {
    if (path == nullptr || path[0] == 0) return;
    strcpy_s(s_rw_path, sizeof(s_rw_path), path);
    // Written ONCE from the built-in table when the player has no file ('wx' refuses an existing one),
    // stamped so a later build can tell it was never edited. User-owned, never shipped.
    FILE* f = nullptr;
    if (fopen_s(&f, s_rw_path, "wbx") == 0 && f != nullptr) {   // binary: the stamp is of these exact bytes
        const std::string text = rw::table_to_json(rw::default_table(), true);
        fwrite(text.data(), 1, text.size(), f);
        fclose(f);
        API::get()->log_info("[Halo-CampE-UEVR] RELOAD weapons: wrote the built-in table to %s", s_rw_path);
    }
    rw_poll();
}

void reload_weapons_poll() { rw_poll(); }

// ---- THE SHELL POUCH. A weapon loaded by the shell has no magazine to drop: its pouch is open on the
// belt whenever it has room and there is a shell to load, and a grip there takes one into the hand.
bool reload_engine_pouch_open() { return s_reload == ReloadState::Idle && am_pouch_open(); }
bool reload_engine_belt_stocked() { return am_belt_stocked(); }

bool reload_engine_shell_grab(bool grip_held) {
    static bool s_prev = false;
    const bool pressed = grip_held && !s_prev;   // a fresh close of the hand, not a grip carried in
    s_prev = grip_held;
    if (!pressed || !reload_engine_pouch_open() || holster_offhand_busy()) return false;
    return g_cfg.reload_mag != 0 && g_cfg.holster_enabled && holster_mag_hand_in();
}

// ---- THE PICK (reloadmagpick, doctrine and the rank scale in ConfigFields.inl). Our two exact
// answers, in the order the mode asks for them: the weapon's own magazine component (rank 4) and
// this weapon's SM_<stem>_Magazine* asset by name (rank 3). Mode 3 asks by name FIRST, to jump
// the empty-component window instead of waiting it out; every other mode lets the component
// answer first and falls back to the name. Both memoise per weapon key, so asking again is free.
API::UObject* reload_engine_mag_mesh(int* out_rank) {
    const int mode = g_cfg.reload_mag_pick;
    auto answer = [&](API::UObject* m, int r) { if (m != nullptr && out_rank != nullptr) *out_rank = r; return m; };
    if (mode == 0) {
        // Legacy: exactly the author's chain, and his chain's first rung is this component.
        return answer(native_mag_mesh_impl(false), 4);
    }
    if (mode == 3) { if (auto* nb = mag_asset_by_name_impl()) return answer(nb, 3); }
    if (auto* nm = native_mag_mesh_impl(true)) return answer(nm, 4);
    if (mode != 3) { if (auto* nb = mag_asset_by_name_impl()) return answer(nb, 3); }
    return nullptr;
}

// ---- THE PICK'S QUALITY. The rank the author's own survey hands back is HIS scale (3 magazine,
// 2 clip, 1 ammo) and it is not the scale above, so it is translated here rather than compared
// against thresholds it does not share. Which answer a mesh came from is settled by identity, not
// by its number: if our resolver returns that same object it is ours, with its own rank; anything
// else came off his survey, and the only survey hit worth drawing is one that carries both the
// word magazine and this weapon's name token, which is exactly his rank 3.
int reload_engine_mag_rank(API::UObject* mesh, int his_rank) {
    if (g_cfg.reload_mag_pick == 0) return 4;   // legacy latches whatever it finds, as he ships it
    if (mesh == nullptr) return 0;
    int mine = 0;
    if (reload_engine_mag_mesh(&mine) == mesh) return mine;
    return (his_rank >= 3) ? 2 : 0;
}

// ---- WHAT MAY BE DRAWN, WHAT MAY LATCH, AND WHEN TO ASK AGAIN.
namespace {
std::string s_mag_show_key = "";   // the weapon key whose pick is currently drawable (sentinel = none)
long long   s_mag_pick_at = 0;          // when the current pick was made (mode 2's retry clock)
bool        s_mag_rs_prev = false;      // a reload was already in flight last tick (mode 1's edge)
int         s_mag_rank = 0;             // how good the mesh currently on the marker is
}

// WHEN TO PICK AGAIN. A key change always re-picks, as it always did. Beyond that, a pick that is
// still PROVISIONAL must keep being re-picked until one of the two exact answers lands -- that,
// not the ranking, is what turned one bad tick into a session of carrying a crate. The three modes
// are three different ways of asking again and none of them walks the object array per tick.
bool reload_engine_mag_repick(const char* wk, const char* stored) {
    const bool key_changed = (wk != nullptr && wk[0] != 0 && (stored == nullptr || strcmp(wk, stored) != 0));
    const bool rs_now = reload_engine_reload_busy();
    const bool first_tick = rs_now && !s_mag_rs_prev;
    s_mag_rs_prev = rs_now;
    if (g_cfg.reload_mag_pick == 0 || key_changed) return key_changed;
    if (wk == nullptr || wk[0] == 0 || s_mag_rank >= 3) return false;
    if (g_cfg.reload_mag_pick == 1) return first_tick;
    return now_ticks() - s_mag_pick_at > ms_to_ticks(250);
}

// May this pick be put on the marker at all? Recorded as it is answered, so the tick's last word
// on the marker below knows whether what is on it belongs to the weapon in hand.
bool reload_engine_mag_pick_use(const char* wk, API::UObject* mesh, int his_rank) {
    s_mag_pick_at = now_ticks();
    const int rank = reload_engine_mag_rank(mesh, his_rank);
    s_mag_rank = rank;
    if (rank < 2) { s_mag_show_key = ""; return false; }
    s_mag_show_key = (wk != nullptr) ? wk : "";
    if (g_cfg.reload_vr_log)
        API::get()->log_info("[Halo-CampE-UEVR] RELOAD mag pick for %s: rank %d, %s",
                             (wk != nullptr) ? wk : "?", rank, rank >= 3 ? "final" : "provisional, retrying");
    return true;
}

// Only a final rank may latch the weapon key. A provisional stand-in leaves it unset, so the
// retry above keeps asking until the weapon's own magazine answers.
bool reload_engine_mag_pick_final(API::UObject* mesh, int his_rank) {
    return reload_engine_mag_rank(mesh, his_rank) >= 3;
}

// The author's "re-survey once for a pick weaker than a magazine" condition. Re-walking ~290k
// objects to find one weapon's magazine was always the wrong instrument, and the name resolver
// asks for that one asset directly, so no mode of ours arms it.
bool reload_engine_mag_resurvey(int rank) { return g_cfg.reload_mag_pick != 0 ? false : rank < 3; }

// The tick's last word on the marker: it may only be visible while what is on it was picked for
// the weapon in hand. Everything else -- a crate, an ammo pickup, the frag grenade, the previous
// weapon's magazine, the seed the component was spawned with -- is held hidden rather than drawn.
TrackedObject s_pr_belt_mesh;           // the belt magazine (or shell) last drawn, for the MAG / SHELL prompt's spot
uint32_t      s_pr_belt_mesh_tick = 0;
void reload_engine_mag_drawn(API::UObject* m, bool wanted) {
    // The MAG / SHELL hint's item: only while it is on the belt, never the same mesh drawn in the hand.
    if (m != nullptr && wanted && s_reload != ReloadState::MagHeld) { s_pr_belt_mesh.set(m); s_pr_belt_mesh_tick = s_engine_tick; }
    if (g_cfg.reload_mag_pick == 0 || m == nullptr || !wanted) return;
    const std::string wk = weapon_key();
    if (!wk.empty() && wk == s_mag_show_key) return;
    holster_marker_show(m, false);
    marker_render_drop(m);
}

// THE BELT MAGAZINE'S ZONE, AND THE PROOF THAT IT IS ALREADY ONE FRAME. This was read the wrong
// way round once and must not be again, so the algebra is written out and the log checks it at
// runtime. The belt point is a BODY-FRAME offset (x right, y up, z back, from the body anchor).
// The fetch hand arriving here is body frame too: Holster builds it as R(-yaw) * (hand_room -
// anchor). The drawn magazine is placed at room = anchor + R(+yaw) * belt, and the body-frame
// image of that room point is R(-yaw) * (room - anchor) = R(-yaw) * R(+yaw) * belt = belt,
// identically, for every yaw and every anchor. So |hand_body - belt| IS the distance from the
// hand to the drawn mesh, it is rotation invariant, and it carries no anchor term. Turning the
// belt point into a room point for the compare would have subtracted a room position from a body
// position: not a distance at all, and one that grows with the anchor, which on an origin
// carrying floor height would stop the grab firing and deadlock the reload in MAG_OUT.
//
// The log prints both sides with their frames named, and re-derotates the drawn point so the
// identity above is a measured number in the owner's log rather than a claim in a comment.
void reload_engine_mag_zone_measured(float dist_m, const Vec3& hand_body, const Vec3& belt_body,
                                     const Vec3& anchor, float yaw_cos, float yaw_sin) {
    cal_note_hand_body(hand_body, dist_m);   // the belt calibration's grab and carry
    // For the belt zone's sphere (belt_zone_tick): where it is in the room this tick, and how far the hand is.
    s_belt_room = Vec3{anchor.x + belt_body.x * yaw_cos + belt_body.z * yaw_sin, anchor.y + belt_body.y,
                       anchor.z + (-belt_body.x * yaw_sin + belt_body.z * yaw_cos)};
    s_belt_yc = yaw_cos; s_belt_ys = yaw_sin;
    s_belt_d = dist_m;
    s_belt_tick = s_engine_tick;
    s_belt_seen = true;
    if (!g_cfg.reload_vr_log) return;
    static uint32_t s_n = 0;
    if ((s_n++ % 15u) != 0u) return;
    const Vec3 room{anchor.x + belt_body.x * yaw_cos + belt_body.z * yaw_sin,
                    anchor.y + belt_body.y,
                    anchor.z + (-belt_body.x * yaw_sin + belt_body.z * yaw_cos)};
    const float rx = room.x - anchor.x, ry = room.y - anchor.y, rz = room.z - anchor.z;
    const Vec3 back{rx * yaw_cos + rz * (-yaw_sin), ry, rx * yaw_sin + rz * yaw_cos};
    const float err = std::sqrt((back.x - belt_body.x) * (back.x - belt_body.x)
                              + (back.y - belt_body.y) * (back.y - belt_body.y)
                              + (back.z - belt_body.z) * (back.z - belt_body.z));
    API::get()->log_info("[Halo-CampE-UEVR] RELOAD magzone: hand-to-belt=%.1fcm (need <=%.1f) | hand[body]=(%.3f %.3f %.3f) "
                         "belt[body]=(%.3f %.3f %.3f) -- ONE frame | drawn[room]=(%.3f %.3f %.3f) derotated back to "
                         "[body]=(%.3f %.3f %.3f), identity error %.4fcm | anchor[room]=(%.3f %.3f %.3f)",
                         dist_m * 100.0f, g_cfg.reload_mag_radius * 100.0f,
                         hand_body.x, hand_body.y, hand_body.z, belt_body.x, belt_body.y, belt_body.z,
                         room.x, room.y, room.z, back.x, back.y, back.z, err * 100.0f,
                         anchor.x, anchor.y, anchor.z);
}

// THE STOW TEST'S MEASUREMENT (Holster, while a magazine is in the hand or a zone is calibrated): the fetch hand in the
// same body frame as the belt magazine (right, up, back), with that frame's anchor and yaw. The chest stow cylinder
// (reloadstowpos / reloadstowsize) is tested and drawn in it. Kept apart from the belt grab's measurement above, so the
// grab, the MAG hint and the belt zone's sphere see nothing new while a magazine is held.
void reload_engine_mag_stow_measured(const Vec3& hand_body, const Vec3& anchor, float yaw_cos, float yaw_sin) {
    s_stow_hand = hand_body; s_stow_anchor = anchor; s_stow_yc = yaw_cos; s_stow_ys = yaw_sin;
    s_stow_tick = s_engine_tick;
    s_stow_seen = true;
}

bool reload_engine_mag_cands_stale(int rank) {
    if (rank >= 4) return false;
    const auto& hs = host::g_holster_state;
    const size_t n = hs.mag_cand_count();
    if (n == 0) return false;
    for (size_t k = 0; k < n; ++k) if (hs.mag_cand_alive(k)) return false;
    return true;
}

// THE MAGAZINE (OR SHELL) IN THE DRAWN HAND (halo_vr_reloads.json "handHold"). While Player IK draws the
// arms, the magazine sits where the game's own reload holds it: the hold read off that animation (where the
// part sits on the left wrist bone), composed with the wrist bone as it stands this tick. False -- and the
// controller placement below -- when the arms are hidden or are the old ones, the weapon has no hold, the aim
// hand is the left (the hold is the left hand's), or the bone cannot be read.
static bool drawn_wrist_world(Vec3* pos, QD* q, double* scale, API::UObject** arms_out = nullptr) {
    if (g_cfg.arm_driver != 2 || g_cfg.arm_hide || g_cfg.aim_left_hand) return false;
    auto* arms = follow_object(fp_weapon_root(), L"AttachParent");
    if (arms == nullptr || class_name_of(arms).find(L"BPC_FP_SkeletalMesh_C") == std::wstring::npos) return false;
    if (arms_out != nullptr) *arms_out = arms;
    static const API::FName s_wrist = make_fname(L"Wrist_L");
    XformD wx{};
    if (!sc_socket_world(arms, s_wrist, &wx)) return false;
    const double qn = std::sqrt(wx.qx * wx.qx + wx.qy * wx.qy + wx.qz * wx.qz + wx.qw * wx.qw);
    if (!(qn > 0.5) || !std::isfinite(wx.tx) || !std::isfinite(wx.ty) || !std::isfinite(wx.tz)) return false;
    *q = QD{wx.qx / qn, wx.qy / qn, wx.qz / qn, wx.qw / qn};
    *scale = (wx.sx > 1e-6) ? wx.sx : 1.0;
    *pos = Vec3{(float)wx.tx, (float)wx.ty, (float)wx.tz};
    return true;
}

// A hold (cm along a frame's axes, scaled with it, then a rotation) put into the world, and back.
static void hold_to_world(const Vec3& fp, const QD& fq, double sc, const float h[7], Vec3* p, QD* q) {
    const double off[3] = {h[0] * sc, h[1] * sc, h[2] * sc};
    double o[3]; qd_rot(fq, off, o);
    *p = Vec3{(float)(fp.x + o[0]), (float)(fp.y + o[1]), (float)(fp.z + o[2])};
    *q = qd_mul(fq, QD{h[3], h[4], h[5], h[6]});
}
static void world_to_hold(const Vec3& fp, const QD& fq, double sc, const Vec3& p, const QD& q, float h[7]) {
    const double d[3] = {(double)p.x - fp.x, (double)p.y - fp.y, (double)p.z - fp.z};
    double o[3]; qd_rot(qd_conj(fq), d, o);
    const double s = sc > 1e-6 ? sc : 1.0;
    h[0] = (float)(o[0] / s); h[1] = (float)(o[1] / s); h[2] = (float)(o[2] / s);
    QD r = qd_mul(qd_conj(fq), q);
    if (r.w < 0.0) r = QD{-r.x, -r.y, -r.z, -r.w};
    h[3] = (float)r.x; h[4] = (float)r.y; h[5] = (float)r.z; h[6] = (float)r.w;
}

// THE POSE A WEAPON'S ENTRY NAMES (halo_vr_reloads.json handPose / rack.handPose) in the pose library, or -1: none, or
// a name this build's library does not have -- said once in the log, and the built-in hold or grip is used.
namespace {
int pose_named(const std::string& name, palettearm::PoseKind kind) {
    if (name.empty()) return -1;
    const int i = palettearm::pose_find(name.c_str());
    const palettearm::PoseFrame* f = palettearm::pose_at(i);
    if (f != nullptr && f->kind == kind) return i;
    static std::vector<std::string> s_said;   // each unknown name once (a weapon can name a bad hold AND a bad grip)
    if (std::find(s_said.begin(), s_said.end(), name) == s_said.end() && s_said.size() < 32) {
        s_said.push_back(name);
        const char* what = kind == palettearm::PoseKind::Held ? "hold" : "grip";
        API::get()->log_info("[Halo-CampE-UEVR] RELOAD halo_vr_reloads.json names a %s pose '%s' this build does not have -- the built-in %s is used",
                             what, name.c_str(), what);
    }
    return -1;
}
// The held item's pose now: the hold calibration's choice while it runs, else the weapon's handPose. The grip's: the
// slide-grab calibration's, else rack.handPose.
int held_pose_now(const reloadweapons::Weapon& w) { return s_cal_mode == 1 ? s_cal_pose : pose_named(w.hand_pose, palettearm::PoseKind::Held); }
int grip_pose_now(const reloadweapons::Weapon& w) { return s_cal_mode == 3 ? s_cal_grip_pose : pose_named(w.rack.hand_pose, palettearm::PoseKind::Grip); }
// The item has a place in the drawn hand: a chosen pose, or handHold.
bool held_have_hold(const reloadweapons::Weapon& w) { return held_pose_now(w) >= 0 || w.have_hold; }
}  // namespace

// The weapon's hold -- the chosen pose's, else handHold -- eased toward where it sits as it goes in (handHoldInsert)
// by the published push.
// ...then moved by the weapon's handHoldOffset (or Calibrate magazine hand offset's own while it runs): cm in the
// wrist's frame, on top of whichever hold is in use.
static void held_hold_now(const reloadweapons::Weapon& w, float h[7]) {
    const palettearm::PoseFrame* pf = palettearm::pose_at(held_pose_now(w));
    const float* a = pf != nullptr ? pf->a : w.hold;
    for (int i = 0; i < 7; ++i) h[i] = a[i];
    const float u = s_push_now;
    if (w.have_hold_insert && u > 0.0f) {
        const float* b = w.hold_insert;
        for (int i = 0; i < 3; ++i) h[i] = a[i] + (b[i] - a[i]) * u;
        float d = 0.0f; for (int i = 3; i < 7; ++i) d += a[i] * b[i];
        const float sgn = d < 0.0f ? -1.0f : 1.0f;
        float n = 0.0f;
        for (int i = 3; i < 7; ++i) { h[i] = a[i] + (sgn * b[i] - a[i]) * u; n += h[i] * h[i]; }
        n = std::sqrt(n);
        if (n > 1e-6f) for (int i = 3; i < 7; ++i) h[i] /= n;
    }
    const float* off = s_cal_mode == 6 ? s_cal_item_off : (w.have_hand_hold_off ? w.hand_hold_off : nullptr);
    if (off != nullptr) for (int i = 0; i < 3; ++i) h[i] += off[i];
}

static double   s_drawn_ws = 1.0;       // the drawn wrist's scale, as hand_hold_world last read it, and when
static unsigned s_drawn_ws_tick = ~0u;
static API::UObject* s_hh_arms = nullptr;   // the arms and the hold hand_hold_world last used (reload_engine_render_held)
static float    s_hh_h[7] = {0, 0, 0, 0, 0, 0, 1};
static Vec3     s_hh_wrist{};
static bool hand_hold_world(Vec3* place, float* pd, float* yd, float* rd) {
    const auto& w = rw_held();
    if (!held_have_hold(w)) return false;
    Vec3 wp{}; QD wq{0.0, 0.0, 0.0, 1.0}; double ws = 1.0;
    API::UObject* arms = nullptr;
    if (!drawn_wrist_world(&wp, &wq, &ws, &arms)) return false;
    s_drawn_ws = ws; s_drawn_ws_tick = s_engine_tick;
    float h[7]; held_hold_now(w, h);
    s_hh_arms = arms; s_hh_wrist = wp;
    for (int i = 0; i < 7; ++i) s_hh_h[i] = h[i];
    QD q{};
    hold_to_world(wp, wq, ws, h, place, &q);
    quat_to_rotator((float)q.x, (float)q.y, (float)q.z, (float)q.w, pd, yd, rd);
    return true;
}

// THE DRAWN HAND ON THE MAGAZINE GOING IN (place 4), as a MOVE OF THE HAND IN ITS OWN FRAME: where the hand would
// hold the magazine as the controller carries it (no slide), and where it holds it as drawn now (the slide eased in),
// both the magazine times the inverse of its hold; the second in the first's frame. Player IK applies that to the
// hand it already has. A first version placed the wrist ABSOLUTELY in the weapon marker's frame through the gun
// mesh's (x and y swapped), which holds for the shotgun the recordings came from and put the rifle's hand 50 cm off
// its controller (FA 2026-11-13, PADRIFT target-base=(-29 -20 -34) cm): a delta needs no frame but the wrist's own.
// Axes: the palette wrist's forward/left/up are the UE Wrist_L's X, -Y and Z (handrec README), so a move in the UE
// wrist's frame is D * move and a turn is D * turn * D, D = diag(1, -1, 1); palette units of 304.8 cm, unscaled.
// THE SAME WRIST IN THE GUN'S FRAME (on_gun: a magazine on the gun or sliding into its well). A
// move relative to the controller is worked out on the tick and applied to the controller's pose at render rate, so any
// gap between the two swings round as the controller turns: the hand slid off the magazine while the player turned the
// gun during a push or pull (user 2026-11-14). The magazine is the gun's, so the wrist is given in the gun's frame and the
// arm places it on the drawn gun. The frame is the one rack_grip_anchor uses (the gun mesh's own frame, x and y swapped,
// palette units); the wrist's axes map as above (forward = Wrist_L X, left = -Y, up = Z). The arm checks it against the
// controller placement before trusting it (PaletteArm, place 4).
static bool hand_follow_gun_frame(const double wp[3], const QD& wq, float out[12]) {
    API::UObject* src = s_np_src.get();
    if (src == nullptr) src = reload_weapon_default_comp();
    XformD gx{};
    if (src == nullptr || !sc_component_world(src, &gx)) return false;
    ma_body_uncomp(&gx);   // the gun's frame before a body lock moved its mesh
    const QD gi = qd_conj(QD{gx.qx, gx.qy, gx.qz, gx.qw});
    const double sc = gx.sx > 1e-6 ? gx.sx : 1.0;
    const double d[3] = {wp[0] - gx.tx, wp[1] - gx.ty, wp[2] - gx.tz};
    double l[3]; qd_rot(gi, d, l);
    for (int i = 0; i < 3; ++i) l[i] /= sc;
    const QD wl = qd_mul(gi, wq);   // the wrist, turned into the gun's frame
    const double ex[3] = {1, 0, 0}, ey[3] = {0, -1, 0}, ez[3] = {0, 0, 1};
    double F[3], L[3], U[3]; qd_rot(wl, ex, F); qd_rot(wl, ey, L); qd_rot(wl, ez, U);
    const double u = 1.0 / 304.8;
    const float f[12] = {(float)(l[1] * u), (float)(l[0] * u), (float)(l[2] * u),
                         (float)F[1], (float)F[0], (float)F[2],
                         (float)L[1], (float)L[0], (float)L[2],
                         (float)U[1], (float)U[0], (float)U[2]};
    for (int i = 0; i < 12; ++i) if (!std::isfinite(f[i])) return false;
    for (int i = 0; i < 12; ++i) out[i] = f[i];
    return true;
}

static void hand_follow_publish(const Vec3& carried_w, const Quat& carried_q, const Vec3& item_w, const Quat& item_q, bool on_gun = false) {
    const auto& w = rw_held();
    if (!held_have_hold(w)) return;
    if (s_drawn_ws_tick != s_engine_tick) return;   // hand_hold_world read the wrist this tick
    const double ws = s_drawn_ws > 1e-6 ? s_drawn_ws : 1.0;
    float h[7]; held_hold_now(w, h);
    const QD hq{h[3], h[4], h[5], h[6]};
    const double hl[3] = {h[0] * ws, h[1] * ws, h[2] * ws};
    auto wrist_of = [&](const Vec3& p, const Quat& q, double out_p[3], QD* out_q) {
        *out_q = qd_mul(QD{q.x, q.y, q.z, q.w}, qd_conj(hq));
        double ho[3]; qd_rot(*out_q, hl, ho);
        out_p[0] = p.x - ho[0]; out_p[1] = p.y - ho[1]; out_p[2] = p.z - ho[2];
    };
    double p0[3], p1[3]; QD q0{}, q1{};
    wrist_of(carried_w, carried_q, p0, &q0);
    wrist_of(item_w, item_q, p1, &q1);
    {
        float g[12];
        const bool gok = on_gun && hand_follow_gun_frame(p1, q1, g);
        if (gok) {
            for (int i = 0; i < 12; ++i) s_follow_gun[i].store(g[i], std::memory_order_relaxed);
            s_follow_gun_key.store((uint32_t)std::hash<std::string>{}(weapon_key()), std::memory_order_relaxed);
        }
        s_follow_gun_ok.store(gok, std::memory_order_relaxed);
    }
    const QD q0i = qd_conj(q0);
    const double dw[3] = {p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]};
    double dl[3]; qd_rot(q0i, dw, dl);
    const QD dq = qd_mul(q0i, q1);
    const double ex[3] = {1, 0, 0}, ey[3] = {0, 1, 0}, ez[3] = {0, 0, 1};
    double X[3], Y[3], Z[3]; qd_rot(dq, ex, X); qd_rot(dq, ey, Y); qd_rot(dq, ez, Z);
#if HALO_VR_DEV
    // The move, taken apart once a second: what the magazine did (moved, turned) and what that made of the hand.
    // A hand move larger than the magazine's move plus the hold's lever times the turn would be a frame error.
    if (g_cfg.reload_vr_log) {
        static long long s_fl_at = 0;
        if (now_ticks() - s_fl_at > ms_to_ticks(1000)) {
            s_fl_at = now_ticks();
            const double mm[3] = {item_w.x - carried_w.x, item_w.y - carried_w.y, item_w.z - carried_w.z};
            const QD mq = qd_mul(qd_conj(QD{carried_q.x, carried_q.y, carried_q.z, carried_q.w}), QD{item_q.x, item_q.y, item_q.z, item_q.w});
            const double mang = 2.0 * std::acos((std::min)(1.0, std::fabs(mq.w))) * 57.29578;
            const double hang = 2.0 * std::acos((std::min)(1.0, std::fabs(dq.w))) * 57.29578;
            API::get()->log_info("[Halo-CampE-UEVR] RELOAD hand follow: magazine moved %.1f cm and turned %.0f deg; hand moved %.1f cm and "
                                 "turned %.0f deg (hold lever %.1f cm, wrist scale %.2f)",
                                 std::sqrt(mm[0] * mm[0] + mm[1] * mm[1] + mm[2] * mm[2]), mang,
                                 std::sqrt(dw[0] * dw[0] + dw[1] * dw[1] + dw[2] * dw[2]), hang,
                                 std::sqrt(hl[0] * hl[0] + hl[1] * hl[1] + hl[2] * hl[2]), ws);
        }
    }
#endif
    const double u = 1.0 / (ws * 304.8);
    const float f[12] = {(float)(dl[0] * u), (float)(-dl[1] * u), (float)(dl[2] * u),
                         (float)X[0], (float)-X[1], (float)X[2],
                         (float)-Y[0], (float)Y[1], (float)-Y[2],
                         (float)Z[0], (float)-Z[1], (float)Z[2]};
    for (int i = 0; i < 12; ++i) if (!std::isfinite(f[i])) return;
    for (int i = 0; i < 12; ++i) s_follow[i].store(f[i], std::memory_order_relaxed);
    s_follow_tick.store(s_engine_tick, std::memory_order_relaxed);
    s_follow_ok.store(true, std::memory_order_relaxed);
}

// A quaternion (x, y, z, w) and a basis (forward, left, up columns) for the hold offset's file form.
static void basis_to_quat(const float b[9], float q[4]) {
    const float m00 = b[0], m10 = b[1], m20 = b[2], m01 = b[3], m11 = b[4], m21 = b[5], m02 = b[6], m12 = b[7], m22 = b[8];
    const float tr = m00 + m11 + m22;
    float x, y, z, w;
    if (tr > 0.0f) { const float s = std::sqrt(tr + 1.0f) * 2.0f; w = 0.25f * s; x = (m21 - m12) / s; y = (m02 - m20) / s; z = (m10 - m01) / s; }
    else if (m00 > m11 && m00 > m22) { const float s = std::sqrt(1.0f + m00 - m11 - m22) * 2.0f; w = (m21 - m12) / s; x = 0.25f * s; y = (m01 + m10) / s; z = (m02 + m20) / s; }
    else if (m11 > m22) { const float s = std::sqrt(1.0f + m11 - m00 - m22) * 2.0f; w = (m02 - m20) / s; x = (m01 + m10) / s; y = 0.25f * s; z = (m12 + m21) / s; }
    else { const float s = std::sqrt(1.0f + m22 - m00 - m11) * 2.0f; w = (m10 - m01) / s; x = (m02 + m20) / s; y = (m12 + m21) / s; z = 0.25f * s; }
    const float n = std::sqrt(x * x + y * y + z * z + w * w);
    q[0] = x / n; q[1] = y / n; q[2] = z / n; q[3] = w / n;
    if (q[3] < 0.0f) for (int i = 0; i < 4; ++i) q[i] = -q[i];
}
static void quat_to_basis(const float q[4], float b[9]) {
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    b[0] = 1 - 2 * (y * y + z * z); b[1] = 2 * (x * y + w * z);     b[2] = 2 * (x * z - w * y);
    b[3] = 2 * (x * y - w * z);     b[4] = 1 - 2 * (x * x + z * z); b[5] = 2 * (y * z + w * x);
    b[6] = 2 * (x * z + w * y);     b[7] = 2 * (y * z - w * x);     b[8] = 1 - 2 * (x * x + y * y);
}

#include "core/reload/Engine_mag_anim.inl"   // the magazine by the weapon's own animation (halo_vr_reloads.json "magazine")

int  reload_engine_ma_held(bool grip, bool have_left, const Vec3& hand_l) { return ma_held(grip, have_left, hand_l); }
bool reload_engine_ma_grip_release() { return ma_grip_release(); }

#include "core/reload/Engine_calib.inl"   // the magazine-hold and belt-spot calibrations
#include "core/reload/Engine_eject_cal.inl"   // the round eject, calibrated by hand (mode 11)
#include "core/reload/Engine_chamber_round.inl"   // the chambered round shown, placed by hand (mode 13)
#include "core/reload/Engine_prompt.inl"  // the reload prompts: when PULL / MAG / SHELL shows
#include "core/reload/Engine_hint_cal.inl"   // the reload hints placed by hand (mode 12)
#include "core/reload/Engine_hint_outline.inl"   // the reload hints as outlines on the thing (reloadhintstyle)

// ---- THE HELD MAGAZINE, RE-PLACED ON THE DRAWN HAND EVERY FRAME (reloadheldrender, default on). The tick places the
// magazine from the drawn wrist as the TICK read it, and the render registry re-anchors that against the camera, so
// any move of the arms between that read and the frame that draws them (walking, a jump, the camera's own travel)
// left the magazine behind the hand: user 2026-11-21, "if I start walking ... the mag starts moving in my hand and
// doesn't track", worst with the Assault Rifle and in a jump, the magazine clear of the hand mid-move. The arms are
// what the player sees, so the frame here re-reads the Wrist_L socket and puts the same hold on it: the magazine is
// placed in the hand's own frame, read at the instant it is drawn. Only for the free hold in the drawn hand; on the
// gun and in the slide the magazine has its own frame. The socket call is prepared on the tick (function and
// parameters), so a frame pays one reflected call and no lookup. 0 = the tick placement alone (dev A/B).
namespace {
struct HeldRender {
    TrackedObject mag, arms;      // arms: the FRAME object -- the arms (kind 0, their Wrist_L) or the gun mesh (kind 1)
    int kind = 0;
    API::UFunction* fn = nullptr;
    uint32_t ret_off = 0;
    alignas(16) uint8_t params[RIG_PARAM_BUF] = {0};
    float h[7] = {0, 0, 0, 0, 0, 0, 1};
    Vec3 tick_wrist{};
    Vec3 tick_place{};            // kind 0: the magazine where the tick placed it (s_held_draw)
    bool have_tick_place = false;
    unsigned long long at_ms = 0;
    unsigned long long follow_from_ms = 0;   // the frame follows from here: a new frame object settles first
};
HeldRender s_hr;
std::atomic<uint32_t> s_hr_seq{0};   // odd while the tick writes s_hr
std::atomic<bool>     s_hr_on{false};
API::UObject*         s_hr_fn_for = nullptr;   // the frame object the prepared call was built for (tick only)
int                   s_hr_kind_for = -1;
}
// kind 0: the hold h is in the frame of `frame`'s Wrist_L socket; kind 1: in `frame`'s own component frame.
static void held_render_set(API::UObject* m, API::UObject* frame, int kind, const float h[7], const Vec3& tick_pos,
                            const Vec3* tick_place = nullptr) {
    // A FOLLOW THAT HAS JUST STARTED, or moved to another frame (a grab on the gun, the hand to the gun and back): the
    // frame's render-time read and the tick's disagree for the first frames while the gun is posed onto its reload
    // animation (47-79 cm on the grab, log 2026-11-25), which drew the magazine somewhere else for a frame (user
    // 2026-11-25: "the brief flash of the pistol mag when I grab it"). The tick's own place shows for 100 ms first.
    // Kind 2, the gun's own magazine part, has no such wait: read as the frame is drawn, it IS the drawn magazine.
    const bool fresh = !s_hr_on.load(std::memory_order_acquire) || s_hr.kind != kind || s_hr.arms.ptr != frame;
    s_hr_seq.fetch_add(1, std::memory_order_acq_rel);
    // Nor does the drawn wrist taking a magazine straight off the gun (a finished pull, a push taken back; drawn on the
    // gun's magazine part, or on the gun mesh where that part cannot be read): the hand was drawn on that magazine, and
    // the tick's place shown meanwhile was a tick behind the hand while moving.
    // Only a hold on the gun still being drawn: after a seat nothing switches the hold off, so a later grab from the belt
    // would otherwise read as coming straight off the gun and lose the settle it needs.
    const bool off_part = s_hr_on.load(std::memory_order_acquire) && (s_hr.kind == 2 || s_hr.kind == 1) && kind == 0 &&
                          GetTickCount64() - s_hr.at_ms < 100ull;
    if (fresh) s_hr.follow_from_ms = GetTickCount64() + (kind == 2 || off_part ? 0ull : 100ull);
    if (s_hr.mag.ptr != m) s_hr.mag.set(m);
    if (s_hr.arms.ptr != frame || s_hr_fn_for != frame || s_hr_kind_for != kind) {
        s_hr.arms.set(frame);
        s_hr.kind = kind;
        s_hr.fn = sc_fn(frame, kind == 0 ? L"GetSocketTransform" : L"K2_GetComponentToWorld");
        s_hr_fn_for = frame; s_hr_kind_for = kind;
        bool ok = s_hr.fn != nullptr;
        memset(s_hr.params, 0, sizeof(s_hr.params));
        if (ok && kind == 0) {
            static const API::FName s_wrist = make_fname(L"Wrist_L");
            const uint8_t space = 0;   // RTS_World
            sm_put(s_hr.fn, s_hr.params, sizeof(s_hr.params), L"InSocketName", &s_wrist, sizeof(int32_t) * 2, &ok);
            sm_put(s_hr.fn, s_hr.params, sizeof(s_hr.params), L"TransformSpace", &space, 1, &ok);
        }
        if (ok) {
            auto* r = s_hr.fn->find_property(L"ReturnValue");
            if (r == nullptr || (size_t)r->get_offset() + sizeof(XformD) > sizeof(s_hr.params)) ok = false;
            else s_hr.ret_off = (uint32_t)r->get_offset();
        }
        if (!ok) s_hr.fn = nullptr;
    }
    for (int i = 0; i < 7; ++i) s_hr.h[i] = h[i];
    s_hr.tick_wrist = tick_pos;
    s_hr.have_tick_place = tick_place != nullptr;
    if (tick_place != nullptr) s_hr.tick_place = *tick_place;
    else s_hd_corr_ms.store(0, std::memory_order_release);   // on the gun: a move from the free hold no longer applies
    s_hr.at_ms = GetTickCount64();
    s_hr_seq.fetch_add(1, std::memory_order_acq_rel);
    s_hr_on.store(s_hr.fn != nullptr, std::memory_order_release);
}
static void held_render_off() { s_hr_on.store(false, std::memory_order_release); s_hd_corr_ms.store(0, std::memory_order_release); }
// The free hold in the drawn hand: the hold hand_hold_world used, on the arms' Wrist_L.
static void held_render_note(API::UObject* m, bool on) {
    if (!on || m == nullptr || s_hh_arms == nullptr || !g_cfg.reload_held_render) { held_render_off(); return; }
    held_render_set(m, s_hh_arms, 0, s_hh_h, s_hh_wrist, &s_held_draw);
}
// The push in and the pull out (user 2026-11-21: "it still lags when locomoting in those cases"): the magazine is on
// its way into or out of the gun, and the drawn hand already follows it in the GUN's frame (hand_follow_gun_frame), so
// the magazine rides the gun mesh: its tick pose is taken in the gun component's frame and rebuilt from the
// component as the frame is drawn.
static void held_render_note_gun(API::UObject* m, const Vec3& p, const Quat& q) {
    if (m == nullptr || !g_cfg.reload_held_render) { held_render_off(); return; }
    API::UObject* src = s_np_src.get();
    if (src == nullptr) src = reload_weapon_default_comp();
    XformD gx{};
    if (src == nullptr || !sc_component_world(src, &gx)) { held_render_off(); return; }
    const double qn = std::sqrt(gx.qx * gx.qx + gx.qy * gx.qy + gx.qz * gx.qz + gx.qw * gx.qw);
    if (!(qn > 0.5)) { held_render_off(); return; }
    const Vec3 gp{(float)gx.tx, (float)gx.ty, (float)gx.tz};
    float h[7];
    world_to_hold(gp, QD{gx.qx / qn, gx.qy / qn, gx.qz / qn, gx.qw / qn}, gx.sx > 1e-6 ? gx.sx : 1.0, p, QD{q.x, q.y, q.z, q.w}, h);
    for (int i = 0; i < 7; ++i) if (!std::isfinite(h[i])) { held_render_off(); return; }
    held_render_set(m, src, 1, h, gp);
}
// ON THE GUN, BY ITS ANIMATION: the magazine is drawn where the gun's own magazine part is (ma_held_place), so the hold is
// taken in that PART's frame and rebuilt from the part as the frame is drawn -- after the body lock has been applied at
// draw time (reload_body_frame), so the copy and the drawn gun come from the same frame. Taken in the gun mesh's frame,
// the hold was measured against the mesh as the tick saw it (a lock one frame old), and for the first 100 ms the tick's
// place itself was drawn: the copy sat ~7 cm off the drawn gun for a frame on every grab (user 2026-11-28, headset video:
// "the flashing mag issue is back ... it only happens when I grip the mag").
static void held_render_note_part(API::UObject* m, const Vec3& p, const Quat& q) {
    API::UObject* part = ma_mag_comp();
    XformD px{};
    if (part == nullptr || !sc_component_world(part, &px)) { held_render_note_gun(m, p, q); return; }
    if (m == nullptr || !g_cfg.reload_held_render) { held_render_off(); return; }
    const double qn = std::sqrt(px.qx * px.qx + px.qy * px.qy + px.qz * px.qz + px.qw * px.qw);
    if (!(qn > 0.5)) { held_render_note_gun(m, p, q); return; }
    const Vec3 pp{(float)px.tx, (float)px.ty, (float)px.tz};
    float h[7];
    world_to_hold(pp, QD{px.qx / qn, px.qy / qn, px.qz / qn, px.qw / qn}, px.sx > 1e-6 ? px.sx : 1.0, p, QD{q.x, q.y, q.z, q.w}, h);
    for (int i = 0; i < 7; ++i) if (!std::isfinite(h[i])) { held_render_note_gun(m, p, q); return; }
    held_render_set(m, part, 2, h, pp);
}

void reload_engine_render_held() {
    CFG_HOOK_READ;   // off the game thread: see core/config/CfgRead.hpp
    if (!g_cfg.reload_held_render || g_cfg.mag_render == 0 || !service_active(SVC_MARKER_ANCHOR)) return;
    if (!s_hr_on.load(std::memory_order_acquire)) return;
    const uint32_t s0 = s_hr_seq.load(std::memory_order_acquire);
    if (s0 & 1u) return;
    TrackedObject mag = s_hr.mag, arms = s_hr.arms;
    API::UFunction* fn = s_hr.fn;
    const uint32_t ret_off = s_hr.ret_off;
    alignas(16) uint8_t p[RIG_PARAM_BUF];
    memcpy(p, s_hr.params, sizeof(p));
    float h[7]; for (int i = 0; i < 7; ++i) h[i] = s_hr.h[i];
    const Vec3 tw = s_hr.tick_wrist;
    const Vec3 tplace = s_hr.tick_place;
    const bool have_tplace = s_hr.have_tick_place && s_hr.kind == 0;
    const unsigned long long at = s_hr.at_ms;
    const unsigned long long follow_from = s_hr.follow_from_ms;
#if HALO_VR_DEV
    const int hr_kind = s_hr.kind;
#endif
    if (s_hr_seq.load(std::memory_order_acquire) != s0) return;   // the tick got in: this frame keeps the registry's place
    if (fn == nullptr || GetTickCount64() - at > 100ull) return;   // no fresh hold: the hand let go or the ticks stopped
    if (GetTickCount64() < follow_from) return;                     // just started: the tick's place until it settles
    auto* m = mag.get();
    auto* a = arms.get();
    if (m == nullptr || a == nullptr) return;
    fn->call(a, p);
    XformD wx{};
    memcpy(&wx, p + ret_off, sizeof(XformD));
    const double qn = std::sqrt(wx.qx * wx.qx + wx.qy * wx.qy + wx.qz * wx.qz + wx.qw * wx.qw);
    if (!(qn > 0.5) || !std::isfinite(wx.tx) || !std::isfinite(wx.ty) || !std::isfinite(wx.tz)) return;
    const Vec3 wp{(float)wx.tx, (float)wx.ty, (float)wx.tz};
    // A frame read far from the tick's (a respawn, a swap mid-frame, the gun posed onto an animation) is not the hand or
    // the gun the tick placed it from: keep the registry's place. A real move between the two is ~1 cm, ~12 cm at worst
    // (log 2026-11-25); it was 150 cm, which let a 79 cm read through on a grab.
    const float jx = wp.x - tw.x, jy = wp.y - tw.y, jz = wp.z - tw.z;
    const float jump = std::sqrt(jx * jx + jy * jy + jz * jz);
    if (jump > 30.0f) return;
    Vec3 place{}; QD q{};
    hold_to_world(wp, QD{wx.qx / qn, wx.qy / qn, wx.qz / qn, wx.qw / qn}, wx.sx > 1e-6 ? wx.sx : 1.0, h, &place, &q);
    float pd = 0.0f, yd = 0.0f, rd = 0.0f;
    quat_to_rotator((float)q.x, (float)q.y, (float)q.z, (float)q.w, &pd, &yd, &rd);
    // TWO-CLOCKS: render rate -- this IS the render pass (reload_engine_render_held): the held magazine on this frame's drawn hand
    holster_marker_place_rot(m, place, pd, yd, rd);
#if HALO_VR_DEV
    // THE HOP OFF THE GUN: on the first frame drawn on the wrist after frames drawn on the gun, how far the magazine
    // moved from the last frame -- one frame of hand motion if the gun's frame and the wrist agree, more if they do not.
    {
        static int s_hop_kind = -1; static Vec3 s_hop_p{}; static unsigned long long s_hop_at = 0;
        const unsigned long long now = GetTickCount64();
        const int k = hr_kind;
        if (g_cfg.reload_vr_log && k == 0 && (s_hop_kind == 1 || s_hop_kind == 2) && now - s_hop_at < 50ull) {
            const float dx = place.x - s_hop_p.x, dy = place.y - s_hop_p.y, dz = place.z - s_hop_p.z;
            API::get()->log_info("[Halo-CampE-UEVR] RELOAD held render: off the %s onto the drawn wrist, the magazine moved %.1f cm in one frame",
                                 s_hop_kind == 2 ? "gun's magazine" : "gun", std::sqrt(dx * dx + dy * dy + dz * dz));
        }
        s_hop_kind = k; s_hop_p = place; s_hop_at = now;
    }
#endif
    // Where this frame drew it, as a move from the tick's place: the seat and insertion tests add it (held_draw_seen).
    // Not if the tick has re-set or switched off the hold since this frame read it: held_render_off() and a hold on the
    // gun retire the move, and a store after them would bring it back.
    if (have_tplace && s_hr_seq.load(std::memory_order_acquire) == s0 && s_hr_on.load(std::memory_order_acquire)) {
        s_hd_corr[0].store(place.x - tplace.x, std::memory_order_relaxed);
        s_hd_corr[1].store(place.y - tplace.y, std::memory_order_relaxed);
        s_hd_corr[2].store(place.z - tplace.z, std::memory_order_relaxed);
        s_hd_corr_ms.store(GetTickCount64(), std::memory_order_release);
    }
#if HALO_VR_DEV
    // The correction, once a second: how far the drawn wrist moved between the tick's read and the frame -- what the
    // magazine used to trail the hand by.
    if (g_cfg.reload_vr_log) {
        static unsigned long long s_said = 0, s_n = 0; static float s_max = 0.0f, s_sum = 0.0f;
        ++s_n; s_sum += jump; if (jump > s_max) s_max = jump;
        const unsigned long long now = GetTickCount64();
        if (now - s_said > 1000ull) {
            API::get()->log_info("[Halo-CampE-UEVR] RELOAD held render: the %s moved %.1f cm on average (max %.1f) between the tick's read and the frame, over %llu frames; the magazine follows it",
                                 s_hr.kind == 0 ? "drawn wrist" : s_hr.kind == 2 ? "gun's magazine" : "gun", s_n ? s_sum / (float)s_n : 0.0f, s_max, s_n);
            s_said = now; s_n = 0; s_sum = 0.0f; s_max = 0.0f;
        }
    }
#endif
}

bool reload_engine_mag_in_hand(API::UObject* m, const Vec3& gpos, const Vec3& hpos, float pitchr, float yawr, float rollr) {
    Vec3  place = holster_room_to_world(gpos, hpos);
    float pd = pitchr * RAD2DEG, yd = yawr * RAD2DEG, rd = rollr * RAD2DEG;
    if (s_cal_mode == 1 || s_cal_mode == 6) return cal_place_magazine(m, place, rotator_to_quat(pd, yd, rd), hpos);
    const bool in_drawn_hand = hand_hold_world(&place, &pd, &yd, &rd);
    {
        static int s_said = -1;
        if (g_cfg.reload_vr_log && (int)in_drawn_hand != s_said) {
            s_said = (int)in_drawn_hand;
            API::get()->log_info("[Halo-CampE-UEVR] RELOAD in hand: %s", in_drawn_hand
                ? "placed in the drawn hand (the game's own hold on Wrist_L, halo_vr_reloads.json handHold)"
                : "placed from the controller (reloadhandoff)");
        }
    }
    // The in-hand tuning (reloadhandoff / reloadhandrot), in the hand's frame: UE local
    // axes are x forward, y right, z up, so (right, up, forward) maps to (z, x, y).
    // A weapon calibrated on the controller (controllerHold) uses its own hold there.
    if (!in_drawn_hand) {
        const Quat qh = rotator_to_quat(pd, yd, rd);
        float h[7]; ctrl_hold_for(rw_held(), h);
        Vec3 p{}; QD q{};
        hold_to_world(place, QD{qh.x, qh.y, qh.z, qh.w}, 1.0, h, &p, &q);
        place = p;
        quat_to_rotator((float)q.x, (float)q.y, (float)q.z, (float)q.w, &pd, &yd, &rd);
    }
    // THE CONTROLLER CARRIES IT INTO THE WELL. Once the slide starts, the drawn hand follows the magazine (place 4),
    // so the magazine must not follow the drawn hand any more -- that loop would leave nothing to push it in. Its
    // place in the controller's frame is taken as the slide begins and the controller carries it from there.
    // The same holds while a magazine on the gun is pulled or pushed along its animation (ma_hand_follows): measured
    // from the drawn wrist, each tick's follow undid the last, and the arm flicked between the two faster and faster
    // on a slow pull (user 2026-11-14: "the arms orbiting around a point in front of you").
    {
        const float st0 = g_reload_slide_t.load(std::memory_order_relaxed);
        const Vec3 cw = holster_room_to_world(gpos, hpos);
        const Quat cq = rotator_to_quat(pitchr * RAD2DEG, yawr * RAD2DEG, rollr * RAD2DEG);
        if ((st0 >= 0.0f && !s_port_active) || ma_hand_follows()) {
            if (!s_slide_rel_ok) {
                // FROM WHERE THE PLAYER SAW IT. `place` is the tick's read of the drawn wrist, and the frame drew the
                // magazine elsewhere (reload_engine_render_held, up to ~20 cm while the game's reload animation runs).
                // Taken from the tick's place, the relation put the carried magazine back there once the frame's move
                // went stale, 100 ms in: a jump by the whole offset. The move is folded in here and then retired, so
                // the seat test (held_draw_seen) does not add it a second time. The rotation stays the tick's.
                Vec3 d{};
                if (in_drawn_hand && held_draw_corr(&d)) {
                    place = Vec3{place.x + d.x, place.y + d.y, place.z + d.z};
                    s_hd_corr_ms.store(0, std::memory_order_release);
                }
                const Quat ci = quat_conj(cq);
                s_slide_rel_q = quat_mul(ci, rotator_to_quat(pd, yd, rd));
                s_slide_rel_p = quat_rotate(ci, Vec3{place.x - cw.x, place.y - cw.y, place.z - cw.z});
                s_slide_rel_ok = true;
            } else {
                const Vec3 o = quat_rotate(cq, s_slide_rel_p);
                place = Vec3{cw.x + o.x, cw.y + o.y, cw.z + o.z};
                const Quat q = quat_mul(cq, s_slide_rel_q);
                quat_to_rotator(q.x, q.y, q.z, q.w, &pd, &yd, &rd);
            }
        } else {
            s_slide_rel_ok = false;
            s_follow_ok.store(false, std::memory_order_relaxed);
        }
    }
    // Where the player sees it, for the seat test (reload_engine_seat).
    s_held_draw = place; s_held_draw_tick = s_engine_tick; s_held_draw_ok = true;
    const Vec3 carried_p = place;                      // as the controller carries it, before the slide (place 4)
    const Quat carried_q = rotator_to_quat(pd, yd, rd);
    s_held_draw_q = carried_q;
    // ON THE GUN (the magazine by animation): where the weapon's own animation has its magazine, the hand following.
    {
        Vec3 mp{}; Quat mq{};
        if (ma_held_place(carried_p, carried_q, &mp, &mq)) {
            float p2 = 0.0f, y2 = 0.0f, r2 = 0.0f;
            quat_to_rotator(mq.x, mq.y, mq.z, mq.w, &p2, &y2, &r2);
            // TWO-CLOCKS: room (marker_render_anchor_rot) + the drawn hand at render rate (held_render_note_gun -> reload_engine_render_held)
            holster_marker_place_rot(m, mp, p2, y2, r2);
            marker_render_anchor_rot(m, held_anchor_room(mp, hpos), p2, y2, r2);
            if (in_drawn_hand) hand_follow_publish(carried_p, carried_q, mp, mq, ma_on_gun());
            held_render_note_part(m, mp, mq);
            return true;
        }
    }
    // THE SLIDE (Gesture publishes it): from the hand's pose to the well's, eased.
    // Rotation goes through a normalised quaternion blend so the mag turns the short
    // way into the seated orientation instead of spinning through a rotator wrap.
    const float st = g_reload_slide_t.load(std::memory_order_relaxed);
    if (st >= 0.0f) {
        const float e = st * st * (3.0f - 2.0f * st);   // smoothstep
        const Vec3 tgt{g_reload_slide_x.load(std::memory_order_relaxed),
                       g_reload_slide_y.load(std::memory_order_relaxed),
                       g_reload_slide_z.load(std::memory_order_relaxed)};
        place = Vec3{place.x + (tgt.x - place.x) * e,
                     place.y + (tgt.y - place.y) * e,
                     place.z + (tgt.z - place.z) * e};
        if (g_reload_slide_rot_valid.load(std::memory_order_relaxed)) {
            const Quat qa = rotator_to_quat(pd, yd, rd);
            Quat qb = rotator_to_quat(g_reload_slide_pitch.load(std::memory_order_relaxed),
                                      g_reload_slide_yaw.load(std::memory_order_relaxed),
                                      g_reload_slide_roll.load(std::memory_order_relaxed));
            float d = qa.x * qb.x + qa.y * qb.y + qa.z * qb.z + qa.w * qb.w;
            if (d < 0.0f) { qb.x = -qb.x; qb.y = -qb.y; qb.z = -qb.z; qb.w = -qb.w; }
            Quat q{qa.x + (qb.x - qa.x) * e, qa.y + (qb.y - qa.y) * e,
                   qa.z + (qb.z - qa.z) * e, qa.w + (qb.w - qa.w) * e};
            const float n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
            if (n > 1e-6f) { q.x /= n; q.y /= n; q.z /= n; q.w /= n; }
            quat_to_rotator(q.x, q.y, q.z, q.w, &pd, &yd, &rd);
        }
    }
    // TWO-CLOCKS: room (marker_render_anchor_rot) + the drawn hand at render rate (held_render_note -> reload_engine_render_held)
    holster_marker_place_rot(m, place, pd, yd, rd);
    marker_render_anchor_rot(m, held_anchor_room(place, hpos), pd, yd, rd);
    if (in_drawn_hand && st < 0.0f && !s_slide_rel_ok) held_render_note(m, true);
    else if (st >= 0.0f || s_slide_rel_ok) held_render_note_gun(m, place, rotator_to_quat(pd, yd, rd));
    else held_render_off();
    // The slide into the well rides the gun's frame too: the magazine is drawn where this tick placed it, so a hand
    // placed from the live controller swung off it whenever the controller turned between ticks (user 2026-11-15,
    // Battle Rifle -- a weapon without animation ranges takes this path, not the one above).
    if (s_slide_rel_ok && in_drawn_hand) hand_follow_publish(carried_p, carried_q, place, rotator_to_quat(pd, yd, rd), true);
    return true;
}

bool reload_engine_reload_busy() { return reload_engine_active() && reload_gestures_busy(); }
bool reload_engine_rack_has_work() { return g_slide_rack_work.load(std::memory_order_relaxed); }
bool reload_engine_two_hand_handover() {
    const long long until = g_sl_two_hand_handover_until.load(std::memory_order_relaxed);
    if (until == 0) return false;
    // The handover is for the grip that was closed when it was given: once it opens, a new close is an ordinary grab.
    if (!holster_grip_held(g_cfg.aim_left_hand)) {
        long long expect = until;
        g_sl_two_hand_handover_until.compare_exchange_strong(expect, 0, std::memory_order_relaxed);
        return false;
    }
    return now_ticks() < until;
}

float reload_engine_shot_recoil_gain() {
    const long long cut = g_shot_cut_at.load(std::memory_order_relaxed);
    if (cut == 0) return 1.0f;
    const long long nowt = now_ticks();
    if (nowt < cut || nowt >= g_shot_cut_until.load(std::memory_order_relaxed)) return 1.0f;
    const float ms = (float)std::chrono::duration_cast<std::chrono::milliseconds>(clock_t_::duration(nowt - cut)).count();
    // Eased out over the weapon's shotAnimReturnMs (60 by default): the gun slides back rather than snaps.
    const float ret = (float)(std::max)(1, g_shot_return_ms.load(std::memory_order_relaxed));
    return ms >= ret ? 0.0f : 1.0f - ms / ret;
}

// ---- RELOADHOLD'S WINDOW (doctrine at the Config key; the hold itself is features/reloadvr).
//
// WHY THIS IS NOT reload_pose_freeze_wanted(). That predicate is the same window with
// g_cfg.reload_pose_freeze on the front, and that key is the armdriver 3 publisher's own: it says
// "the published pose stops being written". Asking it here would give one key two meanings across
// two arm drivers and would make the armdriver 2 hold silently depend on an armdriver 3 setting.
// So this asks the two engine predicates that key sits on top of, and nothing is re-detected:
// reload_engine_reload_busy() is the engine's own "a reload is in progress", and
// reload_manual_available() in front of it is the sub-behaviour rule -- the busy predicate is also
// true for a rack the player performs on its own, because slidevr's lock rides it.
//
// SAMPLED ON THE GAME THREAD, ONCE A TICK, because the state it reads is the game thread's. What
// consumes it is the base mod's first-person pose builder, which runs on the SIM thread and must
// never touch that state machine. Published as a level plus the steady-clock instant it last
// changed, so the reader derives its ramp from one sample rather than integrating a second clock.
namespace {
std::atomic<bool>      s_rh_busy{false};
std::atomic<long long> s_rh_edge{0};
std::atomic<long long> s_rh_press{0};   // steady-clock instant the last magazine was fully seated
}  // namespace

void reload_hold_note_seat() {
    s_rh_press.store(std::chrono::steady_clock::now().time_since_epoch().count(), std::memory_order_relaxed);
}

void reload_hold_window_publish() {
    // THE WINDOW IS THE SEAT, not the reload and not the press: from the instant the magazine is fully
    // in, for reload_gun_hold_ms. See the doctrine at the Config key.
    const long long pressed = s_rh_press.load(std::memory_order_relaxed);
    const long long age_ms = pressed == 0 ? -1 :
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::duration(
            std::chrono::steady_clock::now().time_since_epoch().count() - pressed)).count();
    // Like the state hold's own window: it outlives reload_gun_hold_ms while OUR reload is still in
    // progress (the magazine is out, the seat is pending, or the lock waits for the rack), capped at
    // +6 s. A press sent at the drop or on the chambered shot therefore stays covered through the
    // fetch, and the seat restarts it for the tail.
    // THE DRY SHOT (the hidden reload): the last round is fired and the game reloads
    // underneath with NO press from us, and it stays hidden "until our gesture". The play build hides
    // it with reload_pose_hold (coop_mask_ms), a palette node hold only the fork's own placement driver
    // reads; under the base mod's arm driver nothing covered it and the whole auto-reload showed
    // (2026-09-24: DRY at 11:52:13, the gun hold only at the mag drop 6 s later). So the window is
    // also open for as long as the gun sits truly empty under the hidden reload. Our own press clears
    // s_true_empty and starts the press window above, so the two meet.
    // ...and on through the tail of that reload: a shell weapon's lock ends at the first shell, the game's reload does not.
    const bool dry_hidden = reload_hidden_mode() && (s_true_empty || s_dry_tail);
    // ...and THE GAME'S OWN RELOAD for as long as it runs: the shotgun loads shell by shell for seconds after the press
    // that started it, and once the press window closed its rumble reached the off hand (user 2026-11-13: "I still feel
    // the hidden reload triggering haptics on my left hand").
    // A SHOT ENDS IT until the next press: the shot cuts the game's reload short, so nothing is left to hide, and the
    // shot's own kick and rumble are the player's (user 2026-11-13: "it's like I don't have recoil at times"). A dry
    // shot's hidden reload is its own window (dry_hidden), not cut by the shot that starts it.
    static long long s_cut_shot = 0, s_cut_press = 0;
    static bool s_cut = false;
    if (const long long shot = am_last_shot_at(); shot != s_cut_shot) {
        s_cut_shot = shot;
        // ONLY A SHOT AFTER THE LAST PRESS CUTS. The chambered round fired with the magazine out sends its press in the
        // SAME tick, after am_tick stamped the shot -- so that press is newer than the shot, and counting the shot as a
        // cut closed the window for the very reload the press started, until the seat: the game's reload played on the
        // drawn gun for as long as the player took to fetch a magazine (log 2026-11-15, 4 of 4 such shots).
        if (shot != 0 && shot > pressed) {
            s_cut = true; s_cut_press = pressed;
            if (g_cfg.reload_vr_log) API::get()->log_info("[Halo-CampE-UEVR] RELOAD hold window: a shot cuts it until the next press");
        }
    }
    if (s_cut && pressed != s_cut_press) s_cut = false;
    // A GAME RELOAD BEGUN AT OR AFTER THE CUTTING SHOT is a new reload, not the one the shot cut short. The button reaches
    // the game as it goes down, so a tap after a shot, a held press or a remapped reload starts the game's reload with no
    // press of ours yet (or none at all), and the cut left its animation on the gun and the arms (audit 2026-11-24). The
    // same tick counts: an auto-reload the last round starts is stamped with that shot's tick. A shot during it cuts again.
    if (s_cut && reload_hidden_mode() && am_game_reloading() && am_game_reload_began_at() >= s_cut_shot) {
        s_cut = false;
        if (g_cfg.reload_vr_log) API::get()->log_info("[Halo-CampE-UEVR] RELOAD hold window: the game began a reload after the shot, held until it ends");
    }
    const bool want = reload_manual_available()
                   && (dry_hidden
                       || (!s_cut && (am_game_reloading()
                           || (pressed != 0 && age_ms >= 0
                               && (age_ms < g_cfg.reload_gun_hold_ms || (reload_gestures_busy() && age_ms < g_cfg.reload_gun_hold_ms + 6000))))));
    if (want == s_rh_busy.load(std::memory_order_relaxed)) return;
    s_rh_edge.store(std::chrono::steady_clock::now().time_since_epoch().count(),
                    std::memory_order_relaxed);
    s_rh_busy.store(want, std::memory_order_release);   // the edge is visible before the level
}

ReloadHoldWindow reload_hold_window() {
    ReloadHoldWindow w{};
    w.busy       = s_rh_busy.load(std::memory_order_acquire);
    w.edge_ticks = s_rh_edge.load(std::memory_order_relaxed);
    return w;
}

// RELOADPOSEFREEZE (doctrine at the Config key). The window only -- the holding itself is done by
// whoever publishes the pose, by not publishing.
//
// THE AVAILABILITY TEST IS WHAT MAKES THIS MANUAL RELOAD'S. reload_engine_reload_busy() is also
// true for a rack the player performs on its own, because slidevr's lock rides the same predicate,
// so asking it alone would let the freeze open in a build with manual reload switched off. Asking
// reload_manual_available() first is the sub-behaviour rule in one line: reloadvr off, no window.
// With reloadvr on and slidevr off the window is the magazine gesture alone, which is the whole
// behaviour on its own; with both on it also covers the rack the seat is waiting for, which is part
// of the same reload.
//
// The edge is logged on the reload's own log switch, so the evidence sits beside the rest of the
// reload's lines and costs nothing with the log off. Game thread only, like the state it reads.
bool reload_engine_part_point(int part_kind, const float off_cm[3], Vec3* out, Quat* q_out) {
    Vec3 c{}; Quat q{};
    if (!prompt_part_frame(part_kind, &c, &q)) return false;
    if (q_out != nullptr) *q_out = q;
    const Vec3 o = prompt_part_offset(q, off_cm);
    *out = Vec3{c.x + o.x, c.y + o.y, c.z + o.z};
    return std::isfinite(out->x) && std::isfinite(out->y) && std::isfinite(out->z);
}

// EVERY RENDERED FRAME (Plugin.cpp, beside reload_prompt_frame): the dropped magazine is put where its box is now.
void reload_body_frame() { ma_body_render_frame(); np_abs_render_frame(); }

void reload_drop_frame() {
    if (!s_md_follow) return;
    auto* m = s_magdrop.get();
    auto* b = s_magdrop_proxy.get();
    XformD bx{};
    if (m == nullptr || b == nullptr || !sc_component_world(b, &bx)) return;
    const Quat qb = quat_normalize(Quat{(float)bx.qx, (float)bx.qy, (float)bx.qz, (float)bx.qw});
    const Vec3 o = quat_rotate(qb, s_md_rel_p);
    const Quat qm = quat_mul(qb, s_md_rel_q);
    XformD mw{};
    mw.qx = qm.x; mw.qy = qm.y; mw.qz = qm.z; mw.qw = qm.w;
    mw.tx = bx.tx + o.x; mw.ty = bx.ty + o.y; mw.tz = bx.tz + o.z;
    mw.sx = s_md_scale[0]; mw.sy = s_md_scale[1]; mw.sz = s_md_scale[2];
    if (auto* fn = sc_fn(m, L"K2_SetWorldTransform")) {
        alignas(16) uint8_t p[RIG_PARAM_BUF] = {0}; bool ok = true; const bool no = false, yes = true;
        sm_put(fn, p, sizeof(p), L"NewTransform", &mw, sizeof(XformD), &ok);
        sm_put(fn, p, sizeof(p), L"bSweep", &no, 1, &ok);
        sm_put(fn, p, sizeof(p), L"bTeleport", &yes, 1, &ok);
        if (ok) fn->call(m, p);
    }
}

bool reload_pose_freeze_wanted() {
    if (g_cfg.reload_pose_freeze == 0) return false;
    if (!reload_manual_available()) return false;
    const bool want = reload_engine_reload_busy();
    static bool s_frozen = false;
    if (want != s_frozen) {
        s_frozen = want;
        if (g_cfg.reload_vr_log)
            API::get()->log_info("[Halo-CampE-UEVR] RELOAD pose freeze %s",
                                 want ? "engages: the published pose is held where it is"
                                      : "releases: the published pose tracks the hand again");
    }
    return want;
}

// THE MAGAZINE PARTS FRAME BY FRAME (dev, reloadflashtrace=1): for 600 ms after the magazine's state or the reload state
// changes, every tick logs each magazine and rounds part of the held weapon and the held copy: shown or not, and where in
// the gun's frame. A part drawn somewhere for one or two frames shows up as a row (user 2026-11-28, the Magnum: a magazine
// flashing visible as the one in the gun is grabbed).
#if HALO_VR_DEV
long long s_mf_draw_from = 0, s_mf_draw_until = 0;   // the draw-time trace's window, opened by the tick trace below
#endif
void reload_flash_trace_tick() {
#if HALO_VR_DEV
    if (g_cfg.reload_flash_trace == 0) return;
    static int s_prev_ma = -1, s_prev_rs = -1; static long long s_from = 0, s_until = 0; static int s_n = 0;
    const int ma = (int)s_ma, rs = (int)s_reload;
    const long long nowt = now_ticks();
    if (ma != s_prev_ma || rs != s_prev_rs) {
        if (s_prev_ma >= 0) { s_from = nowt; s_until = nowt + ms_to_ticks(600); s_n = 0; s_mf_draw_from = nowt; s_mf_draw_until = s_until;
            API::get()->log_info("[Halo-CampE-UEVR] MAGFLASH change: magazine %s -> %s, reload %s -> %s", ma_name((Ma)s_prev_ma), ma_name(s_ma),
                                 state_name((ReloadState)s_prev_rs), state_name(s_reload)); }
        s_prev_ma = ma; s_prev_rs = rs;
    }
    if (nowt >= s_until) return;
    std::string row;
    auto part = [&](API::UObject* c, const char* tag) {
        if (c == nullptr) return;
        alignas(16) uint8_t v[64] = {0}; c->call_function(L"IsVisible", v);
        Vec3 w{}; double l[3] = {0, 0, 0};
        const bool at = call_ret_vec3(c, L"K2_GetComponentLocation", &w) && ma_world_to_gun(w, l);
        char b[260];
        snprintf(b, sizeof(b), " | %s %s %s (%.1f %.1f %.1f) world (%.1f %.1f %.1f)", tag, v[0] ? "SHOWN" : "hid", at ? "at" : "?", l[0], l[1], l[2], w.x, w.y, w.z);
        row += b;
    };
    weapon_components([&](API::UObject* c) {
        const std::wstring mesh = comp_mesh_lname(c);
        if (mesh.find(L"magazine") != std::wstring::npos) part(c, c == s_mag_hidden.get() ? "gunmag(ours-hidden)" : "gunmag");
        else if (mesh.find(L"_bullet") != std::wstring::npos) part(c, "rounds");
        return true;
    });
    if (auto* hm = s_hr.mag.get()) part(hm, "heldcopy");
    // The gun component's own world place, with no body-lock correction: the gun-frame numbers above subtract the lock,
    // so a part that moved with the gun for one frame and a lock applied a frame late look alike without this.
    if (auto* g = reload_weapon_default_comp()) { Vec3 gw{}; if (call_ret_vec3(g, L"K2_GetComponentLocation", &gw)) { char b[96]; snprintf(b, sizeof(b), " | gun world (%.1f %.1f %.1f)", gw.x, gw.y, gw.z); row += b; } }
    API::get()->log_info("[Halo-CampE-UEVR] MAGFLASH +%.0f ms #%d %s/%s%s", (double)(nowt - s_from) * 1000.0 / (double)ms_to_ticks(1000), s_n++,
                         ma_name(s_ma), state_name(s_reload), row.c_str());
#endif
}

// THE SAME, AS THE FRAME IS DRAWN (dev, reloadflashtrace=1): after everything has placed the magazine for this frame, the
// copy in the hand against the gun's own magazine part, both read now. The tick trace above samples before the gun's
// animation is evaluated, so it cannot see a part drawn wrong for one frame -- which is how the 2026-11-28 grab flash
// passed a headless check. This is the witness in the clock the player sees.
void reload_flash_render_trace() {
#if HALO_VR_DEV
    if (g_cfg.reload_flash_trace == 0) return;
    const long long nowt = now_ticks();
    if (nowt >= s_mf_draw_until) return;
    auto* hm = s_hr.mag.get();
    auto* gm = ma_mag_comp();
    if (hm == nullptr && gm == nullptr) return;
    Vec3 hw{}, gw{};
    alignas(16) uint8_t hv[64] = {0}, gv[64] = {0};
    const bool ho = hm != nullptr && call_ret_vec3(hm, L"K2_GetComponentLocation", &hw);
    const bool go = gm != nullptr && call_ret_vec3(gm, L"K2_GetComponentLocation", &gw);
    if (hm != nullptr) hm->call_function(L"IsVisible", hv);
    if (gm != nullptr) gm->call_function(L"IsVisible", gv);
    const float dx = hw.x - gw.x, dy = hw.y - gw.y, dz = hw.z - gw.z;
    API::get()->log_info("[Halo-CampE-UEVR] MAGFLASH draw +%.0f ms: copy %s (%.1f %.1f %.1f) | gun's magazine %s (%.1f %.1f %.1f) | apart %s%.1f cm | follow kind %d%s",
                         (double)(nowt - s_mf_draw_from) * 1000.0 / (double)ms_to_ticks(1000),
                         ho ? (hv[0] ? "SHOWN" : "hid") : "-", hw.x, hw.y, hw.z, go ? (gv[0] ? "SHOWN" : "hid") : "-", gw.x, gw.y, gw.z,
                         ho && go ? "" : "? ", ho && go ? std::sqrt(dx * dx + dy * dy + dz * dz) : 0.0f, s_hr.kind,
                         s_hr_on.load(std::memory_order_acquire) ? "" : " (follow off)");
#endif
}

// Dev probes (AmmoProbe's material probe): the magazine copy drawn in the hand, or null.
API::UObject* reload_engine_dev_held_mag() {
#if HALO_VR_DEV
    return s_hr.mag.get();
#else
    return nullptr;
#endif
}

} // namespace halo
