#pragma once
// FRAME-EXACT VIEW REQUESTS to our UEVR backend.
//
// UEVR renders a frame on the game thread and presents it one or two frames later. Anything that
// changes HOW a frame is rendered (Native Stereo vs Mono, a zoomed projection) and anything that
// changes how the PRESENTED image is shown (the Aim Frame's quad instead of the projection) must
// agree on WHICH frames they apply to, or the switch is visible: a frame rendered in one mode and
// shown as the other is a stale eye or a wrong crop for a frame.
//
// Our backend build (Tools\UEVR\frameview-01139 and later) latches a request once per frame, as the
// engine starts drawing it, carries it with that frame through to present, and answers two
// questions: what the frame being SET UP was latched with (game thread, during the draw), and what
// the frame being PRESENTED was rendered with (submit thread, inside xrEndFrame). The tag is ours;
// the backend only carries it.
//
// On any other backend (stock UEVR, PureDark's AFW) the exports do not exist, frameview_available()
// is false, and every caller keeps its previous behaviour.
#include <cstdint>

namespace halo {

// The tag the Aim Frame puts on the frames it owns.
constexpr uint32_t kFrameViewTagAimFrame = 0x41465A31u;   // "AFZ1"

struct FrameViewInfo {
    uint32_t frame = 0;
    bool     mono = false;
    float    zoom_tan_half_h = 0.0f;
    uint32_t tag = 0;
};

// Resolves the exports once (cheap after that). Any thread.
bool frameview_available();
// Whether the backend carries the frame-view exports at all (our UEVR builds only), whether or not a frame
// has been latched yet. Any thread.
bool frameview_exports_present();
// Game thread, before the engine draws (on_pre_engine_tick). mono: -1 follow the configured method,
// 0 stereo, 1 mono. Returns whether the mono part will be honoured (false = the backend refused it
// in this configuration, or no backend support). Cheap: a few atomic stores.
bool frameview_request(int mono, float zoom_tan_half_h, uint32_t tag);
// Game thread, inside the engine's draw (the stereo view callbacks): the frame being set up.
bool frameview_setup(FrameViewInfo* out);
// Submit thread, inside xrEndFrame: the frame being presented.
bool frameview_presented(FrameViewInfo* out);

// [dev] AN INDEPENDENT WITNESS: how many views the ENGINE actually computed for a frame, counted from the
// stereo view callbacks (game thread) under the frame number the backend latched for that draw. The submit
// checks it against the presented record's mono flag, so "presented as mono" is tested against what was
// really drawn rather than against the backend's own bookkeeping. -1 = no count for that frame.
void frameview_dev_note_view(uint32_t frame);
int  frameview_dev_views_of(uint32_t frame);

} // namespace halo
