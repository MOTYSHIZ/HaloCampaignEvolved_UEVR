#include "PoseLibrary.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace halo::palettearm {

namespace {
#include "PoseLibraryData.inl"
#include "PoseLibraryPalette.inl"
constexpr int kCount = static_cast<int>(sizeof(kPoseFrames) / sizeof(kPoseFrames[0]));
const PosePalette* palette_of(int i) {
    for (const PosePalette& p : kPosePalettes) if (p.frame == i) return &p;
    return nullptr;
}
} // namespace

int pose_count() { return kCount; }

const PoseFrame* pose_at(int i) { return (i >= 0 && i < kCount) ? &kPoseFrames[i] : nullptr; }

int pose_find(const char* name) {
    if (name == nullptr) return -1;
    const char* colon = std::strrchr(name, ':');
    if (colon == nullptr || colon == name || colon[1] == 0) return -1;
    char* end = nullptr;
    const long src = std::strtol(colon + 1, &end, 10);
    if (end == nullptr || *end != 0) return -1;
    const std::size_t clen = static_cast<std::size_t>(colon - name);
    for (int i = 0; i < kCount; ++i) {
        const PoseFrame& f = kPoseFrames[i];
        if (f.src == src && std::strlen(f.clip) == clen && std::strncmp(f.clip, name, clen) == 0) return i;
    }
    // A frame of the old recorded library (saved in a player's halo_vr_reloads.json): the decoded frame it now means.
    for (const PoseAlias* a = kPoseAliases; a->name != nullptr; ++a)
        if (std::strcmp(a->name, name) == 0) return (a->frame >= 0 && a->frame < kCount) ? a->frame : -1;
    return -1;
}

void pose_name(int i, char* out, int out_len) {
    if (out == nullptr || out_len <= 0) return;
    out[0] = 0;
    const PoseFrame* f = pose_at(i);
    if (f != nullptr) std::snprintf(out, static_cast<std::size_t>(out_len), "%s:%d", f->clip, f->src);
}

int pose_step(int from, PoseKind kind, int dir) {
    if (dir == 0) return from;
    if (dir > 0) {
        for (int i = (from < 0 ? 0 : from + 1); i < kCount; ++i) if (kPoseFrames[i].kind == kind) return i;
        return from;   // the last frame: stay
    }
    for (int i = from - 1; i >= 0; --i) if (kPoseFrames[i].kind == kind) return i;
    return -1;         // before the first: the built-in hold
}

const char* pose_clip_title(int i) {
    const PoseFrame* f = pose_at(i);
    if (f == nullptr) return "";
    for (const PoseClipInfo& c : kPoseClips) if (std::strcmp(c.id, f->clip) == 0) return c.title;
    return f->clip;
}

const float* pose_palette(int i, unsigned node_count) {
    if (node_count != static_cast<unsigned>(kPosePaletteNodes)) return nullptr;
    const PosePalette* p = palette_of(i);
    return p != nullptr ? &p->n[0][0] : nullptr;
}

bool pose_has_palette(int i) { return palette_of(i) != nullptr; }

int pose_clip_count() { return static_cast<int>(sizeof(kPoseClips) / sizeof(kPoseClips[0])); }

int pose_clip_of(int i) {
    const PoseFrame* f = pose_at(i);
    if (f == nullptr) return -1;
    for (int c = 0; c < pose_clip_count(); ++c) if (std::strcmp(kPoseClips[c].id, f->clip) == 0) return c;
    return -1;
}

int pose_clip_first(int clip) {
    if (clip < 0 || clip >= pose_clip_count()) return -1;
    for (int i = 0; i < kCount; ++i) if (std::strcmp(kPoseFrames[i].clip, kPoseClips[clip].id) == 0) return i;
    return -1;
}

PoseKind pose_clip_kind(int clip) {
    const PoseFrame* f = pose_at(pose_clip_first(clip));
    return f != nullptr ? f->kind : PoseKind::Held;
}

const char* pose_clip_weapon(int clip) { return (clip >= 0 && clip < pose_clip_count()) ? kPoseClips[clip].weapon : ""; }

int pose_step_in_clip(int i, int dir) {
    const PoseFrame* f = pose_at(i);
    if (f == nullptr || dir == 0) return i;
    const int j = i + (dir > 0 ? 1 : -1);
    const PoseFrame* g = pose_at(j);
    return (g != nullptr && std::strcmp(g->clip, f->clip) == 0) ? j : i;
}

int pose_clip_place(int i, int* clip_len) {
    const PoseFrame* f = pose_at(i);
    if (f == nullptr) { if (clip_len != nullptr) *clip_len = 0; return 0; }
    int place = 0, len = 0;
    for (int k = 0; k < kCount; ++k) {
        if (std::strcmp(kPoseFrames[k].clip, f->clip) != 0) continue;
        ++len;
        if (k <= i) place = len;
    }
    if (clip_len != nullptr) *clip_len = len;
    return place;
}

} // namespace halo::palettearm
