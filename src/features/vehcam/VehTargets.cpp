#include "features/vehcam/VehTargets.hpp"

#include "UeObject.hpp"                       // TrackedObject, uobject_slot_valid, RIG_PARAM_BUF
#include "features/vehcam/VehCamMath.hpp"     // pointed_at

#include <Windows.h>

#include <cmath>

using uevr::API;

namespace halo {

namespace {

// The parent of every vehicle and turret actor in the game, found by climbing from the ship you sit in: no search
// of the object array, and no path that a patch could move. nullptr = a build without it, and the aim keeps its
// fixed distance.
API::UClass* vehicle_class(const API::UObject* own) {
    for (API::UStruct* c = own != nullptr ? own->get_class() : nullptr; c != nullptr; c = c->get_super_struct()) {
        const auto* n = c->get_fname();
        if (n != nullptr && n->to_string() == L"BP_BaseVehicleActor_C") return reinterpret_cast<API::UClass*>(c);
    }
    return nullptr;
}

constexpr int   kMax = 32;
constexpr float kFar = 100000.0f;   // cm
TrackedObject s_ship[kMax];
float         s_ship_d2[kMax];     // each one's squared distance when it was listed
int           s_ship_n = 0;

// AActor::bHidden, one bit of a shared byte. The game hides a vehicle that is dead, parked in its pool or
// too far off to be simulated, and leaves it standing where it was.
int32_t s_hid_off = -1;
uint8_t s_hid_mask = 0;

bool shown(const API::UObject* a) {
    return (*(reinterpret_cast<const uint8_t*>(a) + s_hid_off) & s_hid_mask) == 0;
}

// An actor's location by AActor::K2_GetActorLocation, the function looked up ONCE: call_ret_vec3 finds it by
// name on every call, and this runs up to 32 times a tick in the Seraph. The same return layout (an FVector of
// doubles at offset 0); without the function, call_ret_vec3 as before.
bool actor_location(API::UObject* a, Vec3* out) {
    static API::UFunction* s_loc = nullptr;
    static bool s_tried = false;
    if (!s_tried) {
        s_tried = true;
        auto* ac = API::get()->find_uobject<API::UClass>(L"Class /Script/Engine.Actor");
        s_loc = ac ? ac->find_function(L"K2_GetActorLocation") : nullptr;
    }
    if (s_loc == nullptr) return call_ret_vec3(a, L"K2_GetActorLocation", out);
    if (a == nullptr || out == nullptr) return false;
    alignas(16) uint8_t params[RIG_PARAM_BUF] = {0};
    a->process_event(s_loc, params);
    const auto* d = reinterpret_cast<const double*>(params);
    if (!std::isfinite(d[0]) || !std::isfinite(d[1]) || !std::isfinite(d[2])) return false;
    *out = Vec3{(float)d[0], (float)d[1], (float)d[2]};
    return true;
}

void list_ships(const Vec3& o, const API::UObject* own) {
    static API::UClass* s_lib = nullptr; static API::UFunction* s_fn = nullptr;
    static int s_state = -1;   // -1 not tried; 0 unusable; 1 ready
    s_ship_n = 0;
    if (s_state < 0) {
        s_state = 0;
        s_lib = API::get()->find_uobject<API::UClass>(L"Class /Script/Engine.GameplayStatics");
        s_fn  = s_lib ? s_lib->find_function(L"GetAllActorsOfClass") : nullptr;
        auto* ac = API::get()->find_uobject<API::UClass>(L"Class /Script/Engine.Actor");
        auto* hp = ac ? ac->find_property(L"bHidden") : nullptr;
        if (hp != nullptr && hp->get_class() != nullptr && hp->get_class()->get_fname()->to_string() == L"BoolProperty") {
            auto* bp = reinterpret_cast<API::FBoolProperty*>(hp);
            s_hid_off = hp->get_offset() + (int32_t)bp->get_byte_offset();
            s_hid_mask = (uint8_t)bp->get_byte_mask();
        }
        if (s_fn != nullptr && s_hid_off > 0 && s_hid_mask != 0) s_state = 1;
        else API::get()->log_error("[Halo-CampE-UEVR] VEHAIM: no way to list ships (fn %d hidden %d) -- the Seraph's guns "
                                   "cross your line at a fixed distance in open space", s_fn != nullptr, (int)s_hid_mask);
    }
    if (s_state != 1) return;
    auto* cls = vehicle_class(own);
    if (cls == nullptr) {
        static bool s_said_cls = false;
        if (!s_said_cls && own != nullptr) {
            s_said_cls = true;
            API::get()->log_info("[Halo-CampE-UEVR] VEHAIM: this ship has no BP_BaseVehicleActor parent -- other ships' distances are not read");
        }
        return;
    }
    auto* cdo = s_lib->get_class_default_object();
    auto* pc = API::get()->get_player_controller(0);
    auto* p_ctx = s_fn->find_property(L"WorldContextObject");
    auto* p_cls = s_fn->find_property(L"ActorClass");
    auto* p_out = s_fn->find_property(L"OutActors");
    if (cdo == nullptr || pc == nullptr || p_ctx == nullptr || p_cls == nullptr || p_out == nullptr
        || s_fn->get_properties_size() > (int32_t)RIG_PARAM_BUF) return;
    alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
    *reinterpret_cast<API::UObject**>(p + p_ctx->get_offset()) = pc;
    *reinterpret_cast<API::UClass**>(p + p_cls->get_offset()) = cls;
    cdo->process_event(s_fn, p);
    struct TArr { API::UObject** data; int32_t num; int32_t max; };
    auto* a = reinterpret_cast<TArr*>(p + p_out->get_offset());
    int seen = 0;
    if (a->data != nullptr && a->num > 0 && a->num < 100000 && !IsBadReadPtr(a->data, (size_t)a->num * sizeof(void*))) {
        seen = a->num;
        for (int32_t i = 0; i < a->num; ++i) {
            auto* w = a->data[i];
            if (w == nullptr || w == own || !uobject_slot_valid(w) || !shown(w)) continue;
            Vec3 at{};
            if (!actor_location(w, &at)) continue;
            const float x = at.x - o.x, y = at.y - o.y, z = at.z - o.z;
            const float d2 = x * x + y * y + z * z;
            if (!(d2 <= 4.0f * kFar * kFar)) continue;   // a second's flight cannot bring it into range
            int k = s_ship_n;
            if (s_ship_n < kMax) ++s_ship_n;
            else {   // full: the farthest one gives way to a nearer one
                k = 0;
                for (int j = 1; j < kMax; ++j) if (s_ship_d2[j] > s_ship_d2[k]) k = j;
                if (d2 >= s_ship_d2[k]) continue;
            }
            s_ship[k].set(w); s_ship_d2[k] = d2;
        }
    }
    if (a->data != nullptr) { if (auto* fm = API::FMalloc::get()) fm->free(a->data); }
    static bool s_said = false;
    if (!s_said && seen > 0) {
        s_said = true;
        API::get()->log_info("[Halo-CampE-UEVR] VEHAIM: the guns cross at the ship you point at: %d of %d vehicles in play nearby", s_ship_n, seen);
    }
}

} // namespace

float veh_target_range(const Vec3& o, const Vec3& d, const API::UObject* own, float cone_deg) {
    static ULONGLONG s_listed = 0;
    const ULONGLONG now = GetTickCount64();
    if (s_listed == 0 || now - s_listed >= 1000) { s_listed = now; list_ships(o, own); }
    float best_cos = std::cos(cone_deg * 3.14159265f / 180.0f), range = 0.0f;
    const float of[3] = {o.x, o.y, o.z}, df[3] = {d.x, d.y, d.z};
    for (int i = 0; i < s_ship_n; ++i) {
        auto* w = s_ship[i].get();
        Vec3 at{};
        if (w == nullptr || w == own || !shown(w) || !actor_location(w, &at)) continue;
        const float af[3] = {at.x, at.y, at.z};
        vehcammath::pointed_at(of, df, af, kFar, &best_cos, &range);
    }
    return range;
}

} // namespace halo
