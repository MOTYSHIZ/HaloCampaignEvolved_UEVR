// XrLayerBridge -- the plugin's side of the OpenXR API layer, and a THIRD attachment tier.
//
// ============================================================================================
// WHERE THIS SITS
// ============================================================================================
// XrLayerAttach.hpp lists how the plugin can reach the OpenXR entry points UEVR actually calls:
//
//   BackendPdb    symbol lookup in UEVRBackend.pdb. Exact, and it cannot succeed for a player,
//                 who has no PDB -- though it IS compiled into release builds and is still
//                 asked as a fallback. See XrLayerAttach.hpp.
//   LoaderExport  openxr_loader.dll exports. Real addresses, wrong loader, kept as a rung for a
//                 host that dynamically links.
//
// Neither can SUCCEED on a player's machine. This module is the tier that can:
//
//   ApiLayer      the entry points are handed to us by XrApiLayer_HALOVR_reticule.dll, which the
//                 OpenXR loader loaded into this process through the ordinary API-layer chain.
//
// It needs no PDB, no signature, no recorded address and no hook. The layer is IN THIS PROCESS --
// an implicit API layer loads into the application, so this is two DLLs in one address space and
// the bridge is GetModuleHandleW plus one GetProcAddress. There is no IPC here and none is needed.
//
// ============================================================================================
// WHAT IT DELIBERATELY DOES NOT DO
// ============================================================================================
// It does not draw, it does not create a swapchain, it does not know what a reticule is. It answers
// two questions and stops:
//
//   1. Is the layer present in this process, and does it speak our ABI?
//   2. If so, what is the API table?
//
// Everything else -- the swapchain, the atlas, the pose maths, the capture, the fail-open contract
// -- already exists in XrLayer.cpp and is attachment-agnostic by construction. The intended wiring
// is that XrLayer.cpp's resolve_openxr() gains this as a tier ABOVE the PDB one (it is the shipping
// route, so it should win when both are available), and that its inline xrEndFrame hook is replaced
// by set_end_frame_callback() with the EXISTING hook body as the callback -- same thread, same
// moment, same code. That edit is not made here on purpose: this module is complete and inert on
// its own, so it can land without touching a file another session is holding.
//
// ============================================================================================
// NOTHING HERE MAY BE FATAL
// ============================================================================================
// The layer is OPTIONAL and always will be. A player who never registers it, a player on a runtime
// that does not walk the layer registry, a player whose registered path points at an old unpacked
// copy -- all of them must get exactly the behaviour they had before, which is the in-scene
// reticule, working. Every function here answers "no" cheaply and says why once.

#pragma once

#include "XrLayerAbi.h"

namespace halo {

// Probe for the layer. Cheap, idempotent, and safe to call from any thread at any time; the answer
// is computed once and cached. Safe to call before OpenXR exists -- it only looks for the module.
//
// Returns true if the layer is loaded in this process AND agreed our ABI version. Everything else --
// module absent, export missing, ABI refused -- is false with one log line saying which.
//
// NOTE what "true" does NOT mean: it does not mean an XrInstance exists yet, it does not mean the
// compositor is reachable, and it emphatically does not mean our layers are being presented. The
// layer's own frames_seen()/layers_appended() counters are the only honest answer to that, for the
// same reason XrLayer.hpp's xrlayer_live() exists: "installed" is not "running".
bool xrbridge_available();

// The API table, or nullptr. Never cache the pointer across a teardown -- the table itself is
// static in the layer, but the handles behind it are not, so ask each time you need one.
const HaloVrLayerApi* xrbridge_api();

// Show the LEFT eye's image to both eyes (cutscene mono). The ONLY correct way to reach the
// layer's set_projection_mono: it was appended to the ABI after v1 shipped, so this wrapper checks
// struct_size covers the slot before dereferencing it. false = layer absent, gated off, or too old
// to know the call -- all of which mean "not applied", and the caller should say so once.
// mode: 0 = off, 1 = left eye to every view, 2 = right eye to every view.
bool xrbridge_set_projection_mono(int mode);
// The mode-5 screen: convergence depth in metres (0 = infinity) and picture scale (1 = as
// rendered). Same append-and-size-check story.
bool xrbridge_set_mono_screen(float meters, float size);
// The mode-6 quad placement: vertical shift (metres, head-local up; - lowers) and pitch (radians,
// local right; - top toward viewer). Both 0 = shipped placement. Same append-and-size-check story.
bool xrbridge_set_mono_place(float up_m, float pitch_rad);
// The mode-6 screen stays in the room where it was placed when the cutscene began (true), or follows
// the head (false); see HaloVrLayerApi::set_mono_stay. false returned = layer absent, gated off, or
// too old to know the call: the screen follows the head.
bool xrbridge_set_mono_stay(bool on);
// Black screens and fades over the whole view, for the next `arm_frames` submitted frames (see
// HaloVrLayerApi::set_view_fade). Callable from the end-frame callback, and meant to be.
// Absent = no layer, gated off, or too old to know the call. Refused = the runtime would not take the frames and
// the layer switched it off for this session. Either way fades stay on the game's own picture.
enum class XrViewFadeAnswer { Ok, Absent, Refused };
XrViewFadeAnswer xrbridge_set_view_fade(int arm_frames, int sample, float lap_m);
// The HUD's top and bottom parts at their own heights, for the next `arm_frames` submitted frames (see
// HaloVrLayerApi::set_hud_split). Callable from the end-frame callback, and meant to be. Absent and Refused as
// above; either way the HUD stays in one piece.
enum class XrHudSplitAnswer { Ok, Absent, Refused };
XrHudSplitAnswer xrbridge_set_hud_split(int arm_frames, float top, float bottom, float top_border, float bottom_border,
                                        int flags);
// One of the application's swapchains: its created size, the release count at its last release, and the
// count when the previous xrEndFrame returned (see HaloVrLayerApi::swapchain_info). false = layer absent,
// too old to know the call, or the swapchain is not in its table. Callable from the end-frame callback.
bool xrbridge_swapchain_info(XrSwapchain swapchain, uint32_t* width, uint32_t* height, uint64_t* seq,
                             uint64_t* mark);
// The application's action space for one controller (hand 0 = left, 1 = right; kind 0 = aim, 1 = grip),
// see HaloVrLayerApi::hand_space. XR_NULL_HANDLE = layer absent, too old to know the call, or no such space.
// Callable from the end-frame callback.
XrSpace xrbridge_hand_space(uint32_t hand, uint32_t kind);
// Setup problems the layer saw in the application's frames (HALOVR_ISSUE_* bits, see
// HaloVrLayerApi::issue_flags). 0 = none, or the layer is absent or too old to know the call.
uint32_t xrbridge_issue_flags();
// Drop (true) or keep UEVR's Virtual Desktop Fix layer on SteamVR's runtime (see
// HaloVrLayerApi::set_vd_fix_drop). false = layer absent, too old to know the call, or gated off.
bool xrbridge_set_vd_fix_drop(bool on);

// One line for the log: whether the layer was found, which build, and what its own status says.
// Never null, always safe to print.
const char* xrbridge_status();

}   // namespace halo
