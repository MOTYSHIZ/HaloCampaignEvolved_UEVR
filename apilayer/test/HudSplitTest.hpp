#pragma once

// The HUD split's plain arithmetic: the geometry and the ramp (apilayer/src/HudSplit.h) and the decision when to
// use them (src/features/hudsplit/HudSplitGate.hpp). LayerSelfTest.cpp calls this with its own check().

#include "../src/HudSplit.h"
#include "../../src/features/hudsplit/HudSplitGate.hpp"
#include "../../src/features/viewfade/ViewFadeGate.hpp"

#include <cmath>

template <typename Check> void hud_split_arithmetic(Check check) {
    using namespace halovr_hud;
    auto near_f = [](float a, float b) { return std::fabs(a - b) < 1e-4f; };
    auto low    = [](const XrCompositionLayerQuad& q) { return q.pose.position.y - q.size.height / 2; };
    auto high   = [](const XrCompositionLayerQuad& q) { return q.pose.position.y + q.size.height / 2; };
    auto rect   = [](const XrCompositionLayerQuad& q, int32_t x, int32_t y, int32_t w, int32_t h) {
        const XrRect2Di& r = q.subImage.imageRect;
        return r.offset.x == x && r.offset.y == y && r.extent.width == w && r.extent.height == h;
    };
    auto parked = [](const XrCompositionLayerQuad& q) { return q.size.width < 0.01f && q.pose.position.y < -10.f; };
    constexpr uint32_t kThree = (1u << kMiddle) | (1u << kTop) | (1u << kBottom);

    XrCompositionLayerQuad ui{XR_TYPE_COMPOSITION_LAYER_QUAD};
    ui.layerFlags    = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
    ui.space         = (XrSpace)(uintptr_t)0x61;
    ui.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
    ui.subImage.swapchain        = (XrSwapchain)(uintptr_t)0x62;
    ui.subImage.imageArrayIndex  = 1;
    ui.subImage.imageRect.extent = {3840, 2160};
    ui.pose.orientation = {0.f, 0.f, 0.f, 1.f};
    ui.pose.position    = {0.5f, 1.0f, -2.43f};
    ui.size             = {3.5556f, 2.0f};

    HudSplit s;
    s.top_border = 0.31f; s.bottom_border = 0.725f;
    XrCompositionLayerQuad q[kQuads];

    check(build_hud_bands(ui, s, q) == kThree && parked(q[kFillTop]) && parked(q[kFillBottom]),
          "hud bands: 0 and 0 = three parts, the fillers parked");
    check(rect(q[kTop], 0, 0, 3840, 670) && rect(q[kMiddle], 0, 670, 3840, 896) && rect(q[kBottom], 0, 1566, 3840, 594),
          "hud bands: ...whose rows add up to the picture");
    check(near_f(high(q[kTop]), 2.0f) && near_f(low(q[kTop]), high(q[kMiddle])) &&
          near_f(low(q[kMiddle]), high(q[kBottom])) && near_f(low(q[kBottom]), 0.0f),
          "hud bands: ...and which tile the quad exactly");
    bool cloned = true;
    for (const XrCompositionLayerQuad& e : q) {
        cloned = cloned && e.type == ui.type && e.space == ui.space && e.layerFlags == ui.layerFlags &&
                 e.eyeVisibility == ui.eyeVisibility && e.subImage.swapchain == ui.subImage.swapchain &&
                 e.subImage.imageArrayIndex == 1;
    }
    check(cloned && near_f(q[kTop].size.width, ui.size.width) && near_f(q[kTop].pose.position.x, 0.5f) &&
          near_f(q[kTop].pose.position.z, -2.43f), "hud bands: the picture's own space, plane, width, blending and image");

    const XrCompositionLayerQuad middle = q[kMiddle];
    s.top = 0.10f; s.bottom = -0.15f;
    check(build_hud_bands(ui, s, q) == ((1u << kQuads) - 1u), "hud bands: both parts outwards = five quads");
    check(near_f(high(q[kTop]), 2.2f) && near_f(low(q[kBottom]), -0.3f) && near_f(low(q[kMiddle]), low(middle)) &&
          near_f(high(q[kMiddle]), high(middle)) && near_f(q[kTop].size.height, 2.f * 670.f / 2160.f),
          "hud bands: each part moves by its share of the height, unstretched; the middle stays");
    check(near_f(low(q[kFillTop]), high(q[kMiddle])) && near_f(high(q[kFillTop]), low(q[kTop])) &&
          near_f(high(q[kFillBottom]), low(q[kMiddle])) && near_f(low(q[kFillBottom]), high(q[kBottom])),
          "hud bands: the fillers cover the gaps exactly");
    check(rect(q[kFillTop], 0, 670, 3840, 2) && rect(q[kFillBottom], 0, 1564, 3840, 2),
          "hud bands: ...with two rows from the middle part's edge");
    s.fill = false;
    check(build_hud_bands(ui, s, q) == kThree && rect(q[kFillTop], 0, 670, 3840, 2),
          "hud bands: fillers off = parked, still with their picture");
    s.fill = true;

    s.top = -0.20f; s.bottom = 0.20f;
    check(build_hud_bands(ui, s, q) == kThree && near_f(high(q[kTop]), 1.6f) && near_f(low(q[kBottom]), 0.4f),
          "hud bands: inwards = over the middle, no fillers");

    XrCompositionLayerQuad turned = ui;
    const float s45 = std::sqrt(0.5f);
    turned.pose.orientation = {0.f, 0.f, s45, s45};   // rolled 90 degrees left: the picture's up is world -x
    s.top = 0.10f; s.bottom = 0.f;
    build_hud_bands(turned, s, q);
    check(near_f(q[kTop].pose.position.x, 0.5f - (1.0f - 670.f / 2160.f + 0.2f)) && near_f(q[kTop].pose.position.y, 1.0f),
          "hud bands: along the picture's own up axis");

    XrCompositionLayerQuad part = ui;
    part.subImage.imageRect = {{100, 50}, {200, 100}};
    check(build_hud_bands(part, s, q) != 0 && rect(q[kTop], 100, 50, 200, 31) && rect(q[kMiddle], 100, 81, 200, 42) &&
          rect(q[kBottom], 100, 123, 200, 27), "hud bands: inside a picture that is part of its image");
    bool inside = true;
    for (const XrCompositionLayerQuad& e : q) {
        const XrRect2Di& r = e.subImage.imageRect;
        inside = inside && r.offset.y >= 50 && r.offset.y + r.extent.height <= 150 && r.extent.height > 0;
    }
    check(inside, "hud bands: ...no quad reads outside it");

    XrCompositionLayerQuad bad = ui;
    bad.subImage.imageRect.extent = {4, 4};
    check(build_hud_bands(bad, s, q) == 0, "hud bands: a tiny picture is left alone");
    bad = ui; bad.pose.position.y = NAN;
    check(build_hud_bands(bad, s, q) == 0, "hud bands: a pose that is not a number is left alone");
    bad = ui; bad.size.height = 0.f;
    check(build_hud_bands(bad, s, q) == 0, "hud bands: a picture without a size is left alone");
    HudSplit wide = s;
    wide.top = 1.0f; wide.bottom = -1.0f;
    check(build_hud_bands(ui, wide, q) == ((1u << kQuads) - 1u) && near_f(high(q[kTop]), 4.0f) &&
          near_f(low(q[kBottom]), -2.0f) && near_f(high(q[kFillTop]), low(q[kTop])) &&
          near_f(low(q[kFillBottom]), high(q[kBottom])), "hud bands: 100% apart = a whole height each, gaps filled");
    wide.top = -1.0f; wide.bottom = 1.0f;
    check(build_hud_bands(ui, wide, q) == kThree && near_f(high(q[kTop]), 0.0f) && near_f(low(q[kBottom]), 2.0f),
          "hud bands: ...and 100% inwards, past each other");
    HudSplit wrong = s;
    wrong.top = NAN;
    check(build_hud_bands(ui, wrong, q) == 0, "hud bands: a height that is not a number is left alone");
    wrong = s; wrong.top_border = 0.8f;
    check(build_hud_bands(ui, wrong, q) == 0, "hud bands: borders the wrong way round are left alone");
    wrong = s; wrong.top_border = 0.001f;
    check(build_hud_bands(ui, wrong, q) == 0, "hud bands: a border at the very edge is left alone");
    wrong = s; wrong.top = 9.f;
    build_hud_bands(ui, wrong, q);
    check(near_f(high(q[kTop]), 2.0f + kMaxHeight * 2.0f), "hud bands: a height out of range is limited");

    HudRamp ramp;
    ramp.step(0.2f, -0.2f, 0.f);
    check(ramp.flat(), "hud ramp: no time, no move");
    float before = 0.f, most = 0.f;
    int   frames = 0;
    while (ramp.top != 0.2f && frames < 100) {
        ramp.step(0.2f, -0.2f, 1.f / 90.f);
        most = std::fmax(most, ramp.top - before);
        before = ramp.top;
        ++frames;
    }
    check(frames >= 10 && frames <= 16 && most < 0.02f && ramp.bottom == -0.2f,
          "hud ramp: 20% takes about 150 ms at 90 frames a second, in small steps, and arrives exactly");
    { HudRamp whole;
      int out = 0, home = 0;
      while (whole.top != 1.0f && out < 100) { whole.step(1.0f, -0.1f, 1.f / 90.f); ++out; }
      const bool both = whole.bottom == -0.1f;
      while (!whole.flat() && home < 100) { whole.step(0.f, 0.f, 1.f / 90.f); ++home; }
      check(both && out >= 10 && out <= 16 && home >= 10 && home <= 16, "hud ramp: 100% takes no longer, out or home"); }
    ramp.step(0.f, 0.f, 5.f);
    check(!ramp.flat() && ramp.top > 0.05f, "hud ramp: a long gap between frames counts as a short one");
    for (int i = 0; i < 20; ++i) ramp.step(NAN, 0.f, 1.f / 90.f);
    check(ramp.flat(), "hud ramp: back to exactly 0; a target that is not a number is 0");

    using halo::HudSplitInputs;
    using halo::HudSplitState;
    using halo::hudsplit_state;
    HudSplitInputs in;
    in.wanted = true; in.now_ms = 10000; in.beat_ms = 9990;
    check(hudsplit_state(in) == HudSplitState::On, "hud gate: in play = in parts");
    { HudSplitInputs c = in; c.wanted = false;  check(hudsplit_state(c) == HudSplitState::Off, "hud gate: both heights 0 = off"); }
    { HudSplitInputs c = in; c.menu = true;     check(hudsplit_state(c) == HudSplitState::Menu, "hud gate: a menu = one piece"); }
    { HudSplitInputs c = in; c.frontend = true; check(hudsplit_state(c) == HudSplitState::Frontend, "hud gate: the main menu = one piece"); }
    { HudSplitInputs c = in; c.cutscene = true; check(hudsplit_state(c) == HudSplitState::Cutscene, "hud gate: a cutscene = one piece"); }
    { HudSplitInputs c = in; c.covered = true;  check(hudsplit_state(c) == HudSplitState::Fade, "hud gate: a black screen = one piece"); }
    { HudSplitInputs c = in; c.beat_ms = 9750;  check(hudsplit_state(c) == HudSplitState::On, "hud gate: a tick 250 ms ago is a hitch, still play"); }
    { HudSplitInputs c = in; c.beat_ms = 9749;  check(hudsplit_state(c) == HudSplitState::Stopped, "hud gate: a longer stop = one piece"); }
    { HudSplitInputs c = in; c.beat_ms = 0;     check(hudsplit_state(c) == HudSplitState::Stopped, "hud gate: before the first tick = one piece"); }
    check(halo::hudsplit_whole(HudSplitState::Fade) && halo::hudsplit_whole(HudSplitState::Stopped) &&
          !halo::hudsplit_whole(HudSplitState::Menu) && !halo::hudsplit_whole(HudSplitState::On),
          "hud gate: black screens and loads are whole at once, the rest slides");
    { using halo::ViewFadeAnswer;
      using halo::ViewFadeCause;
      check(!ViewFadeAnswer{}.covers() && !ViewFadeAnswer{ViewFadeCause::Stall, false}.covers(),
            "hud gate: the view fade of a hitch, and its time after one, leave the HUD alone");
      check(ViewFadeAnswer{ViewFadeCause::Stall, true}.covers() && ViewFadeAnswer{ViewFadeCause::Fade, false}.covers() &&
            ViewFadeAnswer{ViewFadeCause::AfterStall, false}.covers(), "hud gate: ...a real stop, a fade and a load do not"); }
    // Through the view fade's gate, 20 ms apart: how long after its cause has ended the picture is still covered.
    { using halo::ViewFadeAnswer;
      halo::ViewFadeInputs v; v.ready = true; v.now_ms = 10000; v.beat_ms = 9700;
      halo::ViewFadeGate stop;
      const bool during = stop.step(v).covers();
      v.now_ms = v.beat_ms = 10020;
      const ViewFadeAnswer after = stop.step(v);
      check(during && after.cause != halo::ViewFadeCause::None && !after.covers(),
            "hud gate: the view fade stays on a while after a stop, and the HUD does not wait for it");
      halo::ViewFadeGate fade; v.fade = true; fade.step(v);
      v.fade = false; v.now_ms = v.beat_ms = 10040;
      check(fade.step(v).covers(), "hud gate: ...after a fade it does: the black is still on the picture"); }
    { HudSplitInputs c = in; c.wanted = false; c.menu = true; c.forced = true;
      check(hudsplit_state(c) == HudSplitState::Forced && halo::hudsplit_shows(HudSplitState::Forced) &&
            !halo::hudsplit_shows(HudSplitState::Menu), "hud gate: forced = in parts, whatever else"); }
}
