// core reload engine: the MAGAZINE-HOLD, BELT-SPOT and SLIDE-GRAB calibrations, armed from the settings menu.
// Textual fragment, included by core/reload/ReloadEngine.cpp inside namespace halo, after the drawn hand's
// placement (drawn_wrist_world, hold_to_world) it calibrates. Game thread, except the two input atomics, which
// the XInput hook writes.
//
// THE MAGAZINE HOLD (mode 1), per weapon, the way Halo Infinite VR calibrates a gun. A calibration magazine
// is put in the off hand: it cannot be seated or dropped, it is only there to be placed. HOLD THE GRIP and it
// stays where it is while you move your controller; LET GO and it follows the controller from there. What moves
// is where the HAND (and the magazine in it) sits on the controller -- the feel of holding it; the hand's grip on
// the magazine stays the game's own, from its animation (user 2026-11-12). The off STICK SCRUBS the hand through the
// game's own reloads (the pose library: every moment the left hand holds a magazine or a shell), fingers and item
// together, so the player picks the moment that looks right on this weapon and the pose stays the game's (user
// 2026-11-13: "have the thumbstick scrub the pose through the anim ... until it looks right"); all the way back is the
// built-in hold. The off hand's TRIGGER saves (halo_vr_reloads.json, the weapon's own entry: handOffset under Player
// IK, controllerHold for hidden arms, handPose) and ends it; it never reaches the game (no grenade).
//
// THE SLIDE GRAB (mode 3), per weapon: the off stick scrubs through the game's own charging-handle pulls, each frame
// played whole on both arms and the gun, and the trigger saves the frame (rack.handPose, and rack.hand "handle" for a
// weapon whose hand stayed free). Before the built-in grip comes "your own hand": the hand follows the controller,
// closed as on a handle, and the trigger saves where it sits on the part (rack.handGrip) -- for a part no animation of
// the game's works, the Magnum's slide (user 2026-11-13).
//
// HAND POSE CAPTURE (mode 5; user 2026-11-13: "it just lets you scrub animations for the hand, and then when you press
// trigger, it saves the pose in the hand poses json"): the off hand shows the fingers of a frame of any of the game's
// animations in the pose library (stick left / right within a clip, up / down every clip, the held weapon's first), and
// the trigger adds them to halo_vr_handposes.json as a pose of the player's own, named after the frame, to edit there and
// use as a hold's handPoseOverride / rack.handPoseOverride in halo_vr_reloads.json.
//
// THE MAGAZINE HAND OFFSET (mode 6; user 2026-11-13: "this offset is an extra thing to apply on top of the handpose ... It
// should work whether we use an override pose or not"): the practice magazine sits in the drawn hand at the weapon's hold.
// HOLD THE GRIP and the magazine stays put in the world while the hand still follows the controller: move the hand around
// it to where it should hold it, LET GO and the magazine sits in the hand from there. The trigger saves the difference
// from the hold (handHoldOffset, cm in the wrist's frame). Its own button, so the per-weapon offset has a revert (the
// menu's X, reloadcal:clearitem) and no grip in any other calibration can set it by accident.
//
// THE BELT SPOT (mode 2, decision D3): the belt magazine shows where it hangs now. Grip it, carry it, let go
// where it should hang; the trigger saves it (reloadmagbelt in halo_vr_user.cfg) for every weapon's
// magazines and the shotgun's shells alike.
//
// WHILE EITHER RUNS THE OFF HAND'S GRIP DOES NOTHING ELSE: no two-handed hold, no belt grab, no rack grab,
// no grenade (reload_engine_off_grip_owned). Steps are told on the text panel as they happen.

namespace {

std::atomic<int>   s_cal_mode_pub{0};     // s_cal_mode for other threads (the XInput hook)
std::atomic<bool>  s_cal_trig{false};     // the off hand's trigger, from the XInput hook (eaten there)
std::atomic<float> s_cal_stick{0.0f};     // the off stick's left/right, -1..1 (eaten there)
std::atomic<float> s_cal_stick_y{0.0f};   // ...and its up/down: the clips
long long s_scrub_next = 0;               // the stick's scrub: when the next step is due (0 = the stick is centred)
int   s_scrub_dir = 0;
long long s_cal_panel_at = 0;             // the text panel's last refresh, and a refresh owed by the scrub
bool  s_cal_panel_owed = false;

std::string s_cal_weapon;                 // mode 1: the weapon key the hold is for
bool  s_cal_have_hold = false;            // the drawn-hand hold (Wrist_L frame): the weapon's own, never changed here
std::atomic<float> s_cal_note[12];        // the Player IK build's note: the frozen wrist on the controller now
std::atomic<unsigned> s_cal_note_seq{0};
unsigned s_cal_note_seen = 0;
std::atomic<float> s_cal_gnote[12];       // the slide grab's "your own hand": the wrist on the gun now (marker frame)
std::atomic<unsigned> s_cal_gnote_seq{0};
unsigned s_cal_gnote_armed = 0;           // the note's count when the calibration armed: a save needs a newer one
bool  s_cal_g3_prev = false, s_cal_g3_moving = false;   // mode 3: the grip held to nudge the hand
float s_cal_item_pend[3] = {0.0f, 0.0f, 0.0f};          // mode 6: what letting go would give
bool  s_cal_item_pend_ok = false;
float s_cal_goff_base[3] = {0.0f, 0.0f, 0.0f}, s_cal_gn_base[3] = {0.0f, 0.0f, 0.0f};
bool  s_cal_have_hoff = false;            // the hand's offset on the controller being placed (palette units and axes)
float s_cal_hoff[12] = {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
float s_cal_hold[7] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
float s_cal_ctrl[7] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};   // the controller hold being placed
bool  s_cal_frozen = false;               // the grip is held: the magazine stays put in the world
Vec3  s_cal_fz_pos{};  QD s_cal_fz_q{0.0, 0.0, 0.0, 1.0};
Vec3  s_cal_last_pos{}; QD s_cal_last_q{0.0, 0.0, 0.0, 1.0}; bool s_cal_last_ok = false;
bool  s_cal_pend_hold_ok = false, s_cal_pend_ctrl_ok = false;   // what letting go now would give
float s_cal_pend_hold[7] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
float s_cal_pend_ctrl[7] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
bool  s_cal_grip_prev = false, s_cal_trig_prev = false;
bool  s_cal_moved = false;                // something was placed since arming (what the panel says)
// Mode 2: the off hand in the belt's frame, from the belt's own measurement (cal_note_hand_body).
bool  s_cal_belt_held = false;
bool  s_cal_carry_rel = false;            // the carry's hand-to-magazine relation is taken (the first carried tick)
Vec3  s_cal_rel_p{};                      // the magazine from the hand, in the hand's frame (cm)
Quat  s_cal_rel_q{0.0f, 0.0f, 0.0f, 1.0f};
Vec3  s_cal_hand_body{}; float s_cal_hand_d = 1e9f; unsigned s_cal_hand_tick = 0; bool s_cal_hand_ok = false;

const char* off_side() { return g_cfg.aim_left_hand ? "right" : "left"; }

std::string cal_weapon_name(const std::string& key) {
    std::string n = key;
    if (n.rfind("FP_", 0) == 0) n.erase(0, 3);
    return n.empty() ? std::string("this weapon") : n;
}

// THE CLIPS (user 2026-11-13: "if we thumbstick up or down in calibration mode, we should cycle through the different
// interaction anims with the weapon"; the Magnum works its slide only in its DRAW). Stick up / down steps through the
// calibration's choices -- the player's own hand (the slide grab only), the built-in hold or grip, the held weapon's own
// clips, then (the slide grab only) every other clip of the kind -- each clip entered at its first frame; left / right
// scrubs within the clip. The magazine hold offers the held weapon's own reloads alone: another weapon's magazine sits in
// the hand differently (user 2026-11-13: "should only go through the reload animation for that particular weapon").
// One step per push past half way, repeating every 350 ms while held.
long long s_clip_next = 0;
int cal_clip_push() {
    const float y = s_cal_stick_y.load(std::memory_order_relaxed);
    if (std::fabs(y) < 0.5f) { s_clip_next = 0; return 0; }
    const long long now = now_ticks();
    if (s_clip_next != 0 && now < s_clip_next) return 0;
    s_clip_next = now + ms_to_ticks(s_clip_next == 0 ? 450 : 350);
    return y > 0.0f ? -1 : 1;   // up = the previous choice, down = the next (a list read top to bottom)
}
// Hand Pose Capture's up / down: every clip of either kind, the held weapon's own first.
int cal_cycle_any_clip(int frame, int dir) {
    std::vector<int> choice;
    const std::string& wname = rw_held().name;
    for (int pass = 0; pass < 2; ++pass)
        for (int c = 0; c < palettearm::pose_clip_count(); ++c) {
            if (palettearm::pose_clip_first(c) < 0) continue;
            const bool own = _stricmp(palettearm::pose_clip_weapon(c), wname.c_str()) == 0;
            if (own == (pass == 0)) choice.push_back(palettearm::pose_clip_first(c));
        }
    if (choice.empty()) return frame;
    const int clip = palettearm::pose_clip_of(frame);
    int at = -1;
    for (int k = 0; k < (int)choice.size(); ++k) if (palettearm::pose_clip_of(choice[k]) == clip) { at = k; break; }
    const int n = (int)choice.size();
    if (at < 0) return choice[0];
    return choice[((at + dir) % n + n) % n];
}
std::string s_cal_cap_saved;              // mode 5: the name the last capture was saved under

int cal_cycle_clip(int frame, palettearm::PoseKind kind, bool own_hand, bool others, int dir) {
    std::vector<int> choice;   // -2 own hand, -1 built-in, else a clip's first frame
    if (own_hand) choice.push_back(-2);
    choice.push_back(-1);
    const std::string& wname = rw_held().name;
    for (int pass = 0; pass < (others ? 2 : 1); ++pass)
        for (int c = 0; c < palettearm::pose_clip_count(); ++c) {
            if (palettearm::pose_clip_kind(c) != kind || palettearm::pose_clip_first(c) < 0) continue;
            const bool own = _stricmp(palettearm::pose_clip_weapon(c), wname.c_str()) == 0;
            if (own == (pass == 0)) choice.push_back(palettearm::pose_clip_first(c));
        }
    const int clip = palettearm::pose_clip_of(frame);
    int at = 0;
    for (int k = 0; k < (int)choice.size(); ++k)
        if (choice[k] == frame || (clip >= 0 && choice[k] >= 0 && palettearm::pose_clip_of(choice[k]) == clip)) { at = k; break; }
    const int n = (int)choice.size();
    return choice[((at + dir) % n + n) % n];
}

// The pose being shown, for the panel: the clip and how far into it, the built-in hold, or (-2) the player's own hand.
std::string cal_pose_label(int i, const char* builtin) {
    if (i == -2) return "your own hand";
    if (i < 0) return builtin;
    int len = 0;
    const int at = palettearm::pose_clip_place(i, &len);
    char b[96];
    sprintf_s(b, sizeof(b), "%s, %d of %d", palettearm::pose_clip_title(i), at, len);
    return b;
}

// THE SCRUB, SENSITIVE TO HOW FAR THE STICK IS TILTED (user 2026-11-13: "small tilts scrub less than bigger
// tilts"). Past a 0.15 dead zone the stick runs the poses at a rate on a squared curve of the tilt: about 1.5 frames
// a second at the edge of the dead zone, 30 at full tilt, so a slight tilt creeps and a full one sweeps. The frames
// are accumulated from the real time between game ticks, so the rate does not depend on the tick. A fresh tilt steps
// one frame at once, so a flick is exactly one frame. Returns the signed number of frames to step this tick.
float s_scrub_acc = 0.0f;
int cal_scrub_step() {
    const float x = s_cal_stick.load(std::memory_order_relaxed);
    const float ax = std::fabs(x);
    const long long now = now_ticks();
    if (ax < 0.15f) { s_scrub_next = 0; s_scrub_dir = 0; s_scrub_acc = 0.0f; return 0; }
    const int dir = x > 0.0f ? 1 : -1;
    if (s_scrub_next == 0 || dir != s_scrub_dir) {          // a fresh tilt (or a reversal): one frame now
        s_scrub_dir = dir; s_scrub_next = now; s_scrub_acc = 0.0f;
        return dir;
    }
    float dt = (float)std::chrono::duration<double>(clock_t_::duration(now - s_scrub_next)).count();
    s_scrub_next = now;
    if (!(dt > 0.0f)) return 0;
    if (dt > 0.1f) dt = 0.1f;                                // a hitch does not jump a run of frames
    const float t = std::clamp((ax - 0.15f) / 0.8f, 0.0f, 1.0f);
    s_scrub_acc += (1.5f + 28.5f * t * t) * dt;
    const int n = (int)s_scrub_acc;
    s_scrub_acc -= (float)n;
    return n * dir;
}

// The hold the practice magazine is placed with as the scrub moves: the chosen frame's, else the weapon's handHold.
void cal_hold_from_pose(const rw::Weapon& w) {
    const palettearm::PoseFrame* pf = palettearm::pose_at(s_cal_pose);
    s_cal_have_hold = pf != nullptr || w.have_hold;
    const float* a = pf != nullptr ? pf->a : w.hold;
    for (int i = 0; i < 7; ++i) s_cal_hold[i] = a[i];
}

// The hold on the CONTROLLER for a weapon: its controllerHold, else the settings reloadhandoff (metres: right,
// up, forward) and reloadhandrot (degrees). UE local axes are x forward, y right, z up.
void ctrl_hold_for(const rw::Weapon& w, float h[7]) {
    if (w.have_ctrl_hold) { for (int i = 0; i < 7; ++i) h[i] = w.ctrl_hold[i]; return; }
    h[0] = g_cfg.reload_hand_off[2] * 100.0f; h[1] = g_cfg.reload_hand_off[0] * 100.0f; h[2] = g_cfg.reload_hand_off[1] * 100.0f;
    const Quat r = rotator_to_quat(g_cfg.reload_hand_rot[0], g_cfg.reload_hand_rot[1], g_cfg.reload_hand_rot[2]);
    h[3] = r.x; h[4] = r.y; h[5] = r.z; h[6] = r.w;
}

// A notice on the text panel for the step the player is on. Held while the mode runs (the next step replaces
// it); the closing notice fades on the panel's own timing.
void cal_panel(const std::string& md, bool closing) {
    XrTextTiming t = xrtext_default_timing();
    if (!closing) { t.hold_ms = 10 * 60 * 1000; t.fade_out_ms = 300; }
    xrtext_show(md, xrtext_default_placement(), t);
}

void cal_panel_ma();   // the magazine-by-animation calibrations' panel (below)
void cal_panel_now() {
    if (s_cal_mode >= 7) { cal_panel_ma(); s_cal_panel_at = now_ticks(); s_cal_panel_owed = false; return; }
    const std::string side = off_side();
    if (s_cal_mode == 1) {
        std::string md = "# Magazine hold: " + cal_weapon_name(s_cal_weapon) + "\n";
        md += s_cal_frozen ? "## Move your controller to where it should be, then let go\n"
                           : (s_cal_moved ? "## Moved. Again, or save\n" : "## A practice magazine is in your " + side + " hand\n");
        md += "- **Hold " + side + " grip**: your hand and the magazine stay put while the controller moves\n";
        md += "- **Let go**: they follow the controller from there\n";
        md += "- **" + std::string(g_cfg.aim_left_hand ? "Right" : "Left") + " stick left / right**: scrub your hand through the game's animation (*" +
              cal_pose_label(s_cal_pose, "the built-in hold") + "*); **up / down**: another of this weapon's reloads\n";
        md += "- **" + std::string(g_cfg.aim_left_hand ? "Right" : "Left") + " trigger**: save and finish\n";
        md += "\n*Cancel from the settings menu. Saved for this weapon only.*\n";
        cal_panel(md, false);
    } else if (s_cal_mode == 2) {
        std::string md = "# Belt magazine spot\n";
        md += s_cal_belt_held ? "## Let go where it should hang\n"
                              : (s_cal_moved ? "## Moved. Again, or save\n" : "## Grip the magazine on your belt\n");
        md += "- **Grip it with your " + side + " hand** and carry it where you want it; it turns with your hand\n";
        md += "- **Let go** to leave it there, as it is turned\n";
        { char rb[96]; sprintf_s(rb, sizeof(rb), "- **Left stick up / down**: grab reach (now %.0f cm), the sphere\n", s_cal_belt_r * 100.0f); md += rb; }
        md += "- **" + std::string(g_cfg.aim_left_hand ? "Right" : "Left") + " trigger**: save and finish\n";
        md += s_cal_belt_wpn ? "\n*For the weapon in your hand only. Cancel from the settings menu.*\n"
                             : "\n*Every weapon's magazines and the shotgun's shells come from this spot (weapons with a spot of their own keep it). Cancel from the settings menu.*\n";
        cal_panel(md, false);
    } else if (s_cal_mode == 6) {
        std::string md = "# Magazine hand offset: " + cal_weapon_name(s_cal_weapon) + "\n";
        md += s_cal_frozen ? "## Move your hand around the magazine, then let go\n"
                           : (s_cal_moved ? "## Moved. Again, or save\n" : "## A practice magazine is in your " + side + " hand\n");
        md += "- **Hold " + side + " grip**: the magazine stays put while your hand moves\n";
        md += "- **Let go**: it sits in your hand from there\n";
        char b[96];
        sprintf_s(b, sizeof(b), "- *Now %.1f cm from the hold*\n",
                  std::sqrt(s_cal_item_off[0] * s_cal_item_off[0] + s_cal_item_off[1] * s_cal_item_off[1] + s_cal_item_off[2] * s_cal_item_off[2]));
        md += b;
        md += "- **" + std::string(g_cfg.aim_left_hand ? "Right" : "Left") + " trigger**: save and finish\n";
        md += "\n*On top of the weapon's hold and its pose override. The menu's X clears it. Cancel from the settings menu.*\n";
        cal_panel(md, false);
    } else if (s_cal_mode == 5) {
        std::string md = "# Hand pose capture\n## " + cal_pose_label(s_cal_cap_pose, "no animation") + "\n";
        md += "- **" + std::string(g_cfg.aim_left_hand ? "Right" : "Left") + " stick left / right**: scrub the animation; **up / down**: another one\n";
        md += "- **" + std::string(g_cfg.aim_left_hand ? "Right" : "Left") + " trigger**: save these fingers as a new pose in halo_vr_handposes.json\n";
        md += "\n*Then use it as a hold's handPoseOverride or rack.handPoseOverride in halo_vr_reloads.json. Cancel from the settings menu.*\n";
        cal_panel(md, false);
    } else if (s_cal_mode == 3) {
        std::string md = "# Slide grab: " + cal_weapon_name(s_cal_weapon) + "\n";
        md += s_cal_grip_pose == -2 ? "## Put your " + side + " hand where it grabs the part, then save\n"
            : (s_cal_g3_moving ? "## Move your hand to nudge it, then let go\n"
               : (s_cal_moved ? "## Changed. Again, or save\n" : "## The game's own animation, played on your arms\n"));
        if (s_cal_grip_pose != -2) {
            const float n = std::sqrt(s_cal_goff[0] * s_cal_goff[0] + s_cal_goff[1] * s_cal_goff[1] + s_cal_goff[2] * s_cal_goff[2]) * 30.48f;
            char b[96];
            sprintf_s(b, sizeof(b), "- **Hold %s grip** and move your hand: nudge it from the animation (*%.1f cm*)\n", side.c_str(), n);
            md += b;
        }
        md += "- **" + std::string(g_cfg.aim_left_hand ? "Right" : "Left") + " stick left / right**: scrub through the animation (*" +
              cal_pose_label(s_cal_grip_pose, "the built-in grip") + "*); **up / down**: another animation, or your own hand\n";
        md += "- **" + std::string(g_cfg.aim_left_hand ? "Right" : "Left") + " trigger**: save and finish\n";
        md += "\n*Cancel from the settings menu. Saved for this weapon only.*\n";
        cal_panel(md, false);
    }
    s_cal_panel_at = now_ticks(); s_cal_panel_owed = false;
}

// A scrub step changes the label: the panel follows at most every 150 ms, so holding the stick does not redraw it
// every tick.
void cal_panel_soon() {
    if (now_ticks() - s_cal_panel_at >= ms_to_ticks(150)) cal_panel_now();
    else s_cal_panel_owed = true;
}

const char* cal_ma_name(int mode);
std::string s_cal_saved_md;   // the magazine-by-animation calibrations' closing panel
void ej_cal_hide();            // Engine_eject_cal.inl: the arrow goes with the calibration
void hc_end();                 // Engine_hint_cal.inl: the hint calibration's live place goes with it
void ch_cal_end();             // Engine_chamber_round.inl: the chambered round's live place goes with it
int  s_hc_kind_shown();        // Engine_hint_cal.inl: which hint it places
void cal_end(bool saved, const char* why) {
    features_menu_status_dirty();   // the menu shows it ended, even when it ended with the menu closed
    const int was = s_cal_mode;
    ej_cal_hide();
    hc_end();
    ch_cal_end();
    if (was == 7 && s_ma == Ma::None) ma_release("calibration ended");   // the gun back to the game
    s_cal_mode = 0;
    s_cal_mode_pub.store(0, std::memory_order_relaxed);
    s_cal_frozen = false; s_cal_belt_held = false;
    s_cal_last_ok = false; s_cal_pend_hold_ok = false; s_cal_pend_ctrl_ok = false;
    API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL %s %s (%s)", was >= 7 ? cal_ma_name(was) : was == 6 ? "magazine hand offset" : was == 5 ? "hand pose capture" : was == 2 ? "belt spot" : (was == 3 ? "slide grab" : "magazine hold"),
                         saved ? "saved" : "ended", why);
    if (saved && was == 5) cal_panel("# Hand pose saved\n## " + s_cal_cap_saved + "\n*It is in halo_vr_handposes.json: rename or edit it there, and name it as a "
                                     "weapon's handPoseOverride (magazine or shell) or rack.handPoseOverride (slide) in halo_vr_reloads.json.*\n", true);
    else if (saved && was >= 7) cal_panel(s_cal_saved_md, true);
    else if (saved && was == 6) cal_panel("# Magazine hand offset saved\n## " + cal_weapon_name(s_cal_weapon) + "\n", true);
    else if (saved) cal_panel(was == 2 ? (s_cal_belt_wpn ? s_cal_saved_md : std::string("# Belt spot saved\n*Your magazines and shells hang here now.*\n"))
                                  : std::string(was == 3 ? "# Slide grab saved\n## " : "# Magazine hold saved\n## ") + cal_weapon_name(s_cal_weapon) + "\n", true);
    else       cal_panel(std::string("# Calibration ended\n*") + why + "*\n", true);
}

// The off hand's grip, read straight from the runtime: the calibration is the one reader the ownership
// below (reload_engine_off_grip_owned) must not blind.
bool cal_off_grip() {
    static UEVR_ActionHandle grip = nullptr;
    if (grip == nullptr) grip = API::VR::get_action_handle("/actions/default/in/Grip");
    if (grip == nullptr) return false;
    return API::VR::is_action_active(grip, g_cfg.aim_left_hand ? API::VR::get_right_joystick_source()
                                                               : API::VR::get_left_joystick_source());
}


// ---- THE MAGAZINE-BY-ANIMATION CALIBRATIONS (user 2026-11-13), all on the weapon in hand, all saved to its entry in
// halo_vr_reloads.json (an entry is made, switched off, if it has none). The off hand's buttons: the TRIGGER confirms,
// the face buttons are eaten while these run (Y cancels, X replays), the STICK scrubs and picks.
//
// THE ANIMATION RANGE (mode 7, one button per use: the eject, the unlock, the insert, the pull-out, the push-in): the gun
// is posed live from one of its own animations. Stick left / right scrubs the time (a slight tilt creeps a frame at a
// time, a full tilt sweeps), up / down picks another of the weapon's animations. The trigger marks the START, then the
// END; saved as { anim, from, to }.
//
// THE PULL-OUT END (mode 8): the off hand put where the magazine is fully out; the trigger saves the line from the
// magazine to the hand, in the gun's frame. The hand's pull is measured along that line, so it can be rough (a vaguely
// upward motion pulls the Fuel Rod's rods; a vaguely downward one would pull a pistol's magazine).
//
// THE UNLOCK SOUND (mode 9): stick up / down chooses where the sounds come from (this weapon, every weapon, the player,
// everything), left / right flips through them, each playing as it comes up; X plays it again, the trigger saves it.
const char* const kCalRangeName[11] = {"Eject animation", "Unlock animation", "Insert animation (empty gun)", "Magazine pull-out animation (empty gun)",
                                      "Magazine push-in animation (empty gun)", "Charge handle animation", "Insert animation (full gun)",
                                      "Magazine push-in animation (full gun)", "Ammunition parts' return",
                                      "Cover close animation", "Magazine pull-out animation (full gun)"};
const char* const kCalRangeKey[11]  = {"ejectAnim", "unlockAnim", "insertAnimEmpty", "pullOutAnim", "pushInAnimEmpty", "chargeHandle.anim",
                                      "insertAnimFull", "pushInAnimFull", "ammoShowAt",
                                      "chargeHandle.coverCloseAnim",   // 9: the cover's shut (its lift is the unlock, 1)
                                      "pullOutAnimFull"};
// Range 8 is one MOMENT, not a range: where in the insert the parts that show the rounds come back (ammoShowAt).
constexpr int kCalAmmoShow = 8;
int   s_cal_rng = 0;                  // mode 7: which range (the order of kCalRangeName)
int   s_cal_stage = 0;                // mode 7: 0 = the start is being chosen, 1 = the end
struct CalSeq { std::string name; float len; };
std::vector<CalSeq> s_cal_seqs;       // mode 7: the weapon's animations
int   s_cal_seq = 0;
float s_cal_t = 0.0f, s_cal_from = 0.0f;
struct CalSound { std::string name; TrackedObject obj; };
std::vector<CalSound> s_cal_snd_all;  // mode 9: every loaded sound that plays something
std::vector<int> s_cal_snd;           // ...those from the source chosen
int   s_cal_snd_src = 0, s_cal_snd_i = 0;
// mode 9 targets 3-5: the cover's grab, open and close sounds (chargeHandle.cover*Sound).
static const char* const kCalSndName[6] = {"magazine unlock sound", "magazine grab sound", "magazine insert sound",
                                           "cover grab sound", "cover open sound", "cover close sound"};
static const char* const kCalSndKey[6] = {"unlockSound", "grabSound", "insertSound", "coverGrabSound", "coverOpenSound", "coverCloseSound"};
static const char* const kCalSndTitle[6] = {"Magazine unlock sound", "Magazine grab sound", "Magazine insert sound",
                                            "Cover grab sound", "Cover open sound", "Cover close sound"};
std::string& cal_snd_field(rw::Weapon& w, int tgt) {
    switch (tgt) { case 1: return w.grab_sound; case 2: return w.insert_sound; case 3: return w.rack.cover_grab_sound;
                   case 4: return w.rack.cover_open_sound; case 5: return w.rack.cover_close_sound; default: return w.mag.unlock_sound; }
}
int   s_cal_snd_tgt = 0;              // mode 9: 0 = the magazine's unlock sound, 1 = one taken from the belt, 2 = one going home
const char* const kCalSndSrc[4] = {"this weapon", "every weapon", "the player", "everything"};
bool  s_cal_bx_prev = false, s_cal_by_prev = false;   // the off hand's X (lower face button) and Y (upper)
long long s_cal_live_at = 0;          // mode 8: the distance on the panel, refreshed now and then

// The table written whole and taken into use (a calibration's save, the menu's per-weapon switch).
bool rw_write(rw::Table& t, const char* what) {
    if (s_rw_path[0] == 0 || !rw_replace_file(s_rw_path, rw::table_to_json(t, false))) {
        API::get()->log_info("[Halo-CampE-UEVR] RELOAD weapons: could not write %s (%s)", s_rw_path, what);
        cal_panel("# Could not save\n*halo_vr_reloads.json could not be written.*\n", true);
        return false;
    }
    s_rw_table = std::move(t);
    ++s_rw_rev;
    s_rw_stamp = rw_file_stamp(s_rw_path);
    return true;
}
int s_cz_tgt_name = 0;
const char* cal_ma_name(int mode) {
    if (mode == 11) return "round eject";
    if (mode == 12) return "reload hint";
    if (mode == 13) return "chambered round";
    if (mode == 10) return s_cz_tgt_name == 0 ? "charge handle grab zone" : s_cz_tgt_name == 2 ? "support grip zone" : s_cz_tgt_name == 3 ? "receiver zone"
                         : s_cz_tgt_name == 4 ? "magazine stow zone" : s_cz_tgt_name == 5 ? "locked-back position" : "magazine grab zone";
    return mode == 7 ? kCalRangeName[std::clamp(s_cal_rng, 0, 10)] : mode == 8 ? "magazine pull-out end"
         : kCalSndName[std::clamp(s_cal_snd_tgt, 0, 5)];
}
rw::AnimRange* cal_range_of(rw::Weapon& w, int which) {
    rw::MagAnim& m = w.mag;
    switch (which) { case 0: return &m.eject; case 1: return &m.unlock; case 2: return &m.insert; case 3: return &m.pull_out; case 10: return &m.pull_out_full;
                     case 5: return &w.rack.anim; case 6: return &m.insert_full; case 7: return &m.push_in_full;
                     case 9: return &w.rack.cover_close;
                     case kCalAmmoShow: return m.insert.set() ? &m.insert : &m.insert_full;   // only to start on the insert
                     default: return &m.push_in; }
}
// The off hand's two face buttons, read as the runtime's actions (the pad's masks do not follow their labels here).
void cal_face_buttons(bool* x, bool* y) {
    static UEVR_ActionHandle ax = nullptr, ay = nullptr, bx = nullptr, by = nullptr;
    if (ax == nullptr) ax = API::VR::get_action_handle("/actions/default/in/AButtonLeft");
    if (ay == nullptr) ay = API::VR::get_action_handle("/actions/default/in/BButtonLeft");
    if (bx == nullptr) bx = API::VR::get_action_handle("/actions/default/in/AButtonRight");
    if (by == nullptr) by = API::VR::get_action_handle("/actions/default/in/BButtonRight");
    const bool right = g_cfg.aim_left_hand;
    const auto src = right ? API::VR::get_right_joystick_source() : API::VR::get_left_joystick_source();
    const UEVR_ActionHandle hx = right ? bx : ax, hy = right ? by : ay;
    *x = hx != nullptr && API::VR::is_action_active(hx, src);
    *y = hy != nullptr && API::VR::is_action_active(hy, src);
}

// The weapon's own animations: every loaded sequence whose name carries one of the weapon's names (its mesh stem, its
// entry's name and match words, and the prefix of a sequence it already uses). One walk, at arming.
void cal_list_seqs(const rw::Weapon& w) {
    s_cal_seqs.clear();
    std::vector<std::string> toks;
    auto add = [&](std::string t) {
        std::string o; for (char ch : t) if (ch != '_' && ch != ' ') o.push_back((char)tolower((unsigned char)ch));
        if (o.size() >= 4 && std::find(toks.begin(), toks.end(), o) == toks.end()) toks.push_back(o);
    };
    add(weapon_stem_lc_for(s_cal_weapon)); add(w.name);
    for (const std::string& m : w.match) add(m);
    for (const rw::AnimRange* r : {&w.mag.eject, &w.mag.unlock, &w.mag.insert, &w.mag.pull_out, &w.mag.pull_out_full, &w.mag.push_in, &w.mag.insert_full, &w.mag.push_in_full, &w.rack.anim}) {
        if (!r->set()) continue;
        std::string a = r->anim; const size_t fp = a.find("_first_person");
        if (fp != std::string::npos) a = a.substr(0, fp);
        if (a.rfind("A_", 0) == 0 || a.rfind("a_", 0) == 0) a = a.substr(2);
        add(a);
    }
    auto* arr = API::get()->get_uobject_array();
    if (arr == nullptr) return;
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<CalSeq> all_fp;
    const int32_t nn = arr->get_object_count();
    for (int32_t i = 0; i < nn; ++i) {
        auto* o = static_cast<API::UObject*>(arr->get_object(i));
        if (o == nullptr || IsBadReadPtr(o, sizeof(void*))) continue;
        if (!walk_is(o, s_wc_anim_seq)) continue;
        const auto* fn = o->get_fname();
        if (fn == nullptr) continue;
        const std::wstring wn = fn->to_string();
        std::string nm, flat;
        for (wchar_t ch : wn) nm.push_back((char)ch);
        for (char ch : nm) if (ch != '_') flat.push_back((char)tolower((unsigned char)ch));
        float len = 0.0f;
        if (auto* pl = o->get_property_data<float>(L"SequenceLength")) if (!IsBadReadPtr(pl, sizeof(float))) len = *pl;
        bool hit = false;
        for (const std::string& t : toks) if (flat.find(t) != std::string::npos) { hit = true; break; }
        if (hit) s_cal_seqs.push_back(CalSeq{nm, len});
        else if (flat.find("firstperson") != std::string::npos) all_fp.push_back(CalSeq{nm, len});
    }
    if (s_cal_seqs.empty()) s_cal_seqs = std::move(all_fp);
    std::sort(s_cal_seqs.begin(), s_cal_seqs.end(), [](const CalSeq& a, const CalSeq& b) { return _stricmp(a.name.c_str(), b.name.c_str()) < 0; });
    std::string tl; for (const std::string& t : toks) tl += (tl.empty() ? "" : ",") + t;
    API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL %d animation(s) of %s (by %s) in %.1f ms", (int)s_cal_seqs.size(),
                         s_cal_weapon.c_str(), tl.c_str(), walk_ms_since(t0));
}
void cal_pose_now() {
    if (s_cal_seqs.empty()) return;
    const CalSeq& q = s_cal_seqs[(size_t)s_cal_seq];
    rw::AnimRange r; r.anim = q.name; r.from = 0.0f; r.to = 1.0f;
    ma_pose(r, s_cal_t);
}

// Every loaded sound that plays something, once; then the chosen source's list.
void cal_list_sounds() {
    s_cal_snd_all.clear();
    auto* arr = API::get()->get_uobject_array();
    if (arr == nullptr) return;
    const auto t0 = std::chrono::steady_clock::now();
    const int32_t nn = arr->get_object_count();
    for (int32_t i = 0; i < nn; ++i) {
        auto* o = static_cast<API::UObject*>(arr->get_object(i));
        if (o == nullptr || IsBadReadPtr(o, sizeof(void*))) continue;
        if (!walk_is(o, s_wc_ak_event)) continue;
        const auto* fn = o->get_fname();
        if (fn == nullptr) continue;
        const std::wstring wn = fn->to_string();
        if (wn.size() < 6 || _wcsnicmp(wn.c_str(), L"play_", 5) != 0) continue;
        CalSound s; for (wchar_t ch : wn) s.name.push_back((char)ch); s.obj.set_at(o, i);
        s_cal_snd_all.push_back(std::move(s));
    }
    std::sort(s_cal_snd_all.begin(), s_cal_snd_all.end(), [](const CalSound& a, const CalSound& b) { return _stricmp(a.name.c_str(), b.name.c_str()) < 0; });
    API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL %d sound(s) loaded (%.1f ms)", (int)s_cal_snd_all.size(), walk_ms_since(t0));
}
void cal_sound_source(int src) {
    s_cal_snd.clear();
    std::string tok;
    if (src == 0) {
        const std::string stem = weapon_stem_lc_for(s_cal_weapon);
        const char* t = ak_weapon_token(stem);
        tok = t != nullptr ? std::string(t) : stem;
        while (!tok.empty() && tok.back() == '_') tok.pop_back();
    }
    for (int i = 0; i < (int)s_cal_snd_all.size(); ++i) {
        std::string lo = s_cal_snd_all[(size_t)i].name;
        for (auto& ch : lo) ch = (char)tolower((unsigned char)ch);
        const bool hit = src == 3 || (src == 0 && !tok.empty() && lo.find(tok) != std::string::npos) ||
                         (src == 1 && (lo.find("wea") != std::string::npos || lo.find("wep") != std::string::npos)) ||
                         (src == 2 && lo.find("player") != std::string::npos);
        if (hit) s_cal_snd.push_back(i);
    }
    s_cal_snd_src = src;
    s_cal_snd_i = 0;
}
void cal_sound_play() {
    if (s_cal_snd.empty()) return;
    CalSound& s = s_cal_snd_all[(size_t)s_cal_snd[(size_t)s_cal_snd_i]];
    if (auto* o = s.obj.get()) ak_post_event_obj(o, s.name, "chooser");
}

// Arming: the weapon in hand, nothing in progress, the magazine's own state at rest.
bool cal_arm_ma(int mode, int which) {
    if (!reload_manual_available()) { cal_panel("# Calibration needs manual reload\n*Switch on Manual reload first.*\n", true); return false; }
    if (s_reload != ReloadState::Idle || s_ma != Ma::None) { cal_panel("# Finish the reload first\n*Then arm the calibration again.*\n", true); return false; }
    const std::string key = weapon_key();
    if (key.empty()) { cal_panel("# Hold a weapon first\n*This is set for the weapon in your hand.*\n", true); return false; }
    s_cal_weapon = key;
    const rw::Weapon& w = rw_held_entry();
    s_cal_rng = std::clamp(which, 0, 10);
    if (mode == 7) {
        cal_list_seqs(w);
        if (s_cal_seqs.empty()) { cal_panel("# No animations found\n*None of this weapon's animations is loaded.*\n", true); return false; }
        const rw::AnimRange& cur = *cal_range_of(const_cast<rw::Weapon&>(w), s_cal_rng);
        s_cal_seq = 0; s_cal_t = 0.0f; s_cal_from = 0.0f;
        bool found = false;
        for (int i = 0; i < (int)s_cal_seqs.size(); ++i)
            if (cur.set() && _stricmp(s_cal_seqs[(size_t)i].name.c_str(), cur.anim.c_str()) == 0) {
                s_cal_seq = i; s_cal_t = cur.from; found = true;
                if (s_cal_rng == kCalAmmoShow && w.mag.ammo_show_at >= 0.0f) s_cal_t = w.mag.ammo_show_at;
                break;
            }
        if (!found) for (int i = 0; i < (int)s_cal_seqs.size(); ++i) {
            std::string lo = s_cal_seqs[(size_t)i].name; for (auto& ch : lo) ch = (char)tolower((unsigned char)ch);
            if (lo.find("reload") != std::string::npos) { s_cal_seq = i; break; }
        }
        s_cal_stage = 0;
        cal_pose_now();
    } else if (mode == 9) {
        cal_list_sounds();
        if (s_cal_snd_all.empty()) { cal_panel("# No sounds loaded\n", true); return false; }
        int src = 0;
        for (; src < 4; ++src) { cal_sound_source(src); if (!s_cal_snd.empty()) break; }
        s_cal_snd_tgt = (which >= 1 && which <= 5) ? which : 0;
        const std::string& cur = cal_snd_field(const_cast<rw::Weapon&>(w), s_cal_snd_tgt);
        if (!cur.empty()) {
            for (int i = 0; i < (int)s_cal_snd.size(); ++i)
                if (_stricmp(s_cal_snd_all[(size_t)s_cal_snd[(size_t)i]].name.c_str(), cur.c_str()) == 0) { s_cal_snd_i = i; break; }
        }
        cal_sound_play();
    }
    if (two_hand_latched()) two_hand_reset("reload calibration");
    cal_face_buttons(&s_cal_bx_prev, &s_cal_by_prev);   // a button already down is not a press
    s_cal_frozen = false; s_cal_last_ok = false; s_cal_moved = false;
    s_cal_grip_prev = cal_off_grip();
    s_cal_trig_prev = s_cal_trig.load(std::memory_order_relaxed);
    s_scrub_next = 0; s_scrub_dir = 0;
    s_cal_mode = mode;
    s_cal_mode_pub.store(mode, std::memory_order_relaxed);
    API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL armed: %s for %s", cal_ma_name(mode), s_cal_weapon.c_str());
    cal_panel_now();
    return true;
}

template <typename F>
bool cal_save_ma(F&& put, const std::string& what, const std::string& closing) {
    rw::Table t = s_rw_table;
    bool made = false;
    rw::Weapon& e = rw::entry_for_weapon(t, s_cal_weapon, weapon_stem_lc_for(s_cal_weapon), &made);
    put(e);
    const std::string name = e.name; const bool on = e.enabled;
    if (!rw_write(t, what.c_str())) return false;
    API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL %s saved for '%s'%s", what.c_str(), name.c_str(), made ? " (a new entry, switched off)" : "");
    s_cal_saved_md = closing + (made || !on ? "*Manual reload is off for this weapon until you switch it on in the menu.*\n" : "");
    cal_end(true, "trigger");
    return true;
}

void cal_panel_zone();
void cal_panel_eject();   // Engine_eject_cal.inl
void cal_panel_hint();    // Engine_hint_cal.inl
void cal_panel_chamber(); // Engine_chamber_round.inl
void cal_panel_ma() {
    if (s_cal_mode == 10) { cal_panel_zone(); return; }
    if (s_cal_mode == 11) { cal_panel_eject(); return; }
    if (s_cal_mode == 12) { cal_panel_hint(); return; }
    if (s_cal_mode == 13) { cal_panel_chamber(); return; }
    const std::string side = off_side();
    const std::string Side = g_cfg.aim_left_hand ? "Right" : "Left";
    const std::string fx = g_cfg.aim_left_hand ? "A" : "X", fy = g_cfg.aim_left_hand ? "B" : "Y";
    char b[256];
    if (s_cal_mode == 7) {
        std::string md = std::string("# ") + kCalRangeName[s_cal_rng] + ": " + cal_weapon_name(s_cal_weapon) + "\n";
        if (s_cal_rng == kCalAmmoShow) md += "## Choose the moment its effects show them coming out\n";
        else if (s_cal_stage == 0) md += "## Choose where it STARTS\n";
        else {
            sprintf_s(b, sizeof(b), "## Now where it ENDS (it starts at %.2f s)\n", s_cal_from); md += b;
            md += "*An end before the start plays the range backwards.*\n";
        }
        if (!s_cal_seqs.empty()) {
            const CalSeq& q = s_cal_seqs[(size_t)s_cal_seq];
            sprintf_s(b, sizeof(b), "- *%s* (%d of %d): **%.2f s**, frame %d of %d\n", q.name.c_str(), s_cal_seq + 1, (int)s_cal_seqs.size(),
                      s_cal_t, (int)std::lround(s_cal_t * 30.0f), (int)std::lround(q.len * 30.0f));
            md += b;
        }
        md += "- **" + Side + " stick left / right**: scrub (a slight tilt creeps a frame at a time, a full tilt sweeps); **up / down**: another of its animations\n";
        md += "- **" + Side + " trigger**: " + (s_cal_rng == kCalAmmoShow ? "this is the moment: save" : s_cal_stage == 0 ? "this is the start" : "this is the end: save") + "\n";
        md += "- **" + fy + "**: cancel, nothing saved\n";
        cal_panel(md, false);
    } else if (s_cal_mode == 8) {
        std::string md = "# Magazine pull-out end: " + cal_weapon_name(s_cal_weapon) + "\n";
        md += "## Put your " + side + " hand where the magazine is fully out\n";
        md += "- The pull is measured along the line from the magazine in the gun to this point: a rough line is fine\n";
        Vec3 hw{}, gp{}; float r = 0.0f;
        if (ma_off_hand_world(&hw) && ma_grab_point(&gp, &r)) {
            XformD gx{}; const double sc = ma_gun_world(&gx) && gx.sx > 1e-6 ? gx.sx : 1.0;
            const float dx = hw.x - gp.x, dy = hw.y - gp.y, dz = hw.z - gp.z;
            sprintf_s(b, sizeof(b), "- *Now %.1f cm from the magazine*\n", std::sqrt(dx * dx + dy * dy + dz * dz) / (float)sc);
            md += b;
        }
        md += "- **" + Side + " trigger**: save\n- **" + fy + "**: cancel, nothing saved\n";
        cal_panel(md, false);
    } else if (s_cal_mode == 9) {
        std::string md = std::string("# ") + kCalSndTitle[std::clamp(s_cal_snd_tgt, 0, 5)] + ": "
                       + cal_weapon_name(s_cal_weapon) + "\n";
        if (s_cal_snd.empty()) { sprintf_s(b, sizeof(b), "## No sounds from %s\n", kCalSndSrc[s_cal_snd_src]); md += b; }
        else {
            md += "## " + s_cal_snd_all[(size_t)s_cal_snd[(size_t)s_cal_snd_i]].name + "\n";
            sprintf_s(b, sizeof(b), "- %d of %d from **%s**\n", s_cal_snd_i + 1, (int)s_cal_snd.size(), kCalSndSrc[s_cal_snd_src]);
            md += b;
        }
        md += "- **" + Side + " stick left / right**: the next sound (each plays); **up / down**: where they come from\n";
        md += "- **" + fx + "**: play it again; **" + Side + " trigger**: save; **" + fy + "**: cancel, nothing saved\n";
        cal_panel(md, false);
    }
}

void cal_tick_zone();
void cal_tick_eject();   // Engine_eject_cal.inl
void cal_tick_hint();    // Engine_hint_cal.inl
void cal_tick_chamber(); // Engine_chamber_round.inl
bool cal_arm_chamber();
bool cal_arm_hint(int kind);
void hc_end();
bool cal_arm_eject();
void cal_tick_ma(bool tpress) {
    if (s_cal_mode == 10) { cal_tick_zone(); return; }
    if (s_cal_mode == 11) { cal_tick_eject(); return; }
    if (s_cal_mode == 12) { cal_tick_hint(); return; }
    if (s_cal_mode == 13) { cal_tick_chamber(); return; }
    { const std::string k = weapon_key(); if (!k.empty() && k != s_cal_weapon) { cal_end(false, "the weapon in your hand changed"); return; } }
    bool bx = false, by = false;
    cal_face_buttons(&bx, &by);
    const bool xpress = bx && !s_cal_bx_prev, ypress = by && !s_cal_by_prev;
    s_cal_bx_prev = bx; s_cal_by_prev = by;
    if (ypress) { cal_end(false, "cancelled (Y)"); return; }
    if (s_cal_mode == 7) {
        const int step = cal_scrub_step(), push = cal_clip_push();
        if (push != 0 && !s_cal_seqs.empty()) {
            const int n = (int)s_cal_seqs.size();
            s_cal_seq = ((s_cal_seq - push) % n + n) % n;   // up = the one before in the list
            if (s_cal_stage == 0) s_cal_t = 0.0f;
            else s_cal_t = std::clamp(s_cal_t, 0.0f, s_cal_seqs[(size_t)s_cal_seq].len);
            cal_pose_now(); cal_panel_soon();
        } else if (step != 0 && !s_cal_seqs.empty()) {
            const float len = s_cal_seqs[(size_t)s_cal_seq].len;
            s_cal_t = std::clamp(s_cal_t + (float)step / 30.0f, 0.0f, len > 0.0f ? len : 600.0f);
            cal_pose_now(); cal_panel_soon();
        }
        if (tpress && !s_cal_seqs.empty() && s_cal_rng == kCalAmmoShow) {
            const float at = s_cal_t;
            char b[160];
            sprintf_s(b, sizeof(b), "## %.2f s into %s\n", at, s_cal_seqs[(size_t)s_cal_seq].name.c_str());
            cal_save_ma([&](rw::Weapon& e) { e.mag.ammo_show_at = at; }, "ammoShowAt", std::string("# The parts that show the rounds come back here\n") + b);
        } else if (tpress && !s_cal_seqs.empty()) {
            if (s_cal_stage == 0) {
                s_cal_from = s_cal_t; s_cal_stage = 1;
                API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL %s: start %.3f s of %s", kCalRangeName[s_cal_rng], s_cal_from, s_cal_seqs[(size_t)s_cal_seq].name.c_str());
                cal_panel_now();
            } else if (std::fabs(s_cal_t - s_cal_from) < 0.5f / 30.0f) {
                cal_panel("# The end is the start\n*Scrub to another frame for the end. Still calibrating.*\n", false);
            } else {
                const rw::AnimRange r{s_cal_seqs[(size_t)s_cal_seq].name, s_cal_from, s_cal_t, 1.0f};
                const int which = s_cal_rng;
                char b[160];
                sprintf_s(b, sizeof(b), "## %s, %.2f s to %.2f s\n", r.anim.c_str(), r.from, r.to);
                cal_save_ma([&](rw::Weapon& e) { *cal_range_of(e, which) = r; },
                            kCalRangeKey[which], std::string("# ") + kCalRangeName[which] + " saved\n" + b);
            }
        }
    } else if (s_cal_mode == 8) {
        if (now_ticks() - s_cal_live_at > ms_to_ticks(300)) { s_cal_live_at = now_ticks(); cal_panel_now(); }
        if (tpress) {
            Vec3 hw{}, gp{}; float r = 0.0f; XformD gx{};
            if (!ma_off_hand_world(&hw) || !ma_grab_point(&gp, &r) || !ma_gun_world(&gx)) {
                cal_panel("# Cannot see the magazine or your hand\n*Still calibrating.*\n", false);
                return;
            }
            const double sc = gx.sx > 1e-6 ? gx.sx : 1.0;
            const double d[3] = {hw.x - gp.x, hw.y - gp.y, hw.z - gp.z};
            double l[3]; qd_rot(qd_conj(QD{gx.qx, gx.qy, gx.qz, gx.qw}), d, l);
            const float v[3] = {(float)(l[0] / sc), (float)(l[1] / sc), (float)(l[2] / sc)};
            const float n = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
            if (n < 3.0f) { cal_panel("# Too close to the magazine\n*Put your hand where it is fully out. Still calibrating.*\n", false); return; }
            char b[160];
            sprintf_s(b, sizeof(b), "## %.1f cm: forward %.1f, right %.1f, up %.1f\n", n, v[0], v[1], v[2]);
            cal_save_ma([&](rw::Weapon& e) { e.mag.have_pull = true; for (int i = 0; i < 3; ++i) e.mag.pull[i] = v[i]; },
                        "pullOut", std::string("# Magazine pull-out end saved\n") + b);
        }
    } else if (s_cal_mode == 9) {
        const int step = cal_scrub_step(), push = cal_clip_push();
        if (push != 0) {
            int src = s_cal_snd_src;
            for (int k = 0; k < 4; ++k) { src = ((src - push) % 4 + 4) % 4; cal_sound_source(src); if (!s_cal_snd.empty()) break; }
            cal_sound_play(); cal_panel_soon();
        } else if (step != 0 && !s_cal_snd.empty()) {
            const int n = (int)s_cal_snd.size();
            s_cal_snd_i = ((s_cal_snd_i + (step > 0 ? 1 : -1)) % n + n) % n;   // one sound a step, whatever the tilt
            cal_sound_play(); cal_panel_soon();
        }
        if (xpress) cal_sound_play();
        if (tpress && !s_cal_snd.empty()) {
            const std::string name = s_cal_snd_all[(size_t)s_cal_snd[(size_t)s_cal_snd_i]].name;
            const int tg = std::clamp(s_cal_snd_tgt, 0, 5);
            cal_save_ma([&](rw::Weapon& e) { cal_snd_field(e, tg) = name; }, kCalSndKey[tg], std::string("# ") + kCalSndTitle[tg] + " saved\n## " + name + "\n");
        }
    }
}


// ---- THE GRAB ZONE, MOVED BY HAND (mode 10; user 2026-11-14: "axis-locked transforming of the zone"). One button per
// zone: the charge handle's (chargeHandle.grabOffset / grabRadius) and the magazine's (magazine.grabOffset / grabRadius).
// The zone is drawn (as Show grab zones draws it) and moves only along ONE of the gun's axes at a time, by the button
// held while the off hand moves: X = forward (Unreal's X), Y = right (Y), the off hand's trigger = up (Z). The hand's
// motion is projected onto that axis, so the zone cannot drift off it. Stick up / down grows and shrinks the reach. The
// AIM hand's trigger saves (it never fires the gun); cancel from the menu.
int   s_cz_tgt = 0;                       // 0 the charge handle's zone, 1 the magazine's, 2 the support grip's (two-handed)
// rack: back, up, right (m), reach (m); magazine: forward, right, up (cm), reach (cm); support grip: the tube's middle along
// the barrel (m), its axis right and up of the barrel (cm, wpngrip's offy / offz), its radius (m), its length (m)
float s_cz[5] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
float s_cz_atx = 0.0f;                    // support grip: the wpngrip line's at_x, kept as it was
int   s_cz_axis = -1;                     // the axis being dragged (0 X forward, 1 Y right, 2 Z up), -1 none
float s_cz_base = 0.0f;                   // its value when the drag began
Vec3  s_cz_hand0{};                       // the hand when the drag began (room metres for the rack, world cm for the magazine)
Vec3  s_cz_rf{}, s_cz_rr{}, s_cz_ru{};    // the rack zone's own axes (room), published by its tick
unsigned s_cz_rtick = 0;
std::atomic<bool> s_cal_trig_aim{false};  // the aim hand's trigger (the XInput hook, eaten there): saves
bool  s_cz_aim_prev = false;
long long s_cz_stick_at = 0;

bool cal_zone_rack(float* back, float* up, float* right, float* radius) {
    if (s_cal_mode != 10 || s_cz_tgt != 0) return false;
    *back = s_cz[0]; *up = s_cz[1]; *right = s_cz[2]; *radius = s_cz[3];
    return true;
}
void cal_zone_rack_axes(const Vec3& f, const Vec3& r, const Vec3& u) { s_cz_rf = f; s_cz_rr = r; s_cz_ru = u; s_cz_rtick = s_engine_tick; }
bool cal_lock_back(float* cm) {
    if (s_cal_mode != 10 || s_cz_tgt != 5) return false;
    *cm = s_cz[3];
    return true;
}
bool cal_zone_mag(float off[3], float* radius) {
    if (s_cal_mode != 10 || s_cz_tgt != 1) return false;
    for (int i = 0; i < 3; ++i) off[i] = s_cz[i];
    *radius = s_cz[3];
    return true;
}

// THE RECEIVER in the world, as the seat tests use it: the load port's mouth on a weapon loaded through one (the
// shotgun), else the weapon's own magazine part, which sits in its well (hidden or not, it is placed). False = neither.
bool receiver_world(Vec3* out) {
    const auto& w = rw_held();
    if (w.have_port) {
        Vec3 M{}, H{}; QD qm{}, qh{};
        if (port_world(w, &M, &H, &qm, &qh)) { *out = M; return true; }
    }
    if (auto* mc = ma_mag_comp()) {
        Vec3 p{};
        if (call_ret_vec3(mc, L"K2_GetComponentLocation", &p) && std::isfinite(p.x)) { *out = p; return true; }
    }
    return false;
}

bool cal_arm_zone(int tgt) {
    if (!reload_manual_available()) { cal_panel("# Calibration needs manual reload\n*Switch on Manual reload first.*\n", true); return false; }
    if (s_reload != ReloadState::Idle || s_ma != Ma::None) { cal_panel("# Finish the reload first\n*Then arm the calibration again.*\n", true); return false; }
    const std::string key = weapon_key();
    // The stow zone is the same for every weapon: it needs none in hand, and a swap does not end it (cal_tick_zone).
    if (key.empty() && tgt != 4) { cal_panel("# Hold a weapon first\n*The grab zone is set for the weapon in your hand.*\n", true); return false; }
    s_cal_weapon = key;
    s_cz_tgt = tgt;
    const rw::Weapon& w = rw_held_entry();
    if (tgt == 0) {
        const char* why = w.rack.parts.empty() || !w.use_charge_handle ? "This weapon has no charge handle."
                        : !reload_rack_available() ? "Switch on the rack first." : nullptr;
        if (why != nullptr) { cal_panel(std::string("# No charge handle zone for this weapon\n*") + why + "*\n", true); return false; }
        s_cz[0] = w.rack.zone_back; s_cz[1] = w.rack.zone_up; s_cz[2] = w.rack.zone_right;
        s_cz[3] = w.rack.zone_radius > 0.0f ? w.rack.zone_radius : g_cfg.slide_radius;
    } else if (tgt == 2) {
        // THE SUPPORT GRIP'S TWO-HANDED ZONE (user 2026-11-15): the tube the hold latches in, starting from what the hold
        // uses now for this weapon -- its wpngrip offset and size, else the global zone.
        if (!two_hand_zone_measurement().viz_valid) {
            cal_panel("# Cannot see both hands\n*Both controllers must be tracking, with a weapon in hand.*\n", true);
            return false;
        }
        const WeaponGrip* wg = weapon_grip_for(weapon_offset_current_class());
        float mn = 0.0f, mx = 0.0f, r = 0.0f;
        two_hand_zone_bounds(&mn, &mx, &r);
        s_cz[0] = 0.5f * (mn + mx); s_cz[1] = wg ? wg->off_y : 0.0f; s_cz[2] = wg ? wg->off_z : 0.0f; s_cz[3] = r; s_cz[4] = mx - mn;
        s_cz_atx = wg ? wg->at_x : 0.0f;
    } else if (tgt == 3) {
        // THE RECEIVER (user 2026-11-16): where it is comes from the game (the port, or the weapon's own magazine part),
        // only its reach is the player's -- sized on the stick, in metres here, cm in the file.
        Vec3 p{};
        if (!receiver_world(&p)) { cal_panel("# No receiver found on this weapon\n*Neither a load port nor a magazine part.*\n", true); return false; }
        s_cz[3] = seat_reach(w);
    } else if (tgt == 5) {
        // THE LOCKED-BACK POSITION (user 2026-11-24): how far back the charge handle shows while the gun is empty. The part
        // is held there for as long as this runs; only the distance is the player's.
        const char* why = w.rack.parts.empty() || !w.use_charge_handle ? "This weapon has no charge handle."
                        : !reload_rack_available() ? "Switch on the rack first." : nullptr;
        if (why != nullptr) { cal_panel(std::string("# No charge handle to lock back\n*") + why + "*\n", true); return false; }
        s_cz[3] = w.rack.lock_back > 0.0f ? w.rack.lock_back : g_cfg.slide_travel * 304.8f;
    } else if (tgt == 4) {
        // THE STOW ZONE (user 2026-11-24): an upright cylinder at the chest, in the belt magazine's body frame, the same for
        // every weapon. Moved one axis at a time like the grab zones, sized like the support grip's tube.
        if (g_cfg.reload_mag == 0 || !g_cfg.holster_enabled) {
            cal_panel("# The stow zone needs the belt magazine\n*It moves with your body as the belt magazine does (reloadmag).*\n", true);
            return false;
        }
        s_cz[0] = -g_cfg.reload_stow_pos[2]; s_cz[1] = g_cfg.reload_stow_pos[0]; s_cz[2] = g_cfg.reload_stow_pos[1];   // forward, right, up
        s_cz[3] = g_cfg.reload_stow_size[0]; s_cz[4] = g_cfg.reload_stow_size[1];
    } else {
        if (ma_mag_comp() == nullptr) { cal_panel("# No magazine found on this weapon\n", true); return false; }
        for (int i = 0; i < 3; ++i) s_cz[i] = w.mag.grab_off[i];
        s_cz[3] = w.mag.grab_radius > 0.0f ? w.mag.grab_radius : 12.0f;
    }
    if (two_hand_latched()) two_hand_reset("reload calibration");
    cal_face_buttons(&s_cal_bx_prev, &s_cal_by_prev);
    s_cz_axis = -1; s_cz_stick_at = 0;
    s_cz_aim_prev = s_cal_trig_aim.load(std::memory_order_relaxed);
    s_cal_trig_prev = s_cal_trig.load(std::memory_order_relaxed);
    s_cal_grip_prev = cal_off_grip();
    s_cal_moved = false;
    s_cal_mode = 10;
    s_cal_mode_pub.store(10, std::memory_order_relaxed);
    API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL armed: %s for %s", tgt == 0 ? "charge handle grab zone" : tgt == 2 ? "support grip zone" : tgt == 3 ? "receiver zone"
                                                                        : tgt == 4 ? "magazine stow zone" : tgt == 5 ? "locked-back position" : "magazine grab zone", key.c_str());
    cal_panel_now();
    return true;
}

// The hand now, in the zone's own space, and the axis the drag runs along there.
bool cal_zone_hand(Vec3* hand) {
    if (s_cz_tgt == 4) {   // the stow zone's own space: the belt's body frame (right, up, back), as Holster measured the hand
        if (!s_stow_seen || s_engine_tick - s_stow_tick > 2u) return false;
        *hand = s_stow_hand;
        return true;
    }
    if (!s_snap.poses_ok) return false;
    *hand = s_cz_tgt == 1 ? reload_hand_world(s_snap.off, s_snap.head) : s_snap.off;
    return true;
}
bool cal_zone_axis(int axis, Vec3* v, float* per_unit) {
    if (s_cz_tgt == 0) {
        if (s_engine_tick - s_cz_rtick > 3u) return false;   // the rack is not placing its zone this tick
        *v = axis == 0 ? s_cz_rf : axis == 1 ? s_cz_rr : s_cz_ru;
        *per_unit = 1.0f;                                    // room metres in, metres out
        return true;
    }
    if (s_cz_tgt == 4) {   // body frame: forward is -back, right, up; metres in, metres out
        *v = axis == 0 ? Vec3{0.0f, 0.0f, -1.0f} : axis == 1 ? Vec3{1.0f, 0.0f, 0.0f} : Vec3{0.0f, 1.0f, 0.0f};
        *per_unit = 1.0f;
        return true;
    }
    if (s_cz_tgt == 2) {
        // The gun's axes in the room (VR metres per game cm): along the barrel the tube moves in metres (one room metre is
        // one metre of "along", the hold's own unit), across it in game cm (wpngrip's unit).
        const TwoHandZoneMeas& zm = two_hand_zone_measurement();
        if (!zm.viz_valid) return false;
        const Vec3& a = axis == 0 ? zm.axx : axis == 1 ? zm.axy : zm.axz;
        const float n = std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z);
        if (!(n > 1e-9f)) return false;
        *v = Vec3{a.x / n, a.y / n, a.z / n};
        const float cmpm = g_cfg.rig_scale > 1.0f ? g_cfg.rig_scale : 100.0f;
        *per_unit = axis == 0 ? 1.0f / (n * cmpm) : 1.0f / n;   // room m -> game cm is 1/n; game cm -> along m is 1/cmpm
        return true;
    }
    XformD gx{};
    if (!ma_gun_world(&gx)) return false;
    const float e[3] = {axis == 0 ? 1.0f : 0.0f, axis == 1 ? 1.0f : 0.0f, axis == 2 ? 1.0f : 0.0f};
    const Vec3 w = ma_gun_vec(gx, e);
    const float n = std::sqrt(w.x * w.x + w.y * w.y + w.z * w.z);
    if (!(n > 1e-6f)) return false;
    *v = Vec3{w.x / n, w.y / n, w.z / n};
    *per_unit = 1.0f / n;                                    // world cm in, gun cm out
    return true;
}

void cal_tick_zone() {
    if (s_cz_tgt != 4) { const std::string k = weapon_key(); if (!k.empty() && k != s_cal_weapon) { cal_end(false, "the weapon in your hand changed"); return; } }
    bool bx = false, by = false;
    cal_face_buttons(&bx, &by);
    s_cal_bx_prev = bx; s_cal_by_prev = by;
    const bool bz = s_cal_trig.load(std::memory_order_relaxed);
    const int want = (s_cz_tgt == 3 || s_cz_tgt == 5) ? -1 : bx ? 0 : by ? 1 : bz ? 2 : -1;   // the first held wins: X, then Y, then the trigger
                                                                           // (the receiver is where the game has it: size only)
    Vec3 hand{};
    const bool have_hand = cal_zone_hand(&hand);
    // Index of the value each axis moves: the rack keeps back (minus forward), up, right; the magazine forward, right, up.
    auto slot = [](int axis) { return s_cz_tgt == 0 ? (axis == 0 ? 0 : axis == 1 ? 2 : 1) : axis; };
    if (want != s_cz_axis) {
        if (s_cz_axis >= 0) { s_cal_moved = true; cal_panel_now(); }
        s_cz_axis = (want >= 0 && have_hand) ? want : -1;
        if (s_cz_axis >= 0) { s_cz_hand0 = hand; s_cz_base = s_cz[slot(s_cz_axis)]; cal_panel_now(); }
    }
    if (s_cz_axis >= 0 && have_hand) {
        Vec3 v{}; float per = 1.0f;
        if (cal_zone_axis(s_cz_axis, &v, &per)) {
            const float d = ((hand.x - s_cz_hand0.x) * v.x + (hand.y - s_cz_hand0.y) * v.y + (hand.z - s_cz_hand0.z) * v.z) * per;
            s_cz[slot(s_cz_axis)] = (s_cz_tgt == 0 && s_cz_axis == 0) ? s_cz_base - d : s_cz_base + d;   // the rack's is "back"
            cal_panel_soon();
        }
    }
    // The reach on the stick: half its range a second at full tilt.
    const float sy = s_cal_stick_y.load(std::memory_order_relaxed);
    const long long nowt = now_ticks();
    if (std::fabs(sy) > 0.2f) {
        if (s_cz_stick_at != 0) {
            float dt = (float)std::chrono::duration<double>(clock_t_::duration(nowt - s_cz_stick_at)).count();
            if (dt > 0.1f) dt = 0.1f;
            const float lo = s_cz_tgt == 0 ? 0.02f : s_cz_tgt == 2 ? 0.02f : s_cz_tgt == 3 ? 0.03f : s_cz_tgt == 4 ? 0.05f : s_cz_tgt == 5 ? 0.5f : 2.0f,
                        hi = s_cz_tgt == 0 ? 0.5f : s_cz_tgt == 2 ? 0.3f : s_cz_tgt == 3 ? 0.40f : s_cz_tgt == 4 ? 0.6f : s_cz_tgt == 5 ? 15.0f : 50.0f;
            s_cz[3] = std::clamp(s_cz[3] + sy * dt * (hi - lo) * 0.5f, lo, hi);
            s_cal_moved = true;
            cal_panel_soon();
        }
        s_cz_stick_at = nowt;
    } else s_cz_stick_at = 0;
    // The support grip's tube and the stow cylinder are long as well as round: the stick left / right makes them longer or
    // shorter about their middle.
    if (s_cz_tgt == 2 || s_cz_tgt == 4) {
        static long long s_len_at = 0;
        const float sx = s_cal_stick.load(std::memory_order_relaxed);
        if (std::fabs(sx) > 0.2f) {
            if (s_len_at != 0) {
                float dt = (float)std::chrono::duration<double>(clock_t_::duration(nowt - s_len_at)).count();
                if (dt > 0.1f) dt = 0.1f;
                s_cz[4] = std::clamp(s_cz[4] + sx * dt * 0.6f, s_cz_tgt == 4 ? 0.1f : 0.05f, 1.5f);
                s_cal_moved = true;
                cal_panel_soon();
            }
            s_len_at = nowt;
        } else s_len_at = 0;
    }
    const bool aim = s_cal_trig_aim.load(std::memory_order_relaxed);
    const bool save = aim && !s_cz_aim_prev;
    s_cz_aim_prev = aim;
    if (!save) return;
    if (s_cz_tgt == 2) {
        const std::string key = s_cal_weapon;   // the weapon it was armed on (a swap ends the calibration)
        const float mn = s_cz[0] - 0.5f * s_cz[4], mx = s_cz[0] + 0.5f * s_cz[4];
        if (!wpngrip_set_zone(key, s_cz[1], s_cz[2], s_cz_atx, s_cz[3], mn, mx)) {
            cal_panel("# Support grip zone NOT saved\n*The weapon grip table is full (halo_vr_weapons.cfg): remove a line you no longer use.*\n", true);
            return;
        }
        char b[220];
        sprintf_s(b, sizeof(b), "## %.1f to %.1f cm along the barrel, radius %.1f cm, %.1f cm right and %.1f cm up of it\n",
                  mn * 100.0f, mx * 100.0f, s_cz[3] * 100.0f, s_cz[1], s_cz[2]);
        API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL support grip zone saved for '%s': along %.3f..%.3f m, radius %.3f m, "
                             "offset y %.2f z %.2f cm (halo_vr_weapons.cfg wpngrip)", key.c_str(), mn, mx, s_cz[3], s_cz[1], s_cz[2]);
        s_cal_saved_md = std::string("# Support grip zone saved\n") + b;
        cal_end(true, "trigger");
        return;
    }
    if (s_cz_tgt == 5) {
        const float cm = s_cz[3];
        char rb[96];
        sprintf_s(rb, sizeof(rb), "## chargeHandle.lockBack %.1f cm\n", cm);
        cal_save_ma([&](rw::Weapon& e) { e.rack.lock_back = cm; }, "chargeHandle.lockBack", std::string("# Locked-back position saved\n") + rb);
        return;
    }
    if (s_cz_tgt == 4) {
        char pl[96], sl[64];
        sprintf_s(pl, sizeof(pl), "reloadstowpos=%.3f,%.3f,%.3f", s_cz[1], s_cz[2], -s_cz[0]);
        sprintf_s(sl, sizeof(sl), "reloadstowsize=%.3f,%.3f", s_cz[3], s_cz[4]);
        if (!user_cfg_set_line("reloadstowpos", pl) || !user_cfg_set_line("reloadstowsize", sl)) {
            cal_panel("# Could not save\n*halo_vr_user.cfg could not be written. Still calibrating.*\n", false);
            return;
        }
        g_cfg.reload_stow_pos[0] = s_cz[1]; g_cfg.reload_stow_pos[1] = s_cz[2]; g_cfg.reload_stow_pos[2] = -s_cz[0];
        g_cfg.reload_stow_size[0] = s_cz[3]; g_cfg.reload_stow_size[1] = s_cz[4];
        API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL stow zone saved: %s %s (body frame: right, up, back; radius, height; metres)", pl, sl);
        char b[200];
        sprintf_s(b, sizeof(b), "## %.0f cm right, %.0f cm up, %.0f cm forward; radius %.0f cm, height %.0f cm\n",
                  s_cz[1] * 100.0f, s_cz[2] * 100.0f, s_cz[0] * 100.0f, s_cz[3] * 100.0f, s_cz[4] * 100.0f);
        s_cal_saved_md = std::string("# Stow zone saved (every weapon)\n") + b;
        cal_end(true, "trigger");
        return;
    }
    if (s_cz_tgt == 3) {
        const float cm = s_cz[3] * 100.0f;
        char rb[96];
        sprintf_s(rb, sizeof(rb), "## seatRadius %.1f cm\n", cm);
        cal_save_ma([&](rw::Weapon& e) { e.seat_radius = cm; }, "seatRadius", std::string("# Receiver zone saved\n") + rb);
        return;
    }
    float v[4] = {s_cz[0], s_cz[1], s_cz[2], s_cz[3]};
    char b[200];
    if (s_cz_tgt == 0)
        sprintf_s(b, sizeof(b), "## grabOffset [%.1f, %.1f, %.1f] cm, grabRadius %.1f cm\n", -v[0] * 100.0f, v[2] * 100.0f, v[1] * 100.0f, v[3] * 100.0f);
    else
        sprintf_s(b, sizeof(b), "## grabOffset [%.1f, %.1f, %.1f] cm, grabRadius %.1f cm\n", v[0], v[1], v[2], v[3]);
    const int tgt = s_cz_tgt;
    cal_save_ma([&](rw::Weapon& e) {
        if (tgt == 0) { e.rack.zone_back = v[0]; e.rack.zone_up = v[1]; e.rack.zone_right = v[2]; e.rack.zone_radius = v[3]; }
        else { for (int i = 0; i < 3; ++i) e.mag.grab_off[i] = v[i]; e.mag.grab_radius = v[3]; }
    }, tgt == 0 ? "chargeHandle.grabOffset" : "magazine.grabOffset",
       std::string(tgt == 0 ? "# Charge handle grab zone saved\n" : "# Magazine grab zone saved\n") + b);
}

void cal_panel_zone() {
    const std::string Side = g_cfg.aim_left_hand ? "Right" : "Left";
    const std::string Aim = g_cfg.aim_left_hand ? "Left" : "Right";
    const std::string fx = g_cfg.aim_left_hand ? "A" : "X", fy = g_cfg.aim_left_hand ? "B" : "Y";
    const char* ax[3] = {"forward / back", "right / left", "up / down"};
    if (s_cz_tgt == 5) {
        std::string md = "# Locked-back position: " + cal_weapon_name(s_cal_weapon) + "\n";
        md += s_cal_moved ? "## Moved. Again, or save\n" : "## How far back the charge handle shows when the gun is empty\n";
        char rb[120];
        sprintf_s(rb, sizeof(rb), "- *Now: %.1f cm back (shown on the gun)*\n", s_cz[3]);
        md += rb;
        md += "- **" + Side + " stick up / down**: further back / forward\n";
        md += "- **" + Aim + " trigger**: save (it does not fire)\n";
        md += "\n*It stays back from the shot that empties the gun until you rack it, or release it with the reload button. "
              "Clear it from the menu to turn it off. Saved for this weapon only, in halo_vr_reloads.json.*\n";
        cal_panel(md, false);
        return;
    }
    if (s_cz_tgt == 4) {
        const char* sax[3] = {"forward / back", "right / left", "up / down"};
        std::string md = "# Stow zone (every weapon)\n";
        md += s_cz_axis >= 0 ? std::string("## Moving it ") + sax[s_cz_axis] + " only\n" : (s_cal_moved ? "## Moved. Again, or save\n" : "## Where a spent magazine is put away\n");
        char rb[200];
        sprintf_s(rb, sizeof(rb), "- *Now: %.0f cm right, %.0f cm up, %.0f cm forward of your body; radius %.0f cm, height %.0f cm*\n",
                  s_cz[1] * 100.0f, s_cz[2] * 100.0f, s_cz[0] * 100.0f, s_cz[3] * 100.0f, s_cz[4] * 100.0f);
        md += rb;
        md += "- **Hold " + std::string(g_cfg.aim_left_hand ? "A" : "X") + "**: forward / back; **hold " + std::string(g_cfg.aim_left_hand ? "B" : "Y") +
              "**: right / left; **hold " + Side + " trigger**: up / down\n";
        md += "- **" + Side + " stick up / down**: wider / narrower; **left / right**: taller / shorter\n";
        md += "- **" + Aim + " trigger**: save (it does not fire)\n";
        md += "\n*A magazine you pulled out that still has rounds, let go inside it, is put away with a sound; an empty one "
              "always falls. It moves with your body like the belt magazine. Saved in halo_vr_user.cfg.*\n";
        cal_panel(md, false);
        return;
    }
    if (s_cz_tgt == 3) {
        std::string md = "# Receiver zone: " + cal_weapon_name(s_cal_weapon) + "\n";
        md += s_cal_moved ? "## Sized. Again, or save\n" : "## How near a magazine or shell must come to go in\n";
        char rb[120];
        sprintf_s(rb, sizeof(rb), "- *Now: reach %.1f cm (the sphere at the port or well)*\n", s_cz[3] * 100.0f);
        md += rb;
        md += "- **" + Side + " stick up / down**: grow / shrink it\n";
        md += "- **" + Aim + " trigger**: save (it does not fire)\n";
        md += "\n*Bigger is easier to load, but takes a magazine or shell that is not lined up yet. Saved for this weapon only, in halo_vr_reloads.json.*\n";
        cal_panel(md, false);
        return;
    }
    std::string md = std::string("# ") + (s_cz_tgt == 0 ? "Charge handle grab zone" : s_cz_tgt == 2 ? "Support grip zone" : "Magazine grab zone") + ": " + cal_weapon_name(s_cal_weapon) + "\n";
    md += s_cz_axis >= 0 ? std::string("## Moving it ") + ax[s_cz_axis] + " only\n" : (s_cal_moved ? "## Moved. Again, or save\n" : "## Hold a button and move your hand\n");
    char b[160];
    if (s_cz_tgt == 0) sprintf_s(b, sizeof(b), "- *Now: forward %.1f, right %.1f, up %.1f cm; reach %.1f cm*\n", -s_cz[0] * 100.0f, s_cz[2] * 100.0f, s_cz[1] * 100.0f, s_cz[3] * 100.0f);
    else if (s_cz_tgt == 2) sprintf_s(b, sizeof(b), "- *Now: %.1f to %.1f cm along the barrel, %.1f cm right, %.1f cm up; radius %.1f cm*\n",
                                      (s_cz[0] - 0.5f * s_cz[4]) * 100.0f, (s_cz[0] + 0.5f * s_cz[4]) * 100.0f, s_cz[1], s_cz[2], s_cz[3] * 100.0f);
    else sprintf_s(b, sizeof(b), "- *Now: forward %.1f, right %.1f, up %.1f cm; reach %.1f cm*\n", s_cz[0], s_cz[1], s_cz[2], s_cz[3]);
    md += b;
    md += "- **Hold " + fx + "**: along the gun (forward / back); **hold " + fy + "**: across it (right / left); **hold " + Side + " trigger**: up / down\n";
    md += s_cz_tgt == 2 ? "- **" + Side + " stick up / down**: thicker / thinner; **left / right**: longer / shorter\n"
                        : "- **" + Side + " stick up / down**: grow / shrink the reach\n";
    md += "- **" + Aim + " trigger**: save (it does not fire)\n";
    md += s_cz_tgt == 2 ? "\n*Cancel from the settings menu. Saved for this weapon only, in halo_vr_weapons.cfg (wpngrip).*\n"
                        : "\n*Cancel from the settings menu. Saved for this weapon only, in halo_vr_reloads.json.*\n";
    cal_panel(md, false);
}

bool cal_arm(int mode) {
    if (!reload_manual_available()) {
        API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL refused: manual reload is off");
        cal_panel("# Calibration needs manual reload\n*Switch on Manual reload first.*\n", true);
        return false;
    }
    if (s_reload != ReloadState::Idle) {
        API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL refused: a reload is in progress (%s)", state_name(s_reload));
        cal_panel("# Finish the reload first\n*Then arm the calibration again.*\n", true);
        return false;
    }
    if (mode == 1 || mode == 3 || mode == 6) {
        const std::string key = weapon_key();
        if (key.empty()) {
            API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL refused: no weapon in hand");
            cal_panel(mode == 3 ? "# Hold a weapon first\n*The slide grab is set for the weapon in your hand.*\n"
                                : "# Hold a weapon first\n*The magazine hold is set for the weapon in your hand.*\n", true);
            return false;
        }
        s_cal_weapon = key;
    }
    if (mode == 3) {
        const rw::Weapon& w = rw_held();
        const char* why = nullptr;
        if (w.rack.parts.empty()) why = "This weapon has nothing to rack.";
        else if (w.rack.support_grip_racks || w.rack.hand == rw::Hand::Pump) why = "Its rack is worked by your two-handed grip, not grabbed.";
        else if (!reload_rack_available()) why = "Switch on the rack first.";
        if (why != nullptr) {
            API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL refused: slide grab on %s (%s)", s_cal_weapon.c_str(), why);
            cal_panel(std::string("# No slide grab for this weapon\n*") + why + "*\n", true);
            return false;
        }
        s_cal_grip_pose = (w.rack.hand_pose.empty() && w.rack.have_hand_grip) ? -2 : pose_named(w.rack.hand_pose, palettearm::PoseKind::Grip);
        // A COVER WITH NOTHING CHOSEN YET: start on the weapon's own grip clip, so the arm goes to the cover at once (user
        // 2026-11-22, the rocket launcher: "it doesn't move the left arm to the right place like it does for everything
        // else") rather than on the built-in grip, the rifle's handle. Only a cover: every other weapon that keeps the
        // built-in grip would have the first frame of its clip saved by a calibration confirmed without a step.
        if (s_cal_grip_pose == -1 && w.rack.cover_close.set()) {
            for (int c = 0; c < palettearm::pose_clip_count(); ++c)
                if (palettearm::pose_clip_kind(c) == palettearm::PoseKind::Grip && _stricmp(palettearm::pose_clip_weapon(c), w.name.c_str()) == 0 &&
                    palettearm::pose_clip_first(c) >= 0) { s_cal_grip_pose = palettearm::pose_clip_first(c); break; }
        }
        s_cal_gnote_armed = s_cal_gnote_seq.load(std::memory_order_acquire);
        for (int i = 0; i < 3; ++i) s_cal_goff[i] = (s_cal_grip_pose != -2 && w.rack.have_hand_pose_off) ? w.rack.hand_pose_off[i] / 304.8f : 0.0f;
        s_cal_g3_prev = cal_off_grip(); s_cal_g3_moving = false;
    }
    if (mode == 1) {
        const rw::Weapon& w = rw_held();
        s_cal_shape = (w.shape != rw::HandShape::Auto) ? w.shape
                    : (w.feed == rw::Feed::Shell ? rw::HandShape::Pinch : rw::HandShape::Magazine);
        s_cal_pose = pose_named(w.hand_pose, palettearm::PoseKind::Held);
        cal_hold_from_pose(w);
        ctrl_hold_for(w, s_cal_ctrl);
        s_cal_have_hoff = w.have_hand_off;
        if (w.have_hand_off) {
            s_cal_hoff[0] = w.hand_off[0] / 304.8f; s_cal_hoff[1] = w.hand_off[1] / 304.8f; s_cal_hoff[2] = w.hand_off[2] / 304.8f;
            quat_to_basis(w.hand_off + 3, s_cal_hoff + 3);
        }
        s_cal_note_seen = s_cal_note_seq.load(std::memory_order_relaxed);
    } else if (mode == 6) {
        const rw::Weapon& w = rw_held();
        Vec3 wp{}; QD wq{0.0, 0.0, 0.0, 1.0}; double ws = 1.0;
        const char* why = !held_have_hold(w) ? "This weapon's magazine has no place in the hand yet: choose one with Calibrate magazine hold first."
                        : !drawn_wrist_world(&wp, &wq, &ws) ? "It needs the drawn arms (Player IK), shown." : nullptr;
        if (why != nullptr) {
            API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL refused: magazine hand offset on %s (%s)", s_cal_weapon.c_str(), why);
            cal_panel(std::string("# No magazine hand offset for this weapon\n*") + why + "*\n", true);
            return false;
        }
        for (int i = 0; i < 3; ++i) s_cal_item_off[i] = w.have_hand_hold_off ? w.hand_hold_off[i] : 0.0f;
        s_cal_item_pend_ok = false;
    } else if (mode == 5) {
        // Start on the held weapon's own first clip, else the first frame there is.
        s_cal_cap_pose = palettearm::pose_count() > 0 ? 0 : -1;
        for (int c = 0; c < palettearm::pose_clip_count(); ++c)
            if (_stricmp(palettearm::pose_clip_weapon(c), rw_held().name.c_str()) == 0 && palettearm::pose_clip_first(c) >= 0) { s_cal_cap_pose = palettearm::pose_clip_first(c); break; }
        if (s_cal_cap_pose < 0) {
            cal_panel("# No animations to capture from\n", true);
            return false;
        }
    } else if (mode == 2) {
        // This weapon: from where its magazine hangs now (its own spot, else the global one). Every weapon: from the
        // global spot, whatever the weapon in hand has of its own.
        // The reach (sized on the stick): this weapon's own, else the global one.
        s_cal_belt_r = s_cal_belt_wpn ? mag_belt_radius() : g_cfg.reload_mag_radius;
        if (s_cal_belt_wpn) { s_cal_belt = mag_belt_point(); s_cal_belt_q = mag_belt_quat(); }
        else {
            s_cal_belt = Vec3{g_cfg.reload_mag_belt[0], g_cfg.reload_mag_belt[1], g_cfg.reload_mag_belt[2]};
            s_cal_belt_q = rotator_to_quat(g_cfg.reload_mag_belt_rot[0], g_cfg.reload_mag_belt_rot[1], g_cfg.reload_mag_belt_rot[2]);
        }
        if (s_cal_belt_wpn && weapon_key().empty()) { cal_panel("# Hold a weapon first\n*This belt spot is for the weapon in your hand.*\n", true); return false; }
        s_cal_weapon = weapon_key();
        s_cal_belt_held = false; s_cal_carry_rel = false;
        s_cal_hand_ok = false;
    }
    if (two_hand_latched()) two_hand_reset("reload calibration");
    s_cal_frozen = false; s_cal_last_ok = false; s_cal_moved = false;
    s_cal_pend_hold_ok = false; s_cal_pend_ctrl_ok = false;
    s_cal_grip_prev = cal_off_grip();                          // a grip already closed is not a press
    s_cal_trig_prev = s_cal_trig.load(std::memory_order_relaxed);
    s_scrub_next = 0; s_scrub_dir = 0;
    s_cal_mode = mode;
    s_cal_mode_pub.store(mode, std::memory_order_relaxed);
    API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL armed: %s%s%s", mode == 6 ? "magazine hand offset for " : mode == 5 ? "hand pose capture" : mode == 2 ? "belt spot" : (mode == 3 ? "slide grab for " : "magazine hold for "),
                         (mode == 2 || mode == 5) ? "" : s_cal_weapon.c_str(), mode == 1 ? (s_cal_have_hold ? " (drawn hand)" : " (controller)") : "");
    cal_panel_now();
    return true;
}

// The magazine hold, written to the weapon's own entry in halo_vr_reloads.json (a new entry when only
// "default" reached it). The file becomes the player's from here: an edited file is never rewritten by a
// later build. A shell's push (handHoldInsert) moves with the pinch, so the push still starts from the hand.
bool cal_save_hold() {
    rw::Table t = s_rw_table;
    rw::Weapon& e = rw::entry_for_weapon(t, s_cal_weapon, weapon_stem_lc_for(s_cal_weapon));
    // The hand's grip on the magazine is the game's (handHold, untouched); what is saved is where the hand sits on
    // the controller (handOffset, cm and a rotation in the controller's own axes: forward, left, up).
    if (s_cal_have_hoff) {
        e.have_hand_off = true;
        e.hand_off[0] = s_cal_hoff[0] * 304.8f; e.hand_off[1] = s_cal_hoff[1] * 304.8f; e.hand_off[2] = s_cal_hoff[2] * 304.8f;
        basis_to_quat(s_cal_hoff + 3, e.hand_off + 3);
    }
    e.have_ctrl_hold = true;
    for (int i = 0; i < 7; ++i) e.ctrl_hold[i] = s_cal_ctrl[i];
    e.shape = s_cal_shape;
    char pname[48] = {0};
    palettearm::pose_name(s_cal_pose, pname, (int)sizeof(pname));
    e.hand_pose = pname;   // "" = the built-in hold (handHold, handShape)
    if (s_rw_path[0] == 0 || !rw_replace_file(s_rw_path, rw::table_to_json(t, false))) {
        API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL could not write %s -- nothing saved, still calibrating", s_rw_path);
        cal_panel("# Could not save\n*halo_vr_reloads.json could not be written. Still calibrating.*\n", false);
        return false;
    }
    API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL saved for '%s' (entry '%s'): handOffset %s[%.2f %.2f %.2f | %.4f %.4f %.4f %.4f] "
                         "controllerHold [%.2f %.2f %.2f | %.4f %.4f %.4f %.4f] handShape %s handPose %s",
                         s_cal_weapon.c_str(), e.name.c_str(), e.have_hand_off ? "" : "(none) ",
                         e.hand_off[0], e.hand_off[1], e.hand_off[2], e.hand_off[3], e.hand_off[4], e.hand_off[5], e.hand_off[6],
                         e.ctrl_hold[0], e.ctrl_hold[1], e.ctrl_hold[2], e.ctrl_hold[3], e.ctrl_hold[4], e.ctrl_hold[5], e.ctrl_hold[6],
                         rw::shape_name(e.shape), e.hand_pose.empty() ? "(built-in)" : e.hand_pose.c_str());
    s_rw_table = std::move(t);
    ++s_rw_rev;
    s_rw_stamp = rw_file_stamp(s_rw_path);
    cal_end(true, "trigger");
    return true;
}

// The slide grab, written to the weapon's own entry: rack.handPose, and a hand that stayed free now goes to the part
// (rack.hand "handle"), or the chosen grip would never be drawn.
bool cal_save_grip() {
    rw::Table t = s_rw_table;
    rw::Weapon& e = rw::entry_for_weapon(t, s_cal_weapon, weapon_stem_lc_for(s_cal_weapon));
    char pname[48] = {0};
    if (s_cal_grip_pose == -2) {
        // YOUR OWN HAND: the wrist on the gun as the drive last sent it, from the part's grip point as the reload finds it.
        float anc[3];
        if (s_cal_gnote_seq.load(std::memory_order_acquire) == s_cal_gnote_armed || !rack_grip_anchor(rw_held(), anc)) {
            API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL slide grab not saved: %s", s_cal_gnote_seq.load() == s_cal_gnote_armed
                                 ? "no hand on the gun reported yet" : "the rack part could not be found");
            cal_panel("# Could not save\n*Your hand on the gun could not be measured. Still calibrating.*\n", false);
            return false;
        }
        float n[12];
        for (int i = 0; i < 12; ++i) n[i] = s_cal_gnote[i].load(std::memory_order_relaxed);
        e.rack.have_hand_grip = true;
        for (int i = 0; i < 3; ++i) e.rack.hand_grip[i] = (n[i] - anc[i]) * 304.8f;
        basis_to_quat(n + 3, e.rack.hand_grip + 3);
    } else {
        palettearm::pose_name(s_cal_grip_pose, pname, (int)sizeof(pname));
        e.rack.have_hand_grip = false;   // a frame or the built-in grip replaces a grip from the hand
        // ...with its nudge, if there is one worth keeping (a millimetre and a half).
        const float n = std::sqrt(s_cal_goff[0] * s_cal_goff[0] + s_cal_goff[1] * s_cal_goff[1] + s_cal_goff[2] * s_cal_goff[2]) * 304.8f;
        e.rack.have_hand_pose_off = n >= 0.15f;
        for (int i = 0; i < 3; ++i) e.rack.hand_pose_off[i] = e.rack.have_hand_pose_off ? s_cal_goff[i] * 304.8f : 0.0f;
    }
    e.rack.hand_pose = pname;   // "" = the hand's own grip (handGrip), else the built-in charging-handle grip
    const bool was_free = e.rack.hand == rw::Hand::Free;
    if (was_free) e.rack.hand = rw::Hand::Handle;
    if (s_rw_path[0] == 0 || !rw_replace_file(s_rw_path, rw::table_to_json(t, false))) {
        API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL could not write %s -- nothing saved, still calibrating", s_rw_path);
        cal_panel("# Could not save\n*halo_vr_reloads.json could not be written. Still calibrating.*\n", false);
        return false;
    }
    API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL saved for '%s' (entry '%s'): rack.handPose %s, rack.handGrip %s[%.2f %.2f %.2f | %.4f %.4f %.4f %.4f]%s",
                         s_cal_weapon.c_str(), e.name.c_str(), e.rack.hand_pose.empty() ? "(none)" : e.rack.hand_pose.c_str(),
                         e.rack.have_hand_grip ? "" : "(none) ", e.rack.hand_grip[0], e.rack.hand_grip[1], e.rack.hand_grip[2],
                         e.rack.hand_grip[3], e.rack.hand_grip[4], e.rack.hand_grip[5], e.rack.hand_grip[6],
                         was_free ? ", rack.hand free -> handle" : "");
    s_rw_table = std::move(t);
    ++s_rw_rev;
    s_rw_stamp = rw_file_stamp(s_rw_path);
    cal_end(true, "trigger");
    return true;
}

// The magazine hand offset, written to the weapon's own entry (handHoldOffset); and its revert (the menu's X), which
// clears it for the weapon in hand whether or not the calibration runs.
bool cal_write_item_offset(const std::string& weapon, const float off[3], bool have, const char* what) {
    rw::Table t = s_rw_table;
    rw::Weapon& e = rw::entry_for_weapon(t, weapon, weapon_stem_lc_for(weapon));
    e.have_hand_hold_off = have;
    for (int i = 0; i < 3; ++i) e.hand_hold_off[i] = have ? off[i] : 0.0f;
    if (s_rw_path[0] == 0 || !rw_replace_file(s_rw_path, rw::table_to_json(t, false))) {
        API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL could not write %s -- magazine hand offset not %s", s_rw_path, what);
        cal_panel("# Could not save\n*halo_vr_reloads.json could not be written.*\n", s_cal_mode != 6);
        return false;
    }
    API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL magazine hand offset %s for '%s' (entry '%s'): %s[%.2f %.2f %.2f] cm",
                         what, weapon.c_str(), e.name.c_str(), have ? "" : "(none) ", off[0], off[1], off[2]);
    s_rw_table = std::move(t);
    ++s_rw_rev;
    s_rw_stamp = rw_file_stamp(s_rw_path);
    return true;
}
bool cal_save_item_offset() {
    const float n = std::sqrt(s_cal_item_off[0] * s_cal_item_off[0] + s_cal_item_off[1] * s_cal_item_off[1] + s_cal_item_off[2] * s_cal_item_off[2]);
    if (!cal_write_item_offset(s_cal_weapon, s_cal_item_off, n >= 0.15f, "saved")) return false;
    cal_end(true, "trigger");
    return true;
}
void cal_clear_item_offset() {
    const std::string key = weapon_key();
    if (key.empty()) { cal_panel("# Hold a weapon first\n*The magazine hand offset is cleared for the weapon in your hand.*\n", true); return; }
    const float zero[3] = {0.0f, 0.0f, 0.0f};
    if (!cal_write_item_offset(key, zero, false, "cleared")) return;
    if (s_cal_mode == 6) for (float& v : s_cal_item_off) v = 0.0f;
    cal_panel("# Magazine hand offset cleared\n## " + cal_weapon_name(key) + "\n", s_cal_mode != 6);
}

// reloadmagoffw without the entry for `name` (lower-case match on the entry's name), and, when `keep_own` is true, with
// only the entries carrying a turn (the player's own per-weapon spots; the built-in three-number ones dropped).
std::string belt_w_without(const std::string& name, bool keep_own) {
    std::string out, tbl = g_cfg.reload_mag_off_w, ln = name;
    for (auto& ch : ln) ch = (char)tolower((unsigned char)ch);
    size_t pos = 0;
    while (pos < tbl.size()) {
        size_t comma = tbl.find(',', pos); if (comma == std::string::npos) comma = tbl.size();
        std::string ent = tbl.substr(pos, comma - pos);
        while (!ent.empty() && (unsigned char)ent.back()  <= ' ') ent.pop_back();
        while (!ent.empty() && (unsigned char)ent.front() <= ' ') ent.erase(ent.begin());
        const size_t colon = ent.find(':');
        bool keep = colon != std::string::npos && colon > 0;
        if (keep) {
            std::string en = ent.substr(0, colon); for (auto& ch : en) ch = (char)tolower((unsigned char)ch);
            if (!ln.empty() && en == ln) keep = false;
            if (keep && keep_own) {
                float v[6];
                keep = sscanf_s(ent.c_str() + colon + 1, "%f/%f/%f/%f/%f/%f", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) == 6;
            }
        }
        if (keep) { if (!out.empty()) out += ","; out += ent; }
        pos = comma + 1;
    }
    return out;
}
bool belt_w_write(const std::string& tbl) {
    if (!user_cfg_set_line("reloadmagoffw", ("reloadmagoffw=" + tbl).c_str())) return false;
    strncpy_s(g_cfg.reload_mag_off_w, tbl.c_str(), _TRUNCATE);
    return true;
}

// The belt spot, for every weapon: reloadmagbelt in the player's own settings file. The built-in per-weapon spots
// (reloadmagoffw) are cleared there, so the Magnum's magazine hangs where the player put it too; the player's own
// per-weapon spots (the ones with a turn, from "this weapon only") stay.
// For the weapon in hand only (s_cal_belt_wpn): its reloadmagoffw entry, spot and turn, everything else untouched.
bool cal_save_belt() {
    if (s_cal_belt_wpn) {
        float rp = 0.0f, ry = 0.0f, rr = 0.0f;
        quat_to_rotator(s_cal_belt_q.x, s_cal_belt_q.y, s_cal_belt_q.z, s_cal_belt_q.w, &rp, &ry, &rr);
        const std::string name = cal_weapon_name(s_cal_weapon);
        char ent[160];
        sprintf_s(ent, sizeof(ent), "%s:%.3f/%.3f/%.3f/%.1f/%.1f/%.1f/%.3f", name.c_str(), s_cal_belt.x, s_cal_belt.y, s_cal_belt.z, rp, ry, rr, s_cal_belt_r);
        std::string tbl = belt_w_without(name, false);
        if (!tbl.empty()) tbl += ",";
        tbl += ent;
        if (s_cal_weapon.empty() || tbl.size() >= sizeof(g_cfg.reload_mag_off_w) || !belt_w_write(tbl)) {
            API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL could not write the per-weapon belt spot -- not saved, still calibrating");
            cal_panel("# Could not save\n*halo_vr_user.cfg could not be written (or the weapon list is full). Still calibrating.*\n", false);
            return false;
        }
        API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL belt spot saved for %s only: reloadmagoffw entry %s", name.c_str(), ent);
        s_cal_saved_md = std::string("# Belt spot saved for this weapon\n## ") + name + "\n*Other weapons keep the global spot.*\n";
        cal_end(true, "trigger");
        return true;
    }
    char line[96], rline[96];
    sprintf_s(line, sizeof(line), "reloadmagbelt=%.3f,%.3f,%.3f", s_cal_belt.x, s_cal_belt.y, s_cal_belt.z);
    float rp = 0.0f, ry = 0.0f, rr = 0.0f;
    quat_to_rotator(s_cal_belt_q.x, s_cal_belt_q.y, s_cal_belt_q.z, s_cal_belt_q.w, &rp, &ry, &rr);
    sprintf_s(rline, sizeof(rline), "reloadmagbeltrot=%.1f,%.1f,%.1f", rp, ry, rr);
    const std::string own = belt_w_without("", true);   // the player's own per-weapon spots survive
    char radline[48];
    sprintf_s(radline, sizeof(radline), "reloadmagrad=%.3f", s_cal_belt_r);
    if (!user_cfg_set_line("reloadmagbelt", line) || !user_cfg_set_line("reloadmagbeltrot", rline) ||
        !user_cfg_set_line("reloadmagrad", radline) ||
        !user_cfg_set_line("reloadmagoffw", ("reloadmagoffw=" + own).c_str())) {
        API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL could not write halo_vr_user.cfg -- belt spot not saved, still calibrating");
        cal_panel("# Could not save\n*halo_vr_user.cfg could not be written. Still calibrating.*\n", false);
        return false;
    }
    g_cfg.reload_mag_belt[0] = s_cal_belt.x; g_cfg.reload_mag_belt[1] = s_cal_belt.y; g_cfg.reload_mag_belt[2] = s_cal_belt.z;
    g_cfg.reload_mag_belt_rot[0] = rp; g_cfg.reload_mag_belt_rot[1] = ry; g_cfg.reload_mag_belt_rot[2] = rr;
    g_cfg.reload_mag_radius = s_cal_belt_r;
    strncpy_s(g_cfg.reload_mag_off_w, own.c_str(), _TRUNCATE);
    API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL belt spot saved: %s %s (body frame: right, up, back, metres; degrees); reloadmagoffw kept only the per-weapon spots you set: '%s'", line, rline, own.c_str());
    cal_end(true, "trigger");
    return true;
}

// The calibration magazine in the hand (mode 1), drawn by Holster's held-magazine pass. `ctrl_p` / `ctrl_q`
// are the off controller in the world, as the controller placement takes them.
bool cal_place_magazine(API::UObject* m, const Vec3& ctrl_p, const Quat& ctrl_q, const Vec3& hpos) {
    Vec3 wp{}; QD wq{0.0, 0.0, 0.0, 1.0}; double ws = 1.0;
    const bool have_wrist = drawn_wrist_world(&wp, &wq, &ws);
    const QD cq{ctrl_q.x, ctrl_q.y, ctrl_q.z, ctrl_q.w};
    Vec3 p{}; QD q{};
    // The hold the magazine hold calibration shows, with the weapon's hand offset on it (as a reload has it).
    float hold1[7];
    for (int i = 0; i < 7; ++i) hold1[i] = s_cal_hold[i];
    if (rw_held().have_hand_hold_off) for (int i = 0; i < 3; ++i) hold1[i] += rw_held().hand_hold_off[i];
    if (s_cal_mode == 6) {
        // THE MAGAZINE HAND OFFSET: in the hand at the hold (this calibration's offset on it); frozen in the world while
        // the grip is held, the difference from the hold as the hand now sits is what letting go gives.
        float h[7]; held_hold_now(rw_held(), h);
        if (have_wrist && s_cal_frozen) {
            p = s_cal_fz_pos; q = s_cal_fz_q;
            float now[7]; world_to_hold(wp, wq, ws, p, q, now);
            for (int i = 0; i < 3; ++i) s_cal_item_pend[i] = s_cal_item_off[i] + (now[i] - h[i]);
            s_cal_item_pend_ok = true;
        } else if (have_wrist) {
            hold_to_world(wp, wq, ws, h, &p, &q);
        } else {
            float c[7]; ctrl_hold_for(rw_held(), c);
            hold_to_world(ctrl_p, cq, 1.0, c, &p, &q);
        }
    } else if (have_wrist && s_cal_have_hold) {
        // UNDER PLAYER IK the magazine sits in the drawn hand at the game's own hold, and it is the HAND the grip
        // freezes (the Player IK build holds it still); the magazine simply stays in it.
        hold_to_world(wp, wq, ws, hold1, &p, &q);
        if (s_cal_frozen) { world_to_hold(ctrl_p, cq, 1.0, p, q, s_cal_pend_ctrl); s_cal_pend_ctrl_ok = true; }
    } else if (s_cal_frozen) {
        p = s_cal_fz_pos; q = s_cal_fz_q;
        // Hidden arms: the magazine itself stays still in the world, and the controller hold is what letting go gives.
        world_to_hold(ctrl_p, cq, 1.0, p, q, s_cal_pend_ctrl);
        s_cal_pend_ctrl_ok = true;
    } else {
        hold_to_world(ctrl_p, cq, 1.0, s_cal_ctrl, &p, &q);
    }
    s_cal_last_pos = p; s_cal_last_q = q; s_cal_last_ok = true;
    float pd = 0.0f, yd = 0.0f, rd = 0.0f;
    quat_to_rotator((float)q.x, (float)q.y, (float)q.z, (float)q.w, &pd, &yd, &rd);
    // TWO-CLOCKS: room (marker_render_anchor_rot below) -- the render pass re-places it every frame
    holster_marker_place_rot(m, p, pd, yd, rd);
    marker_render_anchor_rot(m, holster_world_to_room(p, hpos), pd, yd, rd);
    return true;
}

void cal_note_hand_body(const Vec3& hand_body, float dist_m) {
    s_cal_hand_body = hand_body; s_cal_hand_d = dist_m; s_cal_hand_tick = s_engine_tick; s_cal_hand_ok = true;
}

void cal_tick() {
    if (s_cal_mode == 0) return;
    if (!reload_manual_available()) { cal_end(false, "manual reload switched off"); return; }
    // The MAG / SHELL hint is placed WITH a reload waiting (its belt item shows only then): not ended by one.
    if (s_reload != ReloadState::Idle && s_cal_mode != 12) { cal_end(false, "a reload started"); return; }
    const bool grip = cal_off_grip();
    const bool gpress = grip && !s_cal_grip_prev, grel = !grip && s_cal_grip_prev;
    s_cal_grip_prev = grip;
    const bool trig = s_cal_trig.load(std::memory_order_relaxed);
    const bool tpress = trig && !s_cal_trig_prev;
    s_cal_trig_prev = trig;
    if (s_cal_mode == 1) {
        // A different weapon ends it; an empty key is the weapon lowered for a frame, not a swap.
        { const std::string k = weapon_key(); if (!k.empty() && k != s_cal_weapon) { cal_end(false, "the weapon in your hand changed"); return; } }
        if (gpress && s_cal_last_ok) {
            s_cal_frozen = true; s_cal_fz_pos = s_cal_last_pos; s_cal_fz_q = s_cal_last_q;
            s_cal_pend_hold_ok = false; s_cal_pend_ctrl_ok = false;
            cal_panel_now();
        } else if (grel && s_cal_frozen) {
            s_cal_frozen = false;
            // The Player IK build's last note of the frozen hand on the controller is the new offset.
            const unsigned seq = s_cal_note_seq.load(std::memory_order_acquire);
            const bool noted = seq != s_cal_note_seen;
            if (noted) {
                s_cal_note_seen = seq;
                for (int i = 0; i < 12; ++i) s_cal_hoff[i] = s_cal_note[i].load(std::memory_order_relaxed);
                s_cal_have_hoff = true;
            }
            if (s_cal_pend_ctrl_ok) { for (int i = 0; i < 7; ++i) s_cal_ctrl[i] = s_cal_pend_ctrl[i]; }
            s_cal_moved = true;
            if (g_cfg.reload_vr_log)
                API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL placed: hand on the controller %s(%.2f %.2f %.2f cm), controller hold [%.2f %.2f %.2f]",
                                     noted ? "" : "(no Player IK note: kept) ", s_cal_hoff[0] * 304.8f, s_cal_hoff[1] * 304.8f, s_cal_hoff[2] * 304.8f,
                                     s_cal_ctrl[0], s_cal_ctrl[1], s_cal_ctrl[2]);
            cal_panel_now();
        }
        // The stick scrubs the hold through the game's animations (fingers and magazine together): left / right within
        // the clip, up / down to another.
        const int step = cal_scrub_step(), push = cal_clip_push();
        if (step != 0 || push != 0) {
            const int was = s_cal_pose;
            if (push != 0) s_cal_pose = cal_cycle_clip(s_cal_pose, palettearm::PoseKind::Held, false, false, push);
            else for (int k = 0; k < (step < 0 ? -step : step); ++k) s_cal_pose = palettearm::pose_step_in_clip(s_cal_pose, step < 0 ? -1 : 1);
            if (s_cal_pose != was) {
                cal_hold_from_pose(rw_held());
                s_cal_moved = true;
                if (g_cfg.reload_vr_log) {
                    char pname[48] = {0};
                    palettearm::pose_name(s_cal_pose, pname, (int)sizeof(pname));
                    API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL hold pose: %s", s_cal_pose < 0 ? "built-in" : pname);
                }
                cal_panel_soon();
            }
        }
        if (tpress && !s_cal_frozen) cal_save_hold();
    } else if (s_cal_mode == 2) {
        // THE REACH ON THE STICK (user 2026-11-16): up bigger, down smaller, 5 to 40 cm, about 17 cm a second at full tilt.
        {
            static long long s_br_at = 0;
            const float sy = s_cal_stick_y.load(std::memory_order_relaxed);
            const long long nowt = now_ticks();
            if (std::fabs(sy) > 0.25f) {
                if (s_br_at != 0) {
                    float dt = (float)std::chrono::duration<double>(clock_t_::duration(nowt - s_br_at)).count();
                    if (dt > 0.1f) dt = 0.1f;
                    const float was = s_cal_belt_r;
                    s_cal_belt_r = std::clamp(s_cal_belt_r + sy * dt * 0.175f, 0.05f, 0.40f);
                    if (std::fabs(s_cal_belt_r - was) > 1e-5f) { s_cal_moved = true; cal_panel_soon(); }
                }
                s_br_at = nowt;
            } else s_br_at = 0;
        }
        const bool fresh = s_cal_hand_ok && (s_engine_tick - s_cal_hand_tick) <= 2u;
        if (gpress && fresh && s_cal_hand_d <= s_cal_belt_r + reload_gate_pad_m()) {
            s_cal_belt_held = true; s_cal_carry_rel = false;   // the carry (reload_engine_cal_belt_carry) takes the hand's hold
            cal_panel_now();
        }
        if (s_cal_belt_held && !grip) {
            s_cal_belt_held = false; s_cal_moved = true;
            if (g_cfg.reload_vr_log) {
                float rp = 0.0f, ry = 0.0f, rr = 0.0f;
                quat_to_rotator(s_cal_belt_q.x, s_cal_belt_q.y, s_cal_belt_q.z, s_cal_belt_q.w, &rp, &ry, &rr);
                API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL belt spot placed at (%.3f %.3f %.3f), turned (%.1f %.1f %.1f)",
                                     s_cal_belt.x, s_cal_belt.y, s_cal_belt.z, rp, ry, rr);
            }
            cal_panel_now();
        }
        if (tpress && !s_cal_belt_held) cal_save_belt();
    } else if (s_cal_mode == 3) {
        { const std::string k = weapon_key(); if (!k.empty() && k != s_cal_weapon) { cal_end(false, "the weapon in your hand changed"); return; } }
        const int step = cal_scrub_step(), push = cal_clip_push();
        if (step != 0 || push != 0) {
            const int was = s_cal_grip_pose;
            // Up / down: your own hand, the built-in grip, this weapon's animations, then the others'. Left / right: the clip.
            // A nudge belongs to its animation: another one starts from none.
            if (push != 0) { s_cal_grip_pose = cal_cycle_clip(s_cal_grip_pose, palettearm::PoseKind::Grip, true, true, push); for (float& v : s_cal_goff) v = 0.0f; }
            else for (int k = 0; k < (step < 0 ? -step : step); ++k) s_cal_grip_pose = palettearm::pose_step_in_clip(s_cal_grip_pose, step < 0 ? -1 : 1);
            if (s_cal_grip_pose != was) {
                s_cal_moved = true;
                if (g_cfg.reload_vr_log) {
                    char pname[48] = {0};
                    palettearm::pose_name(s_cal_grip_pose, pname, (int)sizeof(pname));
                    API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL grip pose: %s", s_cal_grip_pose == -2 ? "your own hand" : s_cal_grip_pose < 0 ? "built-in" : pname);
                }
                cal_panel_soon();
            }
        }
        // THE NUDGE (user 2026-11-13: "animation scrubbing + an optional positional offset to it"): hold the grip and the
        // drawn hand moves with your own hand on the gun, from where the animation puts it; let go and it stays there.
        // Nothing freezes. Measured in the gun's frame (the drive's note), so moving both hands together changes nothing.
        if (s_cal_grip_pose != -2) {
            const bool g = cal_off_grip();
            const bool have = s_cal_gnote_seq.load(std::memory_order_acquire) != s_cal_gnote_armed;
            float np[3];
            for (int i = 0; i < 3; ++i) np[i] = s_cal_gnote[i].load(std::memory_order_relaxed);
            if (g && !s_cal_g3_prev && have) {
                s_cal_g3_moving = true;
                for (int i = 0; i < 3; ++i) { s_cal_goff_base[i] = s_cal_goff[i]; s_cal_gn_base[i] = np[i]; }
                cal_panel_soon();
            }
            if (!g && s_cal_g3_moving) {
                s_cal_g3_moving = false;
                if (g_cfg.reload_vr_log)
                    API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL grip nudged to (%.2f %.2f %.2f) cm, marker frame",
                                         s_cal_goff[0] * 304.8f, s_cal_goff[1] * 304.8f, s_cal_goff[2] * 304.8f);
                cal_panel_soon();
            }
            if (s_cal_g3_moving) {
                for (int i = 0; i < 3; ++i) s_cal_goff[i] = s_cal_goff_base[i] + (np[i] - s_cal_gn_base[i]);
                s_cal_moved = true;
                cal_panel_soon();
            }
            s_cal_g3_prev = g;
        }
        if (tpress) cal_save_grip();
    } else if (s_cal_mode == 6) {
        { const std::string k = weapon_key(); if (!k.empty() && k != s_cal_weapon) { cal_end(false, "the weapon in your hand changed"); return; } }
        if (gpress && s_cal_last_ok) {
            s_cal_frozen = true; s_cal_fz_pos = s_cal_last_pos; s_cal_fz_q = s_cal_last_q;
            s_cal_item_pend_ok = false;
            cal_panel_now();
        } else if (grel && s_cal_frozen) {
            s_cal_frozen = false;
            if (s_cal_item_pend_ok) { for (int i = 0; i < 3; ++i) s_cal_item_off[i] = s_cal_item_pend[i]; s_cal_moved = true; }
            if (g_cfg.reload_vr_log)
                API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL magazine in the hand moved to (%.2f %.2f %.2f) cm from the hold",
                                     s_cal_item_off[0], s_cal_item_off[1], s_cal_item_off[2]);
            cal_panel_now();
        }
        if (tpress && !s_cal_frozen) cal_save_item_offset();
    } else if (s_cal_mode == 5) {
        const int step = cal_scrub_step(), push = cal_clip_push();
        if (step != 0 || push != 0) {
            const int was = s_cal_cap_pose;
            if (push != 0) s_cal_cap_pose = cal_cycle_any_clip(s_cal_cap_pose, push);
            else for (int k = 0; k < (step < 0 ? -step : step); ++k) s_cal_cap_pose = palettearm::pose_step_in_clip(s_cal_cap_pose, step < 0 ? -1 : 1);
            if (s_cal_cap_pose != was) {
                if (g_cfg.reload_vr_log) {
                    char pname[48] = {0};
                    palettearm::pose_name(s_cal_cap_pose, pname, (int)sizeof(pname));
                    API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL capture frame: %s", pname);
                }
                cal_panel_soon();
            }
        }
        if (tpress) {
            char name[48] = {0}, why[200] = {0};
            if (palettearm_hand_pose_capture(s_cal_cap_pose, name, (int)sizeof(name), why, (int)sizeof(why))) {
                s_cal_cap_saved = name;
                cal_end(true, "trigger");
                return;
            }
            API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL capture not saved: %s", why);
            cal_panel(std::string("# Could not save\n*") + why + ". Still capturing.*\n", false);
        }
    }
    else if (s_cal_mode >= 7) cal_tick_ma(tpress);
    if (s_cal_mode != 0 && s_cal_panel_owed && now_ticks() - s_cal_panel_at >= ms_to_ticks(150)) cal_panel_now();
}

bool cal_frozen_now() { return s_cal_frozen; }

// The hand's offset on the controller while it holds this weapon's magazine or shell: the calibration's own while it
// runs, else the weapon's handOffset. Palette units and axes: position, then forward, left, up. False = none (the
// hand where the controller puts it, as for an empty hand).
bool hand_offset_now(const rw::Weapon& w, float out[12]) {
    if (s_cal_mode == 1) {
        if (!s_cal_have_hoff) return false;
        for (int i = 0; i < 12; ++i) out[i] = s_cal_hoff[i];
        return true;
    }
    if (!w.have_hand_off) return false;
    out[0] = w.hand_off[0] / 304.8f; out[1] = w.hand_off[1] / 304.8f; out[2] = w.hand_off[2] / 304.8f;
    quat_to_basis(w.hand_off + 3, out + 3);
    return true;
}

}  // namespace

// ---- WHAT THE REST OF THE PLUGIN ASKS (ReloadEngine.hpp)

// The carried belt magazine rides the hand rigidly (the relation taken on its first carried tick), and the spot
// and turn being placed are read back off it in the belt's own terms: the body-frame point is the inverse of
// Holster's room = anchor + R(yaw) * belt, the turn is relative to the plain hang.
bool reload_engine_cal_belt_carry(const Vec3& hand_w, const Quat& hand_q, const Vec3& belt_w, const Quat& belt_q,
                                  const Quat& plain_q, const Vec3& anchor, float yaw_cos, float yaw_sin,
                                  const Vec3& hpos, Vec3* out_w, Quat* out_q) {
    if (s_cal_mode != 2 || !s_cal_belt_held || out_w == nullptr || out_q == nullptr) return false;
    if (!s_cal_carry_rel) {
        const Quat hi = quat_conj(hand_q);
        s_cal_rel_q = quat_mul(hi, belt_q);
        s_cal_rel_p = quat_rotate(hi, Vec3{belt_w.x - hand_w.x, belt_w.y - hand_w.y, belt_w.z - hand_w.z});
        s_cal_carry_rel = true;
    }
    Quat q = quat_mul(hand_q, s_cal_rel_q);
    const float n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (!(n > 1e-6f)) return false;
    q = Quat{q.x / n, q.y / n, q.z / n, q.w / n};
    const Vec3 o = quat_rotate(hand_q, s_cal_rel_p);
    const Vec3 w{hand_w.x + o.x, hand_w.y + o.y, hand_w.z + o.z};
    const Vec3 room = holster_world_to_room(w, hpos);
    const float dx = room.x - anchor.x, dy = room.y - anchor.y, dz = room.z - anchor.z;
    s_cal_belt = Vec3{yaw_cos * dx - yaw_sin * dz, dy, yaw_sin * dx + yaw_cos * dz};
    Quat r = quat_mul(quat_conj(plain_q), q);
    if (r.w < 0.0f) r = Quat{-r.x, -r.y, -r.z, -r.w};
    s_cal_belt_q = r;
    *out_w = w; *out_q = q;
    return true;
}

// ---- MANUAL RELOAD PER WEAPON, FROM THE MENU (user 2026-11-13). The player has no idea what a custom weapon is called, so
// the menu makes its entry: named after the weapon in hand, matched by its own key, a copy of "default", switched OFF
// until they switch it on -- a weapon half set up can never trap them in a reload it cannot finish.
void rw_menu_weapon(int what) {   // 0 create, 1 switch on, 2 switch off
    const std::string key = weapon_key();
    if (key.empty()) { cal_panel("# Hold a weapon first\n*Its manual reload is set for the weapon in your hand.*\n", true); return; }
    rw::Table t = s_rw_table;
    bool made = false;
    rw::Weapon& e = rw::entry_for_weapon(t, key, weapon_stem_lc_for(key), &made);
    if (what == 0 && !made) {
        cal_panel("# " + cal_weapon_name(key) + " already has an entry\n## '" + e.name + "' in halo_vr_reloads.json\n", true);
        return;
    }
    if (what == 1) e.enabled = true;
    if (what == 2) e.enabled = false;
    const std::string name = e.name; const bool on = e.enabled;
    if (!rw_write(t, what == 0 ? "entry created" : "switched")) return;
    API::get()->log_info("[Halo-CampE-UEVR] RELOAD weapons: %s -> entry '%s' %s, manual reload %s", key.c_str(), name.c_str(),
                         made ? "created" : "kept", on ? "ON" : "OFF");
    cal_panel(std::string(made ? "# Reload entry created\n" : "# Manual reload ") + (made ? "" : (on ? "on\n" : "off\n")) +
              "## " + cal_weapon_name(key) + " ('" + name + "')\n" +
              (on ? "*Its reload is yours now. Set it up with the calibrations; its entry is in halo_vr_reloads.json.*\n"
                  : "*It reloads the game's own way until you switch it on. Set it up first with the calibrations; its entry is in "
                    "halo_vr_reloads.json.*\n"), true);
}
// A magazine-by-animation field of the weapon in hand cleared (the menu's X beside its calibration).
void rw_menu_clear(const std::string& field) {
    const std::string key = weapon_key();
    if (key.empty()) { cal_panel("# Hold a weapon first\n", true); return; }
    rw::Table t = s_rw_table;
    rw::Weapon& e = rw::entry_for_weapon(t, key, weapon_stem_lc_for(key));
    rw::MagAnim& m = e.mag;
    const char* label = nullptr;
    if (field == "eject") { m.eject = rw::AnimRange{}; label = "Eject animation"; }
    else if (field == "unlock") { m.unlock = rw::AnimRange{}; label = "Unlock animation"; }
    else if (field == "insert") { m.insert = rw::AnimRange{}; label = "Insert animation (empty gun)"; }
    else if (field == "insertfull") { m.insert_full = rw::AnimRange{}; label = "Insert animation (full gun)"; }
    else if (field == "ammoshow") { m.ammo_show_at = -1.0f; label = "Ammunition parts' return"; }
    else if (field == "pullout") { m.pull_out = rw::AnimRange{}; label = "Pull-out animation (empty gun)"; }
    else if (field == "pulloutfull") { m.pull_out_full = rw::AnimRange{}; label = "Pull-out animation (full gun)"; }
    else if (field == "pushin") { m.push_in = rw::AnimRange{}; label = "Push-in animation (empty gun)"; }
    else if (field == "pushinfull") { m.push_in_full = rw::AnimRange{}; label = "Push-in animation (full gun)"; }
    else if (field == "chargeanim") { e.rack.anim = rw::AnimRange{}; label = "Charge handle animation"; }
    else if (field == "coverclose") { e.rack.cover_close = rw::AnimRange{}; label = "Cover close animation"; }
    else if (field == "pullend") { m.have_pull = false; for (float& v : m.pull) v = 0.0f; label = "Magazine pull-out end"; }
    else if (field == "sound") { m.unlock_sound.clear(); label = "Magazine unlock sound"; }
    else if (field == "grabsound") { e.grab_sound.clear(); label = "Magazine grab sound"; }
    else if (field == "insertsound") { e.insert_sound.clear(); label = "Magazine insert sound"; }
    else if (field == "pullhint") { e.prompt[0] = rw::PromptAdj{}; label = "PULL hint (this weapon)"; }
    else if (field == "maghint") { e.prompt[1] = rw::PromptAdj{}; label = "MAG hint (this weapon)"; }
    else if (field == "shellhint") { e.prompt[2] = rw::PromptAdj{}; label = "SHELL hint (this weapon)"; }
    else if (field == "inserthint") { e.prompt[3] = rw::PromptAdj{}; label = "INSERT hint (this weapon)"; }
    else if (field == "chambercal") {
        const rw::Table def = rw::default_table();
        const rw::Weapon* bw = nullptr;
        for (const rw::Weapon& w : def.weapons) if (w.name == e.name) bw = &w;
        const rw::Rack& br = bw != nullptr ? bw->rack : def.fallback.rack;
        e.rack.have_chamber_round = br.have_chamber_round; e.rack.chamber_scale = br.chamber_scale;
        for (int i = 0; i < 3; ++i) { e.rack.chamber_at[i] = br.chamber_at[i]; e.rack.chamber_rot[i] = br.chamber_rot[i]; }
        label = "Chambered round";
    }
    else if (field == "ejectcal") { e.rack.have_eject = false; label = "Round eject"; }
    else if (field == "covergrabsound") { e.rack.cover_grab_sound.clear(); label = "Cover grab sound"; }
    else if (field == "coveropensound") { e.rack.cover_open_sound.clear(); label = "Cover open sound"; }
    else if (field == "coverclosesound") { e.rack.cover_close_sound.clear(); label = "Cover close sound"; }
    if (label == nullptr) return;
    if (!rw_write(t, "cleared")) return;
    if (s_ma != Ma::None) ma_reset("its magazine was changed from the menu");
    API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL %s cleared for '%s'", label, e.name.c_str());
    cal_panel(std::string("# ") + label + " cleared\n## " + cal_weapon_name(key) + "\n", true);
}

bool reload_engine_menu_command(const std::string& line) {
    if (line == "reloadweapon:create") { rw_menu_weapon(0); return true; }
    if (line == "reloadweapon:on") { rw_menu_weapon(1); return true; }
    if (line == "reloadweapon:off") { rw_menu_weapon(2); return true; }
    if (line == "reloadcal:hold") { if (s_cal_mode != 1) cal_arm(1); return true; }
    if (line == "reloadcal:belt" || line == "reloadcal:beltw") {
        const bool wpn = line == "reloadcal:beltw";
        if (s_cal_mode == 2 && s_cal_belt_wpn == wpn) return true;
        if (s_cal_mode != 0) cal_end(false, "another calibration armed");
        s_cal_belt_wpn = wpn;
        cal_arm(2);
        return true;
    }
    if (line == "reloadcal:clear:beltw") {
        const std::string key = weapon_key();
        if (key.empty()) { cal_panel("# Hold a weapon first\n", true); return true; }
        const std::string name = cal_weapon_name(key);
        float v[7];
        if (mag_off_w_entry(key, v) == 0) { cal_panel("# Nothing to reset\n*This weapon's spare hangs at the global belt spot already.*\n", true); return true; }
        if (belt_w_write(belt_w_without(name, false))) cal_panel("# Belt spot reset\n## " + name + "\n*Back to the global belt spot.*\n", true);
        else cal_panel("# Could not save\n*halo_vr_user.cfg could not be written.*\n", true);
        return true;
    }
    if (line == "reloadcal:grip") { if (s_cal_mode != 3) cal_arm(3); return true; }
    if (line == "reloadcal:capture") { if (s_cal_mode != 5) cal_arm(5); return true; }
    if (line == "reloadcal:item") { if (s_cal_mode != 6) cal_arm(6); return true; }
    if (line == "reloadcal:clearitem") { cal_clear_item_offset(); return true; }
    if (line.rfind("reloadcal:anim:", 0) == 0) { const int w = atoi(line.c_str() + 15); if (!(s_cal_mode == 7 && s_cal_rng == w)) { if (s_cal_mode != 0) cal_end(false, "another calibration armed"); cal_arm_ma(7, w); } return true; }
    if (line == "reloadcal:pullend") { if (s_cal_mode != 8) { if (s_cal_mode != 0) cal_end(false, "another calibration armed"); cal_arm_ma(8, 0); } return true; }
    if (line == "reloadcal:clear:gripzone") {
        // Only the player's own line goes: a weapon with a shipped handle (halo_vr.cfg) goes back to that, others to the barrel.
        if (grip_offset_clear_current()) cal_panel("# Support grip zone reset\n*Back to the built-in handle, if it has one, and the global zone.*\n", true);
        else cal_panel("# Nothing to reset\n*You have not calibrated this weapon's support grip zone.*\n", true);
        return true;
    }
    if (line == "reloadcal:clear:lockback") {
        const std::string key = weapon_key();
        if (key.empty()) { cal_panel("# Hold a weapon first\n", true); return true; }
        rw::Table t = s_rw_table;
        rw::Weapon& e = rw::entry_for_weapon(t, key, weapon_stem_lc_for(key));
        e.rack.lock_back = -1.0f;
        if (rw_write(t, "locked-back position cleared")) cal_panel("# Locked-back position off\n## " + cal_weapon_name(key) + "\n*Its charge handle no longer stays back when empty.*\n", true);
        return true;
    }
    if (line == "reloadcal:clear:stowzone") {
        const Config d{};
        char pl[96], sl[64];
        sprintf_s(pl, sizeof(pl), "reloadstowpos=%.3f,%.3f,%.3f", d.reload_stow_pos[0], d.reload_stow_pos[1], d.reload_stow_pos[2]);
        sprintf_s(sl, sizeof(sl), "reloadstowsize=%.3f,%.3f", d.reload_stow_size[0], d.reload_stow_size[1]);
        if (user_cfg_set_line("reloadstowpos", pl) && user_cfg_set_line("reloadstowsize", sl)) {
            for (int i = 0; i < 3; ++i) g_cfg.reload_stow_pos[i] = d.reload_stow_pos[i];
            for (int i = 0; i < 2; ++i) g_cfg.reload_stow_size[i] = d.reload_stow_size[i];
            cal_panel("# Stow zone reset\n*Back to the built-in place at your chest.*\n", true);
        } else cal_panel("# Could not save\n*halo_vr_user.cfg could not be written.*\n", true);
        return true;
    }
    // THE TWO MAGAZINE SWITCHES (user 2026-11-24): whether the hand may take it while it is in the gun, and whether it
    // comes out only on the reload button. Together: grip it, the button releases it. The first alone: pull it straight out.
    if (line == "reloadweapon:magwell:on" || line == "reloadweapon:magwell:off" ||
        line == "reloadweapon:magbutton:on" || line == "reloadweapon:magbutton:off") {
        const std::string key = weapon_key();
        if (key.empty()) { cal_panel("# Hold a weapon first\n", true); return true; }
        const bool on = line.back() == 'n';
        const bool well = line.find(":magwell:") != std::string::npos;
        rw::Table t = s_rw_table;
        rw::Weapon& e = rw::entry_for_weapon(t, key, weapon_stem_lc_for(key));
        if (well) e.mag.grip_in_well = on; else e.mag.pull_needs_release = on;
        const bool w2 = e.mag.grip_in_well, b2 = e.mag.pull_needs_release;
        if (rw_write(t, well ? "grip in the well" : "needs the button")) {
            API::get()->log_info("[Halo-CampE-UEVR] RELOAD weapons: %s -> magazine.gripInWell %s, pullNeedsRelease %s", key.c_str(), w2 ? "on" : "off", b2 ? "on" : "off");
            const char* how = w2 && b2 ? "*Grip the magazine in its grab zone to hold it; the reload button releases it.*\n"
                            : w2       ? "*Grab the magazine in its grab zone and pull it straight out; no button needed.*\n"
                            : b2       ? "*The magazine is not taken from the gun by hand. Two-handed, the reload button hands it to you.*\n"
                                       : "*The magazine is not taken from the gun by hand; the reload button drops it.*\n";
            cal_panel("# Magazine in the gun\n## " + cal_weapon_name(key) + "\n" + how, true);
        }
        return true;
    }
    // THE CHARGE HANDLE AS THE MOD'S STATE HAS IT (chargeHandle.absolute, user 2026-11-28): the menu's tick box.
    if (line == "reloadweapon:absolute:on" || line == "reloadweapon:absolute:off") {
        const std::string key = weapon_key();
        if (key.empty()) { cal_panel("# Hold a weapon first\n", true); return true; }
        const bool on = line.back() == 'n';
        rw::Table t = s_rw_table;
        rw::Weapon& e = rw::entry_for_weapon(t, key, weapon_stem_lc_for(key));
        e.rack.absolute = on;
        const bool lb = e.rack.lock_back > 0.0f;
        if (rw_write(t, "charge handle absolute")) {
            API::get()->log_info("[Halo-CampE-UEVR] RELOAD weapons: %s -> chargeHandle.absolute %s", key.c_str(), on ? "on" : "off");
            cal_panel("# Charge handle\n## " + cal_weapon_name(key) + "\n" +
                      (on ? (lb ? std::string("*Shows only your hand's pull and the locked-back position; the game's animation no longer moves it.*\n")
                                : std::string("*Shows only your hand's pull; the game's animation no longer moves it.*\n"
                                              "*No locked-back position is set, so an empty gun shows it forward: calibrate one above.*\n"))
                          : std::string("*Moves with the game's animation again, with your pull and the locked-back position added.*\n")), true);
        }
        return true;
    }
    if (line == "reloadcal:clear:receiver") {
        const std::string key = weapon_key();
        if (key.empty()) { cal_panel("# Hold a weapon first\n", true); return true; }
        rw::Table t = s_rw_table;
        rw::Weapon& e = rw::entry_for_weapon(t, key, weapon_stem_lc_for(key));
        e.seat_radius = -1.0f;
        if (rw_write(t, "receiver reset")) cal_panel("# Receiver zone reset\n## " + cal_weapon_name(key) + "\n*Back to the global reach (reloadseat).*\n", true);
        return true;
    }
    if (line == "reloadcal:hint:0" || line == "reloadcal:hint:1" || line == "reloadcal:hint:2" || line == "reloadcal:hint:3") {
        const int k = line.back() - '0';
        if (s_cal_mode != 0) cal_end(false, "another calibration armed");
        cal_arm_hint(k);
        return true;
    }
    if (line == "reloadcal:chamber") {
        if (s_cal_mode != 13) { if (s_cal_mode != 0) cal_end(false, "another calibration armed"); cal_arm_chamber(); }
        return true;
    }
    if (line == "reloadcal:eject") {
        if (s_cal_mode != 11) { if (s_cal_mode != 0) cal_end(false, "another calibration armed"); cal_arm_eject(); }
        return true;
    }
    if (line == "reloadcal:zone:0" || line == "reloadcal:zone:1" || line == "reloadcal:zone:2" || line == "reloadcal:zone:3" || line == "reloadcal:zone:4" || line == "reloadcal:zone:5") {
        const int t = line.back() - '0';
        if (!(s_cal_mode == 10 && s_cz_tgt == t)) { if (s_cal_mode != 0) cal_end(false, "another calibration armed"); s_cz_tgt_name = t; cal_arm_zone(t); }
        return true;
    }
    if (line == "reloadcal:clear:handlezone" || line == "reloadcal:clear:magzone") {
        const std::string key = weapon_key();
        if (key.empty()) { cal_panel("# Hold a weapon first\n", true); return true; }
        const bool rack = line.find("handlezone") != std::string::npos;
        rw::Table t = s_rw_table;
        rw::Weapon& e = rw::entry_for_weapon(t, key, weapon_stem_lc_for(key));
        const rw::Table def = rw::default_table();
        const rw::Weapon& d = rw::match_weapon(def, key, weapon_stem_lc_for(key));   // back to the built-in entry's zone
        if (rack) { e.rack.zone_back = d.rack.zone_back; e.rack.zone_up = d.rack.zone_up; e.rack.zone_right = d.rack.zone_right; e.rack.zone_radius = d.rack.zone_radius; }
        else { for (int i = 0; i < 3; ++i) e.mag.grab_off[i] = d.mag.grab_off[i]; e.mag.grab_radius = d.mag.grab_radius; }
        if (rw_write(t, "zone reset")) cal_panel(std::string(rack ? "# Charge handle grab zone reset\n" : "# Magazine grab zone reset\n") + "## " + cal_weapon_name(key) + "\n", true);
        return true;
    }
    // The magazine-by-animation fields (after the zone resets above, which this used to swallow: a "reloadcal:clear:handlezone"
    // reached rw_menu_clear, which has no such field, and the menu's X beside the zone calibrations did nothing).
    if (line.rfind("reloadcal:clear:", 0) == 0) { rw_menu_clear(line.substr(16)); return true; }
    if (line == "reloadcal:sound" || (line.size() == 17 && line.rfind("reloadcal:sound:", 0) == 0 && line[16] >= '1' && line[16] <= '5')) {
        const int t = line.size() == 17 ? line[16] - '0' : 0;
        if (!(s_cal_mode == 9 && s_cal_snd_tgt == t)) { if (s_cal_mode != 0) cal_end(false, "another calibration armed"); cal_arm_ma(9, t); }
        return true;
    }
    if (line == "reloadcal:off")  { if (s_cal_mode != 0) cal_end(false, "cancelled from the menu"); return true; }
    return false;
}

// The calibration armed, and the weapon in hand: reloadwpn 0 = none in hand, 1 = no entry of its own, 2 = its entry is
// switched off, 3 = on; its entry's name last on the line (the menu reads to the end of it).
std::string reload_engine_menu_status_line() {
    std::string s = "reloadcal=" + std::to_string(s_cal_mode) + " reloadcaltgt=" + std::to_string(s_cal_mode == 7 ? s_cal_rng : s_cal_mode == 10 ? s_cz_tgt : s_cal_mode == 12 ? s_hc_kind_shown() : s_cal_mode == 9 ? s_cal_snd_tgt : s_cal_mode == 2 ? (s_cal_belt_wpn ? 1 : 0) : 0);
    const std::string key = weapon_key();
    const rw::Weapon& e = rw_held_entry();
    const int st = key.empty() ? 0 : (&e == &s_rw_table.fallback ? 1 : (e.enabled ? 3 : 2));
    s += " reloadwpn=" + std::to_string(st);
    // Whether the engine (and so the support grip zone's live calibration) runs at all: without it the menu offers the
    // freeze-and-click grip calibration instead, which needs no manual reload.
    s += std::string(" reloadengine=") + (reload_manual_available() ? "1" : "0");
    // What the weapon in hand has, so the menu offers only what applies to it: a cover (the rocket launcher), and a
    // magazine the hand takes out of the gun -- pulled along an animation (the Fuel Rod's rods, the Spike Rifle's) or
    // lifted off once unlocked (the rockets, which have no pull-out animation): either way the magazine grab zone decides.
    if (st != 0) s += std::string(" reloadcover=") + (e.rack.cover_close.set() ? "1" : "0") + " reloadchamber=" + (e.rack.have_chamber_round ? "1" : "0") + " reloadmaggrip=" + (e.mag.grip_in_well ? "1" : "0") + " reloadmagbutton=" + (e.mag.pull_needs_release ? "1" : "0") + " reloadpullmag=" +
                         (e.mag.pull_any() || e.mag.eject_button == rw::EjectButton::Unlock ? "1" : "0");
    // The charge handle tick box: offered only where it does something (a sliding part the hand works, not one the
    // game's animation racks, held still, or hinged).
    if (st != 0) s += std::string(" reloadabsok=") + (!e.rack.parts.empty() && !e.rack.anim.set() && !e.rack.hold_still && !e.rack.hinge ? "1" : "0") +
                      " reloadabsolute=" + (e.rack.absolute ? "1" : "0");
    if (st != 0) s += " reloadwpnname=" + (st == 1 ? cal_weapon_name(key) : e.name);
    return s;
}

int  reload_engine_cal_mode() { return s_cal_mode_pub.load(std::memory_order_relaxed); }

void reload_engine_cal_grip_note(const float note[12]) {
    if (s_cal_mode_pub.load(std::memory_order_relaxed) != 3) return;
    for (int i = 0; i < 12; ++i) if (!std::isfinite(note[i])) return;
    for (int i = 0; i < 12; ++i) s_cal_gnote[i].store(note[i], std::memory_order_relaxed);
    s_cal_gnote_seq.fetch_add(1, std::memory_order_release);
}

void reload_engine_cal_hand_offset_note(const float note[12]) {
    if (s_cal_mode_pub.load(std::memory_order_relaxed) != 1) return;
    for (int i = 0; i < 12; ++i) if (!std::isfinite(note[i])) return;
    for (int i = 0; i < 12; ++i) s_cal_note[i].store(note[i], std::memory_order_relaxed);
    s_cal_note_seq.fetch_add(1, std::memory_order_release);
}



bool reload_engine_off_grip_owned() { return s_cal_mode != 0; }

// THE SUPPORT GRIP'S ZONE, DRAWN (Show grab zones, and while its calibration runs): a see-through tube down the barrel where
// the two-handed hold latches -- from the zone's near end to its far end, its radius, centred on the weapon's handle offset
// -- green while the support hand is in it. Placed in the frame the zone test measures in (Plugin's zone measurement:
// the aim grip, the rig's axes), so what is drawn is what latches. Ticked and re-anchored like the other zones, so it can
// trail a fast-moving gun by up to a game tick.
namespace {   // with the declaration in ReloadEngine.cpp
void grip_zone_tube_tick() {
    static ZoneSphere s_tube;
    const bool cal = s_cal_mode == 10 && s_cz_tgt == 2;
    const TwoHandZoneMeas& zm = two_hand_zone_measurement();
    // Measured whether or not it is drawn, so the dev log below says why a grab was refused with the markers off too.
    if (!zm.viz_valid || !s_snap.poses_ok || !g_cfg.two_hand) { zone_sphere_hide(s_tube); return; }
    const bool drawn = g_cfg.slide_marker || g_cfg.grip_zone_marker || cal;
#if !HALO_VR_DEV
    if (!drawn) { zone_sphere_hide(s_tube); return; }   // no log in a player build: nothing more to work out
#endif
    float centre = 0.0f, offy = 0.0f, offz = 0.0f, r = 0.0f, len = 0.0f;
    if (cal) { centre = s_cz[0]; offy = s_cz[1]; offz = s_cz[2]; r = s_cz[3]; len = s_cz[4]; }
    else {
        float mn = 0.0f, mx = 0.0f;
        two_hand_zone_bounds(&mn, &mx, &r);
        centre = 0.5f * (mn + mx); len = mx - mn;
        if (zm.grip_off_valid) { offy = zm.grip_off_gun.y; offz = zm.grip_off_gun.z; }
    }
    if (!(len > 0.0f) || !(r > 0.0f)) { zone_sphere_hide(s_tube); return; }
    const float cmpm = g_cfg.rig_scale > 1.0f ? g_cfg.rig_scale : 100.0f;
    const float cx = centre * cmpm;
    const Vec3 room{zm.aim_vr.x + zm.axx.x * cx + zm.axy.x * offy + zm.axz.x * offz,
                    zm.aim_vr.y + zm.axx.y * cx + zm.axy.y * offy + zm.axz.y * offz,
                    zm.aim_vr.z + zm.axx.z * cx + zm.axy.z * offy + zm.axz.z * offz};
    bool hot = false;
    if (zm.valid) {
        const float along = zm.hand_gun.x / cmpm;
        const float dy = zm.hand_gun.y - offy, dz = zm.hand_gun.z - offz;
        hot = along > centre - 0.5f * len && along < centre + 0.5f * len && std::sqrt(dy * dy + dz * dz) / cmpm < r;
    }
    // AMBER: the hand is in the zone but a grip would NOT latch, because the reload has the support hand -- the same two
    // refusals features_two_hand_support_blocked() gives the latch (palettearm/TwoHand.cpp). Not while calibrating: the
    // calibration owns the hand by definition, which would paint the tube amber the whole time.
    const bool by_handle = g_slide_zone_hot.load(std::memory_order_relaxed) && reload_engine_rack_has_work();
    const bool by_reload = reload_engine_support_hand_busy();
    const TwoHandReach& reach = two_hand_reach();
    const bool held = reach.valid && reach.latched;
    const bool blocked = hot && !cal && !held && (by_handle || by_reload);
    const int state = blocked ? 2 : hot ? 1 : 0;
#if HALO_VR_DEV
    // WHY it refused, once per change: the handle's zone (and which), the magazine in the hand, or the animated reload
    // still holding the support hand.
    static int s_said = 0;   // starts "not blocked": the first tick says nothing
    const int said = blocked ? (1 | (by_handle ? 2 : 0) | (s_reload == ReloadState::MagHeld ? 4 : 0) | (ma_two_hand_blocked() ? 8 : 0)) : 0;
    if (said != s_said) {
        s_said = said;
        if (blocked) {
            API::get()->log_info("[Halo-CampE-UEVR] TWOHAND BLOCKED in the support grip zone: handle zone hot+work=%d magHeld=%d "
                                 "animReloadHolds=%d (ma=%d posed=%d slideHeld=%d)", by_handle ? 1 : 0,
                                 s_reload == ReloadState::MagHeld ? 1 : 0, ma_two_hand_blocked() ? 1 : 0, (int)s_ma,
                                 s_ma_posed ? 1 : 0, s_sl_held ? 1 : 0);
        } else {
            API::get()->log_info("[Halo-CampE-UEVR] TWOHAND support grip zone no longer blocked");
        }
    }
#endif
    if (!drawn) { zone_sphere_hide(s_tube); return; }
    // The cylinder's axis (its local Z) onto the gun's X: a quarter turn about Y, then the gun's world rotation.
    const Quat qy{0.0f, 0.70710678f, 0.0f, 0.70710678f};
    zone_tube_show(s_tube, room, reload_hand_world(room, s_snap.head), quat_mul(zm.q_gun, qy),
                   2.0f * r * cmpm / 100.0f, len * cmpm / 100.0f, state, "TWOHAND support grip zone tube");
}
// THE BELT MAGAZINE'S GRAB ZONE, drawn (user 2026-11-16): a sphere its reach across, red, green while the fetch hand is in
// it -- with "Show grab zones" while the belt spare can be taken, and always while the belt is being calibrated (its
// reach is sized on the stick there). Placed from Holster's own measurement of the tick, so it is the zone the grab tests.
void belt_zone_tick() {
    static ZoneSphere s_belt;
    const bool fresh = s_belt_seen && (s_engine_tick - s_belt_tick) <= 2u;
    if (!fresh || !(g_cfg.slide_marker || s_cal_mode == 2) || !s_snap.poses_ok) { zone_sphere_hide(s_belt); return; }
    const float r = mag_belt_radius();
    zone_sphere_show(s_belt, s_belt_room, reload_hand_world(s_belt_room, s_snap.head), 2.0f * r * uevr_world_scale(),
                     s_belt_d <= r, "RELOAD belt magazine zone");
}
// THE STOW ZONE, drawn (user 2026-11-24): around the belt magazine, the reach inside which a spent magazine with rounds is put
// away when let go -- with "Show grab zones" while one is in the hand, and always while it is being sized. Green while the
// hand is inside.
// The stow cylinder now (right, up, back, radius, height; body frame, metres): the one being placed while calibrated.
void stow_zone_now(float z[5]) {
    if (s_cal_mode == 10 && s_cz_tgt == 4) { z[0] = s_cz[1]; z[1] = s_cz[2]; z[2] = -s_cz[0]; z[3] = s_cz[3]; z[4] = s_cz[4]; return; }
    for (int i = 0; i < 3; ++i) z[i] = g_cfg.reload_stow_pos[i];
    z[3] = g_cfg.reload_stow_size[0]; z[4] = g_cfg.reload_stow_size[1];
}
// The fetch hand inside it, by Holster's measurement of this tick (fresh: there is one).
bool stow_hand_in(bool* fresh) {
    *fresh = s_stow_seen && (s_engine_tick - s_stow_tick) <= 2u;
    if (!*fresh) return false;
    float z[5]; stow_zone_now(z);
    const float dx = s_stow_hand.x - z[0], dz = s_stow_hand.z - z[2];
    return dx * dx + dz * dz <= z[3] * z[3] && std::fabs(s_stow_hand.y - z[1]) <= 0.5f * z[4];
}
void stow_zone_tick() {
    static ZoneSphere s_stow;
    const bool cal = s_cal_mode == 10 && s_cz_tgt == 4;
    const bool shown = cal || (g_cfg.slide_marker && g_cfg.reload_stow && s_reload == ReloadState::MagHeld && s_ma_spent);
    bool fresh = false;
    const bool hot = stow_hand_in(&fresh);
    if (!shown || !fresh || !s_snap.poses_ok) { zone_sphere_hide(s_stow); return; }
    float z[5]; stow_zone_now(z);
    // Body frame to the room: room = anchor + R(yaw) * body, as the belt magazine (reload_engine_mag_zone_measured).
    const Vec3 room{s_stow_anchor.x + z[0] * s_stow_yc + z[2] * s_stow_ys, s_stow_anchor.y + z[1],
                    s_stow_anchor.z + (-z[0] * s_stow_ys + z[2] * s_stow_yc)};
    const float ws = uevr_world_scale();
    zone_tube_show(s_stow, room, reload_hand_world(room, s_snap.head), Quat{0.0f, 0.0f, 0.0f, 1.0f}, 2.0f * z[3] * ws, z[4] * ws,
                   hot ? 1 : 0, "RELOAD magazine stow zone");
}
// THE RECEIVER'S ZONE, drawn (user 2026-11-16): at the port or well, the reach a held magazine or shell must come within
// to go in -- with "Show grab zones" while one is in the hand, and always while it is being sized (Calibrate receiver
// zone). Green while the held one is inside. The seat tests compare world metres with it, so it is drawn in them too.
void receiver_zone_tick() {
    static ZoneSphere s_rcv;
    const bool cal = s_cal_mode == 10 && s_cz_tgt == 3;
    const bool shown = cal || (g_cfg.slide_marker && s_reload == ReloadState::MagHeld);
    Vec3 p{};
    if (!shown || !s_snap.poses_ok || !receiver_world(&p)) { zone_sphere_hide(s_rcv); return; }
    const float r = cal ? s_cz[3] : seat_reach(rw_held());
    bool hot = false;
    if (s_held_draw_ok && (s_engine_tick - s_held_draw_tick) <= 2u) {
        const float dx = s_held_draw.x - p.x, dy = s_held_draw.y - p.y, dz = s_held_draw.z - p.z;
        hot = std::sqrt(dx * dx + dy * dy + dz * dz) / 100.0f <= r;
    }
    zone_sphere_show(s_rcv, reload_world_room(p, s_snap.head), p, 2.0f * r, hot, "RELOAD receiver zone");
}
}   // namespace

// Computed on the game thread (its state is the game thread's) and PUBLISHED once a tick: the reader is the arm build,
// which runs on another thread and must not read these plain globals.
std::atomic<bool> s_owns_hands_pub{false};
bool reload_engine_owns_hands_now() {
    if (s_cal_mode != 0) return true;
    if (!reload_manual_available() && !reload_rack_available()) return false;
    const long long nowt = std::chrono::steady_clock::now().time_since_epoch().count();
    return s_reload != ReloadState::Idle || s_ma != Ma::None || s_ma_posed || s_sl_held ||
           g_reload_pose_hold_until.load(std::memory_order_relaxed) > nowt;
}
// THE OFF HAND IS HOLDING SOMETHING right now: the cover, the charge handle, a magazine it is pulling or pushing on the
// gun, or one in the hand. Narrower than owning the hands: an open cover or a magazine left out with the hand empty
// does not count. Off-hand gesture melee stands down on this (user 2026-11-28: "Just when the player's hand is gripping
// the cover").
std::atomic<bool> s_hand_grip_pub{false};
bool reload_engine_hand_gripping_now() {
    if (s_cal_mode != 0) return true;
    if (!reload_manual_available() && !reload_rack_available()) return false;
    return ma_cover_hand() || s_sl_held || s_ma == Ma::Pull || s_ma == Ma::Push || s_reload == ReloadState::MagHeld;
}
bool reload_engine_owns_hands() { return s_owns_hands_pub.load(std::memory_order_relaxed); }
bool reload_engine_hand_gripping() { return s_hand_grip_pub.load(std::memory_order_relaxed); }
bool reload_engine_hidden_reload_busy() { return g_am_reload_busy.load(std::memory_order_relaxed); }
std::atomic<bool> s_mag_grip_lock_pub{false};
bool reload_engine_mag_grip_locked() { return s_mag_grip_lock_pub.load(std::memory_order_relaxed); }
void reload_engine_owns_hands_publish() {
    s_owns_hands_pub.store(reload_engine_owns_hands_now(), std::memory_order_relaxed);
    s_hand_grip_pub.store(reload_engine_hand_gripping_now(), std::memory_order_relaxed);
    s_mag_grip_lock_pub.store(reload_manual_available() && ma_grip_locked(), std::memory_order_relaxed);
}

bool reload_engine_support_hand_busy() {
    if (s_load_grip_block && !holster_grip_held(g_cfg.aim_left_hand)) s_load_grip_block = false;   // the grip opened
    return s_cal_mode != 0 || (reload_manual_available() && (s_reload == ReloadState::MagHeld || ma_two_hand_blocked() || s_load_grip_block));
}

void reload_engine_cal_input_aim(bool trigger) { s_cal_trig_aim.store(trigger, std::memory_order_relaxed); }
void reload_engine_cal_input(bool trigger, float stick_x, float stick_y) {
    s_cal_trig.store(trigger, std::memory_order_relaxed);
    s_cal_stick.store(std::isfinite(stick_x) ? stick_x : 0.0f, std::memory_order_relaxed);
    s_cal_stick_y.store(std::isfinite(stick_y) ? stick_y : 0.0f, std::memory_order_relaxed);
}
