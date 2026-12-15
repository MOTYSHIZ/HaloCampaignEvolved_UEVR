#pragma once
// Is the floor the trace found the one he stands on? The eye height over the floor (E) is only a measurement while
// his feet are on that floor. In the air the trace finds whatever he passes (a lift's rim 28 cm below the eye), or
// nothing at all, and the last value then stands for the whole fall: the view was placed over a metre too high.
// Off the floor, E is carried instead by the camera's height over his own root, which needs no floor and follows his
// crouch. Engine-free, so it can be tested alone.
#include <algorithm>
#include <cmath>
#include <vector>

namespace heightcal {

// A traced eye height that can be one at all. 0 = the trace began inside something.
constexpr float kMinE = 20.0f, kMaxE = 400.0f;   // UE cm

struct FloorHold {
    static constexpr float kFeetTol   = 45.0f;   // UE cm: the traced floor this near his feet is his (stairs, slopes)
    static constexpr float kSameE     = 25.0f;   // a trace this near the E in use is believed whatever the feet say
    static constexpr float kSteadyTol = 2.0f;    // ...and so is one that has not moved this much
    static constexpr float kSteadyS   = 20.0f;   // ...for this long: the feet's offset is what is wrong then
    static constexpr float kRootTol   = 15.0f;   // UE cm: his root itself this near the traced floor (it sits at his feet)...
    static constexpr float kRootS     = 1.0f;    // ...for this long says the same, much sooner and while he walks

    bool  have = false;      // E0 and p0 were taken
    float E0 = 0.0f;         // E when he was last on the floor
    float p0 = 0.0f;         // camera over root at that moment
    bool  off_floor = false;
    float still_raw = 0.0f, still_t = 0.0f, root_t = 0.0f;
    bool  relearn = false;   // this tick's trace was believed against the feet's offset: that should start over

    void reset() { *this = FloorHold{}; }

    // gap: his feet over the traced floor, by the learned offset; root_gap: his root over it, as it is; raw: the traced
    // eye height; E: the one in use; following: a crouch we caused. A raw outside kMinE..kMaxE must come in as no hit.
    bool on_floor(bool hit, float raw, bool have_E, float E, bool gap_known, float gap, float root_gap, bool following,
                  float dt) {
        relearn = false;
        off_floor = false;
        if (!have || !have_E || !gap_known) { still_t = root_t = 0.0f; return true; }   // nothing to carry E with: the trace as it is
        // A crouch we caused is moving the camera: carried, because the trace would be taken at once, whatever it found.
        if (following) { still_t = root_t = 0.0f; return false; }
        if (!hit) { still_t = root_t = 0.0f; off_floor = true; return false; }
        if (std::fabs(raw - still_raw) <= kSteadyTol) still_t += dt;
        else { still_raw = raw; still_t = 0.0f; }
        root_t = std::fabs(root_gap) <= kRootTol ? root_t + dt : 0.0f;
        if (std::fabs(gap) <= kFeetTol) return true;
        if (std::fabs(raw - E) <= kSameE) return true;
        if (still_t >= kSteadyS || root_t >= kRootS) { relearn = true; return true; }
        off_floor = true;
        return false;
    }
    void took(float E, float cam_over_root) { E0 = E; p0 = cam_over_root; have = true; }
    float carried(float cam_over_root) const { return E0 + (cam_over_root - p0); }
};

// The character's standing eye for a FIXED offset. The measured one moves with the camera's pitch (up to 8%) and the
// ground's slope, so an offset taken from it raw slides the view up and down while you stand. This is the median of
// the last minute, and it only moves when that has moved by more than kStep.
struct SteadyEye {
    static constexpr float kEveryS = 0.5f, kStep = 2.0f;   // s, UE cm
    static constexpr size_t kMost = 120;
    std::vector<float> v;
    size_t at = 0;
    float  t = kEveryS, eye = 0.0f;

    bool  have() const { return !v.empty(); }
    void  reset() { *this = SteadyEye{}; }
    void  add(float e, float dt) {
        if ((t += dt) < kEveryS) return;
        t = 0.0f;
        if (v.size() < kMost) v.push_back(e);
        else { v[at] = e; at = (at + 1) % kMost; }
        std::vector<float> m = v;
        std::nth_element(m.begin(), m.begin() + (ptrdiff_t)(m.size() / 2), m.end());
        const float med = m[m.size() / 2];
        if (v.size() == 1 || std::fabs(med - eye) > kStep) eye = med;
    }
};

}  // namespace heightcal
