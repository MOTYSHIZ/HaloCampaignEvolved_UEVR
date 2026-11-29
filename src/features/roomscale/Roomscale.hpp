#pragma once

// ROOMSCALE (roomscale, Stable since 2026-09-27: on by default, roomscale=0 turns it off). Walk
// around the play space and the game's own movement moves the Spartan. The head offset from the standing origin is walked out through the game's
// movement -- the left stick, or the unit object's own throttle vectors (roomscalethrottle 3) --
// and the origin is credited only with the travel roomscale demonstrably caused. Also the camera
// bob measurement (bobcancel / boblog), published through core/CameraBob.hpp.
//
// FEATURE roomscale. Hook slots: parse_key (roomscale*, roomscalethrottleoff*, roomscalethrottleysign,
// bob*), game_tick_before_leash (camera bob and the throttle-frame probe log), leash_block_wanted,
// leash_lateral (the walk, and the leash at roomscale's radius), xinput_before_brake (the stick
// injection), sim_unit_state_end (throttle mode 3) and render_frame (the view recenter, off by default:
// roomscalerecenter*, ViewRecenterLogic.hpp). Table: kRoomscaleHooks.

#include "features/FeatureHooks.hpp"

#include <mutex>

namespace halo {

extern const FeatureHooks kRoomscaleHooks;

// The roomscale key family.
bool roomscale_parse_key(const char* key, const char* val, double v);

// Held by the game tick across its read-modify-write of UEVR's standing origin (the leash block), so
// the view recenter's render-rate slide cannot land inside it and be written over.
std::unique_lock<std::mutex> rs_standing_origin_lock();

} // namespace halo
