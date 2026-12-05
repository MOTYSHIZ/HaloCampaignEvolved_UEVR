#pragma once

// OPENVR IS UNSUPPORTED -- say so where the player is looking.
//
// The mod is built for UEVR's OpenXR runtime: the Aim Frame, the crisp reticle, the waypoint markers and
// the text panel all draw on the OpenXR compositor layer, and none of them exist on OpenVR. A player who
// picks OpenVR in UEVR's injector gets a game that runs but is quietly missing half the mod, so the
// failure is made loud: an error line in the log once, and while the game's main menu is up, a panel
// UNDER UEVR's virtual screen saying OpenVR is unsupported and how to switch.
//
// The panel is a SteamVR overlay. On OpenVR, SteamVR is the compositor and UEVR has already initialised
// OpenVR in this process, so the overlay interface is taken from the openvr_api.dll already loaded --
// no second VR_Init. It is placed under UEVR's own "Slate" overlay (the virtual screen), and falls back
// to a spot low and ahead of the head when that overlay cannot be found.
//
// Game thread only. Does nothing at all on OpenXR.

namespace halo {

void openvr_notice_tick();

}
