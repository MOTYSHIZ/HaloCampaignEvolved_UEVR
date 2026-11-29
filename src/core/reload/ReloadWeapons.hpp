#pragma once

// HOW EACH WEAPON RELOADS BY HAND (halo_vr_reloads.json). Weapons differ: a pistol drops a magazine and
// racks its slide, a rifle has a charging handle, the shotgun has no magazine at all and takes shells one
// at a time through a port under the gun. One entry per weapon says which.
//
//   { "version": 1,
//     "weapons": {   (version 4: older files are read and given what the later versions added)
//       "Shotgun": { "match": ["Shotgun"], "feed": "shell", "reloadButton": false, "pouchPart": "ShellJnt_M",
//                    "rack": { "part": "PumpJnt_M", "motion": "pump", "afterEveryShot": true,
//                              "onlyWhenNeeded": true, "supportGripRacks": true } },
//       ...
//       "default": { "feed": "magazine", "reloadButton": true, "rack": { "supportGripRacks": false } } } }
//
// A weapon is picked by the LONGEST "match" string (case-insensitive substrings; the entry's own key when
// absent) found in the held weapon's class key or its mesh stem, the earlier entry on a tie; "default"
// catches the rest. A field an entry leaves out takes the "default" entry's value. Keys starting with '_'
// are notes and ignored. Unknown keys are listed in the log and do not stop the file loading.
//
// The file is written once from the built-in table and is the player's after that, with one exception:
// a file nobody has edited (its "_generated" stamp still matches its text) is rewritten when the
// built-in table changes, so an untouched file follows updates and an edited one is never overwritten.
//
// Pure: no engine, no file I/O. The reload engine reads the file and hands the text in.

#include <cstdint>
#include <string>
#include <vector>

namespace halo::reloadweapons {

// What the weapon is loaded with.
enum class Feed : uint8_t {
    Magazine = 0,   // a detachable magazine: drop it, fetch a fresh one, seat it
    Shell = 1,      // one round at a time into a tube (the shotgun): no magazine to drop
};

// How the rack part moves under the hand.
enum class Motion : uint8_t {
    Slide = 0,      // pulled back to the end and let go (a pistol slide, a charging handle)
    Pump = 1,       // back to the end, then forward to the end; the grip stays closed
    PullDown = 2,   // pulled DOWN rather than back (the rocket launcher's clamp)
};

// Where the support hand goes while it works the rack (Player IK only; the hand is drawn there).
enum class Hand : uint8_t {
    Free = 0,       // it stays on the controller (it is at the part already: that is where the grab is) and closes
    Pump = 1,       // it rides the gun where it rests on the foregrip, carried back by the pull
    Handle = 2,     // the game's own charging-handle grip (measured on the assault rifle), carried back by the pull
};

// How the drawn fingers hold what is in the hand. Each is a frame of the game's own reloads.
enum class HandShape : uint8_t {
    Auto = 0,       // by the feed: a magazine takes Magazine, a shell takes Pinch
    Magazine = 1,   // the assault rifle's hand closed round its magazine as the reload pulls it out
    Pinch = 2,      // the shotgun's shell held between thumb and fingers on its way up to the port
    Fist = 3,       // the assault rifle's grip on its charging handle
};

// A STRETCH OF THE WEAPON'S OWN ANIMATION (the "magazine" section): an AnimSequence of the gun by name and two times in it,
// played on the gun mesh (or scrubbed by the hand) in place of a magazine that simply leaves or arrives. Pure data: the
// engine finds the sequence by name, so a weapon the game adds later (or another Halo's) needs only its names here.
struct AnimRange {
    std::string anim;                 // the AnimSequence's name, e.g. "A_NeedleRifle_first_person_reload_empty"; empty = unset
    float from = 0.0f, to = 0.0f;     // seconds into it; to < from plays it backwards
    float rate = 1.0f;                // speed when it plays by itself (1 = the animation's own)
    bool set() const { return !anim.empty() && to != from; }
};

// A RELOAD HINT'S PLACE (the prompts): cm from where the hint marks by default, in the frame it rides -- PULL and INSERT
// the drawn gun's (its rack part, its magazine), MAG / SHELL the body's at the belt -- as right, up, back; a size factor;
// which way its chevron points; and, for a hint that turns with the gun (reloadhintturn), its rotation in the gun's frame.
struct PromptAdj {
    float off[3] = {0.0f, 0.0f, 0.0f};
    float scale = 1.0f;
    int   dir = -1;               // the chevron: -1 the hint's own (down; INSERT up), 0 down, 1 right, 2 up, 3 left
    bool  has_rot = false;        // turned with the gun: `rot` (pitch, yaw, roll, degrees) in the gun's frame
    float rot[3] = {0.0f, 0.0f, 0.0f};
    bool  is_default() const { return off[0] == 0.0f && off[1] == 0.0f && off[2] == 0.0f && scale == 1.0f && dir < 0 && !has_rot; }
};
constexpr int kPromptKinds = 4;   // 0 PULL, 1 MAG, 2 SHELL, 3 INSERT

struct Rack {
    std::vector<std::string> parts;   // the weapon parts (sockets) that move together; empty = no rack
    Motion motion = Motion::Slide;
    bool  hinge = false;              // the part swings about its socket instead of sliding
    bool  after_every_shot = false;   // every shot leaves the chamber empty until the rack
    bool  only_when_needed = false;   // the rack is live only while it has work (a reload, an empty chamber)
    bool  support_grip_racks = false; // the two-handed support grip racks it by moving; false = grip the part itself
    bool  hold_still = false;         // the game's own animation never moves the part (or plays its sound): only the hand does
    // ABSOLUTE (user 2026-11-28): the part shows only what the mod's own state says -- the hand's pull, or lockBack while
    // empty -- measured from its rest, whatever the game's animation does to its socket. Without it our offset is ADDED to
    // the animation, and a reload animation that puts the part back with the magazine out (the Battle Rifle's) stacks with
    // the lock-back. The game's own sounds still play (unlike holdStill). A weapon whose part locks back only by the
    // game's animation (the Magnum) needs lockBack set as well, or it shows forward when empty.
    bool  absolute = false;
    Hand  hand = Hand::Free;          // where the support hand is drawn while it works the rack
    float zone_back = 0.0f, zone_up = 0.0f, zone_right = 0.0f;   // metres: where the hand grips it, from the part
    // Metres the part may still be pulled once it shows locked back (a pistol's slide after the last round): the
    // slide release, a short pull and let go. < 0 = the whole travel, as for a part that never shows locked back.
    float locked_pull = -1.0f;
    // THE BOLT RELEASE ON THE RELOAD BUTTON (user 2026-11-24): with a magazine that has rounds seated and the part locked
    // back waiting for its rack, the reload button releases it as a rack would; any other time it is the reload as always.
    bool  release_button = true;
    // LOCKED BACK WHILE EMPTY (user 2026-11-24: "an extra out of ammo indicator"): cm the part is held back, along the
    // rack's own axis, from the shot that empties the gun (or an empty gun's magazine coming out) until the rack. The
    // Magnum's slide does this by the game's own animation; the rifles' handles do not. < 0 = never. Set by the menu's
    // Calibrate locked-back position.
    float lock_back = -1.0f;
    // Metres from the grip point the hand may be to grab the part. < 0 = the setting chargehandleradius. The file says
    // chargeHandle.grabRadius in cm (zoneRadius, metres, before 2026-11-13); zone_back/up/right are its grabOffset.
    float zone_radius = -1.0f;
    // THE ROUND A RACK EJECTS, for a gun with no round part of its own to copy (the Sniper Rifle: its rounds are inside
    // the magazine mesh) or whose part shows more than one round (the Magnum). A StaticMesh object path, loaded when the
    // weapon comes up, and used before the gun's own round part; empty = copy that part, or none. `eject_round_scale`
    // multiplies the mesh's own size.
    std::string eject_round;
    float eject_round_scale = 1.0f;
    // A COVER'S SOUNDS (coverCloseAnim set, the rocket launcher; user 2026-11-23): Wwise event names, chosen in the menu's
    // Sounds step. Grab = the hand takes the cover (to lift or to shut it); open / close = it reaches open / shut. An empty
    // open sound falls back to magazine.unlockSound, which the eject button's opening always plays. Empty = none.
    std::string cover_grab_sound;
    std::string cover_open_sound;
    std::string cover_close_sound;
    // WHERE AND HOW A RACKED ROUND IS THROWN (the menu's Calibrate round eject; user 2026-11-23): from `eject_from`, cm in
    // the gun's frame (forward, right, up on the drawn weapon), along `eject_dir` (the same axes; normalised when used) at
    // `eject_speed` real metres a second. have_eject false = the default throw: from the charging handle, out to the right
    // and up.
    bool  have_eject = false;
    // WHETHER A RACK THROWS OUT A CHAMBERED, UNFIRED ROUND at all ("ejectsLiveRound"). False for a gun with no ejection
    // port: the SMG (user 2026-11-23: caseless, "it doesn't even eject shells when firing"). Racking it then leaves the
    // chambered round where it is, as rackeject=0 does for every gun.
    bool  ejects_live = true;
    // THE CHAMBERED ROUND, SHOWN ("chamberRound"; the menu's Place chambered round; user 2026-11-23: press checks): a
    // copy of ejectRound in the chamber while a round is chambered, attached to the gun at `chamber_at` (cm forward,
    // right, up in the gun's frame), turned by `chamber_rot` (pitch, yaw, roll degrees), sized by `chamber_scale` (times
    // ejectRoundScale). have_chamber_round false = none shown.
    bool  have_chamber_round = false;
    float chamber_at[3] = {0.0f, 0.0f, 0.0f};
    float chamber_rot[3] = {0.0f, 0.0f, 0.0f};
    float chamber_scale = 1.0f;
    // THE GUN'S OWN ROUND, LIFTED INTO THE PORT ("chamberLift", cm; user 2026-11-23: the round the Magnum's draw shows):
    // while a round is chambered, the game's own round part (the *_Bullet_* part on the magazine) rises this far along its
    // own up as the slide comes back, all of it once the slide is back 2.5 cm, so a press check shows the chambered round
    // the way the game's draw animation does (it lifts the Magnum's 2.14 cm with the slide locked back). 0 = never.
    float chamber_lift = 0.0f;
    float eject_from[3] = {0.0f, 0.0f, 0.0f};
    float eject_dir[3] = {0.0f, 0.6222f, 0.7828f};   // (0, 0.62, 0.78) normalised, as the file reader stores it
    float eject_speed = 2.0f;
    // THE GRIP, chosen from the game's own reload (the pose library, "<clip>:<frame>", e.g. "rifle-handle:792"): the
    // fingers and where the hand sits on the part while it works it. Empty = the built-in charging-handle grip.
    // Set by the menu's Calibrate slide grab.
    std::string hand_pose;
    // THE GRIP FROM THE PLAYER'S OWN HAND (Calibrate slide grab, "your own hand"): the wrist from the part's grip point
    // in the weapon marker's frame, cm, then its rotation in that frame (x, y, z, w). Used when hand_pose is empty; the
    // fingers are the built-in charging-handle grip. For a part the game's own reloads never touch -- the Magnum's slide,
    // which no frame of an animation can match (user 2026-11-13).
    bool  have_hand_grip = false;
    float hand_grip[7] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
    // THE NUDGE on a grip from the game's animation (hand_pose) or the built-in one: cm in the weapon marker's frame,
    // added to where that grip puts the wrist (user 2026-11-13: "some of the animations the hands aren't placed as well
    // as they could be when observed up close"). Set by Calibrate slide grab, holding the grip.
    bool  have_hand_pose_off = false;
    float hand_pose_off[3] = {0.0f, 0.0f, 0.0f};
    // THE POSE OVERRIDE on the hand working the part: a pose by name from halo_vr_handposes.json over the grip's fingers
    // (where the hand sits stays the grip's). Empty = the grip's own fingers.
    std::string hand_pose_override;
    // THE PART BY THE WEAPON'S OWN ANIMATION (user 2026-11-15): while the hand works it, the whole gun is posed from this
    // stretch of one of its animations, the pull picking the time -- `from` where the part rests, `to` where it is fully
    // worked -- so the slide, hammer, bolt and anything else the gun moves with it stay together, and the hand rides the
    // part. Let go, it plays back to `from` at `rate` (or stays at `to` on a slide still locked back) and the gun goes
    // back to its own animation. Unset = the part is moved by the pull as before (with every offset option above).
    AnimRange anim;
    // THE PART IS A COVER (user 2026-11-16, the rocket launcher: "we pull the cover open and then we load, and then pull
    // the cover down. There's no chamber"). Set = the part is not racked after the seat: lifted by the hand in its zone
    // it plays the magazine's unlockAnim (as the eject button does, which also opens it), the gun staying posed open while
    // the magazine comes out and a fresh one goes in; pushed down it plays this range, and the gun goes back to its own
    // animation at its end. Unset = a rack as above.
    AnimRange cover_close;
    float cover_travel = 12.0f;   // cm of hand travel, up to open or down to close, for the whole range
};


// What the eject (reload) button does on a weapon whose magazine has its own animation.
enum class EjectButton : uint8_t {
    Drop = 0,     // it leaves: ejectAnim plays (else pullOutAnim plays by itself and it falls), else it just drops
    Unlock = 1,   // it unlocks (unlockAnim plays, unlockSound sounds) and stays in until the hand pulls it out
};

// THE MAGAZINE BY ANIMATION (user 2026-11-13: the Needle Rifle's ejection, the Fuel Rod's rods pulled out by hand, the
// Spike Rifle's magazine taken off at the support grip). Every field is optional; a weapon with none behaves as before.
struct MagAnim {
    AnimRange eject;      // plays on the eject button; the gun stays where it ends (the port open) until a magazine is in
    AnimRange unlock;     // plays on the eject button with ejectButton "unlock": the magazine pops out a little
    AnimRange insert;     // plays as a magazine seats (after pushInAnim, if any); the gun goes back to the game at its end
    AnimRange pull_out;   // the hand on the magazine scrubs it out, along `pull`
    AnimRange push_in;    // a magazine at the mouth is pushed in by the hand, along -`pull`; unset = pullOutAnim backwards
    EjectButton eject_button = EjectButton::Drop;
    // The hand can take the magazine out only after the eject button (the Spike Rifle: the support grip is ON it, so
    // gripping it is two-handing until the button says otherwise). False = a grab on it pulls it whenever (the Fuel Rod).
    bool  pull_needs_release = true;
    // THE HAND MAY TAKE THE MAGAZINE WHILE IT IS IN THE GUN (user 2026-11-24): a grip in the grab zone. With
    // pull_needs_release it only GRIPS it -- the hand posed at the pull's first frame, the magazine held where it is (as in
    // Contractors VR) -- until the eject button releases it; without, the grab pulls it straight out (the Fuel Rod). Off,
    // the zone takes nothing. Needs pullOutAnim. A file without the key: on when pullNeedsRelease is false, as before.
    bool  grip_in_well = false;
    // THE PULL: cm in the gun mesh's frame (forward, right, up) the hand travels from the grab to fully out. The hand's
    // motion is projected onto it, so a vaguely-right motion still works. Set by "Calibrate magazine pull-out end".
    bool  have_pull = false;
    float pull[3] = {0.0f, 0.0f, 0.0f};
    // Where the hand takes the magazine: cm (forward, right, up, the gun's frame) from the magazine part's own pivot, and
    // how near it must be (cm; < 0 = 12).
    float grab_off[3] = {0.0f, 0.0f, 0.0f};
    float grab_radius = -1.0f;
    // Parts (by socket, as chargeHandle.part) hidden once ejectAnim ends -- the Needle Rifle's spent magazine flies up and
    // stays above the gun -- and shown again as soon as a magazine goes in.
    std::vector<std::string> hide_on_eject_end;
    // THE PARTS THAT SHOW THE ROUNDS (by socket, as hideOnEjectEnd): FROZEN as the game showed them the moment the gun is
    // first posed by one of these animations -- taken off their sockets and kept where they were in the gun's frame -- and
    // put back on their sockets at ammo_show_at in the insert, or when the gun goes back to its own animation. Posed from a
    // raw animation the gun loses its ammunition pose, and the Needle Rifle's raw reload has every needle out: they all
    // came back on the eject button (user 2026-11-15); hiding them all instead took away the needles still left ("the
    // existing needles are not supposed to disappear").
    std::vector<std::string> ammo_parts;
    // Seconds into the INSERT animation where those parts go back on their sockets -- where the animation's own effects
    // show them coming out of their holes (user 2026-11-15). < 0 = when the gun goes back to its own animation.
    float ammo_show_at = -1.0f;
    // A sound (a Wwise event's name) at the unlock, for a weapon whose animation carries none. Chosen with "Choose
    // magazine unlock sound"; empty = none.
    std::string unlock_sound;
    // THE FULL GUN'S PUSH AND INSERT (user 2026-11-15: "reloading a magnum when it is empty is different from when it is
    // full because of the slide lock"). `insert` and `push_in` above are the EMPTY gun's (the file's insertAnimEmpty and
    // pushInAnimEmpty; insertAnim and pushInAnim before); these are the gun reloaded with a round still in it. Either one
    // unset takes the other.
    AnimRange insert_full;
    AnimRange push_in_full;
    const AnimRange& insert_for(bool empty) const { const AnimRange& a = empty ? insert : insert_full; return a.set() ? a : (empty ? insert_full : insert); }
    const AnimRange& push_in_for(bool empty) const { const AnimRange& a = empty ? push_in : push_in_full; return a.set() ? a : (empty ? push_in_full : push_in); }
    // THE FULL GUN'S PULL-OUT (user 2026-11-24: an empty reload's pull-out "locks the slide back when it's not actually
    // locked back"): `pull_out` is the empty gun's (the file's pullOutAnim), this the gun with a round still in it
    // (pullOutAnimFull). Either one unset takes the other.
    AnimRange pull_out_full;
    const AnimRange& pull_out_for(bool empty) const { const AnimRange& a = empty ? pull_out : pull_out_full; return a.set() ? a : (empty ? pull_out_full : pull_out); }
    bool pull_any() const { return pull_out.set() || pull_out_full.set(); }
    bool any() const { return eject.set() || unlock.set() || insert.set() || pull_any() || push_in.set() || insert_full.set() || push_in_full.set(); }
};

struct Weapon {
    std::string name;                 // the entry's key in the file
    std::vector<std::string> match;   // case-insensitive substrings of the weapon's class key or mesh stem
    // MANUAL RELOAD FOR THIS WEAPON (user 2026-11-13: off unless an entry says otherwise, so a weapon nobody set up -- a
    // custom one, another game's -- can never trap the player in a reload it cannot finish). A weapon only "default"
    // reaches reloads the game's own way; an entry with "enabled": false does too, kept while it is being worked on.
    bool  enabled = true;
    // Whether the charge handle (chargeHandle) is part of the reload at all. False = no rack, whatever chargeHandle says
    // (the Fuel Rod: the rods are taken out and put in, nothing is racked).
    bool  use_charge_handle = true;
    // No two-handed grip while the magazine is out (the Spike Rifle: its support grip IS the magazine).
    bool  two_hand_needs_mag = false;
    // Whether a hand still closed when what it held goes in may become the two-handed grip (user 2026-11-19). True: a
    // magazine seated and carried on to the foregrip is already the hold. False: the grip must open first -- the
    // shotgun, whose shells go in one at a time at the top, where a grip held past each shell latched the hold and swung
    // the gun about between shells.
    bool  load_grip_holds = true;
    // Whether the weapon has a chamber (user 2026-11-14). False = it fires straight from the magazine's pool: no
    // chambered round, nothing to rack, no shot with the magazine out (the Fuel Rod, the Spike Rifle, the Needle Rifle).
    bool  chamber = true;
    // How many rounds the chamber holds (user 2026-11-14): what stays in the gun, and on the counter, with the magazine
    // out. 1 for a rifle or a pistol; the Battle Rifle keeps its 3-round burst. Ignored with "chamber": false.
    int   chamber_rounds = 1;
    MagAnim mag;
    Feed  feed = Feed::Magazine;
    bool  reload_button = true;       // the reload button starts a reload (drops the magazine)
    std::string pouch_part;           // the weapon part fetched from the belt; empty = its magazine
    float mag_insert = -1.0f;         // metres below the seat the magazine starts in; < 0 = the global value
    // Where the magazine (or the shell) sits in the left hand, read off the game's own reload: centimetres
    // along the hand's wrist bone (Wrist_L) axes, then its rotation in that frame as a quaternion (x, y, z, w).
    // Unset = it is placed from the controller (reloadhandoff), as before. Used while the arms are drawn.
    bool  have_hold = false;
    float hold[7] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
    // Where it sits as the hand pushes it home (a shell into the port): the hold eases to this as it goes in.
    // Unset = it does not move in the hand.
    bool  have_hold_insert = false;
    float hold_insert[7] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
    // THE HAND ON THE ITEM, NUDGED (Calibrate magazine hand offset; user 2026-11-13: "we define the handpose and then
    // offset the visual hand from there"): cm the magazine or shell sits from where the hold puts it, in the wrist's
    // own frame, on top of whatever hold is in use (handPose, handHold, with or without handPoseOverride).
    bool  have_hand_hold_off = false;
    float hand_hold_off[3] = {0.0f, 0.0f, 0.0f};
    // The same hold on the CONTROLLER (cm along its x forward, y right, z up, then a quaternion), for when the
    // arms are not drawn. Unset = the settings reloadhandoff / reloadhandrot.
    bool  have_ctrl_hold = false;
    float ctrl_hold[7] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
    HandShape shape = HandShape::Auto;
    // THE HOLD, chosen from the game's own reloads (the pose library, "<clip>:<frame>", e.g. "rifle-empty:732"): the
    // fingers and where the item sits in them, in place of handHold and handShape. Empty = those. Set by the menu's
    // Calibrate magazine hold.
    std::string hand_pose;
    // THE POSE OVERRIDE on the hand holding the magazine or shell: a pose by name from halo_vr_handposes.json over the
    // fingers (where the item sits stays the hold's). Empty = handPose's fingers, or the shape's.
    std::string hand_pose_override;
    // THE SOUND OF A MAGAZINE (or shell) TAKEN FROM THE BELT (user 2026-11-15: "so they know they actually got it -- they
    // could be grabbing it without looking"): a Wwise event's name, chosen with the menu's Choose magazine grab sound; empty
    // = none. The grab also pulses the hand (reloadhaptic).
    std::string grab_sound;
    // THE SOUND OF A MAGAZINE (or shell) GOING HOME (user 2026-11-15): a Wwise event's name, played as it seats, chosen with
    // the menu's Choose magazine insert sound. While set it replaces the automatic "seat" step sound (played as the
    // magazine started into the well). Empty = the automatic one.
    std::string insert_sound;
    // THE RELOAD HINTS' PLACE FOR THIS WEAPON ("prompts": pull / mag / shell; the menu's hint calibration), on top of the
    // file's base: 0 PULL, 1 MAG, 2 SHELL.
    PromptAdj prompt[kPromptKinds];
    // THE RECEIVER'S REACH (user 2026-11-16: "I want to tune how easy it is to insert shells into the shotgun"): how near a
    // held magazine must come to the well, or a shell to the load port, to go in -- cm. < 0 = the setting reloadseat.
    // Set by the menu's Calibrate receiver zone; "Show grab zones" draws it.
    float seat_radius = -1.0f;
    // THE GUN'S BODY, HELD IN THE HAND while one of the weapon's own animations poses it (the magazine or charge handle by
    // animation): a bone the gun's mesh is moved to keep where the game's animation had it. Posed from a raw animation the
    // gun loses what its animation blueprint does to it, and the Magnum sank ~7 cm in the hand (user 2026-11-15) -- its
    // mesh rides 6.49 cm up from the weapon marker in the game, and its reload moves the body 2.5 cm more. The parts still
    // move relative to the body as the animation has them. Empty = the mesh is not moved (the weapons that sit right).
    std::string body_bone;
    // THE GAME'S OWN DROP, HIDDEN (user 2026-11-22: the hidden reload "causes an extra spent rocket tube to be discarded"):
    // the class of an actor the game spawns as it reloads this weapon -- the rocket launcher's spent tube -- hidden near the
    // player while the manual reload runs, because the hands already dropped their own. Empty = nothing hidden.
    std::string hide_game_drop;
    // WHERE THE HAND SITS ON THE CONTROLLER while it holds this weapon's magazine or shell, under Player IK: cm along
    // the controller's own forward, left and up, then a rotation (quaternion). Set by the hold calibration. Unset =
    // the hand where the controller puts it, as for an empty hand.
    bool  have_hand_off = false;
    float hand_off[7] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
    // THE LOAD PORT: a weapon loaded through a port rather than a well (the shotgun's shell door), read off the
    // game's own load in the gun mesh's frame. The item's pivot where it enters (mouth, cm), where it ends (home,
    // cm), and its rotation at the mouth (a quaternion; home is the part's own rest, unrotated). Unset = the well.
    bool  have_port = false;
    float port[10] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
    // THE LOAD THROUGH THE PORT: ms the item takes from the mouth to home once it is at the mouth (the first ~35% of it
    // is the hand reaching the mouth), and ms the drawn hand stays on the port after it is home before it goes back to
    // the controller. < 0 = the built-in 170 (the game's own load speed) and 250.
    int   load_push_ms = -1;
    int   load_hold_ms = -1;
    // THE SHOT ANIMATION, TRIMMED: ms of the game's shot animation that play before it goes back to idle, for a
    // weapon whose shot carries an action the hand now does itself (the shotgun's pump). < 0 = the whole animation.
    int   shot_anim_trim_ms = -1;
    // ...and ms the gun takes to ease, linearly, from where the trimmed shot left it back to its rest pose. < 0 = 60.
    int   shot_anim_return_ms = -1;
    Rack  rack;
};

struct Table {
    std::vector<Weapon> weapons;      // in file order
    Weapon fallback;                  // "default"
    // The reload hints' base place and size for every weapon ("prompts" at the top of the file): 0 PULL, 1 MAG, 2 SHELL,
    // 3 INSERT.
    // A weapon's own "prompts" add to it (offsets) and multiply it (size).
    PromptAdj prompt_base[kPromptKinds];
};

Table default_table();

// The file text. `stamp` adds the "_generated" line (the hash of the rest of the text), which is how a
// later build tells an untouched file from an edited one.
std::string table_to_json(const Table& t, bool stamp);

struct ParseResult {
    bool ok = false;
    std::string error;                // "line L col C: what"
    int weapons = 0;
    std::vector<std::string> ignored; // keys that mean nothing here
    bool untouched = false;           // the "_generated" stamp matches the text: nobody has edited it
};
// On failure `out` is left as it was.
ParseResult table_from_json(const char* text, std::size_t len, Table& out);

// The entry for a weapon: its class key (e.g. "BP_FP_Shotgun_WeaponActor_C" or "FP_Shotgun") and its mesh
// stem (e.g. "shotgun"). Never null: the fallback when nothing matches.
const Weapon& match_weapon(const Table& t, const std::string& key, const std::string& stem);

// The rack in the rack table's spec syntax ("PartA+PartB@pump@everyshot@back=0.03"), "" with no rack part.
std::string rack_spec(const Weapon& w);

const char* feed_name(Feed f);
const char* motion_name(Motion m);
const char* hand_name(Hand h);
const char* shape_name(HandShape s);

// The entry a calibration of this weapon writes into: its own entry, or -- when it only reaches the
// "default" -- a new entry named after the weapon (a copy of "default"), so one weapon's calibration never
// moves every other weapon's magazine. A new entry starts with "enabled": false: calibrating a weapon does not
// switch its manual reload on (the menu's toggle does). `made` says whether it was made.
Weapon& entry_for_weapon(Table& t, const std::string& key, const std::string& stem, bool* made = nullptr);

// The weapon has an entry of its own that is enabled: its manual reload runs.
bool manual_on(const Table& t, const Weapon& w);

const char* eject_button_name(EjectButton b);

} // namespace halo::reloadweapons
