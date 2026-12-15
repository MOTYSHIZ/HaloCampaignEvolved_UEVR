#pragma once

namespace halo {

// SOFTWARE LUMEN (lumensoftware, default off) -- shipping code, a player performance option.
// 1 = r.Lumen.HardwareRayTracing 0: the game's lighting traces in software instead of on the
// graphics card's ray-tracing hardware. 0 = puts back the game's own value (1) if this session
// changed it, and otherwise writes nothing. Applied ON CHANGE ONLY: every write makes the engine
// recreate the render state of every component, a one-off pause. Call at config-poll cadence.
void lumen_software_tick();

} // namespace halo
