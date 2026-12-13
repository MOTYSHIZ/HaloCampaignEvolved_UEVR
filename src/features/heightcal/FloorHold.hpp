#pragma once
// Is the floor the trace found the one he stands on? The eye height over the floor (E) is only a measurement while
// his feet are on that floor. In the air the trace finds whatever he passes (a lift's rim 28 cm below the eye), or
// nothing at all, and the last value then stands for the whole fall: the view was placed over a metre too high.
// Off the floor, E is carried instead by the camera's height over his own root, which needs no floor and follows his
// crouch. Engine-free, so it can be tested alone.
#include <cmath>

namespace heightcal {

struct FloorHold {
    static constexpr float kFeetTol   = 45.0f;   // UE cm: the traced floor this near his feet is his (stairs, slopes)
    static constexpr float kSameE     = 25.0f;   // a trace this near the E in use is believed whatever the feet say
    static constexpr float kSteadyTol = 2.0f;    // ...and so is one that has not moved this much
    static constexpr float kSteadyS   = 5.0f;    // ...for this long: the feet's offset is what is wrong then

    bool  have = false;      // E0 and p0 were taken
    float E0 = 0.0f;         // E when he was last on the floor
    float p0 = 0.0f;         // camera over root at that moment
    bool  off_floor = false;
    float still_raw = 0.0f, still_t = 0.0f;
    bool  relearn = false;   // this tick's trace was believed by its steadiness: the feet's offset should start over

    void reset() { *this = FloorHold{}; }

    // gap: his feet over the traced floor; raw: the traced eye height; E: the one in use; following: a crouch we caused.
    bool on_floor(bool hit, float raw, bool have_E, float E, bool gap_known, float gap, bool following, float dt) {
        relearn = false;
        off_floor = false;
        if (!have || !have_E || !gap_known) { still_t = 0.0f; return true; }   // nothing to carry E with: the trace as it is
        // A crouch we caused is moving the camera: carried, because the trace would be taken at once, whatever it found.
        if (following) { still_t = 0.0f; return false; }
        if (!hit) { still_t = 0.0f; off_floor = true; return false; }
        if (std::fabs(raw - still_raw) <= kSteadyTol) still_t += dt;
        else { still_raw = raw; still_t = 0.0f; }
        if (std::fabs(gap) <= kFeetTol) return true;
        if (std::fabs(raw - E) <= kSameE) return true;
        if (still_t >= kSteadyS) { relearn = true; return true; }
        off_floor = true;
        return false;
    }
    void took(float E, float cam_over_root) { E0 = E; p0 = cam_over_root; have = true; }
    float carried(float cam_over_root) const { return E0 + (cam_over_root - p0); }
};

}  // namespace heightcal
