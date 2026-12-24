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

// WHOSE LEVEL IS THIS, by its Unreal world's package path. The game's own are listed one by one, from its paks;
// every other level counts as somebody's map, whatever it is called and wherever it sits. SimTrace.cpp acts on that
// only where a mod loader runs, so a level a game update adds changes nothing for a player without one.
// Unknown: no path, or a world that is not a level (Unreal's own transient packages).
enum class WorldOwner { Unknown, Game, Other };

inline WorldOwner world_owner(const wchar_t* path) {
    if (path == nullptr || path[0] != L'/' || path[1] == L'\0') return WorldOwner::Unknown;
    for (const wchar_t* p : {L"/Engine/", L"/Script/", L"/Temp/", L"/Memory/"})
        if (_wcsnicmp(path, p, std::wcslen(p)) == 0) return WorldOwner::Unknown;
    static constexpr const wchar_t* kGame[] = {
        L"Halo1/Solo/A15/A15", L"Halo1/Solo/A30/A30", L"Halo1/Solo/A50/A50", L"Halo1/Solo/B30/B30",
        L"Halo1/Solo/B40/B40", L"Halo1/Solo/C10/C10", L"Halo1/Solo/C20/C20", L"Halo1/Solo/C45/C45",
        L"Halo1/Solo/D20/D20", L"Halo1/Solo/D40/D40",
        L"Halo1/Solo/Extra/E10/E10", L"Halo1/Solo/Extra/E20/E20", L"Halo1/Solo/Extra/E30/E30",
        L"Halo1/Survival/Sur_A30/Sur_A30", L"Halo1/Survival/Sur_B30/Sur_B30",
        L"Halo1/Survival/Sur_C10_Night/Sur_C10_Night", L"Halo1/Survival/Sur_C45/Sur_C45",
        L"Halo1/Survival/Sur_E10/Sur_E10", L"Halo1/Survival/Sur_E20/Sur_E20", L"Halo1/Survival/Sur_E30/Sur_E30",
        L"Halo1/Survival/Sur_PlagueShip/Sur_PlagueShip",
        L"UI/Frontend/Frontend", L"Test/SeamlessTravelTEst",
    };
    constexpr wchar_t kLevels[] = L"/Game/Levels/";
    constexpr size_t kLen = sizeof(kLevels) / sizeof(kLevels[0]) - 1;
    if (_wcsnicmp(path, kLevels, kLen) != 0) return WorldOwner::Other;
    for (const wchar_t* own : kGame) if (_wcsicmp(path + kLen, own) == 0) return WorldOwner::Game;
    return WorldOwner::Other;
}

// MAY UNREAL'S WALLS BE LEFT OUT? On somebody's map they are leftovers at best: blocks nobody sees. So there the
// simulation is believed alone, from its first answer on, while it keeps answering. Its short gaps, for a ray that
// swung away, are not filled with Unreal's: asked for this long without any answer, they are.
constexpr unsigned long long kSimSilentMs = 1000;

struct SimTrust {
    bool answered = false;                    // since the level began, and not silent since
    unsigned long long silent_since = 0;      // the first question of a run without an answer, 0 = none
    unsigned long long asked_at = 0;
    // Once per question, `fresh`: is there an answer young enough to use.
    void note(bool fresh, unsigned long long now) {
        const bool pause = asked_at == 0 || now - asked_at > 250;   // nobody asked for a while: not silence
        asked_at = now;
        if (fresh) { answered = true; silent_since = 0; return; }
        if (silent_since == 0 || pause) silent_since = now;
        else if (now - silent_since > kSimSilentMs) answered = false;
    }
};

} // namespace halo
