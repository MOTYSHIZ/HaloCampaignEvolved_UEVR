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

void cal_panel_now() {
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
        md += "- **" + std::string(g_cfg.aim_left_hand ? "Right" : "Left") + " trigger**: save and finish\n";
        md += "\n*Every weapon's magazines and the shotgun's shells come from this spot. Cancel from the settings menu.*\n";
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

void cal_end(bool saved, const char* why) {
    const int was = s_cal_mode;
    s_cal_mode = 0;
    s_cal_mode_pub.store(0, std::memory_order_relaxed);
    s_cal_frozen = false; s_cal_belt_held = false;
    s_cal_last_ok = false; s_cal_pend_hold_ok = false; s_cal_pend_ctrl_ok = false;
    API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL %s %s (%s)", was == 6 ? "magazine hand offset" : was == 5 ? "hand pose capture" : was == 2 ? "belt spot" : (was == 3 ? "slide grab" : "magazine hold"),
                         saved ? "saved" : "ended", why);
    if (saved && was == 5) cal_panel("# Hand pose saved\n## " + s_cal_cap_saved + "\n*It is in halo_vr_handposes.json: rename or edit it there, and name it as a "
                                     "weapon's handPoseOverride (magazine or shell) or rack.handPoseOverride (slide) in halo_vr_reloads.json.*\n", true);
    else if (saved && was == 6) cal_panel("# Magazine hand offset saved\n## " + cal_weapon_name(s_cal_weapon) + "\n", true);
    else if (saved) cal_panel(was == 2 ? std::string("# Belt spot saved\n*Your magazines and shells hang here now.*\n")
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
        s_cal_belt = mag_belt_point();
        s_cal_belt_q = mag_belt_quat();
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

// The belt spot, for every weapon: reloadmagbelt in the player's own settings file, and the per-weapon spots
// (reloadmagoffw) cleared there, so the Magnum's magazine hangs where the player put it too.
bool cal_save_belt() {
    char line[96], rline[96];
    sprintf_s(line, sizeof(line), "reloadmagbelt=%.3f,%.3f,%.3f", s_cal_belt.x, s_cal_belt.y, s_cal_belt.z);
    float rp = 0.0f, ry = 0.0f, rr = 0.0f;
    quat_to_rotator(s_cal_belt_q.x, s_cal_belt_q.y, s_cal_belt_q.z, s_cal_belt_q.w, &rp, &ry, &rr);
    sprintf_s(rline, sizeof(rline), "reloadmagbeltrot=%.1f,%.1f,%.1f", rp, ry, rr);
    if (!user_cfg_set_line("reloadmagbelt", line) || !user_cfg_set_line("reloadmagbeltrot", rline) ||
        !user_cfg_set_line("reloadmagoffw", "reloadmagoffw=")) {
        API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL could not write halo_vr_user.cfg -- belt spot not saved, still calibrating");
        cal_panel("# Could not save\n*halo_vr_user.cfg could not be written. Still calibrating.*\n", false);
        return false;
    }
    g_cfg.reload_mag_belt[0] = s_cal_belt.x; g_cfg.reload_mag_belt[1] = s_cal_belt.y; g_cfg.reload_mag_belt[2] = s_cal_belt.z;
    g_cfg.reload_mag_belt_rot[0] = rp; g_cfg.reload_mag_belt_rot[1] = ry; g_cfg.reload_mag_belt_rot[2] = rr;
    g_cfg.reload_mag_off_w[0] = 0;
    API::get()->log_info("[Halo-CampE-UEVR] RELOADCAL belt spot saved: %s %s (body frame: right, up, back, metres; degrees); reloadmagoffw cleared", line, rline);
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
    if (s_reload != ReloadState::Idle) { cal_end(false, "a reload started"); return; }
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
        const bool fresh = s_cal_hand_ok && (s_engine_tick - s_cal_hand_tick) <= 2u;
        if (gpress && fresh && s_cal_hand_d <= g_cfg.reload_mag_radius + reload_gate_pad_m()) {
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

bool reload_engine_menu_command(const std::string& line) {
    if (line == "reloadcal:hold") { if (s_cal_mode != 1) cal_arm(1); return true; }
    if (line == "reloadcal:belt") { if (s_cal_mode != 2) cal_arm(2); return true; }
    if (line == "reloadcal:grip") { if (s_cal_mode != 3) cal_arm(3); return true; }
    if (line == "reloadcal:capture") { if (s_cal_mode != 5) cal_arm(5); return true; }
    if (line == "reloadcal:item") { if (s_cal_mode != 6) cal_arm(6); return true; }
    if (line == "reloadcal:clearitem") { cal_clear_item_offset(); return true; }
    if (line == "reloadcal:off")  { if (s_cal_mode != 0) cal_end(false, "cancelled from the menu"); return true; }
    return false;
}

std::string reload_engine_menu_status_line() { return "reloadcal=" + std::to_string(s_cal_mode); }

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

bool reload_engine_support_hand_busy() {
    return s_cal_mode != 0 || (reload_manual_available() && s_reload == ReloadState::MagHeld);
}

void reload_engine_cal_input(bool trigger, float stick_x, float stick_y) {
    s_cal_trig.store(trigger, std::memory_order_relaxed);
    s_cal_stick.store(std::isfinite(stick_x) ? stick_x : 0.0f, std::memory_order_relaxed);
    s_cal_stick_y.store(std::isfinite(stick_y) ? stick_y : 0.0f, std::memory_order_relaxed);
}
