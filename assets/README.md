# Freya icon

The Freya mascot is a goofy pink hippopotamus: flat
geometric facets, round ears, a wide snout, white buck
teeth, an open drooling mouth, and one winking eye. It is
deliberately not a letterform and not a generic animal
silhouette; the pink mass, the ears, and the white teeth
are the recognition cues, and they survive at 16 pixels,
where the drool and the wink simply drop out.

## Source and variants

`freya-source.png` is the source artwork supplied by the
project owner: the hippo and the word "Freya" tightly
cropped on a full-bleed teal ground, with no white corners
and no excess margin. Every other file here is derived
from it by `derive.py`. The teal ground is part of the
artwork and stays full-bleed in every variant, so the
mark reads the same on light and dark surfaces. The
script writes:

- `freya-16.png` to `freya-512.png`: the text-free hippo,
  for installers, favicons, file icons, and other small
  surfaces where the word would not read.
- `freya-text-256.png`, `freya-text-512.png`, and
  `freya-text-1024.png`: the hippo with the word "Freya",
  for the VS Code extension, the documentation, and the
  README, where the word stays legible.
- `freya.ico`: multi-size Windows icon (16 to 256 px),
  text-free, used by the MSI as the product icon.
- `freya.icns`: macOS icon, text-free, shipped in the
  `.pkg` payload under `share/freya`.

Derived copies also live where each surface requires them:
`editors/vscode/images/`, `docs/images/`, `theme/`
(mdBook favicon), `packaging/windows/` (installer
bitmaps), and `packaging/macos/resources/` (installer
background). Regenerate everything after any source change
with:

```sh
python3 assets/derive.py
```

## License

The artwork is original work for this project, supplied by
the project owner. Copyright 2026 Scheherazade. It is
licensed under Apache-2.0 with the rest of Freya; see
[LICENSE](../LICENSE) and [NOTICE](../NOTICE). No stock,
traced, or third-party artwork is used.
