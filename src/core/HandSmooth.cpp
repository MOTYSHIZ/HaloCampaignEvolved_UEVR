#include "core/HandSmooth.hpp"
#include "core/config/CfgRead.hpp"

#include "Config.hpp"
#include "DevTools.hpp"
#include "Math.hpp"
#include "core/Services.hpp"
#include "TwoHandAim.hpp"   // two_hand_latched: the line is steadied only during a two-handed hold
#include "uevr/API.hpp"

#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>

using uevr::API;

namespace halo {
namespace {

// Two stereo pre-callbacks closer than this are the two eyes of ONE frame (they are microseconds
// apart; the shortest real frame here is ~7 ms at 144 Hz). Only the first steps the filter.
constexpr long long kSameFrameUs = 2000;
// No step for this long (a loading hitch, tracking lost): restart at the raw pose rather than
// easing across the gap from where the hand used to be. Also the age past which a publication is
// no longer served.
constexpr long long kStaleUs = 100000;

// FILTER STATE: render thread only (hand_smooth_frame), so it needs no lock.
struct HandState {
    bool      have = false;
    long long t_us = 0;
    Vec3 raw_pos{};  Quat raw_rot{0.0f, 0.0f, 0.0f, 1.0f};   // the raw sample last stepped on
    Vec3 pos{};      Quat rot{0.0f, 0.0f, 0.0f, 1.0f};       // the filtered pose
    Vec3 dpos{};     Vec3 drot{};                            // filtered velocity: m/s, and rad/s as axis*rate
};
HandState g_hand[2];   // 0 = left controller, 1 = right controller

// THE PUBLICATION: written by the owner, copied by every reader.
struct Published {
    bool          valid = false;
    int32_t       idx = -1;
    long long     t_us = 0;
    API::VR::Pose grip{}, aim{};
};
SRWLOCK   g_pub_lock = SRWLOCK_INIT;
Published g_pub[2];

#if HALO_VR_DEV
// HANDSMOOTHLOG (dev builds only). Counted only while the log is on; reset on its off->on edge.
std::atomic<bool>     g_log_on{false};
std::atomic<uint32_t> g_serves{0};
uint32_t  s_frames = 0, s_steps = 0;          // render thread only
float     s_max_pos_mm = 0.0f, s_max_rot_deg = 0.0f;
long long s_log_t = 0;
#endif

long long now_us() {
    return (long long)std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

// The 1 Euro filter's smoothing factor for cutoff fc (Hz) over dt (s): alpha = 1 / (1 + tau/dt),
// tau = 1 / (2 pi fc). Same form as VRE's FBasicLowPassFilter::CalculateAlphaTau.
float alpha_for(float fc, float dt) {
    if (!(fc > 0.0f)) return 0.0f;
    const float tau = 1.0f / (6.28318530718f * fc);
    return 1.0f / (1.0f + tau / dt);
}

Vec3  v_lerp(const Vec3& a, const Vec3& b, float t) { return Vec3{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t}; }
float v_len(const Vec3& v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }

// The rotation vector (axis * angle, radians) of a unit quaternion, shortest arc.
Vec3 q_log(Quat q) {
    if (q.w < 0.0f) q = Quat{-q.x, -q.y, -q.z, -q.w};
    const float s = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z);
    if (s < 1e-7f) return Vec3{2.0f * q.x, 2.0f * q.y, 2.0f * q.z};
    const float k = 2.0f * std::atan2(s, q.w) / s;
    return Vec3{q.x * k, q.y * k, q.z * k};
}

Vec3 to_vec(const UEVR_Vector3f& v) { return Vec3{v.x, v.y, v.z}; }
Quat to_quat(const UEVR_Quaternionf& q) { return Quat{q.x, q.y, q.z, q.w}; }

bool pose_valid(const API::VR::Pose& p) {
    const Quat q = to_quat(p.rotation);
    const float m2 = quat_dot(q, q);   // UEVR's pre-tracking placeholder is not unit length (see get_pose)
    return m2 > 0.9f && m2 < 1.1f && std::isfinite(p.position.x) && std::isfinite(p.position.y) &&
           std::isfinite(p.position.z);
}

// One grip+aim pair from ONE UEVR sample: grip, aim, grip again; if the grip moved across the aim
// read, UEVR updated mid-pair, so take the later grip and read the aim again.
void read_pair(int32_t idx, API::VR::Pose* grip, API::VR::Pose* aim) {
    *grip = API::VR::get_pose(idx);
    *aim  = API::VR::get_aim_pose(idx);
    const API::VR::Pose again = API::VR::get_pose(idx);
    if (std::memcmp(&again, grip, sizeof(again)) != 0) {
        *grip = again;
        *aim  = API::VR::get_aim_pose(idx);
    }
}

// Advance h with one raw sample, if it is a new one.
bool step(HandState& h, const Vec3& rp, const Quat& rq, long long t, const Config& cfg) {
    const float dt = (float)(t - h.t_us) * 1e-6f;
    if (!h.have || t - h.t_us > kStaleUs) {
        h.have = true; h.t_us = t;
        h.raw_pos = rp; h.raw_rot = rq; h.pos = rp; h.rot = rq;
        h.dpos = Vec3{}; h.drot = Vec3{};
        return false;
    }
    // UEVR has not produced a new sample since the last step (a frame rate above its pose rate):
    // wait, so the next step spans the real interval instead of differentiating a zero and a double.
    if (std::memcmp(&rp, &h.raw_pos, sizeof(Vec3)) == 0 && std::memcmp(&rq, &h.raw_rot, sizeof(Quat)) == 0)
        return false;
    if (!(dt > 0.0f)) return false;

    const float ad = alpha_for(clampf(cfg.hand_smooth_dcut, 0.1f, 100.0f), dt);

    if (cfg.hand_smooth_pos_min > 0.0f) {
        const float inv = 1.0f / dt;
        const Vec3 v{(rp.x - h.raw_pos.x) * inv, (rp.y - h.raw_pos.y) * inv, (rp.z - h.raw_pos.z) * inv};
        h.dpos = v_lerp(h.dpos, v, ad);
        const float fc = cfg.hand_smooth_pos_min + cfg.hand_smooth_pos_beta * v_len(h.dpos);
        h.pos = v_lerp(h.pos, rp, alpha_for(fc, dt));
    } else {
        h.pos = rp; h.dpos = Vec3{};
    }

    if (cfg.hand_smooth_rot_min > 0.0f) {
        const Vec3 rv = q_log(quat_mul(rq, quat_conj(h.raw_rot)));   // this step's rotation, world frame
        const float inv = 1.0f / dt;
        h.drot = v_lerp(h.drot, Vec3{rv.x * inv, rv.y * inv, rv.z * inv}, ad);
        const float fc = cfg.hand_smooth_rot_min + cfg.hand_smooth_rot_beta * v_len(h.drot);
        h.rot = quat_slerp_short(h.rot, rq, alpha_for(fc, dt));
    } else {
        h.rot = rq; h.drot = Vec3{};
    }

    h.raw_pos = rp; h.raw_rot = rq; h.t_us = t;
    return true;
}

// ---- THE HANDS' LINE, STEADIED (config: hand_smooth_two_hand_line). Ported from the MCC VR mod's
// two_hand_line_steady.h. Hand smoothing holds each hand's turn firmly but its POSITION lightly (the
// position cutoff opens by posbeta Hz per m/s, and a trembling hand moves a few cm/s), so the line between
// the hands -- which steers a two-handed aim -- keeps their tremor, and a zoom magnifies it. The line is
// filtered as a DIRECTION with a 1 Euro filter, settings per zoom stage; a change of settings only changes
// how fast it follows from then on, so nothing jumps. It starts again at the measured line on a new hold
// and after kLineStaleS with no line. Render thread only, like the hands' own filter state.
std::atomic<int> g_zoom_stage{0};
constexpr float kLineStaleS  = 0.1f;    // no line this long: start again at the line as measured
constexpr float kLineRepeatS = 0.025f;  // the same line again this soon: a frame that outran the tracker
constexpr float kLineSpeedHz = 10.0f;   // the cutoff of the line's turn-speed estimate
constexpr float kLineMinLetGo = 0.1f;   // the let-go term never below this share of its set value
constexpr float kLineMaxLagRad = 4.0f * 3.14159265f / 180.0f;   // kLineMaxLagDeg: the most the line may trail

struct LineState {
    bool  have = false;
    Vec3  line{};      // the steadied line (unit)
    Vec3  line_raw{};  // the last line as measured (unit)
    float rate = 0.0f; // turn speed estimate, rad/s
    float wait = 0.0f; // seconds since the filter last stepped
};
LineState g_line;

bool v_unit(const Vec3& v, Vec3* out) {
    const float l = v_len(v);
    if (!std::isfinite(l) || l < 1e-6f) return false;
    *out = Vec3{v.x / l, v.y / l, v.z / l};
    return true;
}
float v_dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3  v_cross(const Vec3& a, const Vec3& b) {
    return Vec3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
float v_angle(const Vec3& a, const Vec3& b) { return std::atan2(v_len(v_cross(a, b)), v_dot(a, b)); }

// `t` of the way from unit `from` to unit `to` along the great circle.
Vec3 v_slerp_dir(const Vec3& from, const Vec3& to, float t) {
    const float ang = v_angle(from, to);
    Vec3 out{};
    if (!(ang > 1e-4f)) return v_unit(v_lerp(from, to, t), &out) ? out : to;
    const float s = std::sin(ang), a = std::sin((1.0f - t) * ang) / s, b = std::sin(t * ang) / s;
    return v_unit(Vec3{from.x * a + to.x * b, from.y * a + to.y * b, from.z * a + to.z * b}, &out) ? out : to;
}

// STRENGTH TO CUTOFF. The filter wants a cutoff in Hz, where LOWER is steadier and 0 would be no filter at
// all -- a scale that runs backwards and ends at a cliff. Players get a strength instead: 0 = off, and each +10
// halves the cutoff (twice as steady) from 10 Hz, so 30 = 1.25 Hz, with no upper limit. The cutoff is kept
// above a floor so a huge strength stays a very heavy filter instead of underflowing to "off". The caller
// scales the let-go term by the same factor (see the line step's call).
float hand_smooth_line_cutoff_hz(float strength) {
    if (!(strength > 0.0f) || !std::isfinite(strength)) return 0.0f;
    return (std::max)(10.0f * std::exp2(-strength / 10.0f), 1.0e-4f);
}

// One frame: `raw` the line as measured, `dt` seconds since the last frame. Returns the line to use (unit).
// Off (min_hz 0), or a line that cannot be normalised: the line as measured, and the history is dropped.
Vec3 line_step(const Vec3& raw, float dt, float min_hz, float beta) {
    Vec3 m{};
    if (!v_unit(raw, &m) || !(min_hz > 0.0f) || !std::isfinite(min_hz)) { g_line.have = false; return m; }
    const float add = std::isfinite(dt) ? clampf(dt, 0.0f, 0.25f) : 2.0f * kLineStaleS;
    g_line.wait = (std::min)(g_line.wait + add, 10.0f);
    if (!g_line.have || g_line.wait > kLineStaleS) {
        g_line = LineState{true, m, m, 0.0f, 0.0f};
        return m;
    }
    if (std::memcmp(&m, &g_line.line_raw, sizeof(Vec3)) == 0 && g_line.wait <= kLineRepeatS) return g_line.line;
    const float d = g_line.wait;
    g_line.wait = 0.0f;
    if (!(d > 0.0f)) return g_line.line;
    const float turn = v_angle(g_line.line_raw, m);
    if (std::isfinite(turn)) g_line.rate += (turn / d - g_line.rate) * alpha_for(kLineSpeedHz, d);
    const float b = std::isfinite(beta) ? (std::max)(beta, 0.0f) : 0.0f;
    const Vec3 next = v_slerp_dir(g_line.line, m, alpha_for(min_hz + b * g_line.rate, d));
    g_line.line_raw = m;
    if (std::isfinite(next.x) && std::isfinite(next.y) && std::isfinite(next.z) && v_dot(next, next) > 0.8f) {
        g_line.line = next;
    } else {
        g_line.line = m;
        g_line.rate = 0.0f;
    }
    return g_line.line;
}

#if HALO_VR_DEV
float s_line_max_deg = 0.0f;   // the largest turn the line filter applied in the log window
#endif

void withdraw(int slot) {
    AcquireSRWLockExclusive(&g_pub_lock);
    g_pub[slot].valid = false;
    ReleaseSRWLockExclusive(&g_pub_lock);
}

#if HALO_VR_DEV
void log_frame(long long t, const Config& cfg) {
    const bool on = cfg.hand_smooth_log;
    if (on && !g_log_on.load(std::memory_order_relaxed)) {   // off->on: start a clean window
        s_frames = s_steps = 0; s_max_pos_mm = s_max_rot_deg = 0.0f; s_log_t = t;
        g_serves.store(0, std::memory_order_relaxed);
    }
    g_log_on.store(on, std::memory_order_relaxed);
    if (!on) return;
    ++s_frames;
    if (t - s_log_t < 10000000) return;
    const double secs = (double)(t - s_log_t) * 1e-6;
    API::get()->log_info("[Halo-CampE-UEVR] HANDSMOOTH hands=%d: %.1f frames/s, %.1f filter steps/s, %.0f smoothed "
                         "reads/s, largest correction %.1f mm / %.2f deg  [posmin %.2f posbeta %.0f rotmin %.2f "
                         "rotbeta %.2f dcut %.1f melee %s]",
                         cfg.hand_smooth_hands, s_frames / secs, s_steps / secs,
                         g_serves.exchange(0, std::memory_order_relaxed) / secs, s_max_pos_mm, s_max_rot_deg,
                         cfg.hand_smooth_pos_min, cfg.hand_smooth_pos_beta, cfg.hand_smooth_rot_min,
                         cfg.hand_smooth_rot_beta, cfg.hand_smooth_dcut, cfg.hand_smooth_melee ? "smoothed" : "raw");
    API::get()->log_info("[Halo-CampE-UEVR] HANDSMOOTH line: %s, zoom stage %d, largest line turn %.3f deg  "
                         "[strength %.1f/%.1f/%.1f beta %.1f/%.1f/%.1f]",
                         cfg.hand_smooth_two_hand_line ? "on" : "off", g_zoom_stage.load(std::memory_order_relaxed),
                         s_line_max_deg, cfg.hand_smooth_line_strength[0], cfg.hand_smooth_line_strength[1],
                         cfg.hand_smooth_line_strength[2], cfg.hand_smooth_line_beta[0],
                         cfg.hand_smooth_line_beta[1], cfg.hand_smooth_line_beta[2]);
    s_line_max_deg = 0.0f;
    s_frames = s_steps = 0; s_max_pos_mm = s_max_rot_deg = 0.0f; s_log_t = t;
}
#endif

}  // namespace

void hand_smooth_frame() {
    CFG_HOOK_READ;   // render thread: see core/config/CfgRead.hpp
    static long long s_last_frame = 0;
    const long long t = now_us();
    if (s_last_frame != 0 && t - s_last_frame < kSameFrameUs) return;   // the other eye of this frame
    s_last_frame = t;

    if (!service_active(SVC_HAND_SMOOTH)) {
        for (int s = 0; s < 2; ++s) { if (g_hand[s].have) { g_hand[s].have = false; withdraw(s); } }
        return;
    }
#if HALO_VR_DEV
    log_frame(t, g_cfg);
#endif

    const int32_t ids[2] = {API::VR::get_left_controller_index(), API::VR::get_right_controller_index()};
    Published pub[2]{};
    bool have_pub[2] = {false, false};
    for (int s = 0; s < 2; ++s) {
        const int32_t idx = ids[s];
        const bool is_aim = (s == 0) == g_cfg.aim_left_hand;
        const bool wanted = idx >= 0 && !(g_cfg.hand_smooth_hands == 1 && !is_aim)
                                     && !(g_cfg.hand_smooth_hands == 2 &&  is_aim);
        if (!wanted) { g_hand[s].have = false; withdraw(s); continue; }

        API::VR::Pose grip{}, aim{};
        read_pair(idx, &grip, &aim);
        if (!pose_valid(grip)) { g_hand[s].have = false; withdraw(s); continue; }

        const Vec3 rp = to_vec(grip.position);
        const Quat rq = to_quat(grip.rotation);
        const bool stepped = step(g_hand[s], rp, rq, t, g_cfg);
        const Vec3 fp = g_hand[s].pos;
        const Quat fq = g_hand[s].rot;

        // aim = grip * offset, so the smoothed aim is smoothed grip * (raw grip^-1 * raw aim). The
        // aim's translation takes the grip's correction as a plain shift -- it is never a signal.
        Published p{};
        p.valid = true; p.idx = idx; p.t_us = t;
        p.grip = grip;
        p.grip.position.x = fp.x; p.grip.position.y = fp.y; p.grip.position.z = fp.z;
        p.grip.rotation.x = fq.x; p.grip.rotation.y = fq.y; p.grip.rotation.z = fq.z; p.grip.rotation.w = fq.w;
        const Quat fa = quat_normalize(quat_mul(fq, quat_mul(quat_conj(rq), to_quat(aim.rotation))));
        p.aim = aim;
        p.aim.rotation.x = fa.x; p.aim.rotation.y = fa.y; p.aim.rotation.z = fa.z; p.aim.rotation.w = fa.w;
        p.aim.position.x += fp.x - rp.x; p.aim.position.y += fp.y - rp.y; p.aim.position.z += fp.z - rp.z;

        pub[s] = p;
        have_pub[s] = true;

#if HALO_VR_DEV
        if (g_cfg.hand_smooth_log) {
            if (stepped) ++s_steps;
            const float mm  = 1000.0f * v_len(Vec3{fp.x - rp.x, fp.y - rp.y, fp.z - rp.z});
            const float deg = RAD2DEG * v_len(q_log(quat_mul(fq, quat_conj(rq))));
            if (mm > s_max_pos_mm) s_max_pos_mm = mm;
            if (deg > s_max_rot_deg) s_max_rot_deg = deg;
        }
#else
        (void)stepped;
#endif
    }

    // THE HANDS' LINE, during a two-handed hold: steady it, and turn the support hand about the aim hand onto
    // it, so every reader of the hands (the hold, the aim, the arms) sees the one steadied line.
    {
        const int ai = g_cfg.aim_left_hand ? 0 : 1, si = 1 - ai;
        static long long s_line_t = 0;
        const float dt = (s_line_t != 0) ? (float)(t - s_line_t) * 1e-6f : 0.0f;
        s_line_t = t;
        if (g_cfg.hand_smooth_two_hand_line && have_pub[ai] && have_pub[si] && two_hand_latched()) {
            const int stage = (std::min)((std::max)(g_zoom_stage.load(std::memory_order_relaxed), 0), 2);
            const Vec3 a = to_vec(pub[ai].grip.position), sp = to_vec(pub[si].grip.position);
            const Vec3 raw{sp.x - a.x, sp.y - a.y, sp.z - a.z};
            const float len = v_len(raw);
            // STRENGTH SCALES THE WHOLE CUTOFF, the let-go term (beta x turn speed) as well as the floor. Scaling
            // only the floor stopped mattering above ~60: the floor was near 0 Hz there and beta x the hands'
            // own tremor speed decided the cutoff alone, so 100 and 4000 felt the same (user 2026-11-28). Now
            // every +10 halves both, so 30 is unchanged and each step keeps doubling the steadiness, fast
            // swings included.
            //
            // BUT A SWING MUST ALWAYS LET GO. With no upper limit on strength the scaled let-go term reached
            // ~0 (strength 200+ sits on the cutoff's floor), so a fast swing left the line where it was and the
            // aim with it until the grip was released. Two floors keep the strength steadying slow, small
            // movement without ever holding the aim: the let-go term never drops below a tenth of its set
            // value (at the default 5, a 2 rad/s swing is followed at 1 Hz), and the steadied line never
            // trails the real one by more than kLineMaxLagDeg.
            const float s_hz = hand_smooth_line_cutoff_hz(g_cfg.hand_smooth_line_strength[stage]);
            const float s_k = s_hz / hand_smooth_line_cutoff_hz(30.0f);
            const float beta_set = g_cfg.hand_smooth_line_beta[stage];
            const float beta_eff = (s_hz > 0.0f) ? (std::max)(beta_set * s_k, beta_set * kLineMinLetGo) : beta_set;
            Vec3 line = line_step(raw, dt, s_hz, beta_eff);
            {
                Vec3 ru{};
                if (g_line.have && v_unit(raw, &ru)) {
                    const float lag = v_angle(ru, line);
                    if (std::isfinite(lag) && lag > kLineMaxLagRad) {
                        line = v_slerp_dir(ru, line, kLineMaxLagRad / lag);
                        g_line.line = line;   // the filter carries on from the capped line
                    }
                }
            }
            if (len > 1e-4f && std::isfinite(line.x) && std::isfinite(line.y) && std::isfinite(line.z)) {
                const Vec3 d{a.x + line.x * len - sp.x, a.y + line.y * len - sp.y, a.z + line.z * len - sp.z};
                pub[si].grip.position.x += d.x; pub[si].grip.position.y += d.y; pub[si].grip.position.z += d.z;
                pub[si].aim.position.x  += d.x; pub[si].aim.position.y  += d.y; pub[si].aim.position.z  += d.z;
#if HALO_VR_DEV
                if (g_cfg.hand_smooth_log) {
                    Vec3 ru{};
                    if (v_unit(raw, &ru)) s_line_max_deg = (std::max)(s_line_max_deg, RAD2DEG * v_angle(ru, line));
                }
#endif
            }
        } else {
            g_line.have = false;
        }
    }
    for (int s = 0; s < 2; ++s) {
        if (!have_pub[s]) continue;
        AcquireSRWLockExclusive(&g_pub_lock);
        g_pub[s] = pub[s];
        ReleaseSRWLockExclusive(&g_pub_lock);
    }
}

void hand_smooth_set_zoom_stage(int stage) { g_zoom_stage.store(stage, std::memory_order_relaxed); }
int  hand_smooth_zoom_stage() { return g_zoom_stage.load(std::memory_order_relaxed); }

bool hand_smooth_get(int32_t idx, API::VR::Pose* grip, API::VR::Pose* aim) {
    if (idx < 0) return false;
    bool hit = false;
    const long long t = now_us();
    AcquireSRWLockShared(&g_pub_lock);
    for (const Published& p : g_pub) {
        if (!p.valid || p.idx != idx || t - p.t_us > kStaleUs) continue;
        if (grip != nullptr) *grip = p.grip;
        if (aim != nullptr)  *aim  = p.aim;
        hit = true;
        break;
    }
    ReleaseSRWLockShared(&g_pub_lock);
#if HALO_VR_DEV
    if (hit && g_log_on.load(std::memory_order_relaxed)) g_serves.fetch_add(1, std::memory_order_relaxed);
#endif
    return hit;
}

bool hand_smooth_lookup(int32_t idx, bool use_aim, API::VR::Pose* out) {
    if (out == nullptr) return false;
    return use_aim ? hand_smooth_get(idx, nullptr, out) : hand_smooth_get(idx, out, nullptr);
}

bool hand_smooth_parse_key(const char* key, const char* val, double v) {
    (void)val;
    if (_stricmp(key, "handsmoothhands")   == 0) { g_cfg.hand_smooth_hands    = (int)clampf((float)v, 0.0f, 2.0f); return true; }
    if (_stricmp(key, "handsmoothposmin")  == 0) { g_cfg.hand_smooth_pos_min  = clampf((float)v, 0.0f, 30.0f); return true; }
    if (_stricmp(key, "handsmoothposbeta") == 0) { g_cfg.hand_smooth_pos_beta = clampf((float)v, 0.0f, 100000.0f); return true; }
    if (_stricmp(key, "handsmoothrotmin")  == 0) { g_cfg.hand_smooth_rot_min  = clampf((float)v, 0.0f, 30.0f); return true; }
    if (_stricmp(key, "handsmoothrotbeta") == 0) { g_cfg.hand_smooth_rot_beta = clampf((float)v, 0.0f, 1000.0f); return true; }
    if (_stricmp(key, "handsmoothdcut")    == 0) { g_cfg.hand_smooth_dcut     = clampf((float)v, 0.1f, 100.0f); return true; }
    if (_stricmp(key, "handsmoothmelee")   == 0) { g_cfg.hand_smooth_melee    = (v != 0.0); return true; }
    if (_stricmp(key, "handsmoothline")    == 0) { g_cfg.hand_smooth_two_hand_line = (v != 0.0); return true; }
    {
        static const char* const kStage[3] = { "", "zoom1", "zoom2" };
        for (int i = 0; i < 3; ++i) {
            char mk[48], bk[48];
            snprintf(mk, sizeof(mk), "handsmoothline%sstrength", kStage[i]);
            snprintf(bk, sizeof(bk), "handsmoothline%sbeta", kStage[i]);
            if (_stricmp(key, mk) == 0) { g_cfg.hand_smooth_line_strength[i] = clampf((float)v, 0.0f, 1.0e6f); return true; }
            if (_stricmp(key, bk) == 0) { g_cfg.hand_smooth_line_beta[i]   = clampf((float)v, 0.0f, 1000.0f); return true; }
        }
    }
    // Parsed in every build so a dev cfg line is never an unknown key; it only acts in dev builds.
    if (_stricmp(key, "handsmoothlog")     == 0) { g_cfg.hand_smooth_log      = (v != 0.0); return true; }
    return false;
}

} // namespace halo
