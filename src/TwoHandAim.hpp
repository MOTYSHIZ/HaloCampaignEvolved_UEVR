// The two-handed hold, as an AIM feature.
//
// Put your support hand on the barrel and squeeze its grip: aim eases onto the line between your
// two hands, roll still taken from the aim hand. Release the grip and it eases back.
//
// WHY THIS IS NOT IN src\palettearm\. It started there, because that is where it was ported to.
// But the hold needs nothing from the palette route -- only two controller poses, a button, and
// somewhere to send the result. Leaving it there would have meant two-handed aiming worked only
// under armdriver=2, which has never been observed running on this build. It is an aim feature
// that the palette route happens to also render, so it lives with the aim and runs in EVERY
// armdriver mode, including 0.
//
// ── THE ONE RULE ────────────────────────────────────────────────────────────────────────────
//
// There are THREE places a controller orientation becomes aim in this plugin, and they are not
// derived from one another:
//
//   1. derive_ctrl_angles()   MotionAimControl.cpp -- the sim write and the render-rate law
//   2. the tick-side copy     Plugin.cpp, just above the reference capture -- the aim control law
//   3. the rendered weapon    Plugin.cpp, q_ctrl in the rig block
//
// Feed some and not others and the gun points where the shots do not go. That is not a
// hypothetical: it is the state this project shipped into its own palette route, where the arms
// followed the two-hand line and the bullets did not.
//
// So this module publishes ONE rotation per tick and every site applies that same rotation.
// Nothing else in the plugin may call TwoHandHold::effective_basis(). If you find yourself
// wanting a second blend, you want this one.
//
// WHY A ROTATION AND NOT A BLENDED DIRECTION. Sites 1/2 hold a forward vector from the AIM pose;
// site 3 holds an orientation from the GRIP pose. Those differ by a lot -- the 27,826-sample run
// recorded in MotionAimControl.cpp puts grip forward at a mean 41.5 degrees of pitch against the
// aim pose's 7.7. If each site blended its own forward it would compute its own agreement dot
// against the hand line and therefore its own smoothstep weight: one could sit at full authority
// while another was still entirely one-handed. A single shortest-arc swing cannot do that.
//
// ── WHAT IT DELIBERATELY DOES NOT TOUCH ─────────────────────────────────────────────────────
//
// The aim REFERENCE. The control law is desired = ref_aim + (ctrl - ref_ctrl), so a reference
// captured through the blend would cancel it exactly and the feature would do nothing at all.
// Worse, the Page Down calibration PERSISTS that pair to disk, so one hold live at the release
// edge bakes a two-hand offset into every future one-handed session. Capture sites take the raw
// orientation; see two_hand_bend_forward()'s note and the capture guard in Plugin.cpp.

#pragma once

#include "Math.hpp"

#include <cstdint>

namespace halo {

// Game thread, once per tick, in EVERY armdriver mode. Reads poses and the grip button, advances
// the hold, and publishes the swing.
//
// `gameplay_active` is the caller's judgement, because the flags it needs live in Plugin.cpp:
// pass FALSE in menus, in stick mode / vehicles, and while either calibration gesture is held.
// False drops the latch immediately and eases the blend out; it does not merely pause it.
void two_hand_update(float delta_seconds, bool gameplay_active, uint32_t tick);

// Apply the published swing. Any thread -- these read a seqlock-protected snapshot and take no
// poses, no locks and no API calls, because derive_ctrl_angles() is reached from the sim hook at
// roughly 2600 calls/sec.
//
// Both return false and leave the argument ALONE when the hold contributes nothing, which is the
// overwhelmingly common case: one atomic load and a branch.
//
// The quaternion form is for a controller ORIENTATION in raw VR space, applied before any frame
// conversion. The forward form is for a direction already extracted in that same space.
bool two_hand_bend_orientation(Quat* q);
// The same bend for an AIM consumer read at any instant: during a full hold the swing is rebuilt from
// both hands now (twohandlive), not the tick's swing on a newer pose. The rendered weapon keeps
// two_hand_bend_orientation(), whose swing two_hand_unbend_rig_forward() must take back out exactly.
// two_hand_bend_forward() below does the same for a direction.
bool two_hand_bend_orientation_live(Quat* q);
// Dev (twohandprobe): the published hold as a reader sees it now. False = no valid swing.
struct TwoHandProbe {
    bool  latched = false, live = false, live_used = false;
    float blend = 0.0f;
    Quat  tick_r{0.0f, 0.0f, 0.0f, 1.0f}, live_r{0.0f, 0.0f, 0.0f, 1.0f};
};
bool two_hand_probe(TwoHandProbe* out);
bool two_hand_bend_forward(Vec3* fwd);

// The inverse of the RIG's bend, for a direction in raw VR space: removes exactly the swing that
// two_hand_bend_orientation() applied to the rig this tick, and nothing when twohandrig kept it from
// applying one. Game thread, between the rig's bend and two_hand_update(). See TwoHandZoneMeas::gun1_*.
bool two_hand_unbend_rig_forward(Vec3* fwd);

// True while the hold is engaged. For the reticule policy and the reload gesture's magazine
// suppression -- you cannot pull a magazine with both hands on the gun.
// ---- THE REACH, for the grab guide -------------------------------------------------------------
//
// Where the support hand is and where it would have to be to latch, published because the zone
// geometry is computed here and must not be computed anywhere else. A guide that derived its own
// zone would start pointing at a spot that no longer latches the first time twohandalong/radius
// were retuned, and an affordance that lies is worse than none.
//
// VR SPACE, IN METRES, AND AS OFFSETS FROM THE AIM GRIP -- never as absolute positions.
//
// That is not a convenience, it is the bug-proofing. The caller (Plugin.cpp's rig block) holds the
// aim hand HEAD-RELATIVE, while the poses here are raw tracking space; subtracting one from the
// other silently adds the head position and puts the guide somewhere plausible but wrong. Both
// endpoints are differenced HERE, against the same pose from the same read, so there is no frame
// for the caller to get wrong -- it only has to rotate them, which is vr_to_rig()'s job.
struct TwoHandReach {
    bool  valid      = false;  // the poses were usable this tick; false means ignore every field
    bool  in_zone    = false;  // a grip press RIGHT NOW would latch -- the guide's show condition
    bool  latched    = false;  // already held, so the guide has done its job
    float along_m    = 0.0f;   // hand's distance DOWN THE BARREL from the rig origin
    float lateral_m  = 0.0f;   // hand's perpendicular distance off the barrel
    float clamped_along_m = 0.0f;  // that distance pulled into the zone: where it would grab
};

// Game thread only, valid for the tick in which two_hand_update() last ran.
const TwoHandReach& two_hand_reach();

// ---- THE ZONE MEASUREMENT, taken in the GUN's frame ---------------------------------------------
//
// Published by Plugin.cpp's rig block, which is the only place that has both the blessed
// VR-to-game transform (vr_to_rig) and the gun's world orientation (g_rigw_*). two_hand_update()
// runs LATER in the same tick, so this is never stale.
//
// x = distance down the barrel from the rig origin, y/z = off it. CENTIMETRES, game space.
// Everything the grab guide draws and everything the zone tests comes from this one measurement,
// so the beam cannot promise a grab the latch would refuse.
// ORIGIN IS THE AIM GRIP, axis is the GUN. Both halves matter and they were confused once:
//
// the AXIS moved to the gun deliberately -- the grab cylinder has to lie along the barrel the
// player can see, not along the controller's ray, which is what was asked for.
//
// the ORIGIN stayed on the GRIP, because the zone bounds (0.08..0.80 m) are authored as "this far
// FORWARD OF YOUR HAND". Moving the origin onto the rig component -- which sits further down the
// weapon -- shifted every reading by that distance, and the field log showed along going NEGATIVE
// (-0.088 to -0.217 m) while lateral stayed inside the radius. Axis right, origin wrong, and a
// negative along can never satisfy along > 0.08, so the hold simply stopped latching.
//
// `rig_off` carries that grip-to-rig difference separately, for the GUIDE -- which draws relative
// to the rig component and therefore does need it.
struct TwoHandZoneMeas {
    bool valid = false;
    Vec3 hand_gun{};           // support hand from the AIM GRIP, in the gun's frame, game cm
    Vec3 rig_off{};            // aim grip -> rig component, same frame. Drawing adds this; the
                               // zone test must not.

    // ---- THE HELD WEAPON'S SUPPORT-HAND GRIP OFFSET, IN BOTH FRAMES ---------------------------
    //
    // Off-axis handles (rocket launcher, sentinel beam) need the same offset applied to two things
    // that live in DIFFERENT frames, which is why it is published twice rather than converted at
    // the consumer:
    //
    //   grip_off_gun  the grab zone, which is measured in the GUN's frame (game cm) -- subtract
    //                 from hand_gun's y/z before taking the lateral magnitude.
    //   grip_off_vr   the aim direction, which effective_basis() builds from RAW VR-SPACE
    //                 positions (metres) -- subtract from the support position before it is used.
    //
    // BOTH ARE FILLED HERE, and that is the whole point. Converting between them needs the blessed
    // VR-to-game transform AND the gun's world orientation, and Plugin.cpp's rig block is the only
    // place that holds both (see the note above). A consumer that tried to rotate one into the
    // other would be re-deriving vr_to_rig by hand, which the comment at its definition explicitly
    // warns against -- two copies drift, and the drift lands in the player's aim.
    //
    // x of grip_off_gun is always 0: `along` is a permitted range, not a point. See WeaponGrip.
    bool grip_off_valid = false;
    Vec3 grip_off_gun{};
    Vec3 grip_off_vr{};

    // ---- THE ONE-HANDED GUN'S AXES, IN RAW VR SPACE, WITH THIS TICK'S SWING TAKEN BACK OUT ------
    //
    // For gun mode (twohandgun), which swings the one-handed barrel (x) onto the hands with the
    // handle offset taken off along y/z. Unit vectors: x down the barrel, y/z the gun's y/z -- the
    // frame hand_gun and grip_off_gun are in, so wpngrip's y/z apply to them directly. The mapping
    // into VR space includes a handedness flip, which is harmless: only lengths and angles of vectors
    // built from these are used.
    //
    // UNSWUNG IS THE POINT. The rig composed this tick's gun with the swing published last tick, so
    // measuring from its axes as drawn would feed every swing into the next one -- the loop that
    // spun the sentinel beam. The rig block removes that swing with two_hand_unbend_rig_forward(),
    // which is gated exactly like the bend it undoes.
    //
    // Independent of the support pose (unlike `valid` above), so a tick where the off hand drops
    // out does not also drop the frame the remembered hand line is measured against.
    bool gun1_valid = false;
    Vec3 gun1_x{};
    Vec3 gun1_y{};
    Vec3 gun1_z{};

    // ---- FOR DRAWING THE ZONE (the support grip zone tube and its calibration) -------------------
    // The aim grip in raw VR space (the zone's origin), the gun frame's axes in raw VR space as VR metres per game cm
    // (rig_to_vr of one game centimetre down each axis, so a point given in hand_gun's frame maps as aim_vr + x*axx +
    // y*axy + z*axz), and the gun's world rotation (for turning the drawn tube onto the barrel). The frame the zone test
    // measures in -- the rig's, not gun1's -- so what is drawn is what latches.
    bool viz_valid = false;
    Vec3 aim_vr{};
    Vec3 axx{}, axy{}, axz{};
    Quat q_gun{0.0f, 0.0f, 0.0f, 1.0f};
};
void two_hand_set_zone_measurement(const TwoHandZoneMeas& m);
// The support grip zone as the hold last used it: along the barrel from min_m to max_m, radius_m about the grip axis
// (metres; the held weapon's own wpngrip size if it has one).
bool two_hand_zone_bounds(float* min_m, float* max_m, float* radius_m);
const TwoHandZoneMeas& two_hand_zone_measurement();

// ---- GRIP-OFFSET CALIBRATION ------------------------------------------------------------------
//
// TWO CLICKS, NO KEYBOARD. Press the Script UI button and the WEAPON FREEZES; put your support
// hand where that weapon's handle actually is; press it again to save.
//
// WHY THIS ONE DOES NOT NEED A HELD KEY, when the pose-match calibration does. That gesture asks
// you to line your CONTROLLER up with the frozen weapon, so the act of holding and the act of
// measuring are the same thing and it must end with your hand in place. This measures the SUPPORT
// hand against the frozen WEAPON. The weapon is not moving, so nothing the other hand does between
// the clicks can disturb the measurement -- including reaching out to click the button. Asking for
// a keyboard key while the player holds two hands in a pose inside a headset bought nothing.
//
// WHY THE FROZEN WEAPON IS WHAT MAKES THIS MEASURABLE. The quantity being captured is where the
// handle sits ON THE WEAPON, which is only a fixed property while the weapon is not moving. The
// freeze is already correct for this without any new work: during the hold the rig composes the
// gun from g_calib_gun_world, and g_rigw_* -- the orientation the zone measurement is taken
// against -- is derived from that same composition ("so it stays correct in every rig mode and
// while calibrating"). So the capture is in the frozen weapon's own frame by construction, and
// does not repeat the scope pane's mistake of differencing a capture against a base in another
// frame.
// Armed = g_menu_calib_mode is 5. There is no separate arm flag: one arming authority for every
// calibration is what makes the LEFT/RIGHT trigger standard and the trigger swallowing apply here
// without being reimplemented, and it is why a stray End press can no longer reach a solve.
bool grip_offset_armed();

// Record the frozen weapon's handle offset for the weapon in hand, and persist it.
//
// Returns TRUE if it CLAIMED the press -- including every refusal (not armed is the one false;
// no weapon in hand and no measurement both claim it). The caller must treat a claim as "this
// gesture is spoken for" and raise no calibration-finish edge, or one press would also run the
// weapon solve and overwrite a calibration the player never asked to change.
bool grip_offset_capture();

// Drop the equipped weapon's wpngrip entry, back to "on the barrel like a rifle". false = nothing
// to clear. Rewrites halo_vr_weapons.cfg.
bool grip_offset_clear_current();

bool two_hand_latched();
// The support hand is inside the two-handed grab zone (the last update). The rack's grab yields to it when the rack
// has nothing to do. Any thread.
bool two_hand_support_in_zone();

// How far into the hold we are, 0..1 -- the SAME ramp the orientation bend uses, so a consumer
// that eases something else in stays in lockstep with the swing instead of inventing its own
// timing. Needed by the palette support hand, which has to travel onto the gun as the hold takes.
float two_hand_blend_weight();

// The same ramp WHETHER OR NOT a swing is being published. two_hand_blend_weight() reads 0 whenever
// the swing is invalid -- a deny-listed weapon, or hands so well aligned there is nothing to bend --
// which is right for a consumer of the BEND and wrong for one that only asks "is the off hand
// holding the gun". The palette support hand is the second kind: it must not let go of the
// forestock on the frames the barrel happens to need no correction.
float two_hand_hold_weight();
// The held weapon is on twohanddeny (a one-hander: the hold latches for zoom, the aim is not bent).
bool  two_hand_hold_denied();
// The support hand's grip button exactly as the hold reads it (OpenXR grip action or bindtwohand).
bool  two_hand_support_grip_held();

// Drop the latch, the blend and the remembered hand line. Level load, respawn, teardown.
void two_hand_reset(const char* why);

// One line for the support diagnostics.
const char* two_hand_status();

// Consume the two-hand config keys. ONE link on Config.cpp's chain, never a new `else if` rung --
// that chain is at MSVC's 128-deep block limit and overflowing it is a fatal C1061 that points
// nowhere near the change that caused it.
bool two_hand_parse_key(const char* key, double value);

// Put every two-hand key back to its compiled default. load_config() calls it right after resetting
// g_cfg, so a key deleted from a file reverts on the next reload instead of lingering until restart.
void two_hand_tuning_reset();

} // namespace halo
