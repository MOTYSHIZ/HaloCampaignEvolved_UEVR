#pragma once

// A MODULE'S IMPORT TABLE, BY NAME. Finds the pointer a module calls an imported function through, so that calls
// from that module alone can be answered by ours. No address, offset or signature of the module is involved: the
// table's layout is the PE format's, and the names are the ones Windows itself resolved to start it.

#include <Windows.h>

#include <cstdint>
#include <cstring>

namespace halo {

struct ImportSlot {
    const char* name = nullptr;   // in
    void**      slot = nullptr;   // out; null = the module does not import it
};

// `base` is a loaded image. `dll` matches the start of the imported DLL's name, any case. True = every name was
// found. Every read is bounded by the image's own size.
inline bool find_import_slots(uint8_t* base, const char* dll, ImportSlot* want, size_t count) {
    if (base == nullptr) return false;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || dos->e_lfanew > 0xC00) return false;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return false;
    const uint64_t size = nt->OptionalHeader.SizeOfImage;
    constexpr uint64_t kText = 64;   // room for any name compared below
    if (size < 0x1000) return false;
    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (dir.VirtualAddress == 0 || dir.VirtualAddress >= size || dir.Size > size - dir.VirtualAddress) return false;

    const size_t n_dll = std::strlen(dll);
    const size_t n_desc = dir.Size / sizeof(IMAGE_IMPORT_DESCRIPTOR);
    const auto* desc = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress);
    for (size_t d = 0; d < n_desc && desc[d].Name != 0; ++d) {
        if (desc[d].Name > size - kText || desc[d].OriginalFirstThunk == 0 || desc[d].FirstThunk == 0) continue;
        if (_strnicmp(reinterpret_cast<const char*>(base + desc[d].Name), dll, n_dll) != 0) continue;
        for (uint64_t at = 0;; at += sizeof(IMAGE_THUNK_DATA64)) {
            if (desc[d].OriginalFirstThunk + at > size - sizeof(IMAGE_THUNK_DATA64) ||
                desc[d].FirstThunk + at > size - sizeof(IMAGE_THUNK_DATA64)) break;
            const uint64_t by = reinterpret_cast<const IMAGE_THUNK_DATA64*>(base + desc[d].OriginalFirstThunk + at)->u1.AddressOfData;
            if (by == 0) break;
            if ((by & IMAGE_ORDINAL_FLAG64) != 0 || by > size - kText) continue;
            const char* text = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + by)->Name;
            for (size_t i = 0; i < count; ++i)
                if (want[i].slot == nullptr && std::strncmp(text, want[i].name, kText - 4) == 0)
                    want[i].slot = reinterpret_cast<void**>(base + desc[d].FirstThunk + at);
        }
    }
    for (size_t i = 0; i < count; ++i) if (want[i].slot == nullptr) return false;
    return true;
}

// One aligned pointer, written whole, so a thread calling through it sees the old or the new.
inline bool write_import_slot(void** slot, void* value) {
    DWORD was = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &was)) return false;
    InterlockedExchangePointer(slot, value);
    VirtualProtect(slot, sizeof(void*), was, &was);
    return true;
}

} // namespace halo
