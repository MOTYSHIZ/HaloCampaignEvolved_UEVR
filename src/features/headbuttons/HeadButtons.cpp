#include "features/headbuttons/HeadButtons.hpp"

#include <Windows.h>
#include <Xinput.h>
#include <string_view>

#include "Config.hpp"
#include "MotionAimControl.hpp"                // get_pose, g_frontend_active
#include "XrText.hpp"
#include "core/config/CfgRead.hpp"
#include "core/host/PluginState.hpp"           // in_menu
#include "features/headbuttons/HeadButtonsLogic.hpp"
#include "uevr/API.hpp"

#include <atomic>
#include <cmath>
#include <vector>

using namespace uevr;

namespace halo {

bool headbuttons_parse_key(const char* key, const char* val, double v) {
    (void)val;
    if (_stricmp(key, "scorehead") == 0) { g_cfg.score_head = v != 0.0; return true; }
    if (_stricmp(key, "voicehead") == 0) { g_cfg.voice_head = v != 0.0; return true; }
    return false;
}

namespace {

constexpr const char* kTag = "[Halo-CampE-UEVR] HEADBTN:";
constexpr WORD kLeftX = 0x2000, kLeftY = 0x8000;   // the physical buttons, as this profile's pad map reports them

// ---- XInput hook thread
unsigned long long s_last_x = 0, s_last_y = 0;

// ---- XInput hook thread -> game thread
std::atomic<uint32_t> s_voice_presses{0};

bool left_hand_at_head() {
    const auto hmd = API::VR::get_hmd_index(), hand = API::VR::get_left_controller_index();
    Vec3 h{}, c{};
    Quat q{};
    if (hmd < 0 || hand < 0 || !get_pose(hmd, &h, &q, false) || !get_pose(hand, &c, &q, false)) return false;
    if (c.x == 0.0f && c.y == 0.0f && c.z == 0.0f) return false;   // a tracking dropout, not a hand
    const float dx = c.x - h.x, dy = c.y - h.y, dz = c.z - h.z;
    const float limit = g_cfg.dpad_head_cm * 0.01f;                // real metres on both sides
    return dx * dx + dy * dy + dz * dz < limit * limit;
}

bool in_play() {
    return !g_frontend_active.load(std::memory_order_relaxed)
           && !host::g_plugin_state.in_menu->load(std::memory_order_relaxed);
}

void headbuttons_xinput_raw_pad(_XINPUT_STATE* state) {
    CFG_HOOK_READ;
    static HeadPress s_x;
    WORD& buttons = state->Gamepad.wButtons;
    if (s_x.begins((buttons & kLeftX) != 0, g_cfg.voice_head && in_play(), left_hand_at_head)) {
        s_last_x = GetTickCount64();
        s_voice_presses.fetch_add(1, std::memory_order_relaxed);
    }
    if (s_x.own) buttons &= (WORD)~kLeftX;
}

// ---- game thread: the voice subsystem

struct Voice {
    API::UObject*   getter_on = nullptr;       // the class's default object, which its static getter is called on
    API::UFunction* getter = nullptr;
    API::UFunction* pressed = nullptr;
    API::UFunction* released = nullptr;
    int32_t         params = 0, context_at = -1, result_at = -1;
    bool            looked = false;
};

// Found once, at the first press. A miss costs a walk over every object, so it is final too.
const Voice& voice() {
    static Voice v;
    if (v.looked) return v;
    v.looked = true;
    auto* cls = API::get()->find_uobject<API::UClass>(L"Class /Script/MeteoriteOnlineServices.MeteoriteVoiceSubsystem");
    auto* fn = cls != nullptr ? cls->find_function(L"GetMeteoriteVoiceSubsystem") : nullptr;
    if (cls != nullptr) {
        v.pressed = cls->find_function(L"BP_PushToTalkPressed");
        v.released = cls->find_function(L"BP_PushToTalkReleased");
    }
    if (fn != nullptr && v.pressed != nullptr && v.released != nullptr) {
        v.params = fn->get_properties_size();
        for (auto* f = fn->get_child_properties(); f != nullptr; f = f->get_next()) {
            const auto* name = f->get_fname();
            if (name == nullptr) continue;
            const std::wstring n = name->to_string();
            const int32_t at = static_cast<API::FProperty*>(f)->get_offset();
            if (n == L"ReturnValue") v.result_at = at;
            else if (n.find(L"Context") != std::wstring::npos) v.context_at = at;
        }
        if (v.result_at >= 0 && v.result_at + 8 <= v.params && v.context_at + 8 <= v.params) {
            v.getter_on = cls->get_class_default_object();
            v.getter = fn;
        }
    }
    API::get()->log_info("%s the game's voice chat: %s", kTag,
                         v.getter_on != nullptr ? "found" : "not found on this build, so left X at the head does nothing");
    return v;
}

API::UObject* voice_subsystem() {
    const Voice& v = voice();
    if (v.getter_on == nullptr) return nullptr;
    auto* world = API::get()->get_local_pawn(0) != nullptr ? API::get()->get_local_pawn(0)
                                                           : reinterpret_cast<API::UObject*>(API::get()->get_player_controller(0));
    if (world == nullptr && v.context_at >= 0) return nullptr;
    std::vector<uint8_t> p((size_t)v.params + 16, 0);
    if (v.context_at >= 0) *reinterpret_cast<API::UObject**>(p.data() + v.context_at) = world;
    v.getter_on->process_event(v.getter, p.data());
    return *reinterpret_cast<API::UObject**>(p.data() + v.result_at);
}

bool talk(bool on) {
    auto* sub = voice_subsystem();
    if (sub == nullptr) return false;
    auto* fn = on ? voice().pressed : voice().released;
    std::vector<uint8_t> none((size_t)fn->get_properties_size() + 16, 0);   // they take nothing; sized all the same
    sub->process_event(fn, none.data());
    return true;
}

void headbuttons_tick() {
    static uint32_t s_seen = 0;
    static bool     s_talking = false;
    const uint32_t  presses = s_voice_presses.load(std::memory_order_relaxed);
    if (presses == s_seen && !s_talking) return;

    // The main menu, or the feature switched off: let go without a word.
    if (s_talking && (!g_cfg.voice_head || g_frontend_active.load(std::memory_order_relaxed))) {
        s_talking = false;   // tried once: with no voice chat left there is nothing open either
        API::get()->log_info("%s voice off (%s)%s", kTag, g_cfg.voice_head ? "the main menu" : "voicehead=0",
                             talk(false) ? "" : ", though it no longer answered");
        s_seen = presses;
        return;
    }
    if (presses == s_seen) return;
    const bool flip = ((presses - s_seen) & 1u) != 0;
    s_seen = presses;
    if (!flip) return;
    const bool ok = talk(!s_talking);
    if (ok) s_talking = !s_talking;
    API::get()->log_info("%s X at the head: %s", kTag, !ok ? "no voice chat to switch" : s_talking ? "voice on" : "voice off");
    xrtext_show(!ok ? "# Voice chat not available" : s_talking ? "# Voice on" : "# Voice off");
    API::VR::trigger_haptic_vibration(0.0f, ok && s_talking ? 0.12f : 0.05f, 0.0f, 0.5f, API::VR::get_left_joystick_source());
}

bool headbuttons_enabled() { CFG_HOOK_READ; return g_cfg.score_head || g_cfg.voice_head; }

} // namespace

void headbuttons_xinput_score(_XINPUT_STATE* state, unsigned short raw_buttons, bool chord) {
    static ScoreButton s_y;
    const unsigned long long now = GetTickCount64();
    const ScoreButton::Out o = s_y.step(now, (raw_buttons & kLeftY) != 0,
                                        g_cfg.score_head && !g_cfg.pause_head && in_play(), chord, left_hand_at_head);
    if (o.began) {
        s_last_y = now;
        static bool s_said = false;
        if (!s_said) API::get()->log_info("%s Y at the head: View (Back) is held for the scoreboard (said once)", kTag);
        s_said = true;
    }
    if (o.eat) state->Gamepad.wButtons &= (WORD)~kLeftY;
    if (o.down) state->Gamepad.wButtons |= XINPUT_GAMEPAD_BACK;
    if (o.eat || o.down) state->dwPacketNumber++;
}

unsigned long long headbuttons_last_x() { return s_last_x; }
unsigned long long headbuttons_last_y() { return s_last_y; }

constinit const FeatureHooks kHeadButtonsHooks{
    .key            = "headbuttons",
    .parse_key      = &headbuttons_parse_key,
    .game_tick_late = &headbuttons_tick,
    .xinput_raw_pad = &headbuttons_xinput_raw_pad,
    .enabled        = &headbuttons_enabled,
    .services       = 0,
};

} // namespace halo
