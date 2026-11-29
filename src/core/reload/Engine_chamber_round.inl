// ---- THE CHAMBERED ROUND, SHOWN (chargeHandle.chamberRound; user 2026-11-23: "show the magnum's chambered round for
// press checks"). Included by ReloadEngine.cpp after Engine_eject_cal.inl.
//
// A weapon whose entry has a chamberRound shows a copy of its ejected round (chargeHandle.ejectRound: the Magnum's own
// casing) in the chamber while the player's count has a round there. It is ATTACHED to the gun component, so the engine
// carries it with the gun at render rate, and the slide covers it until a press check opens the port. The Magnum no
// longer uses it: its press check lifts the gun's own round part instead (chamberLift, below).
//
// Its place is calibrated by hand (mode 13, "Place chambered round"): the round shows; the off grip carries it, keeping
// its place and turn in the hand; the off stick sizes it; the aim trigger saves; Y puts back the built-in place.

namespace {   // with the declarations in ReloadEngine.cpp

TrackedObject s_ch_round;            // the shown round
API::UObject* s_ch_parent = nullptr; // the gun component it hangs off
API::UObject* s_ch_mesh = nullptr;   // the mesh it shows
// The calibration's live place (mode 13), in the gun's frame: cm forward, right, up; a quaternion; a size.
struct ChamberLive { bool on = false; double at[3] = {0, 0, 0}; Quat q{0.0f, 0.0f, 0.0f, 1.0f}; float scale = 1.0f; };
ChamberLive s_ch_cal;
bool  s_ch_held = false;
Vec3  s_ch_hold_o{};                 // the round's place in the hand's frame (room metres), from the grab
double s_ch_hold_k[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};   // the round's turn in the hand's room frame, from the grab

// 3x3 ROTATIONS (row-major). The room -> world map is a MIRROR (UEVR's room is right-handed, Unreal is left-handed), so the
// carried turn is composed as matrices through it rather than as quaternions: the hand's turn since the grab, taken
// through the mirror and back, is still a proper rotation.
void ch_qmat(double x, double y, double z, double w, double m[9]) {
    m[0] = 1 - 2 * (y * y + z * z); m[1] = 2 * (x * y - w * z);     m[2] = 2 * (x * z + w * y);
    m[3] = 2 * (x * y + w * z);     m[4] = 1 - 2 * (x * x + z * z); m[5] = 2 * (y * z - w * x);
    m[6] = 2 * (x * z - w * y);     m[7] = 2 * (y * z + w * x);     m[8] = 1 - 2 * (x * x + y * y);
}
void ch_mul(const double a[9], const double b[9], double o[9]) {
    double t[9];
    for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) t[r * 3 + c] = a[r * 3] * b[c] + a[r * 3 + 1] * b[3 + c] + a[r * 3 + 2] * b[6 + c];
    for (int i = 0; i < 9; ++i) o[i] = t[i];
}
void ch_tr(const double a[9], double o[9]) { const double t[9] = {a[0], a[3], a[6], a[1], a[4], a[7], a[2], a[5], a[8]}; for (int i = 0; i < 9; ++i) o[i] = t[i]; }
QD ch_matq(const double m[9]) {
    const double tr = m[0] + m[4] + m[8];
    QD q{};
    if (tr > 0) { const double s = std::sqrt(tr + 1.0) * 2; q.w = 0.25 * s; q.x = (m[7] - m[5]) / s; q.y = (m[2] - m[6]) / s; q.z = (m[3] - m[1]) / s; }
    else if (m[0] > m[4] && m[0] > m[8]) { const double s = std::sqrt(1.0 + m[0] - m[4] - m[8]) * 2; q.w = (m[7] - m[5]) / s; q.x = 0.25 * s; q.y = (m[1] + m[3]) / s; q.z = (m[2] + m[6]) / s; }
    else if (m[4] > m[8]) { const double s = std::sqrt(1.0 + m[4] - m[0] - m[8]) * 2; q.w = (m[2] - m[6]) / s; q.x = (m[1] + m[3]) / s; q.y = 0.25 * s; q.z = (m[5] + m[7]) / s; }
    else { const double s = std::sqrt(1.0 + m[8] - m[0] - m[4]) * 2; q.w = (m[3] - m[1]) / s; q.x = (m[2] + m[6]) / s; q.y = (m[5] + m[7]) / s; q.z = 0.25 * s; }
    const double n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (n > 1e-9) { q.x /= n; q.y /= n; q.z /= n; q.w /= n; }
    return q;
}
// Room axes -> world axes, measured through the same map the hand is placed with (columns: room x, y, z in the world).
bool ch_room_world(double M[9]) {
    const Vec3 o = reload_hand_world(s_snap.head, s_snap.head);
    const Vec3 ax[3] = {Vec3{0.1f, 0, 0}, Vec3{0, 0.1f, 0}, Vec3{0, 0, 0.1f}};
    for (int c = 0; c < 3; ++c) {
        const Vec3 w = reload_hand_world(Vec3{s_snap.head.x + ax[c].x, s_snap.head.y + ax[c].y, s_snap.head.z + ax[c].z}, s_snap.head);
        double v[3] = {w.x - o.x, w.y - o.y, w.z - o.z};
        const double n = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (!(n > 1e-6)) return false;
        for (int r = 0; r < 3; ++r) M[r * 3 + c] = v[r] / n;
    }
    return true;
}
bool  s_ch_grip_prev = false, s_ch_aim_prev = false;
long long s_ch_stick_at = 0;
double s_ch_last[7] = {1e9, 0, 0, 0, 0, 0, 0};   // the place last set on the shown copy (1e9 = none yet)

Quat ch_rot_quat(const float r[3]) { return rotator_to_quat(r[0], r[1], r[2]); }

void ch_hide() {
    if (auto* c = s_ch_round.get()) ue_destroy_component(c);
    s_ch_round = TrackedObject{};
    s_ch_parent = nullptr; s_ch_mesh = nullptr;
    s_ch_last[0] = 1e9;   // a new copy needs its place set
}

void chamber_lift_tick();   // below: the gun's own round lifted for a press check
// Every engine tick: shown, placed and hidden.
void chamber_round_tick() {
    const rw::Rack& r = rw_held().rack;
    const bool cal = s_ch_cal.on && s_cal_mode == 13;
    chamber_lift_tick();
    const bool want = cal || (r.have_chamber_round && g_cfg.mag_drop && am_counting() && am_chamber() > 0);
    auto* gun = want ? reload_weapon_default_comp() : nullptr;
    API::UObject* mesh = s_round_mesh.get();
    if (gun == nullptr || mesh == nullptr) { if (s_ch_round.get() != nullptr) ch_hide(); return; }
    if (s_ch_round.get() == nullptr || s_ch_parent != gun || s_ch_mesh != mesh) {
        ch_hide();
        auto* owner = API::get()->get_local_pawn(0);
        if (owner == nullptr) return;
        auto* c = holster_marker_spawn_mesh(owner, mesh, 1.0);
        if (c == nullptr) return;
        { alignas(16) uint8_t q[64] = {0}; c->call_function(L"SetAbsolute", q); }   // relative to the gun from here
        sp_attach(c, gun, make_fname(L"None"), 0);
        holster_marker_show(c, true);
        s_ch_round.set(c); s_ch_parent = gun; s_ch_mesh = mesh;
    }
    auto* c = s_ch_round.get();
    double at[3]; Quat q; float sc;
    if (cal) { for (int i = 0; i < 3; ++i) at[i] = s_ch_cal.at[i]; q = s_ch_cal.q; sc = s_ch_cal.scale; }
    else { for (int i = 0; i < 3; ++i) at[i] = r.chamber_at[i]; q = ch_rot_quat(r.chamber_rot); sc = r.chamber_scale; }
    sc *= r.eject_round_scale;
    float pt = 0.0f, yw = 0.0f, rl = 0.0f;
    quat_to_rotator(q.x, q.y, q.z, q.w, &pt, &yw, &rl);
    // Set only when it changed: an engine call per tick for a still part is a cost for nothing.
    double* s_last = s_ch_last;
    const double now[7] = {at[0], at[1], at[2], pt, yw, rl, sc};
    bool moved = false;
    for (int i = 0; i < 7; ++i) if (std::fabs(now[i] - s_last[i]) > 1e-4) moved = true;
    if (!moved) return;
    for (int i = 0; i < 7; ++i) s_last[i] = now[i];
    if (auto* fn = sc_fn(c, L"K2_SetRelativeLocationAndRotation")) {
        alignas(16) uint8_t p[RIG_PARAM_BUF] = {0}; bool ok = true; const bool no = false, yes = true;
        const double rot[3] = {pt, yw, rl};
        sm_put(fn, p, sizeof(p), L"NewLocation", at, 24, &ok);
        sm_put(fn, p, sizeof(p), L"NewRotation", rot, 24, &ok);
        sm_put(fn, p, sizeof(p), L"bSweep", &no, 1, &ok);
        sm_put(fn, p, sizeof(p), L"bTeleport", &yes, 1, &ok);
        if (ok) fn->call(c, p);
    }
    { alignas(16) uint8_t q2[64] = {0}; const double s3[3] = {sc, sc, sc}; memcpy(q2, s3, 24); c->call_function(L"SetRelativeScale3D", q2); }
}

// ---- THE GUN'S OWN ROUND, LIFTED (chargeHandle.chamberLift; user 2026-11-23: "the equip animation shows an extra round
// ... That extra is the one that I want to be visible"). The Magnum's draw animation raises its round part (Bullet_M, the
// magazine's top rounds) 2.14 cm along the part's own up while the slide is locked back, which puts its top round in the
// open port. A press check does the same: with a round chambered, the part rises with the slide's pull, all the way once
// the slide is back 2.5 cm, and is shown even with the magazine otherwise empty. Its socket keeps every game animation;
// the lift is an offset on the part's relative place, set only when it changes.
struct ChLift { TrackedObject comp; double orig[3] = {0, 0, 0}; double up[3] = {0, 0, 1}; double last = 0.0; bool shows = false; };
ChLift s_chl;

void chl_set(API::UObject* c, double lift) {
    const double loc[3] = {s_chl.orig[0] + s_chl.up[0] * lift, s_chl.orig[1] + s_chl.up[1] * lift, s_chl.orig[2] + s_chl.up[2] * lift};
    if (auto* fn = sc_fn(c, L"K2_SetRelativeLocation")) {
        alignas(16) uint8_t p[RIG_PARAM_BUF] = {0}; bool ok = true; const bool no = false, yes = true;
        sm_put(fn, p, sizeof(p), L"NewLocation", loc, 24, &ok);
        sm_put(fn, p, sizeof(p), L"bSweep", &no, 1, &ok);
        sm_put(fn, p, sizeof(p), L"bTeleport", &yes, 1, &ok);
        if (ok) fn->call(c, p);
    }
    s_chl.last = lift;
}

// Puts the part back where the game had it (a weapon change, the lift switched off).
void chl_release() {
    if (auto* c = s_chl.comp.get()) {
        if (s_chl.last != 0.0) chl_set(c, 0.0);
    }
    s_chl = ChLift{};
}

// Every engine tick, after am_bullets_tick (which shows the part while the magazine has rounds).
void chamber_lift_tick() {
    const rw::Rack& r = rw_held().rack;
    API::UObject* c = (r.chamber_lift > 0.0f && g_cfg.mag_drop && am_counting() && s_am_bul.n > 0) ? s_am_bul.parts[0].get() : nullptr;
    if (c == nullptr) { if (s_chl.comp.get() != nullptr || s_chl.last != 0.0) chl_release(); return; }
    if (s_chl.comp.get() != c) {
        chl_release();
        s_chl.comp.set(c);
        if (auto* pl = c->get_property_data<double>(L"RelativeLocation")) if (!IsBadReadPtr(pl, 24)) { s_chl.orig[0] = pl[0]; s_chl.orig[1] = pl[1]; s_chl.orig[2] = pl[2]; }
        double rr[3] = {0, 0, 0};
        if (auto* pr = c->get_property_data<double>(L"RelativeRotation")) if (!IsBadReadPtr(pr, 24)) { rr[0] = pr[0]; rr[1] = pr[1]; rr[2] = pr[2]; }
        const QD q = rot_to_qd(rr);
        const double z[3] = {0, 0, 1};
        qd_rot(q, z, s_chl.up);   // the part's own up, in its socket's frame
    }
    const bool chambered = am_chamber() > 0 && s_reload == ReloadState::Idle;
    const double pull_cm = (double)g_slide_pull.load(std::memory_order_relaxed) * 304.8;
    const double want = chambered ? (double)r.chamber_lift * std::clamp(pull_cm / 2.5, 0.0, 1.0) : 0.0;
    if (std::fabs(want - s_chl.last) > 0.01) chl_set(c, want);
    s_chl.shows = want > 0.01;   // am_bullets_tick shows the part while lifted, the magazine empty or not
}
bool chamber_lift_shows() { return s_chl.shows; }

// ---- mode 13: placing it by hand.
void ch_cal_end() { s_ch_cal.on = false; s_ch_held = false; }

bool cal_arm_chamber() {
    if (!reload_manual_available()) { cal_panel("# Calibration needs manual reload\n*Switch on Manual reload first.*\n", true); return false; }
    if (s_reload != ReloadState::Idle) { cal_panel("# Finish the reload first\n*Then arm the calibration again.*\n", true); return false; }
    const std::string key = weapon_key();
    if (key.empty()) { cal_panel("# Hold a weapon first\n", true); return false; }
    if (s_round_mesh.get() == nullptr) {
        cal_panel("# No round to show for this weapon\n*Its entry names no ejectRound mesh (chargeHandle.ejectRound).*\n", true);
        return false;
    }
    const rw::Rack& r = rw_held_entry().rack;
    for (int i = 0; i < 3; ++i) s_ch_cal.at[i] = r.chamber_at[i];
    s_ch_cal.q = ch_rot_quat(r.chamber_rot);
    s_ch_cal.scale = r.chamber_scale;
    s_ch_cal.on = true;
    s_cal_weapon = key;
    if (two_hand_latched()) two_hand_reset("reload calibration");
    cal_face_buttons(&s_cal_bx_prev, &s_cal_by_prev);
    s_ch_grip_prev = cal_off_grip();
    s_ch_aim_prev = s_cal_trig_aim.load(std::memory_order_relaxed);
    s_ch_held = false; s_ch_stick_at = 0;
    s_cal_moved = false;
    s_cal_mode = 13;
    s_cal_mode_pub.store(13, std::memory_order_relaxed);
    API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL armed: chambered round for %s", key.c_str());
    cal_panel_now();
    return true;
}

void cal_tick_chamber() {
    { const std::string k = weapon_key(); if (!k.empty() && k != s_cal_weapon) { cal_end(false, "the weapon in your hand changed"); return; } }
    bool bx = false, by = false;
    cal_face_buttons(&bx, &by);
    const bool ypress = by && !s_cal_by_prev;
    s_cal_bx_prev = bx; s_cal_by_prev = by;
    const bool grip = cal_off_grip();
    const bool gpress = grip && !s_ch_grip_prev;
    s_ch_grip_prev = grip;
    XformD gx{};
    const bool gun_ok = ma_gun_world(&gx) && s_snap.poses_ok;
    const QD gq{gx.qx, gx.qy, gx.qz, gx.qw};
    if (gun_ok) {
        Vec3 rw{};
        const bool round_ok = ma_gun_to_world(s_ch_cal.at, &rw);
        // TAKE IT: the grip within 8 cm of the round.
        if (gpress && round_ok) {
            const Vec3 hw = reload_hand_world(s_snap.off, s_snap.head);
            const float dx = hw.x - rw.x, dy = hw.y - rw.y, dz = hw.z - rw.z;
            const float reach = 0.08f * uevr_cm_per_metre();
            if (dx * dx + dy * dy + dz * dz <= reach * reach) {
                // Its place and turn in the hand's frame, in the room: room point of the round, and its world turn taken
                // into the room through the same frame the hand is read in.
                const Vec3 rr = reload_world_room(rw, s_snap.head);
                const Quat iq = quat_conj(s_snap.off_q);
                s_ch_hold_o = quat_rotate(iq, Vec3{rr.x - s_snap.off.x, rr.y - s_snap.off.y, rr.z - s_snap.off.z});
                // The turn: K = Rh^-1 * M^-1 * Rw, so that later M * Rh * K is the round in the world.
                double G[9], L[9], Rw[9], M[9], Mi[9], Rh[9], Rhi[9], t[9];
                ch_qmat(gq.x, gq.y, gq.z, gq.w, G);
                ch_qmat(s_ch_cal.q.x, s_ch_cal.q.y, s_ch_cal.q.z, s_ch_cal.q.w, L);
                ch_mul(G, L, Rw);
                if (!ch_room_world(M)) return;
                ch_tr(M, Mi);   // orthonormal columns: the inverse is the transpose (a mirror too)
                ch_qmat(s_snap.off_q.x, s_snap.off_q.y, s_snap.off_q.z, s_snap.off_q.w, Rh);
                ch_tr(Rh, Rhi);
                ch_mul(Rhi, Mi, t);
                ch_mul(t, Rw, s_ch_hold_k);
                s_ch_held = true;
                cal_panel_now();
            }
        }
        if (s_ch_held && !grip) { s_ch_held = false; s_cal_moved = true; cal_panel_now(); }
        if (s_ch_held) {
            const Vec3 ho = quat_rotate(s_snap.off_q, s_ch_hold_o);
            const Vec3 w = reload_hand_world(Vec3{s_snap.off.x + ho.x, s_snap.off.y + ho.y, s_snap.off.z + ho.z}, s_snap.head);
            double l[3];
            if (ma_world_to_gun(w, l)) {
                for (int i = 0; i < 3; ++i) s_ch_cal.at[i] = l[i];
                double G[9], Gi[9], M[9], Rh[9], t[9], Rw[9], L[9];
                if (ch_room_world(M)) {
                    ch_qmat(s_snap.off_q.x, s_snap.off_q.y, s_snap.off_q.z, s_snap.off_q.w, Rh);
                    ch_mul(M, Rh, t);
                    ch_mul(t, s_ch_hold_k, Rw);                       // the round in the world
                    ch_qmat(gq.x, gq.y, gq.z, gq.w, G);
                    ch_tr(G, Gi);
                    ch_mul(Gi, Rw, L);                                // ...in the gun's frame
                    const QD lq = ch_matq(L);
                    s_ch_cal.q = Quat{(float)lq.x, (float)lq.y, (float)lq.z, (float)lq.w};
                }
                cal_panel_soon();
            }
        }
    }
    // THE SIZE ON THE STICK: a factor of e a second at full tilt, a quarter to four times.
    {
        const float sy = s_cal_stick_y.load(std::memory_order_relaxed);
        const long long nowt = now_ticks();
        if (std::fabs(sy) > 0.2f) {
            if (s_ch_stick_at != 0) {
                float dt = (float)std::chrono::duration<double>(clock_t_::duration(nowt - s_ch_stick_at)).count();
                if (dt > 0.1f) dt = 0.1f;
                s_ch_cal.scale = std::clamp(s_ch_cal.scale * std::exp(sy * dt), 0.25f, 4.0f);
                s_cal_moved = true; cal_panel_soon();
            }
            s_ch_stick_at = nowt;
        } else s_ch_stick_at = 0;
    }
    if (ypress) {
        const rw::Table def = rw::default_table();
        const rw::Weapon* b = nullptr;
        const std::string nm = rw_held_entry().name;
        for (const rw::Weapon& w : def.weapons) if (w.name == nm) b = &w;
        const rw::Rack& br = b != nullptr ? b->rack : def.fallback.rack;
        for (int i = 0; i < 3; ++i) s_ch_cal.at[i] = br.chamber_at[i];
        s_ch_cal.q = ch_rot_quat(br.chamber_rot);
        s_ch_cal.scale = br.chamber_scale;
        s_ch_held = false; s_cal_moved = true; cal_panel_now();
    }
    const bool aim = s_cal_trig_aim.load(std::memory_order_relaxed);
    const bool save = aim && !s_ch_aim_prev;
    s_ch_aim_prev = aim;
    if (!save || s_ch_held) return;
    float rot[3];
    quat_to_rotator(s_ch_cal.q.x, s_ch_cal.q.y, s_ch_cal.q.z, s_ch_cal.q.w, &rot[0], &rot[1], &rot[2]);
    const ChamberLive a = s_ch_cal;
    char b[200];
    sprintf_s(b, sizeof(b), "## At forward %.1f, right %.1f, up %.1f cm; size x%.2f\n", a.at[0], a.at[1], a.at[2], a.scale);
    cal_save_ma([&](rw::Weapon& e) {
        e.rack.have_chamber_round = true;
        for (int i = 0; i < 3; ++i) { e.rack.chamber_at[i] = (float)a.at[i]; e.rack.chamber_rot[i] = rot[i]; }
        e.rack.chamber_scale = a.scale;
    }, "chargeHandle.chamberRound", std::string("# Chambered round saved\n") + b);
}

void cal_panel_chamber() {
    const std::string Side = g_cfg.aim_left_hand ? "Right" : "Left";
    const std::string Aim = g_cfg.aim_left_hand ? "Left" : "Right";
    const std::string fy = g_cfg.aim_left_hand ? "B" : "Y";
    std::string md = "# Chambered round: " + cal_weapon_name(s_cal_weapon) + "\n";
    md += s_ch_held ? "## Carrying it: let go to place it\n" : (s_cal_moved ? "## Moved. Again, or save\n" : "## Grab the round and put it in the chamber\n");
    char b[200];
    sprintf_s(b, sizeof(b), "- *Now: forward %.1f, right %.1f, up %.1f cm; size x%.2f*\n", s_ch_cal.at[0], s_ch_cal.at[1], s_ch_cal.at[2], s_ch_cal.scale);
    md += b;
    md += "- **" + Side + " grip on the round**: carry it; it turns with your hand\n";
    md += "- **" + Side + " stick up / down**: bigger / smaller\n";
    md += "- **" + fy + "**: back to the built-in place\n";
    md += "- **" + Aim + " trigger**: save (it does not fire)\n";
    md += "\n*It shows whenever a round is chambered: pull the slide back a little to see it. Saved in halo_vr_reloads.json.*\n";
    cal_panel(md, false);
}

}  // namespace
