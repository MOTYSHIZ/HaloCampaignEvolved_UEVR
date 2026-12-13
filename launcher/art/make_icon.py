"""Builds the launcher's icon: the NitsuJack icon (nitsujack.ico) with HCE at its lower right.

    python launcher/art/make_icon.py      needs Pillow 10.1+ and Bahnschrift (ships with Windows 10 and later)

Every size is drawn on its own, with the letters larger on the small ones, so they stay readable in the taskbar.
The logo's own pixels are not touched. Colours, font and the 45-degree cut follow the NitsuJack brand bible.
"""
import io
import os
import struct
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

HERE = Path(__file__).resolve().parent
APP = HERE.parent / "app"
FONT = Path(os.environ["WINDIR"]) / "Fonts" / "bahnschrift.ttf"

NIGHT = (0x0E, 0x12, 0x17, 255)
SNOW = (0xE9, 0xED, 0xF0, 255)

# icon size: (plate height, cap height), in pixels of that size
SIZES = {
    16: (7, 5),
    24: (9, 7),
    32: (12, 8),
    48: (17, 11),
    64: (20, 13),
    128: (36, 22),
    256: (66, 40),
}
SUPERSAMPLE = 8


def caps(text, cap_height):
    """The text as a mask, cropped to its ink, with capitals cap_height pixels tall."""

    def font(size):
        sized = ImageFont.truetype(str(FONT), size)
        sized.set_variation_by_name("SemiBold")
        return sized

    _, top, _, bottom = font(1000).getbbox("H")
    sized = font(round(1000 * cap_height / (bottom - top)))
    box = sized.getbbox(text)
    mask = Image.new("L", (box[2] - box[0], box[3] - box[1]), 0)
    ImageDraw.Draw(mask).text((-box[0], -box[1]), text, font=sized, fill=255)
    return mask


def with_label(logo, size):
    plate_height, cap_height = (value * SUPERSAMPLE for value in SIZES[size])
    edge = size * SUPERSAMPLE
    text = caps("HCE", cap_height)
    padding = (plate_height - cap_height) // 2

    # The plate sits in the corner. Its left edge is cut at 45 degrees, like the logo's pieces.
    text_left = edge - padding - text.width
    top = edge - plate_height
    foot = text_left - padding - plate_height // 2
    shoulder = foot + plate_height

    label = Image.new("RGBA", (edge, edge), NIGHT[:3] + (0,))
    draw = ImageDraw.Draw(label)
    draw.polygon([(shoulder, top), (edge, top), (edge, edge), (foot, edge)], fill=NIGHT)
    label.paste(Image.new("RGBA", text.size, SNOW), (text_left, top + (plate_height - text.height) // 2), text)

    return Image.alpha_composite(logo.convert("RGBA"), label.resize((size, size), Image.Resampling.BOX))


def main():
    source = Image.open(HERE / "nitsujack.ico")
    frames = []

    for size in SIZES:
        image = with_label(source.ico.getimage((size, size)), size)
        data = io.BytesIO()
        image.save(data, "PNG")
        frames.append((size, data.getvalue()))

    # Written by hand: Pillow would rescale one picture to every size.
    offset = 6 + 16 * len(frames)
    entries, blobs = b"", b""
    for size, data in frames:
        entries += struct.pack("<BBBBHHII", size % 256, size % 256, 0, 0, 1, 32, len(data), offset + len(blobs))
        blobs += data
    (APP / "launcher.ico").write_bytes(struct.pack("<HHH", 0, 1, len(frames)) + entries + blobs)


if __name__ == "__main__":
    main()
