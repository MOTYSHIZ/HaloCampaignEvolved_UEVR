// ============================================================================================
// LINE TRACE -- put the reticule on the surface you are about to hit, not at a guessed distance.
//
// WHY THIS EXISTS
//   The reticule is a WORLD-SPACE object. A world marker at a FIXED distance along the aim ray only
//   lines up with the impact point when viewed from the origin the shot leaves. In VR your eye is
//   not there and does not stay put: UEVR moves the rendered eye with your physical head while the
//   game camera stays where the simulation put it. Step 30 cm and a marker at 5 m appears to shift
//   by atan(0.30 / 5) ~ 3.4 degrees against a shot that has not moved -- measured in-headset, and
//   it clears exactly on a play-area reset, which is the tell.
//
//   No distance is right, which is why the shipped profile carries two hand-tuned ones (5 m on
//   foot, 22 m seated) and both are still wrong at any other range. Placing the marker on the
//   TRACED HIT removes the free parameter: the marker is on the surface, so it reads correctly
//   from any eye position and at any range.
//
// WHY EVERY OFFSET IS RESOLVED AT RUNTIME
//   This calls UKismetSystemLibrary::LineTraceSingle through reflection, which means building its
//   parameter block by hand. FHitResult is large and version-sensitive -- the note on Rig.cpp's
//   marshalling says as much -- and here we must both WRITE arguments at several offsets and READ
//   the impact point back out. Hard-coding that layout is a crash in someone's headset the first
//   time the engine version moves.
//
//   So nothing is assumed: the parameter offsets come from the UFunction's own child properties and
//   the impact-point offset from the HitResult script struct, resolved once and logged. Any
//   resolution failure disables the feature and says which field was missing, rather than leaving a
//   plausible-looking pointer to be trusted on faith.
// ============================================================================================

#pragma once

#include "Math.hpp"
#include "uevr/API.hpp"

namespace halo {

// Resolve the function and every offset. Safe to call repeatedly -- it latches, and a failure is
// sticky so a broken resolve does not retry on the hot path. Returns true when tracing is usable.
bool hit_trace_ready();

// Trace from `start` towards `end` (world cm). Returns true and fills `out_hit` on a blocking hit;
// false on a miss, or whenever the feature could not be resolved -- callers fall back to their
// fixed distance, which is the previous behaviour exactly.
//
// `ignore` is an array of ACTOR pointers the trace must not hit, `ignore_count` its length; pass
// nullptr/0 for none. This is not optional in practice: the player's own weapon is a separate actor
// attached to the rig, so a trace from the eye hits it the moment an animation swings it across the
// camera, and the reticule lands on the gun instead of on the world.
//
// A hit on an actor that blocks the channel but not a round or the eye (hit_trace_passable) is
// looked past: the trace runs again with that actor ignored, up to 4 times. So is a hit on a bare
// collision shape or volume brush (triggers, effect volumes) or a gravity lift's push zone -- never any
// other hidden mesh, which may be a wall's collision proxy -- except a shape on a biped or vehicle, which is kept
// because ignoring that actor would ignore its body too. This wider rule is hit_trace's only:
// hit_trace_passable, which the head block shares, answers for the class list and converted maps' meshes
// alone.
// A SOFT CEILING (a flying level's invisible limit, by its "+soft_ceiling" material) is looked past here and in
// hit_trace_solid alike: it turns a ship back and stops neither a round nor the space behind it.
bool hit_trace(const Vec3& start, const Vec3& end,
               uevr::API::UObject* const* ignore, int ignore_count, Vec3* out_hit);

// hit_trace() for a CAMERA, not an aim: what hit_trace_passable names is looked past, but collision shapes,
// volume brushes and gravity lifts' push zones still stop it. An invisible wall at a map edge is exactly
// what a chase camera's spring arm must not swing through.
bool hit_trace_solid(const Vec3& start, const Vec3& end,
                     uevr::API::UObject* const* ignore, int ignore_count, Vec3* out_hit);

// True when `hit_component` belongs to an actor a trace should look past -- one that blocks the
// trace channel without being anything a player can see or shoot (BP_AtmoArray_C, the Library's
// atmosphere cylinders), or a mesh of a MJOLNIR map, whose Unreal collision is a leftover box. Fills
// `out_owner` with that actor, to add to the ignore list and trace again, and `out_converted` with
// whether it was such a map mesh. False for nullptr, or with tracepassthrough=0. GAME THREAD; logs once
// per class.
bool hit_trace_passable(uevr::API::UObject* hit_component, uevr::API::UObject** out_owner,
                        bool* out_converted = nullptr);

// The passable actors (as hit_trace_passable) on the line from `start` to `end`, the one `start` is
// inside included: a trace that starts inside a shape hits it at the start. Every other hit is looked
// past too, so a floor or the player's own gun does not hide one behind it. Up to `max_out` actors,
// at most 6 traces. Returns how many. GAME THREAD; 0 with tracepassthrough=0.
int hit_trace_passable_owners(const Vec3& start, const Vec3& end,
                              uevr::API::UObject** out, int max_out);

// The COMPONENT the last successful hit_trace() struck, or nullptr if it could not be resolved.
//
// Exists because this game's shield meshes cannot be rendered into the scope's capture (skeletal
// meshes whose shading comes from a post pass the engine force-disables for scene captures), so a
// player sighting through the pane can be aimed into a shield that is invisible to them. Knowing
// what the aim ray actually struck is what lets the mod warn instead of relying on the picture.
//
// Valid only for the tick that produced it -- the reticule traces every tick. Never store it.
uevr::API::UObject* hit_trace_last_component();

#if HALO_VR_DEV
// Logs what the aim ray is currently on, on change only. The instrument that decides whether
// shield detection through the trace is viable at all.
void hit_trace_dev_report();
// One-shot probe: reads shield state off a live enemy's damage component directly, so the
// reflected getters can be proven to answer without having to land the aim ray on an enemy.
void hit_trace_dev_shield_probe();
#endif

#if HALO_VR_DEV
// Log the project's named collision channels and the aimreticuletracechannel index for each.
//
// ⚠️ None of them is "the projectile channel". Halo's projectiles collide against the BLAM SIM'S OWN
// collision BSP -- `HaloSimulation_tag_release.dll` contains global_collision_bsp_struct,
// collision_model and leaf/surface traversal, and references NO UE collision symbols at all
// (no ECC_, no TraceTypeQuery, no LineTraceSingle). UE collision is a parallel representation of
// roughly the same world, so the reticule trace can only ever approximate where a round goes. This
// dump exists to pick the closest approximation deliberately rather than by trying indices.
void hit_trace_dump_channels();
#endif

} // namespace halo
