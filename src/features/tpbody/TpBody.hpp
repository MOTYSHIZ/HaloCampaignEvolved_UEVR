// TpBody -- the game's third-person body as the VR body, below the neck.
//
// WHY. The first-person body the game draws for the local player is a separately authored legs and
// abdomen mesh (SK_Spartans_MkIV_Chief_Legs): it stops at about the belt and has no chest. Nothing hides
// a chest; there is none. Looking down in VR you see legs that end at the waist. The third-person body
// (SK_Spartans_MkIV_Chief plus its armour pieces) is complete, posed every frame by the same skeleton,
// and kept invisible on foot by the game.
//
// WHAT IT DOES, on foot only:
//   * shows the third-person body: the biped's BPC_SkeletalMesh_C and its thigh meshes, and the armour
//     pieces hung on its Body except the helmet and arm pieces;
//   * hides its head and arms by bone, on the Body (the pose leader: a follower ignores HideBoneByName,
//     it takes its bone visibility from the leader);
//   * hides the game's first-person legs layer (the pawn's BPC_PAWN_* meshes), by scale;
//   * optionally moves the shown body forward along its facing (tpbodyaimfwdoffset, UE cm), by moving the Body
//     and the meshes on the biped's root by the same vector in the root's frame. A constant offset in
//     the parent's frame, so the engine renders it with the body: nothing is published from the tick.
//   * fits the chest to the IK arms (tpbodyik, on with the feature): a PoseableMeshComponent of ours,
//     attached to the Body, copies the Body's pose every engine frame, then turns the spine and moves the
//     body so the chest's shoulder joints land on the first-person arms' shoulders; the shown parts follow
//     it instead of the Body, and the armour pieces hang on it. Render-only; the solve is pure maths in
//     TpBodySolve.hpp. With no weapon out there are no arms to meet, and the game's pose shows.
//
// WHO OWNS WHAT. In a vehicle, a cutscene, the death camera or any stick-mode state the game shows its
// third-person body itself, so the feature stands down: it undoes its bone hides, scales, offset and
// shadow change, and leaves the visibility of the third-person parts to the game. Turned off on foot, it
// also puts their visibility back. Every restore is conditional on the value still being ours.
//
// FEATURE tpbody (Stable, on by default: "Full body"). Hook slots: parse_key (tpbody*), game_tick_late
// (resolve, apply, keep, pose the chest every engine frame, stand down; game thread). Table: kTpBodyHooks.

#pragma once

#include "features/FeatureHooks.hpp"

namespace halo {

extern const FeatureHooks kTpBodyHooks;

bool tpbody_parse_key(const char* key, const char* val, double v);

// True while the chest is being fitted and tpbodyneck=1: the first-person shoulders should hang off the neck.
// Any thread (an atomic).
bool tpbody_neck_pivot_active();
// True while our pose leads the shown third-person body (tpbody on and applied, on foot).
bool tpbody_pose_live();
// UEVR's stereo post callback, per eye (game thread, render rate): the rendered eyes for the chest's targets, and the
// render-time carry of the shown body (tpbodytgt / tpbodyrender).
void tpbody_post_view(int index, UEVR_Vector3f* position, UEVR_Rotatorf* rotation, bool is_double);

}  // namespace halo
