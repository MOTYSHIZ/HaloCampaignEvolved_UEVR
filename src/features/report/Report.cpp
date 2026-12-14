#include "Report.hpp"

#include "DevTools.hpp"
#include "core/WorldScale.hpp"
#include "core/registry/Features.hpp"
#include "features/supportlinks/SupportLinks.hpp"
#include "uevr/API.hpp"

#include <Windows.h>
#include <psapi.h>

#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "advapi32.lib")   // the registry reads
#pragma comment(lib, "user32.lib")     // EnumDisplayDevices

using namespace uevr;

namespace {

// ---------------------------------------------------------------------------------------------
// Limits. A report must fit a chat attachment (10 MB is a common ceiling), and the zip is stored
// without compression, so the logs are cut to their newest part: that is where the problem is.
// ---------------------------------------------------------------------------------------------
constexpr size_t k_log_tail      = 3u * 1024 * 1024;         // log.txt
constexpr size_t k_prev_log_tail = 1024u * 1024;             // log.prev.txt (the session before)
constexpr size_t k_layer_tail    = 256u * 1024;              // apilayer\halo_vr_layer.log
constexpr size_t k_small_file    = 256u * 1024;              // any settings file larger than this is skipped
constexpr size_t k_dump_max      = 4u * 1024 * 1024;         // crash.dmp
constexpr uint64_t k_min_gap_ms  = 5000;                     // between two reports

std::atomic<bool>     g_busy{ false };
std::atomic<uint64_t> g_last_ms{ 0 };

// ---------------------------------------------------------------------------------------------
// Text helpers
// ---------------------------------------------------------------------------------------------
std::wstring widen(const char* s, UINT cp = CP_ACP) {
    if (s == nullptr || s[0] == 0) return {};
    const int n = MultiByteToWideChar(cp, 0, s, -1, nullptr, 0);
    if (n <= 1) return {};
    std::wstring w((size_t)n - 1, L'\0');
    MultiByteToWideChar(cp, 0, s, -1, w.data(), n);
    return w;
}

std::string narrow(const std::wstring& w, UINT cp = CP_UTF8) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(cp, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(cp, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

void appendf(std::string& out, const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0) out.append(buf, (size_t)(n < (int)sizeof(buf) ? n : (int)sizeof(buf) - 1));
}

char lower_ascii(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

// Replace every occurrence of `what` in `text`, compared without regard to ASCII case.
void replace_nocase(std::string& text, const std::string& what, const char* with) {
    if (what.size() < 4 || text.size() < what.size()) return;
    std::string low_what = what;
    for (char& c : low_what) c = lower_ascii(c);
    const size_t with_len = strlen(with);
    std::string out;
    size_t i = 0, copied = 0;
    const size_t last = text.size() - what.size();
    while (i <= last) {
        bool hit = lower_ascii(text[i]) == low_what[0];
        for (size_t k = 1; hit && k < what.size(); ++k) hit = lower_ascii(text[i + k]) == low_what[k];
        if (!hit) { ++i; continue; }
        out.append(text, copied, i - copied);
        out.append(with, with_len);
        i += what.size();
        copied = i;
    }
    if (copied == 0) return;
    out.append(text, copied, std::string::npos);
    text.swap(out);
}

// The Windows user folder, in every spelling a log or settings file writes it: with backslashes, with
// forward slashes, with doubled backslashes (JSON), in UTF-8 and in the system code page.
struct Redactor {
    std::vector<std::string> forms;
    Redactor() {
        wchar_t prof[MAX_PATH] = {};
        if (GetEnvironmentVariableW(L"USERPROFILE", prof, MAX_PATH) == 0) return;
        const std::wstring w = prof;
        for (const UINT cp : { (UINT)CP_UTF8, (UINT)CP_ACP }) {
            const std::string a = narrow(w, cp);
            if (a.size() < 4) continue;
            std::string fwd = a, dbl;
            for (char& c : fwd) if (c == '\\') c = '/';
            for (char c : a) { dbl.push_back(c); if (c == '\\') dbl.push_back('\\'); }
            for (const std::string& f : { dbl, a, fwd }) {
                bool have = false;
                for (const std::string& e : forms) have = have || e == f;
                if (!have) forms.push_back(f);
            }
        }
    }
    void clean(std::string& text) const {
        for (const std::string& f : forms) replace_nocase(text, f, "%USERPROFILE%");
    }
};

// ---------------------------------------------------------------------------------------------
// Files. Everything is opened with full sharing: UEVR is writing log.txt while this reads it.
// ---------------------------------------------------------------------------------------------
struct FileInfo { bool exists = false; uint64_t size = 0; FILETIME written{}; };

FileInfo file_info(const std::wstring& path) {
    FileInfo fi;
    WIN32_FILE_ATTRIBUTE_DATA d{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &d)) return fi;
    if ((d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) return fi;
    fi.exists = true;
    fi.size = ((uint64_t)d.nFileSizeHigh << 32) | d.nFileSizeLow;
    fi.written = d.ftLastWriteTime;
    return fi;
}

std::string time_text(const FILETIME& ft) {
    FILETIME local{};
    SYSTEMTIME st{};
    if (!FileTimeToLocalFileTime(&ft, &local) || !FileTimeToSystemTime(&local, &st)) return "?";
    char b[40];
    snprintf(b, sizeof(b), "%04u-%02u-%02u %02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
    return b;
}

// The newest `max_bytes` of a file. false = it could not be opened.
bool read_tail(const std::wstring& path, size_t max_bytes, std::string& out, bool* cut) {
    out.clear();
    if (cut != nullptr) *cut = false;
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                 nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(h, &size) != 0;
    if (ok) {
        uint64_t want = (uint64_t)size.QuadPart;
        if (want > max_bytes) {
            LARGE_INTEGER to{};
            to.QuadPart = size.QuadPart - (LONGLONG)max_bytes;
            ok = SetFilePointerEx(h, to, nullptr, FILE_BEGIN) != 0;
            want = max_bytes;
            if (cut != nullptr) *cut = true;
        }
        if (ok) {
            out.resize((size_t)want);
            size_t got = 0;
            while (got < out.size()) {
                DWORD n = 0;
                const DWORD ask = (DWORD)((out.size() - got) > (1u << 20) ? (1u << 20) : (out.size() - got));
                if (!ReadFile(h, out.data() + got, ask, &n, nullptr) || n == 0) break;
                got += n;
            }
            out.resize(got);
        }
    }
    CloseHandle(h);
    return ok;
}

bool write_whole(const std::wstring& path, const std::string& text) {
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD n = 0;
    const bool ok = WriteFile(h, text.data(), (DWORD)text.size(), &n, nullptr) != 0 && n == text.size();
    CloseHandle(h);
    return ok;
}

bool ends_with_nocase(const std::wstring& s, const wchar_t* tail) {
    const size_t n = wcslen(tail);
    return s.size() >= n && _wcsicmp(s.c_str() + (s.size() - n), tail) == 0;
}

// ---------------------------------------------------------------------------------------------
// A zip with stored (uncompressed) entries: enough for any unzip tool, and no library.
// ---------------------------------------------------------------------------------------------
uint32_t crc32_of(const char* data, size_t n) {
    static uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        ready = true;
    }
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) c = table[(c ^ (uint8_t)data[i]) & 0xFFu] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

class ZipWriter {
public:
    bool open(const std::wstring& path) {
        h_ = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        SYSTEMTIME st{};
        GetLocalTime(&st);
        dos_time_ = (uint16_t)((st.wHour << 11) | (st.wMinute << 5) | (st.wSecond / 2));
        dos_date_ = (uint16_t)(((st.wYear - 1980) << 9) | (st.wMonth << 5) | st.wDay);
        return h_ != INVALID_HANDLE_VALUE;
    }
    // `name` uses forward slashes and plain ASCII.
    bool add(const std::string& name, const std::string& data) {
        if (h_ == INVALID_HANDLE_VALUE || failed_ || data.size() > 0x7FFFFFFFu || name.size() > 0xFFFFu) return false;
        Entry e;
        e.name = name;
        e.crc = crc32_of(data.data(), data.size());
        e.size = (uint32_t)data.size();
        e.offset = pos_;
        std::string hdr;
        put32(hdr, 0x04034b50u); put16(hdr, 20); put16(hdr, 0); put16(hdr, 0);
        put16(hdr, dos_time_); put16(hdr, dos_date_);
        put32(hdr, e.crc); put32(hdr, e.size); put32(hdr, e.size);
        put16(hdr, (uint16_t)name.size()); put16(hdr, 0);
        hdr += name;
        if (!write(hdr) || !write(data)) return false;
        entries_.push_back(e);
        return true;
    }
    bool close() {
        if (h_ == INVALID_HANDLE_VALUE) return false;
        const uint32_t dir_at = pos_;
        std::string dir;
        for (const Entry& e : entries_) {
            put32(dir, 0x02014b50u); put16(dir, 20); put16(dir, 20); put16(dir, 0); put16(dir, 0);
            put16(dir, dos_time_); put16(dir, dos_date_);
            put32(dir, e.crc); put32(dir, e.size); put32(dir, e.size);
            put16(dir, (uint16_t)e.name.size()); put16(dir, 0); put16(dir, 0);
            put16(dir, 0); put16(dir, 0); put32(dir, 0); put32(dir, e.offset);
            dir += e.name;
        }
        const uint32_t dir_size = (uint32_t)dir.size();
        put32(dir, 0x06054b50u); put16(dir, 0); put16(dir, 0);
        put16(dir, (uint16_t)entries_.size()); put16(dir, (uint16_t)entries_.size());
        put32(dir, dir_size); put32(dir, dir_at); put16(dir, 0);
        const bool ok = write(dir);
        CloseHandle(h_);
        h_ = INVALID_HANDLE_VALUE;
        return ok && !failed_;
    }
    uint32_t bytes() const { return pos_; }
    size_t   count() const { return entries_.size(); }
    ~ZipWriter() { if (h_ != INVALID_HANDLE_VALUE) CloseHandle(h_); }

private:
    struct Entry { std::string name; uint32_t crc = 0, size = 0, offset = 0; };
    static void put16(std::string& s, uint16_t v) { s.push_back((char)(v & 0xFF)); s.push_back((char)(v >> 8)); }
    static void put32(std::string& s, uint32_t v) { put16(s, (uint16_t)(v & 0xFFFF)); put16(s, (uint16_t)(v >> 16)); }
    bool write(const std::string& s) {
        size_t done = 0;
        while (done < s.size()) {
            DWORD n = 0;
            const DWORD ask = (DWORD)((s.size() - done) > (1u << 20) ? (1u << 20) : (s.size() - done));
            if (!WriteFile(h_, s.data() + done, ask, &n, nullptr) || n == 0) { failed_ = true; return false; }
            done += n;
        }
        pos_ += (uint32_t)s.size();
        return true;
    }
    HANDLE   h_ = INVALID_HANDLE_VALUE;
    uint32_t pos_ = 0;
    uint16_t dos_time_ = 0, dos_date_ = 0;
    bool     failed_ = false;
    std::vector<Entry> entries_;
};

// ---------------------------------------------------------------------------------------------
// What the PC is. Registry and API reads only; nothing here starts another program.
// ---------------------------------------------------------------------------------------------
std::string reg_text(HKEY root, const wchar_t* key, const wchar_t* value) {
    wchar_t buf[512] = {};
    DWORD size = sizeof(buf) - sizeof(wchar_t), type = 0;
    if (RegGetValueW(root, key, value, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND, &type, buf, &size) != ERROR_SUCCESS) return {};
    return narrow(buf);
}

void describe_system(std::string& out) {
    static const wchar_t* k_nt = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
    DWORD ubr = 0, ubr_size = sizeof(ubr);
    RegGetValueW(HKEY_LOCAL_MACHINE, k_nt, L"UBR", RRF_RT_REG_DWORD, nullptr, &ubr, &ubr_size);
    appendf(out, "Windows: %s %s, build %s.%lu\r\n", reg_text(HKEY_LOCAL_MACHINE, k_nt, L"ProductName").c_str(),
            reg_text(HKEY_LOCAL_MACHINE, k_nt, L"DisplayVersion").c_str(),
            reg_text(HKEY_LOCAL_MACHINE, k_nt, L"CurrentBuild").c_str(), (unsigned long)ubr);
    appendf(out, "Processor: %s\r\n",
            reg_text(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString").c_str());
    MEMORYSTATUSEX mem{};
    mem.dwLength = sizeof(mem);
    if (GlobalMemoryStatusEx(&mem)) {
        appendf(out, "Memory: %.1f GB, %.1f GB free\r\n", mem.ullTotalPhys / 1073741824.0, mem.ullAvailPhys / 1073741824.0);
    }

    // Graphics cards and their driver versions. One line per card, however many outputs it has.
    std::vector<std::wstring> seen;
    for (DWORD i = 0; i < 16; ++i) {
        DISPLAY_DEVICEW dd{};
        dd.cb = sizeof(dd);
        if (!EnumDisplayDevicesW(nullptr, i, &dd, 0)) break;
        bool have = false;
        for (const std::wstring& s : seen) have = have || s == dd.DeviceString;
        if (have) continue;
        seen.push_back(dd.DeviceString);
        std::string driver, date;
        static const wchar_t k_machine[] = L"\\Registry\\Machine\\";
        if (_wcsnicmp(dd.DeviceKey, k_machine, wcslen(k_machine)) == 0) {
            const wchar_t* sub = dd.DeviceKey + wcslen(k_machine);
            driver = reg_text(HKEY_LOCAL_MACHINE, sub, L"DriverVersion");
            date   = reg_text(HKEY_LOCAL_MACHINE, sub, L"DriverDate");
        }
        appendf(out, "Graphics card: %s (driver %s, %s)\r\n", narrow(dd.DeviceString).c_str(),
                driver.empty() ? "?" : driver.c_str(), date.empty() ? "?" : date.c_str());
    }

    // OpenXR: the runtime Windows hands to every program, an override in the environment, and the
    // layers that load into every OpenXR program (a value of 0 is switched on).
    static const wchar_t* k_xr = L"SOFTWARE\\Khronos\\OpenXR\\1";
    appendf(out, "OpenXR active runtime: %s\r\n", reg_text(HKEY_LOCAL_MACHINE, k_xr, L"ActiveRuntime").c_str());
    wchar_t env[MAX_PATH * 2] = {};
    if (GetEnvironmentVariableW(L"XR_RUNTIME_JSON", env, (DWORD)(sizeof(env) / sizeof(env[0]))) != 0) {
        appendf(out, "XR_RUNTIME_JSON (overrides the active runtime): %s\r\n", narrow(env).c_str());
    }
    for (const HKEY root : { HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER }) {
        HKEY k = nullptr;
        if (RegOpenKeyExW(root, L"SOFTWARE\\Khronos\\OpenXR\\1\\ApiLayers\\Implicit", 0, KEY_READ, &k) != ERROR_SUCCESS) continue;
        for (DWORD i = 0; i < 64; ++i) {
            wchar_t name[1024] = {};
            DWORD name_len = (DWORD)(sizeof(name) / sizeof(name[0])), type = 0, data = 1, data_size = sizeof(data);
            const LSTATUS rc = RegEnumValueW(k, i, name, &name_len, nullptr, &type, (BYTE*)&data, &data_size);
            if (rc != ERROR_SUCCESS && rc != ERROR_MORE_DATA) break;   // more data: a value that is not a number; still listed
            appendf(out, "OpenXR layer (%s, %s): %s\r\n", root == HKEY_LOCAL_MACHINE ? "all users" : "this user",
                    (type == REG_DWORD && data == 0) ? "on" : "off", narrow(name).c_str());
        }
        RegCloseKey(k);
    }
}

// The game's exe and this plugin, by path, size and date: the store the game came from shows in its
// path, and a build is told apart by its size.
void describe_binaries(std::string& out) {
    wchar_t exe[MAX_PATH * 2] = {};
    GetModuleFileNameW(nullptr, exe, (DWORD)(sizeof(exe) / sizeof(exe[0])));
    FileInfo fi = file_info(exe);
    std::wstring low = exe;
    for (wchar_t& c : low) c = (wchar_t)towlower(c);
    const char* store = low.find(L"\\wingdk\\") != std::wstring::npos ? "Microsoft Store / Game Pass"
                      : low.find(L"\\win64\\")  != std::wstring::npos ? "Steam" : "unknown";
    appendf(out, "Game: %s (%llu bytes, %s) -- %s build\r\n", narrow(exe).c_str(), (unsigned long long)fi.size,
            time_text(fi.written).c_str(), store);

    HMODULE self = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCWSTR)&describe_binaries, &self) && self != nullptr) {
        wchar_t dll[MAX_PATH * 2] = {};
        GetModuleFileNameW(self, dll, (DWORD)(sizeof(dll) / sizeof(dll[0])));
        fi = file_info(dll);
        appendf(out, "Mod plugin: %s (%llu bytes, %s)%s\r\n", narrow(dll).c_str(), (unsigned long long)fi.size,
                time_text(fi.written).c_str(), HALO_VR_DEV ? " -- development build" : "");
    }
}

// Every module loaded into the game, with its size: overlays, capture tools and other injected
// software show up here and nowhere else.
std::string list_modules() {
    std::string out;
    HMODULE mods[1024];
    DWORD needed = 0;
    if (!K32EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &needed)) return "could not list modules\r\n";
    const DWORD n = needed / sizeof(HMODULE) < 1024 ? needed / sizeof(HMODULE) : 1024;
    for (DWORD i = 0; i < n; ++i) {
        wchar_t path[MAX_PATH * 2] = {};
        if (K32GetModuleFileNameExW(GetCurrentProcess(), mods[i], path, (DWORD)(sizeof(path) / sizeof(path[0]))) == 0) continue;
        const FileInfo fi = file_info(path);
        appendf(out, "%10llu  %s  %s\r\n", (unsigned long long)fi.size, time_text(fi.written).c_str(), narrow(path).c_str());
    }
    return out;
}

// ---------------------------------------------------------------------------------------------
// The report
// ---------------------------------------------------------------------------------------------
struct Job {
    std::wstring profile;       // the profile folder, no trailing slash
    std::string  uevr_state;    // what only the game thread can ask UEVR
    bool         with_dump = false;
};

void write_status(const std::wstring& profile, const std::string& text) {
    write_whole(profile + L"\\data\\halo_vr_report_status.txt", text);
}

void add_text_file(ZipWriter& zip, const Redactor& red, std::string& notes, const std::wstring& path,
                   const std::string& name, size_t limit, bool tail) {
    const FileInfo fi = file_info(path);
    if (!fi.exists) return;
    if (!tail && fi.size > limit) {
        appendf(notes, "  %s: left out (%llu bytes)\r\n", name.c_str(), (unsigned long long)fi.size);
        return;
    }
    std::string data;
    bool cut = false;
    if (!read_tail(path, limit, data, &cut)) {
        appendf(notes, "  %s: could not be read\r\n", name.c_str());
        return;
    }
    red.clean(data);
    if (zip.add(name, data)) {
        appendf(notes, "  %s: %llu bytes, written %s%s\r\n", name.c_str(), (unsigned long long)fi.size,
                time_text(fi.written).c_str(), cut ? " (newest part only)" : "");
    }
}

// The settings files in one folder: small text files by extension. `skip` names are the shipped
// reference texts, which every player has unchanged.
void add_folder(ZipWriter& zip, const Redactor& red, std::string& notes, const std::wstring& dir,
                const std::string& prefix, const wchar_t* const* skip, size_t skip_count) {
    WIN32_FIND_DATAW fd{};
    const HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
        const std::wstring name = fd.cFileName;
        if (!(ends_with_nocase(name, L".cfg") || ends_with_nocase(name, L".txt") || ends_with_nocase(name, L".json") ||
              ends_with_nocase(name, L".ini"))) continue;
        bool skipped = false;
        for (size_t i = 0; i < skip_count; ++i) skipped = skipped || _wcsicmp(name.c_str(), skip[i]) == 0;
        if (skipped) continue;
        // A name outside plain ASCII would need the zip's UTF-8 flag; the profile has none.
        bool ascii = true;
        for (const wchar_t c : name) ascii = ascii && c >= 32 && c < 127;
        if (!ascii) continue;
        add_text_file(zip, red, notes, dir + L"\\" + name, prefix + narrow(name), k_small_file, false);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

// The game's own settings (graphics, controls): <LocalAppData>\Meteorite\Saved\Config\<id>\*GameUserSettings.ini.
// The folder between is an account id, so only the file name goes into the report.
void add_game_settings(ZipWriter& zip, const Redactor& red, std::string& notes) {
    wchar_t local[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH) == 0) return;
    const std::wstring base = std::wstring(local) + L"\\Meteorite\\Saved\\Config";
    WIN32_FIND_DATAW dir{};
    const HANDLE h = FindFirstFileW((base + L"\\*").c_str(), &dir);
    if (h == INVALID_HANDLE_VALUE) return;
    std::vector<std::wstring> done;
    do {
        if ((dir.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 || dir.cFileName[0] == L'.') continue;
        const std::wstring sub = base + L"\\" + dir.cFileName;
        WIN32_FIND_DATAW fd{};
        const HANDLE f = FindFirstFileW((sub + L"\\*GameUserSettings.ini").c_str(), &fd);
        if (f == INVALID_HANDLE_VALUE) continue;
        do {
            bool have = false;
            for (const std::wstring& d : done) have = have || _wcsicmp(d.c_str(), fd.cFileName) == 0;
            if (have) continue;   // a second account's copy: the first found is enough to read the settings
            done.push_back(fd.cFileName);
            add_text_file(zip, red, notes, sub + L"\\" + fd.cFileName, "game/" + narrow(fd.cFileName), 256u * 1024, false);
        } while (FindNextFileW(f, &fd));
        FindClose(f);
    } while (FindNextFileW(h, &dir));
    FindClose(h);
}

void worker(Job job) {
    const Redactor red;
    const std::wstring& p = job.profile;
    std::string status;

    SYSTEMTIME now{};
    GetLocalTime(&now);
    wchar_t file[64];
    swprintf(file, 64, L"HaloVR-report-%04u%02u%02u-%02u%02u%02u.zip", now.wYear, now.wMonth, now.wDay, now.wHour,
             now.wMinute, now.wSecond);
    const std::wstring dir = p + L"\\reports";
    CreateDirectoryW(dir.c_str(), nullptr);
    const std::wstring zip_path = dir + L"\\" + file;

    ZipWriter zip;
    if (!zip.open(zip_path)) {
        write_status(p, "state=failed\nwhy=could not create the file in the reports folder\n");
        API::get()->log_info("[Halo-CampE-UEVR] REPORT: could not create the report file (error %lu)", GetLastError());
        g_busy.store(false, std::memory_order_release);
        return;
    }

    // The description first: it is the part a person reads.
    std::string description;
    read_tail(p + L"\\data\\halo_vr_report_text.txt", 64u * 1024, description, nullptr);
    red.clean(description);

    std::string notes;
    static const wchar_t* const k_skip[] = { L"halo_vr_user_reference.txt", L"halo_vr_vehicle_mesh_reference.txt",
                                             L"log.txt", L"log.prev.txt" };
    add_text_file(zip, red, notes, p + L"\\log.txt", "log.txt", k_log_tail, true);
    add_text_file(zip, red, notes, p + L"\\log.prev.txt", "log.prev.txt", k_prev_log_tail, true);
    add_text_file(zip, red, notes, p + L"\\apilayer\\halo_vr_layer.log", "apilayer/halo_vr_layer.log", k_layer_tail, true);
    add_folder(zip, red, notes, p, "", k_skip, sizeof(k_skip) / sizeof(k_skip[0]));
    static const wchar_t* const k_skip_data[] = { L"halo_vr_user_reference.txt", L"halo_vr_report_text.txt",
                                                  L"halo_vr_report_status.txt", L"halo_vr_menu_set.txt" };
    add_folder(zip, red, notes, p + L"\\data", "data/", k_skip_data, sizeof(k_skip_data) / sizeof(k_skip_data[0]));
    add_game_settings(zip, red, notes);

    const FileInfo dump = file_info(p + L"\\crash.dmp");
    bool dump_in = false;
    if (dump.exists && job.with_dump && dump.size <= k_dump_max) {
        std::string data;
        if (read_tail(p + L"\\crash.dmp", k_dump_max, data, nullptr) && zip.add("crash.dmp", data)) {
            dump_in = true;
            appendf(notes, "  crash.dmp: %llu bytes, written %s (a memory snapshot: not cleaned of names)\r\n",
                    (unsigned long long)dump.size, time_text(dump.written).c_str());
        }
    } else if (dump.exists) {
        appendf(notes, "  crash.dmp: NOT included%s (%llu bytes, written %s)\r\n",
                (job.with_dump && dump.size > k_dump_max) ? ", too large" : "", (unsigned long long)dump.size,
                time_text(dump.written).c_str());
    }

    std::string modules = list_modules();
    red.clean(modules);
    zip.add("modules.txt", modules);

    std::string report;
    appendf(report, "Halo: Campaign Evolved VR -- problem report\r\n");
    appendf(report, "Made %04u-%02u-%02u %02u:%02u:%02u local time\r\n\r\n", now.wYear, now.wMonth, now.wDay, now.wHour,
            now.wMinute, now.wSecond);
    report += "WHAT THE PLAYER WROTE\r\n---------------------\r\n";
    report += description.empty() ? "(nothing)\r\n" : description;
    report += "\r\n\r\nTHE GAME AND THE MOD\r\n--------------------\r\n";
    std::string facts;
    describe_binaries(facts);
    facts += job.uevr_state;
    facts += "\r\nTHE PC\r\n------\r\n";
    describe_system(facts);
    red.clean(facts);
    report += facts;
    report += "\r\nFILES IN THIS REPORT\r\n--------------------\r\n";
    report += "The Windows user folder is written as %USERPROFILE% in every text file.\r\n";
    report += notes;
    report += "  modules.txt: every module loaded into the game\r\n";
    zip.add("report.txt", report);

    const size_t count = zip.count();
    const uint32_t bytes_before_dir = zip.bytes();
    if (!zip.close()) {
        DeleteFileW(zip_path.c_str());
        write_status(p, "state=failed\nwhy=could not finish writing the file (disk full?)\n");
        API::get()->log_info("[Halo-CampE-UEVR] REPORT: writing the report file failed");
    } else {
        const FileInfo made = file_info(zip_path);
        // `shown` is the same place written from %APPDATA%, for the menu to display: it works in a file
        // dialog and does not put the Windows user name on screen.
        std::wstring shown = zip_path;
        wchar_t appdata[MAX_PATH] = {};
        const DWORD an = GetEnvironmentVariableW(L"APPDATA", appdata, MAX_PATH);
        if (an > 0 && an < MAX_PATH && _wcsnicmp(shown.c_str(), appdata, an) == 0) shown = L"%APPDATA%" + shown.substr(an);
        appendf(status, "state=done\nfile=%s\npath=%s\nshown=%s\nsize=%llu\nfiles=%u\ndump=%d\n", narrow(file).c_str(),
                narrow(zip_path).c_str(), narrow(shown).c_str(),
                (unsigned long long)(made.exists ? made.size : bytes_before_dir), (unsigned)count,
                dump_in ? 1 : 0);
        write_status(p, status);
        API::get()->log_info("[Halo-CampE-UEVR] REPORT: wrote %s (%u files, %llu bytes) in the profile's reports folder",
                             narrow(file).c_str(), (unsigned)count, (unsigned long long)made.size);
    }
    g_busy.store(false, std::memory_order_release);
}

// What UEVR must be asked on the game thread. A value this UEVR does not have reads as empty.
std::string uevr_state() {
    std::string out;
    auto* p = API::get()->param();
    if (p == nullptr || p->vr == nullptr) return out;
    const char* release = halo::shown_version();
    appendf(out, "Mod release: %s\r\n", (release != nullptr && release[0] != 0) ? release : "not a release build");
    appendf(out, "VR runtime: %s, headset %s, controllers %s\r\n",
            p->vr->is_openxr() ? "OpenXR" : p->vr->is_openvr() ? "OpenVR" : "none",
            p->vr->is_hmd_active() ? "active" : "not active", p->vr->is_using_controllers() ? "in use" : "not in use");
    if (p->vr->get_mod_value != nullptr) {
        appendf(out, "UEVR world scale = %.3f\r\n", uevr_world_scale());
        static const char* const k_keys[] = { "VR_RenderingMethod", "VR_SyncedSequentialMethod",
                                              "VR_NativeStereoFix", "VR_GhostingFix", "OpenXR_ResolutionScale",
                                              "VR_AimMethod", "VR_DecoupledPitch", "UI_FollowView", "UI_Distance",
                                              "VR_2DScreenMode", "FrameworkConfig_AdvancedMode" };
        for (const char* key : k_keys) {
            char v[64] = {};
            p->vr->get_mod_value(key, v, sizeof(v));
            if (v[0] != 0) appendf(out, "UEVR %s = %s\r\n", key, v);
        }
    }
    return out;
}

std::wstring profile_dir(const char* user_cfg_path) {
    std::wstring w = widen(user_cfg_path);
    const size_t slash = w.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return {};
    w.resize(slash);
    return w;
}

} // namespace

bool report_menu_command(const std::string& line, const char* user_cfg_path) {
    if (line.rfind("report:", 0) != 0) return false;
    const std::wstring profile = profile_dir(user_cfg_path);
    if (profile.empty()) return true;

    if (line == "report:open") {
        const std::wstring dir = profile + L"\\reports";
        CreateDirectoryW(dir.c_str(), nullptr);
        support_open_folder(dir);
        return true;
    }
    if (line != "report:create" && line != "report:create:dump") {
        API::get()->log_info("[Halo-CampE-UEVR] REPORT: refused unknown command '%s'", line.c_str());
        return true;
    }
    // One at a time, and not in a burst: a command file left behind must not fill the folder.
    const uint64_t now = GetTickCount64();
    if (now - g_last_ms.load(std::memory_order_relaxed) < k_min_gap_ms) return true;
    bool expected = false;
    if (!g_busy.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) return true;
    g_last_ms.store(now, std::memory_order_relaxed);

    Job job;
    job.profile    = profile;
    job.uevr_state = uevr_state();
    job.with_dump  = (line == "report:create:dump");
    write_status(profile, "state=busy\n");
    std::thread(worker, std::move(job)).detach();
    return true;
}
