#include "TpBody.hpp"
#include "core/config/CfgRead.hpp"

#include "Config.hpp"
#include "Math.hpp"                    // clampf
#include "UeObject.hpp"                // TrackedObject, class_name_of, make_fname, narrow, uobject_slot_index
#include "core/UnitState.hpp"          // g_unit_mounted
#include "core/ViewState.hpp"          // g_view_seat_always
#include "core/host/PluginState.hpp"
#include "uevr/API.hpp"

#include <Windows.h>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <string>

using namespace uevr;

namespace halo {

bool tpbody_parse_key(const char* key, const char* val, double v) {
    (void)val;
    if (_stricmp(key, "tpbody")       == 0) { g_cfg.tp_body        = (int)clampf((float)v, 0.0f, 1.0f); return true; }
    if (_stricmp(key, "tpbodyfwd")    == 0) { g_cfg.tp_body_fwd    = clampf((float)v, -60.0f, 60.0f); return true; }
    if (_stricmp(key, "tpbodyshadow") == 0) { g_cfg.tp_body_shadow = (int)clampf((float)v, 0.0f, 1.0f); return true; }
    return false;
}

namespace {

constexpr const char* kTag = "[Halo-CampE-UEVR] TPBODY:";

// The bones hidden on the Body: the head (the helmet bone hangs below Neck_M) and both arms from the
// shoulder. Names from the third-person skeleton (SK_Spartans_MkIV_Chief, 100 bones); the Body's
// SK_Spartans_AnimDynamics carries them too. A bone the skeleton lacks is reported by the readback.
const wchar_t* const kHideBones[] = { L"Neck_M", L"Shoulder_L", L"Shoulder_R" };
constexpr int kNumBones = (int)(sizeof(kHideBones) / sizeof(kHideBones[0]));

// Armour pieces never shown: they belong to the head or the arms, which are hidden by bone, and a piece
// hung on a hidden bone's socket would float where the third-person arm still is.
const wchar_t* const kSkipPieces[] = { L"helmet", L"visor", L"head", L"neck", L"shoulder", L"elbow", L"wrist",
                                       L"hand", L"forearm", L"upperarm", L"bicep", L"finger",
                                       L"weapon", L"gun", L"grip" };

constexpr double kHiddenScale = 0.001;
constexpr int kMaxParts = 24;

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
    API::FProperty* prop(const wchar_t* name) {
        if (!ok) return nullptr;
        auto* pr = fn->find_property(name);
        if (pr == nullptr || pr->get_offset() < 0 || pr->get_offset() + 24 > (int)sizeof(p)) { ok = false; return nullptr; }
        return pr;
    }
    void put(const wchar_t* name, const void* v, size_t n) { if (auto* pr = prop(name)) std::memcpy(p + pr->get_offset(), v, n); }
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
void set_scale(API::UObject* c, const double s[3]) {
    Call k(c, L"SetRelativeScale3D"); k.put(L"NewScale3D", s, sizeof(double) * 3); k.run(c);
}
void set_rel_loc(API::UObject* c, const double l[3]) {
    Call k(c, L"K2_SetRelativeLocation"); k.put(L"NewLocation", l, sizeof(double) * 3); k.run(c);   // no sweep, no teleport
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
};
struct Hidden {          // a first-person legs-layer part, scaled away
    TrackedObject o;
    double scale_was[3] = {1, 1, 1};
};

struct State {
    bool applied = false;
    TrackedObject pawn, body;
    Shown shown[kMaxParts]; int ns = 0;
    Hidden hidden[kMaxParts]; int nh = 0;
    bool bone_ours[kNumBones] = {};
    double body_loc_base[3] = {}; bool have_body_loc = false;
    float fwd_applied = 0.0f;           // the offset currently written
    int   shadow_applied = -1;
    ULONGLONG next_try = 0, next_keep = 0, applied_at = 0;
    int   tries = 0, reasserts = 0, checks_logged = 0;
};
State s;

// The offset vector for `fwd` along the biped root's local X (its facing), in the root's frame: the frame
// RelativeLocation of anything on the root is in.
void offset_loc(const double base[3], float fwd, double out[3]) {
    out[0] = base[0] + (double)fwd; out[1] = base[1]; out[2] = base[2];
}

void write_offset(float fwd) {
    double l[3];
    if (auto* b = s.body.get(); b != nullptr && s.have_body_loc) { offset_loc(s.body_loc_base, fwd, l); set_rel_loc(b, l); }
    for (int i = 0; i < s.ns; ++i) {
        auto& sh = s.shown[i];
        if (!sh.on_root || !sh.have_loc) continue;
        if (auto* c = sh.o.get()) { offset_loc(sh.loc_base, fwd, l); set_rel_loc(c, l); }
    }
    s.fwd_applied = fwd;
}

// Put back only what is still ours. `give_back_vis`: also hide the third-person parts again (the
// feature was turned off on foot). In a game-owned state the game shows them itself: left alone.
void restore(const char* why, bool give_back_vis) {
    if (!s.applied) return;
    int nb = 0, nl = 0, nv = 0, nsh = 0;
    auto* body = s.body.get();
    if (body != nullptr) {
        for (int b = 0; b < kNumBones; ++b)
            if (s.bone_ours[b]) { hide_bone(body, kHideBones[b], false); ++nb; }
    }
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
        if (give_back_vis && sh.vis_was == 0 && obj_bool(c, L"bVisible") == 1) { set_visible(c, false); ++nv; }
    }
    API::get()->log_info("%s stood down (%s): %d bone(s) unhidden, %d first-person part(s) restored, %d shadow(s), "
                         "%d part(s) hidden again%s", kTag, why, nb, nl, nsh, nv,
                         give_back_vis ? "" : " -- the third-person parts' visibility is the game's now");
    s = State{};
}

bool piece_wanted(const std::wstring& mesh, const std::wstring& socket) {
    const std::wstring lm = lower(mesh), ls = lower(socket);
    for (const wchar_t* k : kSkipPieces)
        if (lm.find(k) != std::wstring::npos || ls.find(k) != std::wstring::npos) return false;
    return true;
}

// Find the parts and change them. False = not this tick (logged once per few tries).
bool apply() {
    State n{};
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
            if (n.nh < kMaxParts) { auto& h = n.hidden[n.nh]; h.o.set(pt[i]); if (!h.o.empty()) { read_vec(pt[i], L"RelativeScale3D", h.scale_was); ++n.nh; } }
            if (body_idx < 0 && cn == L"BPC_PAWN_SkeletalMesh_C") body_idx = leader_index(pt[i]);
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
            if (n.nh < kMaxParts) { auto& h = n.hidden[n.nh]; h.o.set(c); if (!h.o.empty()) { read_vec(c, L"RelativeScale3D", h.scale_was); ++n.nh; } }
            continue;
        }
        bool show = false, on_root = false;
        if (par == broot && (cn == L"BPC_SkeletalMesh_C"
                             || (cn == L"SkeletalMeshComponent" && leader_index(c) == body_idx))) {
            show = true; on_root = true;
        } else if (par == body && cn == L"BPC_StaticMesh_C") {
            const std::wstring m = static_mesh_name(c), sk = socket_name(c);
            const bool mine = owned_by(c, actor);
            show = mine && piece_wanted(m, sk);
            API::get()->log_info("%s   piece %-40ls socket %-20ls %s", kTag, m.c_str(), sk.c_str(),
                                 show ? "shown" : (mine ? "skipped (head, arm or weapon)" : "skipped (not the biped's)"));
        }
        if (!show || n.ns >= kMaxParts) continue;
        auto& sh = n.shown[n.ns];
        sh.o.set(c); if (sh.o.empty()) continue;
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
    const double tiny[3] = {kHiddenScale, kHiddenScale, kHiddenScale};
    for (int i = 0; i < n.nh; ++i) if (auto* c = n.hidden[i].o.get()) set_scale(c, tiny);
    for (int i = 0; i < n.ns; ++i) {
        auto& sh = n.shown[i];
        auto* c = sh.o.get(); if (c == nullptr) continue;
        if (sh.vis_was != 1) set_visible(c, true);
        if (g_cfg.tp_body_shadow == 0 && sh.shadow_was == 1) { set_cast_shadow(c, false); sh.shadow_ours = true; }
        API::get()->log_info("%s show %-34ls %ls vis %d->%d shadow %d->%d%s", kTag, class_name_of(c).c_str(),
                             fname_of(c).c_str(), sh.vis_was, obj_bool(c, L"bVisible"), sh.shadow_was,
                             obj_bool(c, L"CastShadow"), sh.on_root ? " (on the root)" : "");
    }
    n.have_body_loc = read_vec(body, L"RelativeLocation", n.body_loc_base);
    n.shadow_applied = g_cfg.tp_body_shadow;
    n.applied = true;
    n.applied_at = GetTickCount64();
    n.next_keep = n.applied_at + 500;
    s = n;
    if (g_cfg.tp_body_fwd != 0.0f) write_offset(g_cfg.tp_body_fwd);
    API::get()->log_info("%s applied: %d part(s) shown, %d first-person part(s) hidden, forward %.1f cm, biped %ls",
                         kTag, s.ns, s.nh, (double)s.fwd_applied, actor->get_full_name().c_str());
    return true;
}

// Twice a second while applied: the objects still live, the shown parts still visible (re-shown if the
// game hid one -- an engine call only on a change), the live keys applied on change.
void keep() {
    for (int i = 0; i < s.ns; ++i) {
        auto& sh = s.shown[i];
        auto* c = sh.o.get(); if (c == nullptr) continue;
        if (obj_bool(c, L"bVisible") == 0) {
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
    if (g_cfg.tp_body_fwd != s.fwd_applied) {
        write_offset(g_cfg.tp_body_fwd);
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
    }
}

void tpbody_game_tick_late() {
    const auto& g_in_menu       = *host::g_plugin_state.in_menu;
    const auto& g_cut2d_engaged = *host::g_plugin_state.cut2d_engaged;
    const auto& g_stick_mode    = *host::g_plugin_state.stick_mode;

    const bool on = g_cfg.enabled && g_cfg.tp_body != 0;
    // The game owns its third-person body in every state where the game camera owns the view.
    const bool game_owned = halo::g_unit_mounted.load(std::memory_order_relaxed)
                         || g_view_seat_always.load(std::memory_order_relaxed)
                         || g_stick_mode.load() || g_cut2d_engaged.load();
    if (s.applied) {
        if (!on)        { restore(g_cfg.enabled ? "turned off" : "kill switch", true); return; }
        if (game_owned) { restore("the game owns its body (vehicle, cutscene, death or stick mode)", false); return; }
        auto* pawn = API::get()->get_local_pawn(0);
        if (pawn == nullptr || s.pawn.get() != pawn || s.body.get() == nullptr) {
            restore("the pawn or the biped changed", false); return;
        }
        const ULONGLONG t = GetTickCount64();
        if (t >= s.next_keep) { s.next_keep = t + 500; keep(); }
        return;
    }
    if (!on || game_owned || g_in_menu.load()) return;
    const ULONGLONG t = GetTickCount64();
    if (t < s.next_try) return;
    s.next_try = t + 1000;   // at most one resolve a second while it cannot apply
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

}  // namespace halo
