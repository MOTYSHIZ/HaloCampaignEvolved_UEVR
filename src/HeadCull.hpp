#pragma once

// HEAD-KEYED CULLING.
//
// The aim driver points the GAME camera along the controller, and three of the game's culls decide
// "in view" from that camera. Anything they think is out of view is culled, however plainly the
// headset shows it:
//
//   object relevancy   past Blam.Synchronization.Relevancy.OutOfViewCullDistance, an object Blam's
//                      own view has not seen this frame scores -1 and its actor is dropped. That view
//                      is the game camera. Its facing weight (update priority) uses the same camera.
//   Blam effects       Blam.EffectThrottling.Culling: an effect past NoCullRadius (30 m) and outside
//                      the view frustum is never spawned. Frustum from the flat projection data and
//                      GetPlayerViewPoint, i.e. the game camera.
//   Niagara            every effect type with view-frustum culling, against FNiagaraCachedViewInfo,
//                      built from the same two calls.
//
// Each lane is handed a frustum made from the rendered head view at the point where that cull reads
// its view, so the decision follows what the player can see. Nothing else about the culls changes:
// distances, budgets and "not rendered for N seconds" stay the game's own.
//
// The functions are found by signature on a background thread at the first tick (a scan of the exe
// costs ~150 ms each); every struct offset a lane writes through is part of its signature, so a moved
// field fails the scan and the lane stays off with a log line instead of writing somewhere else.

namespace halo {

// on_post_calculate_stereo_view_offset (render thread), after the finished rotation is parsed: this
// eye's rendered position (UE world cm) and rotation (degrees). Cheap; returns at once while no lane
// is installed.
void headcull_note_view(float eye_x, float eye_y, float eye_z, float yaw_deg, float pitch_deg,
                        float roll_deg);

// update() (game thread), at config-poll cadence: starts the lookup once, installs a lane's hook the
// first time its key is on, and publishes the keys to the hooks. in_gameplay feeds the "installed but
// never called" watchdog, which must only count time in which the call was possible.
void headcull_tick(bool in_gameplay);

// Game thread: Niagara's view-frustum culling follows the head -- the lane is on, it has written the
// head's planes at least once, and its watchdog has not found it on the wrong function. Until then
// (lookup pending, lane off, a build the signature does not fit) the muzzle flash fix (fxcullfix) keeps
// the flash from being culled against the aim camera; once this is true it hands the flash back to the
// head frustum.
bool headcull_niagara_follows_head();

// plugin_teardown: lanes to pass-through, hooks removed, lookup thread joined. Idempotent.
void headcull_shutdown();

}  // namespace halo
