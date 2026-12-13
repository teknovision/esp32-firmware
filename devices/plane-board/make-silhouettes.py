#!/usr/bin/env python3
"""Make the 1-bit top-down plane pictures for the plane board.

Shapes come from tar1090 by wiedehopf (github.com/wiedehopf/tar1090, html/markers.js),
licensed GPL v2 or later. Some shapes inside it carry their own CC BY 4.0 credit.

Run:  .venv/bin/python make-silhouettes.py <path to markers.js>
      (the path is required, so a stray file left in a shared folder like /tmp is never picked up by accident)
Out:  plane-silhouettes/<shape>.png, black plane on white, nose up, SIZE x SIZE px.

We read markers.js as plain text and do not run it. Path data may only hold SVG path letters and numbers,
the viewBox and transform only numbers and a few transform words, so odd text in a changed download stops
the script instead of reaching ImageMagick. That lowers the risk; it is not a full guard, so only feed it a
markers.js from the tar1090 repository.
ImageMagick draws the SVG big, then Pillow shrinks it and cuts it to pure black and white.
"""
import html
import re
import subprocess
import sys
import tempfile
from pathlib import Path

from PIL import Image

SIZE = 130          # final box in px, matches the left panel on the screen
OVERSAMPLE = 4      # draw 4x bigger first so the shrunk edges are clean
HERE = Path(__file__).resolve().parent
OUT = HERE / "plane-silhouettes"

# The board picks one of these by ICAO type code (see pick_silhouette in plane-board-common.yaml).
SHAPES = [
    "a320", "b738", "heavy_2e", "heavy_4e", "a380", "airliner",
    "jet_swept", "jet_nonswept", "twin_large", "twin_small", "cessna", "helicopter",
    "glider", "balloon",  # added 13 Dec 2026 for the type table (make-typeclass.py kinds 10 and 11)
]


def shape_block(js: str, name: str) -> str:
    start = js.index(f"\n    '{name}': {{")
    end = re.compile(r"\n    \},?\n").search(js, start)
    return js[start:end.end()]


def js_strings(text: str) -> list[str]:
    # One JS string literal or an array of them; markers.js never escapes quotes inside paths.
    return [a or b for a, b in re.findall(r"'([^']*)'|\"([^\"]*)\"", text)]


def field(block: str, key: str):
    m = re.search(rf"\n\s*{key}\s*:\s*(\[.*?\]|'[^']*'|\"[^\"]*\"|[-0-9.]+|true|false)", block, re.S)
    return m.group(1) if m else None


PATH_OK = re.compile(r"[MmLlHhVvCcSsQqTtAaZz0-9eE.,\s+-]*")
VIEWBOX_OK = re.compile(r"[0-9eE.,\s+-]*")
TRANSFORM_OK = re.compile(r"(?:\s*(?:translate|scale|rotate|matrix)\([0-9eE.,\s+-]*\)\s*)*")


def checked(value: str, rule: re.Pattern, what: str) -> str:
    # Stop on anything outside the allowed characters, then escape it for the XML attribute anyway
    if not rule.fullmatch(value):
        raise SystemExit(f"unexpected characters in {what}: {value[:60]!r}")
    return html.escape(value, quote=True)


def to_svg(block: str, px_w: int, px_h: int) -> str:
    view_box = checked(js_strings(field(block, "viewBox"))[0], VIEWBOX_OK, "viewBox")
    paths = [checked(d, PATH_OK, "path") for d in js_strings(field(block, "path"))]
    transform = field(block, "transform")
    no_aspect = field(block, "noAspect") == "true"
    g = f'<g transform="{checked(js_strings(transform)[0], TRANSFORM_OK, "transform")}">' if transform else "<g>"
    body = "".join(f'<path fill="black" stroke="none" d="{d}"/>' for d in paths)
    aspect = ' preserveAspectRatio="none"' if no_aspect else ""
    return (f'<svg xmlns="http://www.w3.org/2000/svg" version="1.1" viewBox="{view_box}"{aspect} '
            f'width="{px_w}" height="{px_h}"><rect x="-1000" y="-1000" width="3000" height="3000" fill="white"/>'
            f"{g}{body}</g></svg>")


def render(block: str, name: str, tmp: Path) -> Image.Image:
    w, h = float(field(block, "w")), float(field(block, "h"))
    # A changed or odd download could ask for a huge or empty picture; stop before ImageMagick gets it.
    # "not 1 <= w <= 1000" also catches NaN, which fails every comparison.
    if not (1 <= w <= 1000) or not (1 <= h <= 1000):
        raise SystemExit(f"{name}: width {w} or height {h} is outside 1 to 1000")
    k = SIZE * OVERSAMPLE / max(w, h)
    px_w, px_h = round(w * k), round(h * k)
    svg = tmp / f"{name}.svg"
    png = tmp / f"{name}.png"
    svg.write_text(to_svg(block, px_w, px_h))
    subprocess.run(["magick", "-background", "white", str(svg), "-flatten", str(png)], check=True)
    img = Image.open(png).convert("L")
    # Trim the empty margin so every plane fills the box the same way.
    bbox = Image.eval(img, lambda v: 255 - v).getbbox()
    img = img.crop(bbox)
    fit = (SIZE - 4) / max(img.size)
    img = img.resize((max(1, round(img.width * fit)), max(1, round(img.height * fit))), Image.LANCZOS)
    canvas = Image.new("L", (SIZE, SIZE), 255)
    canvas.paste(img, ((SIZE - img.width) // 2, (SIZE - img.height) // 2))
    return canvas.point(lambda v: 255 if v >= 128 else 0).convert("1")


def main() -> None:
    if len(sys.argv) != 2:
        raise SystemExit("usage: make-silhouettes.py <path to markers.js>")
    src = Path(sys.argv[1])
    js = src.read_text()
    OUT.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory() as t:
        for name in SHAPES:
            img = render(shape_block(js, name), name, Path(t))
            img.save(OUT / f"{name}.png")
            print(f"{name}: {img.size[0]}x{img.size[1]}")


if __name__ == "__main__":
    main()
