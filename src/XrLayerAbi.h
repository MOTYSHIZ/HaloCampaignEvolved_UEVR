// XrLayerAbi -- THE CONTRACT BETWEEN halo_vr.dll AND XrApiLayer_HALOVR_reticule.dll.
//
// ============================================================================================
// WHAT THIS IS AND WHY IT IS SO SMALL
// ============================================================================================
// An OpenXR *implicit API layer* is loaded by the OpenXR loader into the SAME PROCESS as the game
// and therefore the same process as this plugin. Two DLLs, one address space. So there is no IPC
// here, no shared memory, no named pipe -- the plugin finds the layer with GetModuleHandleW +
// GetProcAddress and calls it directly. This header is the whole interface.
//
// The layer exists for one reason, and it is worth stating precisely because the temptation is to
// grow it: XrLayerAttach.hpp explains that UEVR statically links its OpenXR loader, so the plugin
// cannot reach the entry points UEVR actually calls without UEVRBackend.pdb -- which only exists in
// a UEVR checkout. A layer is handed those entry points by the loader through the normal chain, for
// free, on any machine. The layer's job is to PASS THEM ACROSS and to own the one call the plugin
// cannot otherwise intercept, xrEndFrame. Everything else -- the swapchain, the atlas blit, the
// pose maths, the capture, the fail-open contract -- stays in XrLayer.cpp where it already works.
//
// ============================================================================================
// VERSIONING, AND WHY IT IS EXPLICIT RATHER THAN IMPLIED
// ============================================================================================
// These two DLLs ship in the same zip, but they will not always be the same age on a player's disk:
// the layer is registered ONCE (a registry value pointing at a path) while halo_vr.dll is replaced
// by every update. A player who updates the mod but whose registry still points at an older
// unpacked copy has exactly the skew this guards against.
//
// The project has already been burned by a contract that could not detect its own skew. From
// CLAUDE.md, about LuaVR: it "does no version negotiation -- it grabs the backend's
// g_plugin_initialize_param and dereferences callback slots blind, so a newer LuaVR against an
// older backend is a garbage-pointer call with no dump", and its version constant "is static and is
// NOT bumped when the struct grows, so it cannot detect skew". Both halves of that failure are
// designed out here:
//
//   * halovr_layer_get_api() TAKES the caller's ABI version and REFUSES (returns null) on anything
//     it does not implement. A mismatch is a clean null and a log line, never a call.
//   * HaloVrLayerApi::struct_size is the FIRST field and is filled with sizeof() by the producer.
//     A consumer must check it before touching any field beyond the first two. That is what lets
//     the struct grow without the version bump becoming a hard break.
//
// RULE FOR ANYONE EDITING THIS FILE: append fields at the END, never reorder or resize existing
// ones, and bump HALOVR_LAYER_ABI_VERSION for any change that is not a pure append.

#ifndef HALOVR_XRLAYERABI_H
#define HALOVR_XRLAYERABI_H

#include <stddef.h>   // offsetof, for HALOVR_LAYER_ABI_V1_SIZE
#include <stdint.h>

// The OpenXR types below (XrSession, XrFrameEndInfo, ...) must be THE SAME LAYOUTS on both sides.
// Both sides include the one vendored copy in src/thirdparty/openxr (1.0.22, taken from UEVR's own
// dependency tree so it matches the loader UEVR calls). Do not let either side drift onto a
// different SDK: a struct-layout disagreement here is not a compile error, it is a wrong pointer.
#ifndef XR_USE_PLATFORM_WIN32
#define XR_USE_PLATFORM_WIN32
#endif
#ifndef XR_USE_GRAPHICS_API_D3D12
#define XR_USE_GRAPHICS_API_D3D12
#endif
#include "thirdparty/openxr/openxr.h"

#ifdef __cplusplus
extern "C" {
#endif

// ---- identity -------------------------------------------------------------------------------
//
// The layer NAME is what appears in the JSON manifest and in XR_ENABLE_API_LAYERS. The MODULE name
// is what the plugin passes to GetModuleHandleW. Keep all three in step: the manifest, this header,
// and the build script's output filename.
#define HALOVR_LAYER_NAME        "XR_APILAYER_HALOVR_reticule"
#define HALOVR_LAYER_MODULE_W    L"XrApiLayer_HALOVR_reticule.dll"
#define HALOVR_LAYER_GET_API_SYM "halovr_layer_get_api"

// Bump on any change that is not a pure append to HaloVrLayerApi.
#define HALOVR_LAYER_ABI_VERSION 1u

// How many composition layers of our own the layer will accept in one frame. Nine is what
// XrLayer.hpp's XRLAYER_SLOTS asks for (one reticule + eight navpoints); the margin is so a future
// slot count does not silently truncate at the boundary. The layer refuses a batch larger than this
// rather than writing past its array -- see HaloVrLayerEndFrameFn.
#define HALOVR_LAYER_MAX_EXTRA_LAYERS 16u

// ---- the per-frame hand-off -------------------------------------------------------------------
//
// CALLED ON THE APPLICATION'S SUBMIT THREAD, from inside the layer's xrEndFrame, with the frame the
// application (UEVR) is about to present. This is the same thread and the same moment as the inline
// hook in XrLayer.cpp used, so the code that fills it in needs no rethinking -- only the way it is
// reached has changed.
//
// CONTRACT, and every clause of it is load-bearing:
//
//   * `frame_end_info` is READ-ONLY and belongs to the application. Do not modify it. The layer
//     copies its layer array and appends yours; you never see the copy.
//   * Write at most `out_capacity` pointers into `out_layers` and return how many you wrote.
//     Returning more than `out_capacity` is treated as a fault: the layer discards the batch and
//     presents the application's frame untouched. It does not clamp, because a caller that
//     miscounted has probably also written past the end of something else.
//   * THE POINTERS YOU WRITE MUST REMAIN VALID UNTIL YOU RETURN FROM THE NEXT CALL. The layer
//     forwards them to the runtime inside this same xrEndFrame and does not retain them, so
//     function-static or module-static storage is correct and a stack local is not.
//   * Return 0 for "nothing to add". That is the normal state whenever the feature is off, and it
//     must be cheap: this runs on every presented frame.
//   * DO NOT BLOCK, and do not call back into the layer. You are inside the loader's dispatch of
//     xrEndFrame; a reentrant OpenXR call from here is undefined.
//
// FAIL-OPEN IS THE LAYER'S JOB, NOT YOURS. If the runtime rejects the frame with your layers in it,
// the layer retries with the application's original list, so the worst case is a missing overlay
// rather than a dropped frame. XrLayer.hpp already treats that as the invariant; it survives.
typedef uint32_t (XRAPI_PTR *HaloVrLayerEndFrameFn)(
    XrSession                             session,
    const XrFrameEndInfo*                 frame_end_info,
    const XrCompositionLayerBaseHeader**  out_layers,
    uint32_t                              out_capacity,
    void*                                 user);

// ---- the API the layer exports ------------------------------------------------------------------
//
// Obtained by GetProcAddress(HALOVR_LAYER_GET_API_SYM) and one call. Everything is null-safe to
// call at any time and from any thread unless a field says otherwise; before an OpenXR instance
// exists the getters simply answer null/zero.
typedef struct HaloVrLayerApi {
    // MUST BE FIRST TWO FIELDS, MUST NEVER MOVE. A consumer reads these before anything else and
    // refuses on disagreement -- that is the only way a struct that grows stays safe.
    uint32_t struct_size;      // sizeof(HaloVrLayerApi) as the LAYER compiled it
    uint32_t abi_version;      // HALOVR_LAYER_ABI_VERSION as the LAYER compiled it

    // Human-readable build stamp, e.g. "XR_APILAYER_HALOVR_reticule 1 (Aug 23 2026 21:04:11)".
    // Logged once by the plugin so a support report says WHICH layer build is on disk. A registered
    // implicit layer is a file a player installed months ago; without this there is no way to ask.
    const char* build_stamp;

    // The OpenXR instance and session the layer is sitting in front of, or XR_NULL_HANDLE before
    // they exist. THESE ARE THE AUTHORITATIVE HANDLES for the chain the plugin must call into --
    // they come from the loader dispatch UEVR itself is using, which is the exact thing the PDB
    // attachment had to go digging for.
    XrInstance (XRAPI_PTR *get_instance)(void);
    XrSession  (XRAPI_PTR *get_session)(void);

    // Resolve an OpenXR entry point on the SAME CHAIN, BELOW THIS LAYER. This is the whole reason
    // the layer is worth building: xrCreateSwapchain reached this way belongs to the same loader
    // instance as the session above, so handing it that session is correct by construction.
    //
    // XrLayerAttach.hpp records what happens otherwise -- entry points taken from
    // openxr_loader.dll while the session belongs to UEVR's statically-linked loader is "an
    // unrelated pointer being dereferenced as a dispatch table".
    //
    // Returns null before the instance exists, or for a name the runtime does not implement.
    PFN_xrVoidFunction (XRAPI_PTR *get_proc)(const char* name);

    // Register (or clear, with fn == NULL) the per-frame callback above. Returns 1 on success.
    //
    // Clearing BLOCKS until any in-flight call has returned, so it is safe to unload state the
    // callback reads immediately afterwards. Setting is atomic. Only one callback at a time -- a
    // second registration replaces the first.
    int (XRAPI_PTR *set_end_frame_callback)(HaloVrLayerEndFrameFn fn, void* user);

    // ---- the watchdog counters ----------------------------------------------------------------
    //
    // "INSTALLED IS NOT RUNNING" is written all over this project, and a layer can fail in exactly
    // that shape: the registry value is present, the DLL loads, get_api succeeds, the callback is
    // registered -- and the application never reaches this layer's xrEndFrame because it is on a
    // different runtime, or the session ended, or another layer swallowed the call.
    //
    // frames_seen() counts calls into the layer's xrEndFrame. layers_appended() counts frames where
    // ours actually went to the runtime. A caller that wants to claim the compositor overlay is
    // live must gate on these MOVING, never on registration having returned success.
    uint64_t (XRAPI_PTR *frames_seen)(void);
    uint64_t (XRAPI_PTR *layers_appended)(void);

    // One line for the log: gate decision, instance/session state, counters. Never null.
    const char* (XRAPI_PTR *status)(void);

    // APPEND NEW FIELDS BELOW THIS LINE ONLY.

    // ---- appended 2026-09-08 (pure append: ABI version unchanged, struct_size grows) -----------
    //
    // MONO PROJECTION. While `on` is non-zero the layer rewrites every submitted
    // XrCompositionLayerProjection so that view[1..n].subImage == view[0].subImage -- the LEFT
    // eye's image is shown to every eye, poses and FOVs untouched. Zero GPU work: it is a struct
    // edit on a clone made inside xrEndFrame.
    //
    // Exists for the cutscenes, which the game presents as a stereo pair that does not fuse
    // (docs\CUTSCENE_FINDINGS.md). Every plugin-side render hook fires AFTER UEVR has copied and
    // submitted the eyes (Framework::on_frame_d3d12 runs mods->on_present -- the VR copy -- before
    // any plugin callback, and VR precedes PluginLoader in the mod list), so the eye images cannot
    // be edited from the plugin. The API layer sees them on the way to the runtime; this is the
    // one place the plugin owns that is downstream of the copy.
    //
    // A CALLER MUST CHECK struct_size BEFORE TOUCHING THIS: a layer built before the append reports
    // the same abi_version with a smaller struct, and this slot is then past its end. The bridge
    // (XrLayerBridge.cpp: xrbridge_set_projection_mono) does that check; call through it.
    // Returns 1 when applied, 0 when the layer is gated off.
    int (XRAPI_PTR *set_projection_mono)(int on);
    // THE MODE-5 SCREEN. `meters` is the depth the eyes converge on (0 = infinity); `size` is the
    // picture's scale (1 = as rendered; 0.7 reads as a screen further off, same convergence).
    // Two knobs on purpose. Convergence is NOT a comfort choice: UEVR's UI quad -- subtitles,
    // pause menu -- sits at UI_Distance (2.43 m), and eyes converged on a picture at any OTHER
    // depth see that quad ~1.5 deg doubled (measured at infinity, 2026-09-08 21:15), so the
    // plugin sends UI_Distance. Framing IS a comfort choice, and for a flat picture size is the
    // whole of it. Used only while mode 5 is on. Appended after set_projection_mono under the
    // same struct_size discipline: call through XrLayerBridge.cpp: xrbridge_set_mono_screen.
    // Returns 1 when accepted, 0 when the layer is gated off.
    int (XRAPI_PTR *set_mono_screen)(float meters, float size);
    // THE MODE-6 QUAD PLACEMENT. Mode 6 draws the movie as a head-locked quad centred on the
    // forward gaze; these bias where it sits. `up_m` shifts it along the head's local UP axis in
    // metres (negative LOWERS it -- the panel reads a little high by default because it is centred
    // on eye-forward). `pitch_rad` tilts it about its local RIGHT axis in radians (negative pitches
    // the top toward the viewer, to face a slightly downward gaze). BOTH DEFAULT 0 -> the shipped
    // placement is unchanged, so a layer that never receives this call behaves exactly as before.
    // Used only in mode 6; a no-op in mode 5 (which has no quad). Third append after ABI 1, same
    // struct_size discipline -- call through XrLayerBridge.cpp: xrbridge_set_mono_place.
    // Returns 1 when accepted, 0 when the layer is gated off.
    int (XRAPI_PTR *set_mono_place)(float up_m, float pitch_rad);
    // WHICH EYE IMAGE WAS REALLY RENDERED FOR THIS SUBMIT. Under the alternating methods (AFR, and
    // PureDark's AFW) the projection layer's two views sit on two swapchains, and only one of them
    // holds a picture rendered for the frame being submitted: under AFW the other is the frame
    // warper's synthesised eye, under AFR it is a frame older. The layer counts every swapchain
    // image the application releases, so the order tells them apart.
    //   width/height: the swapchain's size as created. seq: the global release count at this
    //   swapchain's last release (0 = never released). mark: the count when the previous
    //   xrEndFrame returned. A swapchain with seq > mark was released for the frame now being
    //   submitted. Only the application's swapchains are counted; anything created through
    //   get_proc is below the layer and invisible to it.
    // Returns 1 when the swapchain is known, 0 otherwise (unknown handle, gated off, table full).
    // Fourth append after ABI 1, same struct_size discipline -- call through XrLayerBridge.cpp:
    // xrbridge_swapchain_info. Callable from the end-frame callback.
    int (XRAPI_PTR *swapchain_info)(XrSwapchain swapchain, uint32_t* width, uint32_t* height,
                                    uint64_t* seq, uint64_t* mark);
    // THE APPLICATION'S CONTROLLER SPACES. The layer watches the application create its pose actions
    // and their action spaces, and remembers which space tracks which hand. A composition layer
    // submitted IN such a space is placed by the runtime from that controller's pose on every frame
    // it composites, including frames a streamer synthesises between the application's own (Virtual
    // Desktop's Synchronous Spacewarp): a quad placed in the stage space only moves when the
    // application submits.
    //   hand: 0 = left, 1 = right. kind: 0 = aim pose, 1 = grip pose. The action is classified from
    //   its name: "grip" in it = grip; "aim" in it, or exactly "pose" (UEVR's), = aim.
    // Returns XR_NULL_HANDLE when no such space exists (not created yet, destroyed, gated off).
    // Fifth append after ABI 1, same struct_size discipline -- call through XrLayerBridge.cpp:
    // xrbridge_hand_space. Callable from the end-frame callback.
    XrSpace (XRAPI_PTR *hand_space)(uint32_t hand, uint32_t kind);
    // SETUP PROBLEMS THE LAYER CAN SEE IN THE APPLICATION'S OWN FRAMES, for the settings menu's
    // warning box. A bit is set while the problem was seen within the last ~2 seconds of frames.
    //   HALOVR_ISSUE_VD_FIX: UEVR's "Virtual Desktop Fix" is on and KEPT in the frame on SteamVR's
    //   runtime (set_vd_fix_drop(0)). The fix puts a tiny dummy projection layer (a 4x4 swapchain,
    //   2x4 per eye) first in every frame; with current Virtual Desktop it makes head turns judder.
    //   A fix the layer drops is not reported, nor one on another runtime.
    // Sixth append after ABI 1, same struct_size discipline -- call through XrLayerBridge.cpp:
    // xrbridge_issue_flags. Callable from any thread.
    uint32_t (XRAPI_PTR *issue_flags)(void);
    // DROP UEVR'S VIRTUAL DESKTOP FIX on SteamVR's runtime: leave its dummy projection layer out of
    // the frame, which is the fix switched off. UEVR switches the fix on by itself at every launch
    // through SteamVR while Virtual Desktop's Streamer runs (its "Ignore Virtual Desktop Checks" is
    // loaded only after that check), even when the headset is on Steam Link. Only on SteamVR, only
    // when another projection layer remains; any other runtime is left as UEVR sets it.
    //   on: 1 = drop (the layer's default, so an older plugin that never calls this still drops),
    //   0 = keep. Returns 1 when applied, 0 when gated off.
    // Seventh append after ABI 1, same discipline -- xrbridge_set_vd_fix_drop. Any thread.
    int (XRAPI_PTR *set_vd_fix_drop)(int on);
    // THE CUTSCENE SCREEN STAYS IN THE ROOM (mode 6 only). on = 1: when a cutscene begins the layer
    // places the movie quad in front of the head as it is then, level, and keeps it there, in the
    // projection layer's own space, instead of placing it from the head on every frame. Every quad or
    // cylinder the application itself submits in a VIEW reference space (UEVR's subtitle and menu quad
    // while its UI follows the view) is placed from the same anchor, so the subtitles stay on the
    // movie. The screen is placed again when the head has been more than 0.7 m from the anchor for
    // 1.5 s, and at the next cutscene. on = 0 (the default, and all an older plugin ever gets): the
    // screen follows the head as before. The size, distance, up and pitch of set_mono_screen and
    // set_mono_place apply either way; with on = 1 "up" is the room's up.
    // Returns 1 when accepted, 0 when gated off.
    // Eighth append after ABI 1, same discipline -- xrbridge_set_mono_stay. Any thread.
    int (XRAPI_PTR *set_mono_stay)(int on);
    // BLACK SCREENS AND FADES OVER THE WHOLE VIEW. The game draws them on its 2D layer, which the
    // application submits as one quad, so without this they darken a rectangle with the scene around it.
    // While armed, the layer puts four quads around that quad, in its own plane and directly under it in the
    // list, showing a few texels from the edge of its picture. The picture is the only source of darkness:
    // where its edge is transparent the four quads are too.
    //   arm_frames: how many xrEndFrame calls this lasts, at most HALOVR_VIEW_FADE_FRAMES; 0 = off now. Asked
    //   again from every end-frame callback, so a caller that stops running is disarmed within that many frames.
    //   sample: which edge the texels come from: 0 = middle of the left (letterbox bars are at the top and
    //   bottom), 1 = right, 2 = top, 3 = bottom. lap_m: how far the four reach under the picture's rim, metres.
    // Left out of a frame without a scene projection, with the 2D layer on a cylinder, in the modes of
    // set_projection_mono that drop or replace layers (3, 4, 6, 7), or without room for four more layers.
    // Returns 1 when accepted, 0 when gated off, -1 when the runtime refused three such frames in a row and the
    // layer switched this off for the rest of the session.
    // Ninth append after ABI 1, same discipline -- xrbridge_set_view_fade. Any thread.
    int (XRAPI_PTR *set_view_fade)(int arm_frames, int sample, float lap_m);
    // THE HUD'S TOP AND BOTTOM PARTS AT THEIR OWN HEIGHTS. The application submits the game's 2D layer as one
    // quad. While armed and asked to show it, the layer submits the top, the middle and the bottom rows of that
    // picture as quads of their own instead, the outer two moved along the picture's up axis, and fills the gap a
    // part leaves when it moves outwards with the rows beside it. Space, pose, size and picture are the
    // application's own of the same frame. A height of 20% is reached in about 150 ms, in steps of at most 14%
    // (frames 100 ms apart or more); the first frame after a pause in the asking moves nothing.
    //   arm_frames: how many xrEndFrame calls this lasts, at most HALOVR_HUD_SPLIT_FRAMES; 0 = off now. Asked
    //   again from every end-frame callback, so a caller that stops running is disarmed within that many frames.
    //   top, bottom: the heights, as fractions of the picture's height, + = higher. top_border, bottom_border:
    //   where the picture is cut, as fractions of its height from the top. flags: HALOVR_HUD_SPLIT_*.
    // The application's quad is passed on as it is in a frame without a scene projection, with the 2D layer on a
    // cylinder or one per eye, in the modes of set_projection_mono that drop or replace layers (3, 4, 6, 7), or
    // without room for the added layers. A black screen or a fade is the caller's to know: HALOVR_HUD_SPLIT_WHOLE.
    // Returns 1 when accepted, 0 when gated off, -1 when the runtime refused three such frames in a row and the
    // layer switched this off for the rest of the session.
    // Tenth append after ABI 1, same discipline -- xrbridge_set_hud_split. Any thread.
    int (XRAPI_PTR *set_hud_split)(int arm_frames, float top, float bottom, float top_border, float bottom_border,
                                   int flags);
} HaloVrLayerApi;

#define HALOVR_ISSUE_VD_FIX 0x1u

// The longest set_view_fade lasts without being asked again, in xrEndFrame calls.
#define HALOVR_VIEW_FADE_FRAMES 3

// The longest set_hud_split lasts without being asked again, in xrEndFrame calls.
#define HALOVR_HUD_SPLIT_FRAMES 3
// Show the picture in parts. Without it the parts slide home and the application's quad comes back.
#define HALOVR_HUD_SPLIT_SHOW 0x1
// Every quad keeps its place in the list and its picture, shown or not: the five parts and the whole picture are
// always submitted, and those not wanted are a millimetre across, far below. For SteamVR, which shows a place's
// previous picture for one frame when the picture there changes.
#define HALOVR_HUD_SPLIT_KEEP_PLACES 0x2
// Leave the gaps open (tests).
#define HALOVR_HUD_SPLIT_NO_FILL 0x4
// The picture whole for now, at once, whatever SHOW says: a black screen or a fade is on it. The heights wait, and
// are back in one step on the first frame with SHOW and without this.
#define HALOVR_HUD_SPLIT_WHOLE 0x8

// THE SIZE ABI 1 SHIPPED WITH -- every field above the append line. A layer reporting at least
// this much carries every v1 field; each APPENDED field is size-checked at its own call site
// (XrLayerBridge.cpp). A consumer must accept that and NOT demand sizeof(HaloVrLayerApi): an
// older layer under a newer plugin is the normal deployment skew (the layer moves rarely, the
// plugin with every update), and refusing it takes the reticule down over the one appended call
// it lacks -- which is exactly what happened 2026-09-08 21:41, when a plugin expecting 88 bytes
// refused a same-version 80-byte layer outright and the cutscene fix silently never engaged.
#define HALOVR_LAYER_ABI_V1_SIZE ((uint32_t)offsetof(HaloVrLayerApi, set_projection_mono))

// The single export. Returns null -- deliberately, loudly, and without touching anything -- when
// `abi_version` is not the one this layer implements, or when the layer gated itself off because
// the host process is not the game.
//
// A null here is not an error to work around. It means the compositor path is unavailable in this
// process and the caller must fall back to what it did before.
typedef const HaloVrLayerApi* (XRAPI_PTR *PFN_halovr_layer_get_api)(uint32_t abi_version);

#ifdef __cplusplus
}   // extern "C"
#endif

#endif  // HALOVR_XRLAYERABI_H
