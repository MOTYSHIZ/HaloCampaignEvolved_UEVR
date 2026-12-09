// The UEVR profile: what the launcher ships (ModFiles\ + its manifest), what is on disk, and the fresh install.
// No UI and no process work here, so the unit tests drive all of it against temporary folders.
#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace hcevr {
namespace fs = std::filesystem;

struct ManifestEntry
{
    std::wstring rel;   // relative to ModFiles\ and to the profile, backslash-separated, as written
    std::string sha256; // lower-case hex
};

struct Manifest
{
    std::vector<ManifestEntry> files;
    std::string selfSha256; // the manifest file's own hash: identifies the release's payload as a whole
};

// INSTALL-MANIFEST.sha256: one "<64 hex>  <relative path>" per line. Rejects absolute paths, "..", duplicates,
// user-owned files and an empty list.
bool ReadManifest(const fs::path& manifestFile, Manifest& out, std::wstring& error);

// UEVR's own SHA256SUMS.txt (same line format, upper-case hex, forward slashes). Shape checks only; verify the
// files with VerifyPayload against the UEVR folder.
bool ReadUevrSums(const fs::path& sumsFile, Manifest& out, std::wstring& error);

// Every file in ModFiles\ against the manifest. On failure `error` names the file, and `antivirus` is set when
// Windows said an antivirus blocked the read.
bool VerifyPayload(const fs::path& modFiles, const Manifest& manifest, std::wstring& error, bool& antivirus);

enum class ProfileState
{
    Absent,    // no folder, or an empty one
    NoMod,     // a folder without the mod in it (e.g. UEVR's own files from an injection with no profile installed)
    Ours,      // every shipped file matches this release (UEVR's own rewrites aside)
    Different, // anything else: another release, a dev build, hand edits
};

struct ProfileCheck
{
    ProfileState state = ProfileState::Absent;
    std::vector<std::wstring> differing;      // shipped files whose content differs
    std::vector<std::wstring> missing;        // shipped files not there
    std::vector<std::wstring> uevrRewritten;  // config.txt / cvars_data.txt differing (not counted)
    std::wstring installedFrom;               // release_tag from halo_vr_install.txt, if any
};

ProfileCheck CheckProfile(const fs::path& profile, const Manifest& manifest);

// The record the launcher leaves in the profile.
inline constexpr wchar_t kInstallRecord[] = L"halo_vr_install.txt";

struct InstallResult
{
    bool ok = false;
    std::wstring message;              // the failure, for the player
    fs::path asideFolder;              // where the previous profile went, if there was one
    std::vector<std::wstring> carried; // user-owned files carried across
};

// The fresh install. Copies ModFiles\ into a staging folder beside the profile, verifies every hash, renames an
// existing profile aside to "<profile>.replaced-<stamp>" (never deleting anything), renames the staging folder into
// place, then (only if `keepUserFiles`) copies the player's own files across from the old profile. `identity` is the
// text of BUILD-IDENTITY.txt, kept in the profile as halo_vr_install.txt.
InstallResult InstallFresh(const fs::path& modFiles, const Manifest& manifest, const fs::path& profile, bool keepUserFiles,
                           const std::wstring& stamp, const std::string& identity);

// The player's own files present in a profile (for the "keep my settings" offer).
std::vector<std::wstring> ListUserOwned(const fs::path& profile);

// "<profile>.replaced-*" folders beside the profile, and their total size in bytes.
std::vector<fs::path> ListSetAside(const fs::path& profile, unsigned long long* totalBytes);

// release_tag=... from a BUILD-IDENTITY / install record text, or empty.
std::wstring ReadIdentityField(const std::string& identity, const char* key);

std::wstring NowStamp(); // yyyyMMdd-HHmmss, local time
} // namespace hcevr
