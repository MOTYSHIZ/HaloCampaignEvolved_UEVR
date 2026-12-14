#pragma once

// POINTING AT THE GAME'S FLAT SCREEN: the geometry, and nothing else.
//
// The screen is a composition layer UEVR submits: a flat quad, or a piece of a cylinder curved round the
// player. The ray is a controller's aim pose. Everything here is in the LAYER'S OWN SPACE, in metres, with
// OpenXR's axes (+X right, +Y up, -Z forward), and every picture position is a fraction of the screen:
// u 0..1 left to right, v 0..1 top to bottom.
//
// No includes from the project, the engine or OpenXR, so it can be compiled and tested on its own
// (Verify-MenuPointerStandalone.ps1).

#include <cmath>

namespace halo::menupoint {

struct V3 { float x = 0, y = 0, z = 0; };
struct Qt { float x = 0, y = 0, z = 0, w = 1; };
struct Uv { float u = 0.5f, v = 0.5f; };

inline V3 add(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V3 sub(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 rotate(Qt q, V3 v) {
    const V3 t{2.0f * (q.y * v.z - q.z * v.y), 2.0f * (q.z * v.x - q.x * v.z), 2.0f * (q.x * v.y - q.y * v.x)};
    return {v.x + q.w * t.x + (q.y * t.z - q.z * t.y), v.y + q.w * t.y + (q.z * t.x - q.x * t.z),
            v.z + q.w * t.z + (q.x * t.y - q.y * t.x)};
}
inline Qt conj(Qt q) { return {-q.x, -q.y, -q.z, q.w}; }
inline Qt mul(Qt a, Qt b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
inline float clamp01(float f) { return f < 0.0f ? 0.0f : (f > 1.0f ? 1.0f : f); }

// The screen. Flat: `width` x `height`, centred on `pos`, its picture facing its own +Z.
// Curved: the piece of a cylinder of `radius` about its own Y axis, `angle` radians wide and centred on its
// own -Z, seen from inside; `pos` is the centre of the cylinder, not of the picture.
struct Screen {
    bool  curved = false;
    V3    pos;
    Qt    rot;
    float width = 0, height = 0;
    float radius = 0, angle = 0;
};

inline bool usable(const Screen& s) {
    const float sum = s.pos.x + s.pos.y + s.pos.z + s.rot.x + s.rot.y + s.rot.z + s.rot.w + s.width + s.height +
                      s.radius + s.angle;
    if (!std::isfinite(sum) || !(s.height > 0.01f)) return false;
    return s.curved ? (s.radius > 0.01f && s.angle > 0.01f && s.angle < 6.2f) : s.width > 0.01f;
}

// Where the ray meets the screen. False when it points away, comes from behind the picture, or misses by more
// than `margin` of the screen's height. Inside the margin the answer is held to the edge, so the outermost
// row of a menu is not harder to hold than the rest.
inline bool hit(const Screen& s, V3 origin, V3 dir, float margin, Uv* out) {
    if (!usable(s)) return false;
    const V3 o = rotate(conj(s.rot), sub(origin, s.pos));
    const V3 d = rotate(conj(s.rot), dir);
    float x = 0, y = 0, across = 0;
    if (!s.curved) {
        if (!(o.z > 0.0f) || !(d.z < -1.0e-4f)) return false;
        const float t = -o.z / d.z;
        x = o.x + d.x * t;
        y = o.y + d.y * t;
        across = s.width;
    } else {
        // The far crossing: from inside the cylinder it is the only one ahead, and from outside on the open
        // side it is the one that lands on the picture.
        const float a = d.x * d.x + d.z * d.z;
        const float b = o.x * d.x + o.z * d.z;
        const float c = o.x * o.x + o.z * o.z - s.radius * s.radius;
        const float disc = b * b - a * c;
        if (!(a > 1.0e-6f) || !(disc >= 0.0f)) return false;
        const float t = (-b + std::sqrt(disc)) / a;
        if (!(t > 0.0f)) return false;
        x = s.radius * std::atan2(o.x + d.x * t, -(o.z + d.z * t));   // along the curve
        y = o.y + d.y * t;
        across = s.radius * s.angle;
    }
    const float slack = margin * s.height;
    if (!(std::fabs(x) <= across * 0.5f + slack) || !(std::fabs(y) <= s.height * 0.5f + slack)) return false;
    out->u = clamp01(x / across + 0.5f);
    out->v = clamp01(0.5f - y / s.height);
    return true;
}

// The pose of something lying on the screen at `at`, lifted `lift` metres toward the viewer.
inline void place(const Screen& s, Uv at, float lift, V3* pos, Qt* rot) {
    V3 p;
    Qt r;
    if (!s.curved) {
        p = {(at.u - 0.5f) * s.width, (0.5f - at.v) * s.height, lift};
    } else {
        const float a = (at.u - 0.5f) * s.angle;
        p = {std::sin(a) * (s.radius - lift), (0.5f - at.v) * s.height, -std::cos(a) * (s.radius - lift)};
        r = {0.0f, std::sin(-a * 0.5f), 0.0f, std::cos(a * 0.5f)};
    }
    *pos = add(s.pos, rotate(s.rot, p));
    *rot = mul(s.rot, r);
}

// Width over height, so a distance on the screen can be measured the same both ways.
inline float aspect(const Screen& s) { return (s.curved ? s.radius * s.angle : s.width) / s.height; }

// A distance between two places on the screen, in screen heights.
inline float span(Uv a, Uv b, float aspect_ratio) {
    const float x = (a.u - b.u) * aspect_ratio, y = a.v - b.v;
    return std::sqrt(x * x + y * y);
}

// STEADYING. A hand trembles by more than a menu row's edge, and a plain average that hides the tremble drags
// behind a fast sweep. So the average shortens with speed: steady while the hand is still, at hand while it
// moves. `dt` in seconds, so it behaves the same at any frame rate. A gap starts it afresh.
class Steady {
public:
    Uv step(Uv raw, float dt, float aspect_ratio) {
        if (!have_ || !(dt > 0.0f) || dt > 0.25f) {
            have_ = true;
            speed_ = 0.0f;
            last_ = raw;
            return at_ = raw;
        }
        const float v = span(raw, last_, aspect_ratio) / dt;
        last_ = raw;
        speed_ += (v - speed_) * blend(6.0f, dt);
        const float k = blend(kStillHz + kPerSpeed * speed_, dt);
        at_.u += (raw.u - at_.u) * k;
        at_.v += (raw.v - at_.v) * k;
        return at_;
    }
    void reset() { have_ = false; }

private:
    static constexpr float kStillHz = 2.5f;    // cut-off while the hand is still
    static constexpr float kPerSpeed = 18.0f;  // added per screen height per second
    static float blend(float hz, float dt) { return 1.0f - std::exp(-6.2831853f * hz * dt); }
    bool  have_ = false;
    Uv    at_, last_;
    float speed_ = 0.0f;
};

} // namespace halo::menupoint
