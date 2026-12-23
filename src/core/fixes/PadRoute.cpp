#include "core/fixes/PadRoute.hpp"

#include "Config.hpp"
#include "core/Clock.hpp"
#include "core/ImportTable.hpp"
#include "core/fixes/PadRouteLogic.hpp"
#include "uevr/API.hpp"

#include <cstdio>

using namespace uevr;

namespace halo {
namespace {
using padroute::Range;
using padroute::Route;

constexpr const char* kFunction = "XInputGetState";
constexpr int kSilentSeconds = 20;   // in play, controllers in use, and not one read: say so

Range module_of(const void* address) {
    HMODULE m = nullptr;
    if (address == nullptr || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                                  reinterpret_cast<LPCWSTR>(address), &m) || m == nullptr) return {};
    const auto* base = reinterpret_cast<const uint8_t*>(m);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    return {reinterpret_cast<uintptr_t>(base), nt->OptionalHeader.SizeOfImage};
}

// File name only: a log line must not carry a player's folders.
void module_name(uintptr_t address, char* out, size_t n) {
    const Range r = module_of(reinterpret_cast<const void*>(address));
    char path[MAX_PATH]{};
    if (r.base == 0 || GetModuleFileNameA(reinterpret_cast<HMODULE>(r.base), path, MAX_PATH) == 0) {
        std::snprintf(out, n, "unknown code");
        return;
    }
    const char* slash = std::strrchr(path, '\\');
    std::snprintf(out, n, "%s", slash != nullptr ? slash + 1 : path);
}

bool  s_looked = false;           // the import table has been read
void** s_slot = nullptr;          // the game's own pointer to XInputGetState; null = it has none
char  s_dll[64]{};
Range s_game, s_uevr;
Route s_route = Route::Unread;
void* s_original = nullptr;       // what the pointer held before the repair; null = not repaired
void* s_repaired = nullptr;       // what the repair wrote
bool  s_write_failed = false;

bool repaired() { return s_original != nullptr; }

void look() {
    s_looked = true;
    auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
    s_game = module_of(base);
    // log_info is a function of the backend itself, so this is the backend whatever its file is called.
    s_uevr = module_of(reinterpret_cast<const void*>(API::get()->param()->functions->log_info));
    if (!padroute::find_delay_import(base, "xinput", kFunction, &s_slot, s_dll, sizeof(s_dll))) {
        s_slot = nullptr;
        API::get()->log_info("[Halo-CampE-UEVR] PAD: this copy of the game has no %s import that can be read here; "
                             "its gamepad reads are left as they are.", kFunction);
    }
}

void put_back() {
    if (*s_slot == s_repaired && write_import_slot(s_slot, s_original))
        API::get()->log_info("[Halo-CampE-UEVR] PAD: padroute=0, the game's gamepad reads are back where they were.");
    s_original = s_repaired = nullptr;
    s_route = Route::Unread;
}

void check_route() {
    if (g_cfg.pad_route == 0) {
        if (repaired()) put_back();
        return;
    }
    if (repaired() || s_route == Route::Reaches || s_write_failed) return;   // settled for the life of the process

    HMODULE dll = GetModuleHandleA(s_dll);
    const auto lookup = dll != nullptr ? reinterpret_cast<uintptr_t>(GetProcAddress(dll, kFunction)) : 0;
    const auto now_at = reinterpret_cast<uintptr_t>(*s_slot);
    s_route = padroute::classify(now_at, lookup, s_game, s_uevr, module_of(dll));

    if (s_route == Route::Reaches) {
        API::get()->log_info("[Halo-CampE-UEVR] PAD: the game's gamepad reads go through UEVR.");
        return;
    }
    if (s_route != Route::Bypassed) return;

    char from[64], to[64];
    module_name(now_at, from, sizeof(from));
    module_name(lookup, to, sizeof(to));
    // The game will call into that module from now on: it must not unload before the game does. An address in no module
    // has nothing to unload, so a failure here does not stop the repair.
    HMODULE pinned = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, reinterpret_cast<LPCWSTR>(lookup), &pinned);
    if (!write_import_slot(s_slot, reinterpret_cast<void*>(lookup))) {
        s_write_failed = true;
        API::get()->log_info("[Halo-CampE-UEVR] PAD: the game reads the gamepad from %s, but UEVR's hook is in %s, and the "
                             "game's pointer could not be changed (error %lu). VR controller input will not work.",
                             from, to, GetLastError());
        return;
    }
    s_original = reinterpret_cast<void*>(now_at);
    s_repaired = reinterpret_cast<void*>(lookup);
    API::get()->log_info("[Halo-CampE-UEVR] PAD: the game read the gamepad from %s, past UEVR's hook in %s. "
                         "Its reads now go through UEVR.", from, to);
}

// "Repaired" is not "running": count what actually arrives.
void watch(uint32_t pad_calls, bool in_play) {
    static uint32_t s_last = 0;
    static int  s_silent = 0;
    static bool s_said_silent = false, s_said_working = false;
    const uint32_t arrived = pad_calls - s_last;
    s_last = pad_calls;

    if (arrived != 0) {
        s_silent = 0;
        if (repaired() && !s_said_working && arrived >= 20) {
            s_said_working = true;
            API::get()->log_info("[Halo-CampE-UEVR] PAD: gamepad reads are arriving (%u in the last second).", arrived);
        } else if (s_said_silent) {
            s_said_silent = false;
            API::get()->log_info("[Halo-CampE-UEVR] PAD: gamepad reads are arriving again.");
        }
        return;
    }
    if (!in_play || !API::get()->param()->vr->is_using_controllers()) { s_silent = 0; return; }
    if (++s_silent < kSilentSeconds || s_said_silent) return;
    s_said_silent = true;
    char at[64] = "no readable import";
    if (s_slot != nullptr) module_name(reinterpret_cast<uintptr_t>(*s_slot), at, sizeof(at));
    API::get()->log_info("[Halo-CampE-UEVR] PAD: WARNING, no gamepad read has reached this mod for %d s of play with the "
                         "controllers in use, so sticks, triggers and buttons do nothing. The game reads from %s (route %d, "
                         "repaired %d, padroute=%d).",
                         kSilentSeconds, at, static_cast<int>(s_route), repaired() ? 1 : 0, g_cfg.pad_route);
}
}  // namespace

void pad_route_tick(uint32_t pad_calls, bool in_play) {
    static long long s_next = 0;
    const long long now = clock::now_ms();
    if (now < s_next) return;
    s_next = now + 1000;
    if (!s_looked) look();
    if (s_slot != nullptr) check_route();
    watch(pad_calls, in_play);
}

} // namespace halo
