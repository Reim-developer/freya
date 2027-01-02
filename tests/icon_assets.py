#!/usr/bin/env python3
"""Static checks for the Freya mascot icon assets.

The artwork is the pink hippopotamus in assets/ (see
assets/README.md). This test pins the derived sizes and
every surface that references them, so a missing render, a
regressed placeholder, or a white corner fails on every
platform: text-free PNGs for small surfaces, the word
lockup for large ones, the Windows .ico and installer
bitmaps, the macOS .icns and package presentation, the
VS Code extension and file icons, and the documentation
logo and favicon. Standard library only.
"""

import base64
import json
import re
import xml.etree.ElementTree as ET
import struct
import sys
import zlib
from pathlib import Path

ROOT = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else Path.cwd()

failures = []


def check(condition, message):
    if condition:
        print(f"ok: {message}")
    else:
        failures.append(message)
        print(f"FAIL: {message}")


def png_pixels(path):
    """Decode an 8-bit RGB PNG to (width, height, rows)."""
    data = path.read_bytes()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"{path} is not a PNG")
    pos = 8
    width = height = None
    idat = b""
    while pos < len(data):
        length, kind = struct.unpack(">I4s", data[pos:pos + 8])
        chunk = data[pos + 8:pos + 8 + length]
        if kind == b"IHDR":
            width, height, depth, color = struct.unpack(
                ">IIBB", chunk[:10])
            if depth != 8 or color != 2:
                raise ValueError(
                    f"{path}: expected 8-bit RGB, got depth "
                    f"{depth} color type {color}")
        elif kind == b"IDAT":
            idat += chunk
        pos += 12 + length
    raw = zlib.decompress(idat)
    stride = width * 3
    rows = []
    prev = bytearray(stride)
    offset = 0
    for _ in range(height):
        kind = raw[offset]
        line = bytearray(raw[offset + 1:offset + 1 + stride])
        offset += 1 + stride
        for i in range(stride):
            left = line[i - 3] if i >= 3 else 0
            up = prev[i]
            up_left = prev[i - 3] if i >= 3 else 0
            if kind == 1:
                line[i] = (line[i] + left) & 0xFF
            elif kind == 2:
                line[i] = (line[i] + up) & 0xFF
            elif kind == 3:
                line[i] = (line[i] + (left + up) // 2) & 0xFF
            elif kind == 4:
                p = left + up - up_left
                pa, pb, pc = abs(p - left), abs(p - up), abs(p - up_left)
                predictor = left if pa <= pb and pa <= pc else (
                    up if pb <= pc else up_left)
                line[i] = (line[i] + predictor) & 0xFF
        rows.append(bytes(line))
        prev = line
    return width, height, rows


def check_png(relative, size):
    path = ROOT / relative
    check(path.is_file(), f"{relative} exists")
    if not path.is_file():
        return
    if size > 256:
        data = path.read_bytes()
        check(data[:8] == b"\x89PNG\r\n\x1a\n",
              f"{relative} is a PNG")
        width, height = struct.unpack(">II", data[16:24])
        check((width, height) == (size, size),
              f"{relative} is {size}x{size} (got {width}x{height})")
        return
    width, height, rows = png_pixels(path)
    check((width, height) == (size, size),
          f"{relative} is {size}x{size} (got {width}x{height})")
    corners = [rows[0][:3], rows[0][-3:], rows[-1][:3], rows[-1][-3:]]
    teal = (0, 114, 156)
    check(all(all(abs(pixel[channel] - teal[channel]) <= 16
                  for channel in range(3)) for pixel in corners),
          f"{relative} corners are teal (no white corners)")
    pink = sum(1 for row in rows
               for i in range(0, len(row), 3) if row[i] > 200)
    check(pink > size * size // 8,
          f"{relative} hippo fills the frame ({pink} pink px)")


def main():
    check((ROOT / "assets/freya-source.png").is_file(),
          "source artwork present")
    check((ROOT / "assets/derive.py").is_file(),
          "derivation script present")
    for size in (16, 32, 48, 64, 128, 256, 512):
        check_png(f"assets/freya-{size}.png", size)
    for size in (256, 512, 1024):
        check_png(f"assets/freya-text-{size}.png", size)

    ico = (ROOT / "assets/freya.ico").read_bytes()
    reserved, kind, count = struct.unpack("<HHH", ico[:6])
    check((reserved, kind) == (0, 1) and count >= 6,
          f"freya.ico holds {count} sizes")
    icns = (ROOT / "assets/freya.icns").read_bytes()
    check(icns[:4] == b"icns", "freya.icns magic")

    for relative, dims in (
            ("packaging/windows/banner.bmp", (493, 58)),
            ("packaging/windows/dialog.bmp", (493, 312))):
        data = (ROOT / relative).read_bytes()
        check(data[:2] == b"BM", f"{relative} is a bitmap")
        width, height = struct.unpack("<ii", data[18:26])
        check((width, abs(height)) == dims,
              f"{relative} is {dims[0]}x{dims[1]}")

    wxs_root = ET.parse(
        ROOT / "packaging/windows/freya.wxs").getroot()
    ns = {"w": "http://wixtoolset.org/schemas/v4/wxs"}
    icons = {icon.get("Id"): icon.get("SourceFile")
             for icon in wxs_root.findall(".//w:Icon", ns)}
    properties = {prop.get("Id"): prop.get("Value")
                  for prop in wxs_root.findall(".//w:Property", ns)}
    variables = {var.get("Id"): var.get("Value")
                 for var in wxs_root.findall(".//w:WixVariable", ns)}
    check(icons.get("FreyaIcon", "").endswith(r"assets\freya.ico")
          and properties.get("ARPPRODUCTICON") == "FreyaIcon",
          "freya.wxs product icon is assets/freya.ico")
    check(variables.get("WixUIBannerBmp", "").endswith(
              r"packaging\windows\banner.bmp"),
          "freya.wxs banner bitmap is the shipped banner.bmp")
    check(variables.get("WixUIDialogBmp", "").endswith(
              r"packaging\windows\dialog.bmp"),
          "freya.wxs dialog bitmap is the shipped dialog.bmp")

    build_pkg = (ROOT / "packaging/macos/build-pkg.sh").read_text(
        encoding="utf-8")
    for needle in ("productbuild", "distribution.xml",
                   "assets/freya.icns", "resources"):
        check(needle in build_pkg,
              f"build-pkg.sh references {needle}")
    check((ROOT / "packaging/macos/resources/background.png").is_file(),
          "macOS installer background exists")
    check((ROOT / "packaging/macos/resources/welcome.html").is_file(),
          "macOS installer welcome exists")

    linux = (ROOT / "packaging/linux/build-packages.sh").read_text(
        encoding="utf-8")
    check("hicolor/256x256/apps/freya.png" in linux,
          "Linux packages ship the hicolor icon")

    package = json.loads(
        (ROOT / "editors/vscode/package.json").read_text(
            encoding="utf-8"))
    check(package.get("icon") == "images/icon.png",
          "extension icon path")
    language = package["contributes"]["languages"][0]
    check(language.get("icon", {}).get("dark")
          == "./images/freya-file.png",
          ".frey file icon path")
    check_png("editors/vscode/images/icon.png", 256)
    check_png("editors/vscode/images/freya-file.png", 128)

    check_png("docs/images/freya.png", 512)
    check_png("theme/favicon.png", 64)
    favicon_svg = (ROOT / "theme/favicon.svg").read_text(
        encoding="utf-8")
    embedded = re.search(r"data:image/png;base64,([A-Za-z0-9+/=]+)",
                         favicon_svg)
    embedded_png = (base64.b64decode(embedded.group(1))
                    if embedded else b"")
    check(embedded_png[:8] == b"\x89PNG\r\n\x1a\n"
          and struct.unpack(">II", embedded_png[16:24]) == (64, 64),
          "theme favicon.svg embeds a 64x64 PNG")

    def img_src(relative):
        text = (ROOT / relative).read_text(encoding="utf-8")
        match = re.search(r'<img[^>]+src="([^"]+)"', text)
        return match.group(1) if match else ""

    check(img_src("README.md") == "assets/freya-text-512.png"
          and (ROOT / img_src("README.md")).is_file(),
          "README shows the lockup")
    check(img_src("docs/README.md") == "images/freya.png"
          and (ROOT / "docs" / img_src("docs/README.md")).is_file(),
          "documentation index shows the lockup")

    if failures:
        print(f"{len(failures)} icon check(s) failed")
        return 1
    print("all icon checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
