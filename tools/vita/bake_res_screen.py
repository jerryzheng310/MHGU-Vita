#!/usr/bin/env python3
"""Bake the startup diagnostic message into one small RGBA image header.

Why bake: the Vita build has no font, and Vita3K stubs both
sceGxmMapVertexUsseMemory and sceGxmMapFragmentUsseMemory (it logs "Stubbed
... always return success"), which makes a runtime text pipeline the hardest
possible thing to get right on exactly the emulator used for bring-up. So the
glyphs are rendered offline, rasterised into one tight RGBA image, and the
runtime draws a single textured quad over a cleared background.

Output: src/platform/vita/res_screen_image.h
  RES_MSG_W, RES_MSG_H, RES_MSG_PITCH, res_msg_rgba[]
The image is 8-bit RGBA; RGB is white, alpha is glyph coverage.
"""

import argparse
import os
import subprocess

FIRST, LAST = 32, 127
CELL_W, CELL_H = 10, 22
POINTSIZE = 15
BASELINE_Y = 3
FONT = "/usr/share/fonts/Adwaita/AdwaitaMono-Regular.ttf"
COUNT = LAST - FIRST + 1


def fail(step, exc):
    raise SystemExit(f"bake_res_screen: {step} failed: {exc}") from exc


def run(cmd):
    try:
        return subprocess.run(cmd, check=True, stdout=subprocess.PIPE)
    except (OSError, subprocess.CalledProcessError) as exc:
        fail("run " + " ".join(cmd[:2]), exc)
        raise AssertionError("fail() always raises") from exc


def write_text(path, text):
    try:
        with open(path, "w", encoding="utf-8") as handle:
            handle.write(text)
    except OSError as exc:
        fail("write " + path, exc)


def font_path(explicit):
    """Use the requested face if present, otherwise any installed monospace."""
    if explicit and os.path.exists(explicit):
        return explicit
    try:
        found = subprocess.run(["fc-list", ":spacing=mono", "file"], check=True,
                               stdout=subprocess.PIPE).stdout.decode().splitlines()
    except (OSError, subprocess.CalledProcessError) as exc:
        fail("locate a monospace font", exc)
        raise AssertionError("fail() always raises") from exc
    for line in found:
        path = line.split(":")[0].strip()
        if path.endswith((".ttf", ".otf")) and "Bold" not in path and "Italic" not in path:
            return path
    raise SystemExit("bake_res_screen: no monospace font found")


def render_strip(font):
    """Render one 10x22 cell per printable ASCII code as 8-bit gray pixels.

    Every character is annotated at its own grid offset, so cell alignment never
    depends on the font's advance width. ImageMagick writes raw gray to stdout,
    which needs no display server.
    """
    cmd = ["magick", "-size", f"{COUNT * CELL_W}x{CELL_H}", "xc:black",
           "-font", font, "-pointsize", str(POINTSIZE), "-fill", "white",
           "-gravity", "NorthWest"]
    for i, code in enumerate(range(FIRST, LAST + 1)):
        cmd += ["-annotate", f"+{i * CELL_W}+{BASELINE_Y}", chr(code)]
    cmd += ["-colorspace", "Gray", "-depth", "8", "gray:-"]
    return run(cmd).stdout


def glyph_cells(gray):
    """Slice the rendered strip into per-character coverage grids."""
    width = COUNT * CELL_W
    rows_total = len(gray) // width
    cells = {}
    for i, code in enumerate(range(FIRST, LAST + 1)):
        x0 = i * CELL_W
        rows = []
        for y in range(min(CELL_H, rows_total)):
            row = gray[y * width + x0: y * width + x0 + CELL_W]
            rows.append(list(row) + [0] * (CELL_W - len(row)))
        while len(rows) < CELL_H:
            rows.append([0] * CELL_W)
        cells[chr(code)] = rows
    return cells


def compose(cells, lines, scale, canvas):
    """Rasterise the message centred on a fixed RGBA canvas.

    A power-of-two canvas means the runtime texture needs no stride arithmetic:
    sceGxmTextureInitLinear can use it as-is.
    """
    width, height = canvas
    line_h = CELL_H * scale
    text_w = CELL_W * scale * max(len(line) for line in lines)
    text_h = line_h * len(lines)
    if text_w > width or text_h > height:
        raise SystemExit(f"bake_res_screen: text {text_w}x{text_h} does not fit "
                         f"canvas {width}x{height}")
    origin_x = (width - text_w) // 2
    origin_y = (height - text_h) // 2
    buf = bytearray(width * height * 4)
    for line_index, line in enumerate(lines):
        cursor_x = origin_x
        cursor_y = origin_y + line_index * line_h
        for char in line.upper():
            cell = cells.get(char, cells[" "])
            for gy in range(CELL_H):
                for gx in range(CELL_W):
                    value = cell[gy][gx]
                    if not value:
                        continue
                    for sy in range(scale):
                        start = ((cursor_y + gy * scale + sy) * width
                                 + cursor_x + gx * scale) * 4
                        for sx in range(scale):
                            off = start + sx * 4
                            buf[off] = 255
                            buf[off + 1] = 255
                            buf[off + 2] = 255
                            if value > buf[off + 3]:
                                buf[off + 3] = value
            cursor_x += CELL_W * scale
    return width, height, bytes(buf)


def emit(path, width, height, rgba, lines):
    chunks = [
        "/* Generated by tools/vita/bake_res_screen.py. Do not edit.\n",
        " * Baked startup diagnostic: " + " / ".join(lines) + "\n */\n",
        "#ifndef RES_SCREEN_IMAGE_H_\n#define RES_SCREEN_IMAGE_H_\n\n",
        f"#define RES_MSG_W {width}\n#define RES_MSG_H {height}\n",
        f"#define RES_MSG_PITCH {width * 4}\n\n",
        "static const unsigned char res_msg_rgba[] = {\n",
    ]
    for i in range(0, len(rgba), 24):
        chunks.append(",".join(str(b) for b in rgba[i:i + 24]) + ",\n")
    chunks.append("};\n\n#define RES_MSG_SIZE (int)sizeof(res_msg_rgba)\n\n")
    chunks.append("#endif /* RES_SCREEN_IMAGE_H_ */\n")
    write_text(path, "".join(chunks))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default="src/platform/vita/res_screen_image.h")
    ap.add_argument("--line1", default="RESOURCE CHECK FAILED")
    ap.add_argument("--line2", default="ROMFS IS EMPTY")
    ap.add_argument("--scale", type=int, default=2)
    ap.add_argument("--font", default=FONT)
    ap.add_argument("--canvas", default="512x128",
                    help="image size WxH; keep both power-of-two for linear GXM use")
    args = ap.parse_args()

    gray = render_strip(font_path(args.font))
    cells = glyph_cells(gray)
    lines = [args.line1, args.line2]
    canvas = tuple(int(v) for v in args.canvas.lower().split("x", 1))
    width, height, rgba = compose(cells, lines, args.scale, canvas)
    emit(args.out, width, height, rgba, lines)
    print(f"baked {width}x{height} ({len(rgba)} bytes) -> {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
