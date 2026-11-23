// THE RELOAD PROMPTS (reloadprompts; ReloadPrompt.cpp draws and places them). Included by ReloadEngine.cpp.
//
// A waypoint over what a stalled manual reload is waiting on, after the shape of the Halo MCC VR mod's reload prompts:
//   PULL   over the charging handle: a round is waiting to be chambered (a rack due after a seat, or an empty chamber
//          with rounds in the magazine) and the handle has not been worked for reloadpromptdelay (2 s) -- or at once
//          when the trigger is pulled while it is due.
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
    s_pr_rack_tick = s_engine_tick;
}

void prompt_tick() {
    // The words are drawn once per session, the first time the engine runs with the layer up (the read-back of the
    // game's font waits for the GPU, which belongs at a quiet moment, not the instant the first prompt is due).
    if (!s_pr_warm && g_cfg.reload_prompts) {
        int cw = 0, ch = 0;
        xrlayer_text_cell(&cw, &ch);
        if (cw > 0) { s_pr_warm = true; reload_prompt_prewarm(); }
    }
    const long long now = now_ticks();
    const long long fire = g_ft_fire_at.load(std::memory_order_relaxed);
    const bool trig = fire != 0 && now - fire < ms_to_ticks(150);   // the player's own fire input, this moment
    const bool on = g_cfg.reload_prompts && reload_manual_available() && !rw_manual_off() && s_cal_mode == 0 && s_snap.poses_ok;

    // MAG: latched by the trigger with the magazine out; gone once a magazine is in the hand (the state moves on).
    if (s_reload != ReloadState::MagOut) s_pr_mag = false;
    else if (trig) s_pr_mag = true;
    // SHELL: latched by the trigger on an empty shell-fed gun with a shell to load; gone once one is in the hand (the
    // state leaves Idle) or in the tube.
    const bool shells_wanted = s_reload == ReloadState::Idle && rw_shell_feed() && am_pouch_open() && s_am_have &&
                               s_am.loaded() == 0;
    if (!shells_wanted) s_pr_shell = false;
    else if (trig) s_pr_shell = true;
    // PULL: due, fresh this tick, not in the hand, and the delay run (or the trigger asked).
    const bool rack_fresh = s_pr_rack_due && (s_engine_tick - s_pr_rack_tick) <= 2u;
    if (rack_fresh && trig && !s_pr_rack_held) s_pr_rack_now = true;
    const bool pull = rack_fresh && !s_pr_rack_held &&
                      (s_pr_rack_now || now - s_pr_rack_since >= ms_to_ticks(std::clamp(g_cfg.reload_prompt_delay_ms, 0, 20000)));
    const bool belt_fresh = s_belt_seen && (s_engine_tick - s_belt_tick) <= 2u;

    ReloadPromptKind want = ReloadPromptKind::None;
    ReloadPromptSpot at;
    if (on && pull && s_pr_rack_dev >= 0) {
        want = ReloadPromptKind::Pull;
        at.device = true;
        at.device_index = s_pr_rack_dev;
        at.use_aim = true;   // as slide_update reads the aim hand
        at.local_m = s_pr_rack_local;
        at.world = s_pr_rack_w;
    } else if (on && (s_pr_mag || s_pr_shell) && belt_fresh) {
        want = s_pr_shell ? ReloadPromptKind::Shell : ReloadPromptKind::Mag;
        // The pouch belongs to the body: the room offset from the head, both from the room the poses report.
        at.room_m = Vec3{s_belt_room.x - s_snap.head.x, s_belt_room.y - s_snap.head.y, s_belt_room.z - s_snap.head.z};
        at.world = reload_hand_world(s_belt_room, s_snap.head);
    }
    reload_prompt_show(want, at);
}

}  // namespace
