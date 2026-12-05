#pragma once

// ONE LINE OF TEXT IN THE GAME'S OWN FONT, as CPU pixels for the compositor layer.
//
// The layer's art is CPU-side pixels (XrLayer's atlas), so text has to arrive as a bitmap. The game ships its HUD and
// subtitle faces as runtime composite fonts (/Game/Fonts/Font_Oxanium, Font_NormativePro), which the engine draws but
// Windows has never heard of. So the engine draws them: a Canvas onto a render target of exactly the size wanted, then
// one read-back of its pixels. Nothing of the font is copied out of the game or shipped.
//
// THE READ-BACK WAITS FOR THE GPU (UKismetRenderingLibrary::ReadRenderTarget flushes the render thread), a few
// milliseconds once. So this is for a FIXED VOCABULARY drawn once and kept -- never per frame, never per change of a
// number. A caller rasterises at a quiet moment (a weapon's first arrival) and reuses the bitmap.
//
// When the engine path is not there (the font is not loaded, a function is missing on this build, a call came back
// empty), Windows draws it instead: Bahnschrift SemiBold SemiCondensed, the face closest in spirit (a squared DIN), then
// Bahnschrift, then Segoe UI Semibold. A label is never refused for want of the game's font.
//
// GAME THREAD.

#include <cstdint>
#include <string>
#include <vector>

namespace halo::gamefont {

enum class Face : int {
    Oxanium      = 0,   // the game's squared HUD face
    NormativePro = 1,   // the game's subtitle and body face
    Windows      = 2,   // skip the engine: Bahnschrift, as the fallback draws it
};

// One line of `text`, centred, as tall as `height_frac` of `h` and no wider than 92% of `w`, letters spaced apart by
// `spacing` x their height. Out: coverage 0..255, w * h, top row first (white text: the value IS the glyph's alpha).
// `used`, when given, names what drew it, for the log. False only when nothing could draw it.
bool rasterise_line(const std::wstring& text, int w, int h, Face face, float height_frac, float spacing,
                    std::vector<uint8_t>& coverage, std::string* used);

} // namespace halo::gamefont
