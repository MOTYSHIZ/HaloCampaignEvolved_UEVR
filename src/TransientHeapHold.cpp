// TransientHeapHold -- see the header for why and how.

#include "TransientHeapHold.hpp"
#include "addrcascade/AddressCascade.hpp"

#include "uevr/API.hpp"

#include <Windows.h>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>

using uevr::API;

namespace halo {
namespace {

// The heap cache's settings block (FRHITransientHeapCache::FInitializer) starts right after the vtable
// pointer, at 0x08 with MinimumFirstHeapSize (not used, not checked); the fields below follow it.
// ADDR-HYGIENE: guarded -- struct offsets inside the live heap cache, written through only after the
// object's vtable pointer equals the vtable resolved at runtime AND every field below holds a value of
// the right shape (cache_looks_right). A layout change fails that check and nothing is written.
constexpr uintptr_t kMinHeapSizeOFF  = 0x10;   // uint64 MinimumHeapSize (a power of two, 128 MB stock)
constexpr uintptr_t kAlignmentOFF    = 0x18;   // uint32 HeapAlignment (64 KB stock)
constexpr uintptr_t kLatencyOFF      = 0x1C;   // uint32 GarbageCollectLatency (16 stock)
constexpr uintptr_t kTexCacheOFF     = 0x20;   // uint32 TextureCacheSize
// ADDR-HYGIENE: guarded -- as above (cache_looks_right checks these two as well).
constexpr uintptr_t kBufCacheOFF     = 0x24;   // uint32 BufferCacheSize
constexpr uintptr_t kFlagsOFF        = 0x28;   // two bools
constexpr size_t    kCacheBytes      = 0x2A;

// Garbage-collect cycles (frames) an unused heap survives while one view is rendered: hours at any rate.
constexpr uint32_t kHoldLatency = 1000000;
// After two views resume, the engine's own value comes back this much later. The heap is in use again by
// then, so restoring it frees nothing that is needed.
constexpr ULONGLONG kTailMs = 2000;

const wchar_t kHeapName[] = L"TransientResourceAllocator Backing Heap";

enum class State { idle, resolving, hooked, ready, failed };
std::atomic<State> g_state{State::idle};

void**             g_slot = nullptr;          // the GarbageCollect vtable slot
void*              g_vtable = nullptr;        // the vtable it belongs to
void*              g_orig_gc = nullptr;      // what the slot held before the swap
std::atomic<bool>  g_slot_swapped{false};
std::atomic<bool>  g_shutdown{false};
void* volatile*    g_seen_cell = nullptr;     // written by the stub on every call while swapped
uint8_t*           g_cache = nullptr;         // set by the game thread once the object passed its check
uint32_t           g_stock_latency = 0;
ULONGLONG          g_hooked_at = 0;

void log(const char* fmt, ...) {
    char buf[512];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    API::get()->log_info("[Halo-CampE-UEVR] TRANSIENT HEAP HOLD: %s", buf);
}

bool is_function_start(uintptr_t p) {
    DWORD64 base = 0;
    PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(p, &base, nullptr);
    return rf != nullptr && base + rf->BeginAddress == p;
}

// The primary function an address belongs to: chained unwind entries (a function split into chunks by the
// optimiser) point back at it.
uintptr_t primary_function(uintptr_t pc) {
    DWORD64 base = 0;
    PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(pc, &base, nullptr);
    if (rf == nullptr) return 0;
    for (int guard = 0; guard < 16; ++guard) {
        const uint8_t* info = (const uint8_t*)(base + (rf->UnwindData & ~1u));
        if (addrcascade::readable_bytes(info, 4) < 4) return 0;
        const uint8_t flags = info[0] >> 3;
        if ((flags & UNW_FLAG_CHAININFO) == 0) return base + rf->BeginAddress;
        const uint8_t count = info[2];
        rf = (PRUNTIME_FUNCTION)(info + 4 + ((count + 1u) & ~1u) * 2);
        if (addrcascade::readable_bytes(rf, sizeof(*rf)) < sizeof(*rf)) return 0;
    }
    return 0;
}

// Every non-executable, initialised section of the module, in turn.
template <typename Fn>
void for_each_data_section(HMODULE mod, Fn&& fn) {
    auto* dos = (IMAGE_DOS_HEADER*)mod;
    auto* nt = (IMAGE_NT_HEADERS64*)((uint8_t*)mod + dos->e_lfanew);
    const auto* sec = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        if (sec[i].Characteristics & IMAGE_SCN_MEM_EXECUTE) continue;
        if ((sec[i].Characteristics & IMAGE_SCN_CNT_INITIALIZED_DATA) == 0) continue;
        uint8_t* begin = (uint8_t*)mod + sec[i].VirtualAddress;
        const size_t size = sec[i].Misc.VirtualSize;
        if (addrcascade::readable_bytes(begin, size) < size) continue;
        fn(begin, size);
    }
}

// The one place in the module's data holding the wide string (with its terminator), or 0.
uintptr_t find_wide_string(HMODULE mod, const wchar_t* s) {
    const size_t bytes = (wcslen(s) + 1) * sizeof(wchar_t);
    uintptr_t found = 0;
    int hits = 0;
    for_each_data_section(mod, [&](uint8_t* begin, size_t size) {
        for (size_t j = 0; j + bytes <= size; j += 2) {
            if (begin[j] != (uint8_t)s[0] || std::memcmp(begin + j, s, bytes) != 0) continue;
            ++hits;
            found = (uintptr_t)(begin + j);
        }
    });
    return hits == 1 ? found : 0;
}

// The one 8-byte-aligned slot in the module's data holding `value`, or 0.
void** find_pointer_slot(HMODULE mod, uintptr_t value) {
    void** found = nullptr;
    int hits = 0;
    for_each_data_section(mod, [&](uint8_t* begin, size_t size) {
        const uintptr_t first = ((uintptr_t)begin + 7) & ~(uintptr_t)7;
        for (uintptr_t p = first; p + 8 <= (uintptr_t)begin + size; p += 8) {
            if (*(const uintptr_t*)p != value) continue;
            ++hits;
            found = (void**)p;
        }
    });
    return hits == 1 ? found : nullptr;
}

// The one FUNCTION whose code loads `target` with a RIP-relative LEA or MOV (REX.W 8D/8B, mod 00 r/m 101),
// or 0. Narrower than addrcascade::scan_reference, which tests a displacement at every byte offset and so,
// across this game's ~170 MB of code, finds coincidental matches and refuses as ambiguous (measured
// 2026-12-01). Several instructions in the same function count as one answer.
uintptr_t find_referencing_function(HMODULE mod, uintptr_t target) {
    auto* dos = (IMAGE_DOS_HEADER*)mod;
    auto* nt = (IMAGE_NT_HEADERS64*)((uint8_t*)mod + dos->e_lfanew);
    const auto* sec = IMAGE_FIRST_SECTION(nt);
    uintptr_t found = 0;
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        if ((sec[i].Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0) continue;
        const uint8_t* begin = (const uint8_t*)mod + sec[i].VirtualAddress;
        const size_t size = sec[i].Misc.VirtualSize;
        if (size < 8 || addrcascade::readable_bytes(begin, size) < size) continue;
        for (size_t j = 0; j + 7 <= size; ++j) {
            if ((begin[j] != 0x48 && begin[j] != 0x4C) || (begin[j + 1] != 0x8D && begin[j + 1] != 0x8B)) continue;
            if ((begin[j + 2] & 0xC7) != 0x05) continue;
            const int32_t disp = *(const int32_t*)(begin + j + 3);
            if ((uintptr_t)(begin + j + 7) + (intptr_t)disp != target) continue;
            const uintptr_t fn = primary_function((uintptr_t)(begin + j));
            if (fn == 0) continue;
            if (found != 0 && fn != found) return 0;   // two different functions: refuse to guess
            found = fn;
        }
    }
    return found;
}

bool is_pow2(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }

bool cache_looks_right(const uint8_t* obj, const char** why) {
    if (addrcascade::readable_bytes(obj, kCacheBytes) < kCacheBytes) { *why = "object not readable"; return false; }
    if (*(void* const*)obj != g_vtable) { *why = "vtable differs"; return false; }
    const uint64_t heap = *(const uint64_t*)(obj + kMinHeapSizeOFF);
    const uint32_t align = *(const uint32_t*)(obj + kAlignmentOFF);
    const uint32_t latency = *(const uint32_t*)(obj + kLatencyOFF);
    const uint32_t tex = *(const uint32_t*)(obj + kTexCacheOFF);
    const uint32_t buf = *(const uint32_t*)(obj + kBufCacheOFF);
    const uint8_t f0 = obj[kFlagsOFF], f1 = obj[kFlagsOFF + 1];
    if (!is_pow2(heap) || heap < (1ull << 20) || heap > (1ull << 33)) { *why = "heap size field implausible"; return false; }
    if (!is_pow2(align) || align < 4096 || align > (16u << 20)) { *why = "alignment field implausible"; return false; }
    if (latency == 0 || latency > 100000) { *why = "latency field implausible"; return false; }
    if (tex == 0 || tex > 65536 || buf == 0 || buf > 65536) { *why = "cache size fields implausible"; return false; }
    if (f0 > 1 || f1 > 1) { *why = "flag fields implausible"; return false; }
    return true;
}

bool write_slot(void* value) {
    DWORD old = 0;
    if (!VirtualProtect(g_slot, sizeof(void*), PAGE_READWRITE, &old)) return false;
    InterlockedExchangePointer(g_slot, value);
    DWORD ignored = 0;
    VirtualProtect(g_slot, sizeof(void*), old, &ignored);
    return true;
}

void restore_slot() {
    if (!g_slot_swapped.exchange(false)) return;
    write_slot(g_orig_gc);
}

// THE STUB THAT LEARNS `this`. Four instructions in a page of its own:
//     mov rax, <cell>     ; 48 B8 imm64
//     mov [rax], rcx      ; 48 89 08      -- the object
//     mov rax, <orig>     ; 48 B8 imm64
//     jmp rax             ; FF E0         -- a tail jump: the original runs with the caller's frame
// It touches only rax (volatile, never an argument), so the original receives every register and stack
// argument exactly as sent, whatever that slot's real signature is: if this build's vtable is laid out
// differently than expected, the swapped slot still calls the right function correctly. Neither page is
// ever freed and neither belongs to this DLL, so the stub stays valid even if the slot were still swapped
// when the plugin goes away. The game thread puts the slot back once the cell is filled.
void* make_stub(void* orig) {
    uint8_t* data = (uint8_t*)VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    uint8_t* code = (uint8_t*)VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (data == nullptr || code == nullptr) return nullptr;
    g_seen_cell = (void* volatile*)data;
    *g_seen_cell = nullptr;
    uint8_t* c = code;
    *c++ = 0x48; *c++ = 0xB8; std::memcpy(c, &data, 8); c += 8;
    *c++ = 0x48; *c++ = 0x89; *c++ = 0x08;
    *c++ = 0x48; *c++ = 0xB8; std::memcpy(c, &orig, 8); c += 8;
    *c++ = 0xFF; *c++ = 0xE0;
    DWORD old = 0;
    if (!VirtualProtect(code, 4096, PAGE_EXECUTE_READ, &old)) return nullptr;
    FlushInstructionCache(GetCurrentProcess(), code, 4096);
    return code;
}

void resolve() {
    // A one-off read of the whole executable: below normal priority, so it never competes with the game's
    // own threads for a core at mission start.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    HMODULE exe = GetModuleHandleW(nullptr);
    const ULONGLONG t0 = GetTickCount64();
    const uintptr_t str = find_wide_string(exe, kHeapName);
    if (str == 0) { log("not found: the heap's debug name is missing or not unique in this build"); g_state = State::failed; return; }
    const uintptr_t create_heap = find_referencing_function(exe, str);
    if (create_heap == 0) { log("not found: no single function references the heap's debug name"); g_state = State::failed; return; }
    void** create_slot = find_pointer_slot(exe, create_heap);
    if (create_slot == nullptr) { log("not found: the heap-creating function is not in exactly one vtable"); g_state = State::failed; return; }
    g_slot = create_slot - 1;
    g_vtable = create_slot - 2;
    const uintptr_t gc = (uintptr_t)*g_slot;
    if (!is_function_start(gc) || !is_function_start((uintptr_t)*(create_slot - 2))) {
        log("not found: the vtable around the heap-creating function is not the expected shape");
        g_state = State::failed;
        return;
    }
    g_orig_gc = (void*)gc;
    void* stub = make_stub(g_orig_gc);
    if (stub == nullptr) { log("failed: no memory for the stub"); g_state = State::failed; return; }
    if (g_shutdown.load()) { g_state = State::failed; return; }   // the plugin is going away: touch nothing
    if (!write_slot(stub)) { log("failed: the vtable could not be made writable"); g_state = State::failed; return; }
    g_slot_swapped = true;
    if (g_shutdown.load()) { restore_slot(); g_state = State::failed; return; }   // shutdown raced the swap
    g_hooked_at = GetTickCount64();
    char where[64];
    snprintf(where, sizeof(where), "exe+0x%llx", (unsigned long long)((uintptr_t)g_vtable - (uintptr_t)exe));
    log("vtable found at %s in %llu ms; waiting one frame for the heap cache", where,
        (unsigned long long)(GetTickCount64() - t0));
    g_state = State::hooked;
}

}   // namespace

void transient_heap_hold_prepare() {
    State expected = State::idle;
    if (!g_state.compare_exchange_strong(expected, State::resolving)) return;
    std::thread(resolve).detach();
}

void transient_heap_hold_tick(bool hold) {
    const State st = g_state.load();
    if (st == State::hooked) {
        void* seen = *g_seen_cell;
        if (seen != nullptr) restore_slot();   // learned; the engine calls its own function again from here
        if (seen == nullptr) {
            if (GetTickCount64() - g_hooked_at > 10000) {
                restore_slot();
                log("failed: the heap cache's GarbageCollect was never called (slot put back)");
                g_state = State::failed;
            }
            return;
        }
        const char* why = "";
        if (!cache_looks_right((const uint8_t*)seen, &why)) {
            log("failed: the object behind the vtable does not look like the heap cache (%s); nothing written", why);
            g_state = State::failed;
            return;
        }
        g_cache = (uint8_t*)seen;
        g_stock_latency = *(volatile uint32_t*)(g_cache + kLatencyOFF);
        char what[96];
        snprintf(what, sizeof(what), "%llu MB heaps", (unsigned long long)(*(uint64_t*)(g_cache + kMinHeapSizeOFF) >> 20));
        log("ready: heap cache found (%s, the engine frees an unused heap after %u frames)", what, g_stock_latency);
        g_state = State::ready;
    }
    if (g_state.load() != State::ready) return;

    static bool s_holding = false;
    static ULONGLONG s_release_at = 0;
    static int s_said = 0;
    volatile uint32_t* latency = (volatile uint32_t*)(g_cache + kLatencyOFF);
    if (hold) {
        s_release_at = 0;
        if (!s_holding) {
            *latency = kHoldLatency;
            s_holding = true;
            if (s_said < 3) { ++s_said; log("holding transient heaps while one view renders"); }
        }
    } else if (s_holding) {
        const ULONGLONG now = GetTickCount64();
        if (s_release_at == 0) {
            s_release_at = now + kTailMs;
        } else if (now >= s_release_at) {
            *latency = g_stock_latency;
            s_holding = false;
            if (s_said < 3) { ++s_said; log("released: the engine frees unused heaps after %u frames again", g_stock_latency); }
        }
    }
}

void transient_heap_hold_shutdown() {
    g_shutdown = true;
    restore_slot();
    if (g_state.load() == State::ready && g_cache != nullptr) *(volatile uint32_t*)(g_cache + kLatencyOFF) = g_stock_latency;
}

}   // namespace halo
