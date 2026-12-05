#pragma once

// THE RELOAD PROMPTS (reloadprompts): a small waypoint over the thing a stalled manual reload is waiting on -- PULL over
// the charging handle, MAG or SHELL over the belt pouch -- in the game's own font, with a downward chevron whose tip is
// the spot. It fades in, and fades out as soon as the player takes hold of what it points at. Only the player sees it:
// it is a compositor quad (the text panel, XrText), never part of the scene.
//
// The engine decides WHEN (Engine_prompt.inl); this draws and places it. GAME THREAD.

#include "Math.hpp"   // Vec3

namespace halo {

enum class ReloadPromptKind : int { None = 0, Pull = 1, Mag = 2, Shell = 3, Insert = 4 };

// WHERE THE SPOT IS, in a frame the compositor rebuilds every rendered frame (never a world point from the tick):
//   on the body (the belt pouch): `room_m`, the spot minus the head in room metres (as the poses report them);
//   in the hand (the charging handle): `device_index` + `local_m`, the spot in that controller's own frame.
// `world` is the spot in UE world cm, the fallback for a frame the device pose does not read.
struct ReloadPromptSpot {
    bool device = false;
    Vec3 room_m{};
    int  device_index = -1;
    bool use_aim = true;
    Vec3 local_m{};
    Vec3 view_off_m{};   // device spots: right / up / back from it, in the head's yaw frame (not the device's)
    // ON THE DRAWN GUN: `world` is the rack part plus `part_off_cm` (right, up, back in real cm, in the gun's frame), and
    // it is read again from the part every rendered frame (reload_prompt_frame), so it moves exactly as the gun is drawn.
    bool part = false;
    int   part_kind = 0;                        // the part it rides: 0 the rack part (PULL), 1 / 2 the belt item (MAG / SHELL),
                                                // 3 the gun's magazine (INSERT)
    float part_off_cm[3] = {0.0f, 0.0f, 0.0f};
    // TURNED WITH THE GUN (reloadhintturn, part spots only): the picture keeps `turn_rot` (pitch, yaw, roll in the gun's
    // frame) instead of facing the player.
    bool  turn = false;
    float turn_rot[3] = {0.0f, 0.0f, 0.0f};
    int   dir = 0;                              // the chevron: 0 down, 1 right, 2 up, 3 left (its tip is the spot)
    Vec3 world{};
    float scale = 1.0f;   // times reloadpromptwidth (the hint calibration's size)
};

// Every engine tick: the prompt wanted now and the spot it marks. None fades the showing one out.
void reload_prompt_show(ReloadPromptKind kind, const ReloadPromptSpot& spot);

// EVERY RENDERED FRAME, on the game thread after the arms and gun are posed for it (Plugin.cpp, the stereo view
// callback): a hint that rides the drawn gun is put where the gun's part is NOW. Cheap when nothing rides it.
void reload_prompt_frame();
// The gun part's world point plus a gun-frame offset (real cm: right, up, back), read now, and the part's rotation.
// part_kind 0 the rack part, 3 the magazine. False = no part.
bool reload_engine_part_point(int part_kind, const float off_cm[3], Vec3* out, Quat* q);

// Draw the words ahead of the first prompt: the game's font is drawn by the engine and read back, which waits for the
// GPU. Draws at most one word (in one chevron direction) per call; call it every tick. Cheap once all are drawn.
void reload_prompt_prewarm();

} // namespace halo
