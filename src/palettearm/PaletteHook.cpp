#include "PaletteHook.hpp"

#include "NodeMap.hpp"
#include "../addrcascade/AddressCascade.hpp"
#include "../features/hooks/PaletteArmHooks.hpp"

#include "uevr/API.hpp"

#include <windows.h>
#include <intrin.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>

using uevr::API;

namespace halo::palettearm {
namespace {

// ---- THE ADDRESS CHAIN -------------------------------------------------------------------------
// Every constant below is a measurement of ONE build of HaloSimulation_tag_release.dll, taken by
// elliotttate. They are grouped here rather than scattered so the blast radius of a game patch is
// one screen of code.

// The builder's prologue. 31 bytes, all exact: mov rax,rsp / the register spills / push rbx rsi rdi
// r12-r15 / sub rsp,3B0h. A long, specific prologue is what makes a unique scan plausible.
constexpr unsigned char kBuildSig[] = {
    0x48, 0x8B, 0xC4, 0x44, 0x88, 0x40, 0x18, 0x89, 0x50, 0x10,
    0x89, 0x48, 0x08, 0x53, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55,
    0x41, 0x56, 0x41, 0x57, 0x48, 0x81, 0xEC, 0xB0, 0x03, 0x00,
    0x00};
constexpr char kBuildMask[] = "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx";
static_assert(sizeof(kBuildMask) - 1 == sizeof(kBuildSig), "signature and mask must agree");

// 2026-08-17 game update: .text shifted by +0x10 (.data did not move), so the builder moved
// 0x46EC10 -> 0x46EC20. Verified statically against the shipped DLL: 0x46EC20 is a .pdata function
// start (end 0x46FCB2), kBuildSig matches there and nowhere else, and it references
// SHARED_CAPTURE_PTR_RVA at 0x46FA07 and 0x46FBC2. The old address holds the previous function's
// tail (44 89 42 38 C3). The scan above already finds the new address; this keeps the fallback honest.
// ADDR-HYGIENE: resolved -- fallback only. palettehook_install() scans kBuildSig first and requires
// a UNIQUE match; this RVA is used only if the scan does not find exactly one, and even then only
// after the signature bytes are confirmed present AT this address. If both fail the hook stays off.
constexpr uintptr_t FP_WEAPON_BUILD_RVA = 0x46EC20;

// ADDR-HYGIENE: resolved -- fallback only. addrcascade::tls_index() reads the PE TLS directory,
// which is structural and survives patches; this recorded slot is compared against it and used
// only if the directory read fails. A mismatch is logged.
constexpr uintptr_t TLS_INDEX_RVA = 0xD72730;

// ---- THE WEAPON-SLOT OFFSET CHAIN --------------------------------------------------------------
//
// Five levels deep into a struct nobody here has a symbol for: TLS block -> player bank -> player
// -> weapon slot -> palette. Measured on one build, with no independent resolver available for any
// of it. This is the most fragile thing in the folder and it is where a game patch will land.
//
// They are not trusted blind. derive_palette() reads the flags/object/animation/tag/count fields
// FIRST and requires all six to be self-consistent (flags 0x0C set, no -1 indices, both node
// counts exactly 76) before the palette pointer is even formed; nodemap_validate() then has to
// agree the result behaves like a pair of hands; and the whole dereference sits inside an
// __except. That is a VALUE check rather than a writability check, which is the distinction
// src\addrcascade\README.md insists on -- but it is still a measurement, and it will rot silently
// on a repack. RE-DERIVE these, never nudge them.
//
// Each constant carries its own marker because Check-AddressHygiene.ps1 looks within 6 lines of
// the declaration; one block comment above the group does not cover the tail of it.
//
// Every offset here that is too large to hide in a one-byte displacement is also checked at install
// against the builder's own code (check_builder_immediates): the builder uses each of them as a
// 32-bit immediate, so a build whose builder no longer contains one has changed this layout, and the
// hook is not installed. A presence check, not a proof -- the value checks below still apply.

// ADDR-HYGIENE: resolved -- fallback only. resolve_chain() reads it from the builder's own
// `mov eax,<this>` directly before `imul r9,rcx,PLAYER_STRIDE`. 0x4F8 on Steam and Game Pass 1.112,
// 0x4D0 on Game Pass 1.117. Then value-checked in derive_palette().
constexpr size_t TLS_PLAYER_BANK_OFF   = 0x4F8;
// ADDR-HYGIENE: UNGUARDED -- stride, same chain. NOTE: *_STRIDE names do not match the audit's
// pattern (it keys on RVA/OFF/ADDR/BASE), so these two would have gone unlisted. Worth widening
// the pattern in Check-AddressHygiene.ps1 -- a stride is exactly the kind of constant it exists for.
constexpr size_t PLAYER_STRIDE         = 0x52D8;
// ADDR-HYGIENE: UNGUARDED -- stride, same chain, same audit-pattern gap as PLAYER_STRIDE.
constexpr size_t WEAPON_SLOT_STRIDE    = 0x2908;
// ADDR-HYGIENE: UNGUARDED -- see the chain note above; one of the six fields that must agree.
constexpr size_t SLOT_FLAGS_OFF        = 0x38;
// ADDR-HYGIENE: UNGUARDED -- see the chain note above; one of the six fields that must agree.
constexpr size_t SLOT_OBJECT_INDEX_OFF = 0x44;
// ADDR-HYGIENE: UNGUARDED -- see the chain note above; one of the six fields that must agree.
constexpr size_t SLOT_ANIM_INDEX_OFF   = 0x58;
// ADDR-HYGIENE: UNGUARDED -- see the chain note above; one of the six fields that must agree.
constexpr size_t SLOT_MODEL_TAG_OFF    = 0x194;
// ADDR-HYGIENE: UNGUARDED -- see the chain note above; must read exactly 76 or the drive stands down.
constexpr size_t SOURCE_NODE_COUNT_OFF = 0x108C;
// ADDR-HYGIENE: UNGUARDED -- see the chain note above; must read exactly 76 or the drive stands down.
constexpr size_t FINAL_NODE_COUNT_OFF  = 0x1090;
// ADDR-HYGIENE: UNGUARDED -- see the chain note above. THIS is the one we write through; it is
// guarded only by everything above it agreeing first, plus nodemap_validate().
constexpr size_t FINAL_PALETTE_OFF     = 0x1094;

// ---- THE SHARED CAPTURE BUFFER -- THE ONE THE RENDERER ACTUALLY READS ---------------------------
//
// Writing the live weapon slot above is NOT enough, and this is measured rather than argued: on
// 2026-08-25 the drive succeeded on 2,931 consecutive calls with the entire node set displaced half
// a metre upward, and the screen did not change. In the same run the builder's
// `capture_render_palette` flag was FALSE on all 2,931 calls.
//
// elliotttate's original says why: "The render reader can select a captured interpolation palette
// instead of the live slot." So the stock builder mirrors each pose into a shared capture record,
// and the renderer may read THAT. A pose written only to the slot is real, correct, and invisible.
// This block is the piece of his port that was dropped, and it is why armdriver=2 did nothing for
// days while every diagnostic reported success.
//
// TWO BANKS, BOTH WRITTEN. Halo blends the previous bank against the current one for sub-tick
// smoothness. For stock animation that is wanted; for controller-driven nodes it is unwanted
// motion smoothing -- it lags the rendered weapon up to a tick behind the hand and, during a
// strafe, drags the visible gun behind the pose projectiles spawn from. Writing the same fresh
// pose into both endpoints collapses the blend for our nodes while stock nodes interpolate as
// usual.
//
// WHERE THE SHARED POINTER LIVES is resolved, not assumed. The builder itself loads it, in two
// places, into two different argument registers (`mov rdx,[rip+X]` and `mov r8,[rip+X]`), and no
// other global in the builder is loaded both ways. resolve_capture_ptr() reads those two
// instructions out of whichever builder the hook resolved, so a patch that moves the global moves
// the answer with it. Measured on three builds: Steam and Game Pass 1.112 both load 0x1831220 (at
// builder +0xDE4 and +0xF9F), and Game Pass 1.117 (the 2026-12-15 Firefight update) loads 0x17C5260
// (at +0xD05 and +0xEC0) -- the update that left the old constant pointing at unrelated data.
//
// Every record is still value-checked before a write: it must match BOTH the model tag and the node
// count of the palette the builder just produced, and the context is range-checked (context[0] < 2,
// context[2] != 0) -- the same standard derive_palette() is held to.
//
// ADDR-HYGIENE: resolved -- fallback only. resolve_capture_ptr() decodes it from the builder first;
// this RVA is used only when that finds no unique answer AND the builder still references it.
// Otherwise the hook is not installed and the arm driver falls back.
constexpr uintptr_t SHARED_CAPTURE_PTR_RVA  = 0x1831220;
// ADDR-HYGIENE: resolved -- fallback only. resolve_chain() reads it from the builder's own
// `mov r14d,<this>` directly before `cmp eax,-1 / je`. 0x5B8 on Steam and Game Pass 1.112, 0x550 on
// Game Pass 1.117 -- it moved by a different amount than TLS_PLAYER_BANK_OFF, so neither can be
// derived from the other.
constexpr size_t TLS_CAPTURE_CONTEXT_OFF    = 0x5B8;
// ADDR-HYGIENE: UNGUARDED -- see the capture-chain note above.
constexpr size_t CAPTURE_CONTEXT_STRIDE     = 0x30600;
// ADDR-HYGIENE: UNGUARDED -- see the capture-chain note above.
constexpr size_t CAPTURE_PLAYER_STRIDE      = 0x30D4;
// ADDR-HYGIENE: UNGUARDED -- see the capture-chain note above.
constexpr size_t CAPTURE_SLOT_STRIDE        = 0x1868;
// ADDR-HYGIENE: UNGUARDED -- see the capture-chain note above; matched against the live model tag.
constexpr size_t CAPTURE_TAG_OFF            = 0x24010;
// ADDR-HYGIENE: UNGUARDED -- see the capture-chain note above; matched against the live node count.
constexpr size_t CAPTURE_COUNT_OFF          = 0x24014;
// ADDR-HYGIENE: UNGUARDED -- see the capture-chain note above. THIS is the one the renderer reads.
constexpr size_t CAPTURE_PALETTE_OFF        = 0x24018;

// ---- STATE -------------------------------------------------------------------------------------

using BuildFn = void (*)(std::int32_t local_player, std::int32_t weapon_slot, bool capture);

BuildFn          s_original{};
PaletteDriveFn   s_drive{};
int              s_hook_id = -1;
uint8_t*         s_sim_base = nullptr;
// The shared capture pointer's own address (the global, not what it points to), resolved at install.
uint8_t* const*  s_capture_ptr = nullptr;
// The two TLS-block offsets in use: resolved at install, initialised to the recorded values.
size_t           s_tls_player_bank_off = TLS_PLAYER_BANK_OFF;
size_t           s_tls_capture_ctx_off = TLS_CAPTURE_CONTEXT_OFF;
uint32_t         s_tls_index = 0;
bool             s_tls_index_ok = false;
std::atomic<uint64_t> s_calls{0};

// CAPTURE-FLAG CENSUS. The builder takes a `capture_render_palette` flag that this detour passes
// through and otherwise ignores. If the game calls it twice per frame -- once to build and once to
// capture for rendering -- then which call we write on decides whether anything is ever seen. The
// counts say whether that split exists at all; guessing about it has already cost sessions.
std::atomic<uint64_t> s_calls_capture{0};
std::atomic<uint64_t> s_calls_nocapture{0};

// How many capture-bank records have been written. Zero while the hook is running means the mirror
// is finding no matching record, which is a completely different problem from the drive failing.
std::atomic<uint64_t> s_bank_writes{0};
// WHY the capture mirror declined, counted per reason. The freeze under investigation (gun, arms
// and reticule all stop while the aim keeps working) would be explained by the renderer reading a
// bank we stopped writing -- but "banks stopped incrementing" cannot say WHICH gate closed, and
// guessing has already cost several rounds. Each early-out gets its own counter.
#if HALO_VR_DEV
std::atomic<uint64_t> s_cap_no_tls{0}, s_cap_no_ctx{0}, s_cap_gate{0}, s_cap_mismatch{0};
#define HALO_CAPCENSUS(x) x.fetch_add(1, std::memory_order_relaxed)
#else
#define HALO_CAPCENSUS(x) ((void)0)
#endif

// THE BANK CENSUS -- see palettehook_bank_census(). context[0] is range-checked to < 2 by the gate
// below and is the only field in the context that is shaped like a bank index, but nobody has ever
// watched it. Two endpoints are only worth writing if this thing alternates, so count it before
// building anything on top of it. Dev only: it answers a question rather than playing the game.
#if HALO_VR_DEV
std::atomic<uint64_t> s_ctx_bank0{0}, s_ctx_bank1{0}, s_ctx_bank_flips{0};
uint8_t s_ctx_bank_prev = 0xFF;
#endif
char             s_resolution[192] = "not resolved";

// 600 ticks is ~10 s at 60 Hz on the engine tick this is driven from. Stated here because getting
// the cadence wrong fails silently in the direction that looks fine: the alarm just never fires.
addrcascade::HookWatchdog s_watchdog{600};

// ---- REACHING THE PALETTE ----------------------------------------------------------------------

bool derive_palette(std::int32_t local_player, std::int32_t weapon_slot, PaletteAccess* out) {
    if (s_sim_base == nullptr || !s_tls_index_ok || out == nullptr) return false;
    if (local_player < 0 || local_player > 3 || weapon_slot < 0 || weapon_slot > 1) return false;

    // The game thread's TLS block. __readgsqword(0x58) is the x64 TEB's ThreadLocalStoragePointer;
    // that part is ABI, not a measurement.
    auto** const tls_slots = reinterpret_cast<void**>(__readgsqword(0x58));
    if (tls_slots == nullptr) return false;
    auto* const tls = static_cast<uint8_t*>(tls_slots[s_tls_index]);
    if (tls == nullptr) return false;

    auto* const player_bank = *reinterpret_cast<uint8_t**>(tls + s_tls_player_bank_off);
    if (player_bank == nullptr) return false;

    uint8_t* const slot = player_bank +
                          static_cast<size_t>(local_player) * PLAYER_STRIDE +
                          static_cast<size_t>(weapon_slot)  * WEAPON_SLOT_STRIDE;

    // Prove the slot is a live first-person weapon BEFORE forming a pointer into it. Five
    // independent fields have to agree; unrelated memory clearing all five is far less likely than
    // clearing any one.
    const uint32_t flags        = *reinterpret_cast<const uint32_t*>(slot + SLOT_FLAGS_OFF);
    const int32_t  object_index = *reinterpret_cast<const int32_t*>(slot + SLOT_OBJECT_INDEX_OFF);
    const int32_t  anim_index   = *reinterpret_cast<const int32_t*>(slot + SLOT_ANIM_INDEX_OFF);
    const int32_t  model_tag    = *reinterpret_cast<const int32_t*>(slot + SLOT_MODEL_TAG_OFF);
    const int32_t  source_count = *reinterpret_cast<const int32_t*>(slot + SOURCE_NODE_COUNT_OFF);
    const int32_t  final_count  = *reinterpret_cast<const int32_t*>(slot + FINAL_NODE_COUNT_OFF);

    if ((flags & 0x0C) != 0x0C || object_index == -1 || anim_index == -1 || model_tag == -1 ||
        source_count != static_cast<int32_t>(kFirstPersonNodeCount) ||
        final_count  != static_cast<int32_t>(kFirstPersonNodeCount)) {
        return false;
    }

    out->palette      = reinterpret_cast<BlamMatrix4x3*>(slot + FINAL_PALETTE_OFF);
    out->node_count   = static_cast<uint32_t>(final_count);
    out->local_player = local_player;
    out->weapon_slot  = weapon_slot;
    out->model_tag    = model_tag;
    out->is_capture_bank = false;
    out->bank_index   = 0;
    return true;
}

// Drive the capture records the renderer may read instead of the live slot. Returns how many
// banks were written.
//
// Each record is only touched when its OWN tag and node count match the palette the builder just
// produced -- a record for a different weapon, or a stale one, is left alone.
int drive_capture_banks(const PaletteAccess& live, PaletteDriveFn drive) {
    if (s_sim_base == nullptr || s_capture_ptr == nullptr || !s_tls_index_ok || drive == nullptr) return 0;

    auto** const tls_slots = reinterpret_cast<void**>(__readgsqword(0x58));
    if (tls_slots == nullptr) return 0;
    auto* const tls = static_cast<uint8_t*>(tls_slots[s_tls_index]);
    if (tls == nullptr) { HALO_CAPCENSUS(s_cap_no_tls); return 0; }

    auto* const context = *reinterpret_cast<uint8_t**>(tls + s_tls_capture_ctx_off);
    auto* const shared  = *s_capture_ptr;
    if (context == nullptr || shared == nullptr) {
        HALO_CAPCENSUS(s_cap_no_ctx); return 0;
    }
    if (context[2] == 0 || context[0] >= 2) {   // capture not active this frame
        HALO_CAPCENSUS(s_cap_gate); return 0;
    }
    // Past the gate, context[0] is 0 or 1. Count it before anything reads meaning into it.
    const uint8_t live_bank = context[0];
#if HALO_VR_DEV
    (live_bank == 0 ? s_ctx_bank0 : s_ctx_bank1).fetch_add(1, std::memory_order_relaxed);
    if (s_ctx_bank_prev != 0xFF && s_ctx_bank_prev != live_bank) {
        s_ctx_bank_flips.fetch_add(1, std::memory_order_relaxed);
    }
    s_ctx_bank_prev = live_bank;
#endif

    int written = 0;
    for (uint8_t bank = 0; bank < 2; ++bank) {
        uint8_t* const record = shared +
            static_cast<size_t>(bank) * CAPTURE_CONTEXT_STRIDE +
            static_cast<size_t>(live.local_player) * CAPTURE_PLAYER_STRIDE +
            static_cast<size_t>(live.weapon_slot) * CAPTURE_SLOT_STRIDE;

        const int32_t tag   = *reinterpret_cast<const int32_t*>(record + CAPTURE_TAG_OFF);
        const int32_t count = *reinterpret_cast<const int32_t*>(record + CAPTURE_COUNT_OFF);
        if (tag != live.model_tag || count != static_cast<int32_t>(live.node_count)) {
            HALO_CAPCENSUS(s_cap_mismatch); continue;
        }

        PaletteAccess bank_access = live;
        bank_access.palette         = reinterpret_cast<BlamMatrix4x3*>(record + CAPTURE_PALETTE_OFF);
        bank_access.is_capture_bank = true;
        bank_access.bank_index      = bank;
        bank_access.live_bank       = live_bank;
        bank_access.live_bank_valid = true;
        if (drive(bank_access)) ++written;
    }
    return written;
}

// ---- THE DETOUR --------------------------------------------------------------------------------

void hooked_build(std::int32_t local_player, std::int32_t weapon_slot, bool capture) {
    // Let the game build its pose first; we are a post-pass over the result, not a replacement.
    if (s_original != nullptr) s_original(local_player, weapon_slot, capture);

    s_calls.fetch_add(1, std::memory_order_relaxed);
    (capture ? s_calls_capture : s_calls_nocapture).fetch_add(1, std::memory_order_relaxed);

    PaletteDriveFn drive = s_drive;
    if (drive == nullptr) return;

    const long long probe_t0 = ::halo::features_pose_hook_begin();
    PaletteAccess access{};
    if (!derive_palette(local_player, weapon_slot, &access)) { ::halo::features_pose_hook_end(probe_t0, 2); return; }

    // Structured exception handling, not a try/catch: this dereferences memory whose layout is a
    // measurement. If an offset has rotted, a crash here is a crash in the player's game -- and
    // the frame path is not where a crash should be discovered.
    __try {
        // The live slot first, then the capture banks the renderer may read instead. Writing only
        // the slot is invisible -- measured, see the capture-chain note above.
        (void)drive(access);
        s_bank_writes.fetch_add(
            static_cast<uint64_t>(drive_capture_banks(access, drive)),
            std::memory_order_relaxed);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        s_drive = nullptr;   // one fault disables the drive for the session; the hook stays.
        API::get()->log_info("[Halo-CampE-UEVR] PALETTEARM: faulted inside the palette drive -- "
                             "disabled for this session. The offset chain has probably moved.");
    }
    ::halo::features_pose_hook_end(probe_t0, 2);
}

// ---- RESOLVING THE CHAIN FROM THE BUILDER ------------------------------------------------------
//
// The builder reads the same TLS fields, strides and capture pointer this file does: it is the code
// that fills them. So the right values for whichever build is loaded are in the builder's own
// instructions, and the hook has already resolved the builder by signature when this runs.
// resolve_chain() reads three of them out, each through the same cascade:
//   rung 1  decode from a pattern that must match exactly once in the builder;
//   rung 2  the recorded constant, only if the builder's code still uses it the same way;
//   else    refuse: the hook is not installed and the arm driver falls back.
// Then every larger struct offset must still appear in the builder (check_builder_immediates).
//
// Measured on three builds of the sim DLL: Steam and Game Pass 1.112 decode to the recorded values;
// Game Pass 1.117 (the 2026-12-15 Firefight update) moved all three, by different amounts.

// Fault-injection bits (blamfault), dev builds only: each forces a rung below to run on a healthy
// machine so it can be watched working. Kept clear of the aim stack's bits.
constexpr int FAULT_CHAIN_NO_DECODE = 0x40000;   // every decode finds nothing -> the recorded rung
constexpr int FAULT_CHAIN_NO_RECORD = 0x80000;   // ...and every recorded value is refused -> not installed

char s_chain_resolution[384] = "not resolved";

void chain_note(const char* fmt, ...) {
    const size_t used = std::strlen(s_chain_resolution);
    if (used + 1 >= sizeof(s_chain_resolution)) return;
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(s_chain_resolution + used, sizeof(s_chain_resolution) - used, fmt, args);
    va_end(args);
}

struct BuilderCode {
    uintptr_t      at   = 0;
    const uint8_t* code = nullptr;
    size_t         size = 0;
};

// The builder's body. Its extent comes from its .pdata entry (the unwind table every x64 function
// has), so nothing here depends on a measured function length. Without one, a bounded window
// instead: generous next to the ~4 KB builder measured so far, and clipped to what is readable.
bool builder_code(HMODULE sim, uintptr_t builder, BuilderCode* out) {
    constexpr size_t kMaxBody = 0x4000;
    size_t size = 0x1800;
    DWORD64 image_base = 0;
    const PRUNTIME_FUNCTION entry = RtlLookupFunctionEntry(builder, &image_base, nullptr);
    if (entry != nullptr && image_base == reinterpret_cast<uintptr_t>(sim) &&
        image_base + entry->BeginAddress == builder && entry->EndAddress > entry->BeginAddress) {
        size = entry->EndAddress - entry->BeginAddress;
    }
    if (size > kMaxBody) size = kMaxBody;
    size = addrcascade::readable_bytes(reinterpret_cast<const void*>(builder), size);
    if (size < 16) return false;
    *out = BuilderCode{builder, reinterpret_cast<const uint8_t*>(builder), size};
    return true;
}

uint32_t read_u32(const uint8_t* p) {
    uint32_t value = 0;
    std::memcpy(&value, p, sizeof(value));
    return value;
}

// Matches of `pattern` ('x' in mask = must match, anything else = any byte). *first = first offset.
size_t find_pattern(const BuilderCode& c, const uint8_t* pattern, const char* mask, size_t len,
                    size_t* first) {
    size_t matches = 0;
    for (size_t i = 0; i + len <= c.size; ++i) {
        bool hit = true;
        for (size_t k = 0; k < len && hit; ++k) hit = mask[k] != 'x' || c.code[i + k] == pattern[k];
        if (!hit) continue;
        if (matches++ == 0) *first = i;
    }
    return matches;
}

// The value as a 32-bit immediate or displacement anywhere in the builder.
bool contains_u32(const BuilderCode& c, uint32_t value) {
    for (size_t i = 0; i + 4 <= c.size; ++i) {
        if (read_u32(c.code + i) == value) return true;
    }
    return false;
}

// The value as the operand of `mov r32, imm32` (B8+r, with or without a REX prefix before it).
bool has_mov_imm32(const BuilderCode& c, uint32_t value) {
    for (size_t i = 0; i + 5 <= c.size; ++i) {
        if (c.code[i] >= 0xB8 && c.code[i] <= 0xBF && read_u32(c.code + i + 1) == value) return true;
    }
    return false;
}

// One TLS-block offset, loaded by the builder as a `mov r32, imm32` found by `pattern`.
bool resolve_tls_offset(const BuilderCode& c, const char* name, const uint8_t* pattern,
                        const char* mask, size_t len, size_t imm_at, size_t recorded, size_t* out) {
    if (!addrcascade::fault(FAULT_CHAIN_NO_DECODE)) {
        size_t first = 0;
        const size_t matches = find_pattern(c, pattern, mask, len, &first);
        if (matches == 1) {
            const uint32_t value = read_u32(c.code + first + imm_at);
            // A TLS-block field: small and pointer-aligned. Anything else is not what this pattern means.
            if (value != 0 && value < 0x10000 && (value & 7) == 0) {
                *out = value;
                chain_note("%s +0x%X decoded%s; ", name, value,
                           value == recorded ? "" : " (recorded value is stale)");
                return true;
            }
        }
        chain_note("%s decode found %zu matches; ", name, matches);
    }
    if (has_mov_imm32(c, static_cast<uint32_t>(recorded)) && !addrcascade::fault(FAULT_CHAIN_NO_RECORD)) {
        *out = recorded;
        chain_note("%s +0x%zX recorded, still loaded by the builder; ", name, recorded);
        return true;
    }
    chain_note("%s UNRESOLVED (the builder no longer loads the recorded +0x%zX); ", name, recorded);
    return false;
}

// A writable, committed page of the sim DLL's own image: where a global pointer can live. Anything
// else (code, read-only data, another module) cannot be the capture pointer.
bool is_module_global(uintptr_t p, const addrcascade::ModuleRange& module) {
    if (p < module.base || p + sizeof(void*) > module.end) return false;
    MEMORY_BASIC_INFORMATION info{};
    if (VirtualQuery(reinterpret_cast<const void*>(p), &info, sizeof(info)) == 0) return false;
    const DWORD protect = info.Protect & 0xFF;
    return info.State == MEM_COMMIT && (protect == PAGE_READWRITE || protect == PAGE_WRITECOPY);
}

// The shared capture pointer: the one global the builder loads both as `mov rdx,[rip+X]` (48 8B 15)
// and as `mov r8,[rip+X]` (4C 8B 05). Rung 2: the recorded RVA, if a RIP-relative operand in the
// builder still points at it.
uint8_t* const* resolve_capture_ptr(HMODULE sim, const BuilderCode& c) {
    const auto base = reinterpret_cast<uintptr_t>(sim);
    addrcascade::ModuleRange module{};
    if (!addrcascade::module_range(sim, &module)) {
        chain_note("capture pointer UNRESOLVED (image range unreadable); ");
        return nullptr;
    }
    auto rip_target = [&](size_t disp_at, size_t insn_end) -> uintptr_t {
        return c.at + insn_end + static_cast<intptr_t>(static_cast<int32_t>(read_u32(c.code + disp_at)));
    };

    if (!addrcascade::fault(FAULT_CHAIN_NO_DECODE)) {
        constexpr size_t kMaxLoads = 16;
        uintptr_t via_rdx[kMaxLoads]{}, via_r8[kMaxLoads]{};
        size_t n_rdx = 0, n_r8 = 0;
        for (size_t i = 0; i + 7 <= c.size; ++i) {
            const bool rdx = c.code[i] == 0x48 && c.code[i + 1] == 0x8B && c.code[i + 2] == 0x15;
            const bool r8  = c.code[i] == 0x4C && c.code[i + 1] == 0x8B && c.code[i + 2] == 0x05;
            if (!rdx && !r8) continue;
            const uintptr_t target = rip_target(i + 3, i + 7);
            if (!is_module_global(target, module)) continue;
            if (rdx && n_rdx < kMaxLoads) via_rdx[n_rdx++] = target;
            if (r8  && n_r8  < kMaxLoads) via_r8[n_r8++]   = target;
        }
        uintptr_t found = 0;
        bool ambiguous = false;
        for (size_t a = 0; a < n_rdx; ++a) {
            bool in_r8 = false;
            for (size_t b = 0; b < n_r8 && !in_r8; ++b) in_r8 = via_r8[b] == via_rdx[a];
            if (!in_r8) continue;
            if (found == 0) found = via_rdx[a];
            else if (via_rdx[a] != found) ambiguous = true;
        }
        if (found != 0 && !ambiguous) {
            chain_note("capture pointer dll+0x%llX decoded%s; ", (unsigned long long)(found - base),
                       found - base == SHARED_CAPTURE_PTR_RVA ? "" : " (recorded RVA is stale)");
            return reinterpret_cast<uint8_t* const*>(found);
        }
        chain_note("capture pointer decode found %s; ", ambiguous ? "several" : "none");
    }

    // Any RIP-relative operand aimed at the recorded global: a 4-byte displacement followed by 0, 1,
    // 2 or 4 immediate bytes before the instruction ends.
    const uintptr_t recorded = base + SHARED_CAPTURE_PTR_RVA;
    bool referenced = false;
    for (size_t i = 0; i + 4 <= c.size && !referenced; ++i) {
        for (const size_t tail : {size_t{0}, size_t{1}, size_t{2}, size_t{4}}) {
            if (rip_target(i, i + 4 + tail) == recorded) { referenced = true; break; }
        }
    }
    if (referenced && is_module_global(recorded, module) && !addrcascade::fault(FAULT_CHAIN_NO_RECORD)) {
        chain_note("capture pointer dll+0x%llX recorded, still referenced by the builder; ",
                   (unsigned long long)SHARED_CAPTURE_PTR_RVA);
        return reinterpret_cast<uint8_t* const*>(recorded);
    }
    chain_note("capture pointer UNRESOLVED (the builder no longer references the recorded dll+0x%llX); ",
               (unsigned long long)SHARED_CAPTURE_PTR_RVA);
    return nullptr;
}

// Every struct offset large enough to need a 32-bit immediate must still appear in the builder. A
// build that dropped one has changed the layout this file walks.
bool check_builder_immediates(const BuilderCode& c) {
    struct Named { const char* name; size_t value; };
    static constexpr Named kOffsets[] = {
        {"PLAYER_STRIDE", PLAYER_STRIDE},                   {"WEAPON_SLOT_STRIDE", WEAPON_SLOT_STRIDE},
        {"SLOT_MODEL_TAG_OFF", SLOT_MODEL_TAG_OFF},         {"SOURCE_NODE_COUNT_OFF", SOURCE_NODE_COUNT_OFF},
        {"FINAL_NODE_COUNT_OFF", FINAL_NODE_COUNT_OFF},     {"FINAL_PALETTE_OFF", FINAL_PALETTE_OFF},
        {"CAPTURE_CONTEXT_STRIDE", CAPTURE_CONTEXT_STRIDE}, {"CAPTURE_PLAYER_STRIDE", CAPTURE_PLAYER_STRIDE},
        {"CAPTURE_SLOT_STRIDE", CAPTURE_SLOT_STRIDE},       {"CAPTURE_TAG_OFF", CAPTURE_TAG_OFF},
        {"CAPTURE_COUNT_OFF", CAPTURE_COUNT_OFF},           {"CAPTURE_PALETTE_OFF", CAPTURE_PALETTE_OFF},
    };
    bool all = true;
    for (const Named& offset : kOffsets) {
        if (contains_u32(c, static_cast<uint32_t>(offset.value))) continue;
        if (all) chain_note("not in this builder:");
        chain_note(" %s=0x%zX", offset.name, offset.value);
        all = false;
    }
    if (all) chain_note("struct offsets present (%zu)", sizeof(kOffsets) / sizeof(kOffsets[0]));
    return all;
}

// Resolve everything the drive reads through, from the builder at `builder`. On success the
// s_tls_* offsets and s_capture_ptr are set; on failure nothing the drive uses has changed.
bool resolve_chain(HMODULE sim, uintptr_t builder) {
    s_chain_resolution[0] = '\0';
    BuilderCode c{};
    if (!builder_code(sim, builder, &c)) {
        chain_note("the builder's code is not readable");
        return false;
    }

    // mov eax, <TLS_PLAYER_BANK_OFF> ; imul r9, rcx, PLAYER_STRIDE
    const uint32_t stride = static_cast<uint32_t>(PLAYER_STRIDE);
    const uint8_t bank_pattern[] = {0xB8, 0, 0, 0, 0, 0x4C, 0x69, 0xC9,
                                    static_cast<uint8_t>(stride), static_cast<uint8_t>(stride >> 8),
                                    static_cast<uint8_t>(stride >> 16), static_cast<uint8_t>(stride >> 24)};
    // mov r14d, <TLS_CAPTURE_CONTEXT_OFF> ; cmp eax, -1 ; je rel32
    const uint8_t context_pattern[] = {0x41, 0xBE, 0, 0, 0, 0, 0x83, 0xF8, 0xFF, 0x0F, 0x84};

    size_t bank_off = 0, context_off = 0;
    const bool bank_ok = resolve_tls_offset(c, "player bank", bank_pattern, "x????xxxxxxx",
                                            sizeof(bank_pattern), 1, TLS_PLAYER_BANK_OFF, &bank_off);
    const bool context_ok = resolve_tls_offset(c, "capture context", context_pattern, "xx????xxxxx",
                                               sizeof(context_pattern), 2, TLS_CAPTURE_CONTEXT_OFF,
                                               &context_off);
    uint8_t* const* const capture = resolve_capture_ptr(sim, c);
    const bool offsets_ok = check_builder_immediates(c);
    if (!bank_ok || !context_ok || capture == nullptr || !offsets_ok) return false;

    s_tls_player_bank_off = bank_off;
    s_tls_capture_ctx_off = context_off;
    s_capture_ptr         = capture;
    return true;
}

} // namespace

const char*   palettehook_resolution() { return s_resolution; }
std::uintptr_t palettehook_shared_capture() {
    if (s_hook_id < 0 || s_capture_ptr == nullptr) return 0;
    return reinterpret_cast<std::uintptr_t>(*s_capture_ptr);
}
bool          palettehook_installed()  { return s_hook_id >= 0; }
std::uint64_t palettehook_call_count() { return s_calls.load(std::memory_order_relaxed); }
std::uint64_t palettehook_capture_calls()   { return s_calls_capture.load(std::memory_order_relaxed); }
std::uint64_t palettehook_nocapture_calls() { return s_calls_nocapture.load(std::memory_order_relaxed); }
std::uint64_t palettehook_bank_writes()      { return s_bank_writes.load(std::memory_order_relaxed); }
void palettehook_capture_census(std::uint64_t* no_tls, std::uint64_t* no_ctx,
                                std::uint64_t* gate, std::uint64_t* mismatch) {
#if HALO_VR_DEV
    if (no_tls)   *no_tls   = s_cap_no_tls.load(std::memory_order_relaxed);
    if (no_ctx)   *no_ctx   = s_cap_no_ctx.load(std::memory_order_relaxed);
    if (gate)     *gate     = s_cap_gate.load(std::memory_order_relaxed);
    if (mismatch) *mismatch = s_cap_mismatch.load(std::memory_order_relaxed);
#else
    if (no_tls) *no_tls = 0; if (no_ctx) *no_ctx = 0;
    if (gate) *gate = 0;   if (mismatch) *mismatch = 0;
#endif
}

void palettehook_bank_census(std::uint64_t* bank0, std::uint64_t* bank1, std::uint64_t* flips) {
#if HALO_VR_DEV
    if (bank0) *bank0 = s_ctx_bank0.load(std::memory_order_relaxed);
    if (bank1) *bank1 = s_ctx_bank1.load(std::memory_order_relaxed);
    if (flips) *flips = s_ctx_bank_flips.load(std::memory_order_relaxed);
#else
    if (bank0) *bank0 = 0; if (bank1) *bank1 = 0; if (flips) *flips = 0;
#endif
}

bool palettehook_watchdog_tick(bool gameplay_active) {
    // event_happened is a LATCH -- "has this hook EVER been called" -- not "did it fire since the
    // previous tick". AddressCascade.hpp states that on the parameter itself, and the first
    // version of this function passed the per-tick delta anyway.
    //
    // The cost was not theoretical. On 2026-08-23 this exact code logged, two lines apart:
    //     "the hook installed but has NEVER been called"
    //     "hook removed -- 65527 calls seen"
    // condemning a hook that was running 65,527 times. The drive was returning early every frame
    // (the node map was rejecting this build skeleton), so the COUNT stopped changing while the
    // hook itself kept being called -- and a delta reads that as silence. The latch cannot make
    // that mistake: called once, ever, is the whole question.
    //
    // event_possible is gameplay_active, NOT "installed" -- see the header.
    return s_watchdog.tick(palettehook_installed() && gameplay_active,
                           palettehook_call_count() > 0);
}

HookInstall palettehook_install(PaletteDriveFn drive) {
    if (palettehook_installed()) return HookInstall::Installed;
    if (drive == nullptr) return HookInstall::Failed;

    HMODULE sim = GetModuleHandleA("HaloSimulation_tag_release.dll");
    if (sim == nullptr) {
        // Not an error. The simulation DLL is not loaded at the main menu or mid-load, and the
        // caller is expected to keep asking -- condemning the feature here would kill it on
        // every launch before gameplay ever started.
        std::snprintf(s_resolution, sizeof(s_resolution),
                      "waiting: HaloSimulation_tag_release.dll is not loaded yet");
        return HookInstall::WaitingForModule;
    }
    s_sim_base = reinterpret_cast<uint8_t*>(sim);

    // TLS index: prefer the PE directory (structural), fall back to the recorded slot.
    uint32_t  directory_index = 0;
    uintptr_t directory_rva   = 0;
    if (addrcascade::tls_index(sim, &directory_index, &directory_rva)) {
        s_tls_index    = directory_index;
        s_tls_index_ok = true;
    } else {
        s_tls_index    = *reinterpret_cast<const DWORD*>(s_sim_base + TLS_INDEX_RVA);
        s_tls_index_ok = true;
        API::get()->log_info("[Halo-CampE-UEVR] PALETTEARM: PE TLS directory unreadable -- using "
                             "the recorded slot at dll+0x%llX (index %u)",
                             (unsigned long long)TLS_INDEX_RVA, s_tls_index);
    }

    // Rung 1: scan. A unique match is the only acceptable result -- two matches means the
    // signature no longer identifies one function and picking the first is a coin toss.
    const addrcascade::Signature sig{kBuildSig, kBuildMask, sizeof(kBuildSig)};
    uintptr_t target = 0;
    const addrcascade::ScanResult scan = addrcascade::scan_signature(sim, sig);
    if (scan.unique() && !addrcascade::fault(1)) {
        target = scan.address;
        std::snprintf(s_resolution, sizeof(s_resolution),
                      "signature, unique match at dll+0x%llX",
                      (unsigned long long)(target - reinterpret_cast<uintptr_t>(sim)));
    } else {
        // Rung 2: the recorded RVA -- but only if the prologue really is there. Without that check
        // this is just "hook whatever lives at 0x46EC20", which succeeds on any readable address.
        const uintptr_t candidate = reinterpret_cast<uintptr_t>(sim) + FP_WEAPON_BUILD_RVA;
        const bool bytes_match =
            addrcascade::readable_bytes(reinterpret_cast<const void*>(candidate),
                                        sizeof(kBuildSig)) >= sizeof(kBuildSig) &&
            std::memcmp(reinterpret_cast<const void*>(candidate), kBuildSig,
                        sizeof(kBuildSig)) == 0 &&
            !addrcascade::fault(2);
        if (bytes_match) {
            target = candidate;
            std::snprintf(s_resolution, sizeof(s_resolution),
                          "recorded RVA dll+0x%llX, prologue verified (scan found %llu matches)",
                          (unsigned long long)FP_WEAPON_BUILD_RVA,
                          (unsigned long long)scan.matches);
        } else {
            std::snprintf(s_resolution, sizeof(s_resolution),
                          "UNRESOLVED -- scan found %llu matches and dll+0x%llX does not hold "
                          "the prologue. This build has moved the builder.",
                          (unsigned long long)scan.matches,
                          (unsigned long long)FP_WEAPON_BUILD_RVA);
            API::get()->log_info("[Halo-CampE-UEVR] PALETTEARM: %s Arms stay stock.", s_resolution);
            return HookInstall::Failed;
        }
    }

    // The TLS offsets, capture pointer and struct offsets, from the builder just resolved. A drive
    // reading a moved field writes nothing useful (and writing the live slot without the capture
    // banks is invisible, see the capture-chain note), so without all of them the hook is not
    // installed at all.
    if (!resolve_chain(sim, target)) {
        API::get()->log_info("[Halo-CampE-UEVR] PALETTEARM: builder chain UNRESOLVED -- %s. "
                             "Arms stay stock.", s_chain_resolution);
        return HookInstall::Failed;
    }

    s_drive = drive;
    const int id = API::get()->param()->functions->register_inline_hook(
        reinterpret_cast<void*>(target), reinterpret_cast<void*>(&hooked_build),
        reinterpret_cast<void**>(&s_original));
    if (id < 0 || s_original == nullptr) {
        s_drive = nullptr;
        API::get()->log_info("[Halo-CampE-UEVR] PALETTEARM: register_inline_hook FAILED (id=%d) on "
                             "0x%llX -- arms stay stock", id, (unsigned long long)target);
        return HookInstall::Failed;
    }

    s_hook_id = id;
    s_watchdog.reset();
    API::get()->log_info("[Halo-CampE-UEVR] PALETTEARM: hook installed on 0x%llX via %s (id=%d). "
                         "INSTALLED IS NOT RUNNING -- watch for the first-call line.",
                         (unsigned long long)target, s_resolution, id);
    API::get()->log_info("[Halo-CampE-UEVR] PALETTEARM: builder chain resolved -- %s", s_chain_resolution);
    return HookInstall::Installed;
}

void palettehook_uninstall() {
    s_drive = nullptr;
    if (s_hook_id >= 0) {
        API::get()->param()->functions->unregister_inline_hook(s_hook_id);
        s_hook_id = -1;
        s_original = nullptr;
        API::get()->log_info("[Halo-CampE-UEVR] PALETTEARM: hook removed (%llu calls seen)",
                             (unsigned long long)palettehook_call_count());
    }
}

} // namespace halo::palettearm
