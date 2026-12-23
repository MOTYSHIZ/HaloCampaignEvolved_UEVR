#include "TpBody.hpp"
#include "core/config/CfgRead.hpp"

#include "Config.hpp"
#include "DevTools.hpp"               // HALO_VR_DEV: the jitter gauge
// A diagnostic counter for the 10 s pose summary (pose_report): compiled into dev builds only.
#if HALO_VR_DEV
#define TPB_STAT(...) __VA_ARGS__
#else
#define TPB_STAT(...) ((void)0)
#endif
#include "Math.hpp"                    // clampf
#include "UeObject.hpp"                // TrackedObject, class_name_of, make_fname, narrow, uobject_slot_index
#include "core/UnitState.hpp"          // g_unit_mounted
#include "core/ViewState.hpp"          // g_view_seat_always
#include "core/host/PluginState.hpp"
#include "Markers.hpp"                 // holster_marker_spawn_mesh: the head's shadow caster
#include "Rig.hpp"                     // rig_tracked_component, fp_weapon_route_alive: the IK arms' mesh
#include "TpBodySolve.hpp"
#include "TpBodyLegs.hpp"
#include "TpBodyClipLoad.hpp"         // tpbodyclips: the walk clips, from the player's own installed game
#include "core/WorldScale.hpp"          // uevr_cm_per_metre: the shoulder offsets in UE cm
#include "palettearm/PaletteArm.hpp"   // palettearm_shoulder_offsets: the same shoulders Player IK hangs the arms from
#include "uevr/API.hpp"

#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <string>
#include <vector>

using namespace uevr;

namespace halo {
uevr::API::UObject* load_asset_by_path(const char* path);   // Reticule.cpp

#if HALO_VR_DEV
namespace { std::string g_probe_want; }   // tpbodyprobe: commands for the part probe (dev)
#endif

bool tpbody_parse_key(const char* key, const char* val, double v) {
    (void)val;
#if HALO_VR_DEV
    if (_stricmp(key, "tpbodyprobe") == 0) {
        g_probe_want = val != nullptr ? val : "";
        while (!g_probe_want.empty() && (unsigned char)g_probe_want.back() <= ' ') g_probe_want.pop_back();
        return true;
    }
#endif
    if (_stricmp(key, "tpbody")       == 0) { g_cfg.tp_body        = (int)clampf((float)v, 0.0f, 1.0f); return true; }
    if (_stricmp(key, "tpbodyaimfwdoffset") == 0) { g_cfg.tp_body_aim_fwd_offset = clampf((float)v, -60.0f, 60.0f); return true; }
    if (_stricmp(key, "tpbodybehindhead") == 0)   { g_cfg.tp_body_behind_head = clampf((float)v, -30.0f, 30.0f); return true; }
    if (_stricmp(key, "tpbodybehindheadcrouch") == 0) { g_cfg.tp_body_behind_head_crouch = clampf((float)v, -30.0f, 60.0f); g_cfg.tp_body_behind_head_crouch_set = true; return true; }
    if (_stricmp(key, "tpbodygauge") == 0)        { g_cfg.tp_body_gauge = (v != 0.0) ? 1 : 0; return true; }
    if (_stricmp(key, "tpbodyclips") == 0)        { g_cfg.tp_body_clips = v == 0.0 ? 0 : (HALO_VR_DEV && v == 2.0) ? 2 : 1; return true; }
    if (_stricmp(key, "tpbodyhelmetback") == 0) { g_cfg.tp_body_helmet_back = clampf((float)v, -10.0f, 40.0f); return true; }
    if (_stricmp(key, "tpbodyhelmetdown") == 0) { g_cfg.tp_body_helmet_down = clampf((float)v, -20.0f, 30.0f); return true; }
    if (_stricmp(key, "tpbodyshadow") == 0) { g_cfg.tp_body_shadow = (int)clampf((float)v, 0.0f, 2.0f); return true; }
    if (_stricmp(key, "tpbodyshell") == 0)  { g_cfg.tp_body_shell = v != 0.0 ? 1 : 0; return true; }
    if (_stricmp(key, "tpbodyik")     == 0) { g_cfg.tp_body_ik     = (int)clampf((float)v, 0.0f, 1.0f); return true; }
    if (_stricmp(key, "tpbodyikmax")  == 0) { g_cfg.tp_body_ik_max = clampf((float)v, 0.0f, 150.0f); return true; }
    if (_stricmp(key, "tpbodyiklean") == 0) { g_cfg.tp_body_ik_lean = clampf((float)v, 0.0f, 90.0f); return true; }
    if (_stricmp(key, "tpbodyikwaist") == 0) { g_cfg.tp_body_ik_waist = clampf((float)v, 0.0f, 40.0f); return true; }
    if (_stricmp(key, "tpbodyikstretch") == 0) { g_cfg.tp_body_ik_stretch = clampf((float)v, 0.0f, 150.0f); return true; }
    if (_stricmp(key, "tpbodyturnat") == 0) { g_cfg.tp_body_turn_at = clampf((float)v, 10.0f, 170.0f); return true; }
    if (_stricmp(key, "tpbodyikfade") == 0) { g_cfg.tp_body_ik_fade = clampf((float)v, 0.0f, 100.0f); return true; }
    if (_stricmp(key, "tpbodyikrot")  == 0) { g_cfg.tp_body_ik_rot  = clampf((float)v, 0.0f, 1.0f); return true; }
    if (_stricmp(key, "tpbodyikpos")  == 0) { g_cfg.tp_body_ik_pos  = clampf((float)v, 0.0f, 1.0f); return true; }
    if (_stricmp(key, "tpbodyikturn") == 0) { g_cfg.tp_body_ik_turn = clampf((float)v, 0.0f, 180.0f); return true; }
    if (_stricmp(key, "tpbodyiksmooth") == 0) { g_cfg.tp_body_ik_smooth = clampf((float)v, 0.0f, 1.0f); return true; }
    if (_stricmp(key, "tpbodyneck")   == 0) { g_cfg.tp_body_neck   = (int)clampf((float)v, 0.0f, 1.0f); return true; }
    if (_stricmp(key, "tpbodyyaw")    == 0) { g_cfg.tp_body_yaw    = (int)clampf((float)v, 0.0f, 1.0f); return true; }
    if (_stricmp(key, "tpbodyyawdead") == 0) { g_cfg.tp_body_yaw_dead = clampf((float)v, 0.0f, 90.0f); return true; }
    if (_stricmp(key, "tpbodyyawcatch") == 0) { g_cfg.tp_body_yaw_catch = clampf((float)v, 0.0f, 5.0f); return true; }
    if (_stricmp(key, "tpbodyiksmoothpos") == 0) { g_cfg.tp_body_ik_smooth_pos = clampf((float)v, 0.0f, 1.0f); return true; }
    if (_stricmp(key, "tpbodyfeet") == 0)     { g_cfg.tp_body_feet = (v != 0.0) ? 1 : 0; return true; }
    if (_stricmp(key, "tpbodyfeetstep") == 0) { g_cfg.tp_body_feet_step = clampf((float)v, 2.0f, 60.0f); return true; }
    if (_stricmp(key, "tpbodyfeetturn") == 0) { g_cfg.tp_body_feet_turn = clampf((float)v, 5.0f, 120.0f); return true; }
    if (_stricmp(key, "tpbodyfeettime") == 0) { g_cfg.tp_body_feet_time = clampf((float)v, 0.05f, 1.0f); return true; }
    if (_stricmp(key, "tpbodyfeetlift") == 0) { g_cfg.tp_body_feet_lift = clampf((float)v, 0.0f, 30.0f); return true; }
    if (_stricmp(key, "tpbodyfeetwalk") == 0) { g_cfg.tp_body_feet_walk = clampf((float)v, 10.0f, 300.0f); return true; }
    if (_stricmp(key, "tpbodyroomstart") == 0) { g_cfg.tp_body_room_start = clampf((float)v, 0.0f, 0.6f); return true; }
    if (_stricmp(key, "tpbodyroomease") == 0)  { g_cfg.tp_body_room_ease = clampf((float)v, 0.0f, 2.0f); return true; }
    if (_stricmp(key, "tpbodytgt") == 0)       { g_cfg.tp_body_tgt = (v != 0.0) ? 1 : 0; return true; }
    if (_stricmp(key, "tpbodytgtfwd") == 0)    { g_cfg.tp_body_tgt_fwd = clampf((float)v, -0.3f, 0.3f); return true; }
    if (_stricmp(key, "tpbodyrender") == 0)    { g_cfg.tp_body_render = (v != 0.0) ? 1 : 0; return true; }
    if (_stricmp(key, "tpbodyikkeep") == 0)    { g_cfg.tp_body_ik_keep = (v != 0.0) ? 1 : 0; return true; }
    if (_stricmp(key, "tpbodylegs") == 0)      { g_cfg.tp_body_legs = (v != 0.0) ? 1 : 0; return true; }
    if (_stricmp(key, "tpbodyhidebelow") == 0) { g_cfg.tp_body_hide_below = clampf((float)v, 0.0f, 250.0f); g_cfg.tp_body_hide_below_set = true; return true; }
    return false;
}


namespace {

constexpr const char* kTag = "[Halo-CampE-UEVR] TPBODY:";

// The bones hidden on the Body: the head (the helmet bone hangs below Neck_M) and both arms from the
// shoulder. Names from the third-person skeleton (SK_Spartans_MkIV_Chief, 100 bones); the Body's
// SK_Spartans_AnimDynamics carries them too. A bone the skeleton lacks is reported by the readback.
const wchar_t* const kHideBones[] = { L"Neck_M", L"Shoulder_L", L"Shoulder_R" };
constexpr int kNumBones = (int)(sizeof(kHideBones) / sizeof(kHideBones[0]));
// tpbodylegs=0: the legs from the hips down, and the armour pieces on them (matched on their socket).
const wchar_t* const kLegBones[] = { L"Hip_L", L"Hip_R" };
constexpr int kNumLegBones = 2;
const wchar_t* const kLegSockets[] = { L"hip_", L"thigh", L"knee", L"calf", L"shin", L"ankle", L"foot", L"toe" };

// Armour pieces never shown: they belong to the head or the arms, which are hidden by bone, and a piece
// hung on a hidden bone's socket would float where the third-person arm still is.
const wchar_t* const kSkipPieces[] = { L"helmet", L"visor", L"head", L"neck", L"shoulder", L"elbow", L"wrist",
                                       L"hand", L"forearm", L"upperarm", L"bicep", L"finger",
                                       L"weapon", L"gun", L"grip" };

constexpr double kHiddenScale = 0.001;
constexpr int kMaxParts = 24;
constexpr int kMaxShadowParts = 64;   // some guns have over 30
constexpr int    kHeadDrawnBeats = 2;      // looks (2 a second) they are drawn for: one that was never drawn never casts while hidden
constexpr double kHeadOutOfView  = 100.0;  // UE cm further back until then: the helmet's rim would be in front of your eyes
constexpr double kNeckWide = 8.0, kNeckDeep = 10.0;   // the neck's caster, half sizes left and forward, UE cm
constexpr double kNeckOverTop = 4.0, kNeckOverCollar = 10.0;   // ...how far it runs on past the helmet's middle and the neck joint
constexpr double kNeckMax = 60.0;     // ...and the longest it gets between them (the chest left behind: a fade, a crouch)
#if HALO_VR_DEV
int g_helm_fwd = 0, g_helm_up = 0;       // the probe's helm:<forward>:<up>, UE cm: the helmet off the head, to see its shadow alone
#endif

struct RawObjArray { API::UObject** data; int32_t num; int32_t max; };

// ---------------------------------------------------------------- reflection helpers
// Parameter blocks are laid out from the functions' own reflection, by name: a build that reshapes a
// function is refused, not written into.
struct Call {
    API::UFunction* fn = nullptr;
    alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
    bool ok = true;
    Call(API::UObject* on, const wchar_t* name) {
        auto* cls = on != nullptr ? on->get_class() : nullptr;
        fn = cls != nullptr ? cls->find_function(name) : nullptr;
        if (fn == nullptr || fn->get_properties_size() > (int32_t)RIG_PARAM_BUF) { fn = nullptr; ok = false; }
    }
    API::FProperty* prop(const wchar_t* name, size_t n = 24) {
        if (!ok) return nullptr;
        auto* pr = fn->find_property(name);
        if (pr == nullptr || pr->get_offset() < 0 || pr->get_offset() + (int)n > (int)sizeof(p)) { ok = false; return nullptr; }
        return pr;
    }
    void put(const wchar_t* name, const void* v, size_t n) { if (auto* pr = prop(name, n)) std::memcpy(p + pr->get_offset(), v, n); }
    void set_bool(const wchar_t* name, bool v) {
        auto* pr = prop(name); if (pr == nullptr) return;
        auto* b = static_cast<API::FBoolProperty*>(pr);
        uint8_t& byte = p[pr->get_offset() + b->get_byte_offset()];
        byte = v ? (uint8_t)(byte | b->get_byte_mask()) : (uint8_t)(byte & ~b->get_byte_mask());
    }
    void set_name(const wchar_t* name, const wchar_t* v) { const API::FName nm = make_fname(v); put(name, &nm, sizeof(int32_t) * 2); }
    bool get_bool(const wchar_t* name) {
        auto* pr = prop(name); if (pr == nullptr) return false;
        auto* b = static_cast<API::FBoolProperty*>(pr);
        return (p[pr->get_offset() + b->get_byte_offset()] & b->get_byte_mask()) != 0;
    }
    API::UObject* get_obj(const wchar_t* name) {
        auto* pr = prop(name, sizeof(void*)); if (pr == nullptr) return nullptr;
        API::UObject* o = nullptr; std::memcpy(&o, p + pr->get_offset(), sizeof(o)); return o;
    }
    bool run(API::UObject* on) { if (ok && on != nullptr) on->process_event(fn, p); return ok; }
};

// A bool UPROPERTY of an object (bVisible, CastShadow). -1 = not found.
int obj_bool(API::UObject* o, const wchar_t* name) {
    for (API::UStruct* c = o != nullptr ? o->get_class() : nullptr; c != nullptr; c = c->get_super_struct()) {
        auto* pr = c->find_property(name);
        if (pr == nullptr) continue;
        auto* b = static_cast<API::FBoolProperty*>(pr);
        return (reinterpret_cast<uint8_t*>(o)[pr->get_offset() + b->get_byte_offset()] & b->get_byte_mask()) != 0 ? 1 : 0;
    }
    return -1;
}

// bVisible and LeaderPoseComponent, looked at on every shown part every tick. Each sits at one place in every component
// that has it (USceneComponent's and USkinnedMeshComponent's own), so they are looked up once.
struct FastProps {
    int vis = -1, leader = -1; uint8_t vis_mask = 0;
    void find(API::UObject* skinned) {
        if (vis >= 0 && leader >= 0) return;
        auto* cls = skinned != nullptr ? skinned->get_class() : nullptr;
        if (cls == nullptr) return;
        auto* v = static_cast<API::FBoolProperty*>(cls->find_property(L"bVisible"));
        auto* l = cls->find_property(L"LeaderPoseComponent");
        if (v == nullptr || l == nullptr) return;
        vis = v->get_offset() + v->get_byte_offset(); vis_mask = v->get_byte_mask(); leader = l->get_offset();
    }
    bool ok() const { return vis >= 0 && leader >= 0 && vis_mask != 0; }
    bool visible(API::UObject* c) const { return (reinterpret_cast<uint8_t*>(c)[vis] & vis_mask) != 0; }
    int32_t leader_of(API::UObject* c) const {   // as leader_index
        const auto* w = reinterpret_cast<const int32_t*>(reinterpret_cast<uint8_t*>(c) + leader);
        return w[1] != 0 ? w[0] : -1;
    }
} g_fast;

bool read_vec(API::UObject* o, const wchar_t* name, double out[3]) {
    auto* d = o != nullptr ? o->get_property_data<double>(name) : nullptr;
    if (d == nullptr || IsBadReadPtr(d, sizeof(double) * 3)) return false;
    out[0] = d[0]; out[1] = d[1]; out[2] = d[2];
    return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
}

API::UObject* attach_parent(API::UObject* c) {
    auto* pp = c != nullptr ? c->get_property_data<API::UObject*>(L"AttachParent") : nullptr;
    if (pp == nullptr || IsBadReadPtr(pp, sizeof(void*))) return nullptr;
    return *pp;
}

// The slot index a skinned mesh's LeaderPoseComponent (a TWeakObjectPtr: object index, serial) names;
// -1 = none or unreadable.
int32_t leader_index(API::UObject* c) {
    auto* w = c != nullptr ? c->get_property_data<int32_t>(L"LeaderPoseComponent") : nullptr;
    if (w == nullptr || IsBadReadPtr(w, sizeof(int32_t) * 2)) return -1;
    return w[1] != 0 ? w[0] : -1;   // serial 0 = an empty weak pointer
}

std::wstring fname_of(API::UObject* o) {
    auto* f = o != nullptr ? o->get_fname() : nullptr;
    return f != nullptr ? f->to_string() : std::wstring{};
}

std::wstring lower(std::wstring s) { for (auto& ch : s) ch = (wchar_t)towlower(ch); return s; }

// A static mesh's own asset name, and the socket it hangs from.
std::wstring static_mesh_name(API::UObject* c) {
    auto* pm = c->get_property_data<API::UObject*>(L"StaticMesh");
    if (pm == nullptr || IsBadReadPtr(pm, sizeof(void*)) || *pm == nullptr) return {};
    return fname_of(*pm);
}
std::wstring socket_name(API::UObject* c) {
    auto* ps = c->get_property_data<API::FName>(L"AttachSocketName");
    if (ps == nullptr || IsBadReadPtr(ps, sizeof(API::FName))) return {};
    return ps->to_string();
}

// Made by this actor: its own component, or one made by one of its components (the armour pieces are
// made by its mesh synchronisation component).
bool owned_by(API::UObject* c, API::UObject* actor) {
    auto* o = c->get_outer();
    for (int d = 0; d < 3 && o != nullptr; ++d, o = o->get_outer())
        if (o == actor) return true;
    return false;
}

// The attachment tree below `root`, breadth first, bounded.
int tree(API::UObject* root, API::UObject** out, int max) {
    int n = 0;
    if (root == nullptr || !uobject_slot_valid(root)) return 0;
    out[n++] = root;
    for (int i = 0; i < n; ++i) {
        auto* kids = out[i]->get_property_data<RawObjArray>(L"AttachChildren");
        if (kids == nullptr || IsBadReadPtr(kids, sizeof(RawObjArray))) continue;
        if (kids->num <= 0 || kids->num > 256 || kids->data == nullptr
            || IsBadReadPtr(kids->data, sizeof(void*) * static_cast<size_t>(kids->num))) continue;
        for (int k = 0; k < kids->num && n < max; ++k) {
            auto* c = kids->data[k];
            if (c == nullptr || !uobject_slot_valid(c)) continue;
            bool dup = false;
            for (int j = 0; j < n; ++j) if (out[j] == c) { dup = true; break; }
            if (!dup) out[n++] = c;
        }
    }
    return n;
}

// ---------------------------------------------------------------- engine calls
void set_visible(API::UObject* c, bool v) {
    Call k(c, L"SetVisibility"); k.set_bool(L"bNewVisibility", v); k.set_bool(L"bPropagateToChildren", false); k.run(c);
}
void set_cast_shadow(API::UObject* c, bool v) {
    Call k(c, L"SetCastShadow"); k.set_bool(L"NewCastShadow", v); k.run(c);
}
// A hidden part that still casts a shadow: a primitive with bCastHiddenShadow stays in the scene while invisible.
void set_cast_hidden_shadow(API::UObject* c, bool v) {
    Call k(c, L"SetCastHiddenShadow"); k.set_bool(L"NewCastHiddenShadow", v); k.run(c);
}
// What the engine treats the part as: 0 an ordinary part, 1 first person, 2 its world-space stand-in. -1 = this build
// has no such field. The setter's one argument is found by position, not by name.
int fp_type(API::UObject* c) {
    auto* t = c != nullptr ? c->get_property_data<uint8_t>(L"FirstPersonPrimitiveType") : nullptr;
    return t != nullptr && !IsBadReadPtr(t, 1) ? (int)*t : -1;
}
bool set_fp_type(API::UObject* c, int type) {
    Call k(c, L"SetFirstPersonPrimitiveType");
    if (!k.ok) return false;
    for (auto* f = k.fn->get_child_properties(); f != nullptr; f = f->get_next()) {
        const auto* nm = f->get_fname();
        if (nm == nullptr) continue;
        const int32_t off = static_cast<API::FProperty*>(f)->get_offset();
        if (off < 0 || off >= (int32_t)sizeof(k.p)) return false;
        k.p[off] = (uint8_t)type;
        return k.run(c);
    }
    return false;
}
void set_scale(API::UObject* c, const double s[3]) {
    Call k(c, L"SetRelativeScale3D"); k.put(L"NewScale3D", s, sizeof(double) * 3); k.run(c);
}
void set_rel_loc(API::UObject* c, const double l[3]) {
    Call k(c, L"K2_SetRelativeLocation"); k.put(L"NewLocation", l, sizeof(double) * 3); k.run(c);   // no sweep, no teleport
}
void set_rel_loc_rot(API::UObject* c, const double l[3], const double r[3]) {   // r: pitch, yaw, roll, degrees
    Call k(c, L"K2_SetRelativeLocationAndRotation");
    k.put(L"NewLocation", l, sizeof(double) * 3); k.put(L"NewRotation", r, sizeof(double) * 3); k.run(c);   // no sweep, no teleport
}
// -1 = no readback on this build.
int bone_hidden(API::UObject* c, const wchar_t* bone) {
    Call k(c, L"IsBoneHiddenByName"); k.set_name(L"BoneName", bone);
    if (!k.run(c)) return -1;
    return k.get_bool(L"ReturnValue") ? 1 : 0;
}
bool hide_bone(API::UObject* c, const wchar_t* bone, bool hide) {
    if (hide) {
        Call k(c, L"HideBoneByName"); k.set_name(L"BoneName", bone);
        const uint8_t none = 0; k.put(L"PhysBodyOption", &none, 1);   // PBO_None: his physics stays as it is
        return k.run(c);
    }
    Call k(c, L"UnHideBoneByName"); k.set_name(L"BoneName", bone);
    return k.run(c);
}

bool near3(const double a[3], const double b[3], double tol) {
    return std::fabs(a[0] - b[0]) < tol && std::fabs(a[1] - b[1]) < tol && std::fabs(a[2] - b[2]) < tol;
}

// ---------------------------------------------------------------- state
struct Shown {           // a third-person part made visible
    TrackedObject o;
    int  vis_was = -1;   // bVisible before us
    int  shadow_was = -1;
    bool shadow_ours = false;
    bool on_root = false;   // hangs on the biped's root: moves with the forward offset
    double loc_base[3] = {}; bool have_loc = false;
    bool led_by_body = false;   // a follower of the Body's pose when found: the chest pose leads it instead
    bool piece = false;         // an armour piece on one of the Body's sockets
    std::wstring socket; double rel[9] = {0, 0, 0, 0, 0, 0, 1, 1, 1};   // its home on the Body (piece_home)
    bool led = false, moved = false;   // pointed at our pose / re-hung on it (each undone on stand-down)
    bool leg = false;                  // a piece on a leg socket (tpbodylegs=0 hides it)
    bool shell = false;                // the shield shell: see-through, so it never casts while hidden
    int  hcast_was = -1; bool hcast_ours = false;   // casts while hidden by the crouch swap (tpbodyshadow=2)
};
// tpbodyshadow: whose shadow you see. The game's own shadow body (BPC_FP_ShadowSkeletalMesh_C) follows the biped Body,
// so bones hidden on the Body (neck, shoulders) take its head and arms with them. With 0 (the default) it is the
// shadow: the Body keeps those bones, and only our posed copy hides them (body_bones_sync). It is posed by the game's
// animation and turns with the aim, not with you. Its gun is the first-person gun's own shadow stand-in (SP_GAMEGUN),
// carried onto the shadow body's hand (THE GUN IN THE SHADOW'S HANDS, below); the gun in your hand never casts with 0 and 1.
// 2 makes the whole shadow from what you see instead:
//   - SP_GAME: that shadow body is made invisible. It is a "world space representation" part, which the engine draws
//     into shadows by a path of its own: clearing CastShadow on it does not stop its shadow, hiding it does.
//   - SP_ARM / SP_GUN: the first-person arms, their armour and the gun in them cast. The engine switches dynamic shadows
//     off in every part whose FirstPersonPrimitiveType is "first person", whatever its cast flags say, so that
//     type is cleared as well. It only adds the first-person scale and field of view, which this mod switches off.
//   - SP_GAMEGUN: the first-person gun brings a shadow stand-in of its own (BPC_FP_ShadowStaticMesh_C, a low-detail gun
//     posed by the game): made invisible like the shadow body, or the gun has two shadows. Goes with its gun.
//   - SP_HEAD: an invisible copy of the biped's helmet, and an engine sphere stretched into a neck under it, cast on the
//     rendered head. The undersuit's own head goes with the neck bone we hide, and so does the biped's own helmet, which
//     hangs under it: that one is left alone.
enum ShadowKind { SP_ARM, SP_GUN, SP_HEAD, SP_GAME, SP_GAMEGUN };
const char* shadow_kind_name(ShadowKind k) {
    return k == SP_ARM ? "arm" : k == SP_GUN ? "gun" : k == SP_HEAD ? "helmet" : k == SP_GAME ? "game's shadow body" : "game's shadow gun";
}
struct ShadowPart {
    TrackedObject o;
    ShadowKind kind = SP_ARM;
    int  cast_was = -1, hidden_was = -1, dyn_was = -1, fp_was = -1, vis_was = -1;
    bool ours = false;
    double mid[3] = {}; bool have_mid = false;        // SP_HEAD: the middle of the helmet mesh, its own axes
    TrackedObject head[2]; tpbody::D3 head_at[2]{};   // SP_HEAD: our casters (helmet, neck), and where each was last put
    int  head_beats = 0;                              // SP_HEAD: looks since they were made (shadows_keep hides them at kHeadDrawnBeats)
    // SP_GAMEGUN: its place in a hand (standin_grip), and what we hung it on (THE GUN IN THE SHADOW'S HANDS).
    TrackedObject home, on;                           // the first-person legs mesh the game hung it on; our parent for it
    std::wstring socket; double grip[9] = {};         // the socket, and its location, rotation and scale there
    bool have_grip = false, carried = false, refused = false, seen = false;   // refused: placed wrong once; seen: was visible
    int  carry_beats = 0;                             // looks since it was hung on ours
};
struct Hidden {          // a first-person legs-layer part, scaled away
    TrackedObject o;
    double scale_was[3] = {1, 1, 1};
    double loc_was[3] = {};  bool have_loc = false;   // its own relative place (tpbodybehindheadcrouch moves it)
};

struct State {
    bool applied = false;
    TrackedObject pawn, body;
    Shown shown[kMaxParts]; int ns = 0;
    Hidden hidden[kMaxParts]; int nh = 0;
    bool bone_ours[kNumBones] = {};
    bool bones_shown = false;                 // ...but shown on the Body for now, for the game's shadow (body_bones_sync)
    bool legs_hidden = false;                 // tpbodylegs=0 applied
    bool crouch_swapped = false;              // tpbodyhidebelow: the first-person legs are back, our parts hidden
    double crouch_back = 0.0;                 // UE cm the first-person legs are moved back (tpbodybehindheadcrouch)
    ShadowPart sp[kMaxShadowParts]; int nsp = 0;    // tpbodyshadow=2's other casters
    int  sp_mode = -1;
    API::UObject* sp_gun = nullptr;           // the gun whose parts are in sp (compared, never read through)
    std::wstring sp_gun_class;                // ...and its class, for the log
    int  sp_gun_beats = 0;                    // looks since it came into the arms
    int  sp_no_arms = 0;                      // looks in a row the game's shadow body had no arms
    int  shell_applied = -1;                  // tpbodyshell when applied (a change re-applies)
    int  st_relead = 0;                       // parts led by our pose again since the last summary look
    TrackedObject legs;                       // the pawn's first-person legs: they follow whichever Body is the player's now
    bool have_at = false, have_base = false;  // this tick's biped: its place and its facing (a RIGHT vector's yaw)
    tpbody::D3 at; double base_yaw = 0.0;
#if HALO_VR_DEV
    ULONGLONG next_look = 0; std::wstring look_sig;   // the effect watch: visibility and material per part
#endif
    bool leg_bone_ours[kNumLegBones] = {};    // ...the Body's hip bones hidden by us (not by the game)
    double body_loc_base[3] = {}; bool have_body_loc = false;
    float fwd_applied = 0.0f;           // the offset currently written
    int   shadow_applied = -1;
    ULONGLONG next_try = 0, next_keep = 0, applied_at = 0, pose_lost_at = 0;
    int   tries = 0, reasserts = 0, repoints = 0, checks_logged = 0;   // repoints: its own count, or re-shows use up the log
    // The chest pose (tpbodyik): our PoseableMeshComponent, leading the shown body in the Body's place.
    TrackedObject pose;
    bool pose_failed = false;     // refused once: not retried until the body is applied again
    int  pose_retries = 0;        // ...but after the game removed ours, a few times (keep)
    ULONGLONG next_summary = 0;
    int witness_logged = 0;
    tpbody::ChestState chest;     // the solve's smoothing, frame to frame
    LARGE_INTEGER last_frame{};   // for the smoothing's frame time
    // The body's facing (tpbodyyaw): which bones tell the animation's facing, the leash, and a speed estimate.
    const wchar_t* hip_l = nullptr; const wchar_t* hip_r = nullptr;
    tpbody::Leash leash;
    bool have_prev_root = false; tpbody::D3 prev_root; double speed = 0.0;   // cm/s, smoothed, level
    bool have_hip_off = false; double hip_off = 0.0;   // the hips' facing off the actor's, low-passed (radians)
    tpbody::Feet feet;   // tpbodyfeet: the planted feet
    // The last fit, for the dev per-frame rows: what the solve wanted and took, and the body's turn off the game's facing.
    struct {
        double turn_want = 0, turn = 0, lean_want = 0, lean = 0, reach = 0, fade_s = 0, yaw_fix = 0;
        int turn_long = 0, lean_long = 0;
        tpbody::D3 chest_pel;   // the animation's chest from its pelvis (world, before our turn)
    } dbg;
    // The rendered head (tpbodytgt, tpbodyrender): the eye the tick's fit used, the biped root's facing (the frame the
    // Body's RelativeLocation is in), whether the Body carries a render-time move now, and the first-person shoulders'
    // constant offset from the head-built ones (head's level frame: x forward, y right, z up; cm), learned.
    bool fit_ok = false;                                     // this tick fitted the pose: one render carry may follow
    tpbody::D3 fit_e[2]; bool fit_have[2] = {false, false};  // each eye as that fit saw it
    tpbody::D3 fit_root; double fit_yaw = 0.0;               // the biped actor's place and facing at that fit
    bool have_root_yaw = false; double root_fwd_yaw = 0.0;
    // The carry as written, to undo exactly: each moved component (-1 = the Body, else a shown part), its place before
    // and the place we put it.
    bool rshift_on = false, rshift_turned = false; int rshift_n = 0;
    tpbody::D3 carry_now, carry_last;         // this frame's carry and the one before it, world cm
    bool head_due = false;   // a tick has posed the body: the next drawn view places the head's casters (helmet_place)
    int rshift_idx[kMaxParts + 1] = {};
    double rshift_base[kMaxParts + 1][3] = {}, rshift_put[kMaxParts + 1][3] = {};
    double rshift_rbase[kMaxParts + 1][3] = {}, rshift_rput[kMaxParts + 1][3] = {};   // their relative rotation, degrees
    struct {
        uint32_t frames = 0, posed = 0, no_arms = 0, faded = 0, off = 0, degenerate = 0, failed = 0, witness_bad = 0, pelvis_moved = 0;
        uint32_t yawed = 0, moving = 0;
        double waist = 0, pelvis_h = 0, pelvis_v = 0, lean = 0, turn = 0, turn_want = 0, width_tp = 0, width_arms = 0,
               shift_max = 0, reach_max = 0, stretch = 0, stretch_max = 0;   // stretch: the waist taken straight up, cm
        uint32_t legs = 0, legs_clamped = 0, steps = 0;   // tpbodyfeet: frames the feet were ours, reach clamps, steps
        uint32_t clip_legs = 0;                           // tpbodyclips: frames the legs came from the walk clips
        double yaw_fix = 0, yaw_fix_max = 0, head_lead = 0;   // degrees: the body turned off the game's facing; head vs body
        uint32_t tgt_seen = 0, tgt_head = 0, rshift = 0, rshift_skip = 0;   // head-built targets: seen, used; render carries
        double rshift_yaw = 0;   // degrees: the most the biped turned between a fit and its draw
        double tgt_dev = 0, tgt_dev_max = 0, rshift_sum = 0, rshift_max = 0;  // cm: arms' shoulders off the head-built ones; carry
        uint32_t off_n = 0; double off_x = 0, off_y = 0, off_z = 0;   // their common part (head's level frame), symmetric frames
    } st;
};
State s;
// The chest is being fitted (and tpbodyneck allows the neck pivot): read by the first-person shoulder anchor.
std::atomic<bool> g_chest_fitted{false};
std::atomic<bool> g_pose_live{false};   // our pose leads the shown body (roomscale reads it)

// The offset vector for `fwd` along the biped root's local X (its facing), in the root's frame: the frame
// RelativeLocation of anything on the root is in.
void offset_loc(const double base[3], float fwd, double out[3]) {
    out[0] = base[0] + (double)fwd; out[1] = base[1]; out[2] = base[2];
}

void write_offset(float fwd) {
    double l[3];
    if (auto* b = s.body.get(); b != nullptr && s.have_body_loc) { offset_loc(s.body_loc_base, fwd - (float)s.crouch_back, l); set_rel_loc(b, l); }
    for (int i = 0; i < s.ns; ++i) {
        auto& sh = s.shown[i];
        if (!sh.on_root || !sh.have_loc) continue;
        if (auto* c = sh.o.get()) { offset_loc(sh.loc_base, fwd, l); set_rel_loc(c, l); }
    }
    s.fwd_applied = fwd;
}


// ---------------------------------------------------------------- the chest pose (tpbodyik)
// The game animates the third-person body from its own aim, not from the headset, so its chest drifts away from the
// IK arms. The fix poses the body outside the game's animation: a PoseableMeshComponent on the biped, attached to
// the Body and carrying the Body's mesh, copies the Body's pose every engine frame, then leans and turns the upper
// body at the waist so its two shoulder joints land on the IK arms' shoulders (TpBodySolve.hpp: lean, then a
// capped waist stretch, then -- only past both -- the pelvis and legs); the shown body follows it (SetLeaderPoseComponent)
// instead of the Body. Render-only: the Body, the game's animation and everything the game reads from them are
// untouched.
//
// FRAMES AND CLOCKS. Both ends are read in UE world space in the same engine tick: the targets are the first-person
// arms mesh's own Shoulder_L / Shoulder_R as last rendered (the IK arms, wherever their solve put them), and the
// body's bones are written through SetBoneTransformByName(WorldSpace), which the engine stores relative to the
// component -- so the chest then moves with the biped for the rest of the frame, as the arms move with the camera.
// The pose is the previous frame's animation plus this frame's fit; both lags are one engine frame, not one Blam tick.
//
// No arms (unarmed, the route dead) = the game's pose, copied as it is. A fit needing more than tpbodyikmax cm of
// shift (a teleport, a respawn, a read gone wrong) is not applied that frame.
using tpbody::BoneXf;
using tpbody::D3;
using tpbody::DQ;

constexpr uint8_t kWorldSpace   = 0;   // EBoneSpaces::WorldSpace
constexpr uint8_t kKeepRelative = 0;   // EAttachmentRule
constexpr uint8_t kSnapToTarget = 2;

const wchar_t* const kPoseBones[] = { L"Root_M", L"Spine1_M", L"Spine2_M", L"Chest_M", L"Shoulder_L", L"Shoulder_R" };

// FTransform's members, read from its own reflection once: a build that lays it out differently is refused.
struct XfLayout { int rot = -1, loc = -1, scale = -1, size = 0; bool tried = false, ok = false; };
XfLayout g_xf;

bool xf_layout_ok() {
    if (g_xf.tried) return g_xf.ok;
    g_xf.tried = true;
    auto* st = API::get()->find_uobject<API::UScriptStruct>(L"ScriptStruct /Script/CoreUObject.Transform");
    if (st != nullptr) {
        auto* r = st->find_property(L"Rotation");
        auto* t = st->find_property(L"Translation");
        auto* sc = st->find_property(L"Scale3D");
        g_xf.size = st->get_struct_size();
        if (r != nullptr && t != nullptr && sc != nullptr) { g_xf.rot = r->get_offset(); g_xf.loc = t->get_offset(); g_xf.scale = sc->get_offset(); }
    }
    // Doubles (UE5): a 4-double quaternion and two 3-double vectors in at most 128 bytes.
    g_xf.ok = g_xf.rot >= 0 && g_xf.loc >= 0 && g_xf.scale >= 0 && g_xf.size >= 80 && g_xf.size <= 128
           && g_xf.rot + 32 <= g_xf.size && g_xf.loc + 24 <= g_xf.size && g_xf.scale + 24 <= g_xf.size;
    API::get()->log_info("%s FTransform layout: rotation +%d, translation +%d, scale +%d, %d bytes -- %s", kTag,
                         g_xf.rot, g_xf.loc, g_xf.scale, g_xf.size, g_xf.ok ? "ok" : "NOT the expected layout");
    return g_xf.ok;
}

void xf_write(uint8_t* dst, const BoneXf& b) {
    std::memset(dst, 0, (size_t)g_xf.size);
    double* q = reinterpret_cast<double*>(dst + g_xf.rot);
    q[0] = b.rot.x; q[1] = b.rot.y; q[2] = b.rot.z; q[3] = b.rot.w;
    double* l = reinterpret_cast<double*>(dst + g_xf.loc);
    l[0] = b.loc.x; l[1] = b.loc.y; l[2] = b.loc.z;
    double* c = reinterpret_cast<double*>(dst + g_xf.scale);
    c[0] = b.scale.x; c[1] = b.scale.y; c[2] = b.scale.z;
}
bool xf_read(const uint8_t* src, BoneXf* b) {
    const double* q = reinterpret_cast<const double*>(src + g_xf.rot);
    const double* l = reinterpret_cast<const double*>(src + g_xf.loc);
    const double* c = reinterpret_cast<const double*>(src + g_xf.scale);
    for (int i = 0; i < 4; ++i) if (!std::isfinite(q[i])) return false;
    for (int i = 0; i < 3; ++i) if (!std::isfinite(l[i]) || !std::isfinite(c[i])) return false;
    b->rot = tpbody::qnorm(DQ{q[0], q[1], q[2], q[3]});
    b->loc = D3{l[0], l[1], l[2]};
    b->scale = D3{c[0], c[1], c[2]};
    return true;
}

// The pose's two bone calls run some 40 times a frame, so their function and parameter offsets are looked up once, and
// again only when the component's class changes (an engine class: it is never unloaded, so neither is its function).
struct BoneCall {
    API::UObject* cls = nullptr;
    API::UFunction* fn = nullptr;
    int name = 0, space = 0, xf = 0;
    bool resolve(API::UObject* pc, const wchar_t* fname, const wchar_t* xf_name) {
        auto* c = pc != nullptr ? pc->get_class() : nullptr;
        if (c == nullptr) return false;
        if ((API::UObject*)c == cls) return fn != nullptr;
        cls = (API::UObject*)c; fn = nullptr;
        Call k(pc, fname);
        auto* n = k.prop(L"BoneName", sizeof(int32_t) * 2);
        auto* sp = k.prop(L"BoneSpace", 1);
        auto* x = k.prop(xf_name, (size_t)g_xf.size);
        if (n == nullptr || sp == nullptr || x == nullptr) return false;
        name = n->get_offset(); space = sp->get_offset(); xf = x->get_offset();
        fn = k.fn;
        return true;
    }
    void fill(uint8_t* p, const wchar_t* bone) const {
        const API::FName nm = make_fname(bone);
        std::memcpy(p + name, &nm, sizeof(int32_t) * 2);
        p[space] = kWorldSpace;
    }
};
BoneCall g_bone_get, g_bone_set;

bool bone_get(API::UObject* pc, const wchar_t* bone, BoneXf* out) {
    if (!g_bone_get.resolve(pc, L"GetBoneTransformByName", L"ReturnValue")) return false;
    alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
    g_bone_get.fill(p, bone);
    pc->process_event(g_bone_get.fn, p);
    return xf_read(p + g_bone_get.xf, out);
}
bool bone_set(API::UObject* pc, const wchar_t* bone, const BoneXf& b) {
    if (!g_bone_set.resolve(pc, L"SetBoneTransformByName", L"InTransform")) return false;
    alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
    g_bone_set.fill(p, bone);
    xf_write(p + g_bone_set.xf, b);
    pc->process_event(g_bone_set.fn, p);
    return true;
}
int32_t bone_index(API::UObject* c, const wchar_t* bone) {
    Call k(c, L"GetBoneIndex");
    k.set_name(L"BoneName", bone);
    auto* rv = k.prop(L"ReturnValue", 4);
    if (rv == nullptr || !k.run(c)) return -2;
    return *reinterpret_cast<int32_t*>(k.p + rv->get_offset());
}
bool vec_ret(API::UObject* c, Call& k, D3* out) {
    auto* rv = k.prop(L"ReturnValue", 24);
    if (rv == nullptr || !k.run(c)) return false;
    const double* v = reinterpret_cast<const double*>(k.p + rv->get_offset());
    if (!std::isfinite(v[0]) || !std::isfinite(v[1]) || !std::isfinite(v[2])) return false;
    *out = D3{v[0], v[1], v[2]};
    return true;
}
bool socket_loc(API::UObject* c, const wchar_t* name, D3* out) {
    Call k(c, L"GetSocketLocation"); k.set_name(L"InSocketName", name); return vec_ret(c, k, out);
}
bool comp_loc(API::UObject* c, D3* out) { Call k(c, L"K2_GetComponentLocation"); return vec_ret(c, k, out); }
bool copy_pose(API::UObject* pc, API::UObject* from) {
    Call k(pc, L"CopyPoseFromSkeletalComponent"); k.put(L"InComponentToCopy", &from, sizeof(void*)); return k.run(pc);
}
bool set_leader(API::UObject* c, API::UObject* leader) {
    Call k(c, L"SetLeaderPoseComponent");
    k.put(L"NewLeaderBoneComponent", &leader, sizeof(void*));
    k.set_bool(L"bForceUpdate", true);
    return k.run(c);
}
bool attach_to(API::UObject* c, API::UObject* parent, const std::wstring& socket, uint8_t rule) {
    Call k(c, L"K2_AttachToComponent");
    k.put(L"Parent", &parent, sizeof(void*));
    k.set_name(L"SocketName", socket.empty() ? L"None" : socket.c_str());
    k.put(L"LocationRule", &rule, 1); k.put(L"RotationRule", &rule, 1); k.put(L"ScaleRule", &rule, 1);
    k.set_bool(L"bWeldSimulatedBodies", false);
    return k.run(c) && attach_parent(c) == parent;
}
void destroy_component(API::UObject* c) {
    Call k(c, L"K2_DestroyComponent"); k.put(L"Object", &c, sizeof(void*)); k.run(c);
}

// The IK arms' shoulders, in UE world, from the first-person arms mesh as rendered. False when there are none.
bool arm_shoulders(D3* l, D3* r) {
    if (!fp_weapon_route_alive()) return false;
    auto* rig = rig_tracked_component();
    if (rig == nullptr) return false;
    D3 o;
    if (!comp_loc(rig, &o) || !socket_loc(rig, L"Shoulder_L", l) || !socket_loc(rig, L"Shoulder_R", r)) return false;
    // A bone the mesh lacks answers with the component's own origin.
    if (tpbody::len3(*l - o) < 0.05 || tpbody::len3(*r - o) < 0.05) return false;
    const double w = tpbody::len3(*r - *l);
    return w > 10.0 && w < 90.0;   // UE cm: anything else is not a pair of shoulders
}

// The head and arms on the Body. The shown parts follow our posed copy, which hides its own, so the Body needs none
// hidden while the game's shadow body is the shadow (tpbodyshadow 0 or 1): it follows the Body and would lose them.
// Without the copy, or with one of its bones not hidden, they stay hidden: Chief's head would be in front of the eyes.
void body_bones_sync(bool allow_shown = true) {
    auto* body = s.body.get();
    if (body == nullptr) return;
    auto* pc = allow_shown && g_cfg.tp_body_shadow < 2 ? s.pose.get() : nullptr;
    const bool want = pc != nullptr;
    if (want == s.bones_shown) return;
    if (s.crouch_swapped) { if (!want) s.bones_shown = false; return; }   // all shown while swapped: crouch_swap hides them after
    if (want) {
        for (int b = 0; b < kNumBones; ++b) if (bone_hidden(pc, kHideBones[b]) != 1) return;
        for (int i = 0; i < s.ns; ++i) if (s.shown[i].led_by_body && !s.shown[i].led) return;   // still follows the Body
    }
    for (int b = 0; b < kNumBones; ++b) if (s.bone_ours[b]) hide_bone(body, kHideBones[b], !want);
    s.bones_shown = want;
    API::get()->log_info("%s the Body's head and arms are %s", kTag,
                         want ? "back, for the game's shadow (the shown parts hide their own)" : "hidden");
}

// A part that follows another's pose has no bone transforms of its own. The engine's physics update queues one that
// moves while it has physics bodies, without checking for that, and then reads the missing transforms: a crash, seen on
// the shield shell at a mission restart. Type 1 (skip all bones) keeps it out of that queue, a teleport included,
// unless it is a ragdoll. The type stays after a stand-down: the part is still a follower then, the Body's.
// True when this call changed it.
bool no_bone_physics(API::UObject* c) {
    auto* t = c->get_property_data<uint8_t>(L"KinematicBonesUpdateType");
    if (t == nullptr || *t != 0) return false;
    *t = 1;
    return true;
}
bool skips_bone_physics(API::UObject* c) {
    auto* t = c->get_property_data<uint8_t>(L"KinematicBonesUpdateType");
    return t != nullptr && *t == 1;
}

namespace { void clips_restart(); }   // tpbodyclips

// WHERE EACH ARMOUR PIECE BELONGS. The game hangs them on the Body's sockets once, when it makes them, and we re-hang them
// on our pose. A mission restart or a checkpoint can destroy our pose with the pieces still on it: the engine then hangs
// them on the Body itself, no socket, wherever they were. So a piece's own say is not enough: its socket and place there
// are remembered from when the game had hung it, by object, and by mesh for a new biped's.
struct PieceHome { TrackedObject o; std::wstring mesh, socket; double rel[9] = {}; };   // rel: location, rotation, scale
PieceHome g_homes[48]; int g_homes_n = 0, g_homes_next = 0;

const wchar_t* const kRelProps[3] = {L"RelativeLocation", L"RelativeRotation", L"RelativeScale3D"};
bool no_socket(const std::wstring& s) { return s.empty() || s == L"None"; }

// The piece's home: as the game has it now, else as remembered, else by its mesh's name (SM_Spartans_Knee_L_MkIV_Chief sits
// on Knee_L). False = not known.
bool piece_home(API::UObject* c, API::UObject* body, const std::wstring& mesh, std::wstring* socket, double rel[9], const char** from) {
    const std::wstring now = socket_name(c);
    PieceHome* own = nullptr; PieceHome* like = nullptr;
    for (int i = 0; i < g_homes_n; ++i) {
        auto& h = g_homes[i];
        if (h.mesh != mesh) continue;   // another piece's, in a recycled slot
        like = &h;
        if (h.o.get() == c) own = &h;
    }
    if (!no_socket(now)) {
        double r[9]; bool ok = true;
        for (int k = 0; k < 3; ++k) ok = read_vec(c, kRelProps[k], r + 3 * k) && ok;
        if (!ok) return false;
        if (own == nullptr) {
            if (g_homes_n < 48) own = &g_homes[g_homes_n++];
            else { own = &g_homes[g_homes_next]; g_homes_next = (g_homes_next + 1) % 48; }
            own->o.set(c);
        }
        own->mesh = mesh; own->socket = now;
        for (int k = 0; k < 9; ++k) own->rel[k] = r[k];
        *from = "";
    } else if (own != nullptr) *from = " (remembered)";
    else if (like != nullptr) { own = like; *from = " (as the same piece before)"; }
    else {
        const size_t a = mesh.find(L"Spartan"), b = mesh.find(L"_MkIV");
        const size_t k = a != std::wstring::npos ? mesh.find(L'_', a) : std::wstring::npos;
        if (k == std::wstring::npos || b == std::wstring::npos || b <= k + 1) return false;
        const std::wstring bone = mesh.substr(k + 1, b - k - 1);
        if (bone_index(body, bone.c_str()) < 0) return false;
        *socket = bone;
        for (int i = 0; i < 9; ++i) rel[i] = i < 6 ? 0.0 : 1.0;
        *from = " (by its mesh's name)";
        return true;
    }
    *socket = own->socket;
    for (int k = 0; k < 9; ++k) rel[k] = own->rel[k];
    return true;
}

// Hang a piece on `parent` at its home. Its own relative place is written first (the attach then moves it there).
bool piece_hang(API::UObject* c, API::UObject* parent, const Shown& sh) {
    for (int k = 0; k < 3; ++k) {
        auto* d = c->get_property_data<double>(kRelProps[k]);
        if (d == nullptr || IsBadReadPtr(d, sizeof(double) * 3)) return false;
        for (int a = 0; a < 3; ++a) d[a] = sh.rel[3 * k + a];
    }
    return attach_to(c, parent, sh.socket, kKeepRelative);
}
bool piece_at_home(API::UObject* c, API::UObject* parent, const Shown& sh) {
    return attach_parent(c) == parent && socket_name(c) == sh.socket;
}

// THE FOLLOWERS' LEADER, after the game destroyed our pose (a restart, a checkpoint). The engine takes a follower off its
// old leader's list only while that leader is valid, so a destroyed pose keeps ours on its list and, when the garbage
// collector gets to it seconds later, clears the leader they have by then. Chief's body would stand frozen from there on,
// in a seat or a cutscene too, and the next chest pose would find nothing to lead. So they are remembered and led by the
// Body again when that happens: once per destroyed pose, so a leader the game itself clears is left alone.
struct {
    TrackedObject body, c[8];
    int n = 0, owed = 0;
} g_led;

void leaders_heal(bool any) {
    if (g_led.n == 0 || (g_led.owed <= 0 && !any)) return;
    auto* body = g_led.body.get();
    if (body == nullptr || attach_parent(body) == nullptr) { g_led.n = g_led.owed = 0; return; }   // another biped by now
    int n = 0;
    for (int i = 0; i < g_led.n; ++i)
        if (auto* c = g_led.c[i].get(); c != nullptr && (g_fast.ok() ? g_fast.leader_of(c) : leader_index(c)) < 0 && set_leader(c, body)) ++n;
    if (n == 0) return;
    if (g_led.owed > 0) --g_led.owed;
    API::get()->log_info("%s %d part(s) had lost their leader (the engine collected a pose the game destroyed) -- led by the Body again", kTag, n);
}

// Hand the shown body back to the Body and remove the pose.
void pose_remove(const char* why) {
    body_bones_sync(false);   // the parts follow the Body again from here
    auto* pc = s.pose.get();
    auto* body = s.body.get();
    if (!s.pose.empty() && (pc == nullptr || attach_parent(pc) != body)) ++g_led.owed;   // destroyed by the game
    int nl = 0, nm = 0;
    for (int i = 0; i < s.ns; ++i) {
        auto& sh = s.shown[i];
        auto* c = sh.o.get();
        if (c != nullptr && body != nullptr) {
            // Our pose may be collected already: the follower still names its slot, or nothing.
            if (sh.led) { const int32_t li = leader_index(c); if ((li == s.pose.index || li < 0) && set_leader(c, body)) ++nl; }
            // On our pose, or on the Body where the engine left it when the game destroyed our pose.
            auto* par = sh.moved ? attach_parent(c) : nullptr;
            if (par != nullptr && (par == pc || par == body) && !piece_at_home(c, body, sh) && piece_hang(c, body, sh)) ++nm;
        }
        sh.led = sh.moved = false;
    }
    g_chest_fitted.store(false, std::memory_order_relaxed);
    g_pose_live.store(false, std::memory_order_relaxed);
    s.chest = {};
    s.leash = {};
    s.have_prev_root = false;
    s.have_hip_off = false;
    s.feet = {};
    clips_restart();
    if (pc != nullptr && class_name_of(pc) == L"PoseableMeshComponent") destroy_component(pc);
    if (pc != nullptr || nl > 0 || nm > 0)
        API::get()->log_info("%s chest pose removed (%s): %d part(s) led by the Body again, %d piece(s) re-hung on it", kTag, why, nl, nm);
    s.pose = TrackedObject{};
}

bool pose_create() {
    if (s.pose.get() != nullptr) return true;
    if (s.pose_failed) return false;
    auto fail = [](const char* why) {
        s.pose_failed = true;
        API::get()->log_info("%s chest pose OFF: %s -- the body keeps the game's own pose", kTag, why);
        return false;
    };
    if (!xf_layout_ok()) return fail("FTransform is not laid out as expected");
    auto* body = s.body.get();
    auto* actor = body != nullptr ? body->get_outer() : nullptr;
    if (actor == nullptr) return false;
    auto* cls = API::get()->find_uobject<API::UClass>(L"Class /Script/Engine.PoseableMeshComponent");
    if (cls == nullptr) return fail("no PoseableMeshComponent class");
    API::UObject* mesh = nullptr;
    {
        Call k(body, L"GetSkinnedAsset");
        auto* rv = k.prop(L"ReturnValue", sizeof(void*));
        if (rv != nullptr && k.run(body)) mesh = *reinterpret_cast<API::UObject**>(k.p + rv->get_offset());
    }
    if (mesh == nullptr) return fail("the Body has no mesh");

    auto* pc = API::get()->add_component_by_class(actor, cls, false);
    if (pc == nullptr) return fail("add_component_by_class refused");
    TrackedObject t; t.set(pc);
    if (t.get() == nullptr) return fail("the new component is not in the object array");
    auto undo = [&](const char* why) { destroy_component(pc); return fail(why); };
    {
        Call k(pc, L"SetSkinnedAssetAndUpdate");
        k.put(L"NewMesh", &mesh, sizeof(void*));
        k.set_bool(L"bReinitPose", true);
        if (!k.run(pc)) return undo("SetSkinnedAssetAndUpdate's parameters are not as expected");
    }
    for (const wchar_t* b : kPoseBones) {
        const int32_t bi = bone_index(pc, b);
        if (bi < 0) {
            API::get()->log_info("%s   bone %ls: index %d", kTag, b, (int)bi);
            return undo("the Body's mesh lacks a spine or shoulder bone");
        }
    }
    { const uint8_t none = 0; Call k(pc, L"SetCollisionEnabled"); k.put(L"NewType", &none, 1); k.run(pc); }   // ECollisionEnabled::NoCollision
    set_cast_shadow(pc, false);
    // It draws whatever the Body draws (the leader mesh carries no body of its own): mirror the Body's visibility.
    const int body_vis = obj_bool(body, L"bVisible"), body_hid = obj_bool(body, L"bHiddenInGame");
    set_visible(pc, body_vis != 0);
    { Call k(pc, L"SetHiddenInGame"); k.set_bool(L"NewHidden", body_hid == 1); k.set_bool(L"bPropagateToChildren", false); k.run(pc); }
    if (!attach_to(pc, body, std::wstring{}, kSnapToTarget)) return undo("attaching it to the Body failed");
    // A component added at runtime can silently stay at the map origin: read the place back.
    D3 pl, bl;
    if (!comp_loc(pc, &pl) || !comp_loc(body, &bl) || tpbody::len3(pl - bl) > 1.0)
        return undo("it did not land on the Body (placement readback)");
    // The followers take their hidden bones from their leader: hide the head and arms on it too.
    for (int b = 0; b < kNumBones; ++b) hide_bone(pc, kHideBones[b], true);
    if (s.legs_hidden) for (int k = 0; k < kNumLegBones; ++k) hide_bone(pc, kLegBones[k], true);
    if (!copy_pose(pc, body)) return undo("CopyPoseFromSkeletalComponent's parameters are not as expected");

    s.pose = t;
    int nl = 0, nm = 0;
    for (int i = 0; i < s.ns; ++i) {
        auto& sh = s.shown[i];
        auto* c = sh.o.get(); if (c == nullptr) continue;
        if (sh.led_by_body && set_leader(c, pc) && leader_index(c) == t.index) {
            sh.led = true;
            if (nl == 0) { if (g_led.body.get() != body) g_led.owed = 0; g_led.body = s.body; g_led.n = 0; }
            if (g_led.n < (int)(sizeof(g_led.c) / sizeof(g_led.c[0]))) g_led.c[g_led.n++] = sh.o;
            ++nl;
        }
        if (sh.piece && piece_hang(c, pc, sh)) { sh.moved = true; ++nm; }
    }
    if (nl == 0) { pose_remove("no follower took the new leader"); return fail("SetLeaderPoseComponent did not take"); }
    s.st = {};
    s.chest = {};
    s.leash = {};
    s.have_prev_root = false; s.speed = 0.0; s.have_hip_off = false; s.feet = {};
    s.last_frame.QuadPart = 0;
    // The animation's facing comes from its hips (they carry a turn-in-place the actor's yaw does not); without
    // them, from the biped actor's right vector.
    s.hip_l = s.hip_r = nullptr;
    {
        static const wchar_t* const kHips[][2] = { {L"Hip_L", L"Hip_R"}, {L"Thigh_L", L"Thigh_R"} };
        for (const auto& h : kHips)
            if (bone_index(pc, h[0]) >= 0 && bone_index(pc, h[1]) >= 0) { s.hip_l = h[0]; s.hip_r = h[1]; break; }
    }
    s.next_summary = GetTickCount64() + 10000;
    s.witness_logged = 0;
    API::get()->log_info("%s chest pose ON: PoseableMeshComponent %ls on the Body (mesh %ls, Body vis %d hidden %d), "
                         "%d part(s) follow it, %d armour piece(s) re-hung on it; the chest meets the IK arms' shoulders "
                         "(turn %.2f, move %.2f of the fit, turn cap %.0f deg, fades out from %.0f to %.0f cm past the "
                         "bend; neck pivot %s; body faces the head %s, dead zone %.0f deg, from %ls)", kTag, fname_of(pc).c_str(), fname_of(mesh).c_str(), body_vis, body_hid,
                         nl, nm, (double)g_cfg.tp_body_ik_rot, (double)g_cfg.tp_body_ik_pos, (double)g_cfg.tp_body_ik_turn,
                         (double)g_cfg.tp_body_ik_max, (double)(g_cfg.tp_body_ik_max + g_cfg.tp_body_ik_fade),
                         g_cfg.tp_body_neck ? "on" : "off", g_cfg.tp_body_yaw ? "on" : "off", (double)g_cfg.tp_body_yaw_dead,
                         s.hip_l != nullptr ? s.hip_l : L"the actor's facing (no hip bones)");
    return true;
}

// ---------------------------------------------------------------- the rendered head (tpbodytgt, tpbodyrender)
// UEVR's stereo post callback hands over each eye as it is drawn (game thread, render rate). Native stereo draws both
// eyes each frame, AFR one per frame, mono one view: each index is kept with its time, and the head is both eyes
// when both are recent, else the one there is.
struct HeadView {
    D3 e[2]; bool have[2] = {false, false}; LARGE_INTEGER at[2]{};
    double pitch = 0.0, yaw = 0.0, roll = 0.0; bool have_rot = false;   // the view's rotation, degrees (UE rotator)
    int last = 0;            // the eye recorded last
    double half_ipd = 0.0;   // half the way right from eye 0 to eye 1, UE cm (eye_pair); 0 = one centred view
    bool paired = false;     // ...measured from two eyes of one frame
};
HeadView g_head;

double secs_since(const LARGE_INTEGER& then, const LARGE_INTEGER& now, const LARGE_INTEGER& freq) {
    return freq.QuadPart > 0 ? (double)(now.QuadPart - then.QuadPart) / (double)freq.QuadPart : 1e9;
}

// Has a view been drawn in the last quarter second? Without one there is no head to fit the chest to.
bool head_recent() {
    if (!g_head.have_rot) return false;
    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    for (int i = 0; i < 2; ++i)
        if (g_head.have[i] && secs_since(g_head.at[i], now, freq) < 0.25) return true;
    return false;
}

// The shoulders the first-person arms hang from, built from the rendered head the way Player IK builds them
// (PaletteArm.cpp: the neck pivot, then anchor_shoulder_to_torso's back / down / lateral in the head's LEVEL frame) --
// without its clavicle slide, which moves one shoulder up to paclavicle toward an out-of-reach hand: shouldering a
// rifle reaches the support hand out, its shoulder slid forward, and the chest fitted to the pair turned with it.
// TWO CLOCKS: the eyes are whole rendered frames, so the fit no longer depends on which palette build the tick read
// (the builder runs 1.1-1.4x per tick, so the arms' shoulders arrive in uneven steps while the head moves).
// Also hands back each eye as used (for the render carry) and the head's level forward / right.
bool head_shoulders(D3* l, D3* r, D3 fit_e[2], bool fit_have[2], D3* lf_out, D3* rt_out) {
    if (!g_head.have_rot) return false;
    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    for (int i = 0; i < 2; ++i) {
        fit_have[i] = g_head.have[i] && secs_since(g_head.at[i], now, freq) < 0.25;
        fit_e[i] = g_head.e[i];
    }
    D3 mid;
    if (fit_have[0] && fit_have[1] && std::fabs(secs_since(g_head.at[0], g_head.at[1], freq)) < 0.05)
        mid = (g_head.e[0] + g_head.e[1]) * 0.5;
    else if (fit_have[0] && (!fit_have[1] || g_head.at[0].QuadPart >= g_head.at[1].QuadPart)) mid = g_head.e[0];
    else if (fit_have[1]) mid = g_head.e[1];
    else return false;
    const Quat q = rotator_to_quat((float)g_head.pitch, (float)g_head.yaw, (float)g_head.roll);
    const Vec3 f3 = quat_rotate(q, Vec3{1.0f, 0.0f, 0.0f}), u3 = quat_rotate(q, Vec3{0.0f, 0.0f, 1.0f});
    const D3 f{f3.x, f3.y, f3.z}, u{u3.x, u3.y, u3.z}, up{0.0, 0.0, 1.0};
    // The level forward at every pitch (looking straight down has no horizontal forward left): Player IK's construction.
    D3 lf{f.x * u.z - u.x * f.z, f.y * u.z - u.y * f.z, 0.0};
    const double ll = tpbody::len3(lf);
    if (!(ll > 1e-3)) return false;
    lf = lf * (1.0 / ll);
    const D3 rt{-lf.y, lf.x, 0.0};   // UE: X forward, Y right
    const double cm = (double)uevr_cm_per_metre();
    float back = 0.0f, down = 0.0f, lat = 0.0f;
    palettearm_shoulder_offsets(&back, &down, &lat);
    D3 head = mid;
    if (g_cfg.tp_body_neck != 0) {
        // The neck pivot: the eye moved back and down in the head's frame, lifted back by the same in the body's.
        const double nb = (double)g_cfg.holster_neck_back * cm, nd = (double)g_cfg.holster_neck_down * cm;
        head = head + f * (-nb) + u * (-nd) + lf * nb + up * nd;
    }
    const D3 c = head + lf * ((double)(g_cfg.tp_body_tgt_fwd - back) * cm) + up * (-(double)down * cm);
    *l = c + rt * (-(double)lat * cm);
    *r = c + rt * ((double)lat * cm);
    *lf_out = lf;
    *rt_out = rt;
    return std::isfinite(l->x + l->y + l->z + r->x + r->y + r->z);
}

// Take the render carry off: each component goes back to where it was, unless something else moved it since.
void rshift_undo() {
    if (!s.rshift_on) return;
    for (int k = 0; k < s.rshift_n; ++k) {
        const int i = s.rshift_idx[k];
        API::UObject* c = i < 0 ? s.body.get() : s.shown[i].o.get();
        double cur[3], rot[3];
        if (c == nullptr || !read_vec(c, L"RelativeLocation", cur) || !near3(cur, s.rshift_put[k], 0.05)) continue;
        if (s.rshift_turned && read_vec(c, L"RelativeRotation", rot)
            && std::fabs(tpbody::wrap_pi((rot[1] - s.rshift_rput[k][1]) * 0.017453292519943)) < 0.001)
            set_rel_loc_rot(c, s.rshift_base[k], s.rshift_rbase[k]);
        else set_rel_loc(c, s.rshift_base[k]);
    }
    s.rshift_on = false;
    s.rshift_n = 0;
}

// THE TWO CLOCKS (tpbodyrender). The tick fits the pose to the head of the last rendered frame; the headset draws this
// frame from a newer head, so while the head moves the chest trails it by one frame's movement -- in step with the
// frame times, which is the jitter seen when translating the head. Here, in UEVR's view callback (the first eye drawn
// after a tick, game thread, before the frame's transforms go to the renderer), the Body -- and with it the posed
// component and every part hung on it -- is carried by what that eye moved RELATIVE TO THE BIPED since the fit: the
// engine tick in between moved the biped and the camera by the same step, which the Body already took. Both ends are
// the same eye as UEVR rendered it, so the eye offset cancels. The next tick takes the carry off before fitting again.
// THE FACING TOO: that engine tick also turns the biped toward the aim, and what hangs on its root turns with it -- the
// planted feet and the fitted chest swing about the biped by one tick of the gun's turn. The fit is a place in the world,
// so the turn since is taken off again.
void render_shift(int index, const D3& e_now) {
    if (s.crouch_swapped) return;   // only its shadow shows, and the first-person legs' plates hang on the Body
    if (g_cfg.tp_body_render == 0 || !s.applied || !s.fit_ok || !s.fit_have[index] || !s.have_root_yaw) return;
    s.fit_ok = false;   // once per tick: a paused tick (a fault's reflection pause, a load) gets no carry at all
    auto* b = s.body.get();
    auto* actor = b != nullptr ? b->get_outer() : nullptr;
    if (actor == nullptr || s.pose.get() == nullptr) return;
    D3 root;
    { Call k(actor, L"K2_GetActorLocation"); if (!vec_ret(actor, k, &root)) return; }
    const D3 d = (e_now - root) - (s.fit_e[index] - s.fit_root);
    const double m = tpbody::len3(d);
    if (!std::isfinite(m)) return;
    if (m > 15.0) { TPB_STAT(++s.st.rshift_skip); return; }   // not a head move (a teleport, a recentre): leave it to the tick
    double turn = 0.0;   // the biped's, since the fit
    if (g_cfg.tp_body_yaw != 0) {
        D3 rv; double yaw = 0.0;
        Call k(actor, L"GetActorRightVector");
        if (vec_ret(actor, k, &rv) && tpbody::yaw_of(rv, &yaw)) turn = tpbody::wrap_pi(yaw - s.fit_yaw);
    }
    s.rshift_turned = std::fabs(turn) > 0.0003;
    if (m < 0.05 && !s.rshift_turned) return;        // a still head and biped: nothing to carry
    // RelativeLocation is in the biped root's frame: undo its facing, as it is now.
    const DQ back = tpbody::q_yaw(-turn);
    const D3 loc = tpbody::qrot(tpbody::q_yaw(-s.root_fwd_yaw - turn), d);
    s.rshift_n = 0;
    auto carry = [&](API::UObject* c, int idx) {
        double cur[3];
        if (c == nullptr || !read_vec(c, L"RelativeLocation", cur)) return;
        double rot[3] = {};
        if (s.rshift_turned && !read_vec(c, L"RelativeRotation", rot)) return;
        const int k = s.rshift_n++;
        s.rshift_idx[k] = idx;
        for (int a = 0; a < 3; ++a) s.rshift_base[k][a] = cur[a];
        const D3 at = (s.rshift_turned ? tpbody::qrot(back, D3{cur[0], cur[1], cur[2]}) : D3{cur[0], cur[1], cur[2]}) + loc;
        s.rshift_put[k][0] = at.x; s.rshift_put[k][1] = at.y; s.rshift_put[k][2] = at.z;
        if (!s.rshift_turned) { set_rel_loc(c, s.rshift_put[k]); return; }
        for (int a = 0; a < 3; ++a) s.rshift_rbase[k][a] = s.rshift_rput[k][a] = rot[a];
        s.rshift_rput[k][1] = tpbody::wrap_pi((rot[1] - turn * 57.29577951308232) * 0.017453292519943) * 57.29577951308232;
        set_rel_loc_rot(c, s.rshift_put[k], s.rshift_rput[k]);
    };
    carry(b, -1);
    for (int i = 0; i < s.ns; ++i)
        if (s.shown[i].on_root && s.shown[i].have_loc) carry(s.shown[i].o.get(), i);
    s.rshift_on = s.rshift_n > 0;
    if (s.rshift_on) s.carry_now = d;
#if HALO_VR_DEV
    ++s.st.rshift;
    s.st.rshift_sum += m;
    if (m > s.st.rshift_max) s.st.rshift_max = m;
    if (std::fabs(turn) * 57.29577951308232 > s.st.rshift_yaw) s.st.rshift_yaw = std::fabs(turn) * 57.29577951308232;
#endif
}

#if HALO_VR_DEV
// DEV GAUGE (tpbody jitter): every rendered frame, after the carry, where the shown chest sits against the eye. A body
// that follows the head keeps that offset steady; one that trails by a frame steps on the frame the head moves and
// again on the next. Also the shown shoulder line's yaw (and the arms' shoulders') against the head's level yaw: a
// chest turned by the support hand shows here. Three socket reads a frame: answers a question, so dev builds only.
struct JitterGauge {
    bool have1 = false, have2 = false;
    D3 r1, d1, eye1;
    uint32_t n = 0, moving = 0, still = 0, d2n = 0, yaw_n = 0, arm_n = 0;
    double step_mv = 0, step_mv_max = 0, step_st = 0, step_st_max = 0, d2 = 0, d2_max = 0, head = 0;
    double fwd = 0, right = 0, up = 0, yaw = 0, yaw_max = 0, arm_yaw = 0, arm_yaw_max = 0;
    uint32_t turn_long = 0, lean_long = 0; double turn_want_max = 0;
} g_jit;
// Per-frame rows for offline analysis (lag against partial follow), appended to <profile>\data\tpbody_jitter.csv at
// each report: time, eye, shown chest, biped root (world cm), the arms' shoulders off the head-built ones (head's level
// frame: fwd right up, left then right; 0 when either is missing), tgt, render.
// Then the last fit (degrees, cm): wanted turn, turn taken, wanted lean, lean taken, reach past the bend, fade applied,
// the cap kept on its long side (turn, lean), the body's turn off the game's facing, and the animation's chest from its
// pelvis (world). Last the shown legs, world cm: left ankle, right ankle, left knee, right knee, pelvis; and which way the
// shown shoulder line and the hips face, degrees.
struct JitRow { double t, e[3], c[3], r[3], dl[3], dr[3]; int tgt, render;
                double tw, tu, lw, le, reach, fade, yaw, cp[3]; int tl, ll; double leg[15], shy, hipy; };
JitRow g_jrows[2048]; int g_jn = 0;

double level_yaw_off(const D3& a, const D3& b, const D3& rt) {   // degrees from rt to the level line a->b
    const double x = b.x - a.x, y = b.y - a.y;
    if (!(x * x + y * y > 1e-6)) return 0.0;
    return std::atan2(rt.x * y - rt.y * x, rt.x * x + rt.y * y) * 57.29577951308232;
}

void jitter_sample(const D3& eye) {
    auto& j = g_jit;
    if (g_cfg.tp_body_gauge == 0 || !s.applied || s.crouch_swapped || s.pose.get() == nullptr || !g_head.have_rot) { j.have1 = j.have2 = false; return; }
    API::UObject* w = nullptr;
    for (int i = 0; i < s.ns; ++i)
        if (s.shown[i].led && s.shown[i].o.get() != nullptr) { w = s.shown[i].o.get(); break; }
    D3 ch;
    if (w == nullptr || !socket_loc(w, L"Chest_M", &ch)) { j.have1 = j.have2 = false; return; }
    const Quat q = rotator_to_quat((float)g_head.pitch, (float)g_head.yaw, (float)g_head.roll);
    const Vec3 f3 = quat_rotate(q, Vec3{1.0f, 0.0f, 0.0f}), u3 = quat_rotate(q, Vec3{0.0f, 0.0f, 1.0f});
    D3 lf{f3.x * u3.z - u3.x * f3.z, f3.y * u3.z - u3.y * f3.z, 0.0};
    const double ll = tpbody::len3(lf);
    if (!(ll > 1e-3)) return;
    lf = lf * (1.0 / ll);
    const D3 rt{-lf.y, lf.x, 0.0};
    const D3 r = ch - eye;
    ++j.n;
    if (g_jn < 2048) {
        JitRow& row = g_jrows[g_jn++];
        LARGE_INTEGER qc, qf; QueryPerformanceCounter(&qc); QueryPerformanceFrequency(&qf);
        row.t = (double)qc.QuadPart / (double)qf.QuadPart;
        row.e[0] = eye.x; row.e[1] = eye.y; row.e[2] = eye.z;
        row.c[0] = ch.x; row.c[1] = ch.y; row.c[2] = ch.z;
        D3 root{};
        if (auto* actor = s.body.get() != nullptr ? s.body.get()->get_outer() : nullptr) { Call k(actor, L"K2_GetActorLocation"); vec_ret(actor, k, &root); }
        row.r[0] = root.x; row.r[1] = root.y; row.r[2] = root.z;
        for (int a = 0; a < 3; ++a) row.dl[a] = row.dr[a] = 0.0;
        D3 al, ar, hl, hr, hlf, hrt, te[2]; bool th[2];
        if (arm_shoulders(&al, &ar) && head_shoulders(&hl, &hr, te, th, &hlf, &hrt)) {
            const D3 a = al - hl, b = ar - hr;
            row.dl[0] = tpbody::dot3(a, hlf); row.dl[1] = tpbody::dot3(a, hrt); row.dl[2] = a.z;
            row.dr[0] = tpbody::dot3(b, hlf); row.dr[1] = tpbody::dot3(b, hrt); row.dr[2] = b.z;
        }
        row.tgt = g_cfg.tp_body_tgt; row.render = g_cfg.tp_body_render;
        row.tw = s.dbg.turn_want; row.tu = s.dbg.turn; row.lw = s.dbg.lean_want; row.le = s.dbg.lean;
        row.reach = s.dbg.reach; row.fade = s.dbg.fade_s; row.yaw = s.dbg.yaw_fix;
        row.cp[0] = s.dbg.chest_pel.x; row.cp[1] = s.dbg.chest_pel.y; row.cp[2] = s.dbg.chest_pel.z;
        row.tl = s.dbg.turn_long; row.ll = s.dbg.lean_long;
        static const wchar_t* const kLeg[7] = {L"Ankle_L", L"Ankle_R", L"Knee_L", L"Knee_R", L"Root_M", L"Hip_L", L"Hip_R"};
        D3 lp[7], a, b;
        for (int i = 0; i < 7; ++i) { if (!socket_loc(w, kLeg[i], &lp[i])) lp[i] = D3{}; }
        for (int i = 0; i < 5; ++i) { row.leg[3 * i] = lp[i].x; row.leg[3 * i + 1] = lp[i].y; row.leg[3 * i + 2] = lp[i].z; }
        row.hipy = std::atan2(lp[6].y - lp[5].y, lp[6].x - lp[5].x) * 57.29577951308232;
        row.shy = socket_loc(w, L"Shoulder_L", &a) && socket_loc(w, L"Shoulder_R", &b) ? std::atan2(b.y - a.y, b.x - a.x) * 57.29577951308232 : 0.0;
    }
    j.turn_long += (uint32_t)s.dbg.turn_long; j.lean_long += (uint32_t)s.dbg.lean_long;
    if (s.dbg.turn_want > j.turn_want_max) j.turn_want_max = s.dbg.turn_want;
    j.fwd += tpbody::dot3(r, lf); j.right += tpbody::dot3(r, rt); j.up += r.z;
    D3 sl, sr;
    if (socket_loc(w, L"Shoulder_L", &sl) && socket_loc(w, L"Shoulder_R", &sr)) {
        const double a = std::fabs(level_yaw_off(sl, sr, rt));
        ++j.yaw_n; j.yaw += a; if (a > j.yaw_max) j.yaw_max = a;
    }
    D3 al, ar;
    if (arm_shoulders(&al, &ar)) {
        const double a = std::fabs(level_yaw_off(al, ar, rt));
        ++j.arm_n; j.arm_yaw += a; if (a > j.arm_yaw_max) j.arm_yaw_max = a;
    }
    if (j.have1) {
        const D3 d1 = r - j.r1;
        const double hm = tpbody::len3(eye - j.eye1), st = tpbody::len3(d1);
        if (hm > 0.01) {
            ++j.moving; j.head += hm; j.step_mv += st; if (st > j.step_mv_max) j.step_mv_max = st;
        } else {
            ++j.still; j.step_st += st; if (st > j.step_st_max) j.step_st_max = st;
        }
        if (j.have2) {
            const double d2 = tpbody::len3(d1 - j.d1);
            ++j.d2n; j.d2 += d2; if (d2 > j.d2_max) j.d2_max = d2;
        }
        j.d1 = d1; j.have2 = true;
    }
    j.r1 = r; j.eye1 = eye; j.have1 = true;
}

void jitter_report() {
    auto& j = g_jit;
    if (g_jn > 0) {
        char appdata[512] = {0};
        const DWORD an = GetEnvironmentVariableA("APPDATA", appdata, (DWORD)sizeof(appdata));
        if (an > 0 && an < sizeof(appdata)) {
            char path[768];
            std::snprintf(path, sizeof(path), "%s\\UnrealVRMod\\HaloCampaignEvolved\\data\\tpbody_jitter.csv", appdata);
            if (FILE* f = std::fopen(path, "a")) {
                for (int i = 0; i < g_jn; ++i) {
                    const JitRow& w = g_jrows[i];
                    std::fprintf(f, "%.6f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%d,%d,"
                                    "%.1f,%.1f,%.1f,%.1f,%.2f,%.3f,%.1f,%.2f,%.2f,%.2f,%d,%d", w.t,
                                 w.e[0], w.e[1], w.e[2], w.c[0], w.c[1], w.c[2], w.r[0], w.r[1], w.r[2],
                                 w.dl[0], w.dl[1], w.dl[2], w.dr[0], w.dr[1], w.dr[2], w.tgt, w.render,
                                 w.tw, w.tu, w.lw, w.le, w.reach, w.fade, w.yaw, w.cp[0], w.cp[1], w.cp[2], w.tl, w.ll);
                    for (double v : w.leg) std::fprintf(f, ",%.2f", v);
                    std::fprintf(f, ",%.2f,%.2f\n", w.shy, w.hipy);
                }
                std::fclose(f);
            }
        }
        g_jn = 0;
    }
    if (j.n == 0) return;
    const double n = (double)j.n;
    API::get()->log_info("%s jitter gauge, last 10 s: %u frame(s); chest from the eye %.1f fwd %.1f right %.1f up cm; "
                         "frames the head moved %u (mean head step %.2f cm): chest-to-eye step mean %.2f most %.2f cm; "
                         "head still %u: step mean %.2f most %.2f cm; second difference mean %.2f most %.2f cm over %u; "
                         "shown shoulder line off the head's yaw mean %.1f most %.1f deg (%u); arms' shoulders mean %.1f "
                         "most %.1f deg (%u); chest cap kept on its long side: turn %u lean %u frame(s), wanted turn most "
                         "%.0f deg; tgt=%d render=%d keep=%d",
                         kTag, j.n, j.fwd / n, j.right / n, j.up / n, j.moving, j.head / (j.moving ? j.moving : 1),
                         j.step_mv / (j.moving ? j.moving : 1), j.step_mv_max, j.still, j.step_st / (j.still ? j.still : 1),
                         j.step_st_max, j.d2 / (j.d2n ? j.d2n : 1), j.d2_max, j.d2n, j.yaw / (j.yaw_n ? j.yaw_n : 1),
                         j.yaw_max, j.yaw_n, j.arm_yaw / (j.arm_n ? j.arm_n : 1), j.arm_yaw_max, j.arm_n,
                         j.turn_long, j.lean_long, j.turn_want_max, g_cfg.tp_body_tgt, g_cfg.tp_body_render,
                         g_cfg.tp_body_ik_keep);
    const bool h1 = j.have1, h2 = j.have2; const D3 r1 = j.r1, d1 = j.d1, e1 = j.eye1;
    j = {};
    j.have1 = h1; j.have2 = h2; j.r1 = r1; j.d1 = d1; j.eye1 = e1;
}

// DEV PROBE (tpbody ABP): the Body's anim instance and every variable it declares, once per apply with types, then
// the numbers once a second with the game's facing (the aim) and the head's yaw beside them. Answers which variable
// the legs walk against (the walk follows the aim), so it can be fed the head's facing instead. Walks one class
// chain: dev builds only.
std::string abp_vars(API::UObject* o, bool full) {
    std::string out;
    int n = 0, nodes = 0;
    for (API::UStruct* st = o->get_class(); st != nullptr && n < 600; st = st->get_super_struct()) {
        const std::string cname = st->get_fname() != nullptr ? narrow(st->get_fname()->to_string()) : std::string();
        if (cname == "AnimInstance" || cname == "Object") break;
        if (full) { out += " ["; out += cname; out += "]"; }
        for (API::FField* f = st->get_child_properties(); f != nullptr && n < 600; f = f->get_next()) {
            if (IsBadReadPtr(f, sizeof(void*))) break;
            auto* fc = f->get_class();
            const std::string type = fc != nullptr ? narrow(fc->get_name()) : "?";
            const std::string nm = f->get_fname() != nullptr ? narrow(f->get_fname()->to_string()) : "?";
            const uint8_t* at = reinterpret_cast<const uint8_t*>(o) + static_cast<API::FProperty*>(f)->get_offset();
            char b[200]; b[0] = 0;
            if (type == "StructProperty") {
                auto* ss = static_cast<API::FStructProperty*>(f)->get_struct();
                const std::string sn = (ss != nullptr && ss->get_fname() != nullptr) ? narrow(ss->get_fname()->to_string()) : "?";
                if (sn.rfind("AnimNode_", 0) == 0) { ++nodes; if (full) { out += " "; out += nm; out += ":"; out += sn; } continue; }
                if ((sn == "Vector" || sn == "Rotator") && !IsBadReadPtr(at, 24)) {
                    const double* v = reinterpret_cast<const double*>(at);
                    std::snprintf(b, sizeof(b), " %s=(%.1f %.1f %.1f)", nm.c_str(), v[0], v[1], v[2]);
                } else if (full) std::snprintf(b, sizeof(b), " %s:%s", nm.c_str(), sn.c_str());
            } else if (IsBadReadPtr(at, 8)) {
                continue;
            } else if (type == "FloatProperty") std::snprintf(b, sizeof(b), " %s=%.2f", nm.c_str(), *reinterpret_cast<const float*>(at));
            else if (type == "DoubleProperty") std::snprintf(b, sizeof(b), " %s=%.2f", nm.c_str(), *reinterpret_cast<const double*>(at));
            else if (type == "IntProperty") std::snprintf(b, sizeof(b), " %s=%d", nm.c_str(), *reinterpret_cast<const int32_t*>(at));
            else if (type == "BoolProperty") {
                auto* bp = static_cast<API::FBoolProperty*>(f);
                std::snprintf(b, sizeof(b), " %s=%d", nm.c_str(), (at[bp->get_byte_offset()] & bp->get_byte_mask()) != 0 ? 1 : 0);
            } else if (type == "ByteProperty" || type == "EnumProperty") std::snprintf(b, sizeof(b), " %s=%u", nm.c_str(), (unsigned)at[0]);
            else if (full && type == "ObjectProperty") {
                auto* p = *reinterpret_cast<API::UObject* const*>(at);
                std::snprintf(b, sizeof(b), " %s:obj=%s", nm.c_str(), p != nullptr ? narrow(class_name_of(p)).c_str() : "null");
            } else if (full) std::snprintf(b, sizeof(b), " %s:%s", nm.c_str(), type.c_str());
            out += b;
            ++n;
        }
    }
    char t[48]; std::snprintf(t, sizeof(t), " (%d anim node(s))", nodes);
    out += t;
    return out;
}
void abp_probe() {
    static ULONGLONG s_applied = 0, s_next = 0;
    auto* body = s.body.get();
    if (body == nullptr) return;
    auto* const* pp = body->get_property_data<API::UObject*>(L"AnimScriptInstance");
    API::UObject* ai = (pp != nullptr && !IsBadReadPtr(pp, sizeof(void*))) ? *pp : nullptr;
    if (ai == nullptr) return;
    const bool full = s_applied != s.applied_at;
    const ULONGLONG t = GetTickCount64();
    if (!full && t < s_next) return;
    s_applied = s.applied_at; s_next = t + 1000;
    const std::string v = abp_vars(ai, full);
    if (full) {
        API::get()->log_info("%s ABP %ls on the Body: %zu chars follow", kTag, class_name_of(ai).c_str(), v.size());
        for (size_t i = 0; i < v.size(); i += 1500)
            API::get()->log_info("%s ABP vars %zu: %s", kTag, i / 1500, v.substr(i, 1500).c_str());
        return;
    }
    const double head_yaw = g_head.have_rot ? g_head.yaw : 0.0;
    API::get()->log_info("%s ABP now: aim yaw %.1f head yaw %.1f body turned %.1f speed %.0f |%s", kTag,
                         s.have_root_yaw ? s.root_fwd_yaw * 57.29577951308232 : 0.0, head_yaw, s.dbg.yaw_fix, s.speed,
                         v.c_str());
}
#else
inline void jitter_sample(const D3&) {}
inline void jitter_report() {}
inline void abp_probe() {}
#endif

// Every engine frame while applied: the game's pose, then the chest fitted to the arms.
// The planted feet (tpbodyfeet), after the pelvis is final: each foot stays put while the body stands and steps
// only when the body's facing (the head's) or place leaves it behind, so the game's aim-driven turn-in-place and
// roomscale's small walks no longer move the feet. Hip and knee bend to reach. Render only.
// What clip_legs leaves for legs_frame (tpbodyclips): whose feet these are this frame, and where they stand.
enum ClipFeetMode { kFeetGame, kFeetClips, kFeetAir };   // the game's legs / the clips' / the game's, off the ground
struct ClipFeet {
    ClipFeetMode mode = kFeetGame;
    double weight = 0.0;       // the clips' weight against the game's legs
    tpbody::PlantIn in;        // filled but for the posed ankles and the pelvis
    tpbody::D3 root;           // the pelvis before the chest fit moved it (pose_frame)
} g_clip_feet;
void legs_frame(API::UObject* pc, double dt, bool have_body, double body_yaw) {
    if (g_cfg.tp_body_feet == 0 || s.legs_hidden) { s.feet = {}; return; }
    // The clips' feet and the game's are planted by different rules: neither's record starts the other.
    static ClipFeetMode was = kFeetGame;
    if (was == kFeetClips && g_clip_feet.mode == kFeetGame) s.feet = {};
    was = g_clip_feet.mode;
    // Off the ground there is nothing to stand on, and a walk's feet are the clips' own.
    if (g_clip_feet.mode == kFeetAir || (g_clip_feet.mode == kFeetClips && g_clip_feet.in.walk && !(s.feet.w > 0.0))) { s.feet = {}; return; }
    static const wchar_t* const kHip[2] = {L"Hip_L", L"Hip_R"};
    static const wchar_t* const kKnee[2] = {L"Knee_L", L"Knee_R"};
    static const wchar_t* const kAnkle[2] = {L"Ankle_L", L"Ankle_R"};
    BoneXf root, hip[2], knee[2], ank[2];
    if (!bone_get(pc, L"Root_M", &root)) return;
    for (int i = 0; i < 2; ++i)
        if (!bone_get(pc, kHip[i], &hip[i]) || !bone_get(pc, kKnee[i], &knee[i]) || !bone_get(pc, kAnkle[i], &ank[i])) return;
    // Without a head facing (tpbodyyaw off, no arms yet): the hips' own facing.
    if (!have_body && !tpbody::yaw_of(hip[1].loc - hip[0].loc, &body_yaw)) return;
    tpbody::FeetCfg c;
    c.step_dist = (double)g_cfg.tp_body_feet_step;
    c.step_turn_deg = (double)g_cfg.tp_body_feet_turn;
    c.step_time = (double)g_cfg.tp_body_feet_time;
    c.lift = (double)g_cfg.tp_body_feet_lift;
    c.walk = (double)g_cfg.tp_body_feet_walk;
    c.stand = c.walk * 0.7;
    tpbody::FootOut out[2];
    double w = 0.0;
    const uint32_t steps_before = s.feet.steps;
    if (g_clip_feet.mode == kFeetClips) {
        tpbody::PlantIn& in = g_clip_feet.in;
        in.anim[0] = ank[0]; in.anim[1] = ank[1];
        in.root = root.loc;
        // Where the pelvis will be when the turn ends: round the biped's axis, with the chest fit's own move as it is.
        const DQ q = tpbody::q_yaw(tpbody::wrap_pi(in.yaw_goal - in.yaw));
        in.root_goal = s.at + tpbody::qrot(q, g_clip_feet.root - s.at) + (root.loc - g_clip_feet.root);
        tpbody::plant_step(&s.feet, c, in, dt, out, &w);
        w *= g_clip_feet.weight;
        for (int i = 0; i < 2; ++i) {
            out[i].pos = ank[i].loc + (out[i].pos - ank[i].loc) * g_clip_feet.weight;
            out[i].rot = tpbody::qslerp(ank[i].rot, out[i].rot, g_clip_feet.weight);
        }
    } else {
        tpbody::feet_step(&s.feet, c, ank, root.loc, body_yaw, s.speed, dt, out, &w);
    }
    TPB_STAT(s.st.steps += s.feet.steps - steps_before);
    // The render carry moves the whole body with the head, the feet too. They stand on the ground, so they are put back
    // by the last frame's carry: what is left is only how much it changed.
    const double cl = tpbody::len3(s.carry_last);
    if (cl > 0.0) for (int i = 0; i < 2; ++i) out[i].pos = out[i].pos - s.carry_last * (w * (cl > 2.0 ? 2.0 / cl : 1.0));
    if (!(w > 0.0)) return;
    TPB_STAT(++s.st.legs);
    // The knee's bend when the leg is straight: forward. yaw_of reads a RIGHT vector, so forward is a quarter turn back.
    const D3 fwd = tpbody::qrot(tpbody::q_yaw(body_yaw - 1.5707963267948966), D3{1.0, 0.0, 0.0});
    for (int i = 0; i < 2; ++i) {
        const tpbody::LegIk ik = tpbody::two_bone(hip[i], knee[i], ank[i], out[i].pos, fwd);
        if (!ik.ok) continue;
        TPB_STAT(if (ik.clamped) ++s.st.legs_clamped);
        BoneXf h = hip[i], k = knee[i], a = ank[i];
        h.rot = ik.hip_rot;
        k.rot = ik.knee_rot; k.loc = ik.knee_loc;
        a.rot = out[i].rot; a.loc = ik.ankle_loc;
        // Parent first, as the chest does.
        if (!bone_set(pc, kHip[i], h) || !bone_set(pc, kKnee[i], k) || !bone_set(pc, kAnkle[i], a)) { TPB_STAT(++s.st.failed); return; }
    }
}

// tpbodyclips: the legs from the game's own third-person walk clips, chosen by the body's velocity in the
// body's head-leashed frame instead of the aim's (TpBodyClips.hpp). Runs right
// after the game's pose is copied: Root_M and the 22 leg bones are rebuilt from the Pedestal down, crossfaded with the
// game's legs over kFade, and `in` is moved onto the new pelvis so the chest fit and the facing turn work on it.
// Standing, the game's idle and steps of our own; airborne the game's legs stay, with the planted feet as before. While
// the clips are still being read, and for good if they were refused, the game's legs stay too.
namespace {
struct ClipRun {
    tpbody::ClipSet set;
    int src = 0;                         // the tpbodyclips value `set` was made for; 0 = none yet
    bool ok = false;
    double phase = 0.0, w = 0.0;         // the shared phase (0 = the left foot's plant) and the clips' weight
    bool active = false;
    bool have_prev = false; D3 prev; D3 vel;   // the biped actor's place and velocity (cm/s, smoothed)
    std::vector<double> cw;
    std::vector<tpbody::ClipLocal> loc;
    std::vector<BoneXf> wx, fx, lx, gx;  // one frame's legs in the world: the walk's, the result, crouched, the game's
    std::vector<std::wstring> wname;
    ULONGLONG next_log = 0;
    uint32_t frames = 0, on = 0, faded = 0, fail = 0, witness = 0, walk_n = 0;
    double root_dev = 0.0, root_dev_max = 0.0, speed_sum = 0.0;
    double share[6] = {};
    // This frame's legs came from the clips in the body's own facing (yaw, a RIGHT vector's yaw): the facing turn
    // must take that as their facing, or it would cancel each clip's own hip turn as if it were the aim's.
    bool composed = false; double yaw = 0.0;
    // Witness: the Pedestal's +X against the biped's forward, and the turn applied to it (deg sums).
    double ped_off = 0.0, ped_turn = 0.0; uint32_t ped_n = 0;
    // Foot slip: each ankle's world speed as last shown (read before the next copy), per log period. A planted foot
    // stands still while the body walks over it, so its slowest frames (stance) should read near 0 whatever the pace.
    bool have_ank = false; D3 ank[2];
    std::vector<double> ank_v[2];
    // Standing (a file with the idle): the game's idle plays by time in the facing the feet were put down in; when the
    // head gets tpbodyturnat from it, the feet step round to face it (turn_step, plant_step).
    bool stand_ok = false;               // the set has the standing idle
    bool crouch_ok = false;              // ...and the crouched set
    double low = 0.0;                    // 0 standing .. 1 crouched, from the game's own pelvis height
    bool air = false; double air_low = 0.0, air_mid = 0.0;   // off the ground, and how long the fall has been slow
    double wa = 0.0;                     // the clips' weight against the game's legs (fades out airborne or crouched)
    double face_w = 0.0;                 // how much of the body's facing is the clips' (pose_frame's facing turn)
    bool have_stand = false; double stand_yaw = 0.0;   // where the feet face standing (a RIGHT vector's yaw)
    double idle_t = 0.0;                 // the idles' time, s
    tpbody::TurnStep turn;
    bool have_head = false; double head_yaw = 0.0;      // last frame's head facing (pose_frame sets it)
    std::vector<tpbody::ClipLocal> loc_idle;
    std::vector<double> cw_low;
    int ank_i[2] = {-1, -1};             // the ankles among the file's bones, left then right
    uint32_t stand_on = 0, turns = 0, crouched = 0; double turn_sum = 0.0;
    std::vector<double> ank_s[2];        // the shown feet's speed while standing on the clips
};
ClipRun g_clip;

// The pose starts over (a seat, a cutscene, a new biped): the feet are put down afresh, not facing where they last did.
void clips_restart() {
    auto& C = g_clip;
    C.w = C.wa = C.face_w = C.air_low = C.air_mid = 0.0;
    C.active = C.have_prev = C.composed = C.have_ank = C.have_stand = C.have_head = C.air = false;
    C.turn = {};
    C.vel = D3{};
}

#if HALO_VR_DEV
// Before the pose is copied again: where the shown ankles ended up last frame (after the turn and every other move).
void clip_slip_sample(API::UObject* pc, double dt) {
    auto& C = g_clip;
    const bool walking = C.composed && C.w > 0.999;
    const bool standing = C.composed && C.stand_ok && C.wa > 0.999 && !(C.w > 0.0);
    if (g_cfg.tp_body_gauge == 0 || g_cfg.tp_body_clips == 0 || !C.ok || !(walking || standing) || !(dt > 0.0)) { C.have_ank = false; return; }
    BoneXf a[2];
    if (!bone_get(pc, L"Ankle_L", &a[0]) || !bone_get(pc, L"Ankle_R", &a[1])) { C.have_ank = false; return; }
    for (int i = 0; i < 2; ++i) {
        if (C.have_ank) {
            const D3 d = a[i].loc - C.ank[i];
            auto& v = walking ? C.ank_v[i] : C.ank_s[i];
            if (v.size() < 4096) v.push_back(std::sqrt(d.x * d.x + d.y * d.y) / dt);
        }
        C.ank[i] = a[i].loc;
    }
    C.have_ank = true;
}
// The slowest fifth of a foot's frames: its stance speed.
double stance_speed(std::vector<double>& v) {
    if (v.size() < 10) return -1.0;
    std::sort(v.begin(), v.end());
    const size_t n = v.size() / 5;
    double t = 0.0; for (size_t i = 0; i < n; ++i) t += v[i];
    return t / (double)n;
}

#else
inline void clip_slip_sample(API::UObject*, double) {}
#endif

// A new set is in C.set: what the frames need worked out once.
void clips_adopt(int src, bool ok) {
    auto& C = g_clip;
    clips_restart();
    C.src = src; C.ok = ok;
    if (!ok) return;
    const size_t nb = C.set.bones.size();
    C.wname.clear();
    for (const auto& n : C.set.bones) C.wname.emplace_back(n.begin(), n.end());
    C.loc.assign(nb, {}); C.loc_idle.assign(nb, {});
    C.wx.assign(nb, {}); C.fx.assign(nb, {}); C.lx.assign(nb, {}); C.gx.assign(nb, {});
    for (int i = 0; i < 2; ++i) {
        C.ank_i[i] = -1;
        for (int b = 0; b < C.set.nb(); ++b) if (C.set.bones[(size_t)b] == (i == 0 ? "Ankle_L" : "Ankle_R")) C.ank_i[i] = b;
    }
    const bool ankles = C.ank_i[0] >= 0 && C.ank_i[1] >= 0;
    C.stand_ok = ankles && C.set.fam[0].complete();
    C.crouch_ok = C.stand_ok && C.set.fam[1].complete();
}
void clips_say(const char* from) {
    const auto& C = g_clip;
    API::get()->log_info("%s clips: %zu walk clip(s) x %d bone(s) from %s: standing on %s, crouched on %s", kTag, C.set.clips.size(), C.set.nb(), from,
                         C.stand_ok ? "the idle and steps" : "the game's legs", C.crouch_ok ? "the crouched clips" : "the game's legs");
}

#if HALO_VR_DEV
// tpbodyclips=2 (dev): the clips from a file exported from an install instead (halo_vr_tplegs2_dev.bin in the profile),
// to compare with the ones read from the game. The game's own are kept, so the key can go back and forth.
tpbody::ClipSet g_game_clips; bool g_game_known = false, g_game_ok = false;
bool clips_from_file() {
    char path[MAX_PATH];
    strncpy_s(path, g_cfg_path, _TRUNCATE);
    char* slash = strrchr(path, '\\');
    if (slash != nullptr) *(slash + 1) = '\0'; else path[0] = '\0';
    strncat_s(path, "halo_vr_tplegs2_dev.bin", _TRUNCATE);
    FILE* f = nullptr;
    if (fopen_s(&f, path, "rb") != 0 || f == nullptr) {
        API::get()->log_info("%s clips: no %s; the game's legs stay", kTag, path);
        return false;
    }
    std::vector<uint8_t> b;
    uint8_t buf[65536]; size_t r;
    while ((r = fread(buf, 1, sizeof(buf), f)) > 0 && b.size() < (8u << 20)) b.insert(b.end(), buf, buf + r);
    fclose(f);
    std::string why;
    if (tpbody::clips_parse(b.data(), b.size(), &g_clip.set, &why)) return true;
    API::get()->log_info("%s clips: %s refused: %s; the game's legs stay", kTag, path, why.c_str());
    return false;
}
#endif

// Whether there are clips to play. They are read once a session on a worker thread (tpbody_game_tick_late starts it);
// until then, and after a refusal, this only compares two numbers.
bool clips_ready() {
    auto& C = g_clip;
    const int want = g_cfg.tp_body_clips;
    if (C.src == want) return C.ok;
#if HALO_VR_DEV
    if (want == 2) { clips_adopt(2, clips_from_file()); if (C.ok) clips_say("the exported file"); return C.ok; }
    if (g_game_known) { C.set = g_game_clips; clips_adopt(1, g_game_ok); if (C.ok) clips_say("the installed game (again)"); return C.ok; }
#endif
    std::string note;
    const int st = tpbody::clips_load_take(&C.set, &note);
    if (st == 0) return false;
    clips_adopt(1, st > 0);
#if HALO_VR_DEV
    g_game_known = true; g_game_ok = C.ok;
    if (C.ok) g_game_clips = C.set;
#endif
    if (C.ok) clips_say(("the installed game in " + note).c_str());
    else API::get()->log_info("%s clips: the game's walk clips could not be read, so its own legs stay, and crouched the first-person ones: %s", kTag, note.c_str());
    return C.ok;
}

// The crouch settings in force now. Clips still being read count as playing: they are there before the first crouch, and
// the view must not change twice. With the pose or the legs turned off they never play.
tpbody::CrouchView crouch_now() {
    const bool wanted = g_cfg.tp_body_clips != 0 && g_cfg.tp_body_ik != 0 && g_cfg.tp_body_legs != 0;
    if (wanted) clips_ready();
    const bool play = wanted && (g_clip.src != g_cfg.tp_body_clips || (g_clip.ok && g_clip.crouch_ok));
    return tpbody::crouch_view(play, g_cfg.tp_body_hide_below, g_cfg.tp_body_hide_below_set, g_cfg.tp_body_behind_head_crouch,
                               g_cfg.tp_body_behind_head_crouch_set);
}

void clip_legs(API::UObject* pc, API::UObject* body, double dt, tpbody::ChestIn* in) {
    g_clip_feet.mode = kFeetGame;
    g_clip.composed = false;
    if (g_cfg.tp_body_clips == 0) {
        g_clip.w = 0.0; g_clip.wa = 0.0; g_clip.active = false; g_clip.have_prev = false;
        g_clip.have_stand = false; g_clip.turn = {};
        return;
    }
    if (!clips_ready() || s.legs_hidden) return;
    auto& C = g_clip;
    ++C.frames;
    // The biped's velocity, level and vertical, from the actor (not the pose, which this rewrites).
    if (body->get_outer() == nullptr || !s.have_at) { C.have_prev = false; return; }
    const D3 at = s.at;
    if (C.have_prev && dt > 0.0) {
        const D3 v = (at - C.prev) * (1.0 / dt);
        C.vel = C.vel + (v - C.vel) * (1.0 - std::exp(-dt / 0.1));
    } else C.vel = D3{};
    C.prev = at; C.have_prev = true;
    // The body's frame: the head leash's facing, else the biped's (a RIGHT vector's yaw, as everywhere here).
    if (!s.have_base) return;
    const double base = s.base_yaw;
    const double yaw = s.leash.have ? s.leash.yaw : base;
    const double fy = tpbody::fwd_yaw(yaw);
    const double v_fwd = C.vel.x * std::cos(fy) + C.vel.y * std::sin(fy);
    const double v_left = -(C.vel.x * std::cos(yaw) + C.vel.y * std::sin(yaw));
    const double sp = std::sqrt(v_fwd * v_fwd + v_left * v_left);
    // Off the ground from 150 cm/s up or down, until the height has held for a while (at the top of a jump it is slow
    // too), or has been no faster than a walk up a slope for longer than a jump's top lasts.
    if (std::fabs(C.vel.z) > 150.0) { C.air = true; C.air_low = C.air_mid = 0.0; }
    else if (C.air) {
        C.air_low = std::fabs(C.vel.z) < 60.0 ? C.air_low + dt : 0.0;
        C.air_mid += dt;
        if (C.air_low > 0.2 || C.air_mid > 0.6) C.air = false;
    }
    const bool airborne = C.air;
    BoneXf ped0;
    if (!bone_get(pc, L"Pedestal", &ped0)) { ++C.fail; return; }
    const double sc = ped0.scale.x;
    const int nb = C.set.nb();
    // Crouched: how far the game's pelvis has gone down from the standing idle's height (both above the Pedestal) to the
    // crouched idle's. Without the crouched set the game's own legs stay while it is down.
    bool crouch = false;
    if (C.stand_ok) {
        const double gz = (in->root.loc.z - ped0.loc.z) / (sc > 1e-6 ? sc : 1.0);
        const double iz = C.set.clips[(size_t)C.set.fam[0].idle].xf[6];   // frame 0, Root_M, loc z
        if (C.crouch_ok) {
            const double lz = C.set.clips[(size_t)C.set.fam[1].idle].xf[6];
            // A stride dips the hips a little and is no crouch: the first and last sixth count as neither.
            const double want = iz - lz > 5.0 ? tpbody::clamp01(((iz - gz) / (iz - lz) - 0.16) / 0.68) : 0.0;
            if (!C.have_stand) C.low = want;
            else if (dt > 0.0) C.low += (want - C.low) * (1.0 - std::exp(-dt / 0.06));
            if (C.low < 0.002) C.low = 0.0; else if (C.low > 0.998) C.low = 1.0;
        } else crouch = iz - gz > 20.0;
        if (crouch || C.low > 0.5) ++C.crouched;
    }
    C.active = !airborne && !crouch && (C.active ? sp > 40.0 : sp > 60.0);
    constexpr double kFade = 0.18;
    if (dt > 0.0) C.w += (C.active ? 1.0 : -1.0) * dt / kFade;
    C.w = tpbody::clamp01(C.w);
    if (C.stand_ok) {
        if (dt > 0.0) C.wa += (!airborne && !crouch ? 1.0 : -1.0) * dt / kFade;
        C.wa = tpbody::clamp01(C.wa);
    } else C.wa = 1.0;   // a set without the idle: the walk alone, the game's legs standing
    if (!(C.w > 0.0)) C.phase = 0.0;
    if (!(C.wa > 0.0) || (!C.stand_ok && !(C.w > 0.0))) {
        // The game's legs: the feet face the body when the clips come back.
        C.have_stand = false; C.turn = {};
        if (airborne) g_clip_feet.mode = kFeetAir;
        return;
    }

    // Standing: where the feet face, and the turn in place toward the head.
    if (!C.have_stand) { C.have_stand = true; C.stand_yaw = yaw; C.turn = {}; }
    double stand_face = C.stand_yaw;
    if (C.stand_ok) {
        C.idle_t += dt;
        if (!(C.w < 1.0)) {
            C.turn = {}; C.stand_yaw = yaw; stand_face = yaw;   // all walk: the feet face it
        } else if (C.active) {
            // Setting off: the standing share keeps the facing it has, a turn's included, until the walk has faded in.
            if (C.turn.on) { C.stand_yaw = C.turn.now(); C.turn = {}; }
            stand_face = C.stand_yaw;
        } else {
            bool began = false;
            stand_face = tpbody::turn_step(&C.turn, &C.stand_yaw, C.have_head, C.head_yaw,
                                           (double)g_cfg.tp_body_turn_at * 0.017453292519943, dt, &began);
            if (began) { ++C.turns; C.turn_sum += std::fabs(C.turn.by) * 57.29577951308232; }
            // The leash starts the next walk from where the feet face.
            if (!(C.w > 0.0) && s.leash.have) s.leash.yaw = stand_face;
        }
    }

    // The Pedestal turned so its +X is a facing's forward (the clips step along +X; the game's Pedestal faces the aim).
    auto ped_facing = [&](double ryaw, double* turned) {
        BoneXf p = ped0;
        const D3 px = tpbody::qrot(p.rot, D3{1.0, 0.0, 0.0});
        const double t = tpbody::wrap_pi(tpbody::fwd_yaw(ryaw) - std::atan2(px.y, px.x));
        p.rot = tpbody::qnorm(tpbody::qmul(tpbody::q_yaw(t), p.rot));
        if (turned != nullptr) *turned = t;
        return p;
    };
    // World transforms from a Pedestal down (parents come first in the file).
    auto fk = [&](const BoneXf& ped, const tpbody::ClipLocal* L, std::vector<BoneXf>& wx) {
        for (int b = 0; b < nb; ++b) {
            const BoneXf& par = C.set.parent[b] < 0 ? ped : wx[(size_t)C.set.parent[b]];
            BoneXf o = par;
            o.rot = tpbody::qnorm(tpbody::qmul(par.rot, L[b].rot));
            o.loc = par.loc + tpbody::qrot(par.rot, L[b].loc * sc);
            wx[(size_t)b] = o;
        }
    };
    auto mix = [&](std::vector<BoneXf>& a, const std::vector<BoneXf>& b, double t) {   // a toward b by t
        for (int k = 0; k < nb; ++k) {
            a[(size_t)k].rot = tpbody::qslerp(a[(size_t)k].rot, b[(size_t)k].rot, t);
            a[(size_t)k].loc = a[(size_t)k].loc + (b[(size_t)k].loc - a[(size_t)k].loc) * t;
        }
    };
    auto game_legs = [&](std::vector<BoneXf>& g) {
        for (int b = 0; b < nb; ++b) {
            if (b == 0) g[0] = in->root;
            else if (!bone_get(pc, C.wname[(size_t)b].c_str(), &g[(size_t)b])) return false;
        }
        return true;
    };

    // The walk, by the head-leashed frame.
    auto& wx = C.wx;
    double w = 0.0;
    if (C.w > 0.0) {
        double cyc = tpbody::clips_pick(C.set, C.set.fam[0], v_fwd, v_left, &C.cw);
        if (C.low > 0.0) {
            const double cyl = tpbody::clips_pick(C.set, C.set.fam[1], v_fwd, v_left, &C.cw_low);
            if (cyl > 1.0) {
                cyc += (cyl - cyc) * C.low;
                for (size_t i = 0; i < C.cw.size(); ++i) C.cw[i] += (C.cw_low[i] - C.cw[i]) * C.low;
            }
        }
        if (cyc > 1.0) {
            if (C.active && dt > 0.0) C.phase = std::fmod(C.phase + sp * dt / cyc, 1.0);
            if (tpbody::clips_sample(C.set, C.cw, C.phase, C.loc.data())) {
                double turned = 0.0;
                const BoneXf pw = ped_facing(yaw, &turned);
#if HALO_VR_DEV
                const D3 px0 = tpbody::qrot(ped0.rot, D3{1.0, 0.0, 0.0});
                C.ped_off += tpbody::wrap_pi(std::atan2(px0.y, px0.x) - tpbody::fwd_yaw(base)) * 57.29577951308232;
                C.ped_turn += std::fabs(turned) * 57.29577951308232; ++C.ped_n;
                const size_t nc = C.cw.size() < 6 ? C.cw.size() : 6;
                for (size_t i = 0; i < nc; ++i) C.share[i] += C.cw[i];
                C.speed_sum += sp; ++C.walk_n;
#endif
                fk(pw, C.loc.data(), wx);
                w = C.w;
            }
        }
    }
    if (!C.stand_ok && !(w > 0.0)) return;
    // Standing: the idle; a set without one: the game's legs.
    auto& fx = C.fx;
    if (w < 1.0) {
        if (C.stand_ok) {
            // stand_face moves only while a turn in place is under way.
            auto idle = [&](const tpbody::ClipSet::Family& f, std::vector<BoneXf>& x) {
                if (!tpbody::clip_sample_at(C.set, f.idle, C.idle_t * C.set.clips[(size_t)f.idle].rate, C.loc_idle.data())) return false;
                fk(ped_facing(stand_face, nullptr), C.loc_idle.data(), x);
                return true;
            };
            if (!idle(C.set.fam[C.low < 1.0 ? 0 : 1], fx)) return;
            if (C.low > 0.0 && C.low < 1.0) {
                if (!idle(C.set.fam[1], C.lx)) return;
                mix(fx, C.lx, C.low);
            }
            // Where the feet belong at rest: from the pelvis, in the body's facing.
            const DQ un = tpbody::q_yaw(-tpbody::fwd_yaw(stand_face));
            for (int i = 0; i < 2; ++i) {
                const D3& a = fx[(size_t)C.ank_i[i]].loc;
                g_clip_feet.in.stance[i] = tpbody::qrot(un, a - fx[0].loc);
                g_clip_feet.in.stance[i].z = 0.0;
                g_clip_feet.in.z[i] = a.z;
            }
            const double dip = C.turn.dip() * sc;
            if (dip > 0.0) for (auto& x : fx) x.loc.z -= dip;
            if (!(w > 0.0)) ++C.stand_on;
        } else if (!game_legs(fx)) { ++C.fail; return; }
        if (w > 0.0) mix(fx, wx, w);
    } else fx = wx;
#if HALO_VR_DEV
    // Witness: the rebuilt pelvis against the game's (both from the same Pedestal): a few cm of stride bob is right,
    // tens of cm would be a wrong frame.
    {
        const double d = tpbody::len3(fx[0].loc - in->root.loc);
        C.root_dev += d; if (d > C.root_dev_max) C.root_dev_max = d; ++C.witness;
    }
#endif
    const double face = tpbody::wrap_pi(stand_face + tpbody::wrap_pi(yaw - stand_face) * w);   // these legs' facing
    // How far these hips are turned from the game's, and (below) how far the shoulders have to be.
    const DQ dq = tpbody::qmul(fx[0].rot, tpbody::qconj(in->root.rot));
    const double turn_hip = tpbody::wrap_pi(2.0 * std::atan2(dq.z, dq.w));
    // Crossfade with the game's legs (airborne), bone by bone in world space.
    if (C.wa < 0.999) {
        ++C.faded;
        if (!game_legs(C.gx)) { ++C.fail; return; }
        mix(C.gx, fx, C.wa);
        fx.swap(C.gx);
    }
    // Parent first: each write is stored against its parent as it now stands.
    for (int b = 0; b < nb; ++b)
        if (!bone_set(pc, C.wname[(size_t)b].c_str(), fx[(size_t)b])) { ++C.fail; return; }
    // The spine, chest and shoulders ride the pelvis. The game turns them with the aim (its turns in place and the twist
    // of its aim above the hips); these hips do not, so that turn is taken out from the hips up: the chest fit starts from
    // a chest that faces with the legs, whatever the gun does. (A set without the idle keeps the game's hips.)
    {
        double a0 = 0.0, ac = 0.0, sh_yaw = 0.0;
        if (C.stand_ok && tpbody::yaw_of(in->sh_r - in->sh_l, &sh_yaw)) {
            a0 = turn_hip;
            ac = a0 + tpbody::wrap_pi(tpbody::wrap_pi(face - sh_yaw) - a0);
            a0 *= C.wa; ac *= C.wa;
        }
        tpbody::spine_onto(in, fx[0], a0, ac);
    }
    C.composed = true;
    C.yaw = face;
    C.face_w = C.stand_ok ? C.wa : w;
    if (C.stand_ok) {
        g_clip_feet.mode = kFeetClips;
        g_clip_feet.weight = C.wa;
        auto& pi = g_clip_feet.in;
        pi.walk = C.active;
        pi.yaw = face;
        pi.turning = C.turn.on;
        pi.by = C.turn.on ? C.turn.by : 0.0;
        pi.yaw_goal = C.turn.on ? C.turn.goal() : face;
        for (int i = 0; i < 2; ++i) pi.p[i] = C.turn.p[i];
    }
    ++C.on;
    TPB_STAT(++s.st.clip_legs);
#if HALO_VR_DEV
    const ULONGLONG t = GetTickCount64();
    if (t >= C.next_log) {
        C.next_log = t + 5000;
        const double n = C.walk_n > 0 ? (double)C.walk_n : 1.0;
        const double sl = stance_speed(C.ank_v[0]), sr = stance_speed(C.ank_v[1]);
        const double tl = stance_speed(C.ank_s[0]), tr = stance_speed(C.ank_s[1]);
        API::get()->log_info("%s clips: %u of %u frame(s) on (%u fading, %u failed), walking %u at %.0f cm/s, pelvis vs game's %.1f cm avg "
                             "%.1f max | share fs %.2f ff %.2f bs %.2f b %.2f l %.2f r %.2f | stance foot speed L %.0f R %.0f cm/s"
                             " | Pedestal +X vs biped forward %.1f deg, turned %.1f deg | standing %u: %u turn(s) in place "
                             "(mean %.0f deg), slowest-fifth foot speed L %.0f R %.0f cm/s; crouched %u",
                             kTag, C.on, C.frames, C.faded, C.fail, C.walk_n,
                             C.speed_sum / n, C.witness ? C.root_dev / C.witness : 0.0, C.root_dev_max,
                             C.share[0] / n, C.share[1] / n, C.share[2] / n, C.share[3] / n, C.share[4] / n, C.share[5] / n, sl, sr,
                             C.ped_n ? C.ped_off / C.ped_n : 0.0, C.ped_n ? C.ped_turn / C.ped_n : 0.0,
                             C.stand_on, C.turns, C.turns ? C.turn_sum / C.turns : 0.0, tl, tr, C.crouched);
        C.ped_off = C.ped_turn = 0.0; C.ped_n = 0;
        for (int i = 0; i < 2; ++i) { C.ank_v[i].clear(); C.ank_s[i].clear(); }
        C.frames = C.on = C.faded = C.fail = C.witness = C.walk_n = C.stand_on = C.turns = C.crouched = 0;
        C.root_dev = C.root_dev_max = C.speed_sum = C.turn_sum = 0.0;
        for (double& x : C.share) x = 0.0;
    }
#endif
}
}  // namespace

// The eye's height over the biped's location, UE cm. False = not known this tick.
bool eye_over_root(double* h) {
    if (!g_head.have[0]) return false;
    auto* b = s.body.get();
    auto* actor = b != nullptr ? b->get_outer() : nullptr;
    if (actor == nullptr) return false;
    D3 root;
    { Call k(actor, L"K2_GetActorLocation"); if (!vec_ret(actor, k, &root)) return false; }
    *h = g_head.e[0].z - root.z;
    return std::isfinite(*h);
}

// How far behind the head the third-person body sits now, real cm. With the crouch swap on, the body is only ever seen
// standing: tpbodybehindhead. With it off (tpbodyhidebelow=0), blended by eye height from tpbodybehindhead (standing, 150
// cm and up) to tpbodybehindheadcrouch (crouched, 120 and below), so it slides with the crouch instead of stepping.
double behind_head_now() {
    const tpbody::CrouchView cv = crouch_now();
    const double stand = g_cfg.tp_body_behind_head, low = cv.behind;
    double h = 0.0;
    if (cv.hide_below > 0.0 || stand == low || !eye_over_root(&h)) return stand;
    constexpr double kStandEye = 150.0, kCrouchEye = 120.0;
    const double w = (std::max)(0.0, (std::min)(1.0, (kStandEye - h) / (kStandEye - kCrouchEye)));
    return stand + (low - stand) * w * w * (3.0 - 2.0 * w);
}

void pose_frame() {
    auto* pc = s.pose.get();
    auto* body = s.body.get();
    if (pc == nullptr || body == nullptr) return;
    // Out of sight (the crouch swap) the pose only casts a shadow: nothing else may lean on it.
    g_chest_fitted.store(!s.crouch_swapped && g_cfg.tp_body_neck != 0, std::memory_order_relaxed);
    g_pose_live.store(!s.crouch_swapped, std::memory_order_relaxed);
    auto& st = s.st;
    ++st.frames;   // also paces the arms' shoulder reads below: counted in every build
    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    double dt = 0.0;
    if (s.last_frame.QuadPart != 0 && freq.QuadPart > 0) dt = (double)(now.QuadPart - s.last_frame.QuadPart) / (double)freq.QuadPart;
    s.last_frame = now;
    // A stall: the feet are put down afresh where the animation has them (their stance and weight are kept).
    if (dt > 0.25) { dt = 0.0; s.have_prev_root = false; s.feet.f[0].have = false; s.feet.f[1].have = false; }   // a stall (a load, a pause): start over rather than leap
    s.carry_last = s.carry_now; s.carry_now = {};
    clip_slip_sample(pc, dt);   // the shown feet's slip (dev gauge), before the copy replaces them
    if (!copy_pose(pc, body)) { TPB_STAT(++st.failed); s.have_prev_root = false; return; }
    tpbody::ChestIn in;
    BoneXf sl, sr;
    if (!bone_get(pc, L"Root_M", &in.root) || !bone_get(pc, L"Spine1_M", &in.spine1) || !bone_get(pc, L"Spine2_M", &in.spine2)
        || !bone_get(pc, L"Chest_M", &in.chest)
        || !bone_get(pc, L"Shoulder_L", &sl) || !bone_get(pc, L"Shoulder_R", &sr)) { TPB_STAT(++st.failed); s.have_prev_root = false; return; }
    in.sh_l = sl.loc; in.sh_r = sr.loc;
    // The biped: its place, and the root's facing (a RIGHT vector's yaw) -- the leash's base, and the frame the
    // render-time carry writes in.
    s.have_at = s.have_base = false;
    if (auto* actor = body->get_outer(); actor != nullptr) {
        { Call k(actor, L"K2_GetActorLocation"); s.have_at = vec_ret(actor, k, &s.at); }
        D3 rv;
        Call k(actor, L"GetActorRightVector");
        s.have_base = vec_ret(actor, k, &rv) && tpbody::yaw_of(rv, &s.base_yaw);
    }
    clip_legs(pc, body, dt, &in);   // tpbodyclips: the walk from the clips, by the head's frame
    s.dbg.chest_pel = in.chest.loc - in.root.loc;
    s.dbg.yaw_fix = 0.0;
    D3 arm_l, arm_r;
    D3 hl, hr, lf, rt;
    const bool have_head = head_shoulders(&hl, &hr, s.fit_e, s.fit_have, &lf, &rt);
    // With the head's targets the arms are only a witness, so they are read one tick in eight.
    bool have_arms = false;
    if (!have_head || g_cfg.tp_body_tgt == 0 || st.frames % 8 == 0) {
        have_arms = arm_shoulders(&arm_l, &arm_r);
        TPB_STAT(if (!have_arms) ++st.no_arms);
    }
    in.tgt_l = arm_l; in.tgt_r = arm_r;
    s.fit_ok = false;
    bool head_refs = false;
    // The chest's targets. The head-built ones need no arms: a weapon swap takes the arms away for a frame, and the chest
    // stays fitted through it instead of dropping to the game's pose and back.
    bool have_tgt = have_arms;
    if ((have_arms || g_cfg.tp_body_tgt != 0) && have_head) {
        head_refs = true;
#if HALO_VR_DEV
        if (have_arms) {
            // Witness: how far the arms' shoulders sit from the head-built ones, and -- on frames where both shoulders
            // agree, which a one-sided clavicle slide never does -- the common part, in the head's level frame. A
            // constant common part would be an offset of UEVR's or ours that the head build does not reproduce.
            const D3 dl = arm_l - hl, dr = arm_r - hr;
            if (tpbody::len3(dl - dr) < 1.5) {
                const D3 a = (dl + dr) * 0.5;
                ++s.st.off_n;
                s.st.off_x += tpbody::dot3(a, lf); s.st.off_y += tpbody::dot3(a, rt); s.st.off_z += a.z;
            }
            const double dev = (tpbody::len3(dl) + tpbody::len3(dr)) * 0.5;
            ++s.st.tgt_seen;
            s.st.tgt_dev += dev;
            if (dev > s.st.tgt_dev_max) s.st.tgt_dev_max = dev;
        }
#endif
        if (g_cfg.tp_body_tgt != 0) { in.tgt_l = hl; in.tgt_r = hr; have_tgt = true; TPB_STAT(++s.st.tgt_head); }
    }

    // How fast the body is moving (level), from its pelvis as the game posed it (before anything of ours): the
    // leash only eases onto the head while you move.
    if (s.have_prev_root && dt > 0.0) {
        const D3 d = in.root.loc - s.prev_root;
        const double v = std::sqrt(d.x * d.x + d.y * d.y) / dt;
        s.speed += (v - s.speed) * (1.0 - std::exp(-dt / 0.2));
    }
    s.prev_root = in.root.loc; s.have_prev_root = true;

    // THE BODY FACES THE HEAD, NOT THE GUN (tpbodyyaw). The game turns its biped -- and so the legs -- toward the
    // aim; the arms and the chest fit follow the head. Here the whole shown body is turned about the vertical
    // through the Body's origin from the animation's facing to a leashed head facing (the first-person shoulders'
    // line, which faces where the head does). Render only: our pose, never the biped.
    //   The animation's facing = the biped actor's yaw (it turns with the aim at once, so cancelling it leaves no
    //   lag) plus the hips' offset from it, low-passed: that keeps a turn-in-place but not the stride's hip sway,
    //   which, cancelled every frame, would slide a planted foot.
    //   Without targets (no arms, and none built from the head) there is no head facing: the body keeps its last one
    //   rather than snapping back to the aim.
    bool turned = false;
    bool have_body = false;   // a body facing from the head (or the last one)
    double body_yaw = 0.0;
    const double base_yaw = s.base_yaw;
    const bool have_base = s.have_base;
    s.have_root_yaw = have_base;
    if (have_base) s.root_fwd_yaw = tpbody::fwd_yaw(base_yaw);
    // One render carry may follow this fit: it needs the eyes the fit used and the biped's place at the fit.
    if (head_refs && have_base && s.have_at) { s.fit_root = s.at; s.fit_yaw = s.base_yaw; s.fit_ok = true; }
    if (g_cfg.tp_body_yaw != 0) {
        double head_yaw = 0.0;
        if (have_base) {
            double hip_yaw = 0.0;
            BoneXf hl, hr;
            const bool clip_hips = g_clip.composed;   // these hips face the body, not the game's turn: keep the game's offset
            if (!clip_hips && s.hip_l != nullptr && bone_get(pc, s.hip_l, &hl) && bone_get(pc, s.hip_r, &hr) && tpbody::yaw_of(hr.loc - hl.loc, &hip_yaw)) {
                const double off = tpbody::wrap_pi(hip_yaw - base_yaw);
                if (!s.have_hip_off) { s.hip_off = off; s.have_hip_off = true; }
                else if (dt > 0.0) s.hip_off = tpbody::wrap_pi(s.hip_off + tpbody::wrap_pi(off - s.hip_off) * (1.0 - std::exp(-dt / 0.5)));
            }
            double anim_yaw = tpbody::wrap_pi(base_yaw + (s.have_hip_off ? s.hip_off : 0.0));
            // tpbodyclips: legs from the clips already face the body; weight their facing in by the crossfade.
            if (g_clip.composed) anim_yaw = tpbody::wrap_pi(anim_yaw + tpbody::wrap_pi(g_clip.yaw - anim_yaw) * g_clip.face_w);
            g_clip.have_head = false;
            const bool moving = s.speed > 30.0;
            if (have_tgt && tpbody::yaw_of(in.tgt_r - in.tgt_l, &head_yaw)) {
                body_yaw = tpbody::leash_step(&s.leash, head_yaw, dt, (double)g_cfg.tp_body_yaw_dead * 0.017453292519943,
                                              (double)g_cfg.tp_body_yaw_catch, moving);
                have_body = true;
                g_clip.have_head = true; g_clip.head_yaw = head_yaw;
            } else if (s.leash.have) {
                body_yaw = s.leash.yaw;
                have_body = true;
            }
            // Standing on the clips the body faces where the feet do (the chest fit turns the chest to the head);
            // walking, that is the leash anyway.
            if (g_clip.composed && g_clip.stand_ok && have_body)
                body_yaw = tpbody::wrap_pi(body_yaw + tpbody::wrap_pi(g_clip.yaw - body_yaw) * g_clip.face_w);
            const double fix = tpbody::wrap_pi(body_yaw - anim_yaw);
            D3 pivot;
            if (have_body && !(std::isfinite(fix) && comp_loc(body, &pivot))) have_body = false;
            if (have_body) {
                const DQ q = tpbody::q_yaw(fix);
                in.root = tpbody::turn_about(in.root, q, pivot);
                in.spine1 = tpbody::turn_about(in.spine1, q, pivot);
                in.spine2 = tpbody::turn_about(in.spine2, q, pivot);
                in.chest = tpbody::turn_about(in.chest, q, pivot);
                in.sh_l = pivot + tpbody::qrot(q, in.sh_l - pivot);
                in.sh_r = pivot + tpbody::qrot(q, in.sh_r - pivot);
                turned = true;
                s.dbg.yaw_fix = fix * 57.29577951308232;
#if HALO_VR_DEV
                ++st.yawed;
                if (moving) ++st.moving;
                const double fd = std::fabs(fix) * 57.29577951308232;
                st.yaw_fix += fd;
                if (fd > st.yaw_fix_max) st.yaw_fix_max = fd;
                if (have_tgt) st.head_lead += std::fabs(tpbody::wrap_pi(head_yaw - body_yaw)) * 57.29577951308232;
#endif
            }
        }
    }
    // tpbodybehindhead: the pelvis, and the legs with it, sits this far further behind the head along the body's own
    // facing (the head-leashed one, else the biped's), so a glance does not swing it. Real cm, scaled by the world
    // scale. The chest fit still meets the arms: the spine leans to reach them.
    // With tpbodyhidebelow=0 the body stays shown while crouched, and tpbodybehindheadcrouch takes over as you go down.
    const double behind = behind_head_now();
    if (behind != 0.0 && (have_body || have_base)) {
        const double fy = tpbody::fwd_yaw(have_body ? body_yaw : base_yaw);
        const double m = -behind * 0.01 * (double)uevr_cm_per_metre();
        const D3 d{std::cos(fy) * m, std::sin(fy) * m, 0.0};
        if (std::isfinite(d.x + d.y)) {
            in.root.loc = in.root.loc + d; in.spine1.loc = in.spine1.loc + d;
            in.spine2.loc = in.spine2.loc + d; in.chest.loc = in.chest.loc + d;
            in.sh_l = in.sh_l + d; in.sh_r = in.sh_r + d;
            turned = true;   // Root_M is written on every path below
        }
    }
    g_clip_feet.root = in.root.loc;
    if (!have_tgt) {
        // Nothing to meet: the game's pose, but still facing where the body last faced.
        s.chest = {};
        if (turned) bone_set(pc, L"Root_M", in.root);
        legs_frame(pc, dt, have_body, body_yaw);
        return;
    }
    in.lean_max_deg = (double)g_cfg.tp_body_ik_lean;
    in.waist_max = (double)g_cfg.tp_body_ik_waist;
    in.stretch_up = (double)g_cfg.tp_body_ik_stretch;
    in.weight_rot = (double)g_cfg.tp_body_ik_rot;
    in.weight_pos = (double)g_cfg.tp_body_ik_pos;
    in.turn_max_deg = (double)g_cfg.tp_body_ik_turn;
    in.fade_from = (double)g_cfg.tp_body_ik_max;
    in.fade_to = (double)(g_cfg.tp_body_ik_max + g_cfg.tp_body_ik_fade);
    in.keep_side = g_cfg.tp_body_ik_keep != 0;
    const double tau = (double)g_cfg.tp_body_ik_smooth;
    // The fade weight settles over three turn time constants, at least 0.1 s, so a fit leaving reach never pops.
    const double tau_fade = tau * 3.0 > 0.1 ? tau * 3.0 : 0.1;
    const tpbody::ChestOut o = tpbody::solve_chest(in, &s.chest, dt, tau, tau_fade, (double)g_cfg.tp_body_ik_smooth_pos);
    if (!o.ok) { TPB_STAT(++st.degenerate); if (turned) bone_set(pc, L"Root_M", in.root); legs_frame(pc, dt, have_body, body_yaw); return; }
    s.dbg.turn_want = o.turn_want_deg; s.dbg.turn = o.turn_deg; s.dbg.lean_want = o.lean_want_deg; s.dbg.lean = o.lean_deg;
    s.dbg.reach = o.reach; s.dbg.fade_s = o.fade_s; s.dbg.turn_long = o.turn_long ? 1 : 0; s.dbg.lean_long = o.lean_long ? 1 : 0;
    // Parent first: each write is stored against the parent as it now stands.
    if (!bone_set(pc, L"Root_M", o.root) || !bone_set(pc, L"Spine1_M", o.spine1)
        || !bone_set(pc, L"Spine2_M", o.spine2) || !bone_set(pc, L"Chest_M", o.chest)) { TPB_STAT(++st.failed); return; }
    legs_frame(pc, dt, have_body, body_yaw);
#if HALO_VR_DEV
    ++st.posed;
    if (s.chest.fade < 0.999) ++st.faded;
    if (s.chest.fade < 0.001) ++st.off;
    st.waist += tpbody::len3(o.waist);
    st.stretch += o.stretch;
    if (o.stretch > st.stretch_max) st.stretch_max = o.stretch;
    const double pel = tpbody::len3(o.pelvis);
    if (pel > 0.5) ++st.pelvis_moved;
    st.pelvis_h += std::sqrt(o.pelvis.x * o.pelvis.x + o.pelvis.y * o.pelvis.y);
    st.pelvis_v += o.pelvis.z;
    st.lean += o.lean_deg;
    st.turn += o.turn_deg;
    st.turn_want += o.turn_want_deg;
    st.width_tp += o.width_tp;
    st.width_arms += o.width_tgt;
    const double shift = tpbody::len3(o.shift);
    if (shift > st.shift_max) st.shift_max = shift;
    if (o.reach > st.reach_max) st.reach_max = o.reach;
#endif
}

// Dev builds: the WITNESS that the engine draws what was written -- a follower's chest (read through its leader's
// rendered bone array) against the pose's own chest (read from what was written); equal = the leader refreshes -- and
// the 10 s summary of the pose counters.
#if HALO_VR_DEV
void pose_report(API::UObject* witness) {
    auto* pc = s.pose.get();
    if (pc == nullptr) return;
    if (witness != nullptr && s.st.posed > 0) {
        D3 fc; BoneXf pcx;
        if (socket_loc(witness, L"Chest_M", &fc) && bone_get(pc, L"Chest_M", &pcx)) {
            const double d = tpbody::len3(fc - pcx.loc);
            if (d > 2.0) ++s.st.witness_bad;
            if (s.witness_logged < 3 || (d > 2.0 && s.st.witness_bad <= 5)) {
                ++s.witness_logged;
                API::get()->log_info("%s witness: %ls's chest is %.1f cm from the posed chest%s", kTag, fname_of(witness).c_str(), d,
                                     d > 2.0 ? " -- the shown body is NOT following the pose" : "");
            }
        }
    }
    const ULONGLONG t = GetTickCount64();
    if (t >= s.next_summary) {
        s.next_summary = t + 10000;
        auto& st = s.st;
        const double n = st.posed > 0 ? (double)st.posed : 1.0;
        API::get()->log_info("%s chest pose, last 10 s: %u frame(s), %u fitted, %u without arms, %u degenerate, %u failed; "
                             "faded in %u (fully off in %u; largest reach past the bend %.1f cm); mean lean %.1f deg, turn "
                             "%.1f deg (wanted %.1f), waist %.1f cm (stretched up %.1f avg, most %.1f); pelvis moved in %u (mean %.1f cm across, %.1f cm up); "
                             "largest waist+pelvis move %.1f cm; shoulder width body %.1f vs arms %.1f cm; witness misses %u; "
                             "body turned to the head in %u (%u moving): mean %.1f deg off the game's facing (most %.1f), "
                             "head %.1f deg off the body; feet planted in %u (%u reach-clamped), %u step(s); legs from the walk clips in %u; "
                             "chest targets from the head in %u (the arms' shoulders, seen in %u, off them by mean %.1f cm, most "
                             "%.1f; common part %.1f fwd %.1f right %.1f up cm over %u matched frames); render carry in %u "
                             "(mean %.2f cm, most %.2f, %u skipped; the biped turned most %.1f deg under it)",
                             kTag, st.frames, st.posed, st.no_arms, st.degenerate, st.failed, st.faded, st.off, st.reach_max,
                             st.lean / n, st.turn / n, st.turn_want / n, st.waist / n, st.stretch / n, st.stretch_max, st.pelvis_moved, st.pelvis_h / n,
                             st.pelvis_v / n, st.shift_max, st.width_tp / n, st.width_arms / n, st.witness_bad,
                             st.yawed, st.moving, st.yaw_fix / (st.yawed ? st.yawed : 1), st.yaw_fix_max,
                             st.head_lead / (st.yawed ? st.yawed : 1), st.legs, st.legs_clamped, st.steps, st.clip_legs,
                             st.tgt_head, st.tgt_seen, st.tgt_dev / (st.tgt_seen ? st.tgt_seen : 1), st.tgt_dev_max,
                             st.off_x / (st.off_n ? st.off_n : 1), st.off_y / (st.off_n ? st.off_n : 1),
                             st.off_z / (st.off_n ? st.off_n : 1), st.off_n, st.rshift,
                             st.rshift_sum / (st.rshift ? st.rshift : 1), st.rshift_max, st.rshift_skip, st.rshift_yaw);
        st = {};
        jitter_report();
    }
}
#else
inline void pose_report(API::UObject*) {}
#endif

// Twice a second: the pose still leads and the pieces still hang on it.
void pose_keep() {
    auto* pc = s.pose.get();
    if (pc == nullptr) return;
    int relead = 0, rehung = 0, physics = 0;
    API::UObject* witness = nullptr;
    for (int i = 0; i < s.ns; ++i) {
        auto& sh = s.shown[i];
        auto* c = sh.o.get(); if (c == nullptr) continue;
        if (sh.led) {
            if (leader_index(c) != s.pose.index && set_leader(c, pc)) ++relead;
            if (no_bone_physics(c)) ++physics;
            if (witness == nullptr) witness = c;
        }
        if (sh.moved && !piece_at_home(c, pc, sh) && piece_hang(c, pc, sh)) ++rehung;
    }
    relead += s.st_relead; s.st_relead = 0;
    if ((relead > 0 || rehung > 0 || physics > 0) && s.repoints++ < 8)
        API::get()->log_info("%s the game re-pointed the body: %d part(s) led by our pose again, %d piece(s) re-hung, %d out of the "
                             "bone physics update again", kTag, relead, rehung, physics);
    pose_report(witness);
}

// Put back only what is still ours. `give_back_vis`: also hide the third-person parts again (the
// feature was turned off on foot). In a game-owned state the game shows them itself: left alone.
// tpbodylegs: hide (or show again) the legs from the hips down, on the Body and on our pose (the followers take their
// hidden bones from their leader), and the armour pieces on them. On a change only.
void legs_apply(bool hide) {
    auto* body = s.body.get();
    auto* pc = s.pose.get();
    for (int k = 0; k < kNumLegBones; ++k) {
        if (body != nullptr) {
            if (hide) {
                if (bone_hidden(body, kLegBones[k]) == 0) { hide_bone(body, kLegBones[k], true); s.leg_bone_ours[k] = true; }
            } else if (s.leg_bone_ours[k]) { hide_bone(body, kLegBones[k], false); s.leg_bone_ours[k] = false; }
        }
        if (pc != nullptr) hide_bone(pc, kLegBones[k], hide);
    }
    int np = 0;
    for (int i = 0; i < s.ns; ++i) {
        auto& sh = s.shown[i];
        auto* c = sh.o.get(); if (c == nullptr || !sh.leg) continue;
        set_visible(c, !hide); ++np;
    }
    s.legs_hidden = hide;
    API::get()->log_info("%s legs %s (%d piece(s))", kTag, hide ? "hidden from the hips down" : "shown again", np);
}

// tpbodybehindheadcrouch: while crouched the legs you see are the game's first-person ones, which hang on the camera
// pawn's root, not our posed body -- so tpbodybehindhead never reached them, and their cut top (a hip stump) showed
// under the eye. Moved back along the root's own forward (X), as tpbodyaimfwdoffset moves the body; real cm scaled by the
// world scale. On the swap and on a change only, and back to their own place when the body returns.
void crouch_legs_back(double back) {
    if (std::fabs(back - s.crouch_back) < 0.05) return;
    for (int i = 0; i < s.nh; ++i) {
        auto& h = s.hidden[i];
        auto* c = h.o.get(); if (c == nullptr || !h.have_loc) continue;
        if (back == 0.0) {
            double cur[3], l[3] = {h.loc_was[0] - s.crouch_back, h.loc_was[1], h.loc_was[2]};
            if (read_vec(c, L"RelativeLocation", cur) && !near3(cur, l, 0.05)) continue;   // moved since: not ours
            set_rel_loc(c, h.loc_was);
        } else {
            const double l[3] = {h.loc_was[0] - back, h.loc_was[1], h.loc_was[2]};
            set_rel_loc(c, l);
        }
    }
    s.crouch_back = back;
    // The belt and knee plates of the first-person legs hang on the biped Body's sockets, not on the pawn's root, so
    // the Body (invisible, only a driver while swapped) moves back by the same amount and carries them.
    if (auto* b = s.body.get(); b != nullptr && s.have_body_loc) {
        double l[3];
        offset_loc(s.body_loc_base, s.fwd_applied - (float)back, l);
        set_rel_loc(b, l);
    }
}
bool shadow_while_hidden() { return s.sp_mode >= 2 && s.pose.get() != nullptr; }
double crouch_back_wanted() {
    return crouch_now().behind * 0.01 * (double)uevr_cm_per_metre();
}

// apply() names each part it finds, but it may still refuse (no Body, not a Spartan, nothing to show) and it is tried
// again every second, so a refused try would log them all again each time: they are held back until the apply goes
// ahead, and dropped otherwise. Outside apply() a part line is logged at once.
std::vector<std::string> g_part_lines;
bool g_part_hold = false;
void part_log(const char* fmt, ...) {
    char line[1024];
    va_list ap; va_start(ap, fmt); vsnprintf(line, sizeof(line), fmt, ap); va_end(ap);
    if (g_part_hold) { if (g_part_lines.size() < 256) g_part_lines.emplace_back(line); }
    else API::get()->log_info("%s", line);
}
struct PartHold {
    PartHold() { g_part_lines.clear(); g_part_hold = true; }
    ~PartHold() { g_part_hold = false; g_part_lines.clear(); }
    void release() { g_part_hold = false; for (auto& l : g_part_lines) API::get()->log_info("%s", l.c_str()); g_part_lines.clear(); }
};

void shadow_part_add(State& n, API::UObject* c, ShadowKind kind);
// One part made a caster (or the game's shadow body hidden), or put back as it was.
void shadow_part_set(ShadowPart& p, bool want) {
    auto* c = p.o.get(); if (c == nullptr || want == p.ours) return;
    if (p.kind == SP_GAME || p.kind == SP_GAMEGUN) {
        if (want && p.vis_was != 1) return;
        set_visible(c, !want);
    } else if (p.kind == SP_HEAD) {
        if (want) {
            auto* pm = c->get_property_data<API::UObject*>(L"StaticMesh");
            if (!p.have_mid || pm == nullptr || IsBadReadPtr(pm, sizeof(void*)) || *pm == nullptr) return;
            API::UObject* mesh[2] = { *pm, load_asset_by_path("/Engine/BasicShapes/Sphere.Sphere") };
            for (int i = 0; i < 2; ++i) {
                auto* b = holster_marker_spawn_mesh(c->get_outer(), mesh[i], 0.01);
                if (b == nullptr) continue;
                p.head[i].set(b);
                if (p.head[i].empty()) continue;
                // Made visible, hidden a moment later (shadows_keep): one that starts out hidden never casts. Unseen
                // meanwhile: helmet_place keeps it behind the eyes until then.
                set_cast_shadow(b, true);
                set_cast_hidden_shadow(b, true);
                p.head_at[i] = tpbody::D3{};   // not placed yet: the last one's place is not this one's
            }
            p.head_beats = 0;
        } else {
            for (auto& h : p.head) { if (auto* b = h.get()) destroy_component(b); h = TrackedObject{}; }
        }
    } else {
        // The dynamic flag has no setter: the type's and the cast flag's setters below make the renderer read it.
        if (p.dyn_was == 0) c->set_bool_property(L"bCastDynamicShadow", want);
        if (p.cast_was == 0) set_cast_shadow(c, want);
        if (p.fp_was == 1) set_fp_type(c, want ? 0 : 1);
    }
    p.ours = want;
}

void gun_standins_home(const char* why);
// mode: tpbodyshadow, or -1 to put every part back as it was (the stand-down).
void shadows_apply(int mode) {
    if (mode == s.sp_mode) return;
    if (mode < 0 || mode >= 2) gun_standins_home(mode < 0 ? "the body stands down" : "tpbodyshadow=2 hides it");
    int n = 0;
    for (int i = 0; i < s.nsp; ++i) {
        shadow_part_set(s.sp[i], mode >= 2);
        n += s.sp[i].ours ? 1 : 0;
    }
    API::get()->log_info("%s shadows: mode %d -- %d of %d part(s) changed (arms, gun, helmet, the game's shadow body)",
                         kTag, mode, n, s.nsp);
    // Out of 2 the gun is looked at as if just taken out: a stand-in still on it gets the game's setup run again.
    if (s.sp_mode >= 2 && mode >= 0) s.sp_gun_beats = 0;
    s.sp_mode = mode;
}

void gun_shadows_find(API::UObject* gun);
void standin_home(ShadowPart& p);
void gun_standins_keep(API::UObject* gun);
// The gun in the arms changes: the old one's parts go back as they were, the new one's are taken. Compared twice a
// second. The game may also set a part back (an equip): looked at on the same beat, written on a difference only.
void shadows_keep() {
    if (s.sp_mode < 0) return;
    auto* gun = fp_weapon_actor();
    const bool swapped = gun != s.sp_gun;
    if (swapped) {
        int n = 0;
        for (int i = 0; i < s.nsp; ++i) {
            if (s.sp[i].kind == SP_GUN || s.sp[i].kind == SP_GAMEGUN) { standin_home(s.sp[i]); shadow_part_set(s.sp[i], false); continue; }
            if (n != i) s.sp[n] = s.sp[i];
            ++n;
        }
        s.nsp = n; s.sp_gun = gun; s.sp_gun_beats = 0;
        s.sp_gun_class = gun != nullptr ? class_name_of(gun) : std::wstring{};
    }
    // The game moves the gun's shadow stand-in a moment after the equip: looked for until it has settled. Before the gun's
    // own parts, so a gun with many of them cannot fill the list first.
    if (gun != nullptr && (s.sp_gun_beats < 10 || s.sp_gun_beats % 10 == 0)) gun_shadows_find(gun);
    ++s.sp_gun_beats;
    if (swapped) {
        auto* pr = gun != nullptr ? gun->get_property_data<API::UObject*>(L"RootComponent") : nullptr;
        if (pr != nullptr && !IsBadReadPtr(pr, sizeof(void*)) && *pr != nullptr) {
            API::UObject* gt[64]; const int ng = tree(*pr, gt, 64);
            for (int i = 0; i < ng; ++i)
                if (owned_by(gt[i], gun) && fp_type(gt[i]) == 1 && obj_bool(gt[i], L"CastShadow") >= 0) {
                    const int at = s.nsp;
                    shadow_part_add(s, gt[i], SP_GUN);
                    if (s.nsp > at) shadow_part_set(s.sp[at], s.sp_mode >= 2);
                }
        }
    }
    for (int i = 0; i < s.nsp; ++i) {
        auto& p = s.sp[i];
        auto* c = p.o.get(); if (c == nullptr) continue;
        if (s.sp_mode >= 2 && p.kind == SP_GAMEGUN && !p.ours && obj_bool(c, L"bVisible") == 1) { p.vis_was = 1; shadow_part_set(p, true); }
        if (!p.ours) continue;
        if (p.kind == SP_GAME || p.kind == SP_GAMEGUN) { if (obj_bool(c, L"bVisible") == 1) set_visible(c, false); }
        // A part added at runtime can stay at the map's origin: looked at on a later tick than it was placed.
        else if (p.kind == SP_HEAD) {
            ++p.head_beats;
            for (int h = 0; h < 2; ++h) {
                D3 at{};
                auto* b = p.head[h].get(); if (b == nullptr) continue;
                if (p.head_beats == kHeadDrawnBeats) set_visible(b, false);
                if (comp_loc(b, &at) && tpbody::len3(at - p.head_at[h]) > 300.0) {
                    API::get()->log_info("%s shadow %s is at (%.0f %.0f %.0f), not where it was put: removed", kTag,
                                         h == 0 ? "helmet" : "neck", at.x, at.y, at.z);
                    destroy_component(b); p.head[h] = TrackedObject{};
                }
            }
        }
        else if (p.kind != SP_HEAD && p.fp_was == 1 && fp_type(c) == 1) {
            c->set_bool_property(L"bCastDynamicShadow", true);
            set_fp_type(c, 0);
        }
    }
    if (s.sp_mode < 2 && gun != nullptr) gun_standins_keep(gun);
}

// THE GUN IN THE SHADOW'S HANDS (tpbodyshadow 0 and 1). Each first-person gun brings its shadow stand-ins with it
// (BPC_FP_Shadow*Mesh_C). When the gun's meshes are in, the game's SetUpFirstPersonShadowMeshes takes them off the gun and
// hangs them on the pawn's first-person legs mesh, at the hand socket primary_weapon, with a grip offset worked out from
// where they sat on the gun. That mesh is posed as the shadow body is, so the gun sits in the shadow's hands. The body
// feature scales it to 0.001 (Hidden), and a child takes its parent's scale and its socket's place: no gun in the shadow.
// So a stand-in is carried: hung on the game's shadow body instead, same socket, same grip. It goes home to the legs mesh
// before its gun or the body goes away, and for tpbodyshadow=2, which hides it.
//   - THE GRIP is the first one the game wrote, kept per stand-in. When the game sets one up again while it is carried, it
//     works the offset out from where the stand-in is by then (in the shadow's hands, not on the gun): wrong, never used.
//   - A stand-in still on the gun: the game's setup runs once, and does nothing when the legs mesh is not there yet. It is
//     asked to run again.
//   - A gun with a main stand-in and children on it (the energy sword's blade): only the main one is carried.
// By object, and by gun and mesh for a recycled slot. seen: it was visible once, so a hidden one was hidden by a zoom.
struct StandinGrip { TrackedObject o, home; std::wstring gun, mesh, socket; double rel[9] = {}; bool seen = false; };
StandinGrip g_grips[32]; int g_grips_next = 0;
constexpr double kGripReach = 80.0;      // UE cm: further than this from the hand's socket, it is not in the hand
constexpr int kCarryLooks[] = {1, 20};   // the looks it is checked at (2 a second), never the tick it was hung

// Every part of an actor in its two reflected component lists: its blueprint's, and those the game added at runtime.
template <typename F> int each_part(API::UObject* actor, F&& fn) {
    int n = 0;
    for (const wchar_t* prop : {L"InstanceComponents", L"BlueprintCreatedComponents"}) {
        auto* list = actor->get_property_data<RawObjArray>(prop);
        if (list == nullptr || IsBadReadPtr(list, sizeof(RawObjArray)) || list->num <= 0 || list->num > 512 || list->data == nullptr
            || IsBadReadPtr(list->data, sizeof(void*) * (size_t)list->num)) continue;
        for (int i = 0; i < list->num; ++i) if (auto* c = list->data[i]; c != nullptr && uobject_slot_valid(c)) { fn(c); ++n; }
    }
    return n;
}
bool is_standin(API::UObject* c) { return class_name_of(c).find(L"_FP_Shadow") != std::wstring::npos; }
bool has_socket(API::UObject* c, const std::wstring& name) {
    Call k(c, L"DoesSocketExist"); k.set_name(L"InSocketName", name.c_str());
    return k.run(c) && k.get_bool(L"ReturnValue");
}
// Still hung somewhere. The engine takes a part that is destroyed alone off its parent; one that goes with its whole actor
// can keep it until it is collected.
bool live_part(API::UObject* c) { return c != nullptr && attach_parent(c) != nullptr; }
std::wstring standin_mesh(API::UObject* c) {
    auto* pm = c->get_property_data<API::UObject*>(L"SkinnedAsset");
    return pm != nullptr && !IsBadReadPtr(pm, sizeof(void*)) && *pm != nullptr ? fname_of(*pm) : static_mesh_name(c);
}
StandinGrip* grip_of(API::UObject* c) {
    const std::wstring mesh = standin_mesh(c);
    for (auto& g : g_grips) if (g.o.get() == c && g.gun == s.sp_gun_class && g.mesh == mesh) return &g;
    return nullptr;
}

// The mesh the game hangs the stand-ins on, asked the way its own setup asks.
API::UObject* game_legs(API::UObject* pawn) {
    auto* ps = pawn != nullptr ? pawn->get_property_data<API::UObject*>(L"LegsMeshSynchronizationComponent") : nullptr;
    if (ps == nullptr || IsBadReadPtr(ps, sizeof(void*)) || *ps == nullptr || !uobject_slot_valid(*ps)) return nullptr;
    Call k(*ps, L"GetSkeletalMeshComponent");
    auto* legs = k.run(*ps) ? k.get_obj(L"ReturnValue") : nullptr;
    return legs != nullptr && uobject_slot_valid(legs) && live_part(legs) ? legs : nullptr;
}

// The stand-in's grip: as kept, else as the game has it now, on the legs mesh. False = not known (yet).
bool standin_grip(ShadowPart& p, API::UObject* c, API::UObject* par) {
    if (p.have_grip) return true;
    StandinGrip* g = grip_of(c);
    if (g == nullptr) {
        bool on_legs = par == game_legs(s.pawn.get());
        for (int i = 0; i < s.nh && !on_legs; ++i) on_legs = s.hidden[i].o.get() == par;
        const std::wstring socket = socket_name(c);
        double r[9]; bool ok = on_legs && !no_socket(socket);
        for (int k = 0; k < 3; ++k) ok = ok && read_vec(c, kRelProps[k], r + 3 * k);
        if (!ok) return false;
        g = &g_grips[g_grips_next]; g_grips_next = (g_grips_next + 1) % 32;
        *g = StandinGrip{}; g->o.set(c); g->home.set(par); g->gun = s.sp_gun_class; g->mesh = standin_mesh(c); g->socket = socket;
        for (int k = 0; k < 9; ++k) g->rel[k] = r[k];
    }
    p.home = g->home; p.socket = g->socket; p.have_grip = true;
    g->seen = p.seen = p.seen || g->seen;
    for (int k = 0; k < 9; ++k) p.grip[k] = g->rel[k];
    return true;
}

bool standin_hang(API::UObject* c, API::UObject* parent, const ShadowPart& p) {
    if (leader_index(c) >= 0) no_bone_physics(c);   // a skeletal one that follows another's pose, about to be moved
    if (attach_parent(c) != parent && !attach_to(c, parent, p.socket, kKeepRelative)) return false;
    set_rel_loc_rot(c, p.grip, p.grip + 3);
    set_scale(c, p.grip + 6);
    return true;
}

// Back on the legs mesh, as the game had it: written only when it is not. Left alone when it went with its gun, or is back
// on it.
void standin_home(ShadowPart& p) {
    if (!p.carried) return;
    p.carried = false; p.carry_beats = 0;
    auto* c = p.o.get();
    auto* par = c != nullptr ? attach_parent(c) : nullptr;
    if (par == nullptr || owned_by(par, s.sp_gun)) return;
    auto* legs = p.home.get();
    if (!live_part(legs)) legs = game_legs(s.pawn.get());   // rebuilt since
    if (legs == nullptr) return;                            // none to go to: it stays on the shadow body
    double r[9]; bool same = par == legs;
    for (int k = 0; k < 3; ++k) same = same && read_vec(c, kRelProps[k], r + 3 * k) && near3(r + 3 * k, p.grip + 3 * k, 0.01);
    if (!same) standin_hang(c, legs, p);
}

// Which state the gun's shadow is in: carried, home or none. One line, on a change.
void gun_shadow_say(const char* state, const char* why, const char* detail = "") {
    static std::string told;
    const std::string now = std::string(state) + narrow(s.sp_gun_class) + why;
    if (now == told) return;
    told = now;
    API::get()->log_info("%s gun shadow: %s -- %ls: %s%s", kTag, state, s.sp_gun_class.c_str(), why, detail);
}

void gun_standins_home(const char* why) {
    bool any = false;
    for (int i = 0; i < s.nsp; ++i) if (s.sp[i].kind == SP_GAMEGUN) { standin_home(s.sp[i]); any = true; }
    if (any) gun_shadow_say("home", why);
}

// The game's shadow body, or the biped's Body that poses it when the shadow body lacks the socket.
API::UObject* standin_parent(const std::wstring& socket) {
    for (int i = 0; i < s.nsp; ++i)
        if (auto* b = s.sp[i].kind == SP_GAME ? s.sp[i].o.get() : nullptr; live_part(b) && has_socket(b, socket)) return b;
    auto* body = s.body.get();
    return live_part(body) && has_socket(body, socket) ? body : nullptr;
}

// The game's own setup, run again for a gun whose stand-ins it left on the gun. It changes nothing without a legs mesh.
bool game_setup_again(API::UObject* gun) {
    auto* pawn = s.pawn.get();
    auto* own = gun->get_property_data<API::UObject*>(L"Owner");
    if (pawn == nullptr || own == nullptr || IsBadReadPtr(own, sizeof(void*)) || *own != pawn || game_legs(pawn) == nullptr) return false;
    auto* cls = gun->get_class();
    auto* fn = cls != nullptr ? cls->find_function(L"SetUpFirstPersonShadowMeshes") : nullptr;
    auto* target = fn != nullptr ? fn->find_property(L"Target") : nullptr;
    // Its size counts its many locals too, past Call's buffer. The engine reads only the one argument from ours.
    alignas(16) static uint8_t params[16384];
    std::memset(params, 0, sizeof(params));
    if (target == nullptr || fn->get_properties_size() > (int32_t)sizeof(params) || target->get_offset() != 0) return false;
    std::memcpy(params, &pawn, sizeof(void*));
    gun->process_event(fn, params);
    return true;
}

// Twice a second with 0 and 1: every stand-in of the gun in the arms, on the shadow body. Written on a difference only.
void gun_standins_keep(API::UObject* gun) {
    // Without our posed copy the Body's arms stay hidden, the shadow's with them: no hands to put it in. A checkpoint takes
    // the copy for a moment, so that is waited out.
    const bool arms = s.bones_shown || s.crouch_swapped;
    s.sp_no_arms = arms ? 0 : s.sp_no_arms + 1;
    bool body_seen = false, any_carried = false, on_gun = false;
    for (int i = 0; i < s.nsp; ++i) {
        auto& p = s.sp[i];
        auto* c = p.o.get(); if (c == nullptr) continue;
        if (p.kind == SP_GAME) body_seen = body_seen || obj_bool(c, L"bVisible") == 1;
        if (p.kind != SP_GAMEGUN) continue;
        any_carried = any_carried || p.carried;
        auto* par = attach_parent(c);
        on_gun = on_gun || (par != nullptr && owned_by(par, gun) && !is_standin(par));
    }
    // The game's own setup comes first: asked only after a second, and never while one is carried (its grip would be wrong).
    static int asked = 0;
    if (s.sp_gun_beats <= 1) asked = 0;
    if (on_gun && !any_carried && s.sp_gun_beats >= 3 && s.sp_gun_beats <= 9 && s.sp_gun_beats % 3 == 0 && game_setup_again(gun)) ++asked;

    int found = 0, checked = 0;   // checked: in the shadow's hands, seen there on a later tick
    const char* why = nullptr;
    char detail[256] = "";
    for (int i = 0; i < s.nsp; ++i) {
        auto& p = s.sp[i];
        auto* c = p.kind == SP_GAMEGUN ? p.o.get() : nullptr; if (c == nullptr) continue;
        auto* par = attach_parent(c); if (par == nullptr) continue;
        ++found;
        // A zoom hides the gun with everything under it. The shadow keeps its gun for as long as it shows itself.
        const int vis = obj_bool(c, L"bVisible");
        if (vis == 1) {
            if (!p.seen && p.have_grip) if (auto* g = grip_of(c)) g->seen = true;
            p.seen = true;
        } else if (vis == 0 && p.seen && body_seen) set_visible(c, true);

        if (owned_by(par, gun)) {
            p.carried = false; p.carry_beats = 0;
            if (is_standin(par)) ++checked;   // it rides on the gun's main stand-in
            else why = "still on the gun, so it follows the gun in your hand: the game has not hung it on the body";
            continue;
        }
        if (p.refused) { why = "it was not in the shadow's hand when hung there (logged above)"; continue; }
        if (!arms && s.sp_no_arms < 3) continue;
        if (!arms) { standin_home(p); why = "the shadow has no arms to hold it (no chest pose)"; continue; }
        if (!standin_grip(p, c, par)) { why = "it is not on the legs mesh, and its grip is not known"; continue; }
        if (auto* on = p.on.get(); p.carried && par == on && live_part(on)) {
            ++p.carry_beats;
            bool look = false;
            for (const int b : kCarryLooks) look = look || p.carry_beats == b;
            if (look) {
                // A part re-hung at runtime can end at the map's origin, and a hidden or scaled parent shrinks it.
                D3 at{}, hand{}, sc{};
                Call k(c, L"K2_GetComponentScale");
                const bool read = comp_loc(c, &at) && socket_loc(on, p.socket.c_str(), &hand) && vec_ret(c, k, &sc);
                const double off = read ? tpbody::len3(at - hand) : -1.0;
                if (!read || off > kGripReach || sc.x < 0.8 || sc.x > 1.25) {
                    API::get()->log_info("%s gun shadow: %ls on %ls is wrong: world scale %.4f, %.0f cm from socket %ls, at (%.0f %.0f %.0f)%s "
                                         "-- put home, left there until the gun is taken out again", kTag, class_name_of(c).c_str(),
                                         fname_of(on).c_str(), sc.x, off, p.socket.c_str(), at.x, at.y, at.z, read ? "" : " (not read)");
                    standin_home(p); p.refused = true;
                    why = "it was not in the shadow's hand when hung there (logged above)";
                    continue;
                }
                std::snprintf(detail, sizeof(detail), " (%s, socket %s, world scale %.3f, %.0f cm from it, visible %d, casts %d)", narrow(fname_of(on)).c_str(),
                              narrow(p.socket).c_str(), sc.x, off, obj_bool(c, L"bVisible"), obj_bool(c, L"CastShadow"));
            }
            ++checked;
            continue;
        }
        // Not on ours: just found, set up again by the game, or its parent was rebuilt.
        auto* to = standin_parent(p.socket);
        if (to == nullptr) { standin_home(p); why = "neither the shadow body nor the Body has its socket"; continue; }
        p.carried = true; p.carry_beats = 0;   // before the attach: standin_home undoes a half-made one
        p.on.set(to);
        if (!standin_hang(c, to, p)) { standin_home(p); p.refused = true; why = "the engine refused to hang it on the shadow body"; continue; }
    }
    if (found == 0) { if (s.sp_gun_beats >= 3) gun_shadow_say("none", "the game made no stand-in for this gun, so the shadow holds none"); return; }
    if (why != nullptr) { if (s.sp_gun_beats >= 10 || !on_gun) gun_shadow_say("home", why, !on_gun ? "" : asked > 0 ? " (its setup was run again)" : " (its setup could not be run again)"); return; }
    if (checked == found) gun_shadow_say("carried", "in the shadow's hands", detail);
}

// The head's casters on the rendered head: the helmet standing as it is worn (that mesh stands with X to the head's
// left, Y down and Z forward), and the neck from it to the shown chest's own neck joint, so a lean or a turn of the head
// leaves no gap over the collar. Where they go is from the eye: the eyes look out of the front.
// THE TWO CLOCKS: both stand in the world, while the Body rides the biped. Placed on the tick they were where the last
// frame's head was, one frame's walk off the body (about 7 cm at walking speed). So the first view drawn after each tick
// places them, from that view's eye and after the body's own carry (render_shift).
void helmet_place() {
    if (s.sp_mode < 2 || !g_head.have_rot || !g_head.have[0] || !xf_layout_ok()) return;
    for (int i = 0; i < s.nsp; ++i) {
        auto& p = s.sp[i];
        if (p.kind != SP_HEAD || !p.ours) continue;
        const Quat q = rotator_to_quat((float)g_head.pitch, (float)g_head.yaw, (float)g_head.roll);
        auto ax = [&](float x, float y, float z) { const Vec3 v = quat_rotate(q, Vec3{x, y, z}); return D3{v.x, v.y, v.z}; };
        const D3 fwd = ax(1, 0, 0), left = ax(0, -1, 0), down = ax(0, 0, -1);
        // Between the eyes, from this view's eye alone: the other one may still be the last frame's.
        const D3 eye = g_head.e[g_head.last] + left * (g_head.last == 0 ? -g_head.half_ipd : g_head.half_ipd);   // right of eye 0
        const bool unseen = p.head_beats >= kHeadDrawnBeats;
        const D3 mid = eye + fwd * -((double)g_cfg.tp_body_helmet_back + (unseen ? 0.0 : kHeadOutOfView)) + down * (double)g_cfg.tp_body_helmet_down;
        for (int h = 0; h < 2; ++h) {
            auto* c = p.head[h].get(); if (c == nullptr) continue;
            BoneXf b;
            if (h == 0) {
                b.rot = tpbody::q_from_axes(left, down, fwd);
                b.loc = mid + left * -p.mid[0] + down * -p.mid[1] + fwd * -p.mid[2];
                b.scale = D3{1.0, 1.0, 1.0};
            } else {
                // Not to the collar while they are still drawn: it would reach from behind you into view.
                BoneXf nk;
                auto* pc = unseen ? s.pose.get() : nullptr;
                const D3 collar = pc != nullptr && bone_get(pc, L"Neck_M", &nk) ? nk.loc : mid + down * 25.0;
                const tpbody::NeckSpan n = tpbody::neck_span(mid, collar, left, down, kNeckOverTop, kNeckOverCollar, kNeckMax);
                b.rot = tpbody::q_from_axes(n.x, n.y, n.z);
                b.loc = n.mid;
                b.scale = D3{kNeckWide / 50.0, n.half / 50.0, kNeckDeep / 50.0};   // the sphere's radius is 50
            }
#if HALO_VR_DEV
            b.loc = b.loc + fwd * (double)g_helm_fwd + D3{0, 0, (double)g_helm_up};
#endif
            Call k(c, L"K2_SetWorldTransform");
            auto* tp = k.prop(L"NewTransform", (size_t)g_xf.size);
            if (tp == nullptr) return;
            xf_write(k.p + tp->get_offset(), b);
            k.run(c);
            p.head_at[h] = b.loc;
        }
    }
}

void restore(const char* why, bool give_back_vis) {
    if (!s.applied) return;
    shadows_apply(-1);
    rshift_undo();   // the render-time carry off first
    pose_remove(why);
    int nb = 0, nl = 0, nv = 0, nsh = 0;
    auto* body = s.body.get();
    if (body != nullptr) {
        for (int b = 0; b < kNumBones; ++b)
            if (s.bone_ours[b]) { hide_bone(body, kHideBones[b], false); ++nb; }
        for (int k = 0; k < kNumLegBones; ++k)
            if (s.leg_bone_ours[k]) { hide_bone(body, kLegBones[k], false); ++nb; }
    }
    crouch_legs_back(0.0);
    for (int i = 0; i < s.nh; ++i) {
        auto* c = s.hidden[i].o.get(); if (c == nullptr) continue;
        double cur[3];
        const double ours[3] = {kHiddenScale, kHiddenScale, kHiddenScale};
        if (read_vec(c, L"RelativeScale3D", cur) && !near3(cur, ours, 1e-4)) continue;   // changed since: not ours
        set_scale(c, s.hidden[i].scale_was); ++nl;
    }
    if (s.fwd_applied != 0.0f) {
        double cur[3], l[3];
        if (body != nullptr && s.have_body_loc && read_vec(body, L"RelativeLocation", cur)) {
            offset_loc(s.body_loc_base, s.fwd_applied, l);
            if (near3(cur, l, 0.05)) set_rel_loc(body, s.body_loc_base);
        }
        for (int i = 0; i < s.ns; ++i) {
            auto& sh = s.shown[i];
            auto* c = sh.o.get(); if (c == nullptr || !sh.on_root || !sh.have_loc) continue;
            offset_loc(sh.loc_base, s.fwd_applied, l);
            if (read_vec(c, L"RelativeLocation", cur) && near3(cur, l, 0.05)) set_rel_loc(c, sh.loc_base);
        }
    }
    for (int i = 0; i < s.ns; ++i) {
        auto& sh = s.shown[i];
        auto* c = sh.o.get(); if (c == nullptr) continue;
        if (sh.shadow_ours && sh.shadow_was >= 0) { set_cast_shadow(c, sh.shadow_was != 0); ++nsh; }
        if (sh.hcast_ours) set_cast_hidden_shadow(c, false);
        // On foot the game hides every one of these. One that was visible when we applied had been left so by our own
        // stand-down, so what was read then does not count.
        if (give_back_vis && obj_bool(c, L"bVisible") == 1) { set_visible(c, false); ++nv; }
        if (!give_back_vis && ((s.legs_hidden && sh.leg) || s.crouch_swapped))   // ours to give back
            if (sh.vis_was == 1 && obj_bool(c, L"bVisible") == 0) set_visible(c, true);
    }
    API::get()->log_info("%s stood down (%s): %d bone(s) unhidden, %d first-person part(s) restored, %d shadow(s), "
                         "%d part(s) hidden again%s", kTag, why, nb, nl, nsh, nv,
                         give_back_vis ? "" : " -- the third-person parts' visibility is the game's now");
    s = State{};
}

bool crouch_low();
void crouch_swap(bool swap);
void crouch_hidden_casts(bool want);

bool piece_wanted(const std::wstring& mesh, const std::wstring& socket) {
    const std::wstring lm = lower(mesh), ls = lower(socket);
    for (const wchar_t* k : kSkipPieces)
        if (lm.find(k) != std::wstring::npos || ls.find(k) != std::wstring::npos) return false;
    return true;
}

void shadow_part_add(State& n, API::UObject* c, ShadowKind kind) {
    if (n.nsp >= kMaxShadowParts) {
        static bool told = false;
        if (!told) { told = true; API::get()->log_info("%s shadow parts: more than %d, the rest keep the game's shadow", kTag, kMaxShadowParts); }
        return;
    }
    auto& p = n.sp[n.nsp]; p = ShadowPart{}; p.o.set(c);
    if (p.o.empty()) return;
    p.kind = kind;
    p.cast_was = obj_bool(c, L"CastShadow");
    p.hidden_was = obj_bool(c, L"bCastHiddenShadow");
    p.dyn_was = obj_bool(c, L"bCastDynamicShadow");
    p.vis_was = obj_bool(c, L"bVisible");
    p.fp_was = fp_type(c);
    if (kind == SP_HEAD) {
        auto* pm = c->get_property_data<API::UObject*>(L"StaticMesh");
        auto* bounds = pm != nullptr && !IsBadReadPtr(pm, sizeof(void*)) && *pm != nullptr
                     ? (*pm)->get_property_data<double>(L"ExtendedBounds") : nullptr;                     // middle, then half size
        if (bounds != nullptr && !IsBadReadPtr(bounds, sizeof(double) * 6)) {
            p.have_mid = true;
            for (int i = 0; i < 3; ++i) {
                p.mid[i] = bounds[i];
                p.have_mid = p.have_mid && std::fabs(bounds[i]) < 50.0 && bounds[3 + i] > 5.0 && bounds[3 + i] < 50.0;
            }
        }
    }
    part_log("%s shadow part %-30ls %s: cast %d dynamic %d hidden-cast %d visible %d first-person type %d", kTag,
                         class_name_of(c).c_str(), shadow_kind_name(kind),
                         p.cast_was, p.dyn_was, p.hidden_was, p.vis_was, p.fp_was);
    if (kind == SP_HEAD)
        part_log("%s shadow head: helmet %ls, middle (%.1f %.1f %.1f)%s", kTag, static_mesh_name(c).c_str(), p.mid[0], p.mid[1],
                             p.mid[2], p.have_mid ? "" : " -- not readable: no head shadow");
    ++n.nsp;
}

// The gun's shadow stand-ins, wherever the game or we hung them: from the gun's own component lists. Only if those have
// none, by place: under the gun, under the first-person legs layer, under the game's shadow body.
void gun_shadows_find(API::UObject* gun) {
    int found = 0;
    auto take = [&](API::UObject* c) {
        if (c == nullptr || !uobject_slot_valid(c) || !is_standin(c) || !owned_by(c, gun)) return;
        ++found;
        for (int i = 0; i < s.nsp; ++i) if (s.sp[i].o.get() == c) return;
        const int at = s.nsp;
        shadow_part_add(s, c, SP_GAMEGUN);
        if (s.nsp > at) shadow_part_set(s.sp[at], s.sp_mode >= 2);
    };
    each_part(gun, take);
    if (found > 0) return;
    API::UObject* t[128];
    auto under = [&](API::UObject* root) { for (int i = 0, n = tree(root, t, 128); i < n; ++i) take(t[i]); };
    auto* pr = gun->get_property_data<API::UObject*>(L"RootComponent");
    if (pr != nullptr && !IsBadReadPtr(pr, sizeof(void*)) && *pr != nullptr) under(*pr);
    for (int i = 0; i < s.nh; ++i) if (auto* l = s.hidden[i].o.get()) under(l);
    for (int k = 0, had = s.nsp; k < had; ++k) if (auto* b = s.sp[k].kind == SP_GAME ? s.sp[k].o.get() : nullptr) under(b);
}

// The scale a first-person part goes back to. One still scaled away by us (a stand-down that missed it) is full size.
void read_shown_scale(API::UObject* c, double out[3]) {
    const double ours[3] = {kHiddenScale, kHiddenScale, kHiddenScale};
    if (!read_vec(c, L"RelativeScale3D", out) || near3(out, ours, 1e-4)) out[0] = out[1] = out[2] = 1.0;
}

// Find the parts and change them. False = not this tick (logged once per few tries).
bool apply() {
    State n{};
    PartHold held;
    auto* pawn = API::get()->get_local_pawn(0);
    if (pawn == nullptr) return false;
    auto* pr = pawn->get_property_data<API::UObject*>(L"RootComponent");
    if (pr == nullptr || IsBadReadPtr(pr, sizeof(void*)) || *pr == nullptr) return false;

    // THE PAWN: its first-person legs layer, and through it the Body that poses both bodies.
    API::UObject* pt[256]; const int npt = tree(*pr, pt, 256);
    int32_t body_idx = -1;
    for (int i = 0; i < npt; ++i) {
        const std::wstring cn = class_name_of(pt[i]);
        // The legs layer hangs on the pawn's root; the root test keeps anything hung lower (the camera's
        // arms, the weapon) out of it.
        if ((cn == L"BPC_PAWN_SkeletalMesh_C" || cn == L"BPC_TranslucentSkeletalMesh_C") && attach_parent(pt[i]) == *pr) {
            if (n.nh < kMaxParts) {
                auto& h = n.hidden[n.nh]; h.o.set(pt[i]);
                if (!h.o.empty()) {
                    read_shown_scale(pt[i], h.scale_was);
                    h.have_loc = read_vec(pt[i], L"RelativeLocation", h.loc_was);
                    ++n.nh;
                }
            }
            if (body_idx < 0 && cn == L"BPC_PAWN_SkeletalMesh_C") { body_idx = leader_index(pt[i]); n.legs.set(pt[i]); g_fast.find(pt[i]); }
        }
        // tpbodyshadow=2 stops the game's own shadow body.
        if (cn == L"BPC_FP_ShadowSkeletalMesh_C" && owned_by(pt[i], pawn)) shadow_part_add(n, pt[i], SP_GAME);
    }
    // ...and has the first-person arms and their armour cast. They are not under the pawn's root, so they come from the
    // rig component. owned_by keeps the parts of a weapon actor hung on the arms out.
    if (auto* arms = rig_tracked_component(); arms != nullptr) {
        API::UObject* at[128]; const int nat = tree(arms, at, 128);
        for (int i = 0; i < nat; ++i) {
            const std::wstring cn = class_name_of(at[i]);
            if ((cn == L"BPC_FP_SkeletalMesh_C" || cn == L"BPC_FP_StaticMesh_C") && owned_by(at[i], pawn))
                shadow_part_add(n, at[i], SP_ARM);
        }
    }
    auto* arr = API::get()->get_uobject_array();
    API::UObject* body = (arr != nullptr && body_idx >= 0 && body_idx < arr->get_object_count()) ? arr->get_object(body_idx) : nullptr;
    if (body == nullptr || class_name_of(body) != L"SkeletalMeshComponent" || fname_of(body) != L"Body") {
        if ((s.tries++ % 10) == 0)
            API::get()->log_info("%s no biped Body found from the pawn's legs layer (%d legs part(s), leader slot %d, %ls) -- "
                                 "not applied", kTag, n.nh, (int)body_idx, body != nullptr ? body->get_full_name().c_str() : L"none");
        return false;
    }
    auto* actor = body->get_outer();
    if (actor == nullptr || class_name_of(actor).find(L"SpartansBipedActor") == std::wstring::npos) {
        if ((s.tries++ % 10) == 0)
            API::get()->log_info("%s the Body's owner is not a Spartan biped (%ls) -- not applied", kTag,
                                 actor != nullptr ? class_name_of(actor).c_str() : L"none");
        return false;
    }
    auto* broot = attach_parent(body);
    if (broot == nullptr) return false;

    // THE BIPED: what to show, and the pawn's armour pieces hung on its Body (also the legs layer).
    API::UObject* bt[256]; const int nbt = tree(broot, bt, 256);
    for (int i = 0; i < nbt; ++i) {
        auto* c = bt[i];
        if (c == body || c == broot) continue;
        const std::wstring cn = class_name_of(c);
        auto* par = attach_parent(c);
        if (cn == L"BPC_PAWN_StaticMesh_C") {
            if (n.nh < kMaxParts) { auto& h = n.hidden[n.nh]; h.o.set(c); if (!h.o.empty()) { read_shown_scale(c, h.scale_was); ++n.nh; } }
            continue;
        }
        bool show = false, on_root = false;
        if (par == broot && (cn == L"BPC_SkeletalMesh_C"
                             || (cn == L"SkeletalMeshComponent" && leader_index(c) == body_idx))) {
            show = true; on_root = true;
        } else if (par == broot && cn.find(L"Translucent") != std::wstring::npos) {
            // tpbodyshell: the body's own shield shell, which the game drives for the overshield (and, we expect,
            // active camo) just as it drives the first-person legs' shell we scale away. Hidden by the same bones.
            show = g_cfg.tp_body_shell != 0; on_root = true;
            part_log("%s shell %-30ls %ls leader %s, %s", kTag, cn.c_str(), fname_of(c).c_str(),
                                 leader_index(c) == body_idx ? "the Body" : "other", show ? "shown" : "left hidden (tpbodyshell=0)");
        } else if (par == broot) {
            part_log("%s root part %-30ls %ls left as it is", kTag, cn.c_str(), fname_of(c).c_str());
        } else if (par == body && cn == L"BPC_StaticMesh_C") {
            const std::wstring m = static_mesh_name(c);
            const bool mine = owned_by(c, actor);
            std::wstring sk; double rel[9]; const char* from = " (no home known: not shown)";
            const bool home = mine && piece_home(c, body, m, &sk, rel, &from);
            show = home && piece_wanted(m, sk);
            if (show && n.ns < kMaxParts) { n.shown[n.ns] = Shown{}; n.shown[n.ns].socket = sk; for (int k = 0; k < 9; ++k) n.shown[n.ns].rel[k] = rel[k]; }
            // The helmet stays invisible, but casts your head's shadow under tpbodyshadow=2.
            if (mine && lower(m).find(L"helmet") != std::wstring::npos) shadow_part_add(n, c, SP_HEAD);
            part_log("%s   piece %-40ls socket %-20ls%s %s", kTag, m.c_str(), sk.c_str(), mine ? from : "",
                                 show ? "shown" : (mine ? "skipped (head, arm or weapon)" : "skipped (not the biped's)"));
        }
        if (!show || n.ns >= kMaxParts) continue;
        auto& sh = n.shown[n.ns];
        sh.o.set(c); if (sh.o.empty()) continue;
        sh.led_by_body = on_root && leader_index(c) == body_idx;
        if (!on_root) {
            sh.piece = true;
            const std::wstring ls = lower(sh.socket);
            for (const wchar_t* k : kLegSockets) if (ls.find(k) != std::wstring::npos) { sh.leg = true; break; }
        }
        sh.shell = cn.find(L"Translucent") != std::wstring::npos;
        sh.vis_was = obj_bool(c, L"bVisible");
        sh.shadow_was = obj_bool(c, L"CastShadow");
        sh.on_root = on_root;
        sh.have_loc = on_root && read_vec(c, L"RelativeLocation", sh.loc_base);
        ++n.ns;
    }
    if (n.ns == 0) {
        if ((s.tries++ % 10) == 0) API::get()->log_info("%s found the biped but nothing to show -- not applied", kTag);
        return false;
    }

    // APPLY. Bones first: the parts appear already headless and armless.
    held.release();
    n.pawn.set(pawn); n.body.set_at(body, body_idx);
    for (int b = 0; b < kNumBones; ++b) {
        const int was = bone_hidden(body, kHideBones[b]);
        if (was == 1) continue;                       // the game's own hide: left as it is
        hide_bone(body, kHideBones[b], true);
        const int now = bone_hidden(body, kHideBones[b]);
        n.bone_ours[b] = true;
        API::get()->log_info("%s bone %ls on the Body: hidden=%d (before %d)%s", kTag, kHideBones[b], now, was,
                             now == 0 ? " -- NOT TAKEN: the skeleton may not have this bone" : "");
    }
    {   // before anything below moves one
        int np = 0, nf = 0;
        for (int i = 0; i < n.ns; ++i) if (auto* c = n.shown[i].o.get(); c != nullptr && n.shown[i].led_by_body) { ++nf; no_bone_physics(c); np += skips_bone_physics(c) ? 1 : 0; }
        for (int i = 0; i < n.nh; ++i) if (auto* c = n.hidden[i].o.get(); c != nullptr && leader_index(c) == body_idx) { ++nf; no_bone_physics(c); np += skips_bone_physics(c) ? 1 : 0; }
        for (int i = 0; i < n.nsp; ++i) if (auto* c = n.sp[i].o.get(); c != nullptr && leader_index(c) == body_idx) { ++nf; no_bone_physics(c); np += skips_bone_physics(c) ? 1 : 0; }
        API::get()->log_info("%s %d of %d following part(s) skip the engine's bone physics update%s", kTag, np, nf,
                             np < nf ? " -- the others can crash the game at a mission restart" : "");
    }
    const double tiny[3] = {kHiddenScale, kHiddenScale, kHiddenScale};
    for (int i = 0; i < n.nh; ++i) if (auto* c = n.hidden[i].o.get()) set_scale(c, tiny);
    for (int i = 0; i < n.ns; ++i) {
        auto& sh = n.shown[i];
        auto* c = sh.o.get(); if (c == nullptr) continue;
        if (g_cfg.tp_body_shadow == 0 && sh.shadow_was == 1) { set_cast_shadow(c, false); sh.shadow_ours = true; }
    }
    n.have_body_loc = read_vec(body, L"RelativeLocation", n.body_loc_base);
    n.shadow_applied = g_cfg.tp_body_shadow;
    n.shell_applied = g_cfg.tp_body_shell;
    n.applied = true;
    n.applied_at = GetTickCount64();
    n.next_keep = n.applied_at + 500;
    s = n;
    if (g_cfg.tp_body_aim_fwd_offset != 0.0f) write_offset(g_cfg.tp_body_aim_fwd_offset);
    if (g_cfg.tp_body_legs == 0) legs_apply(true);   // before anything shows
    // Fitted before it is shown: the game's own pose puts the chest in front of the eyes, and it would be drawn for a frame.
    if (g_cfg.tp_body_ik != 0 && pose_create()) pose_frame();
    for (int i = 0; i < s.ns; ++i) {
        auto& sh = s.shown[i];
        auto* c = sh.o.get(); if (c == nullptr) continue;
        if (sh.vis_was != 1 && !(s.legs_hidden && sh.leg)) set_visible(c, true);
        API::get()->log_info("%s show %-34ls %ls vis %d->%d shadow %d->%d%s", kTag, class_name_of(c).c_str(),
                             fname_of(c).c_str(), sh.vis_was, obj_bool(c, L"bVisible"), sh.shadow_was,
                             obj_bool(c, L"CastShadow"), sh.on_root ? " (on the root)" : "");
    }
    shadows_apply(g_cfg.tp_body_shadow);
    body_bones_sync();
    if (crouch_low()) crouch_swap(true);   // appearing while crouched: the body is never drawn
    helmet_place();
    API::get()->log_info("%s applied: %d part(s) shown, %d first-person part(s) hidden, %d shadow part(s), forward %.1f cm, biped %ls",
                         kTag, s.ns, s.nh, s.nsp, (double)s.fwd_applied, actor->get_full_name().c_str());
    return true;
}

// Every tick while applied: is the Body still the player's? The game can give the pawn another biped with no seat or death
// in between (a checkpoint), and the old one's object outlives it until the next garbage collection.
bool body_current() {
    auto* body = s.body.get();
    if (body == nullptr || attach_parent(body) == nullptr) return false;
    auto* legs = s.legs.get();
    if (legs == nullptr || !g_fast.ok()) return true;   // nothing to ask
    const int32_t now = g_fast.leader_of(legs);
    return now < 0 || now == s.body.index;
}

// The first-person legs layer we scaled away is no longer on the pawn: a restart or a checkpoint can rebuild it there with
// pawn and biped unchanged, and the new one would show over our body. A destroyed one stays an object until the next
// garbage collection, off its parent.
bool fp_legs_gone() {
    if (s.legs.empty()) return false;
    auto* l = s.legs.get();
    return l == nullptr || attach_parent(l) == nullptr;
}

// Every tick while applied, two reads a part and a call only when the game changed one. A part it hid again (a scope's
// zoom does) is shown in the same tick, not up to half a second later; one it pointed back at the Body, whose own head
// is shown for the shadow, would draw Chief's head in front of the eyes.
// A game that keeps destroying our pose would have it re-created every second without end: past kPoseLossMax losses in
// kPoseLossWindowMs the body stands down for the rest of the session (tpbody_game_tick_late), with one log line. Kept
// outside State, which a stand-down clears.
constexpr int kPoseLossMax = 10;
constexpr ULONGLONG kPoseLossWindowMs = 60000;
int g_pose_losses = 0;
ULONGLONG g_pose_loss_from = 0;
bool g_pose_gave_up = false;

void shown_guard() {
    auto* pc = s.pose.get();
    if (!s.pose.empty() && (pc == nullptr || attach_parent(pc) != s.body.get())) {
        // The game took our pose off the Body (a restart or a checkpoint destroys what it did not make). The object stays
        // until the next garbage collection, so both are asked: gone, or no longer on the Body. Everything goes home, then
        // onto a new pose; a second one lost within a second waits for keep().
        const ULONGLONG t = GetTickCount64();
        const bool again = t - s.pose_lost_at < 1000;
        s.pose_lost_at = t;
        if (t - g_pose_loss_from > kPoseLossWindowMs) { g_pose_loss_from = t; g_pose_losses = 0; }
        if (++g_pose_losses > kPoseLossMax) {
            g_pose_gave_up = true;
            API::get()->log_info("%s the game removed the body's pose %d times in %llu s: the body stands down for the rest of "
                                 "the session, and the game's own first-person legs stay", kTag, g_pose_losses,
                                 kPoseLossWindowMs / 1000);
            return;
        }
        pose_remove("the game removed it");
        if (!again && g_cfg.tp_body_ik != 0) pose_create();
        pc = s.pose.get();
    }
    if (!g_fast.ok()) return;
    for (int i = 0; i < s.ns; ++i) {
        auto& sh = s.shown[i];
        auto* c = sh.o.get(); if (c == nullptr) continue;
        if (sh.led && pc != nullptr && g_fast.leader_of(c) != s.pose.index) { set_leader(c, pc); ++s.st_relead; }
        if (s.crouch_swapped || (s.legs_hidden && sh.leg) || g_fast.visible(c)) continue;
        set_visible(c, true);
        if (s.reasserts++ < 8)
            API::get()->log_info("%s %ls was hidden again by the game %.1f s after apply -- shown again (%d)",
                                 kTag, fname_of(c).c_str(), (GetTickCount64() - s.applied_at) / 1000.0, s.reasserts);
    }
}

// Twice a second while applied: the objects still live, the shown parts still visible (re-shown if the
// game hid one -- an engine call only on a change), the live keys applied on change.
void keep() {
    for (int i = 0; i < s.ns; ++i) {
        auto& sh = s.shown[i];
        auto* c = sh.o.get(); if (c == nullptr) continue;
        if (!s.crouch_swapped && !(s.legs_hidden && sh.leg) && obj_bool(c, L"bVisible") == 0) {
            set_visible(c, true);
            if (s.reasserts++ < 8)
                API::get()->log_info("%s %ls was hidden again by the game %.1f s after apply -- shown again (%d)",
                                     kTag, fname_of(c).c_str(), (GetTickCount64() - s.applied_at) / 1000.0, s.reasserts);
        }
    }
    if (s.checks_logged < 2 && GetTickCount64() - s.applied_at > (s.checks_logged == 0 ? 1000u : 10000u)) {
        // A same-tick readback proves the write landed, not that it survived: look again later.
        int vis = 0, hid = 0, bones = 0;
        for (int i = 0; i < s.ns; ++i) if (auto* c = s.shown[i].o.get(); c != nullptr && obj_bool(c, L"bVisible") == 1) ++vis;
        for (int i = 0; i < s.nh; ++i) {
            double cur[3]; const double ours[3] = {kHiddenScale, kHiddenScale, kHiddenScale};
            if (auto* c = s.hidden[i].o.get(); c != nullptr && read_vec(c, L"RelativeScale3D", cur) && near3(cur, ours, 1e-4)) ++hid;
        }
        if (auto* b = s.body.get())
            for (int k = 0; k < kNumBones; ++k) if (s.bone_ours[k] && bone_hidden(b, kHideBones[k]) == 1) ++bones;
        double bl[3] = {};
        const bool have_bl = s.body.get() != nullptr && read_vec(s.body.get(), L"RelativeLocation", bl);
        API::get()->log_info("%s check +%.0f s: %d/%d shown still visible, %d/%d legs-layer parts still scaled away, "
                             "%d bone(s) still hidden, Body at (%.2f %.2f %.2f)%s, %d re-show(s)", kTag,
                             (GetTickCount64() - s.applied_at) / 1000.0, vis, s.ns, hid, s.nh, bones,
                             bl[0], bl[1], bl[2], have_bl ? "" : " (unread)", s.reasserts);
        ++s.checks_logged;
    }
    if (g_cfg.tp_body_aim_fwd_offset != s.fwd_applied) {
        write_offset(g_cfg.tp_body_aim_fwd_offset);
        API::get()->log_info("%s forward offset now %.1f cm", kTag, (double)s.fwd_applied);
    }
    if (g_cfg.tp_body_shadow != s.shadow_applied) {
        for (int i = 0; i < s.ns; ++i) {
            auto& sh = s.shown[i];
            auto* c = sh.o.get(); if (c == nullptr || sh.shadow_was != 1) continue;
            set_cast_shadow(c, g_cfg.tp_body_shadow != 0);
            sh.shadow_ours = g_cfg.tp_body_shadow == 0;
        }
        s.shadow_applied = g_cfg.tp_body_shadow;
        shadows_apply(g_cfg.tp_body_shadow);
        if (s.crouch_swapped) crouch_hidden_casts(shadow_while_hidden());
    }
    shadows_apply(g_cfg.tp_body_shadow);
    shadows_keep();
#if HALO_VR_DEV
    // THE EFFECT WATCH: what overshield and camo change on the parts, logged when it changes. Answers whether camo
    // hides the body (bVisible) or swaps its materials, and whether the shell carries either effect.
    if (GetTickCount64() >= s.next_look) {
        s.next_look = GetTickCount64() + 1000;
        std::wstring sig;
        auto look = [&](API::UObject* c) {
            if (c == nullptr) return;
            Call k(c, L"GetMaterial"); const int32_t zero = 0; k.put(L"ElementIndex", &zero, sizeof(zero)); k.run(c);
            auto* m = k.ok ? k.get_obj(L"ReturnValue") : nullptr;
            sig += fname_of(c) + L" v" + std::to_wstring(obj_bool(c, L"bVisible")) + L" h" + std::to_wstring(obj_bool(c, L"bHiddenInGame"))
                 + L" m=" + (m != nullptr ? fname_of(m) : std::wstring(L"none")) + L"; ";
        };
        for (int i = 0; i < s.ns; ++i) if (s.shown[i].on_root) look(s.shown[i].o.get());
        for (int i = 0; i < s.nsp; ++i) if (s.sp[i].kind != SP_HEAD) if (auto* c = s.sp[i].o.get(); c != nullptr && class_name_of(c) != L"BPC_FP_StaticMesh_C") look(c);
        if (sig != s.look_sig) {
            s.look_sig = sig;
            API::get()->log_info("%s effect watch: %ls", kTag, sig.c_str());
        }
    }
#endif
    // The biped may still be in the middle of the restart that took our pose: a refusal then is tried again.
    if (s.pose_failed && s.pose_lost_at != 0 && s.pose_retries < 10) { ++s.pose_retries; s.pose_failed = false; }
    if (g_cfg.tp_body_ik != 0 && s.pose.get() == nullptr && !s.pose_failed) pose_create();
    else if (g_cfg.tp_body_ik == 0 && s.pose.get() != nullptr) pose_remove("tpbodyik=0");
    body_bones_sync();
    if (!s.crouch_swapped && (g_cfg.tp_body_legs == 0) != s.legs_hidden) legs_apply(g_cfg.tp_body_legs == 0);
    pose_keep();
    abp_probe();
}

#if HALO_VR_DEV
// THE PART PROBE (tpbodyprobe=<commands>, run once each time the text changes). It answers which parts cast which
// shadow: list them, then change one while looking.
//   dump                     every mesh part of Chief's bodies and arms, with its flags, numbered
//   gunshadow                the gun's shadow stand-ins and where they hang: no array walk (with tpbody=0 too)
//   cast:<n>:<0|1>  hcast:<n>:<0|1>  dyn:<n>:<0|1>  vis:<n>:<0|1>  hid:<n>:<0|1>     set one part's flag by number
// Commands are separated by ';'. The dump walks the whole object array once: a hitch, by request only.
std::string g_probe_ran;
TrackedObject g_probe_part[160]; int g_probe_n = 0;

void probe_dump() {
    g_probe_n = 0;
    auto* arr = API::get()->get_uobject_array(); if (arr == nullptr) return;
    auto* pawn = API::get()->get_local_pawn(0);
    auto* body = s.body.get();
    auto* biped = body != nullptr ? body->get_outer() : nullptr;
    struct Known { API::UClass* c; bool mesh; };
    std::vector<Known> seen;
    const int32_t total = arr->get_object_count();
    for (int32_t i = 0; i < total && g_probe_n < 160; ++i) {
        auto* o = arr->get_object(i);
        if (o == nullptr) continue;
        auto* cls = o->get_class(); if (cls == nullptr) continue;
        int k = -1;
        for (int j = 0; j < (int)seen.size(); ++j) if (seen[j].c == cls) { k = j; break; }
        if (k < 0) {
            const bool mesh = cls->find_property(L"CastShadow") != nullptr && cls->find_function(L"SetCastShadow") != nullptr;
            seen.push_back({cls, mesh}); k = (int)seen.size() - 1;
        }
        if (!seen[k].mesh) continue;
        std::wstring asset;
        if (auto* pa = o->get_property_data<API::UObject*>(L"SkinnedAsset"); pa != nullptr && !IsBadReadPtr(pa, 8) && *pa != nullptr) asset = fname_of(*pa);
        else asset = static_mesh_name(o);
        const std::wstring la = lower(asset);
        const bool mine = (pawn != nullptr && owned_by(o, pawn)) || (biped != nullptr && owned_by(o, biped));
        if (!mine && la.find(L"spartan") == std::wstring::npos && la.find(L"chief") == std::wstring::npos) continue;
        auto& t = g_probe_part[g_probe_n]; t = TrackedObject{}; t.set(o);
        if (t.empty()) continue;
        D3 at{}; const bool have = comp_loc(o, &at);
        auto* par = attach_parent(o);
        auto* fp = o->get_property_data<uint8_t>(L"FirstPersonPrimitiveType");
        const int32_t li = leader_index(o);
        API::UObject* lead = li >= 0 && li < total ? arr->get_object(li) : nullptr;
        auto* own = o->get_outer();
        for (int d = 0; d < 3 && own != nullptr && own->get_outer() != nullptr && own != pawn && own != biped
                        && class_name_of(own->get_outer()) != L"Level"; ++d) own = own->get_outer();
        API::get()->log_info("%s probe %3d %-32ls %-42ls own=%ls%s cast%d dyn%d hcast%d vis%d hid%d main%d depth%d nosee%d only%d inset%d "
                             "cine%d contact%d caps%d/%d fp%d leader=%ls parent=%ls sock=%ls at(%.0f %.0f %.0f)%s", kTag, g_probe_n,
                             class_name_of(o).c_str(), asset.c_str(), own != nullptr ? class_name_of(own).c_str() : L"-",
                             own == pawn ? "(pawn)" : own == biped ? "(biped)" : "", obj_bool(o, L"CastShadow"), obj_bool(o, L"bCastDynamicShadow"),
                             obj_bool(o, L"bCastHiddenShadow"), obj_bool(o, L"bVisible"), obj_bool(o, L"bHiddenInGame"),
                             obj_bool(o, L"bRenderInMainPass"), obj_bool(o, L"bRenderInDepthPass"), obj_bool(o, L"bOwnerNoSee"),
                             obj_bool(o, L"bOnlyOwnerSee"), obj_bool(o, L"bCastInsetShadow"), obj_bool(o, L"bCastCinematicShadow"),
                             obj_bool(o, L"bCastContactShadow"), obj_bool(o, L"bCastCapsuleDirectShadow"), obj_bool(o, L"bCastCapsuleIndirectShadow"),
                             fp != nullptr && !IsBadReadPtr(fp, 1) ? (int)*fp : -1, lead != nullptr ? fname_of(lead).c_str() : L"-",
                             par != nullptr ? fname_of(par).c_str() : L"-", socket_name(o).c_str(), at.x, at.y, at.z, have ? "" : "?");
        ++g_probe_n;
    }
    API::get()->log_info("%s probe dump: %d part(s) of %d object(s)", kTag, g_probe_n, (int)total);
    if (body != nullptr)
        for (const wchar_t* b : {L"Root_M", L"Chest_M", L"Neck_M", L"Head_M", L"Helmet_M", L"Shoulder_L", L"Shoulder_R", L"Wrist_R"}) {
            D3 p{}; if (!socket_loc(body, b, &p)) continue;
            Call k(body, L"GetSocketRotation"); k.set_name(L"InSocketName", b);
            D3 r{}; vec_ret(body, k, &r);
            API::get()->log_info("%s probe Body socket %-10ls at (%.1f %.1f %.1f) rot p%.1f y%.1f r%.1f index %d", kTag, b, p.x, p.y, p.z, r.x, r.y, r.z, (int)bone_index(body, b));
        }
    const double eye_ok = g_head.have[0] ? 1.0 : 0.0;
    API::get()->log_info("%s probe eye (%.1f %.1f %.1f) view p%.1f y%.1f r%.1f %s", kTag, g_head.e[0].x, g_head.e[0].y, g_head.e[0].z,
                         g_head.pitch, g_head.yaw, g_head.roll, eye_ok != 0.0 ? "" : "(no view yet)");
}

void probe_gunshadow() {
    auto* gun = fp_weapon_actor();
    if (gun == nullptr) { API::get()->log_info("%s probe gunshadow: no first-person gun", kTag); return; }
    auto* pawn = reinterpret_cast<API::UObject*>(API::get()->get_local_pawn(0));
    auto* legs = game_legs(pawn);
    int nstand = 0;
    const int nparts = each_part(gun, [&](API::UObject* c) { nstand += is_standin(c) ? 1 : 0; });
    API::get()->log_info("%s probe gunshadow: gun %ls, %d part(s) in its lists, %d of them stand-ins, advanced setup %d, the game's legs mesh %ls, mode %d, applied %d, "
                         "arms on the Body %d, crouch swap %d", kTag, class_name_of(gun).c_str(), nparts, nstand,
                         obj_bool(gun, L"bUseAdvanceShadowSetup"), legs != nullptr ? fname_of(legs).c_str() : L"none", s.sp_mode, s.applied ? 1 : 0,
                         s.bones_shown ? 1 : 0, s.crouch_swapped ? 1 : 0);
    auto say = [&](API::UObject* c, const char* what) {
        D3 at{}, sc{}, hand{}; comp_loc(c, &at);
        Call k(c, L"K2_GetComponentScale"); vec_ret(c, k, &sc);
        auto* par = attach_parent(c);
        const std::wstring sock = socket_name(c);
        const bool h = par != nullptr && !no_socket(sock) && socket_loc(par, sock.c_str(), &hand);
        double rel[3] = {}; read_vec(c, L"RelativeLocation", rel);
        API::get()->log_info("%s probe gunshadow: %s %ls on %ls (%ls) socket %ls, world scale %.4f at (%.0f %.0f %.0f), %.1f cm from the socket, "
                             "relative (%.3f %.3f %.3f), vis%d hid%d cast%d fp%d", kTag, what, class_name_of(c).c_str(),
                             par != nullptr ? fname_of(par).c_str() : L"-", par != nullptr ? class_name_of(par).c_str() : L"-", sock.c_str(),
                             sc.x, at.x, at.y, at.z, h ? tpbody::len3(at - hand) : -1.0, rel[0], rel[1], rel[2], obj_bool(c, L"bVisible"),
                             obj_bool(c, L"bHiddenInGame"), obj_bool(c, L"CastShadow"), fp_type(c));
    };
    each_part(gun, [&](API::UObject* c) { if (is_standin(c)) say(c, "stand-in"); });
    for (int i = 0; i < s.nsp; ++i) {
        auto& p = s.sp[i];
        auto* c = p.o.get(); if (c == nullptr) continue;
        if (p.kind == SP_GAME) {
            say(c, "shadow body");
            API::get()->log_info("%s probe gunshadow: the shadow body has socket primary_weapon: %d", kTag, has_socket(c, L"primary_weapon") ? 1 : 0);
        } else if (p.kind == SP_GAMEGUN) {
            if (nstand == 0) say(c, "stand-in (found by place)");
            API::get()->log_info("%s probe gunshadow: listed %ls: carried %d (%d look(s)), refused %d, grip %d (%.3f %.3f %.3f), hidden by us %d", kTag,
                                 class_name_of(c).c_str(), p.carried ? 1 : 0, p.carry_beats, p.refused ? 1 : 0, p.have_grip ? 1 : 0,
                                 p.grip[0], p.grip[1], p.grip[2], p.ours ? 1 : 0);
        }
    }
    int casting = 0, guns = 0;
    for (int i = 0; i < s.nsp; ++i) if (s.sp[i].kind == SP_GUN) if (auto* c = s.sp[i].o.get()) { ++guns; casting += fp_type(c) == 1 ? 0 : 1; }
    API::get()->log_info("%s probe gunshadow: the gun in your hand: %d of %d part(s) made to cast", kTag, casting, guns);
}

void probe_run() {
    if (g_probe_want == g_probe_ran) return;
    g_probe_ran = g_probe_want;
    size_t at = 0;
    while (at < g_probe_ran.size()) {
        size_t end = g_probe_ran.find(';', at); if (end == std::string::npos) end = g_probe_ran.size();
        const std::string c = g_probe_ran.substr(at, end - at); at = end + 1;
        if (c.rfind("dump", 0) == 0) { probe_dump(); continue; }
        if (c.rfind("gunshadow", 0) == 0) { probe_gunshadow(); continue; }
        char op[16] = {}; int n = -1, v = 0;
        if (sscanf_s(c.c_str(), "helm:%d:%d", &g_helm_fwd, &g_helm_up) == 2) {
            for (int i = 0; i < s.nsp; ++i) if (s.sp[i].kind == SP_HEAD) for (auto& t : s.sp[i].head) if (auto* h = t.get()) {
                D3 at{}, sc{}; comp_loc(h, &at); Call k(h, L"K2_GetComponentScale"); vec_ret(h, k, &sc);
                API::get()->log_info("%s probe: helm %d %d, was at (%.0f %.0f %.0f) scale (%.3f %.3f %.3f) vis %d cast %d hcast %d", kTag, g_helm_fwd, g_helm_up,
                                     at.x, at.y, at.z, sc.x, sc.y, sc.z, obj_bool(h, L"bVisible"), obj_bool(h, L"CastShadow"), obj_bool(h, L"bCastHiddenShadow"));
            }
            continue;
        }
        if (sscanf_s(c.c_str(), "%15[a-z]:%d:%d", op, (unsigned)sizeof(op), &n, &v) != 3 || n < 0 || n >= g_probe_n) {
            API::get()->log_info("%s probe: not understood: %s", kTag, c.c_str()); continue;
        }
        auto* o = g_probe_part[n].get();
        if (o == nullptr) { API::get()->log_info("%s probe: part %d is gone", kTag, n); continue; }
        const std::string k = op; const bool on = v != 0;
        if (k == "cast") set_cast_shadow(o, on);
        else if (k == "hcast") set_cast_hidden_shadow(o, on);
        else if (k == "vis") set_visible(o, on);
        else if (k == "hid") { Call f(o, L"SetHiddenInGame"); f.set_bool(L"NewHidden", on); f.set_bool(L"bPropagateToChildren", false); f.run(o); }
        else if (k == "fp") set_fp_type(o, v);
        else if (k == "dyn") { o->set_bool_property(L"bCastDynamicShadow", on); const int was = obj_bool(o, L"CastShadow"); set_cast_shadow(o, was == 0); set_cast_shadow(o, was != 0); }
        API::get()->log_info("%s probe: %s -> cast%d dyn%d hcast%d vis%d hid%d", kTag, c.c_str(), obj_bool(o, L"CastShadow"),
                             obj_bool(o, L"bCastDynamicShadow"), obj_bool(o, L"bCastHiddenShadow"), obj_bool(o, L"bVisible"), obj_bool(o, L"bHiddenInGame"));
    }
}
#endif

// tpbodyhidebelow: is the view low enough over the biped for the first-person legs? Hysteresis of 10 cm. Unknown = as it is.
bool crouch_low() {
    const double lim = crouch_now().hide_below;
    if (!(lim > 0.0)) return false;
    double h = 0.0;
    if (!eye_over_root(&h)) return s.crouch_swapped;
    return h < lim + (s.crouch_swapped ? 10.0 : 0.0);
}

// The crouch swap: the game's first-person legs layer back at its own scale and our parts hidden (swap), or the
// reverse. The Body's hidden bones come back too while swapped: the legs layer follows the Body and would take them.
void crouch_restart() {
    s.chest = {};
    s.leash = {};
    s.have_prev_root = false;
    s.have_hip_off = false;
    s.feet = {};
    clips_restart();
}
// While swapped and tpbodyshadow=2, the hidden parts still cast your shadow (the game's first-person legs cast none):
// set on the swap, and again when tpbodyshadow changes during one. Cleared when not wanted.
void crouch_hidden_casts(bool want) {
    for (int i = 0; i < s.ns; ++i) {
        auto& sh = s.shown[i];
        auto* c = sh.o.get(); if (c == nullptr) continue;
        if (want && !sh.hcast_ours && !sh.shell && !(s.legs_hidden && sh.leg)) {
            sh.hcast_was = obj_bool(c, L"bCastHiddenShadow");
            if (sh.hcast_was == 0) { set_cast_hidden_shadow(c, true); sh.hcast_ours = true; }
        }
        if (!want && sh.hcast_ours) { set_cast_hidden_shadow(c, false); sh.hcast_ours = false; }
    }
}
void crouch_swap(bool swap) {
    auto* body = s.body.get();
    int nv = 0, nl = 0;
    if (swap) crouch_hidden_casts(shadow_while_hidden());
    for (int i = 0; i < s.ns; ++i) {
        auto& sh = s.shown[i];
        auto* c = sh.o.get(); if (c == nullptr) continue;
        if (swap) { set_visible(c, false); ++nv; }
        else if (!(s.legs_hidden && sh.leg)) { set_visible(c, true); ++nv; }
    }
    if (!swap) crouch_hidden_casts(false);
    const double tiny[3] = {kHiddenScale, kHiddenScale, kHiddenScale};
    for (int i = 0; i < s.nh; ++i) {
        auto* c = s.hidden[i].o.get(); if (c == nullptr) continue;
        if (swap) {
            double cur[3];
            if (read_vec(c, L"RelativeScale3D", cur) && !near3(cur, tiny, 1e-4)) continue;   // changed since: not ours
            set_scale(c, s.hidden[i].scale_was);
        } else {
            set_scale(c, tiny);
        }
        ++nl;
    }
    if (body != nullptr)
        for (int b = 0; b < kNumBones; ++b) if (s.bone_ours[b]) hide_bone(body, kHideBones[b], !swap && !s.bones_shown);
    if (swap) {
        g_chest_fitted.store(false, std::memory_order_relaxed);
        g_pose_live.store(false, std::memory_order_relaxed);
    }
    crouch_legs_back(swap ? crouch_back_wanted() : 0.0);
    s.crouch_swapped = swap;
    API::get()->log_info("%s crouch: %s (%d part(s), %d first-person part(s), legs back %.1f cm)", kTag,
                         swap ? "first-person legs back, the body hidden" : "the body back", nv, nl, s.crouch_back);
}

void tpbody_game_tick_late() {
    const auto& g_in_menu       = *host::g_plugin_state.in_menu;
    const auto& g_cut2d_engaged = *host::g_plugin_state.cut2d_engaged;
    const auto& g_stick_mode    = *host::g_plugin_state.stick_mode;

    const bool on = g_cfg.enabled && g_cfg.tp_body != 0;
#if HALO_VR_DEV
    if (s.applied || !on) probe_run();
#endif
    // The walk clips are read from the installed game, once, on a worker thread: started as soon as they are wanted, so
    // they are there before the first walk.
    if (on && g_cfg.tp_body_clips == 1) tpbody::clips_load_start();
    // Last frame's render-time carry comes off before anything reads or restores the Body's place.
    s.fit_ok = false;
    rshift_undo();
    if (s.pose.empty()) leaders_heal(false);   // with a pose up, shown_guard keeps them on it
    // The game owns its third-person body in every state where the game camera owns the view.
    const bool game_owned = halo::unit_seated()
                         || g_view_seat_always.load(std::memory_order_relaxed)
                         || g_stick_mode.load() || g_cut2d_engaged.load();
    if (s.applied) {
        if (!on)        { restore(g_cfg.enabled ? "turned off" : "kill switch", true); return; }
        if (game_owned) { restore("the game owns its body (vehicle, cutscene, death or stick mode)", false); return; }
        auto* pawn = API::get()->get_local_pawn(0);
        if (pawn == nullptr || s.pawn.get() != pawn || !body_current()) {
            restore("the pawn or the biped changed", false); return;
        }
        if (fp_legs_gone()) {
            // Death takes the first-person legs away in the same tick as it shows the third-person body, and stick mode
            // only notices later in that tick. Asked here, or the parts just shown for the ragdoll would be hidden again.
            const bool first_person = fp_presentation_state(false) == 1;
            restore(first_person ? "the first-person legs were rebuilt"   // re-applies next tick
                                 : "the first-person legs went and the game left first person (death)", first_person);
            return;
        }
        if (g_cfg.tp_body_shell != s.shell_applied) { restore("tpbodyshell changed", true); return; }   // re-applies next tick
        const ULONGLONG t = GetTickCount64();
        shown_guard();
        if (g_pose_gave_up) { restore("the game keeps removing the body's pose", true); return; }
        if (t >= s.next_keep) { s.next_keep = t + 500; keep(); }
        const bool low = crouch_low();
        if (low && !s.crouch_swapped) crouch_swap(true);
        if (s.crouch_swapped) {
            if (low) {
                crouch_legs_back(crouch_back_wanted());   // a live change of the key
                // Out of sight the body still casts your shadow, so its pose is kept up.
                if (shadow_while_hidden()) { pose_frame(); s.head_due = true; }
                return;
            }
            crouch_legs_back(0.0);   // the Body back in its place first: the fit reads it
            crouch_restart();        // a fit seconds old (or fitted to the crouch) would swing in
            pose_frame();            // this tick's pose fitted before the parts show again
            crouch_swap(false);
            s.head_due = true;
            return;
        }
        pose_frame();
        s.head_due = true;
        return;
    }
    if (!on || game_owned || g_in_menu.load() || g_pose_gave_up) return;
    const ULONGLONG t = GetTickCount64();
    if (t < s.next_try) return;
    // The first fit needs the head: without it the chest would go to the arms' shoulders and then swing over. The view is
    // recorded from the first frame drawn with the key on.
    if (g_cfg.tp_body_ik != 0 && g_cfg.tp_body_tgt != 0 && !head_recent()) return;
    s.next_try = t + 1000;   // at most one resolve a second while it cannot apply
    leaders_heal(true);      // on foot the game's own parts always follow the Body
    apply();
}

bool tp_body_enabled() { CFG_HOOK_READ; return g_cfg.tp_body != 0; }

}  // namespace

constinit const FeatureHooks kTpBodyHooks{
    .key            = "tpbody",
    .parse_key      = &tpbody_parse_key,
    .game_tick_late = &tpbody_game_tick_late,
    .enabled        = &tp_body_enabled,
    .services       = 0,
};

bool tpbody_neck_pivot_active() { return g_chest_fitted.load(std::memory_order_relaxed); }
bool tpbody_pose_live() { return g_pose_live.load(std::memory_order_relaxed); }

// Half the eyes' distance. From two eyes of one frame it is exact. Eyes drawn by turns are a frame apart, and the head's
// move between them is in the difference -- but with the other sign every other frame, so a slow average drops it.
static void eye_pair(int index) {
    auto& h = g_head;
    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);
    const double apart = h.have[index ^ 1] ? secs_since(h.at[index ^ 1], h.at[index], freq) : 1e9;
    if (!h.have_rot || apart > 0.25) { h.half_ipd = 0.0; h.paired = false; return; }   // one view only (mono)
    const Vec3 r = quat_rotate(rotator_to_quat((float)h.pitch, (float)h.yaw, (float)h.roll), Vec3{0.0f, 1.0f, 0.0f});
    const double half = tpbody::dot3(h.e[1] - h.e[0], tpbody::D3{r.x, r.y, r.z}) * 0.5;
    if (!(std::fabs(half) < 20.0)) return;
    if (apart < 0.004) { h.half_ipd = half; h.paired = true; }
    else if (!h.paired) h.half_ipd += (half - h.half_ipd) * 0.05;
}

void tpbody_post_view(int index, UEVR_Vector3f* position, UEVR_Rotatorf* rotation, bool is_double) {
    if (position == nullptr || (index != 0 && index != 1)) return;
    if (g_cfg.tp_body == 0 && !s.applied) return;
    tpbody::D3 p;
    if (is_double) {
        const auto* v = reinterpret_cast<const UEVR_Vector3d*>(position);
        p = {v->x, v->y, v->z};
    } else {
        p = {(double)position->x, (double)position->y, (double)position->z};
    }
    if (!std::isfinite(p.x + p.y + p.z)) return;
    if (rotation != nullptr) {
        double pi, ya, ro;
        if (is_double) {
            const auto* r = reinterpret_cast<const UEVR_Rotatord*>(rotation);
            pi = r->pitch; ya = r->yaw; ro = r->roll;
        } else {
            pi = rotation->pitch; ya = rotation->yaw; ro = rotation->roll;
        }
        if (std::isfinite(pi + ya + ro)) { g_head.pitch = pi; g_head.yaw = ya; g_head.roll = ro; g_head.have_rot = true; }
    }
    g_head.e[index] = p;
    g_head.have[index] = true;
    QueryPerformanceCounter(&g_head.at[index]);
    g_head.last = index;
    eye_pair(index);
    render_shift(index, p);
    if (s.head_due && s.applied) { s.head_due = false; helmet_place(); }
    if (index == 0) jitter_sample(p);   // the first eye: the only one in Mono, and after the carry in stereo
}

}  // namespace halo
