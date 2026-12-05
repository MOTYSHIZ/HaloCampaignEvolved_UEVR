// Aim convergence. The doctrine, the derivation and the reason C cancels are in AimConverge.hpp.

#include "AimConverge.hpp"
#include "Config.hpp"
#include "ViewMode.hpp"
#include "core/UnitState.hpp"

#include <Windows.h>

#include <cmath>

namespace halo {

std::atomic<float> g_eye_delta_x{0.0f}, g_eye_delta_y{0.0f}, g_eye_delta_z{0.0f};
std::atomic<bool>  g_have_eye_delta{false};

namespace {

// Per-eye state. Touched only from the render thread, inside one callback pair, so plain floats are
// correct here -- the atomics are the publication boundary, not the working storage.
struct EyeSample {
    float pre[3]  = {0.0f, 0.0f, 0.0f};
    float d[3]    = {0.0f, 0.0f, 0.0f};
    bool  have_pre  = false;
    bool  have_delta = false;
};
EyeSample g_eye[2];

std::atomic<float> g_range_cm{0.0f};

// THE MOVING SHOOTER'S LEAD, game-space cm: where the next shot will leave from minus where the
// drawn camera is now. Written on the game thread by aim_converge_note_camera, read by every drive
// path (sim thread included). Trusted only while fresh, so a consumer that outlives its producer
// (reticle off, a menu, a seat) reads zero rather than the last stride.
std::atomic<float> g_lead_x{0.0f}, g_lead_y{0.0f}, g_lead_z{0.0f};
std::atomic<unsigned long long> g_lead_at_ms{0};
std::atomic<float> g_lead_lag_ms{0.0f};     // measured render lag (dev log)
std::atomic<float> g_lead_total_ms{0.0f};   // the lag the lead was built from (dev log)
std::atomic<bool>  g_lead_measured{false};

bool lead_now(Vec3* out) {
    *out = Vec3{0.0f, 0.0f, 0.0f};
    if (!g_cfg.aim_move_lead) return false;
    const unsigned long long at = g_lead_at_ms.load(std::memory_order_acquire);
    if (at == 0 || GetTickCount64() - at > 200ull) return false;
    *out = Vec3{g_lead_x.load(std::memory_order_relaxed), g_lead_y.load(std::memory_order_relaxed),
                g_lead_z.load(std::memory_order_relaxed)};
    return true;
}

// Eye minus the point the next shot leaves from: the eye delta, less the lead. This, not the eye
// delta alone, is what the correction has to cancel.
bool effective_delta(Vec3* out) {
    Vec3 d{};
    if (!aim_converge_delta(&d)) return false;
    Vec3 l{};
    if (lead_now(&l)) { d.x -= l.x; d.y -= l.y; d.z -= l.z; }
    *out = d;
    return true;
}

} // namespace

void aim_converge_note_camera(const Vec3& cam, float dt) {
    // Velocity of the DRAWN camera. It is interpolated between sim states, so its derivative is
    // smooth where the sim position's steps at the tick rate.
    static Vec3 s_prev{};
    static bool s_have_prev = false;
    static Vec3 s_vel{};
    static float s_lag_s = 0.0f;          // measured: sim position minus drawn camera, along travel
    static bool s_have_lag = false;
    static uint32_t s_last_seq = 0;
    static unsigned long long s_seq_at = 0;

    const unsigned long long now = GetTickCount64();
    if (!g_cfg.aim_move_lead || g_unit_mounted.load(std::memory_order_relaxed) || !(dt > 0.0f) || dt > 0.25f) {
        s_have_prev = false;
        g_lead_at_ms.store(0, std::memory_order_release);
        return;
    }
    if (s_have_prev) {
        const Vec3 step{cam.x - s_prev.x, cam.y - s_prev.y, cam.z - s_prev.z};
        if (step.x * step.x + step.y * step.y + step.z * step.z > 200.0f * 200.0f) {
            s_vel = Vec3{};                   // a teleport, respawn or checkpoint load is not motion
        } else {
            const float a = ema_alpha(60.0f, dt);
            s_vel.x += (step.x / dt - s_vel.x) * a;
            s_vel.y += (step.y / dt - s_vel.y) * a;
            s_vel.z += (step.z / dt - s_vel.z) * a;
        }
    }
    s_prev = cam;
    s_have_prev = true;

    // THE RENDER LAG, MEASURED. The sim's own position (UnitState, published each sim call) against
    // the drawn camera, projected on the direction of travel in the horizontal plane: the biped's
    // sight position sits straight above its origin, so the horizontal gap is the lag alone. Only
    // while the sim publish is live and the player is clearly moving; averaged, because the gap
    // saw-tooths over each sim tick as the renderer interpolates.
    const uint32_t seq = g_seat_pub_seq.load(std::memory_order_relaxed);
    if (seq != s_last_seq) { s_last_seq = seq; s_seq_at = now; }
    const bool sim_fresh = g_unit_pvalid.load(std::memory_order_relaxed) && s_seq_at != 0 && now - s_seq_at < 250ull;
    const float vh2 = s_vel.x * s_vel.x + s_vel.y * s_vel.y;
    if (sim_fresh && vh2 > 100.0f * 100.0f) {
        constexpr float S = 304.8f;   // cm per Blam world unit; Blam's Y is UE's -Y
        const float rx = g_unit_px.load(std::memory_order_relaxed) * S - cam.x;
        const float ry = -g_unit_py.load(std::memory_order_relaxed) * S - cam.y;
        if (rx * rx + ry * ry < 150.0f * 150.0f) {    // anything larger is not this body
            float lag = (rx * s_vel.x + ry * s_vel.y) / vh2;
            lag = clampf(lag, -0.05f, 0.20f);
            if (!s_have_lag) { s_lag_s = lag; s_have_lag = true; }
            else s_lag_s += (lag - s_lag_s) * ema_alpha(400.0f, dt);
        }
    }

    // The shot leaves on the NEXT sim tick, after that tick has moved the body (a weapon updates as
    // a child of its unit, after the unit's own update), so a sim step goes on top of the lag.
    float total_s;
    if (g_cfg.aim_move_lead_ms >= 0.0f) {
        total_s = g_cfg.aim_move_lead_ms * 0.001f;
    } else {
        const float step_s = g_cfg.aim_move_lead_step_ms * 0.001f;
        total_s = (s_have_lag ? s_lag_s : 0.5f * step_s) + step_s;
    }
    if (total_s < 0.0f) total_s = 0.0f;

    g_lead_x.store(s_vel.x * total_s, std::memory_order_relaxed);
    g_lead_y.store(s_vel.y * total_s, std::memory_order_relaxed);
    g_lead_z.store(s_vel.z * total_s, std::memory_order_relaxed);
    g_lead_lag_ms.store(s_lag_s * 1000.0f, std::memory_order_relaxed);
    g_lead_total_ms.store(total_s * 1000.0f, std::memory_order_relaxed);
    g_lead_measured.store(s_have_lag, std::memory_order_relaxed);
    g_lead_at_ms.store(now, std::memory_order_release);
}

bool aim_converge_lead(Vec3* out, float* lag_ms, float* total_ms, bool* measured) {
    const bool ok = lead_now(out);
    if (lag_ms) *lag_ms = g_lead_lag_ms.load(std::memory_order_relaxed);
    if (total_ms) *total_ms = g_lead_total_ms.load(std::memory_order_relaxed);
    if (measured) *measured = g_lead_measured.load(std::memory_order_relaxed);
    return ok;
}

void aim_converge_note_pre(int view_index, float x, float y, float z) {
    const int i = (view_index & 1);
    g_eye[i].pre[0] = x; g_eye[i].pre[1] = y; g_eye[i].pre[2] = z;
    g_eye[i].have_pre = true;
}

void aim_converge_note_post(int view_index, float x, float y, float z) {
    const int i = (view_index & 1);
    if (!g_eye[i].have_pre) return;
    g_eye[i].d[0] = x - g_eye[i].pre[0];
    g_eye[i].d[1] = y - g_eye[i].pre[1];
    g_eye[i].d[2] = z - g_eye[i].pre[2];
    g_eye[i].have_delta = true;

    // CYCLOPEAN EYE. Each eye sits half an IPD off the head's centre line, and that offset is real
    // -- it IS part of this eye's view position -- but it is not part of where the PLAYER is. Taking
    // one eye would bake ~3 cm of lateral offset into the correction permanently, which at a 5 m
    // target is a third of a degree of standing aim bias for nothing. Averaging cancels it exactly.
    //
    // WHICH TWO SAMPLES TO AVERAGE DEPENDS ON THE RENDERING METHOD (ViewMode.hpp): under Native
    // Stereo the two index slots; under AFR this sample and the previous one (both are index 0,
    // the eye alternates by frame); under Mono nothing -- the one view is the centre eye and its
    // delta carries no IPD at all. The old "both slots ever seen" test averaged a live eye with a
    // slot frozen at the last frame of the previous method after a live flip.
    // CONSECUTIVE = the ViewMode sample counter moved by exactly one since the previous delta was
    // taken here; the have_pre early return above can skip a sample, and a delta from before a
    // gap must not be averaged with the one after it.
    static float    s_prev_d[3] = {0.0f, 0.0f, 0.0f};
    static unsigned s_prev_seq  = 0;
    static bool     s_prev_have = false;
    const unsigned  seq = viewmode_samples();
    const bool      prev_consecutive = s_prev_have && (seq == s_prev_seq + 1u);

    const ViewMode vm = viewmode_current();
    float dx, dy, dz;
    if (vm == ViewMode::Stereo && g_eye[0].have_delta && g_eye[1].have_delta) {
        dx = (g_eye[0].d[0] + g_eye[1].d[0]) * 0.5f;
        dy = (g_eye[0].d[1] + g_eye[1].d[1]) * 0.5f;
        dz = (g_eye[0].d[2] + g_eye[1].d[2]) * 0.5f;
    } else if ((vm == ViewMode::Alternating || vm == ViewMode::Unknown) && prev_consecutive) {
        // AFR: the previous callback was the other eye. Unknown (verdict pending): the same
        // average costs nothing if it turns out to be Mono and is right if it turns out to be
        // AFR -- never one eye alone, whose half-IPD lateral residual is above the 3 cm engage
        // threshold and would bend the aim by itself.
        dx = (g_eye[i].d[0] + s_prev_d[0]) * 0.5f;
        dy = (g_eye[i].d[1] + s_prev_d[1]) * 0.5f;
        dz = (g_eye[i].d[2] + s_prev_d[2]) * 0.5f;
    } else {
        // Mono (the centre eye: no IPD in it at all), or no usable previous delta.
        dx = g_eye[i].d[0]; dy = g_eye[i].d[1]; dz = g_eye[i].d[2];
    }
    s_prev_d[0] = g_eye[i].d[0]; s_prev_d[1] = g_eye[i].d[1]; s_prev_d[2] = g_eye[i].d[2];
    s_prev_seq  = seq;
    s_prev_have = true;

    g_eye_delta_x = dx;
    g_eye_delta_y = dy;
    g_eye_delta_z = dz;
    g_have_eye_delta = true;
}

void aim_converge_reset() {
    g_range_cm = 0.0f;
}

void aim_converge_set_range(float cm) {
    if (std::isfinite(cm) && cm >= 30.0f) g_range_cm = cm;
}

float aim_converge_range() {
    return g_range_cm.load();
}

void aim_converge_feed(float hit_cm, bool hit, float dt) {
    // A MISS HOLDS THE LAST RANGE rather than jumping to the trace length. Sky has no range, so any
    // number chosen for it is invented -- and because the correction goes as 1/range, "invented as
    // very far" means the aim swings by the whole correction every time the reticule crosses a
    // skyline. Holding is both calmer and more honest: nothing was measured, so nothing changes.
    if (!hit) return;
    // Floored, not just validated. The correction goes as 1/range, so a range approaching zero --
    // the muzzle pressed into a wall, or the player's head physically inside geometry -- sends it to
    // infinity, and the sanity rail then DECLINES, which makes the aim flick between corrected and
    // uncorrected as you close on a surface. A floor keeps it continuous, and at contact range there
    // is nothing to aim at anyway.
    if (!std::isfinite(hit_cm) || hit_cm < 30.0f) return;

    const float cur = g_range_cm.load();
    if (!(cur > 0.0f) || !(dt > 0.0f)) { g_range_cm = hit_cm; return; }

    const float a = ema_alpha(g_cfg.aim_converge_tau_ms, dt);
    g_range_cm = cur + (hit_cm - cur) * a;
}

bool aim_converge_delta(Vec3* out) {
    if (!g_have_eye_delta.load()) return false;
    *out = Vec3{g_eye_delta_x.load(), g_eye_delta_y.load(), g_eye_delta_z.load()};
    return true;
}

bool aim_converge_engaged() {
    if (!g_cfg.aim_converge) return false;
    // THE RANGE COMES FROM THE RETICULE'S TRACE and from nowhere else, so switching that off must
    // switch this off too. Checked here rather than trusted: without it, turning the trace off
    // would leave the last measured range LATCHED and quietly bend aim toward a wall that was
    // measured minutes ago -- a stale input is worse than a missing one.
    if (!g_cfg.aim_reticule || !g_cfg.aim_reticule_trace) return false;
    if (!(g_range_cm.load() > 1.0f)) return false;

    Vec3 d{};
    if (!effective_delta(&d)) return false;

    // BELOW THE THRESHOLD, DO NOTHING AT ALL. Not "apply a tiny correction" -- nothing, so the
    // leashed default keeps the exact numbers it shipped with and this feature cannot be blamed for
    // a drift someone sees in it. The threshold is in cm of eye-to-shot-origin divergence, so it
    // also engages for a player standing leashed but moving.
    const float m = d.x * d.x + d.y * d.y + d.z * d.z;
    const float t = g_cfg.aim_converge_min_cm;
    return m > (t * t);
}

bool aim_converge_apply(float* yaw, float* pitch) {
    if (!aim_converge_engaged()) return false;

    Vec3 d{};
    if (!effective_delta(&d)) return false;
    const float range = g_range_cm.load();

    const float cp = std::cos(*pitch * DEG2RAD);
    const Vec3  u{cp * std::cos(*yaw * DEG2RAD),
                  cp * std::sin(*yaw * DEG2RAD),
                  std::sin(*pitch * DEG2RAD)};

    // aim = normalize(delta + u * range). See the header: the shot origin cancels out of this.
    const Vec3 t{d.x + u.x * range, d.y + u.y * range, d.z + u.z * range};
    const float len = std::sqrt(t.x * t.x + t.y * t.y + t.z * t.z);
    if (!(len > 1.0f) || !std::isfinite(len)) return false;

    const float ny = std::atan2(t.y, t.x) * RAD2DEG;
    const float np = std::asin(clampf(t.z / len, -1.0f, 1.0f)) * RAD2DEG;
    if (!std::isfinite(ny) || !std::isfinite(np)) return false;

    // SANITY RAIL. A correction this large means the range or the delta is wrong, not that the
    // player is pointing somewhere extreme -- and a wrong large correction in VR is a weapon that
    // fires sideways. Decline instead, which degrades to the uncorrected setpoint.
    const float lim = g_cfg.aim_converge_max_deg;
    if (std::fabs(wrap180(ny - *yaw)) > lim || std::fabs(np - *pitch) > lim) return false;

    *yaw = ny; *pitch = np;
    return true;
}

} // namespace halo
