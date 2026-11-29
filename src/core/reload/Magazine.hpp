#pragma once

// THE GAME'S OWN MAGAZINE COUNT, READ THROUGH THE GAME'S OWN FUNCTION.
//
// UBlamWeaponComponent::GetMagazine returns FBlamWeaponMagazine: the rounds loaded and their
// maximum, the reserve and its maximum, the reload timer and the reloading / can-fire flags. The HUD
// cradle, the reticle readout and the Battle Rifle's on-gun counter all draw what this function
// returns, so it is the same number the player sees -- and the call, its parameter block and every
// field inside the returned struct are resolved by reflection by NAME. No address and no struct
// offset is written down here, so a game patch or the other store's binary can move them freely.
//
// It replaced a raw u16 read at a fixed offset into the Blam weapon object (the old `roundsoff`
// key), whose pointer was resolved on the sim thread from a published datum and could lag a weapon
// swap by a tick.
//
// GAME THREAD ONLY: the read is a ProcessEvent call. Measured at ~1 us a call (max ~54 us).
//
// FAILS CLOSED. If the function or one of the two count fields cannot be resolved, every read
// returns false, says so once in the log, and the reload code treats the count as unknown (the
// paths that used to need it stand down, as they did when the old offset read failed).

#include "uevr/API.hpp"

namespace halo {

struct MagazineRead {
    bool  ok = false;          // the call was made and the counts are sane
    bool  magazine = false;    // the weapon has a magazine at all (plasma weapons do not: max 0)
    int   loaded = 0;          // RoundsLoaded
    int   loaded_max = 0;      // RoundsLoadedMaximum
    int   reserve = 0;         // RoundsInventory: the rounds not loaded
    int   reserve_max = 0;     // RoundsInventoryMaximum
    float reload_timer = 0.0f; // ReloadTimer: seconds until the reload credits the rounds (counts down)
    bool  reloading = false;   // bReloading
    bool  can_fire = false;    // bCanFire: false for the whole of a reload
    int   result = -1;         // the GetResult out-parameter, as read (logged, not trusted)
};

// The weapon in the player's hands: the first-person weapon actor's own BlamWeapon component.
// nullptr when nothing is held or the rig has not reached the weapon actor.
uevr::API::UObject* magazine_held_component();

// One GetMagazine call on the held weapon's primary magazine. false = no weapon, no function, or a
// result that is not a magazine count (the out struct is then left at its defaults).
bool magazine_held(MagazineRead* out);

// The same read on any UBlamWeaponComponent.
bool magazine_read(uevr::API::UObject* blam_weapon_component, MagazineRead* out);

// ---- THE PRESENTED COUNT. While the manual reload manages the held weapon, every counter that reads
// GetMagazine through reflection -- the HUD cradle, the reticle readouts, the Battle Rifle's on-gun
// display -- is shown the player's own count: a post-hook on GetMagazine rewrites RoundsLoaded and
// RoundsInventory in the RESULT for the held weapon's components (matched by the weapon's Blam datum,
// so the first-person and the third-person actor's component alike). The game's own native callers
// never pass through ProcessEvent, so nothing the game decides changes; only what is drawn. Our own
// reads (magazine_read) are never rewritten.
//
// Game thread. on=false hands every counter back to the game. The hook is installed the first time
// presentation turns on and stays (it does nothing while off).
void magazine_present(bool on, int32_t datum, int loaded, int reserve);
bool magazine_presenting();
// Ask the counters to redraw now: each of the held weapon's components broadcasts its own
// rounds-changed events (OnRoundsLoadedChanged_BP, OnRoundsInventoryChanged_BP) to whatever is bound
// to them (components=true), and the HUD cradle and reticle run their own refresh events. Game
// thread. Returns the number of handlers that ran.
int  magazine_present_refresh(bool components);
// Tint the HUD's ammo cradle amber while the gun holds rounds but nothing is chambered (true), white
// otherwise. On change only; game thread.
void magazine_hud_tint(bool warn);
// Game thread, every tick (acts every 500 ms): the cradle's reserve number in the rounds' colour and opacity, scaled by
// `scale` (hudreservescale); 0 puts back what the game drew.
void magazine_hud_reserve_tick(float scale);

} // namespace halo
