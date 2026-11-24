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
struct PromptCalLive { float off[3] = {0.0f, 0.0f, 0.0f}; float scale = 1.0f; };
PromptCalLive s_pr_cal;
bool      s_pr_cal_on = false;
int       s_hc_kind_shown();       // Engine_hint_cal.inl
bool      s_pr_trig_prev = false;   // the trigger was held last tick (a press is its rising edge)
bool      s_pr_rack_prev = false;   // last tick: a rack was due / the magazine was out / shells were wanted
bool      s_pr_mag_prev = false;
bool      s_pr_shell_prev = false;

// THE TOP OF THE DRAWN BELT MAGAZINE (or shell), world cm: the centre of its bounds raised to their top. The belt spot
// itself is the mesh's pivot, which sat to one side of a magazine and below a shell (user 2026-11-23).
bool prompt_mesh_top(API::UObject* m, Vec3* out) {
    auto* cls = m != nullptr ? m->get_class() : nullptr;
    auto* fn = cls != nullptr ? cls->find_function(L"K2_GetComponentBounds") : nullptr;
    if (fn == nullptr) return false;
    auto* po = fn->find_property(L"Origin");
    auto* pe = fn->find_property(L"BoxExtent");
    alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
    if (po == nullptr || pe == nullptr || (size_t)fn->get_properties_size() > sizeof(p)) return false;
    const int32_t oo = po->get_offset(), oe = pe->get_offset();
    if (oo < 0 || oe < 0 || (size_t)oo + 24 > sizeof(p) || (size_t)oe + 24 > sizeof(p)) return false;
    m->process_event(fn, p);
    const double* o = reinterpret_cast<const double*>(p + oo);
    const double* e = reinterpret_cast<const double*>(p + oe);
    for (int i = 0; i < 3; ++i) if (!std::isfinite(o[i]) || !std::isfinite(e[i])) return false;
    if (std::fabs(o[0]) + std::fabs(o[1]) + std::fabs(o[2]) < 1e-3 || e[2] < 0.0 || e[2] > 50.0) return false;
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
// Where a hint goes for the weapon in hand: the base plus this weapon's own, or the calibration's live values.
void prompt_adj(int kind, float off_m[3], float* scale) {
    if (s_pr_cal_on && s_cal_mode == 12 && s_hc_kind_shown() == kind) {
        for (int i = 0; i < 3; ++i) off_m[i] = s_pr_cal.off[i] * 0.01f;
        *scale = s_pr_cal.scale;
        return;
    }
    const rw::PromptAdj& b = s_rw_table.prompt_base[kind];
    const rw::PromptAdj& w = rw_held().prompt[kind];
    for (int i = 0; i < 3; ++i) off_m[i] = (b.off[i] + w.off[i]) * 0.01f;
    *scale = b.scale * w.scale;
}

// THE DRAWN GUN'S RACK PART and its rotation, read now: the frame PULL rides. The part's world centre is the one the rack
// zone tests use (sl_part_world_now); the rotation is that component's own.
bool prompt_part_frame(Vec3* centre, Quat* q) {
    void* key = nullptr;
    if (!sl_part_world_now(centre, &key) || key == nullptr) return false;
    Vec3 rot{};
    if (!call_ret_vec3(static_cast<API::UObject*>(key), L"K2_GetComponentRotation", &rot)) return false;
    if (!std::isfinite(rot.x) || !std::isfinite(rot.y) || !std::isfinite(rot.z)) return false;
    *q = rotator_to_quat(rot.x, rot.y, rot.z);
    return true;
}
// A gun-frame offset in real cm (right, up, back) as a world displacement: the part's axes are forward x, right y, up z.
Vec3 prompt_part_offset(const Quat& q, const float off_cm[3]) {
    const float k = uevr_cm_per_metre_cached() * 0.01f;   // real cm -> UE cm, at the player's world scale
    return quat_rotate(q, Vec3{-off_cm[2] * k, off_cm[0] * k, off_cm[1] * k});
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
        if (cw > 0) { s_pr_warm = true; reload_prompt_prewarm(); }
    }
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
        prompt_adj(0, adj, &scale);
        // ON THE DRAWN GUN, when its rack part can be read: the overlay is put where the gun's part is, every rendered
        // frame (reload_prompt_frame), and its offset is fixed in the gun's frame -- a point on the gun, at its true depth
        // in stereo and on the same line of sight in mono (user 2026-11-24: "I want them tracked in game world space so
        // they look proper as the gun moves"). The controller frame below is the fallback: the visible gun is posed by
        // Player IK with smoothing and reach limits, so a point riding the controller drifted from the handle it marks.
        Vec3 pc{}; Quat pq{};
        if (prompt_part_frame(&pc, &pq)) {
            at.part = true;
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
    } else if (((on && (s_pr_mag || s_pr_shell)) || cal_kind == 1 || cal_kind == 2) && belt_fresh) {
        want = cal_kind == 2 || (cal_kind < 0 && s_pr_shell) ? ReloadPromptKind::Shell : ReloadPromptKind::Mag;
        prompt_adj(want == ReloadPromptKind::Shell ? 2 : 1, adj, &scale);
        at.scale = scale;
        // The pouch belongs to the body: the room offset from the head, both from the room the poses report. The spot is
        // the top of the magazine (or shell) drawn there, read this tick and taken into the same room.
        Vec3 spot = prompt_belt_spot();
        // The offset is in the body's frame at the belt (right, up, back), turned as the belt point is.
        spot = Vec3{spot.x + adj[0] * s_belt_yc + adj[2] * s_belt_ys, spot.y + adj[1], spot.z - adj[0] * s_belt_ys + adj[2] * s_belt_yc};
        at.room_m = Vec3{spot.x - s_snap.head.x, spot.y - s_snap.head.y, spot.z - s_snap.head.z};
        at.world = reload_hand_world(spot, s_snap.head);
    }
    // INSERT (outline only): a magazine in the hand and not yet home, on PULL's terms -- the same wait, or at once when
    // the trigger asks.
    const bool ins_wait = s_reload == ReloadState::MagHeld && !rw_shell_feed();
    if (!ins_wait) { s_pr_ins_since = 0; s_pr_ins_now = false; }
    else { if (s_pr_ins_since == 0) s_pr_ins_since = now; if (trig) s_pr_ins_now = true; }
    const bool ins = on && ins_wait && (s_pr_ins_now || now - s_pr_ins_since >= ms_to_ticks(std::clamp(g_cfg.reload_prompt_delay_ms, 0, 20000)));
    const int due = want == ReloadPromptKind::Pull ? 0 : want == ReloadPromptKind::Mag ? 1 : want == ReloadPromptKind::Shell ? 2 : ins ? 3 : -1;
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
