#pragma once

// WHEN THE EDGE OF THE GAME'S 2D PICTURE MAY BE CARRIED OVER THE WHOLE VIEW (see ViewFade.hpp).
//
// Only while that edge can hold nothing but a black screen or a fade. The rest of the time it can hold menu
// art or a coloured screen effect, which must not be spread around the room.
//
// Plain arithmetic on what the caller hands in: no engine, no game, no project includes, so
// apilayer/test/LayerSelfTest.cpp checks it without a game. One caller, one thread (the XR submit thread).

namespace halo {

enum class ViewFadeCause { None, Stall, Fade, AfterStall, Forced };

struct ViewFadeInputs {
    long long now_ms   = 0;
    long long beat_ms  = 0;       // the game thread's last sign of life; 0 = none yet
    bool      ready    = false;   // a player controller has existed: before that it is the game starting up
    bool      frontend = false;   // the main menu's level
    bool      menu     = false;   // a menu of the game's is open
    bool      cutscene = false;   // a flat cutscene mode is on
    bool      fade     = false;   // a fade value of the game's is above zero
    float     level    = 0.0f;    // that value, 0..1
    bool      forced   = false;   // viewfadegate=0
    long long load_ms  = 0;       // when the last load ended (ViewFadeLoad); 0 = none, or nothing is left of it
    long long after_ms = 0;       // how long to stay on after that at most
};

struct ViewFadeAnswer {
    ViewFadeCause cause = ViewFadeCause::None;   // None = off
    bool          hide_world_quads = false;      // the game has stopped long enough that our quads hang in the air
    // Black or a fade may be on the picture, which must then stay in one piece (hudsplit). A stall counts only once
    // it is longer than a hitch: this is on from 100 ms, and the HUD must not blink whenever a frame is late.
    bool covers() const { return cause != ViewFadeCause::None && (cause != ViewFadeCause::Stall || hide_world_quads); }
    bool          black = false;                 // the picture is black, not part way through a fade, as far as can be told
};

// THE TIME AFTER A LOAD. The game can go on showing its loading screen, or hold black, for seconds after it runs
// again, and neither has a value to read. Damage flashes reach the picture's edge too, so this time must not run
// on into play: only a stall of a load's length starts it, and a fade of the game's that has run out ends it.
//
// Fed by the thread whose stalls they are, the game's: frames that stop reaching the headset are not a load.
class ViewFadeLoad {
public:
    static constexpr long long kLoadMs   = 1000;
    static constexpr float     kFadeLive = 0.001f;

    // The game ran again after `gap` ms.
    void ran(long long now, long long gap) {
        if (gap < kLoadMs) return;
        m_ended = now;
        m_part  = false;
    }
    // The game's fade value now, 0..1. Only one seen part way is a fade that ran: a value held at 1 through a load
    // and then set to 0 is a new level starting over, perhaps with the loading screen still up.
    void fade(float v) {
        if (m_ended == 0) return;
        if (v > 0.05f && v < 0.95f) m_part = true;
        else if (m_part && !(v > kFadeLive)) m_ended = 0;
    }
    long long ended() const { return m_ended; }   // 0 = no load, or its time is over

private:
    long long m_ended = 0;
    bool      m_part  = false;
};

class ViewFadeGate {
public:
    // How old the heartbeat may get. In play the picture's edge is transparent, so a plain hitch arming this
    // changes nothing on screen, and a short limit gets the black out early in a load. With a menu open the
    // edge can be dimmed or hold menu art, so it takes a stall no ordinary hitch reaches.
    static constexpr long long kStallMs         = 100;
    static constexpr long long kStallMenuMs     = 250;
    static constexpr long long kStallFrontendMs = 500;
    // Our own quads go only when the game has really stopped: a reticule that blinks on a hitch is worse.
    static constexpr long long kHideMs          = 250;
    // How long it stays on once the last cause has ended. The game's 2D picture is behind the values read here: at
    // the end of a load its black was still up when the fade value reached zero, and gone within a quarter second.
    // This is twice that, and still short, since a damage flash in it is spread over the view.
    static constexpr long long kTailMs          = 500;
    static constexpr float     kBlack           = 0.95f;   // of the fade value: an overlap cannot be seen from here on

    ViewFadeAnswer step(const ViewFadeInputs& in) {
        ViewFadeAnswer out = now(in);
        if (out.cause != ViewFadeCause::None) {
            // A hitch too short for a black screen gets no tail, and does not cut short one that is running.
            const bool hitch = out.cause == ViewFadeCause::Stall && in.now_ms - in.beat_ms <= kHideMs;
            // A load and the time after it are black unless a value says otherwise: 0 there means nobody is fading.
            const bool part = in.level > ViewFadeLoad::kFadeLive && in.level < kBlack;
            out.black = !hitch && !part && (out.cause != ViewFadeCause::Forced || in.level >= kBlack);
            if (!hitch) {
                m_last       = out.cause;
                m_tail_until = out.cause == ViewFadeCause::Forced ? 0 : in.now_ms + kTailMs;
            }
        } else if (!in.ready || in.cutscene || in.frontend || in.menu) {
            m_tail_until = 0;            // the picture's edge can hold menu art there
        } else if (in.now_ms < m_tail_until) {
            out.cause = m_last;          // only a cause itself sets m_tail_until, so the tail cannot renew itself
        }
        return out;
    }

private:
    static ViewFadeAnswer now(const ViewFadeInputs& in) {
        ViewFadeAnswer out;
        const long long age   = in.beat_ms != 0 ? in.now_ms - in.beat_ms : 0;
        const long long limit = in.frontend ? kStallFrontendMs : (in.menu ? kStallMenuMs : kStallMs);
        const bool      stall = age > limit;
        out.hide_world_quads  = in.ready && !in.cutscene && stall && age > kHideMs;

        if (in.forced)                            out.cause = ViewFadeCause::Forced;
        else if (!in.ready || in.cutscene)        out.cause = ViewFadeCause::None;
        else if (stall)                           out.cause = ViewFadeCause::Stall;
        else if (in.frontend || in.menu)          out.cause = ViewFadeCause::None;
        else if (in.fade)                         out.cause = ViewFadeCause::Fade;
        else if (in.load_ms != 0 && in.now_ms - in.load_ms < in.after_ms) out.cause = ViewFadeCause::AfterStall;
        return out;
    }

    ViewFadeCause m_last       = ViewFadeCause::None;
    long long     m_tail_until = 0;
};

} // namespace halo
