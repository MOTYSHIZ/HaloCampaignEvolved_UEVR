#pragma once

// THE HUD'S TOP AND BOTTOM PARTS AT THEIR OWN HEIGHTS (see set_hud_split in XrLayerAbi.h): geometry and the ramp.
//
// The game's 2D layer reaches the headset as one quad. Here it is cut into three quads that show the top, the
// middle and the bottom rows of the same picture. The top and the bottom one move along the picture's own up
// axis; the middle one stays. A part that moves outwards leaves a gap, which a filler covers: a quad that
// stretches two rows from the middle part's edge over it. Those rows are normally empty, so the filler is too;
// under a full-screen tint it carries the tint, so no stripe of clear view shows. A part that moves inwards is
// drawn over the middle one.
//
// Pure functions, no OpenXR calls, so the self test checks them without a runtime.

#include "../../src/XrLayerAbi.h"

#include <cmath>
#include <cstdint>

namespace halovr_hud {

// In drawing order: the middle first, the parts last.
enum : uint32_t { kMiddle, kFillTop, kFillBottom, kTop, kBottom, kQuads };

constexpr int32_t kFillRows   = 2;       // what a filler stretches
constexpr int32_t kMinRows    = 8;       // the thinnest band worth cutting
constexpr float   kMaxHeight  = 1.0f;    // of the picture's height, either way
constexpr float   kMinFill    = 0.0002f; // metres: a thinner gap needs no filler
constexpr float   kRampPerSec = 1.4f;    // how fast a height changes, for a move of up to kRampSpan: about 150 ms
constexpr float   kRampSpan   = 0.2f;    // a longer move goes faster by its length, so it takes no longer

struct HudSplit {
    float top    = 0.f;                  // height of each part, as a fraction of the picture's height; + = higher
    float bottom = 0.f;
    float top_border    = 0.f;           // where the picture is cut, as a fraction of its height from the top
    float bottom_border = 0.f;
    bool  fill = true;
};

// The heights in use, moved towards the ones asked for a little every frame so that nothing snaps. A menu waits for
// the parts to come home, so that takes the same short time from any height.
struct HudRamp {
    float top = 0.f, bottom = 0.f;
    bool  flat() const { return top == 0.f && bottom == 0.f; }
    void  step(float to_top, float to_bottom, float dt_s) {
        if (!(dt_s > 0.f)) return;
        const float most = kRampPerSec * (dt_s < 0.1f ? dt_s : 0.1f);
        top    = towards(top, to_top, most, &span_top);
        bottom = towards(bottom, to_bottom, most, &span_bottom);
    }
private:
    float span_top = 0.f, span_bottom = 0.f;   // the longest way to go since each last arrived
    static float towards(float from, float to, float most, float* span) {
        if (!std::isfinite(to)) to = 0.f;
        const float d = to - from, way = std::fabs(d);
        if (way > *span) *span = way;
        if (*span > kRampSpan) most *= *span / kRampSpan;
        if (way <= most) { *span = 0.f; return to; }
        return d > 0.f ? from + most : from - most;
    }
};

// A quad that keeps its place in the list and its picture and covers no pixel: a millimetre across, far below.
inline void park(XrCompositionLayerQuad* q) {
    q->pose.orientation = XrQuaternionf{0.f, 0.f, 0.f, 1.f};
    q->pose.position    = XrVector3f{0.f, -20.f, 0.f};
    q->size             = XrExtent2Df{0.001f, 0.001f};
}

// The quads for `ui`, all clones of it (space, orientation, blending, swapchain). Returns one bit per quad that
// shows something, by the enum above; one that does not is parked, with the same picture it would show. 0 = leave
// `ui` as it is: an empty or tiny picture, borders that leave a band too thin, or numbers that are not.
inline uint32_t build_hud_bands(const XrCompositionLayerQuad& ui, const HudSplit& s, XrCompositionLayerQuad out[kQuads]) {
    const XrRect2Di     r = ui.subImage.imageRect;
    const float         w = ui.size.width, h = ui.size.height;
    const XrVector3f    p = ui.pose.position;
    const XrQuaternionf q = ui.pose.orientation;
    if (r.extent.width <= 0 || r.extent.height < 3 * kMinRows) return 0;
    if (!(w > 0.f && w < 1000.f && h > 0.f && h < 1000.f)) return 0;
    if (!std::isfinite(p.x + p.y + p.z) || !std::isfinite(q.x + q.y + q.z + q.w)) return 0;
    if (!std::isfinite(s.top) || !std::isfinite(s.bottom)) return 0;
    if (!(s.top_border > 0.f && s.top_border < s.bottom_border && s.bottom_border < 1.f)) return 0;

    // Row 0 is the top of the picture: OpenXR's rectangles start at the top left under D3D. Whole rows, so the
    // three bands add up to the picture exactly.
    const int32_t rows = r.extent.height;
    const int32_t top_end      = (int32_t)std::lround((double)s.top_border * rows);
    const int32_t bottom_begin = (int32_t)std::lround((double)s.bottom_border * rows);
    if (top_end < kMinRows || bottom_begin - top_end < kMinRows || rows - bottom_begin < kMinRows) return 0;

    auto limit = [](float v) { return v > kMaxHeight ? kMaxHeight : (v < -kMaxHeight ? -kMaxHeight : v); };
    const float up_top = limit(s.top) * h, up_bottom = limit(s.bottom) * h;   // metres
    const float per_row = h / (float)rows;
    const float y_top_cut    = 0.5f * h - (float)top_end * per_row;        // the cuts, from the picture's centre
    const float y_bottom_cut = 0.5f * h - (float)bottom_begin * per_row;
    // The picture's up axis: its orientation applied to +Y.
    const XrVector3f up{ 2.f * (q.x * q.y - q.w * q.z), 1.f - 2.f * (q.x * q.x + q.z * q.z), 2.f * (q.y * q.z + q.w * q.x) };

    auto place = [&](uint32_t i, int32_t row, int32_t n_rows, float y_low, float y_high) {
        out[i] = ui;
        out[i].subImage.imageRect.offset.y      = r.offset.y + row;
        out[i].subImage.imageRect.extent.height = n_rows;
        const float y = 0.5f * (y_low + y_high);
        out[i].pose.position = XrVector3f{ p.x + up.x * y, p.y + up.y * y, p.z + up.z * y };
        out[i].size.height   = y_high - y_low;
    };
    place(kMiddle, top_end, bottom_begin - top_end, y_bottom_cut, y_top_cut);
    place(kTop, 0, top_end, y_top_cut + up_top, 0.5f * h + up_top);
    place(kBottom, bottom_begin, rows - bottom_begin, -0.5f * h + up_bottom, y_bottom_cut + up_bottom);
    place(kFillTop, top_end, kFillRows, y_top_cut, y_top_cut + up_top);
    place(kFillBottom, bottom_begin - kFillRows, kFillRows, y_bottom_cut + up_bottom, y_bottom_cut);

    uint32_t shown = (1u << kMiddle) | (1u << kTop) | (1u << kBottom);
    if (s.fill && up_top > kMinFill) shown |= 1u << kFillTop;
    else park(&out[kFillTop]);
    if (s.fill && up_bottom < -kMinFill) shown |= 1u << kFillBottom;
    else park(&out[kFillBottom]);
    return shown;
}

}   // namespace halovr_hud
