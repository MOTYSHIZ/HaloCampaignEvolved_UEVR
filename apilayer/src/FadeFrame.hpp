#pragma once

// THE FRAME AROUND THE GAME'S 2D LAYER (see set_view_fade in XrLayerAbi.h): geometry only.
//
// The game draws its black screens and fades on its 2D layer, which reaches the headset as one quad. Four
// more quads in that quad's own plane, all showing one small block of texels from the edge of that quad's
// picture, carry whatever the edge shows out over the rest of the view: black when it is black, half dark in
// the middle of a fade, nothing when it is transparent.
//
// Pure functions, no state and no OpenXR calls, so the self test checks them without a runtime.

#include "../../src/XrLayerAbi.h"

#include <cmath>
#include <cstdint>

namespace halovr_fade {

constexpr uint32_t kQuads    = 4;
constexpr float    kFar      = 60.f;   // metres from the picture's edge outwards: past 85 degrees at any usual UI distance
constexpr int32_t  kSamplePx = 4;      // the block of texels shown...
constexpr int32_t  kInsetPx  = 2;      // ...and its distance from the edge, clear of filtering at the border
constexpr float    kLapMax   = 0.10f;

// v rotated by q.
inline XrVector3f rotate(const XrQuaternionf& q, const XrVector3f& v) {
    const float tx = 2.f * (q.y * v.z - q.z * v.y);
    const float ty = 2.f * (q.z * v.x - q.x * v.z);
    const float tz = 2.f * (q.x * v.y - q.y * v.x);
    return XrVector3f{ v.x + q.w * tx + (q.y * tz - q.z * ty),
                       v.y + q.w * ty + (q.z * tx - q.x * tz),
                       v.z + q.w * tz + (q.x * ty - q.y * tx) };
}

// The block of texels to show. sample: 0 = middle of the left edge, 1 = middle of the right, 2 = middle of the
// top, 3 = middle of the bottom. Always inside `r`, whatever its size; false when `r` is empty.
inline bool sample_rect(const XrRect2Di& r, int sample, XrRect2Di* out) {
    const int32_t w = r.extent.width, h = r.extent.height;
    if (w <= 0 || h <= 0) return false;
    const int32_t sw = w < kSamplePx ? w : kSamplePx, sh = h < kSamplePx ? h : kSamplePx;
    const int32_t inx = (w - sw) < kInsetPx ? (w - sw) : kInsetPx, iny = (h - sh) < kInsetPx ? (h - sh) : kInsetPx;
    int32_t x = inx, y = (h - sh) / 2;
    if (sample == 1)      { x = w - sw - inx; }
    else if (sample == 2) { x = (w - sw) / 2; y = iny; }
    else if (sample == 3) { x = (w - sw) / 2; y = h - sh - iny; }
    out->offset = { r.offset.x + x, r.offset.y + y };
    out->extent = { sw, sh };
    return true;
}

// The four quads: left, right, above, below. With `lap` 0 they meet each other and the picture edge to edge. A
// runtime softens a quad's edge, so where two meet on black a thin line of scene shows: `lap` metres of overlap, on
// every side and between the four, close it. Not in a half fade, which an overlap darkens twice. Clones of `ui` (space, orientation, blending, swapchain).
// Shown to both eyes even when `ui` is one eye's: UEVR then submits a second quad with the same pose for the
// other. `ui.next` is not carried over. false = nothing to build from (an empty picture, a size or pose that is
// not a number).
inline bool build_frame(const XrCompositionLayerQuad& ui, int sample, float lap, XrCompositionLayerQuad out[kQuads]) {
    const float w = ui.size.width, h = ui.size.height;
    if (!(w > 0.f && w < 1000.f && h > 0.f && h < 1000.f)) return false;
    const XrVector3f    p = ui.pose.position;
    const XrQuaternionf q = ui.pose.orientation;
    if (!std::isfinite(p.x + p.y + p.z) || !std::isfinite(q.x + q.y + q.z + q.w)) return false;
    XrRect2Di rect{};
    if (!sample_rect(ui.subImage.imageRect, sample, &rect)) return false;
    if (!(lap >= 0.f)) lap = 0.f;
    if (lap > kLapMax) lap = kLapMax;
    const float lap_fit = 0.25f * (w < h ? w : h);
    if (lap > lap_fit) lap = lap_fit;

    const float dx = 0.5f * (w + kFar) - lap, dy = 0.5f * (h + kFar) - lap;
    const XrVector3f   at[kQuads]   = { {-dx, 0.f, 0.f}, {dx, 0.f, 0.f}, {0.f, dy, 0.f}, {0.f, -dy, 0.f} };
    const XrExtent2Df  size[kQuads] = { {kFar, 2.f * kFar + h}, {kFar, 2.f * kFar + h}, {w, kFar}, {w, kFar} };   // the sides reach in by the lap
    for (uint32_t i = 0; i < kQuads; ++i) {
        const XrVector3f o = rotate(q, at[i]);
        out[i]                    = ui;
        out[i].next               = nullptr;
        out[i].eyeVisibility      = XR_EYE_VISIBILITY_BOTH;
        out[i].subImage.imageRect = rect;
        out[i].pose.position      = XrVector3f{ p.x + o.x, p.y + o.y, p.z + o.z };
        out[i].size               = size[i];
    }
    return true;
}

}   // namespace halovr_fade
