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
| Stable | Even minor: `0.2.0`, `0.2.1`, `0.4.0` | Released `freya-lsp` preferred, stable channel by default |
| Nightly | Odd minor, monotonic build counter as patch: `0.3.1`, `0.3.2` | Nightly FreyaLSP preferred, nightly channel by default, published as a Marketplace pre-release |

The Marketplace does not accept version suffixes such as
`0.3.0-nightly.20261223`, so the channel is encoded in the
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
(`vscode-nightly-v OF version`) whose notes name the commit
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
to return to stable. Each `vscode-nightly-v OF version`
GitHub prerelease carries the same nightly `.vsix` as a
release asset for manual installation.

## Requirements

Compatibility: extension `0.2.x` stable and `0.3.x`
nightly require FreyaLSP from Freya `0.3.0` or a Freya
nightly build dated 2026-12-22 or later. The server is
external and ships with Freya, not inside the extension,
so the extension and server versions are stated together
in every release note rather than implied. Older servers
may lack current protocol features such as module-tree
linkage diagnostics.

The stable Freya `0.1.1` release predates FreyaLSP and
contains no `freya-lsp` binary, so it cannot serve this
extension on its own. Install a Freya nightly, or a Freya
release that contains `freya-lsp`. To install a nightly
with no settings, extract the nightly archive into
`~/.freya/nightly/` so that
`~/.freya/nightly/bin/freya-lsp` exists
(`freya-lsp.exe` on Windows); the extension finds it
there. The server also ships beside the `freya` binary in
distribution archives, and an install that has `freya`
without a separate `freya-lsp` is launched as `freya lsp`,
which runs the same server in-process.

## How the server binary is found

The extension never launches a binary it has not verified
to exist. A bare name in a setting is searched on the
`PATH`; a path is checked as written. A configured value
(`freya.server.path`, or the active channel path) that
does not exist fails the launch naming the setting: no
other binary is used instead, because silently running a
different server would mask the misconfiguration. Clear
the setting to return to discovery. Discovery itself
only runs for unset values, down this chain, and a total
failure is reported naming every location searched.

1. `freya.server.path`, when set.
2. The channel path: `freya.server.stablePath` on the
   stable channel (empty searches the `PATH` for
   `freya-lsp`), or `freya.server.nightlyPath` on the
   nightly channel.
3. The nightly install: `$FREYA_HOME/nightly/bin/freya-lsp`,
   then `~/.freya/nightly/bin/freya-lsp`. On the nightly
   channel with no `freya.server.nightlyPath`, then
   `freya-lsp-nightly` on the `PATH`.
4. Common install locations: on Windows
   `%LOCALAPPDATA%\Programs\Freya\freya-lsp.exe` and
   `%ProgramFiles%\Freya\freya-lsp.exe`; on macOS
   `/usr/local/bin` and `/opt/homebrew/bin`; on Linux
   `/usr/local/bin`, `/usr/bin`, and `~/.local/bin`; then
   `~/.freya/bin/freya-lsp` on every platform.
5. A `freya` binary beside any `freya-lsp` location
   searched above, launched as `freya lsp`.
6. A `freya` binary on the `PATH`, launched as
   `freya lsp`.

If nothing is found, install a nightly into
`~/.freya/nightly/` as above, install a release that
contains `freya-lsp`, set `freya.server.path` to the
server binary, or add its `bin` directory to the `PATH`,
then run **Freya: Restart Language Server**.

## Selecting the FreyaLSP channel

Run **Freya: Select Language Server Channel** from the
command palette, or set `freya.channel` to `"stable"` or
`"nightly"`. When `freya.channel` is unset, a nightly
(odd-minor) extension build defaults to the nightly
channel and a stable (even-minor) build defaults to the
stable channel; an explicit setting always wins. The
channel is a preference, not a hard boundary: with no
channel path configured, either channel falls back
through the discovery chain above when its preferred
server is missing, so a stable extension still finds a
nightly install and a nightly extension still finds a
released server. A configured channel path that does
not exist is an error instead, with no fallback. The server restarts when
the channel or a `freya.server.*` setting changes.

- `freya.server.path` is the explicit escape hatch: when
  set, it is launched before the channel, and when set
  but missing, no server starts and no other binary is
  used. Point it at a `freya-lsp` binary, or at a `freya`
  binary to launch it as `freya lsp`. Clear it to return
  to channel discovery.
- `freya.server.args` is used exactly as written when you
  set it. When unset, a `freya-lsp` binary is launched
  with `--stdio` and a `freya` binary with `lsp`.

## Settings

- `freya.channel`: `stable` or `nightly`. Unset defaults
  to the extension build's channel: nightly for odd-minor
  builds, stable for even-minor builds.
- `freya.server.path`: explicit server binary, checked
  before the channel. Default empty (discovery). A set
  value that does not exist fails the launch.
- `freya.server.stablePath`: stable server binary, a path
  or a bare name searched on the `PATH`. Default empty
  (`freya-lsp` on the `PATH`, then discovery). A set
  value that does not exist fails the launch.
- `freya.server.nightlyPath`: nightly server binary, a
  path or a bare name searched on the `PATH`. Default
  empty (nightly install convention, then
  `freya-lsp-nightly` on the `PATH`, then discovery). A
  set value that does not exist fails the launch.
- `freya.server.args`: server arguments. Default
  `["--stdio"]` for a `freya-lsp` binary; a discovered
  `freya` binary is launched with `["lsp"]` unless this
  setting is set explicitly.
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
pre-release, each with a `CHECKSUMS.txt` beside it holding
the package digest as one `<sha256>  <name>` line, verified
with `sha256sum -c CHECKSUMS.txt`.
Packaging never modifies the committed `package.json`
version.
