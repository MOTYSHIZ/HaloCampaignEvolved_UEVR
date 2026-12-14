#include "Roomscale.hpp"
#include "core/config/CfgRead.hpp"

#include <Windows.h>
#include <Xinput.h>
#include <string_view>

#include "BlamDrive.hpp"               // g_unit_mounted
#include "core/UnitState.hpp"
#include "Config.hpp"
#include "core/Services.hpp"
#include "Markers.hpp"                 // g_view_base_yaw
#include "core/RoomTurn.hpp"           // UEVR's recenter turn: the walk and the credit cross room <-> world
#include "Math.hpp"
#include "MotionAimControl.hpp"        // read_control_rotation, g_stick_mode_active
#include "Rig.hpp"                     // g_rig_parent, call_ret_vec3
#include "features/roomscale/ThrottleGuard.hpp"   // mode 3 writes only offsets proven on THIS binary
#include "features/roomscale/ViewRecenterLogic.hpp"   // the pure recenter: witness, blends, slide
#include "features/tpbody/TpBody.hpp"    // tpbody_pose_live: the walk starts later while the body is shown
#include "core/WorldScale.hpp"         // room metres <-> world cm, at the player's own scale
#include "core/host/PluginState.hpp"
#include "uevr/API.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <mutex>

using namespace uevr;

namespace halo {
namespace {

// ROOMSCALE THROTTLE (Config::roomscale_throttle): the movement command the game tick wants
// written into the unit object, in the AIM frame (forward, right), 0..1. Consumed on the SIM
// THREAD by the unit-state slot below; g_rs_thr_written counts writes so the tick can tell "the
// command reached the unit" from "nothing drove" when crediting eye travel.
std::atomic<float>    g_rs_thr_fwd{0.0f}, g_rs_thr_right{0.0f};
std::atomic<bool>     g_rs_thr_active{false};
std::atomic<uint32_t> g_rs_thr_written{0};
// The player's raw stick magnitude this poll, for the sim-side yield check: a deliberate push
// is locomotion, the throttle write waits.
std::atomic<float> g_pad_user_mag{0.0f};
// Candidate body-facing vectors for the throttle-frame probe log (see roomscale_thr_probe).
std::atomic<float> g_dbg_face[6]{};

// ROOMSCALE (Config::roomscale): the left-stick vector the game tick wants injected, already in
// the game's movement frame (aim yaw), and whether a command is standing this tick. Consumed in
// the XInput hook when the player's own stick is idle.
std::atomic<float> g_rs_lx{0.0f}, g_rs_ly{0.0f};
std::atomic<bool>  g_rs_active{false};
std::atomic<uint32_t> g_rs_injected{0};
std::atomic<float> g_rs_user_stick{0.0f};

// WHEN THE GAME TICK LAST STOOD A COMMAND UP (steady ms). Both delivery paths -- the stick injection
// on the XInput thread and the throttle write on the sim thread -- honour a command only while it is
// fresh, as physical crouch honours its button. The tick that publishes it can stop running with the
// command still standing: the leash block is skipped when roomscale AND auto height are switched off
// live (nothing then clears the flags, and the sim write kept walking the Spartan by himself), and the
// whole tick pauses for about a second after a fault. A command nobody re-stamped is not one.
std::atomic<long long> g_rs_cmd_ms{0};
constexpr long long    kRsCmdFreshMs = 250;

long long rs_now_ms() {
    return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool rs_cmd_fresh() {
    const long long age = rs_now_ms() - g_rs_cmd_ms.load(std::memory_order_relaxed);
    return age >= 0 && age <= kRsCmdFreshMs;
}

// ---- THE VIEW RECENTER (ViewRecenterLogic.hpp), which runs in the stereo callback: once per rendered
// frame, on the GAME thread (Plugin.cpp stereo_thread_check). The lock and the atomics below stay
// because the XInput hook writes some of them, and they cost nothing here.
//
// TWO CLOCKS: the game tick is ~32 Hz, and a 20 cm blend over 0.2 s stepped at that rate is 3 cm hops of
// the whole world. So the slide is integrated once per rendered frame, where the origin it moves is
// the origin this frame's view is composed from. What it needs from the slower threads is published
// here: the tick's admission and the body's eye height, the pad's stick and jump button.
//
// g_rs_origin_mtx: the leash block on the game tick reads the standing origin, lets roomscale, the
// leash and auto height edit the copy, and writes it back. A slide landing between that read and
// write would be undone by it -- seen as the view stepping back a centimetre. The tick holds this
// across its read-modify-write (rs_standing_origin_lock, taken in Plugin.cpp); the render pass only
// TRIES it, so a frame that meets the tick skips its slide and the next one closes the share missed
// (the blend is linear in time, not per call). The render pass never waits on the lock.
std::mutex g_rs_origin_mtx;
std::atomic<bool>      g_rc_admit{false};        // game tick: roomscale's own rs_ok, with a readable eye
// When g_rc_admit was last written. Only the leash block writes it, and that block does not run every
// tick: not under the vehicle camera's anchor with hmdleash=0, nor on a tick whose head pose fails the
// plausibility gate. An admission older than kRcAdmitFreshMs (three ticks) is not one.
std::atomic<long long> g_rc_admit_ms{0};
constexpr long long    kRcAdmitFreshMs = 100;
std::atomic<float>     g_rc_eye_z_m{0.0f};       // game tick: the body's eye height, world metres
std::atomic<bool>      g_rc_stick_held{false};   // XInput: the walking stick is past roomscale's yield
std::atomic<bool>      g_rc_jump_held{false};    // XInput: the jump bit, as the game is fed it
std::atomic<long long> g_rc_input_ms{0};         // XInput: when the two above were last published
// Counted in the render pass, printed by the game tick (roomscalelog): micrometres closed per
// mode, blends begun, takeoffs seen, refusals by reason, the offset left.
std::atomic<uint32_t>  g_rc_closed_um[3]{}, g_rc_blends[2]{}, g_rc_takeoffs{0};
std::atomic<uint32_t>  g_rc_refused[(size_t)rs_recenter::Refusal::Count]{};
std::atomic<uint32_t>  g_rc_offset_mm{0};

rs_recenter::Settings rc_settings(const Config& cfg) {
    rs_recenter::Settings s{};
    if (!cfg.enabled || !cfg.roomscale) return s;
    s.jump = cfg.roomscale_recenter_jump;        s.jumpSeconds = cfg.roomscale_recenter_jump_s;
    s.moveStart = cfg.roomscale_recenter_start;  s.moveStartSeconds = cfg.roomscale_recenter_start_s;
    s.moving = cfg.roomscale_recenter_walk;      s.movingSpeed = cfg.roomscale_recenter_walk_speed * 0.01f;   // cm/s -> m/s
    s.maxSpeed = cfg.roomscale_recenter_max_speed * 0.01f;
    return s;
}

} // namespace

// ---- ROOMSCALE + BOB CANCEL keys.
bool roomscale_parse_key(const char* key, const char* val, double v) {
    if (_stricmp(key, "roomscale")      == 0) { g_cfg.roomscale       = (v != 0.0); return true; }
    if (_stricmp(key, "roomscalegain")  == 0) { g_cfg.roomscale_gain  = clampf((float)v, 0.1f, 50.0f); return true; }
    if (_stricmp(key, "roomscaledead")  == 0) { g_cfg.roomscale_dead  = clampf((float)v, 0.0f, 1.0f); return true; }
    if (_stricmp(key, "roomscaleleash") == 0) { g_cfg.roomscale_leash = clampf((float)v, 0.1f, 5.0f); return true; }
    if (_stricmp(key, "roomscalestick") == 0) { g_cfg.roomscale_stick = clampf((float)v, 0.0f, 1.0f); return true; }
    if (_stricmp(key, "roomscalelog")   == 0) { g_cfg.roomscale_log   = (v != 0.0); return true; }
    if (_stricmp(key, "roomscalemin")   == 0) { g_cfg.roomscale_min   = clampf((float)v, 0.0f, 1.0f); return true; }
    if (_stricmp(key, "roomscalespeed") == 0) { g_cfg.roomscale_speed = clampf((float)v, 0.1f, 20.0f); return true; }
    if (_stricmp(key, "roomscalelat")   == 0) { g_cfg.roomscale_lat   = clampf((float)v, 0.0f, 1.0f); return true; }
    if (_stricmp(key, "roomscaledz")    == 0) { g_cfg.roomscale_dz    = clampf((float)v, 0.0f, 0.9f); return true; }
    if (_stricmp(key, "roomscalepulse") == 0) { g_cfg.roomscale_pulse = (int)clampf((float)v, 1.0f, 30.0f); return true; }
    if (_stricmp(key, "roomscaleff")    == 0) { g_cfg.roomscale_ff    = clampf((float)v, 0.0f, 2.0f); return true; }
    if (_stricmp(key, "roomscalemaxspeed")  == 0) { g_cfg.roomscale_max_speed = (float)v; return true; }
    if (_stricmp(key, "roomscalestanddown") == 0) { g_cfg.roomscale_standdown = clampf((float)v, 0.0f, 2.0f); return true; }
    if (_stricmp(key, "roomscalerecenterjump")      == 0) { g_cfg.roomscale_recenter_jump = (v != 0.0); return true; }
    if (_stricmp(key, "roomscalerecenterjumptime")  == 0) { g_cfg.roomscale_recenter_jump_s = rs_recenter::ClampSeconds((float)v, 0.20f); return true; }
    if (_stricmp(key, "roomscalerecenterstart")     == 0) { g_cfg.roomscale_recenter_start = (v != 0.0); return true; }
    if (_stricmp(key, "roomscalerecenterstarttime") == 0) { g_cfg.roomscale_recenter_start_s = rs_recenter::ClampSeconds((float)v, 0.20f); return true; }
    if (_stricmp(key, "roomscalerecenterwalk")      == 0) { g_cfg.roomscale_recenter_walk = (v != 0.0); return true; }
    if (_stricmp(key, "roomscalerecenterwalkspeed") == 0) { g_cfg.roomscale_recenter_walk_speed = 100.0f * rs_recenter::ClampSpeed((float)v * 0.01f, 0.50f); return true; }
    if (_stricmp(key, "roomscalerecentermaxspeed")  == 0) { g_cfg.roomscale_recenter_max_speed = 100.0f * rs_recenter::ClampCapSpeed((float)v * 0.01f, 3.0f); return true; }
    if (_stricmp(key, "roomscalerecenterjumpmask")  == 0) { g_cfg.roomscale_recenter_jump_mask = (int)(strtol(val, nullptr, 0) & 0xFFFF); return true; }
    if (_stricmp(key, "roomscalethrottle")  == 0) { g_cfg.roomscale_throttle = (int)v; return true; }
    if (_stricmp(key, "roomscalethrspeed")  == 0) { g_cfg.roomscale_thr_speed = clampf((float)v, 0.5f, 30.0f); return true; }
    if (_stricmp(key, "roomscalethrprobe")  == 0) { g_cfg.roomscale_thr_probe = (int)v; return true; }
    if (_stricmp(key, "roomscalethrguard")  == 0) { g_cfg.roomscale_thr_guard = (v != 0.0) ? 1 : 0; return true; }
    if (_stricmp(key, "roomscalethrottleoff")  == 0) { g_cfg.blam_unit_throttle_off  = (int)strtol(val, nullptr, 0); return true; }
    if (_stricmp(key, "roomscalethrottleoff2") == 0) { g_cfg.blam_unit_throttle_off2 = (int)strtol(val, nullptr, 0); return true; }
    if (_stricmp(key, "roomscalethrottleysign")    == 0) { g_cfg.blam_throttle_ysign = (v < 0.0) ? -1 : 1; return true; }
    return false;
}

namespace {

void roomscale_game_tick_before_leash() {
    // Plugin.cpp's own state, through the bridge: the same object under the same name.
    const auto& g_stick_mode = *host::g_plugin_state.stick_mode;

    // ---- THROTTLE-FRAME PROBE LOG (Config::roomscale_thr_probe). BlamDrive is writing a constant
    // forward throttle into the biped; here we log the world direction the eye actually moves
    // beside the aim yaw and the view yaw, so the frame is fit from a KNOWN command, not a lean.
    if (g_cfg.roomscale && g_cfg.roomscale_thr_probe != 0 && g_rig_parent != nullptr && !g_stick_mode.load()) {
        Vec3 eyep{}; double cpp2 = 0.0, cyp = 0.0;
        if (call_ret_vec3(g_rig_parent, L"K2_GetComponentLocation", &eyep)
            && read_control_rotation(&cpp2, &cyp, nullptr)) {
            static Vec3 s_pe{}; static bool s_h = false;
            if (s_h) {
                const float dxp = eyep.x - s_pe.x, dyp = eyep.y - s_pe.y;
                const float dmp = std::sqrt(dxp * dxp + dyp * dyp);
                if (dmp > 0.2f) {   // cm; only while actually moving
                    const float wdir = std::atan2(dyp, dxp) * RAD2DEG;   // world direction of travel
                    const float f1 = std::atan2(halo::g_dbg_face[1].load(), halo::g_dbg_face[0].load()) * RAD2DEG;
                    const float f2 = std::atan2(halo::g_dbg_face[3].load(), halo::g_dbg_face[2].load()) * RAD2DEG;
                    const float fb = std::atan2(halo::g_dbg_face[5].load(), halo::g_dbg_face[4].load()) * RAD2DEG;
                    API::get()->log_info("[Halo-CampE-UEVR] ROOMSCALE-PROBE move_world=%.1fdeg |%.2fcm| aim=%.1f view=%.1f  (world-aim=%.1f world-view=%.1f) f1D4=%.1f f1E0=%.1f body=%.1f  [target 0: err=%.1f]",
                                         wdir, dmp, (float)cyp, halo::g_view_base_yaw.load(),
                                         wrap180(wdir - (float)cyp), wrap180(wdir - halo::g_view_base_yaw.load()),
                                         f1, f2, fb, wrap180(wdir));
                }
            }
            s_pe = eyep; s_h = true;
        }
    }
}

bool roomscale_leash_block_wanted() {
    return g_cfg.roomscale;
}

// THE VIEW RECENTER'S FRAME (the stereo callback, game thread, once per rendered frame, before UEVR composes this
// frame's view from the standing origin). Nothing but three config reads while every option is off.
void roomscale_render_frame() {
    CFG_HOOK_READ;   // see core/config/CfgRead.hpp: on the reloading (game) thread it reads g_cfg directly
    using rs_recenter::Refusal;
    static rs_recenter::ViewRecenter s_rc;   // this thread's alone
    static bool  s_live = false;
    static Vec3  s_prev_hp{}; static bool s_have_prev_hp = false;
    const rs_recenter::Settings settings = rc_settings(g_cfg);
    if (!settings.Any()) {
        if (s_live) { s_rc.Reset(); s_live = false; s_have_prev_hp = false; g_rc_offset_mm.store(0, std::memory_order_relaxed); }
        return;
    }
    s_live = true;
    // The tick is inside its read-modify-write of the origin: this frame adds nothing. The clock is
    // not advanced either, so the next frame's step covers both.
    std::unique_lock<std::mutex> lock(g_rs_origin_mtx, std::try_to_lock);
    if (!lock.owns_lock()) return;

    Vec3 hp{}; Quat hq{};
    const auto hi = API::VR::get_hmd_index();
    const bool have_pose = hi >= 0 && get_pose(hi, &hp, &hq, /*use_aim=*/false);
    bool tracked = have_pose;
    // A head that moved 25 cm in one frame did not: tracking jumped (a lost headset, a recenter of
    // the runtime's own). The tick's plausibility gate catches it within a tick; a blend would have
    // acted on it before that.
    if (tracked && s_have_prev_hp) {
        const float jx = hp.x - s_prev_hp.x, jz = hp.z - s_prev_hp.z;
        if (jx * jx + jz * jz > 0.25f * 0.25f) tracked = false;
    }
    if (have_pose) s_prev_hp = hp;
    s_have_prev_hp = have_pose;

    const long long now_ms = rs_now_ms();
    const long long input_age = now_ms - g_rc_input_ms.load(std::memory_order_relaxed);
    const bool input_fresh = input_age >= 0 && input_age <= kRsCmdFreshMs;
    const long long admit_age = now_ms - g_rc_admit_ms.load(std::memory_order_relaxed);
    const bool admit_fresh = admit_age >= 0 && admit_age <= kRcAdmitFreshMs;
    // The seat and the flat cutscene are read here as well as through the tick's admission: both are
    // atomics set as they begin, so the frame a seat is taken refuses at once. The admission alone
    // would still read "on foot" until it went stale, and a slide in that window would move the origin
    // after the vehicle camera had captured the head's offset from it.
    const bool on_foot_now = !halo::g_unit_mounted.load(std::memory_order_relaxed)
                          && !host::g_plugin_state.cut2d_engaged->load()
                          && !host::g_plugin_state.stick_mode->load();
    const Refusal blocked = !rs_cmd_fresh() || !admit_fresh ? Refusal::NoFollow
                          : !on_foot_now || !g_rc_admit.load(std::memory_order_relaxed) ? Refusal::NotOnFoot
                          : !tracked ? Refusal::Untracked
                          : !input_fresh ? Refusal::NoInput : Refusal::None;

    const auto so = API::VR::get_standing_origin();
    const uint64_t now_us = (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    const auto shift = s_rc.Update(now_us, settings, blocked,
                                   g_rc_stick_held.load(std::memory_order_relaxed),
                                   g_rc_jump_held.load(std::memory_order_relaxed),
                                   g_rc_eye_z_m.load(std::memory_order_relaxed),
                                   hp.x - so.x, hp.z - so.z);
    if (shift.refused != Refusal::None) g_rc_refused[(size_t)shift.refused].fetch_add(1, std::memory_order_relaxed);
    if (shift.takeoff) g_rc_takeoffs.fetch_add(1, std::memory_order_relaxed);
    if (shift.started == rs_recenter::Mode::Jump) g_rc_blends[0].fetch_add(1, std::memory_order_relaxed);
    else if (shift.started == rs_recenter::Mode::MoveStart) g_rc_blends[1].fetch_add(1, std::memory_order_relaxed);
    float ox = hp.x - so.x, oz = hp.z - so.z;
    if (shift.dx != 0.0f || shift.dz != 0.0f) {
        // Horizontal only: the height is auto height's. The walk needs no telling -- it re-reads the
        // origin every tick, so its error is already the smaller one, and the travel it has in flight
        // is still real travel.
        const UEVR_Vector3f n{so.x + shift.dx, so.y, so.z + shift.dz};
        API::VR::set_standing_origin(n);
        ox -= shift.dx; oz -= shift.dz;
        const int slot = shift.mode == rs_recenter::Mode::Jump ? 0 : shift.mode == rs_recenter::Mode::MoveStart ? 1 : 2;
        g_rc_closed_um[slot].fetch_add((uint32_t)(std::sqrt(shift.dx * shift.dx + shift.dz * shift.dz) * 1.0e6f + 0.5f),
                                       std::memory_order_relaxed);
    }
    if (blocked == Refusal::None)
        g_rc_offset_mm.store((uint32_t)(std::sqrt(ox * ox + oz * oz) * 1000.0f + 0.5f), std::memory_order_relaxed);
}

// The recenter's two log lines, from the game tick (the per-frame render pass does not log). One whenever the
// set of options that are ON changes, in every build; with roomscalelog, one per ~2 s in which
// something happened.
void rc_tick_report() {
    const rs_recenter::Settings st = rc_settings(g_cfg);
    const int now_on = (st.jump ? 1 : 0) | (st.moveStart ? 2 : 0) | (st.moving ? 4 : 0);
    static int s_on = 0;
    if (now_on != s_on) {
        s_on = now_on;
        if (now_on == 0)
            API::get()->log_info("[Halo-CampE-UEVR] ROOMSCALE view recenter OFF: the view stays on your head; the walk alone closes the offset");
        else
            API::get()->log_info("[Halo-CampE-UEVR] ROOMSCALE view recenter ON: on a jump %s (%.2f s), when you start moving %s (%.2f s), "
                                 "while moving %s (%.0f cm/s); no slide faster than %.0f cm/s; jump button mask 0x%04X",
                                 st.jump ? "on" : "off", rs_recenter::ClampSeconds(st.jumpSeconds, 0.2f),
                                 st.moveStart ? "on" : "off", rs_recenter::ClampSeconds(st.moveStartSeconds, 0.2f),
                                 st.moving ? "on" : "off", 100.0f * rs_recenter::ClampSpeed(st.movingSpeed, 0.5f),
                                 100.0f * rs_recenter::ClampCapSpeed(st.maxSpeed, 3.0f),
                                 (unsigned)g_cfg.roomscale_recenter_jump_mask);
    }
    if (now_on == 0 || !g_cfg.roomscale_log) return;
    static long long s_last_ms = 0;
    const long long now_ms = rs_now_ms();
    if (now_ms - s_last_ms < 2000) return;
    s_last_ms = now_ms;
    using rs_recenter::Refusal;
    const uint32_t cj = g_rc_closed_um[0].exchange(0), cs = g_rc_closed_um[1].exchange(0), cw = g_rc_closed_um[2].exchange(0);
    const uint32_t bj = g_rc_blends[0].exchange(0), bs = g_rc_blends[1].exchange(0), to = g_rc_takeoffs.exchange(0);
    const uint32_t r_foot = g_rc_refused[(size_t)Refusal::NotOnFoot].exchange(0), r_trk = g_rc_refused[(size_t)Refusal::Untracked].exchange(0),
                   r_in = g_rc_refused[(size_t)Refusal::NoInput].exchange(0), r_tick = g_rc_refused[(size_t)Refusal::NoFollow].exchange(0);
    if (cj || cs || cw || bj || bs || to || r_foot || r_trk || r_in || r_tick)
        API::get()->log_info("[Halo-CampE-UEVR] ROOMSCALE recenter: closed jump=%u mm (%u blend(s), %u takeoff(s) seen) "
                             "move-start=%u mm (%u blend(s)) moving=%u mm; head-to-body offset now=%u mm; "
                             "refused: not-on-foot=%u untracked=%u no-input=%u no-tick=%u",
                             (cj + 500u) / 1000u, bj, to, (cs + 500u) / 1000u, bs, (cw + 500u) / 1000u,
                             g_rc_offset_mm.load(std::memory_order_relaxed), r_foot, r_trk, r_in, r_tick);
}

// The walk runs whenever the leash block runs, exactly as it always did; the leash at roomscale's
// radius replaces the author's lateral leash only while roomscale is on.
bool roomscale_leash_lateral(const Vec3& hp, float& nx, float& ny, float& nz, bool& moved) {
    // Plugin.cpp's own state, through the bridge: the same objects under the same names.
    const auto& g_in_menu       = *host::g_plugin_state.in_menu;
    const auto& g_stick_mode    = *host::g_plugin_state.stick_mode;
    const auto& g_cut2d_engaged = *host::g_plugin_state.cut2d_engaged;

            // ---- ROOMSCALE: walk the player out of the head offset before the leash absorbs it.
            //
            // Measured with roomscalelog: full stick moves the eye at 3.0-4.7 m/s and the loop
            // (command -> pawn -> eye read) is ~0.1 s late, so a 35 cm offset commanded at gain 4
            // overshot by 32 cm and flipped to full stick the other way -- bang-bang with a lag.
            // And after a stick run, the pawn's own deceleration was credited to roomscale, so
            // the origin slid 0.74 m in 0.5 s and the offset ballooned to 0.8 m. Hence:
            //   1) credit only motion roomscale could have caused: capped by the commanded speed
            //      -- never the player's momentum;
            //   2) command from the offset MINUS the travel already in flight (last roomscale_lat
            //      seconds of commands x speed), so the controller stops chasing what is on its way;
            //   3) hysteresis on the deadband (start above roomscale_dead, stop below 0.8x).
            // Speed and latency are config so they can be set from the per-tick log, not assumed.
            // THROTTLE MODE (roomscale_throttle=3): the command is written into the unit object's
            // own throttle vectors on the sim thread (BlamDrive), so there is no deadzone, no
            // floor and no pulsing -- throttle t is speed t x roomscale_thr_speed, down to zero.
            // ONLY ONCE THE THROTTLE GUARD HAS PROVEN THOSE OFFSETS on the binary it is running on
            // (features/roomscale/ThrottleGuard): they were measured on the Steam build, and a patched
            // or Game Pass binary could put another field there. Until then the stick carries the
            // command -- mode 0, which needs no offset at all -- and the guard says so, once.
            const bool rs_thr_want = (g_cfg.roomscale_throttle == 3) && (g_cfg.blam_unit_throttle_off != 0);
            const bool rs_thr = rs_thr_want && rs_thr_guard_allows_write();
            auto rs_speed_of = [&](float stick) -> float {
                if (rs_thr) return (stick <= 0.0f) ? 0.0f : g_cfg.roomscale_thr_speed * stick;
                const float dzc = g_cfg.roomscale_dz;
                if (stick <= dzc) return 0.0f;
                return g_cfg.roomscale_speed * (stick - dzc) / (1.0f - dzc);
            };
            auto rs_stick_for = [&](float v) -> float {
                if (v <= 0.0f) return 0.0f;
                if (rs_thr) return v / g_cfg.roomscale_thr_speed;
                const float dzc = g_cfg.roomscale_dz;
                return dzc + (1.0f - dzc) * (v / g_cfg.roomscale_speed);
            };
            // Never while MOUNTED, whatever stick mode says: with stickmode=0 a seat is not stick
            // mode, and roomscale would drive the rider's unit from the headset.
            // Never during a flat cutscene either (heightcal and headblock already stand down on the
            // same flag). What this stops is COMMANDS: no stick or throttle is written into a scene
            // the player is not playing, and in the mono-collapse mode (cutscene2d=2) the plugin has
            // rewritten VR_WorldScale to 0.01, so the eye deltas below mean nothing until it is put
            // back. What it does NOT stop: the leash still absorbs only beyond roomscale_leash, so a
            // head moved during the scene is walked back to afterwards, as it always was.
            // And never under the kill switch (Ctrl+Home: "the game plays stock"): this block runs
            // above the tick's kill return, where the menu and stick-mode gates it reads stop updating.
            const bool rs_ok = g_cfg.enabled && g_cfg.roomscale && !g_stick_mode.load() && !g_in_menu.load()
                            && !halo::g_unit_mounted.load(std::memory_order_relaxed)
                            && !g_cut2d_engaged.load()
                            && g_rig_parent != nullptr;
            if (rs_ok && rs_thr_want && !rs_thr) rs_thr_guard_note_wanted();
            static Vec3 s_rs_prev_eye{}; static bool s_rs_have_prev = false;
            static std::chrono::steady_clock::time_point s_rs_prev_t{}; static bool s_rs_have_t = false;
            static float s_rs_cmd_dir_x = 0.0f, s_rs_cmd_dir_z = 0.0f, s_rs_cmd_mag = 0.0f;   // room frame, last tick
            static bool  s_rs_engaged = false;
            static float s_rs_vavg = 0.0f;         // EMA of commanded eye speed, ~150 ms
            static int   s_rs_pulse_left = 0;      // ticks left in the current on-block
            // In-flight ring: (room dx, room dz) metres commanded per tick, oldest dropped after roomscale_lat.
            constexpr int kRsRing = 64;
            static float s_rs_ring_x[kRsRing]{}, s_rs_ring_z[kRsRing]{}, s_rs_ring_t[kRsRing]{}; static int s_rs_ring_n = 0;
            const auto now_t = std::chrono::steady_clock::now();
            const float dt = s_rs_have_t ? std::chrono::duration<float>(now_t - s_rs_prev_t).count() : 0.0f;
            s_rs_prev_t = now_t; s_rs_have_t = true;
            const float now_s = std::chrono::duration<float>(now_t.time_since_epoch()).count();

            // ROOM METRES ARE NOT WORLD METRES. hp, the origin (nx/nz), the head offset, the
            // deadband and the leash are real metres of the play area; the eye is UE cm in the
            // world. UEVR draws a real metre as 100 x VR_WorldScale cm, so THAT converts between
            // them -- not 100. This used a bare x0.01, which is right only at 1.0: at the profile's
            // 1.312 every credited step moved the origin 31% further than the body went (the view
            // slid back by the difference as roomscale caught up), the in-flight ring booked 31% too
            // much travel, and the command asked for 1/1.312 of the speed it meant.
            //
            // The speeds (roomscale_speed, thr_speed, max_speed, the 0.7 credit floor) are MEASURED
            // eye speeds in the world, so they stay world m/s and are converted only where they
            // meet a room quantity. The loop then has the same time constant at every world scale
            // (gain is per second either way), and at VR_WorldScale 1.0 all of this is exactly the
            // old arithmetic -- tuning done at 1.0 carries over unchanged.
            const float ws = uevr_world_scale();        // world metres per room metre
            const float cm_to_room = 0.01f / ws;        // UE cm -> room metres

            Vec3 eye{};
            const bool have_eye = rs_ok && call_ret_vec3(g_rig_parent, L"K2_GetComponentLocation", &eye);
            static uint32_t s_rs_inj_prev = 0;
            static bool     s_rs_thr_prev = false;
            const uint32_t inj_now = rs_thr ? halo::g_rs_thr_written.load(std::memory_order_relaxed)
                                            : g_rs_injected.load(std::memory_order_relaxed);
            // The throttle guard can switch the delivery path mid-walk (stick -> unit once it verifies).
            // The two paths count their deliveries separately, so the tick that switches would compare
            // one counter with the other and credit a drive that never happened.
            if (rs_thr != s_rs_thr_prev) { s_rs_inj_prev = inj_now; s_rs_thr_prev = rs_thr; }
            const bool rs_drove = (inj_now != s_rs_inj_prev);
            s_rs_inj_prev = inj_now;
            float credit = 0.0f, eye_room_x = 0.0f, eye_room_z = 0.0f, expected = 0.0f;
            float log_ewx = 0.0f, log_ewy = 0.0f;
            // WORLD metres, deliberately -- NOT cm_to_room. This feeds the stand-down below, which
            // compares how fast the body moves through the WORLD with a world-speed threshold.
            if (have_eye && s_rs_have_prev) { log_ewx = (eye.x - s_rs_prev_eye.x) * 0.01f; log_ewy = (eye.y - s_rs_prev_eye.y) * 0.01f; }
            // ---- INVOLUNTARY-MOTION STAND-DOWN (roomscalemaxspeed / roomscalestanddown).
            //
            // "My body flies away from me -- usually jumping, hitting a rock." Those are the
            // moments the game moves the biped for reasons roomscale neither caused nor can act
            // on, and while that is happening our command and the game's own momentum COMPOUND:
            // air control and knockback both accept stick input, so a standing command becomes a
            // launch. Roomscale can only ever move the eye at its own speed; anything travelling
            // well above that is not ours. Stand down and let the physics finish. Strictly
            // SUBTRACTIVE: it can only make roomscale do less, never more.
            static float s_rs_standdown = 0.0f;
            if (dt > 0.0f) {
                if (have_eye && s_rs_have_prev && g_cfg.roomscale_max_speed > 0.0f) {
                    const float espd = std::sqrt(log_ewx * log_ewx + log_ewy * log_ewy) / dt;
                    if (espd > g_cfg.roomscale_max_speed) {
                        if (s_rs_standdown <= 0.0f && g_cfg.roomscale_log)
                            API::get()->log_info("[Halo-CampE-UEVR] ROOMSCALE: stand-down, eye %.1f m/s > %.1f (thrown, not walking)",
                                                 espd, g_cfg.roomscale_max_speed);
                        s_rs_standdown = g_cfg.roomscale_standdown;
                    }
                }
                if (s_rs_standdown > 0.0f) s_rs_standdown -= dt;
            }
            const bool rs_thrown = (s_rs_standdown > 0.0f);
            if (have_eye && s_rs_have_prev && rs_drove && s_rs_cmd_mag > 0.0f && dt > 0.0f) {
                // UE cm -> ROOM metres: this delta is credited to the origin, which lives in the room.
                const float ex = (eye.x - s_rs_prev_eye.x) * cm_to_room, ey = (eye.y - s_rs_prev_eye.y) * cm_to_room;
                // World -> room: undo the view-lock yaw, then UE (x fwd, y right) -> VR (x right, z back), then
                // take UEVR's recenter turn back out: the origin this is credited to is a raw play-area point.
                const float vy = halo::g_view_base_yaw.load() * DEG2RAD;
                const float rx =  ex * std::cos(vy) + ey * std::sin(vy);
                const float ry = -ex * std::sin(vy) + ey * std::cos(vy);
                const Vec3 er = room_unturned(Vec3{ry, 0.0f, -rx});
                eye_room_x = er.x; eye_room_z = er.z;
                // CREDIT = THIS TICK'S EYE DELTA, SIGNED AND MAGNITUDE-CAPPED. Two wrong versions
                // preceded this: a zero-floored projection counted only jitter's positive half and
                // credited 5-10x the real travel (the origin slid toward the head while the body
                // stood still); a 100 ms low-passed velocity was numerically right but LATE, so
                // the origin trailed the body and kept sliding after it stopped. Signed and
                // per-tick, jitter cancels in the sum and the origin tracks with zero lag.
                // The cap has a FLOOR: as the head stops the command dies faster than the biped
                // decelerates, so "1.25 x recent commanded speed" collapsed under the body's real
                // catch-up and the last ~1 cm went uncredited -- the view drifted after every
                // stop. 0.7 m/s covers any roomscale catch-up (0.2-0.5 m/s) and still rejects
                // teleports and stick-run momentum, which are metres per second.
                // Both terms are world m/s (a commanded eye speed, a world-speed floor); the cap is
                // compared with a ROOM-metre delta, so it is converted here.
                expected = (std::max)(s_rs_vavg, 0.7f) / ws * dt;
                // FULL 2D DELTA, magnitude-capped -- not its projection onto the command. The
                // biped's real travel is ~6 deg off the command (the aim-frame wart), and a
                // projection discarded the perpendicular part of every catch-up: the body went
                // there, the origin did not follow, the world slid by it -- 5-30% of each lean.
                const float em2 = std::sqrt(eye_room_x * eye_room_x + eye_room_z * eye_room_z);
                const float cap = 1.25f * expected;
                const float kk = (em2 > cap && em2 > 1.0e-9f) ? (cap / em2) : 1.0f;
                const float cx = eye_room_x * kk, cz = eye_room_z * kk;
                credit = cx * s_rs_cmd_dir_x + cz * s_rs_cmd_dir_z;      // logged: along-command part
                if (em2 > 1.0e-6f) { nx += cx; nz += cz; moved = true; }
            }
            if (have_eye) { s_rs_prev_eye = eye; s_rs_have_prev = true; } else { s_rs_have_prev = false; }
            // For the view recenter (render pass): the same admission the walk has, and the body's
            // eye height for its jump witness (WORLD metres: a jump is a thing the Spartan does).
            if (have_eye) g_rc_eye_z_m.store(eye.z * 0.01f, std::memory_order_relaxed);
            g_rc_admit.store(have_eye, std::memory_order_relaxed);
            g_rc_admit_ms.store(rs_now_ms(), std::memory_order_relaxed);

            // Remaining lateral offset after the slide, in room space.
            const float rdx = hp.x - nx, rdz = hp.z - nz;
            const float rlat = std::sqrt(rdx * rdx + rdz * rdz);
            // Drop ring entries older than roomscale_lat and sum what is still in flight.
            float fl_x = 0.0f, fl_z = 0.0f;
            {
                int w = 0;
                for (int i = 0; i < s_rs_ring_n; ++i) {
                    if (now_s - s_rs_ring_t[i] <= g_cfg.roomscale_lat) {
                        s_rs_ring_x[w] = s_rs_ring_x[i]; s_rs_ring_z[w] = s_rs_ring_z[i]; s_rs_ring_t[w] = s_rs_ring_t[i]; ++w;
                        fl_x += s_rs_ring_x[i]; fl_z += s_rs_ring_z[i];
                    }
                }
                s_rs_ring_n = w;
            }
            const float pdx = rdx - fl_x, pdz = rdz - fl_z;      // predicted offset once in-flight travel lands
            // HEAD VELOCITY (room frame, ~50 ms low-pass) for feed-forward: command the biped at
            // the speed the head is actually moving, so the body leaves and arrives WITH the head
            // instead of a quarter-second behind it. The offset term then only mops up.
            static float s_hp_px = 0.0f, s_hp_pz = 0.0f; static bool s_hpv_have = false;
            static float s_vh_x = 0.0f, s_vh_z = 0.0f;
            if (dt > 0.0f && s_hpv_have) {
                const float ivx = (hp.x - s_hp_px) / dt, ivz = (hp.z - s_hp_pz) / dt;
                const float av = clampf(dt / 0.05f, 0.0f, 1.0f);
                if (std::fabs(ivx) < 6.0f && std::fabs(ivz) < 6.0f) { s_vh_x += (ivx - s_vh_x) * av; s_vh_z += (ivz - s_vh_z) * av; }
            }
            s_hp_px = hp.x; s_hp_pz = hp.z; s_hpv_have = true;
            // Hysteresis on the measured offset. While the third-person body is shown (tpbody, dev only) the walk
            // starts later, at tpbodyroomstart, so leaning to look at your own legs does not walk them, and eases in
            // over tpbodyroomease seconds; it still runs until the offset is back inside the dead zone.
            static float s_rs_engaged_s = 0.0f;
            const bool rs_tp = g_cfg.tp_body != 0 && ::halo::tpbody_pose_live();
            const float rs_start = (rs_tp && g_cfg.tp_body_room_start > g_cfg.roomscale_dead) ? g_cfg.tp_body_room_start
                                                                                               : g_cfg.roomscale_dead;
            if (!s_rs_engaged && rlat > rs_start) { s_rs_engaged = true; s_rs_engaged_s = 0.0f; }
            if (s_rs_engaged && rlat < 0.8f * g_cfg.roomscale_dead) { s_rs_engaged = false; s_rs_pulse_left = 0; }
            if (s_rs_engaged && dt > 0.0f) s_rs_engaged_s += dt;
            float rs_ease = 1.0f;
            if (rs_tp && g_cfg.tp_body_room_ease > 1.0e-3f) {
                const float e = clampf(s_rs_engaged_s / g_cfg.tp_body_room_ease, 0.0f, 1.0f);
                rs_ease = e * e * (3.0f - 2.0f * e);
            }
            bool rs_cmd = false;
            float cmd_lx = 0.0f, cmd_ly = 0.0f;
            // Desired room-space velocity = gain x predicted offset + ff x head velocity.
            const float cvx = (pdx * g_cfg.roomscale_gain + s_vh_x * g_cfg.roomscale_ff) * rs_ease;
            const float cvz = (pdz * g_cfg.roomscale_gain + s_vh_z * g_cfg.roomscale_ff) * rs_ease;
            const float cvm = std::sqrt(cvx * cvx + cvz * cvz);
            if (rs_thrown) { s_rs_engaged = false; s_rs_cmd_mag = 0.0f; s_rs_pulse_left = 0; }
            if (rs_ok && !rs_thrown && s_rs_engaged && cvm > 1.0e-4f) {
                double cp_ = 0.0, cy_ = 0.0;
                if (read_control_rotation(&cp_, &cy_, nullptr)) {
                    // Command direction in ROOM space (unit) and magnitude from the desired velocity.
                    const float ux_r = cvx / cvm, uz_r = cvz / cvm;
                    float ux_r_f = ux_r, uz_r_f = uz_r;
                    // cvm is a ROOM speed (room-metre offset x gain, plus the head's room velocity);
                    // the stick/throttle map takes the WORLD eye speed it produces.
                    const float v_want = cvm * ws;
                    float mag = rs_stick_for(v_want);
                    if (mag > 1.0f) mag = 1.0f;
                    // DUTY-CYCLE BELOW THE GAME'S MINIMUM SPEED. The stick has no slow walk:
                    // nothing below ~0.33, and the floor already moves the eye at ~0.5 m/s, so
                    // creeping physically came out as 4-8 cm hops once a second -- "it snaps in
                    // increments". Below the floor, pulse the floor command a fraction of ticks
                    // equal to wanted/floor speed (accumulator, so the fraction is exact); block
                    // pulses, because a single 8 ms pulse does not move the character over its
                    // inertia while a 25 ms one does.
                    bool pulse_on = true;
                    if (!rs_thr && mag < g_cfg.roomscale_min) {
                        const float v_floor = rs_speed_of(g_cfg.roomscale_min);
                        const float duty = (v_floor > 1.0e-4f) ? clampf(v_want / v_floor, 0.0f, 1.0f) : 1.0f;
                        const int kBlock = (g_cfg.roomscale_pulse < 1) ? 1 : g_cfg.roomscale_pulse;
                        static float s_duty_acc = 0.0f;
                        if (s_rs_pulse_left > 0) { --s_rs_pulse_left; pulse_on = true; }
                        else {
                            s_duty_acc += duty * kBlock;
                            if (s_duty_acc >= (float)kBlock) { s_duty_acc -= (float)kBlock; s_rs_pulse_left = kBlock - 1; pulse_on = true; }
                            else pulse_on = false;
                        }
                        mag = g_cfg.roomscale_min;
                    }
                    // Low-pass the direction/magnitude (~40 ms) so one noisy tick cannot flip it.
                    {
                        static float s_fx = 0.0f, s_fz = 0.0f; static bool s_have_f = false;
                        const float af = (dt > 0.0f) ? clampf(dt / 0.04f, 0.0f, 1.0f) : 1.0f;
                        const float tx = ux_r * mag, tz = uz_r * mag;
                        if (!s_have_f || s_rs_cmd_mag <= 0.0f) { s_fx = tx; s_fz = tz; s_have_f = true; }
                        else { s_fx += (tx - s_fx) * af; s_fz += (tz - s_fz) * af; }
                        const float fm = std::sqrt(s_fx * s_fx + s_fz * s_fz);
                        if (fm > 1.0e-4f) { mag = (fm > 1.0f) ? 1.0f : fm; ux_r_f = s_fx / fm; uz_r_f = s_fz / fm; }
                        else { ux_r_f = ux_r; uz_r_f = uz_r; }
                    }
                    // Room (x right, z back) -> UEVR's recenter turn -> UE room (x fwd = -z, y right = x) -> world by
                    // view yaw -> aim frame. Without the turn the body walks off at the recentered angle to the head.
                    const float vy2 = halo::g_view_base_yaw.load() * DEG2RAD;
                    const Vec3 ud = room_turned(Vec3{ux_r_f, 0.0f, uz_r_f});
                    const float ux = -ud.z, uy = ud.x;
                    const float wx = ux * std::cos(vy2) - uy * std::sin(vy2);
                    const float wy = ux * std::sin(vy2) + uy * std::cos(vy2);
                    const float ay2 = (float)cy_ * DEG2RAD;
                    const float sf = wx * std::cos(ay2) + wy * std::sin(ay2);
                    const float sr = -wx * std::sin(ay2) + wy * std::cos(ay2);
                    if (!pulse_on) mag = 0.0f;
                    cmd_lx = sr * mag; cmd_ly = sf * mag;
                    if (rs_thr) {
                        // AIM-FRAME command (fwd, right) -- final; a body-forward basis was off by
                        // the torso twist and flipped 180 in the biped's turn state, and the
                        // game's own +0x1D4 basis fed back (the biped rotates it while moving, the
                        // re-projection chased it, and the probe walked in curves). The aim is the
                        // one external, stable reference and matches the consumer everywhere
                        // except near the ~80 deg torso-twist clamp, the accepted residual.
                        halo::g_rs_thr_fwd.store(cmd_ly, std::memory_order_relaxed);
                        halo::g_rs_thr_right.store(cmd_lx, std::memory_order_relaxed);
                    } else {
                        g_rs_lx.store(cmd_lx, std::memory_order_relaxed);
                        g_rs_ly.store(cmd_ly, std::memory_order_relaxed);
                    }
                    s_rs_cmd_dir_x = ux_r_f; s_rs_cmd_dir_z = uz_r_f; s_rs_cmd_mag = mag;
                    // Book the travel this tick's command will produce (lands after roomscale_lat),
                    // in ROOM metres: it is subtracted from the room-metre head offset (pdx/pdz).
                    if (dt > 0.0f && s_rs_ring_n < kRsRing) {
                        const float tr = rs_speed_of(mag) / ws * dt;
                        s_rs_ring_x[s_rs_ring_n] = ux_r_f * tr; s_rs_ring_z[s_rs_ring_n] = uz_r_f * tr; s_rs_ring_t[s_rs_ring_n] = now_s; ++s_rs_ring_n;
                    }
                    rs_cmd = true;
                }
            }
            if (!rs_cmd) {
                g_rs_lx.store(0.0f, std::memory_order_relaxed); g_rs_ly.store(0.0f, std::memory_order_relaxed);
                halo::g_rs_thr_fwd.store(0.0f, std::memory_order_relaxed); halo::g_rs_thr_right.store(0.0f, std::memory_order_relaxed);
                s_rs_cmd_mag = 0.0f;
            }
            // Only ONE delivery path is armed: the unit write in throttle mode, else the stick.
            // The throttle write also yields to the player's own stick (checked on the sim thread
            // from g_pad_user_mag), so a deliberate push is still locomotion.
            g_rs_active.store(rs_cmd && !rs_thr, std::memory_order_relaxed);
            halo::g_rs_thr_active.store(rs_cmd && rs_thr, std::memory_order_relaxed);
            g_rs_cmd_ms.store(rs_now_ms(), std::memory_order_relaxed);
            {
                const float ae = (dt > 0.0f) ? clampf(dt / 0.15f, 0.0f, 1.0f) : 1.0f;
                const float v_now = rs_speed_of(s_rs_cmd_mag);
                s_rs_vavg += (v_now - s_rs_vavg) * ae;
                if (!rs_cmd && s_rs_vavg < 1.0e-3f) s_rs_vavg = 0.0f;
            }
            if (g_cfg.roomscale_log && rs_ok) {
                // Every tick while engaged or a command was standing, else 1 in 64.
                static uint32_t s_rs_log = 0; static int s_rs_tail = 0;
                if (rs_cmd || rs_drove) s_rs_tail = 30; else if (s_rs_tail > 0) --s_rs_tail;
                if (s_rs_tail > 0 || (s_rs_log++ % 64u) == 0u) {
                    API::get()->log_info("[Halo-CampE-UEVR] ROOMSCALE dt=%.1fms off=(%.3f %.3f)|%.3f| pred=(%.3f %.3f) infl=(%.3f %.3f) "
                                         "cmd=(lx %.2f ly %.2f)mag%.2f eng=%d drove=%d eyeD_room=(%.3f %.3f) exp=%.3f credit=%.3f "
                                         "origin=(%.3f %.3f %.3f) userstick=%.2f inj=%u hp=(%.3f %.3f) vh=(%.3f %.3f)",
                                         dt * 1000.0f, rdx, rdz, rlat, pdx, pdz, fl_x, fl_z, cmd_lx, cmd_ly, s_rs_cmd_mag,
                                         (int)s_rs_engaged, (int)rs_drove, eye_room_x, eye_room_z, expected, credit,
                                         nx, ny, nz, g_rs_user_stick.load(), inj_now, hp.x, hp.z, s_vh_x, s_vh_z);
                }
            }

            rc_tick_report();

            // With roomscale off the walk above left nx/nz untouched, so the offset below would be
            // exactly the author's: his lateral leash runs instead, as written.
            if (!g_cfg.roomscale) return false;

            // ---- THE LEASH. With roomscale on, the lateral radius is roomscale_leash (the
            // offset has to be allowed to exist for the walk to happen); otherwise the configured
            // one.
            const float leash_lat = g_cfg.roomscale ? g_cfg.roomscale_leash : g_cfg.hmd_leash_lat;
            if (g_cfg.hmd_leash && rlat > leash_lat && rlat > 1e-4f) {
                // Absorb only the EXCESS, so the player keeps the full radius of free movement
                // rather than being dragged to the centre.
                const float kl = (rlat - leash_lat) / rlat;
                nx += rdx * kl; nz += rdz * kl; moved = true;
            }
            return true;
}

void roomscale_xinput_before_brake(_XINPUT_STATE* state) {
    CFG_HOOK_READ;   // off the game thread: see core/config/CfgRead.hpp
    // Plugin.cpp's own state, through the bridge: the same objects under the same names.
    const auto& g_dpad_shift_active = *host::g_plugin_state.dpad_shift_active;
    const auto& g_in_menu           = *host::g_plugin_state.in_menu;
    const auto& g_stick_mode        = *host::g_plugin_state.stick_mode;
    const auto  to_raw              = host::g_plugin_state.to_raw;

        // ---- ROOMSCALE INJECTION (Config::roomscale). The game tick published a left-stick
        // vector in the movement frame; deliver it whenever the player's own stick is idle.
        // Never in stick mode, menus or d-pad shift -- the same gates as the movement rotation
        // above -- and never over a pushed stick: a deliberate push is locomotion, the head
        // offset waits.
        {
            const float ulx = (float)state->Gamepad.sThumbLX / 32767.0f;
            const float uly = (float)state->Gamepad.sThumbLY / 32767.0f;
            const float um = std::sqrt(ulx * ulx + uly * uly);
            g_rs_user_stick.store(um, std::memory_order_relaxed);
            halo::g_pad_user_mag.store(um, std::memory_order_relaxed);
            // For the view recenter: "moving with the stick" is the push roomscale yields to, while
            // the stick is walking at all (not the d-pad shift, a menu or stick mode); and the jump
            // bit as the game will be fed it (this slot is after the remapping). Stamped, so a pad
            // nobody polls is not a held stick.
            g_rc_stick_held.store(um >= g_cfg.roomscale_stick && !g_dpad_shift_active.load()
                                  && !g_in_menu.load() && !g_stick_mode.load(), std::memory_order_relaxed);
            g_rc_jump_held.store((state->Gamepad.wButtons & (WORD)g_cfg.roomscale_recenter_jump_mask) != 0,
                                 std::memory_order_relaxed);
            g_rc_input_ms.store(rs_now_ms(), std::memory_order_relaxed);
        }
        if (g_cfg.roomscale && g_rs_active.load(std::memory_order_relaxed)
            && !g_dpad_shift_active.load() && !g_in_menu.load() && !g_stick_mode.load()
            && rs_cmd_fresh()) {
            const float ulx = (float)state->Gamepad.sThumbLX / 32767.0f;
            const float uly = (float)state->Gamepad.sThumbLY / 32767.0f;
            if (std::sqrt(ulx * ulx + uly * uly) < g_cfg.roomscale_stick) {
                const float rlx = g_rs_lx.load(std::memory_order_relaxed);
                const float rly = g_rs_ly.load(std::memory_order_relaxed);
                state->Gamepad.sThumbLX = to_raw(clampf(rlx, -1.0f, 1.0f));
                state->Gamepad.sThumbLY = to_raw(clampf(rly, -1.0f, 1.0f));
                state->dwPacketNumber++;
                g_rs_injected.fetch_add(1);
            }
        }

        // THE THROTTLE GUARD'S REFERENCE: the left stick exactly as the game receives it -- after the
        // movement rotation (Plugin.cpp, before this slot), the d-pad shift and the injection just
        // above. Nothing touches the left stick on foot after this slot (the vehicle brake below it
        // is stick mode only). In menus, stick mode and the d-pad shift the stick is not walking.
        rs_thr_guard_publish_stick((float)state->Gamepad.sThumbLX / 32767.0f,
                                   (float)state->Gamepad.sThumbLY / 32767.0f,
                                   !g_in_menu.load() && !g_stick_mode.load() && !g_dpad_shift_active.load());
}

void roomscale_sim_unit_state_end(uintptr_t obj) {
    CFG_HOOK_READ;   // off the game thread: see core/config/CfgRead.hpp
    // ROOMSCALE THROTTLE, MODE 3: write the UNIT's own throttle vectors (found by BLAMUNIT-DUMP:
    // +0x250 fwd/+0x254 left, second copy at +0x25C/+0x260) from this sim-side path, so the
    // value sits there whenever the biped reads it. THE ONE THAT MOVES THE BIPED: eye speed =
    // 6.65 m/s x throttle, linear from 0.02 up, no floor -- modes that wrote the control record
    // survived but moved nothing (consumed before the write landed). Yields to the player's own
    // stick and to stick mode, same gates as the pad path.
    //
    // THE OFFSETS WERE MEASURED ON ONE BINARY, so nothing is written through them until the throttle
    // guard has proven them on this one (features/roomscale/ThrottleGuard). It samples FIRST, before
    // anything below could write, and while it is unverified roomscale is on the stick, so nothing
    // here writes at all. rs_thr_guard_allows_write() is checked again below as well as on the game
    // tick: a reload that changes the offsets must stop the very next write, not the next tick's.
    // The probe (roomscalethrprobe) writes regardless -- it is the dev experiment the offsets were
    // found with, and nobody runs it by accident.
    rs_thr_guard_sample(obj);
    const bool thr_probe = g_cfg.roomscale && (g_cfg.roomscale_thr_probe != 0)
                        && !g_stick_mode_active.load(std::memory_order_relaxed)
                        && g_pad_user_mag.load(std::memory_order_relaxed) < g_cfg.roomscale_stick;
    // g_cfg.roomscale here too, as the stick path has it: the flag below is only cleared by the tick
    // that sets it, and with roomscale and auto height both switched off live that tick stops.
    if ((g_cfg.roomscale && g_cfg.roomscale_throttle == 3 && g_rs_thr_active.load(std::memory_order_relaxed)
         && !g_stick_mode_active.load(std::memory_order_relaxed)
         && g_pad_user_mag.load(std::memory_order_relaxed) < g_cfg.roomscale_stick
         && rs_thr_guard_allows_write() && rs_cmd_fresh()) || thr_probe) {
        const uintptr_t o1 = (uintptr_t)g_cfg.blam_unit_throttle_off;
        const uintptr_t o2 = (uintptr_t)g_cfg.blam_unit_throttle_off2;
        if (o1 != 0 && !IsBadWritePtr((void*)(obj + o1), 8)) {
            // Candidate BODY-FACING vectors, published for the probe log (game thread): the flat
            // direction pairs the unit dump showed. Whichever angle tracks move_world exactly is
            // the frame the throttle is consumed in. Read only while that log runs: these offsets
            // (+0x1D4, +0x1E0) are as unverified as the throttle's, and nothing else reads them.
            if (g_cfg.roomscale_thr_probe != 0 && !IsBadReadPtr((const void*)(obj + 0x1D4), 8)) {
                g_dbg_face[0].store(*(const float*)(obj + 0x1D4), std::memory_order_relaxed);
                g_dbg_face[1].store(*(const float*)(obj + 0x1D8), std::memory_order_relaxed);
                g_dbg_face[4].store(*(const float*)(obj + 0x1D4), std::memory_order_relaxed);
                g_dbg_face[5].store(*(const float*)(obj + 0x1D8), std::memory_order_relaxed);
            }
            if (g_cfg.roomscale_thr_probe != 0 && !IsBadReadPtr((const void*)(obj + 0x1E0), 8)) {
                g_dbg_face[2].store(*(const float*)(obj + 0x1E0), std::memory_order_relaxed);
                g_dbg_face[3].store(*(const float*)(obj + 0x1E4), std::memory_order_relaxed);
            }
            // AIM-FRAME command, kept as FINAL after two measured attempts to do better both
            // lost: a body-forward (+0x50) basis was off by the torso twist and flipped 180 in
            // the biped's turn state; the game's own +0x1D4 basis fed back -- the biped rotates
            // that vector while moving, the re-projection chased it, and the probe walked in
            // curves. g_rs_thr_fwd/right are (fwd, right) in the AIM frame.
            float f, l;
            if (thr_probe) { f = (float)g_cfg.roomscale_thr_probe / 100.0f; l = 0.0f; }
            else {
                f = g_rs_thr_fwd.load(std::memory_order_relaxed);
                const float r = g_rs_thr_right.load(std::memory_order_relaxed);
                l = (g_cfg.blam_throttle_ysign < 0) ? -r : r;
            }
            *(float*)(obj + o1) = f; *(float*)(obj + o1 + 4) = l;
            if (o2 != 0 && !IsBadWritePtr((void*)(obj + o2), 8)) { *(float*)(obj + o2) = f; *(float*)(obj + o2 + 4) = l; }
            g_rs_thr_written.fetch_add(1, std::memory_order_relaxed);
        }
    }
}

} // namespace

namespace {
bool roomscale_enabled() { CFG_HOOK_READ; return g_cfg.roomscale; }
}  // namespace

std::unique_lock<std::mutex> rs_standing_origin_lock() {
    return std::unique_lock<std::mutex>(g_rs_origin_mtx);
}

constinit const FeatureHooks kRoomscaleHooks{
    .key                    = "roomscale",
    .parse_key              = &roomscale_parse_key,
    .game_tick_before_leash = &roomscale_game_tick_before_leash,
    .leash_block_wanted     = &roomscale_leash_block_wanted,
    .leash_lateral          = &roomscale_leash_lateral,
    .xinput_before_brake    = &roomscale_xinput_before_brake,
    .sim_unit_state_end     = &roomscale_sim_unit_state_end,
    .render_frame           = &roomscale_render_frame,
    .enabled                    = &roomscale_enabled,
    .services                   = SVC_UNIT_STATE,
};

} // namespace halo
