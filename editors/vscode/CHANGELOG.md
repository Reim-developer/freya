# Changelog

All notable changes to the Freya VS Code extension are
documented here. Stable releases use an even minor version;
nightly prereleases use the following odd minor with the
build date as the patch number (for example `0.3.20261223`
is the nightly built on 2026-12-23, between stable `0.2.x`
and stable `0.4.0`).

## Unreleased

- Separate stable and nightly release channels for the
  extension package and for the FreyaLSP binary it launches.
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
