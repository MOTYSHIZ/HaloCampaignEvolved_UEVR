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

struct Rack {
    std::vector<std::string> parts;   // the weapon parts (sockets) that move together; empty = no rack
    Motion motion = Motion::Slide;
    bool  hinge = false;              // the part swings about its socket instead of sliding
    bool  after_every_shot = false;   // every shot leaves the chamber empty until the rack
    bool  only_when_needed = false;   // the rack is live only while it has work (a reload, an empty chamber)
    bool  support_grip_racks = false; // the two-handed support grip racks it by moving; false = grip the part itself
    bool  hold_still = false;         // the game's own animation never moves the part (or plays its sound): only the hand does
    Hand  hand = Hand::Free;          // where the support hand is drawn while it works the rack
    float zone_back = 0.0f, zone_up = 0.0f, zone_right = 0.0f;   // metres: where the hand grips it, from the part
    // Metres the part may still be pulled once it shows locked back (a pistol's slide after the last round): the
    // slide release, a short pull and let go. < 0 = the whole travel, as for a part that never shows locked back.
    float locked_pull = -1.0f;
    // Metres from the grip point the hand may be to grab the part. < 0 = the setting chargehandleradius. The file says
    // chargeHandle.grabRadius in cm (zoneRadius, metres, before 2026-11-13); zone_back/up/right are its grabOffset.
    float zone_radius = -1.0f;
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
};

struct Weapon {
    std::string name;                 // the entry's key in the file
    std::vector<std::string> match;   // case-insensitive substrings of the weapon's class key or mesh stem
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
// moves every other weapon's magazine.
Weapon& entry_for_weapon(Table& t, const std::string& key, const std::string& stem);

} // namespace halo::reloadweapons
