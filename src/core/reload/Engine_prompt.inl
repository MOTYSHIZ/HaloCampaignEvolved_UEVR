// THE RELOAD PROMPTS (reloadprompts; ReloadPrompt.cpp draws and places them). Included by ReloadEngine.cpp.
//
// A waypoint over what a stalled manual reload is waiting on, after the shape of the Halo MCC VR mod's reload prompts:
//   PULL   over the charging handle: a round is waiting to be chambered (a rack due after a seat, or an empty chamber
//          with rounds in the magazine) and the handle has not been worked for reloadpromptdelay (2 s) -- or at once
//          when the trigger is pulled while it is due. A PUMP shows it only on that pull (user 2026-11-23: every shot
//          leaves a pump due, and a prompt after every shot "can get very annoying").
// Every trigger case needs a NEW press made while the thing was already waiting: the press that fired the shot which
// left a pump due (or emptied the tube) is not the player asking.
//   MAG    over the belt pouch: the trigger pulled with the magazine out. Until a magazine is taken.
//   SHELL  over the belt pouch: the trigger pulled on an empty shell-fed gun with shells to load. Until one is taken.
// PULL first. Each fades out the moment the player takes hold of what it points at: the handle grabbed (and if it is
// let go with the rack not done, the delay starts again), a magazine or a shell in the hand. The game's own
// "still reloading" state has the reload ring (reloadring), so there is no WAIT prompt here.

namespace {   // with the declarations in ReloadEngine.cpp

bool      s_pr_rack_due = false;    // a rack is due now (slide_update, prompt_note_rack)
bool      s_pr_rack_held = false;   // the handle is in the hand
Vec3      s_pr_rack_w{};            // the handle's grab spot, UE world cm (the fallback)
Vec3      s_pr_rack_local{};        // ...in the aim controller's own frame, room metres (what the prompt rides)
int       s_pr_rack_dev = -1;       // the aim controller
uint32_t  s_pr_rack_tick = 0;       // the engine tick it was noted on (stale = the rack is not running)
long long s_pr_rack_since = 0;      // since when it has been due and not in the hand
bool      s_pr_rack_now = false;    // the trigger was pulled while it was due: shown without the delay
bool      s_pr_mag = false;         // latched by a trigger pull with the magazine out
bool      s_pr_shell = false;       // latched by a trigger pull on an empty shell-fed gun
bool      s_pr_warm = false;        // the words drawn (reload_prompt_prewarm) for this session
Vec3      s_pr_aim_room{};          // the aim controller as the handle spot was noted (room metres), and its turn
Quat      s_pr_aim_q{0.0f, 0.0f, 0.0f, 1.0f};
// THE HINT CALIBRATION'S LIVE PLACE (Engine_hint_cal.inl): while it runs, its hint is shown here, base and weapon together.
struct PromptCalLive { float off[3] = {0.0f, 0.0f, 0.0f}; float scale = 1.0f; int dir = -1; bool has_rot = false; float rot[3] = {0.0f, 0.0f, 0.0f}; };
PromptCalLive s_pr_cal;
bool      s_pr_cal_on = false;
int       s_hc_kind_shown();       // Engine_hint_cal.inl
bool      s_pr_trig_prev = false;   // the trigger was held last tick (a press is its rising edge)
bool      s_pr_rack_prev = false;   // last tick: a rack was due / the magazine was out / shells were wanted
bool      s_pr_mag_prev = false;
bool      s_pr_shell_prev = false;

// THE TOP OF THE DRAWN BELT MAGAZINE (or shell), world cm: the centre of its bounds raised to their top. The belt spot
// itself is the mesh's pivot, which sat to one side of a magazine and below a shell (user 2026-11-23).
#if HALO_VR_DEV
float s_pr_top_o[3] = {0.0f, 0.0f, 0.0f}, s_pr_top_e[3] = {0.0f, 0.0f, 0.0f};   // the last bounds read, for the log
#endif
// THE MESH'S OWN BOX, the fallback: K2_GetComponentBounds reads (0,0,0) with no size on the magazine marker (log
// 2026-12-01: every MAG hint frame refused, so the hint rode the body's frame and drifted off the belt magazine; the drop
// box met the same on 2026-11-24). The asset's box through the component's transform, its top as the world's up sees it.
bool prompt_mesh_top_asset(API::UObject* m, Vec3* out) {
    XformD cw{};
    if (m == nullptr || !sc_component_world(m, &cw)) return false;
    if (std::fabs(cw.tx) + std::fabs(cw.ty) + std::fabs(cw.tz) < 1e-3) return false;   // never placed: at the map origin
    // The asset's box, kept per marker and mesh in the component's own frame (unscaled): this runs every rendered frame
    // while the hint shows, so the asset is asked once, not each frame.
    static API::UObject* s_box_m = nullptr; static API::UObject* s_box_mesh = nullptr;
    static double s_box_mid[3] = {0, 0, 0}, s_box_half[3] = {0, 0, 0};
    auto** pm = m->get_property_data<API::UObject*>(L"StaticMesh");
    API::UObject* mesh = (pm != nullptr && !IsBadReadPtr(pm, sizeof(void*))) ? *pm : nullptr;
    if (mesh == nullptr) return false;
    const QD q{cw.qx, cw.qy, cw.qz, cw.qw};
    const double sc[3] = {std::fabs(cw.sx) > 1e-6 ? cw.sx : 1.0, std::fabs(cw.sy) > 1e-6 ? cw.sy : 1.0, std::fabs(cw.sz) > 1e-6 ? cw.sz : 1.0};
    if (m != s_box_m || mesh != s_box_mesh) {
        double wc[3], wh[3];
        if (!sp_mesh_box(m, cw, wc, wh, /*quiet=*/true)) return false;
        const double d[3] = {wc[0] - cw.tx, wc[1] - cw.ty, wc[2] - cw.tz};
        double l[3]; qd_rot(qd_conj(q), d, l);
        for (int i = 0; i < 3; ++i) { s_box_mid[i] = l[i] / sc[i]; s_box_half[i] = wh[i] / std::fabs(sc[i]); }
        s_box_m = m; s_box_mesh = mesh;
    }
    const double sl[3] = {s_box_mid[0] * sc[0], s_box_mid[1] * sc[1], s_box_mid[2] * sc[2]};
    double r0[3]; qd_rot(q, sl, r0);
    const double c[3] = {cw.tx + r0[0], cw.ty + r0[1], cw.tz + r0[2]};
    const double h[3] = {s_box_half[0] * std::fabs(sc[0]), s_box_half[1] * std::fabs(sc[1]), s_box_half[2] * std::fabs(sc[2])};
    double up = 0.0;
    for (int i = 0; i < 3; ++i) {
        double e[3] = {0.0, 0.0, 0.0}, r[3];
        e[i] = 1.0;
        qd_rot(q, e, r);
        up += std::fabs(r[2]) * h[i];
    }
    if (!std::isfinite(up) || up > 50.0) return false;
    *out = Vec3{(float)c[0], (float)c[1], (float)(c[2] + up)};
    return std::isfinite(out->x) && std::isfinite(out->y) && std::isfinite(out->z);
}
bool prompt_mesh_top(API::UObject* m, Vec3* out) {
    auto* cls = m != nullptr ? m->get_class() : nullptr;
    auto* fn = cls != nullptr ? cls->find_function(L"K2_GetComponentBounds") : nullptr;
    if (fn == nullptr) return g_cfg.reload_hint_belt_item && prompt_mesh_top_asset(m, out);
    auto* po = fn->find_property(L"Origin");
    auto* pe = fn->find_property(L"BoxExtent");
    alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
    if (po == nullptr || pe == nullptr || (size_t)fn->get_properties_size() > sizeof(p)) return false;
    const int32_t oo = po->get_offset(), oe = pe->get_offset();
    if (oo < 0 || oe < 0 || (size_t)oo + 24 > sizeof(p) || (size_t)oe + 24 > sizeof(p)) return false;
    m->process_event(fn, p);
    const double* o = reinterpret_cast<const double*>(p + oo);
    const double* e = reinterpret_cast<const double*>(p + oe);
#if HALO_VR_DEV
    for (int i = 0; i < 3; ++i) { s_pr_top_o[i] = (float)o[i]; s_pr_top_e[i] = (float)e[i]; }
#endif
    for (int i = 0; i < 3; ++i) if (!std::isfinite(o[i]) || !std::isfinite(e[i])) return false;
    if (std::fabs(o[0]) + std::fabs(o[1]) + std::fabs(o[2]) < 1e-3 || e[2] <= 0.0 || e[2] > 50.0) return g_cfg.reload_hint_belt_item && prompt_mesh_top_asset(m, out);
    *out = Vec3{(float)o[0], (float)o[1], (float)(o[2] + e[2])};
    return true;
}

void prompt_note_rack(bool due, bool held, const Vec3& zone_room, const Vec3& aim_room, const Quat& aim_q, int aim_index,
                      const Vec3& world) {
    const long long now = now_ticks();
    if (!due) {
        s_pr_rack_due = false;
        s_pr_rack_now = false;
        s_pr_rack_since = 0;
    } else {
        // Newly due, or let go with the rack still due: the delay runs again from now (a grab is the player
        // answering the prompt; letting go unfinished earns it back only after the same wait).
        if (!s_pr_rack_due || (s_pr_rack_held && !held)) { s_pr_rack_since = now; s_pr_rack_now = false; }
        s_pr_rack_due = true;
    }
    s_pr_rack_held = held;
    s_pr_rack_w = world;
    // The zone and the hand come from the same snapshot, so their difference is the zone in the hand's frame exactly.
    s_pr_rack_local = quat_rotate(quat_conj(aim_q), Vec3{zone_room.x - aim_room.x, zone_room.y - aim_room.y, zone_room.z - aim_room.z});
    s_pr_rack_dev = aim_index;
    s_pr_aim_room = aim_room; s_pr_aim_q = aim_q;
    s_pr_rack_tick = s_engine_tick;
}

// The belt spot the MAG / SHELL hint marks with no offset: the top of the drawn belt item, else the belt point.
Vec3 prompt_belt_spot() {
    Vec3 spot = s_belt_room;
    Vec3 top{};
    if (auto* bm = s_pr_belt_mesh.get(); bm != nullptr && s_engine_tick - s_pr_belt_mesh_tick <= 30u && prompt_mesh_top(bm, &top))
        spot = reload_world_room(top, s_snap.head);
    return spot;
}
// The chevron a hint has with nothing set: INSERT's points up into the well, the rest down onto what they mark.
// A gun loaded through a door on top (the shotgun) points INSERT down into it.
int prompt_default_dir(int kind) { return kind == 3 && !rw_held().have_port ? 2 : 0; }
// Where a hint goes for the weapon in hand: the base plus this weapon's own, or the calibration's live values. The
// chevron and the turned rotation are the weapon's own when it has them, else the base's.
void prompt_adj(int kind, float off_m[3], float* scale, int* dir = nullptr, bool* has_rot = nullptr, float rot[3] = nullptr) {
    if (s_pr_cal_on && s_cal_mode == 12 && s_hc_kind_shown() == kind) {
        for (int i = 0; i < 3; ++i) off_m[i] = s_pr_cal.off[i] * 0.01f;
        *scale = s_pr_cal.scale;
        if (dir) *dir = s_pr_cal.dir >= 0 ? s_pr_cal.dir : prompt_default_dir(kind);
        if (has_rot) *has_rot = s_pr_cal.has_rot;
        if (rot) for (int i = 0; i < 3; ++i) rot[i] = s_pr_cal.rot[i];
        return;
    }
    const rw::PromptAdj& b = s_rw_table.prompt_base[kind];
    const rw::PromptAdj& w = rw_held().prompt[kind];
    for (int i = 0; i < 3; ++i) off_m[i] = (b.off[i] + w.off[i]) * 0.01f;
    *scale = b.scale * w.scale;
    if (dir) *dir = w.dir >= 0 ? w.dir : b.dir >= 0 ? b.dir : prompt_default_dir(kind);
    const rw::PromptAdj& r = w.has_rot ? w : b;
    if (has_rot) *has_rot = r.has_rot;
    if (rot) for (int i = 0; i < 3; ++i) rot[i] = r.rot[i];
}
// A hint turned with the gun (reloadhintturn) with no rotation of its own faces out of the gun's side toward the
// player: its picture looks along the gun's right (left for a left-handed aim), upright with the gun.
void prompt_default_rot(float rot[3]) { rot[0] = 0.0f; rot[1] = g_cfg.aim_left_hand ? -90.0f : 90.0f; rot[2] = 0.0f; }

// THE DRAWN PART a hint rides, and its rotation, read now. kind 0 (PULL): the gun's rack part, its world centre the one
// the rack zone tests use (sl_part_world_now), the rotation that component's own. kind 3 (INSERT): the gun's magazine
// (hidden while out), where a magazine seats (mag_well_world_now); on a gun loaded through a door (the shotgun's
// loadPort) that door's mouth, in the gun mesh's frame. kinds 1 / 2 (MAG / SHELL): the magazine or shell
// drawn on the belt, at its top, in its own frame.
bool prompt_part_frame(int kind, Vec3* centre, Quat* q) {
    Vec3 rot{};
    if (kind == 1 || kind == 2) {
        // Off by default (reloadhintbeltitem): MAG / SHELL stay in the body's frame at the belt, where saved hints were placed.
        if (!g_cfg.reload_hint_belt_item) return false;
        auto* bm = s_pr_belt_mesh.get();
        const bool fresh = bm != nullptr && s_engine_tick - s_pr_belt_mesh_tick <= 30u;
        const bool top = fresh && prompt_mesh_top(bm, centre);
        const bool turned = top && call_ret_vec3(bm, L"K2_GetComponentRotation", &rot);
#if HALO_VR_DEV
        // WHY THE BELT ITEM'S FRAME IS NOT READ (the MAG hint then rides the body's frame instead), every 5 s at most.
        if (!turned && g_cfg.reload_vr_log) {
            static long long s_said = 0;
            if (now_ticks() - s_said > ms_to_ticks(5000)) {
                s_said = now_ticks();
                API::get()->log_info("[Halo-CampE-UEVR] PROMPT belt item frame unread: %s (bounds origin %.1f %.1f %.1f, extent %.1f %.1f %.1f)",
                                     bm == nullptr ? "no belt mesh" : !fresh ? "belt mesh stale" : !top ? "mesh top refused" : "rotation unread",
                                     s_pr_top_o[0], s_pr_top_o[1], s_pr_top_o[2], s_pr_top_e[0], s_pr_top_e[1], s_pr_top_e[2]);
            }
        }
#endif
        if (!turned) return false;
    } else if (kind == 3 && rw_held().have_port) {
        Vec3 home{}; QD qm{}, qh{};
        if (!port_world(rw_held(), centre, &home, &qm, &qh)) return false;
        *q = Quat{(float)qh.x, (float)qh.y, (float)qh.z, (float)qh.w};
        return std::isfinite(centre->x) && std::isfinite(centre->y) && std::isfinite(centre->z) && std::isfinite(q->w);
    } else if (kind == 3) {
        bool rot_ok = false;
        if (!mag_well_world_now(centre, &rot, &rot_ok) || !rot_ok) return false;
    } else {
        void* key = nullptr;
        if (!sl_part_world_now(centre, &key) || key == nullptr) return false;
        if (!call_ret_vec3(static_cast<API::UObject*>(key), L"K2_GetComponentRotation", &rot)) return false;
    }
    if (!std::isfinite(rot.x) || !std::isfinite(rot.y) || !std::isfinite(rot.z)) return false;
    if (!std::isfinite(centre->x) || !std::isfinite(centre->y) || !std::isfinite(centre->z)) return false;
    *q = rotator_to_quat(rot.x, rot.y, rot.z);
    return true;
}
// A gun-frame offset in real cm (right, up, back) as a world displacement: the part's axes are forward x, right y, up z.
Vec3 prompt_part_offset(const Quat& q, const float off_cm[3]) {
    const float k = uevr_cm_per_metre_cached() * 0.01f;   // real cm -> UE cm, at the player's world scale
    return quat_rotate(q, Vec3{-off_cm[2] * k, off_cm[0] * k, off_cm[1] * k});
}

// reloadhintturn: a hint on the gun keeps its rotation in the gun's frame (its own, or facing out of the gun's side).
void prompt_turn(ReloadPromptSpot& at) {
    const bool had = at.turn;   // prompt_adj wrote whether a rotation is set into `turn`
    // A belt hint turns only once placed that way: a belt item's own axes give no sensible facing to start from.
    at.turn = g_cfg.reload_hint_turn && at.part && (had || at.part_kind == 0 || at.part_kind == 3);
    if (at.turn && !had) prompt_default_rot(at.turn_rot);
}
void hint_outline_tick(int due);   // Engine_hint_outline.inl: draws the outline for the hint due (-1 none)
bool hint_outline_ready(int kind); // ...and whether it has something to outline for it
bool      s_pr_ins_now = false;     // the trigger asked for the INSERT hint
long long s_pr_ins_since = 0;       // since when a magazine has been in the hand

void prompt_tick() {
    // The words are drawn once per session, the first time the engine runs with the layer up (the read-back of the
    // game's font waits for the GPU, which belongs at a quiet moment, not the instant the first prompt is due).
    if (!s_pr_warm && g_cfg.reload_prompts) {
        int cw = 0, ch = 0;
        xrlayer_prompt_cell(&cw, &ch);
        if (cw > 0) s_pr_warm = true;
    }
    if (s_pr_warm && g_cfg.reload_prompts) reload_prompt_prewarm();   // one word a tick until all are drawn
    const long long now = now_ticks();
    const long long fire = g_ft_fire_at.load(std::memory_order_relaxed);
    const bool held_now = fire != 0 && now - fire < ms_to_ticks(150);   // the player's own fire input, this moment
    const bool trig = held_now && !s_pr_trig_prev;                      // ...pressed just now
    s_pr_trig_prev = held_now;
    const bool on = g_cfg.reload_prompts && reload_manual_available() && !rw_manual_off() && s_cal_mode == 0 && s_snap.poses_ok;
    // CALIBRATING A HINT: that one is shown all the time, wherever it is being put.
    const bool cal = s_pr_cal_on && s_cal_mode == 12 && s_snap.poses_ok;
    const int cal_kind = cal ? s_hc_kind_shown() : -1;

    // MAG: latched by the trigger with the magazine out; gone once a magazine is in the hand (the state moves on).
    if (s_reload != ReloadState::MagOut) s_pr_mag = false;
    else if (trig && s_pr_mag_prev) s_pr_mag = true;
    s_pr_mag_prev = s_reload == ReloadState::MagOut;
    // SHELL: latched by the trigger on an empty shell-fed gun with a shell to load; gone once one is in the hand (the
    // state leaves Idle) or in the tube.
    const bool shells_wanted = s_reload == ReloadState::Idle && rw_shell_feed() && am_pouch_open() && s_am_have &&
                               s_am.loaded() == 0;
    if (!shells_wanted) s_pr_shell = false;
    else if (trig && s_pr_shell_prev) s_pr_shell = true;
    s_pr_shell_prev = shells_wanted;
    // PULL: due, fresh this tick, not in the hand, and the delay run (or the trigger asked).
    const bool rack_fresh = s_pr_rack_due && (s_engine_tick - s_pr_rack_tick) <= 2u;
    if (rack_fresh && trig && s_pr_rack_prev && !s_pr_rack_held) s_pr_rack_now = true;
    s_pr_rack_prev = rack_fresh;
    const bool pump = rw_held().rack.motion == rw::Motion::Pump;
    const bool pull = rack_fresh && !s_pr_rack_held &&
                      (s_pr_rack_now || (!pump && now - s_pr_rack_since >= ms_to_ticks(std::clamp(g_cfg.reload_prompt_delay_ms, 0, 20000))));
    const bool belt_fresh = s_belt_seen && (s_engine_tick - s_belt_tick) <= 2u;

    ReloadPromptKind want = ReloadPromptKind::None;
    ReloadPromptSpot at;
    float adj[3] = {0.0f, 0.0f, 0.0f}, scale = 1.0f;
    // Calibrating PULL it shows whether or not a rack is due: the handle's spot is noted every tick either way.
    const bool rack_seen = (s_engine_tick - s_pr_rack_tick) <= 2u;
    if (((on && pull) || (cal_kind == 0 && rack_seen)) && s_pr_rack_dev >= 0) {
        want = ReloadPromptKind::Pull;
        prompt_adj(0, adj, &scale, &at.dir, &at.turn, at.turn_rot);
        // ON THE DRAWN GUN, when its rack part can be read: the overlay is put where the gun's part is, every rendered
        // frame (reload_prompt_frame), and its offset is fixed in the gun's frame -- a point on the gun, at its true depth
        // in stereo and on the same line of sight in mono (user 2026-11-24: "I want them tracked in game world space so
        // they look proper as the gun moves"). The controller frame below is the fallback: the visible gun is posed by
        // Player IK with smoothing and reach limits, so a point riding the controller drifted from the handle it marks.
        Vec3 pc{}; Quat pq{};
        if (prompt_part_frame(0, &pc, &pq)) {
            at.part = true; at.part_kind = 0;
            for (int i = 0; i < 3; ++i) at.part_off_cm[i] = adj[i] * 100.0f;
            const Vec3 o = prompt_part_offset(pq, at.part_off_cm);
            at.world = Vec3{pc.x + o.x, pc.y + o.y, pc.z + o.z};
        }
        at.device = true;
        at.device_index = s_pr_rack_dev;
        at.use_aim = true;   // as slide_update reads the aim hand
        // THE SPOT rides the controller (the handle turns with the gun); THE OFFSET from it is right / up / back as the
        // player faces, so the words stay above the handle however the gun is rolled or pitched (user 2026-11-24: "it
        // doesn't stay locationally over the charging handle ... if I pitch it it ends up far off it"). An offset in the
        // controller's frame swung around the handle with every turn of the wrist.
        at.local_m = s_pr_rack_local;
        at.view_off_m = Vec3{adj[0], adj[1], adj[2]};
        if (!at.part) at.world = s_pr_rack_w;
        at.scale = scale;
        prompt_turn(at);
    } else if (((on && (s_pr_mag || s_pr_shell)) || cal_kind == 1 || cal_kind == 2) && belt_fresh) {
        want = cal_kind == 2 || (cal_kind < 0 && s_pr_shell) ? ReloadPromptKind::Shell : ReloadPromptKind::Mag;
        prompt_adj(want == ReloadPromptKind::Shell ? 2 : 1, adj, &scale, &at.dir);
        at.scale = scale;
        // The pouch belongs to the body: the room offset from the head, both from the room the poses report. The spot is
        // the top of the magazine (or shell) drawn there, read this tick and taken into the same room.
        Vec3 spot = prompt_belt_spot();
        // The offset is in the body's frame at the belt (right, up, back), turned as the belt point is.
        spot = Vec3{spot.x + adj[0] * s_belt_yc + adj[2] * s_belt_ys, spot.y + adj[1], spot.z - adj[0] * s_belt_ys + adj[2] * s_belt_yc};
        at.room_m = Vec3{spot.x - s_snap.head.x, spot.y - s_snap.head.y, spot.z - s_snap.head.z};
        at.world = reload_hand_world(spot, s_snap.head);
        // ON THE DRAWN BELT ITEM, when it can be read: as PULL rides the gun's part -- re-read every rendered frame, the
        // offset in the item's own frame (user 2026-11-24: "apply these fixes to the mag hint"). The body frame above is
        // the fallback.
        const int bk = want == ReloadPromptKind::Shell ? 2 : 1;
        Vec3 pc{}; Quat pq{};
        if (prompt_part_frame(bk, &pc, &pq)) {
            prompt_adj(bk, adj, &scale, &at.dir, &at.turn, at.turn_rot);
            at.part = true; at.part_kind = bk;
            for (int i = 0; i < 3; ++i) at.part_off_cm[i] = adj[i] * 100.0f;
            const Vec3 o = prompt_part_offset(pq, at.part_off_cm);
            at.world = Vec3{pc.x + o.x, pc.y + o.y, pc.z + o.z};
            prompt_turn(at);
        }
    }
    // INSERT (outline only): a magazine in the hand and not yet home, on PULL's terms -- the same wait, or at once when
    // the trigger asks.
    // Its own wait (reloadinsertdelay) from the moment a magazine is in the hand and NOT being pushed in (the push by the
    // weapon's animation, ma_on_gun; the slide onto the well's axis, s_slide_start; a port's): the push starting
    // takes it away, and a magazine drawn back off the mouth starts the wait again (user 2026-11-24).
    // A shell held for a gun with a load door counts as a magazine here (user 2026-11-24: "make INSERT hint show for
    // shotgun when a shell is held"); a shell-fed gun with no door has nowhere to point.
    // Not for the magazine that came OUT of the gun (s_ma_spent; user 2026-11-25: "we don't really want players
    // reinserting those"): it can still go back in, it just is not asked for.
    const bool ins_wait = s_reload == ReloadState::MagHeld && (!rw_shell_feed() || rw_held().have_port) && !ma_on_gun() &&
                          s_slide_start == 0 && !s_port_active && !s_ma_spent;
    if (!ins_wait) { s_pr_ins_since = 0; s_pr_ins_now = false; }
    else { if (s_pr_ins_since == 0) s_pr_ins_since = now; if (trig) s_pr_ins_now = true; }
    const bool ins = on && ins_wait && (s_pr_ins_now || now - s_pr_ins_since >= ms_to_ticks(std::clamp(g_cfg.reload_insert_delay_ms, 0, 20000)));
    // INSERT AS WORDS TOO: under the magazine well, on the drawn gun's magazine, its chevron pointing up into it by default.
    if (want == ReloadPromptKind::None && (ins || cal_kind == 3)) {
        Vec3 pc{}; Quat pq{};
        if (prompt_part_frame(3, &pc, &pq)) {
            want = ReloadPromptKind::Insert;
            prompt_adj(3, adj, &scale, &at.dir, &at.turn, at.turn_rot);
            at.part = true; at.part_kind = 3;
            for (int i = 0; i < 3; ++i) at.part_off_cm[i] = adj[i] * 100.0f;
            const Vec3 o = prompt_part_offset(pq, at.part_off_cm);
            at.world = Vec3{pc.x + o.x, pc.y + o.y, pc.z + o.z};
            at.scale = scale;
            prompt_turn(at);
        }
    }
    const int due = want == ReloadPromptKind::Pull ? 0 : want == ReloadPromptKind::Mag ? 1 : want == ReloadPromptKind::Shell ? 2 :
                    (want == ReloadPromptKind::Insert || ins) ? 3 : -1;
    hint_outline_tick(cal ? -1 : due);
    // THE WORDS: with the outline alone (reloadhintstyle 1) they stand in where there is nothing to outline, and a hint
    // being placed by hand is always the words.
    const bool words = cal || g_cfg.reload_hint_style != 1 || !hint_outline_ready(due);
    reload_prompt_show(words ? want : ReloadPromptKind::None, at);
    // WHY NO HINT (reloadvrlog; user 2026-11-23: no hint shows in play, any weapon, while the calibration shows them):
    // every gate the decision above passes through, and slot 14's submit counts, logged when any of them changes (at
    // most twice a second), so one test names the gate.
#if HALO_VR_DEV
    if (g_cfg.reload_vr_log) {
        static std::string s_last;
        static long long s_last_at = 0;
        uint32_t cand = 0, dropped = 0; int why = 0;
        xrlayer_slot_counts(XRLAYER_SLOT_PROMPT, &cand, &dropped, &why);
        char b[400];
        sprintf_s(b, sizeof(b), "want=%d on=%d [prompts=%d manual=%d off=%d calmode=%d poses=%d] pull: due=%d fresh=%d held=%d dev=%d now=%d waited=%d pump=%d "
                  "| trig=%d fire=%d | mag: state=%d latched=%d shell=%d belt=%d",
                  (int)want, (int)on, (int)g_cfg.reload_prompts, (int)reload_manual_available(), (int)rw_manual_off(), s_cal_mode, (int)s_snap.poses_ok,
                  (int)s_pr_rack_due, (int)rack_fresh, (int)s_pr_rack_held, s_pr_rack_dev, (int)s_pr_rack_now,
                  (int)(s_pr_rack_since != 0 && now - s_pr_rack_since >= ms_to_ticks(std::clamp(g_cfg.reload_prompt_delay_ms, 0, 20000))), (int)pump,
                  (int)trig, (int)held_now, (int)s_reload, (int)s_pr_mag, (int)s_pr_shell, (int)belt_fresh);
        if (s_last != b && now - s_last_at > ms_to_ticks(500)) {
            s_last = b; s_last_at = now;
            API::get()->log_info("[Halo-CampE-UEVR] PROMPT %s | slot14 cand=%u dropped=%u last=%d", b, cand, dropped, why);
        }
    }
#endif
}

}  // namespace
