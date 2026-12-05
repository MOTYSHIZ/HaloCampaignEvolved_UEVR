// The two-handed hold: support hand on the barrel, aim along the line between the hands.
//
// PURE, and stateful in ONE explicit object. No globals, no clock, no input API -- the caller
// feeds it poses and a button, it returns a latch and an aim basis. That is what lets
// Scripts\Verify-PaletteArm.ps1 drive a whole grab-and-release sequence deterministically with no
// game attached, which is the only way the hysteresis below can be tested at all.
// ONE EXCEPTION: update() asks features_two_hand_support_blocked() (features/hooks/TwoHandHooks.hpp,
// the reload engine's rack zone) before taking a NEW hold. The harness stages that header and
// defines the hook itself -- a new dependency here needs the same, or the suite stops compiling.
//
// Ported from elliotttate's HaloCampaignEvolved-UEVR (main.cpp @ 62ee34f) with permission; the
// mechanism is credited there to Halo-MCC-VR's headset-tuned barrel grab.

#pragma once

#include "PaletteMath.hpp"

namespace halo::palettearm {

struct TwoHandTuning {
    // The grab zone is a thin cylinder along the aim hand's ray, measured from the aim grip: this
    // far forward, within this radius. Roughly "where the barrel is".
    float zone_min_along_m = 0.08f;
    float zone_max_along_m = 0.80f;
    float zone_radius_m    = 0.09f;

    // How much the hand-to-hand line has to agree with the one-handed aim ray before it gets any
    // authority, and where it gets full authority. Halo-MCC-VR hard-gates at 0.35; the band is
    // elliotttate's change and it matters -- a hard cutoff snaps the weapon about 70 degrees when
    // a LATCHED support hand crosses the boundary, because the hold persists across a threshold
    // the aim does not.
    // CANONICALISED 2026-08-31 from the values the user has been playing on. -1 is below the
    // minimum a dot product can reach, so the agreement gate is effectively OPEN: the hold latches
    // on the zone and the grip button rather than on how well the hands agree about forward.
    float minimum_agreement = -1.0f;
    float full_agreement    = -1.0f;

    // ---- MINIMUM BASELINE. How far apart the hands must be before their line means anything.
    //
    // effective_basis() takes normalized(support - aim) as the gun's forward, and the ANGULAR
    // sensitivity of that is 1/separation: at 20 cm apart every centimetre of hand movement swings
    // the aim 2.9 degrees, at 5 cm it is 11.5, at 2 cm it is 29. Below a few centimetres the
    // direction is tracking noise with a unit length.
    //
    // THE EXISTING GUARD CANNOT CATCH THIS and it looks like it should, which is why this is
    // spelled out: `length_squared(two_hand_forward) < 0.8f` runs on the ALREADY NORMALIZED vector,
    // so it is 1.0 or 0.0 and only ever fires for exact coincidence (normalized() returns zero
    // below 1e-8 squared -- a tenth of a millimetre). Everything between that and a usable
    // separation passed straight through.
    //
    // Field report that found it, 2026-09-09: with a per-weapon grip offset recorded on the
    // sentinel beam (26.9 cm off-axis, captured at a 20.5 cm reach), moving the support hand right
    // of the primary hand slid the CORRECTED point through the aim grip and the weapon spun. The
    // offset made a pre-existing hole reachable rather than creating one -- a bare hand crossing
    // over does the same thing.
    //
    // A BAND, not a cliff: full authority at twice the minimum, fading to none at it, through the
    // same smoothstep the agreement gate uses. A hard cut here would pop the weapon at the
    // threshold, which is the failure the agreement band was widened to avoid.
    float min_baseline_m = 0.10f;

    // Seconds for the influence to fade fully in or out.
    float blend_seconds = 0.15f;

    // ---- THE BREAK-AWAY. A latched hold survives the hand DRIFTING off the barrel (see update()),
    // but not the hand LEAVING the gun: once it has been this far outside the grab zone -- off the
    // barrel line, or past either end of it -- for release_seconds, the hold lets go even with the
    // grip still down. Bringing the hand back to the zone takes it again.
    //
    // Field report, 2026-09-27: "sometimes my left hand just isn't offset appropriately to my
    // controller", fixed by a tracking loss. The log had the support grip reading HELD for minutes
    // at a stretch (20:53:16 -> 20:59:12 among others) with the hold latched throughout, so the drawn
    // hand rode the forestock wherever the real one went -- and it let go only at a tracking drop,
    // where the grip finally read released. A grip that reads held without the player meaning to
    // hold the gun (a finger resting on it, or an action state that stuck) never ends the hold,
    // whatever "the player has an unambiguous way to end it" assumed.
    //
    // 0.30 m is over three times the grab radius: no drift inside a real two-handed hold reaches it,
    // and a hand at your side or on your chest is well past it. 0 = never (the old rule), and so is
    // anything not above zone_radius_m. release_seconds must be CONTINUOUS -- coming back inside the
    // distance restarts it -- and each frame counts at most 50 ms of it, so one hitch cannot fill it.
    float release_radius_m = 0.30f;
    float release_seconds  = 0.25f;

    // ---- THE GRAB WINDOW. A NEW hold is taken only if the grip went down at most this long before the
    // hand reached the grab zone: squeeze, then bring the hand onto the gun within the window -- or squeeze
    // with it already there. A grip held from further back (a magazine carried up from the belt, a hand that
    // let go of the gun with the grip still closed) never takes the gun by drifting near it.
    //
    // Field report 2026-11-12: with the grip held, merely bringing the hand near the support grip took it, so
    // a magazine carried up to the well was grabbed as a two-handed hold. 0.20 s by default (the user's
    // number); negative = any time while the grip is held (the old rule). Retention is untouched: once held,
    // the hold keeps as before.
    float grab_window_s = 0.20f;

    // How many METRES one unit of the positions you pass in represents.
    //
    // The zone above is authored in metres because that is what a person can reason about in a
    // headset, but the poses could arrive in any unit. 1.0 for OpenXR metres; kMetresPerBlamUnit
    // if you are feeding palette-space positions.
    //
    // THIS EXISTS BECAUSE GETTING IT WRONG IS INVISIBLE. The first version of the caller fed raw
    // OpenXR metres into a hard-coded Blam conversion, so a real 30 cm reach was measured as
    // 0.91 m -- outside the zone, every time. Nothing errors, nothing logs; the support hand
    // simply never latches and the feature reads as unimplemented.
    float units_to_metres = 1.0f;
};

// Everything the hold needs to know about this frame.
//
// ⚠️ ONE FRAME, AND update() AND effective_basis() MUST SHARE IT. The maths is dots, crosses and
// normalises, so it does not care WHICH frame -- but it is not told, and it cannot check. Two
// specific ways that bites:
//
//   * Axes. Positions in OpenXR axes with a basis in Blam axes gives a dot product between two
//     conventions. It produces a finite, plausible, entirely meaningless number.
//   * The ease-out. update() remembers the last good hand-to-hand direction so a mid-hold
//     tracking drop can fade out along it instead of snapping. That remembered vector is in
//     whatever frame update() was fed, and effective_basis() uses it directly -- so calling the
//     two in different frames corrupts exactly the recovery path that is hardest to notice
//     going wrong.
//
// Scale is the one part that IS declared: see TwoHandTuning::units_to_metres.
struct TwoHandInput {
    Vec3 aim_grip_position{};       // the weapon hand
    Mat3 aim_basis{};               // its orientation; forward is the aim ray
    Vec3 support_grip_position{};   // the other hand
    bool support_tracked = false;   // false when the support controller drops tracking
    bool support_grip_held = false; // the grip button on the support hand
    bool gameplay_active = false;   // false in menus, cutscenes, pause -- forces a release
    float delta_seconds = 0.0f;

    // ---- THE ZONE, MEASURED BY THE CALLER (preferred) ------------------------------------------
    //
    // The cylinder used to be projected onto aim_basis.forward -- the CONTROLLER's ray. That is not
    // where the rifle points: the two differ by the mount calibration, by tens of degrees. So the
    // grab zone sat along a line through the player's hand rather than along the barrel they can
    // see, and "put your hand on the gun" did not latch where the gun visibly was.
    //
    // When `zone_measured` is set, these two scalars are used instead. The caller measures them in
    // the GUN's own frame -- along = distance down the barrel, lateral = distance off it -- which
    // it can do and this module cannot, because the gun's orientation only exists in game space
    // and everything here is in the caller's VR frame.
    //
    // The projection below remains as the fallback for callers that have no gun frame (the
    // standalone test harness, and any future consumer of this module). It is NOT dead code, but
    // it is also not the shipped path: Plugin.cpp always supplies the measurement.
    bool  zone_measured  = false;
    float zone_along_m   = 0.0f;
    float zone_lateral_m = 0.0f;
};

// What the hold decided.
struct TwoHandState {
    bool  latched = false;      // the hold is engaged
    bool  in_zone = false;      // the support hand is on the barrel (whether or not it is latched)
    float blend   = 0.0f;       // 0..1, eased; the actual authority the hand-to-hand line has
    bool  latch_changed = false; // this frame -- the caller's cue to fire a haptic buzz
    bool  broke_away = false;   // this frame's release was the break-away, not the grip (for the log)

    // THE MEASURED GEOMETRY, in metres, always -- even when the zone test fails.
    //
    // Reported rather than discarded because "it does nothing" is otherwise unanswerable from
    // outside: a hold that never latches looks identical whether the hand is 5 cm short of the
    // zone, a metre past it, or the grip button never arrived. These two numbers plus the button
    // state separate all three, and the alternative is a headset session per hypothesis.
    float along_m   = 0.0f;     // distance along the aim ray from the aim grip
    float lateral_m = 0.0f;     // perpendicular distance off that ray
    bool  measured  = false;    // false when the poses were unusable, so 0,0 is not read as "here"

    // ---- THE SEPARATION, AND THE AUTHORITY IT EARNED -----------------------------------------
    //
    // Computed in update() rather than inside effective_basis() so it can be REPORTED, not just
    // applied. A weapon that yaws when the hands cross is the symptom of this number moving, and
    // without it the only evidence is a player saying "it jitters" -- which cannot distinguish the
    // band doing its job from the band being the cause.
    //
    // baseline_m is the separation AFTER any per-weapon grip offset, because that is the line
    // effective_basis actually normalises; the raw hand distance can look perfectly healthy while
    // the corrected one passes through zero.
    float baseline_m = 0.0f;
    float baseline_w = 1.0f;    // 0..1 from min_baseline_m..2x, via the same smoothstep
};

// The hold, as an object so its state is visible and testable rather than ambient.
class TwoHandHold {
public:
    // Advance one frame. Returns the new state.
    //
    // THE ZONE GATES ACQUISITION; RETENTION SURVIVES DRIFT. Once the grip button latches the hold,
    // it persists while the button is held, even if the hand wanders outside the cylinder. That is
    // deliberate: a hold that drops when your support hand drifts 10 cm is worse than no hold.
    // What it does NOT survive is the hand leaving the gun: release_radius_m outside the zone for
    // release_seconds lets go (see TwoHandTuning). "The player has an unambiguous way to end it"
    // turned out false when the grip reads held without the player meaning it.
    TwoHandState update(const TwoHandInput& input, const TwoHandTuning& tuning);

    // The aim basis to actually use: the one-handed basis eased onto the hand-to-hand line.
    //
    // FEED EVERY AIM CONSUMER FROM THIS ONE CALL. The rendered barrel, the muzzle ray and the
    // projectile spawn must all use the same basis or the gun points somewhere the shots do not
    // go -- and a second copy of this blend will drift from the first. See README.md.
    //
    // `support_tracked` false eases the tail out along the LAST tracked line rather than snapping
    // back to one-handed aim, so a momentary tracking drop mid-hold is not a flick of the weapon.
    Mat3 effective_basis(const Mat3& one_hand_basis,
                         const Vec3& aim_grip_position,
                         const Vec3& support_grip_position,
                         bool support_tracked,
                         const TwoHandTuning& tuning) const;

    // Drop everything -- latch, blend and the remembered line. Call when the driver is switched
    // off or on any transition that invalidates the poses.
    void reset();

    const TwoHandState& state() const { return m_state; }

private:
    TwoHandState m_state{};
    // Last usable hand-to-hand direction, for the ease-out when support tracking drops.
    Vec3 m_last_forward{};
    bool m_has_last_forward = false;
    // Seconds the latched hand has been past the break-away distance (see TwoHandTuning).
    float m_far_s = 0.0f;
    // Seconds the grip has been held without a break BEFORE this frame (the grab window). A property of the
    // button, not of the hold: reset() leaves it, so a grip held through a reset cannot take a fresh hold.
    float m_grip_s = 0.0f;
};

} // namespace halo::palettearm
