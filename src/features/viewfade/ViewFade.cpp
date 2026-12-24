#include "features/viewfade/ViewFade.hpp"

#include "Config.hpp"
#include "Math.hpp"                            // clampf
#include "MotionAimControl.hpp"                // g_frontend_active
#include "UeObject.hpp"
#include "XrLayerAbi.h"                        // HALOVR_VIEW_FADE_FRAMES
#include "XrLayerBridge.hpp"
#include "core/Clock.hpp"
#include "core/config/CfgRead.hpp"
#include "core/host/PluginState.hpp"           // in_menu, cut2d_engaged
#include "features/viewfade/ViewFadeGate.hpp"
#include "uevr/API.hpp"

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>

namespace halo {

using API = uevr::API;

bool viewfade_parse_key(const char* key, const char* val, double v) {
    (void)val;
    if (_stricmp(key, "viewfade") == 0)       { g_cfg.view_fade = (int)clampf((float)v, 0.0f, 1.0f); return true; }
    if (_stricmp(key, "viewfadegate") == 0)   { g_cfg.view_fade_gate = v != 0.0; return true; }
    if (_stricmp(key, "viewfadeafter") == 0)  { g_cfg.view_fade_after = clampf((float)v, 0.0f, 60.0f); return true; }
    if (_stricmp(key, "viewfadelap") == 0)    { g_cfg.view_fade_lap = clampf((float)v, 0.0f, 0.1f); return true; }
    if (_stricmp(key, "viewfadesample") == 0) { g_cfg.view_fade_sample = (int)clampf((float)v, 0.0f, 3.0f); return true; }
    return false;
}

namespace {

constexpr const char* kTag = "[Halo-CampE-UEVR] VIEWFADE:";

// ---- game thread -> submit thread
std::atomic<bool>      s_on{false};         // the feature runs
std::atomic<long long> s_beat_ms{0};
std::atomic<long long> s_load_ms{0};        // ViewFadeLoad::ended()
std::atomic<bool>      s_ready{false};
std::atomic<bool>      s_fade{false};
std::atomic<float>     s_level{0.0f};       // the game's fade value
std::atomic<bool>      s_forced{false};
std::atomic<int>       s_after_ms{0};
std::atomic<int>       s_sample{0};
std::atomic<float>     s_lap{0.0f};

// ---- submit thread -> game thread, for the log. Written by one thread and read by the other; a full ring
// drops the newest, which only costs a line.
struct Event { ViewFadeCause cause; int prev_ms; int total_ms; };   // cause None = switched off
constexpr uint32_t    kEvents = 16;
Event                 s_event[kEvents];
std::atomic<uint32_t> s_event_w{0}, s_event_r{0};
std::atomic<int>      s_layer_answer{-1};   // the last XrViewFadeAnswer; -1 = not asked yet

const char* cause_text(ViewFadeCause c) {
    switch (c) {
        case ViewFadeCause::Stall:      return "the game stopped running (a load)";
        case ViewFadeCause::Fade:       return "the game is fading";
        case ViewFadeCause::AfterStall: return "just after a load";
        case ViewFadeCause::Forced:     return "forced by viewfadegate=0";
        default:                        return "off";
    }
}

// ------------------------------------------------------------------------------------ the submit thread

// An armed spell shorter than this is a hitch, and is not logged.
constexpr long long kSpellMs = 300;

void push_event(ViewFadeCause cause, long long prev_ms, long long total_ms) {
    const uint32_t w = s_event_w.load(std::memory_order_relaxed);
    if (w - s_event_r.load(std::memory_order_acquire) >= kEvents) return;
    s_event[w % kEvents] = Event{ cause, (int)prev_ms, (int)total_ms };
    s_event_w.store(w + 1, std::memory_order_release);
}

void note_transitions(ViewFadeCause cause, long long now) {
    static ViewFadeCause s_cause = ViewFadeCause::None;   // the last one reported
    static bool          s_said = false;
    static long long     s_spell = 0, s_since = 0;        // when this armed spell began, and its present cause
    if (cause == ViewFadeCause::None) {
        if (s_spell != 0 && s_said) push_event(ViewFadeCause::None, now - s_since, now - s_spell);
        s_spell = 0;
        s_said = false;
        s_cause = ViewFadeCause::None;
        return;
    }
    if (s_spell == 0) s_spell = s_since = now;
    if (!s_said) {
        if (now - s_spell < kSpellMs) return;
        s_said = true;
        s_cause = cause;
        push_event(cause, 0, now - s_spell);
    } else if (cause != s_cause) {
        push_event(cause, now - s_since, now - s_spell);
        s_cause = cause;
        s_since = now;
    }
}

} // namespace

ViewFadeFrame viewfade_submit(bool flat_mode) {
    static ViewFadeGate s_gate;
    static bool         s_running = false, s_armed = false;
    ViewFadeFrame frame;
    if (!s_on.load(std::memory_order_acquire)) {
        if (s_running) {
            s_running = false;
            s_gate = ViewFadeGate{};
            if (s_armed) xrbridge_set_view_fade(0, 0, 0.0f);
            s_armed = false;
            note_transitions(ViewFadeCause::None, clock::now_ms());
        }
        return frame;
    }
    s_running = true;
    ViewFadeInputs in;
    // The heartbeat first: the flags below were stored before it, so none of them is older than it.
    in.beat_ms  = s_beat_ms.load(std::memory_order_acquire);
    in.now_ms   = clock::now_ms();
    in.ready    = s_ready.load(std::memory_order_relaxed);
    in.frontend = g_frontend_active.load(std::memory_order_relaxed);
    in.menu     = host::g_plugin_state.in_menu->load(std::memory_order_relaxed);
    in.cutscene = flat_mode || host::g_plugin_state.cut2d_engaged->load(std::memory_order_relaxed);
    in.fade     = s_fade.load(std::memory_order_relaxed);
    in.level    = s_level.load(std::memory_order_relaxed);
    in.forced   = s_forced.load(std::memory_order_relaxed);
    in.load_ms  = s_load_ms.load(std::memory_order_relaxed);
    in.after_ms = s_after_ms.load(std::memory_order_relaxed);
    const ViewFadeAnswer a = s_gate.step(in);

    // The layer leaves a flat mode's frames alone whatever is asked, so there is nothing to ask for then.
    const bool want = a.cause != ViewFadeCause::None && !flat_mode;
    frame.hide_world_quads = a.hide_world_quads;
    if (want) {
        const XrViewFadeAnswer r = xrbridge_set_view_fade(HALOVR_VIEW_FADE_FRAMES, s_sample.load(std::memory_order_relaxed),
                                                         a.black ? s_lap.load(std::memory_order_relaxed) : 0.0f);
        s_layer_answer.store((int)r, std::memory_order_relaxed);
        frame.armed = r == XrViewFadeAnswer::Ok;
    } else if (s_armed) {
        xrbridge_set_view_fade(0, 0, 0.0f);
    }
    s_armed = frame.armed;
    frame.covers = frame.armed && a.covers();
    note_transitions(frame.armed ? a.cause : ViewFadeCause::None, in.now_ms);
    return frame;
}

// ------------------------------------------------------------------------------------- the game thread

namespace {

// ---- THE GAME'S OWN FADE VALUES. Two objects carry a FadeOpacity (0 = clear, 1 = covered): the HUD actor and
// the HUD data subsystem. After a death they ramp down separately, so either one above zero counts. Both offsets
// come from reflection, by name; a build without them loses this cause and keeps the others. At rest both are 0.

// ADDR-HYGIENE: resolved -- the byte offset of a named property, from the class's own reflection. -1 = the
// class has no such property, or it is of neither kind.
int32_t property_offset(API::UClass* cls, const wchar_t* name, const wchar_t* kind, const wchar_t* kind_2) {
    if (cls == nullptr) return -1;
    auto* p = cls->find_property(name);
    if (p == nullptr) return -1;
    auto* pc = p->get_class();
    auto* fn = pc != nullptr ? pc->get_fname() : nullptr;
    if (fn == nullptr) return -1;
    const std::wstring k = fn->to_string();
    return (k == kind || k == kind_2) ? p->get_offset() : -1;
}

template <typename T> T read_at(const API::UObject* o, int32_t off) {
    T v{};
    std::memcpy(&v, reinterpret_cast<const uint8_t*>(o) + off, sizeof(T));
    return v;
}

struct FadeSource {
    API::UClass* cls = nullptr;   // the class `off` belongs to
    int32_t      off = -1;
};
FadeSource    s_hud, s_sub;
TrackedObject s_sub_obj;
API::UClass*  s_pc_cls = nullptr;
int32_t       s_pc_hud_off = -1;      // PlayerController.MyHUD
int           s_sub_misses = 0;        // passes over the object array that did not find s_sub_obj
constexpr int kSubTries = 4;
bool          s_told_hud = false, s_told_sub = false;

// The value on `o`, 0 when it cannot be read.
float source_value(FadeSource& s, API::UObject* o, const char* what, bool* told) {
    auto* cls = o->get_class();
    if (cls == nullptr) return 0.0f;
    if (cls != s.cls) {
        s.cls = cls;
        s.off = property_offset(cls, L"FadeOpacity", L"FloatProperty", L"FloatProperty");
        if (!*told) {
            *told = true;
            API::get()->log_info("%s the game's fade value on %s (%s): %s", kTag, what, narrow(class_name_of(o)).c_str(),
                                 s.off >= 0 ? "found" : "NOT found -- fades there are covered only around a load");
        }
    }
    if (s.off < 0) return 0.0f;
    const float f = read_at<float>(o, s.off);
    return std::isfinite(f) ? f : 0.0f;
}

ViewFadeLoad  s_load;

void read_fades() {
    float v = 0.0f;   // the higher of the two
    auto* pc = reinterpret_cast<API::UObject*>(API::get()->get_player_controller(0));
    if (pc != nullptr && uobject_slot_valid(pc)) {
        auto* cls = pc->get_class();
        if (cls != s_pc_cls) {
            s_pc_cls = cls;
            // A TObjectPtr member reports as either, by engine version.
            s_pc_hud_off = property_offset(cls, L"MyHUD", L"ObjectProperty", L"ObjectPtrProperty");
        }
        auto* hud = s_pc_hud_off >= 0 ? read_at<API::UObject*>(pc, s_pc_hud_off) : nullptr;
        if (hud != nullptr && uobject_slot_valid(hud) && !g_frontend_active.load(std::memory_order_relaxed)) {
            v = source_value(s_hud, hud, "the HUD", &s_told_hud);
        }
    }
    if (auto* sub = s_sub_obj.get()) {
        const float w = source_value(s_sub, sub, "the HUD data", &s_told_sub);
        if (w > v) v = w;
    }
    s_fade.store(v > ViewFadeLoad::kFadeLive, std::memory_order_relaxed);
    s_level.store(v, std::memory_order_relaxed);
    s_load.fade(v);
    s_load_ms.store(s_load.ended(), std::memory_order_relaxed);
}

// ---- THE LOG: one line per change, a hitch's worth left out, and never more than a page a minute.
void log_events() {
    static int s_answer_said = -1;
    const int answer = s_layer_answer.load(std::memory_order_relaxed);
    if (answer != s_answer_said) {
        s_answer_said = answer;
        if (answer == (int)XrViewFadeAnswer::Absent)
            API::get()->log_info("%s not available: the OpenXR layer beside the plugin is missing, switched off or older than "
                                 "the plugin. Black screens stay on the game's own picture.", kTag);
        else if (answer == (int)XrViewFadeAnswer::Refused)
            API::get()->log_info("%s off for this session: the headset's runtime refused it. Black screens stay on the "
                                 "game's own picture.", kTag);
    }
    static long long s_minute = 0;
    static int       s_lines = 0, s_left_out = 0;
    uint32_t r = s_event_r.load(std::memory_order_relaxed);
    const uint32_t w = s_event_w.load(std::memory_order_acquire);
    if (r == w) return;
    const long long now = clock::now_ms();
    if (now - s_minute > 60000) {
        if (s_left_out > 0) API::get()->log_info("%s %d more changes were not logged", kTag, s_left_out);
        s_minute = now; s_lines = 0; s_left_out = 0;
    }
    for (; r != w; ++r) {
        const Event e = s_event[r % kEvents];
        if (s_lines >= 20) { ++s_left_out; continue; }
        ++s_lines;
        if (e.cause == ViewFadeCause::None)
            API::get()->log_info("%s off, after %.1f s in all", kTag, e.total_ms * 0.001);
        else if (e.prev_ms == 0)
            API::get()->log_info("%s on: %s", kTag, cause_text(e.cause));
        else
            API::get()->log_info("%s still on, after %.1f s: %s", kTag, e.prev_ms * 0.001, cause_text(e.cause));
    }
    s_event_r.store(r, std::memory_order_release);
}

long long s_last_mark = 0;       // the last time any of the three slots below ran
long long s_stalled_at = 0;      // a stall has ended at this time and no tick has finished since; 0 = none

// A sign of life, unless a stall has just ended: the menu state is then still that of before the stall, so the
// heartbeat waits for the end of a tick, which has brought it up to date. Not for ever: a tick that keeps
// failing half way never gets there, and the game is running all the same.
constexpr long long kWaitTickEndMs = 500;
void ran(long long now) {
    const long long gap = s_last_mark != 0 ? now - s_last_mark : 0;   // 0 = just switched on
    s_last_mark = now;
    if (gap > ViewFadeGate::kStallMs) s_stalled_at = now;
    s_load.ran(now, gap);
}
void mark(long long now) {
    ran(now);
    if (s_stalled_at != 0 && now - s_stalled_at < kWaitTickEndMs) return;
    s_beat_ms.store(now, std::memory_order_release);
}

void viewfade_tick_start() {
    mark(clock::now_ms());
}

void viewfade_tick_end() {
    s_forced.store(!g_cfg.view_fade_gate, std::memory_order_relaxed);
    s_after_ms.store((int)(g_cfg.view_fade_after * 1000.0f), std::memory_order_relaxed);
    s_sample.store(g_cfg.view_fade_sample, std::memory_order_relaxed);
    s_lap.store(g_cfg.view_fade_lap, std::memory_order_relaxed);

    const bool have_pc = API::get()->get_player_controller(0) != nullptr;
    if (have_pc) s_ready.store(true, std::memory_order_relaxed);
    const long long now = clock::now_ms();
    ran(now);
    read_fades();
    s_stalled_at = 0;
    s_beat_ms.store(now, std::memory_order_release);
    s_on.store(true, std::memory_order_release);
    log_events();
}

// The frame's world tick has run by now, so a fade it started is seen one frame earlier than at the next tick.
void viewfade_post_tick() {
    const long long now = clock::now_ms();
    ran(now);
    read_fades();
    mark(now);
}

void viewfade_released() {
    s_on.store(false, std::memory_order_release);
    s_fade.store(false, std::memory_order_relaxed);
    s_level.store(0.0f, std::memory_order_relaxed);
    // Start over next time: the time spent switched off is not a load.
    s_last_mark = s_stalled_at = 0;
    s_load = ViewFadeLoad{};
    s_load_ms.store(0, std::memory_order_relaxed);
    s_sub_misses = 0;
}

bool viewfade_enabled() { CFG_HOOK_READ; return g_cfg.view_fade != 0; }

} // namespace

bool viewfade_wants_subsystem() {
    return g_cfg.view_fade != 0 && s_sub_misses < kSubTries && s_sub_obj.get() == nullptr;
}

void viewfade_subsystem_pass(const TrackedObject& found) {
    TrackedObject t = found;
    if (t.get_checked(L"HudDataSubsystem") != nullptr) { s_sub_obj = t; s_sub_misses = 0; return; }
    if (++s_sub_misses == kSubTries)
        API::get()->log_info("%s the HUD data subsystem was not found; the HUD's own fade value is used alone", kTag);
}

constinit const FeatureHooks kViewFadeHooks{
    .key               = "viewfade",
    .parse_key         = &viewfade_parse_key,
    .engine_tick_start = &viewfade_tick_start,
    .engine_tick_end   = &viewfade_tick_end,
    .post_engine_tick  = &viewfade_post_tick,
    .enabled           = &viewfade_enabled,
    .services          = 0,
    .released          = &viewfade_released,
};

} // namespace halo
