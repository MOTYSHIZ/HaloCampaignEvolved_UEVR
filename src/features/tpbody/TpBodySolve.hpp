// The chest solve for tpbody: pure maths, no UEVR, no project headers, so it can be compiled and tested out of tree
// (see the unit test noted in TpBody.cpp). Everything is in UE world space: centimetres, Z up, quaternions (x,y,z,w)
// with UE's multiplication order (a*b applies b first).
#pragma once

#include <cmath>

namespace halo::tpbody {

struct D3 { double x = 0, y = 0, z = 0; };
inline D3 operator+(D3 a, D3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline D3 operator-(D3 a, D3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline D3 operator*(D3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
inline double dot3(D3 a, D3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline D3 cross3(D3 a, D3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline double len3(D3 a) { return std::sqrt(dot3(a, a)); }

struct DQ { double x = 0, y = 0, z = 0, w = 1; };
inline DQ qmul(DQ a, DQ b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
            a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
            a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
inline DQ qconj(DQ q) { return {-q.x, -q.y, -q.z, q.w}; }
inline D3 qrot(DQ q, D3 v) {
    const D3 u{q.x, q.y, q.z};
    const D3 t = cross3(u, v) * 2.0;
    return v + t * q.w + cross3(u, t);
}
inline DQ qnorm(DQ q) {
    const double n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (!(n > 1e-12)) return {};
    return {q.x / n, q.y / n, q.z / n, q.w / n};
}

// The rotation whose columns are the orthonormal axes X, Y, Z.
inline DQ q_from_axes(D3 X, D3 Y, D3 Z) {
    const double m00 = X.x, m10 = X.y, m20 = X.z, m01 = Y.x, m11 = Y.y, m21 = Y.z, m02 = Z.x, m12 = Z.y, m22 = Z.z;
    const double tr = m00 + m11 + m22;
    DQ q;
    if (tr > 0.0) {
        const double s = std::sqrt(tr + 1.0) * 2.0;
        q = {(m21 - m12) / s, (m02 - m20) / s, (m10 - m01) / s, 0.25 * s};
    } else if (m00 > m11 && m00 > m22) {
        const double s = std::sqrt(1.0 + m00 - m11 - m22) * 2.0;
        q = {0.25 * s, (m01 + m10) / s, (m02 + m20) / s, (m21 - m12) / s};
    } else if (m11 > m22) {
        const double s = std::sqrt(1.0 + m11 - m00 - m22) * 2.0;
        q = {(m01 + m10) / s, 0.25 * s, (m12 + m21) / s, (m02 - m20) / s};
    } else {
        const double s = std::sqrt(1.0 + m22 - m00 - m11) * 2.0;
        q = {(m02 + m20) / s, (m12 + m21) / s, 0.25 * s, (m10 - m01) / s};
    }
    return qnorm(q);
}

// An orthonormal frame from a "right" and an "up" direction (up is made perpendicular to right). False when either
// is degenerate or they are nearly parallel.
inline bool frame_from(D3 right, D3 up, DQ* out) {
    const double lr = len3(right);
    if (!(lr > 1e-6)) return false;
    const D3 X = right * (1.0 / lr);
    D3 Z = up - X * dot3(up, X);
    const double lz = len3(Z);
    if (!(lz > 1e-3 * (len3(up) + 1e-9))) return false;
    Z = Z * (1.0 / lz);
    const D3 Y = cross3(Z, X);
    *out = q_from_axes(X, Y, Z);
    return true;
}

// The fraction t of q's rotation, about the same axis (t = 0 identity, 1 = q). Shortest way round.
inline DQ qpart(DQ q, double t) {
    if (q.w < 0.0) q = {-q.x, -q.y, -q.z, -q.w};
    const double w = q.w > 1.0 ? 1.0 : q.w;
    const double s = std::sqrt(1.0 - w * w);
    if (s < 1e-9) return {};
    const double half = std::acos(w) * t;
    const double k = std::sin(half) / s;
    return {q.x * k, q.y * k, q.z * k, std::cos(half)};
}
inline double qangle_deg(DQ q) {
    const double w = std::fabs(q.w) > 1.0 ? 1.0 : std::fabs(q.w);
    return 2.0 * std::acos(w) * 57.29577951308232;
}

struct BoneXf { DQ rot; D3 loc; D3 scale{1, 1, 1}; };

// Inputs, all world space, as the game's own animation left them this frame:
//   root (pelvis, Root_M; the legs hang off it) -> spine1 -> spine2 -> chest, and the chest's two shoulder joints;
//   and the two shoulder points the body should meet (where the player's shoulders are).
struct ChestIn {
    BoneXf root, spine1, spine2, chest;
    D3 sh_l, sh_r;
    D3 tgt_l, tgt_r;
    // The chest's wanted "up". Zero = derive it: the upper body leans from upright toward the targets' midpoint,
    // capped at lean_max_deg. Set = the caller already knows how the chest is tilted (from the head), and the lean
    // cap applies to it instead.
    D3 tgt_up{0, 0, 0};
    D3 world_up{0, 0, 1};
    double lean_max_deg = 45.0;   // how far the upper body may tilt from upright (0 = never)
    double waist_max = 8.0;       // how far the spine's base may move off the pelvis, cm (stretches the waist)
    // How far the spine's base may also rise straight up off the pelvis, cm: a head carried higher than the body's
    // (a tall player, a stand-up) stretches the waist and the chest keeps meeting the arms, instead of the fit
    // fading out. Only what is left after this counts toward the fade. 0 = off.
    double stretch_up = 0.0;
    // How much of the fit to take, against the game's animation: 0 = the animation alone, 1 = the fit alone.
    double weight_rot = 1.0;      // the chest's turn
    double weight_pos = 1.0;      // the chest's move (bend, waist, pelvis)
    double turn_max_deg = 90.0;   // the most the chest may turn away from the animation's chest (180 or more = no limit)
    // The fit fades out, rather than switching off, as it needs to move the chest farther than fade_from cm:
    // all of it up to fade_from, none of it from fade_to.
    double fade_from = 40.0, fade_to = 60.0;
    // Keep each capped rotation (the turn, the lean) on the side it was on last frame. A rotation past the cap is
    // cut back toward the animation along its shortest arc; when the wanted rotation swings through half a turn the
    // shortest arc changes sides and the capped result jumps from one side of the cap to the other in one frame.
    // With this set, the cut keeps to the side nearer last frame's (needs the caller's ChestState).
    bool keep_side = false;
};
// Outputs: world transforms to write, in this order (each one is a child of the one before), plus what it took.
struct ChestOut {
    bool ok = false;
    const char* why = "";
    BoneXf root, spine1, spine2, chest;
    D3 shift;              // everything the fit needed beyond the turn and bend (= waist + pelvis), after weights
    D3 waist, pelvis;      // that shift, split: taken at the spine's base, and by the pelvis with the legs
    D3 fold;               // the push the fold limit asked for, the other way (up along the spine), cm
    double stretch = 0;    // the part of the waist taken straight up past waist_max (stretch_up), cm
    double turn_deg = 0;   // how far the chest turned (after the cap and weights)
    double turn_want_deg = 0;   // ...and how far the full fit wanted it to turn
    double lean_deg = 0;   // how far the upper body tilted from upright
    double reach = 0;      // how far the full fit had to move the spine's base and pelvis, cm (what the fade reads)
    double fade = 1;       // the fade's weight this frame (before smoothing)
    double fade_s = 1;     // ...and after smoothing (what was applied)
    double lean_want_deg = 0;   // how far the fit wanted the upper body to tilt, before the lean cap
    bool turn_long = false, lean_long = false;   // keep_side kept the cap on the long side this frame
    double width_tp = 0, width_tgt = 0;   // shoulder widths: the body's and the arms'
};

// Kept from frame to frame by the caller, for the smoothing.
struct ChestState {
    bool have = false;
    DQ turn;           // the smoothed turn
    double fade = 0;   // the smoothed fade weight
    bool have_r = false;
    D3 r;              // the smoothed move past the bend that the pelvis takes its share of, a world-space delta
    bool have_cap = false;
    DQ cap_turn, cap_lean;   // last frame's capped turn and lean (keep_side)
};

// The rotation taking direction a to direction b, the short way.
inline DQ q_between(D3 a, D3 b) {
    const double la = len3(a), lb = len3(b);
    if (!(la > 1e-9) || !(lb > 1e-9)) return {};
    a = a * (1.0 / la); b = b * (1.0 / lb);
    const double d = dot3(a, b);
    if (d > 1.0 - 1e-12) return {};
    if (d < -1.0 + 1e-9) {   // opposite: any perpendicular axis
        D3 ax = cross3(a, D3{1, 0, 0});
        if (len3(ax) < 1e-6) ax = cross3(a, D3{0, 1, 0});
        ax = ax * (1.0 / len3(ax));
        return {ax.x, ax.y, ax.z, 0.0};
    }
    const D3 c = cross3(a, b);
    return qnorm(DQ{c.x, c.y, c.z, 1.0 + d});
}
inline DQ q_clamp(DQ q, double max_deg) {
    const double a = qangle_deg(q);
    return (a > max_deg && a > 1e-9) ? qpart(q, max_deg / a) : q;
}
// q_clamp, but on whichever side of the cap is nearer `ref` (last frame's capped result): past the cap the short way
// and the long way round end on opposite sides, and the short way flips sides as q passes half a turn.
inline DQ q_clamp_near(DQ q, double max_deg, const DQ* ref, bool* long_side) {
    const DQ a = q_clamp(q, max_deg);
    if (long_side != nullptr) *long_side = false;
    if (ref == nullptr || !(qangle_deg(q) > max_deg)) return a;
    if (q.w < 0.0) q = {-q.x, -q.y, -q.z, -q.w};
    const double w = q.w > 1.0 ? 1.0 : q.w;
    const double s = std::sqrt(1.0 - w * w);
    if (s < 1e-9) return a;
    const double half = max_deg * 0.008726646259971648;   // half the cap, radians
    const double k = -std::sin(half) / s;                   // the same axis, turned the other way
    const DQ b{q.x * k, q.y * k, q.z * k, std::cos(half)};
    if (qangle_deg(qmul(b, qconj(*ref))) < qangle_deg(qmul(a, qconj(*ref)))) {
        if (long_side != nullptr) *long_side = true;
        return b;
    }
    return a;
}
// From a toward b by t (0 = a, 1 = b), the short way.
inline DQ qslerp(DQ a, DQ b, double t) {
    return qnorm(qmul(qpart(qnorm(qmul(b, qconj(a))), t), a));
}
inline double clamp01(double v) { return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v); }

// The upper body's wanted turn T (from the animation's chest to the fitted chest) and where it puts the chest.
// The shoulder line runs along the targets' (levelled: the chest does not roll); "up" is the caller's tgt_up, or
// the line from the spine's base toward the targets' midpoint (a lean), capped at lean_max_deg from upright.
struct ChestFit { bool ok = false; const char* why = ""; DQ T; DQ lean; double lean_deg = 0, lean_want_deg = 0; bool lean_long = false; };
inline ChestFit fit_chest(const ChestIn& in, const DQ* lean_ref = nullptr) {
    ChestFit f;
    const D3 s1 = in.spine1.loc;
    const D3 mid_now = (in.sh_l + in.sh_r) * 0.5;
    const D3 mid_tgt = (in.tgt_l + in.tgt_r) * 0.5;
    D3 tgt_right = in.tgt_r - in.tgt_l;
    tgt_right = tgt_right - in.world_up * dot3(tgt_right, in.world_up);
    DQ cur, upright, tilted;
    if (!frame_from(in.sh_r - in.sh_l, mid_now - s1, &cur)) { f.why = "the body's shoulders or spine are degenerate"; return f; }
    if (!frame_from(tgt_right, in.world_up, &upright))      { f.why = "the target shoulders are degenerate"; return f; }
    DQ lean = {};
    const bool given = len3(in.tgt_up) > 1e-6;
    if (frame_from(tgt_right, given ? in.tgt_up : mid_tgt - s1, &tilted)) {
        // Both frames share the shoulder line, so this is a pitch about it: forward or back.
        lean = qnorm(qmul(tilted, qconj(upright)));
        const double lmax = in.lean_max_deg > 0.0 ? in.lean_max_deg : 0.0;
        f.lean_want_deg = qangle_deg(lean);
        lean = lmax > 0.0 ? q_clamp_near(lean, lmax, lean_ref, &f.lean_long) : DQ{};
    }
    f.T = qnorm(qmul(qmul(lean, upright), qconj(cur)));
    f.lean_deg = qangle_deg(lean);
    f.lean = lean;
    f.ok = true;
    return f;
}

// The spine bent to carry the chest, turned by T, to chest_goal, bone lengths kept: the turn is spread a third /
// two thirds / all of it over Spine1, Spine2 and the chest, with Spine1 re-aimed until the chest lands on the goal.
// What the bend cannot reach moves the spine's base off the pelvis, up to waist_max, and the rest moves the pelvis
// (and the legs with it).
// THE FOLD NEVER FLIPS: with the goal close over the spine's base (the hips tucked up in the air before a landing) its
// direction from there swings wildly, and the bend with it, from one fold to another in a frame. So the bend aims no
// lower than kFoldMin of the spine's length along the turned spine, and the bones turn at most kFoldMax away from T:
// the hips are pushed down instead.
// r_legs: the (smoothed) move the pelvis takes its share of. The chest is on the goal either way, and the waist takes
// the difference.
constexpr double kFoldMin = 0.5;      // of the spine's length
constexpr double kFoldMax = 120.0;    // degrees
inline void bend_spine(const ChestIn& in, DQ T, D3 chest_goal, ChestOut* o, const D3* r_legs = nullptr) {
    const D3 s1 = in.spine1.loc;
    D3 s2, ch;
    DQ q1, q2;
    auto place = [&](DQ A) {
        const DQ D = qnorm(qmul(T, qconj(A)));
        q1 = qnorm(qmul(qpart(D, 1.0 / 3.0), A));
        q2 = qnorm(qmul(qpart(D, 2.0 / 3.0), A));
        s2 = s1 + qrot(q1, in.spine2.loc - in.spine1.loc);
        ch = s2 + qrot(q2, in.chest.loc - in.spine2.loc);
    };
    DQ A = T;   // start from the rigid turn: exact when the turn is the same for every bone
    place(A);
    D3 aim = chest_goal - s1;
    o->fold = {};
    const double len = len3(ch - s1);
    if (len > 1e-6) {
        const D3 along = (ch - s1) * (1.0 / len);
        const double a = dot3(aim, along);
        if (a < len * kFoldMin) { o->fold = along * (len * kFoldMin - a); aim = aim + o->fold; }
    }
    for (int it = 0; it < 6; ++it) {
        const DQ step = q_between(ch - s1, aim);
        if (qangle_deg(step) < 1e-4) break;
        A = qnorm(qmul(q_clamp(qnorm(qmul(qmul(step, A), qconj(T))), kFoldMax), T));
        place(A);
    }
    const D3 r_fit = chest_goal - ch;
    const D3 r = r_legs != nullptr ? *r_legs : r_fit;
    // Straight up, the waist stretches first (stretch_up); the rest of the move takes the ordinary waist cap.
    const double up = dot3(r, in.world_up);
    const double up_take = (in.stretch_up > 0.0 && up > 0.0) ? (up < in.stretch_up ? up : in.stretch_up) : 0.0;
    const D3 r_rest = r - in.world_up * up_take;
    const double rl = len3(r_rest);
    const double wmax = in.waist_max > 0.0 ? in.waist_max : 0.0;
    const D3 waist_rest = rl > wmax ? r_rest * (wmax / rl) : r_rest;
    const D3 pelvis = r_rest - waist_rest;
    const D3 waist = r_fit - pelvis;
    o->root   = in.root;   o->root.loc   = in.root.loc + pelvis;
    o->spine1 = in.spine1; o->spine1.rot = qnorm(qmul(q1, in.spine1.rot)); o->spine1.loc = s1 + r_fit;
    o->spine2 = in.spine2; o->spine2.rot = qnorm(qmul(q2, in.spine2.rot)); o->spine2.loc = s2 + r_fit;
    o->chest  = in.chest;  o->chest.rot  = qnorm(qmul(T,  in.chest.rot));  o->chest.loc  = ch + r_fit;
    o->shift = r_fit;
    o->waist = waist;
    o->pelvis = pelvis;
    o->stretch = up_take;
}

// The whole solve. `st` carries the smoothing between frames (nullptr = none); dt is the frame time in seconds and
// tau_turn / tau_fade the smoothing time constants (0 = none).
//   1. fit: the turn T the chest wants, capped at turn_max_deg from the animation's chest;
//   2. measure: how far the full fit must move the spine's base and pelvis past the bend (reach) -> the fade weight, smoothed so the fit never
//      pops on or off;
//   3. weights: the turn is taken weight_rot x fade of the way, the move weight_pos x fade of the way, and the
//      turn is smoothed;
//   4. bend the spine (and, past the bend, the waist and the pelvis) to put the chest there.
inline ChestOut solve_chest(const ChestIn& in, ChestState* st = nullptr, double dt = 0.0, double tau_turn = 0.0,
                            double tau_fade = 0.0, double tau_move = 0.0) {
    ChestOut o;
    const bool keep = in.keep_side && st != nullptr && st->have_cap;
    const ChestFit f = fit_chest(in, keep ? &st->cap_lean : nullptr);
    if (!f.ok) { o.why = f.why; if (st) { st->have = false; st->have_cap = false; } return o; }
    o.turn_want_deg = qangle_deg(f.T);
    o.lean_want_deg = f.lean_want_deg;
    o.lean_long = f.lean_long;
    const DQ Tcap = q_clamp_near(f.T, in.turn_max_deg > 0.0 ? in.turn_max_deg : 0.0, keep ? &st->cap_turn : nullptr, &o.turn_long);
    if (st != nullptr) { st->have_cap = true; st->cap_turn = Tcap; st->cap_lean = f.lean; }
    const D3 mid_now = (in.sh_l + in.sh_r) * 0.5;
    const D3 mid_tgt = (in.tgt_l + in.tgt_r) * 0.5;
    const D3 goal_full = mid_tgt - qrot(Tcap, mid_now - in.chest.loc);

    // The full fit, to measure what it takes.
    ChestOut full;
    bend_spine(in, Tcap, goal_full, &full);
    // What the bend and the stretch cannot cover: the waist and pelvis would take it.
    // The push down for tucked-up hips is wanted, not out of reach: up to kFoldFree of it does not count.
    constexpr double kFoldFree = 40.0;
    const double fl = len3(full.fold);
    o.reach = len3(full.shift - in.world_up * full.stretch + full.fold * (fl > kFoldFree ? kFoldFree / fl : 1.0));
    if (!std::isfinite(o.reach)) { o.why = "the pose is not finite"; if (st) st->have = false; return o; }
    double fade = 1.0;
    if (in.fade_to > in.fade_from) fade = clamp01((in.fade_to - o.reach) / (in.fade_to - in.fade_from));
    else if (o.reach > in.fade_from) fade = 0.0;
    o.fade = fade;

    auto alpha = [&](double tau) { return (tau > 0.0 && dt > 0.0) ? 1.0 - std::exp(-dt / tau) : 1.0; };
    double fade_s = fade;
    DQ Tw = qpart(Tcap, clamp01(in.weight_rot));
    if (st != nullptr) {
        if (!st->have) { st->have = true; st->fade = fade; st->turn = Tw; }
        // Fully out of reach (a respawn, a teleport): gone at once, never carried there by the smoothing; inside
        // the fade band it eases both ways.
        if (fade <= 0.0) st->fade = 0.0;
        else st->fade += (fade - st->fade) * alpha(tau_fade);
        st->turn = qslerp(st->turn, Tw, alpha(tau_turn));
        fade_s = st->fade;
        Tw = st->turn;
    }
    const DQ Tf = qpart(Tw, fade_s);
    // Where the chest goes: the animation's chest, carried toward the fitted place by the position weight.
    const D3 goal_turned = mid_tgt - qrot(Tf, mid_now - in.chest.loc);   // the fitted place for this turn
    const double wp = clamp01(in.weight_pos) * fade_s;
    // With no move weight, the chest still turns about its own place (the turn alone, no bend).
    D3 goal = in.chest.loc + (goal_turned - in.chest.loc) * wp;
    // Belt and braces: the chest never moves farther than the fade's far edge plus what bending reaches.
    const double lim = (in.fade_to > in.fade_from ? in.fade_to : in.fade_from) + len3(mid_now - in.spine1.loc)
                       + (in.stretch_up > 0.0 ? in.stretch_up : 0.0);
    const double gl = len3(goal - in.chest.loc);
    if (gl > lim && gl > 1e-9) goal = in.chest.loc + (goal - in.chest.loc) * (lim / gl);
    bend_spine(in, Tf, goal, &o);
    if (st != nullptr && tau_move > 0.0) {
        // The pelvis's move is smoothed (the legs ride it: unsmoothed, head jitter and the fit crossing the waist cap
        // make them snap); a fade to zero drops it at once like the fade itself. Only the pelvis's: a chest that waits for
        // it is late whenever the animation moves the hips fast, and a landing threw it up into the eyes for a frame.
        // The pelvis trails by at most kLegsLag, so the hips never ride up into the chest.
        constexpr double kLegsLag = 8.0;   // cm
        const D3 r_raw = o.shift;
        const bool r_ok = std::isfinite(st->r.x) && std::isfinite(st->r.y) && std::isfinite(st->r.z);
        if (!st->have_r || fade_s <= 0.0 || !r_ok) { st->have_r = true; st->r = r_raw; }
        else st->r = st->r + (r_raw - st->r) * alpha(tau_move);
        const D3 late = r_raw - st->r;
        const double ll = len3(late);
        if (ll > kLegsLag) st->r = r_raw - late * (kLegsLag / ll);
        bend_spine(in, Tf, goal, &o, &st->r);
    }
    o.turn_deg = qangle_deg(Tf);
    o.fade_s = fade_s;
    o.lean_deg = f.lean_deg;
    o.width_tp = len3(in.sh_r - in.sh_l);
    o.width_tgt = len3(in.tgt_r - in.tgt_l);
    o.ok = true;
    return o;
}

// The neck of the head's shadow: a shape stretched from `top` (inside the helmet) to `collar` (the chest's neck joint),
// running past each by over_top / over_collar, at most max_len between them. `left` and `down` are the head's: its left
// keeps the shape's X, its down stands in when the two points meet. X, Y, Z = left, along the neck, forward.
struct NeckSpan { D3 mid, x, y, z; double half = 0; };
inline NeckSpan neck_span(D3 top, D3 collar, D3 left, D3 down, double over_top, double over_collar, double max_len) {
    NeckSpan n;
    D3 d = collar - top;
    double l = len3(d);
    if (!std::isfinite(l) || l < 1.0) { d = down; l = 0.0; }
    else { d = d * (1.0 / l); if (l > max_len) l = max_len; }
    D3 x = left - d * dot3(left, d);
    if (len3(x) < 1e-3) { const D3 f = cross3(left, down); x = f - d * dot3(f, d); }
    n.y = d;
    n.x = x * (1.0 / len3(x));
    n.z = cross3(n.x, n.y);
    n.half = (l + over_top + over_collar) * 0.5;
    n.mid = top + d * (n.half - over_top);
    return n;
}

// ---- The body's facing (the whole shown body, legs included, turned about the vertical: render only).
inline double wrap_pi(double a) {
    while (a >  3.14159265358979) a -= 6.28318530717959;
    while (a < -3.14159265358979) a += 6.28318530717959;
    return a;
}
// The yaw (about Z, radians) of a direction's level part; false when it has none.
inline bool yaw_of(D3 v, double* out) {
    if (!(v.x * v.x + v.y * v.y > 1e-8)) return false;
    *out = std::atan2(v.y, v.x);
    return true;
}
inline DQ q_yaw(double rad) { return {0.0, 0.0, std::sin(rad * 0.5), std::cos(rad * 0.5)}; }

// A torso leash: the body's yaw follows the head's. Inside +-dead it stays put while you stand still (a glance
// turns the chest, not the legs); past it, it is dragged along at the edge; while you move (speed above move_min,
// cm/s) it eases onto the head with time constant catch_s (0 = at once). All yaws in radians.
struct Leash { bool have = false; double yaw = 0.0; };
inline double leash_step(Leash* l, double head_yaw, double dt, double dead, double catch_s, bool moving) {
    if (!l->have) { l->have = true; l->yaw = head_yaw; return l->yaw; }
    double d = wrap_pi(head_yaw - l->yaw);
    if (moving) {
        // No time passed = no easing (a zero-length frame must not snap the body onto the head).
        const double k = catch_s > 1e-4 ? (dt > 0.0 ? 1.0 - std::exp(-dt / catch_s) : 0.0) : 1.0;
        l->yaw = wrap_pi(l->yaw + d * k);
        d = wrap_pi(head_yaw - l->yaw);
    }
    if (d >  dead) l->yaw = wrap_pi(head_yaw - dead);
    if (d < -dead) l->yaw = wrap_pi(head_yaw + dead);
    return l->yaw;
}
// Turn a bone's world transform by q about the vertical line through pivot.
inline BoneXf turn_about(const BoneXf& b, DQ q, D3 pivot) {
    BoneXf o = b;
    o.rot = qnorm(qmul(q, b.rot));
    o.loc = pivot + qrot(q, b.loc - pivot);
    return o;
}

// The upper body put onto another pelvis: the spine's base turned about the vertical by `hip` (how far that pelvis is
// turned from this one), the chest and shoulders by `chest`, the spine between them by a third and two thirds of the way.
// Bone lengths kept. Radians.
inline void spine_onto(ChestIn* in, const BoneXf& root, double hip, double chest) {
    const DQ q0 = q_yaw(hip), q1 = q_yaw(hip + (chest - hip) / 3.0), q2 = q_yaw(hip + (chest - hip) * 2.0 / 3.0), qc = q_yaw(chest);
    const D3 r = in->root.loc, s1 = in->spine1.loc, s2 = in->spine2.loc, ch = in->chest.loc;
    in->root = root;
    in->spine1.loc = root.loc + qrot(q0, s1 - r);
    in->spine2.loc = in->spine1.loc + qrot(q1, s2 - s1);
    in->chest.loc = in->spine2.loc + qrot(q2, ch - s2);
    in->sh_l = in->chest.loc + qrot(qc, in->sh_l - ch);
    in->sh_r = in->chest.loc + qrot(qc, in->sh_r - ch);
    in->spine1.rot = qnorm(qmul(q1, in->spine1.rot));
    in->spine2.rot = qnorm(qmul(q2, in->spine2.rot));
    in->chest.rot = qnorm(qmul(qc, in->chest.rot));
}

}  // namespace halo::tpbody
