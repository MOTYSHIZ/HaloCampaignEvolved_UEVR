#pragma once

// THE PLAYER'S OWN AMMUNITION: what the VR player's gun holds, kept apart from what the game holds.
//
// The manual reload cannot stop the game's own reload (the game reloads by itself a moment after the
// last round, and nothing at the input level prevents it), so the game is let run AHEAD and the
// player's gun is counted here instead: a magazine (in or out) and a chamber, or for a weapon loaded
// one round at a time, a tube and a chamber. The trigger is held back on this count and every counter
// shows it. Nothing here writes the game: the game only ever sees the trigger and the reload button.
//
// Rules (from the presented-ammo plan):
//   * Ours = magazine + chamber (tube + chamber). The game counts no chamber, so ours <= the weapon's
//     capacity (the game's RoundsLoadedMaximum) always.
//   * Total ammunition is the game's (loaded + reserve), less the rounds the player has thrown out of
//     this gun by racking it with one chambered when that costs ammunition (rack_eject(true), below).
//     What the player is shown: loaded = ours, reserve = total - ours. Ammo is never created, and lost
//     only by that eject; rounds the game has loaded and the player has not are shown as still in reserve.
//   * A rack with a round chambered EJECTS it (rack_eject; the setting rackeject): it leaves the gun and
//     the next round comes up from the magazine if it is in. One round per rack, a burst chamber too.
//     By default it goes back to the reserve (shown there, as any round the gun does not hold); with
//     `lose` (rackejectlose) it is gone for good -- the game still counts it, so the record keeps it as
//     `lost` and takes it off the total.
//   * A shot is the game's loaded count falling. Each round fired takes the chambered round, and on a
//     self-loading weapon the next one comes up from the magazine. A round the game fires that ours
//     does not have (a Battle Rifle burst from one chambered round) floors at 0.
//   * The game reloading by itself changes nothing here: ours did not move, so the shown reserve does
//     not either.
//   * A seated magazine is counted at once even if the game has not finished its own reload; the
//     game is then BEHIND (behind() > 0) and the trigger waits for it (trigger_ok()).
//   * Rounds go in one at a time only as fast as the game has loaded them: a round inserted ahead of
//     the game waits (insert_round() == Insert::Wait) instead of being counted.
//   * A weapon seen for the first time is taken as the game has it: magazine in, chambered.
//
// PURE: no game, engine or plugin includes, no heap, no clock. Records are keyed by the weapon's
// identity (the Blam datum) so each gun keeps its own state across swaps. Not thread-safe: one owner
// (the game thread). Tested out of tree by Scripts\Verify-AmmoModelStandalone.ps1.

#include <cstdint>

namespace halo::ammo {

// One read of the game's magazine (the GetMagazine numbers that matter here).
struct Sim {
    int  loaded = 0;        // RoundsLoaded
    int  reserve = 0;       // RoundsInventory
    int  capacity = 0;      // RoundsLoadedMaximum
    bool reloading = false; // bReloading
};

// How the weapon feeds and cycles.
enum class Feed : uint8_t {
    Magazine,   // a detachable magazine: drop it, seat a fresh one
    PerRound,   // a tube loaded one round at a time (the shotgun); never out
};
enum class Cycle : uint8_t {
    Auto,       // self-loading: after a shot the next round comes up from the magazine
    Manual,     // pump or bolt: after a shot the chamber stays empty until a rack
};
struct Traits {
    Feed  feed = Feed::Magazine;
    Cycle cycle = Cycle::Auto;
    // Seating a magazine also chambers a round when the chamber is empty. True wherever the player
    // has no rack to do it (no rack feature, or a weapon without a rack part).
    bool  chamber_on_seat = true;
    // The weapon has a chamber at all. False = it fires straight from the magazine: the chamber stays 0, a shot
    // takes a round from the magazine, and with the magazine out nothing fires (halo_vr_reloads.json "chamber").
    bool  chamber = true;
    // How many rounds the chamber holds (a burst weapon keeps its burst). Used only with `chamber`.
    int   chamber_rounds = 1;
};

enum class Insert : uint8_t {
    Accepted,     // the round is in
    Wait,         // the game has not loaded that many yet: hold the round at the port
    Full,         // ours is at the weapon's capacity
    NoReserve,    // nothing left to load
    NotPerRound,  // this weapon loads by magazine
    NoWeapon,     // nothing held
};

struct Record {
    uint32_t id = 0;
    bool     used = false;
    bool     mag_in = true;
    int      mag = 0;        // rounds in the magazine (tube shells on a per-round weapon)
    int      dropped = 0;    // rounds in the magazine that last came out (reseat_dropped puts them back)
    int      lost = 0;       // rounds ejected by racking with `lose` (rack_eject): still in the game's count, gone from the player's
    int      chamber = 0;    // 0 or 1
    int      capacity = 0;   // the game's RoundsLoadedMaximum, last seen
    Traits   traits{};
    int      last_loaded = -1;   // the game's loaded count at the last sample of this weapon
    uint32_t touched = 0;        // sample counter at the last use, for eviction
};

class Model {
public:
    static constexpr int kRecords = 16;

    // The held weapon, once per tick. id = its identity (never 0 for a real weapon). Selects or
    // creates the record and accounts the shots since the last sample of the same weapon. A weapon
    // coming back into the hands is NOT charged for anything that changed while it was away.
    void sample(uint32_t id, const Sim& sim, const Traits& traits);
    // Nothing usable in the hands (unarmed, a vehicle, a weapon with no magazine).
    void release_held();

    // ---- what the player's hands do to the held weapon. Each returns false when it does nothing.
    bool drop_mag();          // a magazine weapon with its magazine in: out it comes, its rounds back to the shown reserve
    // A magazine weapon with its magazine out: a fresh one goes in. `from_game`: the game has already loaded
    // this magazine (its reload ran while the magazine was out), so it holds what the game counts -- less a
    // chambered round the game fired since -- rather than a full one the game would then reload again for.
    bool seat_mag(bool from_game = false);
    bool reseat_dropped();    // the magazine that came out goes back in as it was (a cancelled reload)
    bool rack();              // an empty chamber with a round behind it: chamber it
    // A rack with a round chambered (a weapon with a chamber): that round is ejected, and the next comes up from the
    // magazine if it is in. `lose`: the round is lost for good; otherwise it is back in the reserve. False = nothing
    // chambered (rack() is the rack for that).
    bool rack_eject(bool lose = false);
    Insert insert_round();    // a per-round weapon: one round into the tube

    // The game is behind and will not catch up (a co-op host correction, a reload that never ran):
    // take the game's count as ours.
    void clamp_to_game();
    void forget_all();        // death, level load, the feature switched off

    // ---- reads (the held weapon; all 0 / false with nothing held)
    bool has_held() const { return held_ != nullptr; }
    int  loaded() const;          // ours: what the counters show as loaded
    int  shown_reserve() const;   // total - ours, never below 0
    int  behind() const;          // how far the game's loaded count is under ours (0 = level or ahead)
    bool trigger_ok() const;      // a round to fire (chambered, or in the magazine of a weapon without a chamber), and the game has every round we count
    bool mag_in() const { return held_ != nullptr && held_->mag_in; }
    int  mag() const { return held_ != nullptr ? held_->mag : 0; }
    int  dropped() const { return held_ != nullptr ? held_->dropped : 0; }   // rounds in the magazine that last came out
    int  chamber() const { return held_ != nullptr ? held_->chamber : 0; }
    // The game would reload if asked: it is short of its capacity and has reserve to load from.
    bool game_can_reload() const;
    // Shots the last sample charged to ours, and the rounds the game fired past ours (floored).
    int  last_shots() const { return last_shots_; }
    int  last_unbacked() const { return last_unbacked_; }

    const Record* held_record() const { return held_; }

private:
    Record* find_or_make(uint32_t id, bool* made);
    void    fire(Record& r, int shots);
    int     total() const;   // the game's loaded + reserve, less this gun's lost rounds

    Record   recs_[kRecords]{};
    Record*  held_ = nullptr;
    Sim      sim_{};
    uint32_t clock_ = 0;
    int      last_shots_ = 0, last_unbacked_ = 0;
};

} // namespace halo::ammo
