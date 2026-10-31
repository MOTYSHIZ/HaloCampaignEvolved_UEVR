// THE GAME'S ZOOM REACHES THE EYE RENDERS BY WRITING UEVR'S PROJECTION MATRICES.
//
// UEVR replaces the game's projection with its own, so a zoom's FOV change never reaches the eye. It
// caches those matrices and rebuilds them only on triggers a plugin cannot pull on a stock build. The
// plugin API does hand out a copy of them, though (get_ue_projection_matrix memcpys projections[eye]),
// and that is what makes this safe across UEVR builds, none of which share a layout:
//
//   1. FIND BY VALUE. Search this process's private memory, off the game thread, for the bytes the API
//      just returned. No offset, signature or code address is involved.
//   2. PROVE BY WRITING. Nudge one float at each match and read the API back. Only the slot the API
//      itself reads moves it, so a stale copy elsewhere cannot be mistaken for the real one.
//   3. FAIL CLOSED. No proof for both eyes, or too many matches: the frame stays off and the log says
//      why. Nothing is ever written through an address that has not been proven.
//   4. WATCH IT. UEVR may rebuild over us (its own menu, a mode change), so while the zoom is up the tick
//      compares the API against what was written, and writes again.
#pragma once

namespace halo {

// Game thread. Starts the one search if it has not run. Cheap after that; safe to call every tick.
void aimframeproj_request();
bool aimframeproj_ready();
// The search gave no proof, or a write failed: for the rest of the session the lens has the zoom.
bool aimframeproj_failed();

// Game thread, on the zoom's edges. Horizontal tangent of half the FOV the eyes should render, with the
// frustum made symmetric; 0 puts UEVR's own matrices back. False while not ready.
bool aimframeproj_set(float tan_half_h);

// Game thread, every tick. One float compare per eye while a zoom is up, nothing otherwise.
void aimframeproj_tick();

} // namespace halo
