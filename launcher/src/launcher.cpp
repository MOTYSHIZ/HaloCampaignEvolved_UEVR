// HaloCEVRLauncher.exe: installs the mod's UEVR profile when it is missing, starts Halo: Campaign Evolved (Steam or
// Microsoft Store), and puts it into VR.
//
// It never writes into another process. Injection is HaloCEVRInject.exe's job (UEVR\ beside this exe), run as a
// child process; build-launcher.ps1 fails the build if this exe ever imports a process-writing API.
//
// Command line (for testing; players just double-click):
//   --check     verify the package, report the game and profile state in the log, exit (0 = ready)
//   --headless  the whole flow with no window: install if missing, launch, inject at launch, exit when injected
//   --steam / --store   pick the edition when both are installed
//   --install-only      (with --headless) install the profile if it is missing, then exit
//   --profile <dir>     use <dir> as the profile folder instead of %APPDATA%\UnrealVRMod\HaloCampaignEvolved
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <atomic>
#include <cstdint>
#include <iterator>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "game.h"
#include "profile.h"
#include "../inject/inject_policy.h"

#ifndef HALOCEVR_LAUNCHER_VERSION
#define HALOCEVR_LAUNCHER_VERSION "dev"
#endif

namespace {
using namespace hcevr;

constexpr UINT WM_APP_STATUS = WM_APP + 1;     // lParam: std::wstring* (deleted by the receiver)
constexpr UINT WM_APP_FLOW_DONE = WM_APP + 2;  // wParam: 1 = in VR, 0 = stopped
constexpr UINT WM_APP_ARM_INJECT = WM_APP + 3; // wParam: pid; the main-menu mode is ready for the player
constexpr UINT WM_APP_OFFER_DIRECT = WM_APP + 4;
constexpr UINT WM_APP_GAME_EXITED = WM_APP + 5;
constexpr int kHotkeyInject = 1;

enum ControlId
{
    IdLaunch = 100,
    IdInject,
    IdDirect,
    IdMenuMode,
    IdEdition,
    IdOpenLog,
};

enum ExitCode
{
    ExitOk = 0,
    ExitPackage = 2,
    ExitNoGame = 3,
    ExitInstall = 4,
    ExitLaunch = 5,
    ExitInject = 6,
    ExitLocation = 7,
};

struct App
{
    fs::path packageDir, modFiles, uevrDir, helper, profile, logFile, iniFile;
    Manifest manifest;
    std::string identity;
    std::wstring releaseTag;
    std::vector<GameInstall> installs;
    int edition = -1;
    bool headless = false;
    bool keepExistingProfile = false; // the player chose to keep a DIFFERENT profile this session
    std::atomic<bool> busy{false};
    std::atomic<DWORD> armedPid{0};
    HWND window = nullptr, title = nullptr, status = nullptr, launch = nullptr, inject = nullptr, direct = nullptr,
         menuMode = nullptr, editionBox = nullptr, openLog = nullptr;
    HFONT font = nullptr, bold = nullptr;
    std::mutex logLock;
} g;

// ---------------------------------------------------------------------------------------------------------------
// Log + status

std::string Utf8(const std::wstring& text)
{
    if (text.empty())
        return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(size > 0 ? size : 0, '\0');
    if (size > 0)
        WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size, nullptr, nullptr);
    return out;
}

std::wstring WidenAscii(const char* text)
{
    std::wstring out;
    for (; *text; ++text)
        out.push_back(static_cast<wchar_t>(static_cast<unsigned char>(*text)));
    return out;
}

void Log(const std::wstring& line)
{
    std::lock_guard lock(g.logLock);
    SYSTEMTIME st;
    GetLocalTime(&st);
    char stamp[40];
    sprintf_s(stamp, "%04u-%02u-%02u %02u:%02u:%02u.%03u ", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
              st.wMilliseconds);
    std::ofstream out(g.logFile, std::ios::binary | std::ios::app);
    out << stamp << Utf8(line) << "\r\n";
}

// The player-facing line. Also logged. Safe from any thread.
void Status(const std::wstring& line)
{
    Log(line);
    if (g.window)
        PostMessageW(g.window, WM_APP_STATUS, 0, reinterpret_cast<LPARAM>(new std::wstring(line)));
}

void ShowError(const std::wstring& heading, const std::wstring& detail)
{
    Log(L"ERROR: " + heading + L" | " + detail);
    if (g.headless)
        return;
    TASKDIALOGCONFIG config{sizeof(config)};
    config.hwndParent = g.window;
    config.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
    config.pszWindowTitle = L"Halo CE VR";
    config.pszMainIcon = TD_ERROR_ICON;
    config.pszMainInstruction = heading.c_str();
    config.pszContent = detail.c_str();
    config.dwCommonButtons = TDCBF_CLOSE_BUTTON;
    TaskDialogIndirect(&config, nullptr, nullptr, nullptr);
}

// ---------------------------------------------------------------------------------------------------------------
// Settings (HaloCEVRLauncher.ini beside the exe)

std::wstring IniGet(const wchar_t* key, const wchar_t* fallback)
{
    wchar_t value[256]{};
    GetPrivateProfileStringW(L"launcher", key, fallback, value, static_cast<DWORD>(std::size(value)), g.iniFile.c_str());
    return value;
}

void IniSet(const wchar_t* key, const std::wstring& value)
{
    WritePrivateProfileStringW(L"launcher", key, value.c_str(), g.iniFile.c_str());
}

bool MenuModeOn() { return IniGet(L"inject_at", L"launch") == L"menu"; }

// ---------------------------------------------------------------------------------------------------------------
// Start-up checks

fs::path KnownFolder(REFKNOWNFOLDERID id)
{
    PWSTR raw = nullptr;
    fs::path path;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &raw)))
        path = raw;
    CoTaskMemFree(raw);
    return path;
}

bool IsInside(const fs::path& child, const fs::path& parent)
{
    if (parent.empty())
        return false;
    std::error_code ec;
    std::wstring c = inject_policy::Lower(fs::weakly_canonical(child, ec).wstring());
    std::wstring p = inject_policy::Lower(fs::weakly_canonical(parent, ec).wstring());
    if (!p.empty() && p.back() != L'\\')
        p.push_back(L'\\');
    if (!c.empty() && c.back() != L'\\')
        c.push_back(L'\\');
    return c.rfind(p, 0) == 0;
}

bool CheckLocation(std::wstring& error)
{
    const fs::path uevrRoot = KnownFolder(FOLDERID_RoamingAppData) / L"UnrealVRMod";
    if (IsInside(g.packageDir, uevrRoot))
    {
        error = L"The launcher is inside UEVR's profile folder (" + uevrRoot.wstring() +
                L"). Unzip it to a folder of its own, for example Documents\\HaloCEVR, and run it from there.";
        return false;
    }
    for (const auto& install : g.installs)
    {
        if (install.exe.empty())
            continue;
        // <root>\Meteorite\Binaries\Win64\HaloCampaignEvolved.exe
        const fs::path root = install.exe.parent_path().parent_path().parent_path().parent_path();
        if (IsInside(g.packageDir, root))
        {
            error = L"The launcher is inside the game's folder (" + root.wstring() +
                    L"). Nothing of the mod belongs there. Unzip it to a folder of its own, for example "
                    L"Documents\\HaloCEVR, and run it from there.";
            return false;
        }
    }
    return true;
}

bool VerifyPackage(std::wstring& heading, std::wstring& detail)
{
    std::wstring error;
    bool antivirus = false;
    const std::wstring damaged = L"This copy of the launcher is incomplete or damaged.";
    const std::wstring redownload = L"\n\nDownload the release again and unzip all of it into an empty folder.";
    if (!ReadManifest(g.modFiles / L"INSTALL-MANIFEST.sha256", g.manifest, error))
    {
        heading = damaged;
        detail = error + redownload;
        return false;
    }
    if (!VerifyPayload(g.modFiles, g.manifest, error, antivirus))
    {
        heading = antivirus ? L"Windows Security (or your antivirus) removed or blocked a file of the mod." : damaged;
        detail = error + (antivirus ? L"\n\nRestore it from quarantine or allow the launcher's folder, then start the "
                                      L"launcher again."
                                    : redownload);
        return false;
    }
    Manifest sums;
    if (!ReadUevrSums(g.uevrDir / L"SHA256SUMS.txt", sums, error) || !VerifyPayload(g.uevrDir, sums, error, antivirus))
    {
        heading = antivirus ? L"Windows Security (or your antivirus) removed or blocked a file of UEVR." : damaged;
        detail = error + (antivirus ? L"\n\nRestore it from quarantine or allow the launcher's folder, then start the "
                                      L"launcher again."
                                    : redownload);
        return false;
    }
    for (const wchar_t* needed : {L"HaloCEVRInject.exe", L"UEVRBackend.dll", L"openxr_loader.dll"})
    {
        std::error_code ec;
        if (!fs::is_regular_file(g.uevrDir / needed, ec))
        {
            heading = antivirus ? L"A file of UEVR is missing." : damaged;
            detail = L"Missing: " + (g.uevrDir / needed).wstring() +
                     L"\n\nIf you did not delete it, an antivirus may have quarantined it." + redownload;
            return false;
        }
    }
    std::ifstream identity(g.modFiles / L"BUILD-IDENTITY.txt", std::ios::binary);
    g.identity.assign(std::istreambuf_iterator<char>(identity), {});
    g.releaseTag = ReadIdentityField(g.identity, "release_tag");
    if (g.releaseTag.empty())
        g.releaseTag = ReadIdentityField(g.identity, "source_commit");
    Log(L"package verified: " + std::to_wstring(g.manifest.files.size()) + L" mod files, " +
        std::to_wstring(sums.files.size()) + L" UEVR files, release " + g.releaseTag);
    return true;
}

const GameInstall* Chosen() { return g.edition >= 0 && g.edition < static_cast<int>(g.installs.size()) ? &g.installs[g.edition] : nullptr; }

void PickEdition(const std::wstring& forced)
{
    g.edition = g.installs.empty() ? -1 : 0;
    const std::wstring wanted = !forced.empty() ? forced : IniGet(L"edition", L"");
    for (size_t i = 0; i < g.installs.size(); ++i)
        if ((wanted == L"steam" && g.installs[i].edition == Edition::Steam) ||
            (wanted == L"store" && g.installs[i].edition == Edition::Store))
            g.edition = static_cast<int>(i);
}

// ---------------------------------------------------------------------------------------------------------------
// The profile

std::wstring JoinLines(const std::vector<std::wstring>& items, size_t most)
{
    std::wstring text;
    for (size_t i = 0; i < items.size() && i < most; ++i)
        text += L"\n  " + items[i];
    if (items.size() > most)
        text += L"\n  ... and " + std::to_wstring(items.size() - most) + L" more";
    return text;
}

bool DoInstall(bool keepUserFiles)
{
    if (!FindGameProcesses().empty())
    {
        ShowError(L"Close the game first.", L"The mod's files cannot be installed while Halo: Campaign Evolved is "
                                            L"running. Close it, then press Launch again.");
        return false;
    }
    Status(L"Installing the mod (" + g.releaseTag + L")...");
    const InstallResult result = InstallFresh(g.modFiles, g.manifest, g.profile, keepUserFiles, NowStamp(), g.identity);
    if (!result.ok)
    {
        ShowError(L"The mod could not be installed.", result.message + L"\n\nNothing was deleted: your previous files "
                                                                       L"are where they were.");
        return false;
    }
    std::wstring done = L"Installed " + g.releaseTag + L".";
    if (!result.asideFolder.empty())
        done += L" Your previous profile was kept as " + result.asideFolder.filename().wstring() + L".";
    if (!result.carried.empty())
        done += L" Carried across: " + std::to_wstring(result.carried.size()) + L" of your own files.";
    Status(done);
    unsigned long long asideBytes = 0;
    const auto aside = ListSetAside(g.profile, &asideBytes);
    if (aside.size() >= 3)
        Log(L"note: " + std::to_wstring(aside.size()) + L" old profiles are set aside beside the profile (" +
            std::to_wstring(asideBytes / (1024 * 1024)) + L" MB); delete them by hand when you no longer need them");
    return true;
}

// Absent / no mod: install without asking. Different: ask once per session. Ours: nothing to do.
bool EnsureProfile()
{
    const ProfileCheck check = CheckProfile(g.profile, g.manifest);
    switch (check.state)
    {
    case ProfileState::Ours:
        Log(L"profile: matches " + g.releaseTag + L" (" + std::to_wstring(check.uevrRewritten.size()) +
            L" of UEVR's own files rewritten, as usual)");
        return true;
    case ProfileState::Absent:
    case ProfileState::NoMod:
        Log(check.state == ProfileState::Absent ? L"profile: not installed" : L"profile: folder exists without the mod");
        return DoInstall(false);
    case ProfileState::Different:
        break;
    }
    Log(L"profile: different from " + g.releaseTag + L" (" + std::to_wstring(check.differing.size()) + L" differ, " +
        std::to_wstring(check.missing.size()) + L" missing; installed from: " +
        (check.installedFrom.empty() ? L"unknown" : check.installedFrom) + L")" + JoinLines(check.differing, 20) +
        JoinLines(check.missing, 20));
    if (g.keepExistingProfile)
        return true;
    if (g.headless)
    {
        Log(L"headless: keeping the existing profile (a fresh install is the player's choice)");
        return true;
    }

    const std::wstring from = check.installedFrom.empty() ? L"another version of the mod" : check.installedFrom;
    const std::wstring content =
        L"The mod in your UEVR profile is " + from + L", and this launcher carries " + g.releaseTag +
        L". We recommend a fresh install with every release: your current profile is renamed and kept, never deleted.\n\n" +
        std::to_wstring(check.differing.size() + check.missing.size()) + L" of the mod's files differ.";
    const std::wstring fresh = L"Install " + g.releaseTag + L" fresh (recommended)\nYour current profile is kept as a "
                                                          L"folder beside it, renamed with today's date.";
    const std::wstring keep = L"Keep my current profile\nLaunch with the files that are there now.";
    TASKDIALOG_BUTTON buttons[] = {{1001, fresh.c_str()}, {1002, keep.c_str()}};
    TASKDIALOGCONFIG config{sizeof(config)};
    config.hwndParent = g.window;
    config.dwFlags = TDF_USE_COMMAND_LINKS | TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
    config.pszWindowTitle = L"Halo CE VR";
    config.pszMainIcon = TD_INFORMATION_ICON;
    config.pszMainInstruction = L"A different version of the mod is installed.";
    config.pszContent = content.c_str();
    config.pButtons = buttons;
    config.cButtons = static_cast<UINT>(std::size(buttons));
    config.nDefaultButton = 1001;
    config.pszVerificationText = L"Keep my settings and calibration (a convenience, not a guarantee: if something "
                                 L"behaves oddly, install again without this)";
    config.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    int pressed = 0;
    BOOL keepSettings = FALSE;
    if (FAILED(TaskDialogIndirect(&config, &pressed, nullptr, &keepSettings)) || pressed == IDCANCEL)
        return false;
    if (pressed == 1002)
    {
        Log(L"the player kept the existing profile");
        g.keepExistingProfile = true;
        return true;
    }
    Log(std::wstring(L"the player chose a fresh install") + (keepSettings ? L", keeping their settings" : L""));
    return DoInstall(keepSettings != FALSE);
}

// ---------------------------------------------------------------------------------------------------------------
// Injection: always through HaloCEVRInject.exe

bool RunHelper(DWORD pid, const wchar_t* dll, std::wstring& error)
{
    const fs::path dllPath = g.uevrDir / dll;
    std::wstring command = L"\"" + g.helper.wstring() + L"\" " + std::to_wstring(pid) + L" \"" + dllPath.wstring() + L"\"";
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE readPipe = nullptr, writePipe = nullptr;
    if (!CreatePipe(&readPipe, &writePipe, &sa, 0))
    {
        error = L"Cannot create a pipe for the inject helper.";
        return false;
    }
    SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{sizeof(si)};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = writePipe;
    si.hStdError = writePipe;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi{};
    const BOOL started = CreateProcessW(g.helper.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                                        nullptr, g.uevrDir.c_str(), &si, &pi);
    CloseHandle(writePipe);
    if (!started)
    {
        const DWORD code = GetLastError();
        CloseHandle(readPipe);
        error = L"Cannot start " + g.helper.wstring() + L" (error " + std::to_wstring(code) + L")." +
                (code == ERROR_VIRUS_INFECTED || code == ERROR_VIRUS_DELETED || code == ERROR_ACCESS_DENIED
                     ? L" An antivirus may be blocking it."
                     : L"");
        return false;
    }
    std::string output;
    char buffer[512];
    DWORD got = 0;
    while (ReadFile(readPipe, buffer, sizeof(buffer), &got, nullptr) && got > 0)
        output.append(buffer, got);
    CloseHandle(readPipe);
    WaitForSingleObject(pi.hProcess, 30000);
    DWORD exitCode = 1;
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    while (!output.empty() && (output.back() == '\n' || output.back() == '\r'))
        output.pop_back();
    std::wstring said(output.size(), L'\0');
    said.resize(MultiByteToWideChar(CP_UTF8, 0, output.data(), static_cast<int>(output.size()), said.data(),
                                    static_cast<int>(said.size())));
    Log(L"helper " + std::wstring(dll) + L": exit " + std::to_wstring(exitCode) + (said.empty() ? L"" : L" | " + said));
    if (exitCode != 0)
    {
        error = said.empty() ? L"The inject helper failed (exit " + std::to_wstring(exitCode) + L")." : said;
        return false;
    }
    return true;
}

// UEVR's backend publishes the game's pid in its "UnrealVRMod" shared memory once it is running.
bool UevrReportsPid(DWORD pid)
{
    HANDLE mapping = OpenFileMappingW(FILE_MAP_READ, FALSE, L"UnrealVRMod");
    if (!mapping)
        return false;
    bool match = false;
    if (auto* view = static_cast<const unsigned char*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0)))
    {
        uint32_t reported = 0;
        memcpy(&reported, view + sizeof(wchar_t) * MAX_PATH, sizeof(reported)); // packed: path[MAX_PATH], then pid
        match = reported == pid;
        UnmapViewOfFile(view);
    }
    CloseHandle(mapping);
    return match;
}

void BringToFront(DWORD pid)
{
    struct Find
    {
        DWORD pid;
        HWND found;
    } find{pid, nullptr};
    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            auto* f = reinterpret_cast<Find*>(lp);
            DWORD owner = 0;
            GetWindowThreadProcessId(hwnd, &owner);
            if (owner == f->pid && IsWindowVisible(hwnd) && !GetWindow(hwnd, GW_OWNER))
            {
                f->found = hwnd;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&find));
    if (find.found)
        SetForegroundWindow(find.found);
}

bool InjectInto(DWORD pid, bool frontAfter)
{
    if (ModuleLoadedIn(pid, L"UEVRBackend.dll"))
    {
        Status(L"The game is already in VR.");
        return true;
    }
    Status(L"Entering VR...");
    std::wstring error;
    if (!RunHelper(pid, L"openxr_loader.dll", error) || !RunHelper(pid, L"UEVRBackend.dll", error))
    {
        std::wstring detail = error;
        if (error.find(L"Access is denied") != std::wstring::npos || error.find(L"(5)") != std::wstring::npos)
            detail += L"\n\nIf the game runs as administrator, the launcher must too (or, better, run neither as "
                      L"administrator).";
        ShowError(L"The game could not be put into VR.", detail);
        return false;
    }
    bool reported = false;
    for (int i = 0; i < 100 && !reported; ++i)
    {
        reported = UevrReportsPid(pid);
        if (!reported)
            Sleep(100);
    }
    Log(reported ? L"UEVR reports the game's pid in its shared memory" : L"UEVR loaded (its shared memory did not report "
                                                                         L"the pid within 10 s; not an error by itself)");
    Status(L"In VR. Put your headset on." + std::wstring(MenuModeOn() ? L"" : L" The game takes a little longer to start "
                                                                              L"in VR: wait for the title screen."));
    if (frontAfter)
        BringToFront(pid);
    return true;
}

DWORD WaitForGame(DWORD timeoutMs, bool offerDirect)
{
    const ULONGLONG start = GetTickCount64();
    bool offered = false;
    while (GetTickCount64() - start < timeoutMs)
    {
        const auto pids = FindGameProcesses();
        if (!pids.empty())
            return pids.back();
        if (offerDirect && !offered && GetTickCount64() - start > 45000)
        {
            offered = true;
            Status(L"Steam has not started the game yet. If Steam shows it as already running, press "
                   L"\"Start without Steam's launch\".");
            if (g.window)
                PostMessageW(g.window, WM_APP_OFFER_DIRECT, 0, 0);
        }
        Sleep(100);
    }
    return 0;
}

void WatchExit(DWORD pid)
{
    HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!process)
        return;
    WaitForSingleObject(process, INFINITE);
    CloseHandle(process);
    Log(L"the game exited");
    if (g.window)
        PostMessageW(g.window, WM_APP_GAME_EXITED, 0, 0);
}

// The Launch flow, on a worker thread. Returns an ExitCode (headless uses it).
int LaunchFlow()
{
    const GameInstall* game = Chosen();
    if (!game)
        return ExitNoGame;
    if (!FindGameProcesses().empty())
    {
        Status(L"The game is already running. Press \"Inject now\" at its main menu to enter VR.");
        if (g.window)
            PostMessageW(g.window, WM_APP_ARM_INJECT, FindGameProcesses().back(), 0);
        return ExitLaunch;
    }
    Status(L"Starting Halo: Campaign Evolved (" + game->label + L")...");
    std::wstring error;
    const bool started = game->edition == Edition::Store ? StartViaStore(*game, error) : StartViaSteam(error);
    if (!started)
    {
        ShowError(L"The game could not be started.", error);
        return ExitLaunch;
    }
    const DWORD pid = WaitForGame(180000, game->edition == Edition::Steam);
    if (!pid)
    {
        ShowError(L"The game did not start.", L"Halo: Campaign Evolved did not appear within 3 minutes. Start it once "
                                              L"without the launcher to check that it runs, then try again.");
        return ExitLaunch;
    }
    Log(L"game process: " + std::to_wstring(pid));
    if (MenuModeOn() && !g.headless)
    {
        Status(L"The game is starting. When it reaches the main menu, press \"Inject now\" (or Ctrl+Shift+F9).");
        PostMessageW(g.window, WM_APP_ARM_INJECT, pid, 15000);
        WatchExit(pid);
        return ExitOk;
    }
    if (!InjectInto(pid, false))
        return ExitInject;
    if (g.headless)
        return ExitOk;
    WatchExit(pid);
    return ExitOk;
}

// The "Start without Steam's launch" button: the exe directly, with the Steamworks app id in its environment.
void DirectFlow()
{
    const GameInstall* game = Chosen();
    if (!game || game->exe.empty())
        return;
    std::wstring error;
    Log(L"starting the exe directly (Steam's launch did not start the game)");
    if (!StartSteamDirect(*game, error))
        ShowError(L"The game could not be started.", error);
}

// ---------------------------------------------------------------------------------------------------------------
// Window

int Scale(int value) { return MulDiv(value, GetDpiForWindow(g.window ? g.window : GetDesktopWindow()), 96); }

void Layout()
{
    RECT rc;
    GetClientRect(g.window, &rc);
    const int pad = Scale(14), w = rc.right - 2 * pad, bh = Scale(32), row = Scale(26);
    int y = pad;
    MoveWindow(g.title, pad, y, w, Scale(28), TRUE);
    y += Scale(32);
    if (g.editionBox)
    {
        MoveWindow(g.editionBox, pad, y, Scale(260), Scale(200), TRUE);
        y += row + Scale(6);
    }
    MoveWindow(g.status, pad, y, w, Scale(84), TRUE);
    y += Scale(90);
    MoveWindow(g.menuMode, pad, y, w, row, TRUE);
    y += row + Scale(8);
    MoveWindow(g.launch, pad, y, Scale(140), bh, TRUE);
    MoveWindow(g.inject, pad + Scale(150), y, Scale(120), bh, TRUE);
    MoveWindow(g.direct, pad + Scale(280), y, Scale(210), bh, TRUE);
    MoveWindow(g.openLog, rc.right - pad - Scale(80), y, Scale(80), bh, TRUE);
}

void MakeFonts()
{
    if (g.font)
        DeleteObject(g.font);
    if (g.bold)
        DeleteObject(g.bold);
    NONCLIENTMETRICSW metrics{sizeof(metrics)};
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, GetDpiForWindow(g.window));
    g.font = CreateFontIndirectW(&metrics.lfMessageFont);
    LOGFONTW boldFont = metrics.lfMessageFont;
    boldFont.lfWeight = FW_SEMIBOLD;
    boldFont.lfHeight = boldFont.lfHeight * 3 / 2;
    g.bold = CreateFontIndirectW(&boldFont);
    EnumChildWindows(
        g.window, [](HWND child, LPARAM) -> BOOL { SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(g.font), TRUE); return TRUE; }, 0);
    SendMessageW(g.title, WM_SETFONT, reinterpret_cast<WPARAM>(g.bold), TRUE);
}

void StartLaunch()
{
    if (g.busy.exchange(true))
        return;
    if (!EnsureProfile())
    {
        g.busy = false;
        Status(L"Not launched.");
        return;
    }
    EnableWindow(g.launch, FALSE);
    std::thread([] {
        const int result = LaunchFlow();
        PostMessageW(g.window, WM_APP_FLOW_DONE, result == ExitOk, 0);
    }).detach();
}

void InjectArmed()
{
    const DWORD pid = g.armedPid.exchange(0);
    if (!pid)
        return;
    EnableWindow(g.inject, FALSE);
    UnregisterHotKey(g.window, kHotkeyInject);
    std::thread([pid] {
        if (!InjectInto(pid, true))
            g.armedPid = pid;
        if (g.armedPid && g.window)
            PostMessageW(g.window, WM_APP_ARM_INJECT, pid, 0);
    }).detach();
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_COMMAND:
        switch (LOWORD(wp))
        {
        case IdLaunch:
            StartLaunch();
            return 0;
        case IdInject:
            if (!g.armedPid)
            {
                const auto pids = FindGameProcesses();
                if (pids.empty())
                {
                    Status(L"The game is not running. Press Launch.");
                    return 0;
                }
                g.armedPid = pids.back();
            }
            InjectArmed();
            return 0;
        case IdDirect:
            ShowWindow(g.direct, SW_HIDE);
            std::thread(DirectFlow).detach();
            return 0;
        case IdMenuMode:
            IniSet(L"inject_at", SendMessageW(g.menuMode, BM_GETCHECK, 0, 0) == BST_CHECKED ? L"menu" : L"launch");
            Log(L"inject_at = " + IniGet(L"inject_at", L"launch"));
            return 0;
        case IdEdition:
            if (HIWORD(wp) == CBN_SELCHANGE)
            {
                g.edition = static_cast<int>(SendMessageW(g.editionBox, CB_GETCURSEL, 0, 0));
                if (const GameInstall* game = Chosen())
                    IniSet(L"edition", game->edition == Edition::Store ? L"store" : L"steam");
            }
            return 0;
        case IdOpenLog:
            ShellExecuteW(hwnd, L"open", g.logFile.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return 0;
        }
        break;
    case WM_HOTKEY:
        if (wp == kHotkeyInject)
            InjectArmed();
        return 0;
    case WM_TIMER:
        KillTimer(hwnd, 1);
        if (g.armedPid)
        {
            EnableWindow(g.inject, TRUE);
            RegisterHotKey(hwnd, kHotkeyInject, MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, VK_F9);
        }
        return 0;
    case WM_APP_STATUS:
    {
        auto* text = reinterpret_cast<std::wstring*>(lp);
        SetWindowTextW(g.status, text->c_str());
        delete text;
        return 0;
    }
    case WM_APP_ARM_INJECT:
        g.armedPid = static_cast<DWORD>(wp);
        if (lp > 0)
            SetTimer(hwnd, 1, static_cast<UINT>(lp), nullptr); // let the intro videos pass first
        else
            SendMessageW(hwnd, WM_TIMER, 1, 0);
        return 0;
    case WM_APP_OFFER_DIRECT:
        ShowWindow(g.direct, SW_SHOW);
        return 0;
    case WM_APP_FLOW_DONE:
        g.busy = false;
        ShowWindow(g.direct, SW_HIDE);
        EnableWindow(g.launch, TRUE);
        return 0;
    case WM_APP_GAME_EXITED:
        // ASSUMPTION (design question 4): the launcher's job ends with the game.
        DestroyWindow(hwnd);
        return 0;
    case WM_DPICHANGED:
    {
        const RECT* suggested = reinterpret_cast<const RECT*>(lp);
        SetWindowPos(hwnd, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                     suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
        MakeFonts();
        Layout();
        return 0;
    }
    case WM_SIZE:
        Layout();
        return 0;
    case WM_CTLCOLORSTATIC:
        SetBkMode(reinterpret_cast<HDC>(wp), TRANSPARENT);
        return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
    case WM_DESTROY:
        UnregisterHotKey(hwnd, kHotkeyInject);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

HWND Child(const wchar_t* cls, const wchar_t* text, DWORD style, int id)
{
    return CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 10, 10, g.window,
                           reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
}

int RunWindow(HINSTANCE instance, int show)
{
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.lpszClassName = L"HaloCEVRLauncher";
    RegisterClassExW(&wc);
    const UINT dpi = GetDpiForSystem();
    g.window = CreateWindowExW(0, wc.lpszClassName, L"Halo CE VR", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                               CW_USEDEFAULT, CW_USEDEFAULT, MulDiv(640, dpi, 96), MulDiv(300, dpi, 96), nullptr,
                               nullptr, instance, nullptr);
    const std::wstring heading = L"Halo: Campaign Evolved VR  " + g.releaseTag;
    g.title = Child(L"STATIC", heading.c_str(), SS_LEFT, 0);
    if (g.installs.size() > 1)
    {
        g.editionBox = Child(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP, IdEdition);
        for (const auto& install : g.installs)
            SendMessageW(g.editionBox, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>((L"Game: " + install.label).c_str()));
        SendMessageW(g.editionBox, CB_SETCURSEL, g.edition, 0);
    }
    g.status = Child(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, 0);
    g.menuMode = Child(L"BUTTON", L"Wait for the main menu before entering VR (try this if the game crashes at start-up)",
                       BS_AUTOCHECKBOX | WS_TABSTOP, IdMenuMode);
    SendMessageW(g.menuMode, BM_SETCHECK, MenuModeOn() ? BST_CHECKED : BST_UNCHECKED, 0);
    g.launch = Child(L"BUTTON", L"Launch", BS_DEFPUSHBUTTON | WS_TABSTOP, IdLaunch);
    g.inject = Child(L"BUTTON", L"Inject now", BS_PUSHBUTTON | WS_TABSTOP, IdInject);
    g.direct = Child(L"BUTTON", L"Start without Steam's launch", BS_PUSHBUTTON | WS_TABSTOP, IdDirect);
    g.openLog = Child(L"BUTTON", L"Log", BS_PUSHBUTTON | WS_TABSTOP, IdOpenLog);
    ShowWindow(g.direct, SW_HIDE);
    MakeFonts();
    Layout();
    ShowWindow(g.window, show);

    const auto running = FindGameProcesses();
    if (!running.empty())
    {
        const DWORD pid = running.back();
        Status(ModuleLoadedIn(pid, L"UEVRBackend.dll")
                   ? L"The game is running and already in VR."
                   : L"The game is already running. At its main menu, press \"Inject now\" (or Ctrl+Shift+F9).");
        if (!ModuleLoadedIn(pid, L"UEVRBackend.dll"))
            PostMessageW(g.window, WM_APP_ARM_INJECT, pid, 0);
        std::thread(WatchExit, pid).detach();
    }
    else
    {
        // The user's rule: the launcher itself installs the profile if it is not present.
        const ProfileState state = CheckProfile(g.profile, g.manifest).state;
        if (state == ProfileState::Absent || state == ProfileState::NoMod)
            EnsureProfile();
        if (CheckProfile(g.profile, g.manifest).state == ProfileState::Ours || g.keepExistingProfile)
            Status(L"Ready. Press Launch, then put your headset on.");
        else
            Status(L"Press Launch to set up the mod and start the game.");
    }

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0)
    {
        if (!IsDialogMessageW(g.window, &msg))
        {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    return 0;
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show)
{
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);

    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool check = false, installOnly = false;
    std::wstring forcedEdition;
    fs::path profileOverride;
    for (int i = 1; i < argc; ++i)
    {
        const std::wstring arg = inject_policy::Lower(argv[i]);
        if (arg == L"--headless")
            g.headless = true;
        else if (arg == L"--check")
            check = true;
        else if (arg == L"--steam")
            forcedEdition = L"steam";
        else if (arg == L"--store")
            forcedEdition = L"store";
        else if (arg == L"--install-only")
            installOnly = true;
        else if (arg == L"--profile" && i + 1 < argc)
            profileOverride = argv[++i];
    }
    LocalFree(argv);
    if (check)
        g.headless = true; // a check reports in the log and the exit code, never in a dialog

    wchar_t self[MAX_PATH * 4]{};
    GetModuleFileNameW(nullptr, self, static_cast<DWORD>(std::size(self)));
    g.packageDir = fs::path(self).parent_path();
    g.modFiles = g.packageDir / L"ModFiles";
    g.uevrDir = g.packageDir / L"UEVR";
    g.helper = g.uevrDir / L"HaloCEVRInject.exe";
    g.logFile = g.packageDir / L"HaloCEVRLauncher.log";
    g.iniFile = g.packageDir / L"HaloCEVRLauncher.ini";
    g.profile = profileOverride.empty() ? KnownFolder(FOLDERID_RoamingAppData) / L"UnrealVRMod" / L"HaloCampaignEvolved"
                                        : profileOverride;

    // One log per run; the previous one is kept beside it.
    std::error_code ec;
    fs::rename(g.logFile, g.packageDir / L"HaloCEVRLauncher.previous.log", ec);
    Log(L"HaloCEVRLauncher " + WidenAscii(HALOCEVR_LAUNCHER_VERSION) + L" in " + g.packageDir.wstring() +
        (g.headless ? L" (headless)" : L"") + (check ? L" (check)" : L""));
    Log(L"profile folder: " + g.profile.wstring());
    if (IsElevated())
        Log(L"note: running as administrator. Not needed, and the game then starts as administrator on the direct route.");

    g.installs = DetectInstalls();
    for (const auto& install : g.installs)
        Log(L"found the game: " + install.label + L" " + (install.exe.empty() ? install.aumid : install.exe.wstring()));
    PickEdition(forcedEdition);

    std::wstring heading, detail;
    if (!CheckLocation(detail))
    {
        ShowError(L"Run the launcher from its own folder.", detail);
        return ExitLocation;
    }
    if (!VerifyPackage(heading, detail))
    {
        ShowError(heading, detail);
        return ExitPackage;
    }
    if (g.installs.empty())
    {
        ShowError(L"Halo: Campaign Evolved was not found.",
                  L"The launcher looks for the Steam version in your Steam libraries and for the Microsoft Store / Game "
                  L"Pass version among installed apps. Install the game, start it once, then run the launcher again.");
        return ExitNoGame;
    }
    if (check)
    {
        const ProfileCheck profile = CheckProfile(g.profile, g.manifest);
        static const wchar_t* names[] = {L"ABSENT", L"NOMOD", L"OURS", L"DIFFERENT"};
        Log(std::wstring(L"check: profile ") + names[static_cast<int>(profile.state)] + L", game " + Chosen()->label);
        return ExitOk;
    }
    if (g.headless)
    {
        if (!EnsureProfile())
            return ExitInstall;
        if (installOnly)
            return ExitOk;
        return LaunchFlow();
    }
    return RunWindow(instance, show);
}
