// ---- THE RELOAD HINTS, PLACED BY HAND (mode 12; user 2026-11-23: "a calibration step for moving the reload hints per
// step and weapon ... a base, and offsets for each individual weapon. Up and down on the thumbstick could scale the hint.
// I should be able to grab the hint and move it around ... drop it to see how it behaves relative to the charging handle
// when I move the weapon around"). Included by ReloadEngine.cpp after Engine_prompt.inl.
//
// One button per hint (PULL, MAG, SHELL). While it runs that hint is shown all the time, where base + this weapon's offset
// put it. The off grip near it carries it (it keeps its distance from the hand); let go and it rides its own frame again,
// so moving the gun (PULL) or turning your body (MAG / SHELL) shows how it follows. The off stick up / down sizes it.
// The AIM hand's trigger saves it for this weapon; X saves it as the base for every weapon; Y puts it back on the base
// (again: on the built-in place). Saved in halo_vr_reloads.json: "prompts" at the top (the base) and in the weapon's entry.
//
// Frames, as the hints ride them (Engine_prompt.inl): PULL and INSERT in the drawn gun's frame at its rack part / its
// magazine (cm right, up, back), so each is a point on the gun; MAG / SHELL in the frame of the item drawn on the belt.
// The off stick LEFT / RIGHT turns the chevron (down, right, up, left). With reloadhintturn on, a carried hint turns with
// the hand and keeps that turn when let go, turned with its part from there.

namespace {   // with the declarations in ReloadEngine.cpp

int   s_hc_kind = 0;              // 0 PULL, 1 MAG, 2 SHELL
bool  s_hc_held = false;          // the off hand is carrying it
bool  s_hc_grip_prev = false;     // its own: cal_tick() has already moved s_cal_grip_prev on by the time this runs
Vec3  s_hc_grab_d{};              // the hint's spot in the hand's own frame at the grab (room metres)
bool  s_hc_aim_prev = false;
long long s_hc_stick_at = 0;
int   s_hc_reset = 0;             // Y presses in a row: 1 = on the base, 2 = on the built-in place
std::string s_hc_panel_last;     // the instructions shown last (cal_panel_hint)

Vec3  s_hc_pc{};                 // PULL: the rack part's world centre this tick
Quat  s_hc_pq{};                 // ...and the part's world rotation (the frame its offset is in)
int s_hc_kind_shown() { return s_hc_kind; }
// This tick's frame is a drawn part in the world: PULL / INSERT the gun's, MAG / SHELL the belt item. False = MAG / SHELL
// in the body's frame at the belt, where the belt item cannot be read -- as the hint is then drawn (Engine_prompt.inl).
bool s_hc_part = false;
bool hc_on_gun() { return s_hc_part; }
bool hc_gun_kind() { return s_hc_kind == 0 || s_hc_kind == 3; }
bool s_hc_stick_x_prev = false;   // the off stick held left/right last tick (the chevron turns once per push)
// TURNED WITH ITS PART (reloadhintturn): the hint's facing and up in the carrying hand's frame at the grab (room), so it
// turns with the hand while carried and keeps that turn when let go.
Vec3  s_hc_grab_f{}, s_hc_grab_u{};
bool  s_hc_grab_turn = false;
// A world rotation from where its x axis points and where its z axis is up (UE axes, roll included). Of the two roll
// senses, the one whose z lands nearer `u` is kept, so it cannot hinge on a sign convention.
Quat hc_quat_from_fwd_up(Vec3 f, Vec3 u) {
    const float fl = std::sqrt(f.x * f.x + f.y * f.y + f.z * f.z);
    if (fl < 1e-6f) return Quat{0.0f, 0.0f, 0.0f, 1.0f};
    f = Vec3{f.x / fl, f.y / fl, f.z / fl};
    const float pitch = std::atan2(f.z, std::sqrt(f.x * f.x + f.y * f.y)) * 57.29578f, yaw = std::atan2(f.y, f.x) * 57.29578f;
    const Quat q0 = rotator_to_quat(pitch, yaw, 0.0f);
    const Vec3 u0 = quat_rotate(q0, Vec3{0.0f, 0.0f, 1.0f}), r0 = quat_rotate(q0, Vec3{0.0f, 1.0f, 0.0f});
    const float roll = std::atan2(u.x * r0.x + u.y * r0.y + u.z * r0.z, u.x * u0.x + u.y * u0.y + u.z * u0.z) * 57.29578f;
    const Quat qa = rotator_to_quat(pitch, yaw, roll), qb = rotator_to_quat(pitch, yaw, -roll);
    const Vec3 za = quat_rotate(qa, Vec3{0.0f, 0.0f, 1.0f}), zb = quat_rotate(qb, Vec3{0.0f, 0.0f, 1.0f});
    return (za.x * u.x + za.y * u.y + za.z * u.z) >= (zb.x * u.x + zb.y * u.y + zb.z * u.z) ? qa : qb;
}
// A world direction at a world point, into the room (and back): the two maps the hands and the world are joined by.
Vec3 hc_dir_to_room(const Vec3& at_w, const Vec3& d) {
    const float k = 10.0f;   // UE cm: far enough apart to resolve, near enough to be the local direction
    const Vec3 a = reload_world_room(at_w, s_snap.head), b = reload_world_room(Vec3{at_w.x + d.x * k, at_w.y + d.y * k, at_w.z + d.z * k}, s_snap.head);
    return Vec3{b.x - a.x, b.y - a.y, b.z - a.z};
}
Vec3 hc_dir_to_world(const Vec3& at_r, const Vec3& d) {
    const float k = 0.1f;   // room metres
    const Vec3 a = reload_hand_world(at_r, s_snap.head), b = reload_hand_world(Vec3{at_r.x + d.x * k, at_r.y + d.y * k, at_r.z + d.z * k}, s_snap.head);
    return Vec3{b.x - a.x, b.y - a.y, b.z - a.z};
}
const char* hc_name(int k) { return k == 0 ? "PULL" : k == 1 ? "MAG" : k == 2 ? "SHELL" : "INSERT"; }

// The spot the hint marks with no offset at all, in the room, and the frame its offset is in. False = not there now.
bool hc_frame(Vec3* spot0, Quat* frame_q) {
    // The drawn part, in the WORLD: the hint is placed there in the part's own frame (see the tick below).
    if (prompt_part_frame(s_hc_kind, &s_hc_pc, &s_hc_pq)) {
        s_hc_part = true;
        *spot0 = reload_world_room(s_hc_pc, s_snap.head);
        *frame_q = s_hc_pq;   // a WORLD rotation
        return true;
    }
    s_hc_part = false;
    // MAG / SHELL WITH THE BELT ITEM UNREADABLE: the body's frame at the belt, the frame the hint is drawn in then. With
    // only the part frame here, the drawn hint could not be taken at all (user 2026-12-01: "NOTHING TO TAKE" on every
    // grip, the belt item read the tick before).
    if (hc_gun_kind()) return false;
    if (!s_belt_seen || s_engine_tick - s_belt_tick > 2u) return false;
    *spot0 = prompt_belt_spot();
    // The body's yaw about room up (the belt's frame): room = R(yaw) * body.
    const float half = 0.5f * std::atan2(s_belt_ys, s_belt_yc);
    *frame_q = Quat{0.0f, std::sin(half), 0.0f, std::cos(half)};
    return true;
}

bool cal_arm_hint(int kind) {
    if (!reload_manual_available()) { cal_panel("# Calibration needs manual reload\n*Switch on Manual reload first.*\n", true); return false; }
    // PULL wants the gun at rest; MAG and SHELL are placed with a reload waiting, since only then is the belt item drawn;
    // INSERT with the magazine out (it waits for that, the panel says so).
    if (kind == 0 && s_reload != ReloadState::Idle) { cal_panel("# Finish the reload first\n*Then arm the calibration again.*\n", true); return false; }
    const std::string key = weapon_key();
    if (key.empty()) { cal_panel("# Hold a weapon first\n*The hint is placed for the weapon in your hand.*\n", true); return false; }
    s_hc_kind = std::clamp(kind, 0, rw::kPromptKinds - 1);
    Vec3 s0{}; Quat fq{};
    if (s_hc_kind == 0 && !hc_frame(&s0, &fq)) {
        cal_panel("# No charging handle here\n*This weapon has no charging handle zone (or the rack is off).*\n", true);
        return false;
    }
    // MAG / SHELL with no belt item drawn yet is armed anyway and waits for one (the panel says how to get it).
    const rw::PromptAdj& b = s_rw_table.prompt_base[s_hc_kind];
    const rw::PromptAdj& w = rw_held_entry().prompt[s_hc_kind];
    for (int i = 0; i < 3; ++i) s_pr_cal.off[i] = b.off[i] + w.off[i];
    s_pr_cal.scale = b.scale * w.scale;
    s_pr_cal.dir = w.dir >= 0 ? w.dir : b.dir;
    { const rw::PromptAdj& r = w.has_rot ? w : b; s_pr_cal.has_rot = r.has_rot; for (int i = 0; i < 3; ++i) s_pr_cal.rot[i] = r.rot[i]; }
    s_hc_stick_x_prev = true;   // a stick already pushed as it arms does not turn the chevron
    s_pr_cal_on = true;
    s_cal_weapon = key;
    if (two_hand_latched()) two_hand_reset("reload calibration");
    cal_face_buttons(&s_cal_bx_prev, &s_cal_by_prev);
    s_hc_grip_prev = cal_off_grip();
    s_hc_aim_prev = s_cal_trig_aim.load(std::memory_order_relaxed);
    s_hc_held = false; s_hc_stick_at = 0; s_hc_reset = 0;
    s_hc_panel_last.clear();   // the instructions show again for this arm
    s_cal_moved = false;
    s_cal_mode = 12;
    s_cal_mode_pub.store(12, std::memory_order_relaxed);
    API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL armed: %s hint for %s", hc_name(s_hc_kind), key.c_str());
    cal_panel_now();
    return true;
}

void hc_end() { s_pr_cal_on = false; s_hc_held = false; }
bool hc_belt_hint_placing() { return s_pr_cal_on && s_cal_mode == 12 && (s_hc_kind == 1 || s_hc_kind == 2); }

void cal_tick_hint() {
    { const std::string k = weapon_key(); if (!k.empty() && k != s_cal_weapon) { cal_end(false, "the weapon in your hand changed"); return; } }
    bool bx = false, by = false;
    cal_face_buttons(&bx, &by);
    const bool xpress = bx && !s_cal_bx_prev, ypress = by && !s_cal_by_prev;
    s_cal_bx_prev = bx; s_cal_by_prev = by;
    const bool grip = cal_off_grip();
    const bool gpress = grip && !s_hc_grip_prev;
    s_hc_grip_prev = grip;
    Vec3 s0{}; Quat fq{};
    const bool have = hc_frame(&s0, &fq) && s_snap.poses_ok;
    { static bool s_had = false; if (have != s_had) { s_had = have; cal_panel_now(); } }   // the wait ended or began
#if HALO_VR_DEV
    // WHY A HINT DOES NOT MOVE (user 2026-12-01: the MAG hint "never moved" in its calibration, the panel not waiting):
    // each grip press with whether there was a hint to take, and while carried, once a second, the offset and where the
    // hand puts it against where it is drawn from.
    if (g_cfg.reload_vr_log && gpress)
        API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL %s hint grip: %s (poses %d, belt item read %u ticks ago)", hc_name(s_hc_kind),
                             have ? "taken" : "NOTHING TO TAKE", (int)s_snap.poses_ok, s_engine_tick - s_pr_belt_mesh_tick);
#endif
    if (have) {
        Vec3 spot{};
        if (hc_on_gun()) {   // the point on the gun, in the world, then into the room the hands are in
            const Vec3 o = prompt_part_offset(s_hc_pq, s_pr_cal.off);
            spot = reload_world_room(Vec3{s_hc_pc.x + o.x, s_hc_pc.y + o.y, s_hc_pc.z + o.z}, s_snap.head);
        } else {
            const Vec3 off_r = quat_rotate(fq, Vec3{s_pr_cal.off[0] * 0.01f, s_pr_cal.off[1] * 0.01f, s_pr_cal.off[2] * 0.01f});
            spot = Vec3{s0.x + off_r.x, s0.y + off_r.y, s0.z + off_r.z};
        }
        // TAKE IT, FROM ANYWHERE (user 2026-11-23: "grabbing anywhere means we are moving it, and it moves with the
        // controller while keeping its offset from the controller"): a hint is a picture, not a thing to reach. The
        // offset is held in the hand's own frame, so it swings with the controller as well as following it.
        if (gpress) {
            s_hc_grab_d = quat_rotate(quat_conj(s_snap.off_q), Vec3{spot.x - s_snap.off.x, spot.y - s_snap.off.y, spot.z - s_snap.off.z});
            s_hc_held = true;
            // TURNED WITH ITS PART: the hint's world facing now (its own rotation, or the default the gun hints start
            // from), into the room, into the hand's frame.
            s_hc_grab_turn = g_cfg.reload_hint_turn && s_hc_part;
            if (s_hc_grab_turn) {
                float r[3] = {s_pr_cal.rot[0], s_pr_cal.rot[1], s_pr_cal.rot[2]};
                if (!s_pr_cal.has_rot) prompt_default_rot(r);
                const Quat qh = quat_mul(s_hc_pq, rotator_to_quat(r[0], r[1], r[2]));
                const Vec3 o = prompt_part_offset(s_hc_pq, s_pr_cal.off);
                const Vec3 at{s_hc_pc.x + o.x, s_hc_pc.y + o.y, s_hc_pc.z + o.z};
                const Quat inv = quat_conj(s_snap.off_q);
                s_hc_grab_f = quat_rotate(inv, hc_dir_to_room(at, quat_rotate(qh, Vec3{1.0f, 0.0f, 0.0f})));
                s_hc_grab_u = quat_rotate(inv, hc_dir_to_room(at, quat_rotate(qh, Vec3{0.0f, 0.0f, 1.0f})));
            }
            cal_panel_now();
        }
        if (s_hc_held && !grip) {
            s_hc_held = false; s_cal_moved = true;
            // TURNED WITH ITS PART: let go, it keeps the turn the hand gave it (set while carried, below) -- it is not
            // re-aimed at you (user 2026-11-24: "once I let go, they try to face the camera").
            s_hc_grab_turn = false;
            cal_panel_now();
        }
        if (s_hc_held) {
            // The new spot, back into the hint's own frame: the offset that puts it there.
            const Vec3 gd = quat_rotate(s_snap.off_q, s_hc_grab_d);
            const Vec3 want{s_snap.off.x + gd.x, s_snap.off.y + gd.y, s_snap.off.z + gd.z};
            Vec3 l{};
            if (hc_on_gun()) {   // back out of the room into the world, then into the gun's frame, in real cm
                const Vec3 ww = reload_hand_world(want, s_snap.head);
                const Vec3 g = quat_rotate(quat_conj(s_hc_pq), Vec3{ww.x - s_hc_pc.x, ww.y - s_hc_pc.y, ww.z - s_hc_pc.z});
                const float k = uevr_cm_per_metre_cached() * 0.01f;
                l = k > 1e-4f ? Vec3{g.y / k * 0.01f, g.z / k * 0.01f, -g.x / k * 0.01f} : Vec3{};
            } else {
                l = quat_rotate(quat_conj(fq), Vec3{want.x - s0.x, want.y - s0.y, want.z - s0.z});
            }
            s_pr_cal.off[0] = std::clamp(l.x * 100.0f, -60.0f, 60.0f);
            s_pr_cal.off[1] = std::clamp(l.y * 100.0f, -60.0f, 60.0f);
            s_pr_cal.off[2] = std::clamp(l.z * 100.0f, -60.0f, 60.0f);
#if HALO_VR_DEV
            if (g_cfg.reload_vr_log) {
                static long long s_hl_at = 0;
                if (now_ticks() - s_hl_at > ms_to_ticks(1000)) {
                    s_hl_at = now_ticks();
                    const float dx = want.x - spot.x, dy = want.y - spot.y, dz = want.z - spot.z;
                    API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL %s hint carried: offset (%.1f %.1f %.1f) cm; the hand puts it %.1f cm from "
                                         "where it was drawn this tick; hand (%.2f %.2f %.2f) m in the room",
                                         hc_name(s_hc_kind), s_pr_cal.off[0], s_pr_cal.off[1], s_pr_cal.off[2],
                                         std::sqrt(dx * dx + dy * dy + dz * dz) * 100.0f, s_snap.off.x, s_snap.off.y, s_snap.off.z);
                }
            }
#endif
            // ...and, turned with its part, the hand's turn: the facing it had at the grab, carried by the hand, back
            // into the world and into the part's frame.
            if (s_hc_grab_turn && hc_on_gun()) {
                const Vec3 fw = hc_dir_to_world(want, quat_rotate(s_snap.off_q, s_hc_grab_f));
                const Vec3 uw = hc_dir_to_world(want, quat_rotate(s_snap.off_q, s_hc_grab_u));
                const Quat ql = quat_mul(quat_conj(s_hc_pq), hc_quat_from_fwd_up(fw, uw));
                quat_to_rotator(ql.x, ql.y, ql.z, ql.w, &s_pr_cal.rot[0], &s_pr_cal.rot[1], &s_pr_cal.rot[2]);
                s_pr_cal.has_rot = true;
            }
            s_hc_reset = 0;
            cal_panel_soon();
        }
    }
    // THE CHEVRON ON THE STICK: each push right turns it on (down, right, up, left), each push left back.
    {
        const float sx = s_cal_stick.load(std::memory_order_relaxed);
        const bool pushed = std::fabs(sx) > 0.7f;
        if (pushed && !s_hc_stick_x_prev) {
            const int cur = s_pr_cal.dir >= 0 ? s_pr_cal.dir : prompt_default_dir(s_hc_kind);
            s_pr_cal.dir = (cur + (sx > 0.0f ? 1 : 3)) % 4;
            s_cal_moved = true; s_hc_reset = 0;
            cal_panel_soon();
        }
        if (std::fabs(sx) < 0.3f) s_hc_stick_x_prev = false;
        else if (pushed) s_hc_stick_x_prev = true;
    }
    // THE SIZE ON THE STICK: up bigger, down smaller, a factor of e a second at full tilt; a quarter to four times.
    {
        const float sy = s_cal_stick_y.load(std::memory_order_relaxed);
        const long long nowt = now_ticks();
        if (std::fabs(sy) > 0.2f) {
            if (s_hc_stick_at != 0) {
                float dt = (float)std::chrono::duration<double>(clock_t_::duration(nowt - s_hc_stick_at)).count();
                if (dt > 0.1f) dt = 0.1f;
                s_pr_cal.scale = std::clamp(s_pr_cal.scale * std::exp(sy * dt), 0.25f, 4.0f);
                s_cal_moved = true; s_hc_reset = 0;
                cal_panel_soon();
            }
            s_hc_stick_at = nowt;
        } else s_hc_stick_at = 0;
    }
    const rw::PromptAdj base = s_rw_table.prompt_base[s_hc_kind];
    const rw::PromptAdj wpn = rw_held_entry().prompt[s_hc_kind];
    if (ypress) {
        s_hc_reset = s_hc_reset == 1 ? 2 : 1;
        if (s_hc_reset == 1) {
            for (int i = 0; i < 3; ++i) s_pr_cal.off[i] = base.off[i];
            s_pr_cal.scale = base.scale; s_pr_cal.dir = base.dir;
            s_pr_cal.has_rot = base.has_rot; for (int i = 0; i < 3; ++i) s_pr_cal.rot[i] = base.rot[i];
        } else { for (float& v : s_pr_cal.off) v = 0.0f; s_pr_cal.scale = 1.0f; s_pr_cal.dir = -1; s_pr_cal.has_rot = false; }
        s_hc_held = false; s_cal_moved = true;
        cal_panel_now();
    }
    const int k = s_hc_kind;
    char b[200];
    sprintf_s(b, sizeof(b), "## Right %.1f, up %.1f, back %.1f cm; size x%.2f\n", s_pr_cal.off[0], s_pr_cal.off[1], s_pr_cal.off[2], s_pr_cal.scale);
    // X: THE BASE, for every weapon (what this weapon adds stays on top of it).
    if (xpress && !s_hc_held) {
        rw::Table t = s_rw_table;
        rw::PromptAdj& nb = t.prompt_base[k];
        for (int i = 0; i < 3; ++i) nb.off[i] = s_pr_cal.off[i] - wpn.off[i];
        nb.scale = std::clamp(s_pr_cal.scale / (wpn.scale > 1e-3f ? wpn.scale : 1.0f), 0.25f, 4.0f);
        // The chevron and the turn go on the base too (a weapon's own, where it has one, still wins).
        nb.dir = s_pr_cal.dir; nb.has_rot = s_pr_cal.has_rot; for (int i = 0; i < 3; ++i) nb.rot[i] = s_pr_cal.rot[i];
        if (!rw_write(t, "hint base")) return;
        API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL %s hint base saved: (%.1f %.1f %.1f) cm x%.2f", hc_name(k), nb.off[0], nb.off[1], nb.off[2], nb.scale);
        s_cal_saved_md = std::string("# ") + hc_name(k) + " hint saved for every weapon\n" + b;
        cal_end(true, "X");
        return;
    }
    // THE AIM TRIGGER: this weapon's own offset, on top of the base.
    const bool aim = s_cal_trig_aim.load(std::memory_order_relaxed);
    const bool save = aim && !s_hc_aim_prev;
    s_hc_aim_prev = aim;
    if (!save || s_hc_held) return;
    rw::PromptAdj nw{};
    for (int i = 0; i < 3; ++i) nw.off[i] = s_pr_cal.off[i] - base.off[i];
    nw.scale = std::clamp(s_pr_cal.scale / (base.scale > 1e-3f ? base.scale : 1.0f), 0.25f, 4.0f);
    // This weapon's chevron and turn only where they differ from the base's.
    nw.dir = s_pr_cal.dir != base.dir ? s_pr_cal.dir : -1;
    const bool rot_same = s_pr_cal.has_rot == base.has_rot && (!s_pr_cal.has_rot ||
        (s_pr_cal.rot[0] == base.rot[0] && s_pr_cal.rot[1] == base.rot[1] && s_pr_cal.rot[2] == base.rot[2]));
    if (!rot_same && s_pr_cal.has_rot) { nw.has_rot = true; for (int i = 0; i < 3; ++i) nw.rot[i] = s_pr_cal.rot[i]; }
    cal_save_ma([&](rw::Weapon& e) { e.prompt[k] = nw; }, std::string("prompts.") + (k == 0 ? "pull" : k == 1 ? "mag" : k == 2 ? "shell" : "insert"),
                std::string("# ") + hc_name(k) + " hint saved for this weapon\n" + b);
}


void cal_panel_hint() {
    const std::string Side = g_cfg.aim_left_hand ? "Right" : "Left";
    const std::string Aim = g_cfg.aim_left_hand ? "Left" : "Right";
    const std::string fx = g_cfg.aim_left_hand ? "A" : "X", fy = g_cfg.aim_left_hand ? "B" : "Y";
    std::string md = std::string("# ") + hc_name(s_hc_kind) + " hint: " + cal_weapon_name(s_cal_weapon) + "\n";
    Vec3 ws0{}; Quat wfq{};
    const bool waiting = !hc_frame(&ws0, &wfq);
    md += waiting ? (s_hc_kind == 0 ? "## Waiting for the charging handle\n"
                     : s_hc_kind == 3 ? "## Waiting for the magazine well: drop the magazine\n"
                                      : "## Waiting for the belt item: drop the magazine (or fire the gun empty of shells) so it is drawn\n")
        : s_hc_held ? "## Carrying it: let go to see it ride\n"
        : s_hc_reset == 1 ? "## Back on the base\n" : s_hc_reset == 2 ? "## Back on the built-in place\n"
        : s_cal_moved ? "## Moved. Again, or save\n" : "## Grab the hint and move it\n";
    char b[200];
    sprintf_s(b, sizeof(b), "- *Now: right %.1f, up %.1f, back %.1f cm; size x%.2f*\n", s_pr_cal.off[0], s_pr_cal.off[1], s_pr_cal.off[2], s_pr_cal.scale);
    md += b;
    md += "- **" + Side + " grip, anywhere**: the hint moves with your hand, keeping its distance; let go and it rides " +
          std::string(hc_gun_kind() ? "the gun" : "the belt item") + " again" +
          (g_cfg.reload_hint_turn ? "; it turns with your hand while carried and keeps that turn" : "") + "\n";
    md += "- **" + Side + " stick up / down**: bigger / smaller\n";
    md += "- **" + Side + " stick left / right**: turn the arrow (down, right, up, left)\n";
    md += "- **" + Aim + " trigger**: save for this weapon (it does not fire)\n";
    md += "- **" + fx + "**: save as the base for every weapon\n";
    md += "- **" + fy + "**: back to the base; again: back to the built-in place\n";
    md += "\n*Cancel from the settings menu. Saved in halo_vr_reloads.json.*\n";
    cal_panel(md, false);   // stays up: the hint has its own compositor slot, so both show
}

}  // namespace
