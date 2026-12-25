#pragma once

// LEFT Y AT THE HEAD = SCOREBOARD, LEFT X AT THE HEAD = VOICE ON/OFF (scorehead, voicehead), as in the MCC VR mod.
//
// SCOREBOARD. While Y is held the pad's View (Back) button is down. That is the game's own scoreboard button, and
// the one MJOLNIR's scoreboard reads. pausehead=1, the older use of the same press, wins over it.
//
// VOICE. The game's voice chat is push to talk, and no pad button of the default layout is bound to it. One press
// calls the voice subsystem's own "push to talk pressed", the next one "released", so nothing has to be held. It is
// let go by itself in the main menu.
//
// Neither press does its usual job. Not in menus or the main menu. The distance is the head d-pad's (dpadheadcm).
//
// Hook slots: parse_key, xinput_raw_pad (X, before the rebind that gives it to the equipment), game_tick_late.
// The scoreboard half is called from the XInput hook after the Y+B block, which has the first claim on Y.

#include "features/FeatureHooks.hpp"

namespace halo {

extern const FeatureHooks kHeadButtonsHooks;

// XINPUT HOOK, after the pause blocks. `raw_buttons`: the physical pad. `chord`: Y+B has taken this Y.
void headbuttons_xinput_score(_XINPUT_STATE* state, unsigned short raw_buttons, bool chord);

// XINPUT HOOK. When that button's press at the head last began (GetTickCount64, 0 = never): what left X or left Y does
// in a vehicle seat stands down for it.
unsigned long long headbuttons_last_x();
unsigned long long headbuttons_last_y();

} // namespace halo
