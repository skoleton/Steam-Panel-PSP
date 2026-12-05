"""Bake BMFont v3 metrics and indexed TGA atlases from the shipped Noto fonts.

Run with Python, Pillow and fontTools installed. All rasterization happens on PC.
"""

import argparse
import struct
from pathlib import Path

from fontTools.ttLib import TTFont
from PIL import Image, ImageDraw, ImageFont


SUPERSAMPLE = 3
ATLAS_WIDTH = 256
FALLBACK_SIZE = 16
FACES = (("title", 22, True), ("heading", 15, True),
         ("normal", 12, False), ("strong", 12, True))


def block(kind, data):
    return struct.pack("<BI", kind, len(data)) + data


def write_page(path, page):
    # Palette index equals 4-bit alpha. The TGA remains readable by image tools.
    header = struct.pack("<BBBHHBHHHHBB", 0, 1, 1, 0, 16, 32, 0, 0,
                         page.width, page.height, 8, 0x20)
    palette = b"".join(bytes((255, 255, 255, a * 17)) for a in range(16))
    path.write_bytes(header + palette + page.point([min(15, (a + 8) // 17) for a in range(256)]).tobytes())


def raster(face, char):
    scale = SUPERSAMPLE
    left, top, right, bottom = face.getbbox(char, anchor="ls")
    left, top = left // scale, top // scale
    right, bottom = -(-right // scale), -(-bottom // scale)
    advance = round(face.getlength(char) / scale)
    if right <= left or bottom <= top:
        return None, left, top, advance
    large = Image.new("L", ((right - left) * scale, (bottom - top) * scale))
    ImageDraw.Draw(large).text((-left * scale, -top * scale), char, font=face, anchor="ls", fill=255)
    low = large.resize((right - left, bottom - top), Image.Resampling.BOX)
    bounds = low.getbbox()
    if not bounds:
        return None, left, top, advance
    return low.crop(bounds), left + bounds[0], top + bounds[1], advance


def bake(out, name, size, bold, coverage, regular, japanese, latin_cmap, atlas_height):
    face = ImageFont.truetype(str(regular), size * SUPERSAMPLE, layout_engine=ImageFont.Layout.BASIC)
    if bold:
        face.set_variation_by_axes([700])
    cjk_face = ImageFont.truetype(str(japanese), size * SUPERSAMPLE, layout_engine=ImageFont.Layout.BASIC)
    ascent, descent = face.getmetrics()
    base = -(-ascent // SUPERSAMPLE)
    line_height = -(-(ascent + descent) // SUPERSAMPLE)
    page = Image.new("L", (ATLAS_WIDTH, atlas_height))
    pages, chars = [], {}
    x = y = row_height = 0

    def save_page():
        path = f"{name}{len(pages):03d}.tga"
        write_page(out / path, page)
        pages.append(path.encode("ascii") + b"\0")

    glyphs = [(code, *raster(face if code in latin_cmap else cjk_face, chr(code)))
              for code in sorted(coverage)]
    if name != "fallback":
        # Packing similar heights together removes blank rows from the resident atlases.
        glyphs.sort(key=lambda glyph: glyph[1].height if glyph[1] else 0, reverse=True)
    for code, image, offset_x, offset_y, advance in glyphs:
        width, height = image.size if image else (0, 0)
        if width > ATLAS_WIDTH or height > atlas_height:
            raise ValueError(f"Oversize glyph U+{code:04X}")
        if x + width > ATLAS_WIDTH:
            x, y = 0, y + row_height
            row_height = 0
        if y + height > atlas_height:
            save_page()
            page = Image.new("L", (ATLAS_WIDTH, atlas_height))
            x = y = row_height = 0
        if image:
            page.paste(image, (x, y))
        chars[code] = struct.pack("<IHHHHhhhBB", code, x, y, width, height,
                                  offset_x, base + offset_y, advance, len(pages), 8)
        x += width
        row_height = max(row_height, height)
    save_page()
    info = struct.pack("<hBBH8B", size, 3 | (bold << 3), 0, 100, SUPERSAMPLE,
                       0, 0, 0, 0, 0, 0, 0) + b"Noto Sans\0"
    common = struct.pack("<5H5B", line_height, base, ATLAS_WIDTH, atlas_height,
                         len(pages), 0, 0, 4, 4, 4)
    (out / f"{name}.fnt").write_bytes(b"BMF\x03" + block(1, info) + block(2, common)
                                     + block(3, b"".join(pages))
                                     + block(4, b"".join(chars[code] for code in sorted(chars))))
    print(f"{name}: {len(chars)} glyphs, {len(pages)} pages")


def cmap(path):
    with TTFont(path, lazy=True) as font:
        return set(font.getBestCmap())


def main():
    root = Path(__file__).resolve().parent
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("out", type=Path)
    parser.add_argument("--fonts", type=Path, default=root / "font-source")
    args = parser.parse_args()
    args.out.mkdir(exist_ok=True, parents=True)
    latin, japanese = args.fonts / "font.ttf", args.fonts / "font-ja.ttf"
    latin_cmap, ja_cmap = cmap(latin), cmap(japanese)
    available = latin_cmap | ja_cmap
    locale = (root / "locale.inc").read_text(encoding="utf-8-sig")
    visible = set(map(ord, locale))
    for first, last in ((0x20, 0x17f), (0x370, 0x52f), (0x2000, 0x206f),
                        (0x3000, 0x30ff)):
        visible.update(range(first, last + 1))
    visible.update(map(ord, "…□△○×←→↑↓"))
    core = visible & available
    for name, size, bold in FACES:
        bake(args.out, name, size, bold, core, latin, japanese, latin_cmap, 512)
    bake(args.out, "fallback", FALLBACK_SIZE, False, available - core,
         latin, japanese, latin_cmap, 256)


if __name__ == "__main__":
    main()
