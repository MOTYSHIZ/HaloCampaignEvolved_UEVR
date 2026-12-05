#include "TwoHand.hpp"
#include "features/hooks/TwoHandHooks.hpp"

#include <algorithm>

namespace halo::palettearm {

void TwoHandHold::reset() {
    m_state = {};
    m_last_forward = {};
    m_has_last_forward = false;
    m_far_s = 0.0f;
}

TwoHandState TwoHandHold::update(const TwoHandInput& input, const TwoHandTuning& tuning) {
    const bool was_latched = m_state.latched;
    // The grab window: how long the grip was already held when this frame began. Counted here for every
    // frame, gameplay or not, so a grip closed in a menu is just as old when gameplay resumes.
    const float grip_before_s = input.support_grip_held ? m_grip_s : 0.0f;
    m_grip_s = input.support_grip_held ? m_grip_s + std::clamp(input.delta_seconds, 0.0f, 0.25f) : 0.0f;
    const bool fresh_grip = tuning.grab_window_s < 0.0f || grip_before_s <= tuning.grab_window_s + 1.0e-4f;

    bool in_zone = false;
    bool latched = false;
    bool broke_away = false;
    m_state.measured = false;   // set true only if the geometry below is actually computed

    if (input.gameplay_active && input.support_tracked && valid_basis(input.aim_basis)) {
        // Is the support hand on the barrel? Project the hand-to-hand vector onto the aim ray and
        // measure how far along it lies and how far off the line it sits.
        // Everything here is in the CALLER'S frame and the caller's unit; only the comparison
        // against the zone is in metres. Keeping the projection in native units and converting
        // once at the end is what stops the scale factor being applied twice (it was, once).
        const Vec3  aim_forward = normalized(input.aim_basis.forward);
        const Vec3  hand_line   = input.support_grip_position - input.aim_grip_position;

        // THE CALLER'S MEASUREMENT WINS when it has one. It is taken in the GUN's frame, so the
        // cylinder lies along the barrel the player can see rather than along the controller's
        // ray -- see the note on TwoHandInput::zone_measured. `units_to_metres` is NOT applied to
        // it: the caller supplies metres, because it converted out of game centimetres itself.
        float along, lateral;
        // A SUPPLIED MEASUREMENT MUST STILL BE PLAUSIBLE. It is metres from a hand to a gun the
        // same person is holding, so anything past a couple of metres is a unit or frame error,
        // not a reach -- and the failure mode of trusting it is that the hold silently never
        // latches, with nothing logged and nothing to see. That has happened once already (game
        // centimetres divided by 100 instead of by rig_scale), so the fallback is the projection
        // rather than a refusal: a zone measured on the wrong axis still beats no zone at all.
        const bool supplied_sane = input.zone_measured
                                && std::isfinite(input.zone_along_m)
                                && std::isfinite(input.zone_lateral_m)
                                && std::fabs(input.zone_along_m) < 2.5f
                                && input.zone_lateral_m < 2.5f;
        if (supplied_sane) {
            along   = input.zone_along_m;
            lateral = input.zone_lateral_m;
        } else {
            const float along_units   = dot(hand_line, aim_forward);
            const Vec3  perpendicular = hand_line - aim_forward * along_units;
            along   = along_units * tuning.units_to_metres;
            lateral = length(perpendicular) * tuning.units_to_metres;
        }

        m_state.along_m   = along;
        m_state.lateral_m = lateral;
        m_state.measured  = std::isfinite(along) && std::isfinite(lateral);

        // THE SEPARATION AND ITS AUTHORITY, measured here so it can be reported as well as used.
        // effective_basis() reads the result rather than recomputing it, which also means the
        // number in the log is the number the aim actually used -- not a second estimate of it.
        const float sep_m = length(hand_line) * tuning.units_to_metres;
        m_state.baseline_m = sep_m;
        m_state.baseline_w = smoothstep(tuning.min_baseline_m,
                                        tuning.min_baseline_m * 2.0f, sep_m);

        in_zone = m_state.measured &&
                  along > tuning.zone_min_along_m &&
                  along < tuning.zone_max_along_m &&
                  lateral < tuning.zone_radius_m;

        // THE BREAK-AWAY (TwoHandTuning::release_radius_m): a latched hand that has LEFT the gun --
        // this far off the barrel line, or this far past either end of the zone -- for
        // release_seconds lets go, grip or no grip. Drift inside that distance keeps the hold.
        // Never below the grab radius itself, or a hand still in the zone could count as gone: it is
        // kept 5 cm past it. (It used to be switched OFF instead whenever the zone was as wide as it, and
        // a weapon's own calibrated zone can be -- up to 0.30 m, the default here -- which left a hand
        // that walked away with the grip closed latched for good.) 0 still means never.
        // Each frame counts at most 50 ms toward the window, so one hitched frame on a glitched
        // pose can never fill it alone: at the 0.25 s default it takes five samples.
        const float release_m = tuning.release_radius_m > 0.0f ? (std::max)(tuning.release_radius_m, tuning.zone_radius_m + 0.05f) : 0.0f;
        if (was_latched && release_m > 0.0f && m_state.measured) {
            const bool far = lateral > release_m ||
                             along < tuning.zone_min_along_m - release_m ||
                             along > tuning.zone_max_along_m + release_m;
            m_far_s = far ? m_far_s + std::clamp(input.delta_seconds, 0.0f, 0.05f) : 0.0f;
            broke_away = far && m_far_s >= tuning.release_seconds;
        } else {
            m_far_s = 0.0f;
        }

        // Acquisition needs the zone; retention needs the button -- and the hand still near the gun.
        latched = input.support_grip_held &&
                  ((was_latched && !broke_away) ||
                   (in_zone && (fresh_grip || features_two_hand_handover()) && !features_two_hand_support_blocked()));
        if (!latched) m_far_s = 0.0f;

        // Remember the line while it is good, so a tracking drop mid-hold can ease out along it
        // instead of snapping the weapon back to one-handed aim.
        if (latched) {
            const Vec3 forward = normalized(hand_line);
            if (length_squared(forward) >= 0.8f) {
                m_last_forward = forward;
                m_has_last_forward = true;
            }
        }
    }

    m_state.in_zone       = in_zone;
    m_state.latched       = latched;
    m_state.latch_changed = (latched != was_latched);
    m_state.broke_away    = broke_away && was_latched && !latched;
    if (!latched && m_state.blend <= 0.0f) m_has_last_forward = false;

    // Ease the influence rather than switching it. delta is clamped so a hitch or a debugger pause
    // cannot jump the blend across in one frame -- the ease exists to hide exactly that.
    const float target = latched ? 1.0f : 0.0f;
    const float step   = (tuning.blend_seconds > 1.0e-4f)
                       ? std::clamp(input.delta_seconds, 0.0f, 0.25f) / tuning.blend_seconds
                       : 1.0f;
    m_state.blend = (m_state.blend < target) ? std::min(target, m_state.blend + step)
                                             : std::max(target, m_state.blend - step);
    return m_state;
}

Mat3 TwoHandHold::effective_basis(const Mat3& one_hand_basis,
                                  const Vec3& aim_grip_position,
                                  const Vec3& support_grip_position,
                                  bool support_tracked,
                                  const TwoHandTuning& tuning) const {
    if (m_state.blend <= 0.0f || !valid_basis(one_hand_basis)) return one_hand_basis;

    // How much authority the SEPARATION earns. See TwoHandTuning::min_baseline_m: the angular
    // sensitivity of this line is 1/separation, so a short baseline is not a weak signal, it is an
    // amplifier on tracking noise. Computed before the branch because the remembered-line path
    // below deserves the same ceiling -- it is the last good line, not a licence to keep steering
    // from a separation that had already collapsed.
    // Taken from the state update() computed, not recomputed: one number, one definition, and the
    // value the log reports is the value the aim used.
    float baseline_w = m_state.baseline_w;

    Vec3 two_hand_forward{};
    if (support_tracked) {
        if (!(baseline_w > 0.0f)) return one_hand_basis;

        two_hand_forward = normalized(support_grip_position - aim_grip_position);
        // Kept: this catches exact coincidence, which the band above cannot express.
        if (length_squared(two_hand_forward) < 0.8f) return one_hand_basis;
    } else {
        if (!m_has_last_forward) return one_hand_basis;
        two_hand_forward = m_last_forward;
        if (!finite(two_hand_forward) || length_squared(two_hand_forward) < 0.5f) {
            return one_hand_basis;
        }
    }

    // Fade in across the agreement band instead of hard-gating. Below the minimum the aim is
    // exactly one-handed; the smoothstep keeps it continuous when a latched support hand crosses
    // the boundary, which is the ~70-degree snap the band exists to remove.
    //
    // The floor looks redundant with the smoothstep -- it is not, and a mutation run proved it.
    // Falling through with a zero weight still rebuilds the basis from cross(up, forward), which
    // re-orthonormalises an input valid_basis() deliberately tolerates as slightly drifted. This
    // early-out returns the caller's basis BIT-IDENTICAL, which is what "exactly one-handed" has
    // to mean for something the player's aim rides on.
    const float agreement = dot(two_hand_forward, one_hand_basis.forward);
    if (!std::isfinite(agreement) || agreement < tuning.minimum_agreement) return one_hand_basis;
    const float weight =
        m_state.blend * smoothstep(tuning.minimum_agreement, tuning.full_agreement, agreement) *
        baseline_w;

    const Vec3 blended_forward =
        normalized(one_hand_basis.forward + (two_hand_forward - one_hand_basis.forward) * weight);
    // Roll stays with the aim hand: the support hand sets where the gun POINTS, not how it is
    // rotated about its own barrel. Deriving left from the aim hand's up is what keeps that true.
    Vec3 blended_left = cross(one_hand_basis.up, blended_forward);
    if (!finite(blended_forward) || length_squared(blended_left) < 1.0e-6f) return one_hand_basis;
    blended_left = normalized(blended_left);

    const Mat3 result{blended_forward, blended_left,
                      normalized(cross(blended_forward, blended_left))};
    return valid_basis(result) ? result : one_hand_basis;
}

} // namespace halo::palettearm
