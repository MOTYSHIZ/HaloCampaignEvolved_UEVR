#pragma once

// THE RELOAD PROMPTS (reloadprompts): a small waypoint over the thing a stalled manual reload is waiting on -- PULL over
// the charging handle, MAG or SHELL over the belt pouch -- in the game's own font, with a downward chevron whose tip is
// the spot. It fades in, and fades out as soon as the player takes hold of what it points at. Only the player sees it:
// it is a compositor quad (the text panel, XrText), never part of the scene.
//
// The engine decides WHEN (Engine_prompt.inl); this draws and places it. GAME THREAD.

#include "Math.hpp"   // Vec3

namespace halo {

enum class ReloadPromptKind : int { None = 0, Pull = 1, Mag = 2, Shell = 3 };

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
    Vec3 world{};
    float scale = 1.0f;   // times reloadpromptwidth (the hint calibration's size)
};

// Every engine tick: the prompt wanted now and the spot it marks. None fades the showing one out.
void reload_prompt_show(ReloadPromptKind kind, const ReloadPromptSpot& spot);

// Draw the words now, at a quiet moment (a weapon arriving), rather than when the first prompt is due: the game's font
// is drawn by the engine and read back once, which waits for the GPU. Cheap once done.
void reload_prompt_prewarm();

} // namespace halo
