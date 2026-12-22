# Changelog

All notable changes to the Freya VS Code extension are
documented here. Stable releases use an even minor version;
nightly prereleases use the following odd minor with a
monotonic build counter as the patch number (for example
`0.3.1` and `0.3.2` are the first nightlies between
stable `0.2.x` and stable `0.4.0`). Nightly date and
commit identity are recorded in the GitHub prerelease
notes.

## Unreleased

- Separate stable and nightly release channels for the
  extension package and for the FreyaLSP binary it launches.
- Compatibility: requires FreyaLSP from Freya `0.2.0` or a
  Freya nightly build dated 2026-12-22 or later.
- `freya.channel`, `freya.server.stablePath`, and
  `freya.server.nightlyPath` settings, plus the
  **Freya: Select Language Server Channel** command. An
  explicit `freya.server.path` still overrides the channel.

## 0.2.0

- First stable-channel release version. The extension
  version moves from `0.1.0` to the even-minor stable
  scheme; no language server behavior changes with the
  renumbering itself.

## 0.1.0

- Syntax highlighting, snippets, and the FreyaLSP client:
  diagnostics, hover, definition, references, rename,
  completion, signature help, symbols, semantic tokens,
  inlay hints, code actions, and formatting.
