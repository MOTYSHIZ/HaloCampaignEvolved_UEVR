#include "core/reload/Magazine.hpp"

#include "Rig.hpp"        // fp_weapon_actor
#include "UeObject.hpp"   // RIG_PARAM_BUF, uobject_slot_valid, class_name_of, narrow
#include "uevr/API.hpp"

#include <Windows.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>

using uevr::API;

namespace halo {

namespace {

// A reflected field: where it sits and how to read it. kind: 1 int32, 4 byte/enum, 5 float,
// 7 bool (a byte and its mask). Anything else is left unread (kind 0).
struct Field { int32_t off = -1; int kind = 0; uint8_t mask = 0xFF; };

Field field_from(API::FProperty* p) {
    Field f;
    if (p == nullptr || p->get_class() == nullptr) return f;
    const std::wstring tn = p->get_class()->get_name();
    f.off = p->get_offset();
    if      (tn == L"IntProperty")   f.kind = 1;
    else if (tn == L"ByteProperty" || tn == L"EnumProperty") f.kind = 4;
    else if (tn == L"FloatProperty") f.kind = 5;
    else if (tn == L"BoolProperty") {
        auto* bp = static_cast<API::FBoolProperty*>(p);
        f.kind = 7; f.off += (int32_t)bp->get_byte_offset(); f.mask = (uint8_t)bp->get_byte_mask();
    } else f.off = -1;
    return f;
}

bool  read_int(const uint8_t* base, const Field& f, int* out) {
    if (f.off < 0) return false;
    if (f.kind == 1) { *out = *reinterpret_cast<const int32_t*>(base + f.off); return true; }
    if (f.kind == 4) { *out = base[f.off]; return true; }
    return false;
}
float read_float(const uint8_t* base, const Field& f) { return (f.off >= 0 && f.kind == 5) ? *reinterpret_cast<const float*>(base + f.off) : 0.0f; }
bool  read_bool(const uint8_t* base, const Field& f)  { return f.off >= 0 && f.kind == 7 && (base[f.off] & f.mask) != 0; }

struct Layout {
    bool ok = false;
    API::UFunction* fn = nullptr;
    int32_t parms = 0;
    Field index, result;
    int32_t ret = -1;
    Field loaded, loaded_max, reserve, reserve_max, timer, reloading, can_fire;
};
Layout s_l;
thread_local bool t_self = false;         // our own read: the presentation hook leaves it alone
API::UClass* s_failed_class = nullptr;   // the last class the resolve failed on: not retried
int  s_failures = 0;                      // classes tried and failed; the resolve gives up at 4
bool s_said_insane = false;

// The call and the struct, by name, once. A class that lacks the function (not a BlamWeaponComponent)
// is remembered and skipped; four different failures and the read is off for the session.
bool resolve(API::UObject* comp) {
    if (s_l.ok) return true;
    if (s_failures >= 4) return false;
    auto* cls = comp->get_class();
    if (cls == nullptr || cls == s_failed_class) return false;
    auto fail = [&](const char* why) {
        s_failed_class = cls; ++s_failures; s_l = Layout{};
        API::get()->log_error("[Halo-CampE-UEVR] MAGAZINE: %s on %s -- the reload code reads no round count%s",
                              why, narrow(class_name_of(comp)).c_str(), s_failures >= 4 ? " (given up for this session)" : "");
        return false;
    };
    auto* fn = cls->find_function(L"GetMagazine");
    if (fn == nullptr) return fail("GetMagazine not found");
    const int32_t parms = fn->get_properties_size();
    if (parms <= 0 || parms > (int32_t)RIG_PARAM_BUF) return fail("GetMagazine's parameters do not fit the call buffer");
    auto* pret = fn->find_property(L"ReturnValue");
    if (pret == nullptr || pret->get_class() == nullptr || pret->get_class()->get_name() != L"StructProperty") return fail("GetMagazine returns no struct");
    auto* rs = static_cast<API::FStructProperty*>(pret)->get_struct();
    if (rs == nullptr || pret->get_offset() < 0 || pret->get_offset() + rs->get_properties_size() > parms) return fail("GetMagazine's return struct does not fit its parameters");
    Layout l;
    l.fn = fn; l.parms = parms; l.ret = pret->get_offset();
    l.index  = field_from(fn->find_property(L"MagazineIndex"));
    l.result = field_from(fn->find_property(L"GetResult"));
    l.loaded      = field_from(rs->find_property(L"RoundsLoaded"));
    l.loaded_max  = field_from(rs->find_property(L"RoundsLoadedMaximum"));
    l.reserve     = field_from(rs->find_property(L"RoundsInventory"));
    l.reserve_max = field_from(rs->find_property(L"RoundsInventoryMaximum"));
    l.timer       = field_from(rs->find_property(L"ReloadTimer"));
    l.reloading   = field_from(rs->find_property(L"bReloading"));
    l.can_fire    = field_from(rs->find_property(L"bCanFire"));
    if (l.loaded.kind != 1 || l.loaded_max.kind != 1 || l.reserve.kind != 1) return fail("FBlamWeaponMagazine's round counts are missing or not ints");
    l.ok = true;
    s_l = l;
    API::get()->log_info("[Halo-CampE-UEVR] MAGAZINE: GetMagazine resolved on %s (parms %d, return @%d: loaded @%d/%d, reserve @%d/%d, timer @%d, reloading @%d, canfire @%d, index @%d, result @%d)",
                         narrow(class_name_of(comp)).c_str(), parms, l.ret, l.loaded.off, l.loaded_max.off, l.reserve.off, l.reserve_max.off,
                         l.timer.off, l.reloading.off, l.can_fire.off, l.index.off, l.result.off);
    return true;
}

} // namespace

API::UObject* magazine_held_component() {
    auto* actor = fp_weapon_actor();
    if (actor == nullptr) return nullptr;
    auto** pp = actor->get_property_data<API::UObject*>(L"BlamWeapon");
    if (pp == nullptr || IsBadReadPtr(pp, sizeof(void*))) return nullptr;
    API::UObject* c = *pp;
    return (c != nullptr && uobject_slot_valid(c)) ? c : nullptr;
}

bool magazine_read(API::UObject* comp, MagazineRead* out) {
    if (out == nullptr) return false;
    *out = MagazineRead{};
    if (comp == nullptr || !resolve(comp)) return false;
    alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
    if (s_l.index.kind == 4) p[s_l.index.off] = 0;   // the primary magazine
    t_self = true;
    comp->process_event(s_l.fn, p);
    t_self = false;
    const uint8_t* r = p + s_l.ret;
    MagazineRead m;
    read_int(r, s_l.loaded, &m.loaded);
    read_int(r, s_l.loaded_max, &m.loaded_max);
    read_int(r, s_l.reserve, &m.reserve);
    read_int(r, s_l.reserve_max, &m.reserve_max);
    m.reload_timer = read_float(r, s_l.timer);
    m.reloading = read_bool(r, s_l.reloading);
    m.can_fire  = read_bool(r, s_l.can_fire);
    read_int(p, s_l.result, &m.result);
    // A count no weapon carries is not a count: the call answered something else.
    const bool sane = m.loaded >= 0 && m.loaded <= 10000 && m.loaded_max >= 0 && m.loaded_max <= 10000
                   && m.reserve >= 0 && m.reserve <= 100000 && m.reserve_max >= 0 && m.reserve_max <= 100000
                   && (m.loaded <= m.loaded_max + 1 || m.loaded_max == 0);   // no magazine: not a count, not an error
    if (!sane) {
        if (!s_said_insane) {
            s_said_insane = true;
            API::get()->log_error("[Halo-CampE-UEVR] MAGAZINE: implausible read (loaded %d/%d reserve %d/%d result %d) -- treated as no count",
                                  m.loaded, m.loaded_max, m.reserve, m.reserve_max, m.result);
        }
        return false;
    }
    m.ok = true;
    m.magazine = m.loaded_max > 0;
    *out = m;
    return true;
}

bool magazine_held(MagazineRead* out) {
    return magazine_read(magazine_held_component(), out);
}

// ================================================================================================
// THE PRESENTED COUNT
namespace {

std::atomic<bool>    s_pr_on{false};
std::atomic<int32_t> s_pr_datum{-1};
std::atomic<int>     s_pr_loaded{0}, s_pr_reserve{0};
std::atomic<DWORD>   s_pr_tid{0};      // the game thread: the only thread the hook rewrites on
bool                 s_pr_hooked = false;

// The components seen through the hook for the current datum, and whether each is the held weapon's.
// Game thread only (the hook checks the thread first). Cleared whenever the datum changes.
struct Seen { API::UObject* obj; bool match; };
constexpr int kSeen = 8;
Seen s_seen[kSeen]{};
int  s_seen_n = 0;
int32_t s_seen_datum = -1;

// The Blam datum of the weapon a component belongs to: its owning actor's
// BlamObjectSynchronization.BlamObjectIndex (the same read the reload engine publishes the held
// datum from). -1 when the chain does not resolve.
int32_t component_datum(API::UObject* comp) {
    auto* actor = comp->get_outer();
    if (actor == nullptr || !uobject_slot_valid(actor)) return -1;
    auto** pc = actor->get_property_data<API::UObject*>(L"BlamObjectSynchronization");
    if (pc == nullptr || IsBadReadPtr(pc, sizeof(void*)) || *pc == nullptr || !uobject_slot_valid(*pc)) return -1;
    auto* p = (*pc)->get_property_data<int32_t>(L"BlamObjectIndex");
    if (p == nullptr || IsBadReadPtr(p, sizeof(int32_t))) return -1;
    return *p;
}

bool seen_match(API::UObject* obj, int32_t datum) {
    if (datum != s_seen_datum) { s_seen_n = 0; s_seen_datum = datum; }
    for (int i = 0; i < s_seen_n; ++i) if (s_seen[i].obj == obj) return s_seen[i].match;
    const bool match = datum != -1 && component_datum(obj) == datum;
    if (s_seen_n < kSeen) s_seen[s_seen_n++] = Seen{obj, match};
    return match;
}

void write_int(uint8_t* base, const Field& f, int v) {
    if (f.off >= 0 && f.kind == 1) *reinterpret_cast<int32_t*>(base + f.off) = v;
}

void present_post(API::UFunction*, API::UObject* obj, void*, void* result) {
    if (t_self || result == nullptr || obj == nullptr) return;
    if (!s_pr_on.load(std::memory_order_relaxed)) return;
    if (GetCurrentThreadId() != s_pr_tid.load(std::memory_order_relaxed)) return;
    if (!seen_match(obj, s_pr_datum.load(std::memory_order_relaxed))) return;
    uint8_t* r = static_cast<uint8_t*>(result);
    write_int(r, s_l.loaded, s_pr_loaded.load(std::memory_order_relaxed));
    write_int(r, s_l.reserve, s_pr_reserve.load(std::memory_order_relaxed));
}

// A multicast delegate's bound handlers, called the way its Broadcast calls them: each entry names an
// object (by its object-array index) and a function (by name), and the function is called with a
// zeroed parameter block (MagazineIndex 0, DeltaRounds 0, reason 0 for the rounds-changed events).
// FMulticastScriptDelegate is one TArray<FScriptDelegate>, and an FScriptDelegate is a weak object
// pointer (index, serial) followed by the function's FName: 16 bytes. Every entry is checked before
// use -- the index must name a live object whose class has a function of that name -- so a layout
// that differs on some build calls nothing.
int broadcast(API::UObject* comp, const wchar_t* prop_name, std::string* names) {
    auto* cls = comp->get_class();
    auto* prop = cls ? cls->find_property(prop_name) : nullptr;
    if (prop == nullptr || prop->get_class() == nullptr || prop->get_class()->get_name().find(L"MulticastInlineDelegateProperty") == std::wstring::npos) return 0;
    struct TArr { const uint8_t* data; int32_t num; int32_t max; };
    const auto* a = reinterpret_cast<const TArr*>(reinterpret_cast<const uint8_t*>(comp) + prop->get_offset());
    if (IsBadReadPtr(a, sizeof(TArr)) || a->num <= 0 || a->num > 32 || a->max < a->num || a->data == nullptr) return 0;
    constexpr int kStride = 16;
    if (IsBadReadPtr(a->data, (size_t)a->num * kStride)) return 0;
    // Copied first: a handler may bind or unbind and reallocate the list under us.
    uint8_t copy[32 * kStride];
    const int n = a->num;
    memcpy(copy, a->data, (size_t)n * kStride);
    auto* arr = API::get()->get_uobject_array();
    if (arr == nullptr) return 0;
    int ran = 0;
    for (int i = 0; i < n; ++i) {
        const uint8_t* e = copy + i * kStride;
        const int32_t idx = *reinterpret_cast<const int32_t*>(e);
        if (idx < 0 || idx >= arr->get_object_count()) continue;
        auto* o = static_cast<API::UObject*>(arr->get_object(idx));
        if (o == nullptr || !uobject_slot_valid(o)) continue;
        const std::wstring fname = reinterpret_cast<const API::FName*>(e + 8)->to_string();
        auto* ocls = o->get_class();
        auto* fn = ocls ? ocls->find_function(fname.c_str()) : nullptr;
        if (fn == nullptr || fn->get_properties_size() > (int32_t)RIG_PARAM_BUF) continue;
        alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
        o->process_event(fn, p);
        ++ran;
        if (names != nullptr && names->size() < 400) { *names += ' '; *names += narrow(class_name_of(o)); *names += ':'; *names += narrow(fname); }
    }
    return ran;
}

// THE HUD'S OWN REFRESH. The weapon component's rounds-changed delegates reach only the weapon actors
// (measured: one handler each, on BP_FP_*_WeaponActor and BP_*_WeaponActor), while the HUD cradle and the
// reticle listen to the HUD data asset, which the component feeds through a native binding no broadcast of
// ours reaches. So their own events are called: WBP_WeaponCradle_C OnRoundsLoadedChanged and
// WBP_FirstPersonReticle_C OnRoundsChanged. Both re-read GetMagazine, which the hook answers.
// ONE CRADLE EVENT, NOT TWO. Read from the cradle's bytecode: OnRoundsLoadedChanged runs UpdateAmmoText +
// UpdateAmmoImage and nothing else, and UpdateAmmoText draws BOTH numbers (rounds and reserve) from one
// GetMagazine. OnRoundInventoryChanged runs the same two and then drives the "+N" pickup banner from its
// parameters: called with them zeroed it STOPS the banner, so a refresh of ours after every ammo pickup cut
// the game's own pickup banner off.
// The widgets are found through UWidgetBlueprintLibrary::GetAllWidgetsOfClass (the engine's own lookup,
// limited to this world's user widgets: no walk of the object array), filtered by class name and cached.
// THE CACHE GOES STALE WITHOUT DYING: the game builds a new WBP_HUD_Main mid-level (seven in one co-op
// Firefight session, two of them alive at once), and the old one's widgets stay valid objects until garbage
// collection. A cache that was looked for again only once every widget in it had died kept refreshing the
// old, unseen cradle; the one on screen then redrew only on the game's own events (a shot, a pickup, the
// game's reload), each read through the hook BEFORE that tick's count had been taken -- the counter one action
// behind. So while the count is presented the widgets are looked for again every 2 s (hud_poll), each find
// keeps the slots of the widgets it finds again, and a widget new to the cache is refreshed at once.
struct HudWidget { TrackedObject w; bool cradle; int tint = -1; };   // tint: what magazine_hud_tint last set (-1 = never)
// ROOM FOR THE OLD HUDS TOO. A rebuilt HUD's predecessor stays a live widget until garbage collection and is
// still returned by the lookup, so several HUDs' widgets can be alive at once. A cache that filled with old ones
// left the visible cradle out: the counter one action behind again. 64 is far past anything measured (two HUDs,
// four widgets); the refresh walks only the slots in use, so the extra room costs nothing until it is needed.
constexpr int kHud = 64;
HudWidget s_hud[kHud];
int       s_hud_n = 0;          // slots in use: the high-water mark (a dead or dropped slot reads nullptr)
uint64_t  s_hud_find_ms = 0;
int       s_tint_want = 0;      // what magazine_hud_tint was last asked for: a cradle found later gets it too

int hud_live() {
    int n = 0;
    for (int i = 0; i < s_hud_n; ++i) if (s_hud[i].w.get() != nullptr) ++n;
    return n;
}
bool hud_cradle_live() {
    for (int i = 0; i < s_hud_n; ++i) if (s_hud[i].cradle && s_hud[i].w.get() != nullptr) return true;
    return false;
}

void hud_tint_apply(HudWidget& h, int want);   // below, with magazine_hud_tint

// Looks for the HUD widgets of this world. Widgets already cached keep their slot (the reserve restyle keys
// its "as the game drew it" record on the slot); a cached widget the lookup no longer returns is dropped; new
// ones take free slots and are marked in `added` (by slot), which the caller refreshes. Returns how many are
// new. A failed lookup leaves the cache as it was and returns 0.
int hud_find(bool added[kHud] = nullptr) {
    static API::UClass* s_lib = nullptr; static API::UFunction* s_fn = nullptr; static API::UClass* s_uw = nullptr;
    static bool s_tried = false;
    if (added != nullptr) for (int i = 0; i < kHud; ++i) added[i] = false;
    if (!s_tried) {
        s_tried = true;
        s_lib = API::get()->find_uobject<API::UClass>(L"Class /Script/UMG.WidgetBlueprintLibrary");
        s_uw  = API::get()->find_uobject<API::UClass>(L"Class /Script/UMG.UserWidget");
        s_fn  = s_lib ? s_lib->find_function(L"GetAllWidgetsOfClass") : nullptr;
        if (s_fn == nullptr || s_uw == nullptr)
            API::get()->log_error("[Halo-CampE-UEVR] MAGAZINE: no GetAllWidgetsOfClass -- the HUD redraws only on the game's own events");
    }
    if (s_fn == nullptr || s_uw == nullptr) return 0;
    auto* cdo = s_lib->get_class_default_object();
    auto* pc = API::get()->get_player_controller(0);
    if (cdo == nullptr || pc == nullptr) return 0;
    auto* p_ctx = s_fn->find_property(L"WorldContextObject");
    auto* p_out = s_fn->find_property(L"FoundWidgets");
    auto* p_cls = s_fn->find_property(L"WidgetClass");
    if (p_ctx == nullptr || p_out == nullptr || p_cls == nullptr || s_fn->get_properties_size() > (int32_t)RIG_PARAM_BUF) return 0;
    alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
    *reinterpret_cast<API::UObject**>(p + p_ctx->get_offset()) = pc;
    *reinterpret_cast<API::UClass**>(p + p_cls->get_offset()) = s_uw;   // TopLevelOnly stays false
    cdo->process_event(s_fn, p);
    struct TArr { API::UObject** data; int32_t num; int32_t max; };
    auto* a = reinterpret_cast<TArr*>(p + p_out->get_offset());
    // This lookup's HUD widgets, in the order the engine returned them.
    API::UObject* found[kHud]; int32_t found_idx[kHud]; bool found_cradle[kHud]; int nf = 0;
    int seen = 0;
    if (a->data != nullptr && a->num > 0 && a->num < 100000 && !IsBadReadPtr(a->data, (size_t)a->num * sizeof(void*))) {
        seen = a->num;
        for (int32_t i = 0; i < a->num; ++i) {
            auto* w = a->data[i];
            if (w == nullptr || !uobject_slot_valid(w)) continue;
            const std::wstring cn = class_name_of(w);
            const bool cradle = cn == L"WBP_WeaponCradle_C";
            if (!cradle && cn != L"WBP_FirstPersonReticle_C") continue;
            const int32_t idx = uobject_slot_index(w);
            if (idx < 0) continue;
            if (nf >= kHud) {
                static bool s_full_said = false;
                if (!s_full_said) {
                    s_full_said = true;
                    API::get()->log_error("[Halo-CampE-UEVR] MAGAZINE: more than %d HUD ammo widgets alive at once -- the rest are not refreshed, and a counter may lag one action", kHud);
                }
                break;
            }
            found[nf] = w; found_idx[nf] = idx; found_cradle[nf] = cradle; ++nf;
        }
    }
    if (a->data != nullptr) { if (auto* fm = API::FMalloc::get()) fm->free(a->data); }
    // Keep what is found again in its slot; drop what is not.
    bool kept[kHud] = {};
    for (int s = 0; s < s_hud_n; ++s) {
        auto* w = s_hud[s].w.get();
        int hit = -1;
        for (int k = 0; k < nf && w != nullptr; ++k) if (found[k] == w) { hit = k; break; }
        if (hit >= 0) kept[hit] = true;
        else if (w != nullptr) {
            // Still alive but no longer listed: put back the white it had before a tint of ours, in case it shows.
            if (s_hud[s].tint > 0) hud_tint_apply(s_hud[s], 0);
            s_hud[s].w.set_at(nullptr, -1);
        }
    }
    // The new ones into free slots.
    int fresh = 0;
    for (int k = 0; k < nf; ++k) {
        if (kept[k]) continue;
        int s = 0;
        while (s < s_hud_n && s_hud[s].w.get() != nullptr) ++s;
        if (s >= kHud) break;
        if (s == s_hud_n) ++s_hud_n;
        s_hud[s].w.set_at(found[k], found_idx[k]); s_hud[s].cradle = found_cradle[k]; s_hud[s].tint = -1;
        if (added != nullptr) added[s] = true;
        ++fresh;
        // The empty-chamber tint is set on change only, so a cradle that turns up while it is on gets it here.
        if (found_cradle[k] && s_tint_want != 0) hud_tint_apply(s_hud[s], s_tint_want);
    }
    while (s_hud_n > 0 && s_hud[s_hud_n - 1].w.get() == nullptr) --s_hud_n;
    static int s_said = 0;
    if (s_said < 4 || (fresh > 0 && s_said < 24)) {
        ++s_said;
        int nc = 0, nr = 0;
        for (int i = 0; i < s_hud_n; ++i) if (s_hud[i].w.get() != nullptr) { if (s_hud[i].cradle) ++nc; else ++nr; }
        API::get()->log_info("[Halo-CampE-UEVR] MAGAZINE: HUD widgets: %d cradle(s), %d reticle(s) among %d user widgets (%d new)", nc, nr, seen, fresh);
    }
    return fresh;
}

// The refresh events of one cached widget. Returns the number of events run.
int hud_refresh_one(HudWidget& h) {
    auto* w = h.w.get();
    if (w == nullptr) return 0;
    auto* cls = w->get_class(); if (cls == nullptr) return 0;
    auto* fn = cls->find_function(h.cradle ? L"OnRoundsLoadedChanged" : L"OnRoundsChanged");
    if (fn == nullptr || fn->get_properties_size() > (int32_t)RIG_PARAM_BUF) return 0;
    alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};   // MagazineIndex 0, no delta, reason 0
    w->process_event(fn, p);
    return 1;
}

int hud_refresh() {
    if (hud_live() == 0) {
        const uint64_t now = GetTickCount64();
        if (s_hud_find_ms != 0 && now - s_hud_find_ms < 2000) return 0;
        s_hud_find_ms = now;
        hud_find();
    }
    int ran = 0;
    for (int i = 0; i < s_hud_n; ++i) ran += hud_refresh_one(s_hud[i]);
    return ran;
}

// While the count is presented: the HUD looked for again every 2 s, and anything new refreshed at once, so a
// HUD the game rebuilt shows our count without waiting for the next change of it.
void hud_poll() {
    const uint64_t now = GetTickCount64();
    if (s_hud_find_ms != 0 && now - s_hud_find_ms < 2000) return;
    s_hud_find_ms = now;
    bool added[kHud];
    if (hud_find(added) == 0) return;
    for (int i = 0; i < s_hud_n; ++i) if (added[i]) hud_refresh_one(s_hud[i]);
}

} // namespace

void magazine_present(bool on, int32_t datum, int loaded, int reserve) {
    s_pr_tid.store(GetCurrentThreadId(), std::memory_order_relaxed);
    s_pr_datum.store(datum, std::memory_order_relaxed);
    s_pr_loaded.store(loaded, std::memory_order_relaxed);
    s_pr_reserve.store(reserve, std::memory_order_relaxed);
    s_pr_on.store(on, std::memory_order_relaxed);
    if (on && s_pr_hooked) hud_poll();
    if (!on || s_pr_hooked || !s_l.ok || s_l.fn == nullptr) return;
    s_pr_hooked = true;
    const bool ok = s_l.fn->hook_ptr(nullptr, &present_post);
    API::get()->log_info("[Halo-CampE-UEVR] MAGAZINE: presentation hook on GetMagazine %s", ok ? "installed" : "REFUSED -- the counters show the game's count");
}

bool magazine_presenting() { return s_pr_on.load(std::memory_order_relaxed) && s_pr_hooked; }

// THE "NOTHING CHAMBERED" TINT (user 2026-11-12): a magazine in (or shells in the tube) with nothing in
// the chamber is a gun that will not fire until it is racked, and the counter alone cannot say so -- it
// shows the rounds that are there. The cradle widget is tinted through UUserWidget::SetColorAndOpacity,
// on change only, and back to white when the round is chambered.
namespace {
void hud_tint_apply(HudWidget& h, int want) {
    auto* w = h.w.get();
    if (!h.cradle || w == nullptr || h.tint == want) return;
    auto* cls = w->get_class(); if (cls == nullptr) return;
    auto* fn = cls->find_function(L"SetColorAndOpacity");
    if (fn == nullptr || fn->get_properties_size() > (int32_t)RIG_PARAM_BUF) { h.tint = want; return; }
    auto* prop = fn->find_property(L"InColorAndOpacity");
    if (prop == nullptr) { h.tint = want; return; }
    alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
    float* c = reinterpret_cast<float*>(p + prop->get_offset());
    // YELLOW OVER CYAN AND GREEN. The tint MULTIPLIES the widget's own colours, so it can only scale
    // what each part already has. The cradle's art is not one colour: measured from a headset capture
    // under the old (4, 0.9, 0.15) tint (2026-11-15), the grenade and infinity icons have red >= 0.25
    // (linear) and came out amber-yellow, while the weapon icon and ammo bars have red ~0.04 and came
    // out lime green. A red gain of 26 brings the bars to ~0.94 red, the icons clip at 1, and green at
    // 0.8 puts both on the same yellow.
    if (want != 0) { c[0] = 26.0f; c[1] = 0.8f; c[2] = 0.15f; c[3] = 1.0f; }   // the chamber is empty
    else           { c[0] = 1.0f; c[1] = 1.0f;  c[2] = 1.0f;  c[3] = 1.0f; }
    w->process_event(fn, p);
    h.tint = want;
}
}  // namespace

void magazine_hud_tint(bool warn) {
    const int want = warn ? 1 : 0;
    s_tint_want = want;
    if (!hud_cradle_live()) {
        if (!warn) return;   // nothing tinted, nothing to undo
        const uint64_t now = GetTickCount64();
        if (s_hud_find_ms != 0 && now - s_hud_find_ms < 2000) return;
        s_hud_find_ms = now;
        hud_find();   // a cradle it adds is tinted there
    }
    for (int i = 0; i < s_hud_n; ++i) hud_tint_apply(s_hud[i], want);
}

// ---- THE RESERVE NUMBER, READABLE (hudreservescale; user 2026-11-28: "so hard to read reserve ammo in the HUD"). The
// cradle draws the reserve (MaxAmmoCountTextBlock) small and dim beside the rounds (CurrentAmmoCountTextBlock); in
// the headset it is a faint smudge. It takes the rounds' colour and opacity and is scaled up, growing away from the
// rounds (pivot at its left edge). Checked every 500 ms and written only where it differs (the cradle's own updates may
// recolour it); 0 puts back what was there. No walk: the widgets are the cached ones, the fields are its variables.
namespace {
API::FProperty* mz_prop(API::UObject* o, const wchar_t* name) {
    for (API::UStruct* c = o != nullptr ? o->get_class() : nullptr; c != nullptr; c = c->get_super_struct())
        if (auto* p = c->find_property(name)) return p;
    return nullptr;
}
API::UObject* mz_obj_field(API::UObject* o, const wchar_t* name) {
    auto* p = mz_prop(o, name);
    if (p == nullptr || p->get_offset() <= 0) return nullptr;
    auto* v = *reinterpret_cast<API::UObject**>(reinterpret_cast<uint8_t*>(o) + p->get_offset());
    return v != nullptr && uobject_slot_valid(v) ? v : nullptr;
}
int32_t mz_struct_size(API::FProperty* p) {
    auto* c = p != nullptr ? p->get_class() : nullptr;
    if (c == nullptr || c->get_name() != L"StructProperty") return 0;
    auto* st = static_cast<API::FStructProperty*>(p)->get_struct();
    return st != nullptr ? st->get_struct_size() : 0;
}
// A one-argument call: the argument's bytes at its parameter's offset, the rest zero. need_struct > 0: the parameter
// must be a struct of at least that many bytes, or nothing is called (the bytes would spill into the next parameter).
bool mz_call1(API::UObject* o, const wchar_t* fname, const wchar_t* arg, const void* v, size_t n, int32_t need_struct = 0) {
    auto* cls = o->get_class(); if (cls == nullptr) return false;
    auto* fn = cls->find_function(fname);
    if (fn == nullptr || fn->get_properties_size() > (int32_t)RIG_PARAM_BUF) return false;
    auto* pr = fn->find_property(arg);
    if (pr == nullptr || pr->get_offset() < 0 || pr->get_offset() + (int)n > (int)RIG_PARAM_BUF) return false;
    if (need_struct > 0 && mz_struct_size(pr) < need_struct) return false;
    alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
    memcpy(p + pr->get_offset(), v, n);
    o->process_event(fn, p);
    return true;
}
// FVector2D: doubles on UE5, floats on an older engine -- by the parameter struct's size.
bool mz_set_vec2(API::UObject* o, const wchar_t* fname, const wchar_t* arg, double x, double y) {
    auto* cls = o->get_class(); if (cls == nullptr) return false;
    auto* fn = cls->find_function(fname);
    auto* pr = fn != nullptr ? fn->find_property(arg) : nullptr;
    const int32_t sz = mz_struct_size(pr);
    if (sz == 16) { const double v[2] = {x, y}; return mz_call1(o, fname, arg, v, sizeof(v)); }
    if (sz == 8)  { const float v[2] = {(float)x, (float)y}; return mz_call1(o, fname, arg, v, sizeof(v)); }
    return false;
}
// The text block's look: its FSlateColor (UE 5.5: the specified colour, 16 bytes, then ColorUseRule at byte 16 and
// ColorTableId at byte 17; the linked colour after them stays null) and its render opacity.
struct SlateLook { float col[4] = {1, 1, 1, 1}; uint8_t rule = 0; uint8_t table = 0; float opacity = 1.0f; };
struct ReserveLook {
    TrackedObject tb;                // the reserve text block this was taken from: a recycled object reads as new
    SlateLook orig;                  // as the game had it, to put back
    double scale0[2] = {1.0, 1.0};   // its render scale and pivot as the game had them, to put back...
    double pivot0[2] = {0.5, 0.5};
    bool xf_ok = false;              // ...if they could be read (else the engine's defaults go back)
    float scale = 1.0f;              // the scale we last set (1 = untouched, -1 = unreadable, never touched)
    bool touched = false;            // colour, opacity, pivot or scale written: what to put back at 0
};
ReserveLook s_rl[kHud];
uint64_t s_rl_at = 0;
uint64_t s_rl_wait_ms = 2000;        // the wait between looks for a cradle while none is found: doubles up to 10 s
bool mz_read_look(API::UObject* tb, SlateLook* l) {
    auto* pc = mz_prop(tb, L"ColorAndOpacity");
    auto* po = mz_prop(tb, L"RenderOpacity");
    if (pc == nullptr || po == nullptr || mz_struct_size(pc) < 20) return false;
    const uint8_t* b = reinterpret_cast<const uint8_t*>(tb);
    memcpy(l->col, b + pc->get_offset(), 16);
    l->rule  = b[pc->get_offset() + 16];
    l->table = b[pc->get_offset() + 17];
    memcpy(&l->opacity, b + po->get_offset(), sizeof(float));
    return std::isfinite(l->col[0]) && std::isfinite(l->col[3]) && std::isfinite(l->opacity);
}
// True when both calls landed; *any: at least one did (something now needs putting back).
bool mz_write_look(API::UObject* tb, const SlateLook& l, bool* any) {
    uint8_t sc[20] = {0};
    memcpy(sc, l.col, 16); sc[16] = l.rule; sc[17] = l.table;
    const bool c = mz_call1(tb, L"SetColorAndOpacity", L"InColorAndOpacity", sc, sizeof(sc), 20);
    float op = l.opacity;
    const bool o = mz_call1(tb, L"SetRenderOpacity", L"InOpacity", &op, sizeof(op));
    if (any != nullptr) *any = c || o;
    return c && o;
}
// A reflected FVector2D `off` bytes into `b`: doubles on UE5, floats on an older engine, by the struct's size.
bool mz_read_vec2(const uint8_t* b, int32_t off, API::FProperty* p, double out[2]) {
    const int32_t sz = mz_struct_size(p);
    if (sz == 16) memcpy(out, b + off, 16);
    else if (sz == 8) { float f[2]; memcpy(f, b + off, 8); out[0] = f[0]; out[1] = f[1]; }
    else return false;
    return std::isfinite(out[0]) && std::isfinite(out[1]);
}
// UWidget's RenderTransform.Scale and RenderTransformPivot, as the game set them.
bool mz_read_xform(API::UObject* tb, double scale[2], double pivot[2]) {
    auto* pt = mz_prop(tb, L"RenderTransform");
    auto* pp = mz_prop(tb, L"RenderTransformPivot");
    const int32_t tsz = mz_struct_size(pt);
    if (tsz <= 0 || pp == nullptr) return false;
    auto* st = static_cast<API::FStructProperty*>(pt)->get_struct();
    auto* ps = st != nullptr ? st->find_property(L"Scale") : nullptr;
    if (ps == nullptr || ps->get_offset() < 0 || ps->get_offset() + mz_struct_size(ps) > tsz) return false;
    const uint8_t* b = reinterpret_cast<const uint8_t*>(tb);
    return mz_read_vec2(b, pt->get_offset() + ps->get_offset(), ps, scale) && mz_read_vec2(b, pp->get_offset(), pp, pivot);
}
void mz_reserve_fail(const char* what, API::UObject* tb) {
    static int s_n = 0;
    if (s_n++ < 3) API::get()->log_info("[Halo-CampE-UEVR] HUD reserve: could not set the %s of %ls -- tried again in 500 ms", what, class_name_of(tb).c_str());
}
}  // namespace

void magazine_hud_reserve_tick(float scale) {
    const uint64_t now = GetTickCount64();
    if (now - s_rl_at < 500ull) return;
    s_rl_at = now;
    const bool on = scale > 0.0f;
    // NO CRADLE ALIVE (a live reticle does not count: it is not what this restyles): look again, every 2 s at first and
    // backing off to every 10 s while none turns up -- the menus and loading screens have none, and the lookup goes
    // through every user widget of the world.
    if (on && !hud_cradle_live()) {
        if (s_hud_find_ms != 0 && now - s_hud_find_ms < s_rl_wait_ms) return;
        s_hud_find_ms = now;
        hud_find();
        s_rl_wait_ms = hud_cradle_live() ? 2000ull : (s_rl_wait_ms * 2 > 10000ull ? 10000ull : s_rl_wait_ms * 2);
    } else {
        s_rl_wait_ms = 2000ull;
    }
    for (int i = 0; i < s_hud_n; ++i) {
        ReserveLook& rl = s_rl[i];
        auto* w = s_hud[i].cradle ? s_hud[i].w.get() : nullptr;
        if (w == nullptr) { rl = ReserveLook{}; continue; }
        auto* res = mz_obj_field(w, L"MaxAmmoCountTextBlock");
        auto* cur = mz_obj_field(w, L"CurrentAmmoCountTextBlock");
        if (res == nullptr || cur == nullptr) continue;
        if (rl.tb.get() != res) {   // a new cradle or a rebuilt one: remember what the game drew, once
            const int32_t ri = uobject_slot_index(res);
            if (ri < 0) continue;
            rl = ReserveLook{};
            rl.tb.set_at(res, ri);
            if (!mz_read_look(res, &rl.orig)) {
                static int s_bad = 0;
                if (s_bad++ < 2) API::get()->log_info("[Halo-CampE-UEVR] HUD reserve: %ls has no readable ColorAndOpacity/RenderOpacity -- left as the game draws it", class_name_of(res).c_str());
                rl.scale = -1.0f;   // never touched
                continue;
            }
            rl.xf_ok = mz_read_xform(res, rl.scale0, rl.pivot0);
            static int s_said = 0;
            SlateLook c{};
            if (s_said++ < 3 && mz_read_look(cur, &c))
                API::get()->log_info("[Halo-CampE-UEVR] HUD reserve: %ls colour (%.2f %.2f %.2f %.2f) rule %d table %d opacity %.2f, scale %s (%.2f %.2f) pivot (%.2f %.2f); the rounds (%ls) (%.2f %.2f %.2f %.2f) rule %d table %d opacity %.2f",
                                     class_name_of(res).c_str(), rl.orig.col[0], rl.orig.col[1], rl.orig.col[2], rl.orig.col[3], (int)rl.orig.rule, (int)rl.orig.table, rl.orig.opacity,
                                     rl.xf_ok ? "read" : "UNREAD, engine defaults assumed", rl.scale0[0], rl.scale0[1], rl.pivot0[0], rl.pivot0[1],
                                     class_name_of(cur).c_str(), c.col[0], c.col[1], c.col[2], c.col[3], (int)c.rule, (int)c.table, c.opacity);
        }
        if (rl.scale < 0.0f) continue;   // unreadable: never touched
        if (!on) {
            if (rl.touched) {
                const bool lk = mz_write_look(res, rl.orig, nullptr);
                const bool pv = mz_set_vec2(res, L"SetRenderTransformPivot", L"Pivot", rl.pivot0[0], rl.pivot0[1]);
                const bool sc = mz_set_vec2(res, L"SetRenderScale", L"Scale", rl.scale0[0], rl.scale0[1]);
                if (!(lk && pv && sc)) {
                    static int s_n = 0;
                    if (s_n++ < 3) API::get()->log_info("[Halo-CampE-UEVR] HUD reserve: putting back what the game drew: look %s, pivot %s, scale %s",
                                                        lk ? "ok" : "FAILED", pv ? "ok" : "FAILED", sc ? "ok" : "FAILED");
                }
                rl.scale = 1.0f; rl.touched = false;
            }
            continue;
        }
        SlateLook want{}, have{};
        if (!mz_read_look(cur, &want) || !mz_read_look(res, &have)) continue;
        const bool first = !rl.touched;
        bool same = have.rule == want.rule && have.table == want.table && std::fabs(have.opacity - want.opacity) < 0.01f;
        for (int k = 0; k < 4; ++k) same = same && std::fabs(have.col[k] - want.col[k]) < 0.01f;
        bool look_ok = same;
        if (!same) {
            bool any = false;
            look_ok = mz_write_look(res, want, &any);
            if (any) rl.touched = true;
            if (!look_ok) mz_reserve_fail("colour and opacity", res);
        }
        if (rl.scale != scale) {
            const bool pv = mz_set_vec2(res, L"SetRenderTransformPivot", L"Pivot", 0.0, 0.5);
            const bool sc = mz_set_vec2(res, L"SetRenderScale", L"Scale", scale, scale);
            if (pv || sc) rl.touched = true;
            if (pv && sc) {
                if (first && look_ok)
                    API::get()->log_info("[Halo-CampE-UEVR] HUD reserve: drawn in the rounds' colour at %.2fx (hudreservescale)", scale);
                rl.scale = scale;
            } else {
                mz_reserve_fail(pv ? "scale" : sc ? "pivot" : "pivot and scale", res);
            }
        }
    }
}

int magazine_present_refresh(bool components) {
    if (!s_pr_hooked) return 0;   // also with presentation just switched off: the counters take the game's count back
    // The held component, plus every other component the hook has matched for this datum (the HUD
    // reads the third-person actor's).
    API::UObject* comps[kSeen + 1]; int nc = 0;
    if (auto* held = magazine_held_component()) comps[nc++] = held;
    if (s_seen_datum == s_pr_datum.load(std::memory_order_relaxed)) {
        for (int i = 0; i < s_seen_n; ++i) {
            if (!s_seen[i].match || s_seen[i].obj == nullptr || !uobject_slot_valid(s_seen[i].obj)) continue;
            bool dup = false;
            for (int k = 0; k < nc; ++k) if (comps[k] == s_seen[i].obj) dup = true;
            if (!dup) comps[nc++] = s_seen[i].obj;
        }
    }
    static int s_said = 0;
    std::string names;
    int ran = 0;
    for (int k = 0; k < nc && components; ++k) {
        ran += broadcast(comps[k], L"OnRoundsLoadedChanged_BP", s_said < 3 ? &names : nullptr);
        ran += broadcast(comps[k], L"OnRoundsInventoryChanged_BP", s_said < 3 ? &names : nullptr);
    }
    const int hud = hud_refresh();
    if (s_said < 3) {
        ++s_said;
        API::get()->log_info("[Halo-CampE-UEVR] MAGAZINE: refresh over %d component(s) ran %d handler(s):%s; %d HUD event(s)", nc, ran, names.empty() ? " none" : names.c_str(), hud);
    }
    return ran + hud;
}

} // namespace halo
