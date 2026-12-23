#pragma once

// WHEN THE HUD MAY BE SHOWN IN PARTS (see HudSplit.hpp).
//
// Only in play. A menu, a loading screen or a fade fills the whole 2D picture and must stay one piece. The flat
// cutscene modes and the Aim Frame are the API layer's to refuse: it knows the mode of the very frame.
//
// Plain arithmetic on what the caller hands in: no engine, no game, no project includes, so
// apilayer/test/LayerSelfTest.cpp checks it without a game.

namespace halo {

enum class HudSplitState { Off, On, Forced, Frontend, Menu, Cutscene, Stopped, Fade };

struct HudSplitInputs {
    bool      wanted   = false;   // a height is not zero, or was until a moment ago
    bool      forced   = false;   // hudsplitgate=0
    long long now_ms   = 0;
    long long beat_ms  = 0;       // the game thread's last sign of life; 0 = none yet
    bool      frontend = false;   // the main menu's level, or its screen still held in place
    bool      menu     = false;   // a menu of the game's is open
    bool      cutscene = false;   // a flat cutscene mode is on
    bool      fade     = false;   // the frame round the black screens is in this frame
};

// A heartbeat older than this is a load, or a hitch in which the HUD does not move anyway.
constexpr long long kHudSplitStoppedMs = 150;

inline HudSplitState hudsplit_state(const HudSplitInputs& in) {
    if (in.forced)   return HudSplitState::Forced;
    if (!in.wanted)  return HudSplitState::Off;
    if (in.fade)     return HudSplitState::Fade;
    if (in.beat_ms == 0 || in.now_ms - in.beat_ms > kHudSplitStoppedMs) return HudSplitState::Stopped;
    if (in.frontend) return HudSplitState::Frontend;
    if (in.menu)     return HudSplitState::Menu;
    if (in.cutscene) return HudSplitState::Cutscene;
    return HudSplitState::On;
}

inline bool hudsplit_shows(HudSplitState s) { return s == HudSplitState::On || s == HudSplitState::Forced; }

} // namespace halo
