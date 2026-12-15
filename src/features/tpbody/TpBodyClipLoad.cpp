// The walk clips from the player's own installed game.
//
// WHY THE FILES AND NOT THE RUNNING GAME: the game keeps its animation graph in memory too, but behind its own tag
// tables, whose layout differs per build and store. On disk the same graph sits in an Unreal container whose format is
// Unreal's, under an id made from the asset's name, as a tag file that describes itself. A patch or another store moves
// it about without changing how it is found.
//
// The container is compressed with Oodle, which this mod may not carry. The game has it built in, so the game's own
// decompressor is called, found by its code. It is a pure function over buffers given to it: everything it needs, its
// work memory included, is passed in.
#include "TpBodyClipLoad.hpp"

#include "addrcascade/AddressCascade.hpp"

#include <Windows.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>

namespace halo::tpbody {
namespace {

// ------------------------------------------------------------------ the decompressor

// OodleLZ_Decompress as Oodle 2.9 declares it (oodle2.h).
using DecompressFn = intptr_t(__cdecl*)(const void* comp, intptr_t comp_len, void* raw, intptr_t raw_len, int fuzz_safe, int check_crc,
                              int verbosity, void* window, intptr_t window_size, void* callback, void* callback_data,
                              void* memory, intptr_t memory_size, int thread_phase);

// ADDR-HYGIENE: resolved -- found by its code in the game's exe, never by address; more than one match or none refuses.
// The bytes are its entry: the saved registers, the frame, and the fetches of arguments 9, 11, 12, 13 and 14 from their
// places on the stack, so a match also means the argument list is the one declared above. Guarded again at use: the
// first block it unpacks must come out at full length and start as a tag file.
constexpr unsigned char kDecompressSig[] = {
    0x3E,0x40,0x55, 0x53, 0x56, 0x57, 0x41,0x54, 0x41,0x55, 0x41,0x56, 0x41,0x57, 0x48,0x81,0xEC,0xF8,0x00,0x00,0x00,
    0x48,0x8D,0x6C,0x24,0x60, 0x48,0xC7,0x45,0x40,0xFE,0xFF,0xFF,0xFF, 0x48,0x8B,0x05,0,0,0,0, 0x48,0x33,0xC5,
    0x48,0x89,0x85,0x80,0x00,0x00,0x00, 0x4C,0x89,0x4D,0x10, 0x4D,0x8B,0xF0, 0x4C,0x89,0x45,0x30, 0x48,0x89,0x55,0x08,
    0x48,0x89,0x4D,0x00, 0x4C,0x8B,0xAD,0x18,0x01,0x00,0x00, 0x4C,0x89,0x6D,0x20, 0x48,0x8B,0x85,0x28,0x01,0x00,0x00,
    0x48,0x89,0x45,0x28, 0x48,0x8B,0x85,0x30,0x01,0x00,0x00, 0x48,0x89,0x45,0x38, 0x48,0x8B,0x85,0x38,0x01,0x00,0x00,
    0x48,0x89,0x45,0x48, 0x4C,0x8B,0xA5,0x40,0x01,0x00,0x00 };
constexpr char kDecompressMask[] =
    "xxx" "x" "x" "x" "xx" "xx" "xx" "xx" "xxxxxxx"
    "xxxxx" "xxxxxxxx" "xxx????" "xxx"
    "xxxxxxx" "xxxx" "xxx" "xxxx" "xxxx"
    "xxxx" "xxxxxxx" "xxxx" "xxxxxxx"
    "xxxx" "xxxxxxx" "xxxx" "xxxxxxx"
    "xxxx" "xxxxxxx";
static_assert(sizeof(kDecompressSig) == sizeof(kDecompressMask) - 1, "signature and mask must pair up");

constexpr uint32_t kBlock = 65536;              // a container block, unpacked
constexpr intptr_t kWorkMemory = 2 * 1024 * 1024;   // more than Oodle asks for any block of this size

// The call into the game's code. A fault in it means it is not the function it looks like.
intptr_t decompress_guarded(DecompressFn fn, const void* comp, intptr_t comp_len, void* raw, intptr_t raw_len, void* memory) {
    __try {
        // fuzz-safe, no checksum, silent, no window, no callback, our memory, on this thread alone
        return fn(comp, comp_len, raw, raw_len, 1, 0, 0, nullptr, 0, nullptr, nullptr, memory, kWorkMemory, 3);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

// ------------------------------------------------------------------ the container (.utoc / .ucas)

struct File {
    HANDLE h = INVALID_HANDLE_VALUE;
    uint64_t size = 0;
    File() = default;
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    ~File() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    bool open(const std::wstring& path) {
        h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        LARGE_INTEGER n{};
        if (h == INVALID_HANDLE_VALUE || !GetFileSizeEx(h, &n)) return false;
        size = (uint64_t)n.QuadPart;
        return true;
    }
    bool read(uint64_t off, uint32_t len, void* dst) const {
        if (off > size || len > size - off) return false;
        OVERLAPPED o{};
        o.Offset = (DWORD)off; o.OffsetHigh = (DWORD)(off >> 32);
        DWORD got = 0;
        return ReadFile(h, dst, len, &got, &o) && got == len;
    }
};

// The animation graph's bulk data: the 64-bit hash of its package name
// (/Game/Tags/objects/characters/Spartans/spartans-model_animation_graph), index 0, type 2 (bulk data).
constexpr uint8_t kGraphId[12] = {0x13, 0xED, 0x80, 0xD3, 0xD5, 0x31, 0xCB, 0x9C, 0x00, 0x00, 0x00, 0x02};

struct TocHead {   // the fields read, at their places in Unreal's FIoStoreTocHeader (144 bytes)
    uint32_t entries = 0, blocks = 0, methods = 0, method_len = 0, partitions = 0, seeds = 0, unhashed = 0;
    uint8_t flags = 0;
    uint64_t partition_size = 0;
};
bool toc_head(const File& f, TocHead* t) {
    uint8_t h[144];
    if (!f.read(0, sizeof(h), h) || std::memcmp(h, "-==--==--==--==-", 16) != 0) return false;
    using graph::at;
    // Version 8 (chunk offsets, perfect hash and its overflow list) and the two before it lie the same way.
    if (h[16] < 6 || h[16] > 8 || at<uint32_t>(h + 20) != sizeof(h) || at<uint32_t>(h + 32) != 12 || at<uint32_t>(h + 44) != kBlock) return false;
    t->entries = at<uint32_t>(h + 24); t->blocks = at<uint32_t>(h + 28);
    t->methods = at<uint32_t>(h + 36); t->method_len = at<uint32_t>(h + 40);
    t->partitions = at<uint32_t>(h + 52); t->flags = h[80];
    t->seeds = at<uint32_t>(h + 84); t->partition_size = at<uint64_t>(h + 88);
    t->unhashed = h[16] >= 8 ? at<uint32_t>(h + 96) : 0;
    const uint64_t need = 144 + (uint64_t)t->entries * 22 + (uint64_t)t->seeds * 4 + (uint64_t)t->unhashed * 4 + (uint64_t)t->blocks * 12
                        + (uint64_t)t->methods * t->method_len;
    return t->entries > 0 && t->methods < 16 && t->method_len <= 64 && need <= f.size;
}

// Where the game mounts a container: a later one's copy of an asset wins. A name ending _P is a patch, _<n>_P the n-th.
int mount_order(const std::wstring& stem) {
    const size_t n = stem.size();
    if (n < 2 || (stem[n - 1] != L'P' && stem[n - 1] != L'p') || stem[n - 2] != L'_') return 0;
    int v = 0; size_t i = n - 2; int digits = 0;
    for (int unit = 1; i > 0 && stem[i - 1] >= L'0' && stem[i - 1] <= L'9' && digits < 6; --i, ++digits, unit *= 10) v += unit * (stem[i - 1] - L'0');
    return digits > 0 && i > 0 && stem[i - 1] == L'_' ? (v + 1) * 100 : 100;
}

struct Found { std::wstring stem; uint32_t entry = 0; int order = -1; };

bool find_graph(const std::wstring& dir, Found* best, int* seen) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*.utoc").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    std::vector<uint8_t> ids(12 * 8192);
    do {
        const std::wstring name = fd.cFileName;
        if (name.size() < 6) continue;
        const std::wstring stem = name.substr(0, name.size() - 5);
        File f; TocHead t;
        if (!f.open(dir + L"\\" + name) || !toc_head(f, &t)) continue;
        ++*seen;
        const int order = mount_order(stem);
        if (order <= best->order) continue;
        for (uint32_t i = 0; i < t.entries; i += 8192) {
            const uint32_t n = t.entries - i < 8192 ? t.entries - i : 8192;
            if (!f.read(144 + (uint64_t)i * 12, n * 12, ids.data())) break;
            uint32_t k = 0;
            while (k < n && std::memcmp(&ids[k * 12], kGraphId, 12) != 0) ++k;
            if (k < n) { best->stem = stem; best->entry = i + k; best->order = order; break; }
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return best->order >= 0;
}

// The graph as one flat file: blocks are unpacked as they are asked for, and the last few kept.
struct GraphFile {
    static constexpr int kKeep = 32;
    File ucas;
    std::vector<uint8_t> blocks;        // the graph's own block entries, 12 bytes each
    std::vector<uint8_t> oodle;         // per method number: 1 = Oodle
    uint64_t size = 0;
    uint64_t partition_size = 0;
    DecompressFn decompress = nullptr;
    std::vector<uint8_t> packed, memory;
    struct Kept { int64_t block = -1; uint64_t used = 0; std::vector<uint8_t> raw; } kept[kKeep];
    uint64_t clock = 0;
    std::string why;

    bool fail(const char* w) { if (why.empty()) why = w; return false; }

    bool open(const std::wstring& dir, const Found& at_, void* module) {
        using graph::at;
        File f; TocHead t;
        if (!f.open(dir + L"\\" + at_.stem + L".utoc") || !toc_head(f, &t)) return fail("the container's index could not be read");
        if ((t.flags & 2) != 0) return fail("the container is encrypted");
        uint8_t ol[10];
        const uint64_t ids = 144, offs = ids + (uint64_t)t.entries * 12, ents = offs + (uint64_t)t.entries * 10 + ((uint64_t)t.seeds + t.unhashed) * 4;
        if (!f.read(offs + (uint64_t)at_.entry * 10, 10, ol)) return fail("the container's index could not be read");
        uint64_t off = 0, len = 0;
        for (int i = 0; i < 5; ++i) { off = (off << 8) | ol[i]; len = (len << 8) | ol[5 + i]; }
        const uint64_t first = off / kBlock, n = (len + kBlock - 1) / kBlock;
        if (off % kBlock != 0 || len < 4096 || len > (1ull << 30) || first + n > t.blocks) return fail("the graph's place in the container is out of range");
        size = len;
        blocks.resize((size_t)n * 12);
        if (!f.read(ents + first * 12, (uint32_t)blocks.size(), blocks.data())) return fail("the container's index could not be read");
        std::vector<char> names((size_t)t.methods * t.method_len + 1);
        if (t.methods > 0 && !f.read(ents + (uint64_t)t.blocks * 12, t.methods * t.method_len, names.data())) return fail("the container's index could not be read");
        oodle.assign((size_t)t.methods + 1, 0);
        for (uint32_t i = 0; i < t.methods; ++i) oodle[i + 1] = t.method_len >= 6 && _strnicmp(&names[(size_t)i * t.method_len], "Oodle", 6) == 0 ? 1 : 0;
        // A container split in parts is not read past its first: the graph's blocks would be in another file.
        partition_size = t.partitions > 1 ? t.partition_size : UINT64_MAX;
        if (!ucas.open(dir + L"\\" + at_.stem + L".ucas")) return fail("the container's data could not be opened");

        const addrcascade::ScanResult hit = addrcascade::scan_signature(module, {kDecompressSig, kDecompressMask, sizeof(kDecompressSig)});
        if (!hit.unique()) return fail(hit.matches == 0 ? "this build's decompressor was not recognised" : "more than one place looks like the decompressor");
        decompress = reinterpret_cast<DecompressFn>(hit.address);
        memory.resize((size_t)kWorkMemory);
        return true;
    }

    const uint8_t* block(uint64_t i) {
        Kept* k = &kept[0];
        for (auto& e : kept) {
            if (e.block == (int64_t)i) { e.used = ++clock; return e.raw.data(); }
            if (e.used < k->used) k = &e;
        }
        const uint8_t* e = &blocks[(size_t)i * 12];
        uint64_t off = 0;
        for (int b = 4; b >= 0; --b) off = (off << 8) | e[b];
        const uint32_t comp = e[5] | (uint32_t)e[6] << 8 | (uint32_t)e[7] << 16, raw = e[8] | (uint32_t)e[9] << 8 | (uint32_t)e[10] << 16;
        const uint8_t method = e[11];
        const uint64_t left = size - i * kBlock;
        if (raw != (left < kBlock ? (uint32_t)left : kBlock) || comp == 0 || comp > 2 * kBlock || method >= oodle.size()) { fail("a block's entry is out of range"); return nullptr; }
        if (off >= partition_size) { fail("the graph is in a later part of the container"); return nullptr; }
        k->block = -1;
        k->raw.resize(kBlock);
        if (method == 0) {
            if (comp != raw || !ucas.read(off, raw, k->raw.data())) { fail("a block could not be read"); return nullptr; }
        } else {
            if (oodle[method] == 0) { fail("a block is packed another way"); return nullptr; }
            packed.resize(2 * kBlock + 64);
            if (!ucas.read(off, comp, packed.data())) { fail("a block could not be read"); return nullptr; }
            if (decompress_guarded(decompress, packed.data(), comp, k->raw.data(), raw, memory.data()) != (intptr_t)raw) { fail("a block could not be unpacked"); return nullptr; }
        }
        k->block = (int64_t)i; k->used = ++clock;
        return k->raw.data();
    }

    bool read(uint64_t off, uint32_t len, void* dst) {
        if (off > size || len > size - off) return false;
        auto* d = static_cast<uint8_t*>(dst);
        while (len > 0) {
            const uint32_t in = (uint32_t)(off % kBlock), n = len < kBlock - in ? len : kBlock - in;
            const uint8_t* b = block(off / kBlock);
            if (b == nullptr) return false;
            std::memcpy(d, b + in, n);
            d += n; off += n; len -= n;
        }
        return true;
    }
};

// <game>\Meteorite\Binaries\<store>\<exe> -> <game>\Meteorite\Content\Paks. The same in both stores' installs.
std::wstring paks_beside(void* module) {
    std::vector<wchar_t> p(32768);
    const DWORD n = GetModuleFileNameW(static_cast<HMODULE>(module), p.data(), (DWORD)p.size());
    if (n == 0 || n >= p.size()) return {};
    std::wstring s(p.data(), n);
    for (int up = 0; up < 3; ++up) {
        const size_t cut = s.find_last_of(L"\\/");
        if (cut == std::wstring::npos) return {};
        s.resize(cut);
    }
    return s + L"\\Content\\Paks";
}

struct Job { std::atomic<int> state{0}; ClipSet set; std::string note; };   // 0 not started, 1 working, 2 done, 3 refused, 4 taken
Job g_job;

void job_run() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    const ULONGLONG t0 = GetTickCount64();
    bool ok = false;
    std::string why;
    try {
        void* exe = GetModuleHandleW(nullptr);
        ok = clips_from_install(paks_beside(exe), exe, kLegClips, (int)(sizeof(kLegClips) / sizeof(kLegClips[0])), &g_job.set, &why);
    } catch (const std::exception&) { why = "out of memory"; ok = false; }
    if (!ok) g_job.set = ClipSet{};
    char ms[32];
    std::snprintf(ms, sizeof(ms), "%llu ms", GetTickCount64() - t0);
    g_job.note = ok ? std::string(ms) : why + " (" + ms + ")";
    g_job.state.store(ok ? 2 : 3, std::memory_order_release);
}

}  // namespace

bool clips_from_install(const std::wstring& paks_dir, void* game_module, const ClipWant* want, int n_want, ClipSet* cs, std::string* why) {
    Found f; int seen = 0;
    if (paks_dir.empty() || !find_graph(paks_dir, &f, &seen)) {
        *why = seen == 0 ? "no readable containers beside the game" : "the animation graph is not in the game's containers";
        return false;
    }
    auto g = std::make_unique<GraphFile>();
    if (!g->open(paks_dir, f, game_module)) { *why = g->why; return false; }
    const GraphRead read = [&g](uint64_t off, uint32_t len, void* dst) { return g->read(off, len, dst); };
    if (clips_from_graph(read, g->size, want, n_want, cs, why)) return true;
    if (!g->why.empty()) *why += " (" + g->why + ")";
    return false;
}

void clips_load_start() {
    int idle = 0;
    if (g_job.state.load(std::memory_order_relaxed) != 0 || !g_job.state.compare_exchange_strong(idle, 1)) return;
    try { std::thread(job_run).detach(); }
    catch (const std::exception&) { g_job.note = "no thread to read with"; g_job.state.store(3, std::memory_order_release); }
}

int clips_load_take(ClipSet* cs, std::string* note) {
    const int st = g_job.state.load(std::memory_order_acquire);
    if (st < 2 || st > 3) return 0;
    *note = g_job.note;
    g_job.state.store(4, std::memory_order_relaxed);
    if (st == 3) return -1;
    *cs = std::move(g_job.set);
    return 1;
}

}  // namespace halo::tpbody
