// Legs from the game's own third-person walk clips (tpbodyclips). Pure: no engine, no game state.
//
// The game walks its biped's legs the way the AIM faces. Here the walk is chosen instead by the body's velocity in the
// body's own head-leashed frame: the four cardinal clips blended by direction, slow and fast blended by speed, one
// shared phase advanced by distance so the feet stay planted at any pace. The clips are the game's data: they are read
// from the player's own installed game as it runs (TpBodyClipGraph.hpp, TpBodyClipLoad.cpp), never shipped.
// Standing, the game's idle plays by time; the turn toward the head is stepped by TpBodyLegs.hpp. Crouched, the same from
// the crouched set, when there is one.
// A dev build can also read a file exported from an install, to compare the two (clips_parse): "TPLG", u32 version (1 or 2), u32 bone count; per bone u8 name length, i32 parent (-1 = Pedestal, else an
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
    };
    std::vector<std::string> bones;
    std::vector<int> parent;
    std::vector<Clip> clips;
    // The cardinal walks and the idle (v2), by name; -1 = absent. fam[0] standing, fam[1] crouched.
    struct Family {
        int front_slow = -1, front = -1, back_slow = -1, back = -1, left_slow = -1, left = -1, right_slow = -1, right = -1;
        int idle = -1;
        bool complete() const { return idle >= 0 && (front_slow >= 0 || front >= 0); }
    };
    Family fam[2];
    int nb() const { return (int)bones.size(); }
};

constexpr int kMaxClipBones = 64;

// Finds the walks and the idles by name, and checks the set is one the legs can play.
inline bool clips_finish(ClipSet* cs, std::string* why) {
    for (int i = 0; i < (int)cs->clips.size(); ++i) {
        const std::string& m = cs->clips[i].name;
        auto is = [&](const char* tail) { return m.size() >= std::strlen(tail) && m.compare(m.size() - std::strlen(tail), std::string::npos, tail) == 0; };
        const bool low = m.compare(0, 7, "crouch:") == 0;
        ClipSet::Family& f = cs->fam[low ? 1 : 0];
        if (is(":idle")) { if (cs->clips[i].kind == ClipSet::kLoop) f.idle = i; }
        else if (cs->clips[i].kind != ClipSet::kCycle) continue;
        else if (is(":move_front_slow") || is(":walk_front")) f.front_slow = i;
        else if (is(":move_front_fast") || is(":move_front")) f.front = i;
        else if (is(":move_back_slow") || is(":walk_back")) f.back_slow = i;
        else if (is(":move_back")) f.back = i;
        else if (is(":walk_left")) f.left_slow = i;
        else if (is(":move_left")) f.left = i;
        else if (is(":walk_right")) f.right_slow = i;
        else if (is(":move_right")) f.right = i;
    }
    if (cs->bones.empty() || cs->bones.size() > (size_t)kMaxClipBones || cs->bones[0] != "Root_M" || cs->parent[0] != -1) { *why = "the first bone is not Root_M on the Pedestal"; return false; }
    if (cs->fam[0].front_slow < 0 && cs->fam[0].front < 0) { *why = "no forward clip"; return false; }
    return true;
}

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
    if (nb == 0 || nb > (uint32_t)kMaxClipBones) { *why = "bone count out of range"; return false; }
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
            at += np * 4;   // the Pedestal's own move: nothing here needs it
        }
        cs->clips.push_back(std::move(cl));
    }
    return clips_finish(cs, why);
}

// The clip weights for a velocity in the body's frame (forward, left; cm/s). Direction blends the two neighbouring
// cardinal clips by angle; slow and fast blend by speed between the two clips' own speeds. Missing clips hand their
// share to a neighbour that exists. Returns the blended cycle length (cm), 0 when no clip applies.
inline double clips_pick(const ClipSet& cs, const ClipSet::Family& f, double v_fwd, double v_left, std::vector<double>* w) {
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
    auto or_front = [&](int slow, int fast, double share) {
        if (slow >= 0 || fast >= 0) pair(slow, fast, share); else pair(f.front_slow, f.front, share);
    };
    const double a = std::fabs(th);
    double front = 0, side = 0, back = 0;
    if (a <= q) { side = a / q; front = 1.0 - side; } else { back = (a - q) / q; side = 1.0 - back; }
    pair(f.front_slow, f.front, front);
    or_front(f.back_slow, f.back, back);
    if (th >= 0.0) or_front(f.left_slow, f.left, side); else or_front(f.right_slow, f.right, side);
    double tot = 0.0, cyc = 0.0;
    for (size_t i = 0; i < w->size(); ++i) { tot += (*w)[i]; cyc += (*w)[i] * cs.clips[i].cycle; }
    if (!(tot > 1e-6)) return 0.0;
    for (double& x : *w) x /= tot;
    return cyc / tot;
}

// What to show while crouched: below which eye height (UE cm, 0 = never) the body gives way to the game's first-person
// legs, and how far back the crouched legs sit (real cm). The shipped values suit the crouched clips. Without those the
// body would play the game's own crouched walk, which pops into view on every stride, so it gives way instead, with
// those legs where the game puts them. A value the player set always stands.
struct CrouchView { double hide_below, behind; };
constexpr double kHideBelowNoClips = 135.0;
inline CrouchView crouch_view(bool clips_play, double hide_below, bool hide_below_set, double behind, bool behind_set) {
    if (clips_play || hide_below_set) return {hide_below, behind};
    return {kHideBelowNoClips, behind_set ? behind : 0.0};
}

struct ClipLocal { DQ rot; D3 loc; };

// Every bone's local transform at phase (0..1, 0 = the left foot's plant) under the weights; out holds nb() entries.
inline bool clips_sample(const ClipSet& cs, const std::vector<double>& w, double phase, ClipLocal* out) {
    const int nb = cs.nb();
    if (nb > kMaxClipBones) return false;
    double acc[kMaxClipBones * 7] = {};
    double tot = 0.0;
    bool first = true;
    DQ ref[kMaxClipBones];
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

// One clip at a frame position fp (frames, fractional): a loop wraps, a one-shot holds its ends. out holds nb() entries.
inline bool clip_sample_at(const ClipSet& cs, int c, double fp, ClipLocal* out) {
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
    return true;
}
}  // namespace halo::tpbody
