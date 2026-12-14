// AIM FRAME ZOOM: the game's real zoom, shown on a plane on the aim line.
//
// The trigger reaches the game, so its zoom engages as it does flat: each weapon's magnification and
// levels, its sound, its art. Nothing is rendered twice; there is no scene capture. While the game is
// zoomed:
//
//   * the eye renders take the game's zoomed FOV (AimFrameProj.hpp) and look along the aim,
//   * the API layer drops UEVR's projection and HUD layers,
//   * XrLayer shows the same eye image and HUD on one quad, level with the world, far out on the aim.
//
// The world around the frame is not drawn while it is up. When anything needed is missing the frame
// does not take the zoom and the ordinary lens stays (aimframe_owns_zoom).
//
// THE PICTURE MUST BE ONE REALLY RENDERED FOR THE FRAME SUBMITTED, AND ALWAYS FROM ONE POINT. Native
// Stereo and Mono meet both by construction. The alternating methods (AFR, PureDark's AFW) render one
// eye per frame: the quad then shows the eye released first for that submit, never a warped or
// stale one (XrLayer.cpp frame_pick_eye), and every view is rendered from the head's centre while the
// frame is up, so the eyes shown by turns do not jump an IPD apart (Plugin.cpp, after
// xrlayer_note_eye). Kill switches: scopeframeeye, scopeframecentre.
#pragma once

#include "Math.hpp"

namespace halo {

// Is the trigger the game's? False means the lens has it, as before this feature.
bool aimframe_owns_zoom();
// Is the frame up (the game zoomed and the frame showing it)? Any thread.
bool aimframe_engaged();

// Game thread, from the on-foot aim site: the ray the shot follows.
void aimframe_notice_ray(const Vec3& origin, const Vec3& target, uint32_t tick);
// Game thread, same site: the point the sightline trace hit, which is where the shot lands.
void aimframe_notice_focus(const Vec3& world_hit, uint32_t tick);
// Game thread, same site and tick: the direction of the ray that trace followed. The frame's turn from
// the hand's aim to the hit is measured against it, so both ends of that turn come from one sample.
void aimframe_notice_sightline(const Vec3& dir, uint32_t tick);

// Game thread, every tick.
void aimframe_tick(uint32_t tick);
#if defined(HALO_VR_DEV) && HALO_VR_DEV
// Dev builds: hook the game's projectile spawn (once, read only) and log what each shot fires along.
void aimframe_shot_probe();
#endif

// THE LEFT TRIGGER'S ZOOM, tap or hold (zoomtaphold). Input hook, every poll. `routed`: the trigger is
// the zoom's this poll (the frame owns the zoom, the support grip is held, no menu, not in stick mode);
// when it is not, the state is dropped and the trigger is returned as it came. Returns the trigger to
// hand the game, and sets *step while the game's next-zoom-level press (the right stick click, which
// steps the zoom only while zoomed and is melee otherwise) should be held.
uint8_t aimframe_zoom_trigger(uint8_t lt_raw, bool routed, bool* step);

// The API layer mode the frame needs now, 0 when it needs none.
int aimframe_layer_mode();

// Render thread, per eye: where the eye should look while the frame is up, rebuilt against the rig this
// frame so the picture sweeps at render rate. False when the frame is down.
bool aimframe_view_rotation(float* pitch_deg, float* yaw_deg);

} // namespace halo
