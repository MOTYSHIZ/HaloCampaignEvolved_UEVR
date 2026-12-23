#include "features/hudsplit/HudSplit.hpp"

#include "Config.hpp"
#include "DevTools.hpp"
#include "Math.hpp"                            // clampf
#include "MotionAimControl.hpp"                // g_frontend_active
#include "XrLayerAbi.h"                        // HALOVR_HUD_SPLIT_*
#include "XrLayerBridge.hpp"
#include "core/Clock.hpp"
#include "core/config/CfgRead.hpp"
#include "core/dev/HudRowProbe.hpp"
#include "core/host/PluginState.hpp"           // in_menu, cut2d_engaged
#include "features/hudsplit/HudSplitGate.hpp"
#include "features/menuscreen/MenuScreen.hpp"  // menuscreen_holding
#include "uevr/API.hpp"

#include <atomic>
#include <cstring>

namespace halo {

using API = uevr::API;

bool hudsplit_parse_key(const char* key, const char* val, double v) {
    (void)val;
    if (_stricmp(key, "hudtopheight") == 0)    { g_cfg.hud_top_height = clampf((float)v, -20.0f, 20.0f); return true; }
    if (_stricmp(key, "hudbottomheight") == 0) { g_cfg.hud_bottom_height = clampf((float)v, -20.0f, 20.0f); return true; }
    if (_stricmp(key, "hudsplittop") == 0)     { g_cfg.hud_split_top = clampf((float)v, 0.05f, 0.95f); return true; }
    if (_stricmp(key, "hudsplitbottom") == 0)  { g_cfg.hud_split_bottom = clampf((float)v, 0.05f, 0.95f); return true; }
    if (_stricmp(key, "hudsplitgate") == 0)    { g_cfg.hud_split_gate = v != 0.0; return true; }
    if (_stricmp(key, "hudsplitfill") == 0)    { g_cfg.hud_split_fill = v != 0.0; return true; }
    if (_stricmp(key, "hudsplitlog") == 0)     { g_cfg.hud_split_log = v != 0.0; return true; }
    if (_stricmp(key, "hudrowprobe") == 0)     { g_cfg.hud_row_probe = v != 0.0; return true; }
    return false;
}

namespace {

constexpr const char* kTag = "[Halo-CampE-UEVR] HUDSPLIT:";

// After both heights go back to 0 the layer is still asked for this long, so the parts slide home.
constexpr long long kSettleMs = 400;

// ---- game thread -> submit thread
std::atomic<bool>      s_on{false};          // anything to ask for at all
std::atomic<bool>      s_forced{false};
std::atomic<bool>      s_frontend{false};
std::atomic<long long> s_beat_ms{0};
std::atomic<float>     s_top{0.0f}, s_bottom{0.0f};              // fractions of the HUD's height
std::atomic<float>     s_top_border{0.0f}, s_bottom_border{0.0f};
std::atomic<bool>      s_fill{true};

// ---- submit thread -> game thread, for the log
std::atomic<int> s_state{(int)HudSplitState::Off};
std::atomic<int> s_answer{-1};               // the last XrHudSplitAnswer; -1 = not asked yet

const char* state_text(HudSplitState s) {
    switch (s) {
        case HudSplitState::Forced:   return "in parts, forced by hudsplitgate=0";
        case HudSplitState::On:       return "in parts";
        case HudSplitState::Frontend: return "in one piece: the main menu";
        case HudSplitState::Menu:     return "in one piece: a menu is open";
        case HudSplitState::Cutscene: return "in one piece: a cutscene";
        case HudSplitState::Stopped:  return "in one piece: the game is loading";
        case HudSplitState::Fade:     return "in one piece: the game's black screen covers the view";
        default:                      return "in one piece: both heights are 0";
    }
}

// ---- game thread only
long long s_until = 0;                       // ask until then; 0 = nothing to ask for
int       s_said = (int)HudSplitState::Off;  // the state last logged, and the one seen since s_seen_at
int       s_seen = (int)HudSplitState::Off;
long long s_seen_at = 0, s_wanted_at = 0;

// Nothing more to ask for. The log starts over from one piece, so the next state is said whatever came before.
void stop() {
    s_on.store(false, std::memory_order_release);
    s_until = 0;
    s_said = s_seen = (int)HudSplitState::Off;
    s_seen_at = s_wanted_at = 0;
}

// UEVR's "Enable GUI". Without it UEVR submits no quad for the HUD, and its own menu's would be taken for it. Read
// every two seconds; a UEVR that does not answer counts as on.
bool uevr_shows_hud(long long now) {
    static long long s_next = 0;
    static bool      s_shows = true;
    if (now < s_next) return s_shows;
    s_next = now + 2000;
    auto* p = API::get()->param();
    if (p == nullptr || p->vr == nullptr || p->vr->get_mod_value == nullptr) return s_shows;
    char v[16] = {};
    p->vr->get_mod_value("VR_EnableGUI", v, sizeof(v));
    s_shows = _strnicmp(v, "false", 5) != 0;
    return s_shows;
}

// One line per state that lasts, so a hitch says nothing.
void log_changes(long long now) {
    static int  s_answer_said = -1;
    static bool s_said_nobody = false;

    const int answer = s_answer.load(std::memory_order_relaxed);
    if (answer != s_answer_said) {
        s_answer_said = answer;
        if (answer == (int)XrHudSplitAnswer::Absent)
            API::get()->log_info("%s not available: the OpenXR layer beside the plugin is missing or older than the "
                                 "plugin. The HUD stays in one piece.", kTag);
        else if (answer == (int)XrHudSplitAnswer::Refused)
            API::get()->log_info("%s off for this session: the headset's runtime refused it. The HUD stays in one "
                                 "piece.", kTag);
    }
    if (answer < 0 && !s_said_nobody) {
        // Nothing asks while the layer's callback does not run.
        if (s_wanted_at == 0) s_wanted_at = now;
        if (now - s_wanted_at > 10000) {
            s_said_nobody = true;
            API::get()->log_info("%s waiting: the mod's headset layer is not running (it needs OpenXR and xrlayer=1). "
                                 "The HUD stays in one piece until it does.", kTag);
        }
    }
    if (answer != (int)XrHudSplitAnswer::Ok) return;

    const int state = s_state.load(std::memory_order_relaxed);
    if (state != s_seen) { s_seen = state; s_seen_at = now; }
    if (state == s_said || now - s_seen_at < 300) return;
    s_said = state;
    if (hudsplit_shows((HudSplitState)state))
        API::get()->log_info("%s %s: top %+.1f%%, bottom %+.1f%% of its height, cut at %.3f and %.3f", kTag,
                             state_text((HudSplitState)state), g_cfg.hud_top_height, g_cfg.hud_bottom_height,
                             g_cfg.hud_split_top, g_cfg.hud_split_bottom);
    else
        API::get()->log_info("%s %s", kTag, state_text((HudSplitState)state));
}

#if HALO_VR_DEV
void log_layer_status(long long now) {
    static long long s_next = 0;
    if (!g_cfg.hud_split_log || now < s_next) return;
    s_next = now + 5000;
    API::get()->log_info("%s layer: %s", kTag, xrbridge_status());
}
#endif

void hudsplit_tick() {
    hud_row_probe_poll();

    const bool set = g_cfg.hud_top_height != 0.0f || g_cfg.hud_bottom_height != 0.0f;
    const bool forced = !g_cfg.hud_split_gate;
    if (!set && !forced && s_until == 0) return;

    const long long now = clock::now_ms();
    static bool s_said_no_gui = false;
    if (!uevr_shows_hud(now)) {
        stop();
        if (!s_said_no_gui) API::get()->log_info("%s in one piece: UEVR's own \"Enable GUI\" is off, so it shows no HUD", kTag);
        s_said_no_gui = true;
        return;
    }
    s_said_no_gui = false;
    if (set || forced) s_until = now + kSettleMs;
    else if (now >= s_until) {
        stop();
        API::get()->log_info("%s %s", kTag, state_text(HudSplitState::Off));
        return;
    }
    s_top.store(g_cfg.hud_top_height * 0.01f, std::memory_order_relaxed);
    s_bottom.store(g_cfg.hud_bottom_height * 0.01f, std::memory_order_relaxed);
    s_top_border.store(g_cfg.hud_split_top, std::memory_order_relaxed);
    s_bottom_border.store(g_cfg.hud_split_bottom, std::memory_order_relaxed);
    s_fill.store(g_cfg.hud_split_fill, std::memory_order_relaxed);
    s_forced.store(forced, std::memory_order_relaxed);
    s_frontend.store(g_frontend_active.load(std::memory_order_relaxed) || menuscreen_holding(), std::memory_order_relaxed);
    s_beat_ms.store(now, std::memory_order_release);
    s_on.store(true, std::memory_order_release);
    log_changes(now);
#if HALO_VR_DEV
    log_layer_status(now);
#endif
}

bool hudsplit_enabled() { CFG_HOOK_READ; return g_cfg.hud_top_height != 0.0f || g_cfg.hud_bottom_height != 0.0f; }

} // namespace

uint32_t hudsplit_submit(bool covered, bool keep_places) {
    static bool s_asked = false;
    if (!s_on.load(std::memory_order_acquire)) {
        if (s_asked) {
            s_asked = false;
            xrbridge_set_hud_split(0, 0.0f, 0.0f, 0.0f, 0.0f, 0);
            s_state.store((int)HudSplitState::Off, std::memory_order_relaxed);
        }
        return 0;
    }
    HudSplitInputs in;
    // The heartbeat first: the flags below were stored before it, so none of them is older than it.
    in.beat_ms  = s_beat_ms.load(std::memory_order_acquire);
    in.now_ms   = clock::now_ms();
    in.wanted   = true;
    in.forced   = s_forced.load(std::memory_order_relaxed);
    in.frontend = s_frontend.load(std::memory_order_relaxed);
    in.menu     = host::g_plugin_state.in_menu->load(std::memory_order_relaxed);
    in.cutscene = host::g_plugin_state.cut2d_engaged->load(std::memory_order_relaxed);
    in.covered  = covered;
    const HudSplitState state = hudsplit_state(in);

    int flags = 0;
    if (hudsplit_shows(state)) flags |= HALOVR_HUD_SPLIT_SHOW;
    if (hudsplit_whole(state)) flags |= HALOVR_HUD_SPLIT_WHOLE;
    if (keep_places) flags |= HALOVR_HUD_SPLIT_KEEP_PLACES;
    if (!s_fill.load(std::memory_order_relaxed)) flags |= HALOVR_HUD_SPLIT_NO_FILL;
    // Asked for in every state, so the layer can slide the parts home and, with keep_places, hold their places.
    const XrHudSplitAnswer answer = xrbridge_set_hud_split(
        HALOVR_HUD_SPLIT_FRAMES, s_top.load(std::memory_order_relaxed), s_bottom.load(std::memory_order_relaxed),
        s_top_border.load(std::memory_order_relaxed), s_bottom_border.load(std::memory_order_relaxed), flags);
    s_asked = answer == XrHudSplitAnswer::Ok;
    s_answer.store((int)answer, std::memory_order_relaxed);
    s_state.store((int)state, std::memory_order_relaxed);
    if (!s_asked) return 0;
    // One quad becomes up to five; with its place kept, the whole one stays in the list beside the five. Whole and
    // without places to keep, the layer adds nothing.
    if (keep_places) return 5u;
    return hudsplit_whole(state) ? 0u : 4u;
}

constinit const FeatureHooks kHudSplitHooks{
    .key            = "hudsplit",
    .parse_key      = &hudsplit_parse_key,
    .game_tick_late = &hudsplit_tick,
    .enabled        = &hudsplit_enabled,
    .services       = 0,
};

} // namespace halo
