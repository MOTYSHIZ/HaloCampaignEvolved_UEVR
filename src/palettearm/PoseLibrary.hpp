// THE RELOAD POSE LIBRARY: frames of the game's own reload animations, for the player to scrub through with the
// stick and choose how the drawn left hand holds a magazine or a shell (Calibrate magazine hold) and how it grips
// a rack part (Calibrate slide grab). The hand pose comes from the animation, so it stays the game's own; the
// player only picks the moment of it that looks right on their weapon.
//
// PURE. No UEVR, no Config, no globals beyond the constant table -- so the reload table's standalone test and
// Scripts\Verify-PaletteArm.ps1 can both link it.
//
// Every frame pairs two recordings of the same stock animation, matched by where the left wrist sits on the gun:
// the first-person palette's fingers, and the weapon part (magazine, shell, charging handle) from the part
// recorder. The table is generated (PoseLibraryData.inl); how it was made is said at its head.

#pragma once

namespace halo::palettearm {

enum class PoseKind : int { Held = 1, Grip = 2 };

struct PoseFrame {
    PoseKind    kind;
    const char* clip;              // the clip's id ("rifle-empty"); a frame is named "<clip>:<src>" in files
    int         src;               // the palette recording's frame number
    float fingers[5][4][4];        // LEFT hand, parent-relative joint rotations (x, y, z, w): index, middle, ring,
                                   // pinky, thumb; joint 0 relative to the wrist (the kHandPose layout)
    // Held: the item's pivot in the Wrist_L bone's frame, cm, then its rotation in that frame (x, y, z, w) -- the
    //       form of halo_vr_reloads.json handHold.
    // Grip: the palette wrist from the rack part's origin in the weapon marker's frame, palette units (a[0..2]).
    float a[7];
    float basis[9];                // Grip: the wrist's forward, left and up in the weapon marker's frame
};

// A clip: its id, its title on the calibration panel, and the halo_vr_reloads.json entry whose own animation it is.
struct PoseClipInfo { const char* id; const char* title; const char* weapon; };

int pose_count();
const PoseFrame* pose_at(int i);                          // nullptr out of range
// The frame named "<clip>:<src>", or -1.
int pose_find(const char* name);
// "<clip>:<src>" for frame i ("" out of range); `out` holds at least 48 chars.
void pose_name(int i, char* out, int out_len);
// The next frame of `kind` from `from` in direction `dir` (+1 / -1), across clips in table order. -1 stands for
// the built-in hold before the first frame; stepping past the last frame stays on it.
int pose_step(int from, PoseKind kind, int dir);
// The clip's title ("Rifle, empty reload"), and frame i's 1-based place in its clip and the clip's length.
const char* pose_clip_title(int i);
int pose_clip_place(int i, int* clip_len);
// THE WHOLE RECORDED FRAME (PoseLibraryPalette.inl), for a GRIP frame: every node of the game's own palette at that
// frame, both arms and the weapon marker, in node 0's frame -- per node 13 floats: the scale over the root's, the
// forward / left / up axes, the position (palette units). nullptr for a held frame, or for a live palette whose node
// count is not the recording's.
const float* pose_palette(int i, unsigned node_count);
// THE CLIPS, for the calibrations' stick up / down: how many, which clip frame i is in (-1), a clip's first frame
// (-1 when it has none), its kind and its weapon ("" = none). And frame i's neighbour in its own clip (dir +1 / -1),
// staying on the first or last frame at either end.
int pose_clip_count();
int pose_clip_of(int i);
int pose_clip_first(int clip);
PoseKind pose_clip_kind(int clip);
const char* pose_clip_weapon(int clip);
int pose_step_in_clip(int i, int dir);
bool pose_has_palette(int i);

} // namespace halo::palettearm
