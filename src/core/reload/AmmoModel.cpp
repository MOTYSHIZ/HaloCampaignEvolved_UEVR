#include "core/reload/AmmoModel.hpp"

namespace halo::ammo {

namespace {
int clamp0(int v) { return v < 0 ? 0 : v; }
int min2(int a, int b) { return a < b ? a : b; }
// How many rounds this weapon's chamber holds: 0 without one.
int chamber_cap(const Traits& t) { return t.chamber ? (t.chamber_rounds > 1 ? t.chamber_rounds : 1) : 0; }
// Fill the chamber from the magazine, up to what it holds.
void top_up(Record& r) {
    if (!r.mag_in) return;
    const int want = chamber_cap(r.traits) - r.chamber;
    const int n = min2(want, r.mag);
    if (n > 0) { r.mag -= n; r.chamber += n; }
}
} // namespace

Record* Model::find_or_make(uint32_t id, bool* made) {
    *made = false;
    for (auto& r : recs_) if (r.used && r.id == id) return &r;
    Record* oldest = nullptr;
    for (auto& r : recs_) {
        if (!r.used) { oldest = &r; break; }
        if (oldest == nullptr || r.touched < oldest->touched) oldest = &r;
    }
    // Every slot taken: the least recently held weapon gives its slot up. Sixteen guns is far more
    // than a player carries; the rest were dropped long ago.
    *oldest = Record{};
    oldest->used = true;
    oldest->id = id;
    *made = true;
    return oldest;
}

void Model::sample(uint32_t id, const Sim& sim, const Traits& traits) {
    last_shots_ = 0; last_unbacked_ = 0;
    sim_ = sim;
    ++clock_;
    bool made = false;
    Record* r = find_or_make(id, &made);
    const bool returning = r != held_;
    r->touched = clock_;
    r->traits = traits;
    r->capacity = sim.capacity;
    if (r->traits.feed == Feed::PerRound) r->mag_in = true;
    // A chamber holding fewer than before (none at all, or the table edited live): what no longer fits goes back to the
    // magazine -- the one that is out, while it is out, so the rounds come back with it rather than vanishing when its
    // seat recounts the gun from what it held.
    if (r->chamber > chamber_cap(r->traits)) {
        const int extra = r->chamber - chamber_cap(r->traits);
        if (r->mag_in) r->mag += extra; else r->dropped += extra;
        r->chamber = chamber_cap(r->traits);
    }
    if (made) {
        // First sight: the gun as the game has it.
        r->chamber = min2(clamp0(sim.loaded), chamber_cap(r->traits));
        r->mag = clamp0(sim.loaded - r->chamber);
        r->mag_in = true;
    } else if (!returning && r->last_loaded >= 0 && sim.loaded < r->last_loaded) {
        fire(*r, r->last_loaded - sim.loaded);
    }
    r->last_loaded = sim.loaded;
    held_ = r;
}

void Model::fire(Record& r, int shots) {
    for (int i = 0; i < shots; ++i) {
        if (!r.traits.chamber) {
            // Straight from the magazine.
            if (r.mag_in && r.mag > 0) { --r.mag; ++last_shots_; }
            else ++last_unbacked_;
        } else if (r.chamber > 0) {
            // The round goes from the chamber; a self-loader brings the next one up behind it, so a burst weapon keeps
            // its burst in the gun until the magazine runs dry. A pump or bolt leaves the chamber empty for the rack.
            // (One round at a time either way: a manual chamber holding a burst gives one per shot until it is racked.)
            if (r.traits.cycle == Cycle::Manual) --r.chamber;
            else { --r.chamber; top_up(r); }
            ++last_shots_;
        } else if (r.mag_in && r.mag > 0) {
            // The game fired a round the trigger gate should have held back: it was still one of ours.
            --r.mag;
            ++last_shots_;
        } else {
            ++last_unbacked_;   // floored: a burst past our last round
        }
    }
}

void Model::release_held() { held_ = nullptr; last_shots_ = 0; last_unbacked_ = 0; }

bool Model::drop_mag() {
    if (held_ == nullptr || held_->traits.feed != Feed::Magazine || !held_->mag_in) return false;
    held_->mag_in = false;
    held_->dropped = held_->mag;
    held_->mag = 0;
    return true;
}

bool Model::reseat_dropped() {
    if (held_ == nullptr || held_->traits.feed != Feed::Magazine || held_->mag_in) return false;
    Record& r = *held_;
    r.mag_in = true;
    // Never more than the gun or the ammo can hold now: rounds fired in the meantime came from the
    // chamber, and a burst past ours took the shown reserve down with it.
    r.mag = clamp0(min2(r.dropped, min2(r.capacity - r.chamber, total() - r.chamber)));
    r.dropped = 0;
    if (r.traits.chamber && r.traits.chamber_on_seat && r.chamber == 0) top_up(r);
    return true;
}

bool Model::seat_mag(bool from_game) {
    if (held_ == nullptr || held_->traits.feed != Feed::Magazine || held_->mag_in) return false;
    Record& r = *held_;
    r.mag_in = true;
    r.dropped = 0;
    r.mag = clamp0(min2(r.capacity - r.chamber, total() - r.chamber));
    if (from_game) r.mag = clamp0(min2(r.mag, sim_.loaded - r.chamber));
    if (r.traits.chamber && r.traits.chamber_on_seat && r.chamber == 0) top_up(r);
    return true;
}

bool Model::rack_eject(bool lose) {
    if (held_ == nullptr) return false;
    Record& r = *held_;
    if (!r.traits.chamber || r.chamber <= 0) return false;
    --r.chamber;
    if (lose) ++r.lost;   // otherwise the total is unchanged: the round is shown back in the reserve
    top_up(r);   // the next round from the magazine, if it is in
    return true;
}

int Model::total() const {
    const int t = sim_.loaded + sim_.reserve - (held_ != nullptr ? held_->lost : 0);
    return t < 0 ? 0 : t;
}

bool Model::rack() {
    if (held_ == nullptr) return false;
    Record& r = *held_;
    if (r.chamber >= chamber_cap(r.traits) || !r.mag_in || r.mag <= 0) return false;
    top_up(r);
    return true;
}

Insert Model::insert_round() {
    if (held_ == nullptr) return Insert::NoWeapon;
    Record& r = *held_;
    if (r.traits.feed != Feed::PerRound) return Insert::NotPerRound;
    const int ours = r.mag + r.chamber;
    if (ours >= r.capacity) return Insert::Full;
    if (shown_reserve() <= 0) return Insert::NoReserve;
    if (ours >= sim_.loaded) return Insert::Wait;
    ++r.mag;
    return Insert::Accepted;
}

void Model::clamp_to_game() {
    if (held_ == nullptr) return;
    Record& r = *held_;
    int over = (r.mag + r.chamber) - clamp0(sim_.loaded);
    while (over > 0 && r.mag > 0) { --r.mag; --over; }
    while (over > 0 && r.chamber > 0) { --r.chamber; --over; }
}

void Model::forget_all() {
    for (auto& r : recs_) r = Record{};
    held_ = nullptr;
    last_shots_ = 0; last_unbacked_ = 0;
}

int Model::loaded() const { return held_ != nullptr ? held_->mag + held_->chamber : 0; }

int Model::shown_reserve() const { return held_ != nullptr ? clamp0(total() - loaded()) : 0; }

int Model::behind() const { return held_ != nullptr ? clamp0(loaded() - sim_.loaded) : 0; }

bool Model::trigger_ok() const {
    if (held_ == nullptr || sim_.loaded < loaded()) return false;
    return held_->traits.chamber ? held_->chamber > 0 : (held_->mag_in && held_->mag > 0);
}

bool Model::game_can_reload() const {
    return held_ != nullptr && sim_.loaded < sim_.capacity && sim_.reserve > 0;
}

} // namespace halo::ammo
