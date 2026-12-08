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
//   root (pelvis, Root_M) -> spine1 -> spine2 -> chest, the chest's two shoulder joints and its neck;
//   and the two shoulder points the body should meet (where the player's arms start).
struct ChestIn {
    BoneXf root, spine1, spine2, chest;
    D3 sh_l, sh_r, neck;
    D3 tgt_l, tgt_r;
    D3 world_up{0, 0, 1};
};
// Outputs: world transforms to write, in this order (each one is a child of the one before), plus what it took.
struct ChestOut {
    bool ok = false;
    const char* why = "";
    BoneXf root, spine1, spine2, chest;
    D3 shift;              // how far the whole body moved so the shoulders meet the targets
    double turn_deg = 0;   // how far the chest turned
    double width_tp = 0, width_tgt = 0;   // shoulder widths: the body's and the arms'
};

// Turn the chest so its shoulder line runs along the targets' (levelled) and its neck points up, spreading that
// turn over the spine (a third, two thirds, all of it); then move the whole body so the shoulder midpoint lands on
// the targets' midpoint. Bone lengths are kept: only the root moves, the rest rotate.
inline ChestOut solve_chest(const ChestIn& in) {
    ChestOut o;
    DQ cur, tgt;
    D3 tgt_right = in.tgt_r - in.tgt_l;
    tgt_right = tgt_right - in.world_up * dot3(tgt_right, in.world_up);   // level: the chest does not roll
    if (!frame_from(in.sh_r - in.sh_l, in.neck - in.chest.loc, &cur)) { o.why = "the body's shoulders or neck are degenerate"; return o; }
    if (!frame_from(tgt_right, in.world_up, &tgt))                     { o.why = "the arms' shoulders are degenerate"; return o; }
    const DQ R  = qnorm(qmul(tgt, qconj(cur)));
    const DQ q1 = qpart(R, 1.0 / 3.0), q2 = qpart(R, 2.0 / 3.0);

    // The spine, rotated in place about the root (positions follow their parents, lengths kept).
    const D3 s1 = in.spine1.loc;
    const D3 s2 = s1 + qrot(q1, in.spine2.loc - in.spine1.loc);
    const D3 ch = s2 + qrot(q2, in.chest.loc - in.spine2.loc);
    const D3 mid_now = (in.sh_l + in.sh_r) * 0.5;
    const D3 mid_new = ch + qrot(R, mid_now - in.chest.loc);
    const D3 mid_tgt = (in.tgt_l + in.tgt_r) * 0.5;
    const D3 e = mid_tgt - mid_new;

    o.root   = in.root;   o.root.loc   = in.root.loc + e;
    o.spine1 = in.spine1; o.spine1.rot = qnorm(qmul(q1, in.spine1.rot)); o.spine1.loc = s1 + e;
    o.spine2 = in.spine2; o.spine2.rot = qnorm(qmul(q2, in.spine2.rot)); o.spine2.loc = s2 + e;
    o.chest  = in.chest;  o.chest.rot  = qnorm(qmul(R,  in.chest.rot));  o.chest.loc  = ch + e;
    o.shift = e;
    o.turn_deg = qangle_deg(R);
    o.width_tp = len3(in.sh_r - in.sh_l);
    o.width_tgt = len3(in.tgt_r - in.tgt_l);
    o.ok = true;
    return o;
}

}  // namespace halo::tpbody
