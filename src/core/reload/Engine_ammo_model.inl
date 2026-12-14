// core reload engine (runs while reloadvr or slidevr is on): the player's own ammunition count, on the game's.
// Textual fragment, included by core/reload/ReloadEngine.cpp in its anonymous namespace, after the rack. Not compiled on its own.
//
// THE PLAYER'S OWN AMMUNITION (core/reload/AmmoModel). While the manual reload runs, the gun in the
// player's hands is counted here -- a magazine in or out and a chamber -- apart from the game's count,
// which is let run AHEAD: the game reloads by itself and nothing at the input level stops it, so its
// refill is hidden and the player's hands decide what is loaded. Three things read this count:
//   * the trigger: held back when the next shot needs a round the player does not have (am_blocks);
//   * every counter: the GetMagazine presentation hook shows ours (core/reload/Magazine.hpp);
//   * the press: the game's reload is pressed only when the game has something to load, checked to
//     have been taken, and pressed again to catch the game up when it fell behind the player's hands.
// Nothing here writes the game. Game thread, once per engine tick (am_tick), plus the hand events.

ammo::Model  s_am;
bool         s_am_on = false;          // reloadvr is managing the count
bool         s_am_have = false;        // a held weapon with a magazine is being counted this tick
MagazineRead s_am_mag{};               // this tick's read of the game's magazine
int32_t      s_am_datum = -1;
bool         s_am_prev_reloading = false;
int          s_am_mismatch = 0;        // ticks the gesture and the count have disagreed about the magazine
int          s_am_shown_loaded = -1, s_am_shown_reserve = -1;   // what the counters were last refreshed to
int          s_am_game_loaded = -1;    // the game's loaded count last tick: a change is a game event the HUD drew
long long    s_am_press_at = 0;        // our last press that went out, while it is being checked (0 = none)
int          s_am_press_tries = 0;     // presses sent for the current need
long long    s_am_catchup_at = 0;
int          s_am_catchups = 0;
std::atomic<bool> g_am_block{false};   // the count holds the trigger back (read on any thread)
std::atomic<bool> g_rw_shell_now{false};   // the weapon in hand is loaded by the shell (read on any thread)
int          s_shell_pending = 0;      // shells pushed in ahead of the game: each counts when the game has loaded one more
bool         s_am_tint = false;        // the cradle is tinted for "loaded, nothing chambered"
// THE MAGAZINE THE GAME HAS ALREADY LOADED. With the magazine out, the game's reload (sent at the drop, the grab
// or the chambered shot) loads the magazine the player is about to seat; a gun the game had full at the drop is
// the same. From then the game's count IS that magazine, so the seat takes it (Model::seat_mag(true)): a
// chambered round fired after the game's reload finished comes off it instead of a second reload being sent
// for one round (user 2026-11-12: "it will have to be minus one, but that just means it catches up").
bool         s_am_game_fresh = false;
int          s_am_out_min = -1;        // the game's lowest count since the magazine came out (-1 = not out)
// THE RELOAD RING (reloadring, D2): the game's reload as a fraction, while the player waits on it.
long long    s_rg_credit_at = 0;       // the game credited the rounds (ReloadTimer reached 0) this reload
float        s_rg_timer0 = 0.0f;       // ReloadTimer when the reload began, seconds
long long    s_rg_t0 = 0;
std::string  s_rg_key;                 // the weapon this reload belongs to (read once, at its start)
int          s_rg_loaded0 = 0;         // the game's count when its reload began
int          s_rg_loaded_last = 0;     // ...and last tick: a rise mid-reload is one round loaded
float        s_rg_round_t0 = 0.0f;     // ReloadTimer as it re-armed for the round now loading
float        s_rg_shown = -2.0f;       // the fill last handed to the layer (-1 hidden)
struct RgWeapon { std::string key; float tail_ms = 0.0f; bool per_round = false; };
RgWeapon     s_rg_wpn[8];              // per weapon: credit -> end of the reload, and round-by-round loading
RgWeapon* rg_find(const std::string& key) {
    for (auto& w : s_rg_wpn) if (!w.key.empty() && w.key == key) return &w;
    return nullptr;
}
RgWeapon* rg_slot(const std::string& key) {
    if (RgWeapon* w = rg_find(key)) return w;
    for (auto& w : s_rg_wpn) if (w.key.empty()) { w.key = key; return &w; }
    s_rg_wpn[0] = RgWeapon{}; s_rg_wpn[0].key = key;
    return &s_rg_wpn[0];
}
float rg_tail_ms(const std::string& key) {
    const RgWeapon* w = rg_find(key);
    // Measured 570 ms (Magnum) to 1230 ms (Battle Rifle); a first guess until this weapon is seen.
    return (w != nullptr && w->tail_ms > 0.0f) ? w->tail_ms : 700.0f;
}
void rg_tail_learn(const std::string& key, float ms) {
    if (key.empty() || ms < 50.0f || ms > 4000.0f) return;
    rg_slot(key)->tail_ms = ms;
}
// A weapon that loads ONE ROUND AT A TIME (the shotgun, measured: ~1.0 s to the first shell, then one
// every 0.52 s, ReloadTimer re-armed for each and the game's count rising during the reload). Known by
// name before its first reload, learned from the game after.
bool rg_per_round(const std::string& key) {
    if (const RgWeapon* w = rg_find(key)) if (w->per_round) return true;
    return key.find("Shotgun") != std::string::npos || key.find("shotgun") != std::string::npos;
}
void rg_show(float f) {
    if (f == s_rg_shown) return;
    s_rg_shown = f;
    xrlayer_reload_ring(f);
    if (g_cfg.reload_vr_log && g_cfg.reload_ring == 1) {
        if (f < 0.0f) API::get()->log_info("[Halo-CampE-UEVR] RING hidden");
        else API::get()->log_info("[Halo-CampE-UEVR] RING %.2f (game %d/%d, timer %.3f, ours %d)", f, s_am_mag.loaded,
                                  s_am_mag.loaded_max, s_am_mag.reload_timer, s_am.loaded());
    }
}
// One tick of the ring. A MAGAZINE weapon's reload runs in two parts: ReloadTimer counting down to the
// moment the rounds are credited, then the rest of the animation until bReloading falls (measured on the
// Magnum and the Battle Rifle); the ring fills over both, the second part sized by what it took on this
// weapon last time. A ROUND-BY-ROUND weapon fills by the rounds still to come, each by its own timer, and
// is done when the game holds the player's count: the shotgun fires through the rest of its own reload
// (measured: the shot went out 150 ms after the round that matched the player's count, mid-reload).
void rg_tick(const MagazineRead& m, bool waiting) {
    const long long nowt = now_ticks();
    if (m.reloading && !s_am_prev_reloading) {
        s_rg_t0 = nowt; s_rg_timer0 = m.reload_timer > 0.05f ? m.reload_timer : 0.05f; s_rg_credit_at = 0;
        s_rg_key = weapon_key(); s_rg_loaded0 = s_rg_loaded_last = m.loaded; s_rg_round_t0 = s_rg_timer0;
    }
    if (m.reloading && s_rg_t0 != 0) {
        if (s_rg_credit_at == 0 && m.reload_timer <= 0.0f) s_rg_credit_at = nowt;
        if (m.loaded > s_rg_loaded_last) {
            // A round credited with the timer already re-armed for the next: round by round.
            if (m.reload_timer > 0.0f && !s_rg_key.empty()) rg_slot(s_rg_key)->per_round = true;
            s_rg_round_t0 = m.reload_timer;
        } else if (m.reload_timer > s_rg_round_t0) {
            s_rg_round_t0 = m.reload_timer;
        }
        s_rg_loaded_last = m.loaded;
    }
    if (!m.reloading && s_am_prev_reloading && s_rg_credit_at != 0 && !rg_per_round(s_rg_key)) {
        const float ms = (float)std::chrono::duration_cast<std::chrono::milliseconds>(clock_t_::duration(nowt - s_rg_credit_at)).count();
        rg_tail_learn(s_rg_key, ms);
    }
    if (!m.reloading) s_rg_t0 = 0;
#if HALO_VR_DEV
    // reloadring=2 (dev): the ring cycles every 2 s regardless, so its placement and art can be looked
    // at without timing a capture into a real reload.
    if (g_cfg.reload_ring == 2) {
        const long long ms = (long long)std::chrono::duration_cast<std::chrono::milliseconds>(clock_t_::duration(nowt)).count();
        rg_show((float)((int)((ms % 2000) * 32 / 2000)) / 32.0f);
        return;
    }
#endif
    if (!g_cfg.reload_ring || !waiting || !m.reloading || s_rg_t0 == 0) { rg_show(-1.0f); return; }
    float f;
    if (rg_per_round(s_rg_key)) {
        const int target = s_am.loaded();
        if (m.loaded >= target) { rg_show(-1.0f); return; }   // the trigger is free: the game has the player's rounds
        const int need = (target - s_rg_loaded0) > 0 ? (target - s_rg_loaded0) : 1;
        const float t0 = s_rg_round_t0 > 0.05f ? s_rg_round_t0 : 0.05f;
        float part = 1.0f - m.reload_timer / t0;
        if (part < 0.0f) part = 0.0f;
        if (part > 1.0f) part = 1.0f;
        f = ((float)(m.loaded - s_rg_loaded0) + part) / (float)need;
        if (f < 0.0f) f = 0.0f;
        if (f > 1.0f) f = 1.0f;
        rg_show((float)(int)(f * 32.0f + 0.5f) / 32.0f);
        return;
    }
    const float tail = rg_tail_ms(s_rg_key) / 1000.0f;
    const float wa = s_rg_timer0 / (s_rg_timer0 + tail);
    if (s_rg_credit_at == 0) {
        f = wa * (1.0f - m.reload_timer / s_rg_timer0);
    } else {
        const float since = (float)std::chrono::duration_cast<std::chrono::milliseconds>(clock_t_::duration(nowt - s_rg_credit_at)).count() / 1000.0f;
        f = wa + (1.0f - wa) * (since < tail ? since / tail : 1.0f);
    }
    if (f < 0.0f) f = 0.0f;
    if (f > 1.0f) f = 1.0f;
    rg_show((float)(int)(f * 32.0f + 0.5f) / 32.0f);   // the layer's own step, so a change is a new picture
}

// How the held weapon loads and cycles, as the rack machinery sees it.
ammo::Traits am_traits() {
    ammo::Traits t;
    const bool rack = reload_rack_available() && slide_weapon_ok() && slide_chamber_ok() && slide_rack_available();
    // A weapon the player racks after an empty seat: the seat leaves the chamber empty for the rack.
    t.chamber_on_seat = !(rack && g_cfg.slide_lock_reload);
    // A pump between shots (@everyshot): each shot leaves the chamber empty until the rack.
    t.cycle = (rack && g_sl_zone_every_shot.load(std::memory_order_relaxed)) ? ammo::Cycle::Manual : ammo::Cycle::Auto;
    // halo_vr_reloads.json "feed": a weapon loaded by the shell takes one round at a time into its tube.
    t.feed = (rw_held().feed == rw::Feed::Shell) ? ammo::Feed::PerRound : ammo::Feed::Magazine;
    t.chamber = rw_held().chamber;
    t.chamber_rounds = rw_held().chamber_rounds;
    return t;
}

void am_log_state(const char* what);

// ---- THE GAME'S OWN DROP, HIDDEN (halo_vr_reloads.json "hideGameDrop"; user 2026-11-22: the hidden reload "causes an extra
// spent rocket tube to be discarded once the rocket launcher has been emptied"). The game drops its spent tube as its own
// reload runs -- hidden or pressed by us -- and the hands already dropped theirs, so the game's is hidden: while the game
// reloads this weapon and 3 s after, every 100 ms, the actors of that class within 6 m of the GUN are hidden -- the actor
// and its mesh -- and every one hidden is hidden again every half second for as long as the weapon is in hand. The first
// version measured from the camera pawn and skipped an actor it had hidden before: the game REUSES the tube actor, and
// the second tube of a session stayed on the floor (user 2026-11-22, video 17:57). Found by class through the engine's
// own per-class actor list, never a walk; the
// class itself is looked up once, when the weapon comes into the hand (a ~2-9 ms walk, as the weapon's animations are),
// and again at most every 20 s until the game has loaded it -- it may load with the first tube.
API::UClass* s_gd_cls = nullptr;
std::string  s_gd_cls_name;              // the name s_gd_cls (or its absence) belongs to
long long    s_gd_looked_at = 0;
long long    s_gd_until = 0;             // the window: open while the game reloads, then until this
long long    s_gd_poll_at = 0;
long long    s_gd_keep_at = 0;           // the last re-hide of the ones already hidden
int          s_gd_seen = 0, s_gd_near = 0, s_gd_hid = 0;   // this window, for its summary line
float        s_gd_nearest = -1.0f;
TrackedObject s_gd_hidden[8];
int          s_gd_n = 0;
WalkClass    s_wc_bp_class{ L"Class /Script/Engine.BlueprintGeneratedClass", L"BlueprintGeneratedClass", nullptr, false };
void gd_find_class(const std::string& name) {
    if (name != s_gd_cls_name) { s_gd_cls = nullptr; s_gd_cls_name = name; s_gd_looked_at = 0; }
    if (s_gd_cls != nullptr && uobject_slot_valid(s_gd_cls)) return;
    s_gd_cls = nullptr;
    if (name.empty()) return;
    const long long nowt = now_ticks();
    if (s_gd_looked_at != 0 && nowt - s_gd_looked_at < ms_to_ticks(20000)) return;
    s_gd_looked_at = nowt;
    auto* arr = API::get()->get_uobject_array();
    if (arr == nullptr) return;
    const std::wstring want(name.begin(), name.end());
    const auto t0 = std::chrono::steady_clock::now();
    const int32_t nn = arr->get_object_count();
    for (int32_t i = 0; i < nn; ++i) {
        auto* o = static_cast<API::UObject*>(arr->get_object(i));
        if (o == nullptr || IsBadReadPtr(o, sizeof(void*)) || !walk_is(o, s_wc_bp_class)) continue;
        const auto* fn = o->get_fname();
        if (fn == nullptr || _wcsicmp(fn->to_string().c_str(), want.c_str()) != 0) continue;
        s_gd_cls = static_cast<API::UClass*>(o);
        break;
    }
    if (g_cfg.reload_vr_log)
        API::get()->log_info("[Halo-CampE-UEVR] RELOAD the game's drop '%s': %s (%.1f ms)", name.c_str(),
                             s_gd_cls != nullptr ? "class found, hidden near you during the game's reloads" : "class not loaded yet",
                             walk_ms_since(t0));
}
void gd_weapon_arrived() { if (!rw_held().hide_game_drop.empty()) gd_find_class(rw_held().hide_game_drop); }
void gd_hide(API::UObject* a, bool hidden) {
    alignas(16) uint8_t p[16] = {0};
    p[0] = hidden ? 1 : 0;   // SetActorHiddenInGame(bool bNewHidden)
    a->call_function(L"SetActorHiddenInGame", p);
    // The mesh too, by its own flag: whatever the game uses to show the tube again, both have to be undone.
    alignas(16) uint8_t r[16] = {0};
    a->call_function(L"K2_GetRootComponent", r);
    auto* root = *reinterpret_cast<API::UObject**>(r);
    if (root != nullptr && uobject_slot_valid(root)) mag_set_visible(root, !hidden);
}
// A bool UPROPERTY on the object or any class above it (bHidden is AActor's, bVisible USceneComponent's): its value, or
// `dflt` without one. Bitfields read through the property, never as a byte.
bool gd_bool(API::UObject* o, const wchar_t* name, bool dflt) {
    for (API::UStruct* c = o->get_class(); c != nullptr; c = c->get_super_struct()) {
        auto* pr = c->find_property(name);
        if (pr == nullptr) continue;
        auto* pc = pr->get_class();
        if (pc == nullptr || pc->get_name() != L"BoolProperty") return dflt;
        return static_cast<API::FBoolProperty*>(pr)->get_value_from_object(o);
    }
    return dflt;
}
// Hidden again only where the game has shown it (on change, not every pass).
void gd_keep_hidden(API::UObject* a) {
    bool shown = !gd_bool(a, L"bHidden", false);
    if (!shown) {
        alignas(16) uint8_t r[16] = {0};
        a->call_function(L"K2_GetRootComponent", r);
        auto* root = *reinterpret_cast<API::UObject**>(r);
        shown = root != nullptr && uobject_slot_valid(root) && gd_bool(root, L"bVisible", false);
    }
    if (shown) gd_hide(a, true);
}
void gd_tick(bool game_reloading) {
    const std::string& want = rw_held().hide_game_drop;
    const long long nowt = now_ticks();
    // KEPT HIDDEN: the ones already hidden, again, every half second whatever is in hand (they lie on the floor long after
    // the window, a swap does not take them away, and the game may show a reused one again).
    if (s_gd_n > 0 && nowt - s_gd_keep_at > ms_to_ticks(500)) {
        s_gd_keep_at = nowt;
        for (int i = 0; i < s_gd_n; ++i) if (auto* a = s_gd_hidden[i].get()) gd_keep_hidden(a);
    }
    if (want.empty() || !s_am_have) { s_gd_until = 0; return; }
    if (game_reloading) {
        if (s_gd_until == 0) { gd_find_class(want); s_gd_seen = s_gd_near = s_gd_hid = 0; s_gd_nearest = -1.0f; }
        s_gd_until = nowt + ms_to_ticks(3000);
    }
    if (s_gd_until == 0) return;
    if (nowt > s_gd_until) {
        if (g_cfg.reload_vr_log)
            API::get()->log_info("[Halo-CampE-UEVR] RELOAD the game's drop during that reload: %d %s actor(s) seen, %d within 6 m of the gun (nearest %.0f cm), %d newly hidden",
                                 s_gd_seen, want.c_str(), s_gd_near, s_gd_nearest, s_gd_hid);
        s_gd_until = 0;
        return;
    }
    if (nowt - s_gd_poll_at < ms_to_ticks(100)) return;
    s_gd_poll_at = nowt;
    if (s_gd_cls == nullptr || !uobject_slot_valid(s_gd_cls)) return;
    static API::UFunction* s_fn = nullptr;
    static API::UObject* s_cdo = nullptr;
    if (s_fn == nullptr) {
        auto* gs = API::get()->find_uobject<API::UClass>(L"Class /Script/Engine.GameplayStatics");
        s_cdo = gs != nullptr ? gs->get_class_default_object() : nullptr;
        s_fn = gs != nullptr ? gs->find_function(L"GetAllActorsOfClass") : nullptr;
        if (s_fn == nullptr) return;
    }
    auto* pc = API::get()->get_player_controller(0);
    // FROM THE GUN, which the tube comes out of: the camera pawn is not where Chief is.
    auto* from = fp_weapon_actor();
    if (from == nullptr) from = API::get()->get_local_pawn(0);
    Vec3 me{};
    if (s_cdo == nullptr || pc == nullptr || from == nullptr || !call_ret_vec3(from, L"K2_GetActorLocation", &me)) return;
    auto* p_ctx = s_fn->find_property(L"WorldContextObject");
    auto* p_cls = s_fn->find_property(L"ActorClass");
    auto* p_out = s_fn->find_property(L"OutActors");
    if (p_ctx == nullptr || p_cls == nullptr || p_out == nullptr || s_fn->get_properties_size() > (int32_t)RIG_PARAM_BUF) return;
    alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
    *reinterpret_cast<API::UObject**>(p + p_ctx->get_offset()) = pc;
    *reinterpret_cast<API::UClass**>(p + p_cls->get_offset()) = s_gd_cls;
    s_cdo->process_event(s_fn, p);
    struct TArr { API::UObject** data; int32_t num; int32_t max; };
    auto* a = reinterpret_cast<TArr*>(p + p_out->get_offset());
    if (a->data != nullptr && a->num > 0 && a->num < 4096 && !IsBadReadPtr(a->data, (size_t)a->num * sizeof(void*))) {
        if (a->num > s_gd_seen) s_gd_seen = a->num;
        for (int32_t i = 0; i < a->num; ++i) {
            auto* act = a->data[i];
            if (act == nullptr || !uobject_slot_valid(act)) continue;
            Vec3 at{};
            if (!call_ret_vec3(act, L"K2_GetActorLocation", &at)) continue;
            const float dx = at.x - me.x, dy = at.y - me.y, dz = at.z - me.z;
            const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (s_gd_nearest < 0.0f || dist < s_gd_nearest) s_gd_nearest = dist;
            if (dist > 600.0f) continue;   // 6 m (world cm) of the gun: ours, not a marine's
            ++s_gd_near;
            gd_hide(act, true);            // every poll, known or not: a reused actor is shown again by the game
            bool known = false;
            for (int j = 0; j < s_gd_n; ++j) if (s_gd_hidden[j].get() == act) { known = true; break; }
            if (known) continue;
            s_gd_hidden[s_gd_n < 8 ? s_gd_n++ : 7].set(act);
            ++s_gd_hid;
            if (g_cfg.reload_vr_log)
                API::get()->log_info("[Halo-CampE-UEVR] RELOAD hid the game's own %s %.0f cm from you (its reload dropped it; your hands dropped theirs)",
                                     want.c_str(), dist);
        }
    }
    if (a->data != nullptr) { if (auto* fm = API::FMalloc::get()) fm->free(a->data); }
}

// The held weapon has a rack the player can work (slidevr on and a rack part found).
bool am_rack_workable() { return reload_rack_available() && slide_weapon_ok() && slide_rack_available(); }

// ---- THE SHELLS (halo_vr_reloads.json "feed": "shell"). One shell from the belt pouch at a time, one
// round in the tube per shell seated. Nothing drops; the reload button does nothing.
// The pouch is open while the tube has room and there is a shell left to load.
bool am_pouch_open() {
    if (!rw_shell_feed() || !s_am_have || rw_manual_off()) return false;
    return s_am.loaded() + s_shell_pending < s_am_mag.loaded_max && s_am.shown_reserve() - s_shell_pending > 0;
}

// ---- THE BELT HAS A MAGAZINE: at least one round for a fresh magazine to carry, as the player is SHOWN them (the game
// reloads ahead of the player, so its own reserve under-reads). One round is enough: a partial magazine still comes
// off the belt. The rounds still counted in the gun count too, for the ticks before the dropped magazine's rounds
// move to the reserve. No count yet = stocked: an unread count is not an empty one, and refusing would strand the reload.
bool am_belt_stocked() {
    if (!s_am_have || rw_shell_feed()) return true;
    return s_am.shown_reserve() + (s_am.mag_in() ? s_am.mag() : 0) > 0;
}

// An empty chamber with a shell behind it: the pump is wanted. Armed as the shot after each round arms
// it, so the pump zone is live and the trigger waits; with no rack to work, the shell is chambered at once.
void am_shell_chamber_check() {
    if (!s_am_have || s_am.chamber() > 0 || s_am.mag() <= 0) return;
    if (am_rack_workable()) {
        if (!s_sl_lock_pending) { s_sl_lock_pending = true; s_sl_lock_frame = 0; s_sl_rack_done = false; }
    } else if (s_am.rack()) {
        am_log_state("chambered with no rack to work");
    }
}

// Keep the game ahead of the hands: its reload loads a shell every ~0.52 s once pressed, so it is
// pressed as the first shell leaves the pouch, and again whenever a shell is waiting on a game that
// stopped loading (a shot ends its reload).
void am_shell_press(const char* why) {
    if (!s_am_have || s_am_mag.reloading || !s_am.game_can_reload() || s_am_press_at != 0 || reload_press_active()) return;
    reload_press_now(why);
}

void am_shell_grabbed() { am_shell_press("shell taken from the pouch"); }

void am_shell_seated() {
    if (!s_am_have) return;
    const ammo::Insert r = s_am.insert_round();
    const char* what = "shell refused: this weapon is not loaded by the shell";
    switch (r) {
        case ammo::Insert::Accepted: what = "shell in"; break;
        case ammo::Insert::Wait: ++s_shell_pending; what = "shell in, waiting for the game to load one more"; break;
        case ammo::Insert::Full: what = "shell refused: the tube is full"; break;
        case ammo::Insert::NoReserve: what = "shell refused: no shells left"; break;
        default: break;
    }
    if (r == ammo::Insert::Accepted || r == ammo::Insert::Wait) {
        reload_haptic_step("seated", 3, 0.06f, 0.8f);
        ak_step_sound("seated");
        am_shell_chamber_check();
        am_shell_press("shell in");
    }
    am_log_state(what);
}

// Shells waiting on the game count as the game loads them.
void am_shell_drain() {
    while (s_shell_pending > 0) {
        const ammo::Insert r = s_am.insert_round();
        if (r == ammo::Insert::Wait) break;
        --s_shell_pending;
        if (r == ammo::Insert::Accepted) { am_log_state("a waiting shell counted"); am_shell_chamber_check(); }
        else { s_shell_pending = 0; am_log_state("waiting shells dropped (the tube is full or no shells are left)"); }
    }
}

// THE ROUNDS YOU CAN SEE (user 2026-11-12: "the slide locks back and you still see bullets"): the weapon's cartridge
// parts (a static mesh named *_bullet*: the Magnum's and the rifle's, on the gun, not on the magazine) show only while
// the magazine in the gun holds rounds of ours -- not when it is empty, not when it is out. Found once per weapon
// actor; written on change, and again every half second while hidden in case the game shows them again.
struct AmBullets { API::UObject* actor = nullptr; TrackedObject parts[4]; int n = 0; int shown = -1; long long at = 0; long long looked_at = 0; long long since = 0; };
AmBullets s_am_bul;
void am_bullets_restore() {
    for (int i = 0; i < s_am_bul.n; ++i) if (auto* c = s_am_bul.parts[i].get()) { mag_set_visible(c, true); mag_set_hidden_in_game(c, false); }
    s_am_bul = AmBullets{};
}
void round_eject_prepare(API::UObject* actor);   // Engine_ammo_dump_magdrop.inl
void chamber_round_tick();                       // Engine_chamber_round.inl
bool chamber_lift_shows();                       // Engine_chamber_round.inl: the round part is lifted into the port
void am_bullets_tick(bool want) {
    auto* actor = fp_weapon_actor();
    const long long nowt = now_ticks();
    if (actor != s_am_bul.actor) { am_bullets_restore(); s_am_bul.actor = actor; }
    if (actor != nullptr) round_eject_prepare(actor);   // the ejectRound mesh, loaded at the swap (cheap once done)
    chamber_round_tick();                                // the chambered round shown for a press check (Engine_chamber_round.inl)
    // LOOKED FOR AGAIN until found: the weapon comes up a few ticks before its parts are attached, and one look
    // at the swap found nothing and kept nothing for that gun's whole life (field log 2026-11-12 22:55: the
    // Magnum's rounds never hid).
    if (actor != nullptr && s_am_bul.since == 0) s_am_bul.since = nowt;
    if (s_am_bul.n == 0 && actor != nullptr && nowt - s_am_bul.since < ms_to_ticks(5000) &&
        (s_am_bul.looked_at == 0 || nowt - s_am_bul.looked_at > ms_to_ticks(500))) {
        s_am_bul.looked_at = nowt;
        weapon_components([&](API::UObject* c) {
            if (s_am_bul.n < 4 && comp_mesh_lname(c).find(L"_bullet") != std::wstring::npos) s_am_bul.parts[s_am_bul.n++].set(c);
            return true;
        });
    }
    if (s_am_bul.n == 0) return;
    // Lifted into the port for a press check, the chambered round shows even with the magazine empty.
    if (chamber_lift_shows()) want = true;
    const int w = want ? 1 : 0;
    if (w == s_am_bul.shown && (w == 1 || nowt - s_am_bul.at < ms_to_ticks(500))) return;
    // SHOWN AGAIN BEHIND OUR BACK? (user 2026-11-23: rounds still seen with the slide locked back on an empty magazine.)
    // The weapon's Blueprint answers the game's round count, which stays full under the player's own count. Read back on
    // the half-second re-hide; logged a few times a session with reloadvrlog.
#if HALO_VR_DEV
    if (w == 0 && w == s_am_bul.shown && g_cfg.reload_vr_log) {
        static int s_said = 0;
        if (s_said < 5) {
            if (auto* c = s_am_bul.parts[0].get()) {
                alignas(16) uint8_t q[64] = {0};
                c->call_function(L"IsVisible", q);
                if (q[0] != 0) { ++s_said; API::get()->log_info("[Halo-CampE-UEVR] AMMO the round part was visible again while hidden (the game showed it): hidden again"); }
            }
        }
    }
#endif
    if (w != s_am_bul.shown && g_cfg.reload_vr_log)
        API::get()->log_info("[Halo-CampE-UEVR] AMMO the rounds in the gun are %s (%d part(s))", want ? "shown" : "hidden: the magazine in it is empty or out", s_am_bul.n);
    s_am_bul.shown = w; s_am_bul.at = nowt;
    // Hidden in game as well as invisible: a Blueprint that sets visibility leaves the hidden-in-game flag alone.
    for (int i = 0; i < s_am_bul.n; ++i) if (auto* c = s_am_bul.parts[i].get()) { mag_set_visible(c, want); mag_set_hidden_in_game(c, !want); }
}

bool am_game_reloading() { return s_am_have && s_am_mag.reloading; }
bool shell_feed_now() { return g_rw_shell_now.load(std::memory_order_relaxed); }
bool am_counting() { return s_am_have; }
long long s_am_last_shot_at = 0;
long long am_last_shot_at() { return s_am_last_shot_at; }
long long s_am_reload_began_at = 0;   // the tick the game's magazine last began a reload, asked or not
long long am_game_reload_began_at() { return s_am_reload_began_at; }
}  // namespace
std::atomic<long long> g_am_shot_at{0};   // the same instant, for other threads (ReloadEngine.hpp)
namespace {
// A press now would load something: the game is short and has reserve, is not already reloading, and no press is
// on its way.
bool am_game_can_take_press() {
    return s_am_have && !s_am_mag.reloading && s_am.game_can_reload() && s_am_press_at == 0 && !reload_press_active();
}
int  am_chamber() { return s_am_have ? s_am.chamber() : -1; }
int  am_loaded()  { return s_am_have ? s_am.loaded() : -1; }
bool am_mag_this_tick(MagazineRead* out) { if (!s_am_have) return false; *out = s_am_mag; return true; }

// THE WHOLE HIDDEN RELOAD, from the press to the game's reload ending: a melee would cut it off, so the off hand's punch
// stands down for it (Gesture.cpp).
std::atomic<bool> g_am_reload_busy{false};

void am_forget_all(const char* why) {
    s_am.forget_all();
    s_am_have = false; s_am_datum = -1; s_am_mismatch = 0; s_shell_pending = 0;
    am_bullets_restore();
    if (s_am_tint) { s_am_tint = false; magazine_hud_tint(false); }
    s_am_press_at = 0; s_am_press_tries = 0; s_am_catchups = 0;
    s_am_shown_loaded = -1; s_am_shown_reserve = -1;
    g_am_block.store(false, std::memory_order_relaxed);
    g_am_reload_busy.store(false, std::memory_order_relaxed);
    rg_show(-1.0f);
    // The counters go back to the game's count with it: this is also the path that runs when both
    // reload features are switched off, after which nothing would ever turn the presentation off.
    if (magazine_presenting()) { magazine_present(false, -1, 0, 0); magazine_present_refresh(true); }
    if (g_cfg.reload_vr_log) API::get()->log_info("[Halo-CampE-UEVR] AMMO forgot every weapon's count (%s)", why);
}

void am_log_state(const char* what) {
    if (!g_cfg.reload_vr_log || !s_am_have) return;
    API::get()->log_info("[Halo-CampE-UEVR] AMMO %s: ours %d (mag %s %d, chamber %d), shown reserve %d | game %d/%d reserve %d%s",
                         what, s_am.loaded(), s_am.mag_in() ? "in" : "out", s_am.mag(), s_am.chamber(), s_am.shown_reserve(),
                         s_am_mag.loaded, s_am_mag.loaded_max, s_am_mag.reserve, s_am_mag.reloading ? " reloading" : "");
}

// ---- THE HAND EVENTS (the gesture machine and the rack call these)
void am_on_drop() { s_am_game_fresh = false; s_am_out_min = s_am_have ? s_am_mag.loaded : -1; if (s_am_have && s_am.drop_mag()) am_log_state("magazine out"); }
void am_on_seat() {
    const bool from_game = s_am_game_fresh && !s_am_mag.reloading;
    if (s_am_have && s_am.seat_mag(from_game)) am_log_state(from_game ? "fresh magazine seated (holding the game's count)" : "fresh magazine seated");
    s_am_game_fresh = false;
}
void am_on_reseat() { if (s_am_have && s_am.reseat_dropped()) am_log_state("the same magazine went back in"); }
// Nothing left to fire by the player's count: no round chambered and none in the magazine (or no magazine).
bool am_dry() { return s_am_have && s_am.has_held() && s_am.chamber() == 0 && s_am.mag() == 0; }
// A RACK WITH A ROUND CHAMBERED EJECTS IT (rackeject, user 2026-11-22: "pulling the slide ejects a bullet and
// decrements our internal counter ... required awareness"): the round is gone, the next comes up from the magazine, and
// a copy of the gun's own cartridge part falls where it is. Off: a full chamber's rack does nothing, as before.
// ONLY A RACK THE PLAYER CHOSE: a rack the reload demands (the lock after a seat -- every seat on a slidealways weapon,
// the shotgun's every shell, even with one chambered) keeps its old meaning, or each of those reloads would cost a round.
void round_eject_spawn();   // Engine_ammo_dump_magdrop.inl
bool s_am_eject_said = false;   // the next counter refresh says what it did (reloadvrlog): an eject has no game event
long long s_am_eject_at = 0;    // ...if it comes within a second; a later change is something else
// THE EJECT IS AT FULL TRAVEL (user 2026-11-23: "supposed to happen when the charging handle is fully actuated back, not
// when the player releases"): the rack calls this as the part reaches the back of its stroke, and the next round comes up
// at once, so the hand can work it forward and back again for the next without letting go. True = a round left.
bool am_on_rack_back() {
    if (!s_am_have || !g_cfg.rack_eject || !rw_held().rack.ejects_live || s_sl_lock_pending || !s_am.rack_eject(g_cfg.rack_eject_lose)) return false;
    round_eject_spawn();
    s_am_eject_said = true; s_am_eject_at = now_ticks();
    am_log_state(g_cfg.rack_eject_lose ? "racked: the chambered round ejected and lost" : "racked: the chambered round ejected, back to the reserve");
    return true;
}
// The stroke completed (let go, or worked forward): an empty chamber takes a round. `eject` false = this stroke already
// had its eject at the back (am_on_rack_back); true for a rack with no stroke (the dev step).
void am_on_rack(bool eject) {
    if (!s_am_have) return;
    if (eject && am_on_rack_back()) return;
    if (s_am.rack()) am_log_state("racked");
}

// Called by reload_press_now before it presses: false = the game has nothing to load (it is already
// full, or has no reserve), so a press would do nothing but risk an Interact.
bool am_press_wanted(const char* why) {
    if (!s_am_have || s_am.game_can_reload()) return true;
    if (g_cfg.reload_vr_log || g_cfg.slide_log)
        API::get()->log_info("[Halo-CampE-UEVR] RELOAD press not sent (%s): the game has nothing to load (%d/%d, reserve %d)",
                             why, s_am_mag.loaded, s_am_mag.loaded_max, s_am_mag.reserve);
    return false;
}
void am_note_press() { s_am_press_at = now_ticks(); ++s_am_press_tries; }

// The trigger, as the count sees it. Any thread.
bool am_blocks() { return g_am_block.load(std::memory_order_relaxed); }

void am_tick() {
    if (!reload_manual_available()) {
        if (s_am_on) { s_am_on = false; am_forget_all("manual reload off"); magazine_present(false, -1, 0, 0); }
        g_am_reload_busy.store(false, std::memory_order_relaxed);
        return;
    }
    s_am_on = true;
    const long long nowt = now_ticks();
    MagazineRead m;
    const int32_t datum = g_wpn_obj_index.load(std::memory_order_relaxed);
    const bool ok = datum != -1 && magazine_held(&m) && m.magazine && !weapon_in_list(g_cfg.reload_skip_weapons) && !rw_manual_off();
    if (!ok) {
        if (s_am_have) { s_am.release_held(); s_am_have = false; }
        gd_tick(false);   // the game's drops already hidden stay hidden (the weapon check inside stands down the rest)
        if (s_am_bul.n > 0) am_bullets_restore();
        g_am_block.store(false, std::memory_order_relaxed);
        g_am_reload_busy.store(false, std::memory_order_relaxed);
        g_rw_shell_now.store(false, std::memory_order_relaxed);
        s_shell_pending = 0;
        if (s_am_tint) { s_am_tint = false; magazine_hud_tint(false); }
        rg_show(-1.0f);
        magazine_present(false, -1, 0, 0);
        s_am_prev_reloading = false;
        return;
    }
    if (datum != s_am_datum) { s_am_datum = datum; s_am_mismatch = 0; s_am_press_at = 0; s_am_press_tries = 0; s_am_catchups = 0; s_am_game_loaded = -1; s_shell_pending = 0; s_am_game_fresh = false; }
    s_am_mag = m; s_am_have = true;
    const bool shell = rw_shell_feed();
    g_rw_shell_now.store(shell, std::memory_order_relaxed);
    ammo::Sim sim; sim.loaded = m.loaded; sim.reserve = m.reserve; sim.capacity = m.loaded_max; sim.reloading = m.reloading;
    s_am.sample((uint32_t)datum, sim, am_traits());
    if (s_am.last_shots() > 0 || s_am.last_unbacked() > 0) {
        s_am_last_shot_at = nowt; g_am_shot_at.store(nowt, std::memory_order_relaxed);
        shot_kick_fire();   // the gun hand's kick (shotkick): on the count falling, so a dry pull never kicks
    }
    if (g_cfg.reload_vr_log && (s_am.last_shots() > 0 || s_am.last_unbacked() > 0))
        API::get()->log_info("[Halo-CampE-UEVR] AMMO shot: %d of ours, %d past ours (game %d -> ours %d)",
                             s_am.last_shots(), s_am.last_unbacked(), m.loaded, s_am.loaded());
    // THE CHAMBERED ROUND, BY THE SHOT: the magazine out and the game's count fell (slide_update no longer
    // counts a trigger pull while this count runs).
    if (s_reload != ReloadState::Idle && !shell_feed_now() && !s_am.mag_in() && s_am.last_shots() > 0 && s_am.chamber() == 0)
        slide_chamber_spent("the game fired it", 0);
    // The magazine the game has loaded: out of the gun, the game idle, and full (or out of reserve), or a reload
    // of its own just finished.
    // A reload that ENDED is not enough: one cut short by a melee or a throw leaves the old count, which the seat
    // must not take -- the count has to have risen since the magazine came out.
    if (!s_am.mag_in() && !shell_feed_now()) {
        if (s_am_out_min < 0 || m.loaded < s_am_out_min) s_am_out_min = m.loaded;
    }
    if (!s_am.mag_in() && !shell_feed_now() && !m.reloading &&
        (m.loaded >= m.loaded_max || m.reserve <= 0 || (s_am_prev_reloading && s_am_out_min >= 0 && m.loaded > s_am_out_min))) {
        if (!s_am_game_fresh && g_cfg.reload_vr_log)
            API::get()->log_info("[Halo-CampE-UEVR] AMMO the game has loaded the magazine out of the gun (%d/%d): the seat takes its count", m.loaded, m.loaded_max);
        s_am_game_fresh = true;
    }

    // THE GESTURE IS THE AUTHORITY ON WHETHER THE MAGAZINE IS IN. Every path that moves it calls an
    // event above; this catches the ones that do not (a restore, a reset, the watchdog) after they
    // have held for a few ticks, so a swap whose state is restored later in the same tick is not
    // misread as a drop.
    // A shell weapon's magazine never comes out: a shell in the hand is not a dropped magazine.
    const bool gesture_out = s_reload != ReloadState::Idle;
    if (shell) {
        s_am_mismatch = 0;
        am_shell_drain();
        if (s_shell_pending > 0) am_shell_press("a shell is waiting");
    } else if (gesture_out == s_am.mag_in()) {
        if (++s_am_mismatch >= 3) {
            if (gesture_out) s_am.drop_mag(); else s_am.reseat_dropped();
            s_am_mismatch = 0;
            if (g_cfg.reload_vr_log) API::get()->log_info("[Halo-CampE-UEVR] AMMO followed the gesture: magazine %s", gesture_out ? "out" : "back in");
        }
    } else {
        s_am_mismatch = 0;
    }

    // DID THE GAME TAKE OUR PRESS? It starts reloading 38-50 ms after one (measured). Not within
    // 400 ms means the tap was taken as Interact or the game was busy: press once more, then stand
    // down -- the catch-up below tries again later if the game is still behind.
    // AFTER A MELEE IT IS NEITHER: a melee cuts the game's reload off and the game refuses a new one until the melee has
    // run its course (the Needle Rifle: refused at 1.98 s, taken at 2.02 s), while its magazine already says it can fire.
    // Two presses and a wait put the reload ~3.8 s late, into the player's next shots. So nothing is sent while the melee
    // plays, and then the press repeats until the game takes it.
    // Nothing is repeated into a menu: the reload button means something else there.
    const bool in_menu = host::g_plugin_state.in_menu->load(std::memory_order_relaxed);
    const long long melee_at = g_melee_sent_at.load(std::memory_order_relaxed);
    const bool melee_busy  = melee_at != 0 && nowt - melee_at < ms_to_ticks(700);
    const bool after_melee = melee_at != 0 && nowt - melee_at < ms_to_ticks(3500);
    const int  press_tries = after_melee ? 10 : 2;
    const int  press_gap   = after_melee ? (std::max)(300, (net_is_coop() ? g_cfg.reload_press_ms_coop : g_cfg.reload_press_ms) + 150) : 400;
    if (s_am_press_at != 0) {
        if (m.reloading) { s_am_press_at = 0; s_am_press_tries = 0; }
        else if (!in_menu && !melee_busy && nowt - s_am_press_at > ms_to_ticks(press_gap) && !reload_press_active() && (m.can_fire || nowt - s_am_press_at > ms_to_ticks(2500))) {
            // Not while the weapon is still coming up (a draw after a swap): the game takes no reload
            // until it can fire, so a press then is wasted (measured: the catch-up on a swap back).
            if (s_am_press_tries < press_tries && s_am.game_can_reload() && m.can_fire) {
                if (g_cfg.reload_vr_log || g_cfg.slide_log) API::get()->log_info("[Halo-CampE-UEVR] RELOAD press not taken within %d ms: pressing once more", press_gap);
                reload_press_now("retry");
            } else {
                if (s_am.game_can_reload())
                    API::get()->log_info("[Halo-CampE-UEVR] RELOAD the game took none of %d presses (an Interact nearby?); standing down", s_am_press_tries);
                s_am_press_at = 0; s_am_press_tries = 0;
            }
        }
    }
    // THE GAME BEHIND THE HANDS: a magazine seated, and the game's reload never ran or was cut short
    // (a swap mid-reload). Pressed again, spaced out and capped; after that, or when the game cannot
    // load any more, ours comes down to the game's count rather than holding the trigger forever.
    // Never while a press is still to come by design: the magazine out, a seat waiting for its rack
    // (the rack sends the press), or a press waiting for the grab or the chambered shot.
    const bool press_due = reload_gestures_busy() || s_sl_press_pending || s_sl_press_due_at != 0 || reload_press_active();
    if (s_am.behind() == 0) s_am_catchups = 0;
    else if (!in_menu && !press_due && !m.reloading && m.can_fire && s_am_press_at == 0 && !melee_busy &&
             (nowt - s_am_catchup_at > ms_to_ticks(1500) || melee_at > s_am_catchup_at)) {
        if (melee_at > s_am_catchup_at) s_am_catchups = 0;   // a melee cut the last one off: it was not refused
        s_am_catchup_at = nowt;
        if (s_am.game_can_reload() && s_am_catchups < 3) {
            ++s_am_catchups;
            API::get()->log_info("[Halo-CampE-UEVR] RELOAD the game is %d behind the hands: pressing (%d of 3), last melee %lld ms ago", s_am.behind(), s_am_catchups,
                                 melee_at != 0 ? (nowt - melee_at) / ms_to_ticks(1) : -1LL);
            reload_press_now("catch up");
        } else {
            API::get()->log_info("[Halo-CampE-UEVR] AMMO the game stayed %d behind the hands (game %d/%d, reserve %d): ours comes down to the game's count",
                                 s_am.behind(), m.loaded, m.loaded_max, m.reserve);
            s_am.clamp_to_game();
            s_am_catchups = 0;
        }
    }

    if (m.reloading && !s_am_prev_reloading) s_am_reload_began_at = nowt;
    // THE GAME'S OWN RELOAD, UNASKED: hidden like ours. The press we sent is ours if it went out in the last 800 ms.
    // The reload button reaches the game as it goes DOWN (reloadwithhold off) and our tap is only known on release, so
    // this is also every reload the button starts before our own press (a tap after a shot), a press held past the tap
    // time, a remapped reload button, and a tap the engine ignores on the shotgun or the Spiker. Plus the game's
    // auto-reload after the last round, or after an ammo pickup.
    if (m.reloading && !s_am_prev_reloading && reload_hidden_mode() && (s_sl_press_at == 0 || nowt - s_sl_press_at > ms_to_ticks(800))) {
        ak_mute_begin();
        reload_state_hold_begin();
        // The first clamp now, not at the next tick's hold: the game set its reload state this frame, and every frame it
        // stands is a frame of the reload animation blending in.
        reload_state_hold_tick();
        reload_anim_rate_begin();
        if (g_cfg.reload_vr_log) API::get()->log_info("[Halo-CampE-UEVR] HIDDEN: the game reloads by itself (%d/%d, reserve %d); hidden, ours stays %d",
                                                      m.loaded, m.loaded_max, m.reserve, s_am.loaded());
    }
    // While any game reload runs hidden, its sounds stay muted to its end (and 300 ms after).
    if (m.reloading && reload_hidden_mode()) ak_mute_keep(300);
    // A GAME EVENT the HUD has already drawn: its own refill or reload end animates the cradle's strip
    // from the event's delta (measured: all ticks drawn as freshly loaded while ours was 0), which no
    // hook on the count can reach. Repainting with our count on the next tick puts it right.
    const bool game_event = (s_am_game_loaded >= 0 && m.loaded != s_am_game_loaded) || m.reloading != s_am_prev_reloading;
    s_am_game_loaded = m.loaded;
    // THE RING: the game's reload, shown while it is the player's to wait on -- the hands done (the gesture idle,
    // the gun holding rounds of ours), or a fresh magazine in hand: the grab sends the game's reload, and the
    // ring from that moment says why the chambered round will not fire yet (user 2026-11-12).
    rg_tick(m, (s_reload == ReloadState::Idle && s_am.loaded() > 0) || s_reload == ReloadState::MagHeld);
    gd_tick(m.reloading);   // the game's own drop (the rocket launcher's spent tube), hidden while its reload runs
    s_am_prev_reloading = m.reloading;

    g_am_block.store(!s_am.trigger_ok(), std::memory_order_relaxed);
    g_am_reload_busy.store(m.reloading || s_am_press_at != 0 || reload_press_active() || (!press_due && s_am.behind() > 0 && s_am.game_can_reload()),
                           std::memory_order_relaxed);
    if (!shell) am_bullets_tick(s_am.mag_in() && s_am.mag() > 0);

    // THE CHAMBER IS EMPTY: the tint says the gun will not fire, whatever the magazine holds or whether it is in at all
    // (user 2026-11-14: the last chambered round fired with the magazine out tints it after that shot). A weapon without
    // a chamber has nothing to show here.
    {
        const bool tint = g_cfg.reload_show_ours && rw_held().chamber && s_am.chamber() == 0;
        if (tint != s_am_tint) {
            s_am_tint = tint;
            magazine_hud_tint(tint);
            if (g_cfg.reload_vr_log) API::get()->log_info("[Halo-CampE-UEVR] AMMO counter tint %s", tint ? "ON: the chamber is empty" : "off");
        }
    }

    // THE COUNTERS (reloadshowours): ours, refreshed whenever it changes.
    if (g_cfg.reload_show_ours) {
        const int shown_l = s_am.loaded(), shown_r = s_am.shown_reserve();
        magazine_present(true, datum, shown_l, shown_r);
        if (shown_l != s_am_shown_loaded || shown_r != s_am_shown_reserve) {
            s_am_shown_loaded = shown_l; s_am_shown_reserve = shown_r;
            const int ran = magazine_present_refresh(true);
            // AFTER A RACK EJECT: the one change with no game event behind it, so what this refresh reached is the
            // evidence when the counters do not show the round gone.
            if (s_am_eject_said) {
                s_am_eject_said = false;
                if (g_cfg.reload_vr_log && now_ticks() - s_am_eject_at < ms_to_ticks(1000))
                    API::get()->log_info("[Halo-CampE-UEVR] AMMO counters after the rack eject: presenting %d loaded / %d reserve (presentation %s), %d handler and HUD call(s) ran",
                                         shown_l, shown_r, magazine_presenting() ? "on" : "OFF", ran);
            }
        } else if (game_event) {
            magazine_present_refresh(false);   // the game already ran the weapon actors' handlers for it
        }
    } else {
        if (magazine_presenting()) { magazine_present(false, -1, 0, 0); magazine_present_refresh(true); }
        s_am_shown_loaded = -1; s_am_shown_reserve = -1;
    }
}
