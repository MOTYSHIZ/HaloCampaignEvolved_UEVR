#include "profile.h"
#include "sha256.h"
#include "user_owned.h"
#include <windows.h>
#include <fstream>
#include <set>
#include <sstream>

namespace hcevr {
namespace {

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

bool ReadAll(const fs::path& file, std::string& out)
{
    std::ifstream stream(file, std::ios::binary);
    if (!stream)
        return false;
    std::ostringstream buffer;
    buffer << stream.rdbuf();
    out = buffer.str();
    return true;
}

bool IsHex64(const std::string& text)
{
    if (text.size() != 64)
        return false;
    for (char c : text)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
            return false;
    return true;
}

std::string Lower(std::string text)
{
    for (auto& c : text)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    return text;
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

bool IsAntivirusError(DWORD error) { return error == ERROR_VIRUS_INFECTED || error == ERROR_VIRUS_DELETED; }

bool HasAnyFile(const fs::path& folder)
{
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(folder, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec))
        if (it->is_regular_file(ec))
            return true;
    return false;
}

// Copies a file, creating its folder. Win32 CopyFileW so a block by an antivirus comes back as its own error.
bool CopyOne(const fs::path& from, const fs::path& to, std::wstring& error)
{
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    if (ec)
    {
        error = L"Cannot create " + to.parent_path().wstring() + L": " + Widen(ec.message());
        return false;
    }
    if (!CopyFileW(from.c_str(), to.c_str(), TRUE))
    {
        const DWORD code = GetLastError();
        error = (IsAntivirusError(code) ? L"Windows Security (or your antivirus) blocked " : L"Cannot copy ") +
                from.wstring() + L": " + WinErr(code);
        return false;
    }
    return true;
}

} // namespace

std::wstring ReadIdentityField(const std::string& identity, const char* key)
{
    std::istringstream lines(identity);
    std::string line;
    const std::string prefix = std::string(key) + "=";
    while (std::getline(lines, line))
    {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.rfind(prefix, 0) == 0)
            return Widen(line.substr(prefix.size()));
    }
    return {};
}

std::wstring NowStamp()
{
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t text[32];
    swprintf_s(text, L"%04u%02u%02u-%02u%02u%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return text;
}

namespace {
// Both checksum lists share one format: "<64 hex>  <relative path>". A profile manifest may never list a player's
// own file; UEVR's SHA256SUMS.txt is checked for shape only.
bool ParseSums(const fs::path& manifestFile, const std::wstring& label, bool profileManifest, Manifest& out,
               std::wstring& error)
{
    out = {};
    std::string text;
    if (!ReadAll(manifestFile, text))
    {
        error = L"Cannot read " + manifestFile.wstring();
        return false;
    }
    out.selfSha256 = Sha256Bytes(text.data(), text.size());
    std::istringstream lines(text);
    std::string line;
    std::set<std::wstring> seen;
    int number = 0;
    while (std::getline(lines, line))
    {
        ++number;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.empty())
            continue;
        const size_t gap = line.find("  ");
        const std::string hash = gap == std::string::npos ? std::string() : line.substr(0, gap);
        const std::wstring rel = gap == std::string::npos ? std::wstring() : Widen(line.substr(gap + 2));
        const std::wstring norm = NormaliseRel(rel);
        const bool absolute = norm.size() >= 2 && (norm[1] == L':' || (norm[0] == L'\\' && norm[1] == L'\\'));
        const bool climbs = norm == L".." || norm.rfind(L"..\\", 0) == 0 || norm.find(L"\\..\\") != std::wstring::npos ||
                            (norm.size() >= 3 && norm.compare(norm.size() - 3, 3, L"\\..") == 0);
        if (!IsHex64(hash) || rel.empty() || absolute || climbs || norm.front() == L'\\')
        {
            error = label + L" line " + std::to_wstring(number) + L" is not \"<sha256>  <relative path>\"";
            return false;
        }
        if (profileManifest && IsUserOwned(norm))
        {
            error = label + L" lists a player's own file, which must never ship: " + rel;
            return false;
        }
        if (!seen.insert(norm).second)
        {
            error = label + L" lists a file twice: " + rel;
            return false;
        }
        std::wstring native = rel;
        for (auto& c : native)
            if (c == L'/')
                c = L'\\';
        out.files.push_back({native, Lower(hash)});
    }
    if (out.files.empty())
    {
        error = label + L" lists no files";
        return false;
    }
    return true;
}
} // namespace

bool ReadManifest(const fs::path& manifestFile, Manifest& out, std::wstring& error)
{
    return ParseSums(manifestFile, L"INSTALL-MANIFEST.sha256", true, out, error);
}

bool ReadUevrSums(const fs::path& sumsFile, Manifest& out, std::wstring& error)
{
    return ParseSums(sumsFile, L"SHA256SUMS.txt", false, out, error);
}

bool VerifyPayload(const fs::path& modFiles, const Manifest& manifest, std::wstring& error, bool& antivirus)
{
    antivirus = false;
    for (const auto& entry : manifest.files)
    {
        unsigned long code = 0;
        const fs::path file = modFiles / entry.rel;
        const std::string hash = Sha256File(file, &code);
        if (hash.empty())
        {
            antivirus = IsAntivirusError(code);
            error = (antivirus ? L"Windows Security (or your antivirus) blocked " : L"Missing or unreadable: ") + file.wstring();
            return false;
        }
        if (hash != entry.sha256)
        {
            error = L"Damaged (its checksum does not match the release): " + file.wstring();
            return false;
        }
    }
    return true;
}

ProfileCheck CheckProfile(const fs::path& profile, const Manifest& manifest)
{
    ProfileCheck check;
    std::error_code ec;
    if (!fs::is_directory(profile, ec) || !HasAnyFile(profile))
    {
        check.state = ProfileState::Absent;
        return check;
    }
    std::string record;
    if (ReadAll(profile / kInstallRecord, record))
        check.installedFrom = ReadIdentityField(record, "release_tag");
    if (!fs::is_regular_file(profile / L"plugins" / L"halo_vr.dll", ec))
    {
        check.state = ProfileState::NoMod;
        return check;
    }
    for (const auto& entry : manifest.files)
    {
        const fs::path file = profile / entry.rel;
        if (!fs::is_regular_file(file, ec))
        {
            check.missing.push_back(entry.rel);
            continue;
        }
        if (Sha256File(file) != entry.sha256)
        {
            if (IsUevrRewrite(entry.rel))
                check.uevrRewritten.push_back(entry.rel);
            else
                check.differing.push_back(entry.rel);
        }
    }
    check.state = check.differing.empty() && check.missing.empty() ? ProfileState::Ours : ProfileState::Different;
    return check;
}

std::vector<std::wstring> ListUserOwned(const fs::path& profile)
{
    std::vector<std::wstring> found;
    std::error_code ec;
    if (!fs::is_directory(profile, ec))
        return found;
    for (auto it = fs::recursive_directory_iterator(profile, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec))
    {
        if (!it->is_regular_file(ec))
            continue;
        const std::wstring rel = fs::relative(it->path(), profile, ec).wstring();
        if (!ec && IsUserOwned(rel))
            found.push_back(rel);
    }
    return found;
}

std::vector<fs::path> ListSetAside(const fs::path& profile, unsigned long long* totalBytes)
{
    std::vector<fs::path> found;
    unsigned long long total = 0;
    std::error_code ec;
    const std::wstring prefix = profile.filename().wstring() + L".replaced-";
    for (auto& item : fs::directory_iterator(profile.parent_path(), ec))
    {
        if (!item.is_directory(ec) || item.path().filename().wstring().rfind(prefix, 0) != 0)
            continue;
        found.push_back(item.path());
        for (auto it = fs::recursive_directory_iterator(item.path(), ec); !ec && it != fs::recursive_directory_iterator();
             it.increment(ec))
            if (it->is_regular_file(ec))
                total += it->file_size(ec);
    }
    if (totalBytes)
        *totalBytes = total;
    return found;
}

InstallResult InstallFresh(const fs::path& modFiles, const Manifest& manifest, const fs::path& profile, bool keepUserFiles,
                           const std::wstring& stamp, const std::string& identity)
{
    InstallResult result;
    std::error_code ec;
    const fs::path parent = profile.parent_path();
    const fs::path staging = parent / (profile.filename().wstring() + L".installing-" + stamp);
    const fs::path aside = parent / (profile.filename().wstring() + L".replaced-" + stamp);
    if (fs::exists(staging, ec) || fs::exists(aside, ec))
    {
        result.message = L"A folder from an install a moment ago is in the way: " + staging.wstring() + L". Try again in a second.";
        return result;
    }
    fs::create_directories(staging, ec);
    if (ec)
    {
        result.message = L"Cannot create " + staging.wstring() + L": " + Widen(ec.message());
        return result;
    }
    // The staging folder is the launcher's own, made a moment ago: removing it on failure deletes nothing of the
    // player's.
    auto abandon = [&](const std::wstring& why) {
        std::error_code ignore;
        fs::remove_all(staging, ignore);
        result.message = why;
        return result;
    };

    for (const auto& entry : manifest.files)
    {
        std::wstring error;
        if (!CopyOne(modFiles / entry.rel, staging / entry.rel, error))
            return abandon(error);
        unsigned long code = 0;
        if (Sha256File(staging / entry.rel, &code) != entry.sha256)
            return abandon(IsAntivirusError(code)
                               ? L"Windows Security (or your antivirus) blocked " + entry.rel + L" after it was copied."
                               : L"The copy of " + entry.rel + L" does not match the release. Nothing was changed.");
    }
    {
        std::ofstream record(staging / kInstallRecord, std::ios::binary | std::ios::trunc);
        record << identity;
        if (!identity.empty() && identity.back() != '\n')
            record << "\n";
        record << "manifest_sha256=" << manifest.selfSha256 << "\n";
        if (!record)
            return abandon(L"Cannot write the install record in " + staging.wstring());
    }

    const bool hadProfile = fs::exists(profile, ec);
    if (hadProfile)
    {
        if (!MoveFileExW(profile.c_str(), aside.c_str(), 0))
        {
            const DWORD code = GetLastError();
            return abandon(L"Your current profile could not be set aside (" + WinErr(code) +
                           L"). Close the game, and any window or program showing that folder, then try again. Nothing was changed.");
        }
        result.asideFolder = aside;
    }
    if (!MoveFileExW(staging.c_str(), profile.c_str(), 0))
    {
        const DWORD code = GetLastError();
        if (hadProfile)
            MoveFileExW(aside.c_str(), profile.c_str(), 0); // put the old one back under its name
        result.asideFolder.clear();
        return abandon(L"Cannot move the new profile into place: " + WinErr(code));
    }

    if (keepUserFiles && hadProfile)
    {
        for (const auto& rel : ListUserOwned(aside))
        {
            std::wstring error;
            if (CopyOne(aside / rel, profile / rel, error))
                result.carried.push_back(rel);
            else
            {
                result.ok = true;
                result.message = L"Installed, but not every file of yours came across: " + error +
                                 L". The rest of your old profile is in " + aside.wstring() + L".";
                return result;
            }
        }
    }
    result.ok = true;
    return result;
}

} // namespace hcevr
