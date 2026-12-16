// ============================================================================================
// THE CONTROL RECORD LAYOUT, READ FROM THE SIM'S OWN CODE.
//
// BlamDrive.cpp writes the player's aim into a per-player record the sim keeps in a table hung off
// its TLS block:  record = [tls_block + table] + index * stride,  yaw at +yaw, pitch 4 bytes on.
// Those three numbers are properties of the build. The 2026-12-15 update moved two of them (table
// 0xB8 -> 0xC0, stride 0x198 -> 0x1C0, Steam and Game Pass alike) and kept the third, and a
// resolver walking the old stride finds no record at all.
//
// The sim's code states them. One function stores a freshly computed facing into a player's
// record: yaw and pitch as one 8-byte store, the third component after them, then a 2pi wrap of a
// negative yaw. Its store sequence names all three numbers:
//
//   65 48 8B 0C 25 58 00 00 00      mov  rcx, gs:[58h]
//   48 69 D3 <stride>               imul rdx, rbx, <stride>
//   48 8B 0C C1                     mov  rcx, [rcx+rax*8]
//   8B 44 24 ??                     mov  eax, [rsp+..]
//   41 B8 <table>                   mov  r8d, <table>
//   4E 8B 04 01                     mov  r8, [rcx+r8]
//   C4 C1 7B 11 84 10 <yaw>         vmovsd [r8+rdx+<yaw>], xmm0     ; yaw and pitch together
//   41 89 84 10 <yaw+8>             mov  [r8+rdx+<yaw+8>], eax
//
// THE CASCADE (resolve):
//   rung 1  that sequence, matched EXACTLY ONCE in the module, decoded and sanity-checked (the two
//           stores 8 bytes apart, the table offset pointer-aligned, the record bigger than the
//           fields decoded from it);
//   rung 2  a recorded layout, but only one the loaded code still uses: the sim indexes this table
//           in a couple of dozen places as `imul r64, r64, <stride>` beside `mov r32, <table>`, in
//           whatever registers the compiler chose, and some of them go on to read or write the
//           record at +<yaw> through the register the imul produced. That proves the table and the
//           stride; it cannot tell the yaw from a neighbouring field the same code also touches,
//           so BlamDrive writes through a rung 2 layout only after its layout guard has CONFIRMED
//           the yaw field's value (rung 1's own store sequence names the yaw, rung 2's does not);
//   else    nothing. The caller leaves the aim write off: a write through a guessed layout lands
//           in some other field of some other player's record.
//
// Measured on four builds: Steam and Game Pass before the 2026-12-15 update decode +0xB8 / 0x198 /
// +0x94 at dll+0x276918; both after it decode +0xC0 / 0x1C0 / +0x94 at dll+0x2AFCC8. On each,
// rung 2 accepts that build's layout (24 sites) and refuses the other (0 sites).
//
// Header-only and free of plugin state, so a test program can map a sim DLL from disk and run this
// exact code against it. Whatever it returns is still only a candidate: BlamDrive's layout guard
// checks the yaw field's VALUE against the game's own aim, and a rung 2 layout is not written
// through until that check has passed.
// ============================================================================================

#pragma once

#include "addrcascade/AddressCascade.hpp"

#include <Windows.h>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace halo::ctl_layout {

struct Layout {
    uintptr_t table  = 0;   // offset of the table pointer in the sim's TLS block
    uintptr_t stride = 0;   // size of one player's record
    uintptr_t yaw    = 0;   // offset of the yaw float in a record; pitch is the next float
};

// The layouts recorded so far. Rung 2 only: each is used when the decode fails AND the loaded code
// still indexes the table that way.
// ADDR-HYGIENE: resolved -- fallback only. resolve() decodes all three numbers from the function
// that stores the angles; a recorded layout is accepted only if the code still uses it, and
// BlamDrive's layout_gate() then proves the yaw field's VALUE before any write.
constexpr uintptr_t OFF_CTL_TABLE_CU5  = 0xC0;
// ADDR-HYGIENE: resolved -- fallback only, same cascade (see OFF_CTL_TABLE_CU5).
constexpr uintptr_t CTL_REC_STRIDE_CU5 = 0x1C0;
// ADDR-HYGIENE: resolved -- fallback only, same cascade. The layout before the 2026-12-15 update.
constexpr uintptr_t OFF_CTL_TABLE_CU4  = 0xB8;
// ADDR-HYGIENE: resolved -- fallback only, same cascade (see OFF_CTL_TABLE_CU4).
constexpr uintptr_t CTL_REC_STRIDE_CU4 = 0x198;
// ADDR-HYGIENE: resolved -- fallback only, same cascade; and guarded: layout_gate() holds the write
// off until this field's VALUE agrees with the game's own aim. Value, not motion: the likeliest
// patch failure is landing on the NEIGHBOURING field, which moves just as much and is completely
// wrong. Pitch, the next float, is the guard's second independent witness.
constexpr uintptr_t OFF_CTL_YAW_RECORDED = 0x94;

constexpr Layout RECORDED[] = {
    {OFF_CTL_TABLE_CU5, CTL_REC_STRIDE_CU5, OFF_CTL_YAW_RECORDED},   // since the 2026-12-15 update
    {OFF_CTL_TABLE_CU4, CTL_REC_STRIDE_CU4, OFF_CTL_YAW_RECORDED},   // every build before it
};

constexpr unsigned char STORE_SIG[] = {
    0x65, 0x48, 0x8B, 0x0C, 0x25, 0x58, 0x00, 0x00, 0x00,
    0x48, 0x69, 0xD3, 0x00, 0x00, 0x00, 0x00,
    0x48, 0x8B, 0x0C, 0xC1,
    0x8B, 0x44, 0x24, 0x00,
    0x41, 0xB8, 0x00, 0x00, 0x00, 0x00,
    0x4E, 0x8B, 0x04, 0x01,
    0xC4, 0xC1, 0x7B, 0x11, 0x84, 0x10, 0x00, 0x00, 0x00, 0x00,
    0x41, 0x89, 0x84, 0x10, 0x00, 0x00, 0x00, 0x00,
};
constexpr char STORE_MASK[] = "xxxxxxxxx" "xxx????" "xxxx" "xxx?" "xx????" "xxxx" "xxxxxx????"
                              "xxxx????";
static_assert(sizeof(STORE_SIG) == sizeof(STORE_MASK) - 1, "signature and mask must pair up");
// Where each number sits in the matched bytes.
constexpr size_t STORE_AT_STRIDE = 12, STORE_AT_TABLE = 26, STORE_AT_YAW = 40, STORE_AT_THIRD = 48;

// Rung 2 wants this many places indexing the table the recorded way. Every build measured has 24,
// and a layout the build does not use has none.
constexpr unsigned MIN_USE_SITES = 4;

enum class Rung { None, Decoded, Recorded };

struct Resolution {
    Rung      rung = Rung::None;
    Layout    layout{};               // valid unless rung is None
    size_t    decode_matches = 0;     // how many times the store sequence matched (1 is the only good answer)
    uintptr_t decoded_at = 0;         // address of the unique match, when there was one
    bool      implausible = false;    // a unique match decoded to numbers that cannot be a layout
    Layout    rejected{};             // ...and these are the numbers
    unsigned  use_sites = 0;          // rung 2: places the code indexes the table as the recorded layout says
    unsigned  use_sites_with_yaw = 0; // ...of which this many reach the yaw offset
};

inline uint32_t code_u32(const uint8_t* p) {
    uint32_t value = 0;
    std::memcpy(&value, p, sizeof(value));
    return value;
}

inline bool plausible(const Layout& l, uintptr_t third) {
    return l.table != 0 && l.table < 0x1000 && (l.table & 7) == 0
        && (l.yaw & 3) == 0 && third == l.yaw + 8
        && l.stride >= l.yaw + 12 && l.stride <= 0x2000 && (l.stride & 7) == 0;
}

// Is the 4-byte value at code[j] the displacement of a memory operand based on, or indexed by, the
// register whose low three bits are `reg`? A field offset past 0x7F can only be encoded as a disp32,
// so its ModRM has mod = 10: either [reg + disp32] directly, or through a SIB byte as
// [base + index*scale + disp32]. Register numbers are compared on their low three bits only (the
// fourth comes from a REX or VEX prefix whose position varies), which costs some precision and none
// of the cases that matter. Anything else -- an immediate, a jump target, another field's offset in a
// different operand -- is not the record being read at that offset.
inline bool record_operand(const uint8_t* code, size_t j, uint8_t reg) {
    if (j >= 1) {
        const uint8_t modrm = code[j - 1];
        if ((modrm & 0xC0) == 0x80 && (modrm & 7) != 4 && (modrm & 7) == reg) return true;
    }
    if (j >= 2) {
        const uint8_t modrm = code[j - 2], sib = code[j - 1];
        if ((modrm & 0xC7) == 0x84 && ((sib & 7) == reg || ((sib >> 3) & 7) == reg)) return true;
    }
    return false;
}

// Does the module's code index the control table as `l` says? Counts `imul r64, r64, <stride>` with
// a `mov r32, <table>` within 32 bytes either side, and how many of those then address the record at
// +<yaw> through the imul's result register (record_operand) in the 64 bytes after. One pass over the
// executable sections; install time only.
inline bool code_uses(uintptr_t base, const Layout& l, unsigned* out_sites, unsigned* out_with_yaw) {
    *out_sites    = 0;
    *out_with_yaw = 0;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (IsBadReadPtr(dos, sizeof(*dos)) || dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + static_cast<uintptr_t>(dos->e_lfanew));
    if (IsBadReadPtr(nt, sizeof(*nt)) || nt->Signature != IMAGE_NT_SIGNATURE) return false;
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    if (IsBadReadPtr(sec, sizeof(*sec) * nt->FileHeader.NumberOfSections)) return false;

    const uint32_t stride = static_cast<uint32_t>(l.stride);
    const uint32_t table  = static_cast<uint32_t>(l.table);
    const uint32_t yaw    = static_cast<uint32_t>(l.yaw);
    for (unsigned n = 0; n < nt->FileHeader.NumberOfSections; ++n) {
        if ((sec[n].Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0) continue;
        const uint8_t* const code = reinterpret_cast<const uint8_t*>(base + sec[n].VirtualAddress);
        const size_t size = sec[n].Misc.VirtualSize;
        if (size < 8 || IsBadReadPtr(code, size)) continue;
        for (size_t i = 3; i + 4 <= size; ++i) {
            // imul r64, r64, imm32: REX.W, 69, a register-direct ModRM, then the stride.
            if (code[i - 2] != 0x69 || code[i - 1] < 0xC0) continue;
            const uint8_t rex = code[i - 3];
            if (rex != 0x48 && rex != 0x49 && rex != 0x4C && rex != 0x4D) continue;
            if (code_u32(code + i) != stride) continue;
            const uint8_t product = (code[i - 1] >> 3) & 7;   // the imul's destination register

            const size_t lo = (i >= 35) ? i - 35 : 0;
            const size_t hi = (i + 36 <= size) ? i + 36 : size;
            bool has_table = false;
            for (size_t j = lo + 1; j + 4 <= hi && !has_table; ++j) {
                // mov r32, imm32 (B8+r), whatever prefix precedes it.
                has_table = code[j - 1] >= 0xB8 && code[j - 1] <= 0xBF && code_u32(code + j) == table;
            }
            if (!has_table) continue;
            ++*out_sites;

            const size_t end = (i + 68 <= size) ? i + 68 : size;
            for (size_t j = i + 4; j + 4 <= end; ++j) {
                if (code_u32(code + j) == yaw && record_operand(code, j, product)) { ++*out_with_yaw; break; }
            }
        }
    }
    return *out_sites >= MIN_USE_SITES && *out_with_yaw >= 1;
}

// Run the cascade against the module mapped at `base`. skip_decode / skip_recorded force the lower
// rungs for fault injection; both false in normal use.
inline Resolution resolve(uintptr_t base, bool skip_decode, bool skip_recorded) {
    Resolution r{};
    if (!skip_decode) {
        const addrcascade::Signature sig{STORE_SIG, STORE_MASK, sizeof(STORE_SIG)};
        const addrcascade::ScanResult hit = addrcascade::scan_signature(reinterpret_cast<void*>(base), sig);
        r.decode_matches = hit.matches;
        if (hit.unique()) {
            const uint8_t* const at = reinterpret_cast<const uint8_t*>(hit.address);
            const Layout l{code_u32(at + STORE_AT_TABLE), code_u32(at + STORE_AT_STRIDE),
                           code_u32(at + STORE_AT_YAW)};
            r.decoded_at = hit.address;
            if (plausible(l, code_u32(at + STORE_AT_THIRD))) {
                r.rung   = Rung::Decoded;
                r.layout = l;
                return r;
            }
            r.implausible = true;
            r.rejected    = l;
        }
    }
    if (!skip_recorded) {
        for (const Layout& l : RECORDED) {
            unsigned sites = 0, with_yaw = 0;
            if (!code_uses(base, l, &sites, &with_yaw)) continue;
            r.rung               = Rung::Recorded;
            r.layout             = l;
            r.use_sites          = sites;
            r.use_sites_with_yaw = with_yaw;
            return r;
        }
    }
    return r;
}

} // namespace halo::ctl_layout
