#pragma once

// HOW FAR AWAY THE SHIP YOU POINT AT IS (the Seraph's aim convergence).
//
// No trace channel sees a vehicle's body on this game (all twenty were tried on a live turret and on your own
// ship: every one passes through), so the aim ray answers with whatever is BEHIND an enemy, or with nothing.
// On the ground that is the wall or the dirt just past it, and the error is small. In space the next thing is half a
// kilometre on, and the Seraph's aim starts 33 m behind and 11 m above you: the rounds cross your line far behind the
// fighter and pass metres over it. So the distance comes from where the ships ARE.

#include "Rig.hpp"   // Vec3

namespace halo {

// GAME thread. The distance along the ray (o, d; d unit length) at which it passes nearest to the ship or
// turret you point most directly at; 0 = none within cone_deg of the ray (the cannon's own assist cone is 8) and a
// kilometre. own = the vehicle you fly, never answered. Lists the vehicles once a second through the engine's own class lookup (no walk
// of the object array) and reads where each one is on every call.
float veh_target_range(const Vec3& o, const Vec3& d, const uevr::API::UObject* own, float cone_deg);

} // namespace halo
