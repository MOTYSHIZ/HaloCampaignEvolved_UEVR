#pragma once

// THE HUD'S TOP AND BOTTOM PARTS AT THEIR OWN HEIGHTS (hudtopheight, hudbottomheight).
//
// UEVR shows the game's HUD on one quad. Our OpenXR layer can show the top, the middle and the bottom rows of
// that picture on quads of their own and move the outer two (set_hud_split in XrLayerAbi.h), so the HUD can be
// spread like a helmet's visor with nothing cut off at the picture's edge. This decides when, and with which
// numbers. No game object is touched. With both heights 0 nothing is asked and the layer passes UEVR's quad on
// as it is.
//
// GAME THREAD: the two heights, the state of play and a heartbeat. XR SUBMIT THREAD: hudsplit_state decides
// from those for the very frame being submitted. Needs the XR layer (xrlayer=1), whose callback asks it.
//
// Hook slots: parse_key, game_tick_late.

#include "features/FeatureHooks.hpp"

#include <cstdint>

namespace halo {

extern const FeatureHooks kHudSplitHooks;

bool hudsplit_parse_key(const char* key, const char* val, double v);

// XR SUBMIT THREAD, once per submitted frame, before our own layers are built. `covered`: black or a fade of the
// game's may be on the picture (ViewFadeFrame::covers). `keep_places`: every quad keeps its place in the list
// (SteamVR, see scopeframekeepplaces). Returns how many more layers the API layer may add to this frame, which the budget for
// our own must leave free. One atomic load while both heights are 0.
uint32_t hudsplit_submit(bool covered, bool keep_places);

} // namespace halo
