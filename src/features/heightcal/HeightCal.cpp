#include "HeightCal.hpp"
#include "core/config/CfgRead.hpp"

#include "BlamDrive.hpp"
#include "core/UnitState.hpp"
#include "Config.hpp"
#include "core/Services.hpp"
#include "Math.hpp"                    // clampf
#include "FloorHold.hpp"
#include "Rig.hpp"                     // player_trace_ignore: the pawn and the gun the floor trace ignores
#include "core/EyeTrace.hpp"
#include "core/WorldScale.hpp"         // S: UE cm per real metre, at the player's own scale
#include "core/XrDisplayTime.hpp"
#include "core/host/PluginState.hpp"
#include "XrLayerBridge.hpp"
#include "thirdparty/openvr.h"
#include "uevr/API.hpp"

#include <Windows.h>
#include <Xinput.h>                    // physical crouch: the pad the crouch button is held on
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>                     // strlen: the status line's appended suffixes
#include <deque>
#include <vector>

using namespace uevr;

namespace halo {

namespace {

enum Src : int { SRC_AUTO = 0, SRC_OPENXR = 1, SRC_OPENVR = 2, SRC_UEVR = 3 };
enum Mode : int { MODE_ABSOLUTE = 0, MODE_SEATED = 1, MODE_EYES = 2 };

const char* src_name(int s) {
    switch (s) {
    case SRC_OPENXR: return "OpenXR-stage";
    case SRC_OPENVR: return "OpenVR-standing";
    case SRC_UEVR:   return "UEVR-pose";
    default:         return "auto";
    }
}

const char* mode_name(int m) {
    switch (m) {
    case MODE_ABSOLUTE: return "absolute";
    case MODE_SEATED:   return "seated";
    case MODE_EYES:     return "eyes";
    default:            return "none";
    }
}

void hlog(const char* fmt, ...) {
    if (g_cfg.height_log <= 0) return;
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    API::get()->log_info("[Halo-CampE-UEVR] %s", buf);
}

// ---- SOURCE 1: OpenXR STAGE ------------------------------------------------------------------
//
// The plugin cannot call OpenXR directly: UEVR links its loader statically (XrLayerAttach.hpp), so
// the entry points are taken from the HALOVR API layer, which sits on the same chain as UEVR's
// session. We create our own STAGE (floor origin) and VIEW spaces on that session.
//
// WHAT IS MEASURED is the floor offset of UEVR's pose space: UEVR's pose-space origin located in
// STAGE. That is time-invariant, so a one-frame-old display time costs nothing. The VIEW locate is
// kept as a cross-check: head-in-STAGE minus (UEVR hmd.y + offset) should sit near zero.
struct XrProbe {
    int       state   = 0;   // 0 not ready (retry), 1 spaces created, -1 refused (sticky until heightsrc changes)
    XrSession session = XR_NULL_HANDLE;
    XrSpace   stage   = XR_NULL_HANDLE;
    XrSpace   view    = XR_NULL_HANDLE;
    PFN_xrCreateReferenceSpace create = nullptr;
    PFN_xrLocateSpace          locate = nullptr;
    int       no_time = 0;
    bool      ever_ok = false;
    char      why[240] = "not tried";
} g_xr;

void xr_refuse(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_xr.why, sizeof(g_xr.why), fmt, ap);
    va_end(ap);
    g_xr.state = -1;
    hlog("HEIGHT: OpenXR source unavailable -- %s", g_xr.why);
}

bool xr_probe(float hmd_y, float* out_off, float* out_resid, bool* out_exact) {
    *out_exact = false;
    if (g_xr.state < 0) return false;
    if (!API::VR::is_openxr()) { xr_refuse("the runtime is not OpenXR"); return false; }
    const HaloVrLayerApi* api = xrbridge_api();
    if (api == nullptr) {
        xr_refuse("the HALOVR API layer is not loaded (it is the plugin's only route to OpenXR entry points)");
        return false;
    }
    const XrSession sess = api->get_session();
    if (api->get_instance() == XR_NULL_HANDLE || sess == XR_NULL_HANDLE) {
        std::snprintf(g_xr.why, sizeof(g_xr.why), "waiting for the OpenXR session");
        return false;
    }
    if (g_xr.state == 1 && sess != g_xr.session) {
        // A new session: the old spaces died with the old session. Never destroy them against it.
        g_xr.stage = XR_NULL_HANDLE;
        g_xr.view  = XR_NULL_HANDLE;
        g_xr.state = 0;
        hlog("HEIGHT: OpenXR session changed -- recreating the probe spaces");
    }
    if (g_xr.state == 0) {
        g_xr.create = (PFN_xrCreateReferenceSpace)api->get_proc("xrCreateReferenceSpace");
        g_xr.locate = (PFN_xrLocateSpace)api->get_proc("xrLocateSpace");
        if (g_xr.create == nullptr || g_xr.locate == nullptr) {
            xr_refuse("the API layer could not resolve xrCreateReferenceSpace / xrLocateSpace");
            return false;
        }
        XrReferenceSpaceCreateInfo ci{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
        ci.poseInReferenceSpace.orientation.w = 1.0f;
        ci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
        XrResult r = g_xr.create(sess, &ci, &g_xr.stage);
        if (XR_FAILED(r)) {
            xr_refuse("xrCreateReferenceSpace(STAGE) returned %d -- no floor-level stage on this runtime", (int)r);
            return false;
        }
        ci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
        r = g_xr.create(sess, &ci, &g_xr.view);
        if (XR_FAILED(r)) {
            xr_refuse("xrCreateReferenceSpace(VIEW) returned %d", (int)r);
            return false;
        }
        g_xr.session = sess;
        g_xr.state   = 1;
        hlog("HEIGHT: OpenXR STAGE + VIEW probe spaces created on session %p through the API layer",
             (void*)sess);
    }

    const int64_t t = xr_display_time();
    if (t == 0) {
        // Probed at 2 Hz: 20 misses is ~10 s with no frame ever reaching the submit path.
        if (++g_xr.no_time >= 20) {
            xr_refuse("no display time from the submit path in ~10 s (the API layer end-frame "
                      "callback is not registered)");
        } else {
            std::snprintf(g_xr.why, sizeof(g_xr.why), "waiting for a display time");
        }
        return false;
    }

    XrSpaceLocation head{XR_TYPE_SPACE_LOCATION};
    XrResult r = g_xr.locate(g_xr.view, g_xr.stage, (XrTime)t, &head);
    if (XR_FAILED(r) || (head.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) == 0) {
        std::snprintf(g_xr.why, sizeof(g_xr.why), "xrLocateSpace(VIEW in STAGE) = %d flags=0x%llx",
                      (int)r, (unsigned long long)head.locationFlags);
        return false;   // not sticky: tracking loss is transient
    }

    float off = head.pose.position.y - hmd_y;
    const char* how = "head";
    auto* p = API::get()->param();
    if (p != nullptr && p->openxr != nullptr && p->openxr->get_stage_space != nullptr) {
        const XrSpace us = (XrSpace)p->openxr->get_stage_space();
        if (us != XR_NULL_HANDLE) {
            XrSpaceLocation org{XR_TYPE_SPACE_LOCATION};
            const XrResult r2 = g_xr.locate(us, g_xr.stage, (XrTime)t, &org);
            if (XR_SUCCEEDED(r2) && (org.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0) {
                off = org.pose.position.y;
                how = "origin";
                *out_exact = true;   // a space relation, not two head reads at different times
            }
        }
    }
    if (!g_xr.ever_ok) {
        g_xr.ever_ok = true;
        hlog("HEIGHT: OpenXR floor probe OK -- head %.3f m above STAGE floor, UEVR hmd.y %.3f, UEVR "
             "pose-space origin %.3f m above floor (from %s)", head.pose.position.y, hmd_y, off, how);
    }
    *out_off   = off;
    *out_resid = head.pose.position.y - (hmd_y + off);
    return true;
}

// ---- SOURCE 2: OpenVR standing universe ------------------------------------------------------
//
// UEVR hands out its own IVRSystem (PluginLoader.cpp: runtime->hmd). The vendored openvr.h is the
// same interface version UEVR builds against (IVRSystem_022), so the vtable matches.
struct VrProbe {
    int  state   = 0;
    bool ever_ok = false;
    char why[240] = "not tried";
} g_vr;

bool vr_probe(float hmd_y, float* out_off, float* out_resid) {
    if (g_vr.state < 0) return false;
    if (!API::VR::is_openvr()) {
        std::snprintf(g_vr.why, sizeof(g_vr.why), "the runtime is not OpenVR");
        g_vr.state = -1;
        hlog("HEIGHT: OpenVR source unavailable -- %s", g_vr.why);
        return false;
    }
    auto* p = API::get()->param();
    if (p == nullptr || p->openvr == nullptr || p->openvr->get_vr_system == nullptr) {
        std::snprintf(g_vr.why, sizeof(g_vr.why), "UEVR exposes no IVRSystem");
        g_vr.state = -1;
        hlog("HEIGHT: OpenVR source unavailable -- %s", g_vr.why);
        return false;
    }
    auto* sys = reinterpret_cast<vr::IVRSystem*>(p->openvr->get_vr_system());
    if (sys == nullptr) { std::snprintf(g_vr.why, sizeof(g_vr.why), "waiting for IVRSystem"); return false; }
    vr::TrackedDevicePose_t pose{};
    sys->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseStanding, 0.0f, &pose, 1);
    if (!pose.bPoseIsValid) { std::snprintf(g_vr.why, sizeof(g_vr.why), "HMD pose not valid"); return false; }
    const float y = pose.mDeviceToAbsoluteTracking.m[1][3];
    if (!g_vr.ever_ok) {
        g_vr.ever_ok = true;
        hlog("HEIGHT: OpenVR floor probe OK -- head %.3f m above the standing floor, UEVR hmd.y %.3f",
             y, hmd_y);
    }
    g_vr.state = 1;
    *out_off   = y - hmd_y;
    *out_resid = 0.0f;
    return true;
}

// ---- source selection and the floor offset ---------------------------------------------------
int   g_last_cfg_src = -1;
int   g_active_src   = SRC_UEVR;
int   g_logged_src   = -1;
float g_off_hist[9]{};
int   g_off_n = 0, g_off_i = 0;
bool  g_floor_known = false;
float g_floor_off   = 0.0f;
float g_resid       = 0.0f;
float g_probe_timer = 0.0f;
float g_since_ok    = 1.0e9f;

// ---- A RE-BASED TRACKING SPACE (a system recenter).
//
// On the runtime's REFERENCE_SPACE_CHANGE_PENDING, UEVR puts the standing origin on your head, and
// the runtime re-bases UEVR's eye-level pose space wherever that head was -- so the floor's height in
// it, which the probes above measure, STEPS by however far this recenter's head was from the last
// one's. Anything held in the old frame is off by that step. Above all the origin Y this feature
// keeps re-imposing while it HOLDS (a menu, a load, a scripted ride): after a recenter pressed while
// bent or seated, the opening Pelican put the view that far up -- "I feel like I am standing on the
// pelican seat", most reliably after a space reset and a mission restart (2026-09-28). The median
// below would re-converge in ~2.5 s, but a HELD value is never re-solved, so it stayed wrong.
//
// Two probes in a row off the median by more than kRebaseStepM = a re-base. A pure space relation
// does not jitter by 5 cm, and a recenter at the same head height needs nothing. The step goes to
// height_tick, which moves what it holds by it, and the median restarts from the new value.
constexpr float kRebaseStepM = 0.05f;
int   g_off_step_n    = 0;       // consecutive probes off the median by more than the step
float g_frame_shift   = 0.0f;    // m: the floor's step in UEVR's frame, pending for height_tick
bool  g_frame_shifted = false;
bool  g_shift_is_check = false;  // the pending step came from the head cross-check below, not a re-base

// ---- THE HEAD CROSS-CHECK (OpenXR): re-measure when our head height disagrees with OpenXR's.
//
// The "origin" floor offset is a space relation, so it is only right while UEVR's head pose really is
// in that space. Every probe also locates the head itself in STAGE, and the difference (the residual)
// should sit at zero. After a recenter on 2026-12-09 the re-base above logged a +0.297 m step and the
// view stayed about that much too high for the rest of the session (~39 game cm at 1.312): our head
// height above the floor read 0.3 m more than it was. Why is not settled (the log had no height lines).
// Whatever the cause, the head located in STAGE is the direct measurement, so when the residual holds
// past kCheckM for kCheckProbes probes in a row with the head still (the two reads are a frame apart,
// so a moving head differs by a few cm), the offset takes the correction and the view re-solves.
constexpr float kCheckM      = 0.05f;
constexpr int   kCheckProbes = 3;      // ~1.5 s at the 2 Hz probe
float g_off_fix     = 0.0f;            // m, added to the exact offset
int   g_check_n     = 0;
float g_check_sum   = 0.0f, g_check_lo = 0.0f, g_check_hi = 0.0f;
bool  g_head_still  = false;           // the last tick's head was still (height_tick sets it)

float median9() {
    float tmp[9];
    for (int i = 0; i < g_off_n; ++i) tmp[i] = g_off_hist[i];
    std::sort(tmp, tmp + g_off_n);
    return (g_off_n & 1) ? tmp[g_off_n / 2] : 0.5f * (tmp[g_off_n / 2 - 1] + tmp[g_off_n / 2]);
}

// A floor source that has neither delivered nor refused yet.
bool source_pending() {
    const int want = g_cfg.height_src;
    const bool xr_wait = API::VR::is_openxr() && g_xr.state >= 0 && !g_xr.ever_ok;
    const bool vr_wait = API::VR::is_openvr() && g_vr.state >= 0 && !g_vr.ever_ok;
    if (want == SRC_OPENXR) return g_xr.state >= 0 && !g_xr.ever_ok;
    if (want == SRC_OPENVR) return g_vr.state >= 0 && !g_vr.ever_ok;
    if (want == SRC_UEVR)   return false;
    return xr_wait || vr_wait;
}

void update_source(float hmd_y, float dt) {
    if (g_cfg.height_src != g_last_cfg_src) {
        if (g_last_cfg_src != -1) hlog("HEIGHT: heightsrc %d -> %d, re-probing", g_last_cfg_src, g_cfg.height_src);
        g_last_cfg_src = g_cfg.height_src;
        if (g_xr.state < 0) { g_xr.state = (g_xr.stage != XR_NULL_HANDLE && g_xr.view != XR_NULL_HANDLE) ? 1 : 0; }
        g_xr.no_time = 0;
        if (g_vr.state < 0) g_vr.state = 0;
        g_off_n = 0; g_off_i = 0;
        g_floor_known = false;
        g_logged_src = -1;
        g_probe_timer = 0.0f;
    }

    g_since_ok += dt;
    g_probe_timer -= dt;
    if (g_probe_timer <= 0.0f) {
        g_probe_timer = 0.5f;
        const int want = g_cfg.height_src;
        float off = 0.0f, resid = 0.0f;
        bool exact = false;   // the offset is a space relation (OpenXR "origin" method) -- steps are real
        int got = SRC_UEVR;
        if (want == SRC_OPENXR || want == SRC_AUTO) {
            if (xr_probe(hmd_y, &off, &resid, &exact)) got = SRC_OPENXR;
        }
        if (got == SRC_UEVR && (want == SRC_OPENVR || (want == SRC_AUTO && !(g_xr.state >= 0 && API::VR::is_openxr())))) {
            if (vr_probe(hmd_y, &off, &resid)) got = SRC_OPENVR;
        }
        if (got != SRC_UEVR && exact) {
            off += g_off_fix;
            resid -= g_off_fix;
            if (g_floor_known && g_head_still && std::fabs(resid) > kCheckM) {
                if (g_check_n == 0) { g_check_sum = 0.0f; g_check_lo = g_check_hi = resid; }
                g_check_sum += resid;
                g_check_lo = (std::min)(g_check_lo, resid); g_check_hi = (std::max)(g_check_hi, resid);
                // One disagreement, held: the same sign and within 3 cm of itself.
                if (g_check_lo * g_check_hi <= 0.0f || g_check_hi - g_check_lo > 0.03f) {
                    g_check_n = 1; g_check_sum = resid; g_check_lo = g_check_hi = resid;
                } else if (++g_check_n >= kCheckProbes) {
                    const float d = g_check_sum / (float)g_check_n;
                    g_off_fix += d;
                    off += d;
                    resid -= d;
                    // Through the re-base path, so a held view height moves with it and the median
                    // restarts from the corrected offset.
                    g_frame_shift  += off - g_floor_off;
                    g_frame_shifted = true;
                    g_shift_is_check = true;
                    g_off_n = 0; g_off_i = 0; g_off_step_n = 0;
                    g_check_n = 0;
                    API::get()->log_info("[Halo-CampE-UEVR] HEIGHT: your head height disagreed with OpenXR's by %+.3f m "
                                         "(held for %d still probes) -- re-measured from the head; correction now %+.3f m",
                                         d, kCheckProbes, g_off_fix);
                }
            } else if (std::fabs(resid) <= kCheckM) {
                g_check_n = 0;
            }
        }
        if (got != SRC_UEVR) {
            // EXACT READINGS ONLY: the fallback (head in STAGE minus UEVR's head, two reads at
            // different times) can differ by a few cm in a fast squat, and a false re-base would hop
            // the view twice. It keeps the median alone, as before.
            if (exact && g_floor_known && g_off_n > 0 && got == g_active_src &&
                std::fabs(off - g_floor_off) > kRebaseStepM) {
                if (++g_off_step_n >= 2) {
                    g_frame_shift  += off - g_floor_off;
                    g_frame_shifted = true;
                    g_check_n = 0;   // the cross-check judges the new frame afresh
                    g_off_n = 0; g_off_i = 0;    // the median restarts in the new frame
                    g_off_step_n = 0;
                }
            } else {
                g_off_step_n = 0;
            }
            g_off_hist[g_off_i] = off;
            g_off_i = (g_off_i + 1) % 9;
            if (g_off_n < 9) ++g_off_n;
            g_floor_off   = median9();
            g_floor_known = true;
            g_resid       = resid;
            g_since_ok    = 0.0f;
            g_active_src  = got;
        } else if (g_since_ok > 5.0f) {
            g_active_src = SRC_UEVR;
            // UEVR's OpenVR runtime tracks in TrackingUniverseStanding, so its pose alone still
            // knows the floor there. On OpenXR (LOCAL pose space) it does not.
            g_floor_known = API::VR::is_openvr();
            if (g_floor_known) g_floor_off = 0.0f;
        }
    }

    if (g_active_src != g_logged_src && !source_pending()) {
        g_logged_src = g_active_src;
        if (g_active_src == SRC_UEVR) {
            hlog("HEIGHT: source = UEVR-pose (requested %s), floor %s. OpenXR: %s | OpenVR: %s",
                 src_name(g_cfg.height_src), g_floor_known ? "known (standing universe)" : "UNKNOWN",
                 g_xr.why, g_vr.why);
        } else {
            hlog("HEIGHT: source = %s (requested %s), UEVR pose-space floor offset %.3f m, residual %.3f m",
                 src_name(g_active_src), src_name(g_cfg.height_src), g_floor_off, g_resid);
        }
    }
}

// ---- world scale: UE cm per VR metre, from the shared reader -----------------------------------
float g_S = 100.0f;   // the last value seen, kept only to log a change

// Through the shared reader (core/WorldScale). This used to read VR_WorldScale itself and fall back
// to 1.0 on anything at or under 0.01 -- which is exactly what the cutscene mono collapse writes,
// so a collapsed cutscene reset S to 100 and the origin was solved against the wrong scale until
// the next read after it. The shared reader keeps the player's last good value instead.
float resolve_S() {
    return uevr_cm_per_metre();
}

// ---- E_game: the camera's height above the character's feet, three ways ----------------------
//
// ONE FILTER FOR ALL THREE, so the log compares measurements and not filters. A change of at most
// heightestep cm per tick is taken AT ONCE (walking, slopes, bob, the crouch camera: no lag). A
// larger jump is HELD until the new value has stayed within 2 cm for heightholdms -- a stair edge
// passing under the trace, the start of a jump or a fall, a trace that hit something passing by.
// Implausible raws (under 20 or over 400 cm, or no hit) hold as well.
struct EFilt {
    bool  have = false;
    float E = 0.0f;
    float cand = 0.0f;
    float cand_t = 0.0f;
    bool  raw_ok = false;
    float raw = 0.0f;
    bool  took = false;   // this tick's raw was accepted within the step (stable ground)
};

// Seconds left in which a jump in E_game is taken AT ONCE instead of held. Set by physical crouch on
// every crouch/stand edge, because that jump is one WE caused and know is real: the game camera
// moving to or from its crouch height. Held like a stair edge, it left the view up to the whole
// crouch drop below your head for heightholdms on every crouch (and as far above it on every stand)
// in absolute mode, since the origin was solved against the pre-crouch E. Predicted from this
// filter, not measured: if the crouch camera moves under heightestep per tick it was never held.
float g_e_follow_t = 0.0f;

void efilt(EFilt& f, bool ok, float raw, float dt) {
    f.took = false;
    f.raw_ok = ok && std::isfinite(raw) && raw >= heightcal::kMinE && raw <= heightcal::kMaxE;
    f.raw = ok ? raw : 0.0f;
    if (!f.raw_ok) return;
    if (!f.have) { f.E = raw; f.have = true; f.cand = raw; f.cand_t = 0.0f; f.took = true; return; }
    // Our own crouch edge: follow the camera. Not marked `took` -- the offset learners below want
    // stable ground, and a crouch transition is not that.
    if (g_e_follow_t > 0.0f) { f.E = raw; f.cand = raw; f.cand_t = 0.0f; return; }
    if (std::fabs(raw - f.E) <= g_cfg.height_e_step) {
        f.E = raw; f.cand = raw; f.cand_t = 0.0f; f.took = true;
        return;
    }
    if (std::fabs(raw - f.cand) <= 2.0f) f.cand_t += dt;
    else { f.cand = raw; f.cand_t = 0.0f; }
    if (f.cand_t * 1000.0f >= g_cfg.height_hold_ms) { f.E = raw; f.cand_t = 0.0f; }
}

EFilt g_etr, g_eblam, g_epawn;
heightcal::FloorHold g_floor_hold;         // the trace's E while his feet are off the traced floor
API::UObject* g_hold_pawn = nullptr;       // compared only
bool g_hold_logged = false;
float g_floor_z = 0.0f;                    // UE cm, from the trace
float g_blam_off = 0.0f;  bool g_blam_off_have = false;   // unit z (cm) minus floor z, learned
float g_pawn_off = 0.0f;  bool g_pawn_off_have = false;   // pawn root z minus floor z, learned
float g_unit_zcm = 0.0f;
float g_root_z = 0.0f;
float g_half = 0.0f;      bool g_half_ok = false;
int   g_e_used = 0, g_e_used_logged = -1;

// UE pawn capsule. Everything resolved by reflection; any gap leaves the capsule unused.
API::UObject* g_nocap_class = nullptr;     // a pawn class without one: UEVR caches no miss, and would search it every tick
API::UObject* g_cap_class_seen = nullptr;
int32_t       g_cap_ret = -1;
bool          g_cap_ret_double = false;
bool          g_cap_logged = false;

std::wstring fname_of(API::FField* f) {
    if (f == nullptr) return L"";
    auto* n = f->get_fname();
    return (n != nullptr) ? n->to_string() : L"";
}

bool pawn_capsule_half(API::UObject* pawn, float* out) {
    auto* pcls = (API::UObject*)pawn->get_class();
    if (pcls != nullptr && pcls == g_nocap_class) return false;
    auto** pp = pawn->get_property_data<API::UObject*>(L"CapsuleComponent");
    if (pp == nullptr) g_nocap_class = pcls;
    API::UObject* cap = (pp != nullptr) ? *pp : nullptr;
    if (cap == nullptr) {
        if (!g_cap_logged) { g_cap_logged = true; hlog("HEIGHT: pawn's CapsuleComponent is %s -- pawn feet use the learned offset", pp == nullptr ? "not there" : "null"); }
        return false;
    }
    auto* cls = cap->get_class();
    if (cls == nullptr) return false;
    if ((API::UObject*)cls != g_cap_class_seen) {
        g_cap_class_seen = (API::UObject*)cls;
        g_cap_ret = -1;
        std::wstring rclass;
        if (auto* fn = cls->find_function(L"GetScaledCapsuleHalfHeight")) {
            for (auto* f = fn->get_child_properties(); f != nullptr; f = f->get_next()) {
                if (fname_of(f) != L"ReturnValue") continue;
                auto* fc = f->get_class();
                auto* nm = (fc != nullptr) ? fc->get_fname() : nullptr;
                rclass = (nm != nullptr) ? nm->to_string() : L"";
                if (rclass == L"FloatProperty" || rclass == L"DoubleProperty") {
                    g_cap_ret = reinterpret_cast<API::FProperty*>(f)->get_offset();
                    g_cap_ret_double = (rclass == L"DoubleProperty");
                }
            }
        }
        hlog("HEIGHT: pawn capsule %p GetScaledCapsuleHalfHeight ReturnValue offset=%d (%ls)",
             (void*)cap, g_cap_ret, rclass.c_str());
    }
    if (g_cap_ret < 0 || g_cap_ret > 40) return false;
    alignas(16) uint8_t buf[64] = {0};
    cap->call_function(L"GetScaledCapsuleHalfHeight", buf);
    const double v = g_cap_ret_double ? *reinterpret_cast<double*>(buf + g_cap_ret)
                                      : (double)*reinterpret_cast<float*>(buf + g_cap_ret);
    if (!std::isfinite(v) || v <= 1.0 || v > 500.0) return false;
    *out = (float)v;
    return true;
}

bool actor_location(API::UObject* obj, Vec3* out) {
    alignas(16) uint8_t buf[64] = {0};
    obj->call_function(L"K2_GetActorLocation", buf);
    const auto* d = reinterpret_cast<const double*>(buf);
    if (!std::isfinite(d[0]) || !std::isfinite(d[1]) || !std::isfinite(d[2])) return false;
    if (d[0] == 0.0 && d[1] == 0.0 && d[2] == 0.0) return false;
    *out = Vec3{(float)d[0], (float)d[1], (float)d[2]};
    return true;
}

void measure_e(const Vec3& cam, bool active, API::UObject* const* ignore, int n_ignore, float dt) {
    if (!active) return;   // hold all three

    // 1: downward trace from the camera.
    Vec3 imp{};
    const Vec3 down{cam.x, cam.y, cam.z - g_cfg.height_trace_max};
    bool hit = kismet_line_trace(cam, down, ignore, n_ignore, g_cfg.height_trace_channel, &imp);
    // Begun inside a blocking mesh (a lift's push zone), it answers with its own start: an eye height of 0.
    if (hit && !(cam.z - imp.z >= heightcal::kMinE && cam.z - imp.z <= heightcal::kMaxE)) hit = false;

    auto* pawn = reinterpret_cast<API::UObject*>(API::get()->get_local_pawn(0));
    if (pawn != g_hold_pawn) { g_hold_pawn = pawn; g_floor_hold.reset(); g_pawn_off_have = false; }
    Vec3 root{};
    const bool root_ok = pawn != nullptr && actor_location(pawn, &root);
    if (!root_ok) g_floor_hold.reset();
    const float raw = cam.z - imp.z, over_root = cam.z - root.z;
    const bool on_floor = g_floor_hold.on_floor(hit, raw, g_etr.have, g_etr.E, root_ok && g_pawn_off_have,
                                                root.z - g_pawn_off - imp.z, root.z - imp.z, g_e_follow_t > 0.0f, dt);
    if (on_floor) {
        if (hit) g_floor_z = imp.z;
        if (g_floor_hold.relearn) { g_pawn_off_have = false; g_etr.E = raw; }
        efilt(g_etr, hit, raw, dt);
        if (root_ok && g_etr.have) g_floor_hold.took(g_etr.E, over_root);
    } else {
        // In the air, or over a floor that is not his: carried, and no sample for the learners below.
        g_etr.E = clampf(g_floor_hold.carried(over_root), 20.0f, 400.0f);
        g_etr.cand = g_etr.E; g_etr.cand_t = 0.0f;
        g_etr.took = g_etr.raw_ok = false;
        g_etr.raw = hit ? raw : 0.0f;
    }
    if (g_floor_hold.off_floor != g_hold_logged) {
        g_hold_logged = g_floor_hold.off_floor;
        if (g_cfg.height_log >= 2)
            hlog("HEIGHT: %s (E %.1f cm, traced %.1f cm%s)", g_hold_logged ? "off the floor -- the eye height is carried"
                 : "on the floor again", g_etr.E, raw, hit ? "" : ", nothing hit");
    }

    // 2: the Blam biped's world position (+0x20, Blam units) and an offset to the feet.
    const bool blam_ok = g_unit_pvalid.load(std::memory_order_relaxed);
    g_unit_zcm = g_unit_pz.load(std::memory_order_relaxed) * g_cfg.height_biped_scale;
    if (blam_ok && g_etr.took) {
        const float o = g_unit_zcm - g_floor_z;
        if (!g_blam_off_have) { g_blam_off = o; g_blam_off_have = true; }
        else g_blam_off += (o - g_blam_off) * clampf(dt / 1.0f, 0.0f, 1.0f);
    }
    const bool blam_have_off = (g_cfg.height_biped_feet != 0.0f) || g_blam_off_have;
    const float blam_off = (g_cfg.height_biped_feet != 0.0f) ? g_cfg.height_biped_feet : g_blam_off;
    efilt(g_eblam, blam_ok && blam_have_off, cam.z - (g_unit_zcm - blam_off), dt);

    // 3: the UE pawn root, minus the capsule half-height (or a learned / configured offset).
    bool pawn_ok = false;
    float pawn_off = 0.0f;
    if (pawn != nullptr) {
        if (root_ok) {
            g_root_z = root.z;
            g_half_ok = pawn_capsule_half(pawn, &g_half);
            if (g_etr.took) {
                const float o = g_root_z - g_floor_z;
                if (!g_pawn_off_have) { g_pawn_off = o; g_pawn_off_have = true; }
                else g_pawn_off += (o - g_pawn_off) * clampf(dt / 1.0f, 0.0f, 1.0f);
            }
            if (g_cfg.height_pawn_feet != 0.0f) { pawn_off = g_cfg.height_pawn_feet; pawn_ok = true; }
            else if (g_half_ok)                 { pawn_off = g_half;                 pawn_ok = true; }
            else if (g_pawn_off_have)           { pawn_off = g_pawn_off;             pawn_ok = true; }
        }
    }
    efilt(g_epawn, pawn_ok, cam.z - (g_root_z - pawn_off), dt);
}

const char* e_name(int i) {
    switch (i) { case 1: return "trace"; case 2: return "blam"; case 3: return "pawn"; default: return "none"; }
}

EFilt* e_filter(int i) {
    switch (i) { case 1: return &g_etr; case 2: return &g_eblam; case 3: return &g_epawn; default: return nullptr; }
}

// Returns the selected E, falling back in order when the selected one has never measured.
bool pick_e(float* out) {
    int want = (g_cfg.height_eye >= 1 && g_cfg.height_eye <= 3) ? g_cfg.height_eye : 1;
    int used = 0;
    if (e_filter(want)->have) used = want;
    else for (int i = 1; i <= 3; ++i) if (e_filter(i)->have) { used = i; break; }
    if (used != g_e_used_logged) {
        g_e_used_logged = used;
        if (used == 0) hlog("HEIGHT: no E_game measurement yet (heighteye=%d)", want);
        else if (used != want) hlog("HEIGHT: E_game from %s -- requested %s has not measured", e_name(used), e_name(want));
        else hlog("HEIGHT: E_game from %s", e_name(used));
    }
    g_e_used = used;
    if (used == 0) return false;
    *out = e_filter(used)->E;
    return true;
}

// ---- eyes mode (the standing head mapped to the character's eyes) -----------------------------
struct Sample { float t; float y; };

std::vector<float>  g_win;
float               g_win_t = 0.0f;
std::deque<Sample>  g_ring;
float               g_clock = 0.0f;
bool                g_have_H = false;
float               g_H = 0.0f;
float               g_low_persist = 0.0f;
float               g_cont_timer = 0.0f;

float percentile(std::vector<float> v, float q) {
    if (v.empty()) return 0.0f;
    std::sort(v.begin(), v.end());
    size_t i = (size_t)std::floor(q * (float)(v.size() - 1) + 0.5f);
    if (i >= v.size()) i = v.size() - 1;
    return v[i];
}

void accept_H(float cand, const char* how, size_t n, float secs) {
    const bool had = g_have_H;
    const float prev = g_H;
    g_H = cand;
    g_have_H = true;
    hlog("HEIGHT EYES CAL (%s): standing head at UEVR y %.3f%s, %zu samples over %.1f s%s", how, cand,
         g_floor_known ? " (floor known)" : " (floor unknown)", n, secs, had ? "" : " -- first calibration");
    if (had) hlog("HEIGHT EYES CAL: changed by %+.3f m", cand - prev);
}

// ---- state shared by the modes ----------------------------------------------------------------
Vec3  g_prev{};
bool  g_have_prev = false;
float g_vy = 0.0f, g_vl = 0.0f;
bool  g_key_prev = false;
std::atomic<bool> g_menu_req{false};

// One-shot capture for a calibration: seated offset (0.5 s) or eyes H (1 s).
float              g_cap_t = -1.0f;
int                g_cap_mode = -1;
const char*        g_cap_why = "";
std::vector<float> g_cap_s;

int   g_cfg_mode_prev = -1;
int   g_eff_mode = -1;
bool  g_auto_seated = false;
bool  g_autoseat_done = false;
int   g_autoseat_cfg_prev = -1;
std::vector<float> g_seat_s;
float g_seat_t = 0.0f;

bool  g_have_O = false;
float g_O = 0.0f, g_T = 0.0f, g_head0 = 0.0f;

bool  g_have_out = false;
bool  g_slew = false;
float g_out = 0.0f;
float g_log_t = 0.0f;
std::string g_status;
std::chrono::steady_clock::time_point g_last_call{};
bool  g_leash_seen = false;   // heightleash held the view at least once since the last status line
bool  g_cap_seen   = false;   // heightcap held it (the per-tick fallback only)
// heightcap as a FIXED offset: real metres taken off your head height so your measured standing head
// lands at the character's standing eye plus heightcap. Moves only when the standing height or his eye
// is re-measured, and then slowly; never with the head, so nothing is re-pinned per tick.
float g_cap_off_m  = 0.0f;
bool  g_cap_fixed  = false;   // this tick's target used it
bool  g_cap_pinned = false;   // the per-tick cap ran last (no standing height yet): the fixed offset takes over from it

// ---- PHYSICAL CROUCH (heightcrouch) -- see the block in height_tick. Game thread, except the two
// atomics, which the XInput hook reads.
bool               g_pc_can = false;        // every gate open this tick, `active` included
bool               g_pc_on = false;         // latched crouch state, with the band as hysteresis
bool               g_pc_have_ref = false;
float              g_pc_ref = 0.0f;         // standing head height above the real floor, metres
std::vector<float> g_pc_win;                // still, standing head_abs samples for the reference
float              g_pc_win_t = 0.0f;
std::atomic<bool>      g_pc_want{false};    // tick -> XInput hook: hold crouch
std::atomic<long long> g_pc_stamp_ms{0};    // when the tick last said so (a stale request is ignored)
bool               g_pc_stick_latched = false;   // the stick took over from physical crouch; standing re-arms

// ---- THE CROUCH YOU ASK FOR WITH THE STICK (heightstickcrouch) -- see the block before TARGET.
std::atomic<bool>      g_stick_crouch{false};    // XInput hook -> tick: the player's OWN crouch input is held
std::atomic<long long> g_stick_crouch_ms{0};
bool  g_sc_prev      = false;   // last tick's stick crouch, for its edges
bool  g_sc_own       = false;   // the stick's crouch owns the view: from a press until he is SEEN standing
float g_sc_quiet_t   = 0.0f;    // how long E has sat still at the standing eye since the stick was let go
float g_sc_quiet_ref = 0.0f;    // E when that run began: a crouch camera still on its way down is not still
bool  g_e_stand_have = false;
float g_e_stand      = 0.0f;    // the character's STANDING eye height: E_game while nothing crouches him, UE cm
float g_e_stand_away_t = 0.0f;  // how long E has disagreed with it by more than the tolerance
heightcal::SteadyEye g_cap_eye;  // ...held still, for heightcap's fixed offset
bool  g_esolve_stand_prev = false;
float g_esolve_last  = 0.0f;    // the E the last solve used -- for continuity when its source switches
float g_esolve_off0  = 0.0f;    // the continuity offset at the last switch, eased out to 0, UE cm
float g_esolve_bt    = 1.0f;    // seconds since that switch
bool  g_pc_watch     = false;   // physical crouch just let go: is he seen standing after it? (log only)
float g_pc_watch_t   = 0.0f;

// The highest the crouch line goes, as a fraction of your standing head. Much higher and
// looking down at the floor would crouch you.
constexpr float kPcLineMax = 0.85f;

// The physical crouch line, real metres above the floor. heightcrouchfrac > 0 (the default, 0.8): that
// fraction of your standing head. 0 = AUTO: the head height at which your view would sink below the
// character's standing eye less heightleash -- exactly where the leash would start holding it. The
// character then crouches as your view reaches him, instead of after a stretch of ducking with the
// view held still. It also adapts to your height against his. Never below 0.5 of your standing head,
// so a very low character eye cannot demand a squat.
//
// Both rise by what heightcap takes off your view. A lowered view reaches the leash that much sooner,
// so a line left where it was would add the same distance to the stretch with the view held still.
// Limited to kPcLineMax (or to your own heightcrouchfrac, if that is higher): for a tall player the
// offset alone would put the line at their standing height.
float pc_line(float K) {
    const float ref = g_pc_ref;
    const float cap = g_cap_fixed ? g_cap_off_m : 0.0f;
    if (g_cfg.height_crouch_frac > 0.0f) {
        const float frac = g_cfg.height_crouch_frac;
        return (std::min)(frac * ref + cap, (std::max)(frac, kPcLineMax) * ref);
    }
    if (!g_e_stand_have || !(K > 0.0f)) return 0.5f * ref;   // his eye not measured yet: deliberately deep
    const float give = (g_cfg.height_leash > 0.0f) ? g_cfg.height_leash : 0.0f;
    return clampf((g_e_stand - give) / K + cap, 0.5f * ref, kPcLineMax * ref);
}

long long steady_ms() {
    return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

void pc_reset(const char* why) {
    g_pc_have_ref = false;
    g_pc_ref = 0.0f;
    g_pc_stick_latched = false;   // the line it waited on is gone with the reference
    g_pc_win.clear();
    g_pc_win_t = 0.0f;
    hlog("HEIGHT CROUCH: standing height forgotten (%s) -- stand still for %.0f s to re-measure it",
         why, g_cfg.height_window_s);
}

bool uevr_menu_open() {
    auto* p = API::get()->param();
    return p != nullptr && p->functions != nullptr && p->functions->is_drawing_ui != nullptr &&
           p->functions->is_drawing_ui();
}

void start_capture(int mode, const char* why) {
    g_cap_t = 0.0f;
    g_cap_mode = mode;
    g_cap_why = why;
    g_cap_s.clear();
    hlog("HEIGHT: calibration capture started (%s, %s) -- hold still for %.1f s", mode_name(mode), why,
         mode == MODE_SEATED ? 0.5f : 1.0f);
}

}  // namespace

bool height_request_calibrate() {
    g_menu_req.store(true, std::memory_order_relaxed);
    return true;
}

std::string height_status_line() {
    return (g_cfg.height_cal != 0) ? g_status : std::string();
}

bool height_tick(const Vec3& hmd, float so_y, bool active, bool key_focus, float dt,
                 API::UObject* const* ignore, int n_ignore, float* out_y) {
    const auto now = std::chrono::steady_clock::now();
    if (g_last_call.time_since_epoch().count() != 0 &&
        std::chrono::duration<float>(now - g_last_call).count() > 1.0f) {
        g_have_out = false;   // re-enabled after a gap: slew from where the origin is now
        g_have_prev = false;
    }
    g_last_call = now;
    if (!(dt > 0.0f) || dt > 0.5f) dt = 0.0f;
    g_clock += dt;

    update_source(hmd.y, dt);

    // A RE-BASED TRACKING SPACE (see update_source): move everything held in UEVR's pose frame by the
    // step, so the same physical height keeps the same view height. A physical height is
    // y + floor_off, so when floor_off (UEVR's pose origin above the floor) grows by d, every held y
    // must shrink by d -- the held origin above all, which is what the Pelican showed.
    if (g_frame_shifted) {
        const float d = g_frame_shift;
        g_frame_shifted = false;
        g_frame_shift = 0.0f;
        if (g_have_out) g_out -= d;
        if (g_have_H) g_H -= d;
        // Eyes-mode samples and an eyes capture were taken in the old frame: drop them to re-learn.
        g_win.clear(); g_win_t = 0.0f; g_ring.clear(); g_low_persist = 0.0f;
        g_pc_win.clear(); g_pc_win_t = 0.0f;
        // The head height itself was wrong: what was measured with it goes too, or a standing height taken too high
        // (it only ever rises) leaves him crouched under a head that can never reach the line.
        if (g_shift_is_check) {
            if (g_pc_have_ref) pc_reset("the head height was corrected");
            g_have_O = false;
        }
        if (g_cap_t >= 0.0f && g_cap_mode == MODE_EYES) { g_cap_t = -1.0f; g_cap_s.clear(); }
        g_have_prev = false;   // the head's y jumped with the frame, not with the head
        if (!g_shift_is_check)
            API::get()->log_info("[Halo-CampE-UEVR] HEIGHT: the tracking space was re-based (a recenter) -- "
                                 "UEVR's pose origin is now %+.3f m from where it was above the floor, and the "
                                 "%s view height moved with it (head cross-check residual %+.3f m before it)",
                                 d, g_have_out ? "held" : "calibrated", g_resid);
        g_shift_is_check = false;
    }

    // Every tick: the shared reader caches for 2 s on its own, so the 2 s timer that used to sit here
    // only stacked a second delay on a scale change. One atomic load and a time check.
    {
        const float s = resolve_S();
        if (std::fabs(s - g_S) > 0.01f) {
            hlog("HEIGHT: world scale %.1f UE cm per VR metre (100 x VR_WorldScale)", s);
            g_S = s;
        }
    }
    const float S = g_S;
    const float K = (g_cfg.height_scale == 1) ? 100.0f : S;

    // STILL: a head settling at one height, not one moving through it. Filtered speeds, ~150 ms.
    if (g_have_prev && dt > 0.0f) {
        const float vy = std::fabs(hmd.y - g_prev.y) / dt;
        const float lx = hmd.x - g_prev.x, lz = hmd.z - g_prev.z;
        const float vl = std::sqrt(lx * lx + lz * lz) / dt;
        const float a = clampf(dt / 0.15f, 0.0f, 1.0f);
        g_vy += (vy - g_vy) * a;
        g_vl += (vl - g_vl) * a;
    }
    g_prev = hmd;
    g_have_prev = true;
    const bool still = (g_vy < 0.12f) && (g_vl < 0.6f);
    g_head_still = still && g_have_prev;
    const bool pending = source_pending();
    const float head_abs = hmd.y + g_floor_off;

    Vec3 cam{};
    const bool have_cam = eye_body_world(&cam);
    if (have_cam) measure_e(cam, active, ignore, n_ignore, dt);
    float E = 0.0f;
    const bool have_E = pick_e(&E);

    // ---- MODE -----------------------------------------------------------------------------------
    const int cfg_mode = (g_cfg.height_mode >= 0 && g_cfg.height_mode <= 2) ? g_cfg.height_mode : 0;
    if (cfg_mode != g_cfg_mode_prev || g_cfg.height_auto_seat != g_autoseat_cfg_prev) {
        if (g_cfg_mode_prev != -1) hlog("HEIGHT: heightmode %s -> %s", mode_name(g_cfg_mode_prev), mode_name(cfg_mode));
        if (cfg_mode == MODE_SEATED && g_cfg_mode_prev != MODE_SEATED) g_have_O = false;   // switched to seated: calibrate now
        g_cfg_mode_prev = cfg_mode;
        g_autoseat_cfg_prev = g_cfg.height_auto_seat;
        g_auto_seated = false;
        g_autoseat_done = false;
        g_seat_s.clear();
        g_seat_t = 0.0f;
    }

    // AUTO-SEAT: ONE SHOT, at the first on-foot moment with a known floor. Accumulates heightseatdwell
    // seconds of STILL head samples; seated when their 90th percentile is under heightseatbelow.
    // Never re-evaluated mid-session, so a crouch later cannot trigger it.
    if (cfg_mode == MODE_ABSOLUTE && g_cfg.height_auto_seat != 0 && !g_autoseat_done && g_floor_known && !pending) {
        if (active && still) { g_seat_s.push_back(head_abs); g_seat_t += dt; }
        if (g_seat_t >= g_cfg.height_seat_dwell && g_seat_s.size() >= 10) {
            const float p90 = percentile(g_seat_s, 0.9f);
            g_autoseat_done = true;
            if (p90 < g_cfg.height_seat_below) {
                g_auto_seated = true;
                g_have_O = false;
                hlog("HEIGHT: AUTO-SEAT -> seated: resting head P90 %.3f m < heightseatbelow %.2f m over %.1f s still",
                     p90, g_cfg.height_seat_below, g_seat_t);
            } else {
                hlog("HEIGHT: AUTO-SEAT -> standing: resting head P90 %.3f m >= heightseatbelow %.2f m over %.1f s still",
                     p90, g_cfg.height_seat_below, g_seat_t);
            }
            g_seat_s.clear();
        }
    }

    int eff = cfg_mode;
    if (eff == MODE_ABSOLUTE && g_auto_seated) eff = MODE_SEATED;
    const char* why = (eff == cfg_mode) ? "heightmode" : "auto-seat";
    if (eff != MODE_EYES && !g_floor_known) {
        if (pending) { eff = -1; why = "floor source still probing"; }
        else { eff = MODE_EYES; why = "floor UNKNOWN (UEVR pose only) -- fallback"; }
    }
    if (eff != g_eff_mode) {
        hlog("HEIGHT MODE: %s -> %s (%s)", mode_name(g_eff_mode), mode_name(eff), why);
        g_eff_mode = eff;
        g_slew = true;
        g_cap_t = -1.0f;
    }

    // ---- CALIBRATION TRIGGERS: the key (never while UEVR's own menu is open) and the menu button.
    bool req = g_menu_req.exchange(false, std::memory_order_relaxed);
    const bool key_down = key_focus && g_cfg.height_key != 0 && (GetAsyncKeyState(g_cfg.height_key) & 0x8000) != 0;
    if (key_down && !g_key_prev) {
        if (uevr_menu_open()) hlog("HEIGHT: key ignored -- UEVR's menu is open");
        else req = true;
    }
    g_key_prev = key_down;
    if (req) {
        if (eff == MODE_SEATED)    start_capture(MODE_SEATED, "recalibrate");
        else if (eff == MODE_EYES) start_capture(MODE_EYES, "recalibrate");
        // The view height needs no calibration here (the floor defines it), but physical crouch's
        // line is a fraction of your STANDING height, and that is the one thing worth re-measuring.
        else if (eff == MODE_ABSOLUTE && (g_cfg.height_crouch != 0 || g_cfg.height_cap >= 0.0f)) pc_reset("recalibrate");
        else hlog("HEIGHT: recalibrate in %s mode -- nothing to calibrate (the floor defines the height)", mode_name(eff));
    }
    if (eff == MODE_SEATED && !g_have_O && g_cap_t < 0.0f) start_capture(MODE_SEATED, "entering seated");

    if (g_cap_t >= 0.0f) {
        g_cap_s.push_back(g_cap_mode == MODE_SEATED ? head_abs : hmd.y);
        g_cap_t += dt;
        const float need = (g_cap_mode == MODE_SEATED) ? 0.5f : 1.0f;
        if (g_cap_t >= need && g_cap_s.size() >= 5) {
            const float med = percentile(g_cap_s, 0.5f);
            if (g_cap_mode == MODE_SEATED) {
                const bool cfg_target = g_cfg.height_seat_target > 0.0f;
                if (cfg_target || have_E) {
                    g_head0 = med;
                    g_T = cfg_target ? g_cfg.height_seat_target : E;
                    g_O = g_T - K * g_head0;
                    g_have_O = true;
                    g_slew = true;
                    g_cap_t = -1.0f;
                    hlog("HEIGHT SEATED CAL (%s): head %.3f m above floor, target %.1f cm (%s), offset %+.1f cm",
                         g_cap_why, g_head0, g_T, cfg_target ? "heightseattarget" : "character eye height E_game", g_O);
                }
                // else: keep capturing until E_game measures (target defaults to it)
            } else {
                accept_H(med, g_cap_why, g_cap_s.size(), g_cap_t);
                g_cap_t = -1.0f;
                g_slew = true;
                g_win.clear(); g_win_t = 0.0f; g_ring.clear(); g_low_persist = 0.0f;
            }
            if (g_cap_s.size() > 4096) g_cap_s.clear();
        }
    }

    // ---- EYES: window / continuous learner for H (unchanged from the first build) -----------------
    if (eff == MODE_EYES) {
        const bool sampling = active && still && g_cap_t < 0.0f;
        const int smode = g_cfg.height_sample;
        if (smode != 2 && !g_have_H) {
            if (sampling) { g_win.push_back(hmd.y); g_win_t += dt; }
            if (g_win.size() > 4096) { g_win.erase(g_win.begin(), g_win.begin() + 2048); g_win_t *= 0.5f; }
            if (g_win_t >= g_cfg.height_window_s && g_win.size() >= 10) {
                accept_H(percentile(g_win, 0.9f), "window", g_win.size(), g_win_t);
                g_win.clear();
                g_win_t = 0.0f;
                g_slew = true;
            }
        }
        if (smode == 1 && g_have_H) {
            if (sampling) g_ring.push_back(Sample{g_clock, hmd.y});
            while (!g_ring.empty() && g_clock - g_ring.front().t > g_cfg.height_window_s) g_ring.pop_front();
            g_cont_timer += dt;
            if (g_cont_timer >= 1.0f) {
                const float step = g_cont_timer;
                g_cont_timer = 0.0f;
                if (g_ring.size() >= 10 && (g_ring.back().t - g_ring.front().t) >= 0.5f * g_cfg.height_window_s) {
                    std::vector<float> ys;
                    ys.reserve(g_ring.size());
                    for (const auto& s : g_ring) ys.push_back(s.y);
                    const float cand = percentile(std::move(ys), 0.9f);
                    if (cand > g_H + 0.01f) {
                        g_H += (std::min)(cand - g_H, 0.05f * step);
                        g_low_persist = 0.0f;
                    } else if (cand < g_H - 0.01f && cand >= g_H - g_cfg.height_band) {
                        g_low_persist += step;
                        if (g_low_persist >= 30.0f) g_H -= (std::min)(g_H - cand, 0.01f * step);
                    } else {
                        g_low_persist = 0.0f;
                    }
                }
            }
        }
    }
    // ---- PHYSICAL CROUCH (heightcrouch) ----------------------------------------------------------
    //
    // Crouching in this game is a BUTTON, and it moves the simulated player -- the hitbox, what you
    // fit under, where you are shot from -- while ducking in the room only ever moved the camera
    // (the leash note in Config.hpp makes exactly that point). This joins them: below
    // the crouch line (pc_line: heightcrouchfrac of your standing head height, raised by what heightcap
    // takes off your view) the crouch button is held for you, and it is let go once you rise
    // heightcrouchband above that line. The band is what stops it chattering while your head hovers
    // at the line.
    //
    // ABSOLUTE MODE WITH A KNOWN FLOOR ONLY. A fraction of your height needs the floor: in eyes mode
    // the pose origin is not the floor, and seated there is nothing to crouch from. Any closed gate
    // releases the button rather than guessing.
    //
    // THE STANDING REFERENCE IS LEARNED, and only ever RISES: the 90th percentile of still, on-foot
    // head heights over heightwindow seconds, not sampled while crouched. So a session that starts
    // crouched corrects itself the first time you stand still, and a long crouch cannot drag the
    // line down after it. Calibrate height (or heightkey) forgets it and re-learns.
    //
    // Scale-free: head_abs and the reference are both real metres above the real floor, so the
    // fraction is of your height whatever VR_WorldScale is. Only heightcap's share of the line depends
    // on the scale, because the scale decides how far above his eye your view would stand.
    // The player's OWN crouch input -- the stick-down remap or a bound crouch button -- as the XInput hook
    // saw it BEFORE physical crouch added its own press, so this is never us. Stale after 250 ms.
    const long long sc_age = steady_ms() - g_stick_crouch_ms.load(std::memory_order_relaxed);
    const bool stick_crouch  = active && sc_age >= 0 && sc_age < 250 &&
                               g_stick_crouch.load(std::memory_order_relaxed);
    const bool stick_press   = stick_crouch && !g_sc_prev;
    const bool stick_release = !stick_crouch && g_sc_prev;
    g_sc_prev = stick_crouch;
    // Taken here, before physical crouch below, so a press hands over from it on the same tick. What
    // ends it is in the stick block before TARGET: seeing him stand, not letting go of the stick. Only
    // with a standing eye to solve against -- and since that is not learned while the stick owns the
    // view, taking it without one could never end.
    if (g_cfg.height_stick_crouch == 0) g_sc_own = false;
    else if (stick_press && g_e_stand_have) {
        if (!g_sc_own) hlog("HEIGHT STICK: crouch pressed -- the view shows his crouch (E %.1f cm, standing eye %.1f cm)",
                            have_E ? E : -1.0f, g_e_stand);
        g_sc_own = true;
        g_sc_quiet_t = 0.0f;
    }
    if (stick_release && g_sc_own)
        hlog("HEIGHT STICK: released -- his crouch stays in the view until he is seen standing (E %.1f cm)",
             have_E ? E : -1.0f);

    // Not while a floor step is unconfirmed (g_off_step_n): until it is, head_abs is off by the step,
    // and a recenter pressed higher than the last would read as a crouch for a second.
    // The standing height is heightcap's too, so it is learned with physical crouch off as well.
    const bool ref_can = (g_cfg.height_crouch != 0 || g_cfg.height_cap >= 0.0f) && active && eff == MODE_ABSOLUTE &&
                         g_floor_known && !pending && g_off_step_n == 0;
    g_pc_can = ref_can && g_cfg.height_crouch != 0;
    if (ref_can && still && !g_pc_on) {
        g_pc_win.push_back(head_abs);
        g_pc_win_t += dt;
        if (g_pc_win_t >= g_cfg.height_window_s && g_pc_win.size() >= 10) {
            const float p90 = percentile(g_pc_win, 0.9f);
            g_pc_win.clear();
            g_pc_win_t = 0.0f;
            // A standing head, not a seated or crouched one mistaken for the reference.
            if (p90 >= 0.9f && p90 <= 2.4f && (!g_pc_have_ref || p90 > g_pc_ref + 0.005f)) {
                g_pc_ref = p90;
                g_pc_have_ref = true;
                const float line = pc_line(K);
                hlog("HEIGHT CROUCH: standing head %.3f m above the floor -> crouch below %.3f m, stand above %.3f m%s",
                     g_pc_ref, line, line + g_cfg.height_crouch_band,
                     g_cfg.height_cap >= 0.0f ? " (both rise as heightcap lowers the view; the status line shows them live)" : "");
            }
        }
        if (g_pc_win.size() > 4096) { g_pc_win.clear(); g_pc_win_t = 0.0f; }
    }
    const bool pc_was = g_pc_on;
    if (g_pc_can && g_pc_have_ref) {
        const float line = pc_line(K);
        // THE STICK TAKES OVER. Both press one button, so while physical crouch holds it a stick press
        // changes nothing -- which is how sitting down locked the stick out: a seated head sits at or
        // under the line, physical crouch held the button, and the stick had nothing left to add. So a
        // stick press while physical crouch holds hands the crouch to the stick and PAUSES physical
        // crouch until you physically stand back up (above the line plus the band). The most recent
        // deliberate input wins; standing up is deliberate too, and re-arms it. The button stays down
        // across the hand-over (the stick holds it before we let go), so the game sees no new press --
        // which is also what keeps it from standing him up when its crouch is a TOGGLE.
        if (stick_press && g_pc_on) {
            g_pc_on = false;
            g_pc_stick_latched = true;
            hlog("HEIGHT CROUCH: the stick took over -- physical crouch paused until you stand up");
        }
        if (g_pc_stick_latched && head_abs > line + g_cfg.height_crouch_band) {
            g_pc_stick_latched = false;
            hlog("HEIGHT CROUCH: stood up -- physical crouch re-armed");
        }
        // Not while the stick's crouch owns the view: he is crouched already, and under a toggle crouch
        // (the game's default) our press would stand him up instead. Ducking then only lowers the view,
        // which heightleash holds at his eye.
        if (!g_pc_on && !g_pc_stick_latched && !g_sc_own && head_abs < line) {
            g_pc_on = true;
            hlog("HEIGHT CROUCH: head %.3f m < %.3f m -- crouching", head_abs, line);
        } else if (g_pc_on && head_abs > line + g_cfg.height_crouch_band) {
            g_pc_on = false;
            hlog("HEIGHT CROUCH: head %.3f m > %.3f m -- standing", head_abs, line + g_cfg.height_crouch_band);
        }
    } else {
        g_pc_on = false;   // any gate closed: never leave the button held
        // The stick's hand-over SURVIVES a closed gate -- a pause menu, a cutscene, a seat, death, a
        // recenter probe. Only standing up past the line ends it, and a closed gate cannot see you
        // stand. Clearing it here re-crouched a seated player on the first tick after every pause
        // menu (head still under the line, latch gone, 2026-09-28 log: IN_MENU 1 -> 0, then
        // "crouching" 14 ms later). Dropped only when physical crouch itself cannot run.
        if (g_cfg.height_crouch == 0 || eff != MODE_ABSOLUTE) g_pc_stick_latched = false;
    }
    // Every edge -- a release forced by a menu or a vehicle included -- moves the game camera, so E
    // follows it at once for a moment (see g_e_follow_t). Spent only while E is being measured, so a
    // release that happens in a menu is still honoured on the first on-foot ticks after it.
    if (g_pc_on != pc_was) g_e_follow_t = 0.6f;
    if (active && g_e_follow_t > 0.0f) g_e_follow_t -= dt;
    // Does letting go of the button stand him up? With the game's controller crouch set to hold, or
    // a toggle that treats a long press as a hold, yes. With a plain toggle he stays down, and this
    // feature would stand him up on every OTHER duck instead. Nothing acts on it yet -- it is logged,
    // at heightlog=1, so a headset session can say which one this game does.
    if (pc_was && !g_pc_on && !g_pc_stick_latched) { g_pc_watch = true; g_pc_watch_t = 0.0f; }
    if (g_pc_on) g_pc_watch = false;
    if (g_pc_watch && active && have_E && g_e_stand_have) {
        g_pc_watch_t += dt;
        if (g_pc_watch_t >= 1.5f) {
            g_pc_watch = false;
            if (E < 0.88f * g_e_stand)
                hlog("HEIGHT CROUCH: let go 1.5 s ago but he still looks crouched (E %.1f cm, standing eye %.1f cm) -- "
                     "is the game's controller crouch a toggle? (Settings > Controller > Hold to crouch)", E, g_e_stand);
            else
                hlog("HEIGHT CROUCH: let go, and he stood up (E %.1f cm)", E);
        }
    }
    g_pc_want.store(g_pc_on, std::memory_order_relaxed);
    g_pc_stamp_ms.store(steady_ms(), std::memory_order_relaxed);

    // ---- THE CROUCH YOU ASK FOR WITH THE STICK (heightstickcrouch) --------------------------------
    //
    // Absolute mode pins the view to your real head: the solve below subtracts the character's eye
    // height E, so whatever the game camera does cancels out. For a PHYSICAL crouch that is right --
    // your head already went down, and the camera's crouch drop must not add a second one. For a
    // STICK crouch it is wrong: you are standing, you asked the game to crouch, and the view should go
    // down with him. It did, briefly -- E's filter HOLDS a jump for heightholdms, so the view dropped
    // with the camera for ~0.4 s -- and then the new E landed and the view POPPED back to your standing
    // height, the character still crouched. Seated, the same cancelling meant a stick crouch never
    // showed at all.
    //
    // So while the stick's crouch owns the view (g_sc_own), the solve uses the character's STANDING
    // eye (g_e_stand) instead of the measured one. The camera's own crouch animation then passes
    // straight into the view -- at render rate, since only the solve's reference is frozen, not the
    // camera -- and so does his standing back up.
    //
    // WHAT ENDS IT IS SEEING HIM STAND, NOT LETTING GO OF THE STICK. This game's controller crouch is a
    // TOGGLE by default (Settings > Controller > Hold to crouch is off): a flick crouches him and he
    // STAYS down after the stick comes back. The first version ended on the release, plus a settle that
    // waited for E to return to the standing value -- and at the release E was still HELD at that value
    // by its own filter (the camera was mid-drop), so the settle ended on the spot, the filter let the
    // crouched E through ~0.4 s later, and the view popped back up with him still crouched: the very
    // pop this block exists to remove. So ownership now lasts until E has sat STILL, as a sample the
    // filter took, within kStandTol of the standing eye for kQuietS -- which is true only once he is
    // standing and the filter has caught up. Hold or toggle, whichever the player chose: the same
    // test, since both end with him standing. A press the game ignored ends the same way, at once.
    //
    // g_e_stand is the last E measured while nothing crouches the character and the filter took the
    // sample as stable ground -- so it follows slopes and stairs while you walk -- and it is not
    // learned while any crouch owns the view, so a release can never teach it a crouched eye (the first
    // version learned it on the release tick itself, before the settle began). A jump in it bigger than
    // kStandTol must persist kStandAwayS before it is believed: a crouch nothing here knows about, a
    // ledge or a crate under the trace. Any switch of the solve's source carries the old value and
    // eases the difference out over kSolveBlendS (smoothstep: no step in speed at either end), so a
    // switch that really is a jump -- the stick taking over from physical crouch -- reads as a crouch.
    constexpr float kSolveBlendS = 0.35f;   // s
    constexpr float kQuietS      = 0.2f;    // s
    constexpr float kStandAwayS  = 5.0f;    // s
    // "At the standing eye": 12% of it, ~23 cm for Chief. His crouched eye is ~32% lower (camera
    // heights 0.42 vs 0.62 world units, from the biped tag), and pitching the camera down raises it by
    // up to ~8% (the tag's camera offset), so this is inside a crouch and outside the pitch.
    const float kStandTol = 0.12f * g_e_stand;
    const EFilt* ef = e_filter(g_e_used);
    const bool e_took = active && have_E && ef != nullptr && ef->took;
    if (g_sc_own && !stick_crouch && e_took && g_e_stand_have && std::fabs(E - g_e_stand) < kStandTol) {
        if (g_sc_quiet_t <= 0.0f) g_sc_quiet_ref = E;
        if (std::fabs(E - g_sc_quiet_ref) < 8.0f) g_sc_quiet_t += dt;   // still (walking bob allowed), not a camera on its way down
        else { g_sc_quiet_t = 0.0f; g_sc_quiet_ref = E; }
    } else {
        g_sc_quiet_t = 0.0f;
    }
    if (g_sc_own && g_sc_quiet_t >= kQuietS) {
        g_sc_own = false;
        g_sc_quiet_t = 0.0f;
        hlog("HEIGHT STICK: he is standing again (E %.1f cm, standing eye %.1f cm) -- the view follows your head again",
             E, g_e_stand);
    }
    // After the ownership update, so the tick that ends a crouch is never the one that teaches it.
    if (!e_took || stick_crouch || g_sc_own || g_pc_on) {
        g_e_stand_away_t = 0.0f;
    } else if (!g_e_stand_have || std::fabs(E - g_e_stand) < kStandTol) {
        g_e_stand = E;
        g_e_stand_have = true;
        g_e_stand_away_t = 0.0f;
        g_cap_eye.add(E, dt);
    } else if ((g_e_stand_away_t += dt) >= kStandAwayS) {
        hlog("HEIGHT STICK: standing eye re-learned %.1f -> %.1f cm (E stayed there %.0f s)", g_e_stand, E, kStandAwayS);
        g_e_stand = E;
        g_e_stand_away_t = 0.0f;
        g_cap_eye.reset();
        g_cap_eye.add(E, dt);
    }
    const bool solve_stand = g_cfg.height_stick_crouch != 0 && g_e_stand_have && have_E && g_sc_own;
    float E_solve = E;
    if (have_E) {
        const float src = solve_stand ? g_e_stand : E;
        if (solve_stand != g_esolve_stand_prev) {   // stay continuous: carry the old value, ease it out
            g_esolve_off0 = g_esolve_last - src;
            g_esolve_bt = 0.0f;
        }
        g_esolve_stand_prev = solve_stand;
        g_esolve_bt += dt;
        const float u = clampf(g_esolve_bt / kSolveBlendS, 0.0f, 1.0f);
        E_solve = src + g_esolve_off0 * (1.0f - u * u * (3.0f - 2.0f * u));
        g_esolve_last = E_solve;
    }

    // ---- TARGET -----------------------------------------------------------------------------------
    bool have_target = false;
    float tgt = 0.0f, V_target = -1.0f;
    if (active) {
        // ---- heightcap, the fixed half -----------------------------------------------------
        //
        // A constant offset, not a pin of origin.y to the head: a pin is set on the tick and the eye
        // drawn at render rate, so between ticks the view and every tracked hand move with the head
        // and snap back at the next -- the arms and the weapon jitter. With an offset your head moves
        // the view 1:1, ducking lowers it at once, and your measured standing head lands at his eye.
        // Absolute mode only: seated and eyes modes are already placed at his eye by their own
        // calibration. Until a standing height exists, the per-tick cap below stands in.
        g_cap_fixed = false;
        if (eff == MODE_ABSOLUTE && g_cfg.height_cap >= 0.0f && g_pc_have_ref && g_cap_eye.have() && K > 0.0f) {
            const float want = (std::max)(0.0f, g_pc_ref - (g_cap_eye.eye + g_cfg.height_cap) / K);
            // Taking over from the per-tick cap: start from what it was taking off, so the view stays put.
            if (g_cap_pinned)
                g_cap_off_m = clampf(head_abs - (E_solve + g_cfg.height_cap) / K, 0.0f, want);
            g_cap_pinned = false;
            constexpr float kCapRateMps = 0.10f;
            const float step = kCapRateMps * dt;
            const float d = want - g_cap_off_m;
            g_cap_off_m = (std::fabs(d) <= step || !(step > 0.0f)) ? want : g_cap_off_m + (d > 0.0f ? step : -step);
            g_cap_fixed = true;
        } else if (g_cfg.height_cap < 0.0f) {
            g_cap_off_m = 0.0f;
            g_cap_pinned = false;
        }
        if ((eff == MODE_ABSOLUTE || (eff == MODE_SEATED && g_have_O)) && have_E) {
            V_target = K * (head_abs - (g_cap_fixed ? g_cap_off_m : 0.0f)) + ((eff == MODE_SEATED) ? g_O : 0.0f);
            // E_solve, not E: during a stick crouch the character's STANDING eye (see above).
            tgt = hmd.y + (E_solve - V_target) / S;
            have_target = true;
        } else if (eff == MODE_EYES && g_have_H) {
            tgt = g_H - g_cfg.height_trim;
            have_target = true;
        }
    }

    bool own = false;
    if (have_target) {
        if (!g_have_out) { g_out = so_y; g_have_out = true; g_slew = true; }
        const float step = g_cfg.height_slew * dt;
        const float d = tgt - g_out;
        if (g_slew && g_cfg.height_slew > 0.0f && std::fabs(d) > step && step > 0.0f) {
            g_out += (d > 0.0f) ? step : -step;
        } else {
            g_out = tgt;
            g_slew = false;
        }
        // ---- THE LEASH BELOW THE CHARACTER'S EYE (heightleash) ------------------------------------
        //
        // Absolute mode puts your view at your real height, all the way down: duck below the
        // character's eye and the view goes inside his body -- his chest, then his legs. With auto
        // height on, the HMD leash's vertical radius never acts (see heightcal_leash_vertical), so
        // nothing else stops it. This is that leash, downward only, held against the GAME CAMERA.
        //
        // No E_game needed, and the same in every mode. The model this file already runs on draws
        // the eye at camera + S x (hmd.y - origin.y), so "at most heightleash below the camera" is
        // exactly origin.y <= hmd.y + heightleash / S. And because it is measured from the camera,
        // it rides the character: when he crouches his eye drops and so does the limit -- with
        // heightcrouch that is the whole pairing, the view held at his eye until you cross the
        // crouch line, then following him down.
        //
        // Applied to the OUTPUT, after the slew, so it also holds while a mode switch or a new
        // calibration is being walked in. Set on the tick, so a fast duck can overshoot it by one
        // tick of head travel at render time -- ~2 cm at 1 m/s and 70 Hz; not worth a render hook.
        if (g_cfg.height_leash >= 0.0f && S > 0.0f) {
            const float lim = hmd.y + g_cfg.height_leash / S;
            if (g_out > lim) { g_out = lim; g_leash_seen = true; }
        }
        // ---- THE CAP ABOVE THE CHARACTER'S EYE (heightcap) ----------------------------------------
        //
        // The other way: at most heightcap above the game camera. Absolute mode maps your real height
        // times the world scale, and at the shipped 1.312 any player whose eyes are above ~1.44 m
        // stands taller than Chief (his camera is ~189 cm), with his body visibly below them. Same
        // model as the leash: the eye at camera + S x (hmd.y - origin.y), so "at most heightcap above"
        // is origin.y >= hmd.y - heightcap / S. It rides the camera too. Only until the fixed offset above
        // has a standing height to work from: held for longer, a per-tick pin shakes the hands.
        if (eff == MODE_ABSOLUTE && g_cfg.height_cap >= 0.0f && S > 0.0f && !g_cap_fixed) {
            g_cap_pinned = true;
            const float lo = hmd.y - g_cfg.height_cap / S;
            if (g_out < lo) { g_out = lo; g_cap_seen = true; }
        }
        own = true;
    } else if (g_have_out && eff != -1) {
        own = true;   // hold the last origin Y (menu, a seat or ride in stick mode, cutscene, E_game not yet measured)
    }
    if (own) *out_y = g_out;

    // ---- STATUS + LOG, once a second --------------------------------------------------------------
    g_log_t += dt;
    if (g_log_t >= 1.0f) {
        g_log_t = 0.0f;
        const float so_now = own ? g_out : so_y;
        const float V_pred = have_E ? E + S * (hmd.y - so_now) : -1.0f;
        Vec3 c{};
        const bool have_c = eye_head_offset(&c);
        const float V_meas = (have_E && have_c) ? E + c.z : -1.0f;
        // YOUR HEAD ABOVE YOUR FLOOR FIRST -- that is the number a person reads as their height. This
        // line used to print only the rendered eye above the character's feet, which is the same
        // height times VR_WorldScale (K = S): 1.52 m of headset at a 1.312 world scale read
        // "2.00 m", and a 5'7" player reasonably concluded the calibration was broken. It was not --
        // that scale is what puts the virtual floor on the real one -- so both are shown, labelled.
        char st[224];
        int n = 0;
        const float v_game = (V_meas >= 0.0f ? V_meas : V_pred) * 0.01f;
        if (have_E && eff >= 0 && eff != MODE_EYES && g_floor_known) {
            n = std::snprintf(st, sizeof(st), "height=%s head %.2f m (in game %.2f m)", mode_name(eff), head_abs, v_game);
        } else if (have_E && eff >= 0) {
            n = std::snprintf(st, sizeof(st), "height=%s %.2f m in game", mode_name(eff), v_game);
        } else {
            n = std::snprintf(st, sizeof(st), "height=%s --", mode_name(eff));
        }
        // The PERSISTENT conditions only, not `active`: this line is read in the menu, where active is
        // always false, and "needs a floor" there would be a lie about a working setup.
        if (g_cfg.height_crouch != 0 && n > 0 && n < (int)sizeof(st)) {
            if (eff != MODE_ABSOLUTE || !g_floor_known) {
                std::snprintf(st + n, sizeof(st) - n, " | crouch: needs absolute + a floor");
            } else if (!g_pc_have_ref) {
                std::snprintf(st + n, sizeof(st) - n, " | crouch: stand still to measure");
            } else {
                std::snprintf(st + n, sizeof(st) - n, " | crouch below %.2f m%s%s",
                              pc_line(K), (g_cfg.height_crouch_frac > 0.0f) ? "" : " (auto)",
                              g_pc_stick_latched ? " -- paused by the stick, stand up to re-arm"
                                                 : (g_pc_on ? " -- CROUCHED" : ""));
            }
        }
        // Said when the leash actually held in the last second, so tuning heightleash is a matter of
        // ducking and reading this line rather than guessing whether it engaged.
        if (g_leash_seen) {
            const std::size_t u = std::strlen(st);
            if (u + 1 < sizeof(st)) std::snprintf(st + u, sizeof(st) - u, " | held by heightleash");
        }
        g_leash_seen = false;
        if (g_cap_seen) {
            const std::size_t u = std::strlen(st);
            if (u + 1 < sizeof(st)) std::snprintf(st + u, sizeof(st) - u, " | held by heightcap");
        } else if (g_cap_fixed && g_cap_off_m > 0.005f) {
            const std::size_t u = std::strlen(st);
            if (u + 1 < sizeof(st)) std::snprintf(st + u, sizeof(st) - u, " | lowered %.0f cm by heightcap", g_cap_off_m * 100.0f);
        }
        g_cap_seen = false;
        // While the stick's crouch owns the view -- after a toggle crouch that is until he stands again.
        if (g_sc_own) {
            const std::size_t u = std::strlen(st);
            if (u + 1 < sizeof(st)) std::snprintf(st + u, sizeof(st) - u, " | stick crouch");
        }
        g_status = st;

        if (g_cfg.height_log >= 2) {
            const float want_log = (eff == MODE_ABSOLUTE || eff == MODE_SEATED) ? V_target : -1.0f;
            hlog("HEIGHT mode=%s cfg=%s src=%s floor_off=%.3f resid=%.3f S=%.1f K=%.1f hmd_y=%.3f head_abs=%.3f | "
                 "E trace=%.1f(raw %.1f ok %d floor_z %.1f) blam=%.1f(raw %.1f ok %d unit_zcm %.1f off %.1f%s) "
                 "pawn=%.1f(raw %.1f ok %d root_z %.1f half %.1f%s off %.1f) use=%s E=%.1f | O=%.1f T=%.1f "
                 "V_target=%.1f so_y=%.4f V_pred=%.1f V_meas=%.1f err=%.1f cm | active=%d still=%d own=%d H=%.3f(%d) | "
                 "stick=%d sc_own=%d E_stand=%.1f E_solve=%.1f pc=%d cap_off=%.3f(%d)",
                 mode_name(eff), mode_name(cfg_mode), src_name(g_active_src), g_floor_off, g_resid, S, K, hmd.y, head_abs,
                 g_etr.E, g_etr.raw, (int)g_etr.raw_ok, g_floor_z,
                 g_eblam.E, g_eblam.raw, (int)g_eblam.raw_ok, g_unit_zcm, g_blam_off,
                 g_cfg.height_biped_feet != 0.0f ? " cfg" : " learned",
                 g_epawn.E, g_epawn.raw, (int)g_epawn.raw_ok, g_root_z, g_half, g_half_ok ? " capsule" : " nocapsule", g_pawn_off,
                 e_name(g_e_used), E, g_have_O ? g_O : 0.0f, g_T, want_log, so_now, V_pred, V_meas,
                 (want_log >= 0.0f && V_meas >= 0.0f) ? V_meas - want_log : 0.0f,
                 (int)active, (int)still, (int)own, g_H, (int)g_have_H,
                 (int)stick_crouch, (int)g_sc_own, g_e_stand_have ? g_e_stand : -1.0f, E_solve, (int)g_pc_on, g_cap_off_m, (int)g_cap_fixed);
        }
    }
    return own;
}

namespace {

// heightmode takes a word (absolute, seated, eyes) or its number.
static int parse_height_mode(const char* val, double v) {
    while (*val == ' ' || *val == '\t') ++val;
    if (_strnicmp(val, "absolute", 8) == 0) return 0;
    if (_strnicmp(val, "seated", 6) == 0)   return 1;
    if (_strnicmp(val, "eyes", 4) == 0)     return 2;
    return (int)clampf((float)v, 0.0f, 2.0f);
}

}  // namespace

bool heightcal_parse_key(const char* key, const char* val, double v) {
    if (_stricmp(key, "heightmode")       == 0) { g_cfg.height_mode     = parse_height_mode(val, v); return true; }
    if (_stricmp(key, "heightscale")      == 0) { g_cfg.height_scale    = (int)clampf((float)v, 0.0f, 1.0f); return true; }
    if (_stricmp(key, "heighteye")        == 0) { g_cfg.height_eye      = (int)clampf((float)v, 1.0f, 3.0f); return true; }
    if (_stricmp(key, "heighttracechannel") == 0) { g_cfg.height_trace_channel = (int)clampf((float)v, 0.0f, 32.0f); return true; }
    if (_stricmp(key, "heighttracemax")   == 0) { g_cfg.height_trace_max = clampf((float)v, 50.0f, 2000.0f); return true; }
    if (_stricmp(key, "heightholdms")     == 0) { g_cfg.height_hold_ms  = clampf((float)v, 0.0f, 5000.0f); return true; }
    if (_stricmp(key, "heightestep")      == 0) { g_cfg.height_e_step   = clampf((float)v, 0.1f, 50.0f); return true; }
    if (_stricmp(key, "heightbipedscale") == 0) { g_cfg.height_biped_scale = clampf((float)v, 1.0f, 1000.0f); return true; }
    if (_stricmp(key, "heightbipedfeet")  == 0) { g_cfg.height_biped_feet  = clampf((float)v, -500.0f, 500.0f); return true; }
    if (_stricmp(key, "heightpawnfeet")   == 0) { g_cfg.height_pawn_feet   = clampf((float)v, -500.0f, 500.0f); return true; }
    if (_stricmp(key, "heightseattarget") == 0) { g_cfg.height_seat_target = clampf((float)v, 0.0f, 400.0f); return true; }
    if (_stricmp(key, "heightautoseat")   == 0) { g_cfg.height_auto_seat   = (int)clampf((float)v, 0.0f, 1.0f); return true; }
    if (_stricmp(key, "heightseatbelow")  == 0) { g_cfg.height_seat_below  = clampf((float)v, 0.0f, 250.0f) * 0.01f; return true; }
    if (_stricmp(key, "heightseatdwell")  == 0) { g_cfg.height_seat_dwell  = clampf((float)v, 0.5f, 60.0f); return true; }
    if (_stricmp(key, "heightband")       == 0) { g_cfg.height_band     = clampf((float)v, 1.0f, 50.0f) * 0.01f; return true; }
    if (_stricmp(key, "heightcal")        == 0) { g_cfg.height_cal      = (int)clampf((float)v, 0.0f, 1.0f); return true; }
    if (_stricmp(key, "heightcrouch")     == 0) { g_cfg.height_crouch      = (int)clampf((float)v, 0.0f, 1.0f); return true; }
    // 0 (or less) = AUTO, the line where your view would reach the character's eye (pc_line).
    if (_stricmp(key, "heightcrouchfrac") == 0) { g_cfg.height_crouch_frac = (v <= 0.0) ? 0.0f : clampf((float)v, 0.2f, 0.9f); return true; }
    if (_stricmp(key, "heightstickcrouch") == 0) { g_cfg.height_stick_crouch = (int)clampf((float)v, 0.0f, 1.0f); return true; }
    if (_stricmp(key, "heightcrouchband") == 0) { g_cfg.height_crouch_band = clampf((float)v, 1.0f, 30.0f) * 0.01f; return true; }
    // UE cm below the character's eye; any negative value switches it off.
    if (_stricmp(key, "heightleash")      == 0) { g_cfg.height_leash = (v < 0.0) ? -1.0f : clampf((float)v, 0.0f, 200.0f); return true; }
    if (_stricmp(key, "heightcap")        == 0) { g_cfg.height_cap   = (v < 0.0) ? -1.0f : clampf((float)v, 0.0f, 200.0f); return true; }
    if (_stricmp(key, "heightkey")        == 0) {
        const int k = (int)strtol(val, nullptr, 0);
        g_cfg.height_key = (k == 0x2D) ? 0 : k;   // Insert opens UEVR's menu: never a height key
        return true;
    }
    if (_stricmp(key, "heightlog")        == 0) { g_cfg.height_log      = (int)clampf((float)v, 0.0f, 100000.0f); return true; }
    if (_stricmp(key, "heightsample")     == 0) { g_cfg.height_sample   = (int)clampf((float)v, 0.0f, 2.0f); return true; }
    if (_stricmp(key, "heightslew")       == 0) { g_cfg.height_slew     = clampf((float)v, 0.0f, 500.0f) * 0.01f; return true; }
    if (_stricmp(key, "heightsrc")        == 0) { g_cfg.height_src      = (int)clampf((float)v, 0.0f, 3.0f); return true; }
    if (_stricmp(key, "heighttrim")       == 0) { g_cfg.height_trim     = clampf((float)v, -50.0f, 50.0f) * 0.01f; return true; }
    if (_stricmp(key, "heightwindow")     == 0) { g_cfg.height_window_s = clampf((float)v, 1.0f, 60.0f); return true; }
    return false;
}

namespace {

bool heightcal_leash_block_wanted() {
    return g_cfg.height_cal != 0;
}

// Runs where the author's vertical leash is, exactly where the height tick always ran.
bool heightcal_leash_vertical(const Vec3& hp, const UEVR_Vector3f& so, float& ny, bool& moved) {
    // Plugin.cpp's own state, through the bridge: the same objects under the same names.
    const auto& g_in_menu       = *host::g_plugin_state.in_menu;
    const auto& g_cut2d_engaged = *host::g_plugin_state.cut2d_engaged;
    const auto& g_last_dt       = *host::g_plugin_state.last_dt;
    const auto& g_stick_mode    = *host::g_plugin_state.stick_mode;

            // AUTO HEIGHT owns the origin's Y. While it is on, the vertical leash never acts: it
            // would drag Y back onto the head and break the floor-to-floor mapping.
            float hc_y = 0.0f;
            bool hc_own = false;
            if (g_cfg.height_cal != 0) {
                // The aim ray's own list (player_trace_ignore): the pawn and the gun. This used the
                // arms rig's OUTER, which is the pawn again, so a gun held under the eye was never
                // ignored and the floor trace could measure the eye's height above the weapon.
                API::UObject* hc_ignore[2] = {};
                const int hc_n = player_trace_ignore(hc_ignore, 2);
                // STICK MODE HOLDS, like a mounted seat. Absolute mode puts your real head height on
                // the floor under the game camera, which is only right while he STANDS on it. A scripted
                // ride is not always a mounted seat: the T&R opening Pelican ran stick mode with no Blam
                // mount flag, so the floor trace could find the deck under a SEATED camera and lift the
                // view by your height minus his seated eye -- reported as "sitting high in the Pelican".
                // Stick mode is the seat signal VehCam already trusts, and it also covers a cutscene
                // played in VR, death and the post-load window: no floor he stands on in any of them.
                // The unarmed on-foot opening never enters it.
                const bool stick = g_stick_mode.load();
                // Not under the kill switch (Ctrl+Home, "the game plays stock"): this block runs above
                // the tick's kill return, where the menu and stick-mode gates stop updating, and physical
                // crouch would keep pressing B against them. Holding releases the button.
                const bool hc_active = g_cfg.enabled && !g_in_menu.load() && !g_cut2d_engaged.load()
                                    && !halo::g_unit_mounted.load(std::memory_order_relaxed)
                                    && !stick;
                static bool s_stick_logged = false;
                if (stick != s_stick_logged) {
                    s_stick_logged = stick;
                    hlog(stick ? "HEIGHT: stick mode (a seat, a ride, a cutscene, death or a load) -- holding the view height"
                               : "HEIGHT: stick mode ended -- the view height follows the floor again");
                }
                hc_own = halo::height_tick(hp, so.y, hc_active, game_window_focused(), g_last_dt.load(),
                                           hc_ignore, hc_n, &hc_y);
            }
            if (hc_own) {
                if (std::fabs(hc_y - ny) > 0.0005f) { ny = hc_y; moved = true; }
                return true;
            }
            return g_cfg.height_cal != 0;
}

// PHYSICAL CROUCH, the button half. Holds the crouch mask for as long as the tick says you are
// ducked. It is map_rstick_down's mask, injected in the slot after the rebind (Plugin.cpp runs this
// hook below it), so to the game it is exactly "the right stick held down" -- the same button, on
// the same side of mapfrom, and treated the same way by whatever crouch behaviour the game uses.
void heightcal_xinput_before_brake(_XINPUT_STATE* state) {
    CFG_HOOK_READ;   // off the game thread: see core/config/CfgRead.hpp
    if (g_cfg.height_cal == 0 || g_cfg.map_rstick_down == 0) return;
    const auto& g_in_menu    = *host::g_plugin_state.in_menu;
    const auto& g_stick_mode = *host::g_plugin_state.stick_mode;
    const WORD m = (WORD)g_cfg.map_rstick_down;
    // B is "back" in every menu and a vehicle may give it an action: never there, whatever the tick
    // last said. The tick releases on these too; this is the half that cannot lag behind it.
    const bool gated = !g_cfg.enabled || g_in_menu.load() || g_stick_mode.load() ||
                       halo::g_unit_mounted.load(std::memory_order_relaxed);

    // THE PLAYER'S OWN CROUCH INPUT, for heightstickcrouch -- read FIRST, before physical crouch adds
    // its press below, so this can never be us. This slot runs after the rebind and after the
    // stick-down and bound-crouch injections (Plugin.cpp), so the mask here is exactly what the
    // player's own controls ask the game for.
    g_stick_crouch.store(!gated && (state->Gamepad.wButtons & m) == m, std::memory_order_relaxed);
    g_stick_crouch_ms.store(steady_ms(), std::memory_order_relaxed);

    if (gated || g_cfg.height_crouch == 0) return;
    if (!g_pc_want.load(std::memory_order_relaxed)) return;
    // A tick that stopped running -- the feature switched off mid-crouch, a long hitch -- must not
    // leave the button held down forever. Honour the request only while it is fresh.
    const long long age = steady_ms() - g_pc_stamp_ms.load(std::memory_order_relaxed);
    if (age < 0 || age > 250) return;
    if ((state->Gamepad.wButtons & m) != m) {
        state->Gamepad.wButtons |= m;
        state->dwPacketNumber++;
    }
}

bool heightcal_menu_command(const std::string& line) {
            if (line == "calib:height")    { height_request_calibrate(); return true; }
            return false;
}

std::string heightcal_menu_status_line() {
    return height_status_line();
}

}  // namespace

namespace {
bool height_cal_enabled() { CFG_HOOK_READ; return g_cfg.height_cal != 0; }
}  // namespace

constinit const FeatureHooks kHeightCalHooks{
    .key                = "heightcal",
    .parse_key          = &heightcal_parse_key,
    .leash_block_wanted = &heightcal_leash_block_wanted,
    .leash_vertical     = &heightcal_leash_vertical,
    .xinput_before_brake = &heightcal_xinput_before_brake,
    .menu_command       = &heightcal_menu_command,
    .menu_status_line   = &heightcal_menu_status_line,
    .enabled                    = &height_cal_enabled,
    .services                   = SVC_UNIT_STATE | SVC_EYE_TRACE,
};

}  // namespace halo
