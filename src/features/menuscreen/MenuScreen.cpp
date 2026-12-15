#include "features/menuscreen/MenuScreen.hpp"

#include "Config.hpp"
#include "Math.hpp"
#include "MotionAimControl.hpp"                // get_pose, g_frontend_active
#include "core/config/CfgRead.hpp"
#include "core/host/PluginState.hpp"           // cut2d_engaged
#include "features/hooks/PluginHooks.hpp"      // features_standing_origin_lock, features_hmd_pose_plausible
#include "uevr/API.hpp"

#include <Windows.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace halo {

using API = uevr::API;

bool menuscreen_parse_key(const char* key, const char* val, double v) {
    (void)val;
    if (_stricmp(key, "menuscreen") == 0) { g_cfg.menu_screen = (int)clampf((float)v, 0.0f, 1.0f); return true; }
    return false;
}

namespace {

constexpr const char* kTag = "[Halo-CampE-UEVR] MENUSCREEN:";

// Re-placed only when the head has been this far from where the screen was placed for this long: the headset
// was put on after the game started, or the player moved to another seat. Room metres. Standing up from a
// chair is about 0.45 and must not move the screen.
constexpr float    kMovedAway = 0.70f;
constexpr uint32_t kMovedAwayTicks = 48;   // ~1.5 s

// A UEVR build without one of the two settings never answers for it: asked this many ticks (~3 s), then no more.
constexpr int kHoldTries = 100;

// The two UEVR settings held while the menu is up. The second tilts the quad against the game camera's
// pitch, which is wrong for a screen that should stand still.
struct Held { const char* key; char was[16]; };
Held s_held[] = { { "UI_FollowView", {} }, { "VR_DecoupledPitchUIAdjust", {} } };

bool s_holding = false;        // our values are in UEVR
bool s_seen_game = false;      // gameplay has run this session
bool s_placed = false;
bool s_save_pending = false;   // restored in memory, UEVR's config.txt not saved yet
uint32_t s_away = 0;
int  s_hold_fails = 0;         // ticks in a row that UEVR did not answer for the settings
Vec3 s_origin{};               // the room base as we set it...
Quat s_rot{0, 0, 0, 1};
Vec3 s_origin_was{};           // ...and as it was
Quat s_rot_was{0, 0, 0, 1};
bool s_was_good = false;       // that base was set where the head is: fit to hand back
char s_marker[MAX_PATH]{};

bool is_bool_text(const char* t) { return std::strcmp(t, "true") == 0 || std::strcmp(t, "false") == 0; }

bool read_value(const char* key, char* out, size_t n) {
    out[0] = 0;
    API::get()->param()->vr->get_mod_value(key, out, static_cast<unsigned>(n));
    return is_bool_text(out);
}
void write_value(const char* key, const char* v) { API::get()->param()->vr->set_mod_value(key, v); }

// The marker holds the player's own values while ours are in UEVR. UEVR writes its live values to config.txt
// whenever its overlay closes, so a session that ended at the menu can leave ours saved; the next one finds
// the marker and takes the player's values from it.
void marker_write() {
    if (s_marker[0] == 0) return;
    FILE* f = nullptr;
    if (fopen_s(&f, s_marker, "wb") != 0 || f == nullptr) return;
    for (const Held& h : s_held) fprintf(f, "%s=%s\n", h.key, h.was);
    fclose(f);
}
bool marker_read() {
    if (s_marker[0] == 0) return false;
    FILE* f = nullptr;
    if (fopen_s(&f, s_marker, "rb") != 0 || f == nullptr) return false;
    char line[96];
    while (fgets(line, sizeof(line), f) != nullptr) {
        line[std::strcspn(line, "\r\n")] = 0;
        char* eq = std::strchr(line, '=');
        if (eq == nullptr) continue;
        *eq = 0;
        for (Held& h : s_held)
            if (std::strcmp(h.key, line) == 0 && is_bool_text(eq + 1)) strcpy_s(h.was, sizeof(h.was), eq + 1);
    }
    fclose(f);
    for (const Held& h : s_held) if (h.was[0] == 0) return false;
    return true;
}

bool hold() {
    if (!s_save_pending) {   // else h.was is still the player's, and UEVR's values were just restored from it
        for (Held& h : s_held) h.was[0] = 0;
        if (!marker_read()) {
            for (Held& h : s_held) if (!read_value(h.key, h.was, sizeof(h.was))) return false;
            marker_write();
        }
    }
    for (const Held& h : s_held) write_value(h.key, "false");
    s_holding = true;
    s_save_pending = false;
    s_placed = false;
    s_away = 0;
    API::get()->log_info("%s the main menu's screen stays in the room (UI_FollowView was %s)", kTag, s_held[0].was);
    return true;
}

float apart(const Vec3& a, const Vec3& b) {
    const Vec3 d{a.x - b.x, a.y - b.y, a.z - b.z};
    return std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
}

// UEVR's room base is still the one place() set: nothing has recentred since.
bool base_is_ours(const Vec3& origin, const Quat& rot) {
    return apart(origin, s_origin) < 0.005f && std::fabs(quat_dot(rot, s_rot)) > 0.9999f;
}

// The room base at the head, turned to face the way the head faces: level, so the screen stands upright.
void place(const Vec3& hp, const Quat& hq) {
    const Vec3 f = quat_rotate(hq, Vec3{0.0f, 0.0f, -1.0f});
    if (f.x * f.x + f.z * f.z < 0.04f) return;   // looking straight up or down has no heading
    const float half = 0.5f * std::atan2(-f.x, -f.z);
    const Quat rot = quat_conj(Quat{0.0f, std::sin(half), 0.0f, std::cos(half)});
    {
        const auto origin_lock = features_standing_origin_lock();
        // What gameplay gets back is read here, where the head is known to be tracked, and read again when something
        // has recentred since the last placing. A base that is nowhere near the head was set before the headset was
        // on, or before the player moved or recentred the headset itself: that one is not handed back.
        const auto so = API::VR::get_standing_origin();
        const auto ro = API::VR::get_rotation_offset();
        const Vec3 origin{so.x, so.y, so.z};
        const Quat rot_now{ro.x, ro.y, ro.z, ro.w};
        if (!s_placed || !base_is_ours(origin, rot_now)) { s_origin_was = origin; s_rot_was = rot_now; }
        s_was_good = apart(hp, s_origin_was) <= kMovedAway;
        API::VR::set_standing_origin(UEVR_Vector3f{hp.x, hp.y, hp.z});
        API::VR::set_rotation_offset(UEVR_Quaternionf{rot.w, rot.x, rot.y, rot.z});
    }
    s_origin = hp;
    s_rot = rot;
    s_placed = true;
    s_away = 0;
    API::get()->log_info("%s screen placed in front of you: head (%.2f, %.2f, %.2f) m, heading %.0f deg", kTag,
                         hp.x, hp.y, hp.z, 2.0f * half * 57.29578f);
}

void release(const char* why) {
    for (const Held& h : s_held) {
        char cur[16]{};
        // "true" here means the player changed it in UEVR's own menu meanwhile: theirs stays.
        if (read_value(h.key, cur, sizeof(cur)) && std::strcmp(cur, "false") == 0) write_value(h.key, h.was);
    }
    if (s_placed) {
        // Gameplay starts from the room base it would have had, unless something recentred since or that base was
        // not set where the head is: then it starts from the one the menu's screen stood on.
        const auto origin_lock = features_standing_origin_lock();
        const auto so = API::VR::get_standing_origin();
        const auto ro = API::VR::get_rotation_offset();
        if (s_was_good && base_is_ours(Vec3{so.x, so.y, so.z}, Quat{ro.x, ro.y, ro.z, ro.w})) {
            API::VR::set_standing_origin(UEVR_Vector3f{s_origin_was.x, s_origin_was.y, s_origin_was.z});
            API::VR::set_rotation_offset(UEVR_Quaternionf{s_rot_was.w, s_rot_was.x, s_rot_was.y, s_rot_was.z});
        }
    }
    s_holding = false;
    s_placed = false;
    s_save_pending = true;
    API::get()->log_info("%s handed back (%s): UI_FollowView=%s", kTag, why, s_held[0].was);
}

void menuscreen_tick() {
    auto* p = API::get()->param();
    if (p == nullptr || p->vr == nullptr || p->vr->set_mod_value == nullptr || p->vr->get_mod_value == nullptr) return;

    // No PlayerController is a load. Before the first gameplay it is the game starting; after the menu it is the
    // mission loading, and the screen stays. A load inside gameplay is not ours.
    const bool have_pc = API::get()->get_player_controller(0) != nullptr;
    const bool menu = have_pc ? g_frontend_active.load(std::memory_order_relaxed) : (s_holding || !s_seen_game);
    if (have_pc && !menu) s_seen_game = true;
    const bool cut2d = host::g_plugin_state.cut2d_engaged->load(std::memory_order_relaxed);
    const bool want = menu && !cut2d && g_cfg.enabled && g_cfg.menu_screen != 0;

    if (want && !s_holding) {
        if (s_hold_fails >= kHoldTries) return;
        if (!hold()) {
            if (++s_hold_fails == kHoldTries)
                API::get()->log_info("%s this UEVR does not have the screen settings -- the menu's screen is left as UEVR places it", kTag);
            return;
        }
        s_hold_fails = 0;
    }
    else if (!want && s_holding) release(menu ? "switched off" : "gameplay");

    if (!s_holding) {
        // A marker from a session that ended at the menu, with nothing held now (menuscreen=0): repair it.
        static bool s_checked = false;
        if (!s_checked) {
            s_checked = true;
            if (!s_save_pending && marker_read()) {
                for (const Held& h : s_held) write_value(h.key, h.was);
                s_save_pending = true;
            }
        }
        // Saved only while the cutscene flatten holds no temporary value of its own in UEVR's config.
        if (s_save_pending && !cut2d) {
            if (p->vr->save_config != nullptr) p->vr->save_config();
            if (s_marker[0] != 0) DeleteFileA(s_marker);
            s_save_pending = false;
        }
        return;
    }

    const auto hi = API::VR::get_hmd_index();
    Vec3 hp{}; Quat hq{};
    if (hi < 0 || !get_pose(hi, &hp, &hq, /*use_aim=*/false) || !features_hmd_pose_plausible(hp)) return;
    if (hp.x == 0.0f && hp.y == 0.0f && hp.z == 0.0f) return;   // no tracking yet: an empty pose
    if (!s_placed) { place(hp, hq); return; }
    s_away = apart(hp, s_origin) > kMovedAway ? s_away + 1 : 0;
    if (s_away >= kMovedAwayTicks) place(hp, hq);
}

bool menuscreen_enabled() { CFG_HOOK_READ; return g_cfg.menu_screen != 0; }

} // namespace

bool menuscreen_holding() { return s_holding; }

void menuscreen_init(const char* user_cfg_path) {
    if (user_cfg_path == nullptr || user_cfg_path[0] == 0) return;
    strcpy_s(s_marker, sizeof(s_marker), user_cfg_path);
    char* slash = std::strrchr(s_marker, '\\');
    char* name = slash != nullptr ? slash + 1 : s_marker;
    strcpy_s(name, sizeof(s_marker) - (name - s_marker), "halo_vr_menuscreen.restore");
}

constinit const FeatureHooks kMenuScreenHooks{
    .key            = "menuscreen",
    .parse_key      = &menuscreen_parse_key,
    .game_tick_late = &menuscreen_tick,
    .enabled        = &menuscreen_enabled,
    .services       = 0,
};

} // namespace halo
