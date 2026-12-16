#include "features/menupointer/MenuPointer.hpp"

#include <Windows.h>
#include <Xinput.h>

#include "Config.hpp"
#include "DevTools.hpp"
#include "Math.hpp"                    // clampf
#include "MotionAimControl.hpp"        // g_menu_active
#include "XrLayer.hpp"
#include "core/ImportTable.hpp"
#include "core/config/CfgRead.hpp"
#include "core/host/PluginState.hpp"
#include "features/FeatureHooks.hpp"
#include "features/menupointer/PointerLogic.hpp"
#include "uevr/API.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <mutex>

using namespace uevr;

namespace halo {
namespace {

constexpr const char* kTag = "[Halo-CampE-UEVR] MENU POINTER:";

// ---- what the game's window last said
std::atomic<HWND> s_window{nullptr};
std::atomic<int>  s_told_active{-1};   // the last WM_ACTIVATEAPP the game was sent; -1 = none seen yet

// ---- what the game tick decided, for the pad's polls
std::atomic<bool>     s_wanted{false};       // a menu of the game's is up and nothing else has the controllers
std::atomic<bool>     s_left{false};         // the pointing trigger is the pad's left one
std::atomic<uint64_t> s_tick_ms{0};
std::atomic<uint64_t> s_poll_ms{0};

// ============================================================================================
// The cursor the game sees
// ============================================================================================

std::atomic<bool>     s_virtual{false};
std::atomic<uint64_t> s_virtual_at{0};   // x low, y high, screen pixels

#if HALO_VR_DEV
// CURSOR TRAFFIC (dev builds): what the game asks of the cursor and what reaches its window, counted per second
// while a menu is up. Says where the game's own cursor takes its place from when it does not follow ours.
struct CursorTraffic {
    std::atomic<uint32_t> get_ours{0}, get_real{0}, set_kept{0}, set_passed{0};
    std::atomic<uint64_t> set_last{0};
    std::atomic<uint32_t> msg_move{0}, msg_input{0}, msg_down{0}, posted_move{0}, posted_down{0};
};
CursorTraffic s_traffic;
#define CURSOR_COUNT(field) s_traffic.field.fetch_add(1, std::memory_order_relaxed)
#else
#define CURSOR_COUNT(field) ((void)0)
#endif

uint64_t pack(POINT p) { return (uint64_t)(uint32_t)p.x | ((uint64_t)(uint32_t)p.y << 32); }
POINT unpack(uint64_t w) { return {(LONG)(int32_t)(uint32_t)w, (LONG)(int32_t)(uint32_t)(w >> 32)}; }

bool game_in_front() {
    const HWND w = s_window.load(std::memory_order_relaxed);
    return w != nullptr && GetForegroundWindow() == w;
}

decltype(&GetCursorPos)    s_get_cursor = nullptr;
decltype(&SetCursorPos)    s_set_cursor = nullptr;
decltype(&WindowFromPoint) s_window_from_point = nullptr;
decltype(&ClipCursor)      s_clip_cursor = nullptr;
std::atomic<bool>          s_pointer_awake{false};
// Where the real cursor was last put by the game or by us, and that it was: such a move is not the player's hand
// on the mouse (real_mouse_moved).
std::atomic<uint64_t>      s_put_at{0};
std::atomic<bool>          s_was_put{false};

BOOL put_real_cursor(int x, int y) {
    const BOOL ok = s_set_cursor != nullptr ? s_set_cursor(x, y) : SetCursorPos(x, y);
    POINT p{};
    if (GetCursorPos(&p)) {   // read back: a fence or a screen edge may have moved it
        s_put_at.store(pack(p), std::memory_order_relaxed);
        s_was_put.store(true, std::memory_order_release);
    }
    return ok;
}

// Another hook on these entries can save ours as the function it passes calls on to, and ours passes on to it (see
// retake_imports): a call that comes back into ours goes straight to the system's function.
thread_local int t_in_hook = 0;
struct InHook {
    InHook() { ++t_in_hook; }
    ~InHook() { --t_in_hook; }
};

BOOL WINAPI game_get_cursor(LPPOINT out) {
    if (t_in_hook > 0) return GetCursorPos(out);
    InHook in;
    if (out != nullptr && s_virtual.load(std::memory_order_acquire)) {
        *out = unpack(s_virtual_at.load(std::memory_order_relaxed));
        CURSOR_COUNT(get_ours);
        return TRUE;
    }
    CURSOR_COUNT(get_real);
    return s_get_cursor(out);
}
BOOL WINAPI game_set_cursor(int x, int y) {
    if (t_in_hook > 0) return SetCursorPos(x, y);
    InHook in;
#if HALO_VR_DEV
    s_traffic.set_last.store(pack({x, y}), std::memory_order_relaxed);
    if (s_virtual.load(std::memory_order_acquire)) CURSOR_COUNT(set_kept); else CURSOR_COUNT(set_passed);
#endif
    if (!s_virtual.load(std::memory_order_acquire))
        return s_wanted.load(std::memory_order_relaxed) ? put_real_cursor(x, y) : s_set_cursor(x, y);
    // The pad has the menu: the game parks its cursor on what is selected. While the pointer has it, the
    // pointer's place stands.
    if (!s_pointer_awake.load(std::memory_order_relaxed)) s_virtual_at.store(pack({x, y}), std::memory_order_relaxed);
    return TRUE;
}
HWND WINAPI game_window_from_point(POINT p) {
    if (t_in_hook > 0) return WindowFromPoint(p);
    InHook in;
    // The game asks this to know whether its cursor is over its own window or one lying on top of it.
    if (s_virtual.load(std::memory_order_acquire) && pack(p) == s_virtual_at.load(std::memory_order_relaxed)) {
        const HWND w = s_window.load(std::memory_order_relaxed);
        if (w != nullptr) return w;
    }
    return s_window_from_point(p);
}
BOOL WINAPI game_clip_cursor(const RECT* r) {
    if (t_in_hook > 0) return ClipCursor(r);
    InHook in;
    // Told it is active while another window is in front, the game may fence the player's real cursor in.
    if (r != nullptr && s_virtual.load(std::memory_order_acquire) && !game_in_front()) return TRUE;
    return s_clip_cursor(r);
}

struct Import {
    const char* name;
    void*       ours;
    void**      original;
    void**      slot;
};
Import s_imports[] = {
    {"GetCursorPos",    (void*)&game_get_cursor,        (void**)&s_get_cursor,        nullptr},
    {"SetCursorPos",    (void*)&game_set_cursor,        (void**)&s_set_cursor,        nullptr},
    {"WindowFromPoint", (void*)&game_window_from_point, (void**)&s_window_from_point, nullptr},
    {"ClipCursor",      (void*)&game_clip_cursor,       (void**)&s_clip_cursor,       nullptr},
};
enum class Imports { Untried, Ours, Missing };
std::atomic<Imports> s_imports_state{Imports::Untried};

bool find_imports() {
    ImportSlot want[std::size(s_imports)];
    for (size_t i = 0; i < std::size(s_imports); ++i) want[i].name = s_imports[i].name;
    if (!find_import_slots(reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr)), "user32", want, std::size(want))) return false;
    for (size_t i = 0; i < std::size(s_imports); ++i) {
        s_imports[i].slot = want[i].slot;
        if (*want[i].slot == nullptr) return false;
    }
    return true;
}

void restore_imports() {
    s_virtual.store(false, std::memory_order_release);
    if (s_imports_state != Imports::Ours) return;
    // If somebody else has taken one over since, all stay: theirs leads back through ours, which passes on.
    for (const Import& m : s_imports) if (*m.slot != m.ours && *m.slot != *m.original) return;
    for (Import& m : s_imports) if (*m.slot == m.ours) write_import_slot(m.slot, *m.original);
    s_imports_state = Imports::Untried;
}

// UEVR's "Reload Plugins" and "Attempt Unload Plugins" free this DLL without telling it, and the game would go on
// calling through the four entries into code that is gone. A DLL's static destructors run while it is still mapped,
// so they are put back here. Pinning the DLL instead would make a reload start the old copy over a second time, on
// top of state whose hooks UEVR has already removed. When the whole process is ending there is nobody left to call.
struct PutBackOnUnload {
    ~PutBackOnUnload() {
        if (s_imports_state != Imports::Ours) return;
        const auto ending = reinterpret_cast<BOOLEAN(NTAPI*)()>(
            GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlDllShutdownInProgress"));
        if (ending != nullptr && ending()) return;
        s_virtual.store(false, std::memory_order_release);
        for (Import& m : s_imports) if (*m.slot == m.ours) write_import_slot(m.slot, *m.original);
        Sleep(20);   // a call of the game's that is already inside one of ours gets to leave
    }
};
PutBackOnUnload s_put_back_on_unload;

// GAME THREAD, the first time a menu is up with the feature on.
void take_imports() {
    if (s_imports_state != Imports::Untried) return;
    if (!find_imports()) {
        s_imports_state = Imports::Missing;
        API::get()->log_info("%s the game's cursor functions were not found -- it works only with the game's window "
                             "in front, and moves the real cursor", kTag);
        return;
    }
    for (Import& m : s_imports) if (*m.slot != m.ours) *m.original = *m.slot;   // all four before any is switched
    s_imports_state = Imports::Ours;
    bool ok = true;
    for (Import& m : s_imports) ok = write_import_slot(m.slot, m.ours) && ok;
    if (!ok) {
        restore_imports();
        s_imports_state = Imports::Missing;
    }
    API::get()->log_info("%s %s", kTag, ok ? "ready; the real cursor is left alone"
                                           : "the game's cursor functions could not be taken over -- it works only with "
                                             "the game's window in front");
}

// GAME THREAD, every tick while a menu is up. Since the game's anti-cheat update, the Epic Online Services overlay
// rewrites the same four entries at a moment of its own (seen 5 s after the menu opened, on some launches and not
// others) and calls the system's functions directly, so from then on no cursor call of the game's reaches us and its
// cursor stops following the pointer. Ours goes back in front of whatever is there now, and passes calls on to it.
void retake_imports() {
    if (s_imports_state != Imports::Ours) return;
    uint32_t lost = 0;
    for (size_t i = 0; i < std::size(s_imports); ++i)
        if (*s_imports[i].slot != s_imports[i].ours) lost |= 1u << i;
    if (lost == 0) return;
    bool ok = true;
    for (Import& m : s_imports) {
        if (*m.slot == m.ours) continue;
        *m.original = *m.slot;   // before the entry leads to ours, so ours never passes on to a stale function
        ok = write_import_slot(m.slot, m.ours) && ok;
    }
    static uint32_t s_times = 0;
    if (++s_times <= 5 || (s_times % 100) == 0)
        API::get()->log_info("%s another module took over the game's cursor functions (mask 0x%X); ours %s in front of "
                             "it again (%u time%s)", kTag, lost, ok ? "are" : "could NOT all be put", s_times,
                             s_times == 1 ? "" : "s");
}

// ============================================================================================
// One step: the pad in, the game's mouse out
// ============================================================================================

// Polls come from the game's thread, and so does the tick; the lock is for a pad read from anywhere else.
std::mutex               s_mx;
menupoint::PointerLogic  s_logic;
bool                     s_game_made_active = false;   // we told the game it is the active app
POINT                    s_real_last{};
bool                     s_have_real = false;
int                      s_mouse_x = 0, s_mouse_y = 0;   // the last place sent, in the window
std::atomic<bool>        s_works_behind{true};

double now_ms() {
    static const double per = [] { LARGE_INTEGER f{}; QueryPerformanceFrequency(&f); return 1000.0 / (double)f.QuadPart; }();
    LARGE_INTEGER t{};
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * per;
}

// The player's own mouse: the real cursor somewhere we did not put it, with the game in front. Cursor moves in
// other programs are none of ours.
bool real_mouse_moved(bool in_front) {
    POINT p{};
    if (!GetCursorPos(&p)) return false;
    if (s_was_put.exchange(false, std::memory_order_acquire)) s_real_last = unpack(s_put_at.load(std::memory_order_relaxed));
    const bool moved = s_have_real && in_front && (std::abs(p.x - s_real_last.x) > 3 || std::abs(p.y - s_real_last.y) > 3);
    if (moved || !s_have_real || !in_front) s_real_last = p;
    s_have_real = true;
    return moved;
}

void send_mouse(HWND w, const menupoint::StepOut& o) {
    RECT r{};
    const bool have_rect = GetClientRect(w, &r) && r.right > 0 && r.bottom > 0;
    if (have_rect && (o.move || o.down)) {
        s_mouse_x = (std::min)((int)(o.cursor.u * (float)r.right), (int)r.right - 1);
        s_mouse_y = (std::min)((int)(o.cursor.v * (float)r.bottom), (int)r.bottom - 1);
        POINT on_desk{s_mouse_x, s_mouse_y};
        ClientToScreen(w, &on_desk);
        s_virtual_at.store(pack(on_desk), std::memory_order_relaxed);
        if (s_imports_state == Imports::Ours) {
            s_virtual.store(true, std::memory_order_release);
        } else if (game_in_front()) {
            put_real_cursor(on_desk.x, on_desk.y);
        }
    }
    const LPARAM at = MAKELPARAM((WORD)(short)s_mouse_x, (WORD)(short)s_mouse_y);
    if (have_rect && (o.move || o.down)) { PostMessageW(w, WM_MOUSEMOVE, o.pressed && !o.down ? MK_LBUTTON : 0, at); CURSOR_COUNT(posted_move); }
    if (o.down) { PostMessageW(w, WM_LBUTTONDOWN, MK_LBUTTON, at); CURSOR_COUNT(posted_down); }
    if (o.up)   PostMessageW(w, WM_LBUTTONUP, 0, at);
    if (o.wheel != 0) {
        const POINT p = unpack(s_virtual_at.load(std::memory_order_relaxed));
        PostMessageW(w, WM_MOUSEWHEEL, MAKEWPARAM(0, (WORD)(short)(o.wheel * WHEEL_DELTA)),
                     MAKELPARAM((WORD)(short)p.x, (WORD)(short)p.y));
    }
}

// The game listens to a mouse only while it believes it is the active app. It is told so when the pointer wakes
// behind another window, and told the truth again when the menu is gone.
void keep_game_listening(HWND w, bool in_front, bool awake, bool menu) {
    const int told = s_told_active.load(std::memory_order_relaxed);
    const bool active = told >= 0 ? told != 0 : in_front;
    if (awake && !active && !in_front) {
        PostMessageW(w, WM_ACTIVATEAPP, TRUE, 0);
        s_told_active.store(1, std::memory_order_relaxed);
        s_game_made_active = true;
    } else if (!menu && s_game_made_active) {
        s_game_made_active = false;
        if (!in_front) {
            PostMessageW(w, WM_ACTIVATEAPP, FALSE, 0);
            s_told_active.store(0, std::memory_order_relaxed);
        }
    }
}

float axis(SHORT v) { return (std::max)(-1.0f, (float)v / 32767.0f); }
SHORT raw_axis(float v) { return (SHORT)(clampf(v, -1.0f, 1.0f) * 32767.0f); }

// `pad` null = the tick, standing in for polls that have stopped. Caller holds s_mx.
void step(XINPUT_STATE* pad) {
    const HWND w = s_window.load(std::memory_order_relaxed);
    const uint64_t tick_age = GetTickCount64() - s_tick_ms.load(std::memory_order_relaxed);
    const bool menu = w != nullptr && s_wanted.load(std::memory_order_acquire) && tick_age < 1000;
    if (!menu && !s_logic.holding() && !s_logic.inside() && !s_game_made_active) return;

    const bool in_front = w != nullptr && GetForegroundWindow() == w;
    const bool left = s_left.load(std::memory_order_relaxed);
    menupoint::StepIn in;
    in.now_ms = now_ms();
    in.allowed = menu && (in_front || (s_imports_state == Imports::Ours && s_works_behind.load(std::memory_order_relaxed)));
    XrMenuPoint point;
    in.tracked = xrlayer_menu_point(&point);
    in.on_screen = in.tracked && point.on_screen;
    in.at = {point.u, point.v};
    in.aspect = point.aspect;
    in.real_mouse = menu && real_mouse_moved(in_front);
    if (!menu) s_have_real = false;
    in.have_pad = pad != nullptr;
    if (pad != nullptr) {
        const XINPUT_GAMEPAD& g = pad->Gamepad;
        in.pad.buttons = g.wButtons;
        in.pad.lx = axis(g.sThumbLX); in.pad.ly = axis(g.sThumbLY);
        in.pad.rx = axis(g.sThumbRX); in.pad.ry = axis(g.sThumbRY);
        in.pad.trigger = (float)(left ? g.bLeftTrigger : g.bRightTrigger) / 255.0f;
        in.pad.other_trigger = (float)(left ? g.bRightTrigger : g.bLeftTrigger) / 255.0f;
    }

    const menupoint::StepOut out = s_logic.step(in);
    s_pointer_awake.store(out.awake, std::memory_order_relaxed);
    if (in.real_mouse || !in.allowed) s_virtual.store(false, std::memory_order_release);
    if (w != nullptr) {
        keep_game_listening(w, in_front, out.awake, in.allowed);
        if (out.move || out.down || out.up || out.wheel != 0) send_mouse(w, out);
    }
    xrlayer_menu_point_draw(!out.awake ? MenuRing::Hidden : (out.hold_still ? MenuRing::Held : MenuRing::Follow),
                            out.cursor.u, out.cursor.v, out.pressed);
    // State changes and clicks, in player builds too: a report of "pointing does nothing" or "a click only
    // highlights" needs the pointer's side in the log. Menus only, and capped.
    static int s_lines = 0;
    if (s_lines < 400 && (out.event != nullptr || out.down || out.up)) {
        ++s_lines;
        if (out.event != nullptr && out.event_buttons != 0)
            API::get()->log_info("%s %s (0x%04X)", kTag, out.event, (unsigned)out.event_buttons);
        else if (out.event != nullptr)
            API::get()->log_info("%s %s%s", kTag, out.event,
                                 (!in.allowed && menu && !in_front) ? " [the game is not in front]" : "");
        if (out.down || out.up)
            API::get()->log_info("%s %s at %d,%d (%.3f %.3f)%s", kTag, out.down ? "press" : "release", s_mouse_x,
                                 s_mouse_y, out.cursor.u, out.cursor.v, in_front ? "" : ", another window in front");
        if (s_lines == 400) API::get()->log_info("%s (no more pointer lines this session)", kTag);
    }
    if (pad == nullptr || !out.pad_changed) return;
    ++pad->dwPacketNumber;
    XINPUT_GAMEPAD& g = pad->Gamepad;
    g.wButtons = out.pad.buttons;
    if (out.pad.lx != in.pad.lx) g.sThumbLX = raw_axis(out.pad.lx);
    if (out.pad.ly != in.pad.ly) g.sThumbLY = raw_axis(out.pad.ly);
    if (out.pad.rx != in.pad.rx) g.sThumbRX = raw_axis(out.pad.rx);
    if (out.pad.ry != in.pad.ry) g.sThumbRY = raw_axis(out.pad.ry);
    if (out.pad.trigger != in.pad.trigger) (left ? g.bLeftTrigger : g.bRightTrigger) = (BYTE)(out.pad.trigger * 255.0f);
    if (out.pad.other_trigger != in.pad.other_trigger)
        (left ? g.bRightTrigger : g.bLeftTrigger) = (BYTE)(out.pad.other_trigger * 255.0f);
}

// ============================================================================================
// Hook slots
// ============================================================================================

bool menupointer_parse_key(const char* key, const char*, double v) {
    if (_stricmp(key, "menupointer") == 0)      { g_cfg.menu_pointer = (int)clampf((float)v, 0.0f, 1.0f); return true; }
    if (_stricmp(key, "menupointerbehind") == 0) { g_cfg.menu_pointer_behind = (v != 0.0); return true; }
    return false;
}

void menupointer_xinput_raw_pad(_XINPUT_STATE* state) {
    static std::atomic<bool> s_idle{true};   // nothing wanted and nothing left to let go of
    const bool wanted = s_wanted.load(std::memory_order_acquire);
    if (!wanted && s_idle.load(std::memory_order_relaxed)) return;
    std::lock_guard<std::mutex> lock(s_mx);
    s_poll_ms.store(GetTickCount64(), std::memory_order_relaxed);
    step(state);
    s_idle.store(!wanted && !s_logic.holding() && !s_logic.inside() && !s_game_made_active, std::memory_order_relaxed);
}

void stop_wanting() {
    if (!s_wanted.exchange(false, std::memory_order_acq_rel)) return;
    xrlayer_menu_point_want(-1);
    xrlayer_menu_point_draw(MenuRing::Hidden, 0.5f, 0.5f, false);
    std::lock_guard<std::mutex> lock(s_mx);
    step(nullptr);   // lets go of the button now, not at the next poll
}

// GAME THREAD. Whether a menu is there to point at, and with which hand.
#if HALO_VR_DEV
// GAME THREAD. One line a second while a menu is up and anything moved; capped.
void cursor_traffic_report() {
    static ULONGLONG s_next = 0;
    static int s_lines = 0;
    const ULONGLONG now = GetTickCount64();
    if (now < s_next || s_lines >= 600) return;
    s_next = now + 1000;
    auto& t = s_traffic;
    const uint32_t go = t.get_ours.exchange(0), gr = t.get_real.exchange(0), sk = t.set_kept.exchange(0),
                   sp = t.set_passed.exchange(0), mm = t.msg_move.exchange(0), mi = t.msg_input.exchange(0),
                   md = t.msg_down.exchange(0), pm = t.posted_move.exchange(0), pd = t.posted_down.exchange(0);
    // Do the four import entries still lead to us? Something else in the process may have rewritten one: say
    // once, on each change, which module it leads to now.
    char owners[160] = "";
    if (s_imports_state == Imports::Ours) {
        static uint32_t s_lost_mask = 0;
        uint32_t lost = 0;
        for (size_t i = 0; i < std::size(s_imports); ++i) {
            const Import& m = s_imports[i];
            if (m.slot == nullptr || *m.slot == m.ours) continue;
            lost |= 1u << i;
            if (s_lost_mask & (1u << i)) continue;
            HMODULE mod = nullptr;
            char path[MAX_PATH] = "?";
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   (LPCSTR)*m.slot, &mod) && mod != nullptr)
                GetModuleFileNameA(mod, path, MAX_PATH);
            API::get()->log_info("%s the game's %s entry no longer leads to us: it points at %p in %s%s", kTag, m.name,
                                 *m.slot, path, *m.slot == *m.original ? " (the original function)" : "");
        }
        if (lost != s_lost_mask && lost == 0) API::get()->log_info("%s the import entries lead to us again", kTag);
        s_lost_mask = lost;
        std::snprintf(owners, sizeof owners, " | entries ours: %s", lost == 0 ? "all" : "NOT ALL");
    }
    if (sk + sp + mm + mi + md + pm + pd == 0 && !s_pointer_awake.load(std::memory_order_relaxed)) return;
    ++s_lines;
    POINT real{};
    if (s_get_cursor != nullptr) s_get_cursor(&real); else GetCursorPos(&real);
    const POINT v = unpack(s_virtual_at.load(std::memory_order_relaxed)), sl = unpack(t.set_last.load());
    API::get()->log_info("%s traffic/s: GetCursorPos ours %u real %u | SetCursorPos kept %u passed %u (last %ld,%ld) | "
                         "window saw move %u raw-input %u lbutton %u | we posted move %u down %u | awake %d virtual %d "
                         "at %ld,%ld, real cursor %ld,%ld%s",
                         kTag, go, gr, sk, sp, (long)sl.x, (long)sl.y, mm, mi, md, pm, pd,
                         (int)s_pointer_awake.load(std::memory_order_relaxed),
                         (int)s_virtual.load(std::memory_order_relaxed), (long)v.x, (long)v.y, (long)real.x,
                         (long)real.y, owners);
}
#endif

void menupointer_tick() {
    s_tick_ms.store(GetTickCount64(), std::memory_order_relaxed);
#if HALO_VR_DEV
    if (g_menu_active.load(std::memory_order_relaxed)) cursor_traffic_report();
#endif
    if (g_cfg.menu_pointer == 0 || !g_cfg.enabled || !g_menu_active.load(std::memory_order_relaxed)) {
        stop_wanting();
        return;
    }
    auto* p = API::get()->param();
    const bool other_menu = p != nullptr && p->functions != nullptr && p->functions->is_drawing_ui != nullptr &&
                            p->functions->is_drawing_ui();
    // A calibration or a button being rebound has the trigger; a cutscene screen kept in the room is not where the
    // frame says it is; and no PlayerController is a load.
    const bool busy = g_menu_calib_mode.load(std::memory_order_relaxed) != 0 ||
                      g_bind_capture.load(std::memory_order_relaxed) != 0 ||
                      (g_cfg.cutscene_stay != 0 && host::g_plugin_state.cut2d_engaged->load(std::memory_order_relaxed));
    if (other_menu || busy || API::get()->get_player_controller(0) == nullptr) {
        stop_wanting();
        return;
    }
    take_imports();
    retake_imports();
    s_works_behind.store(g_cfg.menu_pointer_behind, std::memory_order_relaxed);

    // UEVR's "swap controllers" swaps which controller is the pad's left; the headset layer names the physical
    // one. Asked when a menu opens and every couple of seconds after.
    static bool     s_swapped = false;
    static uint32_t s_asked = 0;
    if (!s_wanted.load(std::memory_order_relaxed) || (++s_asked % 64) == 0) {
        char v[16] = {};
        if (p != nullptr && p->vr != nullptr && p->vr->get_mod_value != nullptr)
            p->vr->get_mod_value("VR_SwapControllerInputs", v, sizeof(v));
        s_swapped = _strnicmp(v, "true", 4) == 0;
    }
    const bool left = g_cfg.aim_left_hand;
    s_left.store(left, std::memory_order_relaxed);
    xrlayer_menu_point_want(left != s_swapped ? 0 : 1);
    s_wanted.store(true, std::memory_order_release);

    // Nobody reading the pad (it happens while the game is busy): the button must still be let go.
    if (GetTickCount64() - s_poll_ms.load(std::memory_order_relaxed) > 250) {
        std::lock_guard<std::mutex> lock(s_mx);
        step(nullptr);
    }
}

bool menupointer_enabled() { CFG_HOOK_READ; return g_cfg.menu_pointer != 0; }

void menupointer_released() {
    stop_wanting();
    restore_imports();
}

} // namespace

void menupointer_on_message(HWND__* window, uint32_t msg, uint64_t wparam) {
    if (s_window.load(std::memory_order_relaxed) != window) s_window.store(window, std::memory_order_relaxed);
    if (msg == WM_ACTIVATEAPP) s_told_active.store(wparam != 0 ? 1 : 0, std::memory_order_relaxed);
#if HALO_VR_DEV
    if (msg == WM_MOUSEMOVE) CURSOR_COUNT(msg_move);
    else if (msg == WM_INPUT) CURSOR_COUNT(msg_input);
    else if (msg == WM_LBUTTONDOWN) CURSOR_COUNT(msg_down);
#endif
}

bool menupointer_has_menu() { return s_wanted.load(std::memory_order_acquire); }

constinit const FeatureHooks kMenuPointerHooks{
    .key            = "menupointer",
    .parse_key      = &menupointer_parse_key,
    .game_tick_late = &menupointer_tick,
    .xinput_raw_pad = &menupointer_xinput_raw_pad,
    .teardown       = &menupointer_released,
    .enabled        = &menupointer_enabled,
    .services       = 0,
    .released       = &menupointer_released,
};

} // namespace halo
