"""Build halo_vr_brand_icons.ttf: the platform logos for the settings menu's Support page.

Get each logo as an SVG from Simple Icons (https://simpleicons.org, CC0 1.0), e.g.
https://cdn.jsdelivr.net/npm/simple-icons@16.39.0/icons/<slug>.svg, into one folder, then:

    pip install fonttools
    python scripts/make-brand-font.py <svg folder> profile/fonts/halo_vr_brand_icons.ttf

To add a platform, add it to ICONS below (next free code point), to the menu's link list in
profile/scripts/halo_vr_settings.lua, and to the plugin's list in src/features/supportlinks/SupportLinks.cpp.
Glyphs sit in the Private Use Area: U+E000 discord, U+E001 patreon, U+E002 kofi, U+E003 youtube.
"""

import re
import sys
from pathlib import Path

from fontTools.fontBuilder import FontBuilder
from fontTools.pens.cu2quPen import Cu2QuPen
from fontTools.pens.transformPen import TransformPen
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.svgLib.path import parse_path

UPM = 1000
ASC, DESC = 880, -120
SCALE = UPM / 24.0
ICONS = [("discord", 0xE000), ("patreon", 0xE001), ("kofi", 0xE002), ("youtube", 0xE003)]


def glyph_from_svg(svg_text):
    d = re.search(r'<path[^>]*\sd="([^"]+)"', svg_text).group(1)
    tt = TTGlyphPen(None)
    # SVG is y-down in a 24x24 box; font units are y-up. Map the box onto the em, baseline at DESC.
    pen = TransformPen(Cu2QuPen(tt, max_err=1.0, reverse_direction=False),
                       (SCALE, 0, 0, -SCALE, 0, 24 * SCALE + DESC))
    parse_path(d, pen)
    return tt.glyph()


def main(svg_dir, out):
    svg_dir = Path(svg_dir)
    order = [".notdef"] + [n for n, _ in ICONS]
    glyphs = {".notdef": TTGlyphPen(None).glyph()}
    for name, _ in ICONS:
        glyphs[name] = glyph_from_svg((svg_dir / f"{name}.svg").read_text(encoding="utf-8"))
    fb = FontBuilder(UPM, isTTF=True)
    fb.setupGlyphOrder(order)
    fb.setupCharacterMap({cp: n for n, cp in ICONS})
    fb.setupGlyf(glyphs)
    glyf = fb.font["glyf"]
    metrics = {}
    for n in order:
        g = glyf[n]
        g.recalcBounds(glyf)
        metrics[n] = (UPM, getattr(g, "xMin", 0))
    fb.setupHorizontalMetrics(metrics)
    fb.setupHorizontalHeader(ascent=ASC, descent=DESC)
    fb.setupNameTable({"familyName": "HaloVRBrandIcons", "styleName": "Regular",
                       "copyright": "Glyphs from Simple Icons (CC0 1.0). Logos are trademarks of their owners."})
    fb.setupOS2(sTypoAscender=ASC, sTypoDescender=DESC, usWinAscent=ASC, usWinDescent=-DESC)
    fb.setupPost()
    fb.save(out)
    print(f"wrote {out}: {len(order) - 1} glyphs")


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
