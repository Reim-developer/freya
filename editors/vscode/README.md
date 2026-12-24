# Freya for Visual Studio Code

<p align="center">
  <img src="images/icon.png" alt="Freya: a pink hippopotamus" width="128">
</p>

Syntax highlighting, snippets, and the FreyaLSP language
server for `.frey` files: diagnostics from the real Freya
checker, hover, go to definition, references, semantic
rename, completion, signature help, document and workspace
symbols, semantic tokens, inlay hints, code actions, and
formatting.

## Release channels

The extension ships on two channels, and the FreyaLSP
binary it launches is selected on the same two channels:

| Channel | Extension version | FreyaLSP binary |
| --- | --- | --- |
| Stable | Even minor: `0.2.0`, `0.2.1`, `0.4.0` | `freya-lsp` from a stable Freya release |
| Nightly | Odd minor, monotonic build counter as patch: `0.3.1`, `0.3.2` | Nightly FreyaLSP, published as a Marketplace pre-release |

The Marketplace does not accept version suffixes such as
`0.2.0-nightly.20261223`, so the channel is encoded in the
minor number instead, and the nightly patch number is a
monotonic build counter. Date and commit identity are
recorded in the GitHub prerelease notes and the changelog,
not in the version. A nightly version always sorts after
the stable release it follows and before the next stable
release, and a published Marketplace version is never
reused or replaced. The minor number never rolls over
into the major number: after `0.98.x` stable and
`0.99.<build>` nightly comes `0.100.0`, not `1.0.0`.
Version `1.0.0` is a stability decision, never an
arithmetic consequence.

Extension nightlies are published when the extension or
the LSP protocol surface changes, not on every Freya
merge: the extension is a thin client, and Freya nightlies
already carry the matching `freya-lsp` binary. Each
nightly is attached to an immutable GitHub prerelease
(`vscode-nightly-v<version>`) whose notes name the commit
and the Freya nightly it pairs with.

Install the stable extension from the Marketplace, or
install a `.vsix` from a GitHub release:

```sh
code --install-extension freya-vscode-stable-0.2.0.vsix
code --install-extension freya-vscode-nightly-0.3.1.vsix
```

To follow nightly builds on the Marketplace, open the
extension page in VS Code and choose **Switch to
Pre-Release Version**; choose **Switch to Release Version**
to return to stable. Each `vscode-nightly-v<version>`
GitHub prerelease carries the same nightly `.vsix` as a
release asset for manual installation.

## Requirements

Compatibility: extension `0.2.x` stable and `0.3.x`
nightly require FreyaLSP from Freya `0.2.0` or a Freya
nightly build dated 2026-12-22 or later. The server is
external and ships with Freya, not inside the extension,
so the extension and server versions are stated together
in every release note rather than implied. Older servers
may lack current protocol features such as module-tree
linkage diagnostics.

Install Freya so `freya-lsp` is on your `PATH`. The server
ships beside the `freya` binary in every distribution
archive. When only `freya` is installed, point the
extension at it instead:

```json
{
  "freya.server.path": "freya",
  "freya.server.args": ["lsp"]
}
```

## Selecting the FreyaLSP channel

Run **Freya: Select Language Server Channel** from the
command palette, or set `freya.channel` to `"stable"` (the
default) or `"nightly"`. The server restarts when the
channel or a `freya.server.*` setting changes.

- Stable launches `freya.server.stablePath`, default
  `freya-lsp`.
- Nightly launches `freya.server.nightlyPath` when set.
  Otherwise it uses the first existing binary in the
  nightly install convention, `$FREYA_HOME/nightly/bin/`
  then `~/.freya/nightly/bin/`, and falls back to
  `freya-lsp-nightly` on the `PATH`. Unpack a nightly
  Freya archive into `~/.freya/nightly/` to use the
  convention with no settings.
- `freya.server.path` is an explicit override: when set,
  it wins over the channel. Clear it to launch the
  selected channel's binary.

## Settings

- `freya.channel`: `stable` or `nightly`. Default
  `stable`.
- `freya.server.path`: explicit server binary overriding
  the channel. Default empty.
- `freya.server.stablePath`: stable server binary, default
  `freya-lsp`.
- `freya.server.nightlyPath`: nightly server binary,
  default empty (convention install, then
  `freya-lsp-nightly`).
- `freya.server.args`: server arguments, default
  `["--stdio"]`.
- `freya.backgroundIndex`: scan the workspace in the
  background so symbols, references, and rename cover
  unopened files. Default on.
- `freya.inlayHints.parameterNames`: parameter names at
  call sites. Default on.
- `freya.inlayHints.typeHints`: inferred types for bindings
  without an annotation. Default on.

Run **Freya: Restart Language Server** from the command
palette to restart the server without changing settings.

## Building from source

```sh
cd editors/vscode
npm ci
npm test
npm run package:stable
npm run package:nightly
```

`package:stable` produces `freya-vscode-stable-<version>.vsix`
and `package:nightly` produces
`freya-vscode-nightly-<version>.vsix` marked as a
pre-release, each with a `.sha256` checksum file beside it.
Packaging never modifies the committed `package.json`
version.
