#include "game.h"
#include "../inject/inject_policy.h"
#include <appmodel.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <tlhelp32.h>
#include <fstream>
#include <regex>
#include <sstream>

namespace hcevr {
namespace {

std::wstring ReadRegString(HKEY root, const wchar_t* key, const wchar_t* value)
{
    wchar_t buffer[1024]{};
    DWORD size = sizeof(buffer);
    if (RegGetValueW(root, key, value, RRF_RT_REG_SZ, nullptr, buffer, &size) != ERROR_SUCCESS)
        return {};
    return buffer;
}

std::string ReadText(const fs::path& file)
{
    std::ifstream in(file, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

std::wstring Widen(const std::string& text)
{
    if (text.empty())
        return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring wide(size > 0 ? size : 0, L'\0');
    if (size > 0)
        MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), size);
    return wide;
}

std::wstring WinErr(DWORD code)
{
    wchar_t* text = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                   code, 0, reinterpret_cast<wchar_t*>(&text), 0, nullptr);
    std::wstring message = text ? text : L"";
    if (text)
        LocalFree(text);
    while (!message.empty() && (message.back() == L'\n' || message.back() == L'\r' || message.back() == L' '))
        message.pop_back();
    return message + L" (" + std::to_wstring(code) + L")";
}

// Steam libraries from libraryfolders.vdf ("path" entries), plus Steam's own folder.
std::vector<fs::path> SteamLibraries()
{
    std::vector<fs::path> libraries;
    std::wstring steam = ReadRegString(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath");
    if (steam.empty())
        steam = ReadRegString(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Valve\\Steam", L"InstallPath");
    if (steam.empty())
        return libraries;
    const fs::path root = fs::path(steam).make_preferred();
    libraries.push_back(root);
    const std::string vdf = ReadText(root / L"steamapps" / L"libraryfolders.vdf");
    static const std::regex pathLine("\"path\"\\s+\"([^\"]+)\"");
    for (auto it = std::sregex_iterator(vdf.begin(), vdf.end(), pathLine); it != std::sregex_iterator(); ++it)
    {
        std::string raw = (*it)[1].str();
        std::string unescaped;
        for (size_t i = 0; i < raw.size(); ++i)
        {
            if (raw[i] == '\\' && i + 1 < raw.size() && raw[i + 1] == '\\')
                ++i;
            unescaped.push_back(raw[i]);
        }
        libraries.push_back(fs::path(Widen(unescaped)).make_preferred());
    }
    return libraries;
}

std::wstring StoreAppId(const std::wstring& fullName)
{
    // The package's manifest names its application. A GDK package keeps AppxManifest.xml readable beside its
    // encrypted content; when it is not, fall back to the id this package had when this was written.
    UINT32 length = 0;
    std::wstring path;
    if (GetPackagePathByFullName(fullName.c_str(), &length, nullptr) == ERROR_INSUFFICIENT_BUFFER)
    {
        path.resize(length);
        if (GetPackagePathByFullName(fullName.c_str(), &length, path.data()) == ERROR_SUCCESS)
            path.resize(wcslen(path.c_str()));
        else
            path.clear();
    }
    if (!path.empty())
    {
        const std::string manifest = ReadText(fs::path(path) / L"AppxManifest.xml");
        static const std::regex application("<Application[^>]*\\sId=\"([^\"]+)\"");
        std::smatch match;
        if (std::regex_search(manifest, match, application))
            return Widen(match[1].str());
    }
    return L"AppHaloCampaignEvolvedShipping";
}

} // namespace

std::vector<GameInstall> DetectInstalls()
{
    std::vector<GameInstall> found;
    std::error_code ec;
    for (const auto& library : SteamLibraries())
    {
        const fs::path apps = library / L"steamapps";
        std::wstring installDir = L"Halo Campaign Evolved";
        const std::string acf = ReadText(apps / (std::wstring(L"appmanifest_") + kSteamAppId + L".acf"));
        static const std::regex dirLine("\"installdir\"\\s+\"([^\"]+)\"");
        std::smatch match;
        if (std::regex_search(acf, match, dirLine))
            installDir = Widen(match[1].str());
        const fs::path exe = apps / L"common" / installDir / L"Meteorite" / L"Binaries" / L"Win64" / kGameExeName;
        if (fs::is_regular_file(exe, ec))
        {
            bool duplicate = false;
            for (const auto& existing : found)
                duplicate |= fs::equivalent(existing.exe, exe, ec);
            if (!duplicate)
                found.push_back({Edition::Steam, exe, L"", L"Steam"});
        }
    }

    const std::wstring family = std::wstring(kStorePackageName) + L"_8wekyb3d8bbwe";
    UINT32 count = 0, bufferLength = 0;
    if (GetPackagesByPackageFamily(family.c_str(), &count, nullptr, &bufferLength, nullptr) == ERROR_INSUFFICIENT_BUFFER &&
        count > 0)
    {
        std::vector<PWSTR> names(count);
        std::wstring buffer(bufferLength, L'\0');
        if (GetPackagesByPackageFamily(family.c_str(), &count, names.data(), &bufferLength, buffer.data()) == ERROR_SUCCESS &&
            count > 0)
            found.push_back({Edition::Store, {}, family + L"!" + StoreAppId(names[0]), L"Microsoft Store / Game Pass"});
    }
    return found;
}

bool SteamRunning()
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return false;
    PROCESSENTRY32W entry{sizeof(entry)};
    bool found = false;
    if (Process32FirstW(snap, &entry))
        do
            found = _wcsicmp(entry.szExeFile, L"steam.exe") == 0;
        while (!found && Process32NextW(snap, &entry));
    CloseHandle(snap);
    return found;
}

bool StartViaSteam(std::wstring& error)
{
    const std::wstring url = std::wstring(L"steam://rungameid/") + kSteamAppId;
    const auto result = reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
    if (result <= 32)
    {
        error = L"Windows could not hand the launch to Steam (" + std::to_wstring(result) + L"). Is Steam installed?";
        return false;
    }
    return true;
}

bool StartSteamDirect(const GameInstall& game, std::wstring& error)
{
    // This process's environment plus the two Steamworks variables. The launcher's own environment is not changed.
    std::wstring block;
    if (wchar_t* env = GetEnvironmentStringsW())
    {
        for (const wchar_t* p = env; *p; p += wcslen(p) + 1)
        {
            if (_wcsnicmp(p, L"SteamAppId=", 11) == 0 || _wcsnicmp(p, L"SteamGameId=", 12) == 0 ||
                _wcsnicmp(p, L"__COMPAT_LAYER=", 15) == 0)
                continue;
            block.append(p).push_back(L'\0');
        }
        FreeEnvironmentStringsW(env);
    }
    block.append(L"SteamAppId=").append(kSteamAppId).push_back(L'\0');
    block.append(L"SteamGameId=").append(kSteamAppId).push_back(L'\0');
    block.push_back(L'\0');
    std::wstring command = L"\"" + game.exe.wstring() + L"\"";
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(game.exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_UNICODE_ENVIRONMENT,
                        block.data(), game.exe.parent_path().c_str(), &si, &pi))
    {
        error = L"Could not start " + game.exe.wstring() + L": " + WinErr(GetLastError());
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

bool StartViaStore(const GameInstall& game, std::wstring& error)
{
    // A packaged game cannot be started with CreateProcess (it would have no package identity, hence no licence);
    // activation is the only route, the same one the Start menu uses.
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool uninit = SUCCEEDED(hr);
    IApplicationActivationManager* manager = nullptr;
    hr = CoCreateInstance(CLSID_ApplicationActivationManager, nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(&manager));
    DWORD pid = 0;
    if (SUCCEEDED(hr))
    {
        CoAllowSetForegroundWindow(manager, nullptr);
        hr = manager->ActivateApplication(game.aumid.c_str(), nullptr, AO_NONE, &pid);
        manager->Release();
    }
    if (uninit)
        CoUninitialize();
    if (FAILED(hr))
    {
        wchar_t code[16];
        swprintf_s(code, L"0x%08X", static_cast<unsigned>(hr));
        error = L"Windows could not start the Microsoft Store game (" + game.aumid + L", " + code + L").";
        return false;
    }
    return true;
}

std::vector<DWORD> FindGameProcesses()
{
    std::vector<DWORD> pids;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return pids;
    PROCESSENTRY32W entry{sizeof(entry)};
    if (Process32FirstW(snap, &entry))
        do
        {
            if (_wcsicmp(entry.szExeFile, kGameExeName) != 0)
                continue;
            HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
            if (!process)
                continue;
            wchar_t image[MAX_PATH * 4]{};
            DWORD length = static_cast<DWORD>(std::size(image));
            if (QueryFullProcessImageNameW(process, 0, image, &length) && inject_policy::IsGameImage(image))
                pids.push_back(entry.th32ProcessID);
            CloseHandle(process);
        } while (Process32NextW(snap, &entry));
    CloseHandle(snap);
    return pids;
}

bool ModuleLoadedIn(DWORD pid, const wchar_t* moduleName)
{
    for (int attempt = 0; attempt < 10; ++attempt)
    {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid);
        if (snap == INVALID_HANDLE_VALUE)
        {
            Sleep(30);
            continue;
        }
        MODULEENTRY32W entry{sizeof(entry)};
        bool found = false;
        if (Module32FirstW(snap, &entry))
            do
                found = _wcsicmp(entry.szModule, moduleName) == 0;
            while (!found && Module32NextW(snap, &entry));
        CloseHandle(snap);
        return found;
    }
    return false;
}

bool IsElevated()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return false;
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    const bool elevated = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size) && elevation.TokenIsElevated;
    CloseHandle(token);
    return elevated;
}

} // namespace hcevr
