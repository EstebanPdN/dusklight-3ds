#!/usr/bin/env python3
"""Build Source/platforms/3ds/native/lower_screen.zst, the lower-screen picture.

The blob is the crest picture as RGB565, 320x240, row-major, at full brightness.
The console darkens it itself (title 15 %, file select and play 45 %) and draws
"Press any button" over it with the game's own font (d_a_title.cpp).

Needs Pillow:  python3 Tools/3ds/make_lower_screen_art.py assets/3ds/title-bottom.png
"""
import argparse
import subprocess
from pathlib import Path

from PIL import Image, ImageFilter

W, H = 320, 240

root = Path(__file__).resolve().parents[2]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("source", type=Path)
p.add_argument("--output", type=Path, default=root / "Source/platforms/3ds/native/lower_screen.zst")
p.add_argument("--preview", type=Path, help="PNG of the title and play brightness side by side")
a = p.parse_args()

src = Image.open(a.source).convert("RGB")
# Fill the 4:3 lower screen, cropping the longer side around the centre.
scale = max(W / src.width, H / src.height)
size = (round(src.width * scale), round(src.height * scale))
bg = src.resize(size, Image.LANCZOS)
left, top = (size[0] - W) // 2, (size[1] - H) // 2
bg = bg.crop((left, top, left + W, top + H))
bg = bg.filter(ImageFilter.UnsharpMask(radius=1.0, percent=50, threshold=2))

pixels = bytearray()
for r, g, b in bg.get_flattened_data():
    pixels += (((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)).to_bytes(2, "little")
blob = bytes(pixels)
raw = a.output.with_suffix(".raw")
raw.write_bytes(blob)
subprocess.run(["zstd", "-19", "-f", "-q", str(raw), "-o", str(a.output)], check=True)
raw.unlink()
print(f"{a.output}: {a.output.stat().st_size} bytes ({len(blob)} raw)")

if a.preview:
    sheet = Image.new("RGB", (W * 2 + 8, H), (0, 0, 0))
    sheet.paste(bg.point(lambda v: v * 85 // 100), (0, 0))
    sheet.paste(bg.point(lambda v: v * 55 // 100), (W + 8, 0))
    sheet.resize((sheet.width * 2, H * 2), Image.NEAREST).save(a.preview)
