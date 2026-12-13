// What HaloCEVRInject.exe is allowed to load, and where. Header-only so the unit tests can check the
// policy without starting a process.
#pragma once
#include <string>
#include <cwctype>

namespace inject_policy {

inline std::wstring Lower(std::wstring text)
{
    for (auto& c : text)
        c = static_cast<wchar_t>(std::towlower(c));
    return text;
}

inline std::wstring FileName(const std::wstring& path)
{
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

inline std::wstring Folder(const std::wstring& path)
{
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

// Only three files of UEVR's: its plugin nullifier, its OpenXR loader and its backend, in that order. The loader must be
// in the game before the backend: UEVR looks for its runtime beside the GAME's exe, so a backend loaded without it runs
// with no VR at all, and says nothing.
inline bool IsRuntimeLoader(const std::wstring& path) { return Lower(FileName(path)) == L"openxr_loader.dll"; }
inline bool IsBackend(const std::wstring& path) { return Lower(FileName(path)) == L"uevrbackend.dll"; }
// Its exported nullify() stops the game loading VR plugins of its own. It has to run before the loader goes in.
inline bool IsNullifier(const std::wstring& path) { return Lower(FileName(path)) == L"uevrpluginnullifier.dll"; }
inline bool IsAllowedDll(const std::wstring& path) { return IsRuntimeLoader(path) || IsBackend(path) || IsNullifier(path); }

// The DLL must sit in the same folder as the helper itself, so the helper cannot be pointed at arbitrary files.
inline bool InOwnFolder(const std::wstring& dllPath, const std::wstring& selfPath)
{
    const std::wstring dllDir = Lower(Folder(dllPath));
    return !dllDir.empty() && dllDir == Lower(Folder(selfPath));
}

// The game's shipping exe, on either store's build:
//   Steam                  ...\Meteorite\Binaries\Win64\HaloCampaignEvolved.exe
//   Microsoft Store / GP   ...\Meteorite\Binaries\WinGDK\HaloCampaignEvolved.exe
inline bool IsGameImage(const std::wstring& imagePath)
{
    const std::wstring path = Lower(imagePath);
    auto endsWith = [&](const std::wstring& tail) {
        return path.size() >= tail.size() && path.compare(path.size() - tail.size(), tail.size(), tail) == 0;
    };
    return endsWith(L"\\meteorite\\binaries\\win64\\halocampaignevolved.exe") ||
           endsWith(L"\\meteorite\\binaries\\wingdk\\halocampaignevolved.exe");
}

} // namespace inject_policy
