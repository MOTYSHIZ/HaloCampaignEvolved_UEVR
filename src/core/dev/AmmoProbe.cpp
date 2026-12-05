// AmmoProbe -- see the header for what it measures. Dev builds only: it sweeps the object array to find
// the HUD widgets, logs reflection layouts and writes to UI and material state, none of which belongs
// in a player's session (CLAUDE.md, "DEV TOOLING MUST NOT BE COMPILED INTO A PLAYER BUILD"). Player
// builds get the empty stubs at the bottom.

#include "core/dev/AmmoProbe.hpp"
#include "DevTools.hpp"

#if HALO_VR_DEV

#include "Config.hpp"
#include "Rig.hpp"         // fp_weapon_actor
#include "core/reload/ReloadEngine.hpp"   // reload_engine_dev_step: the hand events, without hands
#include "UeObject.hpp"    // TrackedObject, class_name_of, make_fname, RIG_PARAM_BUF
#include "uevr/API.hpp"

#include <Windows.h>
#include <Xinput.h>

#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <string>
#include <vector>

using uevr::API;

namespace halo {
namespace {

// ================================================================================================ clock, log
long long qpc_now() { LARGE_INTEGER q{}; QueryPerformanceCounter(&q); return q.QuadPart; }
double qpc_ms_per_count() {
    static const double k = [] { LARGE_INTEGER f{}; QueryPerformanceFrequency(&f); return 1000.0 / (double)f.QuadPart; }();
    return k;
}
long long ms_to_counts(double ms) { return (long long)(ms / qpc_ms_per_count()); }
const long long s_t0 = qpc_now();
double t_ms() { return (double)(qpc_now() - s_t0) * qpc_ms_per_count(); }

void say(const char* fmt, ...) {
    char buf[1536];
    va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof(buf), fmt, ap); va_end(ap);
    API::get()->log_info("[Halo-CampE-UEVR] AMMOPROBE t=%.0f %s", t_ms(), buf);
}

std::string nw(const std::wstring& w) { std::string s; s.reserve(w.size()); for (wchar_t c : w) s += (c < 128) ? (char)c : '?'; return s; }
std::wstring wlower(std::wstring w) { for (auto& c : w) c = (wchar_t)towlower(c); return w; }
std::string obj_name(API::UObject* o) {
    if (o == nullptr || IsBadReadPtr(o, sizeof(void*)) || o->get_fname() == nullptr) return "null";
    return nw(o->get_fname()->to_string());
}

thread_local bool t_bypass = false;   // our own GetMagazine calls: the hook neither counts nor rewrites them

// ================================================================================================ reflected fields
// kind: 1 int32, 2 int16, 3 uint16, 4 uint8 / enum byte, 5 float, 6 double, 7 bool (byte + mask), 8 int64
struct Field { int32_t off = -1; int kind = 0; uint8_t mask = 0xFF; std::string type; };

Field field_from(API::FProperty* p) {
    Field f;
    if (p == nullptr || p->get_class() == nullptr) return f;
    const std::wstring tn = p->get_class()->get_name();
    f.type = nw(tn);
    f.off = p->get_offset();
    if      (tn == L"IntProperty")    f.kind = 1;
    else if (tn == L"Int16Property")  f.kind = 2;
    else if (tn == L"UInt16Property") f.kind = 3;
    else if (tn == L"ByteProperty" || tn == L"EnumProperty") f.kind = 4;
    else if (tn == L"FloatProperty")  f.kind = 5;
    else if (tn == L"DoubleProperty") f.kind = 6;
    else if (tn == L"Int64Property")  f.kind = 8;
    else if (tn == L"BoolProperty") {
        auto* bp = static_cast<API::FBoolProperty*>(p);
        f.kind = 7; f.off += (int32_t)bp->get_byte_offset(); f.mask = (uint8_t)bp->get_byte_mask();
    }
    return f;
}
Field field_of(API::UStruct* st, const wchar_t* name) {
    return st != nullptr ? field_from(st->find_property(name)) : Field{};
}
double field_read(const uint8_t* base, const Field& f) {
    if (f.off < 0 || f.kind == 0) return -999.0;
    const uint8_t* p = base + f.off;
    switch (f.kind) {
    case 1: return *reinterpret_cast<const int32_t*>(p);
    case 2: return *reinterpret_cast<const int16_t*>(p);
    case 3: return *reinterpret_cast<const uint16_t*>(p);
    case 4: return *p;
    case 5: return *reinterpret_cast<const float*>(p);
    case 6: return *reinterpret_cast<const double*>(p);
    case 7: return (*p & f.mask) ? 1.0 : 0.0;
    case 8: return (double)*reinterpret_cast<const int64_t*>(p);
    }
    return -999.0;
}
void field_write_int(uint8_t* base, const Field& f, int v) {
    if (f.off < 0) return;
    uint8_t* p = base + f.off;
    switch (f.kind) {
    case 1: *reinterpret_cast<int32_t*>(p) = v; break;
    case 2: *reinterpret_cast<int16_t*>(p) = (int16_t)v; break;
    case 3: *reinterpret_cast<uint16_t*>(p) = (uint16_t)v; break;
    case 4: *p = (uint8_t)v; break;
    case 5: *reinterpret_cast<float*>(p) = (float)v; break;
    case 6: *reinterpret_cast<double*>(p) = (double)v; break;
    case 8: *reinterpret_cast<int64_t*>(p) = v; break;
    }
}
// Every property of a struct or function, once: name, type, offset.
std::string layout_of(API::UStruct* st) {
    std::string out;
    for (API::FField* f = st ? st->get_child_properties() : nullptr; f != nullptr; f = f->get_next()) {
        if (IsBadReadPtr(f, sizeof(void*))) break;
        const auto* fn = f->get_fname(); auto* fc = f->get_class();
        char b[160];
        snprintf(b, sizeof(b), " %s:%s@0x%X", fn ? nw(fn->to_string()).c_str() : "?", fc ? nw(fc->get_name()).c_str() : "?",
                 (unsigned)static_cast<API::FProperty*>(f)->get_offset());
        out += b;
    }
    return out;
}
// A numeric property of an object, by name: -999 when absent.
double obj_num(API::UObject* o, const wchar_t* name) {
    if (o == nullptr) return -999.0;
    auto* cls = o->get_class();
    const Field f = cls ? field_from(cls->find_property(name)) : Field{};
    return field_read(reinterpret_cast<const uint8_t*>(o), f);
}
API::UObject* obj_ptr(API::UObject* o, const wchar_t* name) {
    if (o == nullptr) return nullptr;
    auto** pp = o->get_property_data<API::UObject*>(name);
    if (pp == nullptr || IsBadReadPtr(pp, sizeof(void*))) return nullptr;
    API::UObject* v = *pp;
    return (v != nullptr && uobject_slot_valid(v)) ? v : nullptr;
}

// ================================================================================================ the magazine
struct MagFn {
    bool resolved = false;
    API::UFunction* fn = nullptr;
    int32_t parms = 0;
    Field idx;          // the magazine index argument
    Field result;       // the GetResult enum, if any
    int32_t ret_off = -1;
    Field loaded, loaded_max, inv, inv_max, timer, reloading, can_fire;   // offsets inside the return struct
};
MagFn s_mf;

struct Mag {
    bool ok = false;
    int loaded = -1, loaded_max = -1, inv = -1, inv_max = -1, reloading = -1, can_fire = -1, result = -1;
    double timer = 0.0;
    bool same(const Mag& o) const {
        return ok == o.ok && loaded == o.loaded && loaded_max == o.loaded_max && inv == o.inv && inv_max == o.inv_max
            && reloading == o.reloading && can_fire == o.can_fire && result == o.result && std::fabs(timer - o.timer) < 1e-4;
    }
};

void mag_fn_resolve(API::UObject* comp) {
    if (s_mf.resolved || comp == nullptr) return;
    s_mf.resolved = true;
    auto* cls = comp->get_class();
    auto* fn = cls ? cls->find_function(L"GetMagazine") : nullptr;
    if (fn == nullptr) { say("GetMagazine not found on %s", nw(class_name_of(comp)).c_str()); return; }
    s_mf.fn = fn;
    s_mf.parms = fn->get_properties_size();
    say("GetMagazine on %s: parms %d bytes, native %p, params:%s", nw(class_name_of(comp)).c_str(), s_mf.parms, fn->get_native_function(), layout_of(fn).c_str());
    if (s_mf.parms <= 0 || s_mf.parms > (int32_t)RIG_PARAM_BUF) { say("GetMagazine parms %d do not fit the call buffer: probe off", s_mf.parms); s_mf.fn = nullptr; return; }
    API::UStruct* rs = nullptr;
    for (API::FField* f = fn->get_child_properties(); f != nullptr; f = f->get_next()) {
        auto* fc = f->get_class(); const auto* fnm = f->get_fname();
        if (fc == nullptr || fnm == nullptr) continue;
        const std::wstring tn = fc->get_name(), nm = fnm->to_string();
        auto* p = static_cast<API::FProperty*>(f);
        if (nm == L"ReturnValue" && tn == L"StructProperty") { s_mf.ret_off = p->get_offset(); rs = static_cast<API::FStructProperty*>(p)->get_struct(); }
        else if (tn == L"IntProperty" && s_mf.idx.off < 0) s_mf.idx = field_from(p);
        else if ((tn == L"EnumProperty" || tn == L"ByteProperty") && s_mf.result.off < 0) s_mf.result = field_from(p);
    }
    if (rs == nullptr) { say("GetMagazine has no struct ReturnValue: probe off"); s_mf.fn = nullptr; return; }
    say("FBlamWeaponMagazine (%s, %d bytes):%s", obj_name(rs).c_str(), rs->get_properties_size(), layout_of(rs).c_str());
    s_mf.loaded     = field_of(rs, L"RoundsLoaded");
    s_mf.loaded_max = field_of(rs, L"RoundsLoadedMaximum");
    s_mf.inv        = field_of(rs, L"RoundsInventory");
    s_mf.inv_max    = field_of(rs, L"RoundsInventoryMaximum");
    s_mf.timer      = field_of(rs, L"ReloadTimer");
    s_mf.reloading  = field_of(rs, L"bReloading");
    s_mf.can_fire   = field_of(rs, L"bCanFire");
    say("magazine fields: RoundsLoaded %s@%d RoundsInventory %s@%d ReloadTimer %s@%d bReloading %s@%d",
        s_mf.loaded.type.c_str(), s_mf.loaded.off, s_mf.inv.type.c_str(), s_mf.inv.off,
        s_mf.timer.type.c_str(), s_mf.timer.off, s_mf.reloading.type.c_str(), s_mf.reloading.off);
}

// Cost of the last call and a running total, for the cost line.
double s_call_us_sum = 0.0, s_call_us_max = 0.0; uint32_t s_call_n = 0;

Mag mag_read(API::UObject* comp, int index) {
    Mag m;
    if (comp == nullptr || s_mf.fn == nullptr) return m;
    alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
    if (s_mf.idx.off >= 0) field_write_int(p, s_mf.idx, index);
    t_bypass = true;
    const long long a = qpc_now();
    comp->process_event(s_mf.fn, p);
    const long long b = qpc_now();
    t_bypass = false;
    const double us = (double)(b - a) * qpc_ms_per_count() * 1000.0;
    s_call_us_sum += us; ++s_call_n; if (us > s_call_us_max) s_call_us_max = us;
    const uint8_t* r = p + s_mf.ret_off;
    m.ok = true;
    m.loaded     = (int)field_read(r, s_mf.loaded);
    m.loaded_max = (int)field_read(r, s_mf.loaded_max);
    m.inv        = (int)field_read(r, s_mf.inv);
    m.inv_max    = (int)field_read(r, s_mf.inv_max);
    m.timer      = field_read(r, s_mf.timer);
    m.reloading  = (int)field_read(r, s_mf.reloading);
    m.can_fire   = (int)field_read(r, s_mf.can_fire);
    m.result     = s_mf.result.off >= 0 ? (int)field_read(p, s_mf.result) : -1;
    return m;
}

// ================================================================================================ the HUD widgets
std::vector<TrackedObject> s_cradles, s_reticles;
long long s_sweep_at = 0;

bool widgets_live() {
    for (auto& t : s_cradles) if (t.get() != nullptr) return true;
    return false;
}
bool cradle_has_weapon() {
    for (auto& t : s_cradles) if (auto* c = t.get()) if (obj_ptr(c, L"PrimaryWeaponComponent") != nullptr) return true;
    return false;
}
// One walk of the object array for the two HUD widget classes. Throttled to every 3 s, and redone
// while no live cradle carries a weapon: the frontend's cradle outlives the menu and never gets one,
// so "a cradle is alive" alone kept the probe on it for the whole mission.
int s_sweeps = 0;   // re-sweeps while a live cradle has no weapon; capped, each one walks ~290k objects
void widgets_find() {
    // Gameplay only: the frontend's cradle never carries a weapon, and sweeping there spent the cap
    // before the mission loaded. A new controller (frontend -> gameplay, a level load) resets the cap.
    static API::UObject* s_pc = nullptr;
    auto* pc = API::get()->get_player_controller(0);
    if (pc != s_pc) { s_pc = pc; s_sweeps = 0; }
    if (pc == nullptr || class_name_of(pc).find(L"Frontend") != std::wstring::npos) return;
    if (!widgets_live()) s_sweeps = 0;
    else if (cradle_has_weapon() || s_sweeps >= 6) return;
    const long long now = qpc_now();
    if (s_sweep_at != 0 && now - s_sweep_at < ms_to_counts(3000)) return;
    s_sweep_at = now; ++s_sweeps;
    s_cradles.clear(); s_reticles.clear();
    auto* arr = API::get()->get_uobject_array();
    if (arr == nullptr) return;
    const long long a = qpc_now();
    const int32_t n = arr->get_object_count();
    for (int32_t i = 0; i < n; ++i) {
        auto* o = static_cast<API::UObject*>(arr->get_object(i));
        if (o == nullptr || IsBadReadPtr(o, sizeof(void*))) continue;
        const std::wstring cn = class_name_of(o);
        const bool cradle = cn == L"WBP_WeaponCradle_C", reticle = cn == L"WBP_FirstPersonReticle_C";
        if (!cradle && !reticle) continue;
        if (o->get_fname() != nullptr && o->get_fname()->to_string().rfind(L"Default__", 0) == 0) continue;
        TrackedObject t; t.set_at(o, i);
        (cradle ? s_cradles : s_reticles).push_back(t);
    }
    say("widget sweep: %zu cradle(s), %zu reticle(s), %.1f ms over %d objects", s_cradles.size(), s_reticles.size(),
        (double)(qpc_now() - a) * qpc_ms_per_count(), n);
    for (auto& t : s_cradles) if (auto* c = t.get())
        say("  cradle %s: Primary=%s Backpack=%s", obj_name(c).c_str(), obj_name(obj_ptr(c, L"PrimaryWeaponComponent")).c_str(),
            obj_name(obj_ptr(c, L"BackpackWeaponComponent")).c_str());
}
// The held weapon's component: the first-person weapon actor's own BlamWeapon, else the one the HUD
// cradle draws. The backpack weapon comes from the cradle only.
API::UObject* held_component(API::UObject** backpack) {
    if (backpack != nullptr) *backpack = nullptr;
    API::UObject* fp = obj_ptr(fp_weapon_actor(), L"BlamWeapon");
    for (auto& t : s_cradles) {
        auto* c = t.get(); if (c == nullptr) continue;
        auto* p = obj_ptr(c, L"PrimaryWeaponComponent");
        if (p == nullptr) continue;
        if (backpack != nullptr) *backpack = obj_ptr(c, L"BackpackWeaponComponent");
        return fp != nullptr ? fp : p;
    }
    if (fp != nullptr) return fp;
    for (auto& t : s_cradles) {
        auto* c = t.get(); if (c == nullptr) continue;
        auto* p = obj_ptr(c, L"PrimaryWeaponComponent");
        if (p == nullptr) continue;
        if (backpack != nullptr) *backpack = obj_ptr(c, L"BackpackWeaponComponent");
        return p;
    }
    return nullptr;
}

std::wstring text_of(API::UObject* w) {
    std::wstring out;
    if (w == nullptr) return out;
    auto* cls = w->get_class(); if (cls == nullptr || cls->find_function(L"GetText") == nullptr) return out;
    auto* ktl = API::get()->find_uobject<API::UClass>(L"Class /Script/Engine.KismetTextLibrary");
    auto* fn = ktl ? ktl->find_function(L"Conv_TextToString") : nullptr;
    auto* cdo = ktl ? ktl->get_class_default_object() : nullptr;
    if (fn == nullptr || cdo == nullptr) return out;
    alignas(16) uint8_t t[64] = {0};
    w->call_function(L"GetText", t);
    auto* pin = fn->find_property(L"InText"); auto* pret = fn->find_property(L"ReturnValue");
    if (pin == nullptr || pret == nullptr) return out;
    alignas(16) uint8_t q[96] = {0};
    memcpy(q + pin->get_offset(), t, 24);
    cdo->call_function(L"Conv_TextToString", q);
    struct FStr { const wchar_t* data; int32_t num; int32_t max; };
    const auto* fs = reinterpret_cast<const FStr*>(q + pret->get_offset());
    if (fs->data != nullptr && fs->num > 1 && fs->num < 256 && !IsBadReadPtr(fs->data, (size_t)fs->num * 2)) out.assign(fs->data, (size_t)fs->num - 1);
    return out;
}
// What the cradle is showing right now: its own stored counts and its two text blocks.
void cradle_report(const char* why) {
    for (auto& t : s_cradles) {
        auto* c = t.get(); if (c == nullptr) continue;
        const std::wstring cur = text_of(obj_ptr(c, L"CurrentAmmoCountTextBlock"));
        const std::wstring lz  = text_of(obj_ptr(c, L"CurrentAmmoLeadingZeroesTextBlock"));
        const std::wstring mx  = text_of(obj_ptr(c, L"MaxAmmoCountTextBlock"));
        say("cradle %s (%s): CurrentAmmoCount=%.0f CurrentClipRoundsCount=%.0f InventoryRoundsCount=%.0f text='%s%s' reserve='%s'",
            obj_name(c).c_str(), why, obj_num(c, L"CurrentAmmoCount"), obj_num(c, L"CurrentClipRoundsCount"),
            obj_num(c, L"InventoryRoundsCount"), nw(lz).c_str(), nw(cur).c_str(), nw(mx).c_str());
    }
}
// Call a widget's own event with a zeroed parameter block (MagazineIndex 0, no delta, reason 0).
bool widget_event(API::UObject* w, const wchar_t* ev) {
    auto* cls = w ? w->get_class() : nullptr;
    auto* fn = cls ? cls->find_function(ev) : nullptr;
    if (fn == nullptr) return false;
    if (fn->get_properties_size() > (int32_t)RIG_PARAM_BUF) return false;
    alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
    w->process_event(fn, p);
    return true;
}
long long s_readback_at = 0; const char* s_readback_why = "";
void widgets_refresh() {
    int nc = 0, nr = 0;
    for (auto& t : s_cradles) if (auto* c = t.get()) {
        nc += widget_event(c, L"OnRoundsLoadedChanged") ? 1 : 0;
        nc += widget_event(c, L"OnRoundInventoryChanged") ? 1 : 0;
    }
    for (auto& t : s_reticles) if (auto* r = t.get()) nr += widget_event(r, L"OnRoundsChanged") ? 1 : 0;
    say("refresh: %d cradle event(s), %d reticle event(s) called", nc, nr);
    s_readback_at = qpc_now() + ms_to_counts(300); s_readback_why = "300 ms after the forced refresh";
}

// ================================================================================================ the hook
std::atomic<API::UObject*> s_hook_primary{nullptr};   // the held weapon's component (first-person actor's)
std::atomic<API::UObject*> s_hook_cradle{nullptr};    // the component the HUD cradle reads, which may be another one
std::atomic<int> s_hook_fake{-1};
std::atomic<uint32_t> s_hk_calls{0}, s_hk_primary{0}, s_hk_rewrites{0}, s_hk_null_result{0};
std::atomic<uint32_t> s_hk_tid{0};
std::atomic<int> s_hk_last_loaded{-1};
constexpr int kObjSlots = 8;
std::atomic<void*> s_hk_obj[kObjSlots]{};
std::atomic<uint32_t> s_hk_obj_n[kObjSlots]{};
Field s_hk_loaded;   // RoundsLoaded inside the return struct (s_mf.loaded), published before install
bool s_hook_installed = false;

void hook_post(API::UFunction*, API::UObject* obj, void*, void* result) {
    if (t_bypass) return;
    s_hk_calls.fetch_add(1, std::memory_order_relaxed);
    s_hk_tid.store(GetCurrentThreadId(), std::memory_order_relaxed);
    for (int i = 0; i < kObjSlots; ++i) {
        void* cur = s_hk_obj[i].load(std::memory_order_relaxed);
        if (cur == obj) { s_hk_obj_n[i].fetch_add(1, std::memory_order_relaxed); break; }
        if (cur == nullptr) {
            void* expect = nullptr;
            if (s_hk_obj[i].compare_exchange_strong(expect, obj) || expect == obj) { s_hk_obj_n[i].fetch_add(1, std::memory_order_relaxed); break; }
        }
    }
    if (result == nullptr) { s_hk_null_result.fetch_add(1, std::memory_order_relaxed); return; }
    uint8_t* r = static_cast<uint8_t*>(result);
    s_hk_last_loaded.store((int)field_read(r, s_hk_loaded), std::memory_order_relaxed);
    if (obj != s_hook_primary.load(std::memory_order_relaxed) && obj != s_hook_cradle.load(std::memory_order_relaxed)) return;
    s_hk_primary.fetch_add(1, std::memory_order_relaxed);
    const int fake = s_hook_fake.load(std::memory_order_relaxed);
    if (fake >= 0) { field_write_int(r, s_hk_loaded, fake); s_hk_rewrites.fetch_add(1, std::memory_order_relaxed); }
}
void hook_install() {
    if (s_hook_installed || s_mf.fn == nullptr) return;
    s_hook_installed = true;
    s_hk_loaded = s_mf.loaded;
    const bool ok = s_mf.fn->hook_ptr(nullptr, &hook_post);
    say("hook_ptr post-hook on GetMagazine: %s (native now %p)", ok ? "installed" : "REFUSED", s_mf.fn->get_native_function());
}
long long s_hk_said = 0; uint32_t s_hk_prev = 0;
void hook_report() {
    if (!s_hook_installed) return;
    const long long now = qpc_now();
    if (now - s_hk_said < ms_to_counts(1000)) return;
    s_hk_said = now;
    const uint32_t calls = s_hk_calls.load();
    if (calls == s_hk_prev) return;   // silent while nothing calls
    std::string objs;
    for (int i = 0; i < kObjSlots; ++i) {
        void* o = s_hk_obj[i].load(); if (o == nullptr) break;
        auto* uo = static_cast<API::UObject*>(o);
        char b[160]; snprintf(b, sizeof(b), " %s=%u", uobject_slot_valid(uo) ? obj_name(uo).c_str() : "stale", s_hk_obj_n[i].load()); objs += b;
    }
    say("hook: +%u call(s) (total %u; held weapon %u; rewritten %u; null result %u) thread %u, last RoundsLoaded returned %d; by object:%s",
        calls - s_hk_prev, calls, s_hk_primary.load(), s_hk_rewrites.load(), s_hk_null_result.load(), s_hk_tid.load(), s_hk_last_loaded.load(), objs.c_str());
    s_hk_prev = calls;
}

// ================================================================================================ the weapon actor's display
TrackedObject s_disp_comp; int32_t s_disp_slot = -1; API::UObject* s_disp_actor = nullptr;
API::UObject* mat_at(API::UObject* comp, int32_t slot) {
    auto* cls = comp->get_class(); if (cls == nullptr || cls->find_function(L"GetMaterial") == nullptr) return nullptr;
    alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
    *reinterpret_cast<int32_t*>(p) = slot;
    comp->call_function(L"GetMaterial", p);
    auto* m = *reinterpret_cast<API::UObject**>(p + 8);
    return (m != nullptr && uobject_slot_valid(m)) ? m : nullptr;
}
int32_t mat_count(API::UObject* comp) {
    auto* cls = comp->get_class(); if (cls == nullptr || cls->find_function(L"GetNumMaterials") == nullptr) return 0;
    alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
    comp->call_function(L"GetNumMaterials", p);
    const int32_t n = *reinterpret_cast<int32_t*>(p);
    return (n < 0 || n > 16) ? 0 : n;
}
// The material's parent chain and its own scalar overrides, one line.
std::string mat_describe(API::UObject* m) {
    std::string out;
    for (int hop = 0; hop < 5 && m != nullptr; ++hop) {
        out += (hop ? " <- " : "") + obj_name(m) + "(" + nw(class_name_of(m)) + ")";
        auto* cls = m->get_class(); if (cls == nullptr) break;
        if (auto* prop = cls->find_property(L"ScalarParameterValues")) {
            auto* inner = static_cast<API::FArrayProperty*>(prop)->get_inner();
            auto* st = (inner && inner->get_class() && inner->get_class()->get_name() == L"StructProperty") ? static_cast<API::FStructProperty*>(inner)->get_struct() : nullptr;
            auto* pinfo = st ? st->find_property(L"ParameterInfo") : nullptr; auto* pval = st ? st->find_property(L"ParameterValue") : nullptr;
            auto* ist = (pinfo && pinfo->get_class() && pinfo->get_class()->get_name() == L"StructProperty") ? static_cast<API::FStructProperty*>(pinfo)->get_struct() : nullptr;
            auto* pn = ist ? ist->find_property(L"Name") : nullptr;
            struct TArr { uint8_t* data; int32_t num; int32_t max; };
            const auto* a = reinterpret_cast<const TArr*>(reinterpret_cast<uint8_t*>(m) + prop->get_offset());
            const int32_t stride = st ? st->get_properties_size() : 0;
            if (pn && pval && stride > 0 && a->data && a->num > 0 && a->num < 128 && !IsBadReadPtr(a->data, (size_t)a->num * stride)) {
                out += " {";
                for (int32_t i = 0; i < a->num; ++i) {
                    const uint8_t* e = a->data + (size_t)i * stride;
                    char b[128]; snprintf(b, sizeof(b), "%s%s=%.3f", i ? " " : "", nw(reinterpret_cast<const API::FName*>(e + pinfo->get_offset() + pn->get_offset())->to_string()).c_str(),
                                          *reinterpret_cast<const float*>(e + pval->get_offset()));
                    out += b;
                }
                out += "}";
            }
        }
        auto** parent = m->get_property_data<API::UObject*>(L"Parent");
        if (parent == nullptr || IsBadReadPtr(parent, sizeof(void*))) break;
        m = *parent;
    }
    return out;
}
std::string cpd_of(API::UObject* c) {
    auto* prop = c->get_class() ? c->get_class()->find_property(L"CustomPrimitiveData") : nullptr;
    if (prop == nullptr) return "(no CustomPrimitiveData)";
    struct TArr { const float* data; int32_t num; int32_t max; };
    const auto* a = reinterpret_cast<const TArr*>(reinterpret_cast<const uint8_t*>(c) + prop->get_offset());
    if (a->data == nullptr || a->num <= 0) return "[]";
    if (a->num > 64 || IsBadReadPtr(a->data, (size_t)a->num * 4)) return "(unreadable)";
    std::string out = "[";
    for (int32_t i = 0; i < a->num; ++i) { char b[24]; snprintf(b, sizeof(b), "%s%.2f", i ? " " : "", a->data[i]); out += b; }
    return out + "]";
}
// Every component's materials on the held first-person weapon, once per actor; the first slot whose
// chain names a display becomes the one the digit tests use.
void display_survey(API::UObject* actor) {
    if (actor == s_disp_actor) return;
    s_disp_actor = actor; s_disp_comp = TrackedObject{}; s_disp_slot = -1;
    if (actor == nullptr) return;
    say("display survey on %s (%s)", obj_name(actor).c_str(), nw(class_name_of(actor)).c_str());
    for (const wchar_t* prop : {L"BlueprintCreatedComponents", L"InstanceComponents"}) {
        struct TArr { API::UObject** data; int32_t num; int32_t max; };
        auto* a = actor->get_property_data<TArr>(prop);
        if (a == nullptr || IsBadReadPtr(a, sizeof(TArr)) || a->data == nullptr || a->num <= 0 || a->num > 256) continue;
        for (int32_t i = 0; i < a->num; ++i) {
            auto* c = a->data[i];
            if (c == nullptr || !uobject_slot_valid(c)) continue;
            const int32_t n = mat_count(c);
            for (int32_t s = 0; s < n; ++s) {
                auto* m = mat_at(c, s); if (m == nullptr) continue;
                const std::string d = mat_describe(m);
                if (wlower(std::wstring(d.begin(), d.end())).find(L"display") == std::wstring::npos) continue;
                say("  display candidate %s (%s) slot %d: %s | CPD %s", obj_name(c).c_str(), nw(class_name_of(c)).c_str(), s, d.c_str(), cpd_of(c).c_str());
                if (s_disp_comp.get() == nullptr) { s_disp_comp.set(c); s_disp_slot = s; }
            }
        }
    }
    if (s_disp_comp.get() == nullptr) say("  no display material on this weapon");
}
void display_report(const char* why) {
    auto* c = s_disp_comp.get(); if (c == nullptr) return;
    auto* m = mat_at(c, s_disp_slot);
    say("display (%s): CPD %s | slot %d %s", why, cpd_of(c).c_str(), s_disp_slot, m ? mat_describe(m).c_str() : "null");
}
void display_set(int value, int mode) {
    auto* c = s_disp_comp.get(); if (c == nullptr) { say("digits: no display component on the held weapon"); return; }
    const int ones = value % 10, tens = (value / 10) % 10;
    const wchar_t* names[2] = { L"Number (Ones)", L"Number (Tens)" };
    const float vals[2] = { (float)ones, (float)tens };
    const wchar_t* fn_name = mode == 1 ? L"SetScalarParameterForCustomPrimitiveData" : L"SetScalarParameterValueOnMaterials";
    API::UObject* target = c;
    if (mode == 2) {   // the slot's own material, if it is a dynamic instance
        auto* m = mat_at(c, s_disp_slot);
        if (m == nullptr || class_name_of(m).find(L"Dynamic") == std::wstring::npos) { say("digits mode 2: slot %d is not a dynamic instance (%s)", s_disp_slot, m ? nw(class_name_of(m)).c_str() : "null"); return; }
        target = m; fn_name = L"SetScalarParameterValue";
    }
    auto* fn = target->get_class() ? target->get_class()->find_function(fn_name) : nullptr;
    if (fn == nullptr) { say("digits: %s not found on %s", nw(fn_name).c_str(), nw(class_name_of(target)).c_str()); return; }
    auto* pn = fn->find_property(L"ParameterName");
    auto* pv = fn->find_property(L"Value"); if (pv == nullptr) pv = fn->find_property(L"ParameterValue");
    if (pn == nullptr || pv == nullptr) { say("digits: %s parameter layout:%s", nw(fn_name).c_str(), layout_of(fn).c_str()); return; }
    for (int i = 0; i < 2; ++i) {
        alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
        const API::FName nm = make_fname(names[i]);
        memcpy(p + pn->get_offset(), &nm, sizeof(API::FName));
        *reinterpret_cast<float*>(p + pv->get_offset()) = vals[i];
        target->process_event(fn, p);
    }
    say("digits: %d written through %s on %s", value, nw(fn_name).c_str(), obj_name(target).c_str());
}

// ================================================================================================ material probe
// ammoprobemat="<nonce>:op;op;..." acts on one mesh component of the held first-person weapon, in order:
//   comp=mag            the weapon's component that draws the magazine mesh (the default)
//   comp=<substring>    the first component of the weapon actor whose name or static mesh name contains it
//   comp=held           the magazine copy the reload draws in the hand
//   mat=masked|base|cur|<object path>   CreateDynamicMaterialInstance on slot 0 from that material
//   s:<Name>=<v>        SetScalarParameterValue on the instance
//   v:<Name>=x,y,z,w    SetVectorParameterValue
//   g:<Name> / gv:<Name>  log the instance's current scalar / vector value
//   cpd:<i>=<v>         SetCustomPrimitiveDataFloat on the component
//   loc                 log the component's world location, rotation and its slot-0 material chain
//   restore             put back the material the first mat= replaced
TrackedObject s_mp_comp, s_mp_mid, s_mp_orig;
std::string s_mp_last;
API::UObject* mp_actor_comp(API::UObject* actor, const std::wstring& sub) {
    if (actor == nullptr) return nullptr;
    const std::wstring want = wlower(sub);
    for (const wchar_t* prop : {L"BlueprintCreatedComponents", L"InstanceComponents"}) {
        struct TArr { API::UObject** data; int32_t num; int32_t max; };
        auto* a = actor->get_property_data<TArr>(prop);
        if (a == nullptr || IsBadReadPtr(a, sizeof(TArr)) || a->data == nullptr || a->num <= 0 || a->num > 256) continue;
        for (int32_t i = 0; i < a->num; ++i) {
            auto* c = a->data[i];
            if (c == nullptr || !uobject_slot_valid(c) || c->get_fname() == nullptr) continue;
            // By the component's own name, or by its static mesh's (the parts are BPC_FP_StaticMesh_C_<n>).
            std::wstring nm = wlower(c->get_fname()->to_string());
            if (auto** sm = c->get_property_data<API::UObject*>(L"StaticMesh"))
                if (*sm != nullptr && uobject_slot_valid(*sm) && (*sm)->get_fname() != nullptr) nm += L"|" + wlower((*sm)->get_fname()->to_string());
            if (nm.find(want) != std::wstring::npos && mat_count(c) > 0) return c;
        }
    }
    return nullptr;
}
std::wstring mp_widen(const std::string& s) { return std::wstring(s.begin(), s.end()); }
bool mp_floats(const std::string& s, float* out, int n) {
    const char* p = s.c_str();
    for (int i = 0; i < n; ++i) {
        char* end = nullptr; out[i] = strtof(p, &end);
        if (end == p) return i > 0;
        p = end; while (*p == ',' || *p == ' ') ++p;
    }
    return true;
}
// Calls fn on target with an FName in its ParameterName/ParameterIndex slot and floats in its value slot.
bool mp_call_named(API::UObject* target, const wchar_t* fn_name, const wchar_t* name_prop, const std::wstring& name,
                   const wchar_t* value_prop, const float* vals, int nvals, float* ret, int nret) {
    auto* fn = target && target->get_class() ? target->get_class()->find_function(fn_name) : nullptr;
    if (fn == nullptr) { say("mat: %s not found on %s", nw(fn_name).c_str(), obj_name(target).c_str()); return false; }
    alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
    if (auto* pn = fn->find_property(name_prop)) { const API::FName nm = make_fname(name.c_str()); memcpy(p + pn->get_offset(), &nm, sizeof(API::FName)); }
    else { say("mat: %s has no %s:%s", nw(fn_name).c_str(), nw(name_prop).c_str(), layout_of(fn).c_str()); return false; }
    if (value_prop != nullptr && nvals > 0) {
        auto* pv = fn->find_property(value_prop);
        if (pv == nullptr) { say("mat: %s has no %s:%s", nw(fn_name).c_str(), nw(value_prop).c_str(), layout_of(fn).c_str()); return false; }
        memcpy(p + pv->get_offset(), vals, sizeof(float) * nvals);
    }
    target->process_event(fn, p);
    if (ret != nullptr && nret > 0) {
        auto* pr = fn->find_property(L"ReturnValue");
        if (pr == nullptr) { say("mat: %s has no ReturnValue", nw(fn_name).c_str()); return false; }
        memcpy(ret, p + pr->get_offset(), sizeof(float) * nret);
    }
    return true;
}
void mp_loc(API::UObject* c) {
    alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
    c->call_function(L"K2_GetComponentLocation", p);
    const double* l = reinterpret_cast<const double*>(p);
    alignas(16) uint8_t q[RIG_PARAM_BUF] = {0};
    c->call_function(L"K2_GetComponentRotation", q);
    const double* r = reinterpret_cast<const double*>(q);
    auto* m = mat_at(c, 0);
    say("mat: %s at (%.2f %.2f %.2f) rot (p %.1f y %.1f r %.1f), slot 0 %s | CPD %s", obj_name(c).c_str(), l[0], l[1], l[2], r[0], r[1], r[2],
        m ? mat_describe(m).c_str() : "null", cpd_of(c).c_str());
}
// ------------------------------------------------------------------ textures, render targets, mesh data
//   rt=<w>,<h>,<fmt>,r,g,b,a   CreateRenderTarget2D (fmt: 2 = RGBA8, 3 = RGBA8 sRGB) cleared to that colour
//   rtfill=r,g,b,a             ClearRenderTarget2D on it
//   rtbox=u0,v0,u1,v1,r,g,b,a  one opaque canvas tile of that colour over a UV rectangle (0..1), alpha included
//   rtcopy=<Name>              the instance's texture parameter Name drawn over the whole target (opaque)
//   t:<Name>=rt|<object path>  SetTextureParameterValue on the instance
//   gt:<Name>                  log the instance's texture parameter
//   cpu                        the component's mesh: bAllowCPUAccess, LOD/section counts, and ONLY when CPU access
//                              is on, GetSectionFromStaticMesh for each LOD 0 section, dumped to %TEMP%. Without CPU
//                              access the vertex data was freed after upload, and reading it would crash.
TrackedObject s_mp_rt;
int s_mp_rt_w = 0, s_mp_rt_h = 0;
struct MpCall {
    API::UFunction* fn = nullptr;
    alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
    bool ok = true;
    MpCall(API::UObject* on, const wchar_t* name) {
        fn = on != nullptr && on->get_class() != nullptr ? on->get_class()->find_function(name) : nullptr;
        if (fn == nullptr) { ok = false; say("mat: no function %s on %s", nw(name).c_str(), obj_name(on).c_str()); }
    }
    API::FProperty* prop(const wchar_t* name) {
        if (!ok) return nullptr;
        auto* pr = fn->find_property(name);
        if (pr == nullptr || pr->get_offset() < 0 || pr->get_offset() + 32 > (int)sizeof(p)) { ok = false; say("mat: %s has no usable %s", nw(fn->get_fname()->to_string()).c_str(), nw(name).c_str()); return nullptr; }
        return pr;
    }
    void put(const wchar_t* name, const void* v, size_t n) { if (auto* pr = prop(name)) memcpy(p + pr->get_offset(), v, n); }
    template <class T> void set(const wchar_t* name, const T& v) { put(name, &v, sizeof(T)); }
    void set_name(const wchar_t* name, const std::wstring& v) { const API::FName nm = make_fname(v.c_str()); put(name, &nm, sizeof(nm)); }
    void set_bool(const wchar_t* name, bool v) {
        auto* pr = prop(name); if (pr == nullptr) return;
        auto* b = static_cast<API::FBoolProperty*>(pr);
        uint8_t& byte = p[pr->get_offset() + b->get_byte_offset()];
        byte = v ? (uint8_t)(byte | b->get_byte_mask()) : (uint8_t)(byte & ~b->get_byte_mask());
    }
    void set_vec2(const wchar_t* name, double x, double y) { const double v[2] = {x, y}; put(name, v, sizeof(v)); }   // FVector2D is doubles on UE5
    template <class T> T get(const wchar_t* name) { T v{}; if (auto* pr = prop(name)) memcpy(&v, p + pr->get_offset(), sizeof(T)); return v; }
    void* at(const wchar_t* name) { auto* pr = prop(name); return pr ? p + pr->get_offset() : nullptr; }
    bool run(API::UObject* on) { if (ok) on->process_event(fn, p); return ok; }
};
API::UObject* mp_cdo(const wchar_t* cls_path) {
    auto* cls = API::get()->find_uobject<API::UClass>(cls_path);
    return cls != nullptr ? cls->get_class_default_object() : nullptr;
}
API::UObject* mp_krl() { return mp_cdo(L"Class /Script/Engine.KismetRenderingLibrary"); }
bool mp_obj_bool(API::UObject* o, const wchar_t* name, bool* out) {
    for (API::UStruct* c = o->get_class(); c != nullptr; c = c->get_super_struct()) {
        auto* pr = c->find_property(name);
        if (pr == nullptr) continue;
        auto* b = static_cast<API::FBoolProperty*>(pr);
        *out = (reinterpret_cast<uint8_t*>(o)[pr->get_offset() + b->get_byte_offset()] & b->get_byte_mask()) != 0;
        return true;
    }
    return false;
}
void mp_rt_create(API::UObject* wc, const float* f) {
    auto* lib = mp_krl(); if (lib == nullptr) { say("mat: no KismetRenderingLibrary"); return; }
    MpCall k(lib, L"CreateRenderTarget2D");
    k.set(L"WorldContextObject", wc);
    k.set(L"Width", (int32_t)f[0]); k.set(L"Height", (int32_t)f[1]);
    k.set(L"Format", (uint8_t)f[2]);
    k.put(L"ClearColor", f + 3, sizeof(float) * 4);
    k.set_bool(L"bAutoGenerateMipMaps", false);
    API::UObject* rt = k.run(lib) ? k.get<API::UObject*>(L"ReturnValue") : nullptr;
    s_mp_rt.set(rt); s_mp_rt_w = (int)f[0]; s_mp_rt_h = (int)f[1];
    say("mat: render target %dx%d fmt %d clear (%.2f %.2f %.2f %.2f) -> %s", (int)f[0], (int)f[1], (int)f[2], f[3], f[4], f[5], f[6], obj_name(rt).c_str());
}
void mp_rt_fill(API::UObject* wc, const float* rgba) {
    auto* lib = mp_krl(); auto* rt = s_mp_rt.get();
    if (lib == nullptr || rt == nullptr) { say("mat: rtfill needs rt= first"); return; }
    MpCall k(lib, L"ClearRenderTarget2D");
    k.set(L"WorldContextObject", wc); k.set(L"TextureRenderTarget", rt); k.put(L"ClearColor", rgba, sizeof(float) * 4);
    say("mat: rtfill (%.2f %.2f %.2f %.2f) %s", rgba[0], rgba[1], rgba[2], rgba[3], k.run(lib) ? "ok" : "FAILED");
}
// One opaque tile into the render target: tex == nullptr draws the canvas's white texture tinted by rgba.
void mp_rt_tile(API::UObject* wc, API::UObject* tex, double u0, double v0, double u1, double v1, const float* rgba) {
    auto* lib = mp_krl(); auto* rt = s_mp_rt.get();
    if (lib == nullptr || rt == nullptr) { say("mat: drawing needs rt= first"); return; }
    MpCall b(lib, L"BeginDrawCanvasToRenderTarget");
    b.set(L"WorldContextObject", wc); b.set(L"TextureRenderTarget", rt);
    auto* pctx = b.prop(L"Context");
    if (!b.run(lib)) return;
    auto* canvas = b.get<API::UObject*>(L"Canvas");
    alignas(16) uint8_t ctx[64] = {0};
    int32_t ctx_n = 0;
    if (pctx != nullptr) {
        auto* st = static_cast<API::FStructProperty*>(pctx)->get_struct();
        ctx_n = st != nullptr ? st->get_struct_size() : 0;
        if (ctx_n > 0 && ctx_n <= (int32_t)sizeof(ctx)) memcpy(ctx, b.p + pctx->get_offset(), (size_t)ctx_n); else ctx_n = 0;
    }
    if (canvas == nullptr || ctx_n == 0) { say("mat: no canvas (%s, context %d bytes)", obj_name(canvas).c_str(), ctx_n); return; }
    MpCall d(canvas, L"K2_DrawTexture");
    d.set(L"RenderTexture", tex);
    d.set_vec2(L"ScreenPosition", u0 * s_mp_rt_w, v0 * s_mp_rt_h);
    d.set_vec2(L"ScreenSize", (u1 - u0) * s_mp_rt_w, (v1 - v0) * s_mp_rt_h);
    d.set_vec2(L"CoordinatePosition", tex ? u0 : 0.0, tex ? v0 : 0.0);
    d.set_vec2(L"CoordinateSize", tex ? (u1 - u0) : 1.0, tex ? (v1 - v0) : 1.0);
    d.put(L"RenderColor", rgba, sizeof(float) * 4);
    d.set(L"BlendMode", (uint8_t)0);   // BLEND_Opaque: the tile's alpha is written, not blended
    d.set(L"Rotation", 0.0f);
    d.set_vec2(L"PivotPoint", 0.5, 0.5);
    const bool drawn = d.run(canvas);
    MpCall e(lib, L"EndDrawCanvasToRenderTarget");
    e.set(L"WorldContextObject", wc); e.put(L"Context", ctx, (size_t)ctx_n);
    e.run(lib);
    say("mat: tile %s uv (%.3f %.3f)-(%.3f %.3f) colour (%.2f %.2f %.2f %.2f) %s", tex ? obj_name(tex).c_str() : "white",
        u0, v0, u1, v1, rgba[0], rgba[1], rgba[2], rgba[3], drawn ? "drawn" : "FAILED");
}
struct MpArr { void* data; int32_t num; int32_t max; };
void mp_cpu(API::UObject* c) {
    auto** smp = c->get_property_data<API::UObject*>(L"StaticMesh");
    auto* sm = smp != nullptr ? *smp : nullptr;
    if (sm == nullptr || !uobject_slot_valid(sm)) { say("cpu: %s has no static mesh", obj_name(c).c_str()); return; }
    bool cpu = false;
    const bool have = mp_obj_bool(sm, L"bAllowCPUAccess", &cpu);
    int lods = -1, secs = -1;
    { MpCall k(sm, L"GetNumLODs"); if (k.run(sm)) lods = k.get<int32_t>(L"ReturnValue"); }
    { MpCall k(sm, L"GetNumSections"); k.set(L"InLOD", (int32_t)0); if (k.run(sm)) secs = k.get<int32_t>(L"ReturnValue"); }
    say("cpu: mesh %s bAllowCPUAccess %s, LODs %d, LOD0 sections %d", obj_name(sm).c_str(), have ? (cpu ? "TRUE" : "false") : "(no property)", lods, secs);
    if (!cpu) { say("cpu: no CPU access -- vertex data not read (it would crash)"); return; }
    auto* lib = mp_cdo(L"Class /Script/ProceduralMeshComponent.KismetProceduralMeshLibrary");
    if (lib == nullptr) { say("cpu: no KismetProceduralMeshLibrary"); return; }
    char path[MAX_PATH] = {0};
    GetTempPathA(MAX_PATH, path);
    strcat_s(path, "halo_meshdump.txt");
    FILE* f = nullptr; fopen_s(&f, path, "w");
    for (int s = 0; s < (secs > 0 ? secs : 1) && s < 16; ++s) {
        MpCall k(lib, L"GetSectionFromStaticMesh");
        k.set(L"InMesh", sm); k.set(L"LODIndex", (int32_t)0); k.set(L"SectionIndex", (int32_t)s);
        auto* pv = static_cast<MpArr*>(k.at(L"Vertices")); auto* pt = static_cast<MpArr*>(k.at(L"Triangles")); auto* pu = static_cast<MpArr*>(k.at(L"UVs"));
        if (!k.run(lib) || pv == nullptr || pt == nullptr || pu == nullptr) continue;
        // The out arrays are the engine's allocations; a dev probe leaks them rather than free them with the wrong allocator.
        const double* v = static_cast<const double*>(pv->data); const double* uv = static_cast<const double*>(pu->data);
        double lo[3] = {1e30, 1e30, 1e30}, hi[3] = {-1e30, -1e30, -1e30};
        for (int i = 0; i < pv->num && v; ++i) for (int a = 0; a < 3; ++a) { lo[a] = std::fmin(lo[a], v[i * 3 + a]); hi[a] = std::fmax(hi[a], v[i * 3 + a]); }
        say("cpu: section %d: %d vertices, %d indices, %d UVs, bounds (%.2f %.2f %.2f)-(%.2f %.2f %.2f)", s, pv->num, pt->num, pu->num, lo[0], lo[1], lo[2], hi[0], hi[1], hi[2]);
        if (f != nullptr) {
            fprintf(f, "section %d vertices %d indices %d\n", s, pv->num, pt->num);
            for (int i = 0; i < pv->num && v; ++i) fprintf(f, "v %.4f %.4f %.4f %.5f %.5f\n", v[i * 3], v[i * 3 + 1], v[i * 3 + 2], (uv && i < pu->num) ? uv[i * 2] : 0.0, (uv && i < pu->num) ? uv[i * 2 + 1] : 0.0);
            const int32_t* t = static_cast<const int32_t*>(pt->data);
            for (int i = 0; i + 2 < pt->num && t; i += 3) fprintf(f, "t %d %d %d\n", t[i], t[i + 1], t[i + 2]);
        }
    }
    if (f != nullptr) { fclose(f); say("cpu: dumped to %s", path); }
}

// plist=cur|base|masked|mid: walks the material's instance chain and logs, per instance, its texture parameter
// overrides and static switch overrides (name, association, layer index, value) and its material layers. Textures and
// switches set inside a material LAYER carry association 0 and the layer's index, and the global-name setters and
// getters do not reach them: tl:/gl: below do.
int mp_prop_off(API::UObject* o, const wchar_t* name) {
    for (API::UStruct* c = o->get_class(); c != nullptr; c = c->get_super_struct())
        if (auto* p = c->find_property(name)) return p->get_offset();
    return -1;
}
void mp_plist(API::UObject* m) {
    for (int depth = 0; m != nullptr && uobject_slot_valid(m) && depth < 6; ++depth) {
        auto* base = reinterpret_cast<uint8_t*>(m);
        say("plist: [%d] %s (%s)", depth, obj_name(m).c_str(), nw(class_name_of(m)).c_str());
        const int tp = mp_prop_off(m, L"TextureParameterValues");
        if (tp >= 0) {
            auto* a = reinterpret_cast<MpArr*>(base + tp);
            for (int i = 0; a->data != nullptr && i < a->num && i < 64; ++i) {
                auto* e = static_cast<uint8_t*>(a->data) + (size_t)i * 40;
                say("plist:   texture '%s' assoc %d layer %d = %s", nw(reinterpret_cast<API::FName*>(e)->to_string()).c_str(), e[8],
                    *reinterpret_cast<int32_t*>(e + 12), obj_name(*reinterpret_cast<API::UObject**>(e + 16)).c_str());
            }
        }
        const int sp = mp_prop_off(m, L"StaticParametersRuntime");
        if (sp >= 0) {
            auto* a = reinterpret_cast<MpArr*>(base + sp);
            for (int i = 0; a->data != nullptr && i < a->num && i < 128; ++i) {
                auto* e = static_cast<uint8_t*>(a->data) + (size_t)i * 40;
                say("plist:   switch '%s' assoc %d layer %d override %d = %d", nw(reinterpret_cast<API::FName*>(e)->to_string()).c_str(), e[8],
                    *reinterpret_cast<int32_t*>(e + 12), e[16] != 0, e[36] != 0);
            }
            for (int k = 0; k < 2; ++k) {   // MaterialLayers: the layer and blend function arrays
                auto* la = reinterpret_cast<MpArr*>(base + sp + 16 + k * 16);
                for (int i = 0; la->data != nullptr && i < la->num && i < 16; ++i)
                    say("plist:   %s[%d] = %s", k == 0 ? "layer" : "blend", i, obj_name(static_cast<API::UObject**>(la->data)[i]).c_str());
            }
        }
        const int pp = mp_prop_off(m, L"Parent");
        m = pp >= 0 ? *reinterpret_cast<API::UObject**>(base + pp) : nullptr;
    }
}
// FMaterialParameterInfo { FName Name; uint8 Association; int32 Index; } -- association 0 = a layer's parameter.
void mp_put_info(MpCall& k, const wchar_t* prop, const std::wstring& name, uint8_t assoc, int32_t index) {
    alignas(8) uint8_t info[16] = {0};
    const API::FName nm = make_fname(name.c_str());
    memcpy(info, &nm, sizeof(nm)); info[8] = assoc; memcpy(info + 12, &index, 4);
    k.put(prop, info, sizeof(info));
}

void mat_probe_tick(API::UObject* actor) {
    if (s_mp_last == g_cfg.ammo_probe_mat) return;
    s_mp_last = g_cfg.ammo_probe_mat;
    if (s_mp_last.empty()) return;
    const size_t colon = s_mp_last.find(':');
    std::string body = colon == std::string::npos ? s_mp_last : s_mp_last.substr(colon + 1);
    while (!body.empty() && (body.back() == '\r' || body.back() == '\n' || body.back() == ' ')) body.pop_back();
    say("mat sequence '%s'", body.c_str());
    size_t pos = 0;
    while (pos < body.size()) {
        size_t semi = body.find(';', pos); if (semi == std::string::npos) semi = body.size();
        std::string tok = body.substr(pos, semi - pos); pos = semi + 1;
        while (!tok.empty() && tok.front() == ' ') tok.erase(tok.begin());
        if (tok.empty()) continue;
        const size_t eq = tok.find('=');
        const std::string key = tok.substr(0, eq), val = eq == std::string::npos ? "" : tok.substr(eq + 1);
        if (key == "comp") {
            API::UObject* c = nullptr;
            c = val == "held" ? reload_engine_dev_held_mag()
                              : mp_actor_comp(actor, (val == "mag" || val.empty()) ? std::wstring(L"magazine") : mp_widen(val));
            if (c != s_mp_comp.get()) { s_mp_mid.set(nullptr); s_mp_orig.set(nullptr); }
            s_mp_comp.set(c);
            say("mat: comp=%s -> %s", val.c_str(), obj_name(c).c_str());
            continue;
        }
        if (s_mp_comp.get() == nullptr) s_mp_comp.set(mp_actor_comp(actor, L"magazine"));
        auto* c = s_mp_comp.get();
        if (c == nullptr) { say("mat: no component for '%s'", tok.c_str()); continue; }
        if (key == "loc") { mp_loc(c); continue; }
        if (key == "mat") {
            API::UObject* src = nullptr;
            if (val == "cur") src = mat_at(c, 0);
            else {
                const std::wstring path = val == "masked" ? L"MaterialInstanceConstant /Game/Weapons/Pistol/magnum/Default/Materials/MIP_Pistol_Magnum_Default_Masked.MIP_Pistol_Magnum_Default_Masked"
                                        : val == "base"   ? L"MaterialInstanceConstant /Game/Weapons/Pistol/magnum/Default/Materials/MIP_Pistol_Magnum_Default.MIP_Pistol_Magnum_Default"
                                        : mp_widen(val);
                src = API::get()->find_uobject<API::UObject>(path.c_str());
            }
            if (src == nullptr) { say("mat: source '%s' not loaded", val.c_str()); continue; }
            if (s_mp_orig.get() == nullptr) s_mp_orig.set(mat_at(c, 0));
            alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
            *reinterpret_cast<int32_t*>(p) = 0;
            *reinterpret_cast<void**>(p + 8) = src;
            c->call_function(L"CreateDynamicMaterialInstance", p);
            auto* mid = *reinterpret_cast<API::UObject**>(p + 24);
            s_mp_mid.set(mid);
            say("mat: %s from %s -> %s", obj_name(c).c_str(), obj_name(src).c_str(), mid ? mat_describe(mid).c_str() : "FAILED");
            continue;
        }
        if (key == "restore") {
            if (auto* o = s_mp_orig.get()) {
                alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
                *reinterpret_cast<int32_t*>(p) = 0; *reinterpret_cast<void**>(p + 8) = o;
                c->call_function(L"SetMaterial", p);
                say("mat: restored %s on %s", obj_name(o).c_str(), obj_name(c).c_str());
            }
            s_mp_mid.set(nullptr); s_mp_orig.set(nullptr);
            continue;
        }
        if (key.rfind("cpd:", 0) == 0) {
            float v = 0.0f; mp_floats(val, &v, 1);
            auto* fn = c->get_class()->find_function(L"SetCustomPrimitiveDataFloat");
            auto* pi = fn ? fn->find_property(L"DataIndex") : nullptr; auto* pv = fn ? fn->find_property(L"Value") : nullptr;
            if (pi == nullptr || pv == nullptr) { say("mat: SetCustomPrimitiveDataFloat unavailable"); continue; }
            alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
            *reinterpret_cast<int32_t*>(p + pi->get_offset()) = atoi(key.c_str() + 4);
            *reinterpret_cast<float*>(p + pv->get_offset()) = v;
            c->process_event(fn, p);
            say("mat: CPD[%d] = %.3f -> %s", atoi(key.c_str() + 4), v, cpd_of(c).c_str());
            continue;
        }
        if (key == "parts") {   // every mesh component of the weapon actor: name, mesh, visible/hidden, world position
            for (const wchar_t* prop : {L"BlueprintCreatedComponents", L"InstanceComponents"}) {
                auto* a = actor->get_property_data<MpArr>(prop);
                if (a == nullptr || a->data == nullptr || a->num <= 0 || a->num > 256) continue;
                for (int32_t i = 0; i < a->num; ++i) {
                    auto* pc = static_cast<API::UObject**>(a->data)[i];
                    if (pc == nullptr || !uobject_slot_valid(pc) || mat_count(pc) <= 0) continue;
                    std::string mesh = "-";
                    for (const wchar_t* mp : {L"StaticMesh", L"SkeletalMeshAsset", L"SkeletalMesh"})
                        if (auto** sm = pc->get_property_data<API::UObject*>(mp)) { if (*sm) mesh = obj_name(*sm); break; }
                    bool vis = false, hig = false;
                    mp_obj_bool(pc, L"bVisible", &vis); mp_obj_bool(pc, L"bHiddenInGame", &hig);
                    alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
                    pc->call_function(L"K2_GetComponentLocation", p);
                    const double* l = reinterpret_cast<const double*>(p);
                    say("parts: %s [%s] mesh %s visible %d hiddenInGame %d at (%.2f %.2f %.2f)", obj_name(pc).c_str(), nw(class_name_of(pc)).c_str(),
                        mesh.c_str(), vis, hig, l[0], l[1], l[2]);
                }
            }
            continue;
        }
        if (key == "vis") {   // SetVisibility(val, propagate)
            MpCall k(c, L"SetVisibility"); k.set_bool(L"bNewVisibility", atoi(val.c_str()) != 0); k.set_bool(L"bPropagateToChildren", true);
            say("mat: %s SetVisibility(%s) %s", obj_name(c).c_str(), val.c_str(), k.run(c) ? "ok" : "FAILED");
            continue;
        }
        if (key == "drop") {   // move the component by (dx,dy,dz) cm in WORLD space (teleport, no sweep)
            float d[3] = {0, 0, 0}; mp_floats(val, d, 3);
            MpCall k(c, L"K2_AddWorldOffset");
            const double dv[3] = {d[0], d[1], d[2]}; k.put(L"DeltaLocation", dv, sizeof(dv));
            k.set_bool(L"bSweep", false); k.set_bool(L"bTeleport", true);
            say("mat: %s world offset (%.1f %.1f %.1f) %s", obj_name(c).c_str(), d[0], d[1], d[2], k.run(c) ? "ok" : "FAILED");
            mp_loc(c);
            continue;
        }
        if (key == "cpu") { mp_cpu(c); continue; }
        if (key == "plist") {
            API::UObject* m = val == "mid" ? s_mp_mid.get() : val == "cur" || val.empty() ? mat_at(c, 0)
                            : API::get()->find_uobject<API::UObject>(val == "masked" ? L"MaterialInstanceConstant /Game/Weapons/Pistol/magnum/Default/Materials/MIP_Pistol_Magnum_Default_Masked.MIP_Pistol_Magnum_Default_Masked"
                                                                    : val == "base" ? L"MaterialInstanceConstant /Game/Weapons/Pistol/magnum/Default/Materials/MIP_Pistol_Magnum_Default.MIP_Pistol_Magnum_Default"
                                                                    : mp_widen(val).c_str());
            if (m == nullptr) say("plist: '%s' not found", val.c_str()); else mp_plist(m);
            continue;
        }
        if (key == "rt")     { float f[7] = {512, 512, 2, 0, 0, 0, 0}; mp_floats(val, f, 7); mp_rt_create(actor, f); continue; }
        if (key == "rtfill") { float f[4] = {0, 0, 0, 0}; mp_floats(val, f, 4); mp_rt_fill(actor, f); continue; }
        if (key == "rtbox")  { float f[8] = {0, 0, 1, 1, 0, 0, 0, 0}; mp_floats(val, f, 8); mp_rt_tile(actor, nullptr, f[0], f[1], f[2], f[3], f + 4); continue; }
        auto* mid = s_mp_mid.get();
        if (mid == nullptr) { say("mat: '%s' needs mat= first", tok.c_str()); continue; }
        if (key == "rtcopy") {
            MpCall g(mid, L"K2_GetTextureParameterValue"); g.set_name(L"ParameterName", mp_widen(val));
            auto* tex = g.run(mid) ? g.get<API::UObject*>(L"ReturnValue") : nullptr;
            const float white[4] = {1, 1, 1, 1};
            if (tex == nullptr) say("mat: rtcopy: '%s' has no texture", val.c_str());
            else mp_rt_tile(actor, tex, 0.0, 0.0, 1.0, 1.0, white);
            continue;
        }
        if (key.rfind("t:", 0) == 0) {
            API::UObject* tex = val == "rt" ? s_mp_rt.get() : API::get()->find_uobject<API::UObject>(mp_widen(val).c_str());
            if (tex == nullptr) { say("mat: texture '%s' not available", val.c_str()); continue; }
            MpCall s(mid, L"SetTextureParameterValue"); s.set_name(L"ParameterName", mp_widen(key.substr(2))); s.set(L"Value", tex);
            const bool ran = s.run(mid);
            MpCall g(mid, L"K2_GetTextureParameterValue"); g.set_name(L"ParameterName", mp_widen(key.substr(2)));
            auto* back = g.run(mid) ? g.get<API::UObject*>(L"ReturnValue") : nullptr;
            say("mat: texture '%s' = %s %s (reads back %s)", key.substr(2).c_str(), obj_name(tex).c_str(), ran ? "set" : "FAILED", obj_name(back).c_str());
            continue;
        }
        if (key.rfind("tl:", 0) == 0 || key.rfind("gl:", 0) == 0) {   // layer 0's texture parameter: set (tl:) / read (gl:)
            const std::wstring nm = mp_widen(key.substr(3));
            if (key[0] == 't') {
                API::UObject* tex = val == "rt" ? s_mp_rt.get() : API::get()->find_uobject<API::UObject>(mp_widen(val).c_str());
                if (tex == nullptr) { say("mat: texture '%s' not available", val.c_str()); continue; }
                MpCall s(mid, L"SetTextureParameterValueByInfo"); mp_put_info(s, L"ParameterInfo", nm, 0, 0); s.set(L"Value", tex);
                say("mat: layer texture '%s' = %s %s", key.substr(3).c_str(), obj_name(tex).c_str(), s.run(mid) ? "set" : "FAILED");
            }
            MpCall g(mid, L"K2_GetTextureParameterValueByInfo"); mp_put_info(g, L"ParameterInfo", nm, 0, 0);
            auto* back = g.run(mid) ? g.get<API::UObject*>(L"ReturnValue") : nullptr;
            say("mat: layer texture '%s' reads %s", key.substr(3).c_str(), obj_name(back).c_str());
            continue;
        }
        if (key.rfind("gt:", 0) == 0) {
            MpCall g(mid, L"K2_GetTextureParameterValue"); g.set_name(L"ParameterName", mp_widen(key.substr(3)));
            auto* tex = g.run(mid) ? g.get<API::UObject*>(L"ReturnValue") : nullptr;
            say("mat: texture '%s' reads %s (%s)", key.substr(3).c_str(), obj_name(tex).c_str(), tex ? nw(class_name_of(tex)).c_str() : "-");
            continue;
        }
        if (key.rfind("s:", 0) == 0) {
            float v = 0.0f; mp_floats(val, &v, 1);
            const std::wstring nm = mp_widen(key.substr(2));
            float back = 0.0f;
            if (mp_call_named(mid, L"SetScalarParameterValue", L"ParameterName", nm, L"Value", &v, 1, nullptr, 0))
                mp_call_named(mid, L"K2_GetScalarParameterValue", L"ParameterName", nm, nullptr, nullptr, 0, &back, 1);
            say("mat: scalar '%s' = %.4f (reads back %.4f)", key.substr(2).c_str(), v, back);
        } else if (key.rfind("v:", 0) == 0) {
            float v[4] = {0, 0, 0, 1}; mp_floats(val, v, 4);
            const std::wstring nm = mp_widen(key.substr(2));
            float back[4] = {0, 0, 0, 0};
            if (mp_call_named(mid, L"SetVectorParameterValue", L"ParameterName", nm, L"Value", v, 4, nullptr, 0))
                mp_call_named(mid, L"K2_GetVectorParameterValue", L"ParameterName", nm, nullptr, nullptr, 0, back, 4);
            say("mat: vector '%s' = (%.3f %.3f %.3f %.3f) (reads back %.3f %.3f %.3f %.3f)", key.substr(2).c_str(), v[0], v[1], v[2], v[3], back[0], back[1], back[2], back[3]);
        } else if (key.rfind("g:", 0) == 0) {
            float back = 0.0f;
            mp_call_named(mid, L"K2_GetScalarParameterValue", L"ParameterName", mp_widen(key.substr(2)), nullptr, nullptr, 0, &back, 1);
            say("mat: scalar '%s' reads %.4f", key.substr(2).c_str(), back);
        } else if (key.rfind("gv:", 0) == 0) {
            float back[4] = {0, 0, 0, 0};
            mp_call_named(mid, L"K2_GetVectorParameterValue", L"ParameterName", mp_widen(key.substr(3)), nullptr, nullptr, 0, back, 4);
            say("mat: vector '%s' reads (%.3f %.3f %.3f %.3f)", key.substr(3).c_str(), back[0], back[1], back[2], back[3]);
        } else {
            say("mat: unknown op '%s'", tok.c_str());
        }
    }
}

// ================================================================================================ input
std::atomic<long long> s_rt_until{0}, s_x_until{0}, s_y_until{0};
std::atomic<uint32_t> s_xi_tid{0};
struct Step { char kind; int ms; const char* hand = nullptr; };
std::vector<Step> s_steps; size_t s_step_i = 0; long long s_step_until = 0;
std::string s_do_last;

void do_parse(const std::string& spec) {
    s_steps.clear(); s_step_i = 0; s_step_until = 0;
    const size_t colon = spec.find(':');
    const std::string body = colon == std::string::npos ? spec : spec.substr(colon + 1);
    size_t pos = 0;
    while (pos < body.size()) {
        size_t comma = body.find(',', pos); if (comma == std::string::npos) comma = body.size();
        std::string tok = body.substr(pos, comma - pos);
        while (!tok.empty() && tok.front() == ' ') tok.erase(tok.begin());
        const int n = atoi(tok.c_str() + strcspn(tok.c_str(), "0123456789"));
        if      (tok.rfind("fire", 0) == 0)   s_steps.push_back({'f', n > 0 ? n : 100});
        else if (tok.rfind("shots", 0) == 0)  for (int i = 0; i < (n > 0 ? n : 1); ++i) { s_steps.push_back({'f', 90}); s_steps.push_back({'w', 260}); }
        else if (tok.rfind("reload", 0) == 0) s_steps.push_back({'r', n > 0 ? n : 110});
        else if (tok.rfind("swap", 0) == 0)   s_steps.push_back({'s', n > 0 ? n : 110});
        else if (tok.rfind("wait", 0) == 0)   s_steps.push_back({'w', n});
        else if (tok.rfind("refresh", 0) == 0) s_steps.push_back({'R', 0});
        else if (tok.rfind("cradle", 0) == 0)  s_steps.push_back({'C', 0});
        else if (tok == "drop")   s_steps.push_back({'H', 0, "drop"});
        else if (tok == "grab")   s_steps.push_back({'H', 0, "grab"});
        else if (tok == "seat")   s_steps.push_back({'H', 0, "seat"});
        else if (tok == "cancel") s_steps.push_back({'H', 0, "cancel"});
        else if (tok == "rack")   s_steps.push_back({'H', 0, "rack"});
        else if (tok == "shell")  s_steps.push_back({'H', 0, "shell"});
        pos = comma + 1;
    }
    say("input sequence '%s': %zu step(s)", spec.c_str(), s_steps.size());
}
void do_tick(const Mag& m) {
    if (s_do_last != g_cfg.ammo_probe_do) { s_do_last = g_cfg.ammo_probe_do; if (!s_do_last.empty()) do_parse(s_do_last); else s_steps.clear(); }
    const long long now = qpc_now();
    if (s_step_i >= s_steps.size() || now < s_step_until) return;
    const Step st = s_steps[s_step_i++];
    switch (st.kind) {
    case 'f': s_rt_until = now + ms_to_counts(st.ms); s_step_until = now + ms_to_counts(st.ms + 40); break;
    case 'r': s_x_until  = now + ms_to_counts(st.ms); s_step_until = now + ms_to_counts(st.ms + 120); break;
    case 's': s_y_until  = now + ms_to_counts(st.ms); s_step_until = now + ms_to_counts(st.ms + 120); break;
    case 'w': s_step_until = now + ms_to_counts(st.ms); break;
    case 'R': widgets_refresh(); s_step_until = now; break;
    case 'C': cradle_report("asked"); s_step_until = now; break;
    case 'H': reload_engine_dev_step(st.hand); s_step_until = now; break;
    }
    if (st.kind != 'w') say("step %zu/%zu %c%d (rounds %d, reserve %d, reloading %d)", s_step_i, s_steps.size(), st.kind, st.ms, m.loaded, m.inv, m.reloading);
    if (s_step_i == s_steps.size()) say("input sequence done");
}

// ================================================================================================ the tick
API::UObject* s_last_comp = nullptr;
Mag s_last, s_last_bp;
int s_last_fps = -999, s_last_frame = -999;
int s_last_fake = -1, s_last_refresh = 0, s_last_digits = -1;
uint32_t s_tick_tid = 0;
std::atomic<uint32_t> s_render_tid{0};
long long s_cost_said = 0;
long long s_report_at[3] = {0, 0, 0}; const char* s_report_why[3] = {"", "", ""};
bool s_was_on = false;

// The held first-person weapon's AnimBP: FirstPersonState and the ammunition frame.
void anim_state(API::UObject* actor, int* fps, int* frame) {
    *fps = -1; *frame = -1;
    if (actor == nullptr) return;
    struct TArr { API::UObject** data; int32_t num; int32_t max; };
    for (const wchar_t* prop : {L"BlueprintCreatedComponents", L"InstanceComponents"}) {
        auto* a = actor->get_property_data<TArr>(prop);
        if (a == nullptr || IsBadReadPtr(a, sizeof(TArr)) || a->data == nullptr || a->num <= 0 || a->num > 256) continue;
        for (int32_t i = 0; i < a->num; ++i) {
            auto* c = a->data[i];
            if (c == nullptr || !uobject_slot_valid(c) || c->get_fname() == nullptr || c->get_fname()->to_string() != L"Default") continue;
            auto* ai = obj_ptr(c, L"AnimScriptInstance"); if (ai == nullptr) return;
            *fps = (int)obj_num(ai, L"FirstPersonState");
            *frame = (int)obj_num(ai, L"PrimaryAmmunition_ExplicitFrame");
            return;
        }
    }
}

// ================================================================================================ the parts recorder
// ammoprobeparts=1: while the game reloads, and for 1.5 s after a shot, every tick: where the held weapon's
// own parts (each static mesh on one of its sockets: the magazine, the shotgun's shell, a slide or a handle)
// sit in the frame of the arms' LEFT hand bones, and where that hand sits in the gun mesh's frame. The grip
// poses for a magazine or a shell, and the support hand on a slide or a handle, are read off the game's own
// reload animations this way (run it with reloadvr=0 slidevr=0 so the stock reload plays). 2 = every tick.
struct alignas(16) XfD { double qx, qy, qz, qw; double tx, ty, tz; double pad0; double sx, sy, sz; double pad1; };
struct QDd { double x, y, z, w; };
QDd qd_mul2(const QDd& a, const QDd& b) {
    return QDd{ a.w*b.x + a.x*b.w + a.y*b.z - a.z*b.y, a.w*b.y - a.x*b.z + a.y*b.w + a.z*b.x,
                a.w*b.z + a.x*b.y - a.y*b.x + a.z*b.w, a.w*b.w - a.x*b.x - a.y*b.y - a.z*b.z };
}
void qd_rot2(const QDd& q, const double v[3], double out[3]) {
    const double cx = q.y*v[2] - q.z*v[1], cy = q.z*v[0] - q.x*v[2], cz = q.x*v[1] - q.y*v[0];
    const double dx = q.y*cz - q.z*cy,     dy = q.z*cx - q.x*cz,     dz = q.x*cy - q.y*cx;
    out[0] = v[0] + 2.0*(q.w*cx + dx); out[1] = v[1] + 2.0*(q.w*cy + dy); out[2] = v[2] + 2.0*(q.w*cz + dz);
}
bool pr_socket(API::UObject* comp, const wchar_t* name, XfD* out) {
    auto* cls = comp ? comp->get_class() : nullptr;
    auto* fn = cls ? cls->find_function(L"GetSocketTransform") : nullptr;
    if (fn == nullptr) return false;
    auto* pn = fn->find_property(L"InSocketName"); auto* ps = fn->find_property(L"TransformSpace"); auto* pr = fn->find_property(L"ReturnValue");
    if (pn == nullptr || ps == nullptr || pr == nullptr) return false;
    alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
    const API::FName nm = make_fname(name);
    memcpy(p + pn->get_offset(), &nm, sizeof(API::FName));
    p[ps->get_offset()] = 0;   // RTS_World
    comp->process_event(fn, p);
    memcpy(out, p + pr->get_offset(), sizeof(XfD));
    return true;
}
bool pr_socket_exists(API::UObject* comp, const wchar_t* name) {
    auto* cls = comp ? comp->get_class() : nullptr;
    auto* fn = cls ? cls->find_function(L"DoesSocketExist") : nullptr;
    if (fn == nullptr) return false;
    auto* pn = fn->find_property(L"InSocketName"); auto* pr = fn->find_property(L"ReturnValue");
    if (pn == nullptr || pr == nullptr) return false;
    alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
    const API::FName nm = make_fname(name);
    memcpy(p + pn->get_offset(), &nm, sizeof(API::FName));
    comp->process_event(fn, p);
    return p[pr->get_offset()] != 0;
}
bool pr_world(API::UObject* comp, XfD* out) {
    auto* cls = comp ? comp->get_class() : nullptr;
    auto* fn = cls ? cls->find_function(L"K2_GetComponentToWorld") : nullptr;
    if (fn == nullptr) return false;
    auto* pr = fn->find_property(L"ReturnValue");
    if (pr == nullptr) return false;
    alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
    comp->process_event(fn, p);
    memcpy(out, p + pr->get_offset(), sizeof(XfD));
    return true;
}
// b in a's frame: position in cm along a's own axes (a's scale divided out), rotation as a quaternion.
std::string pr_rel(const XfD& a, const XfD& b) {
    const QDd qa{-a.qx, -a.qy, -a.qz, a.qw}, qb{b.qx, b.qy, b.qz, b.qw};
    const double d[3] = {b.tx - a.tx, b.ty - a.ty, b.tz - a.tz};
    double l[3]; qd_rot2(qa, d, l);
    const double s = (a.sx > 1e-6) ? a.sx : 1.0;
    const QDd q = qd_mul2(qa, qb);
    char buf[160];
    snprintf(buf, sizeof(buf), "p(%.2f %.2f %.2f) q(%.4f %.4f %.4f %.4f)", l[0] / s, l[1] / s, l[2] / s, q.x, q.y, q.z, q.w);
    return buf;
}
API::UObject* s_pr_arms = nullptr;
const wchar_t* s_pr_wrist = nullptr; const wchar_t* s_pr_grip = nullptr; const wchar_t* s_pr_wrist_r = nullptr;
int s_pr_loaded_prev = -1; long long s_pr_shot_at = 0, s_pr_rel_end = 0; bool s_pr_rel_prev = false;
void parts_record(API::UObject* actor, const Mag& m) {
    if (g_cfg.ammo_probe_parts == 0 || actor == nullptr) return;
    const long long now = qpc_now();
    if (m.ok) {
        if (s_pr_loaded_prev >= 0 && m.loaded < s_pr_loaded_prev) s_pr_shot_at = now;
        s_pr_loaded_prev = m.loaded;
        if (s_pr_rel_prev && !m.reloading) s_pr_rel_end = now;
        s_pr_rel_prev = m.reloading != 0;
    }
    const bool window = g_cfg.ammo_probe_parts >= 2 || (m.ok && m.reloading) ||
                        (s_pr_shot_at != 0 && now - s_pr_shot_at < ms_to_counts(1500)) ||
                        (s_pr_rel_end != 0 && now - s_pr_rel_end < ms_to_counts(800));
    if (!window) return;
    // The arms: the weapon actor's root is attached to them (at PrimaryWeapon).
    auto* root = obj_ptr(actor, L"RootComponent");
    auto* arms = obj_ptr(root, L"AttachParent");
    if (arms == nullptr || class_name_of(arms).find(L"BPC_FP_SkeletalMesh_C") == std::wstring::npos) return;
    if (arms != s_pr_arms) {
        s_pr_arms = arms; s_pr_wrist = nullptr; s_pr_grip = nullptr; s_pr_wrist_r = nullptr;
        for (const wchar_t* n : {L"Wrist_L", L"wrist_l", L"Hand_L", L"hand_l"}) if (pr_socket_exists(arms, n)) { s_pr_wrist = n; break; }
        for (const wchar_t* n : {L"Grip_L", L"grip_l"}) if (pr_socket_exists(arms, n)) { s_pr_grip = n; break; }
        for (const wchar_t* n : {L"Wrist_R", L"wrist_r", L"Hand_R", L"hand_r"}) if (pr_socket_exists(arms, n)) { s_pr_wrist_r = n; break; }
        say("partrec: arms %s, left wrist bone %s, left grip bone %s, right wrist bone %s", obj_name(arms).c_str(),
            s_pr_wrist ? nw(s_pr_wrist).c_str() : "NONE", s_pr_grip ? nw(s_pr_grip).c_str() : "NONE", s_pr_wrist_r ? nw(s_pr_wrist_r).c_str() : "NONE");
    }
    if (s_pr_wrist == nullptr) return;
    // The gun mesh ("Default") and every static mesh part attached to it, with the socket it rides.
    API::UObject* gun = nullptr;
    std::vector<API::UObject*> comps;
    struct TArr { API::UObject** data; int32_t num; int32_t max; };
    for (const wchar_t* prop : {L"BlueprintCreatedComponents", L"InstanceComponents"}) {
        auto* a = actor->get_property_data<TArr>(prop);
        if (a == nullptr || IsBadReadPtr(a, sizeof(TArr)) || a->data == nullptr || a->num <= 0 || a->num > 256) continue;
        for (int32_t i = 0; i < a->num; ++i) {
            auto* c = a->data[i];
            if (c == nullptr || !uobject_slot_valid(c) || c->get_fname() == nullptr) continue;
            if (c->get_fname()->to_string() == L"Default") gun = c;
            comps.push_back(c);
        }
    }
    if (gun == nullptr) return;
    XfD wl{}, wr{}, gp{}, gw{};
    if (!pr_socket(arms, s_pr_wrist, &wl) || !pr_world(gun, &gw)) return;
    const bool have_grip = s_pr_grip != nullptr && pr_socket(arms, s_pr_grip, &gp);
    const bool have_r = s_pr_wrist_r != nullptr && pr_socket(arms, s_pr_wrist_r, &wr);
    std::string line = "wristL/gun " + pr_rel(gw, wl);
    if (have_grip) line += " | gripL/wristL " + pr_rel(wl, gp);
    if (have_r) line += " | wristR/gun " + pr_rel(gw, wr);
    int parts = 0;
    for (auto* c : comps) {
        auto** pp = c->get_property_data<API::UObject*>(L"AttachParent");
        if (pp == nullptr || IsBadReadPtr(pp, sizeof(void*)) || *pp != gun) continue;
        auto** pm = c->get_property_data<API::UObject*>(L"StaticMesh");
        if (pm == nullptr || IsBadReadPtr(pm, sizeof(void*)) || *pm == nullptr || (*pm)->get_fname() == nullptr) continue;
        auto* sock = c->get_property_data<API::FName>(L"AttachSocketName");
        const std::string sn = (sock != nullptr && !IsBadReadPtr(sock, sizeof(API::FName))) ? nw(sock->to_string()) : "?";
        XfD pw{};
        if (!pr_world(c, &pw)) continue;
        line += " | " + sn + " /wristL " + pr_rel(wl, pw) + " /gun " + pr_rel(gw, pw);
        if (++parts >= 6) break;
    }
    say("partrec rl=%d loaded=%d %s", m.ok ? m.reloading : -1, m.ok ? m.loaded : -1, line.c_str());
}

} // namespace

void ammo_probe_tick() {
    const bool on = g_cfg.ammo_probe != 0;
    if (!on) {
        if (s_was_on) { s_was_on = false; s_hook_fake.store(-1); say("off"); }
        s_rt_until = 0; s_x_until = 0; s_y_until = 0;
        return;
    }
    if (!s_was_on) { s_was_on = true; say("on"); }
    // Every thread id seen per lane, logged once when a new one appears (the XInput hook is called
    // from more than one thread, so a last-seen value would flap every second).
    {
        static std::vector<std::pair<char, uint32_t>> s_seen;
        const std::pair<char, uint32_t> now_ids[4] = { {'T', GetCurrentThreadId()}, {'R', s_render_tid.load()},
                                                       {'X', s_xi_tid.load()}, {'H', s_hk_tid.load()} };
        s_tick_tid = now_ids[0].second;
        for (const auto& id : now_ids) {
            if (id.second == 0) continue;
            bool known = false; for (const auto& s : s_seen) if (s == id) { known = true; break; }
            if (known) continue;
            s_seen.push_back(id);
            say("thread: %s on %u (engine tick thread %u)", id.first == 'T' ? "engine tick" : id.first == 'R' ? "render callback"
                : id.first == 'X' ? "XInput hook" : "GetMagazine hook", id.second, s_tick_tid);
        }
    }

    widgets_find();
    API::UObject* backpack = nullptr;
    API::UObject* comp = held_component(&backpack);
    API::UObject* cradle_comp = nullptr;
    for (auto& t : s_cradles) if (auto* c = t.get()) if ((cradle_comp = obj_ptr(c, L"PrimaryWeaponComponent")) != nullptr) break;
    if (comp != s_last_comp) {
        say("held weapon component: %s (outer %s), the HUD cradle's: %s (outer %s), backpack %s", obj_name(comp).c_str(),
            comp ? obj_name(comp->get_outer()).c_str() : "-", obj_name(cradle_comp).c_str(),
            cradle_comp ? obj_name(cradle_comp->get_outer()).c_str() : "-", obj_name(backpack).c_str());
        s_last_comp = comp; s_last = Mag{}; s_last_bp = Mag{};
    }
    s_hook_primary.store(comp, std::memory_order_relaxed);
    s_hook_cradle.store(cradle_comp, std::memory_order_relaxed);
    mag_fn_resolve(comp);
    if (g_cfg.ammo_probe_hook != 0) hook_install();

    const Mag m = mag_read(comp, 0);
    // The held weapon's actor: the rig's, else the owner of the component the HUD draws (no rig
    // without controller poses, and the measurements here do not need one).
    API::UObject* actor = fp_weapon_actor();
    if (actor == nullptr && comp != nullptr) {
        auto* o = comp->get_outer();
        if (o != nullptr && uobject_slot_valid(o) && class_name_of(o).find(L"WeaponActor") != std::wstring::npos) actor = o;
    }
    int fps = -1, frame = -1; anim_state(actor, &fps, &frame);
    parts_record(actor, m);
    if (m.ok && (!m.same(s_last) || fps != s_last_fps || frame != s_last_frame)) {
        say("mag loaded=%d/%d reserve=%d/%d reloading=%d timer=%.3f canfire=%d result=%d | FirstPersonState=%d ExplicitFrame=%d",
            m.loaded, m.loaded_max, m.inv, m.inv_max, m.reloading, m.timer, m.can_fire, m.result, fps, frame);
        if (m.loaded != s_last.loaded || m.inv != s_last.inv) {
            s_report_at[0] = qpc_now() + ms_to_counts(150); s_report_why[0] = "150 ms after a count change";
            display_report("count changed");
        }
        s_last = m; s_last_fps = fps; s_last_frame = frame;
    }
    if (backpack != nullptr) {
        const Mag b = mag_read(backpack, 0);
        if (b.ok && !b.same(s_last_bp)) { say("backpack loaded=%d/%d reserve=%d reloading=%d", b.loaded, b.loaded_max, b.inv, b.reloading); s_last_bp = b; }
    }
    display_survey(actor);

    // H2: the fake count and the forced refresh.
    if (g_cfg.ammo_probe_fake != s_last_fake) {
        s_last_fake = g_cfg.ammo_probe_fake; s_hook_fake.store(s_last_fake);
        say("fake RoundsLoaded -> %d", s_last_fake);
    }
    if (g_cfg.ammo_probe_refresh != s_last_refresh) { s_last_refresh = g_cfg.ammo_probe_refresh; widgets_refresh(); }
    if (g_cfg.ammo_probe_digits != s_last_digits) {
        s_last_digits = g_cfg.ammo_probe_digits;
        if (s_last_digits >= 0) {
            display_report("before the write");
            display_set(s_last_digits, g_cfg.ammo_probe_digits_mode);
            s_report_at[1] = qpc_now() + ms_to_counts(100);  s_report_why[1] = "100 ms after the digit write";
            s_report_at[2] = qpc_now() + ms_to_counts(3000); s_report_why[2] = "3 s after the digit write";
        }
    }
    const long long now = qpc_now();
    if (s_readback_at != 0 && now >= s_readback_at) { s_readback_at = 0; cradle_report(s_readback_why); }
    if (s_report_at[0] != 0 && now >= s_report_at[0]) { s_report_at[0] = 0; cradle_report(s_report_why[0]); }
    for (int i = 1; i < 3; ++i) if (s_report_at[i] != 0 && now >= s_report_at[i]) { s_report_at[i] = 0; display_report(s_report_why[i]); }

    hook_report();
    do_tick(m);
    mat_probe_tick(actor);

    if (s_call_n > 0 && now - s_cost_said > ms_to_counts(10000)) {
        s_cost_said = now;
        say("cost: GetMagazine %u call(s), mean %.1f us, max %.1f us", s_call_n, s_call_us_sum / s_call_n, s_call_us_max);
        s_call_us_sum = 0.0; s_call_us_max = 0.0; s_call_n = 0;
    }
}

void ammo_probe_render_frame() {
    if (g_cfg.ammo_probe == 0) return;
    s_render_tid.store(GetCurrentThreadId(), std::memory_order_relaxed);
}

void ammo_probe_xinput(_XINPUT_STATE* state) {
    if (state == nullptr || g_cfg.ammo_probe == 0) return;
    s_xi_tid.store(GetCurrentThreadId(), std::memory_order_relaxed);
    const long long now = qpc_now();
    if (now < s_rt_until.load(std::memory_order_relaxed)) state->Gamepad.bRightTrigger = 255;
    if (now < s_x_until.load(std::memory_order_relaxed))  state->Gamepad.wButtons |= (WORD)(g_cfg.reload_mask != 0 ? g_cfg.reload_mask : 0x4000);
    if (now < s_y_until.load(std::memory_order_relaxed))  state->Gamepad.wButtons |= (WORD)XINPUT_GAMEPAD_Y;
}

} // namespace halo

#else  // player builds: the probe does not exist

namespace halo {
void ammo_probe_tick() {}
void ammo_probe_render_frame() {}
void ammo_probe_xinput(_XINPUT_STATE*) {}
} // namespace halo

#endif
