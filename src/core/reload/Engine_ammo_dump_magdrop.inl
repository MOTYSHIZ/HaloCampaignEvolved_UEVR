// core reload engine (runs while reloadvr or slidevr is on): the rounds-loaded probe (wpnammodump) and the dropped magazine (magdrop).
// Textual fragment, included by core/reload/ReloadEngine.cpp in its anonymous namespace, after the rack. Moved verbatim; not compiled on its own.
// ---- WPNAMMODUMP (dev): which field of the weapon object is ROUNDS LOADED? Every tick the
// first 0x400 bytes of the resolved weapon object are compared to the previous tick as 16-bit
// words; a word that dropped by exactly one is logged with its offset. Firing a few rounds
// names the counter (and possibly a mirror or two); a game reload shows it jump back up.
// The rack's live-round eject is one write to that field.
void wpn_ammo_dump_tick() {
#if HALO_VR_DEV
    if (!g_cfg.wpn_ammo_dump) return;
    // SMALL INTEGERS, AT THE SHOT. The first pass flagged 16246 -> 16245: the high halves of
    // floats ticking, not a round count. A magazine counter is a small number that drops by one
    // within a few ticks of the trigger, so: values under 2000, and only while the player's
    // fire stamp is fresh. Span widened past the node block (+0x344 on the pistol).
    constexpr int SPAN = 0x800;
    static uint16_t  s_prev[SPAN / 2];
    static uintptr_t s_obj = 0;
    static bool      s_have = false;
    static int       s_lines = 0;
    const uintptr_t obj = g_wpn_obj_ptr.load(std::memory_order_relaxed);
    if (obj == 0 || IsBadReadPtr((const void*)obj, SPAN)) { s_have = false; return; }
    if (obj != s_obj) { s_obj = obj; s_have = false; }
    const uint16_t* cur = reinterpret_cast<const uint16_t*>(obj);
    const long long since_fire = now_ticks() - g_ft_fire_at.load(std::memory_order_relaxed);
    const bool fresh = since_fire >= 0 && since_fire < ms_to_ticks(150);
    if (s_have) {
        for (int i = 0; i < SPAN / 2 && s_lines < 120; ++i) {
            if (fresh && s_prev[i] < 2000 && cur[i] + 1 == s_prev[i]) {
                ++s_lines;
                API::get()->log_info("[Halo-CampE-UEVR] WPNAMMO: +0x%03X u16 %u -> %u (at the shot)", (unsigned)(i * 2), s_prev[i], cur[i]);
            }
            // A RELOAD refills: the loaded counter jumps UP by several; the total does not move.
            if (s_prev[i] < 2000 && cur[i] < 2000 && cur[i] >= s_prev[i] + 2 && cur[i] - s_prev[i] <= 200) {
                ++s_lines;
                API::get()->log_info("[Halo-CampE-UEVR] WPNAMMO: +0x%03X u16 %u -> %u (jump up)", (unsigned)(i * 2), s_prev[i], cur[i]);
            }
        }
    }
    // NAMED CANDIDATES, ANY CHANGE, ANY TIME. +0x2BE went 12 -> 11 at a shot (the CE pistol
    // holds 12) and the +1 of a topped-up reload never clears the jump filter above; the two
    // counters named before it (+0x236, +0x29E) count DOWN every tick, not per shot.
    if (s_have) {
        static const int kWatch[] = {0x2BC, 0x2BE, 0x2C0, 0x2C8, 0x2CA, 0x2CC};
        static int s_wl = 0;
        for (int off : kWatch) {
            const int i = off / 2;
            if (cur[i] != s_prev[i] && s_wl < 300) {
                ++s_wl;
                API::get()->log_info("[Halo-CampE-UEVR] WPNAMMO watch +0x%03X: %u -> %u", (unsigned)off, s_prev[i], cur[i]);
            }
        }
    }
    memcpy(s_prev, cur, sizeof(s_prev));
    s_have = true;
#endif
}

// ---- THE DROPPED MAGAZINE (magdrop). On the reload press the gun's own magazine is hidden;
// a copy of its mesh is spawned in its place, detached from the weapon, given collision and
// physics, and falls. Removed after magdrop_ms. Pure presentation: the game's reload is
// untouched. Sequence matters: place, detach (keep world), collision profile, collision on,
// simulate -- a component that simulates while attached fights its parent every frame.
TrackedObject s_magdrop, s_magdrop_proxy;
long long     s_magdrop_at = 0;
API::UObject* sp_drop_proxy_for(API::UObject* m, bool attach, XformD* bw_out);   // defined with the parts code below
void drop_body_launch(API::UObject* body, const Vec3& at, bool from_hand, double* v_out, double* w_out);
void drop_clear_passable(const Vec3& at);
void drop_body_set_vel(API::UObject* body, const double v[3], const double w[3]);
// THE MAGAZINE FOLLOWS ITS BOX, NOT ATTACHED TO IT. Attached, it kept whatever offset the box had at that instant, and the
// box was found simulating from the map origin while every readback at the drop said it was in place (log 2026-11-24:
// the magazine swung off hundreds of metres; CLAUDE.md "SPAWNED COMPONENTS"). Now the magazine is put where the box is,
// at its offset from the box's INTENDED place, every rendered frame (reload_drop_frame); and a box found far from where
// it was dropped in its first moments is put back, with its velocities, up to three times -- then let go, the magazine
// falling on its own.
bool     s_md_follow = false;
XformD   s_md_bw{};                       // where the box was put
Vec3     s_md_rel_p{};                    // the magazine in the box's frame (UE cm)
Quat     s_md_rel_q{0.0f, 0.0f, 0.0f, 1.0f};
double   s_md_scale[3] = {1.0, 1.0, 1.0};
double   s_md_v[3] = {0.0, 0.0, 0.0}, s_md_w[3] = {0.0, 0.0, 0.0};
int      s_md_tries = 0;
bool     s_md_said = false;
void mag_drop_spawn_at(const Vec3* at, const Quat* at_q);
void mag_drop_spawn() { mag_drop_spawn_at(nullptr, nullptr); }
// From where the gun's magazine is, or (at != null) from a place of the caller's: a spent magazine let go of in the hand.
void mag_drop_spawn_at(const Vec3* at, const Quat* at_q) {
    if (!g_cfg.mag_drop) return;
    auto* mc = s_mag_hidden.get();
    if (mc == nullptr) return;
    auto** pm = mc->get_property_data<API::UObject*>(L"StaticMesh");
    if (pm == nullptr || IsBadReadPtr(pm, sizeof(void*)) || *pm == nullptr) return;
    Vec3 loc{}, rot{}, scl{1.0f, 1.0f, 1.0f};
    if (!call_ret_vec3(mc, L"K2_GetComponentLocation", &loc)) return;
    call_ret_vec3(mc, L"K2_GetComponentRotation", &rot);
    if (at != nullptr) {
        loc = *at;
        if (at_q != nullptr) quat_to_rotator(at_q->x, at_q->y, at_q->z, at_q->w, &rot.x, &rot.y, &rot.z);
    }
    call_ret_vec3(mc, L"K2_GetComponentScale", &scl);
    if (s_mag_hid_mode == 3) {   // hidden by scale: the drop takes the magazine's own size
        scl.x = (float)(scl.x / 0.001 * s_mag_hid_scale[0]);
        scl.y = (float)(scl.y / 0.001 * s_mag_hid_scale[1]);
        scl.z = (float)(scl.z / 0.001 * s_mag_hid_scale[2]);
    }
    auto* owner = API::get()->get_local_pawn(0);
    if (owner == nullptr) return;
    // A previous drop still falling is destroyed first, its box with it; one at a time keeps this cheap.
    if (auto* old = s_magdrop.get()) { alignas(16) uint8_t p[64] = {0}; ue_destroy_component(old); }
    if (auto* ob = s_magdrop_proxy.get()) ue_destroy_component(ob);
    s_magdrop = TrackedObject{}; s_magdrop_proxy = TrackedObject{}; s_md_follow = false;
    auto* m = holster_marker_spawn_mesh(owner, *pm, (double)(scl.x > 0.01f ? scl.x : 1.0f));
    if (m == nullptr) return;
    // TWO-CLOCKS: none -- the spawn point of a detached physics drop, placed once; physics moves it after
    holster_marker_place_rot(m, loc, rot.x, rot.y, rot.z);
    holster_marker_show(m, true);
    { alignas(16) uint8_t p[64] = {0}; p[0] = 1; p[1] = 1; p[2] = 1; p[3] = 0;   // KeepWorld x3, no modify
      m->call_function(L"K2_DetachFromComponent", p); }
    { alignas(16) uint8_t p[64] = {0}; API::FName nm = make_fname(L"PhysicsActor");
      memcpy(p, &nm, sizeof(int32_t) * 2); p[8] = 1;   // bUpdateOverlaps
      m->call_function(L"SetCollisionProfileName", p); }
    { alignas(16) uint8_t p[64] = {0}; p[0] = 3;   // ECollisionEnabled::QueryAndPhysics
      m->call_function(L"SetCollisionEnabled", p); }
    API::UObject* body = nullptr;   // the component that simulates
    if (g_cfg.slide_part_dropmode == 1) {
        { alignas(16) uint8_t p[64] = {0}; m->call_function(L"SetAbsolute", p); }   // follow the parent again
        XformD bw{};
        if (auto* box = sp_drop_proxy_for(m, /*attach=*/false, &bw)) {
            s_magdrop_proxy.set(box); body = box;
            XformD mw{};
            if (sc_component_world(m, &mw)) {
                const Quat qb = quat_normalize(Quat{(float)bw.qx, (float)bw.qy, (float)bw.qz, (float)bw.qw});
                const Quat qm = quat_normalize(Quat{(float)mw.qx, (float)mw.qy, (float)mw.qz, (float)mw.qw});
                s_md_rel_p = quat_rotate(quat_conj(qb), Vec3{(float)(mw.tx - bw.tx), (float)(mw.ty - bw.ty), (float)(mw.tz - bw.tz)});
                s_md_rel_q = quat_mul(quat_conj(qb), qm);
                s_md_scale[0] = mw.sx; s_md_scale[1] = mw.sy; s_md_scale[2] = mw.sz;
                s_md_bw = bw; s_md_tries = 0; s_md_said = false;
                s_md_follow = true;
                for (int i = 0; i < 3; ++i) { s_md_v[i] = 0.0; s_md_w[i] = 0.0; }
            }
            // A magazine more than a metre from its box would swing on that arm as the box turns: it falls on its own.
            const float rl = std::sqrt(s_md_rel_p.x * s_md_rel_p.x + s_md_rel_p.y * s_md_rel_p.y + s_md_rel_p.z * s_md_rel_p.z);
            if (!s_md_follow || rl > 100.0f) {
                if (g_cfg.reload_vr_log)
                    API::get()->log_info("[Halo-CampE-UEVR] RELOAD drop box %.0f cm from the magazine: not used, it falls on its own", rl);
                ue_destroy_component(box); s_magdrop_proxy = TrackedObject{}; s_md_follow = false; body = nullptr;
            }
        }
    }
    if (body == nullptr) {   // no proxy asked for, or none could be put where the magazine is: it falls on its own
        alignas(16) uint8_t p[64] = {0}; p[0] = 1;
        m->call_function(L"SetSimulatePhysics", p);
        body = m;
    }
    // Let go of by the hand, it is thrown as the hand moved; fallen from the gun, it carries the gun's motion.
    drop_body_launch(body, loc, at != nullptr, s_md_v, s_md_w);
    s_magdrop.set(m);
    s_magdrop_at = now_ticks();
    if (g_cfg.reload_vr_log) API::get()->log_info("[Halo-CampE-UEVR] RELOAD mag dropped at (%.0f %.0f %.0f), scale %.2f", loc.x, loc.y, loc.z, scl.x);
}
// THE EJECTED ROUND (rackeject): a copy of the gun's own cartridge part (its *_bullet* mesh, the rounds shown on the gun,
// am_bullets_tick) is thrown out from the charging handle or slide -- by the ejection port -- out to the gun's side and up,
// as a round flies from a racked gun; dropped from where the rounds sit, inside the gun, it fell straight down unseen.
// A gun with no cartridge part throws the mesh its entry names (chargeHandle.ejectRound, the Sniper Rifle), loaded when
// the weapon comes up (round_eject_prepare) so the rack never waits on a load. With neither, nothing is seen; the count
// still drops.
// SEVERAL IN THE AIR: a rack worked back and forth ejects a round on every stroke (user 2026-11-23), so each lives its
// own mag_drop_ms; the oldest goes when a fifth is thrown.
constexpr int kRoundDrops = 4;
TrackedObject s_rounddrop[kRoundDrops];
long long     s_rounddrop_at[kRoundDrops] = {};
TrackedObject s_round_mesh;          // the entry's ejectRound mesh for the weapon in hand
std::string   s_round_mesh_path;     // ...and the path it was loaded for ("" = none wanted)
// Called when the weapon in hand changes: find (or load) its ejectRound mesh now, at the swap, never at the rack.
// Once per weapon actor and path: a failed load is not retried until either changes (a blocking load every tick would
// be a hitch every tick).
// WHAT A ROUND MESH IS MADE OF (reloadvrlog, once a session, when the Magnum first comes up): its sections, the
// material in each slot and its size, read off the asset. Answers whether the Magnum's two-round piece could have one
// round hidden (a section each) and whether the pistol casing hides a bullet tip (a section the effect never shows).
void round_mesh_probe(const char* path) {
    API::UObject* m = load_asset_by_path(path);
    if (m == nullptr) { API::get()->log_info("[Halo-CampE-UEVR] RELOAD mesh probe %s: NOT LOADED", path); return; }
    int32_t sections = -1;
    if (auto* fn = m->get_class() != nullptr ? m->get_class()->find_function(L"GetNumSections") : nullptr) {
        alignas(16) uint8_t q[64] = {0};
        bool ok = true; const int32_t lod = 0;
        sm_put(fn, q, sizeof(q), L"InLOD", &lod, sizeof(lod), &ok);
        if (ok && (size_t)fn->get_properties_size() <= sizeof(q)) {
            m->process_event(fn, q);
            if (auto* rp = fn->find_property(L"ReturnValue")) sections = *reinterpret_cast<int32_t*>(q + rp->get_offset());
        }
    }
    double box[6] = {0, 0, 0, 0, 0, 0};
    if (auto* fn = m->get_class() != nullptr ? m->get_class()->find_function(L"GetBoundingBox") : nullptr) {
        alignas(16) uint8_t q[128] = {0};
        if ((size_t)fn->get_properties_size() <= sizeof(q)) {
            m->process_event(fn, q);
            if (auto* rp = fn->find_property(L"ReturnValue")) memcpy(box, q + rp->get_offset(), sizeof(box));
        }
    }
    std::string mats;
    if (auto* fn = m->get_class() != nullptr ? m->get_class()->find_function(L"GetMaterial") : nullptr) {
        for (int32_t i = 0; i < 8; ++i) {
            alignas(16) uint8_t q[64] = {0};
            bool ok = true;
            sm_put(fn, q, sizeof(q), L"MaterialIndex", &i, sizeof(i), &ok);
            if (!ok || (size_t)fn->get_properties_size() > sizeof(q)) break;
            m->process_event(fn, q);
            auto* rp = fn->find_property(L"ReturnValue");
            API::UObject* mat = rp != nullptr ? *reinterpret_cast<API::UObject**>(q + rp->get_offset()) : nullptr;
            if (mat == nullptr) break;
            const std::wstring nm = mat->get_fname() != nullptr ? mat->get_fname()->to_string() : L"?";
            mats += (i ? ", " : "") + std::to_string(i) + "=" + std::string(nm.begin(), nm.end());
        }
    }
    API::get()->log_info("[Halo-CampE-UEVR] RELOAD mesh probe %s: %d section(s) at LOD0; materials [%s]; box (%.2f %.2f %.2f) to (%.2f %.2f %.2f) cm",
                         path, (int)sections, mats.c_str(), box[0], box[1], box[2], box[3], box[4], box[5]);
}
void round_eject_prepare(API::UObject* actor) {
    if (g_cfg.reload_vr_log && actor != nullptr) {
        static bool s_probed = false;
        static API::UObject* s_looked = nullptr;   // the name is read once per weapon, not every tick
        if (!s_probed && actor != s_looked && (s_looked = actor, class_name_of(actor).find(L"Magnum") != std::wstring::npos)) {
            s_probed = true;
            round_mesh_probe("/Game/weapons/Pistol/magnum/Default/Mesh/Nanite/SM_Magnum_Bullet_Default.SM_Magnum_Bullet_Default");
            round_mesh_probe("/Game/FX/Meshes/weapons/ShellCasings/SM_ShellCasing_Pistol.SM_ShellCasing_Pistol");
#if HALO_VR_DEV
            // Rounds seen in an EMPTY magazine, in the hand and on a gun fired dry, while the round part above was hidden
            // (user 2026-11-27): whether the magazine mesh carries rounds of its own, in a section of their own.
            round_mesh_probe("/Game/Weapons/Pistol/magnum/Default/Mesh/Nanite/SM_Magnum_Magazine_Default.SM_Magnum_Magazine_Default");
#endif
        }
    }
    static API::UObject* s_for = nullptr;
    const std::string& want = rw_held().rack.eject_round;
    if (actor == s_for && want == s_round_mesh_path) return;
    s_for = actor;
    s_round_mesh_path = want;
    s_round_mesh = TrackedObject{};
    if (want.empty()) return;
    // By path alone: LoadAsset_Blocking hands back a resident mesh at once. A find_uobject first is a full object-array
    // walk on a miss (~170 ms), at every weapon swap (Fable review 2026-11-24).
    API::UObject* m = load_asset_by_path(want.c_str());
    if (m != nullptr) s_round_mesh.set(m);
    if (g_cfg.reload_vr_log || m == nullptr)
        API::get()->log_info("[Halo-CampE-UEVR] RELOAD ejected-round mesh %s: %s", m != nullptr ? "ready" : "NOT FOUND (a rack ejects nothing to see)", want.c_str());
}
// THE CALIBRATED THROW (chargeHandle.ejectFrom / ejectDir / ejectSpeed), in the gun's frame. The round-eject
// calibration (Engine_eject_cal.inl) puts its live values here while it runs, so a test round flies as set now.
struct EjectAim { bool on = false; double from[3] = {0, 0, 0}; double dir[3] = {0, 0, 1}; float speed = 2.0f; };
EjectAim s_ej_cal;
bool ma_gun_world(XformD* gx);
Vec3 ma_gun_vec(const XformD& gx, const float v[3]);
bool ma_gun_to_world(const double l[3], Vec3* w);
bool eject_aim_now(EjectAim* out) {
    if (s_ej_cal.on) { *out = s_ej_cal; return true; }
    const rw::Rack& r = rw_held().rack;
    if (!r.have_eject) return false;
    for (int i = 0; i < 3; ++i) { out->from[i] = r.eject_from[i]; out->dir[i] = r.eject_dir[i]; }
    out->speed = r.eject_speed;
    return true;
}
void round_eject_spawn() {
    if (!g_cfg.mag_drop) return;
    API::UObject* mesh = nullptr;
    Vec3 loc{}, rot{}, scl{1.0f, 1.0f, 1.0f};
    bool have_loc = false;
    // WHAT THE GUN'S ROUND PART IS MADE OF, once per mesh (logged with reloadvrlog): how many material slots it has and how
    // big it is. A part showing two rounds with a slot each could have one hidden to throw a single round of its own.
    if (s_am_bul.n > 0 && g_cfg.reload_vr_log) {
        static API::UObject* s_said_mesh = nullptr;
        if (auto* part = s_am_bul.parts[0].get()) {
            auto** pm = part->get_property_data<API::UObject*>(L"StaticMesh");
            API::UObject* pmesh = (pm != nullptr && !IsBadReadPtr(pm, sizeof(void*))) ? *pm : nullptr;
            if (pmesh != nullptr && pmesh != s_said_mesh) {
                s_said_mesh = pmesh;
                alignas(16) uint8_t q[64] = {0};
                part->call_function(L"GetNumMaterials", q);
                const int32_t nmat = *reinterpret_cast<int32_t*>(q);
                alignas(16) uint8_t b[RIG_PARAM_BUF] = {0};
                part->call_function(L"K2_GetComponentBounds", b);
                const double* bo = reinterpret_cast<const double*>(b);
                API::get()->log_info("[Halo-CampE-UEVR] RELOAD round part %ls: %d material slot(s), bounds extent (%.2f %.2f %.2f) cm",
                                     pmesh->get_full_name().c_str(), (int)nmat, bo[3], bo[4], bo[5]);
            }
        }
    }
    // The entry's own round first: the Magnum's round part shows the TWO rounds at the top of its magazine.
    // ITS MATERIAL TOO: the weapon sets the part's material at run time, and a copy left on the mesh's own came out
    // untextured (user 2026-11-23).
    API::UObject* part_mat = nullptr;
    if (s_am_bul.n > 0 && s_round_mesh.get() == nullptr) {
        if (auto* part = s_am_bul.parts[0].get()) {
            auto** pm = part->get_property_data<API::UObject*>(L"StaticMesh");
            if (pm != nullptr && !IsBadReadPtr(pm, sizeof(void*)) && *pm != nullptr && call_ret_vec3(part, L"K2_GetComponentLocation", &loc)) {
                mesh = *pm; have_loc = true;
                part_mat = sp_get_material(part, 0);
                call_ret_vec3(part, L"K2_GetComponentRotation", &rot);
                call_ret_vec3(part, L"K2_GetComponentScale", &scl);
            }
        }
    }
    auto* gun = reload_weapon_default_comp();
    if (mesh == nullptr && (mesh = s_round_mesh.get()) != nullptr) {
        const float k = rw_held().rack.eject_round_scale;
        scl = Vec3{k, k, k};
        if (gun != nullptr) { have_loc = call_ret_vec3(gun, L"K2_GetComponentLocation", &loc); call_ret_vec3(gun, L"K2_GetComponentRotation", &rot); }
    }
    EjectAim aim{};
    const bool aimed = eject_aim_now(&aim);
    if (aimed) { Vec3 at{}; if (ma_gun_to_world(aim.from, &at)) { loc = at; have_loc = true; } }
    else { Vec3 at{}; auto* rack = s_np_slide.get(); if (rack != nullptr && call_ret_vec3(rack, L"K2_GetComponentLocation", &at)) { loc = at; have_loc = true; } }
    if (mesh == nullptr || !have_loc) {
        if (g_cfg.reload_vr_log) API::get()->log_info("[Halo-CampE-UEVR] RELOAD rack ejected a round with nothing to show (%s)", mesh == nullptr ? "no round part and no ejectRound mesh" : "no place to throw it from");
        return;
    }
    auto* owner = API::get()->get_local_pawn(0);
    if (owner == nullptr) return;
    // The free slot, else the oldest.
    int slot = 0;
    for (int i = 0; i < kRoundDrops; ++i) {
        if (s_rounddrop[i].get() == nullptr) { slot = i; break; }
        if (s_rounddrop_at[i] < s_rounddrop_at[slot]) slot = i;
    }
    if (auto* old = s_rounddrop[slot].get()) ue_destroy_component(old);
    s_rounddrop[slot] = TrackedObject{}; s_rounddrop_at[slot] = 0;
    auto* m = holster_marker_spawn_mesh(owner, mesh, (double)(scl.x > 0.01f ? scl.x : 1.0f));
    if (m == nullptr) return;
    if (part_mat != nullptr) sp_set_material(m, 0, part_mat);
    // TWO-CLOCKS: none -- the spawn point of a detached physics round, placed once; physics moves it after
    holster_marker_place_rot(m, loc, rot.x, rot.y, rot.z);
    holster_marker_show(m, true);
    { alignas(16) uint8_t p[64] = {0}; p[0] = 1; p[1] = 1; p[2] = 1; p[3] = 0;   // KeepWorld x3, no modify
      m->call_function(L"K2_DetachFromComponent", p); }
    { alignas(16) uint8_t p[64] = {0}; API::FName nm = make_fname(L"PhysicsActor");
      memcpy(p, &nm, sizeof(int32_t) * 2); p[8] = 1;
      m->call_function(L"SetCollisionProfileName", p); }
    { alignas(16) uint8_t p[64] = {0}; p[0] = 3; m->call_function(L"SetCollisionEnabled", p); }   // QueryAndPhysics
    // It starts by the charging handle, in the hands and usually inside the player's capsule: blocking Pawn there would
    // have depenetration throw it anywhere. A spent round has no business hitting the player anyway.
    { alignas(16) uint8_t p[64] = {0}; p[0] = 2 /* ECC_Pawn */; p[1] = 0 /* ECR_Ignore */;
      m->call_function(L"SetCollisionResponseToChannel", p); }
    drop_clear_passable(loc);
    { alignas(16) uint8_t p[64] = {0}; p[0] = 1; m->call_function(L"SetSimulatePhysics", p); }
    // THROWN: out to the gun's right and up, about 1.2 m/s and 1.5 m/s in real units (UE cm through the player's world
    // scale). The weapon's Default mesh has UE +Y as the gun's right and +Z its up (the slide zone reads the drawn
    // weapon's axes the same way, Engine_rack.inl zone_snap 2).
    // CALIBRATED, it goes along ejectDir on the gun at ejectSpeed instead.
    if (gun != nullptr) {
        Vec3 r{}, u{};
        auto* cls = m->get_class();
        auto* fn = cls != nullptr ? cls->find_function(L"SetPhysicsLinearVelocity") : nullptr;
        bool have_v = false;
        double v[3] = {0.0, 0.0, 0.0};
        const double cm = (double)uevr_cm_per_metre();
        XformD gx{};
        if (aimed && ma_gun_world(&gx)) {
            const float d[3] = {(float)aim.dir[0], (float)aim.dir[1], (float)aim.dir[2]};
            const Vec3 w = ma_gun_vec(gx, d);
            const double n = std::sqrt((double)w.x * w.x + (double)w.y * w.y + (double)w.z * w.z);
            if (n > 1e-6) { for (int i = 0; i < 3; ++i) v[i] = (i == 0 ? w.x : i == 1 ? w.y : w.z) / n * aim.speed * cm; have_v = true; }
        }
        if (!have_v && call_ret_vec3(gun, L"GetRightVector", &r) && call_ret_vec3(gun, L"GetUpVector", &u)) {
            v[0] = (r.x * 1.2 + u.x * 1.5) * cm; v[1] = (r.y * 1.2 + u.y * 1.5) * cm; v[2] = (r.z * 1.2 + u.z * 1.5 + 0.5) * cm;
            have_v = true;
        }
        // ...ON TOP OF THE GUN'S OWN MOTION where the round leaves it (reloadejectinherit): the throw above is measured
        // from the gun, so a round racked out while running or falling leaves the port as it would from a still gun.
        if (have_v && g_cfg.reload_eject_inherit > 0.0f) {
            double gv[3] = {0.0, 0.0, 0.0};
            if (hand_motion_at(true, loc, g_cfg.reload_eject_inherit, g_cfg.reload_eject_inherit, gv, nullptr))
                for (int i = 0; i < 3; ++i) v[i] += gv[i];
        }
        if (fn != nullptr && have_v) {
            alignas(16) uint8_t q[RIG_PARAM_BUF] = {0};
            bool ok = true;
            sm_put(fn, q, sizeof(q), L"NewVel", v, sizeof(v), &ok);
            if (ok && std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2])) m->process_event(fn, q);
        }
    }
    s_rounddrop[slot].set(m);
    s_rounddrop_at[slot] = now_ticks();
    if (g_cfg.reload_vr_log) API::get()->log_info("[Halo-CampE-UEVR] RELOAD round ejected by the rack at (%.0f %.0f %.0f)%s", loc.x, loc.y, loc.z,
                                                  s_am_bul.n > 0 ? "" : " (the entry's ejectRound mesh)");
}
void mag_drop_tick() {
    // HEAVIER THAN THE WORLD (rackejectgravity, user 2026-11-23: "1.5x the gravity"): the extra pull added to each round's
    // velocity every tick, so it holds whatever the physics rate is. The world's own gravity is 980 game cm/s^2.
    {
        static long long s_grav_at = 0;
        const long long nowt = now_ticks();
        float dt = s_grav_at != 0 ? (float)std::chrono::duration<double>(clock_t_::duration(nowt - s_grav_at)).count() : 0.0f;
        s_grav_at = nowt;
        if (dt > 0.1f) dt = 0.1f;
        const float extra = std::clamp(g_cfg.rack_eject_gravity, 0.0f, 5.0f) - 1.0f;
        if (dt > 0.0f && std::fabs(extra) > 1e-3f)
            for (int i = 0; i < kRoundDrops; ++i) {
                auto* r = s_rounddrop[i].get();
                if (r == nullptr) continue;
                auto* cls = r->get_class();
                auto* fn = cls != nullptr ? cls->find_function(L"SetPhysicsLinearVelocity") : nullptr;
                if (fn == nullptr) continue;
                const double dv[3] = {0.0, 0.0, -980.0 * extra * dt};
                const bool add = true;
                alignas(16) uint8_t q[RIG_PARAM_BUF] = {0};
                bool ok = true;
                sm_put(fn, q, sizeof(q), L"NewVel", dv, sizeof(dv), &ok);
                sm_put(fn, q, sizeof(q), L"bAddToCurrent", &add, 1, &ok);
                if (ok) r->process_event(fn, q);
            }
    }
    for (int i = 0; i < kRoundDrops; ++i) {
        if (s_rounddrop_at[i] != 0 && now_ticks() - s_rounddrop_at[i] >= ms_to_ticks(g_cfg.mag_drop_ms)) {
            if (auto* r = s_rounddrop[i].get()) ue_destroy_component(r);
            s_rounddrop[i] = TrackedObject{}; s_rounddrop_at[i] = 0;
        }
    }
    if (s_magdrop_at == 0) return;
    // A BOX FAR FROM WHERE IT WAS PUT in its first half second (the origin, hundreds of metres off) is put back with its
    // velocities; three times, then let go and the magazine falls on its own.
    if (s_md_follow && now_ticks() - s_magdrop_at < ms_to_ticks(600)) {
        auto* b = s_magdrop_proxy.get();
        Vec3 bp{};
        if (b != nullptr && call_ret_vec3(b, L"K2_GetComponentLocation", &bp)) {
            const double dx = bp.x - s_md_bw.tx, dy = bp.y - s_md_bw.ty, dz = bp.z - s_md_bw.tz;
            const double d = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (d > 1500.0) {
                ++s_md_tries;
                if (s_md_tries <= 3) {
                    sp_box_place(b, s_md_bw, "found far from its drop");
                    drop_body_set_vel(b, s_md_v, s_md_w);
                } else if (auto* m = s_magdrop.get()) {
                    s_md_follow = false;
                    ue_destroy_component(b); s_magdrop_proxy = TrackedObject{};
                    { alignas(16) uint8_t p[64] = {0}; p[0] = 1; m->call_function(L"SetSimulatePhysics", p); }
                    drop_body_set_vel(m, s_md_v, s_md_w);
                }
                if (g_cfg.reload_vr_log)
                    API::get()->log_info("[Halo-CampE-UEVR] RELOAD drop box %.0f cm from where it was put (try %d): %s", d, s_md_tries,
                                         s_md_tries <= 3 ? "put back" : "let go, the magazine falls on its own");
            }
        }
    }
#if HALO_VR_DEV
    // WHERE THE DROP GOES (reloadvrlog): its place, whether it simulates and whether it shows, at 0.1, 0.5 and 1.5 s --
    // tells a magazine that fell through the floor from one flung away or one that never showed.
    if (g_cfg.reload_vr_log) {
        static long long s_for = 0; static int s_step = 0;
        if (s_for != s_magdrop_at) { s_for = s_magdrop_at; s_step = 0; }
        const int marks[3] = {100, 500, 1500};
        if (s_step < 3 && now_ticks() - s_magdrop_at >= ms_to_ticks(marks[s_step])) {
            auto* m = s_magdrop.get(); auto* b = s_magdrop_proxy.get();
            Vec3 mp{}, bp{}; const bool mok = m && call_ret_vec3(m, L"K2_GetComponentLocation", &mp);
            const bool bok = b && call_ret_vec3(b, L"K2_GetComponentLocation", &bp);
            auto flag = [](API::UObject* o, const wchar_t* fn) -> int {
                if (o == nullptr) return -1;
                auto* f = o->get_class() ? o->get_class()->find_function(fn) : nullptr;
                auto* rv = f ? f->find_property(L"ReturnValue") : nullptr;
                if (rv == nullptr) return -1;
                alignas(16) uint8_t q[64] = {0}; o->process_event(f, q); return q[rv->get_offset()] != 0 ? 1 : 0; };
            API::get()->log_info("[Halo-CampE-UEVR] RELOAD drop +%d ms: mesh %s(%.0f %.0f %.0f) visible %d sim %d | body %s(%.0f %.0f %.0f) sim %d",
                                 marks[s_step], mok ? "" : "gone ", mp.x, mp.y, mp.z, flag(m, L"IsVisible"), flag(m, L"IsSimulatingPhysics"),
                                 bok ? "" : "none ", bp.x, bp.y, bp.z, flag(b, L"IsSimulatingPhysics"));
            ++s_step;
        }
    }
#endif
    if (now_ticks() - s_magdrop_at < ms_to_ticks(g_cfg.mag_drop_ms)) return;
    if (auto* m = s_magdrop.get()) ue_destroy_component(m);
    if (auto* b = s_magdrop_proxy.get()) ue_destroy_component(b);
    s_magdrop = TrackedObject{}; s_magdrop_proxy = TrackedObject{}; s_md_follow = false;
    s_magdrop_at = 0;
}

// Everything dropped goes now, for an engine switching off: mag_drop_tick, which would expire them, no longer
// runs, and reload_drop_frame would otherwise keep moving a dropped magazine every rendered frame.
void mag_drop_release() {
    if (auto* m = s_magdrop.get()) ue_destroy_component(m);
    if (auto* b = s_magdrop_proxy.get()) ue_destroy_component(b);
    s_magdrop = TrackedObject{}; s_magdrop_proxy = TrackedObject{}; s_md_follow = false;
    s_magdrop_at = 0;
    for (int i = 0; i < kRoundDrops; ++i) {
        if (auto* r = s_rounddrop[i].get()) ue_destroy_component(r);
        s_rounddrop[i] = TrackedObject{}; s_rounddrop_at[i] = 0;
    }
}
