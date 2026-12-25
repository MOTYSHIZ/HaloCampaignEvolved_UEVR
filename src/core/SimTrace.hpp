#pragma once

// WHAT A SHOT WOULD HIT, asked of the Halo simulation itself (its collision_test_vector) instead of
// Unreal. The two worlds are separate, and rounds only meet the simulation's. The game's own levels
// carry matching Unreal collision, so the Unreal ray (HitTrace.hpp) is good enough there. MJOLNIR's
// maps carry none by design: the Unreal ray passes through their walls, and everything divided by the
// target's distance -- the eye-to-shot correction, the moving shooter's lead -- runs on a stale one.
//
// The query runs on the simulation thread, from the hook the aim write already uses. The game thread
// publishes the ray and reads the answer one tick later. It is a read: no game state is written.
//
// OFF (aimsimtrace=1) unless MJOLNIR's own libraries are in the process or the level is not one of the game's
// own (world_owner), and off for the session after any fault or implausible answer. Off means the Unreal ray's
// result is used, as before.

#include "../Math.hpp"
#include "WallAnswer.hpp"

#include <cstdint>

namespace halo {

// Who is asking. Each has its own ray and answer. Foot is answered only on foot, the others only in a
// vehicle seat, where the player's own vehicle and everything attached to it is looked past.
// Head and VehicleCam ask for WALLS, not targets, through sim_wall_range below; Head is on foot.
enum class SimRay { Foot, VehicleAim, VehicleMarker, Head, VehicleCam };

// GAME THREAD. The ray to ask about: UE world cm, unit direction, length in cm.
void sim_trace_publish_ray(SimRay who, const Vec3& origin, const Vec3& dir, float length_cm);

// GAME THREAD. The newest answer. False when there is none to trust (off, unresolved, stale): use the
// Unreal ray. True with *hit false means the ray meets nothing.
bool sim_trace_latest(SimRay who, float* range_cm, bool* hit);

// GAME THREAD, every tick while a wall matters. How far from o along dir (a unit vector) the first wall
// is, at most len, and asks again for the next tick. Walls are the level, its scenery, machines and
// crates, with what is attached to those: not a character, a vehicle or a weapon. Unknown = nothing to
// trust (off, no answer yet, or the ray moved too far since): do without.
// ONLY ON A LEVEL THAT IS NOT THE GAME'S OWN, by the name of its Unreal world, in a game with a mod loader: the game's own levels have
// Unreal's walls and keep to them, whether MJOLNIR is loaded or not. aimsimtrace=2 lifts that for a test.
// aimsimwalls=0 turns this off and leaves the aim's range alone.
WallAnswer sim_wall_range(SimRay who, const Vec3& o, const Vec3& dir, float len, const WallTolerance& tol,
                          float* range_cm);

// GAME THREAD. Leave Unreal's walls out? On a level that is not the game's own, while the
// simulation answers (SimTrust): what Unreal still has there can be a block nobody sees. Dev builds, aimsimwalls=2:
// everywhere and always, for a test.
bool sim_walls_alone();

// GAME THREAD. Can somebody's own map be loaded at all: is a mod loader, or MJOLNIR, in this game? Looked up every 2 s
// until it is, then a plain yes.
bool sim_modded_game();

// SIM THREAD ONLY, after the unit publish. Answers each published ray once, one per call.
void sim_trace_run();

} // namespace halo
