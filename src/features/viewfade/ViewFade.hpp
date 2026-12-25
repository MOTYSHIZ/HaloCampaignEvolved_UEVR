#pragma once

// BLACK SCREENS AND FADES COVER THE WHOLE VIEW (viewfade, Stable).
//
// The game draws its loading screen, its fades and the black after a load on its 2D layer, and UEVR shows that
// layer on one quad. Without this they darken a rectangle with the scene, often a frozen one, still bright
// around it. Our OpenXR layer can carry the edge of that picture out over the rest of the view (set_view_fade
// in XrLayerAbi.h); this decides when. The picture itself is the only source of darkness, so when the game's
// black goes, so does ours, and nothing here can leave the view dark.
//
// GAME THREAD: a heartbeat, the menu state, and the game's two reflected fade values. XR SUBMIT THREAD:
// ViewFadeGate decides from those for the very frame being submitted, so it goes on working while the game
// thread is inside a load. Needs the XR layer (xrlayer=1), whose callback asks it.
//
// Of the two objects with a fade value, the HUD actor hangs off the player controller. The HUD data subsystem
// does not, so Plugin.cpp's sliced pass over the object array looks for it along with what it is there for.
//
// FEATURE viewfade. Hook slots: parse_key, engine_tick_start, engine_tick_end, post_engine_tick, released.

#include "UeObject.hpp"                 // TrackedObject
#include "features/FeatureHooks.hpp"

namespace halo {

extern const FeatureHooks kViewFadeHooks;

bool viewfade_parse_key(const char* key, const char* val, double v);

// GAME THREAD, for that pass: is the subsystem still to be found (it gives up after a few passes), and what a
// finished pass that looked for it came back with (empty = not there).
bool viewfade_wants_subsystem();
void viewfade_subsystem_pass(const TrackedObject& found);

struct ViewFadeFrame {
    bool armed = false;              // four more layers go into this frame
    bool covers = false;             // ...and not just for a hitch: black or a fade may be on the 2D picture
    bool hide_world_quads = false;   // draw only notices: the game has stopped
};

// XR SUBMIT THREAD, once per submitted frame, before our own layers are built. `flat_mode`: a mode of the API
// layer that drops or replaces the application's layers is on. One atomic load while the feature is off.
ViewFadeFrame viewfade_submit(bool flat_mode);

} // namespace halo
