// ---- THE ROUND EJECT, CALIBRATED BY HAND (mode 11; user 2026-11-23: "grab an arrow component and move it ... and then
// with the thumbstick up and down I can scale the force"). Included by ReloadEngine.cpp after Engine_calib.inl.
//
// An arrow is drawn on the gun from where a racked round leaves it, pointing the way it flies, as long as it is fast. The
// off hand's grip near the arrow carries it: it keeps its place and angle in the hand, so the hand moves its start and
// turns where it points. The off stick up / down makes it faster or slower (the arrow grows and shrinks). X throws a test
// round; Y puts back the default throw; the AIM hand's trigger saves (it does not fire), to the weapon's
// chargeHandle.ejectFrom / ejectDir / ejectSpeed in halo_vr_reloads.json. Cancel from the settings menu.
//
// Everything is kept in the GUN's frame (cm forward, right, up on the drawn weapon), so the throw follows the gun the way
// it is aimed, and the arrow is attached to the gun component: the engine carries it with the gun at render rate.

namespace {   // with the declarations in ReloadEngine.cpp

TrackedObject s_ej_shaft, s_ej_head;     // the arrow: a cylinder and a cone, attached to the gun component
API::UObject* s_ej_parent = nullptr;     // the component they hang off
bool  s_ej_held = false;                 // the off hand is carrying it
Vec3  s_ej_hold_o{}, s_ej_hold_d{};      // ...its start and direction in the hand's frame (room metres), from the grab
bool  s_ej_grip_prev = false, s_ej_aim_prev = false;
long long s_ej_stick_at = 0;

double ej_len3(const double v[3]) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }

// The throw a weapon with no calibration gets (round_eject_spawn's default): from the charging handle (else the gun),
// out to the gun's right and up, plus a little straight up in the world. In the gun's frame.
bool ej_default(EjectAim* a) {
    auto* gun = reload_weapon_default_comp();
    if (gun == nullptr) return false;
    Vec3 at{};
    auto* rack = s_np_slide.get();
    if (rack == nullptr || !call_ret_vec3(rack, L"K2_GetComponentLocation", &at))
        if (!call_ret_vec3(gun, L"K2_GetComponentLocation", &at)) return false;
    Vec3 r{}, u{};
    if (!call_ret_vec3(gun, L"GetRightVector", &r) || !call_ret_vec3(gun, L"GetUpVector", &u)) return false;
    const Vec3 v{r.x * 1.2f + u.x * 1.5f, r.y * 1.2f + u.y * 1.5f, r.z * 1.2f + u.z * 1.5f + 0.5f};   // m/s, world axes
    double o[3], t[3];
    if (!ma_world_to_gun(at, o) || !ma_world_to_gun(Vec3{at.x + v.x * 10.0f, at.y + v.y * 10.0f, at.z + v.z * 10.0f}, t)) return false;
    double d[3] = {t[0] - o[0], t[1] - o[1], t[2] - o[2]};
    const double n = ej_len3(d);
    if (!(n > 1e-6)) return false;
    for (int i = 0; i < 3; ++i) { a->from[i] = o[i]; a->dir[i] = d[i] / n; }
    a->speed = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    return true;
}

API::UObject* ej_mesh(const char* path) {
    const std::string p(path);
    const std::wstring w = L"StaticMesh " + std::wstring(p.begin(), p.end());
    // LOAD FIRST (Markers.cpp's order): BasicShapes are in the paks but resident only once asked for, and a find_uobject
    // miss walks the whole object array.
    API::UObject* m = load_asset_by_path(path);
    if (m == nullptr) m = API::get()->find_uobject<API::UObject>(w.c_str());
    return m;
}

void ej_cal_hide() {
    for (TrackedObject* t : {&s_ej_shaft, &s_ej_head}) {
        if (auto* c = t->get()) ue_destroy_component(c);
        *t = TrackedObject{};
    }
    s_ej_parent = nullptr;
    s_ej_held = false;
    s_ej_cal.on = false;
}

// One piece of the arrow: placed relative to the gun component, `along` its axis (+Z of the basic shape) at `mid`.
void ej_piece(API::UObject* c, const double mid[3], const double dir[3], double thick_cm, double len_cm) {
    // The rotation that turns +Z onto dir (the shortest arc), as a rotator.
    const double ax = -dir[1], ay = dir[0];   // z x dir
    const double cz = std::clamp(dir[2], -1.0, 1.0);
    const double ang = std::acos(cz);
    const double sn = std::sqrt(ax * ax + ay * ay);
    Quat q{0.0f, 0.0f, 0.0f, 1.0f};
    if (sn > 1e-9) {
        const double h = std::sin(ang * 0.5) / sn;
        q = Quat{(float)(ax * h), (float)(ay * h), 0.0f, (float)std::cos(ang * 0.5)};
    } else if (cz < 0.0) q = Quat{1.0f, 0.0f, 0.0f, 0.0f};
    float pt = 0.0f, yw = 0.0f, rl = 0.0f;
    quat_to_rotator(q.x, q.y, q.z, q.w, &pt, &yw, &rl);
    if (auto* fn = sc_fn(c, L"K2_SetRelativeLocationAndRotation")) {
        alignas(16) uint8_t p[RIG_PARAM_BUF] = {0}; bool ok = true; const bool no = false, yes = true;
        const double rot[3] = {pt, yw, rl};
        sm_put(fn, p, sizeof(p), L"NewLocation", mid, 24, &ok);
        sm_put(fn, p, sizeof(p), L"NewRotation", rot, 24, &ok);
        sm_put(fn, p, sizeof(p), L"bSweep", &no, 1, &ok);
        sm_put(fn, p, sizeof(p), L"bTeleport", &yes, 1, &ok);
        if (ok) fn->call(c, p);
    }
    { alignas(16) uint8_t q2[64] = {0}; const double s[3] = {thick_cm / 100.0, thick_cm / 100.0, len_cm / 100.0};
      memcpy(q2, s, 24); c->call_function(L"SetRelativeScale3D", q2); }
}

// The arrow drawn from the working values: spawned and attached once, then only its relative transform changes.
void ej_draw() {
    auto* gun = reload_weapon_default_comp();
    auto* owner = API::get()->get_local_pawn(0);
    if (gun == nullptr || owner == nullptr) return;
    if (s_ej_parent != gun || s_ej_shaft.get() == nullptr || s_ej_head.get() == nullptr) {
        for (TrackedObject* t : {&s_ej_shaft, &s_ej_head}) { if (auto* c = t->get()) ue_destroy_component(c); *t = TrackedObject{}; }
        API::UObject* cyl = ej_mesh("/Engine/BasicShapes/Cylinder.Cylinder");
        API::UObject* cone = ej_mesh("/Engine/BasicShapes/Cone.Cone");
        if (cyl == nullptr || cone == nullptr) {
            static bool s_said = false;
            if (!s_said) { s_said = true; API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL round eject: arrow shapes NOT loaded (cylinder %s, cone %s)", cyl ? "ok" : "missing", cone ? "ok" : "missing"); }
            return;
        }
        auto* a = holster_marker_spawn_mesh(owner, cyl, 1.0);
        auto* b = holster_marker_spawn_mesh(owner, cone, 1.0);
        if (a == nullptr || b == nullptr) return;
        // The marker spawner makes its meshes ABSOLUTE (placed in the world): undone first, or the relative transform
        // set below is read as a world one and the arrow sits at the map's origin.
        for (API::UObject* c : {a, b}) { alignas(16) uint8_t q[64] = {0}; c->call_function(L"SetAbsolute", q); }
        const API::FName none = make_fname(L"None");
        sp_attach(a, gun, none, 0);   // KeepRelative: from here the engine carries it with the gun
        sp_attach(b, gun, none, 0);
        API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL round eject: arrow drawn on %ls", class_name_of(gun).c_str());
        holster_marker_show(a, true);
        holster_marker_show(b, true);
        s_ej_shaft.set(a); s_ej_head.set(b);
        s_ej_parent = gun;
    }
    double d[3] = {s_ej_cal.dir[0], s_ej_cal.dir[1], s_ej_cal.dir[2]};
    const double n = ej_len3(d);
    if (!(n > 1e-6)) return;
    for (double& v : d) v /= n;
    // Sizes in real cm, drawn in game cm (the gun's frame is game cm): 4 cm and 3 cm more per metre a second.
    const double game_per_real = (double)uevr_cm_per_metre() / 100.0;
    const double len = (4.0 + 3.0 * s_ej_cal.speed) * game_per_real, head = 2.5 * game_per_real;
    const double mid[3] = {s_ej_cal.from[0] + d[0] * len * 0.5, s_ej_cal.from[1] + d[1] * len * 0.5, s_ej_cal.from[2] + d[2] * len * 0.5};
    const double hmid[3] = {s_ej_cal.from[0] + d[0] * (len + head * 0.5), s_ej_cal.from[1] + d[1] * (len + head * 0.5), s_ej_cal.from[2] + d[2] * (len + head * 0.5)};
    if (auto* a = s_ej_shaft.get()) ej_piece(a, mid, d, 0.5 * game_per_real, len);
    if (auto* b = s_ej_head.get()) ej_piece(b, hmid, d, 1.6 * game_per_real, head);
}

bool cal_arm_eject() {
    if (!reload_manual_available()) { cal_panel("# Calibration needs manual reload\n*Switch on Manual reload first.*\n", true); return false; }
    if (s_reload != ReloadState::Idle || s_ma != Ma::None) { cal_panel("# Finish the reload first\n*Then arm the calibration again.*\n", true); return false; }
    const std::string key = weapon_key();
    if (key.empty()) { cal_panel("# Hold a weapon first\n*The throw is set for the weapon in your hand.*\n", true); return false; }
    const rw::Rack& r = rw_held_entry().rack;
    EjectAim a{};
    if (r.have_eject) {
        for (int i = 0; i < 3; ++i) { a.from[i] = r.eject_from[i]; a.dir[i] = r.eject_dir[i]; }
        a.speed = r.eject_speed;
    } else if (!ej_default(&a)) {
        cal_panel("# Cannot find the gun\n*Hold the weapon in view and arm the calibration again.*\n", true);
        return false;
    }
    a.on = true;
    s_ej_cal = a;
    s_cal_weapon = key;
    if (two_hand_latched()) two_hand_reset("reload calibration");
    cal_face_buttons(&s_cal_bx_prev, &s_cal_by_prev);
    s_ej_grip_prev = cal_off_grip();
    s_ej_aim_prev = s_cal_trig_aim.load(std::memory_order_relaxed);
    s_ej_held = false; s_ej_stick_at = 0;
    s_cal_moved = false;
    s_cal_mode = 11;
    s_cal_mode_pub.store(11, std::memory_order_relaxed);
    API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL armed: round eject for %s (%s)", key.c_str(), r.have_eject ? "its calibrated throw" : "the default throw");
    cal_panel_now();
    return true;
}

void cal_tick_eject() {
    { const std::string k = weapon_key(); if (!k.empty() && k != s_cal_weapon) { cal_end(false, "the weapon in your hand changed"); return; } }
    bool bx = false, by = false;
    cal_face_buttons(&bx, &by);
    const bool xpress = bx && !s_cal_bx_prev, ypress = by && !s_cal_by_prev;
    s_cal_bx_prev = bx; s_cal_by_prev = by;
    const bool grip = cal_off_grip();
    const bool gpress = grip && !s_ej_grip_prev;
    s_ej_grip_prev = grip;

    // The off hand: its pose in the room, and the arrow's start and tip in the world.
    const bool hand_ok = s_snap.poses_ok;
    const Vec3 hand_w = hand_ok ? reload_hand_world(s_snap.off, s_snap.head) : Vec3{};
    Vec3 o_w{}, t_w{};
    bool arrow_ok = false;
    {
        const double n = ej_len3(s_ej_cal.dir);
        if (n > 1e-6) {
            const double game_per_real = (double)uevr_cm_per_metre() / 100.0;
            const double len = (6.5 + 3.0 * s_ej_cal.speed) * game_per_real;
            const double tip[3] = {s_ej_cal.from[0] + s_ej_cal.dir[0] / n * len, s_ej_cal.from[1] + s_ej_cal.dir[1] / n * len,
                                   s_ej_cal.from[2] + s_ej_cal.dir[2] / n * len};
            arrow_ok = ma_gun_to_world(s_ej_cal.from, &o_w) && ma_gun_to_world(tip, &t_w);
        }
    }
    // TAKE IT: the grip with the hand within 7 cm of any point of the arrow.
    if (gpress && hand_ok && arrow_ok) {
        const float reach = 0.07f * uevr_cm_per_metre();
        const float vx = t_w.x - o_w.x, vy = t_w.y - o_w.y, vz = t_w.z - o_w.z;
        const float l2 = vx * vx + vy * vy + vz * vz;
        float k = l2 > 0.0f ? ((hand_w.x - o_w.x) * vx + (hand_w.y - o_w.y) * vy + (hand_w.z - o_w.z) * vz) / l2 : 0.0f;
        k = std::clamp(k, 0.0f, 1.0f);
        const float dx = hand_w.x - (o_w.x + vx * k), dy = hand_w.y - (o_w.y + vy * k), dz = hand_w.z - (o_w.z + vz * k);
        if (dx * dx + dy * dy + dz * dz <= reach * reach) {
            // The arrow in the hand's frame (room metres), so carrying it keeps its place and angle in the hand.
            const Vec3 o_r = reload_world_room(o_w, s_snap.head), t_r = reload_world_room(t_w, s_snap.head);
            Vec3 d_r{t_r.x - o_r.x, t_r.y - o_r.y, t_r.z - o_r.z};
            const float dn = std::sqrt(d_r.x * d_r.x + d_r.y * d_r.y + d_r.z * d_r.z);
            if (dn > 1e-6f) {
                d_r = Vec3{d_r.x / dn, d_r.y / dn, d_r.z / dn};
                const Quat iq = quat_conj(s_snap.off_q);
                s_ej_hold_o = quat_rotate(iq, Vec3{o_r.x - s_snap.off.x, o_r.y - s_snap.off.y, o_r.z - s_snap.off.z});
                s_ej_hold_d = quat_rotate(iq, d_r);
                s_ej_held = true;
                cal_panel_now();
            }
        }
    }
    if (s_ej_held && !grip) {
        s_ej_held = false; s_cal_moved = true;
        if (g_cfg.reload_vr_log)
            API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL round eject placed: from (%.1f %.1f %.1f) cm, along (%.2f %.2f %.2f), %.2f m/s",
                                 s_ej_cal.from[0], s_ej_cal.from[1], s_ej_cal.from[2], s_ej_cal.dir[0], s_ej_cal.dir[1], s_ej_cal.dir[2], s_ej_cal.speed);
        cal_panel_now();
    }
    if (s_ej_held && hand_ok) {
        const Vec3 ho = quat_rotate(s_snap.off_q, s_ej_hold_o);
        const Vec3 o_r{s_snap.off.x + ho.x, s_snap.off.y + ho.y, s_snap.off.z + ho.z};
        const Vec3 d_r = quat_rotate(s_snap.off_q, s_ej_hold_d);
        const Vec3 o2 = reload_hand_world(o_r, s_snap.head);
        const Vec3 t2 = reload_hand_world(Vec3{o_r.x + d_r.x * 0.1f, o_r.y + d_r.y * 0.1f, o_r.z + d_r.z * 0.1f}, s_snap.head);
        double go[3], gt[3];
        if (ma_world_to_gun(o2, go) && ma_world_to_gun(t2, gt)) {
            double d[3] = {gt[0] - go[0], gt[1] - go[1], gt[2] - go[2]};
            const double n = ej_len3(d);
            if (n > 1e-6) {
                for (int i = 0; i < 3; ++i) { s_ej_cal.from[i] = go[i]; s_ej_cal.dir[i] = d[i] / n; }
                cal_panel_soon();
            }
        }
    }
    // THE SPEED ON THE STICK: up faster, down slower, 0.2 to 8 m/s, 2 m/s a second at full tilt.
    {
        const float sy = s_cal_stick_y.load(std::memory_order_relaxed);
        const long long nowt = now_ticks();
        if (std::fabs(sy) > 0.2f) {
            if (s_ej_stick_at != 0) {
                float dt = (float)std::chrono::duration<double>(clock_t_::duration(nowt - s_ej_stick_at)).count();
                if (dt > 0.1f) dt = 0.1f;
                s_ej_cal.speed = std::clamp(s_ej_cal.speed + sy * dt * 2.0f, 0.2f, 8.0f);
                s_cal_moved = true;
                cal_panel_soon();
            }
            s_ej_stick_at = nowt;
        } else s_ej_stick_at = 0;
    }
    if (xpress) round_eject_spawn();   // a test round, thrown as set now
    if (ypress) {
        EjectAim a{};
        if (ej_default(&a)) { a.on = true; s_ej_cal = a; s_ej_held = false; s_cal_moved = true; cal_panel_now(); }
    }
    ej_draw();
    // SAVE on the aim hand's trigger (eaten by the XInput hook, so it does not fire).
    const bool aim = s_cal_trig_aim.load(std::memory_order_relaxed);
    const bool save = aim && !s_ej_aim_prev;
    s_ej_aim_prev = aim;
    if (!save || s_ej_held) return;
    const EjectAim a = s_ej_cal;
    char b[200];
    sprintf_s(b, sizeof(b), "## From forward %.1f, right %.1f, up %.1f cm, at %.1f m/s\n", a.from[0], a.from[1], a.from[2], a.speed);
    cal_save_ma([&](rw::Weapon& e) {
        e.rack.have_eject = true;
        for (int i = 0; i < 3; ++i) { e.rack.eject_from[i] = (float)a.from[i]; e.rack.eject_dir[i] = (float)a.dir[i]; }
        e.rack.eject_speed = a.speed;
    }, "chargeHandle.ejectFrom", std::string("# Round eject saved\n") + b);
}

void cal_panel_eject() {
    const std::string Side = g_cfg.aim_left_hand ? "Right" : "Left";
    const std::string Aim = g_cfg.aim_left_hand ? "Left" : "Right";
    const std::string fx = g_cfg.aim_left_hand ? "A" : "X", fy = g_cfg.aim_left_hand ? "B" : "Y";
    std::string md = "# Round eject: " + cal_weapon_name(s_cal_weapon) + "\n";
    md += s_ej_held ? "## Carrying it: let go to place it\n" : (s_cal_moved ? "## Moved. Again, or save\n" : "## Grab the arrow and move it\n");
    char b[200];
    sprintf_s(b, sizeof(b), "- *Now: from forward %.1f, right %.1f, up %.1f cm; %.1f m/s*\n", s_ej_cal.from[0], s_ej_cal.from[1], s_ej_cal.from[2], s_ej_cal.speed);
    md += b;
    md += "- **" + Side + " grip on the arrow**: carry it; it turns with your hand\n";
    md += "- **" + Side + " stick up / down**: faster / slower (the arrow grows / shrinks)\n";
    md += "- **" + fx + "**: throw a test round; **" + fy + "**: back to the default throw\n";
    md += "- **" + Aim + " trigger**: save (it does not fire)\n";
    md += "\n*The arrow starts where the round leaves the gun and points the way it flies. Cancel from the settings menu. "
          "Saved for this weapon only, in halo_vr_reloads.json.*\n";
    cal_panel(md, false);
}

}  // namespace
