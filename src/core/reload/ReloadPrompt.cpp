#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "core/reload/ReloadPrompt.hpp"

#include "Config.hpp"
#include "GameFont.hpp"
#include "XrLayer.hpp"
#include "XrText.hpp"
#include "core/RoomTurn.hpp"     // UEVR's recenter turn: the belt prompt's offset is in the room
#include "core/WorldScale.hpp"   // uevr_world_scale(): the width and lift are real cm

#include "uevr/API.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

using namespace uevr;

namespace halo {

namespace {

// THE PICTURE, laid out in the text panel's cell: the word across the top 56%, the chevron under it, its tip kPad of
// the height above the bottom (room for the glow). The tip is the point the prompt marks.
constexpr float kBand = 0.56f;
constexpr float kPad  = 0.07f;

// The Halo navpoint blues: the word and chevron light, the glow around them deeper.
constexpr float kInk[3]  = {0.47f, 0.82f, 1.00f};
constexpr float kGlow[3] = {0.12f, 0.52f, 1.00f};

struct Key {
    int w = 0, h = 0, font = -1;
    bool bgra = false;
    float alpha = -1.0f;
    bool operator==(const Key& o) const { return w == o.w && h == o.h && font == o.font && bgra == o.bgra && alpha == o.alpha; }
};
Key s_key;
constexpr int kArts = 4 * 4;   // four words, four chevron directions
std::vector<uint8_t> s_art[kArts];
bool s_tried[kArts] = {};
int  s_shown_dir = 0;
ReloadPromptKind s_shown = ReloadPromptKind::None;
// ITS OWN COMPOSITOR SLOT (XRLAYER_SLOT_PROMPT): a notice on the text panel never hides it, nor it a notice. Posed here
// every engine tick in its own frame; let go, it fades out where it was, then the quad is retired.
bool     s_out = false;            // fading out
uint64_t s_out_end = 0;            // ...until (GetTickCount64)
ReloadPromptSpot s_last_spot{};    // the spot it fades out at
float    s_frame_w_cm = 0.0f, s_frame_h_cm = 0.0f;   // the part spot's quad size, for the per-frame re-place

// A part spot's facing: toward the player (no override), or turned with the gun (reloadhintturn).
void prompt_face(const ReloadPromptSpot& spot, const Quat& gun_q) {
    if (!spot.turn) { xrlayer_clear_quad_orientation(XRLAYER_SLOT_PROMPT); return; }
    const Quat q = quat_mul(gun_q, rotator_to_quat(spot.turn_rot[0], spot.turn_rot[1], spot.turn_rot[2]));
    xrlayer_set_quad_orientation(XRLAYER_SLOT_PROMPT, quat_rotate(q, Vec3{1.0f, 0.0f, 0.0f}), quat_rotate(q, Vec3{0.0f, 0.0f, 1.0f}));
}
float    s_last_up = 0.0f, s_last_w = 0.0f;

// `up` is no longer added to the point: the chevron's tip is the pivot (xrlayer_set_quad_pivot), set by the caller.
void prompt_pose(const ReloadPromptSpot& spot, float up, float width_cm) {
    up = 0.0f;
    const float ws = uevr_world_scale();
    const float w_cm = width_cm * ws, h_cm = w_cm * (float)s_key.h / (float)(s_key.w > 0 ? s_key.w : 1);
    xrlayer_set_quad_head_relative(XRLAYER_SLOT_PROMPT, false);
    if (spot.part) {
        xrlayer_set_quad_device_relative(XRLAYER_SLOT_PROMPT, false, -1, false, Vec3{}, 0.0f);
        xrlayer_set_quad_view_relative(XRLAYER_SLOT_PROMPT, false);
        // TWO-CLOCKS: world (the drawn gun's part) -- reload_prompt_frame re-reads the part every rendered frame, so this tick's point is only the first frame's
        xrlayer_notice_quad(XRLAYER_SLOT_PROMPT, Vec3{spot.world.x, spot.world.y, spot.world.z + up}, w_cm, 0.0f, /*priority=*/1, h_cm);
        s_frame_w_cm = w_cm; s_frame_h_cm = h_cm;
        Vec3 w{}; Quat q{};
        if (spot.turn && reload_engine_part_point(spot.part_kind, spot.part_off_cm, &w, &q)) prompt_face(spot, q);
        else xrlayer_clear_quad_orientation(XRLAYER_SLOT_PROMPT);
    } else if (spot.device) {
        xrlayer_set_quad_view_relative(XRLAYER_SLOT_PROMPT, false);
        // TWO-CLOCKS: controller (device-relative: the render path rebuilds it from that controller's render-time pose) -- the gun in the hand moves it
        xrlayer_notice_quad(XRLAYER_SLOT_PROMPT, Vec3{spot.world.x, spot.world.y, spot.world.z + up}, w_cm, 0.0f, /*priority=*/1, h_cm);
        xrlayer_set_quad_device_relative(XRLAYER_SLOT_PROMPT, true, spot.device_index, spot.use_aim, spot.local_m, up, spot.view_off_m);
    } else {
        xrlayer_set_quad_device_relative(XRLAYER_SLOT_PROMPT, false, -1, false, Vec3{}, 0.0f);
        xrlayer_set_quad_view_relative(XRLAYER_SLOT_PROMPT, true);
        // The room's axes as room_to_world turns them: UEVR's recenter turn, then forward = -room z, right = room x,
        // up = room y, UE cm.
        const float cm = uevr_cm_per_metre();
        const Vec3 at = room_turned(spot.room_m);
        const Vec3 room_cm{-at.z * cm, at.x * cm, at.y * cm + up};
        // TWO-CLOCKS: room / view base (an offset from the head in room space, rebuilt at render) -- the body (walking, turning) moves the belt
        xrlayer_notice_quad(XRLAYER_SLOT_PROMPT, room_cm, w_cm, 0.0f, /*priority=*/1, h_cm);
    }
}
void prompt_retire() {
    xrlayer_retire_quad(XRLAYER_SLOT_PROMPT);
    s_shown = ReloadPromptKind::None; s_out = false; s_out_end = 0;
}

const wchar_t* word_of(ReloadPromptKind k) {
    switch (k) {
        case ReloadPromptKind::Pull:  return L"PULL";
        case ReloadPromptKind::Mag:   return L"MAG";
        case ReloadPromptKind::Shell: return L"SHELL";
        case ReloadPromptKind::Insert: return L"INSERT";
        default:                      return nullptr;
    }
}

float seg_dist(float px, float py, float ax, float ay, float bx, float by) {
    const float vx = bx - ax, vy = by - ay;
    const float l2 = vx * vx + vy * vy;
    float t = l2 > 0.0f ? ((px - ax) * vx + (py - ay) * vy) / l2 : 0.0f;
    t = std::clamp(t, 0.0f, 1.0f);
    const float dx = px - (ax + vx * t), dy = py - (ay + vy * t);
    return std::sqrt(dx * dx + dy * dy);
}

// A box blur, rows then columns, `r` pixels each way.
void box_blur(std::vector<float>& v, int w, int h, int r) {
    std::vector<float> tmp(v.size());
    const float inv = 1.0f / (float)(2 * r + 1);
    for (int y = 0; y < h; ++y) {
        float acc = 0.0f;
        for (int x = -r; x <= r; ++x) acc += v[(size_t)y * w + std::clamp(x, 0, w - 1)];
        for (int x = 0; x < w; ++x) {
            tmp[(size_t)y * w + x] = acc * inv;
            acc += v[(size_t)y * w + std::min(x + r + 1, w - 1)] - v[(size_t)y * w + std::max(x - r, 0)];
        }
    }
    for (int x = 0; x < w; ++x) {
        float acc = 0.0f;
        for (int y = -r; y <= r; ++y) acc += tmp[(size_t)std::clamp(y, 0, h - 1) * w + x];
        for (int y = 0; y < h; ++y) {
            v[(size_t)y * w + x] = acc * inv;
            acc += tmp[(size_t)std::min(y + r + 1, h - 1) * w + x] - tmp[(size_t)std::max(y - r, 0) * w + x];
        }
    }
}

// THE PICTURE FOR A CHEVRON DIRECTION (0 down, 1 right, 2 up, 3 left). The chevron's tip is the point the hint marks,
// kPad of the height in from that edge; the word takes the rest: above a down chevron, below an up one, beside a side one.
bool compose(ReloadPromptKind k, int dir, const Key& key, std::vector<uint8_t>& out) {
    const wchar_t* word = word_of(k);
    if (word == nullptr) return false;
    const int w = key.w, h = key.h;
    const float pad = (float)h * kPad;
    const float arm = (float)h * 0.24f, half = (float)h * 0.22f, th = std::max(2.0f, (float)h * 0.05f);
    // The word's box.
    int wx = 0, wy = 0, ww = w, wh = std::max(8, (int)((float)h * kBand));
    if (dir == 0) { wy = std::min((int)((float)h * 0.12f), h - wh); }
    else if (dir == 2) { wy = h - wh - std::min((int)((float)h * 0.12f), h - wh); }
    else {
        const int chev = (int)(pad + arm + th * 2.0f + (float)h * 0.04f);   // the chevron's own strip at the side
        ww = std::max(8, w - chev); wh = std::max(8, (int)((float)h * 0.5f)); wy = (h - wh) / 2;
        wx = dir == 1 ? 0 : w - ww;
    }
    std::vector<uint8_t> wc;
    std::string used;
    if (!gamefont::rasterise_line(word, ww, wh, (gamefont::Face)key.font, 0.78f, 0.14f, wc, &used)) return false;
    std::vector<float> cov((size_t)w * h, 0.0f);
    for (int y = 0; y < wh; ++y)
        for (int x = 0; x < ww; ++x) {
            const int X = x + wx, Y = y + wy;
            if (X >= 0 && X < w && Y >= 0 && Y < h) cov[(size_t)Y * w + X] = (float)wc[(size_t)y * ww + x] / 255.0f;
        }

    // THE CHEVRON: an open V pointing `dir`, its tip the spot. Built pointing down about the tip, then turned.
    float tx = (float)w * 0.5f, ty = (float)h - pad;          // the tip
    if (dir == 1) { tx = (float)w - pad; ty = (float)h * 0.5f; }
    else if (dir == 2) { tx = (float)w * 0.5f; ty = pad; }
    else if (dir == 3) { tx = pad; ty = (float)h * 0.5f; }
    // The arms' far ends, from the tip back against the pointing direction.
    float ax, ay, bx, by;
    if (dir == 0)      { ax = tx - half; ay = ty - arm; bx = tx + half; by = ty - arm; }
    else if (dir == 2) { ax = tx - half; ay = ty + arm; bx = tx + half; by = ty + arm; }
    else if (dir == 1) { ax = tx - arm; ay = ty - half; bx = tx - arm; by = ty + half; }
    else               { ax = tx + arm; ay = ty - half; bx = tx + arm; by = ty + half; }
    const int x0 = std::max(0, (int)(std::min({tx, ax, bx}) - th)), x1 = std::min(w - 1, (int)(std::max({tx, ax, bx}) + th));
    const int y0 = std::max(0, (int)(std::min({ty, ay, by}) - th)), y1 = std::min(h - 1, (int)(std::max({ty, ay, by}) + th));
    for (int y = y0; y <= y1; ++y)
        for (int x = x0; x <= x1; ++x) {
            const float px = (float)x + 0.5f, py = (float)y + 0.5f;
            const float d = std::min(seg_dist(px, py, ax, ay, tx, ty), seg_dist(px, py, bx, by, tx, ty));
            const float c = std::clamp(th * 0.5f - d + 0.5f, 0.0f, 1.0f);
            float& v = cov[(size_t)y * w + x];
            v = std::max(v, c);
        }

    // THE GLOW: the shapes blurred twice, a deeper blue under the ink.
    std::vector<float> glow = cov;
    const int r = std::max(1, (int)((float)h * 0.025f));
    box_blur(glow, w, h, r);
    box_blur(glow, w, h, r);

    out.assign((size_t)w * h * 4, 0);
    for (size_t i = 0; i < cov.size(); ++i) {
        const float at = cov[i];
        const float ag = std::min(1.0f, glow[i] * 1.6f) * 0.55f * (1.0f - at);
        const float a = (at + ag) * key.alpha;
        const float rr = (kInk[0] * at + kGlow[0] * ag) * key.alpha;   // premultiplied
        const float gg = (kInk[1] * at + kGlow[1] * ag) * key.alpha;
        const float bb = (kInk[2] * at + kGlow[2] * ag) * key.alpha;
        uint8_t* p = &out[i * 4];
        const uint8_t R = (uint8_t)std::lround(std::clamp(rr, 0.0f, 1.0f) * 255.0f);
        const uint8_t G = (uint8_t)std::lround(std::clamp(gg, 0.0f, 1.0f) * 255.0f);
        const uint8_t B = (uint8_t)std::lround(std::clamp(bb, 0.0f, 1.0f) * 255.0f);
        p[0] = key.bgra ? B : R;
        p[1] = G;
        p[2] = key.bgra ? R : B;
        p[3] = (uint8_t)std::lround(std::clamp(a, 0.0f, 1.0f) * 255.0f);
    }
    const std::wstring ws(word);
    API::get()->log_info("[Halo-CampE-UEVR] RELOAD prompt %s drawn in %s (%d x %d)", std::string(ws.begin(), ws.end()).c_str(),
                         used.c_str(), w, h);
    return true;
}

// The current key, or false when the panel has no cell yet (the layer not up, xrtext off).
bool current_key(Key* k) {
    int w = 0, h = 0;
    xrlayer_prompt_cell(&w, &h);
    if (w <= 0 || h <= 0) return false;
    k->w = w; k->h = h;
    k->bgra = xrlayer_text_is_bgra();
    k->font = std::clamp(g_cfg.reload_prompt_font, 0, 2);
    k->alpha = std::clamp(g_cfg.reload_prompt_alpha, 0.1f, 1.0f);
    return true;
}

const std::vector<uint8_t>* art_for(ReloadPromptKind k, int dir) {
    Key key;
    if (!current_key(&key)) return nullptr;
    if (!(key == s_key)) {
        // A new size, font or opacity: every word is drawn again (the showing one is let go first, its pixels change).
        if (s_shown != ReloadPromptKind::None) prompt_retire();
        s_key = key;
        for (int i = 0; i < kArts; ++i) { s_art[i].clear(); s_tried[i] = false; }
    }
    if ((int)k <= 0 || (int)k > 4) return nullptr;
    dir = std::clamp(dir, 0, 3);
    const int i = ((int)k - 1) * 4 + dir;
    if (s_art[i].empty() && !s_tried[i]) {
        s_tried[i] = true;   // once per key: a word that cannot be drawn is not retried every tick
        compose(k, dir, s_key, s_art[i]);
    }
    return s_art[i].empty() ? nullptr : &s_art[i];
}

} // namespace

void reload_prompt_frame() {
    if (s_shown == ReloadPromptKind::None || !s_last_spot.part || s_frame_w_cm <= 0.0f) return;
    Vec3 w{}; Quat q{};
    if (!reload_engine_part_point(s_last_spot.part_kind, s_last_spot.part_off_cm, &w, &q)) return;
    s_last_spot.world = w;   // a fade-out stays where the gun last had it
    if (s_last_spot.turn) prompt_face(s_last_spot, q);
    // TWO-CLOCKS: world (the drawn gun's part, read this rendered frame after the gun was posed for it)
    xrlayer_notice_quad(XRLAYER_SLOT_PROMPT, Vec3{w.x, w.y, w.z + s_last_up}, s_frame_w_cm, 0.0f, /*priority=*/1, s_frame_h_cm);
}

void reload_prompt_prewarm() {
    if (!g_cfg.reload_prompts) return;
    // Every word in every chevron direction, since any hint can point any way (the built-in rifle and SMG
    // hints point right). Each one reads the GPU back, so at most ONE per call: the caller runs this every
    // tick, which also redraws them all, one a tick, after a size, font or opacity change cleared them.
    Key key;
    if (!current_key(&key)) return;
    if (!(key == s_key)) { art_for(ReloadPromptKind::Pull, 0); return; }   // adopts the new key, draws one
    for (int i = 0; i < kArts; ++i) {
        if (s_tried[i]) continue;
        art_for((ReloadPromptKind)(i / 4 + 1), i % 4);
        return;
    }
}

void reload_prompt_show(ReloadPromptKind kind, const ReloadPromptSpot& spot) {
    const int fade = std::clamp(g_cfg.reload_prompt_fade_ms, 1, 2000);
    const uint64_t now = GetTickCount64();
    if (kind == ReloadPromptKind::None || !g_cfg.reload_prompts) {
        if (s_shown == ReloadPromptKind::None) return;
        if (!s_out) {
            // From full, down over the fade, where it last was.
            const std::vector<uint8_t>* art = art_for(s_shown, s_shown_dir);
            if (art == nullptr || !xrlayer_prompt_set(art->data(), s_key.w, s_key.h, now, 0, 0, (uint32_t)fade)) { prompt_retire(); return; }
            s_out = true; s_out_end = now + (uint64_t)fade;
        }
        if (now >= s_out_end) { prompt_retire(); return; }
        prompt_pose(s_last_spot, s_last_up, s_last_w);
        return;
    }
    const std::vector<uint8_t>* art = art_for(kind, spot.dir);
    if (art == nullptr) return;
    // The chevron's tip `lift` over the spot: the picture's centre is half its height above its bottom, the tip kPad of
    // the height above that bottom. Both in real cm, then UE cm through the player's world scale.
    const float width = std::clamp(g_cfg.reload_prompt_width_cm * std::clamp(spot.scale, 0.1f, 10.0f), 1.0f, 100.0f);
    const float height = width * (float)s_key.h / (float)s_key.w;
    const float up = (std::clamp(g_cfg.reload_prompt_lift_cm, 0.0f, 30.0f) + height * (0.5f - kPad)) * uevr_world_scale();
    // THE CHEVRON'S TIP IS THE SPOT: the pivot is the tip, reloadpromptlift beyond it, in the picture's own plane.
    {
        const float lift = std::clamp(g_cfg.reload_prompt_lift_cm, 0.0f, 30.0f);
        const float ext_v = height * (0.5f - kPad) + lift, ext_h = width * 0.5f - height * kPad + lift;
        const float ws = uevr_world_scale();
        const int d = std::clamp(spot.dir, 0, 3);
        xrlayer_set_quad_pivot(XRLAYER_SLOT_PROMPT, (d == 1 ? ext_h : d == 3 ? -ext_h : 0.0f) * ws,
                               (d == 0 ? -ext_v : d == 2 ? ext_v : 0.0f) * ws);
    }
    // A NEW WORD, or back while it faded: the picture afresh, fading in, then held until let go (user 2026-11-23: MAG
    // stayed up over the charging handle where PULL belonged, when the pin kept an old picture).
    if (s_shown != kind || s_out || s_shown_dir != spot.dir) {
        if (!xrlayer_prompt_set(art->data(), s_key.w, s_key.h, now, (uint32_t)fade, 0xFFFFFFFFu, 0)) return;
        xrlayer_clear_quad_orientation(XRLAYER_SLOT_PROMPT);   // no orientation = it faces you
        s_shown = kind; s_out = false; s_shown_dir = spot.dir;
    }
    s_last_spot = spot; s_last_up = up; s_last_w = width;
    prompt_pose(spot, up, width);
}

} // namespace halo
