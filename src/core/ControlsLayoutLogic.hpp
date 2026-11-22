// VR CONTROLS INDEPENDENT OF THE GAME'S CONTROLLER LAYOUT -- the pure half (no UEVR, no game).
//
// WHAT IT SOLVES
//   Every VR control reaches the game as a gamepad button. UEVR turns each physical VR button into a
//   fixed pad bit, and every one of the mod's own controls (stick-down crouch, swing melee, the
//   magazine reload, the trigger grenade, left-X equipment) injects a fixed pad bit too. Those bits
//   were all chosen for the game's DEFAULT controller layout. A player who picks another preset in
//   the game (Bumper Jumper, Recon, ...) or swaps two actions gets the wrong action from every one
//   of them, and every Controls label in the menu lies to them.
//
// HOW (the MCC VR model, "a layout-aware transport")
//   The game never remaps the pad itself. UE turns each pad button into a FIXED key name
//   (Gamepad_FaceButton_Right is always XInput B), and the layout is a key -> action table one level
//   above that. So the whole mod keeps working in DEFAULT-LAYOUT SPACE -- every mask in the config
//   means "the button the default layout uses for this action" -- and ONE pass at the very end of the
//   XInput hook re-expresses the finished pad state in the player's layout:
//
//       pad bit -> the action(s) the DEFAULT layout gives it -> the button the CURRENT layout gives them
//
//   On the default layout that is the identity, by construction: `build()` returns an inactive
//   translation and `apply()` changes nothing.
//
// KNOWN LIMIT (same as MCC VR): when the player's layout puts two actions on one button, pressing
//   that button fires both (reported as Slot::shared, so the menu can say so).
//
// AN ACTION THE CURRENT TABLE DOES NOT LIST KEEPS ITS DEFAULT BUTTON (Slot::unknown). The applied
//   mappings can leave actions out for a while -- a load, a vehicle's own contexts -- and treating
//   "not listed" as "has no button" would drop presses for a player on the default layout, the one
//   case that must never change. The caller keeps a table merged over every read (Table::merge), so
//   an action seen once keeps its buttons through those gaps.
//
// Triggers are pseudo-bits 16 (LT) and 17 (RT), the same convention MCC VR's layout table uses.
// Sticks are not translated: MCC VR does not handle the game's stick presets either.

#pragma once

#include <cstdint>
#include <cstring>

namespace halo::layout {

constexpr uint32_t kPadLT = 1u << 16;
constexpr uint32_t kPadRT = 1u << 17;
constexpr int      kPadSlots = 18;
// XINPUT_GAMEPAD_TRIGGER_THRESHOLD: the analog value from which a trigger counts as a press.
constexpr uint8_t  kTriggerPressed = 30;
// Bits 10 and 11 are not buttons on an XInput pad.
constexpr uint32_t kPadAll = 0x3F3FFu;

// UE gamepad key name -> pad bit. 0 = nothing this pass can press (a stick direction or axis, a
// keyboard or mouse key, a key of another device).
inline uint32_t pad_for_key(const char* key) {
    if (key == nullptr) return 0;
    struct K { const char* name; uint32_t pad; };
    static const K table[] = {
        { "Gamepad_DPad_Up",            0x0001 }, { "Gamepad_DPad_Down",          0x0002 },
        { "Gamepad_DPad_Left",          0x0004 }, { "Gamepad_DPad_Right",         0x0008 },
        { "Gamepad_Special_Right",      0x0010 }, { "Gamepad_Special_Left",       0x0020 },
        { "Gamepad_LeftThumbstick",     0x0040 }, { "Gamepad_RightThumbstick",    0x0080 },
        { "Gamepad_LeftShoulder",       0x0100 }, { "Gamepad_RightShoulder",      0x0200 },
        { "Gamepad_FaceButton_Bottom",  0x1000 }, { "Gamepad_FaceButton_Right",   0x2000 },
        { "Gamepad_FaceButton_Left",    0x4000 }, { "Gamepad_FaceButton_Top",     0x8000 },
        { "Gamepad_LeftTrigger",        kPadLT }, { "Gamepad_LeftTriggerAxis",    kPadLT },
        { "Gamepad_RightTrigger",       kPadRT }, { "Gamepad_RightTriggerAxis",   kPadRT },
    };
    for (const auto& k : table) {
        if (std::strcmp(k.name, key) == 0) return k.pad;
    }
    return 0;
}

// Short pad names for log lines and the menu. A gamepad's names, not a VR controller's: which VR
// button sends which pad bit is UEVR's business and differs by runtime.
inline const char* pad_name(uint32_t pad) {
    switch (pad) {
        case 0x0001: return "D-pad up";    case 0x0002: return "D-pad down";
        case 0x0004: return "D-pad left";  case 0x0008: return "D-pad right";
        case 0x0010: return "Start";       case 0x0020: return "Back";
        case 0x0040: return "L3";          case 0x0080: return "R3";
        case 0x0100: return "LB";          case 0x0200: return "RB";
        case 0x1000: return "A";           case 0x2000: return "B";
        case 0x4000: return "X";           case 0x8000: return "Y";
        case kPadLT: return "LT";          case kPadRT: return "RT";
        default:     return "?";
    }
}

// Actions that exist only in a vehicle seat. On foot they are left out of the translation, so a
// player who moved a vehicle trick but not the on-foot action sharing its default button does not
// get the trick's new button pressed on foot as well. Asset names; an unknown name simply counts
// as an action of both contexts, which is the conservative reading.
inline bool is_seat_only_action(const char* action) {
    static const char* const seat_only[] = {
        "IA_BlamVehicleTrickPrimary", "IA_BlamVehicleTrickSecondary", "IA_BlamSeatSwitch",
    };
    for (const char* s : seat_only) {
        if (action != nullptr && std::strcmp(s, action) == 0) return true;
    }
    return false;
}

constexpr int kMaxRows  = 256;
constexpr int kNameLen  = 64;

struct Row {
    char     action[kNameLen];
    uint32_t pad;
};

// One layout: every (action, pad button) pair, in the order the game lists its mappings (a
// player's main binding comes before the alternate one). Rows on keys with no pad bit are not
// stored.
struct Table {
    Row rows[kMaxRows];
    int count = 0;

    void clear() { count = 0; }

    bool add(const char* action, uint32_t pad) {
        if (action == nullptr || action[0] == 0 || pad == 0) return false;
        for (int i = 0; i < count; ++i) {
            if (rows[i].pad == pad && std::strcmp(rows[i].action, action) == 0) return true;
        }
        if (count >= kMaxRows) return false;
        Row& r = rows[count++];
        int n = 0;
        for (; n < kNameLen - 1 && action[n] != 0; ++n) r.action[n] = action[n];
        r.action[n] = 0;
        r.pad = pad;
        return true;
    }

    uint32_t pads_for(const char* action) const {
        uint32_t pads = 0;
        for (int i = 0; i < count; ++i) {
            if (std::strcmp(rows[i].action, action) == 0) pads |= rows[i].pad;
        }
        return pads;
    }

    uint32_t first_pad_for(const char* action) const {
        for (int i = 0; i < count; ++i) {
            if (std::strcmp(rows[i].action, action) == 0) return rows[i].pad;
        }
        return 0;
    }

    bool has_action(const char* action) const {
        for (int i = 0; i < count; ++i) {
            if (std::strcmp(rows[i].action, action) == 0) return true;
        }
        return false;
    }

    // Fold a fresh read into this table: every action the fresh read lists takes exactly the
    // buttons it lists there (in its order); actions it does not list keep what they had.
    void merge(const Table& fresh) {
        Table out;
        out.count = 0;
        for (int i = 0; i < count; ++i) {
            if (!fresh.has_action(rows[i].action)) out.add(rows[i].action, rows[i].pad);
        }
        for (int i = 0; i < fresh.count; ++i) out.add(fresh.rows[i].action, fresh.rows[i].pad);
        *this = out;
    }

    bool same_as(const Table& o) const {
        if (count != o.count) return false;
        for (int i = 0; i < count; ++i) {
            if (rows[i].pad != o.rows[i].pad || std::strcmp(rows[i].action, o.rows[i].action) != 0) return false;
        }
        return true;
    }
};

// What one pad bit (in default-layout space) turns into.
struct Slot {
    bool     handled = false;   // the default layout gives this bit at least one action
    uint32_t out     = 0;       // the pad bits pressed instead
    bool     unknown = false;   // one of its actions is not in the current table: kept on this bit
    bool     shared  = false;   // a button in `out` also carries an action this bit does not
};

struct Translation {
    bool     active  = false;   // false = identity; apply() changes nothing
    uint32_t handled = 0;
    uint32_t out[kPadSlots] = {};
};

// Build the translation for one context (on foot, or seated). `info` (optional) receives the
// per-bit detail for the log and the menu.
inline Translation build(const Table& def, const Table& cur, bool seated, Slot* info = nullptr) {
    Translation t;
    for (int i = 0; i < kPadSlots; ++i) {
        const uint32_t bit = 1u << i;
        Slot s;
        if ((bit & kPadAll) != 0) {
            for (int r = 0; r < def.count; ++r) {
                const Row& d = def.rows[r];
                if ((d.pad & bit) == 0) continue;
                if (!seated && is_seat_only_action(d.action)) continue;
                s.handled = true;
                const uint32_t now = cur.pads_for(d.action);
                if (now == 0) { s.unknown = true; s.out |= bit; continue; }
                // Still on its default button (perhaps among others): keep that one. Otherwise the
                // first button the game lists for it, which is the player's main binding.
                s.out |= ((now & bit) != 0) ? bit : cur.first_pad_for(d.action);
            }
        }
        if (s.handled) {
            // Shared: a pressed button that also carries an action this bit does not. Checked
            // against the CURRENT layout, in the same context.
            for (int r = 0; r < cur.count && !s.shared; ++r) {
                const Row& c = cur.rows[r];
                if ((c.pad & s.out) == 0) continue;
                if (!seated && is_seat_only_action(c.action)) continue;
                bool ours = false;
                for (int k = 0; k < def.count && !ours; ++k) {
                    ours = (def.rows[k].pad & bit) != 0 && std::strcmp(def.rows[k].action, c.action) == 0;
                }
                if (!ours) s.shared = true;
            }
            t.handled |= bit;
            t.out[i] = s.out;
            if (s.out != bit) t.active = true;
        }
        if (info != nullptr) info[i] = s;
    }
    return t;
}

// Re-express one finished pad state in the current layout. One atomic pass computed from the state
// on entry, so a bit that one slot strips and another slot presses comes out right whatever order
// the slots are in (the rebind doctrine in Config.hpp).
inline void apply(const Translation& t, uint16_t& buttons, uint8_t& lt, uint8_t& rt) {
    if (!t.active) return;
    const uint32_t src = (uint32_t)buttons
                       | (lt >= kTriggerPressed ? kPadLT : 0u)
                       | (rt >= kTriggerPressed ? kPadRT : 0u);
    uint32_t res = src & ~t.handled;   // bits the default layout gives no action pass through
    for (int i = 0; i < kPadSlots; ++i) {
        const uint32_t bit = 1u << i;
        if ((src & t.handled & bit) != 0) res |= t.out[i];
    }
    buttons = (uint16_t)((buttons & ~(uint16_t)(t.handled & 0xFFFFu)) | (uint16_t)(res & 0xFFFFu));

    // Triggers. The analog value survives wherever the trigger still means what it meant: a trigger
    // this pass does not own, or one whose own press lands back on itself. A trigger pressed only
    // through another bit reads fully pulled. One whose action moved elsewhere reads released, light
    // touches included, so a resting finger cannot nudge whatever the player's layout put there.
    const auto fix = [&](uint32_t trig, int slot, uint8_t& value) {
        const bool owned    = (t.handled & trig) != 0;
        const bool identity = owned && t.out[slot] == trig;
        if ((res & trig) == 0) {
            if (owned && !identity) value = 0;
            return;
        }
        const bool keeps_own = owned ? ((src & trig) != 0 && (t.out[slot] & trig) != 0)
                                     : (src & trig) != 0;
        if (!keeps_own) value = 255;
    };
    fix(kPadLT, 16, lt);
    fix(kPadRT, 17, rt);
}

} // namespace halo::layout
