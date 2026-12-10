// Legs from the game's own third-person walk clips (tpbodyclips, DEV ONLY). Pure: no engine, no game state.
//
// The game walks its biped's legs the way the AIM faces. Here the walk is chosen instead by the body's velocity in the
// body's own head-leashed frame: the four cardinal clips blended by direction, slow and fast blended by speed, one
// shared phase advanced by distance so the feet stay planted at any pace. The clips are the game's data: they come from
// a file made from the player's own install (Tools\handrec\tplegs_export.py, private), never from this repository.
// Standing, the game's idle plays by time and the game's turn-in-place clip turns the legs toward the head.
// File: "TPLG", u32 version (1 or 2), u32 bone count; per bone u8 name length, i32 parent (-1 = Pedestal, else an
// earlier bone), name; u32 clip count; per clip u8 name length, name, u32 frames, f32 cycle cm, f32 rate, i32
// left-plant frame, [v2: u8 kind: 0 walk cycle, 1 loop, 2 one-shot], then frames x bones x (quat x y z w, loc x y z),
// UE local space, cm; [v2: then frames x the Pedestal relative to its first frame, same layout].
// Units: cm, seconds, radians unless named _deg.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include "TpBodySolve.hpp"

namespace halo::tpbody {

struct ClipSet {
    enum Kind { kCycle = 0, kLoop = 1, kOneShot = 2 };
    struct Clip {
        std::string name; int frames = 0; double cycle = 0.0; double speed = 0.0; int plant = 0; double rate = 30.0;
        int kind = kCycle;
        std::vector<float> xf;
        std::vector<float> ped;        // v2: the Pedestal per frame, relative to frame 0 (empty in v1)
        std::vector<double> yaw_at;    // v2: the Pedestal's turn about Z per frame, radians, unwrapped (empty in v1)
    };
    std::vector<std::string> bones;
    std::vector<int> parent;
    std::vector<Clip> clips;
    // The cardinal set, by name; -1 = absent.
    int front_slow = -1, front_fast = -1, back_slow = -1, back = -1, left = -1, right = -1;
    // Standing (v2): the idle loop and the two turns in place; -1 = absent.
    int idle = -1, turn_l = -1, turn_r = -1;
    int nb() const { return (int)bones.size(); }
};

inline bool clips_parse(const uint8_t* p, size_t n, ClipSet* cs, std::string* why) {
    size_t at = 0;
    auto need = [&](size_t k) { return at + k <= n; };
    auto u8 = [&]() { return p[at++]; };
    auto u32 = [&]() { uint32_t v; std::memcpy(&v, p + at, 4); at += 4; return v; };
    auto i32 = [&]() { int32_t v; std::memcpy(&v, p + at, 4); at += 4; return v; };
    auto f32 = [&]() { float v; std::memcpy(&v, p + at, 4); at += 4; return v; };
    auto str = [&](size_t k, std::string* s) { if (!need(k)) return false; s->assign((const char*)p + at, k); at += k; return true; };
    *cs = ClipSet{};
    if (!need(12) || std::memcmp(p, "TPLG", 4) != 0) { *why = "not a TPLG file"; return false; }
    at = 4;
    const uint32_t ver = u32();
    if (ver != 1 && ver != 2) { *why = "version is not 1 or 2"; return false; }
    const uint32_t nb = u32();
    if (nb == 0 || nb > 64) { *why = "bone count out of range"; return false; }
    for (uint32_t i = 0; i < nb; ++i) {
        if (!need(5)) { *why = "truncated in the bones"; return false; }
        const size_t k = u8(); const int par = i32();
        std::string s; if (!str(k, &s)) { *why = "truncated in the bones"; return false; }
        if (par < -1 || par >= (int)i) { *why = "a bone's parent is not an earlier bone"; return false; }
        cs->bones.push_back(s); cs->parent.push_back(par);
    }
    if (!need(4)) { *why = "truncated before the clips"; return false; }
    const uint32_t nc = u32();
    if (nc == 0 || nc > 64) { *why = "clip count out of range"; return false; }
    for (uint32_t c = 0; c < nc; ++c) {
        ClipSet::Clip cl;
        if (!need(1)) { *why = "truncated in the clips"; return false; }
        if (!str(u8(), &cl.name) || !need(16)) { *why = "truncated in the clips"; return false; }
        cl.frames = (int)u32(); cl.cycle = f32(); const double rate = f32(); cl.plant = i32();
        if (ver >= 2) { if (!need(1)) { *why = "truncated in the clips"; return false; } cl.kind = u8(); }
        if (cl.kind < ClipSet::kCycle || cl.kind > ClipSet::kOneShot || cl.frames < 2 || cl.frames > 1000
            || (cl.kind == ClipSet::kCycle && !(cl.cycle > 1.0)) || !(rate > 1.0) || cl.plant < 0 || cl.plant >= cl.frames) {
            *why = "a clip's header is out of range"; return false;
        }
        cl.rate = rate;
        cl.speed = cl.cycle * rate / cl.frames;
        const size_t nf = (size_t)cl.frames * nb * 7;
        if (!need(nf * 4)) { *why = "truncated in a clip's frames"; return false; }
        cl.xf.resize(nf);
        std::memcpy(cl.xf.data(), p + at, nf * 4); at += nf * 4;
        for (float v : cl.xf) if (!std::isfinite(v)) { *why = "a clip holds a non-finite value"; return false; }
        if (ver >= 2) {
            const size_t np = (size_t)cl.frames * 7;
            if (!need(np * 4)) { *why = "truncated in a clip's Pedestal"; return false; }
            cl.ped.resize(np);
            std::memcpy(cl.ped.data(), p + at, np * 4); at += np * 4;
            for (float v : cl.ped) if (!std::isfinite(v)) { *why = "a clip's Pedestal holds a non-finite value"; return false; }
            // The turn so far at each frame: the yaw of the Pedestal's +X, unwrapped frame to frame.
            cl.yaw_at.resize((size_t)cl.frames);
            double prev = 0.0, acc = 0.0;
            for (int f = 0; f < cl.frames; ++f) {
                const float* x = &cl.ped[(size_t)f * 7];
                const D3 ax = qrot(qnorm(DQ{x[0], x[1], x[2], x[3]}), D3{1.0, 0.0, 0.0});
                const double y = std::atan2(ax.y, ax.x);
                if (f > 0) acc += wrap_pi(y - prev);
                prev = y;
                cl.yaw_at[(size_t)f] = acc;
            }
        }
        cs->clips.push_back(std::move(cl));
    }
    for (int i = 0; i < (int)cs->clips.size(); ++i) {
        const std::string& m = cs->clips[i].name;
        auto is = [&](const char* tail) { return m.size() >= std::strlen(tail) && m.compare(m.size() - std::strlen(tail), std::string::npos, tail) == 0; };
        if (is(":move_front_slow")) cs->front_slow = i;
        else if (is(":move_front_fast")) cs->front_fast = i;
        else if (is(":move_back_slow")) cs->back_slow = i;
        else if (is(":move_back")) cs->back = i;
        else if (is(":move_left")) cs->left = i;
        else if (is(":move_right")) cs->right = i;
        else if (is(":idle") && cs->clips[i].kind == ClipSet::kLoop) cs->idle = i;
        else if (is(":turn_left") && cs->clips[i].kind == ClipSet::kOneShot) cs->turn_l = i;
        else if (is(":turn_right") && cs->clips[i].kind == ClipSet::kOneShot) cs->turn_r = i;
    }
    if (cs->bones.empty() || cs->bones[0] != "Root_M" || cs->parent[0] != -1) { *why = "the first bone is not Root_M on the Pedestal"; return false; }
    if (cs->front_slow < 0 && cs->front_fast < 0) { *why = "no forward clip"; return false; }
    return true;
}

// The clip weights for a velocity in the body's frame (forward, left; cm/s). Direction blends the two neighbouring
// cardinal clips by angle; slow and fast blend by speed between the two clips' own speeds. Missing clips hand their
// share to a neighbour that exists. Returns the blended cycle length (cm), 0 when no clip applies.
inline double clips_pick(const ClipSet& cs, double v_fwd, double v_left, std::vector<double>* w) {
    w->assign(cs.clips.size(), 0.0);
    const double sp = std::sqrt(v_fwd * v_fwd + v_left * v_left);
    const double th = std::atan2(v_left, v_fwd);
    const double q = 1.5707963267948966;
    auto pair = [&](int slow, int fast, double share) {
        if (share <= 0.0) return;
        if (slow < 0 && fast < 0) return;
        if (slow < 0) { (*w)[fast] += share; return; }
        if (fast < 0) { (*w)[slow] += share; return; }
        const double a = cs.clips[slow].speed, b = cs.clips[fast].speed;
        const double t = b > a ? clamp01((sp - a) / (b - a)) : 0.0;
        (*w)[slow] += share * (1.0 - t); (*w)[fast] += share * t;
    };
    auto one = [&](int c, double share, int fs, int ff) { if (c >= 0) (*w)[c] += share; else pair(fs, ff, share); };
    double front = 0, side = 0, back = 0; int side_clip = -1;
    if (th >= 0.0 && th <= q)        { side = th / q;            front = 1.0 - side; side_clip = cs.left; }
    else if (th > q)                 { back = (th - q) / q;       side = 1.0 - back; side_clip = cs.left; }
    else if (th < 0.0 && th >= -q)   { side = -th / q;           front = 1.0 - side; side_clip = cs.right; }
    else                             { back = (-th - q) / q;      side = 1.0 - back; side_clip = cs.right; }
    pair(cs.front_slow, cs.front_fast, front);
    if (cs.back_slow >= 0 || cs.back >= 0) pair(cs.back_slow, cs.back, back); else pair(cs.front_slow, cs.front_fast, back);
    one(side_clip, side, cs.front_slow, cs.front_fast);
    double tot = 0.0, cyc = 0.0;
    for (size_t i = 0; i < w->size(); ++i) { tot += (*w)[i]; cyc += (*w)[i] * cs.clips[i].cycle; }
    if (!(tot > 1e-6)) return 0.0;
    for (double& x : *w) x /= tot;
    return cyc / tot;
}

struct ClipLocal { DQ rot; D3 loc; };

// Every bone's local transform at phase (0..1, 0 = the left foot's plant) under the weights; out holds nb() entries.
inline bool clips_sample(const ClipSet& cs, const std::vector<double>& w, double phase, ClipLocal* out) {
    const int nb = cs.nb();
    std::vector<double> acc((size_t)nb * 7, 0.0);
    double tot = 0.0;
    bool first = true;
    std::vector<DQ> ref((size_t)nb);
    for (size_t c = 0; c < cs.clips.size() && c < w.size(); ++c) {
        if (!(w[c] > 1e-4) || cs.clips[c].kind != ClipSet::kCycle) continue;
        const ClipSet::Clip& cl = cs.clips[c];
        double fp = phase * cl.frames + cl.plant;
        fp = std::fmod(fp, (double)cl.frames); if (fp < 0) fp += cl.frames;
        const int f0 = (int)fp % cl.frames, f1 = (f0 + 1) % cl.frames;
        const double a = fp - std::floor(fp);
        for (int b = 0; b < nb; ++b) {
            const float* x0 = &cl.xf[((size_t)f0 * nb + b) * 7];
            const float* x1 = &cl.xf[((size_t)f1 * nb + b) * 7];
            DQ q0{x0[0], x0[1], x0[2], x0[3]}, q1{x1[0], x1[1], x1[2], x1[3]};
            if (q0.x * q1.x + q0.y * q1.y + q0.z * q1.z + q0.w * q1.w < 0.0) q1 = DQ{-q1.x, -q1.y, -q1.z, -q1.w};
            DQ q = qnorm(DQ{q0.x + (q1.x - q0.x) * a, q0.y + (q1.y - q0.y) * a, q0.z + (q1.z - q0.z) * a, q0.w + (q1.w - q0.w) * a});
            if (first) ref[b] = q;
            else if (q.x * ref[b].x + q.y * ref[b].y + q.z * ref[b].z + q.w * ref[b].w < 0.0) q = DQ{-q.x, -q.y, -q.z, -q.w};
            double* o = &acc[(size_t)b * 7];
            o[0] += w[c] * q.x; o[1] += w[c] * q.y; o[2] += w[c] * q.z; o[3] += w[c] * q.w;
            for (int k = 0; k < 3; ++k) o[4 + k] += w[c] * (x0[4 + k] + (x1[4 + k] - x0[4 + k]) * a);
        }
        tot += w[c]; first = false;
    }
    if (!(tot > 1e-6)) return false;
    for (int b = 0; b < nb; ++b) {
        const double* o = &acc[(size_t)b * 7];
        out[b].rot = qnorm(DQ{o[0], o[1], o[2], o[3]});
        out[b].loc = D3{o[4] / tot, o[5] / tot, o[6] / tot};
    }
    return true;
}

// One clip at a frame position fp (frames, fractional): a loop wraps, a one-shot holds its ends. out holds nb()
// entries; ped (optional) gets the Pedestal relative to the clip's first frame (identity in a v1 file).
inline bool clip_sample_at(const ClipSet& cs, int c, double fp, ClipLocal* out, ClipLocal* ped = nullptr) {
    if (c < 0 || c >= (int)cs.clips.size()) return false;
    const ClipSet::Clip& cl = cs.clips[(size_t)c];
    const int n = cl.frames, nb = cs.nb();
    int f0, f1; double a;
    if (cl.kind == ClipSet::kOneShot) {
        if (!(fp > 0.0)) fp = 0.0;
        if (fp > n - 1) fp = n - 1;
        f0 = (int)fp; f1 = f0 + 1 < n ? f0 + 1 : f0; a = fp - f0;
    } else {
        fp = std::fmod(fp, (double)n); if (fp < 0) fp += n;
        f0 = (int)fp % n; f1 = (f0 + 1) % n; a = fp - std::floor(fp);
    }
    auto lerp7 = [&](const float* x0, const float* x1, ClipLocal* o) {
        DQ q0{x0[0], x0[1], x0[2], x0[3]}, q1{x1[0], x1[1], x1[2], x1[3]};
        if (q0.x * q1.x + q0.y * q1.y + q0.z * q1.z + q0.w * q1.w < 0.0) q1 = DQ{-q1.x, -q1.y, -q1.z, -q1.w};
        o->rot = qnorm(DQ{q0.x + (q1.x - q0.x) * a, q0.y + (q1.y - q0.y) * a, q0.z + (q1.z - q0.z) * a, q0.w + (q1.w - q0.w) * a});
        o->loc = D3{x0[4] + (x1[4] - x0[4]) * a, x0[5] + (x1[5] - x0[5]) * a, x0[6] + (x1[6] - x0[6]) * a};
    };
    for (int b = 0; b < nb; ++b) lerp7(&cl.xf[((size_t)f0 * nb + b) * 7], &cl.xf[((size_t)f1 * nb + b) * 7], &out[b]);
    if (ped != nullptr) {
        if (cl.ped.empty()) *ped = ClipLocal{};
        else lerp7(&cl.ped[(size_t)f0 * 7], &cl.ped[(size_t)f1 * 7], ped);
    }
    return true;
}
// A one-shot's turn so far at frame position fp (radians; 0 without a Pedestal track).
inline double clip_yaw_at(const ClipSet& cs, int c, double fp) {
    if (c < 0 || c >= (int)cs.clips.size()) return 0.0;
    const ClipSet::Clip& cl = cs.clips[(size_t)c];
    if (cl.yaw_at.empty()) return 0.0;
    const int n = cl.frames;
    if (!(fp > 0.0)) fp = 0.0;
    if (fp > n - 1) fp = n - 1;
    const int f0 = (int)fp, f1 = f0 + 1 < n ? f0 + 1 : f0;
    const double a = fp - f0;
    return cl.yaw_at[(size_t)f0] + (cl.yaw_at[(size_t)f1] - cl.yaw_at[(size_t)f0]) * a;
}

}  // namespace halo::tpbody
