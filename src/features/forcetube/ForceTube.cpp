#include "ForceTube.hpp"
#include "core/config/CfgRead.hpp"

#include "BlamDrive.hpp"      // unit position (the player filter) + sim_tls layout doctrine
#include "core/UnitState.hpp"
#include "Config.hpp"
#include "core/Services.hpp"
#include "Math.hpp"           // clampf
#include "core/FireInput.hpp" // g_ft_fire_at: the player's own fire input
#include "core/fixes/TickStage.hpp"
#include "addrcascade/AddressCascade.hpp"
#include "uevr/API.hpp"

#include <Windows.h>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <chrono>

using uevr::API;

namespace halo {

namespace {

// ---- the vendor API, resolved from ForceTubeVR_API_x64.dll ------------------------------------
// Channel ints per their UE plugin: 0 all, 1 rifle, 2 rifleButt, 3 rifleBolt, 4/5 pistols,
// 6 other, 7 vest.
typedef void (*FtInitRifle)();
typedef void (*FtKick)(uint8_t power, int channel);
typedef void (*FtRumble)(uint8_t power, float seconds, int channel);
typedef uint8_t (*FtBattery)();
typedef char* (*FtList)();

HMODULE      s_dll = nullptr;
FtInitRifle  s_init = nullptr;
FtKick       s_kick = nullptr;
FtRumble     s_rumble = nullptr;
FtBattery    s_battery = nullptr;
FtList       s_list = nullptr;
bool s_load_tried = false;
bool s_inited = false;
uint32_t s_init_tick = 0;

// ---- the per-shot signal ----------------------------------------------------------------------
// Written by the spawn hook (sim thread), drained by the tick. A count, not a flag: a fast
// automatic can land two rounds inside one ~31 ms tick and both deserve their kick (collapsed
// into one stronger pulse below, because the stock cannot physically fire twice in 31 ms anyway).
using ft_clock = std::chrono::steady_clock;
inline long long now_ticks() { return ft_clock::now().time_since_epoch().count(); }
inline long long ms_to_ticks(int ms) {
    return std::chrono::duration_cast<ft_clock::duration>(std::chrono::milliseconds(ms)).count();
}

std::atomic<uint32_t> g_ft_shots{0};

// create_projectile: same address + prologue the dev tooling verified 2026-08-27. Duplicated here
// KNOWINGLY (BlamAim is compiled out of shipping builds); the prologue gate makes a stale copy
// fail closed with a log line instead of crashing -- see halo-uevr-game-update-recovery.
// ADDR-HYGIENE: resolved -- fallback only. install_hook() scans the sim DLL for FT_CREATE_PROLOGUE (16
// bytes, the 0x498 frame size included), which must match exactly once; this address is used only when
// the scan is not unique, and only with the prologue there. Otherwise "spawn function not found" and
// kicks stay off. The prologue matches once in the Steam and Game Pass sim DLLs on both sides of the
// 2026-12-15 update (0x5A0FC0 before, 0x5A7230 since). forcetube is off by default.
constexpr uintptr_t FT_RVA_CREATE_PROJECTILE = 0x5A0FC0;
constexpr uint8_t   FT_CREATE_PROLOGUE[] = {
    0x48,0x89,0x4C,0x24,0x08, 0x41,0x54, 0x41,0x55, 0x48,0x81,0xEC,0x98,0x04,0x00,0x00
};
constexpr char      FT_CREATE_MASK[] = "xxxxxxxxxxxxxxxx";
static_assert(sizeof(FT_CREATE_PROLOGUE) == sizeof(FT_CREATE_MASK) - 1, "signature and mask must pair up");
constexpr uintptr_t FT_P_VEC1 = 0x1C;   // muzzle origin, Blam units

typedef uintptr_t (*CreateFn)(uintptr_t);
// forcetubelog: what the spawn filter saw since the last summary (sim thread adds, game thread drains).
std::atomic<uint32_t> s_seen{0}, s_rej_nopos{0}, s_rej_trigger{0}, s_rej_far{0};
uint32_t s_kicks = 0, s_kick_shots = 0, s_log_tick = 0, s_conn_tick = 0;
int      s_last_batt = -2;
CreateFn s_orig_create = nullptr;
int      s_hook_id = -1;
bool     s_hook_refused = false;

uintptr_t hooked_create_for_haptics(uintptr_t params) {
    CFG_HOOK_READ;   // off the game thread: see core/config/CfgRead.hpp
    // SIM THREAD: atomics, arithmetic and three cfg reads (forcetube, its radius and fire window, through
    // the guard above). A spawn whose muzzle origin sits on the player is
    // the player's round; NPC fire from further than ~4.5 m never matches, and the rare enemy
    // shooting from inside your chest has bigger problems than a phantom kick.
    if (g_cfg.force_tube && g_cfg.force_tube_log) {
        s_seen.fetch_add(1, std::memory_order_relaxed);
        if (!g_unit_pvalid.load(std::memory_order_relaxed)) s_rej_nopos.fetch_add(1, std::memory_order_relaxed);
    }
    if (g_cfg.force_tube && g_unit_pvalid.load(std::memory_order_relaxed) &&
        params != 0 && !IsBadReadPtr((const void*)(params + FT_P_VEC1), 12)) {
        float v1[3];
        memcpy(v1, (const void*)(params + FT_P_VEC1), sizeof(v1));
        const float dx = v1[0] - g_unit_px.load(std::memory_order_relaxed);
        const float dy = v1[1] - g_unit_py.load(std::memory_order_relaxed);
        const float dz = v1[2] - g_unit_pz.load(std::memory_order_relaxed);
        // 1.5 blam units is ~4.5 METRES, which is most of a firefight -- every NPC muzzle inside
        // that ring kicked the stock. Tightened to ftradius (0.35 u ~ 1.1 m), and gated on the
        // player's own trigger having been down within ftfirems, which is what actually
        // separates your shot from someone else's.
        const float rr = g_cfg.force_tube_radius;
        const long long fired = g_ft_fire_at.load(std::memory_order_relaxed);
        const bool mine = fired != 0 &&
                          (now_ticks() - fired) < ms_to_ticks(g_cfg.force_tube_fire_ms);
        const bool on_you = dx * dx + dy * dy + dz * dz < rr * rr;
        if (mine && on_you) {
            g_ft_shots.fetch_add(1, std::memory_order_relaxed);
        } else if (g_cfg.force_tube_log) {
            if (on_you) s_rej_trigger.fetch_add(1, std::memory_order_relaxed);   // on you, but your trigger was not down
            else      s_rej_far.fetch_add(1, std::memory_order_relaxed);       // someone else's muzzle
        }
    }
    return s_orig_create ? s_orig_create(params) : 0;
}

bool load_dll() {
    if (s_dll != nullptr) return true;
    if (s_load_tried) return false;
    s_load_tried = true;
    // In its own subdirectory, NOT in plugins\ -- UEVR LoadLibrary's every DLL it finds there and
    // would probe the vendor DLL as a plugin.
    char path[MAX_PATH];
    if (ExpandEnvironmentStringsA(
            "%APPDATA%\\UnrealVRMod\\HaloCampaignEvolved\\forcetube\\ForceTubeVR_API_x64.dll",
            path, sizeof(path)) == 0) return false;
    s_dll = LoadLibraryA(path);
    if (s_dll == nullptr) {
        API::get()->log_info("[Halo-CampE-UEVR] FORCETUBE: ForceTubeVR_API_x64.dll not found at %s -- haptics off", path);
        return false;
    }
    s_init    = (FtInitRifle)GetProcAddress(s_dll, "InitRifle");
    s_kick    = (FtKick)GetProcAddress(s_dll, "KickChannel");
    s_rumble  = (FtRumble)GetProcAddress(s_dll, "RumbleChannel");
    s_battery = (FtBattery)GetProcAddress(s_dll, "GetBatteryLevel");
    s_list    = (FtList)GetProcAddress(s_dll, "ListConnectedForceTube");
    API::get()->log_info("[Halo-CampE-UEVR] FORCETUBE: DLL loaded (init=%d kick=%d rumble=%d)",
                         s_init != nullptr, s_kick != nullptr, s_rumble != nullptr);
    return s_kick != nullptr;
}

void install_hook() {
    if (s_hook_id >= 0 || s_hook_refused) return;
    HMODULE sim = GetModuleHandleA("HaloSimulation_tag_release.dll");
    if (sim == nullptr) return;   // arrives late; retry next tick
    // One scan of the sim DLL's code, once: a refusal is final for the session.
    const addrcascade::ScanResult hit = addrcascade::scan_signature(
        sim, addrcascade::Signature{FT_CREATE_PROLOGUE, FT_CREATE_MASK, sizeof(FT_CREATE_PROLOGUE)});
    void* target = hit.unique() ? (void*)hit.address : (void*)((uintptr_t)sim + FT_RVA_CREATE_PROJECTILE);
    if (IsBadReadPtr(target, sizeof(FT_CREATE_PROLOGUE)) ||
        memcmp(target, FT_CREATE_PROLOGUE, sizeof(FT_CREATE_PROLOGUE)) != 0) {
        s_hook_refused = true;
        API::get()->log_info("[Halo-CampE-UEVR] FORCETUBE: spawn function not found on this build (%zu "
                             "signature matches, and it is not at the recorded dll+0x%llX) -- per-shot "
                             "kicks stay off",
                             hit.matches, (unsigned long long)FT_RVA_CREATE_PROJECTILE);
        return;
    }
    const int id = API::get()->param()->functions->register_inline_hook(
        target, (void*)&hooked_create_for_haptics, (void**)&s_orig_create);
    if (id < 0 || s_orig_create == nullptr) {
        s_hook_refused = true;
        API::get()->log_info("[Halo-CampE-UEVR] FORCETUBE: spawn hook failed (id=%d)", id);
        return;
    }
    s_hook_id = id;
    API::get()->log_info("[Halo-CampE-UEVR] FORCETUBE: spawn hook installed (dll+0x%llX, %s)",
                         (unsigned long long)((uintptr_t)target - (uintptr_t)sim),
                         hit.unique() ? "found by its signature" : "recorded address");
}

} // namespace

void forcetube_tick() {
    if (!g_cfg.force_tube) {
        // Switched off live: take the spawn hook back out, so off leaves no detour on the
        // projectile path. Turning it on again re-installs through install_hook().
        if (s_hook_id >= 0) {
            API::get()->param()->functions->unregister_inline_hook(s_hook_id);
            s_hook_id = -1;
            API::get()->log_info("[Halo-CampE-UEVR] FORCETUBE: off -- spawn hook removed");
        }
        return;
    }
    if (!load_dll()) return;
    install_hook();

    if (!s_inited) {
        s_inited = true;
        if (s_init != nullptr) s_init();   // async BLE connect inside the vendor DLL
        s_init_tick = 1;
        return;
    }
    // One battery/connection report ~10 s after init, once -- long enough for the async connect.
    if (s_init_tick != 0 && ++s_init_tick == 320) {
        s_init_tick = 0;
        const int batt = s_battery != nullptr ? (int)s_battery() : -1;
        const char* who = s_list != nullptr ? s_list() : nullptr;
        API::get()->log_info("[Halo-CampE-UEVR] FORCETUBE: connected='%s' battery=%d",
                             who != nullptr ? who : "(n/a)", batt);
    }

    // forcetubelog: the connection re-read every ~10 s (logged when it changes), and a summary of the
    // spawn filter every ~2 s while anything spawned.
    if (g_cfg.force_tube_log) {
        if (++s_conn_tick >= 320) {
            s_conn_tick = 0;
            const int batt = s_battery != nullptr ? (int)s_battery() : -1;
            if (batt != s_last_batt) {
                s_last_batt = batt;
                const char* who = s_list != nullptr ? s_list() : nullptr;
                API::get()->log_info("[Halo-CampE-UEVR] FORCETUBE: connected='%s' battery=%d (list %s, battery %s)",
                                     who != nullptr ? who : "(n/a)", batt,
                                     s_list != nullptr ? "exported" : "missing", s_battery != nullptr ? "exported" : "missing");
            }
        }
        if (++s_log_tick >= 64) {
            s_log_tick = 0;
            const uint32_t seen = s_seen.exchange(0, std::memory_order_relaxed);
            const uint32_t nopos = s_rej_nopos.exchange(0, std::memory_order_relaxed);
            const uint32_t trig = s_rej_trigger.exchange(0, std::memory_order_relaxed);
            const uint32_t far_ = s_rej_far.exchange(0, std::memory_order_relaxed);
            if (seen != 0 || s_kicks != 0)
                API::get()->log_info("[Halo-CampE-UEVR] FORCETUBE: last ~2 s: %u projectile spawns, %u kicks sent for %u of your rounds (power %d, channel %d) | not yours: %u too far, %u without your trigger, %u with no player position",
                                     seen, s_kicks, s_kick_shots, g_cfg.force_tube_kick, g_cfg.force_tube_channel, far_, trig, nopos);
            s_kicks = 0; s_kick_shots = 0;
        }
    }
    const uint32_t shots = g_ft_shots.exchange(0, std::memory_order_relaxed);
    if (shots == 0 || s_kick == nullptr) return;
    ++s_kicks; s_kick_shots += shots;
    // Multiple rounds in one tick collapse into one pulse at slightly higher power -- the stock
    // cannot recycle in 31 ms, and queueing kicks would smear the cadence instead of keeping it.
    uint32_t power = (uint32_t)g_cfg.force_tube_kick;
    if (shots > 1) power = power + (255u - power) / 2u;
    s_kick((uint8_t)(power > 255u ? 255u : power), g_cfg.force_tube_channel);
}

bool forcetube_parse_key(const char* key, const char* val, double v) {
    (void)val;
    if (_stricmp(key, "forcetube")        == 0) { g_cfg.force_tube = (v != 0.0); return true; }
    if (_stricmp(key, "forcetubekick")    == 0) { g_cfg.force_tube_kick = (int)clampf((float)v, 0.0f, 255.0f); return true; }
    if (_stricmp(key, "forcetuberadius")  == 0) { g_cfg.force_tube_radius = clampf((float)v, 0.05f, 5.0f); return true; }
    if (_stricmp(key, "forcetubefirems")  == 0) { g_cfg.force_tube_fire_ms = (int)clampf((float)v, 0.0f, 2000.0f); return true; }
    if (_stricmp(key, "forcetubechannel") == 0) { g_cfg.force_tube_channel = (int)clampf((float)v, 0.0f, 7.0f); return true; }
    if (_stricmp(key, "forcetubelog")     == 0) { g_cfg.force_tube_log = (int)clampf((float)v, 0.0f, 1.0f); return true; }
    return false;
}

namespace {

// EVERY TICK, not in the config poll: the kick drain is latency-critical. Its first home was inside
// the 2 s config poll, which quantized every kick to the poll edge -- "I shoot, a second later it
// kicks" was that call site, not the vendor path (proven by metronome kicks from a desktop process
// landing on-beat while VR ran).
void forcetube_game_tick_late() {
    g_tick_stage = "forcetube";
    forcetube_tick();
}

} // namespace

namespace {
bool force_tube_enabled() { CFG_HOOK_READ; return g_cfg.force_tube; }
}  // namespace

constinit const FeatureHooks kForceTubeHooks{
    .key            = "forcetube",
    .parse_key      = &forcetube_parse_key,
    .game_tick_late = &forcetube_game_tick_late,
    .enabled                    = &force_tube_enabled,
    .services                   = SVC_UNIT_STATE | SVC_FIRE_INPUT,
};

} // namespace halo
