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
//   and the two shoulder points the body should meet (where the player's arms start).
struct ChestIn {
    BoneXf root, spine1, spine2, chest;
    D3 sh_l, sh_r;
    D3 tgt_l, tgt_r;
    D3 world_up{0, 0, 1};
    double lean_max_deg = 45.0;   // how far the upper body may tilt from upright toward the target (0 = never)
    double waist_max = 8.0;       // how far the spine's base may move off the pelvis, cm (stretches the waist)
};
// Outputs: world transforms to write, in this order (each one is a child of the one before), plus what it took.
struct ChestOut {
    bool ok = false;
    const char* why = "";
    BoneXf root, spine1, spine2, chest;
    D3 shift;              // everything the fit needed beyond the lean (= waist + pelvis)
    D3 waist, pelvis;      // that shift, split: taken at the spine's base, and by the pelvis with the legs
    double turn_deg = 0;   // how far the chest turned
    double lean_deg = 0;   // how far the upper body tilted from upright
    double width_tp = 0, width_tgt = 0;   // shoulder widths: the body's and the arms'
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

// The upper body (the spine above the pelvis, the chest and its shoulders) is turned about the spine's base so its
// shoulder line runs along the targets' (levelled: the chest does not roll) and the line from its base to the
// shoulder midpoint points at the targets' midpoint -- a lean, capped at lean_max_deg from upright. Then:
//   1. the spine bends to get it there, bone lengths kept: the turn is spread a third / two thirds / all of it over
//      Spine1, Spine2 and the chest, with Spine1 re-aimed until the chest lands where the turned body puts it;
//   2. what that cannot reach (the targets nearer or farther than the torso is long, or past the lean cap) moves the
//      spine's base off the pelvis, up to waist_max (the waist stretches);
//   3. the rest moves the pelvis, and the legs with it.
// So the pelvis and legs stay where the game put them unless the shoulders are out of the torso's reach.
inline ChestOut solve_chest(const ChestIn& in) {
    ChestOut o;
    const D3 s1 = in.spine1.loc;
    const D3 mid_now = (in.sh_l + in.sh_r) * 0.5;
    const D3 mid_tgt = (in.tgt_l + in.tgt_r) * 0.5;
    D3 tgt_right = in.tgt_r - in.tgt_l;
    tgt_right = tgt_right - in.world_up * dot3(tgt_right, in.world_up);
    DQ cur, upright, leaning;
    if (!frame_from(in.sh_r - in.sh_l, mid_now - s1, &cur)) { o.why = "the body's shoulders or spine are degenerate"; return o; }
    if (!frame_from(tgt_right, in.world_up, &upright))      { o.why = "the arms' shoulders are degenerate"; return o; }
    DQ lean = {};
    if (frame_from(tgt_right, mid_tgt - s1, &leaning)) {
        // Both frames share the shoulder line, so this is a pitch about it: forward or back.
        lean = qnorm(qmul(leaning, qconj(upright)));
        const double lmax = in.lean_max_deg > 0.0 ? in.lean_max_deg : 0.0;
        lean = lmax > 0.0 ? q_clamp(lean, lmax) : DQ{};
    }
    const DQ T = qnorm(qmul(qmul(lean, upright), qconj(cur)));   // the whole upper body's turn
    const D3 chest_goal = mid_tgt - qrot(T, mid_now - in.chest.loc);

    // The spine above its base for a base aim A: the rest of the turn (D) is spread a third / two thirds / all.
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
    for (int it = 0; it < 6; ++it) {
        const DQ step = q_between(ch - s1, chest_goal - s1);
        if (qangle_deg(step) < 1e-4) break;
        A = qnorm(qmul(step, A));
        place(A);
    }
    const D3 r = chest_goal - ch;
    const double rl = len3(r);
    const double wmax = in.waist_max > 0.0 ? in.waist_max : 0.0;
    const D3 waist = rl > wmax ? r * (wmax / rl) : r;
    const D3 pelvis = r - waist;

    o.root   = in.root;   o.root.loc   = in.root.loc + pelvis;
    o.spine1 = in.spine1; o.spine1.rot = qnorm(qmul(q1, in.spine1.rot)); o.spine1.loc = s1 + r;
    o.spine2 = in.spine2; o.spine2.rot = qnorm(qmul(q2, in.spine2.rot)); o.spine2.loc = s2 + r;
    o.chest  = in.chest;  o.chest.rot  = qnorm(qmul(T,  in.chest.rot));  o.chest.loc  = ch + r;
    o.shift = r;
    o.waist = waist;
    o.pelvis = pelvis;
    o.turn_deg = qangle_deg(T);
    o.lean_deg = qangle_deg(lean);
    o.width_tp = len3(in.sh_r - in.sh_l);
    o.width_tgt = len3(in.tgt_r - in.tgt_l);
    o.ok = true;
    return o;
}

}  // namespace halo::tpbody
