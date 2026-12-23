#pragma once

// HudRowProbe -- DEV-ONLY: which rows of the game's 2D picture hold anything (hudrowprobe).
//
// The HUD split (features/hudsplit) cuts that picture at two rows, which must be empty in every state of the
// HUD. This reads the picture back about once a second and logs the runs of rows that are not transparent, one
// line per change. A readback of a 4K picture costs a hitch, so it is compiled out of player builds.

namespace halo {

// Register the render callback. CALL ONCE FROM on_initialize, NEVER FROM A TICK: adding a render callback takes
// a unique_lock on the shared_mutex the tick dispatch already holds shared on this thread.
void hud_row_probe_register();

// GAME THREAD, every tick: logs what the render thread found.
void hud_row_probe_poll();

} // namespace halo
