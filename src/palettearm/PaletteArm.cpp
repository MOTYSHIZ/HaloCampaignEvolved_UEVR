#include "PaletteArm.hpp"

#include "ArmSolve.hpp"
#include "HandPoseJson.hpp"
#include "NodeDiscovery.hpp"
#include "NodeMap.hpp"
#include "PaletteHook.hpp"
#include "PaletteMath.hpp"
#include "PoseLibrary.hpp"      // frames of the game's own reloads a hold or a rack grip is chosen from
#include "TwoHand.hpp"
#include "features/hooks/PaletteArmHooks.hpp"
#include "features/tpbody/TpBody.hpp"   // tpbody_neck_pivot_active(): the shoulders hang off the neck

#include "../addrcascade/AddressCascade.hpp"
#include "../ArmDriver.hpp"
#include "../Config.hpp"
#include "../Holster.hpp"         // holster_emote_active(): the weapon put away, the aim hand free
#include "../DevTools.hpp"        // HALO_VR_DEV_ONLY: the dump must not exist in a player build
#include "../MotionAimControl.hpp"   // get_pose()
#include "../WeaponCalib.hpp"        // wpnfix: the per-weapon rigid delta and its capture latch
#include "../WeaponOffset.hpp"       // weapon_offset_current_class(): the watchdog's "possible"
#include "../TwoHandAim.hpp"
#include "../WeaponDrive.hpp"      // meshdrv: is the legacy container drive still on?         // the ONE two-hand owner -- this folder no longer keeps one

#include "uevr/API.hpp"

#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <new>
#include <string>

using uevr::API;

namespace halo {
namespace {

namespace pa = ::halo::palettearm;

// ---- FRAME CONVERSION --------------------------------------------------------------------------
//
// ⚠️ THE LEAST VERIFIED THING IN THIS FOLDER. OpenXR is Y-up / -Z-forward, metres. Blam is +Z-up,
// +X-forward, +Y-LEFT, and its unit is 3.048 m. The mapping below is elliotttate's, carried over
// verbatim because a hand-derived frame conversion is exactly the mistake this project has already
// paid for once (see the memory note on consulting reference implementations before deriving VR
// math). If the arms come out mirrored or rotated 90 degrees in a headset, START HERE -- do not
// start by adjusting the shoulder offsets, which is what a wrong frame looks like from the outside.

pa::Vec3 xr_to_blam(const pa::Vec3& v) { return {-v.z, -v.x, v.y}; }

// forward/left/up in OPENXR axes. XR forward is -Z and Blam "left" is XR -X, so this is where
// the axis roles are assigned; xr_to_blam below only relabels components.
pa::Mat3 xr_rotation_to_xr_basis(const pa::Quat& q) {
    return {pa::rotate(q, {0.0f, 0.0f, -1.0f}),
            pa::rotate(q, {-1.0f, 0.0f, 0.0f}),
            pa::rotate(q, {0.0f, 1.0f, 0.0f})};
}

// Relabel a whole basis from OpenXR axes into Blam axes.
//
// This is a proper rotation (the signed permutation (x,y,z) -> (-z,-x,y) has determinant +1),
// so it preserves cross products -- which is what makes it legitimate to run the two-hand blend
// in XR space and relabel the RESULT, rather than relabelling the inputs first. Blending then
// relabelling and relabelling then blending give the same answer.
pa::Mat3 blam_basis_from_xr_basis(const pa::Mat3& m) {
    return {xr_to_blam(m.forward), xr_to_blam(m.left), xr_to_blam(m.up)};
}

pa::Mat3 xr_rotation_to_blam_basis(const pa::Quat& q) {
    return blam_basis_from_xr_basis(xr_rotation_to_xr_basis(q));
}

// Our Math.hpp Vec3/Quat -> this folder's. Two frames, two types, one conversion point; see the
// note at the top of PaletteMath.hpp for why they are not the same type.
pa::Vec3 from_math(const ::halo::Vec3& v) { return {v.x, v.y, v.z}; }
pa::Quat from_math(const ::halo::Quat& q) { return {q.x, q.y, q.z, q.w}; }

// ---- STATE -------------------------------------------------------------------------------------

// NO TwoHandHold HERE. The hold moved to src\TwoHandAim.cpp when it was lifted out of this
// folder -- it is an aim feature and had no business working only under armdriver=2. This
// module now CONSUMES the swing that owner publishes, the same one the aim path and the
// rendered weapon use. If you are about to add a second TwoHandHold here, you want that one.
pa::ArmTuning    s_arm_tuning;
// The palette node treated as the CHEST for the chest route (-1 = off); see the comment above
// palettearm_parse_key() for the measurement that made it necessary.
int              s_pa_chest_node = -1;
// paaimlead -- see the top of drive_palette().
bool             s_aim_lead = true;    // DEFAULT ON since 2026-09-16: yaw S 0.16-0.26 vs 0.31-0.44 without it (round 3); pitch unchanged.
// WORLD SCALE (paworldscale, 2026-09-16). The hand offset off the head and the shoulder offsets are
// real-world METRES, and the world is rendered at UEVR's world scale: the UeRig route was calibrated
// to rig_scale = 131.2 UE cm per metre so the gun sits on the hand IN THE HEADSET. The palette route
// mapped metres at 100 cm/m -- the probe's HAND-CTRL readout put the rendered wrist exactly 8.3 cm
// (the wrist-behind-grip offset) from the controller at 100 cm/m and 18.7 cm from it at the rig
// scale: the rendered hand fell short of the real controller by ~24 %. 0 = rig_scale / 100.
float            s_pa_world_scale = 0.0f;

// WHICH INDEX IS WHICH BONE, resolved rather than remembered. Rung 1 derives the map from the
// palette the hook just handed us; rung 2 is elliotttate's measured table; rung 3 is arms stay
// stock. See NodeDiscovery.hpp and docs\PALETTEARM-NODEMAP.md.
//
// The resolver lives here, on the impure side, because it holds per-session state. It is touched
// only from inside the detour, on the game thread.
// Arm's reach for the weapon destination, in PALETTE units (1 unit = 3.048 m). 0.6 ~= 1.8 m, which
// no held weapon node legitimately exceeds; a looser bound only catches NaN-scale garbage and lets
// a tracking dropout through.
constexpr float kWeaponReachMax = 0.6f;

// ---- THE PER-WEAPON RIGID DELTA (wpnfix), AND ITS CAPTURE ---------------------------------------
//
// WHAT IS MISSING WITHOUT IT. The carry below puts the weapon's AUTHORED marker node onto the aim
// controller, so the gun sits where the artist said it meets the hand -- which is right for the
// weapon they authored that marker on, and only approximately right for the next one. The only
// adjustment that existed was pa_wpn_yaw/pitch/roll, ONE trim for every weapon. A pistol and a
// rocket launcher do not share a grip, so that global trim can be correct for at most one of them.
//
// THE FRAME, and it is the question worth being precise about. The delta is rigid in the AIM
// CONTROLLER's own frame, applied immediately after the global trim:
//
//     desired = root o gap o [ LOCK o wctrl o TRIM o Wrot ]        (orientation)
//     hand    = root o gap o [ (grip - hmd) + (wctrl o TRIM) * Wpos ]      (position)
//
// so `Wrot` right-multiplies for the same reason the global trim does -- a fixed wrist angle at any
// orientation -- and `Wpos` is carried by the trimmed basis, which is what makes the pair a rigid
// attachment rather than two independent knobs. Everything inside the square brackets is STAGE
// frame (the recenter-composed room frame); the lift and the root map that into palette space and
// are not part of the delta.
//
// LOCK is the barrel lock (Config.hpp pa_barrel_lock, DEFAULT OFF), and its position in that line
// is the whole of how the two features relate: it is a LEFT-multiply applied AFTER both trims, so
// it can only remove what they left over. `Wrot` therefore keeps the meaning it has always had --
// what puts the barrel on the aim ray -- and no stored halo_vr_weapons.cfg value changes when the
// lock is switched on. It is deliberately UPSTREAM of the s_wcarry publish below so the capture
// solves against the pose actually on screen; see the block at the apply site for what happens
// otherwise (blindcowboy24 measured it: 7.6 -> 23.8 degrees in a single hold).
//
// blindcowboy24's PR #1 stores the same per-weapon idea in the same shape, but in UE axes and with
// his lock applied BEFORE the trim, which makes his `wr` a purely visual trim off the ray where
// ours is not. The two files' numbers are still not interchangeable; see Config.hpp's WeaponFix
// and the wpnfixver stamp.
struct WeaponCarry {
    pa::Mat3 basis{};    // wctrl * global trim * per-weapon rotation, STAGE frame
    pa::Vec3 offset{};   // (aim grip - hmd) + the per-weapon translation, Blam units, STAGE frame
};

// Published by the DRIVE, read by the game tick's capture edges. ALWAYS THE LIVE VALUE, published
// before the freeze substitution below -- a latch that fed on the frozen output would compose the
// capture onto itself and every hold would solve to zero.
//
// Plain values behind an atomic flag, the same shape as TrackingSnapshot above and for the same
// reason: a torn read is one frame of wobble, and every consumer re-checks valid_basis anyway.
WeaponCarry       s_wcarry{};
std::atomic<bool> s_wcarry_valid{false};

// Published by the GAME TICK, read by the drive.
pa::Mat3          s_wfix_rot{};                 // identity while s_wfix_have is false
pa::Vec3          s_wfix_pos{};                 // BLAM UNITS here; the file stores metres
std::atomic<bool> s_wfix_have{false};
WeaponCarry       s_wfreeze{};                  // the stage-frame pose latched at key-down
std::atomic<bool> s_wfreeze_active{false};

// ---- THE SUPPORT HAND'S OWN RIGID FIX, and its capture. -----------------------------------------
//
// SAME MECHANISM AS THE WEAPON FIX ABOVE, deliberately down to the variable names: freeze a
// stage-frame pose, let the player bring their real hand onto it, and difference the two in the
// live pose's own frame. Everything the weapon-fix note argues for -- why the freeze is in the
// STAGE frame and not camera space, why the live carry must be published before the substitution,
// why the solve is exact -- applies here word for word, because it is the same two lines of algebra
// over the same kind of pair. Read that note; this one only records what is DIFFERENT.
//
// WHAT IS DIFFERENT: there is no marker node and no authored attachment in the chain. The support
// hand is free-tracked -- its wrist target is built straight from its controller -- so the pair
// being frozen IS the controller pose, and the trim it solves for is the fixed offset between the
// player's real hand and the grip pose their runtime reports for it. That is a property of a person
// and their controller, which is exactly why nothing is shipped for it (Config.hpp, hand_fix_q).
//
// SUPPORT HAND ONLY. The aim hand is not a candidate: the arm IKs to that controller precisely
// BECAUSE the weapon is calibrated to it (see the note above the HandPlan table), so a second rigid
// trim there would move the hand off the gun it was fitted to and fight the pose calibration.
pa::Mat3          s_hfix_rot{};                 // identity while s_hfix_have is false
pa::Vec3          s_hfix_pos{};                 // BLAM UNITS here; the file stores metres
std::atomic<bool> s_hfix_have{false};
WeaponCarry       s_hcarry{};                   // the LIVE support-hand stage pose, published
std::atomic<bool> s_hcarry_valid{false};
WeaponCarry       s_hfreeze{};                  // latched when the gesture arms
std::atomic<bool> s_hfreeze_active{false};

std::atomic<bool>  s_wpn_driven{false};
std::atomic<float> s_dbg_wpn_reach{0.0f};
// HOW FAR OFF THE AIM RAY THE RENDERED BARREL WAS BEFORE THE LOCK TOUCHED IT, degrees, and the
// strength the fade actually applied. This is the ONLY number that can falsify the barrel lock's
// one assumption (Config.hpp pa_barrel_lock: that the game's stock pose points the gun down the
// camera forward). If the assumption holds, `off` sits near zero at rest with the trims calibrated,
// grows on a flick, and returns; a large CONSTANT `off` means the assumption is wrong on this build
// and the lock is aligning the wrong axis. Published even when the lock is OFF, so the residual can
// be read before anyone enables it. Dev-only: it answers a question rather than playing the game.
std::atomic<float> s_dbg_barrel_off{0.0f};
std::atomic<float> s_dbg_barrel_str{0.0f};
std::atomic<float> s_dbg_sh_x{0.0f}, s_dbg_sh_y{0.0f}, s_dbg_sh_z{0.0f};
std::atomic<float> s_dbg_yaw_hands{0.0f}, s_dbg_yaw_head{0.0f};
std::atomic<float> s_dbg_wpn_x{0.0f}, s_dbg_wpn_y{0.0f}, s_dbg_wpn_z{0.0f};
// SUPPORT arm, so a right-hand-to-left-arm coupling is visible instead of inferred.
std::atomic<float> s_dbg_sup_x{0.0f}, s_dbg_sup_y{0.0f}, s_dbg_sup_z{0.0f};
std::atomic<float> s_dbg_supsh_x{0.0f}, s_dbg_supsh_y{0.0f}, s_dbg_supsh_z{0.0f};
// SUPPORT WRIST IN THE TORSO FRAME, relative to its own shoulder. The aim-independence test.
// sup= is camera-local, so it MUST swing when the camera yaws even for a perfectly body-fixed
// hand -- de-rotating it by the camera yaw is circular, because that yaw is the suspect quantity.
// torso_basis is built from the head and the hand POSITIONS with the lock gap removed, so it does
// not turn with the aim. If suptf is constant while the aim hand pitches, the support arm has no
// aim dependency; if it moves, there is a leak and the number says how big.
std::atomic<float> s_dbg_suptf_x{0.0f}, s_dbg_suptf_y{0.0f}, s_dbg_suptf_z{0.0f};
// The GAME own authored support hand, torso frame, captured BEFORE we touch the arm.
// If the game pitches its first-person rig by the aim pitch, this rotates while the players view
// does not -- the palette is camera-local and VR decouples camera pitch. That is exactly "the left
// arm moves when I pitch but not when I yaw or roll": yaw turns rig and camera together, and there
// is no aim roll. arm_gap corrects YAW ONLY, so nothing downstream removes a pitch.
std::atomic<float> s_dbg_stockL_x{0.0f}, s_dbg_stockL_y{0.0f}, s_dbg_stockL_z{0.0f};
// THE FINAL LEFT HAND IN THE WEAPON OWN FRAME, plus the two-hand blend that explains it.
// Constant => the hand is glued to the gun (what two-handing should look like). Varying with the
// aim hand => the gun pitches away from a hand that stayed behind, which is what the player sees.
std::atomic<float> s_dbg_handgun_x{0.0f}, s_dbg_handgun_y{0.0f}, s_dbg_handgun_z{0.0f};
std::atomic<float> s_dbg_blend{0.0f};
// WHAT ACTUALLY GETS DRAWN. Every earlier number was the TARGET, captured before IK; suptf is
// provably flat under a 107-deg pitch sweep, so if the arm still moves the gap is between the ask
// and the result. gotL/elbL are the FINAL wrist and elbow, torso frame, relative to the shoulder --
// directly comparable to suptf. missL is the support arm reach shortfall, which was only ever
// recorded for the aim arm.
std::atomic<float> s_dbg_gotL_x{0.0f}, s_dbg_gotL_y{0.0f}, s_dbg_gotL_z{0.0f};
std::atomic<float> s_dbg_elbL_x{0.0f}, s_dbg_elbL_y{0.0f}, s_dbg_elbL_z{0.0f};
std::atomic<float> s_dbg_missL{0.0f};

#if HALO_VR_DEV
// ---- PER-FRAME JITTER. Every other diagnostic here samples once per perf window (~1.5 s), which
// cannot see a 40-90 Hz vibration at all -- it samples one arbitrary frame out of a hundred. These
// accumulate frame-to-frame deltas at HOOK rate and report mean/max per window, which is the only
// way to say WHERE the jitter enters: if the elbow moves far more than the wrist, it is the IK pole
// (the pole hint comes from the game ANIMATED stock pose); if the raw controller already moves that
// much, it is tracking noise and not ours; if the gap angle moves, it is our own compensation.
struct JitterAcc {
    pa::Vec3 prev{};
    bool     have = false;
    float    sum = 0.0f, peak = 0.0f;
    unsigned n = 0;
    void feed(const pa::Vec3& v) {
        if (have) { const float d = pa::length(v - prev); sum += d; if (d > peak) peak = d; ++n; }
        prev = v; have = true;
    }
    float mean_cm() const { return n ? (sum / (float)n) * pa::kMetresPerBlamUnit * 100.0f : 0.0f; }
    float peak_cm() const { return peak * pa::kMetresPerBlamUnit * 100.0f; }
    void  reset() { sum = 0.0f; peak = 0.0f; n = 0; }
};
struct ScalarJitter {
    float prev = 0.0f; bool have = false; float sum = 0.0f, peak = 0.0f; unsigned n = 0;
    void feed(float v) {
        if (have) { const float d = std::fabs(v - prev); sum += d; if (d > peak) peak = d; ++n; }
        prev = v; have = true;
    }
    float mean() const { return n ? sum / (float)n : 0.0f; }
    void  reset() { sum = 0.0f; peak = 0.0f; n = 0; }
};
JitterAcc    s_j_tgt, s_j_wrist, s_j_elbow, s_j_ctrl;
// FRAME-INVARIANT ARM SHAPE. Everything above is a PALETTE position, i.e. CAMERA-LOCAL, and the
// camera moves -- it pitches with the aim and shakes with the frame pacing. Those numbers therefore
// conflate camera motion with bone motion in BOTH directions: a still bone can read noisy and a
// jittering bone can read clean. (Same trap that hid the aim-pitch bug earlier today.)
//
// These three describe the arm SHAPE and are unchanged by any rigid transform of the whole arm, so
// the camera cancels exactly:
//   bend   - the elbow joint angle, degrees
//   perp   - how far the elbow sits off the shoulder-to-wrist line, cm
//   swivel - the elbow azimuth about that line, measured against the aim-free torso up axis, degrees
// If these are steady the arm is internally rigid and any wobble is whole-arm. If they jitter, the
// IK solution itself is unstable and that IS the reported jitter.
ScalarJitter s_j_bend, s_j_perp, s_j_swivel;
// THE HAND ITSELF, in the aim-free torso frame. The shape measures above describe the ARM; with a
// hands-only mode on the table the hand is the entire feedback channel, and its ORIENTATION was
// never measured at all. desired_wrist is built from the controller rotation lifted by arm_gap, so
// an imperfect lift shows up here as the hand rotating with the aim -- invisible to a position-only
// diagnostic, and invisible again to anything expressed in camera space.
struct BasisJitter {
    pa::Mat3 prev{};
    bool     have = false;
    float    sum = 0.0f, peak = 0.0f;
    unsigned n = 0;
    void feed(const pa::Mat3& m) {
        if (have) {
            // Angle of the rotation carrying the previous orientation onto this one.
            const pa::Mat3 rel = pa::multiply(m, pa::transpose(prev));
            const float tr = rel.forward.x + rel.left.y + rel.up.z;
            float c = (tr - 1.0f) * 0.5f;
            c = (c < -1.0f) ? -1.0f : ((c > 1.0f) ? 1.0f : c);
            const float d = std::acos(c) * 57.29577951f;
            sum += d; if (d > peak) peak = d; ++n;
        }
        prev = m; have = true;
    }
    float mean() const { return n ? sum / (float)n : 0.0f; }
    void  reset() { sum = 0.0f; peak = 0.0f; n = 0; }
};
// BONE LENGTHS and SKELETON IDENTITY. bend swings 75 deg in one frame with the controller static,
// and bend follows from the law of cosines over the bone lengths and the target distance -- all read
// from the CURRENT palette every call. If the hook fires for more than one skeleton and we drive
// whichever arrives with a single arm map, consecutive frames describe DIFFERENT rigs and the solve
// legitimately lands somewhere else each time. Bone lengths are pure scalars: invariant to every
// frame question that has misled this investigation, so if they move, the input changed.
ScalarJitter s_j_upper, s_j_lower;
std::int32_t s_tag_last = 0;
bool         s_tag_have = false;
unsigned     s_tag_switches = 0;
std::int32_t s_tag_a = 0, s_tag_b = 0;
// FROZEN-POSE DETECTOR. A hand resting on a knee and a snapshot that has stopped updating BOTH read
// as ~0 cm of motion -- magnitude cannot tell them apart, and mistaking one for the other is how the
// arms-stop-tracking report was nearly mis-diagnosed. Real tracking always jitters in the low bits,
// so BIT-IDENTICAL consecutive poses are the discriminator: a resting hand gives runs of 1-2, a
// frozen source gives runs of hundreds.
float    s_frz_x = 0.0f, s_frz_y = 0.0f, s_frz_z = 0.0f;
bool     s_frz_have = false;
unsigned s_frz_run = 0, s_frz_worst = 0;
JitterAcc    s_j_handpos;
BasisJitter  s_j_handrot;
ScalarJitter s_j_gap, s_j_view;
char s_status_jitter[512] = "palettearm jitter: (none)";
// BAIL-OUT CENSUS for the SUPPORT arm. Every one of these leaves the arm at the GAME stock pose
// for that frame, so an intermittent bail flickers the arm between our pose and the animation --
// and because our solve seeds its pole from the CURRENT palette, the frame after a bail starts from
// a different pose and can settle somewhere else entirely. The jitter accumulators only feed on
// SUCCESS, so this is invisible to them: it shows up as a large delta between two good frames.
// 0 disabled  1 no support tracking  2 bad controller basis  3 convention settling
// 4 bad desired wrist  5 solve failed  6 shoulder anchor failed
unsigned s_bail[7] = {0, 0, 0, 0, 0, 0, 0};
unsigned s_posed = 0;
// Proof the hands-only collapse RAN, not merely that it is configured. A key that parses and a
// filter that fires are different facts, and this project has shipped the gap before.
unsigned s_hands_applied = 0;
#endif
std::atomic<bool>  s_dbg_wpn_ok{false};

pa::NodeMapResolver      s_node_map;
addrcascade::TierReporter s_map_reporter;

// ---- THE RESOLVED MAP IS CACHED PER SKELETON --------------------------------------------------
// A node map is a property of the SKELETON, not of the pose. Re-resolving it every frame meant
// re-validating it against a palette WE HAD ALREADY POSED -- the validator saw the two wrists flung
// an implausible distance apart, rejected its own map, and the arms fell back to stock; next frame
// the palette was stock again, so it re-acquired, posed, and rejected again.
//
// Measured live 2026-08-25: "node map" flipping between `hardcoded` and `none` while drive stage
// stayed DRIVING. In a headset that is arms that will not hold still.
//
// model_tag is the identity: a different skeleton is the only thing that can invalidate a map.
// WristConvention already takes this precaution one level down, sampling the stock wrist "BEFORE
// this arm is touched" -- this is the same rule applied to the map itself.
const pa::NodeMap* s_map_cached    = nullptr;

// ONE SOLVE, MIRRORED INTO BOTH CAPTURE BANKS (pabankmirror, default on). The hook drives the live
// slot and then each capture bank the renderer interpolates between. Re-solving per bank was not
// deterministic: the 25 percent stock-pose share of the elbow pole reads each bank's OWN stock
// pose, and the two banks hold different animation ticks, so the two interpolation endpoints
// disagreed at the elbow -- measured 2026-09-16 as the rendered elbow wobbling +/-2 cm every tick
// while the palette elbow (live slot) sat still and the stock arms with no driver did not wobble at
// all. The shoulder and wrist, which depend only on the tracking snapshot, did not wobble. So the
// live solve is captured here and the DRIVEN records are copied into each bank verbatim -- the
// same idea as pancreations' stereo cache: pose once, view twice. Stock nodes in the banks are left
// to interpolate as before. Invalidated at every live entry so a bank can never take a stale pose.
//
// ---- AND THAT IS WHY THE ARMS STEP (2026-09-20). ------------------------------------------------
//
// Writing ONE pose into BOTH interpolation endpoints makes the interpolator return a constant. It
// removed the blend's lag, and with it the blend itself: our nodes stopped moving at render rate
// and started moving at the builder's rate, which is a FIXED 60 Hz.
//
//   measured across four sessions, from the palettearm status line against PERF's tick figure:
//     engine tick 71.4 / 39.6 / 39.0 / 24.0 Hz   ->   builder 60.0 / 60.0 / 60.0 / 60.0 Hz
//
// So the builder is a Blam animation clock, not the frame. At a 90 Hz headset that is a 2:3 beat:
// the arm pose is new on two frames in three and the lag cycles 0 -> 8.3 -> 16.7 ms at 30 Hz. A
// steady lag reads as lag; a cycling one reads as JITTER, which is what the user reported while
// moving in 6DOF -- the eye carries their room displacement every frame, the arms carry it 60 times
// a second. Nothing corrects it in between: the render-rate host in Plugin.cpp's
// on_pre_calculate_stereo_view_offset explicitly no-ops while palettearm_weapon_owns().
//
// The fix is to give the blend two endpoints that differ, so it has something real to interpolate.
// pabankmirror selects how they are filled -- see bank_endpoint_for() for the modes. The elbow
// wobble above is NOT reintroduced by this: both endpoints still come from the LIVE solve, so
// neither reads a bank's own stock pose. Only WHICH live solve differs.
int            s_bank_mirror     = 1;      // 0 off, 1 both banks = now, 2-5 two endpoints
bool           s_mirror_valid    = false;
std::int32_t   s_mirror_tag      = 0;
std::uint32_t  s_mirror_count    = 0;
std::uint32_t  s_mirror_n        = 0;
std::uint8_t   s_mirror_idx[pa::kMaxPaletteNodes];
pa::BlamMatrix4x3 s_mirror_rec[pa::kMaxPaletteNodes];

// THE PREVIOUS TICK'S SOLVE, the older of the two endpoints. Rolled down from s_mirror_rec at the
// top of every live entry, so a live call that BAILS leaves no previous record and the next frame
// falls back to mode 1 rather than interpolating across a gap of unknown length.
bool           s_mirror_prev_valid = false;
std::int32_t   s_mirror_prev_tag   = 0;
std::uint32_t  s_mirror_prev_count = 0;
bool           s_mirror_prev_has[pa::kMaxPaletteNodes] = {};
pa::BlamMatrix4x3 s_mirror_prev_rec[pa::kMaxPaletteNodes];

// A step bigger than either of these is not motion, it is a discontinuity -- a weapon swap, a
// respawn, a hitch, a bailed frame. 0.05 Blam units is ~15 cm in one 60 Hz tick (~9 m/s) and 25 deg
// is 1500 deg/s, both comfortably past a fast hand and well short of a teleport. Over the clamp the
// node keeps its un-extrapolated pose: one frame of ordinary lag, never a frame of arm across the
// room. A prediction is only ever as good as the step it copies.
constexpr float kExtrapMaxStepBlam = 0.05f;
constexpr float kExtrapMinCosAngle = 0.9063f;   // cos(25 deg)

// Extrapolate one node forward by one builder tick -- apply the step it just took, once more.
//
// This is what turns two endpoints from an INTERPOLATION into a late-latch. Interpolating (prev,
// now) is smooth but sits up to a tick behind the hand, which is precisely the lag the two-bank
// write was added to remove; extrapolating (now, now+step) means the blend at alpha lands on
// now + alpha*step, i.e. the pose at the moment the frame is actually drawn. Same cost, no lag.
pa::BlamMatrix4x3 extrapolate_node(const pa::BlamMatrix4x3& prev, const pa::BlamMatrix4x3& cur) {
    const pa::Vec3 step{cur.position.x - prev.position.x,
                        cur.position.y - prev.position.y,
                        cur.position.z - prev.position.z};
    const float step2 = step.x * step.x + step.y * step.y + step.z * step.z;
    if (!std::isfinite(step2) || step2 > kExtrapMaxStepBlam * kExtrapMaxStepBlam) return cur;

    pa::BlamMatrix4x3 out = cur;
    out.position = cur.position + step;

    const pa::Mat3 bp = pa::orthonormal_basis(prev), bc = pa::orthonormal_basis(cur);
    if (!pa::valid_basis(bp) || !pa::valid_basis(bc)) return out;   // position half still stands

    // The delta in the node's OWN frame, applied again on top of `cur`. Mat3 holds the basis as
    // columns, so transpose() is the inverse of an orthonormal one and multiply() is a*b.
    const pa::Mat3 d = pa::multiply(pa::transpose(bp), bc);
    const float cos_angle = (d.forward.x + d.left.y + d.up.z - 1.0f) * 0.5f;
    if (!std::isfinite(cos_angle) || cos_angle < kExtrapMinCosAngle) return out;

    const pa::Mat3 b = pa::multiply(bc, d);
    if (!pa::valid_basis(b)) return out;
    out.forward = b.forward; out.left = b.left; out.up = b.up;
    return out;
}

// WHICH ENDPOINT THIS BANK GETS. Returns the record to write; `older` says whether this bank is the
// blend's older end, which is decided by the mode and by the context's live-bank byte.
//
// Modes, and why every one of them has a twin: nobody has yet watched context[0] alternate (the
// dev bank census this change adds is what will say). If it turns out to name the OTHER end, the
// even mode is wrong by exactly one frame and the odd mode is right -- the same coin-flip the
// patorsoframe 3/4 pair exists for, settled the same way, and the loser deleted afterwards.
//
//   0  no mirror at all: each bank re-solves itself. Known to wobble the elbow +/-2 cm (see above).
//   1  both banks = now. No blend lag, arms step at 60 Hz. The behaviour through v0.5.1.
//   2  interpolate: live bank = now, other = last tick. Smooth, up to one tick behind.
//   3  ...the same with the banks swapped.
//   4  extrapolate: live bank = now + step, other = now. Smooth AND no added lag. The intended end.
//   5  ...the same with the banks swapped.
//
// Anything that cannot be satisfied falls back to `now` in BOTH banks, i.e. mode 1: an unproven
// bank index, a missing previous record, a weapon change since it was taken. Falling back to the
// shipped behaviour is always safe; guessing an endpoint is not.
const pa::BlamMatrix4x3& bank_endpoint_for(const pa::PaletteAccess& access, std::uint8_t node,
                                           pa::BlamMatrix4x3* scratch) {
    const pa::BlamMatrix4x3& now = s_mirror_rec[node];
    if (s_bank_mirror < 2 || s_bank_mirror > 5 || !access.live_bank_valid) return now;
    if (!s_mirror_prev_valid || !s_mirror_prev_has[node]
        || s_mirror_prev_tag != access.model_tag
        || s_mirror_prev_count != access.node_count) {
        return now;
    }
    // Even modes put the NEWER endpoint on the bank the context named; odd modes swap them.
    const bool on_named = (access.bank_index == access.live_bank);
    const bool newer    = ((s_bank_mirror & 1) == 0) ? on_named : !on_named;

    if (s_bank_mirror <= 3) {                       // interpolate between last tick and now
        return newer ? now : s_mirror_prev_rec[node];
    }
    if (!newer) return now;                         // extrapolate: the older end IS now
    *scratch = extrapolate_node(s_mirror_prev_rec[node], now);
    return *scratch;
}
std::int32_t       s_map_key_tag   = -1;
std::uint32_t      s_map_key_nodes = 0;

// Written on the game thread each tick, read inside the detour (a different call, same thread in
// practice, but not guaranteed). Plain values, published as one struct under a seqlock-free
// double-buffer would be overkill here -- atomics on the few scalars that matter is enough,
// because a torn pose for one frame is a wobble, not a crash.
struct TrackingSnapshot {
    pa::Vec3 hmd_position{};
    pa::Quat hmd_rotation{};
    pa::Vec3 aim_grip_position{};
    pa::Quat aim_grip_rotation{};
    pa::Quat stage_rotation{};        // UEVR recenter offset: stage space -> the palette root
    pa::Vec3 aim_rotation_source{};   // unused placeholder to keep the struct one cache line
    pa::Quat aim_aim_rotation{};
    pa::Vec3 support_grip_position{};
    pa::Quat support_grip_rotation{};
    pa::Quat support_aim_rotation{};  // the support controller's POINTING pose, like the aim hand uses
    // THE STANDING ORIGIN -- the fixed room point UEVR measures roomscale from. The body hangs off
    // this, not off the head: see the body shift in drive_palette().
    pa::Vec3 standing_origin{};
    bool     origin_valid = false;
    bool     valid = false;
    bool     support_valid = false;
};

TrackingSnapshot s_tracking{};
std::atomic_bool s_tracking_ready{false};
bool capture_tracking_into(TrackingSnapshot& snap);   // defined with capture_tracking()

// From the first headset run (2026-09-16). All three are STICKY like the other palettearm keys.
//   pafreshpose  sample the poses INSIDE the drive instead of using the game tick's snapshot: the
//                builder runs ~1.1-1.4x per tick, so a tick-latched pose gave it uneven steps.
//   patgthead    0 = the hand targets live in the BODY-BASE frame (stage frame, no head yaw). The
//                hand offset is already a stage-frame vector; putting it through the head-facing
//                torso basis rotated it by the head yaw a second time -- "the IK hand targets yaw
//                with my head". 1 = the old behaviour.
//   pasupaim     1 = the support hand takes its ORIENTATION from its controller's aim (pointing)
//                pose, as the aim hand does; the grip pose is tilted against it, which is why the
//                left hand "does not feel proper like the right hand". 0 = grip pose (old).
// ---- THE UeRig WEAPON SOLUTION (see palettearm_note_rig_weapon). Written on the tick, read in the
// detour -- the same thread in practice; the seq guards the one case where it is not.
struct RigWeaponTarget {
    pa::Mat3 basis{};      // Blam axes, body frame: the rig's mesh rotation
    pa::Vec3 position{};   // Blam units, body frame, from the mesh origin: the weapon attach point
};
RigWeaponTarget            s_rigw{};
std::atomic<std::uint32_t> s_rigw_seq{0};       // odd while being written
std::atomic_bool           s_rigw_valid{false};
std::atomic<int>           s_rigw_age{1000};    // ticks since the last note; aged by palettearm_update
std::atomic_bool           s_rigw_used{false};  // the last live drive carried the gun this way
std::atomic_bool           s_rigw_frozen{false};// a calibration hold is pinning the gun (see the note)

// ---- THE AIM HAND'S RELATION TO ITS CONTROLLER, for the free support hand to mirror
// (pasupmirror; see Config.hpp). basis = the wrist in the controller's GRIP frame, offset = the
// wrist from the grip position in that frame (Blam units). Measured against the TICK's controller
// sample, because the rig target it is differenced with is a tick value -- a fresh pose here would
// put the two samples a few ms apart and the difference would shake with every fast rotation, which
// is precisely the right-hand-moves-the-left coupling this whole lane exists to remove.
//
// LATCHED ONLY WHEN IT HOLDS STILL. The relation is calibration x authored grip, constant while the
// weapon idles; recoil, reloads, melee and swaps all move the authored wrist, and none of that may
// reach the other hand. A new value has to repeat for half a second, then it is EASED in, so a
// weapon swap or a recalibration arrives as a drift rather than a pop.
//
// STARTS FROM A BAKED DEFAULT, not from "none". Measured 2026-09-17 with the Assault Rifle on the
// shipped calibration (two settles agreed to 0.8 deg / 0.1 cm). The relation is calibration x
// authored grip -- it does not depend on the runtime or on how the controller happens to be held --
// so the default is right wherever the shipped fit is in use and close everywhere else, and the
// first real measurement is EASED onto it. Without it the hand spent the first half second of every
// session in the old convention and then popped, and a weapon whose idle never holds still enough
// to latch would have kept the old convention for good.
// THE OFFSET STAYS NEAR THE BAKED ONE (kOffsetReachM). The aim wrist's place on its controller carries the WEAPON FIT
// (wpnoff and the per-weapon fits put the gun, and so the authored hand, where the player calibrated it), which says
// nothing about where an EMPTY support hand sits on its own controller. Mirrored whole, a fit that carries the gun 18 cm
// forward put the free left hand 18 cm off its controller (drift mark 2026-11-14 15:06, the Battle Rifle: base
// (-7 1 9) -> (18 10 21) cm, the basis within a degree of the default). The turn is learned in full.
struct GripRelation {
    static constexpr float kOffsetReachM = 0.05f;
    static pa::Vec3 default_offset() { return pa::Vec3{ -0.002f / 304.8f, -7.553f / 304.8f, 6.262f / 304.8f }; }   // cm -> Blam units
    pa::Mat3 basis{ pa::Vec3{0.07812f, -0.98184f, -0.17286f},
                    pa::Vec3{0.31734f,  0.18886f, -0.92931f},
                    pa::Vec3{0.94509f,  0.01774f,  0.32633f} };
    pa::Vec3 offset = default_offset();
    bool     have = true;
    pa::Mat3 cand_basis{};
    pa::Vec3 cand_offset{};
    int      stable = 0;

    void observe(const pa::Mat3& b, const pa::Vec3& o) {
        if (!pa::valid_basis(b) || !pa::finite(o)) { stable = 0; return; }
        const float af = pa::dot(cand_basis.forward, b.forward);
        const float al = pa::dot(cand_basis.left,    b.left);
        const float au = pa::dot(cand_basis.up,      b.up);
        float align = af; if (al < align) align = al; if (au < align) align = au;
        const float moved = pa::length(o - cand_offset) * pa::kMetresPerBlamUnit;
        if (align > 0.99990f && moved < 0.004f) {            // ~0.8 deg, 4 mm
            if (++stable >= 30) {
                pa::Vec3 o = cand_offset;
                {
                    const pa::Vec3 d0 = default_offset();
                    const pa::Vec3 d = o - d0;
                    const float dm = pa::length(d) * pa::kMetresPerBlamUnit;
                    if (dm > kOffsetReachM) o = d0 + d * (kOffsetReachM / dm);
                }
                if (!have) { basis = cand_basis; offset = o; have = true; }
                else {
                    basis  = pa::blend_basis(basis, cand_basis, 0.15f);
                    offset = offset + (o - offset) * 0.15f;
                }
                if (stable > 1000000) stable = 30;
#if HALO_VR_DEV
                if (stable == 60) {      // settled on this candidate: say what it is, once per settle
                    const float cm = pa::kMetresPerBlamUnit * 100.0f;
                    API::get()->log_info(
                        "[Halo-CampE-UEVR] PALETTE MIRROR RELATION settled: fwd=(%.5f,%.5f,%.5f) "
                        "left=(%.5f,%.5f,%.5f) up=(%.5f,%.5f,%.5f) offset=(%.3f,%.3f,%.3f) cm",
                        cand_basis.forward.x, cand_basis.forward.y, cand_basis.forward.z,
                        cand_basis.left.x, cand_basis.left.y, cand_basis.left.z,
                        cand_basis.up.x, cand_basis.up.y, cand_basis.up.z,
                        cand_offset.x * cm, cand_offset.y * cm, cand_offset.z * cm);
                }
#endif
            }
        } else {
            cand_basis = b; cand_offset = o; stable = 0;
        }
    }
    void reset() { have = false; stable = 0; cand_basis = pa::Mat3{}; cand_offset = pa::Vec3{}; }
};
GripRelation s_aim_relation;
// THE SET VALUE (pasupfixed, default on). The free support hand is an EMPTY hand on its own controller, so where it sits
// there does not depend on the gun in the other hand. Learning the relation per gun moved it on its own whenever the aim
// hand settled somewhere new on the same gun (drift probe 2026-11-21: 3-8 cm base moves every 15-80 s with no takeover,
// flipping between two places on the Sniper). With the key on, the free hand takes the baked relation and nothing is
// learned; 0 = learn from the aim hand as before.
const GripRelation& support_relation() {
    static const GripRelation baked{};
    return g_cfg.pa_support_fixed ? baked : s_aim_relation;
}
std::atomic<float> s_dbg_mirror_pos_cm{-1.0f}, s_dbg_mirror_rot_deg{-1.0f};   // dev: left vs mirrored right
float s_sup_curl = 0.0f;                        // the support hand's current curl, eased (0 = relaxed)
// EMPTY-HAND GESTURES (pagesture; see Config.hpp). The controller inputs are sampled on the GAME
// tick (capture_tracking) and only read here -- the drive runs inside the game's own builder and
// must not call into the runtime. [0] = the aim hand, [1] = the support hand.
std::atomic<bool> s_in_grip[2]{}, s_in_trig[2]{}, s_in_thumb[2]{};
std::atomic<bool> s_unarmed{false};             // on foot with no weapon (palettearm_note_unarmed)
pa::HandPoseBlend s_pose_blend[2]{};            // eased weight of each tuned pose, per hand
// ---- THE MANUAL RELOAD'S SUPPORT HAND (features_pa_support_hand), eased on the live build's clock and read
// by the banks as they are. The shape and the placement keep their last kind while they fade out.
pa::HeldShape s_rh_shape = pa::HeldShape::None;
float s_rh_shape_w = 0.0f;                      // the held shape's weight over the fingers
int   s_rh_finger_pose = -1;                    // the chosen frame of the game's reload for those fingers (-1 = the shape's own)
int   s_rh_grip_pose = -1;                      // place 2: the chosen frame for the hand on the rack part (-1 = the built-in grip)
int   s_rh_grip_pose2 = -1;                     //   ...the next frame of its clip, and how far toward it (a grip played by time)
float s_rh_grip_blend = 0.0f;
int   s_rh_finger_pose2 = -1;                   // the same for the fingers
float s_rh_finger_blend = 0.0f;
// The second frame only when it is the very next frame of the first one's clip: the two halves of the ask are read
// apart, and a blend toward any other frame would be a jump.
const pa::PoseFrame* rh_next_frame(int first, int second, float blend) {
    if (second < 0 || !(blend > 0.0f) || blend >= 1.0f) return nullptr;
    const pa::PoseFrame* a = pa::pose_at(first);
    const pa::PoseFrame* b = pa::pose_at(second);
    if (a == nullptr || b == nullptr || a->kind != b->kind || std::strcmp(a->clip, b->clip) != 0 || b->src != a->src + 1) return nullptr;
    return b;
}
char  s_rh_override[48] = {0};                  // the pose override's name (handPoseOverride / rack.handPoseOverride), kept as the shape fades
bool     s_rh_hgrip_ok = false;                 // place 2 with no frame: the grip from the player's own hand (rack.handGrip)
pa::Vec3 s_rh_grip_off{};                       // the nudge on a grip from an animation (marker frame, palette units)
pa::Vec3 s_rh_hgrip_pos{};
pa::Mat3 s_rh_hgrip_basis{};
int   s_rh_place = 0;                           // 1 the pump's rest on the foregrip, 2 the charging-handle grip
float s_rh_place_w = 0.0f;
float s_rh_rack_w = 0.0f;                       // the hand works the rack part (a pump grabbed without the hold)
float s_rh_pull = 0.0f;                         // palette units back along the barrel
float s_rh_noact_w = 0.0f;                      // the game's own reload / shot pump may not take the hand
float s_rh_push = 0.0f;                         // a pinched shell going home: 0 the pinch .. 1 the push
float s_rh_path = 0.0f;                         // place 3: the shell's way along the port
bool  s_rh_anchor_ok = false;                   // place 2: the gripped point of the weapon's own rack part
pa::Vec3 s_rh_anchor{};
pa::Vec3 s_rh_rel_pos{};                        // place 4: the wrist on the magazine going into the well
pa::Mat3 s_rh_rel_basis{};
bool     s_rh_gun_rel_ok = false;               // place 4 on a magazine on the gun: the wrist in the marker's frame
pa::Vec3 s_rh_gun_rel_pos{};
pa::Mat3 s_rh_gun_rel_basis{};
int      s_rh_gun_verdict = 0;                  // this follow: 0 = not yet checked, 1 = the gun frame agrees, -1 = refused
uint32_t s_rh_gun_key = 0;                      // the weapon this follow's gun frame was worked out on
uint32_t s_rh_gun_proven = 0;                   // the last weapon on which the gun frame agreed (0 = none yet)
bool     s_rh_last_ok = false;                  // the support wrist as last drawn (the target the solve was given)
pa::Vec3 s_rh_last_pos{};
pa::Mat3 s_rh_last_basis{};
// THE HAND NEVER LEAVES THE GUN IN ONE FRAME (2026-11-29, headset clip: pulling the Spike Rifle's magazine from a
// two-handed hold, "when I pop it out it's always really weird like that" -- at 60 fps the hand opened and dropped
// off the magazine for ~8 frames, then closed on it again). The pull resets the two-handed hold, which takes the
// hand off the gun at once, while the magazine's hold eases in from nothing (and its place arrives a tick later):
// in between the hand went back to the controller, open. So when the hand's on-gun weight falls away in one frame,
// it eases from where it was last DRAWN, kept in the gun's frame, to wherever it is going (kHandOverS); and a held
// shape that starts as it lets go starts closed. s_rh_last_g*: last frame's drawn wrist in the gun's frame.
constexpr float kHandOverS = 0.15f;
bool     s_rh_last_g_ok = false;
pa::Vec3 s_rh_last_g_pos{};
pa::Mat3 s_rh_last_g_basis{};
float    s_rh_ongun_prev = 0.0f;                // last live frame's on-gun weight (s_dbg_grab_w)
std::chrono::steady_clock::time_point s_rh_ongun_at{};   // the last live frame with the hand on the gun
bool     s_rh_hold_from_gun = false;            // a held shape started this frame from a hand on the gun
bool     s_rh_ho_on = false;                    // a hand-over ease is running...
std::chrono::steady_clock::time_point s_rh_ho_t0{};      // ...since then...
pa::Vec3 s_rh_ho_pos{};                         // ...from this wrist, in the gun's frame
pa::Mat3 s_rh_ho_basis{};
pa::SupportHandAsk s_rh_ask{};                  // this build's ask, for the hold offset and the freeze below
float    s_rh_hoff_w = 0.0f;                    // the hold offset's eased weight, and the last offset (kept while it fades)
pa::Vec3 s_rh_hoff_pos{};
pa::Mat3 s_rh_hoff_basis{};
int      s_rh_prev_place = 0;                   // the place being crossfaded out as a new one takes the hand
float    s_rh_prev_w = 0.0f;
long long s_rh_path_t0 = 0;                     // place 3: the push's start (steady clock), its length and its share onto the door
float    s_rh_path_ms = 0.0f, s_rh_path_onto = 0.0f;
#if HALO_VR_DEV
// ---- THE SUPPORT HAND'S DRIFT PROBE (dev builds; user 2026-11-12: "the support hand sometimes drifts away from
// its configured offset from the controller"). Every live build the support wrist is measured at four stages, in
// the CONTROLLER's own frame (cm): BASE, the controller-driven target with its configured offset; the TARGET after
// every takeover (hold offset, gun, rack, animations); and SOLVED, where the arm actually put it. Which stage moved
// says which part of the build pulled the hand: base itself moving is the configured offset changing (the learned
// aim relation, the stage offset); target - base is a takeover; solved - target is the arm not reaching. A sample
// every 0.25 s goes into a 20 s ring, and three alarms log once each time they trip (half a second over, back under
// half the limit to re-arm):
//   ONSET     -- the solved wrist 4 cm off the base while NOTHING is meant to move the hand (no reload place, rack,
//                action, animation gate, two-hand hold or grab, no calibration freeze). The base includes the
//                magazine hold's calibrated offset, which is the hand's configured offset while it holds one.
//   BASE MOVED-- the base itself, in that free state, 3 cm from where it last settled: the configured offset
//                changed under the player (the learned aim relation, the stage offset, a mirror switch).
//   REACH     -- the solved wrist 4 cm off its own final target in any state: the arm could not get there.
// The settings menu's "Mark: the support hand drifted" dumps the ring and the build's state now.
struct DriftSample {
    float t;                       // seconds since the probe started
    float base[3], tgt[3], sol[3]; // controller frame, cm
    float grab_w, place_w, rack_w, noact_w, act_w, join_w, off_w, hold_w, stock_w, th_w, hoff_w;
    int   place;
    bool  mirror, relation, hoff, freeze;
};
bool drift_free_hand(const DriftSample& d) {
    const float k = 0.05f;
    return d.grab_w < k && d.place_w < k && d.rack_w < k && d.act_w < k && d.join_w < k && d.off_w < k &&
           d.hold_w < k && d.stock_w < k && d.th_w < k && !d.freeze;
}
DriftSample s_drift_ring[80];
int  s_drift_n = 0, s_drift_at = 0;
std::chrono::steady_clock::time_point s_drift_t0{}, s_drift_last{};
bool s_drift_t0_set = false;
struct DriftAlarm { bool on = false; float over_s = 0.0f; };
DriftAlarm s_drift_onset, s_drift_reach, s_drift_basemv;
bool  s_drift_ref_have = false;
float s_drift_ref[3] = {0.0f, 0.0f, 0.0f};          // where the free hand's base last settled
// One alarm: over `limit` for half a second trips it (logged once), under half the limit re-arms it.
bool drift_alarm(DriftAlarm& a, float v, float limit, float dt) {
    a.over_s = v > limit ? a.over_s + dt : 0.0f;
    if (!a.on && a.over_s >= 0.5f) { a.on = true; return true; }
    if (a.on && v < limit * 0.5f) a.on = false;
    return false;
}
float drift_len(const float a[3], const float b[3]) {
    const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return std::sqrt(x * x + y * y + z * z);
}
void drift_log_sample(const char* tag, const DriftSample& d) {
    uevr::API::get()->log_info("[Halo-CampE-UEVR] PADRIFT %s t=%.2f base=(%.1f %.1f %.1f) target-base=(%.1f %.1f %.1f) solved-target=(%.1f %.1f %.1f) "
                               "| place=%d w=%.2f grab=%.2f rack=%.2f noact=%.2f action=%.2f join=%.2f off=%.2f hold=%.2f stock=%.2f twohand=%.2f mirror=%d rel=%d hoff=%d freeze=%d",
                               tag, d.t, d.base[0], d.base[1], d.base[2],
                               d.tgt[0] - d.base[0], d.tgt[1] - d.base[1], d.tgt[2] - d.base[2],
                               d.sol[0] - d.tgt[0], d.sol[1] - d.tgt[1], d.sol[2] - d.tgt[2],
                               d.place, d.place_w, d.grab_w, d.rack_w, d.noact_w, d.act_w, d.join_w, d.off_w, d.hold_w, d.stock_w, d.th_w,
                               (int)d.mirror, (int)d.relation, (int)d.hoff, (int)d.freeze);
}
void drift_probe(const DriftSample& d_in) {
    const auto now = std::chrono::steady_clock::now();
    if (!s_drift_t0_set) { s_drift_t0 = now; s_drift_last = now; s_drift_t0_set = true; }
    DriftSample d = d_in;
    d.t = std::chrono::duration<float>(now - s_drift_t0).count();
    const float dt = std::clamp(std::chrono::duration<float>(now - s_drift_last).count(), 0.0f, 0.1f);
    const bool free_hand = drift_free_hand(d);
    if (drift_alarm(s_drift_onset, free_hand ? drift_len(d.sol, d.base) : 0.0f, 4.0f, dt))
        drift_log_sample("ONSET (the free hand is off its controller offset)", d);
    if (drift_alarm(s_drift_reach, drift_len(d.sol, d.tgt), 4.0f, dt))
        drift_log_sample("REACH (the arm did not reach its own target)", d);
    if (free_hand && d.hoff_w < 0.05f) {   // a held magazine's offset moves the base on purpose
        if (!s_drift_ref_have) { std::copy(d.base, d.base + 3, s_drift_ref); s_drift_ref_have = true; }
        if (drift_alarm(s_drift_basemv, drift_len(d.base, s_drift_ref), 3.0f, dt)) {
            uevr::API::get()->log_info("[Halo-CampE-UEVR] PADRIFT BASE MOVED: the configured offset went from (%.1f %.1f %.1f) cm",
                                       s_drift_ref[0], s_drift_ref[1], s_drift_ref[2]);
            drift_log_sample("BASE MOVED (to this)", d);
            std::copy(d.base, d.base + 3, s_drift_ref);   // settle on the new one: each move logs once
            s_drift_basemv = DriftAlarm{};
        }
    }
    // The ring, every 0.25 s.
    static float s_ring_acc = 0.0f;
    s_ring_acc += std::chrono::duration<float>(now - s_drift_last).count();
    s_drift_last = now;
    if (s_ring_acc >= 0.25f) {
        s_ring_acc = 0.0f;
        s_drift_ring[s_drift_at] = d;
        s_drift_at = (s_drift_at + 1) % 80;
        if (s_drift_n < 80) ++s_drift_n;
    }
    if (::halo::features_pa_drift_mark_take()) {
        uevr::API::get()->log_info("[Halo-CampE-UEVR] PADRIFT MARK: the player saw the support hand drift. The last %.0f s, oldest first, then now:", s_drift_n * 0.25f);
        const int first = (s_drift_at - s_drift_n + 80) % 80;
        for (int i = 0; i < s_drift_n; ++i) drift_log_sample("ring", s_drift_ring[(first + i) % 80]);
        drift_log_sample("NOW", d);
    }
}
#endif
// THE SLIDE-GRAB CALIBRATION'S PLAYBACK (SupportHandAsk::replay_pose): a recorded frame of the game's own pull laid
// over the live palette, every node but the root, so the arms and the gun show that moment of the animation and the
// drive treats it as the game's own (the aim hand rides the gun, the support hand joins it, as with the manual reload
// off). Nothing is LEARNED from it: the rest pose, the hand relations and the mirror relation would take a held
// frame for the gun at rest.
bool s_replay_on = false;
void replay_recorded(const pa::PaletteAccess& access, std::uint32_t root, const float* rec) {
    const pa::BlamMatrix4x3 r = access.palette[root];
    const pa::Mat3 rb = pa::orthonormal_basis(r);
    if (!pa::valid_basis(rb)) return;
    const auto world = [&](const float* v) { return rb.forward * v[0] + rb.left * v[1] + rb.up * v[2]; };
    for (std::uint32_t i = 0; i < access.node_count; ++i) {
        if (i == root) continue;
        const float* n = rec + i * 13u;
        pa::BlamMatrix4x3& m = access.palette[i];
        m.scale    = n[0] * r.scale;
        m.forward  = world(n + 1);
        m.left     = world(n + 4);
        m.up       = world(n + 7);
        m.position = r.position + world(n + 10);
    }
}
bool     s_rh_frz_have = false;                 // the calibration's freeze: the wrist held where it was
pa::Vec3 s_rh_frz_pos{};
pa::Mat3 s_rh_frz_basis{};
float             s_aim_gesture_w = 0.0f;       // eased 0..1: how much of the aim hand is the gesture's
// THE POSE TABLE, from halo_vr_handposes.json (palettearm_hand_poses_poll). Double-buffered: the poll
// fills the back copy and flips the index, the drive copies the front one -- a reload never hands the
// drive a half-written table. Starts as the built-in poses, so a missing file changes nothing.
// ...and the poses of the player's own (any other name in the file): the reload's pose overrides, by name.
constexpr int kMaxCustomPoses = 32;
struct PoseTable { pa::HandPose p[pa::kHandPoseCount]; int ncustom = 0; pa::CustomHandPose custom[kMaxCustomPoses]; };
PoseTable         s_pose_tables[2]{};
std::atomic<int>  s_pose_front{-1};             // -1 = not loaded yet: use the built-in table
char              s_pose_path[MAX_PATH]{};
unsigned long long s_pose_stamp = ~0ull;         // last write time seen; ~0 = never looked
// ---- THE KICK THE RIG CARRY LEAVES IN (parecoil; see Config.hpp and pa::RecoilPass). Learned off the
// live slot only, per weapon model: a swap starts from nothing, and lets nothing through, until the
// new weapon has rested.
pa::RecoilPass     s_recoil;
// ---- ...AND THE ACTION THE FREE SUPPORT HAND JOINS (pasupanim; see Config.hpp and pa::ActionWatch).
pa::ActionWatch    s_action;
// ---- ...THE MELEE GATE (pameleeanim) and the AIM wrist's rest relation to the gun, which the
// "melee does not play" mode holds the right hand and the gun to while a swing plays out.
pa::MeleeGate      s_melee;
pa::EquipGate      s_equip;
pa::RestRelation   s_aim_rest;
// Each hand's REST SHAPE (every wrist-subtree node's relation to its wrist), captured off the stock
// palette while the gun rests, for the modes that hold a hand still: placed rigidly from the live
// pose, "the fingers still animate" otherwise.
pa::RestNode       s_aim_fingers[pa::kMaxPaletteNodes];
pa::RestNode       s_sup_fingers[pa::kMaxPaletteNodes];
bool               s_aim_fingers_have = false, s_sup_fingers_have = false;
// THE SUPPORT ARM AT REST (user 2026-11-16: "the internal reload still affects the left arm, just not the hand ... I see
// the arm twisting as if it is doing the hidden anim"). The IK places only the wrist; the arm above it -- its roll, a
// quarter of its pole, the forearm twist's zero -- is the game's animation of the frame, which during the hidden reload
// is that reload. The gun is drawn from a captured rest frame then (hold_w); this is the arm's: the whole shoulder
// subtree, root-relative, captured with the hand's finger rest (gun and hand at rest), blended in by s_rh_noact_w.
pa::RestNode       s_sup_arm_rest[pa::kMaxPaletteNodes];
std::int32_t       s_sup_arm_rest_tag = 0;
std::size_t        s_sup_arm_rest_n = 0;
bool               s_sup_arm_rest_have = false;
bool               s_sup_arm_held_said = false;
// The pad, as the game is about to receive it (palettearm_note_pad): steady_clock ticks of the last
// poll each mask was seen down, 0 = never. Written by the XInput hook, read by the live drive.
std::atomic<long long> s_pad_melee_ticks{0}, s_pad_swap_ticks{0}, s_pad_throw_ticks{0},
                       s_pad_sprint_ticks{0}, s_pad_move_ticks{0}, s_pad_reload_ticks{0};
// Where the LATEST melee press came from, latched at its press edge (palettearm_note_pad): true = a
// button, false = the swing gesture's injected press. Picks pameleebtnanim over pameleeanim.
std::atomic<bool> s_melee_from_button{false};
// ---- THE SPRINT (pasprintanim; see Config.hpp and pa::SprintWatch), and what it asks of this
// frame's drive, resolved at the top of drive_palette() from the per-weapon overrides.
pa::SprintWatch    s_sprint;
// ---- WHAT EACH WEAPON MODEL TAUGHT, kept across swaps (2026-09-17). Every rest pose above is
// learned off the live slot per model, and the model tag changes far more often than a player
// swaps weapons: a headset log showed the Magnum's tag going to a second model and back six
// times in half a minute (each change re-spawns the weapon actor -- the fact Scope.cpp records
// for reloads and cutscenes), and every change threw all of it away. Until the new model had
// rested for a third of a second there was no rest pose, no hand relation and so no hand-over,
// which is why the free hand's reload played "sometimes": a reload straight after any of that
// is the common case. So a model's rest poses are banked as it goes and adopted back when it
// returns (pa::RecoilPass::adopt); only a model never seen before starts from nothing.
struct Taught {
    std::int32_t tag{0};
    bool         used{false};
    unsigned     stamp{0};                          // recency, for eviction
    bool         have_gun{false}; pa::Vec3 gun_pos{}; pa::Mat3 gun_basis{};
    bool         have_sup{false}; pa::Vec3 sup_pos{}; pa::Mat3 sup_basis{};
    bool         have_aim{false}; pa::Vec3 aim_pos{}; pa::Mat3 aim_basis{};
    bool         have_aim_fingers{false}, have_sup_fingers{false};
    char         adopt_cls[128]{};                  // s_adopt_cls while its rests are still unproven, else empty
    pa::RestNode aim_fingers[pa::kMaxPaletteNodes];
    pa::RestNode sup_fingers[pa::kMaxPaletteNodes];
};
constexpr std::size_t kTaughtSlots = 8;             // the campaign carries two; the rest is churn
// ON THE HEAP, once, at the first weapon change -- not a static array. The finger tables make a
// slot ~25 KB, and Taught is not trivially constructible (Vec3/Mat3 carry initialisers), so a
// static array of them is emitted by MSVC as 200 KB of zeros in .data: the DLL grew by 236 KB
// on the first build of this, which is exactly the kind of thing the release-size sanity check
// in CLAUDE.md exists to catch. One allocation on the game thread, never per frame.
Taught*  s_taught = nullptr;
unsigned s_taught_stamp = 0;

Taught* taught_slots() {
    if (s_taught == nullptr) s_taught = new (std::nothrow) Taught[kTaughtSlots];
    return s_taught;
}
Taught* taught_find(std::int32_t tag) {
    Taught* slots = taught_slots();
    if (slots == nullptr) return nullptr;
    for (std::size_t i = 0; i < kTaughtSlots; ++i) if (slots[i].used && slots[i].tag == tag) return &slots[i];
    return nullptr;
}
char s_adopt_cls[128]      = {0};     // the class whose rest was adopted for this model, empty = none
// An adopted rest nothing has confirmed yet: some part of it is still as adopted, not learned.
bool adopted_unproven() {
    return s_adopt_cls[0] != 0 && (s_recoil.remembered || s_action.hand.remembered || s_aim_rest.remembered);
}
// Bank what the model in hand has taught. Called as the tag changes, BEFORE the state is reset,
// so what is banked is the old model's.
void taught_bank(std::int32_t tag) {
    if (!s_recoil.have_ref && !s_action.hand.have && !s_aim_rest.have) return;   // nothing to keep
    Taught* slots = taught_slots();
    if (slots == nullptr) return;                                   // no memory: learn afresh, as before
    Taught* t = taught_find(tag);
    if (t == nullptr) {
        t = &slots[0];
        for (std::size_t i = 0; i < kTaughtSlots; ++i) {
            Taught& c = slots[i];
            if (!c.used) { t = &c; break; }
            if (c.stamp < t->stamp) t = &c;
        }
        *t = Taught{}; t->tag = tag; t->used = true;
    }
    t->stamp = ++s_taught_stamp;
    strcpy_s(t->adopt_cls, sizeof(t->adopt_cls), adopted_unproven() ? s_adopt_cls : "");
    if (s_recoil.have_ref)  { t->have_gun = true; t->gun_pos = s_recoil.ref_pos;   t->gun_basis = s_recoil.ref_basis; }
    if (s_action.hand.have) { t->have_sup = true; t->sup_pos = s_action.hand.pos;  t->sup_basis = s_action.hand.basis; }
    if (s_aim_rest.have)    { t->have_aim = true; t->aim_pos = s_aim_rest.pos;     t->aim_basis = s_aim_rest.basis; }
    if (s_aim_fingers_have) { t->have_aim_fingers = true; for (std::size_t i = 0; i < pa::kMaxPaletteNodes; ++i) t->aim_fingers[i] = s_aim_fingers[i]; }
    if (s_sup_fingers_have) { t->have_sup_fingers = true; for (std::size_t i = 0; i < pa::kMaxPaletteNodes; ++i) t->sup_fingers[i] = s_sup_fingers[i]; }
}
// Start the model now in hand from what it taught before, or from nothing. True = it was known.
bool taught_adopt(std::int32_t tag) {
    s_recoil.reset(); s_action.reset(); s_aim_rest.reset();
    s_aim_fingers_have = s_sup_fingers_have = false;
    s_adopt_cls[0] = 0;
    const Taught* t = taught_find(tag);
    if (t == nullptr) return false;
    strcpy_s(s_adopt_cls, sizeof(s_adopt_cls), t->adopt_cls);
    if (t->have_gun) s_recoil.adopt(t->gun_pos, t->gun_basis);
    if (t->have_sup) s_action.hand.adopt(t->sup_pos, t->sup_basis);
    if (t->have_aim) s_aim_rest.adopt(t->aim_pos, t->aim_basis);
    if (t->have_aim_fingers) { for (std::size_t i = 0; i < pa::kMaxPaletteNodes; ++i) s_aim_fingers[i] = t->aim_fingers[i]; s_aim_fingers_have = true; }
    if (t->have_sup_fingers) { for (std::size_t i = 0; i < pa::kMaxPaletteNodes; ++i) s_sup_fingers[i] = t->sup_fingers[i]; s_sup_fingers_have = true; }
    return t->have_gun;
}
// ---- BAKED REST POSES, per weapon CLASS (2026-09-17, headset, first thing on the memory build:
// "had first offhand reload fail, then had a second one succeed" -- the PALETTE RELOAD PRESS line
// read "rest pose NONE, hand relation NONE": the press came 2.8 s after the shotgun's model was
// first seen, and the rest was learned 3 s after that). Memory cannot cover the FIRST time a model
// is seen in a session, and "learned" means the gun held still for a third of a second, which it
// never does while the player moves. But the marker's rest pose and the two wrists' relations to
// it are AUTHORED, model-space data, the same for every player -- the recording's Magnum rests its
// marker at (61.5,-13.1,-23.5) cm, the live sessions learn 61.3-64.5 -- so they can be baked per
// class and adopted (remembered, so the first learn re-anchors them) the first time a class is
// held. Positions in Blam units; bases as forward / left / up. Rows come from the replay tool
// (Tools\handrec\replay, section D) and from the dev line PALETTE REST BAKE, printed the first
// time a session LEARNS all three for a class -- paste new rows in as they appear in logs.
struct BakedRest {
    const char* cls;
    float marker[3], mf[3], ml[3], mu[3];      // the stock weapon marker at rest
    float sup[3],    sf[3], sl[3], su[3];      // the support wrist in the marker's frame
    float aim[3],    af[3], al[3], au[3];      // the aim wrist in the marker's frame
};
constexpr BakedRest kBakedRest[] = {
    // Magnum and Assault Rifle from the recording (Tools\handrec\replay, section D); the rest from
    // PALETTE REST BAKE lines in headset sessions on 2026-09-17 (each the session's last learn of
    // that class; repeated learns of one class sit within ~1 cm of each other).
    { "BP_FP_Magnum_WeaponActor_C",         {0.201766f,-0.042830f,-0.077090f}, {-0.000051f,-0.999999f,0.001119f}, {0.999999f,-0.000050f,0.001225f}, {-0.001225f,0.001119f,0.999999f},  {-0.021474f,-0.026848f,-0.005833f}, {0.969820f,-0.052432f,0.238117f}, {-0.067541f,-0.996159f,0.055735f}, {0.234280f,-0.070136f,-0.969636f},  {0.015034f,-0.042510f,-0.000976f}, {0.920774f,-0.097749f,0.377653f}, {0.017840f,0.977636f,0.209546f}, {-0.389690f,-0.186207f,0.901925f} },
    { "BP_FP_AssaultRifle_WeaponActor_C",   {0.077603f,-0.041554f,-0.086049f}, {-0.001633f,-0.999999f,-0.000057f}, {0.999991f,-0.001633f,0.003800f}, {-0.003800f,-0.000051f,0.999993f},  {-0.013816f,0.087310f,0.005125f}, {0.235192f,-0.153203f,0.959799f}, {-0.660931f,-0.749250f,0.042362f}, {0.712639f,-0.644324f,-0.277474f},  {0.015143f,-0.029309f,0.003382f}, {0.998724f,0.029651f,0.040890f}, {-0.034980f,0.990025f,0.136482f}, {-0.036436f,-0.137738f,0.989798f} },
    { "BP_FP_BattleRifle_WeaponActor_C",    {0.061392f,-0.044304f,-0.088852f}, {0.000174f,-1.000000f,0.000071f}, {0.999995f,0.000174f,0.003024f}, {-0.003024f,0.000071f,0.999995f},  {-0.008629f,0.104027f,0.003097f}, {-0.099536f,-0.193581f,0.976022f}, {-0.659115f,-0.722006f,-0.210417f}, {0.745426f,-0.664255f,-0.055726f},  {0.015424f,-0.025656f,0.007141f}, {0.997062f,0.063652f,0.042604f}, {-0.068366f,0.990379f,0.120311f}, {-0.034536f,-0.122871f,0.991822f} },
    { "BP_FP_RocketLauncher_WeaponActor_C", {0.148661f,-0.072636f,-0.076506f}, {0.004689f,-0.999984f,-0.003192f}, {0.999934f,0.004722f,-0.010468f}, {0.010483f,-0.003142f,0.999940f},  {-0.039607f,0.056311f,0.006831f}, {0.483780f,0.293688f,-0.824442f}, {-0.248410f,-0.857195f,-0.451121f}, {-0.839196f,0.423043f,-0.341739f},  {0.014908f,-0.030003f,-0.004434f}, {0.956101f,0.022215f,0.292193f}, {-0.094277f,0.967427f,0.234938f}, {-0.277457f,-0.252172f,0.927053f} },
    { "BP_FP_SMG_WeaponActor_C",            {0.153560f,-0.034333f,-0.062148f}, {0.007838f,-0.997391f,0.071767f}, {0.999837f,0.008984f,0.015654f}, {-0.016258f,0.071632f,0.997299f},  {-0.023792f,0.040801f,-0.005012f}, {0.868535f,-0.457680f,0.190202f}, {-0.434867f,-0.887817f,-0.150572f}, {0.237778f,0.048064f,-0.970129f},  {0.020873f,-0.037571f,-0.002026f}, {0.994146f,0.067459f,0.084396f}, {-0.083131f,0.976529f,0.198697f}, {-0.069011f,-0.204550f,0.976420f} },
    { "BP_FP_Shotgun_WeaponActor_C",        {0.100838f,-0.060300f,-0.108161f}, {0.049288f,-0.998683f,0.014269f}, {0.996443f,0.050145f,0.067730f}, {-0.068357f,0.010880f,0.997602f},  {-0.015349f,0.125291f,0.006442f}, {-0.069859f,0.155641f,0.985340f}, {-0.670998f,-0.738239f,0.069037f}, {0.738161f,-0.656338f,0.156007f},  {0.010704f,-0.032683f,0.007254f}, {0.960876f,-0.272215f,0.051141f}, {0.271173f,0.962167f,0.026455f}, {-0.056407f,-0.011552f,0.998341f} },
    { "BP_FP_SniperRifle_WeaponActor_C",    {0.089370f,-0.056139f,-0.088666f}, {-0.002500f,-0.999334f,-0.036408f}, {0.999975f,-0.002738f,0.006491f}, {-0.006586f,-0.036391f,0.999316f},  {-0.012422f,0.116214f,0.004272f}, {0.235216f,-0.235897f,0.942882f}, {-0.661722f,-0.749415f,-0.022418f}, {0.711898f,-0.618652f,-0.332372f},  {0.011897f,-0.026977f,0.011099f}, {0.990247f,-0.117272f,0.075217f}, {0.114242f,0.992504f,0.043402f}, {-0.079743f,-0.034386f,0.996222f} },
    // Covenant weapons, from PALETTE REST BAKE lines in headset sessions up to 2026-11-29 (repeated
    // learns of one class within ~4 mm). Two of the Spike Rifle's four learns rested the marker ~55
    // degrees off every other weapon's (a pause in some animation, learned as rest); the row is one
    // of the other two, which agree with each other.
    { "BP_FP_PlasmaPistol_WeaponActor_C",   {0.179976f,-0.053274f,-0.053189f}, {0.039502f,-0.999118f,0.014233f}, {0.998956f,0.039815f,0.022391f}, {-0.022938f,0.013334f,0.999648f},  {-0.020560f,0.033422f,-0.054371f}, {0.409121f,-0.410967f,0.814694f}, {-0.612279f,-0.785635f,-0.088836f}, {0.676561f,-0.462475f,-0.573047f},  {0.005402f,-0.033817f,-0.015685f}, {0.947739f,-0.302188f,0.102338f}, {0.267773f,0.927791f,0.259810f}, {-0.173460f,-0.218829f,0.960222f} },
    { "BP_FP_PlasmaRifle_WeaponActor_C",    {0.196119f,-0.046881f,-0.079476f}, {0.072218f,-0.996859f,0.032513f}, {0.995106f,0.074218f,0.065230f}, {-0.067439f,0.027643f,0.997340f},  {-0.017135f,0.029538f,-0.059280f}, {0.083451f,-0.121680f,0.989055f}, {-0.693939f,-0.719411f,-0.029956f}, {0.715182f,-0.683844f,-0.144474f},  {0.022181f,-0.027235f,0.001593f}, {0.983692f,0.170443f,0.057442f}, {-0.179305f,0.954414f,0.238629f}, {-0.014151f,-0.245037f,0.969410f} },
    // The Brute Plasma Rifle rests as the blue one does (its learned poses agree within about 1 degree).
    { "BP_FP_PlasmaRifle_Red_WeaponActor_C", {0.196119f,-0.046881f,-0.079476f}, {0.072218f,-0.996859f,0.032513f}, {0.995106f,0.074218f,0.065230f}, {-0.067439f,0.027643f,0.997340f},  {-0.017135f,0.029538f,-0.059280f}, {0.083451f,-0.121680f,0.989055f}, {-0.693939f,-0.719411f,-0.029956f}, {0.715182f,-0.683844f,-0.144474f},  {0.022181f,-0.027235f,0.001593f}, {0.983692f,0.170443f,0.057442f}, {-0.179305f,0.954414f,0.238629f}, {-0.014151f,-0.245037f,0.969410f} },
    { "BP_FP_NeedleRifleWeaponActor_C",     {0.050952f,-0.062237f,-0.085636f}, {0.021100f,-0.999645f,-0.016290f}, {0.999665f,0.020851f,0.015322f}, {-0.014976f,-0.016608f,0.999750f},  {-0.017580f,0.135970f,-0.011737f}, {0.225944f,-0.142639f,0.963641f}, {-0.611173f,-0.791063f,0.026207f}, {0.758562f,-0.594873f,-0.265913f},  {0.015027f,-0.027150f,0.015278f}, {0.992347f,0.108859f,0.058291f}, {-0.114517f,0.987896f,0.104634f}, {-0.046195f,-0.110509f,0.992801f} },
    { "BP_FP_SpikeRifle_WeaponActor_C",     {0.160783f,-0.076587f,-0.059045f}, {0.052693f,-0.997320f,-0.050752f}, {0.995924f,0.048758f,0.075886f}, {-0.073208f,-0.054544f,0.995824f},  {-0.021004f,0.051072f,-0.055138f}, {0.333695f,-0.246214f,0.909960f}, {-0.537542f,-0.842671f,-0.030883f}, {0.774400f,-0.478837f,-0.413545f},  {0.018676f,-0.038845f,-0.011735f}, {0.998616f,0.031890f,-0.041821f}, {-0.031546f,0.999463f,0.008841f}, {0.042080f,-0.007509f,0.999086f} },
    // The Energy Sword from its decoded idle, the others from headset sessions. Every row but the red
    // rifle's was checked against the idle decoded from the game: within about 2 degrees.
    { "BP_FP_Needler_WeaponActor_C", {0.257312f,-0.068635f,-0.093691f}, {0.086804f,-0.995984f,0.021947f}, {0.959598f,0.089511f,0.266756f}, {-0.267649f,-0.002095f,0.963514f},  {-0.022772f,-0.002519f,-0.060812f}, {0.118988f,-0.250083f,0.960885f}, {-0.787121f,-0.613650f,-0.062240f}, {0.605212f,-0.748928f,-0.269862f},  {0.007816f,-0.039009f,-0.007535f}, {0.983519f,-0.180309f,0.013356f}, {0.176701f,0.974224f,0.140229f}, {-0.038296f,-0.135558f,0.990029f} },
    { "BP_FP_BeamRifle_WeaponActor_C", {0.082908f,-0.068861f,-0.055818f}, {0.014662f,-0.999683f,0.020464f}, {0.999747f,0.015007f,0.016776f}, {-0.017078f,0.020213f,0.999650f},  {-0.026574f,0.073855f,-0.064649f}, {0.177192f,-0.010320f,0.984122f}, {-0.671165f,-0.732620f,0.113161f}, {0.719820f,-0.680560f,-0.136740f},  {0.016828f,-0.026888f,0.005381f}, {0.999193f,-0.015672f,-0.036975f}, {0.024034f,0.970987f,0.237921f}, {0.032173f,-0.238618f,0.970580f} },
    { "BP_FP_FlakCannon_WeaponActor_C", {0.185953f,-0.084135f,-0.074761f}, {-0.002544f,-0.999994f,-0.002402f}, {0.999996f,-0.002547f,0.001289f}, {-0.001295f,-0.002398f,0.999996f},  {-0.033035f,0.056101f,-0.009191f}, {0.671466f,-0.486948f,0.558583f}, {-0.601350f,-0.798538f,0.026745f}, {0.433026f,-0.353862f,-0.829018f},  {0.026913f,-0.025133f,-0.001361f}, {0.978804f,-0.026198f,0.203115f}, {-0.036688f,0.953309f,0.299760f}, {-0.201485f,-0.300858f,0.932142f} },
    { "BP_FP_SentinelBeamWeaponActor_C", {0.106231f,-0.089490f,-0.107131f}, {0.029662f,-0.938771f,0.343263f}, {0.997705f,0.048717f,0.047020f}, {-0.060864f,0.341080f,0.938062f},  {-0.055780f,0.061940f,0.063656f}, {-0.070384f,0.426192f,-0.901891f}, {-0.153231f,-0.898021f,-0.412405f}, {-0.985681f,0.109171f,0.128512f},  {0.019673f,-0.134863f,0.004587f}, {0.991755f,-0.108525f,0.068157f}, {0.067102f,0.892869f,0.445288f}, {-0.109180f,-0.437043f,0.892789f} },
    { "BP_FP_EnergySword_WeaponActor_C", {0.225726f,-0.135682f,-0.094679f}, {0.063211f,-0.988333f,0.138570f}, {0.697126f,0.143084f,0.702526f}, {-0.714157f,0.052193f,0.698037f}, {-0.208836f,0.059933f,0.000189f}, {-0.216378f,-0.191122f,-0.957420f}, {-0.333675f,-0.907123f,0.256493f}, {-0.917519f,0.374966f,0.132509f}, {0.017112f,-0.025862f,0.004185f}, {0.987933f,0.136591f,0.073015f}, {-0.134408f,0.990341f,-0.034042f}, {-0.076960f,0.023817f,0.996750f} },
};
const BakedRest* baked_rest_for(const char* cls) {
    if (cls == nullptr || cls[0] == 0) return nullptr;
    for (const auto& b : kBakedRest) if (std::strcmp(b.cls, cls) == 0) return &b;
    return nullptr;
}
// The rows hold the left wrist as the support hand. Aiming with the left hand, the right one is.
void adopt_baked(const BakedRest& b, bool aim_is_right) {
    auto V = [](const float* f) { return pa::Vec3{f[0], f[1], f[2]}; };
    auto B = [&](const float* f, const float* l, const float* u) { pa::Mat3 m; m.forward = V(f); m.left = V(l); m.up = V(u); return m; };
    s_recoil.adopt(V(b.marker), B(b.mf, b.ml, b.mu));
    (aim_is_right ? s_action.hand : s_aim_rest).adopt(V(b.sup), B(b.sf, b.sl, b.su));
    (aim_is_right ? s_aim_rest : s_action.hand).adopt(V(b.aim), B(b.af, b.al, b.au));
}
void set_home(const BakedRest& b) {
    pa::Mat3 m;
    m.forward = pa::Vec3{b.mf[0], b.mf[1], b.mf[2]};
    m.left    = pa::Vec3{b.ml[0], b.ml[1], b.ml[2]};
    m.up      = pa::Vec3{b.mu[0], b.mu[1], b.mu[2]};
    s_recoil.set_home(m);
}
// Every rest pose seen across eleven weapons rests the marker's forward axis within 5 degrees of
// Blam -Y (the gun's long axis is the marker's LEFT). A learn far off that is a pause in some
// animation taken for rest (the Spike Rifle has done it), and is never kept for a later session.
bool rest_marker_plausible(const pa::Mat3& m) { return m.forward.y < -0.966f; }   // within 15 degrees

// ---- REST POSES KEPT ACROSS SESSIONS (halo_vr_restposes.txt, 2026-11-29; user: "couldn't you take
// the learned rest and save it so that it doesn't need to be learned every session? some weapons
// the equip anim is still a bit annoying"). The baked rows above cover the weapons someone has
// pasted in; everything else started each session from nothing, so its first draw (and every
// pickup of it off the floor) played the equip animation: mode 3 holds the gun to its rest pose and
// has none to hold to. What a session LEARNS for a weapon class (all three rests) is kept here and
// adopted the next time, for a weapon WITHOUT a baked row only: that row is the weapon's own idle and
// re-anchors in a third of a second, while a saved mistake comes back every session (a Spike Rifle's
// had the support hand 42 cm and 100 degrees off). User-owned, written by the plugin, never shipped:
// deleting it forgets them. The palette offers and adopts (rare: a learn, a weapon change), the
// config poll writes the file on the game thread, so the lock is only ever held for a copy.
struct SavedRest {
    char     cls[96];
    pa::Vec3 pos[3];      // 0 = the stock marker at rest; 1 = the support wrist, 2 = the aim wrist, in its frame
    pa::Mat3 basis[3];
    std::chrono::steady_clock::time_point saved_at{};   // this session's last re-save; not in the file
};
constexpr int kMaxSavedRest = 48;
// A learned rest keeps refining while the weapon is held, and in play it crosses 5 mm / 3 deg every
// few seconds: re-saving each time rewrote the file on every config poll (~2 s). A moved rest is
// re-saved at most this often per weapon; a new one is saved at once.
constexpr float kRestResaveS = 60.0f;
SavedRest* s_saved       = nullptr;   // heap, once (a static array of these is .data -- see Taught)
int        s_saved_n     = 0;
bool       s_saved_dirty = false;
std::mutex s_saved_mu;
char       s_saved_path[MAX_PATH]{};

SavedRest* saved_slots() {
    if (s_saved == nullptr) s_saved = new (std::nothrow) SavedRest[kMaxSavedRest];
    return s_saved;
}
SavedRest* saved_find_locked(const char* cls) {
    if (s_saved == nullptr) return nullptr;
    for (int i = 0; i < s_saved_n; ++i) if (std::strcmp(s_saved[i].cls, cls) == 0) return &s_saved[i];
    return nullptr;
}
// The rest a weapon class taught in an earlier session, adopted like a baked row. True = there was one.
bool saved_rest_adopt(const char* cls) {
    if (cls == nullptr || cls[0] == 0) return false;
    std::lock_guard<std::mutex> lock(s_saved_mu);
    const SavedRest* r = saved_find_locked(cls);
    if (r == nullptr) return false;
    s_recoil.adopt(r->pos[0], r->basis[0]);
    s_action.hand.adopt(r->pos[1], r->basis[1]);
    s_aim_rest.adopt(r->pos[2], r->basis[2]);
    return s_recoil.have_ref;
}
// What the weapon in hand has LEARNED this session (all three rests), kept when it is new or has
// moved: 5 mm or 3 degrees, and no more than once per kRestResaveS for the same weapon.
void saved_rest_offer(const char* cls) {
    if (cls == nullptr || cls[0] == 0 || std::strlen(cls) >= sizeof(SavedRest::cls)) return;
    if (!rest_marker_plausible(s_recoil.ref_basis)) return;
    const pa::Vec3 p[3] = { s_recoil.ref_pos, s_action.hand.pos, s_aim_rest.pos };
    const pa::Mat3 b[3] = { s_recoil.ref_basis, s_action.hand.basis, s_aim_rest.basis };
    for (int k = 0; k < 3; ++k) if (!pa::finite(p[k]) || !pa::valid_basis(b[k])) return;
    std::lock_guard<std::mutex> lock(s_saved_mu);
    if (saved_slots() == nullptr) return;
    SavedRest* r = saved_find_locked(cls);
    bool added = false;
    const auto now = std::chrono::steady_clock::now();
    if (r == nullptr) {
        if (s_saved_n >= kMaxSavedRest) return;
        r = &s_saved[s_saved_n++];
        strcpy_s(r->cls, sizeof(r->cls), cls);
        added = true;
    } else {
        if (r->saved_at.time_since_epoch().count() != 0 &&
            std::chrono::duration<float>(now - r->saved_at).count() < kRestResaveS) return;
        bool moved = false;
        for (int k = 0; k < 3 && !moved; ++k) {
            const float a = (std::min)((std::min)(pa::dot(r->basis[k].forward, b[k].forward), pa::dot(r->basis[k].left, b[k].left)),
                                       pa::dot(r->basis[k].up, b[k].up));
            moved = pa::length(r->pos[k] - p[k]) * pa::kMetresPerBlamUnit > 0.005f || a < 0.99863f;   // cos 3 deg
        }
        if (!moved) return;
    }
    for (int k = 0; k < 3; ++k) { r->pos[k] = p[k]; r->basis[k] = b[k]; }
    r->saved_at   = now;
    s_saved_dirty = true;
    API::get()->log_info("[Halo-CampE-UEVR] REST POSES: %s %s -- kept for the next session", cls,
                         added ? "learned" : "learned again (moved)");
}
// The class has to read the SAME, non-empty, for a few frames before a rest is adopted for it:
// it blips empty at every actor swap, and the class is published by the game tick while the
// palette runs on the animation update, so the frame the model changes may still carry the old
// weapon's class -- adopting the Magnum's rest onto the rifle would hand the free hand over to
// an idle. s_bake_stable counts frames since the LATER of the model change and the class's last
// change; s_cls_settled is the class that had settled under the previous model. A class that
// differs from it is the new weapon's (2 frames); one that matches may still be stale (10).
char s_bake_cls[128]       = {0};
int  s_bake_stable         = 0;
char s_cls_settled[128]    = {0};
char s_prev_model_cls[128] = {0};
bool s_rest_tried          = false;   // this model's adoption ran for the class now read (found a row or not)
// The preferences in force for the weapon in hand -- the globals, with whatever a wpnanim line for
// its class sets (halo_vr_weapons.cfg; substring of the class name, case-insensitive, FIRST match,
// the way wpnoff is matched). A few strstr calls a frame.
struct EffectivePrefs { int melee_anim; int equip_anim; int sup_anim; float grenade_trim_s; int sprint_anim;
                        int melee_btn_anim; };
EffectivePrefs resolve_prefs(const char* cls) {
    EffectivePrefs e{g_cfg.pa_melee_anim, g_cfg.pa_equip_anim, g_cfg.pa_sup_anim, g_cfg.pa_grenade_trim_s,
                     g_cfg.pa_sprint_anim, g_cfg.pa_melee_btn_anim};
    if (cls == nullptr || cls[0] == 0 || g_cfg.wpn_anim_count == 0) return e;
    char low[96]; std::size_t n = 0;
    for (; cls[n] != 0 && n + 1 < sizeof(low); ++n) low[n] = (char)std::tolower((unsigned char)cls[n]);
    low[n] = 0;
    for (int i = 0; i < g_cfg.wpn_anim_count; ++i) {
        const WeaponAnim& a = g_cfg.wpn_anim[i];
        if (a.match[0] == 0) continue;
        char m[64]; std::size_t k = 0;
        for (; a.match[k] != 0 && k + 1 < sizeof(m); ++k) m[k] = (char)std::tolower((unsigned char)a.match[k]);
        m[k] = 0;
        if (std::strstr(low, m) == nullptr) continue;
        if (a.set & 1u)  e.sprint_anim    = (int)a.sprint;
        if (a.set & 2u)  e.melee_anim     = (int)a.melee;
        if (a.set & 4u)  e.equip_anim     = (int)a.equip;
        if (a.set & 8u)  e.grenade_trim_s = a.grenade_trim;
        if (a.set & 16u) e.sup_anim       = (int)a.sup_anim;
        if (a.set & 32u) e.melee_btn_anim = (int)a.melee_btn;
        break;
    }
    return e;
}
float pad_age_s(const std::atomic<long long>& t) {
    const long long v = t.load(std::memory_order_relaxed);
    if (v == 0) return -1.0f;
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    return std::chrono::duration<float>(std::chrono::steady_clock::duration(now - v)).count();
}
// The stock weapon marker, published every live frame for the scope's virtual rig frame
// (palettearm_stock_marker_ue): UE cm, plus the steady_clock ticks it was read at.
std::atomic<float>     s_stock_marker_x{0.0f}, s_stock_marker_y{0.0f}, s_stock_marker_z{0.0f};
std::atomic<long long> s_stock_marker_ticks{0};
std::atomic<float>     s_stock_rest_x{0.0f}, s_stock_rest_y{0.0f}, s_stock_rest_z{0.0f};
std::atomic<bool>      s_stock_rest_valid{false};
// ...and the rest pose's BASIS in UE axes (columns: the marker's X, Y and Z axes in the model
// frame). Blam's frame is X forward, Y LEFT, Z up; UE's Y is right, so a Blam vector v becomes
// P.v with P = diag(1,-1,1), and a rotation R becomes P.R.P -- columns P.f, -P.l, P.u.
std::atomic<float>     s_stock_rest_fx{1.0f}, s_stock_rest_fy{0.0f}, s_stock_rest_fz{0.0f};
std::atomic<float>     s_stock_rest_rx{0.0f}, s_stock_rest_ry{1.0f}, s_stock_rest_rz{0.0f};
std::atomic<float>     s_stock_rest_ux{0.0f}, s_stock_rest_uy{0.0f}, s_stock_rest_uz{1.0f};
std::atomic<int>       s_stock_model_serial{0};      // bumped on every model-tag change
std::atomic<bool>      s_stock_carry{false};         // the weapon bone was CARRIED to the rig target this live frame
// LATCHED WHERE HELD: the support wrist's relation to the carried gun on the frame a two-hand hold
// latched on a weapon whose AUTHORED support wrist is nowhere near the gun (over 60 cm from the
// marker). A FALLBACK ONLY: no weapon measured has one -- the Needler and the plasma pistol, which
// this was first written for on an unmeasured claim, carry an authored grip 20 cm from the marker
// like everything else (see the grab block). Ridden rigidly until the hold lets go; reset with it.
bool     s_grab_rel_valid = false;
pa::Vec3 s_grab_rel_pos{};
pa::Mat3 s_grab_rel_basis{};
std::int32_t       s_recoil_tag = 0;
bool               s_recoil_have_tag = false;
std::atomic<float> s_dbg_recoil_peak_cm{0.0f};  // dev: most let through since the last report
// dev: what the forearm twist saw on the last live drive, per hand (aim, support)
std::atomic<float> s_dbg_twist_hand[2]{}, s_dbg_twist_neutral[2]{}, s_dbg_twist_follow[2]{};
std::atomic<int>   s_dbg_twist_nodes[2]{};
std::atomic<float> s_dbg_grab_w{0.0f};          // the support hand's ride-the-gun weight, last drive
std::atomic<float> s_dbg_stockhg_x{0.0f}, s_dbg_stockhg_y{0.0f}, s_dbg_stockhg_z{0.0f};
bool s_fresh_poses  = true;
bool s_target_head  = false;
bool s_support_aim  = true;

// 448, not 256: the dev build appends two censuses (capdecline, then the live-bank census) to a
// line that was already ~200 characters, and snprintf truncates in silence -- losing exactly the
// field somebody added the census to read.
char s_status[448] = "palettearm: off";
// 512, not 256: this line has grown field by field and snprintf TRUNCATES SILENTLY -- a sweep
// once read "sh=" with the numbers cut off and reported nothing wrong.
char s_status_geom[1024] = "palettearm geom: (none)";

// ---- THE LATCHED WRIST CONVENTION (per hand) ---------------------------------------------------
//
// A controller orientation is not a wrist orientation. Each wrist BONE has its own authored rest
// convention, and the two hands are mirrored -- so mapping controller axes onto both wrists with
// one formula puts the left hand into the right hand's frame. That is not theoretical: it is what
// "the left arm responds to my left controller but sits in the right controller's space" looks
// like from inside a headset.
//
// The convention is recoverable from the rig itself: the STOCK wrist basis expressed relative to
// the palette root IS the mapping. Latch it, then build every target as
// root * controller * stock_relative.
//
// LATCH ONLY WHEN THE STOCK POSE HOLDS STILL. The frames right after a weapon change are the
// raise/draw animation; latching mid-swing bakes that transient into the mapping and leaves the
// hand rotated oddly for the whole weapon. elliotttate records exactly this, and the 8-frame
// settle below is his.
struct WristConvention {
    pa::Mat3 latched{};
    pa::Mat3 candidate{};
    int      stable_frames = 0;
    bool     have = false;

    // Returns true once the convention is usable. Until then the caller leaves that arm stock.
    bool observe(const pa::Mat3& stock_relative) {
        if (have) return true;
        if (!pa::valid_basis(stock_relative)) { stable_frames = 0; return false; }
        // Minimum per-axis alignment; 1.0 means identical. 0.9993 is roughly two degrees.
        //
        // Written out rather than std::min: windows.h defines min as a MACRO, so `std::min(`
        // expands to `std::(` and the compiler reports an illegal token after the scope operator,
        // which points nowhere near the actual cause.
        const float af = pa::dot(candidate.forward, stock_relative.forward);
        const float al = pa::dot(candidate.left,    stock_relative.left);
        const float au = pa::dot(candidate.up,      stock_relative.up);
        float align = af;
        if (al < align) align = al;
        if (au < align) align = au;
        if (align > 0.9993f) {
            if (++stable_frames >= 8) { latched = candidate; have = true; }
        } else {
            candidate = stock_relative;
            stable_frames = 0;
        }
        return have;
    }
    void reset() { have = false; stable_frames = 0; candidate = pa::Mat3{}; }
};

WristConvention s_conv_right;
WristConvention s_conv_left;
std::int32_t    s_conv_tag = -1;      // the weapon the conventions were latched against

// WHERE THE DRIVE GOT TO on its most recent call, and how many times it completed.
//
// The node map resolving is NOT the same as the arms moving: six checks sit between them, each
// with its own silent `return false`, and from outside all six look identical. That ambiguity is
// the same shape of blindness that made twohand look unimplemented when it was merely never
// latching -- and it has already cost this feature several in-headset sessions.
//
// Written from the detour (the game's own thread), read on the tick. A pointer to a string
// literal, so it can never be torn; a stale read is one frame old at worst.
std::atomic<const char*> s_drive_stage{"never called"};
std::atomic<uint64_t>    s_drive_ok{0};

// LAST DRIVE'S GEOMETRY, for diagnosing a pose that is wrong rather than absent.
//
// "The hands go funky" has many causes that look alike from inside a headset -- a frame conversion
// with a flipped axis, a wrist target computed in the wrong space, an IK that cannot reach, a
// root that is not where the head is. These numbers separate them: if the TARGET is implausible
// the fault is upstream in the frame maths; if the target is sane but the ACHIEVED wrist is far
// from it, the fault is the solver or the arm's reach.
//
// Written on the game's thread inside the drive, read on the tick. Floats, so a torn read is one
// stale component -- acceptable for a number a human reads every twelve seconds.
std::atomic<float> s_dbg_root_x{0.0f}, s_dbg_root_y{0.0f}, s_dbg_root_z{0.0f};
std::atomic<float> s_dbg_tgt_x{0.0f},  s_dbg_tgt_y{0.0f},  s_dbg_tgt_z{0.0f};
std::atomic<float> s_dbg_got_x{0.0f},  s_dbg_got_y{0.0f},  s_dbg_got_z{0.0f};
std::atomic<float> s_dbg_el_x{0.0f},   s_dbg_el_y{0.0f},   s_dbg_el_z{0.0f};     // aim elbow after the solve
std::atomic<float> s_dbg_miss_cm{0.0f};
std::atomic<float> s_dbg_reach_cm{0.0f};
// Where the STOCK aim wrist sat before we moved it, and the root's forward axis. Together these
// say whether our computed target is in the right SPACE at all.
std::atomic<float> s_dbg_stock_x{0.0f}, s_dbg_stock_y{0.0f}, s_dbg_stock_z{0.0f};
std::atomic<float> s_dbg_fwd_x{0.0f},   s_dbg_fwd_y{0.0f},   s_dbg_fwd_z{0.0f};

// The give-up latch. See palettearm_unavailable() in the header for why this is a static and
// not a config field.
bool s_unavailable = false;

// ---- THE DRIVE, run inside the detour ----------------------------------------------------------

// ---- ONE-SHOT PALETTE DUMP (dev builds only) ---------------------------------------------------
//
// Both node-map rungs can fail for two reasons that are indistinguishable from outside -- the
// indices are wrong for this build, or the pointer is not the first-person palette at all -- and
// every session so far has had to guess between them. This prints the actual numbers once.
//
// How to read it:
//   * positions clustered within a metre of node 0, bases valid, two mirrored hand-shaped groups
//       -> a real skeleton. The pointer is right and the problem is the MAP.
//   * wild magnitudes, invalid bases, no structure
//       -> the POINTER is wrong; no amount of discovery helps. Suspect PaletteHook.cpp's eight
//          unguarded offsets, measured on a binary whose function address already moved 16 bytes.
//
// d0 is centimetres from node 0, which is what makes a hand visible by eye: fingertips land
// 15-25 cm out, a shoulder 20-40, and the two hands mirror one another.
void dump_palette(const pa::PaletteAccess& access) {
#if HALO_VR_DEV
    API::get()->log_info("[Halo-CampE-UEVR] PADUMP: %u nodes, player=%d slot=%d "
                         "(d0 = cm from node 0; basis 1 = orthonormal)",
                         access.node_count, access.local_player, access.weapon_slot);
    const pa::Vec3 root = access.palette[0].position;
    for (std::uint32_t i = 0; i < access.node_count; ++i) {
        const pa::BlamMatrix4x3& m = access.palette[i];
        const float d0 = pa::length(m.position - root) * pa::kMetresPerBlamUnit * 100.0f;
        API::get()->log_info("[Halo-CampE-UEVR] PADUMP %02u pos=(%8.4f,%8.4f,%8.4f) d0=%7.2fcm "
                             "scale=%.3f basis=%d reasonable=%d",
                             i, m.position.x, m.position.y, m.position.z, d0, m.scale,
                             pa::valid_basis(pa::orthonormal_basis(m)) ? 1 : 0,
                             pa::reasonable_palette_node(m) ? 1 : 0);
    }
    // THE VERDICT FROM THIS SAME FRAME. Without it the dump is 76 numbers from one frame paired
    // with a verdict logged on some other frame -- and discovery has already been observed giving
    // three different answers ("no hand-shaped cluster", "no shoulder/elbow above a wrist", "more
    // than two hands") across four samples of what should be one stable skeleton. Correlating
    // across frames is exactly how that instability got mistaken for a settled diagnosis.
    API::get()->log_info("[Halo-CampE-UEVR] PADUMP: verdict THIS frame: discovery=%s tier=%s "
                         "detail=%s | unattributed=%u budget_exhausted=%u attempts=%llu",
                         pa::discovery_name(s_node_map.last_discovery()),
                         pa::nodemap_tier_name(s_node_map.tier()),
                         s_node_map.detail(),
                         (unsigned)s_node_map.unattributed(),
                         (unsigned)s_node_map.budget_exhausted(),
                         (unsigned long long)s_node_map.resolve_attempts());
    API::get()->log_info("[Halo-CampE-UEVR] PADUMP: end -- set padump=0 then 1 to repeat");
#else
    (void)access;
#endif
}

// ---- DEV: THE STOCK PALETTE RECORDER (pahandrec; see Config.hpp). Raw frames, analysed offline:
// header "HREC1" + node count, then per frame { u32 frame, i32 model_tag, u8 grip, u8 latched,
// u8 pad[2], float[node_count * 13] } with each node as scale, forward, left, up, position -- the
// engine's own layout. Runs BEFORE this route edits anything, so what is recorded is the game's
// animation and nothing of ours.
void hand_rec_frame(const pa::PaletteAccess& access) {
#if HALO_VR_DEV
    static std::FILE*   s_f = nullptr;
    static std::uint32_t s_n = 0;
    static bool          s_said_full = false;
    if (g_cfg.pa_hand_rec <= 0) {
        if (s_f != nullptr) {
            std::fclose(s_f); s_f = nullptr;
            API::get()->log_info("[Halo-CampE-UEVR] HANDREC: closed after %u frames", s_n);
        }
        s_n = 0; s_said_full = false;
        return;
    }
    if (s_n >= (std::uint32_t)g_cfg.pa_hand_rec) {
        if (!s_said_full) {
            s_said_full = true;
            if (s_f != nullptr) { std::fclose(s_f); s_f = nullptr; }
            API::get()->log_info("[Halo-CampE-UEVR] HANDREC: frame cap %d reached -- file closed. "
                                 "Set pahandrec=0 then a new value to record again.", g_cfg.pa_hand_rec);
        }
        return;
    }
    if (s_f == nullptr) {
        char appdata[512] = {0};
        const DWORD n = GetEnvironmentVariableA("APPDATA", appdata, (DWORD)sizeof(appdata));
        if (n == 0 || n >= sizeof(appdata)) return;
        char path[768];
        std::snprintf(path, sizeof(path), "%s\\UnrealVRMod\\HaloCampaignEvolved\\data", appdata);
        CreateDirectoryA(path, nullptr);
        std::snprintf(path, sizeof(path),
                      "%s\\UnrealVRMod\\HaloCampaignEvolved\\data\\handrec.bin", appdata);
        s_f = std::fopen(path, "wb");
        if (s_f == nullptr) return;
        const char magic[8] = {'H','R','E','C','1',0,0,0};
        const std::uint32_t nc = access.node_count;
        std::fwrite(magic, 1, sizeof(magic), s_f);
        std::fwrite(&nc, sizeof(nc), 1, s_f);
        API::get()->log_info("[Halo-CampE-UEVR] HANDREC: recording the stock palette (%u nodes) to %s",
                             nc, path);
    }
    const std::uint32_t frame = s_n++;
    const std::int32_t  tag   = access.model_tag;
    const std::uint8_t  flags[4] = { (std::uint8_t)(::halo::two_hand_support_grip_held() ? 1 : 0),
                                     (std::uint8_t)(::halo::two_hand_latched() ? 1 : 0), 0, 0 };
    std::fwrite(&frame, sizeof(frame), 1, s_f);
    std::fwrite(&tag,   sizeof(tag),   1, s_f);
    std::fwrite(flags, 1, sizeof(flags), s_f);
    std::fwrite(access.palette, sizeof(pa::BlamMatrix4x3), access.node_count, s_f);
    if ((frame % 120u) == 0u) std::fflush(s_f);
#else
    (void)access;
#endif
}

// What the last live solve was made from, for palettearm_solve_note. Odd = being written.
std::atomic<std::uint32_t> s_solve_seq{0};
constexpr int kSolveNote = 15;
// origin xyz, recentre rotation xyzw, UE cm per metre (0 = not hung on the origin), aim hand xyz, support hand xyz, support ok
std::atomic<float> s_solve_org[kSolveNote]{};
std::atomic<long long> s_solve_ticks{0};   // when: a solve that stopped must not be carried on from

void note_solve_origin(const TrackingSnapshot& t, bool anchored, float wscale) {
    const float v[kSolveNote] = {t.standing_origin.x, t.standing_origin.y, t.standing_origin.z,
                                 t.stage_rotation.x, t.stage_rotation.y, t.stage_rotation.z, t.stage_rotation.w,
                                 anchored ? wscale * 100.0f : 0.0f,
                                 t.aim_grip_position.x, t.aim_grip_position.y, t.aim_grip_position.z,
                                 t.support_grip_position.x, t.support_grip_position.y, t.support_grip_position.z,
                                 t.support_valid ? 1.0f : 0.0f};
    s_solve_seq.fetch_add(1, std::memory_order_acq_rel);
    for (int i = 0; i < kSolveNote; ++i) s_solve_org[i].store(v[i], std::memory_order_relaxed);
    s_solve_ticks.store(std::chrono::steady_clock::now().time_since_epoch().count(), std::memory_order_relaxed);
    s_solve_seq.fetch_add(1, std::memory_order_release);
}

bool drive_palette(const pa::PaletteAccess& access) {
    if (!s_tracking_ready.load(std::memory_order_acquire)) {
        s_drive_stage = "no tracking snapshot"; return false;
    }
    TrackingSnapshot tracking = s_tracking;
    bool tracking_fresh = false;   // re-read here, not the tick's snapshot (see the two-hand bend)
    // The aim hand on its grip with the gun at rest, this build: the only state the support hand's mirror relation
    // may learn in (s_aim_relation, below).
    bool aim_on_grip = false;
    if (s_fresh_poses && !access.is_capture_bank) {
        TrackingSnapshot fresh{};
        if (capture_tracking_into(fresh)) { tracking = fresh; tracking_fresh = true; }
    }

    // THE AIM THE PALETTE IS CORRECTED AGAINST. Default: the lock delta and camera pitch as the
    // last render callback saw them -- so the correction trails the camera by up to a tick, which
    // the world-space probe reads as a per-step blip (S ~0.3 on a body-locked joint). Under direct
    // drive the camera follows the controller within a write cycle, so the aim the NEXT frame will
    // render is, to a good approximation, the controller's desired aim right now: paaimlead=1
    // rebuilds the gap from that (locked view yaw minus desired yaw) and takes the desired pitch,
    // which should land the correction in the same frame the camera turns. Experiment.
    float lock_delta_deg = ::halo::g_view_lock_delta.load();
    float cam_pitch_deg  = ::halo::g_view_pitch.load();
    // Metres of real-world reach -> world metres (see s_pa_world_scale).
    const float wscale = (s_pa_world_scale > 0.0f) ? s_pa_world_scale : (g_cfg.rig_scale / 100.0f);
    pa::ArmTuning tuning_w = s_arm_tuning;             // body offsets in WORLD metres for this drive
    tuning_w.shoulder_back_m    *= wscale;
    tuning_w.shoulder_down_m    *= wscale;
    tuning_w.shoulder_lateral_m *= wscale;
    tuning_w.clavicle_assist_m  *= wscale;
    tuning_w.stretch_max   = g_cfg.pa_stretch;          // live, not sticky -- see Config.hpp
    tuning_w.stretch_share = g_cfg.pa_stretch_share;
    if (s_aim_lead) {
        float dy = 0.0f, dp = 0.0f;
        if (::halo::desired_aim_now(&dy, &dp)) {
            float d = ::halo::g_view_out_yaw.load() - dy;
            while (d >  180.0f) d -= 360.0f;
            while (d < -180.0f) d += 360.0f;
            lock_delta_deg = d;
            cam_pitch_deg  = dp;
        }
    }
    // The render path is holding the mesh in the BODY frame (pameshbody): the palette's frame then
    // carries neither the aim yaw nor the aim pitch, so the frame maps below subtract nothing. The
    // TRUE aim is kept for the one consumer that needs the aim itself -- the barrel lock.
    const float aim_delta_deg = lock_delta_deg;
    const float aim_pitch_deg = cam_pitch_deg;
    const bool  mesh_body = g_cfg.pa_mesh_body &&
                            ::halo::g_mesh_body_active.load(std::memory_order_relaxed);
    if (mesh_body) {
        lock_delta_deg = 0.0f;
        cam_pitch_deg  = 0.0f;
    }
    if (!tracking.valid) { s_drive_stage = "tracking snapshot invalid"; return false; }
    if (!access.is_capture_bank) hand_rec_frame(access);

    // THE DUMP FIRES BEFORE THE GUARD, deliberately: the case we most need numbers for is exactly
    // the one where the map is about to be refused, and running it after would print only on the
    // frames that already work.
    HALO_VR_DEV_ONLY(
        {
            static bool s_dump_prev = false;
            const bool want = g_cfg.pa_dump;
            if (want && !s_dump_prev) dump_palette(access);
            s_dump_prev = want;
        });

    // The guard, now with a cascade in front of it. Rung 1 is the measured table, rung 2 derives
    // the map from THIS palette; both are judged by the same nodemap_validate(), which does not ask
    // "did the numbers change" but "does the thing at this index behave like a wrist". A null
    // return leaves the stock pose alone, which is the correct fail-closed answer.
    // Resolve when we have no map, or the skeleton changed. A null result deliberately does NOT
    // update the key: with no map we pose nothing, so the palette stays stock and retrying next
    // frame is both safe and the only way back.
    // ...and every kRetryInterval live frames while the map is a DISCOVERED one, so the resolver
    // can hand over to the table as soon as it passes. Keyed on the skeleton alone, a discovered
    // map taken from one odd frame (the first palette after a respawn) was kept until the next
    // weapon change: crossed hands and a gun nobody placed.
    static std::uint32_t s_discovered_frames = 0;
    bool recheck_discovered = false;
    if (s_map_cached != nullptr && !access.is_capture_bank &&
        s_node_map.tier() == pa::NodeMapTier::Discovered) {
        if (++s_discovered_frames >= pa::NodeMapResolver::kRetryInterval) {
            s_discovered_frames = 0;
            recheck_discovered  = true;
        }
    } else if (!access.is_capture_bank) {
        s_discovered_frames = 0;
    }
    if (s_map_cached == nullptr || access.model_tag != s_map_key_tag
        || access.node_count != s_map_key_nodes || recheck_discovered) {
        const pa::NodeMap* resolved = s_node_map.resolve(access.palette, access.node_count);
        if (resolved != nullptr) {
            s_map_cached    = resolved;
            s_map_key_tag   = access.model_tag;
            s_map_key_nodes = access.node_count;
        } else {
            s_map_cached = nullptr;
        }
    }

    const pa::NodeMap* map = s_map_cached;
    if (map == nullptr) {
        // Report only when the news changes -- this runs on the frame path.
        if (s_map_reporter.changed(0, "none")) {
            const pa::NodeMapFailure& site = pa::nodemap_last_failure_site();
            API::get()->log_info(
                "[Halo-CampE-UEVR] PALETTEARM: no usable node map -- arms stay stock. "
                "discovery=%s, hardcoded table rejected (%s)%s%s%s. %u nodes, %llu attempts, "
                "%u candidates lost to the search budget.",
                pa::discovery_name(s_node_map.last_discovery()), pa::nodemap_last_failure(),
                site.has_site ? site.right_arm ? " on the right " : " on the left " : "",
                site.has_site ? pa::nodemap_chain_name(site.chain) : "",
                site.has_site ? " chain" : "",
                access.node_count, (unsigned long long)s_node_map.resolve_attempts(),
                (unsigned)s_node_map.budget_exhausted());
        }
        return false;
    }
    if (s_map_reporter.changed(reinterpret_cast<uintptr_t>(map),
                               pa::nodemap_tier_name(s_node_map.tier()))) {
        API::get()->log_info(
            "[Halo-CampE-UEVR] PALETTEARM: node map = %s (%u nodes; right wrist %u, left wrist %u; "
            "%u nodes left stock as unattributable).",
            pa::nodemap_tier_name(s_node_map.tier()), access.node_count,
            map->right.wrist, map->left.wrist, (unsigned)s_node_map.unattributed());
    }

    // ---- THE SLIDE-GRAB CALIBRATION'S PLAYBACK, before anything reads the palette (see replay_recorded). The ask is
    // the last build's: a frame late at most, while the player scrubs.
    s_replay_on = false;
    if (const int rp = s_rh_ask.replay_pose; rp >= 0) {
        if (const float* rec = pa::pose_palette(rp, access.node_count)) { replay_recorded(access, map->root, rec); s_replay_on = true; }
    }

    // ---- ONE SOLVE, BOTH BANKS -- see s_bank_mirror. A bank drive copies the live solve; which
    // OF the live solves depends on the mode (bank_endpoint_for).
    if (access.is_capture_bank) {
        if (s_bank_mirror != 0 && s_mirror_valid && s_mirror_tag == access.model_tag &&
            s_mirror_count == access.node_count) {
            for (std::uint32_t k = 0; k < s_mirror_n; ++k) {
                const std::uint8_t i = s_mirror_idx[k];
                if (i >= access.node_count) continue;
                pa::BlamMatrix4x3 scratch{};
                access.palette[i] = bank_endpoint_for(access, i, &scratch);
            }
            ::halo::features_pa_bank_mirrored(access.palette, access.node_count, access.model_tag, access.weapon_slot, access.bank_index);
            s_drive_ok.fetch_add(1, std::memory_order_relaxed);
            return true;
        }
        // No live solve to mirror this call (it bailed): fall through to the per-bank solve.
    } else {
        // ROLL DOWN before the new solve overwrites it: this tick's record becomes the OLDER
        // endpoint. A live call that bailed left s_mirror_valid false, and that gap must not be
        // interpolated across -- the two endpoints would then be an unknown number of ticks apart
        // and the extrapolated one would overshoot by the same factor. Dropping the previous record
        // costs one frame of mode-1 behaviour, which is what shipped anyway.
        if (s_mirror_valid) {
            std::memset(s_mirror_prev_has, 0, sizeof(s_mirror_prev_has));
            for (std::uint32_t k = 0; k < s_mirror_n; ++k) {
                const std::uint8_t i = s_mirror_idx[k];
                s_mirror_prev_rec[i] = s_mirror_rec[i];
                s_mirror_prev_has[i] = true;
            }
            s_mirror_prev_tag   = s_mirror_tag;
            s_mirror_prev_count = s_mirror_count;
            s_mirror_prev_valid = true;
        } else {
            s_mirror_prev_valid = false;
        }
        s_mirror_valid = false;                                  // the live solve decides below
    }

    // ---- SMOKE TEST. Shove everything but the root straight up and see whether the screen cares.
    //
    // Deliberately crude, and deliberately BEFORE any solving: it isolates one question -- does
    // writing this memory change what is drawn? The drive already reports success on every call
    // ("ok=9992" against "hook 9992 calls") while the arms sit still, so that is the only question
    // left worth asking. If half a metre of lift is invisible, the renderer is not reading what we
    // write, and no amount of IK tuning will ever help.
    // #if, not HALO_VR_DEV_ONLY(): the braced initialiser below contains commas, and a
    // function-like macro splits its argument on those. Same trap, same one-line fix.
#if HALO_VR_DEV
    if (g_cfg.pa_test_lift != 0.0f) {
        const pa::Vec3 lift{0.0f, 0.0f, g_cfg.pa_test_lift / pa::kMetresPerBlamUnit};
        for (std::uint32_t i = 1; i < access.node_count; ++i) {
            access.palette[i].position = access.palette[i].position + lift;
        }
        s_drive_stage = "SMOKE TEST LIFT APPLIED";
        s_drive_ok.fetch_add(1, std::memory_order_relaxed);
        return true;   // nothing else runs: the lift is the whole experiment
    }
#endif

    const pa::Mat3 root_basis  = pa::orthonormal_basis(access.palette[map->root]);
    if (!pa::valid_basis(root_basis)) { s_drive_stage = "root basis invalid"; return false; }
    const pa::Vec3 root_position = access.palette[map->root].position;
    // ---- COMPOSITION. Stage-anchored, not HMD-relative.
    //
    // The palette root is the stick-driven game camera and contains no HMD content; UEVR renders
    // the view as game-camera * (recenter-offset * hmd), so the recenter offset is the exact map
    // from stage space onto that root.
    const pa::Quat composition = pa::normalized(tracking.stage_rotation);

    // ---- THE BODY FOLLOWS YOUR HEAD AROUND THE ROOM (pabodyanchor, 2026-09-20).
    //
    // The shoulders hang off the palette ROOT (the game camera = the pawn) and every hand offset is
    // measured (grip - hmd). Both are blind to where you are STANDING: step sideways in the play
    // area and head and hands move together, so the offset does not change and the shoulders do not
    // move -- the arms hold station on the pawn while UEVR walks your rendered eye away from it.
    // Invisible under hmdleash=1, which pins the origin to your head; with hmdleash=0 it is the
    // whole bug ("the arms still stay in place centered around the pawn").
    //
    // UEVR renders the eye at camera + gamespace(hmd - standing_origin), so that displacement is
    // exactly what the body must carry. Adding it to BOTH the shoulder anchor and the hand offsets
    // keeps them consistent: the hand term becomes (grip - standing_origin), which is the term UEVR
    // uses for its own attachments and the one the rig route already measures the WEAPON from --
    // which is why the gun follows you today and the arms do not.
    //
    // Capped: a runtime with no real standing origin would otherwise fling the body across the map.
    pa::Vec3 body_shift{};
    bool body_anchored = false;
    if (g_cfg.pa_body_anchor != 0 && tracking.origin_valid) {
        const pa::Vec3 d{tracking.hmd_position.x - tracking.standing_origin.x,
                         tracking.hmd_position.y - tracking.standing_origin.y,
                         tracking.hmd_position.z - tracking.standing_origin.z};
        const float len = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
        if (std::isfinite(len) && len < 3.0f) {
            body_shift = xr_to_blam(pa::rotate(composition, d)) * wscale / pa::kMetresPerBlamUnit;
            body_anchored = true;
        }
    }

    // ---- THE TORSO FRAME HANGS OFF THE HEAD, NOT THE CAMERA.
    //
    // This used to derive from root_basis alone -- and root IS the game camera, whose yaw this
    // plugin drives from the aim controller. So the shoulders rotated with AIM: turn the
    // controller and the whole rig swung with it, which is not what a body does and is exactly
    // what "I should not be able to rotate my controllers and have the whole rig offset" means.
    //
    // A torso follows the HEAD. The head in palette space is root * (composed hmd), and
    // torso_basis_from_root() then keeps yaw only -- so head pitch and roll never swing the
    // shoulders either.
    const pa::Mat3 head_basis = xr_rotation_to_blam_basis(
        pa::normalized(composition * tracking.hmd_rotation));
    pa::Mat3 torso_source = root_basis;
    if (pa::valid_basis(head_basis)) {
        if (g_cfg.pa_torso_frame == 1) {
            torso_source = pa::multiply(root_basis, head_basis);            // add head yaw
        } else if (g_cfg.pa_torso_frame == 2) {
            torso_source = pa::multiply(root_basis, pa::transpose(head_basis));  // remove head yaw
        }
    }

    // ---- 3/4: THE BODY FRAME. This is the one that reconciles us with the original design.
    //
    // elliotttate's rig (main.cpp: torso_basis_from_root, ported verbatim as ours) hangs the
    // shoulders off palette[0] with NO head term -- our mode 0 -- and it works for him. The reason
    // is one line in his setup:
    //
    //     API::VR::set_aim_method(API::VR::AimMethod::GAME);      // his main.cpp:4295
    //
    // Under GAME aim the camera yaw is the player's stick-driven BODY facing, so palette[0] really
    // is a torso frame. We run aimdirect and OVERWRITE that yaw from the aim controller, so our
    // palette[0] means AIM. Feeding an aim frame to a function that requires a body frame is
    // exactly why the shoulders follow the controller -- and why mode 1 then double-counts head yaw
    // the view has already applied. Same maths, different meaning of the input.
    //
    // The delta is not re-derived: the view lock measures it every frame. g_dbg_view_in is the
    // camera yaw the aim drove; g_dbg_view_out is the locked view we render, i.e. the body. Undoing
    // that rotation on the root converts aim frame -> body frame.
    //
    // TWO SIGNS, because handedness between the UE rotator and the Blam basis is a coin-flip that
    // costs a headset round-trip to settle: 3 applies the delta, 4 applies its negation. Whichever
    // holds the shoulders still while the controller turns is the correct one, and the loser gets
    // deleted along with this note.
    // ---- 6: TORSO FACES THE HANDS, BLENDED TOWARD THE HEAD. -----------------------------------
    //
    //     yaw = yaw(hands) + shortest_arc(yaw(head) - yaw(hands)) * headshouldersyawinfluence
    //
    // hands = the midpoint of both controllers relative to the head; one controller if only one is
    // tracked; head-only if neither is. influence 1 = pure head, 0 = pure hands.
    //
    // THE AIM MUST STILL BE SUBTRACTED. An earlier version of this comment claimed both terms were
    // camera-relative and would counter-rotate for free. THAT WAS WRONG, and the sweep that was
    // meant to prove it actually disproved it:
    //
    //   head fixed, hands fixed, aim swept 0/45/-45/90 deg  ->  sh IDENTICAL at every angle
    //
    // which is the SYMPTOM, not the proof. `composition` is UEVR's recenter offset: it maps stage
    // space onto the root and is CONSTANT -- it does not track the camera. So head_basis and the
    // hand direction are stage-relative and fixed, and a shoulder placed from them sits still in
    // CAMERA space, i.e. it rides the aim. For the shoulder to hold still in the WORLD while the
    // camera yaws, its camera-local position has to MOVE.
    //
    // So mode 6 carries the same yaw(view - camera) term modes 3/4/5 use, composed with the blend.
    //
    // Shortest-arc, not a raw lerp: blending 179 and -179 the naive way sweeps the torso the long
    // way round through zero.
    // ---- 7: MODE 6 PLUS THE CAMERA PITCH -- the FULL camera -> body map. ---------------------
    //
    // The camera pitches 1:1 with the aim (measured 2026-08-30) and the palette is camera-local,
    // so a yaw-only torso still tilts with the aim: torso_basis_from_root() takes "up" from the
    // palette's +Z, which IS the pitched camera's up. Every consumer of torso_basis -- the
    // shoulder's 22 cm drop, the hand offset off the head, the elbow pole -- then rides the aim
    // pitch. pancreations avoid this by building their torso about a MEASURED world up; here the
    // camera pitch is known exactly (g_view_pitch), so the map is composed directly:
    //
    //     torso = root o pitch(-p) o yaw(camera - view) o yaw(head/hands blend)
    //
    // which is the inverse camera rotation (yaw a, pitch p) followed by the body heading -- the
    // same construction arm_gap already uses for the rest lift, now carrying the head term too and
    // used for EVERYTHING. It is a rotation, so it is used as the torso basis directly rather than
    // flattened (flattening is what threw the pitch term away).
    pa::Mat3 stage_source = root_basis;      // the BODY-BASE frame: aim removed, NO head/hands yaw
    // tpbody's chest fit is on (tpbodyneck): the shoulders hang off the neck, below.
    const bool neck_pivot = ::halo::tpbody_neck_pivot_active();
    bool     have_stage_source = false;
    if (g_cfg.pa_torso_frame == 6 || g_cfg.pa_torso_frame == 7) {
        float yaw_head = 0.0f;
        bool  have_head = false;
        if (pa::valid_basis(head_basis)) {
            yaw_head = std::atan2(head_basis.forward.y, head_basis.forward.x);
            if (neck_pivot) {
                // Looking straight down the forward vector has no horizontal part left and its yaw is noise
                // (or flips 180). Mixing in the head's up by the pitch gives the level forward at every pitch:
                // f_level = fwd * up.z - up * fwd.z (the same construction as the holsters' torso leash).
                const pa::Vec3& f = head_basis.forward;
                const pa::Vec3& u = head_basis.up;
                const float lx = f.x * u.z - u.x * f.z, ly = f.y * u.z - u.y * f.z;
                if (lx * lx + ly * ly > 1e-6f) yaw_head = std::atan2(ly, lx);
            }
            have_head = true;
        }

        // Hand midpoint, in the same camera-relative frame the wrist targets use.
        pa::Vec3 mid{0.0f, 0.0f, 0.0f};
        int hands = 0;
        if (tracking.support_valid) {
            mid = mid + tracking.support_grip_position;
            ++hands;
        }
        mid = mid + tracking.aim_grip_position;   // the aim hand is always present here
        ++hands;
        mid = mid / (float)hands;

        const pa::Vec3 to_hands_xr = pa::rotate(composition, mid - tracking.hmd_position);
        const pa::Vec3 to_hands    = xr_to_blam(to_hands_xr);
        const float    flat        = std::sqrt(to_hands.x * to_hands.x + to_hands.y * to_hands.y);

        float yaw = yaw_head;
        // Below ~5 cm of horizontal separation the direction is noise, not intent -- hands held
        // against the chest would otherwise spin the torso. Fall back to the head there.
        if (flat > 0.015f) {                     // palette units: ~4.6 cm
            const float yaw_hands = std::atan2(to_hands.y, to_hands.x);
            if (have_head) {
                float d = yaw_head - yaw_hands;
                while (d >  3.14159265f) d -= 6.28318531f;
                while (d < -3.14159265f) d += 6.28318531f;
                yaw = yaw_hands + d * g_cfg.pa_head_shoulders_yaw_influence;
            } else {
                yaw = yaw_hands;
            }
        }

        // SAME SIGN AS THE TWO CONFIRMED LIFTS, which is (camera - view), i.e. NEGATED.
        //
        // This read +delta ("same sign as mode 3") and that was wrong. The weapon lift (pawpnlift)
        // and the arm lift (paarmlift) both use -delta and were both confirmed correct in a
        // headset. All three do the IDENTICAL conversion -- take a stage-relative quantity and
        // express it in CAMERA space -- so they cannot legitimately differ in sign. The head and
        // hand yaws feeding this blend are stage-relative exactly like the hand pose is.
        //
        // Mode 3's sign was judged in-headset while BOTH the weapon and the arms were still
        // double-counting the aim, so that judgement was made through two known-broken terms and
        // is not evidence for anything.
        const float gap = -lock_delta_deg * 0.01745329252f;
        const float cg = std::cos(gap), sg = std::sin(gap);
        const pa::Mat3 gapm{ pa::Vec3{ cg, sg, 0.0f}, pa::Vec3{-sg, cg, 0.0f},
                             pa::Vec3{0.0f, 0.0f, 1.0f} };
        const float cy = std::cos(yaw), sy = std::sin(yaw);
        const pa::Mat3 blendm{ pa::Vec3{ cy, sy, 0.0f}, pa::Vec3{-sy, cy, 0.0f},
                               pa::Vec3{0.0f, 0.0f, 1.0f} };
        if (g_cfg.pa_torso_frame == 7) {
            // Same sign as pa_arm_pitch=2, the one confirmed in-headset: nose-DOWN by the camera
            // pitch, i.e. the inverse of the camera's own pitch.
            const float gp = -cam_pitch_deg * 0.01745329252f;
            const float cp = std::cos(gp), sp = std::sin(gp);
            const pa::Mat3 pitch_gap{ pa::Vec3{ cp, 0.0f, sp}, pa::Vec3{0.0f, 1.0f, 0.0f},
                                      pa::Vec3{-sp, 0.0f, cp} };
            torso_source = pa::multiply(root_basis,
                                        pa::multiply(pitch_gap, pa::multiply(gapm, blendm)));
            stage_source = pa::multiply(root_basis, pa::multiply(pitch_gap, gapm));
        } else {
            torso_source = pa::multiply(root_basis, pa::multiply(gapm, blendm));
            stage_source = pa::multiply(root_basis, gapm);
        }
        have_stage_source = true;
        s_dbg_yaw_hands = yaw * 57.2957795f;
        s_dbg_yaw_head  = yaw_head * 57.2957795f;
    }

    // ---- 5: THE HEAD FRAME WITH THE AIM REMOVED.
    //
    // Mode 3 gives the BODY frame: it subtracts the aim but carries no head term, so the shoulders
    // ignore your head entirely. Mode 1 carries the head but never subtracts the aim, so aim leaks
    // straight through -- that is the "extra yaw" that was reported. This is both at once:
    //
    //     torso = root o yaw(view - camera) o head       (aim removed, THEN head followed)
    //
    // torso_basis_from_root() still keeps YAW ONLY afterwards, so head pitch and roll never swing
    // the shoulders -- elliotttate's original intent ("follows the head's position and yaw but
    // never its pitch or roll"), and the reason looking down does not fold the arms into the view.
    if (g_cfg.pa_torso_frame == 5 && pa::valid_basis(head_basis)) {
        const float gap = lock_delta_deg * 0.01745329252f;
        const float cg = std::cos(gap), sg = std::sin(gap);
        const pa::Mat3 gapm{ pa::Vec3{ cg, sg, 0.0f}, pa::Vec3{-sg, cg, 0.0f},
                             pa::Vec3{0.0f, 0.0f, 1.0f} };
        torso_source = pa::multiply(root_basis, pa::multiply(gapm, head_basis));
    }

    if (g_cfg.pa_torso_frame == 3 || g_cfg.pa_torso_frame == 4) {
        float d = lock_delta_deg;
        if (g_cfg.pa_torso_frame == 4) d = -d;
        const float a = d * 0.01745329252f;
        const float c = std::cos(a), sn = std::sin(a);
        // Yaw about the palette's up axis (+Z), in the forward/left/up triple this folder uses.
        const pa::Mat3 yaw_only{ pa::Vec3{c, sn, 0.0f},
                                 pa::Vec3{-sn, c, 0.0f},
                                 pa::Vec3{0.0f, 0.0f, 1.0f} };
        torso_source = pa::multiply(root_basis, yaw_only);
    }
    // Mode 7 is a full rotation and must NOT be flattened -- that would discard its pitch term.
    const pa::Mat3 torso_basis = (g_cfg.pa_torso_frame == 7)
                                     ? torso_source
                                     : pa::torso_basis_from_root(torso_source);
    if (!pa::valid_basis(torso_basis)) {
        s_drive_stage = "torso basis invalid";
        return false;
    }
    // THE NECK PIVOT (only while tpbody fits its chest to these shoulders, tpbodyneck=1). The shoulders hang a fixed
    // offset below the EYES; the eyes swing ~20 cm forward and down about the neck when you nod, and the shoulders,
    // and the third-person chest fitted to them, went with them. The anchor becomes a neck point -- the eye moved
    // back and down by holsterneckback / holsterneckdown in the HEAD's frame -- lifted back by the same amounts in
    // the BODY's frame, so a level head lands exactly where it always did and only rotation about the neck changes
    // anything (the holsters' construction). Both terms are expressed in the torso basis the shoulders hang off.
    pa::Vec3 neck_shift{0.0f, 0.0f, 0.0f};
    if (neck_pivot && pa::valid_basis(head_basis)) {
        const pa::Vec3& f = head_basis.forward;
        const pa::Vec3& u = head_basis.up;
        pa::Vec3 lf{f.x * u.z - u.x * f.z, f.y * u.z - u.y * f.z, 0.0f};   // the head's level forward
        const float ll = pa::length(lf);
        if (ll > 1e-3f) {
            lf = lf / ll;
            const pa::Vec3 lleft{-lf.y, lf.x, 0.0f};
            const float nd = g_cfg.holster_neck_down * wscale / pa::kMetresPerBlamUnit;
            const float nb = g_cfg.holster_neck_back * wscale / pa::kMetresPerBlamUnit;
            const pa::Vec3 eye_to_neck = f * (-nb) + u * (-nd);   // back and down in the head's frame
            if (have_stage_source) {
                // The head's frame is a stage-frame quantity: map it through the stage basis, which is right
                // whatever way the torso faces (torso_basis carries the head/hands yaw blend on top).
                const pa::Vec3 lift = lf * nb + pa::Vec3{0.0f, 0.0f, nd};
                neck_shift = pa::transform_vector(stage_source, eye_to_neck + lift);
            } else {
                // No stage frame (torso modes 0-5): the torso basis, exact while the torso faces where the head does.
                const pa::Vec3 local{pa::dot(eye_to_neck, lf) + nb, pa::dot(eye_to_neck, lleft), eye_to_neck.z + nd};
                neck_shift = pa::transform_vector(torso_basis, local);
            }
            if (!(std::isfinite(neck_shift.x) && std::isfinite(neck_shift.y) && std::isfinite(neck_shift.z)))
                neck_shift = {0.0f, 0.0f, 0.0f};
        }
    }

    // Where the HAND TARGETS live. The shoulders hang off the head-facing torso; the hands do not:
    // their offsets and orientations are stage-frame quantities already (see s_target_head).
    pa::Mat3 stage_basis = torso_basis;
    if (have_stage_source && !s_target_head) {
        const pa::Mat3 sb = (g_cfg.pa_torso_frame == 7) ? stage_source
                                                        : pa::torso_basis_from_root(stage_source);
        if (pa::valid_basis(sb)) stage_basis = sb;
    }

    // PUBLISH THE TORSO YAW SO THE A/B CAN BE MEASURED RATHER THAN FELT.
    //
    // The question patorsoframe 3-vs-4 exists to answer -- which sign converts aim frame to body
    // frame -- is a coin-flip the code cannot settle by reading itself, and "which felt steadier"
    // has already cost one headset round-trip.
    //
    // WRITTEN HERE, IN THE DETOUR -- not in palettearm_update(). An earlier version of this note
    // claimed the tick read all three yaws "at one instant on one clock"; it does not. This runs
    // on the game's palette build, later in the frame, while the tick samples whatever was last
    // written. The consumer is therefore built to be insensitive to a small lag (it compares sums
    // of MAGNITUDES over a sweep, which a one-frame shift does not change) rather than pretending
    // the lag is not there.
    //
    // THE SEQUENCE COUNTER IS NOT DECORATION. A torso that stops being published reads a delta of
    // exactly zero -- which is indistinguishable from a perfectly body-locked torso, i.e. the
    // RIGHT answer. Without a freshness check the instrument's failure mode is to report success.
    // Yaw first, then the counter, so a reader that sees a new count gets the new yaw.
    g_pa_torso_yaw.store(std::atan2(torso_basis.forward.y, torso_basis.forward.x) * 57.2957795f,
                         std::memory_order_relaxed);
    g_pa_torso_seq.fetch_add(1, std::memory_order_relaxed);

    // ---- THE CHEST ROUTE: rotate the chest node by the torso frame (see s_pa_chest_node).
    // Position untouched (it sits at the root); only its basis turns, so every UE bone that hangs
    // off it -- both shoulders, through their reference offsets -- swings into the body frame.
    // The arms themselves are rotated about this same pivot in the per-hand loop below.
    const bool     chest_route = (s_pa_chest_node >= 0 && s_pa_chest_node < (int)access.node_count &&
                                  s_pa_chest_node != (int)map->root);
    const pa::Vec3 chest_pivot = chest_route ? access.palette[s_pa_chest_node].position
                                             : root_position;
    if (chest_route) {
        const std::uint8_t chest_idx = (std::uint8_t)s_pa_chest_node;
        pa::apply_rigid_delta(access.palette, &chest_idx, 1, torso_basis, chest_pivot);
        static bool s_chest_said = false;
        if (!s_chest_said) {
            s_chest_said = true;
            API::get()->log_info("[Halo-CampE-UEVR] PALETTEARM: chest route ON -- node %d rotated "
                                 "by the torso frame; arms rotated about it (translation anchor off)",
                                 s_pa_chest_node);
        }
    }

    // Which physical hand aims. Asked once, so left-handed play needs no second code path.
    const bool aim_is_right = !g_cfg.aim_left_hand;

    const pa::ArmNodes& aim_arm     = map->arm(aim_is_right);
    const pa::ArmNodes& support_arm = map->arm(!aim_is_right);

    // ---- BOTH HANDS ARE IK'd TO THEIR CONTROLLERS. THE WEAPON IS NOT TOUCHED.
    //
    // The weapon keeps its own calibrated driver (Rig.cpp's controller attachment, carrying
    // grip_deg/grip_yaw/grip_roll, off_x/y/z and the per-weapon wpnoff deltas). Posing it from
    // here instead -- which this briefly did -- discards that calibration and moves the gun off
    // where it was tuned to sit. Since the weapon is calibrated TO the controller, a hand placed
    // at the controller is a hand on the weapon, and the calibration stays the single source of
    // truth for where the gun lives.
    //
    // Each hand uses ITS OWN latched wrist convention. The two wrist bones are mirrored, so one
    // controller-to-bone formula for both puts the left hand in the right hand's frame.
    struct HandPlan {
        const pa::ArmNodes* arm;
        pa::Quat            grip_rotation;
        pa::Vec3            grip_position;
        WristConvention*    conv;
        bool                left_side;   // for the shoulder anchor
        bool                is_aim;
    };

    ::halo::Quat aim_q{tracking.aim_aim_rotation.x, tracking.aim_aim_rotation.y,
                       tracking.aim_aim_rotation.z, tracking.aim_aim_rotation.w};
    // The two-handed swing FOR THE POSE IT IS APPLIED TO. The tick's swing belongs to the tick's
    // poses; applied to poses re-read here, later, it turned the hand with the wrist between ticks
    // and pulled it back onto the hands' line at each tick, so turning the aim grip during a
    // two-handed hold rocked the hand at the tick rate. Re-read poses take the swing rebuilt from
    // the hands now; the tick's snapshot keeps the tick's swing.
    if (tracking_fresh) ::halo::two_hand_bend_orientation_live(&aim_q);
    else                ::halo::two_hand_bend_orientation(&aim_q);

    HandPlan plans[2] = {
        { &aim_arm,     pa::Quat{aim_q.x, aim_q.y, aim_q.z, aim_q.w},
          tracking.aim_grip_position,
          aim_is_right ? &s_conv_right : &s_conv_left, !aim_is_right, true },
        { &support_arm,
          (g_cfg.pa_support_mirror && s_aim_relation.have) ? tracking.support_grip_rotation
          : (s_support_aim ? tracking.support_aim_rotation : tracking.support_grip_rotation),
          tracking.support_grip_position,
          aim_is_right ? &s_conv_left : &s_conv_right, aim_is_right, false },
    };

    // The weapon's rigid carry, hoisted so the SUPPORT hand can ride it during a two-hand hold.
    // Same transform, same frame -- the hand lands on the gun because it is carried by the very
    // delta that put the gun there, not by a second guess at where the gun ended up.
    pa::Mat3 wpn_delta_basis{};
    pa::Vec3 wpn_delta_pos{};
    bool     wpn_delta_valid = false;
    // THE ANIMATION PREFERENCES (pameleeanim / paequipanim / pasprintanim; see Config.hpp), for the
    // weapon in hand (a wpnanim line over the globals). Three gates -- a melee, an equip, a sprint
    // -- each carrying an eased 0..1 weight from the LAST live update (the same for the banks), and
    // one four-mode scheme for all three:
    //   0 = the whole animation with the IK on top: the free support hand JOINS it
    //   1 = the gun hand only: the free support hand stays on its controller, a gripping one at its
    //       rest relation on the gun
    //   2 = the whole animation and NO tracking: every driven node eased back to the stock pose
    //   3 = no animation: the gun and the aim hand HELD to their rest pose, the support hand off
    // Folded into four weights: join / off / stock / hold. `gun_eff_*` is the marker the hands are
    // placed against -- the live marker, or the live marker eased toward its rest pose by `hold`.
    const EffectivePrefs prefs = resolve_prefs(::halo::weapon_offset_current_class());
    // The melee in progress takes the mode of WHERE ITS PRESS CAME FROM (pameleebtnanim for a button).
    const int melee_mode = s_melee_from_button.load(std::memory_order_relaxed) ? prefs.melee_btn_anim
                                                                                : prefs.melee_anim;
    float join_w = 0.0f, off_w = 0.0f, stock_w_all = 0.0f, hold_w = 0.0f;
    float melee_join_w = 0.0f;   // the MELEE gate's own join weight -- see the thrust below
    {
        const struct { int mode; float w; bool is_melee; } gates[3] = {
            { melee_mode,        s_melee.weight,  true  },
            { prefs.equip_anim,  s_equip.weight,  false },
            { prefs.sprint_anim, s_sprint.weight, false },
        };
        for (const auto& g : gates) {
            switch (g.mode) {
                case 0:  join_w = (std::max)(join_w, g.w);
                         if (g.is_melee) melee_join_w = g.w;
                         break;
                case 2:  stock_w_all = (std::max)(stock_w_all, g.w); break;
                case 3:  hold_w = (std::max)(hold_w, g.w); off_w = (std::max)(off_w, g.w); break;
                default: off_w = (std::max)(off_w, g.w); break;                        // 1
            }
        }
    }
    ::halo::features_pa_anim_gates(access.is_capture_bank, join_w, off_w, stock_w_all, hold_w);
    // ---- WHAT A MANUAL RELOAD ASKS OF THE SUPPORT HAND (features_pa_support_hand): a held magazine or
    // shell, the hand on the rack, the game's own reload kept off it. Eased over ~60 ms so a grab closes the
    // hand rather than snapping it; the pull is taken as it comes, because the hand must stay on the part.
    {
        pa::SupportHandAsk ask{};
        ::halo::features_pa_support_hand(access.is_capture_bank, ask);
        s_rh_ask = ask;
        if (!access.is_capture_bank) {
            static std::chrono::steady_clock::time_point s_rh_t{};
            const auto now = std::chrono::steady_clock::now();
            float dt = std::chrono::duration<float>(now - s_rh_t).count();
            s_rh_t = now;
            if (!(dt > 0.0f) || dt > 0.1f) dt = 0.1f;
            const float k = 1.0f - std::exp(-dt / 0.06f);
            const auto ease = [k](float& v, float target) { v += (target - v) * k; if (std::fabs(target - v) < 0.002f) v = target; };
            // The hand was on the gun a moment ago (a two-handed hold the pull has just reset): it is already closed on it.
            const bool from_gun = s_rh_ongun_at.time_since_epoch().count() != 0 &&
                                  std::chrono::duration<float>(now - s_rh_ongun_at).count() < 0.2f;
            if (ask.shape != pa::HeldShape::None && ask.shape != s_rh_shape) {
                // A different hold: from what the hand has now, not from the old shape's weight.
                if (s_rh_shape != pa::HeldShape::None && s_rh_shape_w > 0.0f) s_rh_shape_w = 0.0f;
                else if (s_rh_shape == pa::HeldShape::None && from_gun) {   // starts closed; the hand eases over (kHandOverS)
                    s_rh_shape_w = 1.0f;
                    s_rh_hold_from_gun = true;
                }
                s_rh_shape = ask.shape;
            }
            ease(s_rh_shape_w, ask.shape != pa::HeldShape::None ? 1.0f : 0.0f);
            if (s_rh_shape_w <= 0.0f) s_rh_shape = pa::HeldShape::None;
            if (ask.shape != pa::HeldShape::None) {
                s_rh_finger_pose = ask.finger_pose;   // kept while the shape fades out
                s_rh_finger_pose2 = (ask.finger_pose == ask.grip_pose) ? ask.grip_pose2 : -1;
                s_rh_finger_blend = std::isfinite(ask.grip_blend) ? ask.grip_blend : 0.0f;
                std::snprintf(s_rh_override, sizeof(s_rh_override), "%s", ask.pose_override);
            }
            // A NEW PLACE CROSSFADES with the old one: the old keeps its relation and fades out while the new eases
            // in. Swapping straight to the shotgun pump's place (near nothing unless two-handing) snapped the hand off
            // the shell door back to the controller; making the old fade out FIRST delayed a slide grabbed just after
            // a seat by a third of a second (review 2026-11-13).
            if (ask.place != 0 && ask.place != s_rh_place) {
                if (s_rh_place != 0 && s_rh_place_w > 0.02f) { s_rh_prev_place = s_rh_place; s_rh_prev_w = s_rh_place_w; }
                s_rh_place = ask.place;
                // From a hand that was on the gun the hand-over ease does the blending: the place is taken whole.
                s_rh_place_w = (from_gun && (s_rh_ho_on || s_rh_hold_from_gun) && s_rh_prev_w <= 0.02f) ? 1.0f : 0.0f;
            }
            ease(s_rh_place_w, ask.place != 0 ? 1.0f : 0.0f);
            if (s_rh_place_w <= 0.0f) s_rh_place = 0;
            ease(s_rh_prev_w, 0.0f);
            if (s_rh_prev_w <= 0.0f) s_rh_prev_place = 0;
            if (ask.hoff_apply && pa::finite(ask.hoff_pos) && pa::valid_basis(ask.hoff_basis)) { s_rh_hoff_pos = ask.hoff_pos; s_rh_hoff_basis = ask.hoff_basis; }
            ease(s_rh_hoff_w, ask.hoff_apply ? 1.0f : 0.0f);
            ease(s_rh_rack_w, ask.on_rack ? 1.0f : 0.0f);
            ease(s_rh_noact_w, ask.no_action ? 1.0f : 0.0f);
            s_rh_grip_off = pa::finite(ask.grip_off) ? ask.grip_off : pa::Vec3{};
            if (ask.place != 0) s_rh_pull = std::isfinite(ask.pull_u) ? ask.pull_u : 0.0f;
            if (ask.place == 3) {
                s_rh_path = std::isfinite(ask.path_u) ? std::clamp(ask.path_u, 0.0f, 1.0f) : 0.0f;
                s_rh_path_t0 = ask.path_t0; s_rh_path_ms = ask.path_ms; s_rh_path_onto = ask.path_onto;
            }
            if (ask.place == 2) {
                s_rh_anchor_ok = ask.anchor_ok && pa::finite(ask.anchor); if (s_rh_anchor_ok) s_rh_anchor = ask.anchor;
                s_rh_grip_pose = ask.grip_pose;
                s_rh_grip_pose2 = ask.grip_pose2;
                s_rh_grip_blend = std::isfinite(ask.grip_blend) ? ask.grip_blend : 0.0f;
                s_rh_hgrip_ok = ask.hand_grip_ok && pa::finite(ask.hand_grip_pos) && pa::valid_basis(ask.hand_grip_basis);
                if (s_rh_hgrip_ok) { s_rh_hgrip_pos = ask.hand_grip_pos; s_rh_hgrip_basis = ask.hand_grip_basis; }
            }
            if (ask.place == 4 && pa::finite(ask.rel_pos) && pa::valid_basis(ask.rel_basis)) { s_rh_rel_pos = ask.rel_pos; s_rh_rel_basis = ask.rel_basis; }
            // The gun relation outlives the ask while place 4 fades out (s_rh_place stays 4 until its weight is gone), and over
            // a tick or three the engine could not measure it: dropping it there put the hand back on the controller
            // placement at nearly full weight -- a snap by the whole gun-vs-controller gap at the end of every trusted
            // follow, and a one-tick flick (plus a fresh verdict) mid-follow. Only once the follow has fully ended is the
            // next one checked afresh.
            static int s_rh_gun_miss = 0;
            const bool gun_now = ask.place == 4 && ask.gun_rel_ok && pa::finite(ask.gun_rel_pos) && pa::valid_basis(ask.gun_rel_basis);
            if (gun_now) {
                if (s_rh_gun_rel_ok && ask.gun_rel_key != s_rh_gun_key) s_rh_gun_verdict = 0;   // another weapon: checked afresh
                s_rh_gun_rel_ok = true; s_rh_gun_miss = 0;
                s_rh_gun_rel_pos = ask.gun_rel_pos; s_rh_gun_rel_basis = ask.gun_rel_basis; s_rh_gun_key = ask.gun_rel_key;
            } else if (s_rh_gun_rel_ok && s_rh_place == 4 && (ask.place != 4 || ++s_rh_gun_miss <= 3)) {
                // the last relation stands
            } else {
                s_rh_gun_rel_ok = false; s_rh_gun_miss = 0;
                s_rh_gun_verdict = 0;   // the next follow on a magazine is checked afresh
            }
            // The push follows the shell as it goes in (the engine already eases it); taken as it comes.
            s_rh_push = (ask.shape == pa::HeldShape::ShellPinch && std::isfinite(ask.push_u))
                            ? std::clamp(ask.push_u, 0.0f, 1.0f) : (ask.shape == pa::HeldShape::None ? s_rh_push : 0.0f);
        }
    }
    float    melee_gun_w  = 0.0f;                            // `hold`, once the rest pose is known
    float    melee_left_w = off_w;                           // `off`
    pa::Vec3 gun_eff_pos{};
    pa::Mat3 gun_eff_basis{};
    const float sprint_join_w  = join_w;
    const float sprint_stock_w = stock_w_all;
    const float sprint_hold_w  = hold_w;
    // Mode 2 needs the STOCK pose of every driven node as it was before any of this touched it.
    pa::BlamMatrix4x3 stock_snapshot[pa::kMaxPaletteNodes];
    std::uint8_t      stock_nodes[pa::kMaxPaletteNodes];
    std::size_t       stock_count = 0;
    if (sprint_stock_w > 0.001f) {
        auto keep = [&](std::uint8_t i) {
            if (i == 0 || i >= access.node_count || stock_count >= pa::kMaxPaletteNodes) return;
            for (std::size_t k = 0; k < stock_count; ++k) if (stock_nodes[k] == i) return;
            stock_nodes[stock_count] = i; stock_snapshot[stock_count] = access.palette[i]; ++stock_count;
        };
        for (std::size_t k = 0; k < map->right.shoulder_count; ++k) keep(map->right.shoulder_subtree[k]);
        for (std::size_t k = 0; k < map->left.shoulder_count;  ++k) keep(map->left.shoulder_subtree[k]);
        for (std::size_t k = 0; k < map->weapon_count; ++k) keep(map->weapon_nodes[k]);
        if (chest_route) keep((std::uint8_t)s_pa_chest_node);
    }

    // ---- THE WEAPON BRANCH, carried onto the aim controller. ROUTE (c).
    //
    // ONE rigid transform for nodes {7, 8, 22}, taking the branch from its AUTHORED pose onto where
    // the hand is. Rigid on purpose: everything inside the branch -- recoil, reload, the whole stock
    // animation -- survives untouched, because we move the branch, not its contents.
    //
    // The marker (node 8, the authored "primaryweapon" point) is what lands on the controller, so
    // the gun sits where the ARTIST said it meets the hand. That is the "already authored position"
    // half of the design, and it is why this path needs no grip calibration of its own.
    //
    // Done BEFORE the arms below, so the aim hand IKs to a weapon that has already moved.
    // ---- ROUTE (d): THE UeRig SOLUTION (pawpnrig; see Config.hpp). One rigid transform again, but
    // its target is where RIG MODE would put the gun, not a second calibration of our own. The rig
    // publishes its mesh rotation and weapon point in the BODY frame; stage_basis is the map from
    // that frame into the palette (identity while the mesh is held in the body frame, the inverse
    // camera rotation otherwise), so both mesh modes land the gun in the same place in the world.
    bool rig_carry_done = false;
    if (g_cfg.pa_weapon && g_cfg.pa_wpn_rig && map->weapon_count > 0 &&
        map->weapon_marker != pa::kNoNode) {
        rig_carry_done = true;          // this route OWNS the gun: no fallback to a different fit,
        s_wpn_driven   = false;         // or the gun would hop between two calibrations
        s_wcarry_valid.store(false, std::memory_order_release);   // wpnfix has nothing to capture here
        RigWeaponTarget rt{};
        bool have_rt = false;
        if (s_rigw_valid.load(std::memory_order_acquire) &&
            s_rigw_age.load(std::memory_order_relaxed) <= 4) {
            for (int attempt = 0; attempt < 3 && !have_rt; ++attempt) {
                const std::uint32_t s0 = s_rigw_seq.load(std::memory_order_acquire);
                if (s0 & 1u) continue;
                rt = s_rigw;
                have_rt = (s_rigw_seq.load(std::memory_order_acquire) == s0);
            }
        }
        ::halo::features_pa_rig_target(access.is_capture_bank, have_rt, rt.basis, rt.position);
        const pa::Mat3 stock_w = pa::orthonormal_basis(access.palette[map->weapon_marker]);
        if (have_rt && pa::valid_basis(rt.basis) && pa::valid_basis(stock_w)) {
            // Rig mode rotates the whole MESH by q_gun and lets the engine put the attach point's
            // own authored rotation on top; rotating every weapon node by the same delta is that.
            //
            // FROM THE MESH ORIGIN, not from root_position: the rig measures its weapon point from
            // the attach parent, which is where the mesh origin sits (stock relative location is
            // zero), and that is the palette's own origin -- whatever the root NODE happens to hold.
            const pa::Mat3 delta_basis = pa::multiply(stage_basis, rt.basis);
            const pa::Vec3 desired_pos = pa::transform_vector(stage_basis, rt.position);
            // THE KICK STAYS IN (parecoil). Landing the LIVE marker on the target would cancel the
            // game's recoil translation along with everything else; landing the marker LESS ITS KICK
            // there leaves the kick standing, in the gun's own carried frame. Not while a calibration
            // hold pins the gun, and only the live slot teaches the rest pose.
            const pa::Vec3 marker_now = access.palette[map->weapon_marker].position;
            if (!access.is_capture_bank) {
                // ...published for the scope's virtual rig frame (UE axes: Blam's +Y left -> -Y).
                const float cmk = pa::kMetresPerBlamUnit * 100.0f;
                s_stock_marker_x.store(marker_now.x * cmk, std::memory_order_relaxed);
                s_stock_marker_y.store(-marker_now.y * cmk, std::memory_order_relaxed);
                s_stock_marker_z.store(marker_now.z * cmk, std::memory_order_relaxed);
                // ...and its rest pose as of the last frame (the pass below updates it), same frame.
                if (s_recoil.have_ref) {
                    s_stock_rest_x.store(s_recoil.ref_pos.x * cmk, std::memory_order_relaxed);
                    s_stock_rest_y.store(-s_recoil.ref_pos.y * cmk, std::memory_order_relaxed);
                    s_stock_rest_z.store(s_recoil.ref_pos.z * cmk, std::memory_order_relaxed);
                    const pa::Mat3& b = s_recoil.ref_basis;                // Blam axes: forward / left / up
                    s_stock_rest_fx.store( b.forward.x, std::memory_order_relaxed);   // X column = P.f
                    s_stock_rest_fy.store(-b.forward.y, std::memory_order_relaxed);
                    s_stock_rest_fz.store( b.forward.z, std::memory_order_relaxed);
                    s_stock_rest_rx.store(-b.left.x,    std::memory_order_relaxed);   // Y column = -P.l
                    s_stock_rest_ry.store( b.left.y,    std::memory_order_relaxed);
                    s_stock_rest_rz.store(-b.left.z,    std::memory_order_relaxed);
                    s_stock_rest_ux.store( b.up.x,      std::memory_order_relaxed);   // Z column = P.u
                    s_stock_rest_uy.store(-b.up.y,      std::memory_order_relaxed);
                    s_stock_rest_uz.store( b.up.z,      std::memory_order_relaxed);
                }
                s_stock_rest_valid.store(s_recoil.have_ref, std::memory_order_relaxed);
                s_stock_marker_ticks.store(std::chrono::steady_clock::now().time_since_epoch().count(),
                                           std::memory_order_release);
            }
            pa::Vec3 kick{};
            {
                const bool live = !access.is_capture_bank;
                bool weapon_changed = false;
                if (live && (!s_recoil_have_tag || s_recoil_tag != access.model_tag)) {
                    // The model changed: bank what the old one taught, start the new one from
                    // what it taught before (see Taught), or from nothing if it never has.
                    if (s_recoil_have_tag) taught_bank(s_recoil_tag);
                    const bool known = taught_adopt(access.model_tag);
                    s_sprint.reset();
                    s_recoil_tag = access.model_tag; s_recoil_have_tag = true;
                    weapon_changed = true;
                    s_bake_stable = 0; s_rest_tried = false;
                    strcpy_s(s_prev_model_cls, sizeof(s_prev_model_cls), s_cls_settled);
                    s_stock_model_serial.fetch_add(1, std::memory_order_relaxed);
#if HALO_VR_DEV
                    API::get()->log_info("[Halo-CampE-UEVR] PALETTE MEMORY: model %d in hand -- %s",
                                         (int)access.model_tag,
                                         known ? "its rest pose, hand relations and finger shapes adopted from earlier"
                                               : "never seen before, learning from nothing");
#else
                    (void)known;
#endif
                }
                // THE WEAPON CLASS, settling (see s_bake_stable): a few string compares a frame.
                if (live) {
                    const char* cls = ::halo::weapon_offset_current_class();
                    if (cls != nullptr && cls[0] != 0 && std::strncmp(cls, s_bake_cls, sizeof(s_bake_cls) - 1) == 0) {
                        if (s_bake_stable < 1000000) ++s_bake_stable;
                    } else {
                        std::strncpy(s_bake_cls, cls != nullptr ? cls : "", sizeof(s_bake_cls) - 1);
                        s_bake_cls[sizeof(s_bake_cls) - 1] = 0;
                        s_bake_stable = 0;
                        s_rest_tried  = false;      // a class read late, or a stale one, is looked up again
                    }
                    if (s_bake_stable == 30 && s_bake_cls[0] != 0) strcpy_s(s_cls_settled, sizeof(s_cls_settled), s_bake_cls);
                }
                // A model never seen this session starts from the BAKED rest (kBakedRest), else from what its
                // weapon class taught in an earlier session (halo_vr_restposes.txt), as soon as the class is
                // known to be the new weapon's. The baked rest is also the weapon's HOME, which stops a pause
                // in its draw being learned; a rest already known and far from home is replaced by it.
                if (live && !s_rest_tried && s_bake_cls[0] != 0 &&
                    (s_bake_stable >= 10 || (s_bake_stable >= 2 && std::strcmp(s_bake_cls, s_prev_model_cls) != 0))) {
                    s_rest_tried = true;
                    const char* from = nullptr;
                    // Adopted for another class: the class was still the last weapon's. Its poses go.
                    if (adopted_unproven() && std::strcmp(s_adopt_cls, s_bake_cls) != 0) {
                        s_recoil.reset(); s_action.hand.reset(); s_aim_rest.reset();
                    }
                    const bool fresh = !s_recoil.have_ref && !s_action.hand.have;
                    const BakedRest* b = baked_rest_for(s_bake_cls);
                    if (b != nullptr) {
                        set_home(*b);
                        if (fresh || (s_recoil.have_ref && !s_recoil.near_home(s_recoil.ref_basis))) { adopt_baked(*b, aim_is_right); from = "the baked rest pose"; }
                    } else {
                        s_recoil.have_home = false;
                        if (fresh && g_cfg.pa_rest_memory != 0 && saved_rest_adopt(s_bake_cls)) from = "the rest pose it learned in an earlier session";
                    }
                    if (from != nullptr) strcpy_s(s_adopt_cls, sizeof(s_adopt_cls), s_bake_cls);
#if HALO_VR_DEV
                    if (from != nullptr)
                        API::get()->log_info("[Halo-CampE-UEVR] PALETTE MEMORY: model %d is %s -- %s and hand relations "
                                             "adopted %d frame(s) after it settled (re-anchored by the first still third of a second)",
                                             (int)access.model_tag, s_bake_cls, from, s_bake_stable);
#endif
                }
                const bool frozen = s_rigw_frozen.load(std::memory_order_relaxed);
                const bool had    = s_recoil.have_ref;
                // ...and NOT while a sprint plays: its pose would become "rest" in a second and a half.
                // THE MELEE LUNGE, THROUGH THE SAME DOOR AS RECOIL (pameleethrust, 2026-09-19).
                // The rigid carry pins the weapon marker to the controller, so every authored
                // TRANSLATION is cancelled -- including the punch's thrust, which is why a
                // button melee flipped the Magnum on the spot with no forward travel ("no visible
                // move forward for the hand and weapon"). RecoilPass already lets bounded authored
                // motion through; the lunge is simply bigger than its cap (measured 13-87 cm
                // against parecoilmax = 8). So while a JOINED melee plays, the cap is raised to
                // pameleethrust, faded by the gate's own weight so the door opens and shuts with
                // the animation. The aim hand rides the gun (pahandgun), so both travel together.
                const float thrust_cap_cm = g_cfg.pa_recoil_max_cm +
                    (std::max)(0.0f, g_cfg.pa_melee_thrust_cm - g_cfg.pa_recoil_max_cm) * melee_join_w;
                // The manual reload's shot trim (shotAnimTrimMs): after the recoil the shotgun's shot is its pump,
                // which the hand does itself, so the gun stops following it.
                kick = s_recoil.update(marker_now, stock_w, frozen ? 0.0f : g_cfg.pa_recoil * ::halo::features_pa_shot_recoil_gain(),
                                       thrust_cap_cm * 0.01f, live && !frozen && !s_sprint.active && !s_replay_on);
                if (live) {
                    static std::chrono::steady_clock::time_point s_act_t{};
                    const auto  tnow = std::chrono::steady_clock::now();
                    const float adt  = std::chrono::duration<float>(tnow - s_act_t).count();
                    s_act_t = tnow;
                    // The STOCK support wrist in the STOCK marker's frame: neither has been touched
                    // yet (the carry is applied below, the arms after that).
                    const auto&    swn  = access.palette[support_arm.wrist];
                    const pa::Mat3 minv = pa::transpose(stock_w);
                    [[maybe_unused]] const float was = s_action.weight;
                    // The sprint first: the rest relations below must not learn through one.
                    {
                        // ...and not within two seconds of a reload, melee or throw being asked for.
                        float other = -1.0f;
                        const auto take = [&](float a) { if (a >= 0.0f && (other < 0.0f || a < other)) other = a; };
                        take(pad_age_s(s_pad_reload_ticks)); take(pad_age_s(s_pad_melee_ticks)); take(pad_age_s(s_pad_throw_ticks));
                        s_sprint.update(pad_age_s(s_pad_sprint_ticks), pad_age_s(s_pad_move_ticks), s_recoil, adt, other);
                    }
                    const bool teach = s_recoil.at_rest() && !s_sprint.active && !s_replay_on;
                    s_action.update(s_recoil, pa::transform_vector(minv, swn.position - marker_now),
                                    pa::multiply(minv, pa::orthonormal_basis(swn)),
                                    g_cfg.pa_sup_anim_gate, adt, pad_age_s(s_pad_melee_ticks),
                                    pad_age_s(s_pad_reload_ticks), pad_age_s(s_pad_throw_ticks),
                                    prefs.grenade_trim_s);
                    if (s_sprint.active || s_replay_on) s_action.hand.stable = 0;   // no rest is learned through a sprint or a playback
                    // ...the AIM wrist's rest relation, for the modes that hold it to the gun...
                    const auto& awn = access.palette[aim_arm.wrist];
                    s_aim_rest.learn(teach, pa::transform_vector(minv, awn.position - marker_now),
                                     pa::multiply(minv, pa::orthonormal_basis(awn)));
                    // ...both hands' rest SHAPES, refreshed whenever the gun and that hand are at rest
                    // (a shape captured mid-animation would be held instead of the grip)...
                    aim_on_grip = teach && s_aim_rest.have && s_aim_rest.dev_m < 0.005f && s_aim_rest.stable >= 20;
                    if (aim_on_grip)
                        s_aim_fingers_have = pa::capture_hand_rest(access.palette, aim_arm, s_aim_fingers, pa::kMaxPaletteNodes) || s_aim_fingers_have;
                    if (teach && s_action.hand.have && s_action.hand.dev_m < 0.005f && s_action.hand.stable >= 20) {
                        s_sup_fingers_have = pa::capture_hand_rest(access.palette, support_arm, s_sup_fingers, pa::kMaxPaletteNodes) || s_sup_fingers_have;
                        // ...and the whole support arm at that same rest, for the hidden reload (s_sup_arm_rest).
                        if (pa::capture_arm_rest(access.palette, map->root, support_arm, s_sup_arm_rest, pa::kMaxPaletteNodes)) {
                            s_sup_arm_rest_n = support_arm.shoulder_count; s_sup_arm_rest_tag = access.model_tag; s_sup_arm_rest_have = true;
                        }
                    }
                    // ...and the gates themselves, off the presses the game is being handed. Each
                    // also ends on the OTHER actions' presses: a reload asked for after the swing,
                    // or straight off the draw, is a reload, and the gate would otherwise hold the
                    // free hand off it until the pose rested -- which a reload never lets it do.
                    const float melee_age  = pad_age_s(s_pad_melee_ticks);
                    const float reload_age = pad_age_s(s_pad_reload_ticks);
                    const float throw_age  = pad_age_s(s_pad_throw_ticks);
                    const auto  youngest   = [](float a, float b) { return a < 0.0f ? b : (b < 0.0f ? a : (std::min)(a, b)); };
                    s_melee.update(melee_age, s_recoil, s_action.hand.dev_m, s_action.hand.dev_deg, adt,
                                   youngest(reload_age, throw_age));
                    s_equip.update(pad_age_s(s_pad_swap_ticks), weapon_changed, s_recoil, adt,
                                   youngest(youngest(reload_age, throw_age), melee_age));
                    // What this weapon taught, kept for the next session (saved_rest_offer): all three
                    // rests LEARNED, under a class settled since this model came in, and at rest now: the
                    // reference is blended toward a new rest, and a step of the way there is not one.
                    // Every 16th frame.
                    static unsigned s_offer_n = 0;
                    if (g_cfg.pa_rest_memory != 0 && ((++s_offer_n & 15u) == 0u) && s_bake_stable >= 30 &&
                        !s_recoil.have_home && s_recoil.at_rest() &&
                        s_recoil.have_ref && !s_recoil.remembered && s_action.hand.have && !s_action.hand.remembered &&
                        s_aim_rest.have && !s_aim_rest.remembered && !s_sprint.active && !s_replay_on)
                        saved_rest_offer(s_bake_cls);
#if HALO_VR_DEV
                    // One line as the hand is taken and one as it is given back, with what tripped
                    // it -- the way to tell, from a headset log, whether plain SHOTS tug the hand.
                    static float s_act_peak_m = 0.0f, s_act_peak_deg = 0.0f, s_act_peak_hm = 0.0f, s_act_peak_hd = 0.0f;
                    static std::chrono::steady_clock::time_point s_act_since{};
                    if (s_action.weight > 0.0f) {
                        s_act_peak_m   = (std::max)(s_act_peak_m,   s_recoil.last_moved_m);
                        s_act_peak_deg = (std::max)(s_act_peak_deg, s_recoil.last_turned_deg);
                        s_act_peak_hm  = (std::max)(s_act_peak_hm,  s_action.hand.dev_m);
                        s_act_peak_hd  = (std::max)(s_act_peak_hd,  s_action.hand.dev_deg);
                    }
                    if (was <= 0.0f && s_action.weight > 0.0f) s_act_since = tnow;
                    // ...and the sprint's own line, once per sprint (the PEAK over the sprint: the
                    // value as it ends is the gun nearly home again, and read as "2 cm" once).
                    static bool  s_spr_was = false;
                    static float s_spr_peak_m = 0.0f, s_spr_peak_deg = 0.0f;
                    static std::chrono::steady_clock::time_point s_spr_since{};
                    if (!s_spr_was && s_sprint.active) { s_spr_since = tnow; s_spr_peak_m = s_spr_peak_deg = 0.0f; }
                    if (s_sprint.active) {
                        s_spr_peak_m   = (std::max)(s_spr_peak_m,   s_recoil.last_moved_m);
                        s_spr_peak_deg = (std::max)(s_spr_peak_deg, s_recoil.last_turned_deg);
                    }
                    if (s_spr_was && !s_sprint.active) {
                        API::get()->log_info("[Halo-CampE-UEVR] PALETTE SPRINT: a sprint played for %.2f s "
                                             "(gun up to %.1f cm / %.0f deg from rest; pasprintanim %d for %s)",
                                             std::chrono::duration<float>(tnow - s_spr_since).count(),
                                             s_spr_peak_m * 100.0f, s_spr_peak_deg,
                                             prefs.sprint_anim,
                                             ::halo::weapon_offset_current_class() ? ::halo::weapon_offset_current_class() : "");
                    }
                    s_spr_was = s_sprint.active;
                    // One line per RELOAD press with everything the free hand's hand-over depends
                    // on, so a headset log can say WHY a reload did not take the hand ("sometimes
                    // it will play when I am not gripping with left hand, sometimes it does").
                    static float s_reload_age_was = -1.0f;
                    {
                        const bool edge = reload_age >= 0.0f && reload_age < 0.05f &&
                                          (s_reload_age_was < 0.0f || s_reload_age_was > 0.3f);
                        if (edge) {
                            API::get()->log_info("[Halo-CampE-UEVR] PALETTE RELOAD PRESS: rest pose %s, hand relation %s, "
                                                 "action w=%.2f%s, melee gate %.2f, equip gate %.2f%s, sprint %d | "
                                                 "off %.2f hold %.2f join %.2f (pasupanim %d, melee %d equip %d sprint %d) | model %d",
                                                 !s_recoil.have_ref ? "NONE" : (s_recoil.remembered ? "remembered" : "learned"),
                                                 !s_action.hand.have ? "NONE" : (s_action.hand.remembered ? "remembered" : "learned"),
                                                 s_action.weight, s_action.home_cut ? " (cut, waiting for home)" : "",
                                                 s_melee.weight, s_equip.weight,
                                                 !s_equip.active ? "" : (s_equip.draw ? " (draw)" : " (put-away)"),
                                                 s_sprint.active ? 1 : 0, off_w, hold_w, join_w,
                                                 prefs.sup_anim, melee_mode, prefs.equip_anim, prefs.sprint_anim,
                                                 (int)access.model_tag);
                        }
                        s_reload_age_was = reload_age;
                    }
                    // One line as a draw or put-away starts and one as it ends: the mode in force, whether a
                    // rest pose was there to hold the gun to (mode 3 needs one), and how far the hold engaged.
                    {
                        static bool  s_eq_was = false;
                        static float s_eq_peak_hold = 0.0f;
                        if (s_equip.active && !s_eq_was) {
                            s_eq_peak_hold = 0.0f;
                            API::get()->log_info("[Halo-CampE-UEVR] PALETTE EQUIP: %s starts -- equip mode %d, rest pose %s, model %d",
                                                 s_equip.draw ? "draw" : "put-away", prefs.equip_anim,
                                                 !s_recoil.have_ref ? "NONE" : (s_recoil.remembered ? "remembered" : "learned"),
                                                 (int)access.model_tag);
                        }
                        // A swap's put-away lasts until the next weapon's model appears; from there it is that weapon's
                        // draw, under that weapon's mode. Report each half on its own.
                        if (s_equip.active && s_eq_was && weapon_changed) {
                            API::get()->log_info("[Halo-CampE-UEVR] PALETTE EQUIP: next weapon drawn (model %d) -- equip mode %d, "
                                                 "rest pose %s; the put-away before it peaked at hold %.2f",
                                                 (int)access.model_tag, prefs.equip_anim,
                                                 !s_recoil.have_ref ? "NONE" : (s_recoil.remembered ? "remembered" : "learned"),
                                                 s_eq_peak_hold);
                            s_eq_peak_hold = 0.0f;
                        }
                        // The hold APPLIED: mode 3 holds only with a rest pose to hold to.
                        if (s_equip.active) s_eq_peak_hold = (std::max)(s_eq_peak_hold, s_recoil.have_ref ? hold_w : 0.0f);
                        if (!s_equip.active && s_eq_was) {
                            API::get()->log_info("[Halo-CampE-UEVR] PALETTE EQUIP: ends -- peak hold %.2f since the last line "
                                                 "(1 = the gun held at rest, 0 = the animation played), rest pose %s", s_eq_peak_hold,
                                                 !s_recoil.have_ref ? "NONE" : (s_recoil.remembered ? "remembered" : "learned"));
                        }
                        s_eq_was = s_equip.active;
                    }
                    // The row kBakedRest is filled from: once per weapon class per session, the
                    // first time all three rest poses are LEARNED (not adopted). Paste it in.
                    static char s_bake_said[128] = {0};
                    if (s_recoil.have_ref && !s_recoil.remembered && s_action.hand.have && !s_action.hand.remembered &&
                        s_aim_rest.have && !s_aim_rest.remembered) {
                        const char* cls = ::halo::weapon_offset_current_class();
                        if (cls != nullptr && cls[0] != 0 && std::strncmp(cls, s_bake_said, sizeof(s_bake_said) - 1) != 0) {
                            std::strncpy(s_bake_said, cls, sizeof(s_bake_said) - 1);
                            s_bake_said[sizeof(s_bake_said) - 1] = 0;
                            char v[12][48];
                            const pa::Vec3 vs[12] = {
                                s_recoil.ref_pos, s_recoil.ref_basis.forward, s_recoil.ref_basis.left, s_recoil.ref_basis.up,
                                s_action.hand.pos, s_action.hand.basis.forward, s_action.hand.basis.left, s_action.hand.basis.up,
                                s_aim_rest.pos, s_aim_rest.basis.forward, s_aim_rest.basis.left, s_aim_rest.basis.up };
                            for (int k = 0; k < 12; ++k) std::snprintf(v[k], sizeof(v[k]), "{%.6ff,%.6ff,%.6ff}", vs[k].x, vs[k].y, vs[k].z);
                            API::get()->log_info("[Halo-CampE-UEVR] PALETTE REST BAKE: { \"%s\", %s, %s, %s, %s,  %s, %s, %s, %s,  %s, %s, %s, %s },",
                                                 cls, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10], v[11]);
                        }
                    }
                    if (was > 0.0f && s_action.weight <= 0.0f && prefs.sup_anim != 0) {
                        API::get()->log_info("[Halo-CampE-UEVR] PALETTE ANIM: the support hand joined an authored "
                                             "action for %.2f s (gun up to %.1f cm / %.0f deg from rest, off hand up "
                                             "to %.1f cm / %.0f deg from its hold; gate x%.2f, equip %d, melee mode %d, "
                                             "melee gate %.2f)",
                                             std::chrono::duration<float>(tnow - s_act_since).count(),
                                             s_act_peak_m * 100.0f, s_act_peak_deg, s_act_peak_hm * 100.0f,
                                             s_act_peak_hd, g_cfg.pa_sup_anim_gate, prefs.equip_anim,
                                             melee_mode, s_melee.weight);
                        s_act_peak_m = s_act_peak_deg = s_act_peak_hm = s_act_peak_hd = 0.0f;
                    }
#endif
                }
#if HALO_VR_DEV
                if (live) {
                    const float cmk = pa::kMetresPerBlamUnit * 100.0f;
                    if (!had && s_recoil.have_ref) {
                        API::get()->log_info("[Halo-CampE-UEVR] PALETTE RECOIL: rest pose learned for model "
                                             "%d: marker at (%.1f,%.1f,%.1f) cm; kicks back along the barrel "
                                             "now ride through the carry (parecoil=%.2f, max %.1f cm)",
                                             (int)access.model_tag, s_recoil.ref_pos.x * cmk,
                                             s_recoil.ref_pos.y * cmk, s_recoil.ref_pos.z * cmk,
                                             g_cfg.pa_recoil, g_cfg.pa_recoil_max_cm);
                    }
                    const float out_cm = s_recoil.last_back_m * 100.0f;
                    if (out_cm > s_dbg_recoil_peak_cm.load(std::memory_order_relaxed))
                        s_dbg_recoil_peak_cm.store(out_cm, std::memory_order_relaxed);
                    static std::uint32_t s_rn = 0;
                    if (((++s_rn) % 180u) == 0u) {
                        const float peak = s_dbg_recoil_peak_cm.exchange(0.0f, std::memory_order_relaxed);
                        if (peak > 0.2f)
                            API::get()->log_info("[Halo-CampE-UEVR] PALETTE RECOIL: up to %.1f cm let through "
                                                 "in the last 3 s (parecoil=%.2f, max %.1f cm)",
                                                 peak, g_cfg.pa_recoil, g_cfg.pa_recoil_max_cm);
                    }
                }
#endif
            }
            // MODE 3, applied: the gun held to its rest pose while the animation plays. The weapon
            // nodes are moved from the live marker onto the eased one BEFORE the carry (a rigid
            // transform, so whatever animates inside the gun keeps doing so) and the kick is faded
            // with it. Needs a rest pose: the draw of a new weapon has none yet, so it plays.
            gun_eff_pos   = marker_now;
            gun_eff_basis = stock_w;
            // THE SHOT TRIM HOLDS IT TOO (shotAnimTrimMs). This carry keeps the marker's authored ROTATION on top of the
            // controller by design, and RecoilPass only ever cancels translation, so after the trim the shotgun still
            // took its shot animation's hidden pump as a turn: the stock marker pitches up ~12 deg 0.5-1.0 s after the
            // shot (handrec-03; user 2026-11-13: "I was still seeing the weapon pitch up from the hidden pump"). From
            // the cut the gun is held at its rest pose, the same hold mode 3 gives a melee, faded in with the cut.
            const float trim_hold_w = 1.0f - ::halo::features_pa_shot_recoil_gain();
            melee_gun_w   = s_recoil.have_ref ? (std::max)(sprint_hold_w, trim_hold_w) : 0.0f;
            if (melee_gun_w > 0.001f) {
                gun_eff_pos   = marker_now + (s_recoil.ref_pos - marker_now) * melee_gun_w;
                gun_eff_basis = pa::slerp_basis(stock_w, s_recoil.ref_basis, melee_gun_w);
                const pa::Mat3 tb = pa::multiply(gun_eff_basis, pa::transpose(stock_w));
                const pa::Vec3 tp = gun_eff_pos - pa::transform_vector(tb, marker_now);
                if (pa::valid_basis(tb) && pa::finite(tp)) {
                    pa::apply_rigid_transform(access.palette, map->weapon_nodes, map->weapon_count, tb, tp);
                    kick = kick * (1.0f - melee_gun_w);
                } else {
                    gun_eff_pos = marker_now; gun_eff_basis = stock_w; melee_gun_w = 0.0f;
                }
            }
            const pa::Vec3 carried =
                pa::transform_vector(delta_basis, gun_eff_pos - kick);
            const pa::Vec3 delta_pos{desired_pos.x - carried.x, desired_pos.y - carried.y,
                                     desired_pos.z - carried.z};
            const float reach = pa::length(desired_pos - root_position);
            if (pa::valid_basis(delta_basis) && std::isfinite(reach) && reach < kWeaponReachMax) {
                pa::apply_rigid_transform(access.palette, map->weapon_nodes, map->weapon_count,
                                          delta_basis, delta_pos);
                s_dbg_wpn_x = desired_pos.x; s_dbg_wpn_y = desired_pos.y;
                s_dbg_wpn_z = desired_pos.z; s_dbg_wpn_ok = true;
                wpn_delta_basis = delta_basis;
                wpn_delta_pos   = delta_pos;
                wpn_delta_valid = true;
                s_wpn_driven = true;
                s_dbg_wpn_reach = reach * pa::kMetresPerBlamUnit * 100.0f;
            }
        }
        if (!access.is_capture_bank) {
            const bool now = wpn_delta_valid;
            if (now != s_rigw_used.exchange(now, std::memory_order_relaxed)) {
                if (now) {
                    const pa::Vec3& am = access.palette[map->weapon_marker].position;   // already carried
                    const float cm = pa::kMetresPerBlamUnit * 100.0f;
                    API::get()->log_info("[Halo-CampE-UEVR] PALETTE RIG CARRY: attach node now at "
                                         "(%.1f,%.1f,%.1f) cm, rig target (%.1f,%.1f,%.1f) cm, palette "
                                         "root node at (%.1f,%.1f,%.1f) cm  [Blam axes: +Y is LEFT]",
                                         am.x * cm, am.y * cm, am.z * cm,
                                         rt.position.x * cm, rt.position.y * cm, rt.position.z * cm,
                                         root_position.x * cm, root_position.y * cm, root_position.z * cm);
                }
                API::get()->log_info(now
                    ? "[Halo-CampE-UEVR] PALETTE RIG CARRY: the weapon is placed by the UeRig solution "
                      "(grip trim, mount and per-weapon offsets apply as in rig mode)"
                    : "[Halo-CampE-UEVR] PALETTE RIG CARRY: no rig weapon target (origin hold, rigmode "
                      "!= 3, or the rig block is not running) -- the gun stays at its stock pose");
            }
        }
    }
    if (!rig_carry_done &&
        g_cfg.pa_weapon && map->weapon_count > 0 && map->weapon_marker != pa::kNoNode) {
        const pa::Mat3 wctrl = xr_rotation_to_blam_basis(
            pa::normalized(composition * pa::Quat{aim_q.x, aim_q.y, aim_q.z, aim_q.w}));
        const pa::Mat3 stock_w = pa::orthonormal_basis(access.palette[map->weapon_marker]);
        if (pa::valid_basis(wctrl) && pa::valid_basis(stock_w)) {
            // GRIP TRIM, in the controller's own frame, so it reads as "rotate the gun in my hand"
            // rather than "rotate it about the camera". Applied on the RIGHT of the controller basis
            // for exactly that reason -- on the left it would swing the gun around the view instead.
            pa::Mat3 wgrip = wctrl;
            if (g_cfg.pa_wpn_yaw != 0.0f || g_cfg.pa_wpn_pitch != 0.0f || g_cfg.pa_wpn_roll != 0.0f) {
                const float cy = std::cos(g_cfg.pa_wpn_yaw   * 0.01745329252f);
                const float sy = std::sin(g_cfg.pa_wpn_yaw   * 0.01745329252f);
                const float cp = std::cos(g_cfg.pa_wpn_pitch * 0.01745329252f);
                const float sp = std::sin(g_cfg.pa_wpn_pitch * 0.01745329252f);
                const float cr = std::cos(g_cfg.pa_wpn_roll  * 0.01745329252f);
                const float sr = std::sin(g_cfg.pa_wpn_roll  * 0.01745329252f);
                const pa::Mat3 yawm  { pa::Vec3{ cy, sy, 0.0f}, pa::Vec3{-sy, cy, 0.0f},
                                       pa::Vec3{0.0f, 0.0f, 1.0f} };
                const pa::Mat3 pitchm{ pa::Vec3{ cp, 0.0f, sp}, pa::Vec3{0.0f, 1.0f, 0.0f},
                                       pa::Vec3{-sp, 0.0f, cp} };
                const pa::Mat3 rollm { pa::Vec3{1.0f, 0.0f, 0.0f}, pa::Vec3{0.0f, cr, sr},
                                       pa::Vec3{0.0f, -sr, cr} };
                wgrip = pa::multiply(wctrl, pa::multiply(yawm, pa::multiply(pitchm, rollm)));
            }

            // ---- THE PER-WEAPON RIGID DELTA (wpnfix), composed onto that global trim.
            //
            // Same right-multiply, one factor later, and its translation is carried by the trimmed
            // basis -- see the WeaponCarry note at the top of this file for the full chain. The
            // entry itself is resolved on the GAME thread (weapon_fix_tick) and published: finding
            // it needs the held weapon's class name, and reflection has no business running inside
            // this detour.
            //
            // BOTH HALVES OR NEITHER. If the composed basis is not a rotation the delta is dropped
            // whole rather than applying its translation against an untrimmed orientation, which
            // would move the gun somewhere neither value describes.
            pa::Mat3 wgrip_w = wgrip;
            pa::Vec3 wfix_shift{0.0f, 0.0f, 0.0f};
            if (s_wfix_have.load(std::memory_order_acquire)) {
                const pa::Mat3 composed = pa::multiply(wgrip, s_wfix_rot);
                if (pa::valid_basis(composed)) {
                    wgrip_w    = composed;
                    wfix_shift = pa::transform_vector(wgrip, s_wfix_pos);
                }
            }

            // ---- THE BARREL LOCK, LAST OF THE ORIENTATION STAGES AND BEFORE THE PUBLISH.
            //
            // Constrain the carry so the gun points where it shoots. Full rationale and the
            // coarse/fine split against wpnfix: Config.hpp pa_barrel_lock. Three facts decide
            // everything about this block:
            //
            // 1. THE ORDER. AFTER the global trim and wpnfix, not before. Both were solved as "what
            //    puts the barrel on the ray", so locking first and trimming after would apply each
            //    correction twice and every captured wpnfix in the wild would become wrong.
            //    blindcowboy24 locks first because his gripfix is a separate global capture; ours
            //    is the same knob, so ours goes last. Nothing already stored changes meaning.
            //
            // 2. IT MUST BE UPSTREAM OF s_wcarry. He measured the alternative and it is nasty
            //    (BlamPalette.cpp:1555): if the capture latches a pose the lock has not touched
            //    while the player aligns to the one on screen, the solve measures the LOCK'S OWN
            //    correction and writes it into the per-weapon file -- 7.6 -> 23.8 degrees in one
            //    hold on his build, and then the lock silently quits at its cap. Publishing the
            //    LOCKED basis makes both sides of the solve on-ray poses, so a capture can only
            //    ever move the roll and the position -- the two things the player can actually see.
            //
            // 3. ORIENTATION ONLY. wfix_shift above is deliberately left alone: the lock is a few
            //    degrees of dynamic correction, and feeding it into the position would make the gun
            //    twitch in place every time the aim drive's filter lagged. His does the same -- his
            //    hand_cm never sees the lock.
            //
            // COST: two 3x3 transforms, a dot and an acos, on the frames where a weapon is carried.
            //
            // MEASURED IN DEV BUILDS EVEN WHEN THE LOCK IS OFF, which is the point of the `|| DEV`:
            // the residual it WOULD correct is the number that says whether this build's stock pose
            // really points down the camera forward, and it has to be readable before anyone flips
            // the switch. Nothing is written to the pose unless the switch is on.
            if (g_cfg.pa_barrel_lock || HALO_VR_DEV) {
                // THE BARREL, in the marker bone's own frame, read off the pose the game itself
                // just produced. In the stock pose the gun points down the camera forward (that is
                // what makes hipfire work), so the barrel's bone-frame direction is the camera
                // forward brought into that frame -- and stock_w and root_basis are both palette
                // quantities from THIS frame, so there is no staleness and no frame to convert.
                const pa::Vec3 beta =
                    pa::transform_vector(pa::transpose(stock_w), root_basis.forward);
                // THE AIM RAY, in the STAGE frame that wgrip_w lives in.
                //
                //   desired_basis = root_basis * gapm * wgrip_w      (see the lift below)
                //   aim (palette) = root_basis.forward
                //   => aim (stage) = (root_basis * gapm)^T * root_basis.forward
                //                  = gapm^T * X = (cos gap, -sin gap, 0)
                //
                // gapm is the lock-gap yaw the lift applies; its transpose's forward column is that
                // pair, which is why this needs two lines rather than a matrix. IT MUST TRACK THE
                // LIFT: same pa_wpn_lift gate, same sign, same g_view_lock_delta. Dropping the gap
                // would lock to the VIEW's forward instead of the CAMERA's, and those differ by the
                // lock gap -- measured at 98-125 degrees on this title, not a rounding error.
                const float bl_gap = (g_cfg.pa_wpn_lift != 0)
                    ? -lock_delta_deg * 0.01745329252f
                    : 0.0f;
                pa::Vec3 aim_stage{std::cos(bl_gap), -std::sin(bl_gap), 0.0f};
                if (mesh_body) {
                    // BODY-FRAME PALETTE: the stage frame is the palette frame, level, so the aim
                    // ray is the camera's own direction in it -- the lock gap as a yaw AND the
                    // camera pitch, neither of which the frame carries any more.
                    const float ay = aim_delta_deg * 0.01745329252f;
                    const float ap = aim_pitch_deg * 0.01745329252f;
                    aim_stage = pa::Vec3{std::cos(ap) * std::cos(ay), std::cos(ap) * std::sin(ay),
                                         std::sin(ap)};
                }
                const pa::Vec3 barrel_stage = pa::transform_vector(wgrip_w, beta);
                const pa::Mat3 locked = pa::multiply(
                    pa::barrel_lock_correction(barrel_stage, aim_stage,
                                               g_cfg.pa_barrel_full, g_cfg.pa_barrel_release),
                    wgrip_w);
                // GATED ON THE CONFIG, NOT ON THE ENCLOSING `if`. A dev build enters this block
                // unconditionally to publish the residual below; letting the write follow it would
                // make the diagnostic change what is drawn, which is the exact failure the whole
                // HALO_VR_DEV split exists to prevent.
                //
                // Same both-halves-or-neither rule as the wpnfix compose above: a correction that
                // did not come out a rotation leaves the gun exactly where it already was.
                if (g_cfg.pa_barrel_lock && pa::valid_basis(locked)) wgrip_w = locked;

                // #if, not HALO_VR_DEV_ONLY(): a function-like macro splits its argument on any
                // comma not inside PARENTHESES, and braces do not protect one. Same trap, and the
                // same one-line fix, as the smoke-test lift further up this file.
#if HALO_VR_DEV
                {
                    const pa::Vec3 bn = pa::normalized(barrel_stage);
                    float al = pa::dot(bn, aim_stage);
                    al = al < -1.0f ? -1.0f : (al > 1.0f ? 1.0f : al);
                    const float off = (pa::length_squared(bn) < 0.8f)
                        ? -1.0f : std::acos(al) * 57.2957795131f;
                    s_dbg_barrel_off.store(off, std::memory_order_relaxed);
                    // The fade's own answer, re-derived from `off` rather than plumbed out of the
                    // pure function -- keeping barrel_lock_correction() single-valued is what lets
                    // Verify-PaletteArm.ps1 test it without a diagnostics parameter.
                    const float f0 = g_cfg.pa_barrel_full;
                    const float f1 = g_cfg.pa_barrel_release;
                    float str = 0.0f;
                    if (off >= 0.0f && f0 > 0.0f) {
                        str = (f1 > f0) ? (1.0f - pa::smoothstep(f0, f1, off))
                                        : ((off <= f0) ? 1.0f : 0.0f);
                    }
                    s_dbg_barrel_str.store(g_cfg.pa_barrel_lock ? str : 0.0f,
                                           std::memory_order_relaxed);
                }
#endif
            }

            // The stage-frame hand, BEFORE the lock-gap lift -- the frame the delta and the capture
            // both live in. Hoisted above the lift so the freeze below can substitute for it.
            const pa::Vec3 dxr = pa::rotate(composition,
                                            tracking.aim_grip_position - tracking.hmd_position);
            pa::Vec3 stage_pos = xr_to_blam(dxr) / pa::kMetresPerBlamUnit + wfix_shift;

            // PUBLISH THE LIVE CARRY, before the freeze can replace it. This is the pair the
            // capture edge differences against; publishing the frozen values instead would make
            // every hold solve to identity, which looks exactly like a gesture that does nothing.
            s_wcarry.basis  = wgrip_w;
            s_wcarry.offset = stage_pos;
            s_wcarry_valid.store(true, std::memory_order_release);

            // ---- THE CAPTURE FREEZE, in the STAGE frame.
            //
            // Hold the weapon on the stage-frame pose it had at key-down and let the player bring
            // their controller onto it. Stage frame is the whole trick: our aim drive moves the
            // GAME CAMERA from this same controller, so a camera-space latch would ride every aim
            // motion the alignment itself causes -- blindcowboy24 measured exactly that ("my camera
            // was changing the position/rotation of it slightly") and had to move his freeze into
            // world space to escape it. Ours never enters camera space: the lift that follows is
            // the same one the live carry uses, so a stationary stage-frame pose renders as
            // stationary in the world for precisely the reason the live carry does not swim.
            //
            // And the SOLVE is immune either way -- both sides of it are stage-frame quantities, so
            // it is exact even if the lift's sign were wrong. A wrong lift would make the frozen gun
            // visibly drift while you align to it, which is a thing you can see, not a silent error.
            if (s_wfreeze_active.load(std::memory_order_acquire)) {
                if (pa::valid_basis(s_wfreeze.basis)) {
                    wgrip_w   = s_wfreeze.basis;
                    stage_pos = s_wfreeze.offset;
                }
            }

            // LIFT THE ROOM-FRAME HAND INTO THE CAMERA FRAME BY THE LOCK GAP ONLY.
            // See Config.hpp pa_wpn_lift: lifting by the full camera yaw double-counts the aim,
            // because our own aim drive wrote that camera yaw from this same controller.
            pa::Mat3 lifted = wgrip_w;
            if (g_cfg.pa_wpn_lift != 0) {
                const float gap = -lock_delta_deg * 0.01745329252f;  // camera-view
                const float cg = std::cos(gap), sg = std::sin(gap);
                const pa::Mat3 gapm{ pa::Vec3{ cg, sg, 0.0f}, pa::Vec3{-sg, cg, 0.0f},
                                     pa::Vec3{0.0f, 0.0f, 1.0f} };
                lifted = pa::multiply(gapm, wgrip_w);
            }
            const pa::Mat3 desired_basis = pa::multiply(root_basis, lifted);
            // THE POSITION HALF OF THE LIFT. This was missing while the ORIENTATION half was
            // applied, so the gun pointed correctly but sat in the wrong PLACE by an amount
            // proportional to the lock gap.
            //
            // Reported as: "snap turn gives no drift, but physically yawing with the controller in
            // hand makes the weapon drift away from the controller and the hands." That asymmetry
            // is the tell. A snap turn moves g_turn_offset, which shifts view AND camera together
            // and leaves the gap unchanged. Physically yawing rotates the CONTROLLER too, which
            // moves the aim, which moves the camera -- so the gap changes, and an error
            // proportional to the gap only shows up in that case.
            //
            // The arms already got both halves (see arm_gap below); the weapon only got one.
            pa::Vec3 dbl = stage_pos;
            if (g_cfg.pa_wpn_lift != 0) {
                const float gp = -lock_delta_deg * 0.01745329252f;
                const float cp = std::cos(gp), sp = std::sin(gp);
                const pa::Mat3 gpm{ pa::Vec3{ cp, sp, 0.0f}, pa::Vec3{-sp, cp, 0.0f},
                                    pa::Vec3{0.0f, 0.0f, 1.0f} };
                dbl = pa::transform_vector(gpm, dbl);
            }
            const pa::Vec3 desired_pos =
                root_position + pa::transform_vector(root_basis, dbl);

            const pa::Mat3 delta_basis = pa::multiply(desired_basis, pa::transpose(stock_w));
            const pa::Vec3 carried =
                pa::transform_vector(delta_basis, access.palette[map->weapon_marker].position);
            const pa::Vec3 delta_pos{desired_pos.x - carried.x,
                                     desired_pos.y - carried.y,
                                     desired_pos.z - carried.z};

            // REFUSE ANYTHING OUTSIDE ARM'S REACH before writing. blindcowboy24 records a crash
            // from a sleeping controller reading (0,0,0), which turns the offset into the negated
            // head position and produces a 2.4 m "hand" -- finite, plausible-looking, and fatal.
            // One bad frame is enough, so this is checked on the DESTINATION, not after the fact.
            const float reach = pa::length(desired_pos - root_position);
            if (pa::valid_basis(delta_basis) && std::isfinite(reach) && reach < kWeaponReachMax) {
                pa::apply_rigid_transform(access.palette, map->weapon_nodes, map->weapon_count,
                                          delta_basis, delta_pos);
                s_dbg_wpn_x = desired_pos.x; s_dbg_wpn_y = desired_pos.y;
                s_dbg_wpn_z = desired_pos.z; s_dbg_wpn_ok = true;
                wpn_delta_basis = delta_basis;
                wpn_delta_pos   = delta_pos;
                wpn_delta_valid = true;
                s_wpn_driven = true;
                s_dbg_wpn_reach = reach * pa::kMetresPerBlamUnit * 100.0f;
            } else {
                s_wpn_driven = false;
            }
        }
    }

    bool any_posed = false;
    bool support_posed = false;
    pa::Vec3 aim_stock_wrist{};          // the AIM hand's authored wrist, for the cupped-stance test
    bool     have_aim_stock = false;
    for (int i = 0; i < 2; ++i) {
        const HandPlan& plan = plans[i];
        const int arm_bit = plan.is_aim ? 1 : 2;
        if ((g_cfg.pa_arms & arm_bit) == 0) { HALO_VR_DEV_ONLY(if (!plan.is_aim) ++s_bail[0];); continue; }
        if (!plan.is_aim && !tracking.support_valid) { HALO_VR_DEV_ONLY(++s_bail[1];); continue; }

        pa::Mat3 controller =
            xr_rotation_to_blam_basis(pa::normalized(composition * plan.grip_rotation));
        if (!pa::valid_basis(controller)) { HALO_VR_DEV_ONLY(if (!plan.is_aim) ++s_bail[2];); continue; }

        // THE STAGE-FRAME HAND OFFSET, HOISTED ABOVE THE LIFT.
        //
        // Identical arithmetic to the delta_xr/delta_blam pair this used to compute further down --
        // it is only moved, so that the support-hand fix and its freeze below have a pose PAIR
        // (basis + offset) to act on in the same frame, before either gap rotates it. The lift is
        // re-applied at the original site and nothing about the aim hand changes.
        pa::Vec3 stage_off =
            xr_to_blam(pa::rotate(composition, plan.grip_position - tracking.hmd_position)) * wscale /
            pa::kMetresPerBlamUnit;
        // ...plus where you are standing, so the pair reads (grip - standing origin) -- the same
        // anchor the shoulders just took. See the body shift above.
        stage_off = stage_off + body_shift;

        // ---- THE SUPPORT-HAND RIGID FIX, and its capture freeze. SUPPORT HAND ONLY.
        //
        // Composed exactly as the weapon fix is (see the statics at the top of this file): the
        // rotation RIGHT-multiplies, so it reads as "rotate the hand on my controller" rather than
        // "swing it around the view", and the translation is carried by the UNTRIMMED basis, which
        // is what makes the two one rigid attachment instead of two knobs that interact.
        //
        // BOTH HALVES OR NEITHER, same rule as the weapon: a composed basis that is not a rotation
        // drops the whole delta rather than shifting the hand against an untrimmed orientation, and
        // lands it somewhere neither value describes.
        if (!plan.is_aim) {
            if (s_hfix_have.load(std::memory_order_acquire)) {
                const pa::Mat3 composed = pa::multiply(controller, s_hfix_rot);
                if (pa::valid_basis(composed)) {
                    stage_off  = stage_off + pa::transform_vector(controller, s_hfix_pos);
                    controller = composed;
                }
            }
            // PUBLISH THE LIVE PAIR BEFORE THE FREEZE CAN REPLACE IT. Publishing the frozen values
            // instead would make every hold solve to identity -- indistinguishable from a gesture
            // that does nothing, which is the failure the weapon fix's note records paying for.
            s_hcarry.basis  = controller;
            s_hcarry.offset = stage_off;
            s_hcarry_valid.store(true, std::memory_order_release);

            if (s_hfreeze_active.load(std::memory_order_acquire) &&
                pa::valid_basis(s_hfreeze.basis)) {
                controller = s_hfreeze.basis;
                stage_off  = s_hfreeze.offset;
            }
        }

        // LIFT BY THE LOCK GAP ONLY -- see Config.hpp pa_arm_lift. Lifting by the full camera yaw
        // double-counts the aim, because our aim drive wrote that camera yaw from this controller.
        pa::Mat3 arm_gap{ pa::Vec3{1.0f, 0.0f, 0.0f}, pa::Vec3{0.0f, 1.0f, 0.0f},
                          pa::Vec3{0.0f, 0.0f, 1.0f} };
        // Kept UNGAPPED for pa_target_frame=1: torso_basis already carries the gap, so composing it
        // with the gapped controller would apply the same rotation twice.
        const pa::Mat3 controller_raw = controller;
        if (g_cfg.pa_arm_lift != 0) {
            const float g = -lock_delta_deg * 0.01745329252f;   // camera - view
            const float cg = std::cos(g), sg = std::sin(g);
            arm_gap = pa::Mat3{ pa::Vec3{ cg, sg, 0.0f}, pa::Vec3{-sg, cg, 0.0f},
                                pa::Vec3{0.0f, 0.0f, 1.0f} };
            controller = pa::multiply(arm_gap, controller);
        }

        // THE PITCH HALF -- see Config.hpp pa_arm_pitch. Composed into arm_gap so every consumer
        // below (orientation, position, and the rest-pose lift) gets it without a second code path.
        if (g_cfg.pa_arm_pitch != 0) {
            // CAMERA PITCH ONLY -- deliberately NOT minus the head pitch.
            //
            // What this needs is the rotation from ROOM space into the CAMERA-LOCAL palette, and
            // that is the camera's orientation alone. The head is not the palette's frame, so its
            // pitch has no business in the transform. Subtracting it made the hands move whenever
            // the player pitched their head with the aim perfectly still -- reported in-headset as
            // "if I pitch my head up it offsets them".
            //
            // The measurement that signed this off could not have caught it: that sweep was run with
            // the HMD LEVEL, where hmd_pitch is 0 and the two formulas are arithmetically identical.
            // A control that pins the suspect variable at zero does not test it.
            float gp = cam_pitch_deg * 0.01745329252f;
            if (g_cfg.pa_arm_pitch == 2) gp = -gp;
            const float cp = std::cos(gp), sp = std::sin(gp);
            const pa::Mat3 pitch_gap{ pa::Vec3{ cp, 0.0f, sp}, pa::Vec3{0.0f, 1.0f, 0.0f},
                                      pa::Vec3{-sp, 0.0f, cp} };
            arm_gap    = pa::multiply(pitch_gap, arm_gap);
            controller = pa::multiply(pitch_gap, controller);
        }

        // The convention is the STOCK wrist expressed relative to the root -- see WristConvention.
        // Captured BEFORE this arm is touched, so it describes the authored pose and not our own
        // previous frame's output.
        // THE GROUND TRUTH. The stock wrist is the game's own hand, authored ONTO the weapon --
        // so where it sits is where our target OUGHT to land. Recording it next to the computed
        // target turns "the hand is in the wrong place" into a measured error vector.
        // THE SUPPORT ARM FROM ITS REST while the game's reload (or the shot's pump) runs hidden: everything below reads
        // this arm -- the anchor, the pole, the solve, the forearm twist's zero -- so it reads the rest, not the reload.
        if (!plan.is_aim) {
            const bool hold = s_rh_noact_w > 0.001f && s_sup_arm_rest_have && s_sup_arm_rest_tag == access.model_tag &&
                              s_sup_arm_rest_n == plan.arm->shoulder_count;
            if (hold) pa::blend_arm_to_rest(access.palette, map->root, *plan.arm, s_sup_arm_rest, s_sup_arm_rest_n, s_rh_noact_w);
            if (g_cfg.reload_vr_log && !access.is_capture_bank) {
                const bool want = s_rh_noact_w > 0.5f;
                if (want != s_sup_arm_held_said) {
                    s_sup_arm_held_said = want;
                    if (want) uevr::API::get()->log_info("[Halo-CampE-UEVR] PALETTE SUPPORT ARM REST: %s (model %d)",
                                                         hold ? "held over the game's reload" : "NOT held, no rest captured yet", (int)access.model_tag);
                    else uevr::API::get()->log_info("[Halo-CampE-UEVR] PALETTE SUPPORT ARM REST: released");
                }
            }
        }
        const pa::Vec3 stock_wrist_pos = access.palette[plan.arm->wrist].position;
        const pa::Mat3 stock_wrist_basis = pa::orthonormal_basis(access.palette[plan.arm->wrist]);
        // ...and the authored hand-to-forearm relation with it: the zero the forearm twist is
        // measured from (paforearmroll).
        const pa::ForearmStock forearm_stock = pa::capture_forearm_stock(access.palette, *plan.arm);
        // THE AUTHORED WRIST THE GUN PLACEMENTS USE. Normally the stock one; under the melee
        // preference a hand held to its REST relation on the effective marker instead -- the aim
        // hand in mode 0 (the gun is held too), the support hand in modes 0 and 1 (a gripping left
        // hand stays on the gun where it was, rather than punching or bracing with the animation).
        pa::Vec3 gun_wrist_pos   = stock_wrist_pos;
        pa::Mat3 gun_wrist_basis = stock_wrist_basis;
        {
            const float hw = plan.is_aim ? melee_gun_w : melee_left_w;
            const pa::RestRelation& rr = plan.is_aim ? s_aim_rest : s_action.hand;
            if (hw > 0.001f && rr.have && wpn_delta_valid) {
                const pa::Vec3 rp = gun_eff_pos + pa::transform_vector(gun_eff_basis, rr.pos);
                const pa::Mat3 rb = pa::multiply(gun_eff_basis, rr.basis);
                if (pa::finite(rp) && pa::valid_basis(rb)) {
                    gun_wrist_pos   = stock_wrist_pos + (rp - stock_wrist_pos) * hw;
                    gun_wrist_basis = pa::slerp_basis(stock_wrist_basis, rb, hw);
                }
            }
        }
        if (plan.is_aim) { aim_stock_wrist = stock_wrist_pos; have_aim_stock = true; }
        if (!plan.is_aim && !access.is_capture_bank) {
            const pa::Vec3 sh0 = access.palette[plan.arm->shoulder].position;
            const pa::Vec3 srel{stock_wrist_pos.x - sh0.x, stock_wrist_pos.y - sh0.y,
                               stock_wrist_pos.z - sh0.z};
            const pa::Vec3 st = pa::transform_vector(pa::transpose(torso_basis), srel);
            s_dbg_stockL_x = st.x; s_dbg_stockL_y = st.y; s_dbg_stockL_z = st.z;
        }
        if (plan.is_aim && !access.is_capture_bank) {
            s_dbg_stock_x = stock_wrist_pos.x;
            s_dbg_stock_y = stock_wrist_pos.y;
            s_dbg_stock_z = stock_wrist_pos.z;
        }

        const pa::Mat3 stock_rel =
            pa::multiply(pa::transpose(root_basis),
                         pa::orthonormal_basis(access.palette[plan.arm->wrist]));
        if (!plan.conv->observe(stock_rel)) { HALO_VR_DEV_ONLY(if (!plan.is_aim) ++s_bail[3];); continue; }

        // ORIENTATION IN THE SAME FRAME AS THE POSITION -- see Config.hpp pa_target_frame.
        //
        // Mode 1 originally routed only the POSITION through the torso frame, which pinned the hand
        // to 0.002 cm but left its ORIENTATION swinging 49.9 deg per frame, because this still
        // composed the LIVE camera basis with the GAPPED controller. Hand in the right place,
        // pointing somewhere new every frame. Position and facing have to share a frame or the
        // second one reintroduces exactly what the first one removed.
        // MODE 2 ONLY, and separate from mode 1 on purpose. The convention in plan.conv->latched is
        // learned against root_basis (see stock_rel just above), so composing it with a different
        // frame risks a CONSTANT MIS-FACING -- a hand in the right place pointing the wrong way.
        // That is invisible to every headless measure here (it is not jitter, it is an offset), so
        // it needs a human's eyes before it can become the default.
        pa::Mat3 desired_wrist =
            (g_cfg.pa_target_frame >= 2)
                ? pa::multiply(pa::multiply(stage_basis, controller_raw), plan.conv->latched)
                : pa::multiply(pa::multiply(root_basis, controller), plan.conv->latched);
        // ---- THE FREE SUPPORT HAND MIRRORS THE AIM HAND (pasupmirror; see Config.hpp and
        // GripRelation). The rig mirrors its hands by BEHAVIOUR: corresponding bones differ by a
        // half turn about the lateral axis (every offset of one hand is the negative of the other's,
        // measured), so the mirror image of a wrist basis across the controller's own sagittal
        // plane is each of its axes with X and Z negated; a vector mirrors by negating Y.
        const bool mirror_free = !plan.is_aim && g_cfg.pa_support_mirror && s_aim_relation.have &&
                                 g_cfg.pa_target_frame >= 2;
        pa::Vec3 mirror_offset{};
        if (mirror_free) {
            // The relation is a RIGHT hand's (it is only ever measured off a right aim hand, and the
            // baked default is one). A LEFT support hand takes its mirror image; a RIGHT support
            // hand -- left-handed aim -- takes it as it stands.
            const GripRelation& rel = support_relation();
            const pa::Mat3& r = rel.basis;
            if (plan.left_side) {
                const pa::Mat3 mirrored{ pa::Vec3{-r.forward.x, r.forward.y, -r.forward.z},
                                         pa::Vec3{-r.left.x,    r.left.y,    -r.left.z},
                                         pa::Vec3{-r.up.x,      r.up.y,      -r.up.z} };
                desired_wrist = pa::multiply(pa::multiply(stage_basis, controller_raw), mirrored);
                mirror_offset = pa::Vec3{rel.offset.x, -rel.offset.y, rel.offset.z};
            } else {
                desired_wrist = pa::multiply(pa::multiply(stage_basis, controller_raw), r);
                mirror_offset = rel.offset;
            }
        }
        if (!pa::valid_basis(desired_wrist)) { HALO_VR_DEV_ONLY(if (!plan.is_aim) ++s_bail[4];); continue; }

        // The POSITION half of the same lift. Rotating only the orientation would leave the hand
        // still orbiting the camera with the aim while merely pointing correctly -- and it is the
        // hand's PLACE, not its facing, that drags the whole arm.
        //
        // stage_off is the hoisted hmd-relative offset from the top of this loop -- unchanged for
        // the aim hand, and carrying the support-hand fix (or its freeze) for the other.
        const pa::Vec3 delta_blam = pa::transform_vector(arm_gap, stage_off);

        // The grip-to-wrist offset belongs in ROOT-COMPOSED controller space, matching the space
        // the position is already in. In bare controller space it leaves a constant displacement.
        const pa::Vec3 wrist_local{
            -s_arm_tuning.grip_to_wrist_back_m / pa::kMetresPerBlamUnit, 0.0f,
            -s_arm_tuning.grip_to_wrist_down_m / pa::kMetresPerBlamUnit};
        // TARGET FRAME -- see Config.hpp pa_target_frame.
        //
        // Mode 0 places the hand as root_basis * (arm_gap * offset): the LIVE camera basis times the
        // LIVE lock gap. That gap is not small on this title -- the code below records it measured at
        // 98-125 degrees, and per-frame values near 180 occur -- so the target is being swung by up
        // to half a turn about the head. Measured with the support controller PINNED: hand excursions
        // to 101 cm, correlating with the gap at 1.000, and the forearm stretching 10.8 cm because
        // the wrist is placed exactly even when the arm cannot reach that far.
        //
        // Mode 1 places it in the TORSO frame instead. That frame is already gap-corrected, levelled
        // and stable, so the gap enters the arm exactly ONCE and the target and the rest pose finally
        // share a frame -- which also removes the two-pivot mismatch documented at the rest lift.
        //
        // This follows pancreations MCC VR, whose wrist target touches NO live camera orientation at
        // all: theirs is built from piecewise-constant references (base camera position, head-yaw and
        // game-yaw refs) precisely so a live camera cannot throw the hand.
        pa::Vec3 wrist_target =
            (g_cfg.pa_target_frame >= 1)
                ? (root_position + pa::transform_vector(stage_basis, stage_off) +
                   pa::transform_vector(pa::multiply(stage_basis, controller_raw),
                                        mirror_free ? mirror_offset : wrist_local))
                : (root_position + pa::transform_vector(root_basis, delta_blam) +
                   pa::transform_vector(pa::multiply(root_basis, controller), wrist_local));

#if HALO_VR_DEV
        pa::Vec3 drift_base_target = wrist_target;   // the configured offset (plus the hold offset, below)
#endif
        // ---- THE HAND WHILE IT HOLDS A MAGAZINE OR A SHELL (features_pa_support_hand; user 2026-11-12: "calibrate
        // the motion controller/mesh offset -- the feeling of holding the item; the hand pose stays derived from
        // the animation"). The item sits in the drawn hand as the game's own reload holds it; what the calibration
        // moves is where that hand sits on the CONTROLLER: hoff_pos / hoff_basis, in the controller's own palette
        // axes. While the calibration's grip is held, the hand stays where it was (in palette space) and the
        // controller moves; what letting go would give is sent back every frame (features_pa_hand_offset_note).
        if (!plan.is_aim && aim_is_right && g_cfg.pa_target_frame >= 1) {
            const pa::Vec3 c_pos   = root_position + pa::transform_vector(stage_basis, stage_off);
            const pa::Mat3 c_basis = pa::multiply(stage_basis, controller_raw);
            if (s_rh_hoff_w > 0.001f && pa::valid_basis(c_basis) && pa::valid_basis(s_rh_hoff_basis)) {
                const pa::Vec3 hp = c_pos + pa::transform_vector(c_basis, s_rh_hoff_pos);
                wrist_target  = wrist_target + (hp - wrist_target) * s_rh_hoff_w;
                desired_wrist = pa::slerp_basis(desired_wrist, pa::multiply(c_basis, s_rh_hoff_basis), s_rh_hoff_w);
            }
#if HALO_VR_DEV
            drift_base_target = wrist_target;   // a held magazine's calibrated offset IS the hand's configured offset
#endif
            if (s_rh_ask.hoff_freeze) {
                if (!access.is_capture_bank && !s_rh_frz_have) { s_rh_frz_pos = wrist_target; s_rh_frz_basis = desired_wrist; s_rh_frz_have = true; }
                if (s_rh_frz_have) {
                    wrist_target = s_rh_frz_pos; desired_wrist = s_rh_frz_basis;
                    if (!access.is_capture_bank && pa::valid_basis(c_basis)) {
                        const pa::Mat3 ci = pa::transpose(c_basis);
                        const pa::Vec3 op = pa::transform_vector(ci, s_rh_frz_pos - c_pos);
                        const pa::Mat3 ob = pa::multiply(ci, s_rh_frz_basis);
                        const float note[12] = {op.x, op.y, op.z, ob.forward.x, ob.forward.y, ob.forward.z,
                                                ob.left.x, ob.left.y, ob.left.z, ob.up.x, ob.up.y, ob.up.z};
                        ::halo::features_pa_hand_offset_note(note);
                    }
                }
            } else if (!access.is_capture_bank) {
                s_rh_frz_have = false;
            }
        }

        if (chest_route) {
            // pancreations' armRoot o unmod: the authored rest arm, re-expressed in the torso
            // frame, pivoting on the chest. One rigid rotation places the shoulder where the UE
            // hierarchy will put it anyway (chest o reference offset) AND carries the rest pose
            // into the body frame -- so no translation anchor and no separate rest lift.
            pa::apply_rigid_delta(access.palette, plan.arm->shoulder_subtree,
                                  plan.arm->shoulder_count, torso_basis, chest_pivot);
        } else if (!pa::anchor_shoulder_to_torso(access.palette, *plan.arm, torso_basis,
                                                 root_position + body_shift + neck_shift,
                                                 plan.left_side, tuning_w)) {
            HALO_VR_DEV_ONLY(if (!plan.is_aim) ++s_bail[6];);
            continue;
        }

        // LIFT THE ARM'S REST ORIENTATION TOO, not just its anchor and its target.
        //
        // anchor_shoulder_to_torso() is TRANSLATION ONLY -- by design, so the authored pose inside
        // the arm survives for the IK. But that authored pose is expressed in CAMERA space, and the
        // camera carries our aim. So after fixing the shoulder (body frame) and the wrist target
        // (lifted), the arm BETWEEN them still entered the solve with a camera-glued rest
        // orientation -- and solve_two_bone_arm uses the current elbow direction as its pole hint.
        // A pole hint in the wrong frame tilts the elbow plane by the lock gap, which grows as the
        // aim diverges from the view: reported in-headset as "the elbows are curving inwards oddly".
        //
        // Rotated about the SHOULDER, so the anchor just established does not move.
        //
        // AND THAT PIVOT IS THE PROBLEM -- see Config.hpp pa_arm_rest_lift. The wrist TARGET is
        // lifted by this same arm_gap but about the HEAD (its delta is grip - hmd_position). One
        // rotation, two pivots ~0.09 units apart, so the target and the rest pose disagree by
        // roughly 0.09 * gap -- about 22 cm at the 47 degree gaps measured here. The IK can only
        // bridge that by folding the arm, which is the bend swing: per-window bend peak correlates
        // with the lockdelta peak at 0.941, against 0.461 for the pitch term.
        //
        // This lift exists to put the elbow POLE in the right frame, and the pole is now 75 percent
        // body-anchored (ArmTuning::pole_body_fraction), so it may no longer be earning the
        // mismatch it causes. pa_arm_rest_lift gates ONLY this, leaving the target lift alone --
        // pa_arm_lift=0 would disable both and bring back the arms-follow-the-aim problem.
        if (!chest_route && g_cfg.pa_arm_lift != 0 && g_cfg.pa_arm_rest_lift != 0) {
            // Mode 7: the torso basis IS the full camera -> body map (pitch, lock gap AND the
            // head heading), so the authored rest pose is carried into that frame by it directly;
            // arm_gap lacks the head term and would leave the rest pose facing the base yaw.
            pa::apply_rigid_delta(access.palette, plan.arm->shoulder_subtree,
                                  plan.arm->shoulder_count,
                                  (g_cfg.pa_torso_frame == 7) ? torso_basis : arm_gap,
                                  access.palette[plan.arm->shoulder].position);
        }
        if (!plan.is_aim && !access.is_capture_bank) {
            const pa::Vec3 ssh = access.palette[plan.arm->shoulder].position;
            s_dbg_supsh_x = ssh.x; s_dbg_supsh_y = ssh.y; s_dbg_supsh_z = ssh.z;
            s_dbg_sup_x = wrist_target.x; s_dbg_sup_y = wrist_target.y;
            s_dbg_sup_z = wrist_target.z;
            // Same target, expressed in the BODY frame relative to this arm own shoulder.
            // transpose() of an orthonormal basis is its inverse, so this is the world-to-torso map.
            const pa::Vec3 rel{wrist_target.x - ssh.x, wrist_target.y - ssh.y,
                              wrist_target.z - ssh.z};
            const pa::Vec3 tf = pa::transform_vector(pa::transpose(torso_basis), rel);
            s_dbg_suptf_x = tf.x; s_dbg_suptf_y = tf.y; s_dbg_suptf_z = tf.z;
        }
        if (plan.is_aim && !access.is_capture_bank) {
            // SHOULDER GROUND TRUTH. The player's complaint is "the shoulders yaw with my aim",
            // and no amount of reasoning about torso_basis settles it -- only sweeping the aim
            // with the head held still and watching this number does. Recorded AFTER anchoring,
            // which is the last thing that sets where the shoulder sits.
            const pa::Vec3 sh = access.palette[plan.arm->shoulder].position;
            s_dbg_sh_x = sh.x; s_dbg_sh_y = sh.y; s_dbg_sh_z = sh.z;
        }
        // ---- THE GRAB: put the SUPPORT hand on the gun while the hold is engaged.
        //
        // Without this the support hand only ever IKs to its own free-tracked controller, so a
        // two-hand hold bends the aim and rotates the weapon but the off hand never touches the
        // forestock -- the hold works and does not LOOK like it.
        //
        // The authored support wrist is still the stock pose here: it is not one of the weapon
        // nodes {7,8,22}, so the carry above never touched it. Running it through the SAME delta
        // puts the hand exactly where the artist posed it on this weapon, which is elliotttate's
        // approach (main.cpp:2599-2624) and why it survives reload and fire animations.
        //
        // FRAMES: every term is palette space (camera-local Blam axes). NO lock-gap lift belongs
        // here -- the gap converts STAGE-relative quantities into camera space, and both the stock
        // wrist and the weapon delta are born camera-local. Adding one would be the double-count
        // in reverse.
        //
        // Weighted by the hold's own ramp, so the hand travels in step with the aim bend.
        //
        // NOT WHILE THE HAND IS FROZEN FOR CALIBRATION. The grab is the one thing downstream of the
        // freeze that can still move this hand, and it would move it exactly where the gesture is
        // trying to hold it still -- the player would align against a hand being dragged onto the
        // gun by their OTHER hand's aim, and the capture would record that drag as their offset.
        // Refusing here (rather than refusing the whole capture when the hold is engaged) keeps the
        // gesture usable two-handed: the hold stays latched, the hand simply stops riding it for
        // the duration.
        // GATED OFF BY DEFAULT -- see Config.hpp pa_grab_weapon.
        //
        // pancreations MCC VR never attach the support hand to the weapon: it is solved onto its own
        // controller, and the only coupling between the hands runs one-way through the aim basis.
        // That is the cleaner dependency, and it matches the report that grabbing behaves as a
        // separate concern from the arm itself.
        // ---- THE AIM HAND RIDES THE GUN (pahandgun; see Config.hpp). The AUTHORED wrist -- read
        // before this arm was anchored or lifted -- carried by the very transform that placed the
        // gun, so the hand sits on the grip exactly as it does when rig mode moves the whole mesh.
        // RIGHT-HANDED AIM ONLY. The game's poses are authored right-handed -- right hand on the
        // grip, left on the forestock -- so with the LEFT hand aiming, "the aim arm's authored
        // wrist" is the forestock, and carrying it put both hands 80 cm out pointing at the floor
        // (measured headless, aimhand=1). Until the authored pair is mirrored across the gun for
        // that case, a left-handed aim hand stays on its controller.
        ::halo::features_pa_aim_wrist_note(plan.is_aim, access.is_capture_bank, wrist_target, desired_wrist);
        if (g_cfg.pa_hand_on_gun && aim_is_right && plan.is_aim && wpn_delta_valid) {
            const pa::Mat3 on_gun_basis = pa::multiply(wpn_delta_basis, gun_wrist_basis);
            if (pa::valid_basis(on_gun_basis)) {
                wrist_target  = wpn_delta_pos + pa::transform_vector(wpn_delta_basis, gun_wrist_pos);
                desired_wrist = on_gun_basis;

                // ...and MEASURE how that hand sits on its controller, for the other hand to mirror.
                // Only off the rig carry (the calibrated one), never while a two-hand swing or a
                // calibration hold has the gun somewhere the controller alone would not put it, and only
                // with the authored hand ON ITS GRIP and the gun at rest: an animation that holds the hand
                // somewhere else for half a second (the shotgun's shell loads, its reload's end) was learned
                // as the grip, and the free support hand, mirroring it, sat 30 cm off its controller (the
                // drift probe's mark 2026-11-13: base (-2 7 13) -> (14 27 21) -> (30 2 30) cm, no takeover).
                // ...and never while the manual reload has the gun or the hands (a magazine pushed along the weapon's
                // own reload animation was learned as the grip: drift mark 2026-11-14 15:03, 18 cm in one settle).
                if (!access.is_capture_bank && g_cfg.pa_support_mirror && !g_cfg.pa_support_fixed && s_rigw_used.load() &&
                    aim_on_grip && s_action.weight <= 0.0f && !::halo::features_pa_reload_owns_hands() &&
                    !s_rigw_frozen.load(std::memory_order_relaxed) &&
                    ::halo::two_hand_hold_weight() <= 0.0f) {
                    const TrackingSnapshot tk = s_tracking;          // the TICK's sample, see GripRelation
                    const pa::Quat tcomp = pa::normalized(tk.stage_rotation);
                    const pa::Mat3 g_tick = xr_rotation_to_blam_basis(
                        pa::normalized(tcomp * tk.aim_grip_rotation));
                    // ...and only while the TURN this build places the hand with is the one the tick sampled: the
                    // controller comes from the tick, the hand from this build's stage, so through a snap or smooth
                    // turn the two disagree by the turn since the tick -- steady through a smooth turn, so it held
                    // still long enough to be learned (drift mark 2026-11-13 17:08: settled at 22 cm forward and up
                    // a second after a 90 deg turn, no reload or animation playing).
                    const pa::Quat bcomp = pa::normalized(tracking.stage_rotation);
                    const float turn_agree = std::fabs(tcomp.x * bcomp.x + tcomp.y * bcomp.y + tcomp.z * bcomp.z + tcomp.w * bcomp.w);
                    if (tk.valid && pa::valid_basis(g_tick) && turn_agree > 0.99999f) {
                        const pa::Mat3 sinv = pa::transpose(stage_basis);
                        const pa::Mat3 ginv = pa::transpose(g_tick);
                        const pa::Vec3 c_stage =
                            xr_to_blam(pa::rotate(tcomp, tk.aim_grip_position - tk.hmd_position)) *
                            wscale / pa::kMetresPerBlamUnit;
                        const pa::Vec3 w_stage = pa::transform_vector(sinv, wrist_target - root_position);
                        s_aim_relation.observe(pa::multiply(ginv, pa::multiply(sinv, desired_wrist)),
                                               pa::transform_vector(ginv, w_stage - c_stage));
                    }
                }
            }
        }
        ::halo::features_pa_aim_wrist_keep(plan.is_aim, access.is_capture_bank, wrist_target, desired_wrist);
        //
        // THE AUTHORED WRIST IS THE ONE READ BEFORE THIS ARM WAS TOUCHED (stock_wrist_*). This block
        // used to read the wrist node HERE, after the shoulder anchor and the rest lift had already
        // moved it, so "the artist's pose on the gun" was really that pose dragged to the body
        // shoulder and turned by the torso frame. It was gated off, so nobody saw it.
        //
        // two_hand_hold_weight(), not _blend_weight(): the latter reads 0 whenever no swing is
        // published, and a hand must not leave the forestock on a frame the barrel needs no bend.
        s_dbg_grab_w = 0.0f;
        float authored_from_gun_m = -1.0f;      // the authored support wrist's distance from the marker; < 0 = unknown
        if (!plan.is_aim && wpn_delta_valid && map->weapon_marker != pa::kNoNode) {
            // Where the AUTHORED support wrist sits in the carried gun's own frame. The rigid carry
            // cancels out of this, so it is the artist's hand-to-gun relation and nothing else --
            // the number the achieved `handgun` has to equal while the hand rides the gun.
            const auto&    wm0 = access.palette[map->weapon_marker];
            const pa::Mat3 wb0 = pa::orthonormal_basis(wm0);
            if (pa::valid_basis(wb0)) {
                const pa::Vec3 og = wpn_delta_pos + pa::transform_vector(wpn_delta_basis, stock_wrist_pos);
                const pa::Vec3 hg0 = pa::transform_vector(pa::transpose(wb0), og - wm0.position);
                s_dbg_stockhg_x = hg0.x; s_dbg_stockhg_y = hg0.y; s_dbg_stockhg_z = hg0.z;
                // ...and how far that is from the gun, which is what "the artist put the hand ON
                // the gun" means (the rigid carry preserves it, so this is the authored distance).
                const float d = pa::length(hg0) * pa::kMetresPerBlamUnit;
                if (std::isfinite(d)) authored_from_gun_m = d;
            }
        }
        // A DENY-LISTED ONE-HANDER TAKES ITS AUTHORED GRIP TOO. The deny list withholds the AIM
        // SWING on those weapons, not the hand: every weapon measured carries an authored support
        // grip ON the gun -- the support wrist's distance from the weapon marker, from the rest
        // rows: Magnum 10.6 cm, SMG 14.5, Needler 19.9, plasma pistol 20.5, rocket launcher 21.1,
        // assault rifle 27.0, battle rifle 31.8, sniper 35.6, shotgun 38.5.
        //
        // CORRECTED 2026-09-18, and the error is worth keeping: this used to require the two
        // AUTHORED WRISTS within 18 cm of each other -- a proxy tuned on the Magnum alone (12.2 cm)
        // beside a comment that called the plasma pistol's off arm "free", which nobody had
        // measured. The plasma pistol's wrists are 24.9 cm apart and the Needler's 21.9, both with
        // the support hand cupped under the gun ((-6.2, 10.1, -16.7) cm in the gun's frame on the
        // pistol), so the proxy excluded two weapons that have exactly the grip it was looking
        // for, and the hold latched for zoom and haptics but never visually. The player saw the
        // authored grip on both under armdriver=1 and said so. The test is now the thing it means:
        // is the authored wrist ON THE GUN (within 60 cm of the marker -- every weapon measured is
        // under 39)?
        bool grab_allowed = g_cfg.pa_grab_weapon >= 2 || !::halo::two_hand_hold_denied();
        if (!grab_allowed && g_cfg.pa_grab_weapon == 1 && !plan.is_aim) {
            grab_allowed = authored_from_gun_m >= 0.0f && authored_from_gun_m < 0.60f;
        }
        // ...and ONLY a weapon whose authored wrist really is nowhere near the gun -- none has been
        // measured; this is the fallback, not a case anyone has seen -- takes the hand WHERE THE
        // PLAYER GRABBED instead: pulling it to a free arm's pose would pull it off the gun the
        // player is physically holding. On the frame the hold latches, the wrist's relation to the
        // carried gun (the controller's own pose, mapped back through the carry) is kept and
        // ridden rigidly until the hold lets go.
        bool grab_where_held = false;
        if (!grab_allowed && g_cfg.pa_grab_weapon == 1 && !plan.is_aim && wpn_delta_valid &&
            !s_hfreeze_active.load(std::memory_order_acquire)) {
            if (::halo::two_hand_hold_weight() > 0.0f) {
                if (!s_grab_rel_valid) {
                    const pa::Mat3 dinv = pa::transpose(wpn_delta_basis);
                    s_grab_rel_pos   = pa::transform_vector(dinv, wrist_target - wpn_delta_pos);
                    s_grab_rel_basis = pa::multiply(dinv, desired_wrist);
                    s_grab_rel_valid = pa::valid_basis(s_grab_rel_basis) && pa::finite(s_grab_rel_pos);
#if HALO_VR_DEV
                    if (s_grab_rel_valid)
                        API::get()->log_info("[Halo-CampE-UEVR] PALETTE GRAB: latched WHERE HELD on %s -- its "
                                             "authored support wrist is %.0f cm from the gun (over the 60 cm "
                                             "that counts as ON it; every weapon measured so far is under 39), "
                                             "so the hand rides the gun from where the hold caught it. If this "
                                             "weapon DOES show an authored grip under armdriver=1, this line is "
                                             "the bug report.",
                                             ::halo::weapon_offset_current_class() ? ::halo::weapon_offset_current_class() : "?",
                                             authored_from_gun_m * 100.0f);
#endif
                }
                grab_where_held = s_grab_rel_valid;
            } else {
                s_grab_rel_valid = false;
            }
        } else if (!plan.is_aim) {
            s_grab_rel_valid = false;
        }
        // ---- THE SLIDE-GRAB CALIBRATION'S "YOUR OWN HAND": where the free hand sits on the gun, sent back for the save
        // in the frame a grip is placed in (the place-2 composition below, inverted).
        if (!plan.is_aim && !access.is_capture_bank && aim_is_right && s_rh_ask.grip_note && wpn_delta_valid &&
            pa::valid_basis(wpn_delta_basis) && pa::valid_basis(gun_eff_basis)) {
            const pa::Mat3 dt = pa::transpose(wpn_delta_basis), gt = pa::transpose(gun_eff_basis);
            const pa::Vec3 rp = pa::transform_vector(gt, pa::transform_vector(dt, wrist_target - wpn_delta_pos) - gun_eff_pos);
            const pa::Mat3 rb = pa::multiply(gt, pa::multiply(dt, desired_wrist));
            const float note[12] = {rp.x, rp.y, rp.z, rb.forward.x, rb.forward.y, rb.forward.z,
                                    rb.left.x, rb.left.y, rb.left.z, rb.up.x, rb.up.y, rb.up.z};
            ::halo::features_pa_grip_note(note);
        }
        // ...OR AN AUTHORED ACTION IS PLAYING (pasupanim; see Config.hpp). The same hand-over, by the
        // action watch's weight instead of the hold's, and on EVERY weapon: the deny list says which
        // guns take a two-hand HOLD, not which ones have a reload.
        if (aim_is_right && !plan.is_aim && wpn_delta_valid &&
            !s_hfreeze_active.load(std::memory_order_acquire)) {
            const float hold_w = (g_cfg.pa_grab_weapon != 0 && (grab_allowed || grab_where_held))
                                     ? ::halo::two_hand_hold_weight() : 0.0f;
            float w = hold_w;
            // ...the action hand-over, less whatever the melee preference keeps off it.
            // ...and less whatever a manual reload holds off it: the game's own reload is the player's hands
            // then, and a held-still weapon's shot carries a pump the hand does itself.
            // A calibration's playback is the animation itself: the hand is wholly on it.
            const float act_w = s_replay_on ? 1.0f
                              : (prefs.sup_anim != 0) ? s_action.weight * (1.0f - melee_left_w) * (1.0f - s_rh_noact_w) : 0.0f;
            w = (std::max)(w, act_w);
            w = (std::max)(w, sprint_join_w);                    // pasprintanim 0: the whole animation
            if (w > 0.0f) {
                // The authored wrist, or the one the hold caught -- unless an authored ACTION has
                // the hand, whose pose is the animation's and not the player's.
                const bool     held    = grab_where_held && hold_w >= act_w && hold_w >= sprint_join_w;
                // The calibration's playback takes its nudge on the gun (marker frame, carried as the gun is).
                const pa::Vec3 gw_pos   = held ? s_grab_rel_pos
                                        : s_replay_on ? gun_wrist_pos + pa::transform_vector(gun_eff_basis, s_rh_grip_off)
                                        : gun_wrist_pos;
                const pa::Mat3 gw_basis = held ? s_grab_rel_basis : gun_wrist_basis;
                const pa::Vec3 on_gun_pos =
                    wpn_delta_pos + pa::transform_vector(wpn_delta_basis, gw_pos);
                const pa::Mat3 on_gun_basis = pa::multiply(wpn_delta_basis, gw_basis);
                if (pa::valid_basis(on_gun_basis)) {
                    wrist_target  = wrist_target + (on_gun_pos - wrist_target) * w;
                    // Short-arc, not a normalised lerp: a free hand handed to an action can start
                    // from ANY orientation, and a lerp has no answer half way between opposites.
                    desired_wrist = pa::slerp_basis(desired_wrist, on_gun_basis, w);
                    s_dbg_grab_w  = w;
                }
            }
        }
        // ---- THE MANUAL RELOAD'S HAND ON THE RACK (features_pa_support_hand). The PUMP (place 1): wherever the
        // hand is on the gun or holds the pump, it sits at its learned REST relation on the foregrip
        // (s_action.hand) instead of the authored one -- the shotgun's own shot pulls the authored hand 8 cm
        // back half a second after every shot, and the player pumps now -- carried back along the barrel by
        // the pull. The HANDLE (place 2): the game's own charging-handle grip (the assault rifle's empty
        // reload), carried back the same way, while the hand works the handle. The barrel is the marker's
        // LEFT axis, muzzle-ward, so a pull takes it off the relation's y.
        if (aim_is_right && !plan.is_aim && wpn_delta_valid && (s_rh_place_w > 0.001f || s_rh_prev_w > 0.001f) &&
            !s_hfreeze_active.load(std::memory_order_acquire)) {
          const pa::Vec3 pre_pos   = wrist_target;    // place 4 moves the hand from here
          const pa::Mat3 pre_basis = desired_wrist;
          for (int pass = 0; pass < 2; ++pass) {
            const int   place = pass == 0 ? s_rh_prev_place : s_rh_place;
            const float pw    = pass == 0 ? s_rh_prev_w : s_rh_place_w;
            if (place == 0 || pw <= 0.001f) continue;
            pa::Vec3 rel_pos{};
            pa::Mat3 rel_basis{};
            float gate = 0.0f;
            if (place == 1 && s_action.hand.have) {
                rel_pos = s_action.hand.pos; rel_basis = s_action.hand.basis;
                gate = (std::max)(::halo::two_hand_hold_weight(), s_rh_rack_w);
            } else if (place == 2) {
                // On the weapon's own rack part where it is known (the Magnum's slide), else the rifle's handle. A grip
                // the player chose from the game's own pull (rack.handPose) gives the wrist on the part and its axes.
                const pa::PoseFrame* gf = pa::pose_at(s_rh_grip_pose);
                if (gf != nullptr && gf->kind == pa::PoseKind::Grip) {
                    pa::Vec3 off{gf->a[0], gf->a[1], gf->a[2]};
                    rel_basis.forward = pa::Vec3{gf->basis[0], gf->basis[1], gf->basis[2]};
                    rel_basis.left    = pa::Vec3{gf->basis[3], gf->basis[4], gf->basis[5]};
                    rel_basis.up      = pa::Vec3{gf->basis[6], gf->basis[7], gf->basis[8]};
                    // BETWEEN TWO FRAMES (a grip played by time): the wrist goes on from this frame toward the next by the
                    // blend, so a 30-frames-a-second animation does not step under a hand moving through it.
                    if (const pa::PoseFrame* g2 = rh_next_frame(s_rh_grip_pose, s_rh_grip_pose2, s_rh_grip_blend)) {
                        const float w = s_rh_grip_blend;
                        off = off + (pa::Vec3{g2->a[0], g2->a[1], g2->a[2]} - off) * w;
                        pa::Mat3 b2{};
                        b2.forward = pa::Vec3{g2->basis[0], g2->basis[1], g2->basis[2]};
                        b2.left    = pa::Vec3{g2->basis[3], g2->basis[4], g2->basis[5]};
                        b2.up      = pa::Vec3{g2->basis[6], g2->basis[7], g2->basis[8]};
                        rel_basis = pa::slerp_basis(rel_basis, b2, w);
                    }
                    rel_pos = (s_rh_anchor_ok ? s_rh_anchor : pa::rack_handle_rest()) + off;
                }
                else if (s_rh_hgrip_ok) {   // the player's own grip (rack.handGrip), from the part's grip point
                    rel_pos = (s_rh_anchor_ok ? s_rh_anchor : pa::rack_handle_rest()) + s_rh_hgrip_pos;
                    rel_basis = s_rh_hgrip_basis;
                }
                else if (s_rh_anchor_ok) { pa::Vec3 off{}; pa::rack_handle_offset(off, rel_basis); rel_pos = s_rh_anchor + off; }
                else pa::rack_handle_relation(rel_pos, rel_basis);
                rel_pos = rel_pos + s_rh_grip_off;   // the nudge (rack.handPoseOffset); none with the hand's own grip
                gate = 1.0f;
            } else if (place == 4) {
                // THE MAGAZINE INTO THE WELL (user 2026-11-12: "the arm should follow the magazine as it slides in,
                // keeping the hold"): the move the slide gives the hand, in the wrist's own frame (ReloadEngine
                // hand_follow_publish), applied to the hand the controller carries -- composed below, not on the gun.
                rel_pos = s_rh_rel_pos; rel_basis = s_rh_rel_basis;
                gate = 1.0f;
            } else if (place == 3) {
                // THE SHELL INTO THE PORT (user 2026-11-12: "when we insert the shell, force that to happen in the
                // right position"): the hand is the game's own load, on the gun, from the door to home. Worked out
                // at build rate from the push's start: the game tick steps it a quarter of the port at a time.
                float u = s_rh_path;
                if (s_rh_path_t0 != 0 && s_rh_path_ms > 1.0f) {
                    const long long nowns = std::chrono::steady_clock::now().time_since_epoch().count();
                    const float t = (float)((double)(nowns - s_rh_path_t0) / 1.0e6) / s_rh_path_ms;
                    u = s_rh_path_onto < 1.0f ? (t - s_rh_path_onto) / (1.0f - s_rh_path_onto) : 1.0f;
                    u = std::clamp(u, 0.0f, 1.0f);
                }
                pa::shell_port_relation(u, rel_pos, rel_basis);
                gate = 1.0f;
            }
            const float rw = pw * (std::min)(1.0f, gate);
            if (rw > 0.001f) {
                pa::Vec3 on_pos{};
                pa::Mat3 on_basis{};
                if (place == 4) {
                    on_pos   = pre_pos + pa::transform_vector(pre_basis, rel_pos);
                    on_basis = pa::multiply(pre_basis, rel_basis);
                    // ON THE GUN (a magazine on the gun): the wrist placed on the drawn gun, as the rack grip is, so turning
                    // the controller cannot slide it off the magazine. TRUSTED ONLY ONCE IT AGREES -- 12 cm, 30 deg -- since
                    // a frame mistake here once put a hand 50 cm off its gun; refused, the follow keeps the controller
                    // placement and says why, once. It may agree with the controller placement above OR with where the
                    // hand was drawn last frame: a two-handed hold has the hand on the gun's grip, away from the
                    // controller, and the placement above then carries that gap (user 2026-11-15: every pull from a
                    // two-handed Spike Rifle was refused at 7-14 cm and 13-63 deg while every other pull agreed). The
                    // conversion depends only on the gun, so once it has agreed on a weapon it is trusted there.
                    if (s_rh_gun_rel_ok && s_rh_gun_verdict >= 0) {
                        const pa::Vec3 gp = gun_eff_pos + pa::transform_vector(gun_eff_basis, s_rh_gun_rel_pos);
                        const pa::Mat3 gb = pa::multiply(gun_eff_basis, s_rh_gun_rel_basis);
                        const pa::Vec3 g_pos   = wpn_delta_pos + pa::transform_vector(wpn_delta_basis, gp);
                        const pa::Mat3 g_basis = pa::multiply(wpn_delta_basis, gb);
                        if (pa::valid_basis(g_basis) && pa::finite(g_pos)) {
                            if (s_rh_gun_verdict == 0) {
                                auto gap = [&](const pa::Vec3& p, const pa::Mat3& b, float* cm, float* deg) {
                                    *cm = pa::length(g_pos - p) * pa::kMetresPerBlamUnit * 100.0f;
                                    const float cf = std::clamp(pa::dot(g_basis.forward, b.forward), -1.0f, 1.0f);
                                    const float cu = std::clamp(pa::dot(g_basis.up, b.up), -1.0f, 1.0f);
                                    *deg = std::acos((std::min)(cf, cu)) * 57.29578f;
                                };
                                float c_cm = 0.0f, c_deg = 0.0f, d_cm = 1e9f, d_deg = 180.0f;
                                gap(on_pos, on_basis, &c_cm, &c_deg);
                                if (s_rh_last_ok) gap(s_rh_last_pos, s_rh_last_basis, &d_cm, &d_deg);
                                const bool by_ctrl  = c_cm < 12.0f && c_deg < 30.0f;
                                const bool by_drawn = d_cm < 12.0f && d_deg < 30.0f;
                                const bool proven   = s_rh_gun_key != 0 && s_rh_gun_key == s_rh_gun_proven;
                                s_rh_gun_verdict = (by_ctrl || by_drawn || proven) ? 1 : -1;
                                if ((by_ctrl || by_drawn) && s_rh_gun_key != 0) s_rh_gun_proven = s_rh_gun_key;
                                if (s_rh_gun_verdict < 0 || g_cfg.reload_vr_log)
                                    uevr::API::get()->log_info("[Halo-CampE-UEVR] RELOAD hand on the magazine: the gun's frame %s (%.1f cm, %.0f deg from the controller placement; %.1f cm, %.0f deg from the hand as last drawn)",
                                                               by_ctrl ? "agrees with the controller, the hand rides the gun"
                                                               : by_drawn ? "agrees with the drawn hand, the hand rides the gun"
                                                               : proven ? "already proven on this weapon, the hand rides the gun"
                                                               : "DISAGREES, the hand stays on the controller",
                                                               c_cm, c_deg, d_cm < 1e8f ? d_cm : -1.0f, d_deg);
                            }
                            if (s_rh_gun_verdict > 0) { on_pos = g_pos; on_basis = g_basis; }
                        }
                    }
                } else {
                    rel_pos.y -= s_rh_pull;
                    const pa::Vec3 rp = gun_eff_pos + pa::transform_vector(gun_eff_basis, rel_pos);
                    const pa::Mat3 rb = pa::multiply(gun_eff_basis, rel_basis);
                    on_pos   = wpn_delta_pos + pa::transform_vector(wpn_delta_basis, rp);
                    on_basis = pa::multiply(wpn_delta_basis, rb);
                }
                if (pa::valid_basis(on_basis) && pa::finite(on_pos)) {
                    wrist_target  = wrist_target + (on_pos - wrist_target) * rw;
                    desired_wrist = pa::slerp_basis(desired_wrist, on_basis, rw);
                    // The fingers: the pump keeps the gun's own grip, so it counts as on the gun.
                    if (place == 1) s_dbg_grab_w = (std::max)(s_dbg_grab_w.load(std::memory_order_relaxed), rw);
                }
            }
          }
        }

        // ---- THE HAND-OVER EASE (kHandOverS): the on-gun weight fell away in one frame, or a held shape started from a
        // hand on the gun. The wrist eases from where it was last drawn -- kept in the gun's frame, so it rides the gun as
        // it moves meanwhile -- to wherever this frame puts it. The capture banks draw the same ease; only live frames
        // start, end or record it.
        if (!plan.is_aim && wpn_delta_valid && pa::valid_basis(gun_eff_basis)) {
            const pa::Vec3 g_pos   = wpn_delta_pos + pa::transform_vector(wpn_delta_basis, gun_eff_pos);
            const pa::Mat3 g_basis = pa::multiply(wpn_delta_basis, gun_eff_basis);
            const auto     tnow    = std::chrono::steady_clock::now();
            if (!access.is_capture_bank) {
                const float ongun   = s_dbg_grab_w.load(std::memory_order_relaxed);
                const bool  dropped = s_rh_ongun_prev >= 0.5f && ongun < s_rh_ongun_prev - 0.4f;
                if ((dropped || s_rh_hold_from_gun) && s_rh_last_g_ok) {
                    s_rh_ho_on = true; s_rh_ho_t0 = tnow; s_rh_ho_pos = s_rh_last_g_pos; s_rh_ho_basis = s_rh_last_g_basis;
                }
                s_rh_hold_from_gun = false;
                if (ongun >= 0.5f) s_rh_ongun_at = tnow;
                s_rh_ongun_prev = ongun;
            }
            if (s_rh_ho_on) {
                const float t = std::chrono::duration<float>(tnow - s_rh_ho_t0).count() / kHandOverS;
                if (!(t >= 0.0f) || t >= 1.0f) { if (!access.is_capture_bank) s_rh_ho_on = false; }
                else {
                    const float w = t * t * (3.0f - 2.0f * t);
                    const pa::Vec3 fp = g_pos + pa::transform_vector(g_basis, s_rh_ho_pos);
                    const pa::Mat3 fb = pa::multiply(g_basis, s_rh_ho_basis);
                    if (pa::valid_basis(fb) && pa::finite(fp)) {
                        wrist_target  = fp + (wrist_target - fp) * w;
                        desired_wrist = pa::slerp_basis(fb, desired_wrist, w);
                    }
                }
            }
            if (!access.is_capture_bank) {
                const pa::Mat3 gi = pa::transpose(g_basis);
                s_rh_last_g_pos   = pa::transform_vector(gi, wrist_target - g_pos);
                s_rh_last_g_basis = pa::multiply(gi, desired_wrist);
                s_rh_last_g_ok    = pa::finite(s_rh_last_g_pos) && pa::valid_basis(s_rh_last_g_basis);
            }
        } else if (!plan.is_aim && !access.is_capture_bank) {
            s_rh_last_g_ok = false; s_rh_ho_on = false; s_rh_ongun_prev = 0.0f;
        }
        // The body-anchored pole direction: torso up (the port's original) or pancreations'
        // out-and-down in the torso frame -- see ArmTuning::pole_out_down.
        pa::Vec3 pole_dir = torso_basis.up;
        if (s_arm_tuning.pole_out_down) {
            const float out = plan.left_side ? 1.0f : -1.0f;
            pole_dir = torso_basis.left * out - torso_basis.up * s_arm_tuning.pole_down;
        }
        // NO STRETCH ON A HAND AN ANIMATION OWNS (pajoinstretch, 2026-09-19). Under a JOINED
        // animation the support hand's target is the authored wrist carried onto the gun, and the
        // gun is pinned to the aim controller -- so an authored punch that reaches far in front of
        // the weapon asks for a target well beyond the arm, and the stretch obliges: "the left hand
        // animation stretches the arm ridiculously". The stretch exists for the PLAYER over-reaching
        // with their own hand; an animation asking is not the player asking. Clamped to real reach
        // for that hand only; the aim arm and every un-joined frame keep pastretch.
        pa::ArmTuning tune_this = tuning_w;
        if (!plan.is_aim && g_cfg.pa_join_stretch == 0 && join_w > 0.001f) tune_this.stretch_max = 1.0f;
        if (!plan.is_aim && !access.is_capture_bank && pa::finite(wrist_target) && pa::valid_basis(desired_wrist)) {
            s_rh_last_pos = wrist_target; s_rh_last_basis = desired_wrist; s_rh_last_ok = true;   // the gun frame's check, next frame
        }
#if HALO_VR_DEV
        const pa::Vec3 drift_final_target = wrist_target;
#endif
        if (!pa::solve_arm_for_tracked_wrist(access.palette, *plan.arm, wrist_target,
                                             desired_wrist, pole_dir, tune_this)) {
            HALO_VR_DEV_ONLY(if (!plan.is_aim) ++s_bail[5];);
            continue;
        }
        any_posed = true;
        if (!plan.is_aim) support_posed = true;
#if HALO_VR_DEV
        if (!plan.is_aim && !access.is_capture_bank && g_cfg.pa_target_frame >= 1) {
            const pa::Vec3 c_pos   = root_position + pa::transform_vector(stage_basis, stage_off);
            const pa::Mat3 c_basis = pa::multiply(stage_basis, controller_raw);
            if (pa::valid_basis(c_basis)) {
                const pa::Mat3 ci = pa::transpose(c_basis);
                const float cm = 304.8f;
                auto local = [&](const pa::Vec3& p, float out[3]) {
                    const pa::Vec3 l = pa::transform_vector(ci, p - c_pos);
                    out[0] = l.x * cm; out[1] = l.y * cm; out[2] = l.z * cm;
                };
                DriftSample d{};
                local(drift_base_target, d.base);
                local(drift_final_target, d.tgt);
                local(access.palette[plan.arm->wrist].position, d.sol);
                d.grab_w = s_dbg_grab_w.load(std::memory_order_relaxed);
                d.place = s_rh_place; d.place_w = s_rh_place_w; d.rack_w = s_rh_rack_w; d.noact_w = s_rh_noact_w;
                d.act_w = s_action.weight; d.join_w = join_w; d.off_w = off_w; d.hold_w = hold_w; d.stock_w = stock_w_all; d.hoff_w = s_rh_hoff_w;
                d.th_w = ::halo::two_hand_hold_weight();
                d.mirror = mirror_free; d.relation = s_aim_relation.have;
                d.hoff = s_rh_ask.hoff_apply; d.freeze = s_rh_ask.hoff_freeze;
                drift_probe(d);
            }
        }
#endif

        // ---- THE FOREARM TAKES ITS SHARE OF THE ROLL (paforearmroll; see Config.hpp). After the
        // solve and the exact wrist placement, because it reads the hand the player will see. The
        // hint is "up for a thumb" in the body frame, leaning back so an arm raised straight up
        // still has one. Twist bones only: the wrist and everything below it do not move.
        {
            pa::ForearmTwistResult tw{};
            const pa::Vec3 thumb_up = torso_basis.up - torso_basis.forward * 0.5f;
            pa::distribute_forearm_twist(access.palette, *plan.arm, forearm_stock, thumb_up,
                                         g_cfg.pa_forearm_roll, g_cfg.pa_forearm_armor,
                                         g_cfg.pa_forearm_bone, &tw);
            if (!access.is_capture_bank) {
                const int h = plan.is_aim ? 0 : 1;
                s_dbg_twist_hand[h].store(tw.hand_deg, std::memory_order_relaxed);
                s_dbg_twist_neutral[h].store(tw.neutral_deg, std::memory_order_relaxed);
                s_dbg_twist_follow[h].store(tw.follow_deg, std::memory_order_relaxed);
                s_dbg_twist_nodes[h].store(tw.nodes, std::memory_order_relaxed);
            }
        }
        HALO_VR_DEV_ONLY(if (!plan.is_aim) ++s_posed;);

        if (!plan.is_aim && !access.is_capture_bank && map->weapon_marker != pa::kNoNode) {
            const auto& wm = access.palette[map->weapon_marker];
            const pa::Mat3 wb = pa::orthonormal_basis(wm);
            if (pa::valid_basis(wb)) {
                const pa::Vec3 gotw = access.palette[plan.arm->wrist].position;
                const pa::Vec3 wrel{gotw.x - wm.position.x, gotw.y - wm.position.y,
                                   gotw.z - wm.position.z};
                const pa::Vec3 hg = pa::transform_vector(pa::transpose(wb), wrel);
                s_dbg_handgun_x = hg.x; s_dbg_handgun_y = hg.y; s_dbg_handgun_z = hg.z;
#if HALO_VR_DEV
                // THE GRAB, MEASURED: achieved hand-in-gun-frame against the authored one. Logged
                // while the hold ramps or the grip is down, ~once a second -- never at rest.
                {
                    static std::uint32_t s_gn = 0;
                    const float gw = s_dbg_grab_w.load(std::memory_order_relaxed);
                    const bool  gr = ::halo::two_hand_support_grip_held();
                    if ((gw > 0.0f || gr) && ((++s_gn) % 60u) == 1u) {
                        const float cm = pa::kMetresPerBlamUnit * 100.0f;
                        const float ex = hg.x - s_dbg_stockhg_x.load(), ey = hg.y - s_dbg_stockhg_y.load(),
                                    ez = hg.z - s_dbg_stockhg_z.load();
                        API::get()->log_info(
                            "[Halo-CampE-UEVR] PALETTE GRAB: w=%.2f grip=%d latched=%d denied=%d | hand in gun "
                            "frame (%.1f,%.1f,%.1f) cm, authored (%.1f,%.1f,%.1f) cm, off by %.1f cm | "
                            "wrist miss %.1f cm",
                            gw, (int)gr, (int)::halo::two_hand_latched(), (int)::halo::two_hand_hold_denied(),
                            hg.x * cm, hg.y * cm, hg.z * cm,
                            s_dbg_stockhg_x.load() * cm, s_dbg_stockhg_y.load() * cm,
                            s_dbg_stockhg_z.load() * cm,
                            std::sqrt(ex * ex + ey * ey + ez * ez) * cm,
                            pa::length(gotw - wrist_target) * cm);
                    }
                }
#endif
            }
            s_dbg_blend = ::halo::two_hand_blend_weight();
            {
                const pa::Mat3 tinv = pa::transpose(torso_basis);
                const pa::Vec3 shf = access.palette[plan.arm->shoulder].position;
                const pa::Vec3 wf  = access.palette[plan.arm->wrist].position;
                const pa::Vec3 ef  = access.palette[plan.arm->elbow].position;
                const pa::Vec3 gw = pa::transform_vector(tinv,
                    pa::Vec3{wf.x - shf.x, wf.y - shf.y, wf.z - shf.z});
                const pa::Vec3 ge = pa::transform_vector(tinv,
                    pa::Vec3{ef.x - shf.x, ef.y - shf.y, ef.z - shf.z});
                s_dbg_gotL_x = gw.x; s_dbg_gotL_y = gw.y; s_dbg_gotL_z = gw.z;
                s_dbg_elbL_x = ge.x; s_dbg_elbL_y = ge.y; s_dbg_elbL_z = ge.z;
                s_dbg_missL = pa::length(wf - wrist_target) * pa::kMetresPerBlamUnit * 100.0f;
#if HALO_VR_DEV
                s_j_tgt.feed(wrist_target);
                s_j_wrist.feed(wf);
                s_j_elbow.feed(ef);
                s_j_ctrl.feed(plan.grip_position / pa::kMetresPerBlamUnit);
                s_j_gap.feed(::halo::g_view_lock_delta.load());
                s_j_view.feed(::halo::g_view_pitch.load());
                {
                    const pa::Vec3 S = shf, E = ef, W = wf;
                    const pa::Vec3 sw = W - S;
                    const float    swl = pa::length(sw);
                    if (swl > 1.0e-5f) {
                        const pa::Vec3 axis = sw / swl;
                        const pa::Vec3 se   = E - S;
                        const pa::Vec3 perp = se - axis * pa::dot(se, axis);
                        s_j_perp.feed(pa::length(perp) * pa::kMetresPerBlamUnit * 100.0f);

                        const pa::Vec3 a = S - E, b = W - E;
                        const float la = pa::length(a), lb = pa::length(b);
                        if (la > 1.0e-5f && lb > 1.0e-5f) {
                            float c = pa::dot(a, b) / (la * lb);
                            c = (c < -1.0f) ? -1.0f : ((c > 1.0f) ? 1.0f : c);
                            s_j_bend.feed(std::acos(c) * 57.29577951f);
                        }
                        // Azimuth of the elbow about the arm axis, referenced to the torso up axis
                        // (aim-free), so this is a shape measure and not a camera measure.
                        const pa::Vec3 ref = torso_basis.up - axis * pa::dot(torso_basis.up, axis);
                        if (pa::length_squared(ref) > 1.0e-8f && pa::length_squared(perp) > 1.0e-8f) {
                            const pa::Vec3 r = pa::normalized(ref);
                            const pa::Vec3 s2 = pa::normalized(perp);
                            const pa::Vec3 t2 = pa::cross(axis, r);
                            s_j_swivel.feed(std::atan2(pa::dot(s2, t2), pa::dot(s2, r)) * 57.29577951f);
                        }
                    }
                }
                {
                    // The drawn hand, position AND orientation, in the aim-free torso frame.
                    const pa::Mat3 tinv2 = pa::transpose(torso_basis);
                    {
                        const pa::Vec3& gp = plan.grip_position;
                        if (s_frz_have && gp.x == s_frz_x && gp.y == s_frz_y && gp.z == s_frz_z) {
                            if (++s_frz_run > s_frz_worst) s_frz_worst = s_frz_run;
                        } else { s_frz_run = 0; }
                        s_frz_x = gp.x; s_frz_y = gp.y; s_frz_z = gp.z; s_frz_have = true;
                    }
                    s_j_upper.feed(pa::length(ef - shf) * pa::kMetresPerBlamUnit * 100.0f);
                    s_j_lower.feed(pa::length(wf - ef) * pa::kMetresPerBlamUnit * 100.0f);
                    s_j_handpos.feed(pa::transform_vector(tinv2,
                        pa::Vec3{wf.x - shf.x, wf.y - shf.y, wf.z - shf.z}));
                    const pa::Mat3 wb2 = pa::orthonormal_basis(access.palette[plan.arm->wrist]);
                    if (pa::valid_basis(wb2)) s_j_handrot.feed(pa::multiply(tinv2, wb2));
                }
#endif
            }
        }

        if (plan.is_aim && !access.is_capture_bank) {
            const pa::Vec3 got = access.palette[plan.arm->wrist].position;
            s_dbg_fwd_x = root_basis.forward.x;
            s_dbg_fwd_y = root_basis.forward.y;
            s_dbg_fwd_z = root_basis.forward.z;
            s_dbg_root_x = root_position.x;
            s_dbg_root_y = root_position.y;
            s_dbg_root_z = root_position.z;
            s_dbg_tgt_x  = wrist_target.x;
            s_dbg_tgt_y  = wrist_target.y;
            s_dbg_tgt_z  = wrist_target.z;
            s_dbg_got_x  = got.x;
            s_dbg_got_y  = got.y;
            s_dbg_got_z  = got.z;
            s_dbg_el_x   = access.palette[plan.arm->elbow].position.x;
            s_dbg_el_y   = access.palette[plan.arm->elbow].position.y;
            s_dbg_el_z   = access.palette[plan.arm->elbow].position.z;
            s_dbg_miss_cm  = pa::length(got - wrist_target) * pa::kMetresPerBlamUnit * 100.0f;
            s_dbg_reach_cm = pa::length(wrist_target -
                                        access.palette[plan.arm->shoulder].position) *
                             pa::kMetresPerBlamUnit * 100.0f;
        }
    }

    if (!any_posed) {
        // Both conventions still settling, or both arms refused. Stock pose, and say so.
        s_drive_stage = "no arm posed (conventions settling?)";
        return false;
    }

    // ---- fingers LAST, deliberately. Wrist placement above is a rigid transform and nothing in
    // the aim path reads finger nodes, so opening a hand cannot perturb where the gun points.
    // Curl inputs are not wired yet -- the hands hold the authored grip until they are.
    const pa::HandCurl closed{};
    pa::apply_hand_openness(access.palette, aim_arm, closed);
    if (tracking.support_valid) pa::apply_hand_openness(access.palette, support_arm, closed);

    // ---- THE SUPPORT HAND'S SHAPE (pahandpose; see Config.hpp). Eased here, on the live drive's own
    // clock, so a grip press closes the hand over ~90 ms instead of snapping; the banks take the
    // result through the mirror like every other driven node.
    //
    // EMPTY-HAND GESTURES (pagesture; see Config.hpp): the controller's grip, trigger and thumb
    // sensor pick a tuned pose from the table (halo_vr_handposes.json), eased between. The support hand whenever it is free -- on the
    // gun the grab weight hands the fingers back to the authored grip, as before -- and the AIM
    // hand only while unarmed or in emote mode, eased in and out so the weapon coming back does not
    // snap the fingers.
    if (g_cfg.pa_hand_pose) {
        const float rest = g_cfg.pa_hand_rest < -1.0f ? -1.0f : (g_cfg.pa_hand_rest > 1.0f ? 1.0f : g_cfg.pa_hand_rest);
        if (!access.is_capture_bank) {
            static std::chrono::steady_clock::time_point s_shape_t{};
            const auto now = std::chrono::steady_clock::now();
            float dt = std::chrono::duration<float>(now - s_shape_t).count();
            s_shape_t = now;
            if (!(dt > 0.0f) || dt > 0.1f) dt = 0.1f;
            const float k = 1.0f - std::exp(-dt / 0.045f);
            const float target = ::halo::two_hand_support_grip_held() ? 1.0f : rest;
            s_sup_curl += (target - s_sup_curl) * k;
            if (g_cfg.pa_gesture != 0) {
                for (int h = 0; h < 2; ++h) {
                    // The support hand's grip is the hold's own (it honours bindtwohand too).
                    const bool grip = (h == 1) ? ::halo::two_hand_support_grip_held()
                                               : s_in_grip[0].load(std::memory_order_relaxed);
                    pa::ease_pose_blend(s_pose_blend[h],
                                        pa::pose_for_inputs(grip, s_in_trig[h].load(std::memory_order_relaxed),
                                                            s_in_thumb[h].load(std::memory_order_relaxed)),
                                        dt, 0.045f);
                }
            }
            // The aim hand gestures while unarmed, and in EMOTE MODE (weapon put away over the left
            // shoulder). The pose table serves both hands as-is: the rig is a behaviour mirror (every
            // right-hand finger offset is the left's negated), so the same parent-relative rotations
            // -- recorded poses and trims alike -- give the mirror image. Checked on the recording:
            // every joint of every pose on the exact mirror, pinky included: a posed hand takes the
            // skeleton's own offsets (kHandBoneOffsetL, the left hand's; the right negated), not the
            // live ones the weapon's hold animation moves.
            const bool aim_free = s_unarmed.load(std::memory_order_relaxed) || ::halo::holster_emote_active();
            const float aw = (g_cfg.pa_gesture != 0 && aim_free) ? 1.0f : 0.0f;
            s_aim_gesture_w += (aw - s_aim_gesture_w) * (1.0f - std::exp(-dt / 0.12f));
            if (s_aim_gesture_w < 0.001f && aw <= 0.0f) s_aim_gesture_w = 0.0f;
        }
        // THE POSE TABLE (halo_vr_handposes.json), copied per drive: ~1.3 KB, no engine call.
        // pahandrest offsets the fingers each pose leaves relaxed.
        pa::HandPose table[pa::kHandPoseCount];
        {
            const int front = s_pose_front.load(std::memory_order_acquire);
            if (front < 0) pa::default_hand_poses(table);
            else for (int p = 0; p < pa::kHandPoseCount; ++p) table[p] = s_pose_tables[front].p[p];
        }
        if (rest != 0.0f) {
            for (int f = 0; f < pa::kHandFingers; ++f) table[static_cast<int>(pa::HandPoseId::Rest)].finger[f].curl += rest;
            for (int f = 1; f < pa::kHandFingers; ++f) table[static_cast<int>(pa::HandPoseId::RestIndex)].finger[f].curl += rest;
            for (int f = 1; f < 4; ++f)                table[static_cast<int>(pa::HandPoseId::Ok)].finger[f].curl += rest;
        }
        if (tracking.support_valid && support_posed) {
            const float on_gun = s_dbg_grab_w.load(std::memory_order_relaxed);
            if (g_cfg.pa_gesture != 0) pa::apply_hand_pose(access.palette, support_arm,
                                                           pa::blend_hand_poses(table, s_pose_blend[1]), on_gun);
            else                       pa::apply_hand_shape(access.palette, support_arm, s_sup_curl, on_gun);
        }
        if (s_aim_gesture_w > 0.001f)
            pa::apply_hand_pose(access.palette, aim_arm, pa::blend_hand_poses(table, s_pose_blend[0]),
                                1.0f - s_aim_gesture_w);
    }
    // ---- THE HANDS HELD STILL: a hand placed rigidly from the live pose keeps the live FINGERS,
    // so under mode 3 "the fingers still animate". The aim hand's shape goes to its rest by the
    // hold weight; the support hand's by the off weight, but only as far as it is on the gun (a
    // free hand keeps the shape given above).
    if (melee_gun_w > 0.001f && s_aim_fingers_have)
        pa::blend_hand_to_rest(access.palette, aim_arm, s_aim_fingers, pa::kMaxPaletteNodes, melee_gun_w);
    if (melee_left_w > 0.001f && s_sup_fingers_have && tracking.support_valid) {
        const float on_gun = s_dbg_grab_w.load(std::memory_order_relaxed);
        if (on_gun > 0.001f)
            pa::blend_hand_to_rest(access.palette, support_arm, s_sup_fingers, pa::kMaxPaletteNodes, melee_left_w * on_gun);
    }
    // ---- THE MANUAL RELOAD'S HOLDS (features_pa_support_hand): the magazine, the shell, the charging
    // handle -- whole shapes from the game's own reload, over whatever the gestures gave the fingers.
    // A pinched shell eases into the push on top of the pinch: the game's own load, frame 417 into frame 424.
    if (tracking.support_valid && support_posed && s_rh_shape != pa::HeldShape::None && s_rh_shape_w > 0.001f) {
        // THE POSE OVERRIDE (handPoseOverride / rack.handPoseOverride; user 2026-11-13: the shotgun's own reload never holds
        // a shell properly -- it rests on the thumb, off screen until the push): a pose by name from halo_vr_handposes.json,
        // the player's own or a tuned one, over the fingers. Else a frame of the game's own reload the player chose
        // (handPose / rack.handPose), else the shape's own.
        const pa::CustomHandPose* ovr = nullptr;
        int tuned = -1;
        if (s_rh_override[0] != 0) {
            const int front = s_pose_front.load(std::memory_order_acquire);
            if (front >= 0)
                for (int i = 0; i < s_pose_tables[front].ncustom && ovr == nullptr; ++i)
                    if (_stricmp(s_pose_tables[front].custom[i].name, s_rh_override) == 0) ovr = &s_pose_tables[front].custom[i];
            if (ovr == nullptr)
                for (int p = 0; p < pa::kHandPoseCount; ++p)
                    if (_stricmp(pa::hand_pose_name(static_cast<pa::HandPoseId>(p)), s_rh_override) == 0) tuned = p;
        }
        if (ovr != nullptr) {
            float joints[pa::kHandFingers][4][4];
            pa::custom_hand_pose_joints(*ovr, joints);
            pa::apply_finger_rotations(access.palette, support_arm, joints, s_rh_shape_w);
        } else if (tuned >= 0) {
            const int front = s_pose_front.load(std::memory_order_acquire);
            pa::HandPose def[pa::kHandPoseCount];
            if (front < 0) pa::default_hand_poses(def);
            pa::apply_hand_pose(access.palette, support_arm, front < 0 ? def[tuned] : s_pose_tables[front].p[tuned], 1.0f - s_rh_shape_w);
        }
        else if (const pa::PoseFrame* pf = pa::pose_at(s_rh_finger_pose)) {
            // Between two frames: each joint normalised-lerped toward the next frame's (the same joint, a frame apart).
            if (const pa::PoseFrame* p2 = rh_next_frame(s_rh_finger_pose, s_rh_finger_pose2, s_rh_finger_blend)) {
                float joints[5][4][4];
                const float w = s_rh_finger_blend;
                for (int f = 0; f < 5; ++f)
                    for (int j = 0; j < 4; ++j) {
                        const float* q1 = pf->fingers[f][j];
                        const float* q2 = p2->fingers[f][j];
                        const float sgn = (q1[0] * q2[0] + q1[1] * q2[1] + q1[2] * q2[2] + q1[3] * q2[3]) < 0.0f ? -1.0f : 1.0f;
                        float n = 0.0f;
                        for (int k = 0; k < 4; ++k) { joints[f][j][k] = q1[k] + (sgn * q2[k] - q1[k]) * w; n += joints[f][j][k] * joints[f][j][k]; }
                        n = n > 1e-12f ? 1.0f / std::sqrt(n) : 1.0f;
                        for (int k = 0; k < 4; ++k) joints[f][j][k] *= n;
                    }
                pa::apply_finger_rotations(access.palette, support_arm, joints, s_rh_shape_w);
            } else {
                pa::apply_finger_rotations(access.palette, support_arm, pf->fingers, s_rh_shape_w);
            }
        }
        else pa::apply_held_shape(access.palette, support_arm, s_rh_shape, s_rh_shape_w);
        if (s_rh_shape == pa::HeldShape::ShellPinch && s_rh_push > 0.001f)
            pa::apply_held_shape(access.palette, support_arm, pa::HeldShape::Shell, s_rh_shape_w * s_rh_push);
    }
#if HALO_VR_DEV
    if (g_cfg.two_hand_log && !access.is_capture_bank && tracking.support_valid && support_posed) {
        static std::uint32_t s_mn = 0;
        if (((++s_mn) % 90u) == 1u) {
            const pa::Mat3 sinv = pa::transpose(stage_basis);
            const auto& wr = access.palette[aim_arm.wrist];
            const auto& wl = access.palette[support_arm.wrist];
            const pa::Vec3 pr = pa::transform_vector(sinv, wr.position - root_position);
            const pa::Vec3 pl = pa::transform_vector(sinv, wl.position - root_position);
            const pa::Vec3 dpos{pl.x - pr.x, pl.y + pr.y, pl.z - pr.z};
            const pa::Mat3 br = pa::multiply(sinv, pa::orthonormal_basis(wr));
            const pa::Mat3 bl = pa::multiply(sinv, pa::orthonormal_basis(wl));
            const pa::Mat3 bm{ pa::Vec3{-br.forward.x, br.forward.y, -br.forward.z},
                               pa::Vec3{-br.left.x,    br.left.y,    -br.left.z},
                               pa::Vec3{-br.up.x,      br.up.y,      -br.up.z} };
            float tr = pa::dot(bl.forward, bm.forward) + pa::dot(bl.left, bm.left) + pa::dot(bl.up, bm.up);
            float ca = (tr - 1.0f) * 0.5f; ca = ca < -1.0f ? -1.0f : (ca > 1.0f ? 1.0f : ca);
            // The support wrist's OWN pose in the stage frame: with the support controller held
            // still these must not change when only the aim controller moves.
            const float cm = pa::kMetresPerBlamUnit * 100.0f;
            API::get()->log_info(
                "[Halo-CampE-UEVR] PALETTE MIRROR: support wrist vs the mirror image of the aim wrist: "
                "%.1f cm, %.1f deg | relation latched=%d stable=%d | curl=%.2f grabw=%.2f | support "
                "wrist stage pos=(%.2f,%.2f,%.2f)cm fwd=(%.4f,%.4f,%.4f) up=(%.4f,%.4f,%.4f) | forearm "
                "roll x%.2f: aim hand %.0f deg added (authored is %.0f short of thumb-up) -> follows %.0f on "
                "%d bones; support %.0f (%.0f) -> %.0f on %d",
                pa::length(dpos) * cm, std::acos(ca) * 57.2957795f,
                (int)s_aim_relation.have, s_aim_relation.stable, s_sup_curl,
                s_dbg_grab_w.load(std::memory_order_relaxed),
                pl.x * cm, pl.y * cm, pl.z * cm,
                bl.forward.x, bl.forward.y, bl.forward.z, bl.up.x, bl.up.y, bl.up.z,
                g_cfg.pa_forearm_roll,
                s_dbg_twist_hand[0].load(), s_dbg_twist_neutral[0].load(), s_dbg_twist_follow[0].load(),
                s_dbg_twist_nodes[0].load(),
                s_dbg_twist_hand[1].load(), s_dbg_twist_neutral[1].load(), s_dbg_twist_follow[1].load(),
                s_dbg_twist_nodes[1].load());
        }
    }
#endif

    // Whether the weapon bone was actually CARRIED to the rig target on this live frame, for the
    // scope's socket handshake: its conversion reads the socket's world transform, and a socket
    // still at the stock animation's place (the carry not yet up at spawn, an origin hold) is 40 cm
    // from where it will be once the carry runs -- measured at the first scope-in after a spawn,
    // which converted on exactly that and put the pane off to the right until the next swap.
    if (!access.is_capture_bank) s_stock_carry.store(wpn_delta_valid, std::memory_order_relaxed);

    // ---- HANDS-ONLY, last of all. Everything above has already run, so this only decides what is
    // VISIBLE -- see Config.hpp pa_hands_only. Fails visible: a false return leaves the arms shown.
    HALO_VR_DEV_ONLY(
        if (!s_tag_have) { s_tag_have = true; s_tag_last = access.model_tag; s_tag_a = access.model_tag; }
        else if (access.model_tag != s_tag_last) { ++s_tag_switches; s_tag_b = access.model_tag;
                                                  s_tag_last = access.model_tag; });
    if (g_cfg.pa_hands_only != 0) {
        const bool hid = pa::collapse_to_hands(access.palette, access.node_count,
                                               map->left, map->right,
                                               map->weapon_nodes, map->weapon_count);
        HALO_VR_DEV_ONLY(if (hid) ++s_hands_applied;);
    }

    // ---- pasprintanim 2: THE WHOLE ANIMATION, NO TRACKING. Everything this drive did is eased back
    // out toward the stock pose snapped at the top -- the arms and the gun play the sprint as the
    // game authored it, in the mesh's own frame, and come back to the controllers as it ends.
    if (sprint_stock_w > 0.001f && stock_count > 0) {
        for (std::size_t k = 0; k < stock_count; ++k) {
            pa::BlamMatrix4x3&       m = access.palette[stock_nodes[k]];
            const pa::BlamMatrix4x3& s = stock_snapshot[k];
            const pa::Mat3 drv = pa::orthonormal_basis(m), stk = pa::orthonormal_basis(s);
            if (!pa::valid_basis(drv) || !pa::valid_basis(stk)) continue;
            const pa::Mat3 b = pa::slerp_basis(drv, stk, sprint_stock_w);
            m.forward = b.forward; m.left = b.left; m.up = b.up;
            m.position = m.position + (s.position - m.position) * sprint_stock_w;
        }
    }

    // ---- Capture the live solve for the banks (see s_bank_mirror): the driven nodes only --
    // both arms' subtrees, the chest node when that route is on, and everything but the root when
    // hands-only has scaled the rest. Fingers sit inside the wrist subtrees already.
    if (!access.is_capture_bank && s_bank_mirror != 0) {
        s_mirror_n = 0;
        auto add = [&](std::uint8_t i) {
            if (i == 0 || i >= access.node_count || s_mirror_n >= pa::kMaxPaletteNodes) return;
            for (std::uint32_t k = 0; k < s_mirror_n; ++k) if (s_mirror_idx[k] == i) return;
            s_mirror_idx[s_mirror_n++] = i;
            s_mirror_rec[i] = access.palette[i];
        };
        if (g_cfg.pa_hands_only != 0) {
            for (std::uint32_t i = 1; i < access.node_count; ++i) add((std::uint8_t)i);
        } else {
            for (std::size_t k = 0; k < map->right.shoulder_count; ++k) add(map->right.shoulder_subtree[k]);
            for (std::size_t k = 0; k < map->left.shoulder_count;  ++k) add(map->left.shoulder_subtree[k]);
            if (chest_route) add((std::uint8_t)s_pa_chest_node);
            // The weapon carry (pawpn=1) rewrites the weapon nodes on the live slot; without them in
            // the mirror the banks keep the stock, camera-glued gun and the carry never shows.
            if (g_cfg.pa_weapon) for (std::size_t k = 0; k < map->weapon_count; ++k) add(map->weapon_nodes[k]);
        }
        s_mirror_tag   = access.model_tag;
        s_mirror_count = access.node_count;
        s_mirror_valid = (s_mirror_n > 0);
    }

    if (!access.is_capture_bank)
        ::halo::features_pa_drive_done({access.palette, access.node_count, access.model_tag, access.weapon_slot,
                                        aim_arm.wrist_subtree, aim_arm.wrist_count, support_arm.wrist_subtree, support_arm.wrist_count,
                                        map->weapon_nodes, map->weapon_count, root_position, stage_basis, composition, wscale,
                                        s_tracking.hmd_position, s_tracking.aim_grip_position, s_tracking.aim_grip_rotation,
                                        tracking.hmd_position, tracking.support_grip_position, tracking.support_grip_rotation,
                                        tracking.support_valid});
    if (!access.is_capture_bank) note_solve_origin(tracking, body_anchored, wscale);
    s_drive_stage = "DRIVING";
    s_drive_ok.fetch_add(1, std::memory_order_relaxed);
    return true;
}

// ---- POSE CAPTURE, on the tick -----------------------------------------------------------------

bool capture_tracking_into(TrackingSnapshot& snap) {
    const auto hmd = API::VR::get_hmd_index();
    ::halo::Vec3 p{}; ::halo::Quat q{};
    if (hmd < 0 || !get_pose(hmd, &p, &q, /*use_aim=*/false)) return false;
    snap.hmd_position = from_math(p);
    snap.hmd_rotation = from_math(q);

    // THE STANDING ORIGIN, the same term UEVR's own controller attachments use (UObjectHook composes
    // hand_world = view_location - gamespace(hand - standing_origin)) and the same one the rig route
    // measures its hand from (rigbodyanchor). It is where the play area's origin sits; UEVR renders
    // the eye at the camera displaced by (hmd - standing_origin), so it is what "your body" is
    // anchored to when you physically walk. Zeroed and marked invalid if the runtime has none.
    // The origin the RENDERED eye is at, not UEVR's: the head block moves the eye back out of a wall
    // and the arms have to move with it, or the view stops at the wall while the hands carry on into
    // it (core/EyeTrace.hpp). Everything below that reads standing_origin then follows the clamp.
    {
        const auto so = ::halo::rendered_standing_origin(&p);
        snap.standing_origin = pa::Vec3{so.x, so.y, so.z};
        snap.origin_valid = std::isfinite(so.x) && std::isfinite(so.y) && std::isfinite(so.z);
    }

    // STAGE-ANCHORED COMPOSITION. The palette root is the stick-driven game camera with no HMD
    // content in it, and UEVR renders the view as game-camera * (recenter-offset * hmd). The
    // recenter offset is therefore the exact map from stage space onto that root. Composing with
    // the inverse HMD instead subtracts a head rotation the root never contained, which
    // counter-rotates the weapon and hands against every head turn.
    {
        const auto ro = API::VR::get_rotation_offset();
        snap.stage_rotation = pa::Quat{ro.x, ro.y, ro.z, ro.w};
    }

    // Grip pose for POSITION, aim pose for DIRECTION. Plugin.cpp documents why they are not
    // interchangeable here: get_aim_pose() produces teleport-scale translation readings, so its
    // rotation is usable and its position is not.
    // Runtime device indices, not the literals 0/1 -- index 0 is the HMD in UEVR. Same fix as
    // TwoHandAim.cpp; the literals were the folder's original and had never run.
    const int32_t aim_idx     = g_cfg.aim_left_hand ? API::VR::get_left_controller_index()
                                                    : API::VR::get_right_controller_index();
    const int32_t support_idx = g_cfg.aim_left_hand ? API::VR::get_right_controller_index()
                                                    : API::VR::get_left_controller_index();
    if (aim_idx < 0) return false;

    if (!get_pose(aim_idx, &p, &q, /*use_aim=*/false)) return false;
    snap.aim_grip_position = from_math(p);
    snap.aim_grip_rotation = from_math(q);
    if (get_pose(aim_idx, &p, &q, /*use_aim=*/true)) snap.aim_aim_rotation = from_math(q);
    else                                             snap.aim_aim_rotation = snap.aim_grip_rotation;

    if (get_pose(support_idx, &p, &q, /*use_aim=*/false)) {
        snap.support_grip_position = from_math(p);
        snap.support_grip_rotation = from_math(q);
        snap.support_aim_rotation  = snap.support_grip_rotation;
        if (get_pose(support_idx, &p, &q, /*use_aim=*/true)) snap.support_aim_rotation = from_math(q);
        snap.support_valid = true;
    }

    snap.valid = true;
    return true;
}

// The gesture inputs, GAME THREAD. Handles are retried until the runtime has built its action set
// (a cached null would silently kill the feature). The thumb sensor is ANY of the capacitive thumb
// actions UEVR binds for that hand -- it binds no thumbstick- or trackpad-touch action at all.
void sample_hand_inputs() {
    if (g_cfg.pa_gesture == 0) return;
    // TRIGGER TOUCH, WHEN THE BACKEND HAS IT. The index should follow the capacitive TOUCH on the
    // trigger, not a pull -- a pull fires (or throws a grenade on the off hand), so a fist that needs
    // one is a fist that throws a grenade. Stock UEVR binds no /input/trigger/touch path (its OpenXR
    // table has trigger, squeeze, A/B/X/Y touch and the thumbrest only), so these handles are null on
    // it and the index falls back to the pull. A backend that adds the action lights this up with no
    // plugin change.
    static UEVR_ActionHandle s_trig_touch[2] = {nullptr, nullptr};   // [left, right]
    static const char* const kTrigTouch[2] = {"/actions/default/in/TriggerTouchLeft",
                                              "/actions/default/in/TriggerTouchRight"};
    // A handle that is still null is RETRIED only every 64 calls (~2 s): on stock UEVR four of these
    // names never exist, and each lookup builds a string and hashes it -- ~128 allocations a second on
    // the game thread for nothing, forever (pre-release audit, 2026-09-18). The first call looks up.
    static uint32_t s_lookup_n = 0;
    const bool lookup = (s_lookup_n++ % 64u) == 0u;
    for (int side = 0; side < 2; ++side)
        if (lookup && s_trig_touch[side] == nullptr) s_trig_touch[side] = API::VR::get_action_handle(kTrigTouch[side]);
    static UEVR_ActionHandle s_grip = nullptr, s_trig = nullptr;
    // The thumb sensor: A/X and B/Y touch, the thumbrest -- and a THUMBSTICK touch, which stock UEVR
    // does not bind (its OpenXR table has thumbstick and thumbstick/click only); the fourth name is
    // for a backend that adds it, and is simply null on stock UEVR. The thumbrest action is also the
    // one a player can route thumbstick/touch into from UEVR's own OpenXR bindings editor (see the
    // dev catalog), which then needs no change here.
    static UEVR_ActionHandle s_touch[2][4] = {{nullptr, nullptr, nullptr, nullptr}, {nullptr, nullptr, nullptr, nullptr}};   // [left,right][A,B,rest,stick]
    static const char* const kTouch[2][4] = {
        {"/actions/default/in/AButtonTouchLeft",  "/actions/default/in/BButtonTouchLeft",  "/actions/default/in/ThumbrestTouchLeft",  "/actions/default/in/ThumbstickTouchLeft"},
        {"/actions/default/in/AButtonTouchRight", "/actions/default/in/BButtonTouchRight", "/actions/default/in/ThumbrestTouchRight", "/actions/default/in/ThumbstickTouchRight"}};
    if (lookup && s_grip == nullptr) s_grip = API::VR::get_action_handle("/actions/default/in/Grip");
    if (lookup && s_trig == nullptr) s_trig = API::VR::get_action_handle("/actions/default/in/Trigger");
    for (int side = 0; side < 2; ++side)
        for (int k = 0; k < 4; ++k)
            if (lookup && s_touch[side][k] == nullptr) s_touch[side][k] = API::VR::get_action_handle(kTouch[side][k]);
    // hand 0 = aim, 1 = support; side 0 = left, 1 = right
    for (int hand = 0; hand < 2; ++hand) {
        const bool is_left = (hand == 0) == (g_cfg.aim_left_hand != 0);
        const int  side    = is_left ? 0 : 1;
        const auto src     = is_left ? API::VR::get_left_joystick_source() : API::VR::get_right_joystick_source();
        bool thumb = false;
        for (int k = 0; k < 4; ++k)
            thumb = thumb || (s_touch[side][k] != nullptr && API::VR::is_action_active(s_touch[side][k], src));
        s_in_grip[hand].store(s_grip != nullptr && API::VR::is_action_active(s_grip, src), std::memory_order_relaxed);
        // Touch OR pull. A backend that HAS the touch action does not mean a controller that has the
        // sensor (WMR, Vive wands): with touch alone the index would never curl on those. A pull is
        // always also a touch where the sensor exists, so the OR costs nothing on Quest/Index.
        const bool trig = (s_trig_touch[side] != nullptr && API::VR::is_action_active(s_trig_touch[side], src))
                       || (s_trig != nullptr && API::VR::is_action_active(s_trig, src));
        s_in_trig[hand].store(trig, std::memory_order_relaxed);
        s_in_thumb[hand].store(thumb, std::memory_order_relaxed);
    }
}

void capture_tracking() {
    sample_hand_inputs();
    TrackingSnapshot snap{};
    if (!capture_tracking_into(snap)) {
        s_tracking_ready.store(false, std::memory_order_release);
        return;
    }
    s_tracking = snap;
    s_tracking_ready.store(true, std::memory_order_release);
}

// ---- THE PER-WEAPON FIX: resolve it, and run the freeze-and-align capture. GAME THREAD ----------
//
// NOT BEHIND HALO_VR_DEV, deliberately. This is a player-facing calibration, the same family as the
// End and Page Down gestures, and it logs once per gesture rather than per frame -- it answers "put
// this weapon where I am holding it", not "what is the plugin doing". The per-tick cost is a pointer
// read and a substring compare; nothing here sweeps anything.
//
// THE GESTURE. Hold the per-weapon key (wpncalibkey, INSERT by default): the weapon stops where it
// is. Move your controller so it sits where the frozen grip is, and release. The difference between
// where your hand WAS and where it IS now is the rigid delta this weapon needed, and it is composed
// onto whatever that weapon already had -- so repeat captures REFINE rather than reset, exactly as
// the existing calibrations do.
//
// WHY THE SOLVE IS EXACT. Both the frozen and the live pose are the stage-frame pair the drive
// publishes, so the answer is
//
//     d_rot = live_basis^T * frozen_basis          (a rotation in the live pose's own frame)
//     d_pos = live_basis^T * (frozen_off - live_off)
//
// with no camera, no root and no lift anywhere in it. Nothing the aim did during the hold can reach
// it. Composed onto the stored entry by blindcowboy24's rule -- W' = W * d_rot, T' = T + W * d_pos
// -- which is the pairing that makes "apply" and "solve" inverses of each other rather than two
// nearly-agreeing formulas.
//
// ONE FRAME STALE, AND THAT IS FINE. The drive runs from the game's own builder later in the frame,
// so the carry read at an edge is the previous frame's -- about 11 ms, a millimetre or two of hand
// travel. The capture already has a 20-frame minimum for a much larger reason (a stab at the key is
// not a deliberate alignment), so a frame of latency is well inside the gesture's own noise.
void weapon_fix_tick() {
    // ---- WHICH ENTRY APPLIES. weapon_offset_current_class() is published each tick by machinery
    // that already paid for the reflection (WeaponOffset.hpp), so this costs a pointer read.
    //
    // CONSEQUENCE WORTH KNOWING: that publisher returns early when wpnoffsets=0, so the per-weapon
    // fix goes quiet in that configuration too. wpnoffsets ships ON and is a no-op with an empty
    // table, so this is a documented coupling rather than a hazard -- but it is why turning that key
    // off appears to disable a feature that has nothing to do with it.
    const char* cls = ::halo::weapon_offset_current_class();
    const ::halo::WeaponFix* fix = g_cfg.pa_weapon ? ::halo::weapon_fix_for(cls) : nullptr;
    if (fix != nullptr) {
        const pa::Mat3 m = pa::rotation_basis(
            pa::normalized(pa::Quat{fix->q[0], fix->q[1], fix->q[2], fix->q[3]}));
        // A stored quaternion that is not a rotation is dropped rather than applied. normalized()
        // already turns a zero or non-finite quaternion into identity, so what this catches is a
        // hand-edited line -- and identity here means "this weapon has no fix", which is exactly
        // the right answer for one.
        if (pa::valid_basis(m)) {
            s_wfix_rot = m;
            s_wfix_pos = pa::Vec3{fix->t[0], fix->t[1], fix->t[2]} / pa::kMetresPerBlamUnit;
            s_wfix_have.store(true, std::memory_order_release);
        } else {
            s_wfix_have.store(false, std::memory_order_release);
        }
    } else {
        s_wfix_have.store(false, std::memory_order_release);
    }

    // The rig path's release latch, drained every tick rather than only at our own falling edge.
    // ORDER-INDEPENDENT ON PURPOSE: Plugin.cpp polls the key in a different callback, so whether
    // its falling edge lands before or after this function within a tick is not something either
    // side should have to know. Draining it here means the latch can never survive to be claimed
    // by an unrelated End solve later, which is the failure the latch exists to prevent.
    //
    // GATED ON OWNERSHIP, and the gate is not decoration. This function runs whenever the palette
    // ARM driver is selected, which is NOT the same condition as the palette owning the WEAPON --
    // armdriver=2 with pawpn=0 is arms-here, gun-on-the-rig. Draining unconditionally there would
    // eat the latch belonging to the rig's own capture, and INSERT would silently stop working for
    // the exact configuration that still needs it. Same predicate WeaponCalib.cpp stands down on.
    if (palettearm_weapon_calib_owns()) (void)::halo::wpn_calib_take_pending();

    static bool     s_held = false;
    static bool     s_armed = false;
    static uint32_t s_frames = 0;
    static float    s_gap0 = 0.0f;

    // FOCUS IS PART OF THE HOLD, and leaving it out latches the freeze forever.
    //
    // Plugin.cpp polls wpn_calib_key only while the game window has focus, so alt-tabbing away
    // mid-hold stops the poll with the key state stuck DOWN -- our hold would never end, and the
    // weapon would hang in mid-air with no way back short of a restart. Reading focus here makes
    // that a falling edge, and the edge handler below treats an unfocused one as an ABORT rather
    // than a release: the hand is not where the player left it, so there is nothing honest to solve.
    // palettearm_weapon_owns(), not g_cfg.pa_weapon: it is the SAME predicate WeaponCalib.cpp stands
    // down on, so exactly one of the two capture paths can ever claim a press. Two nearly-identical
    // conditions in two files is how a press ends up writing both destinations, or neither.
    const bool focused = ::halo::game_window_focused();
    const bool held = palettearm_weapon_calib_owns() && focused && ::halo::wpn_calib_held();
    const bool was  = s_held;
    s_held = held;

    if (held && !was) {
        // RISING EDGE. Refuse to freeze on a carry we have never seen produced: latching an
        // uninitialised basis would pin the weapon to garbage and then solve against it.
        if (!s_wcarry_valid.load(std::memory_order_acquire) || !pa::valid_basis(s_wcarry.basis)) {
            s_armed = false;
            API::get()->log_info("[Halo-CampE-UEVR] WPNFIX: nothing to freeze -- the palette weapon "
                                 "carry has not run yet (no weapon in hand, or the drive is not "
                                 "posing it). Capture ignored.");
        } else {
            s_wfreeze = s_wcarry;
            s_wfreeze_active.store(true, std::memory_order_release);
            s_armed  = true;
            s_frames = 0;
            s_gap0   = ::halo::g_view_lock_delta.load();
            API::get()->log_info("[Halo-CampE-UEVR] WPNFIX: weapon FROZEN -- put your controller "
                                 "where the grip is, then release.");
        }
    }
    if (held) { if (s_frames < 0xFFFFFFFFu) ++s_frames; return; }
    if (!was) return;

    // ---- FALLING EDGE. Release the freeze FIRST, whatever happens below: a solve that refuses
    // must still give the weapon back to the hand, or the gun stays pinned in mid-air forever.
    s_wfreeze_active.store(false, std::memory_order_release);
    if (!s_armed) return;
    s_armed = false;
    if (!focused) {
        API::get()->log_info("[Halo-CampE-UEVR] WPNFIX: the game window lost focus during the hold "
                             "-- capture abandoned and the weapon released. Nothing captured.");
        return;
    }

    // 20 frames ~ a fifth of a second. A stab at the key is not a deliberate alignment, and a
    // capture taken from one is a weapon nudged somewhere nobody chose.
    constexpr uint32_t kMinFreezeFrames = 20;
    if (s_frames < kMinFreezeFrames) {
        API::get()->log_info("[Halo-CampE-UEVR] WPNFIX: released after %u frames -- too short to be "
                             "a deliberate match. Nothing captured.", s_frames);
        return;
    }
    if (!s_wcarry_valid.load(std::memory_order_acquire) || !pa::valid_basis(s_wcarry.basis)) {
        API::get()->log_info("[Halo-CampE-UEVR] WPNFIX: the weapon carry stopped during the hold "
                             "(weapon swapped, or tracking dropped). Nothing captured.");
        return;
    }

    const pa::Mat3 live_inv = pa::transpose(s_wcarry.basis);
    const pa::Mat3 d_rot    = pa::multiply(live_inv, s_wfreeze.basis);
    const pa::Vec3 d_pos_m  =
        pa::transform_vector(live_inv, s_wfreeze.offset - s_wcarry.offset) * pa::kMetresPerBlamUnit;

    const float dm = pa::length(d_pos_m);
    // Rotation angle from the trace: tr = 1 + 2cos(theta).
    const float tr = d_rot.forward.x + d_rot.left.y + d_rot.up.z;
    float cosang = (tr - 1.0f) * 0.5f;
    cosang = cosang < -1.0f ? -1.0f : (cosang > 1.0f ? 1.0f : cosang);
    const float ang = std::acos(cosang) * 57.2957795f;

    // THE PLAYER'S FIRST CAPTURE FOR A WEAPON IS ALLOWED A LARGE ROTATION, later ones are not.
    //
    // blindcowboy24 measured why and it is worth keeping: the first thing a capture absorbs is any
    // fixed convention mismatch between where the gun renders and where the maths thinks the hand
    // is, and on his build every clean, deliberate capture solved to ~100 degrees of yaw with the
    // controller placed ON the rendered gun. A gate tight enough to call that a dropout refuses the
    // one measurement that would name it. Once the player HAS a capture the bound tightens, so a
    // genuine tracking dropout can no longer corrupt a calibration they worked for.
    //
    // "FIRST" MEANS THEY HAVE NO CAPTURE OF THEIR OWN -- not that the table is empty. A SHIPPED
    // baseline entry does not remove that convention mismatch for this player: it was solved on
    // somebody else's controllers and grip. Testing the merged table instead would hand a tight
    // 60-degree bound to the very first capture of any weapon we ship a value for, and reject it.
    const ::halo::WeaponFix* prior = ::halo::weapon_fix_for(cls);
    const bool  first   = (prior == nullptr) || !prior->captured;
    const float ang_max = first ? 175.0f : 60.0f;
    if (!std::isfinite(dm) || dm > 1.0f || !std::isfinite(ang) || ang > ang_max) {
        API::get()->log_info("[Halo-CampE-UEVR] WPNFIX: REJECTED (moved %.2f m, rotated %.0f deg, "
                             "limit %.0f) -- tracking dropped, or the weapon changed mid-hold. "
                             "Nothing captured.", dm, ang, ang_max);
        return;
    }

    const std::string key = ::halo::weapon_key();
    if (key.empty()) {
        API::get()->log_info("[Halo-CampE-UEVR] WPNFIX: no weapon in hand -- nothing captured.");
        return;
    }

    // COMPOSE ONTO THE EFFECTIVE DELTA, so repeat captures refine rather than reset.
    //
    // `prior` is whatever weapon_fix_for() resolved -- which may be the SHIPPED baseline rather
    // than one of the player's own, and that is the correct base to compose onto: the player was
    // aligning against the gun AS RENDERED, and the shipped delta was already in that render.
    // Composing onto identity instead would silently discard the shipped fit at the moment they
    // tried to refine it, and the weapon would jump by exactly that fit on release.
    //
    // The result is then stored as a CAPTURED entry, which outranks the shipped one it was built
    // from -- start from ours, end up with theirs, and deleting their file returns to ours.
    pa::Mat3 old_rot{};
    pa::Vec3 old_pos{};
    if (prior != nullptr) {
        const pa::Mat3 m = pa::rotation_basis(
            pa::normalized(pa::Quat{prior->q[0], prior->q[1], prior->q[2], prior->q[3]}));
        if (pa::valid_basis(m)) old_rot = m;
        old_pos = pa::Vec3{prior->t[0], prior->t[1], prior->t[2]};
    }
    const pa::Mat3 new_rot = pa::multiply(old_rot, d_rot);
    const pa::Vec3 new_pos = old_pos + pa::transform_vector(old_rot, d_pos_m);
    if (!pa::valid_basis(new_rot) || !pa::finite(new_pos)) {
        API::get()->log_info("[Halo-CampE-UEVR] WPNFIX: the composed result is not a rotation -- "
                             "'%s' left unchanged.", key.c_str());
        return;
    }

    const pa::Quat qn = pa::rotation_from_basis(new_rot);
    const float q[4] = {qn.x, qn.y, qn.z, qn.w};
    const float t[3] = {new_pos.x, new_pos.y, new_pos.z};
    ::halo::wpnfix_set(key, q, t);

    // gapdrift IS THE DIAGNOSTIC, not decoration. The frozen weapon holds still in the world only
    // to the extent pa_wpn_lift is right, and the lift only does any work when the lock gap MOVES.
    // A capture taken across a large gap change, that then lands wrong, points straight at the lift
    // rather than at the gesture -- and that is otherwise very hard to tell apart from a bad
    // alignment. Reported every time so the number exists before anyone needs it.
    API::get()->log_info("[Halo-CampE-UEVR] WPNFIX '%s': this match moved %.1f cm, rotated %.0f deg "
                         "-> total pos=(%.1f %.1f %.1f)cm  gapdrift=%.1f deg  [halo_vr_weapons.cfg]",
                         key.c_str(), dm * 100.0f, ang,
                         new_pos.x * 100.0f, new_pos.y * 100.0f, new_pos.z * 100.0f,
                         ::halo::g_view_lock_delta.load() - s_gap0);
}

// ---- THE SUPPORT-HAND FIX: resolve it, and run the freeze-and-align capture. GAME THREAD --------
//
// THE GESTURE, and it is the arm-rig calibration's gesture with a different subject. Arm it from the
// in-game menu ("Calibrate support hand"): the support hand stops where it is. Put your real hand
// where the frozen one is, then RIGHT trigger to save and finish, or LEFT trigger to save and stay
// armed for another pass -- the same two controls, with the same meanings, as the pose-match and
// aim-ray gestures. NO HOTKEY, by request: this one is menu-armed only.
//
// WHAT IT SOLVES FOR. The fixed offset between where your runtime reports your controller's grip
// pose and where your hand actually is inside it. That is why there is nothing shipped to calibrate
// against and nothing per-weapon about it -- it is a property of a person holding a controller, and
// one capture is good for every weapon and every session.
//
// THE SOLVE IS THE WEAPON FIX'S, unchanged:
//
//     d_rot = live_basis^T * frozen_basis
//     d_pos = live_basis^T * (frozen_off - live_off)
//
// Both sides are the stage-frame pair the drive publishes, so no camera, root or lift appears in it
// and nothing the aim hand did during the hold can reach it. Composed onto the stored entry the
// same way -- W' = W * d_rot, T' = T + W * d_pos -- which is the pairing that makes apply and solve
// exact inverses rather than two formulas that nearly agree. Repeat captures therefore REFINE.
void hand_fix_tick() {
    // ---- RESOLVE THE STORED VALUE into the form the drive consumes (Blam units, a basis).
    // A stored quaternion that is not a rotation is DROPPED rather than applied; normalized()
    // already turns a zero or non-finite quaternion into identity, so what this catches is a
    // hand-edited line -- and identity means "no trim", which is the right answer for one.
    bool have = false;
    if (g_cfg.hand_fix_valid) {
        const pa::Mat3 m = pa::rotation_basis(pa::normalized(
            pa::Quat{g_cfg.hand_fix_q[0], g_cfg.hand_fix_q[1],
                     g_cfg.hand_fix_q[2], g_cfg.hand_fix_q[3]}));
        if (pa::valid_basis(m)) {
            s_hfix_rot = m;
            s_hfix_pos = pa::Vec3{g_cfg.hand_fix_t[0], g_cfg.hand_fix_t[1], g_cfg.hand_fix_t[2]} /
                         pa::kMetresPerBlamUnit;
            have = true;
        }
    }
    s_hfix_have.store(have, std::memory_order_release);

    static bool     s_h_held   = false;
    static bool     s_h_armed  = false;
    static uint32_t s_h_frames = 0;
    static float    s_h_gap0   = 0.0f;

    // THE HOLD, GATED ON THE MODE. g_hand_calib_held carries only the left-trigger half; the mode is
    // the authoritative one, cleared by the right trigger and by the menu's Cancel. Reading both is
    // what stops a publisher that stops running from leaving the hand pinned in mid-air -- see the
    // declaration in Config.hpp.
    //
    // NO FOCUS TERM, unlike the weapon fix. That one exists because Plugin.cpp polls its KEYBOARD
    // key only while the game is foregrounded, so alt-tabbing mid-hold strands the key state down.
    // This gesture has no key: its input is the pad, through the game's own XInput, which does not
    // arrive at all when the game is not the foreground window. There is nothing to strand.
    const bool held = (::halo::g_menu_calib_mode.load(std::memory_order_relaxed) == 3) &&
                      ::halo::g_hand_calib_held.load(std::memory_order_relaxed);
    const bool was  = s_h_held;
    s_h_held = held;

    if (held && !was) {
        // RISING EDGE. Refuse to freeze a pose the drive has never produced -- latching an
        // uninitialised basis would pin the hand to garbage and then solve against it.
        if ((g_cfg.pa_arms & 2) == 0) {
            s_h_armed = false;
            API::get()->log_info("[Halo-CampE-UEVR] HANDFIX: the support arm is not being driven "
                                 "(paarms has no support bit) -- there is no hand to freeze. "
                                 "Capture ignored.");
        } else if (!s_hcarry_valid.load(std::memory_order_acquire) ||
                   !pa::valid_basis(s_hcarry.basis)) {
            s_h_armed = false;
            API::get()->log_info("[Halo-CampE-UEVR] HANDFIX: nothing to freeze -- the support hand "
                                 "has not been posed yet (no controller tracking, or the drive has "
                                 "not run). Capture ignored.");
        } else if (!s_tracking_ready.load(std::memory_order_acquire) ||
                   !s_tracking.support_valid) {
            // s_hcarry_valid is set by the drive and never CLEARED by it -- the same shape as
            // s_wcarry_valid -- so it survives a tracking dropout and would happily hand us a pose
            // from before the controller went to sleep. Freezing that pins the hand somewhere the
            // player never put it, and the alignment they then make is against a fiction. The live
            // snapshot is the only thing that can tell the difference, and it is a field read.
            s_h_armed = false;
            API::get()->log_info("[Halo-CampE-UEVR] HANDFIX: the support controller is not tracking "
                                 "right now -- the last pose we have is stale. Capture ignored.");
        } else {
            s_hfreeze = s_hcarry;
            s_hfreeze_active.store(true, std::memory_order_release);
            s_h_armed  = true;
            s_h_frames = 0;
            s_h_gap0   = ::halo::g_view_lock_delta.load();
            API::get()->log_info("[Halo-CampE-UEVR] HANDFIX: support hand FROZEN -- put your real "
                                 "hand where it is, then RIGHT trigger = save & finish, LEFT "
                                 "trigger = save & go again.");
        }
    }
    if (held) { if (s_h_frames < 0xFFFFFFFFu) ++s_h_frames; return; }
    if (!was) return;

    // ---- FALLING EDGE. Release the freeze FIRST, whatever happens below: a solve that refuses
    // must still give the hand back, or it stays pinned in mid-air forever.
    s_hfreeze_active.store(false, std::memory_order_release);
    if (!s_h_armed) return;
    s_h_armed = false;

    // 20 frames ~ a fifth of a second, the weapon fix's number and for its reason: a stab at the
    // trigger is not a deliberate alignment, and a capture taken from one moves the hand somewhere
    // nobody chose.
    constexpr uint32_t kMinFreezeFrames = 20;
    if (s_h_frames < kMinFreezeFrames) {
        API::get()->log_info("[Halo-CampE-UEVR] HANDFIX: released after %u frames -- too short to "
                             "be a deliberate match. Nothing captured.", s_h_frames);
        return;
    }
    if (!s_hcarry_valid.load(std::memory_order_acquire) || !pa::valid_basis(s_hcarry.basis)) {
        API::get()->log_info("[Halo-CampE-UEVR] HANDFIX: the support hand stopped being posed "
                             "during the hold (tracking dropped). Nothing captured.");
        return;
    }

    const pa::Mat3 live_inv = pa::transpose(s_hcarry.basis);
    const pa::Mat3 d_rot    = pa::multiply(live_inv, s_hfreeze.basis);
    const pa::Vec3 d_pos_m  =
        pa::transform_vector(live_inv, s_hfreeze.offset - s_hcarry.offset) * pa::kMetresPerBlamUnit;

    const float dm = pa::length(d_pos_m);
    const float tr = d_rot.forward.x + d_rot.left.y + d_rot.up.z;   // tr = 1 + 2cos(theta)
    float cosang = (tr - 1.0f) * 0.5f;
    cosang = cosang < -1.0f ? -1.0f : (cosang > 1.0f ? 1.0f : cosang);
    const float ang = std::acos(cosang) * 57.2957795f;

    // SANITY BOUNDS ON ONE GESTURE'S WORTH OF MOVEMENT, not on the accumulated total -- the file
    // value is deliberately unclamped for exactly that reason (Config.cpp, parse_hand_fix).
    //
    // TIGHTER THAN THE WEAPON'S FIRST CAPTURE, and the asymmetry is real rather than an oversight.
    // The weapon's first capture has a fixed convention mismatch to absorb and legitimately solves
    // to ~100 degrees; this one has none -- the support hand is already placed straight from the
    // controller, so the whole quantity being measured is a human hand's offset inside a human
    // grip. Anything past 45 degrees or 30 cm of that is a tracking dropout, not an alignment.
    //
    // CORRECTED 2026-09-17 FROM A HEADSET LOG: "this one has none" was wrong. The support wrist's
    // convention is latched from its AUTHORED pose, which is a hand under a forestock, not a hand
    // around a controller -- a fixed mismatch exactly like the weapon's. The player needed 90-165
    // degrees of roll and this bound refused seventeen captures in a row ("it tends to snap back
    // and not save the value"). So a FIRST capture (nothing stored yet) may be large, as the
    // weapon's may; a refinement on top of a stored fix gets 90 -- still a gross-error guard, but a
    // second attempt at a roll the first one got wrong must not be refused seventeen times over.
    const float ang_limit = g_cfg.hand_fix_valid ? 90.0f : 175.0f;
    if (!std::isfinite(dm) || dm > 0.30f || !std::isfinite(ang) || ang > ang_limit) {
        API::get()->log_info("[Halo-CampE-UEVR] HANDFIX: REJECTED (moved %.2f m, rotated %.0f deg; "
                             "limits 0.30 m / %.0f deg) -- tracking dropped, or your hand was not "
                             "where the frozen one was. Nothing captured.", dm, ang, ang_limit);
        return;
    }

    // COMPOSE ONTO THE STORED DELTA, so repeat captures refine rather than reset. The player was
    // aligning against the hand AS RENDERED, and that render already had the stored trim in it --
    // composing onto identity would discard it at the moment they tried to improve it, and the hand
    // would jump by exactly that trim on release.
    pa::Mat3 old_rot{};
    pa::Vec3 old_pos{};
    if (g_cfg.hand_fix_valid) {
        const pa::Mat3 m = pa::rotation_basis(pa::normalized(
            pa::Quat{g_cfg.hand_fix_q[0], g_cfg.hand_fix_q[1],
                     g_cfg.hand_fix_q[2], g_cfg.hand_fix_q[3]}));
        if (pa::valid_basis(m)) old_rot = m;
        old_pos = pa::Vec3{g_cfg.hand_fix_t[0], g_cfg.hand_fix_t[1], g_cfg.hand_fix_t[2]};
    }
    const pa::Mat3 new_rot = pa::multiply(old_rot, d_rot);
    const pa::Vec3 new_pos = old_pos + pa::transform_vector(old_rot, d_pos_m);
    if (!pa::valid_basis(new_rot) || !pa::finite(new_pos)) {
        API::get()->log_info("[Halo-CampE-UEVR] HANDFIX: the composed result is not a rotation -- "
                             "the stored support-hand fix is left unchanged.");
        return;
    }

    const pa::Quat qn = pa::rotation_from_basis(new_rot);
    g_cfg.hand_fix_q[0] = qn.x; g_cfg.hand_fix_q[1] = qn.y;
    g_cfg.hand_fix_q[2] = qn.z; g_cfg.hand_fix_q[3] = qn.w;
    g_cfg.hand_fix_t[0] = new_pos.x;
    g_cfg.hand_fix_t[1] = new_pos.y;
    g_cfg.hand_fix_t[2] = new_pos.z;
    g_cfg.hand_fix_valid = true;
    ::halo::write_calib_file();

    // gapdrift, for the reason the weapon fix records it: the frozen pose only holds still in the
    // room to the extent the lock-gap lift is right, and the lift only does any work when the gap
    // MOVES -- which here means the player's AIM hand moved while they were aligning their support
    // hand. A capture taken across a large gap change that then lands wrong points at the lift
    // rather than at the gesture, and the two are otherwise very hard to tell apart. (Yaw only:
    // paarmpitch's half has no equivalent number yet.)
    API::get()->log_info("[Halo-CampE-UEVR] HANDFIX: this match moved %.1f cm, rotated %.0f deg "
                         "-> total pos=(%.1f %.1f %.1f)cm  gapdrift=%.1f deg  [halo_vr_calib.cfg]",
                         dm * 100.0f, ang,
                         new_pos.x * 100.0f, new_pos.y * 100.0f, new_pos.z * 100.0f,
                         ::halo::g_view_lock_delta.load() - s_h_gap0);
}

} // namespace

// The solved torso yaw, degrees, in the same frame the shoulders are hung from, plus a counter that
// advances on every publish. Written from the palette detour every frame the basis validates; read
// by the tick's torso A/B. Outside the anonymous namespace because the comparison deliberately
// happens in Plugin.cpp -- see the note at the store site.
std::atomic<float>    g_pa_torso_yaw{0.0f};
std::atomic<uint32_t> g_pa_torso_seq{0};

// THE CHEST NODE (2026-09-16) -- an experiment that turned out UNNECESSARY, kept for A/B only.
// It was built on a reading that the rendered skeleton ignores palette node TRANSLATIONS (the
// rendered Shoulder_R read S=0.95 in mode 4, same as the uncorrected control). A raw per-tick dump
// the same day retracted that: the rendered joints track the palette's, translations included,
// within ~1 cm every tick; the S came from a metric that scored only ticks where the aim moved,
// while the palette's correction lands one tick after the camera turn. Rotating palette node N by
// the torso frame and rotating each authored arm about it (pancreations' armRoot o unmod through
// the hierarchy) does reach both rendered shoulders (node 4), but the translation anchor already
// does the job. -1 = off.
void palettearm_shoulder_offsets(float* back_m, float* down_m, float* lateral_m) {
    *back_m = s_arm_tuning.shoulder_back_m;
    *down_m = s_arm_tuning.shoulder_down_m;
    *lateral_m = s_arm_tuning.shoulder_lateral_m;
}

bool palettearm_solve_note(SolveNote* out) {
    const long long t = s_solve_ticks.load(std::memory_order_acquire);
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    if (t == 0 || std::chrono::duration<float>(std::chrono::steady_clock::duration(now - t)).count() > 0.25f) return false;
    float v[kSolveNote];
    for (int tries = 0; tries < 4; ++tries) {
        const std::uint32_t a = s_solve_seq.load(std::memory_order_acquire);
        if (a == 0) return false;
        if (a & 1u) continue;
        for (int i = 0; i < kSolveNote; ++i) v[i] = s_solve_org[i].load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (s_solve_seq.load(std::memory_order_relaxed) != a) continue;
        if (!(v[7] > 0.0f)) return false;
        out->origin = Vec3{v[0], v[1], v[2]};
        out->stage = Quat{v[3], v[4], v[5], v[6]};
        out->cm = v[7];
        out->aim = Vec3{v[8], v[9], v[10]};
        out->support = Vec3{v[11], v[12], v[13]};
        out->support_ok = v[14] > 0.5f;
        return true;
    }
    return false;
}

bool palettearm_parse_key(const char* key, double v) {
    if      (_stricmp(key, "pashoulderback")  == 0) s_arm_tuning.shoulder_back_m      = (float)v;
    else if (_stricmp(key, "pachest")         == 0) s_pa_chest_node                   = (int)v;
    else if (_stricmp(key, "pabankmirror")    == 0) s_bank_mirror                     = (int)v;
    else if (_stricmp(key, "paaimlead")       == 0) s_aim_lead                        = (v != 0.0);
    else if (_stricmp(key, "paworldscale")    == 0) s_pa_world_scale                  = (float)v;
    else if (_stricmp(key, "pafreshpose")     == 0) s_fresh_poses                     = (v != 0.0);
    else if (_stricmp(key, "patgthead")       == 0) s_target_head                     = (v != 0.0);
    else if (_stricmp(key, "pasupaim")        == 0) s_support_aim                     = (v != 0.0);
    else if (_stricmp(key, "pashoulderdown")  == 0) s_arm_tuning.shoulder_down_m      = (float)v;
    else if (_stricmp(key, "pashoulderlat")   == 0) s_arm_tuning.shoulder_lateral_m   = (float)v;
    else if (_stricmp(key, "paclavicle")      == 0) s_arm_tuning.clavicle_assist_m    = (float)v;
    else if (_stricmp(key, "pawristback")     == 0) s_arm_tuning.grip_to_wrist_back_m = (float)v;
    else if (_stricmp(key, "pawristdown")     == 0) s_arm_tuning.grip_to_wrist_down_m = (float)v;
    else if (_stricmp(key, "papoleout")       == 0) s_arm_tuning.pole_out_down        = (v != 0.0);
    else if (_stricmp(key, "papoledown")      == 0) s_arm_tuning.pole_down            = (float)v;
    else return false;
    return true;
}

const char* palettearm_status() { return s_status; }

// ---- halo_vr_handposes.json ---------------------------------------------------------------------
namespace {
unsigned long long pose_file_stamp(const char* path) {
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &fa)) return 0;   // 0 = absent
    return (static_cast<unsigned long long>(fa.ftLastWriteTime.dwHighDateTime) << 32) |
           fa.ftLastWriteTime.dwLowDateTime;
}
void publish_pose_table(const pa::HandPose (&t)[pa::kHandPoseCount], const std::vector<pa::CustomHandPose>& custom = {}) {
    const int back = (s_pose_front.load(std::memory_order_relaxed) == 0) ? 1 : 0;
    for (int p = 0; p < pa::kHandPoseCount; ++p) s_pose_tables[back].p[p] = t[p];
    const int n = (std::min)(static_cast<int>(custom.size()), kMaxCustomPoses);
    for (int i = 0; i < n; ++i) s_pose_tables[back].custom[i] = custom[static_cast<std::size_t>(i)];
    s_pose_tables[back].ncustom = n;
    s_pose_front.store(back, std::memory_order_release);
}
} // namespace

void palettearm_hand_poses_init(const char* path) {
    if (path == nullptr || path[0] == 0) return;
    strcpy_s(s_pose_path, sizeof(s_pose_path), path);
    // Written ONCE, from the built-in table, when the player has no file. Never touched again:
    // it is theirs (user-owned, never shipped). 'wx' refuses to open a file that already exists.
    FILE* f = nullptr;
    if (fopen_s(&f, s_pose_path, "wx") == 0 && f != nullptr) {
        pa::HandPose def[pa::kHandPoseCount];
        pa::default_hand_poses(def);
        const std::string text = pa::hand_poses_to_json(def);
        fwrite(text.data(), 1, text.size(), f);
        fclose(f);
        API::get()->log_info("[Halo-CampE-UEVR] HAND POSES: wrote the built-in poses to %s", s_pose_path);
    }
    palettearm_hand_poses_poll();
}

void palettearm_hand_poses_poll() {
    if (s_pose_path[0] == 0) return;
    const unsigned long long stamp = pose_file_stamp(s_pose_path);
    if (stamp == s_pose_stamp) return;          // one stat call per poll; the file is read on change only
    s_pose_stamp = stamp;
    pa::HandPose t[pa::kHandPoseCount];
    pa::default_hand_poses(t);                  // a value removed from the file reverts to built-in
    if (stamp == 0) {
        publish_pose_table(t);
        API::get()->log_info("[Halo-CampE-UEVR] HAND POSES: no %s -- using the built-in poses", s_pose_path);
        return;
    }
    std::string text;
    FILE* f = nullptr;
    if (fopen_s(&f, s_pose_path, "rb") != 0 || f == nullptr) {
        s_pose_stamp = ~0ull;                   // an editor may hold it mid-save: try again next poll
        return;
    }
    char buf[4096];
    size_t n = 0;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0 && text.size() < (256u << 10)) text.append(buf, n);
    fclose(f);
    std::vector<pa::CustomHandPose> custom;
    const pa::HandPoseJsonResult r = pa::hand_poses_from_json(text.c_str(), text.size(), t, &custom);
    if (!r.ok) {
        // Keep what is running: a half-typed edit must not snap the hands back to the defaults.
        API::get()->log_info("[Halo-CampE-UEVR] HAND POSES: %s NOT applied -- %s. The previous poses stay "
                             "in use until the file reads cleanly.", s_pose_path, r.error.c_str());
        return;
    }
    publish_pose_table(t, custom);
    std::string ign;
    for (const std::string& k : r.ignored) { if (!ign.empty()) ign += ", "; ign += k; }
    API::get()->log_info("[Halo-CampE-UEVR] HAND POSES: loaded %d value(s) and %d pose(s) of your own from %s%s%s", r.values,
                         (std::min)(static_cast<int>(custom.size()), kMaxCustomPoses), s_pose_path,
                         ign.empty() ? "" : " -- IGNORED (no such pose/finger/field): ", ign.c_str());
}

// ---- halo_vr_restposes.txt (see SavedRest) ----------------------------------------------------
// One line per weapon class: `<class> gun <12> sup <12> aim <12>`, each 12 = position x y z, then
// the forward, left and up axes (Blam units, the marker's frame for sup/aim). A line that does not
// read cleanly is skipped; the file is rewritten whole (temp + replace) when something is learned.
void palettearm_rest_poses_init(const char* path) {
    if (path == nullptr || path[0] == 0) return;
    strcpy_s(s_saved_path, sizeof(s_saved_path), path);
    FILE* f = nullptr;
    if (fopen_s(&f, s_saved_path, "rb") != 0 || f == nullptr) {
        API::get()->log_info("[Halo-CampE-UEVR] REST POSES: no %s yet -- weapons' rest poses are kept there as they are learned",
                             s_saved_path);
        return;
    }
    std::lock_guard<std::mutex> lock(s_saved_mu);
    if (saved_slots() == nullptr) { fclose(f); return; }
    s_saved_n = 0;
    int skipped = 0;
    char line[1024];
    while (std::fgets(line, sizeof(line), f) != nullptr) {
        const char* p = line;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p == '#' || *p == '\r' || *p == '\n' || *p == 0) continue;
        SavedRest r{};
        int used = 0;
        if (sscanf_s(p, "%95s%n", r.cls, (unsigned)sizeof(r.cls), &used) != 1) { ++skipped; continue; }
        p += used;
        bool ok = true;
        static const char* kPart[3] = { "gun", "sup", "aim" };
        for (int k = 0; k < 3 && ok; ++k) {
            char word[8] = {0};
            if (sscanf_s(p, "%7s%n", word, (unsigned)sizeof(word), &used) != 1 || std::strcmp(word, kPart[k]) != 0) { ok = false; break; }
            p += used;
            float v[12];
            for (int i = 0; i < 12 && ok; ++i) {
                char* end = nullptr;
                v[i] = std::strtof(p, &end);
                if (end == p || !std::isfinite(v[i])) ok = false;
                p = end;
            }
            if (!ok) break;
            r.pos[k] = pa::Vec3{v[0], v[1], v[2]};
            r.basis[k].forward = pa::Vec3{v[3], v[4], v[5]};
            r.basis[k].left    = pa::Vec3{v[6], v[7], v[8]};
            r.basis[k].up      = pa::Vec3{v[9], v[10], v[11]};
            if (!pa::valid_basis(r.basis[k])) ok = false;
        }
        if (!ok || !rest_marker_plausible(r.basis[0]) || saved_find_locked(r.cls) != nullptr || s_saved_n >= kMaxSavedRest) {
            ++skipped; continue;
        }
        s_saved[s_saved_n++] = r;
    }
    fclose(f);
    API::get()->log_info("[Halo-CampE-UEVR] REST POSES: %d weapon(s) known from %s%s", s_saved_n, s_saved_path,
                         skipped > 0 ? " (some lines did not read cleanly and were skipped)" : "");
}

void palettearm_rest_poses_poll() {
    if (s_saved_path[0] == 0) return;
    std::string text;
    {
        std::lock_guard<std::mutex> lock(s_saved_mu);
        if (!s_saved_dirty || s_saved == nullptr) return;
        s_saved_dirty = false;
        text = "# Halo: Campaign Evolved VR -- where each weapon rests in the game's own hold, as learned in play.\r\n"
               "# The mod writes this file and reads it at start, so a weapon's equip animation can be held off from\r\n"
               "# its first draw in a session. Delete it to forget them: they are learned again as you play.\r\n"
               "# <weapon> gun <marker: x y z, forward, left, up> sup <support wrist, same> aim <aim wrist, same>\r\n";
        char buf[160];
        for (int i = 0; i < s_saved_n; ++i) {
            const SavedRest& r = s_saved[i];
            text += r.cls;
            static const char* kPart[3] = { " gun", " sup", " aim" };
            for (int k = 0; k < 3; ++k) {
                const pa::Vec3 v[4] = { r.pos[k], r.basis[k].forward, r.basis[k].left, r.basis[k].up };
                text += kPart[k];
                for (const pa::Vec3& x : v) { std::snprintf(buf, sizeof(buf), " %.6f %.6f %.6f", x.x, x.y, x.z); text += buf; }
            }
            text += "\r\n";
        }
    }
    char tmp[MAX_PATH + 8];
    sprintf_s(tmp, sizeof(tmp), "%s.tmp", s_saved_path);
    FILE* f = nullptr;
    bool ok = fopen_s(&f, tmp, "wb") == 0 && f != nullptr;
    if (ok) { ok = std::fwrite(text.data(), 1, text.size(), f) == text.size(); ok = (std::fclose(f) == 0) && ok; }
    if (ok) ok = MoveFileExA(tmp, s_saved_path, MOVEFILE_REPLACE_EXISTING) != 0;   // no WRITE_THROUGH: it waits for the disk on the game thread
    if (!ok) {
        static bool s_said = false;
        if (!s_said) { s_said = true; API::get()->log_info("[Halo-CampE-UEVR] REST POSES: could not write %s -- trying again", s_saved_path); }
        std::lock_guard<std::mutex> lock(s_saved_mu);
        s_saved_dirty = true;              // the next poll tries again
    }
}

bool palettearm_hand_pose_capture(int frame, char* name_out, int name_len, char* why, int why_len) {
    const auto fail = [&](const char* w) { if (why != nullptr && why_len > 0) snprintf(why, (size_t)why_len, "%s", w); return false; };
    const pa::PoseFrame* pf = pa::pose_at(frame);
    if (pf == nullptr) return fail("no frame chosen");
    if (s_pose_path[0] == 0) return fail("the hand pose file is not known yet");
    std::string text;
    if (FILE* f = nullptr; fopen_s(&f, s_pose_path, "rb") == 0 && f != nullptr) {
        char buf[4096]; size_t n = 0;
        while ((n = fread(buf, 1, sizeof(buf), f)) > 0) text.append(buf, n);
        fclose(f);
    }
    if (text.size() >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF) text.erase(0, 3);
    char from[64];
    pa::pose_name(frame, from, (int)sizeof(from));
    std::string base_name = std::string("captured-") + pf->clip + "-" + std::to_string(pf->src);
    std::string used, err;
    const std::string out = pa::hand_poses_add_custom(text, base_name, from, pf->fingers, &used, &err);
    if (out.empty()) return fail(("the file does not read: " + err).c_str());
    // Written whole to a temporary file, then put in place: a crash mid-write never leaves half a file.
    const std::string tmp = std::string(s_pose_path) + ".tmp";
    FILE* f = nullptr;
    if (fopen_s(&f, tmp.c_str(), "wb") != 0 || f == nullptr) return fail("could not write the file");
    const bool wrote = fwrite(out.data(), 1, out.size(), f) == out.size();
    fclose(f);
    if (!wrote || !MoveFileExA(tmp.c_str(), s_pose_path, MOVEFILE_REPLACE_EXISTING)) { DeleteFileA(tmp.c_str()); return fail("could not replace the file"); }
    if (name_out != nullptr && name_len > 0) snprintf(name_out, (size_t)name_len, "%s", used.c_str());
    API::get()->log_info("[Halo-CampE-UEVR] HAND POSES: captured '%s' from %s into %s", used.c_str(), from, s_pose_path);
    return true;
}
const char* palettearm_status_geom() { return s_status_geom; }
bool palettearm_stock_marker_rest_ue(float out_cm[3], float x_axis[3], float y_axis[3], float z_axis[3]) {
    if (out_cm == nullptr || !s_stock_rest_valid.load(std::memory_order_relaxed)) return false;
    const long long t = s_stock_marker_ticks.load(std::memory_order_acquire);
    if (t == 0) return false;
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    if (std::chrono::duration<float>(std::chrono::steady_clock::duration(now - t)).count() > 0.25f) return false;
    out_cm[0] = s_stock_rest_x.load(std::memory_order_relaxed);
    out_cm[1] = s_stock_rest_y.load(std::memory_order_relaxed);
    out_cm[2] = s_stock_rest_z.load(std::memory_order_relaxed);
    bool ok = std::isfinite(out_cm[0]) && std::isfinite(out_cm[1]) && std::isfinite(out_cm[2]);
    if (x_axis != nullptr) {
        x_axis[0] = s_stock_rest_fx.load(std::memory_order_relaxed);
        x_axis[1] = s_stock_rest_fy.load(std::memory_order_relaxed);
        x_axis[2] = s_stock_rest_fz.load(std::memory_order_relaxed);
        ok = ok && std::isfinite(x_axis[0]) && std::isfinite(x_axis[1]) && std::isfinite(x_axis[2]);
    }
    if (y_axis != nullptr) {
        y_axis[0] = s_stock_rest_rx.load(std::memory_order_relaxed);
        y_axis[1] = s_stock_rest_ry.load(std::memory_order_relaxed);
        y_axis[2] = s_stock_rest_rz.load(std::memory_order_relaxed);
        ok = ok && std::isfinite(y_axis[0]) && std::isfinite(y_axis[1]) && std::isfinite(y_axis[2]);
    }
    if (z_axis != nullptr) {
        z_axis[0] = s_stock_rest_ux.load(std::memory_order_relaxed);
        z_axis[1] = s_stock_rest_uy.load(std::memory_order_relaxed);
        z_axis[2] = s_stock_rest_uz.load(std::memory_order_relaxed);
        ok = ok && std::isfinite(z_axis[0]) && std::isfinite(z_axis[1]) && std::isfinite(z_axis[2]);
    }
    return ok;
}

void palettearm_note_unarmed(bool unarmed) { s_unarmed.store(unarmed, std::memory_order_relaxed); }

int palettearm_model_serial() { return s_stock_model_serial.load(std::memory_order_relaxed); }

bool palettearm_carry_active() {
    const long long t = s_stock_marker_ticks.load(std::memory_order_acquire);
    if (t == 0) return false;
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    if (std::chrono::duration<float>(std::chrono::steady_clock::duration(now - t)).count() > 0.25f) return false;
    return s_stock_carry.load(std::memory_order_relaxed);
}

bool palettearm_stock_marker_ue(float out_cm[3]) {
    if (out_cm == nullptr) return false;
    const long long t = s_stock_marker_ticks.load(std::memory_order_acquire);
    if (t == 0) return false;
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    if (std::chrono::duration<float>(std::chrono::steady_clock::duration(now - t)).count() > 0.25f) return false;
    out_cm[0] = s_stock_marker_x.load(std::memory_order_relaxed);
    out_cm[1] = s_stock_marker_y.load(std::memory_order_relaxed);
    out_cm[2] = s_stock_marker_z.load(std::memory_order_relaxed);
    return std::isfinite(out_cm[0]) && std::isfinite(out_cm[1]) && std::isfinite(out_cm[2]);
}

void palettearm_note_pad(bool melee_down, bool swap_down, bool throw_down, bool sprint_down, bool moving,
                         bool reload_down, bool melee_from_gesture) {
    // The melee press EDGE says where this melee came from; held, it keeps what the edge said. Only
    // the XInput hook calls this, so the previous-state static has one writer.
    static bool s_melee_prev = false;
    if (melee_down && !s_melee_prev) s_melee_from_button.store(!melee_from_gesture, std::memory_order_relaxed);
    s_melee_prev = melee_down;
    if (!melee_down && !swap_down && !throw_down && !sprint_down && !moving && !reload_down) return;
    const long long now = std::chrono::steady_clock::now().time_since_epoch().count();
    if (melee_down)  s_pad_melee_ticks.store(now, std::memory_order_relaxed);
    if (swap_down)   s_pad_swap_ticks.store(now, std::memory_order_relaxed);
    if (throw_down)  s_pad_throw_ticks.store(now, std::memory_order_relaxed);
    if (sprint_down) s_pad_sprint_ticks.store(now, std::memory_order_relaxed);
    if (moving)      s_pad_move_ticks.store(now, std::memory_order_relaxed);
    if (reload_down) s_pad_reload_ticks.store(now, std::memory_order_relaxed);
}

void palettearm_note_rig_weapon(bool valid, const float fwd[3], const float right[3],
                                const float up[3], const float wpn_cm[3], bool frozen) {
    s_rigw_frozen.store(frozen, std::memory_order_relaxed);
    if (!valid || fwd == nullptr || right == nullptr || up == nullptr || wpn_cm == nullptr) {
        s_rigw_valid.store(false, std::memory_order_release);
        return;
    }
    // UE (+Y right) -> Blam (+Y left) is a mirror in Y, applied to every vector; a rotation's LEFT
    // column is the image of UE's -Y axis, hence the extra sign on `right`. 304.8 cm per Blam unit.
    RigWeaponTarget t{};
    t.basis.forward = pa::Vec3{ fwd[0],   -fwd[1],    fwd[2]};
    t.basis.left    = pa::Vec3{-right[0],  right[1], -right[2]};
    t.basis.up      = pa::Vec3{ up[0],    -up[1],     up[2]};
    const float k = 1.0f / (pa::kMetresPerBlamUnit * 100.0f);
    t.position = pa::Vec3{wpn_cm[0] * k, -wpn_cm[1] * k, wpn_cm[2] * k};
    s_rigw_seq.fetch_add(1, std::memory_order_release);
    s_rigw = t;
    s_rigw_seq.fetch_add(1, std::memory_order_release);
    s_rigw_age.store(0, std::memory_order_relaxed);
    s_rigw_valid.store(true, std::memory_order_release);
}

void palettearm_dbg_arm(float sh[3], float el[3], float wr[3]) {
    sh[0] = s_dbg_sh_x.load(std::memory_order_relaxed);  sh[1] = s_dbg_sh_y.load(std::memory_order_relaxed);  sh[2] = s_dbg_sh_z.load(std::memory_order_relaxed);
    el[0] = s_dbg_el_x.load(std::memory_order_relaxed);  el[1] = s_dbg_el_y.load(std::memory_order_relaxed);  el[2] = s_dbg_el_z.load(std::memory_order_relaxed);
    wr[0] = s_dbg_got_x.load(std::memory_order_relaxed); wr[1] = s_dbg_got_y.load(std::memory_order_relaxed); wr[2] = s_dbg_got_z.load(std::memory_order_relaxed);
}
void palettearm_dbg_shoulder(float* x, float* y, float* z) {
    if (x) *x = s_dbg_sh_x.load(std::memory_order_relaxed);
    if (y) *y = s_dbg_sh_y.load(std::memory_order_relaxed);
    if (z) *z = s_dbg_sh_z.load(std::memory_order_relaxed);
}

// Formats AND resets, so each emitted line is one clean window rather than a running total.
const char* palettearm_status_jitter() {
#if HALO_VR_DEV
    std::snprintf(s_status_jitter, sizeof(s_status_jitter),
        "palettearm jitter n=%u (mean/max): ctrl %.2f/%.2f  tgt %.2f/%.2f  wrist %.2f/%.2f  "
        "elbow %.2f/%.2f cm | viewpitch %.3f/%.3f  lockdelta %.3f/%.3f deg",
        s_j_wrist.n,
        s_j_ctrl.mean_cm(),  s_j_ctrl.peak_cm(),
        s_j_tgt.mean_cm(),   s_j_tgt.peak_cm(),
        s_j_wrist.mean_cm(), s_j_wrist.peak_cm(),
        s_j_elbow.mean_cm(), s_j_elbow.peak_cm(),
        s_j_view.mean(), s_j_view.peak, s_j_gap.mean(), s_j_gap.peak);
    const std::size_t used = std::strlen(s_status_jitter);
    std::snprintf(s_status_jitter + used, sizeof(s_status_jitter) - used,
        " | posed %u bail[track %u conv %u solve %u anchor %u] hands %d/%u"
        " | SHAPE bend %.2f/%.2f deg  perp %.3f/%.3f cm  swivel %.2f/%.2f deg"
        " | HAND pos %.3f/%.3f cm  rot %.3f/%.3f deg"
        " | BONE up %.3f/%.3f lo %.3f/%.3f cm | tag sw=%u a=%d b=%d | frozen run=%u",
        s_posed, s_bail[1], s_bail[3], s_bail[5], s_bail[6], g_cfg.pa_hands_only, s_hands_applied,
        s_j_bend.mean(), s_j_bend.peak, s_j_perp.mean(), s_j_perp.peak,
        s_j_swivel.mean(), s_j_swivel.peak,
        s_j_handpos.mean_cm(), s_j_handpos.peak_cm(), s_j_handrot.mean(), s_j_handrot.peak,
        s_j_upper.mean(), s_j_upper.peak, s_j_lower.mean(), s_j_lower.peak,
        s_tag_switches, s_tag_a, s_tag_b, s_frz_worst);
    s_frz_worst = 0;
    s_j_bend.reset(); s_j_perp.reset(); s_j_swivel.reset(); s_j_handpos.reset(); s_j_handrot.reset(); s_j_upper.reset(); s_j_lower.reset(); s_tag_switches = 0;
    s_posed = 0;
    s_hands_applied = 0;
    for (unsigned i = 0; i < 7; ++i) s_bail[i] = 0;
    s_j_ctrl.reset(); s_j_tgt.reset(); s_j_wrist.reset(); s_j_elbow.reset();
    s_j_view.reset(); s_j_gap.reset();
    return s_status_jitter;
#else
    return "";
#endif
}

bool palettearm_weapon_owns() {
    return g_cfg.pa_weapon && g_cfg.arm_driver == 2 && !palettearm_unavailable();
}

bool palettearm_weapon_calib_owns() {
    return palettearm_weapon_owns() && !g_cfg.pa_wpn_rig;
}

bool palettearm_unavailable() { return s_unavailable; }

// 0 / 1 / 2 -- see the declaration in PaletteArm.hpp for what each one means and why there are two
// positive states rather than one.
//
// This exists because the answer is usually NO for reasons a player cannot see, and an armed
// gesture that silently does nothing is the failure this codebase keeps paying for ("installed is
// not running"). The shipped arm driver is the UE route, so on a default profile hand_fix_tick() is
// never even called -- and the menu would sit there showing ARMED at a plugin that will never look.
//
// s_hcarry_valid is what separates 1 from 2: it is only ever set by a drive pass that produced a
// valid support-hand pose, so it answers "is there a hand to freeze" rather than "is the feature
// configured". Cleared on release, so it cannot outlive the driver that set it.
int palettearm_support_hand_ready() {
    if (g_cfg.arm_driver != 2 || (g_cfg.pa_arms & 2) == 0 || s_unavailable) return 0;
    // BOTH terms, and the tracking one is not redundant: s_hcarry_valid is never cleared by the
    // drive, so on its own it would keep reporting "ready" straight through a controller dropout.
    // The same pair gates the rising edge in hand_fix_tick(), so the menu and the gesture agree.
    const bool tracked = s_tracking_ready.load(std::memory_order_acquire) &&
                         s_tracking.support_valid;
    return (tracked && s_hcarry_valid.load(std::memory_order_acquire)) ? 2 : 1;
}

void palettearm_retry() {
    if (!s_unavailable) return;
    s_unavailable = false;
    API::get()->log_info("[Halo-CampE-UEVR] PALETTEARM: re-armed by an armdriver change -- "
                         "will try to resolve the first-person weapon builder again");
}

void palettearm_release() {
    pa::palettehook_uninstall();
    s_tracking_ready.store(false, std::memory_order_release);
    // DROP THE FREEZE. Walking away with it latched would hand the weapon back to the other driver
    // pinned to a stage pose from a session state that no longer exists, and nothing downstream
    // would ever clear it: weapon_fix_tick() only runs while we are the owner.
    s_wfreeze_active.store(false, std::memory_order_release);
    s_wcarry_valid.store(false, std::memory_order_release);
    s_wfix_have.store(false, std::memory_order_release);
    // Same for the support-hand freeze, and for the same reason: hand_fix_tick() only runs while we
    // own the arms, so a freeze left latched here has no one to clear it.
    s_hfreeze_active.store(false, std::memory_order_release);
    s_hcarry_valid.store(false, std::memory_order_release);
    s_hfix_have.store(false, std::memory_order_release);
    // The map belonged to a skeleton in a process state we are walking away from. Re-derive on the
    // way back in rather than trusting a cache across a release.
    s_node_map.reset();
    s_map_reporter  = addrcascade::TierReporter{};
    s_map_cached    = nullptr;
    s_map_key_tag   = -1;
    s_map_key_nodes = 0;
    std::snprintf(s_status, sizeof(s_status), "palettearm: off");
}

void palettearm_update(float delta_seconds) {
    if (!arm_driver_owns(ArmDriverMode::Palette)) return;

    if (!pa::palettehook_installed()) {
        // WaitingForModule is retried every tick and costs a GetModuleHandleA. Failed is
        // terminal on purpose: the scan is deterministic over a loaded image, so a second
        // attempt cannot succeed where the first did not, and retrying would only spam.
        const pa::HookInstall outcome = pa::palettehook_install(&drive_palette);
        if (outcome == pa::HookInstall::Failed) {
            s_unavailable = true;
            API::get()->log_info("[Halo-CampE-UEVR] PALETTEARM: giving up for this session -- "
                                 "falling back to the UE arm driver. Set armdriver to something "
                                 "else and back to 2 to retry.");
        }
        if (outcome != pa::HookInstall::Installed) {
            std::snprintf(s_status, sizeof(s_status), "palettearm: not installed (%s)",
                          pa::palettehook_resolution());
            return;
        }
    }

    capture_tracking();
    {   // age the rig weapon target: a rig block that stopped running must not leave a stale gun
        const int a = s_rigw_age.load(std::memory_order_relaxed);
        if (a < 1000) s_rigw_age.store(a + 1, std::memory_order_relaxed);
    }

    // Per-weapon rigid delta + its capture gesture. AFTER capture_tracking() and BEFORE the drive
    // runs, so a freeze latched this tick is in place for the very next build rather than a frame
    // late -- the visible cost of a frame there is the gun twitching once as the key goes down.
    weapon_fix_tick();

    // The support hand's rigid delta + its capture gesture, in the same slot and for the same
    // reason: the freeze must be standing before the drive next builds a pose.
    hand_fix_tick();

    // The two-handed hold is NOT ticked here any more: src\TwoHandAim.cpp owns it and ticks
    // it in every armdriver mode. drive_palette() reads the swing it publishes.

    // "Installed" is not "running". The watchdog is the only thing that catches an address that
    // took the hook and is never called.
    // WHAT "POSSIBLE" MEANS HERE, and why the first answer was wrong.
    //
    // This used to pass s_tracking_ready -- "are controller poses readable". That is TRUE on a
    // loading screen, so the watchdog counted load time as time the hook could have been called,
    // and on 2026-08-24 it condemned a freshly installed hook 7.2 seconds later with "0 calls
    // seen", before the level had finished loading and before any first-person weapon existed.
    // That is verbatim the failure addrcascade's README documents ("installed at the main menu,
    // alarm fired 11 seconds before gameplay started") -- quoted in this folder's own header, and
    // made anyway.
    //
    // The hook builds a first-person WEAPON. So the honest question is whether a weapon is in
    // hand: no weapon, no call possible, no evidence either way. weapon_offset_current_class() is
    // published each tick by machinery that already resolved it, so this costs a pointer read.
    const char* held = weapon_offset_current_class();
    const bool weapon_in_hand = (held != nullptr && held[0] != 0);
    if (pa::palettehook_watchdog_tick(/*gameplay_active=*/weapon_in_hand &&
                                      s_tracking_ready.load(std::memory_order_acquire))) {
        API::get()->log_info("[Halo-CampE-UEVR] PALETTEARM: the hook installed but has NEVER been "
                             "called. The resolved address (%s) is not the first-person weapon "
                             "builder on this build. Falling back to the UE arm driver.",
                             pa::palettehook_resolution());
        s_unavailable = true;
    }

    // Why the capture mirror declined, per reason. Named counters rather than "banks stopped", so a
    // freeze reports which gate closed instead of costing another round of guessing.
#if HALO_VR_DEV
    std::uint64_t cap_no_tls = 0, cap_no_ctx = 0, cap_gate = 0, cap_miss = 0;
    pa::palettehook_capture_census(&cap_no_tls, &cap_no_ctx, &cap_gate, &cap_miss);
#endif

    std::snprintf(s_status, sizeof(s_status),
                  "palettearm: %s | hook %llu calls (cap=%llu nocap=%llu) | banks %llu | node map %s " "| drive stage=%s ok=%llu",
                  pa::palettehook_resolution(),
                  (unsigned long long)pa::palettehook_call_count(),
                  (unsigned long long)pa::palettehook_capture_calls(),
                  (unsigned long long)pa::palettehook_nocapture_calls(),
                  (unsigned long long)pa::palettehook_bank_writes(),
                  pa::nodemap_tier_name(s_node_map.tier()),
                  s_drive_stage.load(std::memory_order_relaxed),
                  (unsigned long long)s_drive_ok.load(std::memory_order_relaxed));

    // Census appended only in a DEV build. The counters themselves are compiled out in release, so
    // printing them there would be four guaranteed zeros and a misleading line -- and this project
    // requires that anything answering a question rather than playing the game not exist at all in a
    // player build.
    HALO_VR_DEV_ONLY(
        {
            const std::size_t u = std::strlen(s_status);
            std::snprintf(s_status + u, sizeof(s_status) - u,
                          " | capdecline tls=%llu ctx=%llu gate=%llu tagmiss=%llu",
                          (unsigned long long)cap_no_tls, (unsigned long long)cap_no_ctx,
                          (unsigned long long)cap_gate,   (unsigned long long)cap_miss);
        });

    // THE BANK CENSUS. Read `flips` first: it is the whole licence for pabankmirror 2-5. Zero
    // flips with bank0/bank1 climbing means the context byte never changes and is NOT a current-
    // bank index, so the two-endpoint modes are writing into arbitrary buffers and the right
    // answer is a render-rate host instead. A roughly even split that flips every call is the
    // result those modes assume.
    //
    // #if, not HALO_VR_DEV_ONLY(): the declaration below has commas at brace level and a
    // function-like macro splits its argument on those. Same trap the dump above is marked with,
    // and it still cost a build.
#if HALO_VR_DEV
    {
        std::uint64_t b0 = 0, b1 = 0, flips = 0;
        pa::palettehook_bank_census(&b0, &b1, &flips);
        const std::size_t u = std::strlen(s_status);
        std::snprintf(s_status + u, sizeof(s_status) - u,
                      " | bankmirror=%d livebank bank0=%llu bank1=%llu flips=%llu",
                      s_bank_mirror, (unsigned long long)b0, (unsigned long long)b1,
                      (unsigned long long)flips);
    }
#endif

    // A second line rather than a longer one: the geometry is what a human reads when the pose is
    // wrong, and burying it at the end of an already-long status line makes it easy to miss.
    HALO_VR_DEV_ONLY(
        std::snprintf(s_status_geom, sizeof(s_status_geom),
                      "palettearm geom: rootFwd=(%.2f,%.2f,%.2f) STOCKwrist=(%.3f,%.3f,%.3f) "
                      "wristTarget=(%.3f,%.3f,%.3f) got=(%.3f,%.3f,%.3f) "
                      "err=%.1fcm miss=%.1fcm reach=%.1fcm arms=%d torso=%d "
                      "vdelta=%.1fdeg meshdrv=%d wpn=%s reach=%.1fcm sh=(%.3f,%.3f,%.3f) "
                      "yaw=%.1f/head%.1f gunhand=%.1fcm "
                      "sup=(%.3f,%.3f,%.3f) supsh=(%.3f,%.3f,%.3f) suptf=(%.3f,%.3f,%.3f) stockL=(%.3f,%.3f,%.3f) aimpitch=%.1f handgun=(%.3f,%.3f,%.3f) blend=%.2f gotL=(%.3f,%.3f,%.3f) elbL=(%.3f,%.3f,%.3f) missL=%.1fcm viewpitch=%.1f",
                      s_dbg_fwd_x.load(), s_dbg_fwd_y.load(), s_dbg_fwd_z.load(),
                      s_dbg_stock_x.load(), s_dbg_stock_y.load(), s_dbg_stock_z.load(),
                      s_dbg_tgt_x.load(),  s_dbg_tgt_y.load(),  s_dbg_tgt_z.load(),
                      s_dbg_got_x.load(),  s_dbg_got_y.load(),  s_dbg_got_z.load(),
                      std::sqrt((s_dbg_tgt_x.load() - s_dbg_stock_x.load()) *
                                (s_dbg_tgt_x.load() - s_dbg_stock_x.load()) +
                                (s_dbg_tgt_y.load() - s_dbg_stock_y.load()) *
                                (s_dbg_tgt_y.load() - s_dbg_stock_y.load()) +
                                (s_dbg_tgt_z.load() - s_dbg_stock_z.load()) *
                                (s_dbg_tgt_z.load() - s_dbg_stock_z.load())) *
                          pa::kMetresPerBlamUnit * 100.0f,
                      s_dbg_miss_cm.load(), s_dbg_reach_cm.load(),
                      g_cfg.pa_arms, g_cfg.pa_torso_frame,
                      ::halo::g_view_lock_delta.load(),
                      (int)(!::halo::weapon_drive_owns() && !palettearm_weapon_owns()),
                      g_cfg.pa_weapon ? (s_wpn_driven.load() ? "driven" : "REFUSED") : "off",
                      s_dbg_wpn_reach.load(),
                      s_dbg_sh_x.load(), s_dbg_sh_y.load(), s_dbg_sh_z.load(),
                      s_dbg_yaw_hands.load(), s_dbg_yaw_head.load(),
                      s_dbg_wpn_ok.load()
                          ? std::sqrt((s_dbg_wpn_x.load() - s_dbg_tgt_x.load()) *
                                      (s_dbg_wpn_x.load() - s_dbg_tgt_x.load()) +
                                      (s_dbg_wpn_y.load() - s_dbg_tgt_y.load()) *
                                      (s_dbg_wpn_y.load() - s_dbg_tgt_y.load()) +
                                      (s_dbg_wpn_z.load() - s_dbg_tgt_z.load()) *
                                      (s_dbg_wpn_z.load() - s_dbg_tgt_z.load())) *
                                pa::kMetresPerBlamUnit * 100.0f
                          : -1.0f,
                      s_dbg_sup_x.load(), s_dbg_sup_y.load(), s_dbg_sup_z.load(),
                      s_dbg_supsh_x.load(), s_dbg_supsh_y.load(), s_dbg_supsh_z.load(),
                        s_dbg_suptf_x.load(), s_dbg_suptf_y.load(), s_dbg_suptf_z.load(),
                        s_dbg_stockL_x.load(), s_dbg_stockL_y.load(), s_dbg_stockL_z.load(),
                        ::halo::g_desired_pitch.load(),
                        s_dbg_handgun_x.load(), s_dbg_handgun_y.load(), s_dbg_handgun_z.load(),
                        s_dbg_blend.load(),
                        s_dbg_gotL_x.load(), s_dbg_gotL_y.load(), s_dbg_gotL_z.load(),
                        s_dbg_elbL_x.load(), s_dbg_elbL_y.load(), s_dbg_elbL_z.load(),
                        s_dbg_missL.load(),
                        ::halo::g_view_pitch.load()));

    // THE BARREL LOCK, APPENDED RATHER THAN WOVEN IN. A separate snprintf onto the same buffer
    // keeps this out of the format string above, which several people edit at once -- and it is
    // the pair of numbers that decides whether the lock's assumption holds on this build, so it
    // wants to be findable rather than buried mid-line. See Config.hpp pa_barrel_lock.
    //   barreloff = degrees the rendered barrel sits off the aim ray BEFORE any correction
    //               (-1 = no barrel direction this frame). Near zero at rest = assumption good.
    //   barrelstr = how much of the correction the fade actually applied, 0..1 (0 while off).
    HALO_VR_DEV_ONLY(do {
        const std::size_t used = std::strlen(s_status_geom);
        if (used + 1 < sizeof(s_status_geom)) {
            std::snprintf(s_status_geom + used, sizeof(s_status_geom) - used,
                          " | barrel=%s off=%.1fdeg str=%.2f",
                          g_cfg.pa_barrel_lock ? "on" : "off",
                          s_dbg_barrel_off.load(), s_dbg_barrel_str.load());
        }
    } while (false));
}

} // namespace halo
