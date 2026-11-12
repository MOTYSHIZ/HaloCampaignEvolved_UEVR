#pragma once

// AMMOPROBE (dev builds only): the measurement pass for the presented-ammo reload plan.
//
// It answers, from a live game, the questions the plan cannot settle statically:
//   - can the held weapon's magazine be read through the reflected UBlamWeaponComponent::GetMagazine
//     every tick, what does each field do across a shot, a pressed reload and the game's own
//     auto-reload, and what does one call cost;
//   - does a post-hook on GetMagazine see the HUD's calls, and does a rewritten RoundsLoaded reach
//     the cradle's text once its own refresh event runs;
//   - which channel carries the assault rifle / battle rifle display digits, and does a write to it
//     survive;
//   - which threads run the engine tick, the render callback, the XInput hook and the HUD's calls.
// It also presses fire, reload and switch-weapon through the XInput hook on a scripted sequence, so
// the pass needs no hands.
//
// Every key is a dev key (core/config/ConfigFields.inl, "AMMOPROBE"). Player builds compile the
// stubs at the bottom of the .cpp, so the call sites need no #if.

struct _XINPUT_STATE;

namespace halo {

void ammo_probe_tick();                         // game thread, once per engine tick
void ammo_probe_render_frame();                 // render callback, once per frame
void ammo_probe_xinput(_XINPUT_STATE* state);   // the XInput hook, after every other stage

} // namespace halo
