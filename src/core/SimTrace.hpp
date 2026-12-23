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
// OFF unless MJOLNIR's own libraries are in the process (aimsimtrace=1), and off for the session after
// any fault or implausible answer. Off means the Unreal ray's result is used, as before.

#include "../Math.hpp"

#include <cstdint>

namespace halo {

// Who is asking. Each has its own ray and answer. Foot is answered only on foot, the others only in a
// vehicle seat, where the player's own vehicle and everything attached to it is looked past.
enum class SimRay { Foot, VehicleAim, VehicleMarker };

// GAME THREAD. The ray to ask about: UE world cm, unit direction, length in cm.
void sim_trace_publish_ray(SimRay who, const Vec3& origin, const Vec3& dir, float length_cm);

// GAME THREAD. The newest answer. False when there is none to trust (off, unresolved, stale): use the
// Unreal ray. True with *hit false means the ray meets nothing.
bool sim_trace_latest(SimRay who, float* range_cm, bool* hit);

// SIM THREAD ONLY, after the unit publish. Answers each published ray once.
void sim_trace_run();

} // namespace halo
