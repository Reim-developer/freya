#!/usr/bin/env python3
"""Derive every Freya icon asset from assets/freya-source.png.

The source artwork is the pink hippopotamus supplied by the
project owner (see assets/README.md): flat geometric shapes,
oversized white buck teeth, a drooling open mouth, and the
word "Freya", tightly cropped on a full-bleed teal ground
with no white corners and no excess margin. This script
writes:

- text-free hippo PNGs at 16..512 px (installer, favicon,
  and other small surfaces, where the word would not read);
- hippo-plus-"Freya" PNGs at 256..1024 px (extension,
  documentation, and README, where the word stays legible);
- a multi-size Windows .ico and a macOS .icns, both
  text-free;
- the VS Code extension icon (with text) and file icon
  (text-free);
- the Windows installer banner/dialog bitmaps;
- the macOS installer background;
- the documentation logo and favicon.

The teal ground is part of the artwork and is kept
full-bleed in every variant: corners are teal, never
white and never transparent, so the mark reads the same
on light and dark surfaces. The text-free variant is a
square crop around the hippo that excludes the word; the
lockup is the source frame unchanged.

Requires Pillow. Run from the repository root:
python3 assets/derive.py
"""

import base64
import io
from pathlib import Path

from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parent.parent
ASSETS = ROOT / "assets"
SOURCE = ASSETS / "freya-source.png"

# Square crop around the hippo in the 1600x1600 source,
# excluding the word at the bottom. The ears, snout,
# teeth, and drool all sit inside it with a small teal
# margin on every side.
HIPPO_BOX = (160, 80, 1440, 1360)

TEAL = (0, 114, 156)


def save_png(image, size, path):
    path.parent.mkdir(parents=True, exist_ok=True)
    image.resize((size, size), Image.LANCZOS).save(path)
    print(f"wrote {path.relative_to(ROOT)} ({size}x{size})")


def main():
    source = Image.open(SOURCE).convert("RGB")
    if source.size != (1600, 1600):
        raise SystemExit(f"unexpected source size {source.size}")
    corners = [source.getpixel(point) for point in
               ((0, 0), (1599, 0), (0, 1599), (1599, 1599))]
    if any(abs(c[0] - TEAL[0]) > 8 or abs(c[1] - TEAL[1]) > 8
           or abs(c[2] - TEAL[2]) > 8 for c in corners):
        raise SystemExit(f"source corners are not teal: {corners}")

    hippo = source.crop(HIPPO_BOX)
    lockup = source

    for size in (16, 32, 48, 64, 128, 256, 512):
        save_png(hippo, size, ASSETS / f"freya-{size}.png")
    for size in (256, 512, 1024):
        save_png(lockup, size, ASSETS / f"freya-text-{size}.png")

    # Windows icon: every size Windows asks for, text-free.
    ico_path = ASSETS / "freya.ico"
    hippo.resize((256, 256), Image.LANCZOS).save(
        ico_path, format="ICO",
        sizes=[(16, 16), (24, 24), (32, 32), (48, 48),
               (64, 64), (128, 128), (256, 256)])
    print(f"wrote {ico_path.relative_to(ROOT)}")

    # macOS icon: text-free, up to 1024 for Retina.
    icns_path = ASSETS / "freya.icns"
    hippo.resize((1024, 1024), Image.LANCZOS).save(
        icns_path, format="ICNS")
    print(f"wrote {icns_path.relative_to(ROOT)}")

    # VS Code: marketplace icon carries the word; the .frey
    # file icon is the text-free hippo.
    save_png(lockup, 256, ROOT / "editors/vscode/images/icon.png")
    save_png(hippo, 128, ROOT / "editors/vscode/images/freya-file.png")

    # Documentation: logo with the word, favicon without.
    save_png(lockup, 512, ROOT / "docs/images/freya.png")
    save_png(hippo, 64, ROOT / "theme/favicon.png")
    buffer = io.BytesIO()
    hippo.resize((64, 64), Image.LANCZOS).save(buffer, format="PNG")
    encoded = base64.b64encode(buffer.getvalue()).decode("ascii")
    (ROOT / "theme/favicon.svg").write_text(
        '<svg xmlns="http://www.w3.org/2000/svg" '
        'viewBox="0 0 64 64" role="img" aria-label="Freya">\n'
        f'  <image width="64" height="64" '
        f'href="data:image/png;base64,{encoded}"/>\n</svg>\n',
        encoding="utf-8")
    print("wrote theme/favicon.svg")

    # Windows installer bitmaps. WiX UI banner is 493x58
    # with the title text over the left side, so the hippo
    # sits at the right; the dialog bitmap is 493x312 with
    # text over the right side, so the lockup sits in a
    # teal panel at the left, matching its own ground.
    banner = Image.new("RGB", (493, 58), (255, 255, 255))
    mark = hippo.resize((52, 52), Image.LANCZOS)
    banner.paste(mark, (493 - 60, 3))
    banner.save(ROOT / "packaging/windows/banner.bmp")
    print("wrote packaging/windows/banner.bmp (493x58)")

    dialog = Image.new("RGB", (493, 312), (255, 255, 255))
    draw = ImageDraw.Draw(dialog)
    draw.rectangle([0, 0, 163, 312], fill=TEAL)
    lock = lockup.resize((150, 150), Image.LANCZOS)
    dialog.paste(lock, (7, 70))
    dialog.save(ROOT / "packaging/windows/dialog.bmp")
    print("wrote packaging/windows/dialog.bmp (493x312)")

    # macOS installer background: the lockup centered on
    # its own teal ground at the size Installer.app
    # presents, so the frame edges are invisible.
    background = Image.new("RGB", (620, 418), TEAL)
    lock = lockup.resize((300, 300), Image.LANCZOS)
    background.paste(lock, ((620 - 300) // 2, 40))
    background.save(ROOT / "packaging/macos/resources/background.png")
    print("wrote packaging/macos/resources/background.png (620x418)")


if __name__ == "__main__":
    main()
