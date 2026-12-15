#pragma once

// POINTING AND CLICKING IN THE GAME'S MENUS: every decision, and no engine, no windows, no controller calls.
//
// One step per poll of the pad. It is handed where the controller points on the screen, the pad as it is and
// the time, and answers with what to send the game as a mouse, what to take off the pad, and what ring to draw.
// Tested on its own (Verify-MenuPointerStandalone.ps1).
//
// TWO WAYS TO DRIVE A MENU, NEVER BOTH AT ONCE. The game switches itself between a mouse way of working and a
// gamepad way of working by whichever spoke last, and each has its own idea of what is selected. So the
// pointer is either AWAKE (it is the mouse, and the pad's navigation is quiet) or ASLEEP (the pad has the menu
// and no mouse is sent). Pointing somewhere on purpose or pulling the trigger wakes it; the stick, the d-pad
// or any button puts it to sleep.
//
// A CLICK CAN GO OUT AS THE PAD'S A (StepIn::click_as_pad). A pointed-at item has the game's focus (focus
// follows the cursor in its mouse way of working), and A accepts the focused item. Since the game's 2026-12-15
// update a posted mouse button highlights but no longer accepts, so a pull that is let go without dragging is
// sent as A, through the same switch to the pad as a button press (below). A drag is still a mouse drag. The
// mouse button is only sent once a pull becomes a drag, so a click is never delivered twice.
//
// NO DEAD PRESS. The first pad press after a mouse only switches the game back: it is judged against the
// mouse's place and goes nowhere useful. So that press is held back for a moment, a right stick push that no
// menu acts on is sent in its place to do the switching, and then the player's own press goes out.

#include "core/MenuPointMath.hpp"

#include <cstdint>

namespace halo::menupoint {

struct PadState {
    uint16_t buttons = 0;
    float    lx = 0, ly = 0, rx = 0, ry = 0;   // -1..1
    float    trigger = 0;                      // the pointing hand's, 0..1
    float    other_trigger = 0;
};

struct StepIn {
    double   now_ms = 0;
    bool     allowed = false;      // a menu of the game's is up and nothing else has the controllers
    bool     have_pad = true;      // false = a step with no poll behind it: only lets go of what is held
    bool     tracked = false;      // the pointing answer is recent
    bool     on_screen = false;    // ...and the controller points at the screen
    Uv       at;
    float    aspect = 1.7778f;
    bool     real_mouse = false;   // the player's own mouse moved, with the game in front
    bool     click_as_pad = false; // a click (a pull let go without dragging) goes out as the pad's A
    PadState pad;
};

struct StepOut {
    bool     awake = false;
    Uv       cursor;               // where the mouse is, while awake
    bool     move = false;         // send the mouse there
    bool     down = false, up = false;   // send the left button; a move in the same step goes first
    int      wheel = 0;            // notches, up positive
    bool     hold_still = false;   // draw the ring at `cursor`, not where the hand points right now
    bool     pressed = false;
    PadState pad;                  // what the game is to see
    bool     pad_changed = false;
};

class PointerLogic {
public:
    StepOut step(const StepIn& in) {
        StepOut out;
        out.pad = in.pad;

        const bool was_down = trig_down_;
        if (in.have_pad) {
            if (!trig_down_ && in.pad.trigger >= kPull) trig_down_ = true;
            else if (trig_down_ && in.pad.trigger <= kLetGo) trig_down_ = false;
        }
        const bool pull = trig_down_ && !was_down;

        if (!in.allowed) {
            leave(out);
        } else {
            if (!inside_) {
                // A trigger held since before the menu belongs to whatever it was pressed for.
                inside_ = true;
                armed_ = false;
                prev_buttons_ = in.pad.buttons;
                prev_stick_ = stick_out(in.pad);
                pad_at_ = in.now_ms;
                anchored_ = false;
            }
            if (in.have_pad && !trig_down_) armed_ = true;
            inside_step(in, pull && armed_, out);
        }

        // A pull the pointer took is kept from the game until the finger is right off the trigger, however
        // the menu ended meanwhile.
        if (owned_ && in.have_pad && in.pad.trigger <= kOff && !lmb_) owned_ = false;
        if (owned_) out.pad.trigger = 0.0f;

        out.pad_changed = differs(out.pad, in.pad);
        out.awake = awake_;
        out.cursor = cursor_;
        out.pressed = lmb_;
        out.hold_still = lmb_ && !drag_;
        return out;
    }

    bool awake() const { return awake_; }
    bool inside() const { return inside_; }              // a menu was up at the last step
    bool holding() const { return lmb_ || owned_; }

private:
    static constexpr float  kPull = 0.65f, kLetGo = 0.35f, kOff = 0.08f;
    static constexpr float  kStick = 0.50f;      // a stick past this is the player navigating
    static constexpr float  kWakeSpan = 0.06f;   // screen heights: a deliberate move, not a hand at rest
    static constexpr double kWakeAfterPadMs = 500.0;
    static constexpr float  kAnchorSeconds = 1.0f;
    static constexpr float  kDragSpan = 0.035f;
    static constexpr double kMinPressMs = 50.0;  // a press shorter than this could fall between two ticks
    static constexpr double kOffScreenMs = 400.0;
    static constexpr double kRealMouseMs = 1000.0;
    static constexpr float  kMoveSpan = 0.0005f;
    static constexpr float  kScrollFrom = 0.30f, kScrollPerSecond = 14.0f;
    static constexpr float  kNudge = 0.80f;      // past the game's own stick threshold
    static constexpr double kNudgeMs = 50.0, kReplayMs = 50.0;
    static constexpr int    kPolls = 2;
    static constexpr uint16_t kPadA = 0x1000;    // XINPUT_GAMEPAD_A

    enum class Hand : uint8_t { Off, Nudge, Replay };   // giving the menu back to the pad

    static bool stick_out(const PadState& p) {
        return p.lx > kStick || p.lx < -kStick || p.ly > kStick || p.ly < -kStick;
    }
    static bool differs(const PadState& a, const PadState& b) {
        return a.buttons != b.buttons || a.lx != b.lx || a.ly != b.ly || a.rx != b.rx || a.ry != b.ry ||
               a.trigger != b.trigger || a.other_trigger != b.other_trigger;
    }

    void let_go(StepOut& out) {
        if (!lmb_) return;
        lmb_ = drag_ = false;
        out.up = down_sent_;   // a pull sent as A never sent the button down
        down_sent_ = false;
    }

    void leave(StepOut& out) {
        let_go(out);
        awake_ = inside_ = armed_ = anchored_ = false;
        hand_ = Hand::Off;
        scroll_ = 0.0f;
        off_since_ = -1.0;
    }

    // The pad has the menu from here. `press` = the player pressed something, which must not be lost.
    void sleep(double now, StepOut& out) {
        let_go(out);
        awake_ = anchored_ = false;
        scroll_ = 0.0f;
        off_since_ = -1.0;
        hand_ = Hand::Nudge;
        hand_at_ = now;
        hand_polls_ = 0;
        kept_ = PadState{};
    }

    void inside_step(const StepIn& in, bool pull, StepOut& out) {
        const double dt = last_ms_ >= 0.0 && in.now_ms > last_ms_ ? (in.now_ms - last_ms_) * 0.001 : 0.0;
        last_ms_ = in.now_ms;

        if (!in.tracked) {   // no answer about the hand: let go and give the menu back
            let_go(out);
            if (awake_) sleep(in.now_ms, out);
        }
        if (in.real_mouse) {
            let_go(out);
            awake_ = anchored_ = false;   // the mouse already has the menu: nothing to hand back
            mouse_at_ = in.now_ms;
        }

        // ---- the pad
        const uint16_t fresh = (uint16_t)(in.pad.buttons & ~prev_buttons_);
        const bool stick = stick_out(in.pad);
        const bool pad_spoke = in.have_pad && (fresh != 0 || (stick && !prev_stick_));
        if (in.have_pad) {
            prev_buttons_ = in.pad.buttons;
            prev_stick_ = stick;
            if (in.pad.buttons != 0 || stick) pad_at_ = in.now_ms;
        }
        if (awake_ && pad_spoke) {
            sleep(in.now_ms, out);
            kept_.buttons = fresh;
        }
        hand_back(in, out);

        // ---- waking
        if (!awake_ && in.tracked && in.on_screen && hand_ == Hand::Off &&
            (mouse_at_ < 0.0 || in.now_ms - mouse_at_ > kRealMouseMs)) {
            if (!anchored_) {
                anchored_ = true;
                anchor_ = in.at;
            }
            const bool moved = in.now_ms - pad_at_ > kWakeAfterPadMs && span(in.at, anchor_, in.aspect) > kWakeSpan;
            if (pull) owned_ = true;   // it shows the ring; the next pull clicks, where the player can see it
            if (moved || pull) {
                awake_ = true;
                cursor_ = in.at;
                off_since_ = -1.0;
                out.move = true;
            } else {
                const float k = (float)(dt / (dt + kAnchorSeconds));
                anchor_.u += (in.at.u - anchor_.u) * k;
                anchor_.v += (in.at.v - anchor_.v) * k;
            }
            return;
        }
        if (!in.on_screen) anchored_ = false;
        if (!awake_) return;

        // ---- the mouse
        if (in.on_screen) off_since_ = -1.0;
        else if (off_since_ < 0.0) off_since_ = in.now_ms;
        if (!lmb_ && off_since_ >= 0.0 && in.now_ms - off_since_ > kOffScreenMs) {
            sleep(in.now_ms, out);
            hand_back(in, out);
            return;
        }
        if (pull && in.on_screen && !lmb_) {
            lmb_ = owned_ = true;
            drag_ = false;
            down_ms_ = in.now_ms;
            if (span(in.at, cursor_, in.aspect) > 0.0f) out.move = true;
            cursor_ = press_ = in.at;
            out.down = down_sent_ = !in.click_as_pad;
        } else if (in.on_screen) {
            // Pulling a trigger tips the hand, so a press stays where it began until the hand really goes
            // somewhere: then it is a drag.
            if (lmb_ && !drag_ && span(in.at, press_, in.aspect) > kDragSpan) {
                drag_ = true;
                if (!down_sent_) {   // a pull held back for A turns out to be a drag: press where it began
                    if (span(press_, cursor_, in.aspect) > 0.0f) { cursor_ = press_; out.move = true; }
                    out.down = down_sent_ = true;
                    return;          // the button goes down at the press; the drag moves from the next poll
                }
            }
            if ((!lmb_ || drag_) && span(in.at, cursor_, in.aspect) > kMoveSpan) {
                cursor_ = in.at;
                out.move = true;
            }
        }
        if (lmb_ && !out.down && !trig_down_ && in.now_ms - down_ms_ >= kMinPressMs) {
            const bool as_pad = !down_sent_;
            let_go(out);
            if (as_pad) {   // the click: hand the menu to the pad and press A there, as a button press would
                sleep(in.now_ms, out);
                kept_.buttons = kPadA;
                return;
            }
        }

        // ---- the right stick scrolls
        if (in.have_pad) {
            const float y = in.pad.ry;
            const float past = (y < 0.0f ? -y : y) - kScrollFrom;
            if (past > 0.0f && in.on_screen) {
                const float rate = past / (1.0f - kScrollFrom) * kScrollPerSecond;
                if (scroll_ == 0.0f) scroll_ = y > 0.0f ? 1.0f : -1.0f;   // the first notch at once
                else scroll_ += (y > 0.0f ? rate : -rate) * (float)(dt > 0.1 ? 0.1 : dt);
                out.wheel = (int)scroll_;
                scroll_ -= (float)out.wheel;
                if (scroll_ == 0.0f) scroll_ = y > 0.0f ? 1.0e-4f : -1.0e-4f;
            } else {
                scroll_ = 0.0f;
            }
            out.pad.rx = out.pad.ry = 0.0f;   // it would hand the menu to the pad
        }
    }

    // The menu goes back to the pad: the push that switches the game, then what the player pressed meanwhile,
    // for long enough that the game sees it even if it was let go already.
    void hand_back(const StepIn& in, StepOut& out) {
        if (hand_ == Hand::Off || !in.have_pad) return;
        if (hand_ == Hand::Nudge) {
            kept_.buttons |= in.pad.buttons;
            if (stick_out(in.pad)) { kept_.lx = in.pad.lx; kept_.ly = in.pad.ly; }
            if (hand_polls_ < kPolls || in.now_ms - hand_at_ < kNudgeMs) {
                ++hand_polls_;
                out.pad = PadState{};
                out.pad.rx = kNudge;
                return;
            }
            hand_ = Hand::Replay;
            hand_at_ = in.now_ms;
            hand_polls_ = 0;
        }
        out.pad.rx = out.pad.ry = 0.0f;
        out.pad.buttons |= kept_.buttons;
        if (!stick_out(in.pad) && stick_out(kept_)) { out.pad.lx = kept_.lx; out.pad.ly = kept_.ly; }
        if (++hand_polls_ >= kPolls && in.now_ms - hand_at_ >= kReplayMs) hand_ = Hand::Off;
    }

    bool     inside_ = false, armed_ = false, awake_ = false, anchored_ = false;
    bool     trig_down_ = false, owned_ = false, lmb_ = false, drag_ = false, down_sent_ = false;
    Uv       cursor_, press_, anchor_;
    double   last_ms_ = -1.0, pad_at_ = 0.0, mouse_at_ = -1.0, down_ms_ = 0.0, off_since_ = -1.0;
    uint16_t prev_buttons_ = 0;
    bool     prev_stick_ = false;
    float    scroll_ = 0.0f;
    Hand     hand_ = Hand::Off;
    double   hand_at_ = 0.0;
    int      hand_polls_ = 0;
    PadState kept_;
};

} // namespace halo::menupoint
