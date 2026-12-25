#pragma once

// THE PARTS OF PadRoute THAT NEED NO GAME AND NO UEVR, so a test program can run them: reading the game's
// delay-load import table, and following the jumps a hook leaves at a function's start.

#include <Windows.h>

#include <cstdint>
#include <cstring>

namespace halo::padroute {

inline bool read_bytes(const void* at, void* out, size_t n) {
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), at, out, n, &got) != FALSE && got == n;
}

struct Range {
    uintptr_t base = 0;
    uintptr_t size = 0;
    bool has(uintptr_t p) const { return base != 0 && p >= base && p - base < size; }
};

// The delay-loaded import of `fn` from a DLL whose name starts with `dll_prefix` (any case). `*slot` is the pointer
// the module calls through, `dll_name` the DLL's own spelling. Every read is bounded by the image's size. An import
// by ordinal carries no name and is not matched.
inline bool find_delay_import(uint8_t* base, const char* dll_prefix, const char* fn, void*** slot, char* dll_name, size_t dll_name_n) {
    if (base == nullptr || slot == nullptr || dll_name == nullptr || dll_name_n == 0) return false;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || dos->e_lfanew > 0xC00) return false;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return false;
    const uint64_t size = nt->OptionalHeader.SizeOfImage;
    constexpr uint64_t kText = 64;   // room for any name compared below
    if (size < 0x1000) return false;
    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT];
    if (dir.VirtualAddress == 0 || dir.VirtualAddress >= size || dir.Size > size - dir.VirtualAddress) return false;

    const auto* desc = reinterpret_cast<const IMAGE_DELAYLOAD_DESCRIPTOR*>(base + dir.VirtualAddress);
    const size_t n_desc = dir.Size / sizeof(IMAGE_DELAYLOAD_DESCRIPTOR);
    for (size_t d = 0; d < n_desc && desc[d].DllNameRVA != 0; ++d) {
        if (!desc[d].Attributes.RvaBased || desc[d].DllNameRVA > size - kText || desc[d].ImportNameTableRVA == 0 ||
            desc[d].ImportAddressTableRVA == 0) continue;
        const char* name = reinterpret_cast<const char*>(base + desc[d].DllNameRVA);
        if (_strnicmp(name, dll_prefix, std::strlen(dll_prefix)) != 0) continue;
        for (uint64_t at = 0;; at += sizeof(IMAGE_THUNK_DATA64)) {
            if (desc[d].ImportNameTableRVA + at > size - sizeof(IMAGE_THUNK_DATA64) ||
                desc[d].ImportAddressTableRVA + at > size - sizeof(IMAGE_THUNK_DATA64)) break;
            const uint64_t by = reinterpret_cast<const IMAGE_THUNK_DATA64*>(base + desc[d].ImportNameTableRVA + at)->u1.AddressOfData;
            if (by == 0) break;
            if ((by & IMAGE_ORDINAL_FLAG64) != 0 || by > size - kText) continue;
            if (std::strncmp(reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + by)->Name, fn, kText - 4) != 0) continue;
            *slot = reinterpret_cast<void**>(base + desc[d].ImportAddressTableRVA + at);
            strncpy_s(dll_name, dll_name_n, name, _TRUNCATE);
            return true;
        }
    }
    return false;
}

// Does code entered at `at` jump into `target` before it does anything else? A hook leaves E9 (near), EB (short) or
// FF 25 (through a pointer) at the start of the function it takes, and may go through a stub of the same shape.
inline bool jumps_into(uintptr_t at, const Range& target) {
    for (int hop = 0; hop < 8; ++hop) {
        if (target.has(at)) return true;
        uint8_t b[6]{};
        if (!read_bytes(reinterpret_cast<const void*>(at), b, sizeof(b))) return false;
        int32_t rel = 0;
        if (b[0] == 0xE9) {
            std::memcpy(&rel, b + 1, 4);
            at = at + 5 + static_cast<intptr_t>(rel);
        } else if (b[0] == 0xEB) {
            at = at + 2 + static_cast<intptr_t>(static_cast<int8_t>(b[1]));
        } else if (b[0] == 0xFF && b[1] == 0x25) {
            std::memcpy(&rel, b + 2, 4);
            uintptr_t to = 0;
            if (!read_bytes(reinterpret_cast<const void*>(at + 6 + static_cast<intptr_t>(rel)), &to, sizeof(to))) return false;
            at = to;
        } else {
            return false;
        }
    }
    return false;
}

enum class Route {
    Unread,     // the game has not read a gamepad yet: its pointer still leads to its own loader stub
    Reaches,    // the game's pointer leads to UEVR
    Bypassed,   // the game calls the DLL's own function and UEVR is not on it; the address Windows hands out has UEVR
    Unknown,    // anything else: UEVR's hook is not in yet, or someone else's code is in the way. Never touched.
};

// `slot` = where the game's calls go, `lookup` = what GetProcAddress returns for the same function, `xinput` = the DLL
// it was looked up in. A pointer that leads outside that DLL belongs to another program's hook, which may well call on
// into UEVR, so it is never Bypassed.
inline Route classify(uintptr_t slot, uintptr_t lookup, const Range& game, const Range& uevr, const Range& xinput) {
    if (slot == 0 || game.has(slot)) return Route::Unread;
    if (jumps_into(slot, uevr)) return Route::Reaches;
    if (xinput.has(slot) && lookup != 0 && lookup != slot && jumps_into(lookup, uevr)) return Route::Bypassed;
    return Route::Unknown;
}

} // namespace halo::padroute
