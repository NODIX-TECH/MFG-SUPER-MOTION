# build_counter_font.py <font.ttf> <out counter_font.h>: the letters the Linux layer's FPS counter writes (1.1.4, the
# Windows engine's Console card - lf_counter.inl, CounterDrawConsole), made once at 48 px from DejaVu Sans Bold
# (Linux/third_party/dejavu, its licence beside it). The Windows engine draws them with GDI; a layer inside a Linux game
# has no font of its own to ask for, so each letter's ink is kept here, a byte a pixel, and counter_card.h makes it
# smaller (each pixel the mean of what it covers) to the size the card wants.
# Needs Pillow. Writes counter_font.h (do not edit it).
import sys
from PIL import Image, ImageDraw, ImageFont

EM = 48
font_path, out = sys.argv[1], sys.argv[2]
font = ImageFont.truetype(font_path, EM)
ascent, descent = font.getmetrics()
# Every letter of plain ASCII, and the four the card writes besides: middle dot, plus-minus, ellipsis, right arrow.
codes = list(range(32, 127)) + [0x00B7, 0x00B1, 0x2026, 0x2192]

glyphs, ink = [], bytearray()
for code in codes:
    ch = chr(code)
    pad = EM
    canvas = Image.new("L", (EM * 3, EM * 3), 0)
    ImageDraw.Draw(canvas).text((pad, pad), ch, font=font, fill=255, anchor="la")
    box = canvas.getbbox()
    advance = int(round(font.getlength(ch) * 64))
    if box is None:
        glyphs.append((code, advance, 0, 0, 0, 0, len(ink)))
        continue
    x0, y0, x1, y1 = box
    part = canvas.crop(box)
    glyphs.append((code, advance, x0 - pad, y0 - pad, x1 - x0, y1 - y0, len(ink)))
    ink += part.tobytes()

with open(out, "w", newline="\n") as h:
    h.write("// counter_font.h - made by Linux/tools/build_counter_font.py from DejaVu Sans Bold (do not edit): the letters of\n")
    h.write("// the FPS counter's card at %d px, each its ink a byte a pixel. DejaVu fonts: Bitstream Vera licence, DejaVu\n" % EM)
    h.write("// changes in the public domain (Linux/third_party/dejavu/LICENSE.txt).\n#pragma once\n#include <cstdint>\n\n")
    h.write("static const int kCounterFontEm = %d, kCounterFontAscent = %d, kCounterFontDescent = %d;\n\n" % (EM, ascent, descent))
    h.write("// code, advance (1/64 px), ink box from the pen at the top of the line (left, top), its size, where its ink starts.\n")
    h.write("struct CounterGlyph { uint32_t code; int32_t advance64; int16_t left, top; uint16_t w, h; uint32_t at; };\n")
    h.write("static const CounterGlyph kCounterGlyphs[] = {\n")
    for g in glyphs:
        h.write("    {0x%04x, %d, %d, %d, %d, %d, %d},\n" % g)
    h.write("};\n\n")
    h.write("static const uint8_t kCounterInk[] = {\n")
    for i in range(0, len(ink), 24):
        h.write("    " + ",".join(str(b) for b in ink[i:i + 24]) + ",\n")
    h.write("};\n")
print("%d letters, %d bytes of ink, ascent %d, descent %d" % (len(glyphs), len(ink), ascent, descent))
