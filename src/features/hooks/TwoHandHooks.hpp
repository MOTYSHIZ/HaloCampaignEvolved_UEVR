#pragma once

// HOOK POINTS IN palettearm/TwoHand.cpp. Definitions: src/features/FeatureList.cpp.

namespace halo {

// TwoHandHold::update (game thread), the latch: true = the support hand may not acquire a NEW hold -- it is
// inside a live rack zone of the reload engine, holds a magazine or a shell, or a reload calibration owns
// its grip; an existing hold keeps.
bool features_two_hand_support_blocked();
// TwoHandHold::update (game thread), the grab window: true = a grip older than the window may still latch a new hold --
// the support hand just finished a pump stroke and is still closed on the pump (the reload engine hands it over).
bool features_two_hand_handover();

} // namespace halo
