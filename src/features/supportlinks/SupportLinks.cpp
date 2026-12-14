#include "SupportLinks.hpp"
#include "uevr/API.hpp"

#include <Windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <atomic>
#include <cstring>
#include <string>
#include <thread>

#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")

using namespace uevr;

namespace {

struct Link { const char* name; const wchar_t* url; };

// The only addresses the plugin will ever open. Add a page here AND a button in the menu
// (halo_vr_settings.lua, SUPPORT_LINKS); a name the menu sends that is not here is refused.
constexpr Link k_links[] = {
    { "discord", L"https://discord.com/channels/747967102895390741/1513840962546434158" },
    { "patreon", L"https://www.patreon.com/cw/NitsuJack" },
    { "kofi",    L"https://ko-fi.com/nitsujack" },
    { "youtube", L"https://www.youtube.com/@nitsujack7720" },
};

// One open at a time, and no more than one per few seconds: a command file left behind or a
// double click must never open a stack of tabs.
std::atomic<bool>     g_busy{ false };
std::atomic<uint64_t> g_last_open_ms{ 0 };
constexpr uint64_t    k_min_gap_ms = 3000;

HWND game_foreground_window() {
    HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return (fg != nullptr && pid == GetCurrentProcessId()) ? fg : nullptr;
}

// Give the foreground back to the game window. Windows lets a process take the foreground only in
// limited cases; attaching to the input of the thread that owns the foreground is the documented
// way a process that just lost it can take it back.
bool return_focus_to(HWND game) {
    if (game == nullptr || !IsWindow(game)) return false;
    HWND fg = GetForegroundWindow();
    if (fg == game) return true;
    const DWORD fg_thread = GetWindowThreadProcessId(fg, nullptr);
    const DWORD my_thread = GetCurrentThreadId();
    const bool attached = fg_thread != 0 && fg_thread != my_thread && AttachThreadInput(my_thread, fg_thread, TRUE);
    BringWindowToTop(game);
    SetForegroundWindow(game);
    if (attached) AttachThreadInput(my_thread, fg_thread, FALSE);
    return GetForegroundWindow() == game;
}

// `target` is an address or a folder; `name` is what the log calls it; `where` is what opens it.
void open_worker(const std::wstring target, const std::string name, const char* where, HWND game) {
    // ShellExecute may use COM (it hands the address to the default browser), so this thread
    // initialises it itself; the game thread never waits on any of this.
    const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const auto rc = (INT_PTR)ShellExecuteW(nullptr, L"open", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (rc <= 32) {
        API::get()->log_info("[Halo-CampE-UEVR] SUPPORT: could not open '%s' (ShellExecute %d)", name.c_str(), (int)rc);
    } else {
        // Wait for the browser to take the foreground (up to 5 s), let it finish showing the page,
        // then hand the foreground back to the game.
        bool left = false;
        for (int i = 0; i < 50 && game != nullptr; ++i) {
            Sleep(100);
            if (GetForegroundWindow() != game) { left = true; break; }
        }
        bool back = false;
        if (left) {
            Sleep(700);
            back = return_focus_to(game);
        }
        API::get()->log_info("[Halo-CampE-UEVR] SUPPORT: opened '%s' in %s (%s)", name.c_str(), where,
                             game == nullptr ? "the game did not have the foreground"
                             : !left         ? "the game kept the foreground"
                             : back          ? "foreground handed back to the game"
                                             : "could NOT hand the foreground back; click the game window");
    }
    if (SUCCEEDED(co)) CoUninitialize();
    g_busy.store(false, std::memory_order_release);
}

// One open at a time, and no more than one per few seconds. False = refused.
bool start_open(const std::wstring& target, const char* name, const char* where) {
    const uint64_t now = GetTickCount64();
    if (now - g_last_open_ms.load(std::memory_order_relaxed) < k_min_gap_ms) return false;
    bool expected = false;
    if (!g_busy.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) return false;
    g_last_open_ms.store(now, std::memory_order_relaxed);
    // Read the foreground HERE, before the other window exists: the game window, if the game has it.
    std::thread(open_worker, target, std::string(name), where, game_foreground_window()).detach();
    return true;
}

} // namespace

bool support_open_folder(const std::wstring& dir) {
    const DWORD attr = GetFileAttributesW(dir.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY) == 0) return false;
    return start_open(dir, "folder", "a desktop window");
}

bool support_links_menu_command(const std::string& line) {
    if (line.rfind("open:", 0) != 0) return false;
    const std::string name = line.substr(5);
    const Link* found = nullptr;
    for (const auto& l : k_links) {
        if (name == l.name) { found = &l; break; }
    }
    if (found == nullptr) {
        API::get()->log_info("[Halo-CampE-UEVR] SUPPORT: refused unknown link '%s'", name.c_str());
        return true;
    }
    start_open(found->url, found->name, "the desktop browser");
    return true;
}
