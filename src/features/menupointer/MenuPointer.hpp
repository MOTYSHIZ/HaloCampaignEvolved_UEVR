#pragma once

// POINT AND CLICK IN THE GAME'S OWN MENUS (menupointer, Stable, off by default).
//
// While one of the game's menus is up, the aiming hand's controller points at its screen: a ring shows where,
// the trigger clicks, holding it drags, and the right stick scrolls. The stick, the d-pad and the buttons drive
// the menu as they always did, and whichever was used last has it.
//
// THREE PARTS. The headset layer (XrLayer, xrlayer_menu_point_*) finds the game's screen in each frame, works
// out where the hand points and draws the ring. PointerLogic.hpp decides what a press or a move means. This
// file feeds one to the other on every poll of the pad and sends the game its mouse.
//
// THE MOUSE THE GAME SEES IS NOT THE PLAYER'S. Moves and clicks are messages posted to the game's own window,
// never system input, so they cannot land in another program. The game also asks Windows where the cursor is;
// while the pointer has the menu those questions, from the game's own code only, are answered with the
// pointer's place. The real cursor is neither moved nor read into the menu. That is also what lets it work
// with another window in front, together with telling the game it is the active app for as long as the
// menu is up. Nothing here depends on a game address: the four functions are found by name in the game's
// import table. If they are not there, the pointer works only with the game in front, and moves the real cursor.
//
// FEATURE menupointer. Hook slots: parse_key, game_tick_late, xinput_raw_pad, released, teardown. Table:
// kMenuPointerHooks. Plugin.cpp hands it the game window's messages (menupointer_on_message).

#include <cstdint>

struct HWND__;

namespace halo {

struct FeatureHooks;
extern const FeatureHooks kMenuPointerHooks;

// THE GAME WINDOW'S THREAD, every message. Remembers the window and whether the game was last told it is active.
void menupointer_on_message(HWND__* window, uint32_t msg, uint64_t wparam);

// ANY THREAD. A menu is up and the pointer is serving it: nothing else may write the pad's sticks. The game reads
// any stick as the player going back to the gamepad, and then drops the click in progress.
bool menupointer_has_menu();

} // namespace halo
