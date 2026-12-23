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
    bool      forced   = false;   // viewfadegate=0
    long long after_ms = 0;       // how long to stay on after a long stall
};

struct ViewFadeAnswer {
    ViewFadeCause cause = ViewFadeCause::None;   // None = off
    bool          hide_world_quads = false;      // the game has stopped long enough that our quads hang in the air
    // Black or a fade may be on the picture, which must then stay in one piece (hudsplit). A stall counts only once
    // it is longer than a hitch: this is on from 100 ms, and the HUD must not blink whenever a frame is late.
    bool covers() const { return cause != ViewFadeCause::None && (cause != ViewFadeCause::Stall || hide_world_quads); }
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
    // A stall this long was a load. What follows it (a held black, then a fade in) has no value of its own.
    static constexpr long long kLoadMs          = 1000;

    ViewFadeAnswer step(const ViewFadeInputs& in) {
        ViewFadeAnswer out;
        if (in.beat_ms != 0 && in.beat_ms != m_beat) {
            // The game thread ran again. A load can come in several stalls, so a further one inside the time
            // after the first keeps it going.
            const long long gap = m_beat != 0 ? in.beat_ms - m_beat : 0;
            if (gap >= kLoadMs || (gap >= kStallMs && in.beat_ms < m_after_until)) m_after_until = in.beat_ms + in.after_ms;
            m_beat = in.beat_ms;
        }
        const long long age   = in.beat_ms != 0 ? in.now_ms - in.beat_ms : 0;
        const long long limit = in.frontend ? kStallFrontendMs : (in.menu ? kStallMenuMs : kStallMs);
        const bool      stall = age > limit;
        out.hide_world_quads  = in.ready && !in.cutscene && stall && age > kHideMs;

        if (in.forced)                            out.cause = ViewFadeCause::Forced;
        else if (!in.ready || in.cutscene)        out.cause = ViewFadeCause::None;
        else if (stall)                           out.cause = ViewFadeCause::Stall;
        else if (in.frontend || in.menu)          out.cause = ViewFadeCause::None;
        else if (in.fade)                         out.cause = ViewFadeCause::Fade;
        else if (in.now_ms < m_after_until)       out.cause = ViewFadeCause::AfterStall;
        return out;
    }

private:
    long long m_beat = 0;
    long long m_after_until = 0;
};

} // namespace halo
