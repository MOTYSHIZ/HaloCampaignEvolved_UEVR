#pragma once

// THE GAME'S GAMEPAD READS MUST REACH UEVR. UEVR turns the VR controllers into a gamepad inside its hook on
// XInputGetState, and everything this mod does with buttons and sticks runs from there. UEVR hooks the address
// GetProcAddress returns. An overlay (Epic's does) can make that its own wrapper, and a game that looked the function
// up before the overlay loaded calls the real one: UEVR's hook is in, reports success, and is never called.
//
// The repair is to point the game's own import at the address UEVR hooked, which is what the game would hold had it
// looked the function up later. No hook of ours is added, so each read still passes through UEVR exactly once, and
// other programs' reads are untouched. Only the pointer's value changes, and the module it then names is kept loaded, so
// it stays valid if this plugin unloads. Runs whatever the mod's own switches say: it repairs UEVR's input, not ours.

#include <cstdint>

namespace halo {

// Game thread, every tick; does its work once a second. `pad_calls` = how often UEVR has called our gamepad callback,
// `in_play` = the player is past the main menu.
void pad_route_tick(uint32_t pad_calls, bool in_play);

} // namespace halo
