#pragma once

// UEVR'S RECENTER TURN -- the part of room -> world that every tracked pose leaves out.
//
// UEVR draws the view as  view base . (rotation offset . (pose - standing origin)) , in VR axes, before the
// swap to UE's. The rotation offset is what "Recenter view" writes: the turn that makes wherever the player
// was facing the game's forward. get_pose() and the standing origin are raw play-area values without it, so
// ANY code that carries a room offset or direction into the world has to turn it first, and any code going
// the other way has to take the turn back out last. The gun and the arms do (Plugin.cpp q_ro, the palette's
// stage rotation), and so do the vehicle cameras (veh_rotation_offset).
//
// Leaving it out is invisible until the player recenters: the offset is identity at launch. After a recenter
// everything placed without it swings about the player by that angle, away from the hand that is drawn -- a
// held magazine beside the hand, and a grab that only answers somewhere near the chest.
//
// ANY THREAD: UEVR guards the value with its own lock.

#include "Math.hpp"
#include "core/RoomMap.hpp"   // the whole transform, as arithmetic

#include "uevr/API.hpp"

namespace halo {

inline Quat uevr_rotation_offset() {
    const auto ro = uevr::API::VR::get_rotation_offset();
    const float m2 = ro.x * ro.x + ro.y * ro.y + ro.z * ro.z + ro.w * ro.w;
    if (!(m2 > 0.5f && m2 < 2.0f)) return Quat{0.0f, 0.0f, 0.0f, 1.0f};   // unset: no turn
    return quat_normalize(Quat{ro.x, ro.y, ro.z, ro.w});
}

// A room offset or direction (VR axes, any unit) as UEVR draws it: apply BEFORE the (-z, x, y) swap and the view base.
inline Vec3 room_turned(const Vec3& room) { return quat_rotate(uevr_rotation_offset(), room); }

// How many game ticks world positions read from the engine may still belong to the turn before: the gun and its
// parts are placed on a tick and read back on a later one. Anything that compares one with a hand waits this out.
constexpr int kRoomTurnSettleTicks = 3;

// True when two turns differ by more than about half a degree: a recenter, not float noise.
inline bool room_turn_differs(const Quat& a, const Quat& b) { return std::fabs(quat_dot(a, b)) < 0.99999f; }

} // namespace halo
