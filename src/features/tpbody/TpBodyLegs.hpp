// Planted feet for the shown third-person body (tpbodyfeet). Pure: no engine, no game state; unit-tested standalone.
//
// The game decides when its body steps (a turn-in-place when the AIM swings past a threshold, a walk cycle whenever
// roomscale nudges the biped). Neither fits a body that faces the player's head. So while the body stands, each
// foot stays where it was put; it steps -- lifted, over a fixed time -- only when the body's own facing or position
// leaves it behind. Walking at a real pace hands the legs back to the animation. Two-bone IK bends hip and knee to
// reach the foot. Units: cm, seconds, radians unless named _deg.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include "TpBodySolve.hpp"

namespace halo::tpbody {

// Two-bone IK: hip H stays, the ankle goes to `target` (clamped to the leg's reach), the knee bends in the plane the
// current knee already bends in (`pole_hint` when the leg is straight). Rotations are the smallest that carry each
// bone onto its new direction, so the bones keep their twist.
struct LegIk { bool ok = false; bool clamped = false; DQ hip_rot, knee_rot; D3 knee_loc, ankle_loc; };
inline D3 norm3(D3 v) { const double l = len3(v); return l > 1e-9 ? v * (1.0 / l) : D3{0, 0, 0}; }
inline LegIk two_bone(const BoneXf& hip, const BoneXf& knee, const BoneXf& ankle, D3 target, D3 pole_hint) {
    LegIk o;
    const D3 H = hip.loc, K = knee.loc, A = ankle.loc;
    const double a = len3(K - H), b = len3(A - K);
    if (!(a > 1.0 && b > 1.0)) return o;
    D3 d = target - H;
    double dl = len3(d);
    if (!(dl > 1e-6) || !std::isfinite(dl)) return o;
    const double dmin = std::fabs(a - b) + 0.5, dmax = (a + b) * 0.999;
    if (dl > dmax) { dl = dmax; o.clamped = true; }
    if (dl < dmin) { dl = dmin; o.clamped = true; }
    const D3 axis = d * (1.0 / len3(d));
    // The bend direction: where the knee sits off the hip-to-ankle line as the leg stands now, then squared to the
    // new line (squaring the knee itself to the new line would flip it backward when the foot goes forward).
    const D3 old_axis = norm3(A - H);
    D3 pole = (K - H) - old_axis * dot3(K - H, old_axis);
    if (len3(pole) < 0.5) pole = pole_hint;
    pole = pole - axis * dot3(pole, axis);
    if (len3(pole) < 0.5) pole = pole_hint - axis * dot3(pole_hint, axis);
    pole = norm3(pole);
    if (len3(pole) < 0.5) return o;
    double ca = (a * a + dl * dl - b * b) / (2.0 * a * dl);
    ca = ca < -1.0 ? -1.0 : (ca > 1.0 ? 1.0 : ca);
    const double sa = std::sqrt(1.0 - ca * ca);
    const D3 K2 = H + axis * (a * ca) + pole * (a * sa);
    const D3 A2 = H + axis * dl;
    const DQ q1 = q_between(K - H, K2 - H);
    const D3 A1 = H + qrot(q1, A - H);
    const DQ q2 = q_between(A1 - K2, A2 - K2);
    o.hip_rot = qnorm(qmul(q1, hip.rot));
    o.knee_rot = qnorm(qmul(q2, qmul(q1, knee.rot)));
    o.knee_loc = K2;
    o.ankle_loc = A2;
    o.ok = std::isfinite(K2.x + K2.y + K2.z + A2.x + A2.y + A2.z);
    return o;
}

struct FeetCfg {
    double step_dist = 12.0;     // cm off its rest place before a standing foot steps
    double step_turn_deg = 30.0; // degrees of body turn before it steps
    double step_time = 0.25;     // seconds per step
    double lift = 6.0;           // cm, the top of the step's arc
    double walk = 50.0;          // cm/s: above it the animation's legs take over
    double stand = 35.0;         // cm/s: below it (for settle seconds) the feet plant again
    double settle = 0.15;
    double blend = 0.15;         // seconds to hand the legs over either way
    double snap = 80.0;          // cm off rest = a teleport: put the foot down at once
};
struct Foot { bool have = false; D3 pos; DQ rot; double yaw_at = 0.0; bool stepping = false; double t = 0.0;
              D3 from; DQ from_rot; bool have_stance = false; D3 stance; double up = 0.0; };   // up: the clips' feet only, cm off the ground now
struct Feet { Foot f[2]; bool standing = false; bool turning = false; double still = 0.0; double w = 0.0; uint32_t steps = 0; };

// body_yaw is the yaw of the body's RIGHT vector (as yaw_of reads it); its forward is a quarter turn back.
inline double fwd_yaw(double body_yaw) { return body_yaw - 1.5707963267948966; }
// One foot's rest place: the pelvis plus the foot's usual stance (x forward, y right) in the body's facing, at the
// animation's height.
inline D3 foot_rest(const Foot& ft, D3 root, double body_yaw, double anim_z) {
    const D3 s = qrot(q_yaw(fwd_yaw(body_yaw)), ft.stance);
    return {root.x + s.x, root.y + s.y, anim_z};
}
inline double smooth01(double t) { t = clamp01(t); return t * t * (3.0 - 2.0 * t); }

struct FootOut { D3 pos; DQ rot; };
// One frame. anim[i] = the animation's ankle (already turned with the body); root = the pelvis; body_yaw = the
// body's facing (the same convention as yaw_of); speed = the body's level speed. Returns the ankle goals and the
// weight (0 = the animation's legs, 1 = planted) in *w_out.
inline void feet_step(Feet* F, const FeetCfg& c, const BoneXf anim[2], D3 root, double body_yaw, double speed, double dt,
                      FootOut out[2], double* w_out) {
    // Walking or standing, with a little hysteresis so a roomscale nudge does not flip it.
    if (speed > c.walk) { F->standing = false; F->still = 0.0; }
    else if (speed < c.stand) { F->still += dt; if (F->still >= c.settle) F->standing = true; }
    const double k = c.blend > 1e-4 ? (dt > 0.0 ? dt / c.blend : 0.0) : 1.0;   // no time passed = no blend
    F->w += (F->standing ? 1.0 : -1.0) * k;
    F->w = clamp01(F->w);
    const DQ unyaw = q_yaw(-fwd_yaw(body_yaw));
    for (int i = 0; i < 2; ++i) {
        Foot& ft = F->f[i];
        // The stance: where this foot usually sits in the body's facing, learned slowly from the animation and
        // kept between 6 and 25 cm to the side (y), within 20 cm fore and aft (x).
        D3 st = qrot(unyaw, anim[i].loc - root); st.z = 0.0;
        if (!ft.have_stance) { ft.stance = st; ft.have_stance = true; }
        else if (dt > 0.0) ft.stance = ft.stance + (st - ft.stance) * (1.0 - std::exp(-dt / 1.0));
        const double side = ft.stance.y, sgn = (side < 0.0 ? -1.0 : 1.0);
        double sa = std::fabs(side); sa = sa < 6.0 ? 6.0 : (sa > 25.0 ? 25.0 : sa);
        ft.stance.y = sgn * sa;
        ft.stance.x = ft.stance.x < -20.0 ? -20.0 : (ft.stance.x > 20.0 ? 20.0 : ft.stance.x);
        // Nothing yet, or fully handed to the animation (walking, w down to 0): the foot is the animation's. While the
        // weight is still fading out the planted pose is kept, so the hand-over blends instead of snapping.
        if (!ft.have || (!F->standing && F->w <= 0.0)) {
            ft.have = true; ft.pos = anim[i].loc; ft.rot = anim[i].rot; ft.yaw_at = body_yaw; ft.stepping = false;
        }
        // Planted means level place and facing only: the height follows the animation every frame, so a jump, a
        // lift or a slope carries the foot up and down instead of leaving it behind in the air.
        ft.pos.z = anim[i].loc.z;
    }
    if (F->standing) {
        // At most one foot in the air: start the step of the foot farthest behind.
        int pick = -1; double worst = 0.0;
        const bool busy = F->f[0].stepping || F->f[1].stepping;
        for (int i = 0; i < 2; ++i) {
            Foot& ft = F->f[i];
            const D3 rest = foot_rest(ft, root, body_yaw, anim[i].loc.z);
            const double off = std::sqrt((rest.x - ft.pos.x) * (rest.x - ft.pos.x) + (rest.y - ft.pos.y) * (rest.y - ft.pos.y));
            if (off > c.snap) { ft.pos = rest; ft.rot = qmul(q_yaw(body_yaw - ft.yaw_at), ft.rot); ft.yaw_at = body_yaw;
                                ft.stepping = false; continue; }
            const double turn = std::fabs(wrap_pi(body_yaw - ft.yaw_at)) * 57.29577951308232;
            const double need = (std::max)(off / c.step_dist, turn / c.step_turn_deg);
            if (!busy && !ft.stepping && need > 1.0 && need > worst) { worst = need; pick = i; }
        }
        if (pick >= 0) {
            Foot& ft = F->f[pick];
            ft.stepping = true; ft.t = 0.0; ft.from = ft.pos; ft.from_rot = ft.rot;
            ++F->steps;
        }
    }
    for (int i = 0; i < 2; ++i) {
        Foot& ft = F->f[i];
        D3 p = ft.pos; DQ r = ft.rot;
        if (ft.stepping) {
            ft.t += (c.step_time > 1e-4) ? dt / c.step_time : 1.0;
            const D3 rest = foot_rest(ft, root, body_yaw, anim[i].loc.z);
            const DQ rest_rot = qnorm(qmul(q_yaw(body_yaw - ft.yaw_at), ft.from_rot));
            const double s = smooth01(ft.t);
            p = ft.from + (rest - ft.from) * s;
            r = qslerp(ft.from_rot, rest_rot, s);
            if (ft.t >= 1.0) { ft.pos = rest; ft.rot = rest_rot; ft.yaw_at = body_yaw; ft.stepping = false; p = rest; r = rest_rot; }
            else p.z += c.lift * std::sin(3.14159265358979 * clamp01(ft.t));
        }
        // Blend between the animation's foot and ours.
        out[i].pos = anim[i].loc + (p - anim[i].loc) * F->w;
        out[i].rot = qslerp(anim[i].rot, r, F->w);
    }
    *w_out = F->w;
}

// A turn in place toward the head, standing or crouched: two steps, the foot on the side turned to first, while the
// hips turn at an even, eased pace. The game's own turn clips are endless stepping loops, not one turn from rest to
// rest, so a turn cut to any one angle ends with a foot in the air and snaps. Yaws are a RIGHT vector's.
struct TurnStep {
    bool on = false; double t = 0.0, time = 0.5, from = 0.0, by = 0.0; int lead = 0;
    double p[2] = {0.0, 0.0};          // how far along each foot is (0 = where it stood, 1 = its new place)
    double goal() const { return wrap_pi(from + by); }
    double now() const { return wrap_pi(from + by * smooth01(t)); }   // the hips' facing
    // How far the hips dip on the way, cm: a foot reaching for its new place would pull a nearly straight leg taut, and
    // the knee snaps as it locks.
    double dip() const { return on ? 4.0 * clamp01(t) * (1.0 - clamp01(t)) * (2.0 + 4.0 * std::fabs(by)) : 0.0; }
};
// One frame. *stand_yaw is where the feet face at rest (moved when a turn ends); returns the hips' facing now.
inline double turn_step(TurnStep* T, double* stand_yaw, bool have_head, double head_yaw, double at_rad, double dt, bool* began) {
    if (began != nullptr) *began = false;
    if (!T->on && have_head) {
        const double need = wrap_pi(head_yaw - *stand_yaw);
        if (std::fabs(need) > at_rad) {
            *T = TurnStep{};
            T->on = true; T->from = *stand_yaw; T->by = need; T->lead = need > 0.0 ? 1 : 0;   // UE yaw: positive = to the right
            if (began != nullptr) *began = true;
        }
    }
    if (!T->on) return *stand_yaw;
    // The head is usually still turning when the turn starts: follow it until the first foot is coming down.
    if (have_head && T->t < 0.4) {
        const double d = wrap_pi(head_yaw - T->from);
        if (std::fabs(d - T->by) < 1.5) T->by = d;
    }
    T->time = 0.4 + 0.3 * std::fabs(T->by);
    T->t += dt / T->time;
    T->p[T->lead]     = smooth01(T->t / 0.55);
    T->p[1 - T->lead] = smooth01((T->t - 0.45) / 0.55);
    if (T->t >= 1.0) { *stand_yaw = T->goal(); T->on = false; return *stand_yaw; }
    return T->now();
}

// The feet under a body whose legs come from the clips: as feet_step, but the pose's own stance is known (no learning),
// the ground is the clip's (the pelvis may ride up and down on the chest fit without taking the feet along), and a turn
// in place carries each foot to its new place in its own time.
struct PlantIn {
    bool walk = false;                 // the walk clips have the legs
    BoneXf anim[2];                    // the posed ankles, left then right
    double z[2] = {0.0, 0.0};          // the ankles' height standing on the ground
    D3 stance[2];                      // each ankle from the pelvis at rest, in the body's facing (x forward, y right), level
    D3 root; double yaw = 0.0;         // the pelvis and the body's facing now
    bool turning = false; double p[2] = {0.0, 0.0}; D3 root_goal; double yaw_goal = 0.0, by = 0.0;   // the turn under way, its end, how far it goes
};
inline void plant_step(Feet* F, const FeetCfg& c, const PlantIn& in, double dt, FootOut out[2], double* w_out) {
    if (in.walk) { F->standing = false; F->still = 0.0; }
    else { F->still += dt; if (F->still >= c.settle) F->standing = true; }
    F->w = clamp01(F->w + (F->standing ? 1.0 : -1.0) * (c.blend > 1e-4 ? dt / c.blend : 1.0));
    auto rest_at = [&](int i, const D3& root, double yaw) {
        const D3 o = qrot(q_yaw(fwd_yaw(yaw)), in.stance[i]);
        return D3{root.x + o.x, root.y + o.y, in.z[i]};
    };
    auto off_of = [](const D3& a, const D3& b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y)); };
    const bool began = in.turning && !F->turning;
    F->turning = in.turning;
    for (int i = 0; i < 2; ++i) {
        Foot& ft = F->f[i];
        if (!ft.have || (!F->standing && F->w <= 0.0)) { ft = Foot{}; ft.have = true; ft.pos = ft.from = in.anim[i].loc; ft.rot = ft.from_rot = in.anim[i].rot; }
        if (began) { ft.from = ft.pos; ft.from_rot = ft.rot; ft.stepping = false; }
    }
    if (F->standing && !in.turning) {
        int pick = -1; double worst = 1.0;
        const bool busy = F->f[0].stepping || F->f[1].stepping;
        for (int i = 0; i < 2; ++i) {
            Foot& ft = F->f[i];
            const D3 rest = rest_at(i, in.root, in.yaw);
            const double off = off_of(rest, ft.pos);
            if (off > c.snap) { ft.pos = rest; ft.rot = in.anim[i].rot; ft.stepping = false; continue; }
            if (!busy && off / c.step_dist > worst) { worst = off / c.step_dist; pick = i; }
        }
        if (pick >= 0) { Foot& ft = F->f[pick]; ft.stepping = true; ft.t = 0.0; ft.from = ft.pos; ft.from_rot = ft.rot; ++F->steps; }
    }
    for (int i = 0; i < 2; ++i) {
        Foot& ft = F->f[i];
        double up = 0.0;
        if (in.turning) {
            const double p = clamp01(in.p[i]);
            ft.pos = ft.from + (rest_at(i, in.root_goal, in.yaw_goal) - ft.from) * p;
            // Round by the turn itself, the rest blended: the short way to a target half a turn off can change sides.
            const DQ end = qnorm(qmul(q_yaw(in.yaw_goal - in.yaw - in.by), in.anim[i].rot));
            ft.rot = qnorm(qmul(q_yaw(in.by * p), qslerp(ft.from_rot, end, p)));
            up = 4.0 * p * (1.0 - p);
        } else if (ft.stepping) {
            ft.t += (c.step_time > 1e-4) ? dt / c.step_time : 1.0;
            const double p = smooth01(ft.t);
            ft.pos = ft.from + (rest_at(i, in.root, in.yaw) - ft.from) * p;
            ft.rot = qslerp(ft.from_rot, in.anim[i].rot, p);
            up = 4.0 * p * (1.0 - p);
            if (ft.t >= 1.0) ft.stepping = false;
        } else if (dt > 0.0) {
            // Standing up or crouching changes how the foot sits (a raised heel), not where it stands.
            ft.rot = qslerp(ft.rot, in.anim[i].rot, 1.0 - std::exp(-dt / 0.12));
        }
        // A step cut short (another turn, a walk) is put down, not dropped.
        const double fall = ft.up - 60.0 * dt;
        ft.up = c.lift * up; if (ft.up < fall) ft.up = fall;
        ft.pos.z = in.z[i] + ft.up;
        out[i].pos = in.anim[i].loc + (ft.pos - in.anim[i].loc) * F->w;
        out[i].rot = qslerp(in.anim[i].rot, ft.rot, F->w);
    }
    *w_out = F->w;
}

}  // namespace halo::tpbody
