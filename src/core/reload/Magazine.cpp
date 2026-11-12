#include "core/reload/Magazine.hpp"

#include "Rig.hpp"        // fp_weapon_actor
#include "UeObject.hpp"   // RIG_PARAM_BUF, uobject_slot_valid, class_name_of, narrow
#include "uevr/API.hpp"

#include <Windows.h>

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
    comp->process_event(s_l.fn, p);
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
                   && m.loaded <= m.loaded_max + 1;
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

} // namespace halo
