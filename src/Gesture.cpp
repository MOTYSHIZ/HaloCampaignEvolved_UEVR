#include "Gesture.hpp"
#include "TwoHandAim.hpp"   // two_hand_latched(): the grip is shared with the barrel hold
#include "Holster.hpp"      // holster_offhand_busy / holster_offhand_melee_veto: the off-hand melee's stand-downs
#include "core/reload/ReloadEngine.hpp"   // reload_engine_hand_gripping: the manual reload's grip on the off hand

#include "Config.hpp"
#include "Math.hpp"
#include "MotionAimControl.hpp"
#include "core/RoomTurn.hpp"   // room_turned: UEVR's recenter turn
#include "features/hooks/GestureHooks.hpp"

#include <chrono>
#include <cmath>

using uevr::API;

namespace halo {

std::atomic<long long> g_melee_hold_until{0};
std::atomic<long long> g_reload_hold_until{0};
std::atomic<unsigned short> g_pad_buttons{0};

namespace {

using clock_t_ = std::chrono::steady_clock;

inline long long now_ticks() { return clock_t_::now().time_since_epoch().count(); }
inline long long ms_to_ticks(int ms) {
    return std::chrono::duration_cast<clock_t_::duration>(std::chrono::milliseconds(ms)).count();
}

// Previous sample. Everything is stored HEAD-RELATIVE: s_prev_rel is (hand - head), which removes
// whole-body motion before any derivative is taken.
bool  s_have_prev  = false;
Vec3  s_prev_rel{0.0f, 0.0f, 0.0f};
float s_prev_reach = 0.0f;

// Smoothed relative velocity, and the smoothed rate the arm is extending at.
Vec3  s_vel{0.0f, 0.0f, 0.0f};
float s_ext = 0.0f;

// Refractory deadline, same clock as the hold deadline.
long long s_cooldown_until = 0;

// Peaks since the last time a swing settled, purely for melee_log. Reported when the hand comes
// back to rest so one line describes one swing, rather than a line per tick.
float s_peak_speed = 0.0f;
float s_peak_ext   = 0.0f;
float s_peak_reach = 0.0f;
bool  s_in_swing   = false;

// Below this relative speed the hand counts as at rest and a swing is considered over. Not
// configurable on purpose: it exists to segment the LOG, and a knob to tune the tuning instrument
// is not worth the config surface.
constexpr float REST_SPEED_MPS = 0.35f;

// ---- RELOAD STATE ------------------------------------------------------------------------------
ReloadState s_reload = ReloadState::Idle;
unsigned short s_prev_buttons = 0;

// When the CURRENT state was entered. Only meaningful outside Idle, and only the watchdog reads it.
long long s_reload_since = 0;

// How long the synthesised reload press is held. Same reasoning as melee_hold_ms: one poll can
// land between the game's own input samples and be missed entirely.
constexpr int RELOAD_HOLD_MS = 90;

const char* state_name(ReloadState s) {
    switch (s) {
        case ReloadState::MagOut:  return "MAG_OUT";
        case ReloadState::MagHeld: return "MAG_HELD";
        default:                   return "IDLE";
    }
}

void set_state(ReloadState next, const char* why) {
    if (s_reload == next) return;
    if (g_cfg.reload_log) {
        API::get()->log_info("[Halo-CampE-UEVR] RELOAD %s -> %s (%s)",
                             state_name(s_reload), state_name(next), why);
    }
    features_reload_state_set(s_reload, next);
    s_reload = next;
    // Restart the watchdog on EVERY transition, not only on leaving Idle: MAG_HELD -> MAG_OUT
    // (fumbling the magazine) is real progress and should buy the player the full window again.
    s_reload_since = now_ticks();
}

// Give up on a gesture that cannot be finished, and give the trigger back.
//
// Runs from reload_update() BEFORE anything that needs a pose, so a tracking dropout on the off
// hand -- one of the named ways to get stuck -- cannot also disable the escape hatch.
bool reload_watchdog_expired() {
    if (s_reload == ReloadState::Idle) return false;
    if (!(g_cfg.reload_timeout_s > 0.0f)) return false;
    const long long limit = ms_to_ticks((int)(g_cfg.reload_timeout_s * 1000.0f));
    return (now_ticks() - s_reload_since) >= limit;
}

} // namespace

HALO_GESTURE_STATE_BRIDGE

// THE LAST MELEE THE GAME WAS SENT, from a swing or a button: stamped by the XInput hook as the melee button goes down.
// The manual reload reads it, because a melee cuts the game's reload off and refuses a new one for a while.
std::atomic<long long> g_melee_sent_at{0};
void melee_note_sent(bool down) {
    static std::atomic<bool> s_was{false};
    if (down && !s_was.exchange(down, std::memory_order_relaxed)) g_melee_sent_at.store(now_ticks(), std::memory_order_relaxed);
    else if (!down) s_was.store(false, std::memory_order_relaxed);
}

bool melee_press_active() {
    const long long until = g_melee_hold_until.load(std::memory_order_relaxed);
    return until != 0 && now_ticks() < until;
}

bool reload_press_active() {
    const long long until = g_reload_hold_until.load(std::memory_order_relaxed);
    return until != 0 && now_ticks() < until;
}

// ---- TAP / HOLD TRACKING -----------------------------------------------------------------------
//
// Lives in the XInput hook's cadence rather than the ~32 Hz tick, because a hold threshold judged
// at 31 ms granularity feels arbitrary to the hand. Only clocks and atomics here -- no reflection,
// no allocation, per the rule on that callback.
namespace {
std::atomic<long long>  s_reload_down_at{0};    // when the reload button went down, 0 = up
std::atomic<bool>       s_reload_passing{false};// hold threshold crossed: stop swallowing
std::atomic<bool>       s_reload_tap{false};    // a completed tap, waiting for the tick to consume
std::atomic<long long>  s_mag_trig_at{0};       // the off hand's trigger pressed on a gripped magazine, 0 = none
}

void reload_note_mag_trigger() { s_mag_trig_at.store(now_ticks(), std::memory_order_relaxed); }

std::atomic<bool> g_reload_weapon_off{false};

void reload_note_buttons(unsigned short buttons) {
    if (!g_cfg.reload_vr || g_cfg.reload_mask == 0 || g_reload_weapon_off.load(std::memory_order_relaxed)) {
        s_reload_down_at.store(0, std::memory_order_relaxed);
        s_reload_passing.store(false, std::memory_order_relaxed);
        return;
    }

    const bool down = (buttons & (unsigned short)g_cfg.reload_mask) != 0;
    const long long at = s_reload_down_at.load(std::memory_order_relaxed);

    if (down && at == 0) {
        s_reload_down_at.store(now_ticks(), std::memory_order_relaxed);
        s_reload_passing.store(false, std::memory_order_relaxed);
        return;
    }
    if (down) {
        // Still held. Once past the threshold this is an Interact / Enter Vehicle press, not a
        // reload, so stop withholding it and let the game have the rest of the hold.
        if (!s_reload_passing.load(std::memory_order_relaxed) &&
            now_ticks() - at >= ms_to_ticks(g_cfg.reload_hold_ms)) {
            s_reload_passing.store(true, std::memory_order_relaxed);
        }
        return;
    }

    // Released. A short press that was never promoted to a hold is a tap: the reload gesture.
    if (at != 0) {
        if (!s_reload_passing.load(std::memory_order_relaxed)) {
            s_reload_tap.store(true, std::memory_order_relaxed);
        }
        s_reload_down_at.store(0, std::memory_order_relaxed);
        s_reload_passing.store(false, std::memory_order_relaxed);
    }
}

// The pause chord (Y+B) holds B as part of a pause, not a reload: the tap detector above saw the same B first (it reads
// the buttons before the chord block), so without this a quick chord paused the game AND dropped the magazine. Marking
// the press as passed makes its release no tap; the next press starts clean.
void reload_cancel_tap() {
    if (s_reload_down_at.load(std::memory_order_relaxed) != 0) s_reload_passing.store(true, std::memory_order_relaxed);
}

bool reload_swallow_reload_button() {
    if (!g_cfg.reload_vr || g_cfg.reload_mask == 0 || g_reload_weapon_off.load(std::memory_order_relaxed)) return false;
    // By default the press goes straight to the game (reload_withhold, Config.hpp): its own reload
    // runs hidden, and its own hold time is the only one. Withheld only when asked, and then only
    // while the press is still short enough to be a tap.
    // ...and while the tap would release a locked-back slide (the bolt release): the game's own reload would start under it.
    if (!g_cfg.reload_withhold && !features_reload_bolt_release_ready()) return false;
    return s_reload_down_at.load(std::memory_order_relaxed) != 0 &&
           !s_reload_passing.load(std::memory_order_relaxed);
}

// RELOAD'S OWN grip swallow, and nothing more.
//
// Whether the grip reaches the game AT ALL is not decided here any more -- that is `gripswallow`,
// a standalone unbind applied at the XInput call site. It used to be routed through this function
// via grip_exclusive, which meant switching off an unrelated reload feature silently handed the
// grip back to the game and put grenades on it again. A binding should not depend on a feature
// flag from another lane.
//
// What is left here is genuinely reload's business: withholding the grip for the WINDOW in which a
// magazine is expected or held, which only the reload state machine can define.
bool reload_swallow_grip() {
    if (!g_cfg.reload_vr || g_cfg.reload_grip_mask == 0) return false;
    if (g_cfg.grip_exclusive) return true;
    return s_reload != ReloadState::Idle;
}

ReloadState reload_state() { return s_reload; }

bool reload_fire_suppressed() {
    if (int r = features_reload_fire_suppressed(); r >= 0) return r != 0;
    return g_cfg.reload_suppress_fire && s_reload != ReloadState::Idle;
}

// The reload half of the tick. Separate from the melee detector because it is a state machine over
// BUTTONS and ZONES, not a derivative over velocity -- sharing a function would only tangle them.
//
// The poses are NULLABLE. Both are needed to make progress, but the watchdog below must run even
// when they are missing -- losing tracking mid-gesture is one of the ways a player gets stuck, so
// that is the last moment to stop servicing the state machine.
static void reload_update(const Vec3* hand_r, const Vec3* head) {
    if (!g_cfg.enabled || !g_cfg.reload_vr) {
        features_reload_disabled();
        if (s_reload != ReloadState::Idle) set_state(ReloadState::Idle, "disabled");
        return;
    }
    features_reload_update_begin();

    // WATCHDOG FIRST. Logged unconditionally rather than under reload_log, because the symptom it
    // explains -- the fire trigger going dead -- is one a player will otherwise report as the mod
    // being broken, and a line they already have beats a setting they have to be told to enable.
    if (reload_watchdog_expired()) {
        API::get()->log_info(
            "[Halo-CampE-UEVR] RELOAD TIMED OUT after %.1fs in %s -- gesture never completed, "
            "returning to IDLE and releasing the fire trigger. (reloadtimeout=0 disables this.)",
            (double)g_cfg.reload_timeout_s, state_name(s_reload));
        features_reload_timed_out();
        set_state(ReloadState::Idle, "timed out");
        return;
    }

    const unsigned short btn = g_pad_buttons.load(std::memory_order_relaxed);
    const unsigned short rising = (unsigned short)(btn & ~s_prev_buttons);
    s_prev_buttons = btn;
    features_reload_buttons_read();

    // The weapon in hand BEFORE the press, kept while the button is up and no tap waits: the game
    // sees the press too, and a press long enough to swap must not also drop the new gun's magazine.
    if (g_cfg.reload_mask != 0 && (btn & (unsigned short)g_cfg.reload_mask) == 0 &&
        !s_reload_tap.load(std::memory_order_relaxed))
        features_reload_weapon_before_press();

    // A completed TAP, not a rising edge. The rising edge cannot tell a reload from the start of
    // an Interact hold, and treating them alike is what cost a chapter of vehicles.
    const bool reload_pressed = s_reload_tap.exchange(false, std::memory_order_relaxed);
    // The off hand's trigger on a magazine gripped in the gun: the same release as the button. Only a fresh press
    // counts, so one made while this tick did not run cannot release a magazine gripped later.
    const long long mag_trig_at = s_mag_trig_at.exchange(0, std::memory_order_relaxed);
    const bool mag_trig_pressed = mag_trig_at != 0 && now_ticks() - mag_trig_at <= ms_to_ticks(250);
    // A reload calibration owns the off hand's grip: it grabs nothing here while one runs.
    const bool grip_held      = !features_off_grip_owned() &&
                                (features_reload_grip_held() || ((g_cfg.reload_grip_mask != 0) &&
                                ((btn & (unsigned short)g_cfg.reload_grip_mask) != 0)));

    // The LEFT hand is the one that fetches. If aim is left-handed the roles swap, so this asks
    // for "the hand that is not aiming" rather than hardcoding a side.
    const auto lidx = g_cfg.aim_left_hand ? API::VR::get_right_controller_index()
                                          : API::VR::get_left_controller_index();
    Vec3 hand_l{}; Quat lrot{};
    const bool have_left = features_reload_fetch_pose(get_pose(lidx, &hand_l, &lrot, /*use_aim=*/false), &hand_l, head);

    switch (s_reload) {
    case ReloadState::Idle:
        if (reload_pressed && !features_reload_press_ignored()) {
            // Deliberately does NOT forward the press. The game is told to reload only when the
            // magazine goes in -- that deferral IS the feature.
            features_reload_press_accepted();
            set_state(ReloadState::MagOut, "reload pressed, mag dropped");
        } else if (features_reload_shell_grab(grip_held && !two_hand_latched()) && have_left) {
            // A weapon loaded by the shell has no magazine to drop: a fresh grip at its belt pouch
            // takes one shell straight into the hand.
            features_reload_grabbed(hand_l);
            set_state(ReloadState::MagHeld, "shell taken from the pouch");
        }
        break;

    case ReloadState::MagOut: {
        if (reload_pressed && g_cfg.reload_cancel) {
            set_state(ReloadState::Idle, "cancelled, mag re-seated");
            break;
        }
        if (!have_left || head == nullptr) break;
        // Belt zone: below the head, and near the body's vertical axis. Y is up in this space --
        // the same convention quat_forward assumes for the VR frame.
        const float drop = head->y - hand_l.y;
        const float dx = hand_l.x - head->x, dz = hand_l.z - head->z;
        const float horiz = std::sqrt(dx * dx + dz * dz);
        // NOT WHILE BOTH HANDS ARE ON THE GUN. The two-handed hold and this state machine read
        // the SAME physical button -- this one through the XInput mask, the hold through the
        // OpenXR action. They do not collide in code; they collide in the player's hand, and a
        // support hand that dips past the belt zone mid-hold would silently start a reload.
        //
        // Zone-disjointness rather than a new binding: you cannot pull a magazine with both hands
        // on the weapon, so the suppression is also what a player expects. bindtwohand exists for
        // anyone whose grip is genuinely double-booked.
        if (grip_held && !two_hand_latched() &&
            features_reload_belt_grab_ok(drop >= g_cfg.reload_belt_drop && horiz <= g_cfg.reload_belt_radius)) {
            features_reload_grabbed(hand_l);
            set_state(ReloadState::MagHeld, "grabbed from belt");
        }
        break;
    }

    case ReloadState::MagHeld: {
        // A magazine on the gun under the hand (pulled out or pushed in along the weapon's own animation) is the
        // engine's: 1 = it handled this tick, 2 = the grip is ours as always but the seat is the engine's.
        // A magazine gripped on the gun but not yet released (magazine.gripBeforeRelease): the reload button, or the
        // off hand's trigger (user 2026-11-29), releases it.
        if ((reload_pressed || mag_trig_pressed) && features_reload_ma_grip_release()) break;
        const int ma = features_reload_ma_held(grip_held, have_left, hand_l);
        if (ma == 1) break;
        if (!grip_held) {
            set_state(ReloadState::MagOut, "grip released, dropped it");
            break;
        }
        if (ma == 2) break;
        if (features_reload_seat(have_left, hand_l, hand_r, head)) break;
        if (!have_left || hand_r == nullptr) break;
        // Hand to hand, not hand to weapon: the gun is a separate actor whose grip point moves
        // per weapon, while both controllers are always known.
        const float ddx = hand_l.x - hand_r->x, ddy = hand_l.y - hand_r->y, ddz = hand_l.z - hand_r->z;
        const float join = std::sqrt(ddx * ddx + ddy * ddy + ddz * ddz);
        if (join <= g_cfg.reload_join_dist) {
            g_reload_hold_until.store(now_ticks() + ms_to_ticks(RELOAD_HOLD_MS),
                                      std::memory_order_relaxed);
            set_state(ReloadState::Idle, "magazine seated, reload fired");
        }
        break;
    }
    }
}

// Melee-only. Split out so that turning melee off does not also tear down the reload machine --
// the two features share a tick for pose-reuse reasons, not because they are one feature.
static void melee_reset() {
    g_melee_hold_until.store(0, std::memory_order_relaxed);
    s_have_prev = false;
    s_vel = Vec3{0.0f, 0.0f, 0.0f};
    s_ext = 0.0f;
    s_in_swing = false;
    s_peak_speed = 0.0f;
    s_peak_ext = 0.0f;
    s_peak_reach = 0.0f;
}

void gesture_reset() {
    features_gesture_reset();
    melee_reset();
    // Releasing the reload state is not optional: leaving it in MAG_OUT would keep the trigger
    // suppressed with no way for the player to notice why. Same rule as the arm hide.
    g_reload_hold_until.store(0, std::memory_order_relaxed);
    if (s_reload != ReloadState::Idle) set_state(ReloadState::Idle, "gesture reset");
    s_prev_buttons = 0;
}

// ---- OFF-HAND MELEE (meleeleft). Ported 2026-09-18 from blindcowboy24's play build of 2026-09-10
// (Gesture.cpp offhand_melee_update), with the ForceTube shot window left out. A punch does not
// care which hand throws it. Same three tests and thresholds as the aim hand, own detector state,
// SHARED cooldown so the two detectors cannot double-fire one press. What differs is what the off
// hand does all day -- fetch magazines, pull grenades, brace the weapon -- each a fast, extending
// reach, so each gets an explicit stand-down rather than a threshold tweak. The strike is aimed
// along the punch (meleeaimmode 1), which is what makes a left hook land left.
// meleegrip: the swing strikes only while the grip of the hand throwing it is held. Logged at most
// every 300 ms per hand, so a swing that stays over threshold for several ticks is one line.
static bool melee_grip_ok(bool right_hand, const char* which, float speed, float ext, float reach) {
    if (!g_cfg.melee_grip || holster_grip_held(right_hand)) return true;
    static long long s_said[2] = {0, 0};
    const long long t = now_ticks();
    if (g_cfg.melee_log && t - s_said[right_hand ? 1 : 0] > ms_to_ticks(300)) {
        s_said[right_hand ? 1 : 0] = t;
        API::get()->log_info("[Halo-CampE-UEVR] MELEE (%s) stood down: grip not held (meleegrip=1) "
                             "speed=%.2f ext=%.2f reach=%.2f", which, speed, ext, reach);
    }
    return false;
}

// ---- THE PUSH THAT SEATS A MAGAZINE IS NOT A PUNCH. Pushing a magazine home, or working a handle, is a fast reach with
// the grip closed: exactly what the swing test looks for. The stand-down on the reload's own grip ends the moment the
// magazine seats, with the hand still moving, so the rest of that push struck, and the melee cut off the game's reload
// that the grab had already started. The same closed grip, carried on to the foregrip, is still the reload's hand. So:
// quiet while that grip stays closed (capped), and briefly after it opens. And quiet for as long as the hidden reload
// runs, whatever the hand does: any punch in it would cut the reload off.
namespace {
constexpr int RELOAD_GRIP_QUIET_MS = 1500;   // the same grip, still closed
constexpr int RELOAD_OPEN_QUIET_MS = 300;    // after it opened, and for the aim hand after the seat
long long s_rg_held_at = 0;       // the off hand last held something for the reload, 0 = never
long long s_rg_open_at = 0;       // ...and that grip opened
bool      s_rg_same_grip = false; // ...and has not opened since
bool      s_rg_said = false;      // one line per reload
}
static void reload_grip_track(long long nowt) {
    if (reload_engine_hand_gripping()) {
        s_rg_held_at = nowt; s_rg_same_grip = true; s_rg_said = false;
    } else if (s_rg_same_grip && !holster_grip_held(/*right_hand=*/g_cfg.aim_left_hand)) {
        s_rg_same_grip = false; s_rg_open_at = nowt;
    }
}
static bool reload_push_quiet(bool off_hand, long long nowt, float speed) {
    const bool hidden_reload = off_hand && reload_engine_hidden_reload_busy();
    if (s_rg_held_at == 0 && !hidden_reload) return false;
    if (!off_hand && reload_engine_hand_gripping()) return false;   // the gun hand may strike while the other holds a magazine
    const bool quiet = hidden_reload || nowt - s_rg_held_at < ms_to_ticks(RELOAD_OPEN_QUIET_MS)
                    || (off_hand && (s_rg_same_grip ? nowt - s_rg_held_at < ms_to_ticks(RELOAD_GRIP_QUIET_MS)
                                                    : nowt - s_rg_open_at < ms_to_ticks(RELOAD_OPEN_QUIET_MS)));
    if (quiet && !s_rg_said) {
        s_rg_said = true;
        API::get()->log_info("[Halo-CampE-UEVR] MELEE (%s) not sent: %s (speed %.2f, grip %s)",
                             off_hand ? "off hand" : "aim hand", hidden_reload ? "the game's reload is running" : "the hand is still finishing a reload", speed, s_rg_same_grip ? "still closed" : "opened");
    }
    return quiet;
}

void offhand_melee_update(float dt) {
    static Vec3      s2_prev_rel{};
    static float     s2_prev_reach = 0.0f;
    static bool      s2_have = false;
    static Vec3      s2_vel{};
    static float     s2_ext = 0.0f;
    static long long s2_last = 0;
    static bool      s2_in_swing = false;
    static float     s2_pk_spd = 0.0f, s2_pk_ext = 0.0f, s2_pk_reach = 0.0f;
    static Vec3      s2_rel0{};          // hand-rel-head where this swing began
    static float     s2_pk_disp = 0.0f;  // furthest it has travelled from there
    static long long s2_quiet_until = 0;  // the OFF hand's own short hold after a holster veto

    if (!g_cfg.melee_left) { s2_have = false; return; }

    // A gap in our own run cadence means a gate upstream was engaged -- reseed instead of
    // differentiating across it.
    const long long nowt = now_ticks();
    if (s2_last != 0 && nowt - s2_last > ms_to_ticks(250)) s2_have = false;
    s2_last = nowt;

    const auto idx = g_cfg.aim_left_hand ? API::VR::get_right_controller_index()
                                         : API::VR::get_left_controller_index();
    Vec3 pos{}; Quat rot{};
    Vec3 hpos{}; Quat hrot{};
    // HANDSMOOTH: the swing reads the hand UNDER the smoothing layer unless handsmoothmelee=1 --
    // its speed threshold was tuned on raw motion (core/HandSmooth.hpp).
    const bool raw_hand = g_cfg.hand_smooth && !g_cfg.hand_smooth_melee;
    if (!(raw_hand ? get_pose_raw(idx, &pos, &rot, /*use_aim=*/false)
                   : get_pose(idx, &pos, &rot, /*use_aim=*/false)) ||
        !get_pose(API::VR::get_hmd_index(), &hpos, &hrot, /*use_aim=*/false)) {
        s2_have = false;
        return;
    }

    const Vec3  rel{pos.x - hpos.x, pos.y - hpos.y, pos.z - hpos.z};
    const float reach = std::sqrt(rel.x * rel.x + rel.y * rel.y + rel.z * rel.z);
    if (reach > g_cfg.melee_max_reach) {
        s2_have = false;
        s2_vel = Vec3{0.0f, 0.0f, 0.0f};
        s2_ext = 0.0f;
        return;
    }
    if (!s2_have) {
        s2_prev_rel = rel;
        s2_prev_reach = reach;
        s2_have = true;
        return;
    }

    const Vec3 raw{(rel.x - s2_prev_rel.x) / dt,
                   (rel.y - s2_prev_rel.y) / dt,
                   (rel.z - s2_prev_rel.z) / dt};
    const float ext_raw = (reach - s2_prev_reach) / dt;
    s2_prev_rel = rel;
    s2_prev_reach = reach;

    const float a = ema_alpha(g_cfg.melee_tau_ms, dt);
    s2_vel.x += (raw.x - s2_vel.x) * a;
    s2_vel.y += (raw.y - s2_vel.y) * a;
    s2_vel.z += (raw.z - s2_vel.z) * a;
    s2_ext   += (ext_raw - s2_ext) * a;

    const float speed = std::sqrt(s2_vel.x * s2_vel.x + s2_vel.y * s2_vel.y + s2_vel.z * s2_vel.z);
    if (speed > g_cfg.melee_max_speed) {
        s2_have = false;
        s2_vel = Vec3{0.0f, 0.0f, 0.0f};
        s2_ext = 0.0f;
        return;
    }

    // Swing segmentation, same shape as the aim hand's: peaks over one continuous motion, reported
    // when the hand settles, so a swing that never fires still leaves its numbers in the log.
    float disp = 0.0f;
    if (speed > REST_SPEED_MPS) {
        if (!s2_in_swing) s2_rel0 = rel;
        s2_in_swing = true;
        const float ddx = rel.x - s2_rel0.x, ddy = rel.y - s2_rel0.y, ddz = rel.z - s2_rel0.z;
        disp = std::sqrt(ddx * ddx + ddy * ddy + ddz * ddz);
        if (speed  > s2_pk_spd)   s2_pk_spd   = speed;
        if (s2_ext > s2_pk_ext)   s2_pk_ext   = s2_ext;
        if (reach  > s2_pk_reach) s2_pk_reach = reach;
        if (disp   > s2_pk_disp)  s2_pk_disp  = disp;
    } else if (s2_in_swing) {
        s2_in_swing = false;
        if (g_cfg.melee_log) {
            const bool would = (s2_pk_spd   >= g_cfg.melee_speed) &&
                               (s2_pk_ext   >= g_cfg.melee_ext ||
                                (g_cfg.melee_disp > 0.0f && s2_pk_disp >= g_cfg.melee_disp)) &&
                               (s2_pk_reach >= g_cfg.melee_reach);
            API::get()->log_info(
                "[Halo-CampE-UEVR] MELEE swing (OFF HAND)  speed=%.2f  ext=%.2f  reach=%.2f  disp=%.2f   "
                "(need spd>=%.2f ext>=%.2f|disp>=%.2f reach>=%.2f) -- %s",
                s2_pk_spd, s2_pk_ext, s2_pk_reach, s2_pk_disp,
                g_cfg.melee_speed, g_cfg.melee_ext, g_cfg.melee_disp, g_cfg.melee_reach,
                would ? "FIRED" : "no");
        }
        s2_pk_spd = 0.0f; s2_pk_ext = 0.0f; s2_pk_reach = 0.0f; s2_pk_disp = 0.0f;
    }

    if (nowt < s_cooldown_until)   return;
    if (nowt < s2_quiet_until)     return;
    if (speed < g_cfg.melee_speed) return;
    // Extension OR travel: a vertical chop barely extends but travels far (see meleedisp).
    const bool travelled = g_cfg.melee_disp > 0.0f && disp >= g_cfg.melee_disp;
    if (s2_ext < g_cfg.melee_ext && !travelled) return;
    if (reach < g_cfg.melee_reach) return;

    // ---- THE OFF HAND'S DAY JOBS, each a hard stand-down, each named in the log.
    const char* job = nullptr;
    // Under the manual reload only the grip below counts: a magazine out with the off hand empty leaves melee free
    // (user 2026-11-28). The gesture reload keeps the whole reload.
    if      (s_reload != ReloadState::Idle && !reload_manual_available()) job = "reload in progress";
    else if (two_hand_latched())             job = "two-hand brace";
    // The off hand is gripping for the manual reload: the rocket launcher's cover, a charge handle, a magazine on the gun
    // or in the hand (user 2026-11-28: "Should not be able to do this when holding cover or charging handle"). Only while
    // it grips: an open cover the hand has let go of leaves melee free.
    else if (reload_engine_hand_gripping())  job = "manual reload grip (magazine, cover or charge handle)";
    else if (holster_offhand_busy())         job = "grenade in pouch/hand";
    else if (holster_offhand_melee_veto())   job = "holster veto";
    if (job != nullptr) {
        if (g_cfg.melee_log) {
            API::get()->log_info("[Halo-CampE-UEVR] MELEE (OFF HAND) stood down by %s: "
                                 "speed=%.2f ext=%.2f reach=%.2f", job, speed, s2_ext, reach);
        }
        // Its OWN hold, not the shared cooldown: re-armed every tick while the off hand swings in
        // the veto window, the shared one swallowed the AIM hand's punch too (code review).
        if (holster_offhand_melee_veto()) s2_quiet_until = nowt + ms_to_ticks(150);
        return;
    }
    if (!melee_grip_ok(/*right_hand=*/g_cfg.aim_left_hand, "OFF HAND", speed, s2_ext, reach)) return;
    if (reload_push_quiet(/*off_hand=*/true, nowt, speed)) return;

    g_melee_hold_until.store(nowt + ms_to_ticks(g_cfg.melee_hold_ms), std::memory_order_relaxed);
    s_cooldown_until = nowt + ms_to_ticks(g_cfg.melee_cooldown_ms);

    // Aim hold along the punch, mode 1 only (the shipped mode), exactly as the aim hand does it.
    if (g_cfg.melee_aim_mode == 1 && g_cfg.melee_aim_hold_ms > 0 && speed > 0.0001f) {
        const Vec3 sv = room_turned(s2_vel);   // as derive_ctrl_angles turns the hand's own direction
        float hy = wrap180(std::atan2(sv.x, -sv.z) * RAD2DEG
                           + g_cfg.aim_turn * g_turn_offset.load(std::memory_order_relaxed));
        float hp = std::asin(std::fmax(-1.0f, std::fmin(1.0f, sv.y / speed))) * RAD2DEG;
        swing_aim_in_aim_frame(s2_vel, hpos, &hy, &hp);   // see Holster.hpp
        g_melee_aim_ctrl_yaw.store(hy, std::memory_order_relaxed);
        g_melee_aim_ctrl_pitch.store(hp, std::memory_order_relaxed);
        g_melee_aim_hold_until.store(nowt + ms_to_ticks(g_cfg.melee_aim_hold_ms),
                                     std::memory_order_relaxed);
    }
    if (g_cfg.melee_log) {
        API::get()->log_info("[Halo-CampE-UEVR] MELEE FIRED (OFF HAND): speed=%.2f ext=%.2f reach=%.2f disp=%.2f",
                             speed, s2_ext, reach, disp);
    }
}

void gesture_update(float dt) {
    features_gesture_tick_begin(dt);
    features_melee_hold_check();

    // ---- GLOBAL STAND-DOWN. States the player did not ask to gesture in AT ALL, so both features
    // go down together and the reload machine is reset (which releases any fire suppression).
    //
    // stick mode covers vehicles, cutscenes and death; calibration means the player is holding
    // the controller still against a frozen reticle and any motion is measurement, not intent.
    //
    // melee_swing is deliberately NOT in this list any more. It used to be, which meant turning
    // melee off silently disabled VR reload and re-reset its state every tick -- two features
    // share this function only because they share two pose reads.
    if (!g_cfg.enabled ||
        g_aim_calibrating.load(std::memory_order_relaxed) ||
        g_stick_mode_active.load(std::memory_order_relaxed)) {
        gesture_reset();
        return;
    }

    // Melee follows the AIM hand: whichever hand holds the gun is the one you would hit with.
    const auto ridx = g_cfg.aim_left_hand ? API::VR::get_left_controller_index()
                                          : API::VR::get_right_controller_index();

    // Grip pose, not aim pose. get_aim_pose() is documented in Plugin.cpp as producing
    // teleport-scale travel readings, which is exactly the signal this must not confuse for a
    // strike.
    //
    // BOTH poses are fetched before either feature runs, and a failure is no longer an early
    // return: reload_update() has to be called even when they are missing, because losing tracking
    // mid-gesture is one of the ways MAG_OUT used to latch and swallow the fire trigger for good.
    Vec3 pos{}; Quat rot{};
    Vec3 hpos{}; Quat hrot{};
    const bool have_hand = get_pose(ridx, &pos, &rot, /*use_aim=*/false);
    const bool have_head = get_pose(API::VR::get_hmd_index(), &hpos, &hrot, /*use_aim=*/false);
    const bool poses_ok  = have_hand && have_head;

    // Reload runs off the same two poses the melee detector uses, so it costs no extra reads. It is
    // driven from here rather than from its own tick entry for exactly that reason.
    reload_update(poses_ok ? &pos : nullptr, poses_ok ? &hpos : nullptr);
    features_reload_ticks(poses_ok, hpos);

    // ---- MELEE ONLY from here down.
    if (!g_cfg.melee_swing) {
        melee_reset();
        return;
    }

    // HANDSMOOTH: reload above keeps the smoothed hand; the swing reads the hand UNDER the
    // smoothing layer unless handsmoothmelee=1 -- its speed threshold was tuned on raw motion.
    if (poses_ok && g_cfg.hand_smooth && !g_cfg.hand_smooth_melee) {
        Vec3 raw_pos{}; Quat raw_rot{};
        if (get_pose_raw(ridx, &raw_pos, &raw_rot, /*use_aim=*/false)) pos = raw_pos;
    }

    // A stalled or absurd dt turns a stationary hand into a teleport. Drop the history rather
    // than differentiate across the gap -- the next tick re-seeds cleanly.
    if (!(dt > 0.0f) || dt > 0.25f) {
        s_have_prev = false;
        return;
    }

    // The off hand's own detector (meleeleft). Its own poses and state; shares the cooldown.
    reload_grip_track(now_ticks());
    offhand_melee_update(dt);

    // HEAD-RELATIVE, and the head pose is REQUIRED -- no fail-open here. Without it there is no
    // extension measurement at all, and the previous version's fallback (assume the gate passes)
    // is precisely how it ended up firing on fast aiming.
    if (!poses_ok) {
        s_have_prev = false;
        return;
    }

    // Subtracting the head removes walking, strafing and vehicle motion before any derivative is
    // taken: those move hand and head together, so they vanish from `rel` entirely.
    const Vec3  rel{pos.x - hpos.x, pos.y - hpos.y, pos.z - hpos.z};
    const float reach = std::sqrt(rel.x * rel.x + rel.y * rel.y + rel.z * rel.z);

    // ---- POSITION SANITY, checked before the derivative rather than after.
    // The velocity guard below catches the JUMP, but a session logged reach holding at 2.45-2.51 m
    // for several samples afterwards: the spike was caught and the position was still wrong. No
    // arm is that long, so treat an impossible reach as "tracking is lying" and refuse to build
    // any history on it.
    if (reach > g_cfg.melee_max_reach) {
        if (g_cfg.melee_log && s_have_prev) {
            API::get()->log_info("[Halo-CampE-UEVR] MELEE ignored impossible reach: %.2f m (cap %.2f)",
                                 reach, g_cfg.melee_max_reach);
        }
        s_have_prev = false;
        s_vel = Vec3{0.0f, 0.0f, 0.0f};
        s_ext = 0.0f;
        return;
    }

    if (!s_have_prev) {
        s_prev_rel = rel;
        s_prev_reach = reach;
        s_have_prev = true;
        return;
    }

    const Vec3 raw{(rel.x - s_prev_rel.x) / dt,
                   (rel.y - s_prev_rel.y) / dt,
                   (rel.z - s_prev_rel.z) / dt};
    const float ext_raw = (reach - s_prev_reach) / dt;   // radial: + is reaching away from the head
    s_prev_rel = rel;
    s_prev_reach = reach;

    const float a = ema_alpha(g_cfg.melee_tau_ms, dt);
    s_vel.x += (raw.x - s_vel.x) * a;
    s_vel.y += (raw.y - s_vel.y) * a;
    s_vel.z += (raw.z - s_vel.z) * a;
    s_ext   += (ext_raw - s_ext) * a;

    const float speed = std::sqrt(s_vel.x * s_vel.x + s_vel.y * s_vel.y + s_vel.z * s_vel.z);

    // ---- TRACKING DISCONTINUITY. A 26 m/s "swing" was logged in the first session; no arm does
    // that. Drop the history rather than merely refusing to fire, because the sample AFTER a
    // teleport is derived from the same bad position and would be garbage too.
    if (speed > g_cfg.melee_max_speed) {
        if (g_cfg.melee_log) {
            API::get()->log_info("[Halo-CampE-UEVR] MELEE ignored tracking spike: %.1f m/s (cap %.1f)",
                                 speed, g_cfg.melee_max_speed);
        }
        s_have_prev = false;
        s_vel = Vec3{0.0f, 0.0f, 0.0f};
        s_ext = 0.0f;
        return;
    }

    // ---- LEGACY FORWARD GATE. Off by default (melee_fwd = 0); see Config.hpp for why it is
    // unsound. Retained only so an existing config that sets it keeps working.
    float along = 1.0f;
    if (g_cfg.melee_fwd > 0.0f && speed > 1e-3f) {
        const Vec3 fwd = quat_forward(hrot);
        const float fl = std::sqrt(fwd.x * fwd.x + fwd.y * fwd.y + fwd.z * fwd.z);
        if (fl > 1e-4f) {
            const float d = (s_vel.x * fwd.x + s_vel.y * fwd.y + s_vel.z * fwd.z) / (speed * fl);
            along = std::fabs(d);
        }
    }

    // ---- SWING SEGMENTATION, for the log only. Peaks are tracked on EXTENSION rate, since that
    // is now the discriminator -- reach is sampled at that same instant so the log line describes
    // one coherent moment rather than three unrelated maxima.
    // Each peak tracked INDEPENDENTLY. Tying peak reach to the instant extension peaked produced
    // "ext=0.00 reach=0.00" lines whenever extension never went positive -- a hand at zero
    // distance from the head, which is impossible and made the log actively misleading.
    if (speed > REST_SPEED_MPS) {
        features_melee_swing_moving(s_in_swing);
        s_in_swing = true;
        if (speed > s_peak_speed) s_peak_speed = speed;
        if (s_ext  > s_peak_ext)  s_peak_ext   = s_ext;
        if (reach  > s_peak_reach) s_peak_reach = reach;
    } else if (s_in_swing) {
        s_in_swing = false;
        if (g_cfg.melee_log) {
            const bool would = (s_peak_speed >= g_cfg.melee_speed) &&
                               (s_peak_ext   >= g_cfg.melee_ext)   &&
                               (s_peak_reach >= g_cfg.melee_reach);
            API::get()->log_info(
                "[Halo-CampE-UEVR] MELEE swing  speed=%.2f  ext=%.2f  reach=%.2f   "
                "(need spd>=%.2f ext>=%.2f reach>=%.2f) -- %s",
                s_peak_speed, s_peak_ext, s_peak_reach,
                g_cfg.melee_speed, g_cfg.melee_ext, g_cfg.melee_reach,
                would ? "FIRED" : "no");
        }
        s_peak_speed = 0.0f;
        s_peak_ext = 0.0f;
        s_peak_reach = 0.0f;
    }

    // ---- TRIGGER. Extension is the test; speed is a floor; reach proves the arm is actually out.
    const long long now = now_ticks();
    if (now < s_cooldown_until)    return;
    if (speed < g_cfg.melee_speed) return;
    if (s_ext < g_cfg.melee_ext)   return;
    if (reach < g_cfg.melee_reach) return;
    if (along < g_cfg.melee_fwd)   return;
    // The holster veto was written for exactly this detector and never called (code review,
    // 2026-09-18). With meleegrip it matters: the reach back from a right-shoulder swap is a fast
    // forward swing with the grip still closed, as is a throw with a grenade in the aim hand.
    if (holster_melee_veto()) return;
    if (!melee_grip_ok(/*right_hand=*/!g_cfg.aim_left_hand, "AIM HAND", speed, s_ext, reach)) return;
    if (reload_push_quiet(/*off_hand=*/false, now, speed)) return;
    if (features_melee_vetoed(now, speed, reach)) return;

    g_melee_hold_until.store(now + ms_to_ticks(g_cfg.melee_hold_ms), std::memory_order_relaxed);

    // ---- AIM THE STRIKE ALONG THE SWING (melee_aim_mode 1, shipped).
    //
    // Halo lunges along the AIM, and during a swing the aim IS the flailing hand -- so a strike at
    // something you were looking straight at lands wherever the hand happened to be pointing. The
    // hold pins the aim to the swing DIRECTION for melee_aim_hold_ms, then ramps back.
    //
    // Yaw is atan2(vx, -vz) in the same convention the rest of this file uses, plus the turn offset
    // so the direction is expressed in the frame the aim path consumes. Pitch is the velocity's
    // elevation, clamped before asin because a normalised-looking ratio can still land at 1.0000001
    // and produce a NaN that would poison the aim for the rest of the session.
    if (g_cfg.melee_aim_mode == 1 && g_cfg.melee_aim_hold_ms > 0 && speed > 0.0001f) {
        const Vec3 sv = room_turned(s_vel);   // as derive_ctrl_angles turns the hand's own direction
        float hy = wrap180(std::atan2(sv.x, -sv.z) * RAD2DEG
                           + g_cfg.aim_turn * g_turn_offset.load(std::memory_order_relaxed));
        const float ratio = sv.y / speed;
        float hp = std::asin(std::fmax(-1.0f, std::fmin(1.0f, ratio))) * RAD2DEG;
        swing_aim_in_aim_frame(s_vel, hpos, &hy, &hp);   // see Holster.hpp
        g_melee_aim_ctrl_yaw.store(hy, std::memory_order_relaxed);
        g_melee_aim_ctrl_pitch.store(hp, std::memory_order_relaxed);
        g_melee_aim_hold_until.store(now + ms_to_ticks(g_cfg.melee_aim_hold_ms),
                                     std::memory_order_relaxed);
    }
    s_cooldown_until = now + ms_to_ticks(g_cfg.melee_cooldown_ms);
    if (features_melee_fired(now, speed, reach)) return;

    if (g_cfg.melee_log) {
        API::get()->log_info("[Halo-CampE-UEVR] MELEE fired: speed=%.2f ext=%.2f reach=%.2f "
                             "mask=0x%04X hold=%dms",
                             speed, s_ext, reach, (unsigned)g_cfg.melee_mask, g_cfg.melee_hold_ms);
    }
}

} // namespace halo
