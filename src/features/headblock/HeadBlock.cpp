#include "HeadBlock.hpp"
#include "core/config/CfgRead.hpp"

#include "BlamDrive.hpp"               // g_unit_mounted: the trace stands down while mounted
#include "core/UnitState.hpp"
#include "Config.hpp"
#include "core/Services.hpp"
#include "core/ViewState.hpp"
#include "Math.hpp"                    // clampf
#include "Rig.hpp"                     // player_trace_ignore: the pawn and the gun the trace ignores
#include "UeObject.hpp"                // narrow, class_name_of: the contact line names what it hit
#include "core/EyeTrace.hpp"
#include "core/SimTrace.hpp"           // walls that only the Halo simulation has
#include "core/WorldScale.hpp"         // uevr_cm_per_metre_cached: the plausible head's reach
#include "core/host/PluginState.hpp"
#include "uevr/API.hpp"

#include <Windows.h>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

using namespace uevr;

namespace halo {
namespace {

using namespace eyetrace;

// ---- published by the tick, read by the view callbacks
std::atomic<float> g_allow{-1.0f};    // how far the head may extend from the body, UE cm; < 0 = unlimited
std::atomic<int>   g_eff_mode{0};     // the mode actually running (a trace mode falls back when unresolved)
std::atomic<float> g_pushed{0.0f};    // last applied pull-back, UE cm, for the log

// ---- view-callback side (one thread)
double g_shift[3]{};

// A HEAD THIS FAR FROM ITS BODY IS NOT A HEAD. The measurement is broken -- the stale eye pair
// core/EyeTrace.cpp now refuses was one way -- and clamping to it moves the rendered eye by the whole
// error: 416 m into the sky on 2026-09-27, the trace having found the ground 2.6 m along a 419 m
// "head offset". Ten real metres is past any play space, at any world scale. Such a reading is not
// traced and not clamped: the eye stays where UEVR put it.
constexpr double kHeadMaxMetres = 10.0;
bool head_plausible(double len_cm) {
    return len_cm <= kHeadMaxMetres * (double)uevr_cm_per_metre_cached();
}

float dist(const Vec3& a, const Vec3& b) {
    const float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

const char* mode_name(int m) {
    switch (m) {
    case 1: return "line-trace";
    case 2: return "sphere-sweep";
    case 3: return "lean-limit";
    default: return "off";
    }
}

// ---- THE CLAMP, run by the post-callback measurement (core/EyeTrace.cpp) at the points it always
// ran: the mode first, the shift when the frame's head offset `c` is computed, the move after it.
int headblock_clamp_mode() {
    return g_eff_mode.load(std::memory_order_relaxed);
}

// Returns the shift as a FRACTION of c -- the clamp is always "this much of the head offset, back
// toward the body", which is what lets everything built from room positions follow it exactly
// (eye_clamped_standing_origin, core/EyeTrace.hpp).
float headblock_clamp_shift(int mode, const double c[3], bool* horizontal_only) {
    CFG_HOOK_READ;   // off the game thread: see core/config/CfgRead.hpp
        double s[3] = {0.0, 0.0, 0.0};
        double frac = 0.0;
        bool horiz = false;
        if (!head_plausible(std::sqrt(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]))) {
            // no clamp: see head_plausible
        } else if (mode == 3) {
            // Horizontal only (UE Z is up): a crouch is not a lean.
            const double lean = g_cfg.head_block_lean;
            const double lh = std::sqrt(c[0] * c[0] + c[1] * c[1]);
            if (lh > lean && lh > 1e-6) {
                const double k = 1.0 - lean / lh;
                s[0] = c[0] * k; s[1] = c[1] * k;
                frac = k;
                horiz = true;
            }
        } else if (mode == 1 || mode == 2) {
            const double L = g_allow.load(std::memory_order_relaxed);
            const double len = std::sqrt(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]);
            if (L >= 0.0 && len > L && len > 1e-6) {
                const double k = 1.0 - L / len;
                for (int k2 = 0; k2 < 3; ++k2) s[k2] = c[k2] * k;
                frac = k;
            }
        }
        for (int k = 0; k < 3; ++k) g_shift[k] = s[k];
        g_pushed.store((float)std::sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]), std::memory_order_relaxed);
        if (horizontal_only != nullptr) *horizontal_only = horiz;
        return (float)frac;
}

bool headblock_clamp_apply(int mode, const double raw[3], double* x, double* y, double* z) {
    if (mode != 0 && (g_shift[0] != 0.0 || g_shift[1] != 0.0 || g_shift[2] != 0.0)) {
        *x = raw[0] - g_shift[0];
        *y = raw[1] - g_shift[1];
        *z = raw[2] - g_shift[2];
        return true;
    }
    return false;
}

constinit const HeadClamp kHeadBlockClamp{
    &headblock_clamp_mode,
    &headblock_clamp_shift,
    &headblock_clamp_apply,
};

}  // namespace

void headblock_tick(bool active, API::UObject* const* ignore, int n_ignore, float dt) {
    static int   s_cfg_mode = 0;
    static int   s_eff = -1;
    static float s_L = -1.0f;
    static bool  s_hit_prev = false;

    const int cfg_mode = (g_cfg.head_block >= 1 && g_cfg.head_block <= 3) ? g_cfg.head_block : 0;
    if (cfg_mode != s_cfg_mode) {
        if (g_cfg.head_block_log > 0) hblog("HEADBLOCK: headblock %d -> %d (%s)", s_cfg_mode, cfg_mode, mode_name(cfg_mode));
        s_cfg_mode = cfg_mode;
        s_L = -1.0f;
    }

    int eff = active ? cfg_mode : 0;
    // Automatic fallback: sphere -> line -> lean limit, when the reflected trace is not usable.
    if (eff == 1 || eff == 2) {
        if (!traces_ready()) eff = 3;
        else if (eff == 2 && !g_sphere.ok) eff = g_line.ok ? 1 : 3;
        else if (eff == 1 && !g_line.ok) eff = g_sphere.ok ? 2 : 3;
    }
    if (eff != s_eff) {
        if ((s_eff != -1 || eff != 0) && g_cfg.head_block_log > 0) {
            hblog("HEADBLOCK: running %s (requested %s, %s)", mode_name(eff), mode_name(cfg_mode),
                  active ? "on foot" : "standing down: menu, vehicle, stick mode or cutscene");
        }
        s_eff = eff;
        s_L = -1.0f;
    }
    g_eff_mode.store(eff, std::memory_order_relaxed);
    if (eff == 0 || eff == 3) {
        g_allow.store(-1.0f, std::memory_order_relaxed);
        if (eff == 3 && g_cfg.head_block_log > 1) {
            static uint32_t s_n3 = 0;
            if ((s_n3++ % (uint32_t)g_cfg.head_block_log) == 0u) {
                hblog("HEADBLOCK lean-limit head=(%.1f %.1f %.1f) limit=%.1f pushed=%.1f cm",
                      g_head_cx.load(), g_head_cy.load(), g_head_cz.load(), g_cfg.head_block_lean,
                      g_pushed.load());
            }
        }
        return;
    }
    if (!g_have_head.load(std::memory_order_relaxed)) return;

    const Vec3 B{g_body_x.load(), g_body_y.load(), g_body_z.load()};
    const Vec3 c{g_head_cx.load(), g_head_cy.load(), g_head_cz.load()};
    const float len = std::sqrt(c.x * c.x + c.y * c.y + c.z * c.z);
    const float r = g_cfg.head_block_radius;
    // The aim ray's channel unless set explicitly: one collision answer for "what is in front of you".
    const int ch = (g_cfg.head_block_channel >= 0) ? g_cfg.head_block_channel : g_cfg.aim_reticule_trace_channel;

    // A broken head measurement is neither traced nor clamped (head_plausible), and says so once.
    static bool s_bad_prev = false;
    const bool bad = !head_plausible((double)len);
    if (bad != s_bad_prev) {
        s_bad_prev = bad;
        if (bad) {
            API::get()->log_info("[Halo-CampE-UEVR] HEADBLOCK: the head measured %.0f cm from the body -- no head "
                                 "gets that far from its body, so the measurement is wrong; nothing is clamped "
                                 "until it is back in range", (double)len);
        } else {
            API::get()->log_info("[Halo-CampE-UEVR] HEADBLOCK: the head measurement is back in range (%.0f cm) -- "
                                 "clamping again", (double)len);
        }
    }
    if (bad) {
        s_L = -1.0f;
        g_allow.store(-1.0f, std::memory_order_relaxed);
        return;
    }

    float L_raw = -1.0f;
    bool hit = false;
    Vec3 loc{}, imp{};
    TraceHit th{};   // what was hit, for the contact line; this tick's pointers only
    if (len > 0.5f) {
        if (eff == 2) {
            // The sphere centre where the sweep stopped is the furthest the head centre can go.
            const Vec3 end{B.x + c.x, B.y + c.y, B.z + c.z};
            if (run_trace(g_sphere, B, end, r, ch, ignore, n_ignore, &loc, &imp, &th)) {
                hit = true;
                L_raw = dist(loc, B);
            }
        } else {
            // A ray to the head plus the radius; stop the head a radius short of the surface.
            const float k = (len + r) / len;
            const Vec3 end{B.x + c.x * k, B.y + c.y * k, B.z + c.z * k};
            if (run_trace(g_line, B, end, 0.0f, ch, ignore, n_ignore, &loc, &imp, &th)) {
                hit = true;
                L_raw = (std::max)(0.0f, dist(imp, B) - r);
            }
        }
    }

    // THE SIMULATION'S WALLS, where Unreal's cannot be relied on (core/SimTrace.hpp). While it answers there they
    // count alone, otherwise the nearer of the two holds the head. When it stops knowing right after holding it,
    // the release waits a moment for the next answer.
    constexpr float kSimMinLeanCm = 5.0f;    // below this the offset has no steady direction
    constexpr WallTolerance kSimTol{25.0f, 15.0f, 40.0f};
    constexpr ULONGLONG kSimHoldMs = 150;
    static ULONGLONG s_sim_hold_until = 0;
    const float L_unreal = L_raw;
    float L_sim = -1.0f;
    WallAnswer sim = WallAnswer::Unknown;
    if (len > kSimMinLeanCm) {
        float at = 0.0f;
        sim = sim_wall_range(SimRay::Head, B, Vec3{c.x / len, c.y / len, c.z / len}, len + r, kSimTol, &at);
        if (sim == WallAnswer::Hit) L_sim = (std::max)(0.0f, at - r);
    }
    if (sim_walls_alone()) { L_raw = -1.0f; hit = false; }
    const bool sim_nearer = L_sim >= 0.0f && (L_raw < 0.0f || L_sim < L_raw);
    if (sim_nearer) { L_raw = L_sim; hit = true; }
    const ULONGLONG now_ms = GetTickCount64();
    if (L_sim >= 0.0f) s_sim_hold_until = now_ms + kSimHoldMs;
    const bool sim_hold = sim == WallAnswer::Unknown && now_ms < s_sim_hold_until;
    if (sim_hold) hit = hit || s_hit_prev;

    // Tighten at once -- geometry must never be seen through. Loosen at headblockrelease cm/s, so
    // a hit that clears (a corner passed, a grazing edge) eases the head out instead of popping it.
    const float rel = sim_hold ? 0.0f : g_cfg.head_block_release * ((dt > 0.0f && dt < 0.5f) ? dt : 0.0f);
    if (L_raw >= 0.0f && (s_L < 0.0f || L_raw < s_L)) {
        s_L = L_raw;
    } else if (s_L >= 0.0f) {
        s_L += rel;
        if (L_raw >= 0.0f && s_L > L_raw) s_L = L_raw;
        if (L_raw < 0.0f && s_L > len + r) s_L = -1.0f;
    }
    g_allow.store(s_L, std::memory_order_relaxed);

    if (hit != s_hit_prev) {
        s_hit_prev = hit;
        if (g_cfg.head_block_log > 0) {
            if (hit) {
                // WHAT holds the head, by name: a wall reads as world geometry; anything on the
                // player (a body part, a held thing) is a bug in what the trace ignores.
                std::string what = sim_nearer ? "a wall in the simulation" : "an unnamed component";
                if (API::UObject* comp = sim_nearer ? nullptr : th.component) {
                    std::string cn = "?", on = "?";
                    if (const auto* fn = comp->get_fname()) cn = narrow(fn->to_string());
                    if (API::UObject* owner = comp->get_outer()) {
                        if (const auto* fn = owner->get_fname()) on = narrow(fn->to_string());
                    }
                    what = narrow(class_name_of(comp)) + " '" + cn + "' of '" + on + "'";
                }
                hblog("HEADBLOCK: contact (%s) head |%.1f| cm from body, allowed %.1f cm, on %s",
                      mode_name(eff), len, L_raw, what.c_str());
            } else {
                hblog("HEADBLOCK: clear (%s), releasing from %.1f cm", mode_name(eff), s_L);
            }
        }
    }
    if (g_cfg.head_block_log > 1) {
        static uint32_t s_n = 0;
        if ((s_n++ % (uint32_t)g_cfg.head_block_log) == 0u) {
            hblog("HEADBLOCK %s body=(%.0f %.0f %.0f) head=(%.1f %.1f %.1f)|%.1f| hit=%d loc=(%.0f %.0f %.0f) "
                  "Lraw=%.1f L=%.1f pushed=%.1f cm r=%.1f ch=%d ignore=%d | unreal=%.1f sim=%.1f (%s)",
                  mode_name(eff), B.x, B.y, B.z, c.x, c.y, c.z, len, (int)hit, loc.x, loc.y, loc.z,
                  L_raw, s_L, g_pushed.load(), r, ch, n_ignore, L_unreal, L_sim,
                  sim == WallAnswer::Hit ? "hit" : sim == WallAnswer::Clear ? "clear" : "unknown");
        }
    }
}

bool headblock_parse_key(const char* key, const char* val, double v) {
    (void)val;
    if (_stricmp(key, "headblock")        == 0) { g_cfg.head_block         = (int)clampf((float)v, 0.0f, 3.0f); return true; }
    // -1 (any negative) = follow aimreticuletracechannel, the default.
    if (_stricmp(key, "headblockchannel") == 0) { g_cfg.head_block_channel = (v < 0.0) ? -1 : (int)clampf((float)v, 0.0f, 32.0f); return true; }
    if (_stricmp(key, "headblocklean")    == 0) { g_cfg.head_block_lean    = clampf((float)v, 0.0f, 200.0f); return true; }
    if (_stricmp(key, "headblocklog")     == 0) { g_cfg.head_block_log     = (int)clampf((float)v, 0.0f, 100000.0f); return true; }
    if (_stricmp(key, "headblockradius")  == 0) { g_cfg.head_block_radius  = clampf((float)v, 0.0f, 50.0f); return true; }
    if (_stricmp(key, "headblockrelease") == 0) { g_cfg.head_block_release = clampf((float)v, 1.0f, 2000.0f); return true; }
    return false;
}

namespace {

void headblock_game_tick_after_leash() {
    // Plugin.cpp's own state, through the bridge: the same objects under the same names.
    const auto& g_in_menu       = *host::g_plugin_state.in_menu;
    const auto& g_cut2d_engaged = *host::g_plugin_state.cut2d_engaged;
    const auto& g_last_dt       = *host::g_plugin_state.last_dt;
    const auto& g_stick_mode    = *host::g_plugin_state.stick_mode;

    // ---- HEAD BLOCK: trace the body-eye -> head offset the view callbacks publish and hand back
    // how far the head may extend. Stands down in menus, vehicles and the 2D cutscene screen, where
    // the engine camera is not the body's eye -- and in STICK MODE, which is every state where the
    // game camera owns the view: an unmounted ride (the Pelican has no mount flag), a cutscene shown
    // in VR, the death camera, the post-load window. Tracing from a chase or cinematic camera clamps
    // the view against geometry near that camera, pulling it toward a body the head is not on.
    {
        // g_cfg.enabled: the kill switch (Ctrl+Home) hands the view back to UEVR unclamped.
        const bool hb_active = g_cfg.enabled && (g_cfg.head_block != 0) && !g_in_menu.load() && !g_cut2d_engaged.load()
                            && !halo::unit_seated()
                            && !g_view_seat_always.load(std::memory_order_relaxed)
                            && !g_stick_mode.load();
        // THE AIM RAY'S OWN LIST (player_trace_ignore): the pawn and the gun. This ignored the arms
        // rig's OUTER instead, which is the pawn again -- so the gun was never ignored. The gun does
        // block this channel (it is why the aim ray ignores it), so a scope held to the eye or a lean
        // toward the gun could put it on the body-eye -> head segment and clamp the head against
        // your own weapon. Not measured; the contact line names what it holds on.
        API::UObject* hb_ignore[2] = {};
        int hb_n = 0;
        if (hb_active && (g_cfg.head_block == 1 || g_cfg.head_block == 2)) {
            hb_n = player_trace_ignore(hb_ignore, 2);
        }
        halo::headblock_tick(hb_active, hb_ignore, hb_n, g_last_dt.load());
    }
}

}  // namespace

namespace {
bool head_block_enabled() { CFG_HOOK_READ; return g_cfg.head_block != 0; }
}  // namespace

constinit const FeatureHooks kHeadBlockHooks{
    .key                   = "headblock",
    .parse_key             = &headblock_parse_key,
    .game_tick_after_leash = &headblock_game_tick_after_leash,
    .head_clamp            = &kHeadBlockClamp,
    .enabled                    = &head_block_enabled,
    .services                   = SVC_UNIT_STATE | SVC_EYE_TRACE,
};

}  // namespace halo
