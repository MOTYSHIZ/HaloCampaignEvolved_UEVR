// THE list of the player's own files in the UEVR profile: written by the plugin or by the player, never shipped,
// never overwritten, never deleted by the launcher. scripts\package.ps1 refuses to ship any of them, and
// scripts\check-launcher-user-owned.ps1 fails the package if its list and this one disagree.
//
// Paths are relative to the profile folder, lower case, backslash-separated.
#pragma once
#include <string>
#include <string_view>

namespace hcevr {

inline constexpr std::wstring_view kUserOwnedFiles[] = {
    L"halo_vr_user.cfg",
    L"halo_vr_calib.cfg",
    L"halo_vr_calib_left.cfg",
    L"halo_vr_weapons.cfg",
    L"halo_vr_handposes.json",
    L"halo_vr_palette_calib.cfg",
    L"halo_vr_vehcams.json",
    L"halo_vr_vehcams_last.txt",
    L"halo_vr_reloads.json",
    L"halo_vr_restposes.txt",
};

// Folders whose whole contents are the player's.
inline constexpr std::wstring_view kUserOwnedFolders[] = {
    L"data\\controls presets\\",
};

// Shipped files that UEVR itself rewrites when the player changes a setting in its overlay. A difference in these does
// not make a profile "not ours".
inline constexpr std::wstring_view kUevrRewrites[] = {
    L"config.txt",
    L"cvars_data.txt",
};

inline std::wstring NormaliseRel(std::wstring rel)
{
    for (auto& c : rel)
    {
        if (c == L'/')
            c = L'\\';
        else if (c >= L'A' && c <= L'Z')
            c = static_cast<wchar_t>(c - L'A' + L'a');
    }
    return rel;
}

inline bool IsUserOwned(const std::wstring& relative)
{
    const std::wstring rel = NormaliseRel(relative);
    for (auto name : kUserOwnedFiles)
        if (rel == name)
            return true;
    // halo_vr_calib_<anything>.cfg: per-hand and per-player calibration files.
    if (rel.rfind(L"halo_vr_calib_", 0) == 0 && rel.size() > 4 && rel.compare(rel.size() - 4, 4, L".cfg") == 0 &&
        rel.find(L'\\') == std::wstring::npos)
        return true;
    for (auto folder : kUserOwnedFolders)
        if (rel.rfind(folder, 0) == 0)
            return true;
    return false;
}

inline bool IsUevrRewrite(const std::wstring& relative)
{
    const std::wstring rel = NormaliseRel(relative);
    for (auto name : kUevrRewrites)
        if (rel == name)
            return true;
    return false;
}

} // namespace hcevr
