#pragma once

// WHERE A SURFACE IS ALONG A NEW RAY, from the answer to an older one. Pure maths, no state.
//
// The simulation answers a ray about one tick after it was asked, and by then the head or the vehicle
// has moved. The distance itself goes out of date with every step toward the wall, but the wall does
// not move: so the surface is kept as a plane in the world and measured again from where the ray starts
// now. Outside the area the old answer can speak for, the result is Unknown and the caller does without.

#include "../Math.hpp"

#include <algorithm>
#include <cmath>
#include <cwchar>

namespace halo {

enum class WallAnswer { Unknown, Clear, Hit };

struct WallRay {
    Vec3  o{}, d{};              // UE cm; d is a unit vector
    float len = 0.0f;
    bool  hit = false;
    float range = 0.0f;          // along d, when hit
    bool  has_normal = false;    // the surface's plane is known, not only the distance
    Vec3  n{};
};

struct WallTolerance {
    float surface_cm;   // how far along the surface from the point that was hit its plane may be used
    float side_cm;      // how far off the old ray a miss, or a distance without a plane, still counts
    float lead_cm;      // most the start point may move in one tick (sim_wall_range asks that far ahead)
};

inline float wall_dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3  wall_at(const Vec3& o, const Vec3& d, float t) { return Vec3{o.x + d.x * t, o.y + d.y * t, o.z + d.z * t}; }
inline float wall_dist2(const Vec3& a, const Vec3& b) {
    const Vec3 v{a.x - b.x, a.y - b.y, a.z - b.z};
    return wall_dot(v, v);
}

// Hit: *range is the distance from o along dir, 0..len. Clear: nothing within len.
inline WallAnswer wall_answer(const WallRay& w, const Vec3& o, const Vec3& dir, float len,
                              const WallTolerance& tol, float* range) {
    constexpr float kFacing = 0.1f;       // ~6 deg: nearer to edge-on, the plane's distance is all error
    constexpr float kSameDir = 0.966f;    // 15 deg
    const float side2 = tol.side_cm * tol.side_cm;
    if (!w.hit) {
        // Both ends of the new ray have to lie beside the old one.
        const Vec3 ends[2] = {o, wall_at(o, dir, len)};
        for (const Vec3& p : ends) {
            const float t = std::clamp(wall_dot(Vec3{p.x - w.o.x, p.y - w.o.y, p.z - w.o.z}, w.d), 0.0f, w.len);
            if (!(wall_dist2(p, wall_at(w.o, w.d, t)) <= side2)) return WallAnswer::Unknown;
        }
        return WallAnswer::Clear;
    }

    const Vec3 p = wall_at(w.o, w.d, w.range);
    float r = -1.0f;
    const float side = wall_dot(w.n, w.d) > 0.0f ? -1.0f : 1.0f;   // the normal toward the asker
    const float facing = -side * wall_dot(w.n, dir);
    if (w.has_normal && facing >= kFacing) {
        r = side * wall_dot(w.n, Vec3{o.x - p.x, o.y - p.y, o.z - p.z}) / facing;
        if (!(r >= 0.0f) || !(wall_dist2(wall_at(o, dir, r), p) <= tol.surface_cm * tol.surface_cm)) return WallAnswer::Unknown;
    } else {
        if (!(wall_dot(dir, w.d) >= kSameDir) || !(wall_dist2(o, w.o) <= side2)) return WallAnswer::Unknown;
        r = w.range - wall_dot(Vec3{o.x - w.o.x, o.y - w.o.y, o.z - w.o.z}, w.d);
        if (!(r >= 0.0f)) return WallAnswer::Unknown;
    }
    if (r > len) return WallAnswer::Clear;
    *range = r;
    return WallAnswer::Hit;
}

// Is this Unreal world, by its package path, a MJOLNIR map? Each ships as a bare world of its own beside the
// campaign's, /Game/Levels/Halo1/Solo/<code>/<code>, under a code that is not one of the game's: those are a
// letter and two digits (A30, B40), or sit deeper (Solo/Extra, Survival). A map this does not recognise keeps
// Unreal's walls alone.
inline bool is_mjolnir_world(const wchar_t* path) {
    constexpr wchar_t kSolo[] = L"/Game/Levels/Halo1/Solo/";
    constexpr size_t kLen = sizeof(kSolo) / sizeof(kSolo[0]) - 1;
    if (path == nullptr || _wcsnicmp(path, kSolo, kLen) != 0) return false;
    const wchar_t* code = path + kLen;
    const wchar_t* slash = std::wcschr(code, L'/');
    if (slash == nullptr || slash == code) return false;
    const size_t n = (size_t)(slash - code);
    if (_wcsnicmp(slash + 1, code, n) != 0 || slash[1 + n] != L'\0') return false;
    return !(n == 3 && code[1] >= L'0' && code[1] <= L'9' && code[2] >= L'0' && code[2] <= L'9');
}

} // namespace halo
