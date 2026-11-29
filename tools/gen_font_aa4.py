"""Bake compact anti-aliased fonts for the MCU UI and the USB bootloader.

Font: Selawik Bold (tools/fonts/selawkb.ttf, Microsoft's open Segoe UI substitute, SIL Open Font License 1.1 -
tools/fonts/OFL-Selawik.txt). 4x supersampled, LANCZOS downsample, 4-bit alpha, two pixels per byte (high nibble
first), each glyph starts on a byte; only the characters each firmware needs (sparse table, looked up by a char string).
The cell height and baseline are fixed per size (REF_METRICS, the values of the Segoe UI Bold the UI was laid out
with): Selawik has the same cap height and nearly the same advances, but smaller line-spacing values, so without this
every text row would move.
Outputs:
  V3F/User/font_aa4.h   application UI
  Boot/User/font_boot.h bootloader status screen
Usage: python tools/gen_font_aa4.py
"""
import os
from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FONT_FILE = "tools/fonts/selawkb.ttf"
FONT_PATH = os.path.join(ROOT, FONT_FILE)
SUPERSAMPLE = 4
# PIL size -> (ascent, descent) in supersampled pixels: cell height = (a + d) / 4, baseline at a / 4
REF_METRICS = {80: (87, 21), 114: (124, 29), 180: (195, 46)}

DIGITS = "0123456789"

# file -> list of (PIL size, C prefix, characters). Keep the sets small: the V3F images are tight.
OUTPUTS = {
    os.path.join("V3F", "User", "font_aa4.h"): [
        (114, "font38", " +-.0123456789" "Inputs" "Input" "Design" "Settings" "Update" "DarkCyanAmberLightSynth"
                        "< Back" "Source" "Gain" "Pad" "Phantom" "Mic" "Hi-Z" "On" "Off" "48V" "dB" "LEDs" "Brightness" "%" "Speed" "Slow" "Normal" "Fast"
                        "48V Color" "48V Level" "Gain Color" "Gain Level" "Overlap" "Mix" "Replace"
                        "Routing" "Line 12345678" "Phones LR" "USB" "Headphones" "Pages" "Outputs" "XLR" "AES /" "Screen" "Screensaver" "Delay" "Peak Hold" "Source" "RTA" "Inputs" "USB 1/2" "s"
                        "Filters" "HP Freq" "HP Slope" "LP Freq" "LP Slope" "Link" "AES 1234" "HP+LP" "Hz" "k"
                        "Red" "Orange" "Amber" "Yellow" "Lime" "Green" "Mint" "Cyan" "Sky" "Blue" "Violet" "Pink" "White"
                        + "".join(chr(c) for c in range(0x20, 0x7F))),   # full ASCII: EQ preset names
        (80,  "font27", " -.:=" + DIGITS + "dBFSMicHZuteIn" "LPpkAO"
                        "Press: restart into" "USB update mode" "Turn: cancel" "48V" "Pad" "+" "/" "Input" "USB"
                        + "".join(chr(c) for c in range(0x20, 0x7F))),   # full ASCII: Network page stream names
        (180, "fontbig", " -.0123456789"),     # Headphones page volume
    ],
    os.path.join("Boot", "User", "font_boot.h"): [
        (80,  "font27", " -.%:" + DIGITS + "Firmware update" "Connect USB-C to the PC" "Waiting for PC" "Erasing" "Writing"
                        "Verifying" "Done" "restarting" "Error" "V3F V5F RP2354" "No valid app" "Recovery"
                        "Bootloader" "USB connected" "Press: cancel" "Turn"),
    ],
}


def bake(pil_size, chars):
    font = ImageFont.truetype(FONT_PATH, pil_size)
    ascent, descent = REF_METRICS.get(pil_size) or font.getmetrics()
    cell_h_super = ascent + descent
    h = round(cell_h_super / SUPERSAMPLE)
    chars = "".join(sorted(set(chars)))
    glyphs, blob = [], bytearray()
    for ch in chars:
        adv_super = round(font.getlength(ch))
        adv = max(1, round(adv_super / SUPERSAMPLE))
        if ch == " " or adv_super <= 0:
            glyphs.append((ch, 0, adv, 0))
            continue
        canvas = Image.new("L", (adv_super, cell_h_super), 0)
        ImageDraw.Draw(canvas).text((0, ascent), ch, font=font, fill=255, anchor="ls")   # baseline at the ref ascent
        w = max(1, round(adv_super / SUPERSAMPLE))
        px = canvas.resize((w, h), Image.LANCZOS).load()
        off = len(blob)
        nib = [(px[x, y] + 8) // 17 for y in range(h) for x in range(w)]   # 0..255 -> 0..15
        if len(nib) % 2:
            nib.append(0)
        for i in range(0, len(nib), 2):
            blob.append((nib[i] << 4) | nib[i + 1])
        glyphs.append((ch, w, adv, off))
    return h, chars, glyphs, blob


def rle_glyph(nib):
    """V3F glyph compression (decoded by ui.c draw_text), tokens:
         0x00-0x3F  run of (t & 0x3F) + 1 transparent pixels (alpha 0)
         0x40-0x7F  run of (t & 0x3F) + 1 opaque pixels (alpha 15)
         0x80-0xFF  (t & 0x7F) + 1 literal 4-bit alphas follow, 2 per byte, high nibble first"""
    out, i, n = bytearray(), 0, len(nib)
    while i < n:
        v = nib[i]
        if v in (0, 15):
            j = i
            while j < n and nib[j] == v and j - i < 64:
                j += 1
            out.append((0x40 if v == 15 else 0x00) | (j - i - 1))
            i = j
            continue
        j = i
        while j < n and j - i < 128 and not (nib[j] in (0, 15) and j + 1 < n and nib[j + 1] == nib[j]):
            j += 1
        if j == i:
            j = i + 1
        out.append(0x80 | (j - i - 1))
        lit = nib[i:j] + ([0] if (j - i) % 2 else [])
        for k in range(0, len(lit), 2):
            out.append(lit[k] << 4 | lit[k + 1])
        i = j
    return out


def compress(h, glyphs, blob):
    """re-pack a raw 4-bit font as per-glyph RLE streams"""
    new_glyphs, new_blob = [], bytearray()
    for ch, w, adv, off in glyphs:
        if w == 0 or ch == " ":
            new_glyphs.append((ch, w, adv, 0))
            continue
        nib = []
        for k in range((w * h + 1) // 2):
            b = blob[off + k]
            nib += [b >> 4, b & 15]
        new_glyphs.append((ch, w, adv, len(new_blob)))
        new_blob += rle_glyph(nib[:w * h])
    return new_glyphs, new_blob


def c_char(ch):
    return "\\\\" if ch == "\\" else ("\\'" if ch == "'" else ch)


def write_header(path, fonts, rle=False):
    out = ["// Generated by tools/gen_font_aa4.py -- do not hand-edit.",
           f"// Source: {FONT_FILE} (Selawik Bold, SIL OFL 1.1, tools/fonts/OFL-Selawik.txt), {SUPERSAMPLE}x supersampled + LANCZOS, 4-bit alpha (high nibble first)" +
           (", RLE per glyph (see rle_glyph())." if rle else "."),
           "#pragma once", "#include <stdint.h>", "",
           "typedef struct { uint8_t width, advance; uint16_t offset; } AA4Glyph;",
           "typedef struct { uint8_t height; const char *chars; const AA4Glyph *glyphs; const uint8_t *bitmap; } AA4Font;", ""]
    total = 0
    for size, prefix, chars in fonts:
        h, chars, glyphs, blob = bake(size, chars)
        if rle:
            glyphs, blob = compress(h, glyphs, blob)
        total += len(blob) + 4 * len(glyphs)
        out.append(f"static const AA4Glyph {prefix}_glyphs[{len(glyphs)}] = {{")
        for ch, w, adv, off in glyphs:
            out.append(f"    {{{w}, {adv}, {off}}},   /* '{c_char(ch)}' */")
        out.append("};")
        out.append(f"static const uint8_t {prefix}_bitmap[{len(blob)}] = {{")
        for i in range(0, len(blob), 24):
            out.append("    " + ", ".join(str(b) for b in blob[i:i + 24]) + ",")
        out.append("};")
        esc = chars.replace("\\", "\\\\").replace('"', '\\"')
        out.append(f'static const AA4Font {prefix} = {{ {h}, "{esc}", {prefix}_glyphs, {prefix}_bitmap }};')
        out.append("")
        print(f"  {prefix}: height {h}, {len(glyphs)} glyphs, {len(blob)} bitmap bytes")
    full = os.path.join(ROOT, path)
    os.makedirs(os.path.dirname(full), exist_ok=True)
    with open(full, "w", newline="\n") as f:
        f.write("\n".join(out) + "\n")
    print(f"wrote {path} (~{total} bytes of tables)")


def main():
    for path, fonts in OUTPUTS.items():
        write_header(path, fonts, rle=path.startswith("V3F"))   # the bootloader keeps the raw format


if __name__ == "__main__":
    main()
