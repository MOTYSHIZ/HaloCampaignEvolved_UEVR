#pragma once

// UEVR'S CAMERA OFFSET IS SWITCHED OFF (cameraoffset).
//
// UEVR can shift the rendered view by a fixed amount: a slider on its Camera page, and a shortcut, right
// trigger + a stick while its menu is open, which is easy to do by accident while pointing at the menu.
// It exists for games where UEVR cannot find the head. This mod places the eyes, the hands, the gun and the
// body itself, and none of them know about that shift: it moves the view off all of them at once, along the
// GAME's forward and right rather than the player's, so the hands look shifted one way facing forward and
// the other way facing back. So all three values are held at zero.
//
// Hook slots: parse_key, game_tick_late. Table: kCameraOffsetHooks.

#include "features/FeatureHooks.hpp"

namespace halo {

extern const FeatureHooks kCameraOffsetHooks;

} // namespace halo
