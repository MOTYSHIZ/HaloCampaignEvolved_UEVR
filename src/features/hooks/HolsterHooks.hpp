#pragma once

// HOOK POINTS IN Holster.cpp. Definitions: src/features/FeatureList.cpp.

#include "Math.hpp"                       // Vec3
#include "uevr/API.hpp"
#include "core/host/HolsterState.hpp"   // HALO_HOLSTER_STATE_BRIDGE

namespace halo {

enum class HolsterSlot : int;   // Holster.hpp

// holster_reset (game thread), right after the body yaw re-init and before markers_hide_all().
void features_holster_reset();

// holster_update (game thread), in the grenade marker spawn gate: the sweep period in ticks (120
// unless a feature backs it off).
unsigned features_holster_mesh_sweep_period();

// holster_update (game thread), right after a grenade mesh sweep picked its stand-ins: mf is the frag
// mesh the markers will use (null = the sweep found none).
void features_holster_mesh_swept(const void* mf);

// holster_update (game thread), right after the weapon hide reconciliation and before the tick's own
// release edge, with the pouch each hand is in and the hand and head poses.
void features_holster_before_release(HolsterSlot zone_g, HolsterSlot zone_p,
                                     const Vec3& pos, const Vec3& gpos, const Vec3& hpos);

// holster_update (game thread), a pouch or hand marker just spawned, before it is kept.
void features_holster_marker_spawned(uevr::API::UObject* marker);
// holster_update (game thread), the tick's release edge: true = the release is too slow to throw.
bool features_holster_throw_too_slow(float peak_speed);
// holster_update (game thread), the release log's put-back text.
const char* features_holster_putback_text(const char* his_text, bool in_pouch);

// ---- THE RELOAD ENGINE'S BELT MAGAZINE (core/reload), game thread.
// mag_mesh_for_weapon, first: the weapon's own magazine component (writes rank 4), or null.
uevr::API::UObject* features_holster_mag_mesh(int* out_rank);
// holster_update, the belt magazine block: the belt point for the weapon in hand (the author's offset in).
Vec3 features_holster_mag_belt_point(const Vec3& his_offset);
float features_holster_mag_belt_radius(float his_radius);   // the belt magazine's grab reach, metres
// The same block: the belt magazine's turn from its plain hang (identity without the manual reload).
Quat features_holster_mag_belt_quat();
// The same block, during the belt-spot calibration: the carried magazine's pose (reload_engine_cal_belt_carry).
bool features_holster_cal_belt_carry(const Vec3& hand_w, const Quat& hand_q, const Vec3& belt_w, const Quat& belt_q,
                                     const Quat& plain_q, const Vec3& anchor, float yaw_cos, float yaw_sin,
                                     const Vec3& hpos, Vec3* out_w, Quat* out_q);
// holster_update, right after the belt magazine's grab distance is measured: one evidence line. Both sides
// of that distance are the author's BODY frame and must stay so (the hand, his belt offset, his anchor and
// his body yaw's cos/sin in).
void features_holster_mag_zone_measured(float dist_m, const Vec3& hand_body, const Vec3& belt_body,
                                        const Vec3& anchor, float yaw_cos, float yaw_sin);
// The fetch hand in the belt's body frame, for the stow test: while a magazine is in the hand, and while a zone is calibrated.
void features_holster_mag_stow_measured(const Vec3& hand_body, const Vec3& anchor, float yaw_cos, float yaw_sin);
// holster_update, the magazine mesh pick, after the resurvey guard: true = re-arm it (every candidate is dead).
bool features_holster_mag_cands_stale(int rank);
// mag_mesh_for_weapon's caller, in place of the author's key comparison: whether to pick again this
// tick (a key change, this reload's first tick, or a ~250 ms retry while the pick is provisional).
bool features_holster_mag_repick(const char* wk, const char* stored);
// The same caller: may this pick go on the marker at all? The rank passed in is the author's survey rank.
bool features_holster_mag_pick_use(const char* wk, uevr::API::UObject* mesh, int rank);
// The same caller: may it LATCH for this weapon key? Only the weapon's own magazine or its named asset may.
bool features_holster_mag_pick_final(uevr::API::UObject* mesh, int rank);
// The same caller, in place of the author's "rank < 3": whether to re-run his name survey.
bool features_holster_mag_resurvey(int rank);
// holster_update, the magazine marker block: the belt shows (and the grab zone tests) the weapon's pouch
// while the gesture is IDLE, because a weapon loaded by the shell has no magazine to drop first.
bool features_holster_pouch_open();
// A magazine waits on the belt (false only when the manual reload counts the player out of ammunition).
bool features_holster_belt_stocked();
// A reload calibration owns the off hand's grip (game thread): nothing else may act on it.
bool features_off_grip_owned();
// Which reload calibration runs: 0 none, 1 the magazine in the hand (drawn as held), 2 the belt spot (drawn).
int  features_reload_cal_mode();
// holster_update, the last statement of the magazine marker block: nothing but the weapon in hand's own
// magazine may be visible on it.
void features_holster_mag_drawn(uevr::API::UObject* m, bool wanted);
// holster_update, the magazine in hand, in place of the placement: true = placed (in-hand tuning, the slide
// into the well, the render anchor).
bool features_holster_mag_in_hand(uevr::API::UObject* m, const Vec3& gpos, const Vec3& hpos, float pitchr, float yawr, float rollr);

} // namespace halo
