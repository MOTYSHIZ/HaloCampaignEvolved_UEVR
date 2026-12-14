#pragma once

// THE ROOM <-> WORLD TRANSFORM, as arithmetic: no engine, no config, no state (like Math.hpp), so
// Scripts/Verify-RoomMapStandalone.ps1 can check it against the drawn hand without the game.
//
// A room offset (VR axes: x right, y up, z back) becomes a world offset (UE axes) in three steps, and the
// order is the point: UEVR's recenter turn in VR axes, then the swap to UE's axes (-z, x, y), then the view
// base's yaw. The way back undoes them in reverse. core/RoomTurn.hpp says what the turn is and supplies it.
//
// `cm` is world units per room unit: uevr_cm_per_metre for a position, 1 for a direction.

#include "Math.hpp"

namespace halo {

inline Vec3 room_map_out(const Vec3& room, const Quat& turn, float view_yaw_deg, float cm) {
    const Vec3 d = quat_rotate(turn, room);
    return quat_rotate(rotator_to_quat(0.0f, view_yaw_deg, 0.0f), Vec3{-d.z * cm, d.x * cm, d.y * cm});
}

inline Vec3 room_map_in(const Vec3& world, const Quat& turn, float view_yaw_deg, float cm) {
    const Vec3 u = quat_rotate(quat_conj(rotator_to_quat(0.0f, view_yaw_deg, 0.0f)), world);
    const float inv = 1.0f / cm;
    return quat_rotate(quat_conj(turn), Vec3{u.y * inv, u.z * inv, -u.x * inv});
}

} // namespace halo
