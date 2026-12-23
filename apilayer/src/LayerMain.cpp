// XrApiLayer_HALOVR_reticule -- the SHIPPING attachment for the compositor reticule.
//
// ============================================================================================
// WHY A SEPARATE DLL EXISTS AT ALL
// ============================================================================================
// src/XrLayer.cpp draws the aim reticule as an OpenXR quad composition layer. A composition layer
// is submitted to the runtime AFTER the whole post chain, so scene exposure, eye adaptation and the
// tonemapper never touch it -- it is immune by construction rather than compensating with a
// constant multiplier that no single value wins. That part works and is verified in a headset.
//
// The problem was never the drawing. It was getting called.
//
// UEVR is the OpenXR *application*; the plugin is a guest inside it, and UEVR's plugin API offers no
// way to add a layer to the list UEVR passes to xrEndFrame. So the plugin has to intercept that
// call -- and UEVR STATICALLY LINKS the OpenXR loader into UEVRBackend.dll, so there is no exported
// xrEndFrame to hook. `dumpbin /imports UEVRBackend.dll` shows no openxr_loader.dll import at all.
// The working dev attachment resolves the address by symbol out of UEVRBackend.pdb (see
// src/XrLayerAttach.hpp), which is exact and correct and CANNOT SHIP: only a UEVR checkout has that
// PDB. On a player install the resolve fails, the module latches off, and the feature -- which is
// enabled by default -- does nothing at all, silently.
//
// AN API LAYER NEEDS NO HOOK AND NO SYMBOLS. The loader hands a layer xrEndFrame through the normal
// dispatch chain, and it does so EVEN THOUGH UEVR statically links the loader, because the loader
// still walks the API-layer registry at instance creation. That is not a hopeful reading of the
// specification: on the development machine, Virtual Desktop's `openxr-oculus-compatibility.json`
// is registered as an implicit layer and its DLL is observed loaded inside the Halo process
// alongside UEVR. A layer gets in where a hook cannot.
//
// This file is that layer. It is deliberately thin. Everything below the attachment point --
// swapchain creation, the atlas blit, the pose maths, the owned-texture capture, the fail-open
// contract -- lives in XrLayer.cpp and is attachment-agnostic by design. The layer owns exactly two
// things the plugin cannot get on its own:
//
//   1. xrEndFrame, which it calls the plugin back from so the plugin can append its quads.
//   2. A down-chain xrGetInstanceProcAddr, so the plugin's xrCreateSwapchain and friends come from
//      THE SAME loader instance as the session UEVR handed it. XrLayerAttach.hpp is emphatic about
//      why that matters: entry points from one loader driving another loader's session is "an
//      unrelated pointer being dereferenced as a dispatch table", and it fails as memory corruption
//      rather than as an error code.
//
// ============================================================================================
// THIS DLL LOADS INTO EVERY OPENXR APPLICATION ON THE MACHINE. READ THIS BEFORE EDITING.
// ============================================================================================
// An IMPLICIT layer is registered once, per user, and from then on the OpenXR loader loads it into
// every OpenXR application that user runs -- their other VR games, SteamVR Home, the headset's own
// utilities. That is the price of not needing per-process environment variables, and it is the
// entire reason this file is written the way it is.
//
// So the FIRST thing this layer does is decide whether it is in the game, and if it is not, it
// becomes a pass-through with no interception of any kind. Not "does less work" -- does NOTHING:
// xrGetInstanceProcAddr forwards straight to the next layer, no function is wrapped, no callback
// runs, nothing is allocated. One `if` at instance creation and the layer is invisible for the rest
// of that process's life.
//
// WHY IT PASSES THROUGH RATHER THAN DECLINING TO NEGOTIATE. Returning an error from
// xrNegotiateLoaderApiLayerInterface is the tidier-looking way to opt out, and the loader is
// supposed to skip a layer that does it. "Supposed to" is doing a lot of work in that sentence, and
// the blast radius of being wrong is every OpenXR application the user owns failing to start
// because of a mod for a different game. A pass-through cannot break an application even if the
// loader's error handling is not what we believe. We take the loaded-but-inert cost -- a few tens of
// kilobytes of address space -- and keep the failure mode impossible instead of unlikely.
//
// The corollary: NOTHING IN THIS FILE MAY DO WORK BEFORE THE GATE. No file I/O in DllMain, no
// registry reads, no threads, no allocations on a static initialiser. If you add something and are
// unsure whether it runs in a non-Halo process, it does.

#include <windows.h>

#include "../../src/XrLayerAbi.h"
#include "FadeFrame.hpp"
#include "HudSplit.h"
#include "thirdparty/openxr/loader_interfaces.h"

#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>

namespace {

// ============================================================================================
// State
// ============================================================================================
//
// All of it is process-global because the loader gives us no per-layer context to hang it on, and
// all of it is atomic because the callback runs on the application's submit thread while the
// plugin registers from the game thread.

HMODULE g_self = nullptr;

// The gate decision, computed once. -1 = not yet decided, 0 = inert, 1 = active.
std::atomic<int> g_enabled{-1};
char             g_gate_reason[256] = "not evaluated";

// The chain below us. Written once at instance creation, read on the submit thread.
std::atomic<PFN_xrGetInstanceProcAddr> g_next_gipa{nullptr};
std::atomic<uint64_t>                  g_instance{0};
std::atomic<uint64_t>                  g_session{0};
std::atomic<PFN_xrEndFrame>            g_next_end_frame{nullptr};
std::atomic<PFN_xrDestroyInstance>     g_next_destroy_instance{nullptr};
std::atomic<PFN_xrCreateSession>       g_next_create_session{nullptr};
std::atomic<PFN_xrDestroySession>      g_next_destroy_session{nullptr};
std::atomic<PFN_xrCreateSwapchain>      g_next_create_swapchain{nullptr};
std::atomic<PFN_xrDestroySwapchain>     g_next_destroy_swapchain{nullptr};
std::atomic<PFN_xrReleaseSwapchainImage> g_next_release_swapchain_image{nullptr};
std::atomic<PFN_xrCreateAction>         g_next_create_action{nullptr};
std::atomic<PFN_xrCreateActionSpace>    g_next_create_action_space{nullptr};
std::atomic<PFN_xrDestroySpace>         g_next_destroy_space{nullptr};
std::atomic<PFN_xrCreateReferenceSpace> g_next_create_reference_space{nullptr};
std::atomic<PFN_xrPathToString>         g_next_path_to_string{nullptr};

// THE APPLICATION'S CONTROLLER SPACES (see hand_space in XrLayerAbi.h). Two small fixed tables:
// the pose actions the application made (handle -> aim or grip), and the action spaces it made from
// them (handle -> hand, kind). UEVR makes two pose actions and four spaces, once per session. Writers
// (create/destroy, a few times a session) take the spinlock; the plugin's read scans without it.
// A full table or an unknown action is passed through untouched -- this never fails an application call.
constexpr uint32_t kPoseActions = 16;
constexpr uint32_t kHandSpaces  = 16;
struct PoseActionSlot {
    std::atomic<uint64_t> handle{0};
    std::atomic<int>      kind{-1};     // 0 aim, 1 grip
};
struct HandSpaceSlot {
    std::atomic<uint64_t> handle{0};
    std::atomic<int>      hand{-1};     // 0 left, 1 right
    std::atomic<int>      kind{-1};     // 0 aim, 1 grip
    std::atomic<uint64_t> serial{0};    // creation order: the newest match wins
};
PoseActionSlot        g_pose_actions[kPoseActions];
HandSpaceSlot         g_hand_spaces[kHandSpaces];
std::atomic_flag      g_hand_lock = ATOMIC_FLAG_INIT;
std::atomic<uint64_t> g_hand_serial{0};

// THE APPLICATION'S VIEW SPACES (see set_mono_stay in XrLayerAbi.h): the reference spaces of type VIEW
// it made with no offset. A layer it submits in one of them rides the head. UEVR makes one per session.
// Writers (create/destroy) claim or clear a slot with one atomic operation; the submit thread scans.
// A full table leaves a space out, and its layers then keep following the head.
constexpr uint32_t    kViewSpaces = 8;
std::atomic<uint64_t> g_view_spaces[kViewSpaces]{};

// THE APPLICATION'S SWAPCHAINS AND THEIR RELEASE ORDER (see swapchain_info in XrLayerAbi.h). A fixed
// table: UEVR makes a handful of swapchains (eyes, depth, UI quads) and 32 is far past that. Create, destroy
// and the release count take the spinlock (uncontended but for a swapchain being made or destroyed, a few
// times a session), so a release racing a destroy can never stamp the slot a new swapchain just took. Only
// the plugin's read (swapchain_info) scans without it. A full table or an
// unknown handle is passed through untouched -- this bookkeeping never fails an application call.
// Zero-initialised atomics: constant initialisation, so nothing runs at load in a foreign process.
constexpr uint32_t kSwapchainSlots = 32;
struct SwapchainSlot {
    std::atomic<uint64_t> handle{0};
    std::atomic<uint32_t> width{0};
    std::atomic<uint32_t> height{0};
    std::atomic<uint64_t> seq{0};      // g_release_count at this swapchain's last release; 0 = never
};
SwapchainSlot         g_swapchains[kSwapchainSlots];
std::atomic_flag      g_swapchains_lock = ATOMIC_FLAG_INIT;
std::atomic<uint64_t> g_release_count{0};   // every successful release of a tracked swapchain
std::atomic<uint64_t> g_release_mark{0};    // g_release_count when the previous xrEndFrame returned
std::atomic<uint64_t> g_swapchains_untracked{0};   // created while the table was full

// The plugin's per-frame callback, plus the in-flight count that makes clearing it safe. See
// set_end_frame_callback() for the ordering argument -- it is the interesting part.
std::atomic<HaloVrLayerEndFrameFn> g_cb{nullptr};
std::atomic<void*>                 g_cb_user{nullptr};
std::atomic<uint32_t>              g_cb_inflight{0};

// Watchdog counters. "Installed is not running" -- these are how the plugin proves the difference.
std::atomic<uint64_t> g_frames_seen{0};
std::atomic<uint64_t> g_layers_appended{0};
// UEVR'S VIRTUAL DESKTOP FIX (see issue_flags / set_vd_fix_drop in XrLayerAbi.h). g_vd_fix_frame:
// g_frames_seen at the last frame that carried its dummy projection layer WITHOUT our dropping it,
// 0 = never -- the warning box's source, so a dropped fix is not a problem to report. Written on the
// submit thread, read by the plugin's status poll; a frame's staleness either way is invisible to a
// box that refreshes every 2 s. g_vd_fix_drop: drop the dummy from the frame (default on, so a layer
// under an older plugin that never sets it still drops).
std::atomic<uint64_t> g_vd_fix_frame{0};
std::atomic<int>      g_vd_fix_drop{1};
std::atomic<int>      g_runtime_steamvr{0};      // the runtime below us is SteamVR's; set at instance creation
std::atomic<uint64_t> g_vd_fix_dropped{0};       // frames the dummy was left out of, for the status line
int                   g_vd_fix_logged = 0;       // submit thread only: 1 = "kept" logged, 2 = "dropped" logged
// MONO PROJECTION (see XrLayerAbi.h, set_projection_mono). Set by the plugin on the game thread,
// read here on the app's render/submit thread; relaxed is enough because a frame late is invisible
// and there is nothing to order against. g_mono_patched counts projection layers actually rewritten
// -- the number a caller must see MOVING before claiming the mono path is live.
std::atomic<int>      g_projection_mono{0};
std::atomic<float>    g_mono_distance{0.f};    // mode 5: convergence depth, metres; 0 = infinity
std::atomic<float>    g_mono_size{1.f};        // mode 5: picture scale; 1 = as rendered
std::atomic<float>    g_mono_up{0.f};          // mode 6: quad shift along head-local UP, metres (- lowers)
std::atomic<float>    g_mono_pitch{0.f};       // mode 6: quad tilt about local RIGHT, radians (- top toward viewer)
std::atomic<int>      g_mono_stay{0};          // mode 6: 1 = the screen is placed once and stays in the room
std::atomic<uint64_t> g_mono_patched{0};
std::atomic<uint64_t> g_frame_mode_flips{0};   // the Aim Frame's switches to and from mode 7, not logged
// BLACK SCREENS AND FADES OVER THE WHOLE VIEW (see set_view_fade in XrLayerAbi.h). The frames left count down
// once per xrEndFrame, so a caller that stops asking is disarmed on its own.
std::atomic<int>      g_fade_arm{0};           // frames left
std::atomic<int>      g_fade_sample{0};
std::atomic<float>    g_fade_lap{0.f};
std::atomic<int>      g_fade_off{0};           // 1 = the runtime refused kFadeStrikes frames in a row; off for the session
std::atomic<uint64_t> g_fade_frames{0};        // frames submitted with the four quads in them
std::atomic<uint64_t> g_fade_skipped{0};       // armed frames left as they were (fade_target says why, once each)
constexpr int         kFadeStrikes = 3;
int                   g_fade_strikes = 0;      // submit thread only
uint32_t              g_fade_said = 0;         // submit thread only: one bit per skip reason already logged
// THE HUD'S TOP AND BOTTOM PARTS (see set_hud_split in XrLayerAbi.h). Counted down like the view fade.
std::atomic<int>      g_hud_arm{0};            // frames left
std::atomic<int>      g_hud_flags{0};
std::atomic<float>    g_hud_top{0.f};
std::atomic<float>    g_hud_bottom{0.f};
std::atomic<float>    g_hud_top_border{0.f};
std::atomic<float>    g_hud_bottom_border{0.f};
std::atomic<int>      g_hud_off{0};            // 1 = the runtime refused kHudStrikes frames in a row; off for the session
std::atomic<uint64_t> g_hud_frames{0};         // frames submitted with the picture in parts
std::atomic<uint64_t> g_hud_skipped{0};        // armed frames left as they were (hud_leave says why, once each)
constexpr int         kHudStrikes = 3;
int                   g_hud_strikes = 0;       // submit thread only, like the rest here
uint32_t              g_hud_said = 0;          // one bit per skip reason already logged
bool                  g_hud_said_first = false;
halovr_hud::HudRamp   g_hud_ramp;
int64_t               g_hud_ramp_qpc = 0;      // when it was last stepped; 0 = a pause since, so no time has passed
bool                  g_hud_in_parts = false;  // the last frame showed the parts
std::atomic<uint64_t> g_batch_refused{0};   // callback returned more than it was offered
std::atomic<uint64_t> g_runtime_rejects{0}; // runtime refused the frame WITH our layers in it
std::atomic<uint64_t> g_passthrough_rejects{0}; // refused for a reason that is NOT ours; returned as-is

char g_build_stamp[160] = HALOVR_LAYER_NAME " (unstamped)";
char g_status_line[768] = HALOVR_LAYER_NAME ": not initialised";

// ============================================================================================
// Logging
// ============================================================================================
//
// OutputDebugStringA always (free, captured by DebugView and by any attached debugger), plus a
// best-effort file beside this DLL so a player's support report has something in it. BOTH ARE
// BEHIND THE GATE except for the one line that records the gate decision itself, and neither is
// ever called per frame -- a layer that writes a line every frame would be a stutter source in a
// title where a hitch is nausea.

void logf(const char* fmt, ...) {
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(msg, sizeof(msg), _TRUNCATE, fmt, ap);
    va_end(ap);

    char line[600];
    _snprintf_s(line, sizeof(line), _TRUNCATE, "[HALOVR-XRLAYER] %s\n", msg);
    OutputDebugStringA(line);

    // Beside the DLL, which for a shipped install is inside the UEVR profile folder -- the same
    // place the player already knows to look. Opened and closed per line on purpose: this is called
    // a handful of times per session, and a held handle would keep the profile folder locked.
    wchar_t path[MAX_PATH];
    if (g_self != nullptr && GetModuleFileNameW(g_self, path, MAX_PATH) != 0) {
        wchar_t* slash = wcsrchr(path, L'\\');
        if (slash != nullptr) {
            slash[1] = L'\0';
            wcsncat_s(path, MAX_PATH, L"halo_vr_layer.log", _TRUNCATE);
            FILE* f = nullptr;
            if (_wfopen_s(&f, path, L"a") == 0 && f != nullptr) {
                fputs(line, f);
                fclose(f);
            }
        }
    }
}

// ============================================================================================
// The gate
// ============================================================================================

bool env_is_set(const wchar_t* name) {
    wchar_t buf[64];
    const DWORD n = GetEnvironmentVariableW(name, buf, 64);
    if (n == 0 || n >= 64) return n >= 64;          // present but long counts as set
    return !(buf[0] == L'0' && buf[1] == L'\0');    // "0" means explicitly not set
}

// The executables this layer is FOR. Everything else gets a pass-through.
//
// Two names because the retail build and the internal/branch build differ: CLAUDE.md records the
// retail exe as HaloCampaignEvolved.exe under Meteorite\Binaries\Win64\, and internal branches
// shipping as Meteorite-Win64-Shipping.exe. Matching on the BASENAME rather than the full path is
// deliberate -- a player's Steam library can be on any drive, and a path match would fail for the
// people most likely to have installed it somewhere unusual.
//
// This is a permissive gate by nature: another program could be called HaloCampaignEvolved.exe. The
// consequence of a false positive is bounded and benign -- the layer would wrap xrEndFrame and add
// nothing, because no callback is ever registered without halo_vr.dll being in the process too.
const wchar_t* const kGameExeNames[] = {
    L"HaloCampaignEvolved.exe",
    L"Meteorite-Win64-Shipping.exe",
};

bool evaluate_gate() {
    // The manifest's disable_environment. The loader honours this for an implicit layer and will
    // not load us at all -- but the same variable must also work when the layer is activated the
    // developer way, through XR_ENABLE_API_LAYERS, where the loader does not check it. One kill
    // switch that works on both routes is worth four lines.
    if (env_is_set(L"HALOVR_LAYER_DISABLE")) {
        strcpy_s(g_gate_reason, "disabled by HALOVR_LAYER_DISABLE");
        return false;
    }

    // The developer/test escape hatch. The self-test host is not called HaloCampaignEvolved.exe and
    // must still be able to exercise the whole chain; so must anyone debugging the layer in a
    // sample application. It is opt-in per process, so it cannot leak into a player's machine.
    if (env_is_set(L"HALOVR_LAYER_FORCE")) {
        strcpy_s(g_gate_reason, "forced on by HALOVR_LAYER_FORCE");
        return true;
    }

    wchar_t path[MAX_PATH];
    if (GetModuleFileNameW(nullptr, path, MAX_PATH) == 0) {
        strcpy_s(g_gate_reason, "inert: could not read the host executable name");
        return false;
    }
    const wchar_t* slash = wcsrchr(path, L'\\');
    const wchar_t* base  = (slash != nullptr) ? slash + 1 : path;

    for (const wchar_t* name : kGameExeNames) {
        if (_wcsicmp(base, name) == 0) {
            _snprintf_s(g_gate_reason, sizeof(g_gate_reason), _TRUNCATE,
                        "active: host is %ls", base);
            return true;
        }
    }
    _snprintf_s(g_gate_reason, sizeof(g_gate_reason), _TRUNCATE,
                "inert: host is %ls, not this game", base);
    return false;
}

bool gate_ok() {
    int e = g_enabled.load(std::memory_order_acquire);
    if (e >= 0) return e == 1;
    // Benign race: two threads may evaluate concurrently and reach the same answer. Cheaper and far
    // less dangerous than any lock taken this early in a foreign process.
    e = evaluate_gate() ? 1 : 0;
    g_enabled.store(e, std::memory_order_release);
    return e == 1;
}

// ============================================================================================
// Frame timing (dev builds only)
// ============================================================================================
//
// HOW OLD IS EACH PICTURE WHEN IT IS SUBMITTED. xrWaitFrame tells the app "the frame you are about to
// make will be shown at predictedDisplayTime D"; the app renders for the head pose at D and submits it
// with xrEndFrame(displayTime = D). If the submit comes later than the runtime planned for, the picture
// is shown after D and the runtime rotates it to the newer head pose: the picture's EDGE then lags the
// head (black borders trailing a head turn). Measured with this machine's own clock, so no OpenXR
// time-conversion extension is needed: per submitted frame, the time from the xrWaitFrame that returned
// its D to its xrEndFrame, in display periods. Also the runtime's newest prediction minus D, in periods
// (how many frames the app is behind the runtime's newest frame). One summary line every ~5 s.
// Compiled out of player builds: the wait wrapper is not even handed out.
#if HALO_VR_DEV
std::atomic<PFN_xrWaitFrame> g_next_wait_frame{nullptr};

struct WaitStamp { int64_t predicted; int64_t period; int64_t qpc; };
constexpr uint32_t kWaitRing = 32;
WaitStamp        g_wait_ring[kWaitRing];
uint32_t         g_wait_head = 0;               // next slot to write
std::atomic_flag g_wait_lock = ATOMIC_FLAG_INIT;

struct TimingWindow {
    int64_t  start_qpc = 0;
    uint32_t frames = 0, matched = 0, unmatched = 0, repeats = 0;
    double   age_sum = 0, age_min = 1e9, age_max = -1e9;     // wait -> end, in periods
    double   behind_sum = 0;                                // newest prediction - D, in periods
    uint32_t age_bucket[4] = {};                            // <1, 1-2, 2-3, >=3 periods
    int64_t  last_display = 0;
    int64_t  period = 0;
};
TimingWindow g_tw;   // touched only on the submit thread (xrEndFrame)

int64_t qpc_now() { LARGE_INTEGER v; QueryPerformanceCounter(&v); return v.QuadPart; }
double  qpc_ms(int64_t ticks) {
    static const double s_freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return (double)f.QuadPart; }();
    return (double)ticks * 1000.0 / s_freq;
}

XRAPI_ATTR XrResult XRAPI_CALL layer_xrWaitFrame(XrSession session, const XrFrameWaitInfo* wait_info,
                                                 XrFrameState* state) {
    PFN_xrWaitFrame next = g_next_wait_frame.load(std::memory_order_acquire);
    if (next == nullptr) return XR_ERROR_FUNCTION_UNSUPPORTED;
    const XrResult r = next(session, wait_info, state);
    if (XR_SUCCEEDED(r) && state != nullptr) {
        const int64_t now = qpc_now();
        while (g_wait_lock.test_and_set(std::memory_order_acquire)) {}
        g_wait_ring[g_wait_head % kWaitRing] = {(int64_t)state->predictedDisplayTime,
                                                (int64_t)state->predictedDisplayPeriod, now};
        ++g_wait_head;
        g_wait_lock.clear(std::memory_order_release);
    }
    return r;
}

// Submit thread. The wait whose prediction this frame was made for: an exact match, else the nearest
// within half a period (UEVR moves a frame's time on by whole periods when the game thread runs ahead).
void timing_on_end_frame(const XrFrameEndInfo* info) {
    if (info == nullptr) return;
    const int64_t now = qpc_now();
    const int64_t D   = (int64_t)info->displayTime;
    WaitStamp match{}, newest{};
    bool found = false;
    while (g_wait_lock.test_and_set(std::memory_order_acquire)) {}
    const uint32_t n = g_wait_head < kWaitRing ? g_wait_head : kWaitRing;
    if (n > 0) newest = g_wait_ring[(g_wait_head - 1) % kWaitRing];
    int64_t best = INT64_MAX;
    for (uint32_t i = 0; i < n; ++i) {
        const WaitStamp& w = g_wait_ring[(g_wait_head - 1 - i) % kWaitRing];
        const int64_t d = w.predicted > D ? w.predicted - D : D - w.predicted;
        if (d < best) { best = d; match = w; }
    }
    g_wait_lock.clear(std::memory_order_release);
    if (n > 0 && match.period > 0 && best * 2 <= match.period) found = true;

    TimingWindow& t = g_tw;
    if (t.start_qpc == 0) t.start_qpc = now;
    ++t.frames;
    if (D == t.last_display) ++t.repeats;
    t.last_display = D;
    if (newest.period > 0) {
        t.period = newest.period;
        t.behind_sum += (double)(newest.predicted - D) / (double)newest.period;
    }
    if (found) {
        ++t.matched;
        const double age = qpc_ms(now - match.qpc) / ((double)match.period / 1.0e6);
        t.age_sum += age;
        if (age < t.age_min) t.age_min = age;
        if (age > t.age_max) t.age_max = age;
        ++t.age_bucket[age < 1.0 ? 0 : age < 2.0 ? 1 : age < 3.0 ? 2 : 3];
    } else {
        ++t.unmatched;
    }

    const double window_ms = qpc_ms(now - t.start_qpc);
    if (window_ms >= 5000.0) {
        const double period_ms = (double)t.period / 1.0e6;
        if (t.matched > 0) {
            logf("timing: %u frames in %.1f s (%.1f submits/s), display period %.2f ms (%.1f Hz); "
                 "wait->submit %.2f periods avg (min %.2f, max %.2f) [<1:%u 1-2:%u 2-3:%u >=3:%u]; "
                 "newest prediction - submitted time %.2f periods avg; unmatched %u, repeated times %u",
                 t.frames, window_ms / 1000.0, t.frames * 1000.0 / window_ms, period_ms,
                 period_ms > 0 ? 1000.0 / period_ms : 0.0,
                 t.age_sum / t.matched, t.age_min, t.age_max,
                 t.age_bucket[0], t.age_bucket[1], t.age_bucket[2], t.age_bucket[3],
                 t.frames ? t.behind_sum / t.frames : 0.0, t.unmatched, t.repeats);
        } else {
            logf("timing: %u frames in %.1f s, none matched a recent xrWaitFrame prediction (unmatched %u)",
                 t.frames, window_ms / 1000.0, t.unmatched);
        }
        const int64_t keep_last = t.last_display;
        t = TimingWindow{};
        t.start_qpc = now;
        t.last_display = keep_last;
    }
}
#endif

// ============================================================================================
// Wrapped entry points
// ============================================================================================

// ============================================================================================
// THE CUTSCENE SCREEN STAYS IN THE ROOM (mode 6 with set_mono_stay)
// ============================================================================================
// Frame: the projection layer's own space (UEVR's stage space), which the runtime keeps fixed in the
// room. Nothing moves the screen between submits, so a pose placed once is right on every frame the
// runtime composites, including the ones a streamer synthesises between the application's own.
//
// Submit thread only: xrEndFrame is the one caller of everything here.
struct StayAnchor {
    bool       valid = false;
    XrSpace    space = XR_NULL_HANDLE;   // the projection's space the anchor is in
    XrVector3f pos{};                    // the head when the screen was placed
    float      sy = 0.f, cy = 1.f;       // its level heading then: a turn about +Y, as sin and cos of half the angle
    XrTime     last_cutscene = 0;        // display time of the last mode-6 frame
    XrTime     away_since = 0;           // when the head was first seen far from pos; 0 = it is near
};
StayAnchor g_stay;

// A new cutscene places the screen again: no mode-6 frame for this long.
constexpr XrTime kStayGapNs = 500000000;
// Placed again when the head has been this far from the anchor for this long: the headset was put on
// after the cutscene began, or the player moved to another seat. Standing up from a chair is about 0.45 m.
constexpr float  kStayAwayM  = 0.70f;
constexpr XrTime kStayAwayNs = 1500000000;

bool is_view_space(XrSpace space) {
    if (space == XR_NULL_HANDLE) return false;
    for (const std::atomic<uint64_t>& s : g_view_spaces) {
        if (s.load(std::memory_order_acquire) == (uint64_t)space) return true;
    }
    return false;
}

// A pose given relative to the head, as the same pose relative to the anchor, in the anchor's space.
XrPosef stay_pose(const XrPosef& p) {
    const float s = g_stay.sy, c = g_stay.cy;
    const float cs = c * c - s * s, sn = 2.f * s * c;   // cos and sin of the heading
    XrPosef out;
    out.position.x = g_stay.pos.x + p.position.x * cs + p.position.z * sn;
    out.position.y = g_stay.pos.y + p.position.y;
    out.position.z = g_stay.pos.z - p.position.x * sn + p.position.z * cs;
    out.orientation.w = c * p.orientation.w - s * p.orientation.y;
    out.orientation.x = c * p.orientation.x + s * p.orientation.z;
    out.orientation.y = c * p.orientation.y + s * p.orientation.w;
    out.orientation.z = c * p.orientation.z - s * p.orientation.x;
    return out;
}

// Once per submit, before the layer list is rebuilt. true = this frame's screen is placed from the anchor.
bool stay_update(const XrFrameEndInfo* info, int mono, int vd_drop_idx) {
    if (mono != 6 || info == nullptr || info->layers == nullptr) return false;
    const XrTime now = info->displayTime;
    if (g_stay.valid && (now - g_stay.last_cutscene > kStayGapNs || now < g_stay.last_cutscene)) g_stay.valid = false;
    g_stay.last_cutscene = now;
    // Switched off: the screen follows the head. The anchor is kept, so switching back on inside the
    // same cutscene returns the screen to where it was.
    if (g_mono_stay.load(std::memory_order_relaxed) != 1) return false;

    // The projection mode 6 turns into the movie quad: the first one with two views.
    const XrCompositionLayerProjection* proj = nullptr;
    for (uint32_t i = 0; i < info->layerCount && proj == nullptr; ++i) {
        const XrCompositionLayerBaseHeader* base = info->layers[i];
        if ((int)i == vd_drop_idx || base == nullptr || base->type != XR_TYPE_COMPOSITION_LAYER_PROJECTION) continue;
        const auto* p = reinterpret_cast<const XrCompositionLayerProjection*>(base);
        if (p->views != nullptr && p->viewCount >= 2) proj = p;
    }
    if (proj == nullptr) return false;
    if (g_stay.valid && g_stay.space != proj->space) g_stay.valid = false;

    const XrVector3f a = proj->views[0].pose.position, b = proj->views[1].pose.position;
    const XrVector3f head{ 0.5f * (a.x + b.x), 0.5f * (a.y + b.y), 0.5f * (a.z + b.z) };
    // Heading from the sum of both eyes' forward, so displays canted outward cancel.
    float fx = 0.f, fz = 0.f;
    for (int v = 0; v < 2; ++v) {
        const XrQuaternionf q = proj->views[v].pose.orientation;
        fx += -2.f * (q.x * q.z + q.w * q.y);
        fz += -(1.f - 2.f * (q.x * q.x + q.y * q.y));
    }

    bool place = !g_stay.valid;
    if (g_stay.valid) {
        const float dx = head.x - g_stay.pos.x, dy = head.y - g_stay.pos.y, dz = head.z - g_stay.pos.z;
        if (dx * dx + dy * dy + dz * dz > kStayAwayM * kStayAwayM) {
            if (g_stay.away_since == 0) g_stay.away_since = now;
            else if (now - g_stay.away_since > kStayAwayNs) place = true;
        } else {
            g_stay.away_since = 0;
        }
    }
    if (place) {
        // Looking nearly straight up or down gives no heading, and a head at the exact origin is a
        // headset not tracked yet. Until there is a pose to place from: the old place if there is one,
        // the head otherwise.
        const bool has_heading = fx * fx + fz * fz > 0.16f;   // the two forwards sum to length 2 when level
        const bool tracked = head.x != 0.f || head.y != 0.f || head.z != 0.f;
        if (!has_heading || !tracked) return g_stay.valid;
        const float half = 0.5f * atan2f(-fx, -fz);
        g_stay.valid = true;
        g_stay.space = proj->space;
        g_stay.pos   = head;
        g_stay.sy    = sinf(half);
        g_stay.cy    = cosf(half);
        g_stay.away_since = 0;
        logf("mono mode 6: the screen stays in the room -- placed from head (%.2f, %.2f, %.2f) m, heading %.0f deg",
             head.x, head.y, head.z, 2.f * half * 57.29578f);
    }
    return true;
}

// ---- black screens and fades over the whole view ---------------------------------------------------

// One armed frame used up. True when this frame is one.
bool fade_take() {
    int left = g_fade_arm.load(std::memory_order_relaxed);
    if (left <= 0) return false;
    // Fails only when the plugin set a new value meanwhile, and that one stands.
    g_fade_arm.compare_exchange_strong(left, left - 1, std::memory_order_relaxed);
    return g_fade_off.load(std::memory_order_relaxed) == 0;
}

// The application layer the four quads go under: UEVR's quad of the game's 2D layer, which is the first quad
// after the scene projection. -1 = leave this frame alone; each reason is logged the first time.
int fade_target(const XrFrameEndInfo* info, int mono, uint32_t ours, uint32_t max_total) {
    enum : uint32_t { kMode = 1u, kNoScene = 2u, kCylinder = 4u, kNoQuad = 8u, kNoRoom = 16u };
    uint32_t    why  = 0;
    const char* text = "";
    if (mono == 3 || mono == 4 || mono == 6 || mono == 7) {
        why = kMode; text = "a cutscene or Aim Frame mode is on";
    } else if (info->layers != nullptr) {
        bool scene = false;
        for (uint32_t i = 0; i < info->layerCount && why == 0; ++i) {
            const XrCompositionLayerBaseHeader* base = info->layers[i];
            if (base == nullptr) continue;
            if (base->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION) {
                // Not UEVR's dummy projection, which is a few pixels across and shows nothing.
                const auto* p = reinterpret_cast<const XrCompositionLayerProjection*>(base);
                scene = scene || (p->views != nullptr && p->viewCount > 0 && p->views[0].subImage.imageRect.extent.width > 8);
            } else if (scene && base->type == XR_TYPE_COMPOSITION_LAYER_QUAD) {
                // Subtraction, like the check on the whole list: layerCount is the application's number.
                if (ours <= max_total - halovr_fade::kQuads &&
                    info->layerCount <= max_total - halovr_fade::kQuads - ours) return (int)i;
                why = kNoRoom; text = "the frame has no room for four more layers";
            } else if (scene && base->type == XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR) {
                why = kCylinder; text = "UEVR's UI is set to a cylinder; only the flat one is covered";
            }
        }
        if (why == 0) {
            why  = scene ? kNoQuad : kNoScene;
            text = scene ? "the application submitted no 2D layer" : "the frame has no scene picture";
        }
    }
    g_fade_skipped.fetch_add(1, std::memory_order_relaxed);
    if (why != 0 && (g_fade_said & why) == 0) {
        g_fade_said |= why;
        logf("view fade: leaving a frame as it is: %s (said once)", text);
    }
    return -1;
}

// A frame with the four quads in it did not go through, and without them it did or would have.
void fade_strike(XrResult r) {
    if (++g_fade_strikes < kFadeStrikes || g_fade_off.load(std::memory_order_relaxed) != 0) return;
    g_fade_off.store(1, std::memory_order_relaxed);
    logf("view fade: OFF for this session: the runtime refused %d frames in a row that carried it (result %d). "
         "Fades stay on the game's own picture.", kFadeStrikes, (int)r);
}

// ---- the HUD's top and bottom parts -----------------------------------------------------------------

// One frame's worth. The quads live here, on xrEndFrame's stack, until next() returns.
struct HudFrame {
    XrCompositionLayerQuad quad[halovr_hud::kQuads];
    XrCompositionLayerQuad whole;       // the application's own quad, parked: it keeps its place while the parts show
    int      idx   = -1;                // the application layer this replaces or stands beside; -1 = nothing to do
    uint32_t shown = 0;                 // one bit per quad that shows something; 0 = the picture is in one piece
    bool     keep  = false;             // HALOVR_HUD_SPLIT_KEEP_PLACES

    static const XrCompositionLayerBaseHeader* ref(const XrCompositionLayerQuad& q) {
        return reinterpret_cast<const XrCompositionLayerBaseHeader*>(&q);
    }
    // The parts, in drawing order. With places kept, all five whether they show anything or not.
    uint32_t emit(const XrCompositionLayerBaseHeader** out) const {
        uint32_t n = 0;
        for (uint32_t i = 0; i < halovr_hud::kQuads; ++i) {
            if (keep || (shown & (1u << i)) != 0) out[n++] = ref(quad[i]);
        }
        return n;
    }
};

// Leave this frame alone, and say why the first time.
void hud_leave(uint32_t why, const char* text) {
    g_hud_skipped.fetch_add(1, std::memory_order_relaxed);
    if ((g_hud_said & why) != 0) return;
    g_hud_said |= why;
    logf("hud split: leaving the HUD in one piece: %s (said once)", text);
}

// UEVR's quad of the game's 2D layer: the first quad after the scene projection, as for the fade. -1 = none to cut.
int hud_target(const XrFrameEndInfo* info) {
    enum : uint32_t { kNoScene = 1u, kCylinder = 2u, kNoQuad = 4u, kPerEye = 8u };
    bool scene = false;
    for (uint32_t i = 0; info->layers != nullptr && i < info->layerCount; ++i) {
        const XrCompositionLayerBaseHeader* base = info->layers[i];
        if (base == nullptr) continue;
        if (base->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION) {
            // Not UEVR's dummy projection, which is a few pixels across and shows nothing.
            const auto* p = reinterpret_cast<const XrCompositionLayerProjection*>(base);
            scene = scene || (p->views != nullptr && p->viewCount > 0 && p->views[0].subImage.imageRect.extent.width > 8);
        } else if (scene && base->type == XR_TYPE_COMPOSITION_LAYER_QUAD) {
            // One quad per eye is UEVR's 2D screen, with the whole game on it.
            if (reinterpret_cast<const XrCompositionLayerQuad*>(base)->eyeVisibility == XR_EYE_VISIBILITY_BOTH) return (int)i;
            hud_leave(kPerEye, "each eye has its own 2D layer");
            return -1;
        } else if (scene && base->type == XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR) {
            hud_leave(kCylinder, "UEVR's UI is set to a cylinder; only the flat one can be cut");
            return -1;
        }
    }
    if (scene) hud_leave(kNoQuad, "the application submitted no 2D layer");
    else       hud_leave(kNoScene, "the frame has no scene picture");
    return -1;
}

// Nothing to show, and no time runs until the next frame that asks: both parts start from home then.
void hud_rest() {
    g_hud_ramp     = {};
    g_hud_ramp_qpc = 0;
    g_hud_in_parts = false;
}

// Works out this frame. `others`: the layers it holds without ours here, `max_total` what the list has room for.
void hud_plan(const XrFrameEndInfo* info, int mono, uint32_t others, uint32_t max_total, HudFrame* f) {
    enum : uint32_t { kMode = 16u, kNoRoom = 32u, kShape = 64u };
    const bool was_in_parts = g_hud_in_parts;
    g_hud_in_parts = false;
    int left = g_hud_arm.load(std::memory_order_acquire);
    if (left <= 0 || g_hud_off.load(std::memory_order_relaxed) != 0) { hud_rest(); return; }
    // Fails only when the plugin set a new value meanwhile, and that one stands.
    g_hud_arm.compare_exchange_strong(left, left - 1, std::memory_order_relaxed);

    if (mono == 3 || mono == 4 || mono == 6) {
        hud_rest();
        hud_leave(kMode, "a cutscene mode is on");
        return;
    }
    const int  flags = g_hud_flags.load(std::memory_order_relaxed);
    // Mode 7, the Aim Frame: the application's layers are dropped and the HUD is on the frame, whole.
    const bool whole = mono == 7 || (flags & HALOVR_HUD_SPLIT_WHOLE) != 0;
    f->keep = (flags & HALOVR_HUD_SPLIT_KEEP_PLACES) != 0;

    LARGE_INTEGER now{}, freq{};
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    const float dt = g_hud_ramp_qpc != 0 ? (float)((double)(now.QuadPart - g_hud_ramp_qpc) / (double)freq.QuadPart) : 0.f;
    g_hud_ramp_qpc = now.QuadPart;
    const bool show = (flags & HALOVR_HUD_SPLIT_SHOW) != 0;
    // The heights wait while the picture is whole, so the HUD is back where it was when a zoom or a fade ends. When
    // a menu follows instead, there are no parts on screen to slide home.
    if (!whole && !show && !was_in_parts) g_hud_ramp = {};
    else if (!whole) g_hud_ramp.step(show ? g_hud_top.load(std::memory_order_relaxed) : 0.f,
                                     show ? g_hud_bottom.load(std::memory_order_relaxed) : 0.f, dt);
    const bool parts = !whole && (show || !g_hud_ramp.flat());
    if (!parts && !f->keep) return;

    const int idx = hud_target(info);
    if (idx < 0) return;
    // Subtraction, like the check on the whole list: the counts are the application's.
    if (others > max_total - halovr_hud::kQuads) { hud_leave(kNoRoom, "the frame has no room for five more layers"); return; }
    const auto& ui = *reinterpret_cast<const XrCompositionLayerQuad*>(info->layers[idx]);
    halovr_hud::HudSplit s;
    s.top           = g_hud_ramp.top;
    s.bottom        = g_hud_ramp.bottom;
    s.top_border    = g_hud_top_border.load(std::memory_order_relaxed);
    s.bottom_border = g_hud_bottom_border.load(std::memory_order_relaxed);
    s.fill          = (flags & HALOVR_HUD_SPLIT_NO_FILL) == 0;
    const uint32_t shown = halovr_hud::build_hud_bands(ui, s, f->quad);
    if (shown == 0) { hud_leave(kShape, "its picture, its place or the cuts cannot be used"); return; }
    f->idx = idx;
    if (!parts) {
        for (XrCompositionLayerQuad& q : f->quad) halovr_hud::park(&q);
        return;
    }
    g_hud_in_parts = true;
    f->shown = shown;
    f->whole = ui;
    halovr_hud::park(&f->whole);
    if (!g_hud_said_first) {
        g_hud_said_first = true;
        const XrRect2Di& t = f->quad[halovr_hud::kTop].subImage.imageRect;
        const XrRect2Di& b = f->quad[halovr_hud::kBottom].subImage.imageRect;
        logf("hud split: the HUD is in parts: a %dx%d picture on a %.2f x %.2f m quad, cut after row %d and before row %d, %s",
             ui.subImage.imageRect.extent.width, ui.subImage.imageRect.extent.height, ui.size.width, ui.size.height,
             t.extent.height, b.offset.y - ui.subImage.imageRect.offset.y,
             f->keep ? "places in the list kept" : "places in the list not kept");
    }
}

// A frame that carried them did not go through, and without them it did or would have.
void hud_strike(XrResult r) {
    if (++g_hud_strikes < kHudStrikes || g_hud_off.load(std::memory_order_relaxed) != 0) return;
    g_hud_off.store(1, std::memory_order_relaxed);
    logf("hud split: OFF for this session: the runtime refused %d frames in a row that carried it (result %d). "
         "The HUD stays in one piece.", kHudStrikes, (int)r);
}

XRAPI_ATTR XrResult XRAPI_CALL layer_xrEndFrame(XrSession session, const XrFrameEndInfo* info) {
    PFN_xrEndFrame next = g_next_end_frame.load(std::memory_order_acquire);
    if (next == nullptr) return XR_ERROR_FUNCTION_UNSUPPORTED;   // cannot happen; not a crash if it does

    const uint64_t frame_no = g_frames_seen.fetch_add(1, std::memory_order_relaxed) + 1;
#if HALO_VR_DEV
    timing_on_end_frame(info);
#endif

    // UEVR'S VIRTUAL DESKTOP FIX, recognised by its dummy layer: a projection whose views are a few
    // pixels across (UEVR's DUMMY_VIRTUAL_DESKTOP swapchain is 4x4, 2x4 per eye). No game draws a
    // real view that small. Read from the APPLICATION's list before anything below rewrites it, and
    // only the first few layers: UEVR pushes the dummy first.
    //
    // DROPPED BY DEFAULT. The fix adds that layer and does nothing else, so leaving it out of the
    // frame is the fix switched off. UEVR cannot be told to keep it off: it checks for Virtual
    // Desktop's Streamer when the runtime starts, BEFORE it loads "Ignore Virtual Desktop Checks",
    // so the saved setting never applies and the fix returns at every launch through SteamVR while
    // the Streamer runs -- even when the headset is on Steam Link. With current Virtual Desktop it
    // makes head turns judder at a steady frame rate (measured 2026-12-02), and no other runtime
    // needs it. The plugin's xrlayervdfixdrop=0 keeps it.
    int vd_drop_idx = -1;
    if (info != nullptr && info->layers != nullptr) {
        const uint32_t scan = info->layerCount < 4u ? info->layerCount : 4u;
        for (uint32_t i = 0; i < scan; ++i) {
            const XrCompositionLayerBaseHeader* base = info->layers[i];
            if (base == nullptr || base->type != XR_TYPE_COMPOSITION_LAYER_PROJECTION) continue;
            const auto* p = reinterpret_cast<const XrCompositionLayerProjection*>(base);
            if (p->viewCount == 0 || p->views == nullptr) continue;
            const XrExtent2Di e = p->views[0].subImage.imageRect.extent;
            if (e.width > 0 && e.width <= 8 && e.height > 0 && e.height <= 8) {
                // Only with another projection left to show: a frame of the dummy alone is not
                // ours to empty.
                bool other_projection = false;
                for (uint32_t k = 0; k < info->layerCount && !other_projection; ++k) {
                    const XrCompositionLayerBaseHeader* o = info->layers[k];
                    other_projection = k != i && o != nullptr && o->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION;
                }
                const bool drop = other_projection && g_vd_fix_drop.load(std::memory_order_relaxed) != 0 &&
                                  g_runtime_steamvr.load(std::memory_order_relaxed) != 0;
                if (drop) {
                    vd_drop_idx = (int)i;
                    g_vd_fix_dropped.fetch_add(1, std::memory_order_relaxed);
                } else if (g_runtime_steamvr.load(std::memory_order_relaxed) != 0) {
                    // Kept on SteamVR (xrlayervdfixdrop=0): the case the menu warns about. On any
                    // other runtime the player ticked it by hand, and it is theirs.
                    g_vd_fix_frame.store(frame_no, std::memory_order_relaxed);
                }
                const int say = drop ? 2 : 1;
                if (g_vd_fix_logged != say) {
                    g_vd_fix_logged = say;
                    if (drop)
                        logf("UEVR's Virtual Desktop Fix is on (its %dx%d dummy projection layer is in the frame); "
                             "leaving that layer out, which turns the fix off (xrlayervdfixdrop=0 keeps it).",
                             e.width, e.height);
                    else
                        logf("UEVR's Virtual Desktop Fix is on (its %dx%d dummy projection layer is in the frame) "
                             "and is being kept. With current Virtual Desktop it makes head turns judder.",
                             e.width, e.height);
                }
                break;
            }
        }
    }

    // INCREMENT BEFORE LOADING THE CALLBACK, not after. The clearing side stores null and then spins
    // until this counter reaches zero; if we loaded first and incremented second, a clear could slip
    // into that gap, observe zero in flight, return to the plugin, and let the plugin free state we
    // are about to call into. Incrementing first makes the clear wait for us. The cost is one
    // relaxed add on a frame that is about to talk to a compositor.
    g_cb_inflight.fetch_add(1, std::memory_order_acquire);
    const HaloVrLayerEndFrameFn cb   = g_cb.load(std::memory_order_acquire);
    void* const                 user = g_cb_user.load(std::memory_order_acquire);

    XrResult result = XR_SUCCESS;
    bool     handled = false;

    // MONO is a reason to rebuild the layer list on its own, with or without a plugin callback and
    // with or without extra quads -- so it is folded into the same "do we patch this frame" decision
    // the quads use. One rebuild path, not two. READ AFTER THE CALLBACK: the plugin may set it from
    // inside the callback for the very frame being submitted (the Aim Frame switches per presented
    // frame), and a load taken before the call would apply that a frame late. Without a callback it
    // is read once, here, as before.
    int mono = g_projection_mono.load(std::memory_order_relaxed);

    // The view fade, read after the callback too: the plugin arms it from there for this very frame.
    bool fade_refused = false;   // the list with the four quads was refused; judged by how the retry goes
    bool hud_refused  = false;   // the same for the HUD's parts

    // A dropped Virtual Desktop Fix layer is a reason to rebuild the list too, like mono.
    const bool rebuild = info != nullptr && (cb != nullptr || mono != 0 || vd_drop_idx >= 0 ||
                                             g_fade_arm.load(std::memory_order_relaxed) > 0 ||
                                             g_hud_arm.load(std::memory_order_relaxed) > 0);
    if (!rebuild) hud_rest();
    if (rebuild) {
        const XrCompositionLayerBaseHeader* extra[HALOVR_LAYER_MAX_EXTRA_LAYERS];
        const uint32_t n = (cb != nullptr) ? cb(session, info, extra, HALOVR_LAYER_MAX_EXTRA_LAYERS, user) : 0u;
        mono = g_projection_mono.load(std::memory_order_relaxed);

        // One combined array. Sized for the runtime's realistic ceiling plus our own; anything
        // beyond it falls through to the untouched frame rather than truncating the
        // APPLICATION's layers, which would be a visible regression for the player.
        constexpr uint32_t kMaxTotal = 64;

        // THE VIEW FADE'S FOUR QUADS live on this stack frame, like every clone below: valid until next() returns.
        // TWO-CLOCKS: the application's own 2D quad, from this same submitted frame -- space and pose are copied from it
        // here at xrEndFrame, so whatever moves that quad moves these with it. Nothing comes from the game tick.
        XrCompositionLayerQuad fade_quad[halovr_fade::kQuads];
        int fade_idx = -1;
        if (fade_take() && n <= HALOVR_LAYER_MAX_EXTRA_LAYERS) {
            fade_idx = fade_target(info, mono, n, kMaxTotal);
            if (fade_idx >= 0 &&
                !halovr_fade::build_frame(*reinterpret_cast<const XrCompositionLayerQuad*>(info->layers[fade_idx]),
                                          g_fade_sample.load(std::memory_order_relaxed),
                                          g_fade_lap.load(std::memory_order_relaxed), fade_quad)) {
                g_fade_skipped.fetch_add(1, std::memory_order_relaxed);
                fade_idx = -1;
            }
        }

        // THE HUD'S PARTS. TWO-CLOCKS: the application's own 2D quad, from this same submitted frame -- space, pose and
        // size are copied from it here at xrEndFrame. The game tick supplies two heights and nothing else.
        HudFrame hud;
        if (n <= HALOVR_LAYER_MAX_EXTRA_LAYERS && info->layerCount <= kMaxTotal) {
            hud_plan(info, mono, info->layerCount + n + (fade_idx >= 0 ? halovr_fade::kQuads : 0u),
                     kMaxTotal, &hud);
        }

        if (n > HALOVR_LAYER_MAX_EXTRA_LAYERS) {
            // A caller that returned more than it was offered has miscounted, and the array it wrote
            // into is ours. Discard the whole batch rather than trusting any of it: presenting the
            // application's own frame is always a safe answer, and clamping would hide the bug.
            g_batch_refused.fetch_add(1, std::memory_order_relaxed);
        } else if (n > 0 || mono != 0 || vd_drop_idx >= 0 || fade_idx >= 0 || hud.idx >= 0) {
            // Subtraction, not addition: `layerCount + n` is unsigned and would WRAP on a bogus
            // count, turning an overflow check into a green light for a buffer overrun.
            if (n <= kMaxTotal && info->layerCount <= kMaxTotal - n && info->layers != nullptr) {
                const XrCompositionLayerBaseHeader* combined[kMaxTotal];
                uint32_t w = 0;

                // ---- MONO PROJECTION: clone-and-patch, never edit the app's memory --------------
                //
                // The application's layer structs are const and it may reuse them next frame, so
                // the rewrite happens on a copy that lives on THIS stack frame -- valid for exactly
                // as long as next() needs it (xrEndFrame is synchronous; the runtime has consumed
                // the structs by the time it returns). The copy is shallow on purpose: `next`
                // chains and the subImage swapchain handle are borrowed, not owned.
                //
                // The patch itself is one field per extra view: every view after the first is
                // given view[0]'s subImage (swapchain + array index + imageRect), so the runtime
                // composites the LEFT eye's pixels for both eyes. Pose and fov are left as the app
                // set them -- each eye is still reprojected from its own position, which is what
                // keeps head movement correct; only the CONTENT is shared.
                //
                // Bounded scratch: at most kMonoMaxLayers projection layers with kMonoMaxViews
                // views each. Anything beyond that is passed through UNPATCHED rather than refused
                // -- a cutscene with a stray extra layer must never lose the frame, only the fix.
                constexpr uint32_t kMonoMaxLayers = 4;
                constexpr uint32_t kMonoMaxViews  = 4;
                XrCompositionLayerProjection     mono_layer[kMonoMaxLayers];
                XrCompositionLayerProjectionView mono_view[kMonoMaxLayers][kMonoMaxViews];
                uint32_t mono_used = 0;

                // MODE 6 builds ONE quad here and drops the projection; it must outlive the loop
                // (next() reads it after), so it lives on this stack frame beside the mono clones.
                XrCompositionLayerQuad movie_quad{};
                bool                   have_movie = false;

                // MODE 6, THE SCREEN STAYS (set_mono_stay). The movie quad below, and every quad or
                // cylinder the application submits in a view space (UEVR's subtitle and menu quad
                // when its UI follows the view), are placed from the head as it was when the cutscene
                // began instead of from the live head. Clones, like the mono views: they live on this
                // stack frame until next() returns. More than kPinMax of a kind pass through unpinned.
                constexpr uint32_t kPinMax = 6;
                XrCompositionLayerQuad        pin_quad[kPinMax];
                XrCompositionLayerCylinderKHR pin_cyl[kPinMax];
                uint32_t pin_quads = 0, pin_cyls = 0;
                // TWO-CLOCKS: the projection's space, at xrEndFrame -- the anchor is latched from this submitted frame's own
                // eye poses and every later frame is placed from it here, at render rate. Nothing comes from the game tick:
                // the plugin sends only the on/off switch.
                const bool stay = stay_update(info, mono, vd_drop_idx);

                for (uint32_t i = 0; i < info->layerCount; ++i) {
                    const XrCompositionLayerBaseHeader* base = info->layers[i];
                    if ((int)i == vd_drop_idx) continue;   // UEVR's Virtual Desktop Fix (see the scan above)
                    // Under the 2D layer and over the scene.
                    if ((int)i == fade_idx) {
                        for (const XrCompositionLayerQuad& q : fade_quad) {
                            combined[w++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&q);
                        }
                    }

                    // The HUD's parts, in the 2D layer's own place in the drawing order: under UEVR's menu and
                    // our quads. Shown, they replace it; parked, they only hold their places before it.
                    if ((int)i == hud.idx && mono != 7) {
                        w += hud.emit(combined + w);
                        if (hud.shown != 0) {
                            if (hud.keep) combined[w++] = HudFrame::ref(hud.whole);
                            continue;
                        }
                    }

                    // MODES 3 AND 4 REMOVE A CLASS OF APP LAYER instead of rewriting one. They
                    // exist because mode 1 rewrote every projection frame on 2026-09-08 and the
                    // doubled cutscene did not change, which means the doubling is not a
                    // left/right mismatch inside the projection. The profile has UEVR presenting
                    // the game's Slate UI as its own quad (UI_OverlayType=0, UI_Size=2.0,
                    // UI_Distance=2.43) and the cutscene movie is drawn by Slate -- so the
                    // likeliest picture is the movie shown TWICE, once in the projection images
                    // and once on that quad, at different depths. Dropping one class at a time,
                    // live, says which copy is which. Mode 4 is also the candidate FIX: the
                    // movie alone, on a flat mono screen, with nothing doubled behind it.
                    // Our OWN appended quads are added after this loop and are unaffected.
                    if (base != nullptr && mono == 3 && base->type != XR_TYPE_COMPOSITION_LAYER_PROJECTION) {
                        static bool s_said3 = false;
                        if (!s_said3) { s_said3 = true; logf("mono mode 3: dropping app layer type=%d (first of them)", (int)base->type); }
                        g_mono_patched.fetch_add(1, std::memory_order_relaxed);
                        continue;
                    }
                    // MODE 7, THE AIM FRAME: drop all of the app's layers. The plugin's own quads carry
                    // the same eye image and HUD on the frame. EXCEPT a projection of a few pixels: UEVR's
                    // dummy, which draws nothing and is there because Virtual Desktop composites every
                    // layer with the top layer's pose. Keeping it keeps that working under the frame.
                    if (base != nullptr && mono == 7 && base->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION) {
                        const auto* p = reinterpret_cast<const XrCompositionLayerProjection*>(base);
                        if (p->views != nullptr && p->viewCount >= 1 &&
                            (int64_t)p->views[0].subImage.imageRect.extent.width *
                                    p->views[0].subImage.imageRect.extent.height <= 64) {
                            static bool s_said7 = false;
                            if (!s_said7) { s_said7 = true; logf("mono mode 7: keeping the app's dummy projection (a few pixels)"); }
                            combined[w++] = base;
                            continue;
                        }
                    }
                    if (base != nullptr && mono == 7) {
                        g_mono_patched.fetch_add(1, std::memory_order_relaxed);
                        continue;
                    }
                    if (base != nullptr && mono == 4 && base->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION) {
                        static bool s_said4 = false;
                        if (!s_said4) { s_said4 = true; logf("mono mode 4: dropping the projection layer (first of them); quads carry the frame"); }
                        g_mono_patched.fetch_add(1, std::memory_order_relaxed);
                        continue;
                    }

                    // MODE 6 -- THE SHIPPING FIX (2026-09-08 22:xx), and the one the user asked for:
                    // "target the cutscene image specifically without altering per-eye draw
                    // wholesale, so all other elements stay correct." Mode 5 re-centred the
                    // projection's per-eye fov and computed a convergence depth, but SteamVR did not
                    // honour that shift AS depth: the movie fused, yet the subtitles and pause menu
                    // -- UEVR's own quad, already stereo-correct at UI_Distance -- still doubled,
                    // because the eyes rested wherever the fov trick actually landed the movie, not
                    // at the UI. (Logs 21:56 confirmed the shift applied exactly as designed and the
                    // doubling stayed, which is what falsifies the fov-shift-as-convergence model.)
                    //
                    // So mode 6 stops touching the projection's stereo at all. It DROPS the
                    // projection (the doubled movie) and submits the movie as ITS OWN quad -- the
                    // same layer type the subtitles use, placed at a real pose. A quad is
                    // stereo-correct by construction: the runtime renders it to both eyes from its
                    // single pose, so it fuses at its distance the way the subtitle quad fuses at
                    // UI_Distance. Set the quad's distance = UI_Distance and the movie and the
                    // subtitles share one depth and one convergence. Every other layer -- subtitles,
                    // menu, our reticule -- is passed through untouched, which is the whole point.
                    //
                    // Source = view[0]'s sub-image (the left eye's render: the movie centred on
                    // black), shown to BOTH eyes. Head-locked: recomputed in front of the head every
                    // frame (the layer runs every xrEndFrame), which is how UEVR's follow-view UI
                    // behaves too. Sized to subtend the same angle the movie does now, so it looks
                    // the same but sits at a real depth; `size` frames it, `distance` moves it.
                    if (base != nullptr && mono == 6 && base->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION) {
                        const auto* src = reinterpret_cast<const XrCompositionLayerProjection*>(base);
                        if (!have_movie && src->views != nullptr && src->viewCount >= 2) {
                            const XrCompositionLayerProjectionView& v0 = src->views[0];
                            const XrFovf f = v0.fov;
                            const float half_h = 0.5f * (tanf(f.angleRight) - tanf(f.angleLeft));
                            const float half_v = 0.5f * (tanf(f.angleUp)    - tanf(f.angleDown));
                            const float size = g_mono_size.load(std::memory_order_relaxed);
                            float D = g_mono_distance.load(std::memory_order_relaxed);
                            if (!(D > 0.3f)) D = 2.43f;   // 0/infinity is meaningless for a real screen; UI default
                            // Head = midpoint of the two eye positions; facing = view[0]'s
                            // orientation. Forward is that orientation applied to local -Z.
                            const XrVector3f a = src->views[0].pose.position;
                            const XrVector3f b = src->views[1].pose.position;
                            XrQuaternionf q = v0.pose.orientation;
                            float hx = 0.5f * (a.x + b.x), hy = 0.5f * (a.y + b.y), hz = 0.5f * (a.z + b.z);
                            // THE SCREEN STAYS: the same placement, from the head and level heading the
                            // anchor holds. It is in this projection's space (stay_update checked).
                            if (stay) {
                                q = XrQuaternionf{ 0.f, g_stay.sy, 0.f, g_stay.cy };
                                hx = g_stay.pos.x; hy = g_stay.pos.y; hz = g_stay.pos.z;
                            }
                            const float fwdx = -2.f * (q.x * q.z + q.w * q.y);
                            const float fwdy = -2.f * (q.y * q.z - q.w * q.x);
                            const float fwdz = -(1.f - 2.f * (q.x * q.x + q.y * q.y));
                            // PLACEMENT (set_mono_place). up_m shifts the quad along the head's
                            // LOCAL up (rotated +Y of q); pitch tilts it about the local RIGHT axis.
                            // Both 0 by default -> orientation stays q and position stays the plain
                            // head+forward*D, i.e. shipped behaviour is untouched. Local up so the
                            // shift tracks head roll, matching the head-locked quad it moves.
                            const float up_m  = g_mono_up.load(std::memory_order_relaxed);
                            const float pitch = g_mono_pitch.load(std::memory_order_relaxed);
                            const float upx = 2.f * (q.x * q.y - q.w * q.z);
                            const float upy = 1.f - 2.f * (q.x * q.x + q.z * q.z);
                            const float upz = 2.f * (q.y * q.z + q.w * q.x);
                            // Tilt: q (x) local-X rotation by pitch. pitch=0 -> p=(1,0,0,0) -> qo=q.
                            const float ph = 0.5f * pitch, pw = cosf(ph), pxr = sinf(ph);
                            XrQuaternionf qo;
                            qo.w = q.w * pw - q.x * pxr;
                            qo.x = q.w * pxr + q.x * pw;
                            qo.y = q.y * pw + q.z * pxr;
                            qo.z = q.z * pw - q.y * pxr;
                            movie_quad.type          = XR_TYPE_COMPOSITION_LAYER_QUAD;
                            movie_quad.next          = nullptr;
                            movie_quad.layerFlags    = 0;   // opaque: the movie's black surround is the screen's border
                            movie_quad.space         = src->space;
                            movie_quad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
                            movie_quad.subImage      = v0.subImage;
                            movie_quad.pose.orientation = qo;
                            movie_quad.pose.position    = XrVector3f{ hx + fwdx * D + upx * up_m,
                                                                     hy + fwdy * D + upy * up_m,
                                                                     hz + fwdz * D + upz * up_m };
                            movie_quad.size          = XrExtent2Df{ 2.f * D * half_h * size, 2.f * D * half_v * size };
                            // Placed AT the projection's slot (first), so the subtitle/menu quads
                            // that come after it in the list draw ON TOP -- never occluded by the
                            // movie's opaque border.
                            combined[w++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&movie_quad);
                            have_movie = true;
                            g_mono_patched.fetch_add(1, std::memory_order_relaxed);
                            static float s_logD6 = -1.f, s_logS6 = -1.f;
                            if (fabsf(D - s_logD6) > 1e-4f || fabsf(size - s_logS6) > 1e-4f) {
                                s_logD6 = D; s_logS6 = size;
                                logf("mono mode 6: movie as a head-locked quad at %.2f m, size x%.2f -> %.2f x %.2f m; "
                                     "projection dropped, subtitles/menu/reticule untouched",
                                     D, size, movie_quad.size.width, movie_quad.size.height);
                            }
                            continue;
                        }
                        // A second projection this frame, or degenerate views: drop it too; the one
                        // quad already carries the movie.
                        g_mono_patched.fetch_add(1, std::memory_order_relaxed);
                        continue;
                    }

                    // THE SCREEN STAYS: the application's own head-riding layers stay with it.
                    if (stay && base != nullptr && base->type == XR_TYPE_COMPOSITION_LAYER_QUAD && pin_quads < kPinMax) {
                        const auto* sq = reinterpret_cast<const XrCompositionLayerQuad*>(base);
                        if (is_view_space(sq->space)) {
                            XrCompositionLayerQuad& d = pin_quad[pin_quads++];
                            d = *sq;
                            d.space = g_stay.space;
                            d.pose  = stay_pose(sq->pose);
                            combined[w++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&d);
                            continue;
                        }
                    }
                    if (stay && base != nullptr && base->type == XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR && pin_cyls < kPinMax) {
                        const auto* sc = reinterpret_cast<const XrCompositionLayerCylinderKHR*>(base);
                        if (is_view_space(sc->space)) {
                            XrCompositionLayerCylinderKHR& d = pin_cyl[pin_cyls++];
                            d = *sc;
                            d.space = g_stay.space;
                            d.pose  = stay_pose(sc->pose);
                            combined[w++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&d);
                            continue;
                        }
                    }

                    if ((mono == 1 || mono == 2 || mono == 5) && base != nullptr
                        && base->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION
                        && mono_used < kMonoMaxLayers) {
                        const auto* src = reinterpret_cast<const XrCompositionLayerProjection*>(base);
                        if (src->views != nullptr && src->viewCount >= 2 && src->viewCount <= kMonoMaxViews) {
                            // mode 1 = view[0] (left) to every eye; mode 2 = view[1] (right) to
                            // every eye. Two modes so a player can flip LIVE mid-cutscene: if the
                            // picture shifts, the movie is in the projection images; if it does
                            // not, it is somewhere the projection rewrite cannot reach.
                            const uint32_t sv = (mono == 2) ? 1u : 0u;
                            XrCompositionLayerProjection& dst = mono_layer[mono_used];
                            dst = *src;                                        // shallow clone
                            for (uint32_t v = 0; v < src->viewCount; ++v) {
                                mono_view[mono_used][v] = src->views[v];       // clone each view
                                if (v != sv) mono_view[mono_used][v].subImage = src->views[sv].subImage;
                            }
                            if (mono == 5) {
                                // MODE 5 -- THE FIX, built on what the eye dump of 2026-09-08
                                // 20:51 showed. Each eye image holds ONE copy of the movie, and
                                // the two eyes are PIXEL-IDENTICAL: the game composites the movie
                                // in screen space, at the same pixel coordinates in both views.
                                // The doubling is the headset's ASYMMETRIC FOV. UEVR renders and
                                // submits each eye with its own frustum -- on this rig the left
                                // eye spans tan -1.376..+0.839 and the right eye +0.839..-1.376
                                // mirrored -- so the PIXEL centre sits ~15 deg left of forward in
                                // the left eye and ~15 deg right in the right eye. Identical
                                // pixels, 30 deg apart: no pair of eyes can fuse that, and the
                                // player sees two ships. (Vertically both eyes agree, ~13 deg
                                // below the axis, which is why the doubling is horizontal only.)
                                //
                                // So the fix is not the pixels, it is the FRAME they are declared
                                // in: give every eye the SAME view -- view[0]'s image, pose and
                                // depth chain -- through the SAME symmetric fov, re-centred on the
                                // forward axis with the tangent extents the image was rendered at.
                                // The mapping from pixel to angle then matches in both eyes, the
                                // movie fuses as one picture dead ahead at infinity, and nothing
                                // is stretched (same tangent width, only shifted). The 3D world
                                // is mono for the duration; a cutscene does not care.
                                const XrFovf f  = src->views[sv].fov;
                                const float  tl = tanf(f.angleLeft), tr = tanf(f.angleRight);
                                const float  tu = tanf(f.angleUp),   td = tanf(f.angleDown);
                                // SIZE (set_mono_screen): scaling the declared tangent extents scales
                                // the picture uniformly, exactly as a flat screen shrinks with distance
                                // -- framing, with no effect on convergence, which is set separately
                                // below and for a different reason.
                                const float size   = g_mono_size.load(std::memory_order_relaxed);
                                const float half_h = 0.5f * (tr - tl) * size, half_v = 0.5f * (tu - td) * size;
                                XrFovf c = f;
                                c.angleRight = atanf(half_h); c.angleLeft = -c.angleRight;
                                c.angleUp    = atanf(half_v); c.angleDown = -c.angleUp;
                                // DISTANCE (set_mono_distance). With one identical frame per eye the
                                // picture has zero disparity, i.e. it sits at infinity -- and that
                                // is what doubled the SUBTITLES on 2026-09-08 21:15: UEVR's UI quad
                                // (subtitles, pause menu) sits 2.43 m away, and eyes converged on
                                // the movie see everything at 2.43 m ~1.5 deg apart. A finite D is
                                // one uniform disparity: the picture's centre is declared (ipd/2)/D
                                // to the RIGHT of forward in the left eye and the same to the LEFT
                                // in the right eye, so the eyes converge on it at D exactly as on a
                                // flat screen there. The IPD comes from the app's own two eye poses
                                // in the layer's metres, so no setting has to know it. Still a shift,
                                // never a stretch, and still rotation-only under the compositor.
                                float t = 0.f, ipd = 0.f;
                                const float D = g_mono_distance.load(std::memory_order_relaxed);
                                if (D > 0.f) {
                                    const XrVector3f& a = src->views[0].pose.position;
                                    const XrVector3f& b = src->views[1].pose.position;
                                    const float dx = b.x - a.x, dy = b.y - a.y, dz = b.z - a.z;
                                    ipd = sqrtf(dx * dx + dy * dy + dz * dz);
                                    if (!(ipd > 0.045f && ipd < 0.085f)) ipd = 0.064f;   // collapsed or absurd poses: a typical IPD
                                    t = (0.5f * ipd) / D;
                                    // Which view is the LEFT eye? The one the other sits to the right
                                    // of, in view[0]'s own frame: rotate +X by view[0]'s orientation
                                    // and project the eye-to-eye vector onto it.
                                    const XrQuaternionf& q = src->views[0].pose.orientation;
                                    const float rx = 1.f - 2.f * (q.y * q.y + q.z * q.z);
                                    const float ry = 2.f * (q.x * q.y + q.w * q.z);
                                    const float rz = 2.f * (q.x * q.z - q.w * q.y);
                                    if (dx * rx + dy * ry + dz * rz < 0.f) t = -t;     // view[1] is on the LEFT: mirror the shift
                                }
                                for (uint32_t v = 0; v < src->viewCount; ++v) {
                                    mono_view[mono_used][v] = src->views[sv];   // image, pose, next (depth) -- one view for every eye
                                    XrFovf fv = c;
                                    const float s = (v == 0) ? t : -t;          // left eye's centre to the right, right eye's to the left
                                    fv.angleLeft  = atanf(-half_h + s);
                                    fv.angleRight = atanf( half_h + s);
                                    mono_view[mono_used][v].fov = fv;
                                }
                                // On every CHANGE of distance (the plugin sends on change only, so this
                                // is bounded): the depth actually applied, with the IPD it was derived
                                // from -- the one number that says whether the poses were believable.
                                static float s_logged_D = -1.f, s_logged_size = -1.f;
                                if (fabsf(D - s_logged_D) > 1e-4f || fabsf(size - s_logged_size) > 1e-4f) {
                                    s_logged_D = D; s_logged_size = size;
                                    if (D > 0.f) logf("mono mode 5: picture converges at %.2f m (ipd %.4f m from the submitted eye "
                                                      "poses, per-eye centre shift %.3f deg), size x%.2f", D, ipd, atanf(t) * 57.29578f, size);
                                    else         logf("mono mode 5: picture at infinity (no per-eye shift), size x%.2f", size);
                                }
                                static bool s_said5 = false;
                                if (!s_said5) {
                                    s_said5 = true;
                                    logf("mono mode 5: view[0] to every eye through one re-centred fov -- raw tan L/R/U/D "
                                         "%.3f/%.3f/%.3f/%.3f -> +-%.3f horizontal, +-%.3f vertical (the pixel centre was "
                                         "%.1f deg off-axis horizontally, %.1f deg vertically)",
                                         tl, tr, tu, td, tanf(c.angleRight), tanf(c.angleUp),
                                         atanf(0.5f * (tl + tr)) * 57.29578f, atanf(0.5f * (tu + td)) * 57.29578f);
                                }
                            }
                            dst.views = mono_view[mono_used];
                            combined[w++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&dst);
                            ++mono_used;
                            g_mono_patched.fetch_add(1, std::memory_order_relaxed);
                            // ONCE: the positive proof that a projection layer was actually
                            // rewritten, with the shape we saw. Without this line a run where
                            // the switch applied but no layer ever matched (wrong type, viewCount
                            // outside 2..4, null views) is indistinguishable from one that
                            // worked -- which is exactly the run of 2026-09-08 14:38.
                            static bool s_said_first = false;
                            if (!s_said_first) {
                                s_said_first = true;
                                logf("mono: first projection layer patched -- views=%u, "
                                     "imageArrayIndex[0]=%u, rect[0]=%dx%d@%d,%d; every view "
                                     "now shows view[0]'s sub-image (poses/FOVs untouched)",
                                     src->viewCount,
                                     src->views[0].subImage.imageArrayIndex,
                                     src->views[0].subImage.imageRect.extent.width,
                                     src->views[0].subImage.imageRect.extent.height,
                                     src->views[0].subImage.imageRect.offset.x,
                                     src->views[0].subImage.imageRect.offset.y);
                                // INVENTORY OF EVERYTHING THE APP SUBMITTED THIS FRAME. The
                                // 2026-09-08 20:27 run rewrote every projection frame and the
                                // doubled cutscene did not change -- so the doubling is not a
                                // left/right mismatch inside the projection. Either it rides a
                                // DIFFERENT layer (UEVR submits Slate UI as its own quad, and the
                                // movie is drawn by Slate) or it is two copies inside one eye
                                // image. This list is what separates those: a second layer here,
                                // or not.
                                logf("mono: layer inventory this frame -- %u layer(s):", info->layerCount);
                                for (uint32_t k = 0; k < info->layerCount && k < 16; ++k) {
                                    const XrCompositionLayerBaseHeader* h = info->layers[k];
                                    if (h == nullptr) { logf("  [%u] <null>", k); continue; }
                                    if (h->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION) {
                                        const auto* pl = reinterpret_cast<const XrCompositionLayerProjection*>(h);
                                        logf("  [%u] PROJECTION views=%u flags=0x%llx", k, pl->viewCount,
                                             (unsigned long long)pl->layerFlags);
                                    } else if (h->type == XR_TYPE_COMPOSITION_LAYER_QUAD) {
                                        const auto* q = reinterpret_cast<const XrCompositionLayerQuad*>(h);
                                        logf("  [%u] QUAD eyeVisibility=%d size=%.3fx%.3f rect=%dx%d@%d,%d "
                                             "swapchain=%p flags=0x%llx", k, (int)q->eyeVisibility,
                                             q->size.width, q->size.height,
                                             q->subImage.imageRect.extent.width, q->subImage.imageRect.extent.height,
                                             q->subImage.imageRect.offset.x, q->subImage.imageRect.offset.y,
                                             (void*)q->subImage.swapchain, (unsigned long long)q->layerFlags);
                                    } else {
                                        logf("  [%u] type=%d (not projection/quad)", k, (int)h->type);
                                    }
                                }
                            }
                            continue;
                        }
                    }
                    combined[w++] = base;
                }
                // On an Aim Frame frame the application's quads are gone and the plugin parks its own copy of
                // them first; the parts keep the places before it.
                if (hud.idx >= 0 && mono == 7) w += hud.emit(combined + w);
                // OURS LAST, therefore topmost. The reticule must draw over the scene projection,
                // never under it.
                for (uint32_t i = 0; i < n; ++i) combined[w++] = extra[i];

                XrFrameEndInfo patched = *info;
                patched.layerCount = w;
                patched.layers     = combined;

                result  = next(session, &patched);
                handled = true;

                if (XR_SUCCEEDED(result)) {
                    // Only a frame that actually carried our quads counts as "appended"; a
                    // mono-only rebuild is tallied by g_mono_patched instead.
                    if (n > 0) g_layers_appended.fetch_add(1, std::memory_order_relaxed);
                    if (fade_idx >= 0) {
                        g_fade_strikes = 0;
                        g_fade_frames.fetch_add(1, std::memory_order_relaxed);
                    }
                    if (hud.idx >= 0) {
                        g_hud_strikes = 0;
                        if (hud.shown != 0) g_hud_frames.fetch_add(1, std::memory_order_relaxed);
                    }
                } else if (result == XR_ERROR_LAYER_INVALID
                        || result == XR_ERROR_LAYER_LIMIT_EXCEEDED
                        || result == XR_ERROR_SWAPCHAIN_RECT_INVALID
                        // The other answers a runtime may give to the fade's or the HUD's quads themselves.
                        || ((fade_idx >= 0 || hud.idx >= 0) &&
                            (result == XR_ERROR_VALIDATION_FAILURE || result == XR_ERROR_POSE_INVALID))) {
                    // FAIL OPEN, BUT ONLY FOR FAILURES THAT ARE OURS. Retry with the application's
                    // original list rather than dropping the player's frame: a missing overlay is
                    // cosmetic, a dropped frame in VR is nausea.
                    g_runtime_rejects.fetch_add(1, std::memory_order_relaxed);
                    fade_refused = fade_idx >= 0;
                    hud_refused  = hud.idx >= 0;
                    handled = false;
                } else {
                    // NOT OURS -- return it to the application untouched. The plugin-side hook had
                    // exactly this bug and it was measured on 2026-09-04: retrying a frame the
                    // runtime rejected for a STALE DISPLAY TIME (-30 TIME_INVALID) called xrEndFrame
                    // a second time on a finished frame (-37 CALL_ORDER_INVALID) and discarded the
                    // next one. Resubmitting cannot fix a time, a call order, or a lost session.
                    g_passthrough_rejects.fetch_add(1, std::memory_order_relaxed);
                    handled = true;
                    // Not retried, but a runtime that fails on the fade's or the HUD's quads this way would do so on
                    // every frame they are in. (A stale time or a lost session says nothing about them.)
                    if (result == XR_ERROR_RUNTIME_FAILURE) {
                        if (fade_idx >= 0) fade_strike(result);
                        if (hud.idx >= 0) hud_strike(result);
                    }
                }
            }
        }
    }

    g_cb_inflight.fetch_sub(1, std::memory_order_release);

    if (!handled) {
        const XrResult refused = result;
        result = next(session, info);
        if (fade_refused && XR_SUCCEEDED(result)) fade_strike(refused);
        if (hud_refused && XR_SUCCEEDED(result)) hud_strike(refused);
    }
    // Every release counted from here on belongs to the NEXT submit (swapchain_info). Same thread as the
    // application's copies, which come after this returns.
    g_release_mark.store(g_release_count.load(std::memory_order_relaxed), std::memory_order_relaxed);
    return result;
}

// ---- the swapchain table ------------------------------------------------------------------------

SwapchainSlot* swapchain_find(uint64_t handle) {
    if (handle == 0) return nullptr;
    for (SwapchainSlot& s : g_swapchains) {
        if (s.handle.load(std::memory_order_acquire) == handle) return &s;
    }
    return nullptr;
}

struct SwapchainLock {
    SwapchainLock() { while (g_swapchains_lock.test_and_set(std::memory_order_acquire)) { Sleep(0); } }
    ~SwapchainLock() { g_swapchains_lock.clear(std::memory_order_release); }
};

XRAPI_ATTR XrResult XRAPI_CALL layer_xrCreateSwapchain(XrSession session, const XrSwapchainCreateInfo* create_info,
                                                       XrSwapchain* swapchain) {
    PFN_xrCreateSwapchain next = g_next_create_swapchain.load(std::memory_order_acquire);
    if (next == nullptr) return XR_ERROR_FUNCTION_UNSUPPORTED;
    const XrResult r = next(session, create_info, swapchain);
    if (XR_SUCCEEDED(r) && swapchain != nullptr && create_info != nullptr) {
        const uint64_t h = (uint64_t)*swapchain;
        SwapchainLock lock;
        SwapchainSlot* free_slot = nullptr;
        for (SwapchainSlot& s : g_swapchains) {
            if (s.handle.load(std::memory_order_relaxed) == 0) { free_slot = &s; break; }
        }
        if (free_slot != nullptr && h != 0) {
            free_slot->width.store(create_info->width, std::memory_order_relaxed);
            free_slot->height.store(create_info->height, std::memory_order_relaxed);
            free_slot->seq.store(0, std::memory_order_relaxed);
            free_slot->handle.store(h, std::memory_order_release);   // last: a reader never sees it half-filled
        } else {
            g_swapchains_untracked.fetch_add(1, std::memory_order_relaxed);
        }
    }
    return r;
}

XRAPI_ATTR XrResult XRAPI_CALL layer_xrDestroySwapchain(XrSwapchain swapchain) {
    PFN_xrDestroySwapchain next = g_next_destroy_swapchain.load(std::memory_order_acquire);
    if (next == nullptr) return XR_ERROR_FUNCTION_UNSUPPORTED;
    {
        // Forgotten BEFORE the runtime destroys it, so the handle value can be reused by the runtime at once.
        SwapchainLock lock;
        if (SwapchainSlot* s = swapchain_find((uint64_t)swapchain)) s->handle.store(0, std::memory_order_release);
    }
    return next(swapchain);
}

XRAPI_ATTR XrResult XRAPI_CALL layer_xrReleaseSwapchainImage(XrSwapchain swapchain,
                                                             const XrSwapchainImageReleaseInfo* release_info) {
    PFN_xrReleaseSwapchainImage next = g_next_release_swapchain_image.load(std::memory_order_acquire);
    if (next == nullptr) return XR_ERROR_FUNCTION_UNSUPPORTED;
    const XrResult r = next(swapchain, release_info);
    // Counted only once the runtime has accepted it: a failed release left no new picture behind.
    if (XR_SUCCEEDED(r)) {
        SwapchainLock lock;
        if (SwapchainSlot* s = swapchain_find((uint64_t)swapchain)) {
            s->seq.store(g_release_count.fetch_add(1, std::memory_order_relaxed) + 1, std::memory_order_relaxed);
        }
    }
    return r;
}

// ---- the controller spaces ----------------------------------------------------------------------

struct HandLock {
    HandLock() { while (g_hand_lock.test_and_set(std::memory_order_acquire)) { Sleep(0); } }
    ~HandLock() { g_hand_lock.clear(std::memory_order_release); }
};

// "grip" anywhere in the name = grip; "aim" anywhere, or exactly "pose" (UEVR's aim action) = aim.
int pose_action_kind(const char* name) {
    if (name == nullptr) return -1;
    char low[XR_MAX_ACTION_NAME_SIZE] = {};
    for (size_t i = 0; i + 1 < sizeof(low) && name[i] != '\0'; ++i) {
        const char c = name[i];
        low[i] = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
    }
    if (strstr(low, "grip") != nullptr) return 1;
    if (strstr(low, "aim") != nullptr || strcmp(low, "pose") == 0) return 0;
    return -1;
}

XRAPI_ATTR XrResult XRAPI_CALL layer_xrCreateAction(XrActionSet action_set, const XrActionCreateInfo* create_info,
                                                    XrAction* action) {
    PFN_xrCreateAction next = g_next_create_action.load(std::memory_order_acquire);
    if (next == nullptr) return XR_ERROR_FUNCTION_UNSUPPORTED;
    const XrResult r = next(action_set, create_info, action);
    if (XR_SUCCEEDED(r) && action != nullptr && create_info != nullptr &&
        create_info->actionType == XR_ACTION_TYPE_POSE_INPUT) {
        const int kind = pose_action_kind(create_info->actionName);
        if (kind >= 0 && *action != XR_NULL_HANDLE) {
            HandLock lock;
            for (PoseActionSlot& s : g_pose_actions) {
                if (s.handle.load(std::memory_order_relaxed) == 0) {
                    s.kind.store(kind, std::memory_order_relaxed);
                    s.handle.store((uint64_t)*action, std::memory_order_release);
                    break;
                }
            }
        }
    }
    return r;
}

XRAPI_ATTR XrResult XRAPI_CALL layer_xrCreateActionSpace(XrSession session, const XrActionSpaceCreateInfo* create_info,
                                                         XrSpace* space) {
    PFN_xrCreateActionSpace next = g_next_create_action_space.load(std::memory_order_acquire);
    if (next == nullptr) return XR_ERROR_FUNCTION_UNSUPPORTED;
    const XrResult r = next(session, create_info, space);
    if (!XR_SUCCEEDED(r) || space == nullptr || create_info == nullptr || *space == XR_NULL_HANDLE) return r;

    int kind = -1;
    for (const PoseActionSlot& s : g_pose_actions) {
        if (s.handle.load(std::memory_order_acquire) == (uint64_t)create_info->action) {
            kind = s.kind.load(std::memory_order_relaxed);
            break;
        }
    }
    if (kind < 0) return r;

    // Which hand: the subaction path, as text. A space made without one (XR_NULL_PATH) tracks no
    // single hand and is left out.
    int hand = -1;
    PFN_xrPathToString p2s = g_next_path_to_string.load(std::memory_order_acquire);
    const XrInstance inst = (XrInstance)g_instance.load(std::memory_order_acquire);
    if (p2s != nullptr && inst != XR_NULL_HANDLE && create_info->subactionPath != XR_NULL_PATH) {
        char path[XR_MAX_PATH_LENGTH] = {};
        uint32_t len = 0;
        if (XR_SUCCEEDED(p2s(inst, create_info->subactionPath, (uint32_t)sizeof(path), &len, path))) {
            if (strcmp(path, "/user/hand/left") == 0)  hand = 0;
            if (strcmp(path, "/user/hand/right") == 0) hand = 1;
        }
    }
    if (hand < 0) return r;

    {
        HandLock lock;
        for (HandSpaceSlot& s : g_hand_spaces) {
            if (s.handle.load(std::memory_order_relaxed) == 0) {
                s.hand.store(hand, std::memory_order_relaxed);
                s.kind.store(kind, std::memory_order_relaxed);
                s.serial.store(g_hand_serial.fetch_add(1, std::memory_order_relaxed) + 1, std::memory_order_relaxed);
                s.handle.store((uint64_t)*space, std::memory_order_release);   // last: never seen half-filled
                break;
            }
        }
    }
    logf("controller space: %s hand, %s pose -> %p", hand == 0 ? "left" : "right", kind == 0 ? "aim" : "grip",
         (void*)*space);
    return r;
}

// Remembers the application's view spaces (g_view_spaces). Never fails or changes the call.
XRAPI_ATTR XrResult XRAPI_CALL layer_xrCreateReferenceSpace(XrSession session,
                                                            const XrReferenceSpaceCreateInfo* create_info,
                                                            XrSpace* space) {
    PFN_xrCreateReferenceSpace next = g_next_create_reference_space.load(std::memory_order_acquire);
    if (next == nullptr) return XR_ERROR_FUNCTION_UNSUPPORTED;
    const XrResult r = next(session, create_info, space);
    if (!XR_SUCCEEDED(r) || space == nullptr || create_info == nullptr || *space == XR_NULL_HANDLE) return r;
    if (create_info->referenceSpaceType != XR_REFERENCE_SPACE_TYPE_VIEW) return r;
    // Only a space exactly at the head: one made with an offset would need it carried into every pose.
    const XrPosef& o = create_info->poseInReferenceSpace;
    if (fabsf(o.position.x) + fabsf(o.position.y) + fabsf(o.position.z) > 1e-4f || fabsf(o.orientation.w) < 0.99999f) return r;
    for (std::atomic<uint64_t>& s : g_view_spaces) {
        uint64_t empty = 0;
        if (s.compare_exchange_strong(empty, (uint64_t)*space, std::memory_order_acq_rel)) {
            logf("view space: %p", (void*)*space);
            break;
        }
    }
    return r;
}

XRAPI_ATTR XrResult XRAPI_CALL layer_xrDestroySpace(XrSpace space) {
    PFN_xrDestroySpace next = g_next_destroy_space.load(std::memory_order_acquire);
    if (next == nullptr) return XR_ERROR_FUNCTION_UNSUPPORTED;
    for (std::atomic<uint64_t>& s : g_view_spaces) {
        uint64_t mine = (uint64_t)space;
        s.compare_exchange_strong(mine, 0, std::memory_order_acq_rel);
    }
    {
        // Forgotten BEFORE the runtime destroys it, so the plugin never hands the runtime a dead space.
        HandLock lock;
        for (HandSpaceSlot& s : g_hand_spaces) {
            if (s.handle.load(std::memory_order_relaxed) == (uint64_t)space) s.handle.store(0, std::memory_order_release);
        }
    }
    return next(space);
}

XRAPI_ATTR XrResult XRAPI_CALL layer_xrCreateSession(XrInstance instance,
                                                     const XrSessionCreateInfo* create_info,
                                                     XrSession* session) {
    PFN_xrCreateSession next = g_next_create_session.load(std::memory_order_acquire);
    if (next == nullptr) return XR_ERROR_FUNCTION_UNSUPPORTED;

    const XrResult r = next(instance, create_info, session);
    if (XR_SUCCEEDED(r) && session != nullptr) {
        g_session.store((uint64_t)*session, std::memory_order_release);
        logf("session created (%p)", (void*)*session);
    }
    return r;
}

XRAPI_ATTR XrResult XRAPI_CALL layer_xrDestroySession(XrSession session) {
    PFN_xrDestroySession next = g_next_destroy_session.load(std::memory_order_acquire);
    if (next == nullptr) return XR_ERROR_FUNCTION_UNSUPPORTED;

    // FORGET IT BEFORE DESTROYING IT, not after. get_session() is read by the plugin from another
    // thread; if we cleared afterwards there would be a window in which the plugin could hand a
    // destroyed session to xrCreateSwapchain.
    if (g_session.load(std::memory_order_acquire) == (uint64_t)session) {
        g_session.store(0, std::memory_order_release);
    }
    {
        // Its action spaces die with it, whether or not the application destroyed them first.
        HandLock lock;
        for (HandSpaceSlot& s : g_hand_spaces) s.handle.store(0, std::memory_order_release);
    }
    for (std::atomic<uint64_t>& s : g_view_spaces) s.store(0, std::memory_order_release);
    logf("session destroyed (%p)", (void*)session);
    return next(session);
}

XRAPI_ATTR XrResult XRAPI_CALL layer_xrDestroyInstance(XrInstance instance) {
    PFN_xrDestroyInstance next = g_next_destroy_instance.load(std::memory_order_acquire);
    if (next == nullptr) return XR_ERROR_FUNCTION_UNSUPPORTED;

    // The plugin may still be holding our API pointer. Drop the callback FIRST and wait for any
    // in-flight call, then forget the chain -- after this returns, every function pointer we hold
    // belongs to a destroyed instance and calling one is undefined.
    g_cb.store(nullptr, std::memory_order_release);
    while (g_cb_inflight.load(std::memory_order_acquire) != 0) { Sleep(0); }

    if (g_instance.load(std::memory_order_acquire) == (uint64_t)instance) {
        g_instance.store(0, std::memory_order_release);
        g_session.store(0, std::memory_order_release);
        g_next_end_frame.store(nullptr, std::memory_order_release);
        g_next_create_session.store(nullptr, std::memory_order_release);
        g_next_destroy_session.store(nullptr, std::memory_order_release);
        g_next_create_swapchain.store(nullptr, std::memory_order_release);
        g_next_destroy_swapchain.store(nullptr, std::memory_order_release);
        g_next_release_swapchain_image.store(nullptr, std::memory_order_release);
        g_next_create_action.store(nullptr, std::memory_order_release);
        g_next_create_action_space.store(nullptr, std::memory_order_release);
        g_next_destroy_space.store(nullptr, std::memory_order_release);
        g_next_path_to_string.store(nullptr, std::memory_order_release);
        g_next_gipa.store(nullptr, std::memory_order_release);
        {
            SwapchainLock lock;
            for (SwapchainSlot& s : g_swapchains) s.handle.store(0, std::memory_order_release);
        }
        HandLock lock;
        for (HandSpaceSlot& s : g_hand_spaces) s.handle.store(0, std::memory_order_release);
        for (PoseActionSlot& s : g_pose_actions) s.handle.store(0, std::memory_order_release);
        for (std::atomic<uint64_t>& s : g_view_spaces) s.store(0, std::memory_order_release);
        g_fade_arm.store(0, std::memory_order_relaxed);
        g_fade_off.store(0, std::memory_order_relaxed);   // the next instance may be on another runtime
        g_hud_arm.store(0, std::memory_order_relaxed);
        g_hud_off.store(0, std::memory_order_relaxed);
        g_hud_strikes = 0;
        g_fade_strikes = 0;
    }
    logf("instance destroyed (%p) -- frames_seen=%llu layers_appended=%llu mono_patched=%llu",
         (void*)instance,
         (unsigned long long)g_frames_seen.load(),
         (unsigned long long)g_layers_appended.load(),
         (unsigned long long)g_mono_patched.load(std::memory_order_relaxed));
    return next(instance);
}

// ============================================================================================
// The loader-facing dispatch
// ============================================================================================

XRAPI_ATTR XrResult XRAPI_CALL layer_xrGetInstanceProcAddr(XrInstance instance, const char* name,
                                                           PFN_xrVoidFunction* function) {
    PFN_xrGetInstanceProcAddr next = g_next_gipa.load(std::memory_order_acquire);
    if (next == nullptr) return XR_ERROR_FUNCTION_UNSUPPORTED;

    // THE INERT PATH. In any process that is not the game this is the only line that ever runs, and
    // it makes the layer indistinguishable from not being installed.
    if (!gate_ok()) return next(instance, name, function);

    if (name == nullptr || function == nullptr) return next(instance, name, function);

    // Wrap only what we need. Everything else -- hundreds of functions, including every one the
    // plugin later resolves through get_proc -- goes straight down the chain untouched.
    if (strcmp(name, "xrEndFrame") == 0) {
        *function = (PFN_xrVoidFunction)layer_xrEndFrame;
        return XR_SUCCESS;
    }
#if HALO_VR_DEV
    if (strcmp(name, "xrWaitFrame") == 0 && g_next_wait_frame.load(std::memory_order_acquire) != nullptr) {
        *function = (PFN_xrVoidFunction)layer_xrWaitFrame;
        return XR_SUCCESS;
    }
#endif
    if (strcmp(name, "xrCreateSession") == 0) {
        *function = (PFN_xrVoidFunction)layer_xrCreateSession;
        return XR_SUCCESS;
    }
    if (strcmp(name, "xrDestroySession") == 0) {
        *function = (PFN_xrVoidFunction)layer_xrDestroySession;
        return XR_SUCCESS;
    }
    if (strcmp(name, "xrDestroyInstance") == 0) {
        *function = (PFN_xrVoidFunction)layer_xrDestroyInstance;
        return XR_SUCCESS;
    }
    if (strcmp(name, "xrGetInstanceProcAddr") == 0) {
        *function = (PFN_xrVoidFunction)layer_xrGetInstanceProcAddr;
        return XR_SUCCESS;
    }
    // The swapchain table (swapchain_info). Handed out only when the function below us resolved; a
    // runtime without it gets its own answer, untouched.
    if (strcmp(name, "xrCreateSwapchain") == 0 && g_next_create_swapchain.load(std::memory_order_acquire) != nullptr) {
        *function = (PFN_xrVoidFunction)layer_xrCreateSwapchain;
        return XR_SUCCESS;
    }
    if (strcmp(name, "xrDestroySwapchain") == 0 && g_next_destroy_swapchain.load(std::memory_order_acquire) != nullptr) {
        *function = (PFN_xrVoidFunction)layer_xrDestroySwapchain;
        return XR_SUCCESS;
    }
    if (strcmp(name, "xrReleaseSwapchainImage") == 0 &&
        g_next_release_swapchain_image.load(std::memory_order_acquire) != nullptr) {
        *function = (PFN_xrVoidFunction)layer_xrReleaseSwapchainImage;
        return XR_SUCCESS;
    }
    // The controller spaces (hand_space). Same rule: only when the function below us resolved.
    if (strcmp(name, "xrCreateAction") == 0 && g_next_create_action.load(std::memory_order_acquire) != nullptr) {
        *function = (PFN_xrVoidFunction)layer_xrCreateAction;
        return XR_SUCCESS;
    }
    if (strcmp(name, "xrCreateActionSpace") == 0 &&
        g_next_create_action_space.load(std::memory_order_acquire) != nullptr) {
        *function = (PFN_xrVoidFunction)layer_xrCreateActionSpace;
        return XR_SUCCESS;
    }
    if (strcmp(name, "xrDestroySpace") == 0 && g_next_destroy_space.load(std::memory_order_acquire) != nullptr) {
        *function = (PFN_xrVoidFunction)layer_xrDestroySpace;
        return XR_SUCCESS;
    }
    // The view spaces (set_mono_stay). Same rule.
    if (strcmp(name, "xrCreateReferenceSpace") == 0 &&
        g_next_create_reference_space.load(std::memory_order_acquire) != nullptr) {
        *function = (PFN_xrVoidFunction)layer_xrCreateReferenceSpace;
        return XR_SUCCESS;
    }
    return next(instance, name, function);
}

XRAPI_ATTR XrResult XRAPI_CALL layer_xrCreateApiLayerInstance(const XrInstanceCreateInfo* info,
                                                              const XrApiLayerCreateInfo* layer_info,
                                                              XrInstance* instance) {
    // Validate what the loader handed us before dereferencing any of it. A layer that trusts this
    // struct blindly is a layer that crashes every OpenXR application on the machine the day a
    // loader ships a different struct version.
    if (info == nullptr || instance == nullptr ||
        layer_info == nullptr ||
        layer_info->structType != XR_LOADER_INTERFACE_STRUCT_API_LAYER_CREATE_INFO ||
        layer_info->structVersion != XR_API_LAYER_CREATE_INFO_STRUCT_VERSION ||
        layer_info->structSize != sizeof(XrApiLayerCreateInfo) ||
        layer_info->nextInfo == nullptr ||
        layer_info->nextInfo->structType != XR_LOADER_INTERFACE_STRUCT_API_LAYER_NEXT_INFO ||
        layer_info->nextInfo->structVersion != XR_API_LAYER_NEXT_INFO_STRUCT_VERSION ||
        layer_info->nextInfo->structSize != sizeof(XrApiLayerNextInfo) ||
        layer_info->nextInfo->nextGetInstanceProcAddr == nullptr ||
        layer_info->nextInfo->nextCreateApiLayerInstance == nullptr) {
        return XR_ERROR_INITIALIZATION_FAILED;
    }

    // Advance the chain by one link and pass it on. This is the contract every layer implements:
    // the copy we forward names the NEXT layer's info, never our own.
    XrApiLayerCreateInfo forwarded = *layer_info;
    forwarded.nextInfo = layer_info->nextInfo->next;

    const XrResult r = layer_info->nextInfo->nextCreateApiLayerInstance(info, &forwarded, instance);
    if (XR_FAILED(r)) return r;

    PFN_xrGetInstanceProcAddr next = layer_info->nextInfo->nextGetInstanceProcAddr;
    g_next_gipa.store(next, std::memory_order_release);

    // THE GATE IS EVALUATED HERE, once per instance, and everything after it is skipped when we are
    // not in the game. Note what is NOT above this line: no logging, no file I/O, no resolution of
    // anything. In a foreign process this function does the chain hop and returns.
    if (!gate_ok()) {
        g_instance.store((uint64_t)*instance, std::memory_order_release);
        return r;
    }

    // We are in the game. Resolve the functions we wrap, from the chain BELOW us.
    auto resolve = [&](const char* n) -> PFN_xrVoidFunction {
        PFN_xrVoidFunction f = nullptr;
        if (XR_FAILED(next(*instance, n, &f))) return nullptr;
        return f;
    };
    g_next_end_frame.store       ((PFN_xrEndFrame)       resolve("xrEndFrame"),       std::memory_order_release);
    g_next_create_session.store  ((PFN_xrCreateSession)  resolve("xrCreateSession"),  std::memory_order_release);
    g_next_destroy_session.store ((PFN_xrDestroySession) resolve("xrDestroySession"), std::memory_order_release);
    g_next_destroy_instance.store((PFN_xrDestroyInstance)resolve("xrDestroyInstance"),std::memory_order_release);
    g_next_create_swapchain.store((PFN_xrCreateSwapchain)resolve("xrCreateSwapchain"), std::memory_order_release);
    g_next_destroy_swapchain.store((PFN_xrDestroySwapchain)resolve("xrDestroySwapchain"), std::memory_order_release);
    g_next_release_swapchain_image.store((PFN_xrReleaseSwapchainImage)resolve("xrReleaseSwapchainImage"),
                                         std::memory_order_release);
    g_next_path_to_string.store((PFN_xrPathToString)resolve("xrPathToString"), std::memory_order_release);
    g_next_create_action.store((PFN_xrCreateAction)resolve("xrCreateAction"), std::memory_order_release);
    g_next_create_action_space.store((PFN_xrCreateActionSpace)resolve("xrCreateActionSpace"), std::memory_order_release);
    g_next_destroy_space.store((PFN_xrDestroySpace)resolve("xrDestroySpace"), std::memory_order_release);
    g_next_create_reference_space.store((PFN_xrCreateReferenceSpace)resolve("xrCreateReferenceSpace"),
                                        std::memory_order_release);
#if HALO_VR_DEV
    g_next_wait_frame.store((PFN_xrWaitFrame)resolve("xrWaitFrame"), std::memory_order_release);
#endif

    const uint64_t prev = g_instance.exchange((uint64_t)*instance, std::memory_order_acq_rel);

    _snprintf_s(g_build_stamp, sizeof(g_build_stamp), _TRUNCATE,
                HALOVR_LAYER_NAME " abi=%u (built " __DATE__ " " __TIME__ ")",
                (unsigned)HALOVR_LAYER_ABI_VERSION);

    logf("%s", g_build_stamp);
    logf("gate: %s", g_gate_reason);
    logf("instance %p created; app='%s'; xrEndFrame(next)=%p",
         (void*)*instance,
         info->applicationInfo.applicationName,
         (void*)g_next_end_frame.load());

    // WHICH RUNTIME. Only SteamVR's has the Virtual Desktop Fix dropped: that is the one UEVR switches
    // it on for by itself (when Virtual Desktop's Streamer is running), and the one where it was
    // measured to judder. On any other runtime a fix the player ticked by hand is left alone.
    {
        int steamvr = 0;
        const auto get_props = (PFN_xrGetInstanceProperties)resolve("xrGetInstanceProperties");
        XrInstanceProperties props{XR_TYPE_INSTANCE_PROPERTIES};
        if (get_props != nullptr && XR_SUCCEEDED(get_props(*instance, &props))) {
            steamvr = strstr(props.runtimeName, "SteamVR") != nullptr ? 1 : 0;
            logf("runtime: '%s' (Virtual Desktop Fix %s)", props.runtimeName,
                 steamvr ? "dropped when UEVR turns it on" : "left as UEVR sets it");
        } else {
            logf("runtime: properties unavailable (Virtual Desktop Fix left as UEVR sets it)");
        }
        g_runtime_steamvr.store(steamvr, std::memory_order_relaxed);
    }

    if (prev != 0) {
        // ONE INSTANCE IS ASSUMED, and this line is here so the assumption is visible if it ever
        // stops holding. UEVR creates exactly one XrInstance. If a host created a second, the
        // handles the plugin reads through get_instance()/get_session() would silently start
        // describing the newer one -- which is a wrong answer, not a crash, and therefore the kind
        // that goes unnoticed. If this line ever appears in a log, the state above needs to become
        // a small per-instance table.
        logf("WARNING: a SECOND XrInstance was created (previous %p). The bridge tracks only the "
             "newest; the plugin's handles now describe that one.", (void*)prev);
    }
    return r;
}

// ============================================================================================
// The API handed to halo_vr.dll
// ============================================================================================

XRAPI_ATTR XrInstance XRAPI_CALL api_get_instance(void) {
    return (XrInstance)g_instance.load(std::memory_order_acquire);
}

XRAPI_ATTR XrSession XRAPI_CALL api_get_session(void) {
    return (XrSession)g_session.load(std::memory_order_acquire);
}

XRAPI_ATTR PFN_xrVoidFunction XRAPI_CALL api_get_proc(const char* name) {
    PFN_xrGetInstanceProcAddr next = g_next_gipa.load(std::memory_order_acquire);
    const uint64_t inst = g_instance.load(std::memory_order_acquire);
    if (next == nullptr || inst == 0 || name == nullptr) return nullptr;

    PFN_xrVoidFunction f = nullptr;
    if (XR_FAILED(next((XrInstance)inst, name, &f))) return nullptr;
    return f;
}

XRAPI_ATTR int XRAPI_CALL api_set_end_frame_callback(HaloVrLayerEndFrameFn fn, void* user) {
    if (fn == nullptr) {
        g_cb.store(nullptr, std::memory_order_release);
        // BLOCK UNTIL QUIESCENT. The caller is entitled to tear down whatever the callback reads
        // the instant this returns, which is only true if no submit-thread call is still inside it.
        while (g_cb_inflight.load(std::memory_order_acquire) != 0) { Sleep(0); }
        g_cb_user.store(nullptr, std::memory_order_release);
        logf("end-frame callback cleared");
        return 1;
    }
    if (!gate_ok()) return 0;
    // User pointer FIRST, then the function: the submit thread reads the function to decide whether
    // to call at all, so publishing it last means it never sees a function with a stale user value.
    g_cb_user.store(user, std::memory_order_release);
    g_cb.store(fn, std::memory_order_release);
    logf("end-frame callback registered (%p)", (void*)fn);
    return 1;
}

XRAPI_ATTR uint64_t XRAPI_CALL api_frames_seen(void) {
    return g_frames_seen.load(std::memory_order_relaxed);
}

XRAPI_ATTR uint32_t XRAPI_CALL api_issue_flags(void) {
    if (g_enabled.load(std::memory_order_acquire) != 1) return 0;
    uint32_t flags = 0;
    const uint64_t seen = g_vd_fix_frame.load(std::memory_order_relaxed);
    // ~2 s at 90 Hz. Unticking the fix (or dropping it again) clears the box once that many frames
    // pass without a kept dummy layer.
    if (seen != 0 && g_frames_seen.load(std::memory_order_relaxed) - seen < 180) flags |= HALOVR_ISSUE_VD_FIX;
    return flags;
}

XRAPI_ATTR int XRAPI_CALL api_set_vd_fix_drop(int on) {
    if (g_enabled.load(std::memory_order_acquire) != 1) return 0;
    g_vd_fix_drop.store(on != 0 ? 1 : 0, std::memory_order_relaxed);
    return 1;
}

XRAPI_ATTR uint64_t XRAPI_CALL api_layers_appended(void) {
    return g_layers_appended.load(std::memory_order_relaxed);
}

XRAPI_ATTR const char* XRAPI_CALL api_status(void) {
    uint32_t tracked = 0;
    for (const SwapchainSlot& s : g_swapchains) tracked += s.handle.load(std::memory_order_relaxed) != 0 ? 1u : 0u;
    _snprintf_s(g_status_line, sizeof(g_status_line), _TRUNCATE,
                "%s | gate=%s | instance=%p session=%p next_end_frame=%p | frames=%llu "
                "appended=%llu refused=%llu rejects=%llu passthrough=%llu | cb=%s | mono=%d patched=%llu "
                "frameflips=%llu | fade=%s frames=%llu skipped=%llu | hud_split=%s frames=%llu skipped=%llu | "
                "swapchains=%u untracked=%llu releases=%llu",
                g_build_stamp, g_gate_reason,
                (void*)g_instance.load(), (void*)g_session.load(),
                (void*)g_next_end_frame.load(),
                (unsigned long long)g_frames_seen.load(),
                (unsigned long long)g_layers_appended.load(),
                (unsigned long long)g_batch_refused.load(),
                (unsigned long long)g_runtime_rejects.load(),
                (unsigned long long)g_passthrough_rejects.load(),
                g_cb.load() != nullptr ? "set" : "none",
                g_projection_mono.load(std::memory_order_relaxed),
                (unsigned long long)g_mono_patched.load(std::memory_order_relaxed),
                (unsigned long long)g_frame_mode_flips.load(std::memory_order_relaxed),
                g_fade_off.load(std::memory_order_relaxed) != 0 ? "refused" : (g_fade_arm.load(std::memory_order_relaxed) > 0 ? "armed" : "idle"),
                (unsigned long long)g_fade_frames.load(std::memory_order_relaxed),
                (unsigned long long)g_fade_skipped.load(std::memory_order_relaxed),
                g_hud_off.load(std::memory_order_relaxed) != 0 ? "refused" : (g_hud_arm.load(std::memory_order_relaxed) > 0 ? "armed" : "idle"),
                (unsigned long long)g_hud_frames.load(std::memory_order_relaxed),
                (unsigned long long)g_hud_skipped.load(std::memory_order_relaxed),
                tracked, (unsigned long long)g_swapchains_untracked.load(std::memory_order_relaxed),
                (unsigned long long)g_release_count.load(std::memory_order_relaxed));
    return g_status_line;
}

// Names for the log, indexed by mode. Kept in ONE place so the flip line and the plugin's line
// cannot describe the same number two different ways.
const char* mono_mode_name(int m) {
    switch (m) {
        case 1:  return "ON mode 1: left eye's image to every view";
        case 2:  return "ON mode 2: right eye's image to every view";
        case 3:  return "ON mode 3: app QUAD layers dropped, projection kept";
        case 4:  return "ON mode 4: PROJECTION dropped, app quad layers kept";
        case 5:  return "ON mode 5: view[0] to every eye through one re-centred symmetric fov (fov-shift attempt)";
        case 6:  return "ON mode 6: movie as its own head-locked quad, projection dropped (the fix)";
        case 7:  return "ON mode 7: all app layers dropped, the Aim Frame carries them";
        default: return "OFF";
    }
}

XRAPI_ATTR int XRAPI_CALL api_set_projection_mono(int on) {
    // Behind the gate like everything else: an inert layer must not start rewriting a stranger's
    // projection layers because a plugin asked. g_enabled is the same decision xrEndFrame honours.
    if (g_enabled.load(std::memory_order_acquire) != 1) return 0;
    // 0 = off, 1/2 = left/right eye to every view, 3 = drop app quads, 4 = drop the projection,
    // 5 = one view/one re-centred fov (fov-shift attempt), 6 = movie as its own quad (the fix).
    // Anything outside clamps. See mono_mode_name().
    const int want = (on <= 0) ? 0 : ((on >= 7) ? 7 : on);
    const int prev = g_projection_mono.exchange(want, std::memory_order_relaxed);
    // Say so in the LAYER's log, on change only. The plugin logs what it asked for; this is the
    // record of what the layer actually accepted, plus how many frames it had rewritten up to the
    // flip -- so an OFF line reads as "N frames went mono", not just "switched".
    //
    // EXCEPT THE AIM FRAME'S OWN SWITCHES (to or from 7): those come from inside xrEndFrame on every
    // zoom, and the file write here (open, append, close) is not something to do on the submit
    // thread each time. Counted instead, and the count rides the status line.
    if (prev != want && (prev == 7 || want == 7)) {
        g_frame_mode_flips.fetch_add(1, std::memory_order_relaxed);
    } else if (prev != want) {
        logf("mono projection %s (layers rewritten/dropped so far=%llu)", mono_mode_name(want),
             (unsigned long long)g_mono_patched.load(std::memory_order_relaxed));
    }
    return 1;
}

XRAPI_ATTR int XRAPI_CALL api_set_mono_screen(float meters, float size) {
    if (g_enabled.load(std::memory_order_acquire) != 1) return 0;
    // Depth: 0 (or nonsense) = infinity; otherwise a sane screen -- nearer than 0.3 m is a wall
    // of pixels and past 100 m is infinity to the eye anyway. Size: 0.25..1.5 of as-rendered;
    // beyond 1.5 the declared frustum nears 60 deg half-angles and the picture's edges leave the
    // display. Both logged where they are APPLIED (xrEndFrame, on change), with the IPD the
    // depth was derived from, rather than here.
    const bool  finite = (meters == meters) && meters > 0.f;
    const float want_d = !finite ? 0.f : ((meters < 0.3f) ? 0.3f : ((meters > 100.f) ? 100.f : meters));
    const float want_s = !(size == size) ? 1.f : ((size < 0.25f) ? 0.25f : ((size > 1.5f) ? 1.5f : size));
    g_mono_distance.store(want_d, std::memory_order_relaxed);
    g_mono_size.store(want_s, std::memory_order_relaxed);
    return 1;
}

XRAPI_ATTR int XRAPI_CALL api_set_mono_place(float up_m, float pitch_rad) {
    if (g_enabled.load(std::memory_order_acquire) != 1) return 0;
    // Sane bounds: +-1 m of vertical shift is already off-screen, +-0.6 rad (~34 deg) of tilt is
    // well past useful. NaN -> 0 (no shift / no tilt), so a garbage caller cannot fling the screen.
    const float u = (up_m == up_m) ? ((up_m < -1.f) ? -1.f : (up_m > 1.f ? 1.f : up_m)) : 0.f;
    const float p = (pitch_rad == pitch_rad) ? ((pitch_rad < -0.6f) ? -0.6f : (pitch_rad > 0.6f ? 0.6f : pitch_rad)) : 0.f;
    g_mono_up.store(u, std::memory_order_relaxed);
    g_mono_pitch.store(p, std::memory_order_relaxed);
    return 1;
}

XRAPI_ATTR int XRAPI_CALL api_set_mono_stay(int on) {
    if (g_enabled.load(std::memory_order_acquire) != 1) return 0;
    g_mono_stay.store(on != 0 ? 1 : 0, std::memory_order_relaxed);
    return 1;
}

XRAPI_ATTR int XRAPI_CALL api_set_view_fade(int arm_frames, int sample, float lap_m) {
    if (g_enabled.load(std::memory_order_acquire) != 1) return 0;
    if (g_fade_off.load(std::memory_order_relaxed) != 0) return -1;
    // Bounds and a lap that is not a number are the geometry's to settle (build_frame).
    g_fade_sample.store((sample < 0 || sample > 3) ? 0 : sample, std::memory_order_relaxed);
    g_fade_lap.store(lap_m, std::memory_order_relaxed);
    g_fade_arm.store(arm_frames < 0 ? 0 : (arm_frames > HALOVR_VIEW_FADE_FRAMES ? HALOVR_VIEW_FADE_FRAMES : arm_frames),
                     std::memory_order_relaxed);
    return 1;
}

XRAPI_ATTR int XRAPI_CALL api_set_hud_split(int arm_frames, float top, float bottom, float top_border,
                                            float bottom_border, int flags) {
    if (g_enabled.load(std::memory_order_acquire) != 1) return 0;
    if (g_hud_off.load(std::memory_order_relaxed) != 0) return -1;
    // Numbers out of range, or that are none, are the geometry's to settle (build_hud_bands).
    g_hud_top.store(top, std::memory_order_relaxed);
    g_hud_bottom.store(bottom, std::memory_order_relaxed);
    g_hud_top_border.store(top_border, std::memory_order_relaxed);
    g_hud_bottom_border.store(bottom_border, std::memory_order_relaxed);
    g_hud_flags.store(flags, std::memory_order_relaxed);
    g_hud_arm.store(arm_frames < 0 ? 0 : (arm_frames > HALOVR_HUD_SPLIT_FRAMES ? HALOVR_HUD_SPLIT_FRAMES : arm_frames),
                    std::memory_order_release);
    return 1;
}

XRAPI_ATTR int XRAPI_CALL api_swapchain_info(XrSwapchain swapchain, uint32_t* width, uint32_t* height,
                                             uint64_t* seq, uint64_t* mark) {
    if (g_enabled.load(std::memory_order_acquire) != 1) return 0;
    const SwapchainSlot* s = swapchain_find((uint64_t)swapchain);
    if (s == nullptr) return 0;
    if (width != nullptr) *width = s->width.load(std::memory_order_relaxed);
    if (height != nullptr) *height = s->height.load(std::memory_order_relaxed);
    if (seq != nullptr) *seq = s->seq.load(std::memory_order_relaxed);
    if (mark != nullptr) *mark = g_release_mark.load(std::memory_order_relaxed);
    return 1;
}

XRAPI_ATTR XrSpace XRAPI_CALL api_hand_space(uint32_t hand, uint32_t kind) {
    if (g_enabled.load(std::memory_order_acquire) != 1) return XR_NULL_HANDLE;
    uint64_t best = 0, best_serial = 0;
    for (const HandSpaceSlot& s : g_hand_spaces) {
        const uint64_t h = s.handle.load(std::memory_order_acquire);
        if (h == 0) continue;
        if (s.hand.load(std::memory_order_relaxed) != (int)hand || s.kind.load(std::memory_order_relaxed) != (int)kind) continue;
        const uint64_t ser = s.serial.load(std::memory_order_relaxed);
        if (ser >= best_serial) { best = h; best_serial = ser; }
    }
    return (XrSpace)best;
}

const HaloVrLayerApi g_api = {
    (uint32_t)sizeof(HaloVrLayerApi),
    HALOVR_LAYER_ABI_VERSION,
    g_build_stamp,
    api_get_instance,
    api_get_session,
    api_get_proc,
    api_set_end_frame_callback,
    api_frames_seen,
    api_layers_appended,
    api_status,
    api_set_projection_mono,   // appended after ABI 1; callers size-check before use
    api_set_mono_screen,       // second append; same discipline
    api_set_mono_place,        // third append; same discipline
    api_swapchain_info,        // fourth append; same discipline
    api_hand_space,            // fifth append; same discipline
    api_issue_flags,           // sixth append; same discipline
    api_set_vd_fix_drop,       // seventh append; same discipline
    api_set_mono_stay,         // eighth append; same discipline
    api_set_view_fade,         // ninth append; same discipline
    api_set_hud_split,         // tenth append; same discipline
};

}   // namespace

// ============================================================================================
// Exports
// ============================================================================================

extern "C" {

// The plugin's entry point into the layer. Deliberately refuses rather than adapts: see the
// versioning section of XrLayerAbi.h for why a contract that cannot detect its own skew is the
// failure this project has already paid for once.
__declspec(dllexport) XRAPI_ATTR const HaloVrLayerApi* XRAPI_CALL
halovr_layer_get_api(uint32_t abi_version) {
    if (abi_version != HALOVR_LAYER_ABI_VERSION) return nullptr;
    if (!gate_ok()) return nullptr;
    return &g_api;
}

// The loader's entry point into the layer, and the only symbol the OpenXR loader looks for.
//
// THIS RUNS IN EVERY OPENXR APPLICATION ON THE MACHINE once the layer is registered implicitly. It
// must succeed, cheaply, and without doing anything -- the gate is evaluated at instance creation,
// not here, because refusing to negotiate is the one thing that could stop an unrelated application
// from starting.
__declspec(dllexport) XRAPI_ATTR XrResult XRAPI_CALL
xrNegotiateLoaderApiLayerInterface(const XrNegotiateLoaderInfo* loader_info,
                                   const char* api_layer_name,
                                   XrNegotiateApiLayerRequest* api_layer_request) {
    if (loader_info == nullptr || api_layer_request == nullptr) return XR_ERROR_INITIALIZATION_FAILED;

    if (loader_info->structType    != XR_LOADER_INTERFACE_STRUCT_LOADER_INFO ||
        loader_info->structVersion != XR_LOADER_INFO_STRUCT_VERSION ||
        loader_info->structSize    != sizeof(XrNegotiateLoaderInfo)) {
        return XR_ERROR_INITIALIZATION_FAILED;
    }
    if (api_layer_request->structType    != XR_LOADER_INTERFACE_STRUCT_API_LAYER_REQUEST ||
        api_layer_request->structVersion != XR_API_LAYER_INFO_STRUCT_VERSION ||
        api_layer_request->structSize    != sizeof(XrNegotiateApiLayerRequest)) {
        return XR_ERROR_INITIALIZATION_FAILED;
    }
    if (XR_CURRENT_LOADER_API_LAYER_VERSION < loader_info->minInterfaceVersion ||
        XR_CURRENT_LOADER_API_LAYER_VERSION > loader_info->maxInterfaceVersion) {
        return XR_ERROR_INITIALIZATION_FAILED;
    }
    if (XR_CURRENT_API_VERSION < loader_info->minApiVersion ||
        XR_CURRENT_API_VERSION > loader_info->maxApiVersion) {
        return XR_ERROR_INITIALIZATION_FAILED;
    }
    // A loader may ask a multi-layer library which layer it wants. We publish exactly one, so any
    // other name is not ours.
    if (api_layer_name != nullptr && api_layer_name[0] != '\0' &&
        strcmp(api_layer_name, HALOVR_LAYER_NAME) != 0) {
        return XR_ERROR_INITIALIZATION_FAILED;
    }

    api_layer_request->layerInterfaceVersion  = XR_CURRENT_LOADER_API_LAYER_VERSION;
    api_layer_request->layerApiVersion        = XR_CURRENT_API_VERSION;
    api_layer_request->getInstanceProcAddr    = layer_xrGetInstanceProcAddr;
    api_layer_request->createApiLayerInstance = layer_xrCreateApiLayerInstance;
    return XR_SUCCESS;
}

}   // extern "C"

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    // NOTHING HAPPENS HERE. This runs under the loader lock, in every OpenXR application on the
    // machine, and anything beyond recording a handle -- a file open, a registry read, a thread, an
    // allocation -- would be work done in processes that have nothing to do with this mod. The gate
    // is evaluated lazily on the first call that could matter.
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = module;
        DisableThreadLibraryCalls(module);
    }
    return TRUE;
}
