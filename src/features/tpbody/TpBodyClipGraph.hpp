// The walk clips read out of the game's own animation graph. Pure: no engine, no game state, no file access.
//
// The graph is a self-describing tag file: nested chunks, each with a four-letter name and a size, so every step here
// is checked against what the file says about itself and anything unexpected refuses the whole set. What is read:
//   the skeleton's node names, the animations' names and where each one's data is, and per clip its tracks.
// Each clip keeps its moving tracks uncompressed (plain floats), beside a compressed copy the game plays; the plain ones
// are read. Tracks that do not move are stored once, as 16-bit quaternions and float translations.
// Axes: tag rotation (x, y, z, w) -> UE (-x, y, -z, w); tag translation (x, y, z) -> UE (x, -y, z) * 304.8 cm.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <vector>
#include "TpBodyClips.hpp"

namespace halo::tpbody {

// Reads len bytes at off into dst; false = it cannot.
using GraphRead = std::function<bool(uint64_t off, uint32_t len, void* dst)>;

struct ClipWant { const char* name; ClipSet::Kind kind; };

// The clips the legs play: the walks by direction and pace, and the idle, standing and crouched.
inline constexpr ClipWant kLegClips[] = {
    {"combat:rifle:move_front_slow", ClipSet::kCycle}, {"combat:rifle:move_front_fast", ClipSet::kCycle},
    {"combat:rifle:move_back_slow", ClipSet::kCycle},  {"combat:rifle:move_back", ClipSet::kCycle},
    {"combat:rifle:move_left", ClipSet::kCycle},       {"combat:rifle:move_right", ClipSet::kCycle},
    {"combat:rifle:idle", ClipSet::kLoop},
    {"crouch:rifle:walk_front", ClipSet::kCycle},      {"crouch:rifle:walk_back", ClipSet::kCycle},
    {"crouch:rifle:walk_left", ClipSet::kCycle},       {"crouch:rifle:walk_right", ClipSet::kCycle},
    {"crouch:rifle:move_front", ClipSet::kCycle},      {"crouch:rifle:move_back", ClipSet::kCycle},
    {"crouch:rifle:move_left", ClipSet::kCycle},       {"crouch:rifle:move_right", ClipSet::kCycle},
    {"crouch:rifle:idle", ClipSet::kLoop},
};

struct LegBone { const char* name; int parent; };   // parent: an earlier entry, -1 = the Pedestal
inline constexpr LegBone kLegBones23[] = {
    {"Root_M", -1},
    {"Hip_R", 0}, {"HipPart1_R", 1}, {"HipFixup_R", 1}, {"HipPart2_R", 1}, {"Knee_R", 1}, {"KneePart1_R", 5},
    {"KneeFixup_R", 5}, {"KneePart2_R", 5}, {"Ankle_R", 5}, {"Toes_R", 9}, {"KneeSupport_R", 5},
    {"Hip_L", 0}, {"HipPart1_L", 12}, {"HipFixup_L", 12}, {"HipPart2_L", 12}, {"Knee_L", 12}, {"KneePart1_L", 16},
    {"KneeFixup_L", 16}, {"KneePart2_L", 16}, {"Ankle_L", 16}, {"Toes_L", 20}, {"KneeSupport_L", 16},
};

namespace graph {

constexpr double kCmPerUnit = 304.8;
constexpr uint32_t sig4(const char (&s)[5]) {   // the names are stored last letter first
    return ((uint32_t)(uint8_t)s[0] << 24) | ((uint32_t)(uint8_t)s[1] << 16) | ((uint32_t)(uint8_t)s[2] << 8) | (uint32_t)(uint8_t)s[3];
}
template <class T> inline T at(const uint8_t* p) { T v; std::memcpy(&v, p, sizeof(v)); return v; }

struct Chunk { uint64_t at = 0; uint32_t sig = 0, size = 0; uint64_t body() const { return at + 12; } uint64_t end() const { return at + 12 + size; } };
struct Block { uint32_t count = 0; uint64_t elements = 0, children = 0, end = 0; uint32_t stride = 0; };

struct Walker {
    const GraphRead& read;
    uint64_t size;
    std::string why;

    bool fail(const char* w) { if (why.empty()) why = w; return false; }
    bool get(uint64_t off, uint32_t len, void* dst) {
        if (off > size || len > size - off) return fail("a read past the end of the file");
        return read(off, len, dst) || fail("the file could not be read");
    }
    // The chunk at `at`, which must end inside `limit`.
    bool chunk(uint64_t pos, uint64_t limit, Chunk* c) {
        uint8_t h[12];
        if (pos > limit || limit - pos < 12) return fail("a chunk is missing");
        if (!get(pos, 12, h)) return false;
        c->at = pos; c->sig = at<uint32_t>(h); c->size = at<uint32_t>(h + 8);
        return c->size <= limit - pos - 12 || fail("a chunk runs past its parent");
    }
    // The n-th child of `p` that has this name (0 = the first).
    bool child(const Chunk& p, uint32_t sig, int n, Chunk* c) {
        uint64_t pos = p.body();
        for (int seen = 0, steps = 0; pos < p.end(); ++steps) {
            if (steps > 4096) return fail("too many chunks");
            if (!chunk(pos, p.end(), c)) return false;
            if (c->sig == sig && seen++ == n) return true;
            pos = c->end();
        }
        return fail("an expected chunk is missing");
    }
    // A block: its elements lie flat, then one chunk per element holds that element's children.
    bool block(const Chunk& c, uint32_t stride, uint32_t max_count, Block* b) {
        uint8_t h[4];
        if (c.sig != sig4("tgbl") || c.size < 8) return fail("a block is not a block");
        if (!get(c.body(), 4, h)) return false;
        b->count = at<uint32_t>(h); b->stride = stride;
        if (b->count == 0 || b->count > max_count || (uint64_t)b->count * stride > c.size - 8) return fail("a block's count is out of range");
        b->elements = c.body() + 8; b->children = b->elements + (uint64_t)b->count * stride; b->end = c.end();
        return true;
    }
    // Steps through a block's per-element children: call with *pos = b.children, once per element in order.
    bool next(const Block& b, uint64_t* pos, Chunk* c) {
        if (!chunk(*pos, b.end, c)) return false;
        if (c->sig != sig4("tgst")) return fail("a block's elements are not where its size says");
        *pos = c->end();
        return true;
    }
    bool name_of(const Chunk& st, std::string* s) {   // an element's first child: its name
        Chunk c;
        if (!chunk(st.body(), st.end(), &c)) return false;
        if (c.sig != sig4("tgsi") || c.size > 200) return fail("an element has no name");
        s->resize(c.size);
        return c.size == 0 || get(c.body(), c.size, s->data());
    }
};

inline bool same_name(const std::string& a, const char* b) {   // node names differ in case between builds of the tag
    size_t i = 0;
    auto low = [](char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; };
    for (; i < a.size() && b[i] != 0; ++i) if (low(a[i]) != low(b[i])) return false;
    return i == a.size() && b[i] == 0;
}

struct Track { bool have_q = false, have_t = false; std::vector<double> q, t; };   // per frame, UE axes: xyzw, xyz (cm)

// One clip's data: 17 sections back to back, of which these five are read.
enum { kStatic = 0, kStaticFlags = 2, kMovingFlags = 3, kMovement = 4, kPlain = 6, kSections = 17 };

// The tracks of the wanted nodes (node index per entry) and the clip's travel per frame (x, y per frame, UE, cm).
inline bool tracks(const std::vector<uint8_t>& d, const uint32_t sz[kSections], int frames, int nodes, int movement,
                   const std::vector<int>& want, std::vector<Track>* out, std::vector<double>* travel, std::string* why) {
    auto fail = [&](const char* w) { *why = w; return false; };
    uint64_t off[kSections + 1] = {};
    for (int i = 0; i < kSections; ++i) off[i + 1] = off[i] + sz[i];
    if (off[kSections] != d.size()) return fail("a clip's sections do not add up to its data");
    // Two bit sets per section: which nodes have a rotation, a translation (and a scale, not read).
    const uint32_t words = ((uint32_t)nodes + 31) / 32;
    if (sz[kStaticFlags] != words * 12 || sz[kMovingFlags] != words * 12) return fail("a clip's node flags have the wrong size");
    auto bit = [&](int section, int channel, int node) {
        return (at<uint32_t>(&d[off[section] + ((uint32_t)channel * words + (uint32_t)node / 32) * 4]) >> (node % 32)) & 1u;
    };
    out->assign(want.size(), {});
    for (auto& t : *out) { t.q.resize((size_t)frames * 4); t.t.resize((size_t)frames * 3); }
    auto put_q = [&](Track& t, int f, double x, double y, double z, double w) {
        double* q = &t.q[(size_t)f * 4]; q[0] = -x; q[1] = y; q[2] = -z; q[3] = w;
    };
    auto put_t = [&](Track& t, int f, double x, double y, double z) {
        double* p = &t.t[(size_t)f * 3]; p[0] = x * kCmPerUnit; p[1] = -y * kCmPerUnit; p[2] = z * kCmPerUnit;
    };
    // Where a wanted node is among the tracks of a section: the k-th flagged node has the k-th track.
    auto rank = [&](int section, int channel, int node) { int k = 0; for (int n = 0; n < node; ++n) k += (int)bit(section, channel, n); return (uint64_t)k; };
    for (int pass = 0; pass < 2; ++pass) {
        const int data = pass == 0 ? kStatic : kPlain, flags = pass == 0 ? kStaticFlags : kMovingFlags;
        uint64_t nq = 0, nt = 0;
        for (int n = 0; n < nodes; ++n) { nq += bit(flags, 0, n); nt += bit(flags, 1, n); }
        if (nq + nt == 0) continue;
        if (sz[data] < 32) return fail("a clip's tracks are missing");
        const uint8_t* s = &d[off[data]];
        if (s[0] != (pass == 0 ? 1 : 2)) return fail("a clip's tracks are stored in a form this does not read");
        if (s[1] != (uint8_t)nq || s[2] != (uint8_t)nt) return fail("a clip's track counts do not match its node flags");
        const uint64_t at_t = at<uint32_t>(s + 12);
        const uint64_t len_q = pass == 0 ? 8 : (uint64_t)frames * 16, len_t = pass == 0 ? 12 : (uint64_t)frames * 12;
        if (pass == 1 && ((nq != 0 && at<uint32_t>(s + 20) != len_q) || (nt != 0 && at<uint32_t>(s + 24) != len_t))) return fail("a clip's track length does not match its frames");
        if (32 + nq * len_q > sz[data] || (nt != 0 && (at_t < 32 + nq * len_q || at_t + nt * len_t > sz[data]))) return fail("a clip's tracks run past their section");
        for (size_t w = 0; w < want.size(); ++w) {
            Track& t = (*out)[w];
            if (bit(flags, 0, want[w])) {
                if (t.have_q) return fail("a node's rotation is stored twice");
                const uint8_t* p = s + 32 + rank(flags, 0, want[w]) * len_q;
                for (int f = 0; f < frames; ++f) {
                    if (pass == 0) put_q(t, f, at<int16_t>(p) / 32767.0, at<int16_t>(p + 2) / 32767.0, at<int16_t>(p + 4) / 32767.0, at<int16_t>(p + 6) / 32767.0);
                    else put_q(t, f, at<float>(p + f * 16), at<float>(p + f * 16 + 4), at<float>(p + f * 16 + 8), at<float>(p + f * 16 + 12));
                }
                t.have_q = true;
            }
            if (bit(flags, 1, want[w])) {
                if (t.have_t) return fail("a node's translation is stored twice");
                const uint8_t* p = s + at_t + rank(flags, 1, want[w]) * len_t;
                for (int f = 0; f < frames; ++f) {
                    const uint8_t* v = pass == 0 ? p : p + f * 12;
                    put_t(t, f, at<float>(v), at<float>(v + 4), at<float>(v + 8));
                }
                t.have_t = true;
            }
        }
    }
    for (auto& t : *out) {
        if (!t.have_q || !t.have_t) return fail("a leg bone has no track");
        for (int f = 0; f < frames; ++f) {
            double* q = &t.q[(size_t)f * 4];
            const double l = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
            if (!(l > 0.9 && l < 1.1)) return fail("a rotation is not one");
            for (int k = 0; k < 4; ++k) q[k] /= l;
            const double* p = &t.t[(size_t)f * 3];
            if (!(std::fabs(p[0]) < 300.0 && std::fabs(p[1]) < 300.0 && std::fabs(p[2]) < 300.0)) return fail("a bone is out of reach");
        }
    }
    // Travel: dx, dy per frame, then the turn and the climb for the kinds that have them.
    travel->assign((size_t)frames * 2, 0.0);
    const uint32_t cols = movement == 0 ? 0 : movement == 1 ? 2 : movement == 2 ? 3 : movement == 3 ? 4 : 99;
    if (cols == 99 || sz[kMovement] != cols * 4 * (uint32_t)frames) return fail("a clip's travel has the wrong size");
    for (int f = 0; f < frames && cols != 0; ++f) {
        const uint8_t* p = &d[off[kMovement] + (uint64_t)f * cols * 4];
        const double x = at<float>(p), y = at<float>(p + 4);
        if (!(std::fabs(x) < 1.0 && std::fabs(y) < 1.0)) return fail("a clip travels too far in a frame");
        (*travel)[(size_t)f * 2] = x * kCmPerUnit; (*travel)[(size_t)f * 2 + 1] = -y * kCmPerUnit;
    }
    return true;
}

}  // namespace graph

// The frame the left foot plants in: the first of the longest run in which the ankle, with the clip's own travel, hardly
// moves over the ground.
inline int left_plant(const std::vector<graph::Track>& leg, const graph::Track& ped, const std::vector<double>& travel, int n, const int chain[4]) {
    auto q_at = [](const graph::Track& t, int f) { const double* q = &t.q[(size_t)f * 4]; return DQ{q[0], q[1], q[2], q[3]}; };
    auto t_at = [](const graph::Track& t, int f) { const double* p = &t.t[(size_t)f * 3]; return D3{p[0], p[1], p[2]}; };
    std::vector<D3> a((size_t)n);
    D3 gone{};
    for (int f = 0; f < n; ++f) {
        DQ q = q_at(ped, f);
        D3 p = t_at(ped, f) + gone;
        for (int k = 0; k < 4; ++k) { const auto& t = leg[(size_t)chain[k]]; p = p + qrot(q, t_at(t, f)); q = qnorm(qmul(q, q_at(t, f))); }
        a[(size_t)f] = p;
        gone = gone + D3{travel[(size_t)f * 2], travel[(size_t)f * 2 + 1], 0.0};
    }
    std::vector<double> sp((size_t)n);
    double most = 0.0; int slowest = 0;
    for (int f = 0; f < n; ++f) {
        const D3 d = (f + 1 < n ? a[(size_t)f + 1] : a[0] + gone) - a[(size_t)f];
        sp[(size_t)f] = std::sqrt(d.x * d.x + d.y * d.y);
        if (sp[(size_t)f] > most) most = sp[(size_t)f];
        if (sp[(size_t)f] < sp[(size_t)slowest]) slowest = f;
    }
    auto still = [&](int f) { return sp[(size_t)((f + n) % n)] < 0.2 * most; };
    int best = -1, plant = slowest;
    for (int f = 0; f < n; ++f) {
        if (!still(f) || still(f - 1)) continue;
        int k = 0;
        while (k < n && still(f + k)) ++k;
        if (k > best) { best = k; plant = f; }
    }
    return plant;
}

// The wanted clips as a ClipSet. `size` = the whole file's. False = refused, *why says where.
inline bool clips_from_graph(const GraphRead& read, uint64_t size, const ClipWant* want, int n_want, ClipSet* cs, std::string* why) {
    using namespace graph;
    // Elements' sizes in this tag's layout. Each is proven by the walk: with a wrong one the children after the
    // elements are not chunks, and the walk refuses.
    constexpr uint32_t kRootStride = 440, kNodeStride = 40, kAnimStride = 60, kSharedStride = 200, kGroupStride = 12, kMemberStride = 100;
    constexpr int kNodesBlock = 4, kAnimsBlock = 9;   // among the definitions' blocks, in field order
    Walker w{read, size, {}};
    auto done = [&](const char* where) { *why = std::string(where) + ": " + (w.why.empty() ? "refused" : w.why); return false; };
    *cs = ClipSet{};

    uint8_t head[64];
    if (!w.get(0, 64, head)) return done("the file's start");
    if (at<uint32_t>(head + 60) != sig4("BLAM")) { w.fail("not a tag file"); return done("the file's start"); }
    Chunk tag, data, rootb, root, defs;
    Block rb;
    uint64_t pos = 0;
    if (!w.chunk(64, size, &tag) || (tag.sig != sig4("tag!") && !w.fail("not a tag file")) || !w.child(tag, sig4("bdat"), 0, &data)
        || !w.chunk(data.body(), data.end(), &rootb) || !w.block(rootb, kRootStride, 1, &rb)) return done("the graph's root");
    pos = rb.children;
    if (!w.next(rb, &pos, &root) || !w.chunk(root.body(), root.end(), &defs) || (defs.sig != sig4("tgst") && !w.fail("no definitions"))) return done("the graph's root");

    // The skeleton.
    Chunk c, el;
    Block nodes;
    std::vector<int> bone_node;
    int pedestal = -1;
    if (!w.child(defs, sig4("tgbl"), kNodesBlock, &c) || !w.block(c, kNodeStride, 255, &nodes)) return done("the skeleton");
    for (const auto& b : kLegBones23) { cs->bones.push_back(b.name); cs->parent.push_back(b.parent); bone_node.push_back(-1); }
    pos = nodes.children;
    std::string s;
    for (uint32_t i = 0; i < nodes.count; ++i) {
        if (!w.next(nodes, &pos, &el) || !w.name_of(el, &s)) return done("the skeleton");
        if (same_name(s, "Pedestal")) pedestal = (int)i;
        for (size_t b = 0; b < bone_node.size(); ++b) if (same_name(s, kLegBones23[b].name)) bone_node[b] = (int)i;
    }
    if (pos != nodes.end) { w.fail("its size does not add up"); return done("the skeleton"); }
    for (int b : bone_node) if (b < 0 || pedestal < 0) { w.fail("a leg bone is missing"); return done("the skeleton"); }

    // Where each wanted clip is.
    struct Place { bool have = false; int frames = 0, group = 0, member = 0; uint32_t check = 0; };
    std::vector<Place> place((size_t)n_want);
    Block anims;
    if (!w.child(defs, sig4("tgbl"), kAnimsBlock, &c) || !w.block(c, kAnimStride, 20000, &anims)) return done("the list of animations");
    pos = anims.children;
    int max_group = -1;
    for (uint32_t i = 0; i < anims.count; ++i) {
        if (!w.next(anims, &pos, &el) || !w.name_of(el, &s)) return done("the list of animations");
        for (int k = 0; k < n_want; ++k) {
            Place& p = place[(size_t)k];
            if (p.have || s != want[k].name) continue;
            Chunk sh; Block sb; uint8_t e[kSharedStride];
            if (!w.child(el, sig4("tgbl"), 0, &sh) || !w.block(sh, kSharedStride, 1, &sb) || !w.get(sb.elements, kSharedStride, e)) return done(want[k].name);
            uint64_t q = sb.children; Chunk tail;
            if (!w.next(sb, &q, &tail) || (q != sb.end && !w.fail("its size does not add up"))) return done(want[k].name);
            p.have = true; p.frames = at<int16_t>(e + 2); p.check = at<uint32_t>(e + 24); p.group = at<int16_t>(e + 32); p.member = at<int16_t>(e + 34);
            if (e[0] != (uint8_t)nodes.count || p.frames < 2 || p.frames > 1000 || p.group < 0 || p.member < 0) { w.fail("its entry is out of range"); return done(want[k].name); }
            if (p.group > max_group) max_group = p.group;
        }
    }
    if (pos != anims.end) { w.fail("its size does not add up"); return done("the list of animations"); }
    for (int k = 0; k < n_want; ++k) if (!place[(size_t)k].have) { w.fail("not in the graph"); return done(want[k].name); }

    // The clips' data, in groups spread over the file; stepping over a group reads only its header.
    cs->clips.resize((size_t)n_want);
    Block groups;
    if (!w.child(root, sig4("tgbl"), 1, &c) || !w.block(c, kGroupStride, 20000, &groups) || ((uint32_t)max_group >= groups.count && !w.fail("a clip's group is missing"))) return done("the clips' data");
    int chain[4] = {};
    { static constexpr const char* kChain[4] = {"Root_M", "Hip_L", "Knee_L", "Ankle_L"};
      for (int i = 0; i < 4; ++i) for (size_t b = 0; b < cs->bones.size(); ++b) if (cs->bones[b] == kChain[i]) chain[i] = (int)b; }
    std::vector<int> nodes_wanted = bone_node;
    nodes_wanted.push_back(pedestal);
    pos = groups.children;
    for (int g = 0; g <= max_group; ++g) {
        Chunk grp;
        if (!w.next(groups, &pos, &grp)) return done("the clips' data");
        for (int k = 0; k < n_want; ++k) {
            const Place& p = place[(size_t)k];
            if (p.group != g) continue;
            Chunk res, fix, mb, m, da; Block members;
            if (!w.chunk(grp.body(), grp.end(), &res) || (res.sig != sig4("tgrc") && !w.fail("no resource")) || !w.child(res, sig4("tgst"), 0, &fix)
                || !w.chunk(fix.body(), fix.end(), &mb) || !w.block(mb, kMemberStride, 20000, &members)
                || ((uint32_t)p.member >= members.count && !w.fail("its data is missing"))) return done(want[k].name);
            uint64_t q = members.children;
            for (int i = 0; i <= p.member; ++i) if (!w.next(members, &q, &m)) return done(want[k].name);
            uint8_t e[kMemberStride];
            if (!w.get(members.elements + (uint64_t)p.member * kMemberStride, kMemberStride, e) || !w.child(m, sig4("tgda"), 0, &da)) return done(want[k].name);
            // The data carries the same checksum as the animation's own entry: proof that this is that clip.
            if (at<uint32_t>(e + 4) != p.check || at<int16_t>(e + 8) != p.frames || e[10] != (uint8_t)nodes.count || da.size > (16u << 20)) { w.fail("its data belongs to another clip"); return done(want[k].name); }
            uint32_t sz[kSections];
            std::memcpy(sz, e + 12, sizeof(sz));
            std::vector<uint8_t> d(da.size);
            if (da.size == 0 || !w.get(da.body(), da.size, d.data())) { w.fail("no data"); return done(want[k].name); }
            std::vector<Track> tr; std::vector<double> travel; std::string bad;
            if (!tracks(d, sz, p.frames, (int)nodes.count, e[11], nodes_wanted, &tr, &travel, &bad)) { w.fail(bad.c_str()); return done(want[k].name); }

            ClipSet::Clip& cl = cs->clips[(size_t)k];
            const size_t nb = bone_node.size();
            cl.name = want[k].name; cl.kind = want[k].kind; cl.frames = p.frames; cl.rate = 30.0;
            cl.xf.resize((size_t)p.frames * nb * 7);
            for (int f = 0; f < p.frames; ++f)
                for (size_t b = 0; b < nb; ++b) {
                    float* x = &cl.xf[((size_t)f * nb + b) * 7];
                    for (int i = 0; i < 4; ++i) x[i] = (float)tr[b].q[(size_t)f * 4 + i];
                    for (int i = 0; i < 3; ++i) x[4 + i] = (float)tr[b].t[(size_t)f * 3 + i];
                }
            if (cl.kind == ClipSet::kCycle) {
                double x = 0.0, y = 0.0;
                for (int f = 0; f < p.frames; ++f) { x += travel[(size_t)f * 2]; y += travel[(size_t)f * 2 + 1]; }
                cl.cycle = std::sqrt(x * x + y * y);
                if (!(cl.cycle > 20.0 && cl.cycle < 2000.0)) { w.fail("a walk that goes nowhere"); return done(want[k].name); }
                cl.speed = cl.cycle * cl.rate / cl.frames;
                cl.plant = left_plant(tr, tr[nb], travel, p.frames, chain);
            }
        }
    }
    return clips_finish(cs, why);
}

}  // namespace halo::tpbody
