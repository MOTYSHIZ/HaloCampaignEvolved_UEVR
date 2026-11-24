// ---- THE HINTS AS OUTLINES IN THE WORLD (reloadhintstyle 1 or 2; user 2026-11-23: "a transparent inverse hull to
// outline whatever needs a hint ... highlighting the mag, charging handle, or where the mag needs to be inserted. Should
// also have a smooth fade in/out", in a shader the game itself uses so it reads as part of the world). Included by
// ReloadEngine.cpp after Engine_prompt.inl, which decides WHEN a hint is due; this draws it.
//
// AN INVERSE HULL: a copy of the thing's own mesh, a little larger (a fixed thickness on every axis, about the mesh's
// own centre), with its culling reversed, so only its far side draws: around the real part it shows as a rim, and the
// part itself stays in plain view. It is ATTACHED to what it outlines, so the engine carries it at render rate with the
// gun or the belt item (no tick-time world point, nothing for the two clocks to disagree about).
//
//   PULL  the charging handle / slide part (the rack's own component)
//   MAG   the magazine drawn on the belt
//   SHELL the shell drawn on the belt
//   INSERT the magazine's seat: a ghost of the gun's own magazine, recorded where it sits while it is in, shown while a
//         magazine is in the hand and has waited (or the trigger asked), the same rule as PULL.
//
// THE LOOK (reloadhintlook): a material the game draws in its own world, coloured by its own parameters.
//   0 the UNSC holotable hologram (the bridge's topographical table; blue, edge glow) -- the default
//   1 the Spartan shield recharge (the energy pattern the player's own shields show)
//   2 the overshield pickup glow
// The fade is the material's own opacity parameter times reloadhintalpha, stepped only while it changes.

namespace {   // with the declarations in ReloadEngine.cpp

enum HintTarget { kHtPull = 0, kHtMag = 1, kHtShell = 2, kHtInsert = 3, kHtCount = 4 };

// Each look's opacity parameter (the fade) and the colour parameters reloadhintcolor goes into. The holotable colours by
// world height between its Color Low and Color High (green to orange on a magazine as shipped, FA 2026-11-24), so all of
// its colours take the one colour.
struct HintLook { const char* path; const wchar_t* opacity; const wchar_t* colors[3]; const wchar_t* glow; };
constexpr HintLook kHintLooks[] = {
    { "/Game/FX/Materials/Library/Hologram/UNSC/MI_Hologram_UNSC_Topographical.MI_Hologram_UNSC_Topographical", L"Opacity",
      { L"Holo_Color", L"Color High", L"Color Low" }, L"Emissive_Mult" },
    { "/Game/FX/Library/Sandbox/Characters/UNSC/Spartans/Shields/ShieldRecharge/MI_Spartan_Shield_Screen_Recharge_Mesh.MI_Spartan_Shield_Screen_Recharge_Mesh", L"OpacityFinalMultiply",
      { L"Color", L"WireColor", nullptr }, L"WireIntensity" },
    { "/Game/FX/Library/Sandbox/Equipment/OverShield/Pickup/MI_Overshield_Pickup_GlowNoise.MI_Overshield_Pickup_GlowNoise", L"Opacity",
      { L"Emissive Color", L"Emissive Particle Color", L"Diffuse Color" }, L"Emissive Final Intensity" },
};
constexpr int kHintLookCount = (int)(sizeof(kHintLooks) / sizeof(kHintLooks[0]));

struct HintHull {
    TrackedObject comp;               // the hull
    TrackedObject mid;                // its material instance (slot 0; every slot shares it)
    TrackedObject target;             // what it outlines (INSERT: the magazine it was taken from)
    API::UObject* mesh = nullptr;     // the mesh it copies
    float a = 0.0f;                   // the fade, 0..1
    float a_set = -1.0f;              // the opacity last given to the material
    float base_op = 1.0f;             // the material's own opacity, the fade's full value
    bool  shown = false;
    int   look = -1;
    float thick = -1.0f;
    char  color[48] = {0};            // the reloadhintcolor it was given
    float glow = -1.0f;               // the reloadhintglow it was given
};
// THE LOOKS' MATERIALS, loaded once each by path (LoadAsset_Blocking: the resident object at once, else one load) and
// kept. Not find_or_load_material: its find_uobject probes are a full object-array walk each on a miss (~170 ms
// mid-mission), and this runs mid-mission (Fable review 2026-11-24). A failed load is not retried this session.
TrackedObject  s_hh_mat[kHintLookCount];
bool           s_hh_mat_failed[kHintLookCount] = {};
API::UObject* hh_look_material(int look) {
    if (auto* m = s_hh_mat[look].get()) return m;
    if (s_hh_mat_failed[look]) return nullptr;
    auto* m = load_asset_by_path(kHintLooks[look].path);
    if (m == nullptr) {
        s_hh_mat_failed[look] = true;
        API::get()->log_info("[Halo-CampE-UEVR] RELOAD hint outline: material NOT FOUND: %s", kHintLooks[look].path);
        return nullptr;
    }
    s_hh_mat[look].set(m);
    return m;
}
HintHull       s_hh[kHtCount];
bool           s_hh_failed[kHtCount] = {};   // a hull that could not be made for this weapon: the words stand in
int            s_hh_ins_miss = 0;            // INSERT looks that found no magazine part on this weapon
API::UObject*  s_hh_actor = nullptr;   // the weapon the hulls were made for
long long      s_hh_try_at[kHtCount] = {};
bool           s_hh_said_cull = false;
long long      s_hh_actor_at = 0;          // when the weapon in hand came up

void hh_destroy(HintHull& h) {
    if (auto* c = h.comp.get()) ue_destroy_component(c);
    h = HintHull{};
}

API::UObject* hh_static_mesh(API::UObject* c) {
    if (c == nullptr) return nullptr;
    auto** pm = c->get_property_data<API::UObject*>(L"StaticMesh");
    if (pm == nullptr || IsBadReadPtr(pm, sizeof(void*)) || *pm == nullptr) return nullptr;
    return *pm;
}

void hh_set_opacity(HintHull& h, float v) {
    auto* mid = h.mid.get();
    if (mid == nullptr) return;
    alignas(16) uint8_t q[RIG_PARAM_BUF] = {0};
    const int li = std::clamp(h.look, 0, kHintLookCount - 1);
    API::FName nm = make_fname(kHintLooks[li].opacity);
    memcpy(q, &nm, sizeof(int32_t) * 2);
    *reinterpret_cast<float*>(q + 8) = v;
    mid->call_function(L"SetScalarParameterValue", q);
}

// The hull's place on its parent: the mesh scaled about its own bounds' centre so every face stands `t` cm off the
// original's (in the mesh's own units; the parent's scale applies on top, as it does to the original).
void hh_fit(API::UObject* c, API::UObject* mesh, float t) {
    double mn[3] = {0, 0, 0}, mx[3] = {0, 0, 0};
    bool have = false;
    if (auto* fn = sc_fn(mesh, L"GetBoundingBox")) {
        alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
        if (auto* r = fn->find_property(L"ReturnValue")) {
            fn->call(mesh, p);
            const double* b = reinterpret_cast<const double*>(p + r->get_offset());
            for (int i = 0; i < 3; ++i) { mn[i] = b[i]; mx[i] = b[3 + i]; }
            have = std::isfinite(mn[0]) && std::isfinite(mx[0]);
        }
    }
    double s[3] = {1, 1, 1}, loc[3] = {0, 0, 0};
    for (int i = 0; i < 3; ++i) {
        const double ext = have ? (mx[i] - mn[i]) : 10.0;
        const double c0 = have ? 0.5 * (mx[i] + mn[i]) : 0.0;
        s[i] = 1.0 + 2.0 * (double)t / (ext > 0.5 ? ext : 0.5);
        loc[i] = c0 * (1.0 - s[i]);
    }
    if (auto* fn = sc_fn(c, L"K2_SetRelativeLocationAndRotation")) {
        alignas(16) uint8_t p[RIG_PARAM_BUF] = {0}; bool ok = true; const bool no = false, yes = true;
        const double rot[3] = {0, 0, 0};
        sm_put(fn, p, sizeof(p), L"NewLocation", loc, 24, &ok);
        sm_put(fn, p, sizeof(p), L"NewRotation", rot, 24, &ok);
        sm_put(fn, p, sizeof(p), L"bSweep", &no, 1, &ok);
        sm_put(fn, p, sizeof(p), L"bTeleport", &yes, 1, &ok);
        if (ok) fn->call(c, p);
    }
    { alignas(16) uint8_t q[64] = {0}; memcpy(q, s, 24); c->call_function(L"SetRelativeScale3D", q); }
}

// THE LOOK on a hull: a fresh instance of the look's material on every slot, its colour, its own opacity read as the
// fade's full value. Used when a hull is made and when the look or colour changes (the hull itself is kept: the INSERT
// ghost's place can only be taken while the magazine is seated).
bool hh_style(HintHull& h, API::UObject* c, int look) {
    // What was asked is recorded first, so a look that cannot be had is not asked for again every tick.
    h.look = look;
    strncpy_s(h.color, g_cfg.reload_hint_color, _TRUNCATE);
    h.glow = g_cfg.reload_hint_glow;
    auto* base = hh_look_material(look);
    if (base == nullptr || c == nullptr) return false;
    API::UObject* mid = nullptr;
    {
        alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
        *reinterpret_cast<int32_t*>(p) = 0;
        *reinterpret_cast<void**>(p + 8) = base;
        c->call_function(L"CreateDynamicMaterialInstance", p);
        mid = *reinterpret_cast<API::UObject**>(p + 24);
    }
    if (mid != nullptr) {
        alignas(16) uint8_t q[64] = {0};
        c->call_function(L"GetNumMaterials", q);
        const int32_t n = std::clamp(*reinterpret_cast<int32_t*>(q), 1, 16);
        for (int32_t i = 1; i < n; ++i) sp_set_material(c, i, mid);
        float r = 0.3f, g = 0.75f, b = 1.0f;
        sscanf_s(g_cfg.reload_hint_color, "%f,%f,%f", &r, &g, &b);
        for (const wchar_t* cn : kHintLooks[look].colors) {
            if (cn == nullptr) continue;
            alignas(16) uint8_t v[RIG_PARAM_BUF] = {0};
            API::FName nm = make_fname(cn);
            memcpy(v, &nm, sizeof(int32_t) * 2);
            auto* t = reinterpret_cast<float*>(v + 8);
            t[0] = r; t[1] = g; t[2] = b; t[3] = 1.0f;
            mid->call_function(L"SetVectorParameterValue", v);
        }
    }
    h.mid = TrackedObject{}; if (mid != nullptr) h.mid.set(mid);
    h.look = look;
    strncpy_s(h.color, g_cfg.reload_hint_color, _TRUNCATE);
    h.base_op = 1.0f;
    if (mid != nullptr) {
        if (auto* fn = sc_fn(mid, L"K2_GetScalarParameterValue")) {
            alignas(16) uint8_t p[RIG_PARAM_BUF] = {0}; bool ok = true;
            API::FName nm = make_fname(kHintLooks[look].opacity);
            sm_put(fn, p, sizeof(p), L"ParameterName", &nm, sizeof(int32_t) * 2, &ok);
            if (auto* rv = fn->find_property(L"ReturnValue"); ok && rv != nullptr) {
                fn->call(mid, p);
                const float v = *reinterpret_cast<float*>(p + rv->get_offset());
                if (std::isfinite(v) && v > 0.001f) h.base_op = v;
            }
        }
    }
    // THE GLOW: the look's own emissive strength times reloadhintglow (the holotable at its own strength is a white-hot
    // blob on a magazine; FA 2026-11-24).
    if (mid != nullptr && kHintLooks[look].glow != nullptr) {
        float own = 1.0f;
        if (auto* fn = sc_fn(mid, L"K2_GetScalarParameterValue")) {
            alignas(16) uint8_t p[RIG_PARAM_BUF] = {0}; bool ok = true;
            API::FName nm = make_fname(kHintLooks[look].glow);
            sm_put(fn, p, sizeof(p), L"ParameterName", &nm, sizeof(int32_t) * 2, &ok);
            if (auto* rv = fn->find_property(L"ReturnValue"); ok && rv != nullptr) {
                fn->call(mid, p);
                const float v = *reinterpret_cast<float*>(p + rv->get_offset());
                if (std::isfinite(v) && v > 0.0f) own = v;
            }
        }
        alignas(16) uint8_t q[RIG_PARAM_BUF] = {0};
        API::FName nm = make_fname(kHintLooks[look].glow);
        memcpy(q, &nm, sizeof(int32_t) * 2);
        *reinterpret_cast<float*>(q + 8) = own * std::clamp(g_cfg.reload_hint_glow, 0.0f, 4.0f);
        mid->call_function(L"SetScalarParameterValue", q);
        if (g_cfg.reload_vr_log)
            API::get()->log_info("[Halo-CampE-UEVR] RELOAD hint outline look %d: glow %.3f x %.2f, opacity %.2f", look, own, g_cfg.reload_hint_glow, h.base_op);
    }
    h.glow = g_cfg.reload_hint_glow;
    h.a_set = -1.0f;   // the fade is given to the new instance on the next step
    return mid != nullptr;
}

// A hull for `target` (`mesh` is what it renders), attached to it. INSERT then moves to the gun, keeping its world place:
// the magazine it copied leaves with the hand, its seat does not.
bool hh_make(HintHull& h, int kind, API::UObject* target, API::UObject* mesh) {
    auto* owner = API::get()->get_local_pawn(0);
    if (owner == nullptr || target == nullptr || mesh == nullptr) return false;
    const int look = std::clamp(g_cfg.reload_hint_look, 0, kHintLookCount - 1);
    if (hh_look_material(look) == nullptr) return false;
    auto* c = holster_marker_spawn_mesh(owner, mesh, 1.0);
    if (c == nullptr) return false;
    { alignas(16) uint8_t q[64] = {0}; c->call_function(L"SetAbsolute", q); }   // relative to its parent from here
    sp_attach(c, target, make_fname(L"None"), 0);
    // THE FAR SIDE ONLY: reversed culling makes the enlarged copy a rim around the real one.
    if (auto* fn = sc_fn(c, L"SetReverseCulling")) { alignas(16) uint8_t q[64] = {0}; q[0] = 1; fn->call(c, q); }
    else if (!s_hh_said_cull) { s_hh_said_cull = true; API::get()->log_info("[Halo-CampE-UEVR] RELOAD hint outline: no SetReverseCulling here: the hull draws as a shell"); }
    { alignas(16) uint8_t q[64] = {0}; q[0] = 0; c->call_function(L"SetCastShadow", q); }
    h.comp.set(c);
    const bool styled = hh_style(h, c, look);
    h.target.set(target); h.mesh = mesh; h.a = 0.0f; h.shown = true;
    h.thick = g_cfg.reload_hint_thick_cm;
    hh_fit(c, mesh, h.thick);
    if (kind == kHtInsert) {
        if (auto* gun = reload_weapon_default_comp()) sp_attach(c, gun, make_fname(L"None"), 1);   // KeepWorld: the seat
    }
    hh_set_opacity(h, 0.0f); h.a_set = 0.0f;
    if (g_cfg.reload_vr_log)
        API::get()->log_info("[Halo-CampE-UEVR] RELOAD hint outline %d made on %ls (look %d, opacity %.2f, %s)", kind,
                             mesh->get_full_name().c_str(), look, h.base_op, styled ? "own instance" : "NO material instance");
    return true;
}

// The gun's own magazine part, while it is seated (the INSERT ghost is copied from it).
API::UObject* hh_gun_magazine() {
    auto* gun = reload_weapon_default_comp();
    if (gun == nullptr) return nullptr;
    API::UObject* hit = nullptr;
    weapon_components([&](API::UObject* c) {
        auto** pp = c->get_property_data<API::UObject*>(L"AttachParent");
        if (pp == nullptr || IsBadReadPtr(pp, sizeof(void*)) || *pp != gun) return true;
        const std::wstring n = comp_mesh_lname(c);
        if (n.find(L"_magazine") != std::wstring::npos || n.find(L"_megazine") != std::wstring::npos) { hit = c; return false; }
        return true;
    });
    return hit;
}

// The engine stopping (manual reload switched off): every hull goes.
void hint_outline_release() {
    for (auto& h : s_hh) hh_destroy(h);
    for (bool& f : s_hh_failed) f = false;
    s_hh_actor = nullptr;
}

bool hint_outline_ready(int kind) {
    if (kind < 0 || kind >= kHtCount) return false;
    if (s_hh[kind].comp.get() != nullptr) return true;
    if (s_hh_failed[kind]) return false;   // could not be made here: the words stand in
    if (kind == kHtPull) return s_np_slide.get() != nullptr;
    if (kind == kHtMag || kind == kHtShell) return s_engine_tick - s_pr_belt_mesh_tick <= 30u && s_pr_belt_mesh.get() != nullptr;
    return false;
}

// Every engine tick, with the hint Engine_prompt.inl decided (-1 = none) and whether the INSERT ghost is due.
void hint_outline_tick(int due) {
    const long long nowt = now_ticks();
    const bool on = g_cfg.reload_prompts && (g_cfg.reload_hint_style == 1 || g_cfg.reload_hint_style == 2);
    auto* actor = fp_weapon_actor();
    if (actor != s_hh_actor) {   // a new weapon: its parts are new
        for (auto& h : s_hh) hh_destroy(h);
        for (bool& f : s_hh_failed) f = false;
        s_hh_ins_miss = 0;
        s_hh_actor = actor;
        s_hh_actor_at = nowt;
    }
    const float fade_s = (float)std::clamp(g_cfg.reload_prompt_fade_ms, 1, 2000) * 0.001f;
    static long long s_last = 0;
    float dt = s_last != 0 ? (float)std::chrono::duration<double>(clock_t_::duration(nowt - s_last)).count() : 0.0f;
    s_last = nowt;
    if (dt > 0.1f) dt = 0.1f;
    for (int k = 0; k < kHtCount; ++k) {
        HintHull& h = s_hh[k];
        const bool want = on && due == k && actor != nullptr;
        // WHAT IT OUTLINES NOW.
        API::UObject* target = nullptr;
        if (k == kHtPull) target = s_np_slide.get();
        else if (k == kHtMag || k == kHtShell) target = (s_engine_tick - s_pr_belt_mesh_tick <= 30u) ? s_pr_belt_mesh.get() : nullptr;
        else target = h.target.get();   // INSERT keeps the magazine it was made from
        // The INSERT ghost is made ahead, while the magazine is seated and still, so it records the seat.
        // Only once the weapon has been up a while and no reload of the game's is running, so the magazine is at rest
        // where it seats; a weapon with no magazine part is given up on after a few looks.
        if (k == kHtInsert && on && h.comp.get() == nullptr && s_reload == ReloadState::Idle && actor != nullptr &&
            !am_game_reloading() && nowt - s_hh_actor_at > ms_to_ticks(1500) && s_hh_ins_miss < 5 &&
            nowt - s_hh_try_at[k] > ms_to_ticks(1000)) {
            s_hh_try_at[k] = nowt;
            auto* m = hh_gun_magazine();
            if (m == nullptr) { if (++s_hh_ins_miss >= 5) s_hh_failed[k] = true; }
            else if (!hh_make(h, k, m, hh_static_mesh(m))) s_hh_failed[k] = true;
            continue;
        }
        // Gone or changed under it (a belt item redrawn, the look or thickness changed): made again when next wanted.
        if (h.comp.get() != nullptr && k != kHtInsert && (target == nullptr || h.target.get() != target)) hh_destroy(h);
        // A new look or colour is put on the hull it has; a new thickness needs it made again (the INSERT ghost only while
        // the magazine is seated, where its place can be taken again).
        if (auto* hc = h.comp.get()) {
            const int lk = std::clamp(g_cfg.reload_hint_look, 0, kHintLookCount - 1);
            if (h.look != lk || strcmp(h.color, g_cfg.reload_hint_color) != 0 || h.glow != g_cfg.reload_hint_glow) hh_style(h, hc, lk);
            if (h.thick != g_cfg.reload_hint_thick_cm && (k != kHtInsert || s_reload == ReloadState::Idle)) hh_destroy(h);
        }
        if (want && h.comp.get() == nullptr && k != kHtInsert && target != nullptr && nowt - s_hh_try_at[k] > ms_to_ticks(500)) {
            s_hh_try_at[k] = nowt;
            if (!hh_make(h, k, target, hh_static_mesh(target))) s_hh_failed[k] = true;
        }
        auto* c = h.comp.get();
        if (c == nullptr) continue;
        // THE FADE: toward 1 while wanted, toward 0 after; hidden at 0 so an idle hull costs no draw.
        const float goal = want ? 1.0f : 0.0f;
        if (h.a != goal) h.a = goal > h.a ? (std::min)(goal, h.a + dt / fade_s) : (std::max)(goal, h.a - dt / fade_s);
        const float op = h.base_op * std::clamp(g_cfg.reload_hint_alpha, 0.0f, 4.0f) * (h.a * h.a * (3.0f - 2.0f * h.a));   // smoothstep
        if (std::fabs(op - h.a_set) > 0.002f) { hh_set_opacity(h, op); h.a_set = op; }
        const bool show = h.a > 0.001f;
        if (show != h.shown) { holster_marker_show(c, show); h.shown = show; }
    }
}

} // namespace
