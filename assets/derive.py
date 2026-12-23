#!/usr/bin/env python3
"""Derive every Freya icon asset from assets/freya-source.webp.

The source artwork is the pink hippopotamus supplied by the
project owner (see assets/README.md): flat geometric shapes
and the word "Freya" on a white ground, with no border.
This script removes the white ground cleanly, then writes:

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

Background removal is a border flood fill, not a global
white-to-transparent swap: the white teeth enclosed by the
snout are interior white and stay opaque, while the white
ground connected to the image border becomes transparent.
Anti-aliased edge pixels next to the ground get partial
alpha and are un-blended from white, so no pale fringe or
dark outline appears on light or dark surfaces.

Requires Pillow, NumPy, and SciPy. Run from the repository
root: python3 assets/derive.py
"""

import base64
import io
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont
from scipy import ndimage

ROOT = Path(__file__).resolve().parent.parent
ASSETS = ROOT / "assets"
SOURCE = ASSETS / "freya-source.webp"

# Near-white threshold for the ground. The palest artwork
# color (the snout highlight) is far below this in its
# darkest channel, so only ground and edge blends qualify.
NEAR_WHITE = 242


def remove_ground(image):
    """Return RGBA with the border-connected white removed."""
    rgb = np.asarray(image.convert("RGB")).astype(np.float64)
    near_white = rgb.min(axis=2) >= NEAR_WHITE
    labels, _ = ndimage.label(near_white)
    border = np.unique(np.concatenate([
        labels[0, :], labels[-1, :], labels[:, 0], labels[:, -1]]))
    ground = np.isin(labels, border[border != 0])

    alpha = np.full(ground.shape, 255.0)
    alpha[ground] = 0.0

    # Edge pixels touching the ground are blends of artwork
    # color with white. Recover coverage from the distance
    # to white and un-blend, instead of leaving a pale halo.
    edge = ndimage.binary_dilation(ground) & ~ground
    distance = 255.0 - rgb.min(axis=2)
    coverage = np.clip(distance / (255.0 - NEAR_WHITE + 24.0), 0.0, 1.0)
    soft = edge & (rgb.min(axis=2) > 180)
    alpha[soft] = 255.0 * coverage[soft]
    a = (alpha / 255.0)[..., None]
    unblended = np.where(
        soft[..., None] & (a > 0),
        np.clip((rgb - (1.0 - a) * 255.0) / np.maximum(a, 1e-6),
                0, 255),
        rgb)

    rgba = np.dstack([unblended, alpha]).astype(np.uint8)
    return Image.fromarray(rgba, "RGBA")


def content_box(image, y_max=None):
    """Bounding box of opaque pixels, optionally above y_max."""
    alpha = np.asarray(image)[:, :, 3]
    if y_max is not None:
        alpha = alpha[:y_max, :]
    ys, xs = np.where(alpha > 8)
    return xs.min(), ys.min(), xs.max() + 1, ys.max() + 1


def square(image, box, pad_ratio):
    """Crop to box and center on a transparent square."""
    crop = image.crop(box)
    side = int(max(crop.size) * (1.0 + 2.0 * pad_ratio))
    canvas = Image.new("RGBA", (side, side), (0, 0, 0, 0))
    canvas.alpha_composite(
        crop, ((side - crop.width) // 2, (side - crop.height) // 2))
    return canvas


def save_png(image, size, path):
    path.parent.mkdir(parents=True, exist_ok=True)
    resized = image.resize((size, size), Image.LANCZOS)
    # Lanczos can leave alpha 1 in empty corners; a border
    # check (and some icon loaders) want true transparency.
    pixels = np.asarray(resized).copy()
    pixels[pixels[:, :, 3] <= 8] = 0
    Image.fromarray(pixels, "RGBA").save(path)
    print(f"wrote {path.relative_to(ROOT)} ({size}x{size})")


def font(size):
    for candidate in (
            "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
            "/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf"):
        if Path(candidate).is_file():
            return ImageFont.truetype(candidate, size)
    return ImageFont.load_default()


def main():
    source = Image.open(SOURCE)
    if source.size != (1600, 1600):
        raise SystemExit(f"unexpected source size {source.size}")
    cutout = remove_ground(source)

    # The word sits below a clear horizontal gap; everything
    # above the gap is the hippo. Find the gap from the row
    # profile instead of hard-coding pixel rows.
    alpha = np.asarray(cutout)[:, :, 3]
    rows = (alpha > 8).sum(axis=1)
    runs = []
    start = None
    for y, count in enumerate(rows):
        if count and start is None:
            start = y
        if not count and start is not None:
            runs.append((start, y))
            start = None
    if start is not None:
        runs.append((start, len(rows)))
    if len(runs) != 2:
        raise SystemExit(f"expected hippo and word runs, got {runs}")
    hippo_bottom = runs[0][1]

    hippo = square(cutout, content_box(cutout, hippo_bottom), 0.02)
    lockup = square(cutout, content_box(cutout), 0.03)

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
    # pale-pink panel at the left.
    banner = Image.new("RGB", (493, 58), (255, 255, 255))
    mark = hippo.resize((52, 52), Image.LANCZOS)
    banner.paste(mark, (493 - 60, 3), mark)
    banner.save(ROOT / "packaging/windows/banner.bmp")
    print("wrote packaging/windows/banner.bmp (493x58)")

    dialog = Image.new("RGB", (493, 312), (255, 255, 255))
    draw = ImageDraw.Draw(dialog)
    draw.rectangle([0, 0, 163, 312], fill=(255, 240, 246))
    lock = lockup.resize((150, 150), Image.LANCZOS)
    dialog.paste(lock, (7, 70), lock)
    dialog.save(ROOT / "packaging/windows/dialog.bmp")
    print("wrote packaging/windows/dialog.bmp (493x312)")

    # macOS installer background: the lockup centered on
    # white at the size Installer.app presents.
    background = Image.new("RGB", (620, 418), (255, 255, 255))
    lock = lockup.resize((300, 300), Image.LANCZOS)
    background.paste(lock, ((620 - 300) // 2, 40), lock)
    background.save(ROOT / "packaging/macos/resources/background.png")
    print("wrote packaging/macos/resources/background.png (620x418)")



if __name__ == "__main__":
    main()
