// VR controls independent of the game's controller layout -- the plugin half (MCC VR parity).
//
// Every VR control reaches the game as a pad button chosen for the game's DEFAULT controller
// layout. This reads the layout the game actually applied (by reflection, so it reads the same on
// the Steam and the Game Pass build) and re-sends each finished pad state in the player's layout,
// so a player on another preset, or with swapped actions, keeps the same VR controls and the menu's
// Controls labels stay true. The translation itself is core/ControlsLayoutLogic.hpp.

#pragma once

#include <cstdint>

namespace halo {

// Game thread, config-poll cadence (~2 s), never per frame. Re-reads the applied mappings only when
// they change (one pass over the array comparing pointers and name indices otherwise), republishes
// the translation, and writes data\halo_vr_layout.txt for the menu when the result changes.
void controls_layout_tick();

// XInput hook thread. Re-expresses the finished pad state, written for the default layout, in the
// player's layout. `seated` = stick mode (a seat, a cutscene, death, a load), where the vehicle-only
// actions count too. Does nothing when vrmapping=0, when the layout is the default one, or before a
// layout has been read.
void controls_layout_apply(bool seated, uint16_t& buttons, uint8_t& left_trigger, uint8_t& right_trigger);

} // namespace halo
