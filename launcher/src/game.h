// Finding Halo: Campaign Evolved (Steam and Microsoft Store / Game Pass builds), starting it, and finding its process.
// Nothing here writes into the game folder or into another process.
#pragma once
#include <windows.h>
#include <filesystem>
#include <string>
#include <vector>

namespace hcevr {
namespace fs = std::filesystem;

enum class Edition
{
    Steam,
    Store,
};

struct GameInstall
{
    Edition edition = Edition::Steam;
    fs::path exe;        // Steam: the shipping exe. Store: empty (the install is an encrypted container).
    std::wstring aumid;  // Store: <package family>!<app id>
    std::wstring label;  // for the player
};

inline constexpr wchar_t kSteamAppId[] = L"2806050";
inline constexpr wchar_t kStorePackageName[] = L"Microsoft.198377053870B";
inline constexpr wchar_t kGameExeName[] = L"HaloCampaignEvolved.exe";

std::vector<GameInstall> DetectInstalls();

// Steam: steam://rungameid/2806050, Steam's own route. Store: packaged activation of the package's app.
bool StartViaStore(const GameInstall& game, std::wstring& error);
bool StartViaSteam(std::wstring& error);
// Steam's fallback when its launch path is wedged: the exe directly, with SteamAppId/SteamGameId in the environment so
// Steamworks accepts it. Nothing is written into the game folder.
bool StartSteamDirect(const GameInstall& game, std::wstring& error);
bool SteamRunning();

// The game's process ids, matched by image path (either store's build), oldest first.
std::vector<DWORD> FindGameProcesses();
bool ModuleLoadedIn(DWORD pid, const wchar_t* moduleName);
bool IsElevated();
} // namespace hcevr
