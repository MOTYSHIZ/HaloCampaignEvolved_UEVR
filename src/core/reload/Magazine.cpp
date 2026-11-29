#include "core/reload/Magazine.hpp"

#include "Rig.hpp"        // fp_weapon_actor
#include "UeObject.hpp"   // RIG_PARAM_BUF, uobject_slot_valid, class_name_of, narrow
#include "uevr/API.hpp"

#include <Windows.h>

#include <atomic>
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
// ours reaches. So their own events are called -- the events the game's broadcast ends in, and the ones
// the measurement pass drove by hand: WBP_WeaponCradle_C OnRoundsLoadedChanged + OnRoundInventoryChanged,
// WBP_FirstPersonReticle_C OnRoundsChanged. Both re-read GetMagazine, which the hook answers.
// The widgets are found through UWidgetBlueprintLibrary::GetAllWidgetsOfClass (the engine's own lookup,
// limited to this world's user widgets: no walk of the object array), filtered by class name, cached, and
// looked for again only when none is alive, at most every 2 s.
struct HudWidget { TrackedObject w; bool cradle; int tint = -1; };   // tint: what magazine_hud_tint last set (-1 = never)
constexpr int kHud = 8;
HudWidget s_hud[kHud];
int       s_hud_n = 0;
uint64_t  s_hud_find_ms = 0;

int hud_live() {
    int n = 0;
    for (int i = 0; i < s_hud_n; ++i) if (s_hud[i].w.get() != nullptr) ++n;
    return n;
}

void hud_find() {
    static API::UClass* s_lib = nullptr; static API::UFunction* s_fn = nullptr; static API::UClass* s_uw = nullptr;
    static bool s_tried = false;
    if (!s_tried) {
        s_tried = true;
        s_lib = API::get()->find_uobject<API::UClass>(L"Class /Script/UMG.WidgetBlueprintLibrary");
        s_uw  = API::get()->find_uobject<API::UClass>(L"Class /Script/UMG.UserWidget");
        s_fn  = s_lib ? s_lib->find_function(L"GetAllWidgetsOfClass") : nullptr;
        if (s_fn == nullptr || s_uw == nullptr)
            API::get()->log_error("[Halo-CampE-UEVR] MAGAZINE: no GetAllWidgetsOfClass -- the HUD redraws only on the game's own events");
    }
    if (s_fn == nullptr || s_uw == nullptr) return;
    auto* cdo = s_lib->get_class_default_object();
    auto* pc = API::get()->get_player_controller(0);
    if (cdo == nullptr || pc == nullptr) return;
    auto* p_ctx = s_fn->find_property(L"WorldContextObject");
    auto* p_out = s_fn->find_property(L"FoundWidgets");
    auto* p_cls = s_fn->find_property(L"WidgetClass");
    if (p_ctx == nullptr || p_out == nullptr || p_cls == nullptr || s_fn->get_properties_size() > (int32_t)RIG_PARAM_BUF) return;
    alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
    *reinterpret_cast<API::UObject**>(p + p_ctx->get_offset()) = pc;
    *reinterpret_cast<API::UClass**>(p + p_cls->get_offset()) = s_uw;   // TopLevelOnly stays false
    cdo->process_event(s_fn, p);
    struct TArr { API::UObject** data; int32_t num; int32_t max; };
    auto* a = reinterpret_cast<TArr*>(p + p_out->get_offset());
    s_hud_n = 0;
    int seen = 0;
    if (a->data != nullptr && a->num > 0 && a->num < 100000 && !IsBadReadPtr(a->data, (size_t)a->num * sizeof(void*))) {
        seen = a->num;
        for (int32_t i = 0; i < a->num && s_hud_n < kHud; ++i) {
            auto* w = a->data[i];
            if (w == nullptr || !uobject_slot_valid(w)) continue;
            const std::wstring cn = class_name_of(w);
            const bool cradle = cn == L"WBP_WeaponCradle_C";
            if (!cradle && cn != L"WBP_FirstPersonReticle_C") continue;
            s_hud[s_hud_n].w.set(w); s_hud[s_hud_n].cradle = cradle; s_hud[s_hud_n].tint = -1; ++s_hud_n;
        }
    }
    if (a->data != nullptr) { if (auto* fm = API::FMalloc::get()) fm->free(a->data); }
    static int s_said = 0;
    if (s_said < 4) {
        ++s_said;
        int nc = 0; for (int i = 0; i < s_hud_n; ++i) if (s_hud[i].cradle) ++nc;
        API::get()->log_info("[Halo-CampE-UEVR] MAGAZINE: HUD widgets found: %d cradle(s), %d reticle(s) among %d user widgets", nc, s_hud_n - nc, seen);
    }
}

int hud_refresh() {
    if (hud_live() == 0) {
        const uint64_t now = GetTickCount64();
        if (s_hud_find_ms != 0 && now - s_hud_find_ms < 2000) return 0;
        s_hud_find_ms = now;
        hud_find();
    }
    int ran = 0;
    for (int i = 0; i < s_hud_n; ++i) {
        auto* w = s_hud[i].w.get();
        if (w == nullptr) continue;
        auto* cls = w->get_class(); if (cls == nullptr) continue;
        const wchar_t* evs[2] = { s_hud[i].cradle ? L"OnRoundsLoadedChanged" : L"OnRoundsChanged",
                                  s_hud[i].cradle ? L"OnRoundInventoryChanged" : nullptr };
        for (const wchar_t* ev : evs) {
            if (ev == nullptr) continue;
            auto* fn = cls->find_function(ev);
            if (fn == nullptr || fn->get_properties_size() > (int32_t)RIG_PARAM_BUF) continue;
            alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};   // MagazineIndex 0, no delta, reason 0
            w->process_event(fn, p);
            ++ran;
        }
    }
    return ran;
}

} // namespace

void magazine_present(bool on, int32_t datum, int loaded, int reserve) {
    s_pr_tid.store(GetCurrentThreadId(), std::memory_order_relaxed);
    s_pr_datum.store(datum, std::memory_order_relaxed);
    s_pr_loaded.store(loaded, std::memory_order_relaxed);
    s_pr_reserve.store(reserve, std::memory_order_relaxed);
    s_pr_on.store(on, std::memory_order_relaxed);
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
void magazine_hud_tint(bool warn) {
    const int want = warn ? 1 : 0;
    bool any = false;
    for (int i = 0; i < s_hud_n; ++i) if (s_hud[i].cradle && s_hud[i].w.get() != nullptr) any = true;
    if (!any) {
        if (!warn) return;   // nothing tinted, nothing to undo
        const uint64_t now = GetTickCount64();
        if (s_hud_find_ms != 0 && now - s_hud_find_ms < 2000) return;
        s_hud_find_ms = now;
        hud_find();
    }
    for (int i = 0; i < s_hud_n; ++i) {
        HudWidget& h = s_hud[i];
        auto* w = h.w.get();
        if (!h.cradle || w == nullptr || h.tint == want) continue;
        auto* cls = w->get_class(); if (cls == nullptr) continue;
        auto* fn = cls->find_function(L"SetColorAndOpacity");
        if (fn == nullptr || fn->get_properties_size() > (int32_t)RIG_PARAM_BUF) { h.tint = want; continue; }
        auto* prop = fn->find_property(L"InColorAndOpacity");
        if (prop == nullptr) { h.tint = want; continue; }
        alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
        float* c = reinterpret_cast<float*>(p + prop->get_offset());
        // YELLOW OVER CYAN AND GREEN. The tint MULTIPLIES the widget's own colours, so it can only scale
        // what each part already has. The cradle's art is not one colour: measured from a headset capture
        // under the old (4, 0.9, 0.15) tint (2026-11-15), the grenade and infinity icons have red >= 0.25
        // (linear) and came out amber-yellow, while the weapon icon and ammo bars have red ~0.04 and came
        // out lime green. A red gain of 26 brings the bars to ~0.94 red, the icons clip at 1, and green at
        // 0.8 puts both on the same yellow.
        if (warn) { c[0] = 26.0f; c[1] = 0.8f; c[2] = 0.15f; c[3] = 1.0f; }   // the chamber is empty
        else      { c[0] = 1.0f; c[1] = 1.0f;  c[2] = 1.0f;  c[3] = 1.0f; }
        w->process_event(fn, p);
        h.tint = want;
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
