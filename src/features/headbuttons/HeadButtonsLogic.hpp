#pragma once

// LEFT Y AND LEFT X PRESSED AT THE HEAD: the timing, and nothing else (see HeadButtons.hpp). Plain arithmetic on
// what the caller hands in, so it is checked without a game.

namespace halo {

// A press belongs to the head from its first moment to its release, wherever the hand goes meanwhile; a press that
// began elsewhere never does. So the hand's place is asked for only when the button goes down.
struct HeadPress {
    bool was = false, own = false;
    template <typename AtHead> bool begins(bool down, bool allowed, AtHead at_head) {
        const bool edge = down && !was;
        was = down;
        if (edge) own = allowed && at_head();
        return edge && own;
    }
};

// THE SCOREBOARD BUTTON, held for as long as Y is. It waits a moment first, because Y may be the first half of
// Y+B, which pauses; a tap shorter than the wait still counts. And it stays down long enough to be seen.
struct ScoreButton {
    static constexpr unsigned long long kWaitMs = 120, kLeastMs = 150;
    struct Out { bool began = false, eat = false, down = false; };

    // `chord`: Y+B has taken this Y.
    template <typename AtHead> Out step(unsigned long long now, bool y, bool allowed, bool chord, AtHead at_head) {
        Out o;
        if (press.begins(y, allowed && !chord, at_head)) {
            o.began = true;
            live = true;
            shown = false;
            since = now;
        }
        if (!live) return o;
        if (chord) { live = false; return o; }         // the chord keeps both buttons from the game itself
        if (!shown && (!y || now - since >= kWaitMs)) { shown = true; since = now; }
        o.eat = y;
        o.down = shown && (y || now - since < kLeastMs);
        if (!y && !o.down) live = false;
        return o;
    }

private:
    HeadPress press;
    bool live = false, shown = false;
    unsigned long long since = 0;                      // of the press, then of the button going down
};

} // namespace halo
