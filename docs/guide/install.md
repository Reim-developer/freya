# Installing Freya

Download the archive or installer for your platform from the
release page, or build from source with Bazel:

```text
bazel build --config=release //:dist
```

Installers:

- Linux: `freya_<version>_<arch>.deb` with
  `sudo dpkg -i`, or the `.rpm` with `sudo rpm -i`.
- macOS: `freya-macos-<arch>.pkg`, or the tarball. If Gatekeeper
  asks, right-click the binary and choose Open once.
- Windows: `freya-windows-<arch>.msi`, or the tarball. If
  SmartScreen asks, choose More info, then Run anyway.

Every shape installs `freya-lsp`, the language server, beside
`freya` (the `.exe` forms on Windows), so editors find it on the
same `PATH`; see [FreyaLSP](../advanced/lsp.md).

Every release ships one `CHECKSUMS.txt` with the SHA-256
digest of every artifact, one `<digest>  <name>` line each.
Download it beside the artifact and verify before
installing, either the one file:

```text
grep 'freya-<platform>.tar.gz' CHECKSUMS.txt | sha256sum -c -
```

or every downloaded artifact at once:

```text
sha256sum -c CHECKSUMS.txt
```

The archive layout is `bin/freya`, `bin/freya-lsp`, `share/freya/std/`,
`include/Freya.h`, and `lib/`. The binary finds its standard library
beside itself, so the archive works unpacked anywhere. No environment
variable is needed: `FREYA_STD` exists only to override the search with
a different standard library tree. A non-empty `FREYA_STD` is the only
location searched, so an invalid value fails naming `FREYA_STD`
instead of falling back to the installed library; an empty `FREYA_STD`
is treated as unset. `freya doctor` prints the resolved standard
library root, package store, registry, and `freya-lsp` binary. See [Standard library
resolution](../stdlib/index.md#resolution) for the exact search order.

## Windows installer

On Windows `freya.exe` is a thin launcher and the CLI
lives in `libfreya.dll`, bundled beside the executable
by both the MSI and the tarball, the way Python ships
`python.exe` with its DLL. Keep the files together, with
`freya-lsp.exe` beside them.
The MSI places them in the install folder itself,
with the standard library under `share\freya\std` beside
them; the tarball places them under `bin\` with
`share\freya\std` at the archive root. Either way the
executable finds the library relative to its own location,
from any working directory.

The MSI is a dual-scope installer. The wizard walks through
the license, the installation scope, the destination folder,
and the PATH option before installing, and ends on a finish
page that reports success; failures and cancellations get
their own pages. Nothing closes until you click Finish.

Scope and folder defaults:

- Just for you (the default): no administrator rights needed,
  installed under `%LOCALAPPDATA%\Programs\Freya`.
- All users: administrator rights required, installed under
  `%ProgramFiles%\Freya`.

The destination folder page shows the full path for the
chosen scope; type a different path or use Change to browse.
The options page shows the chosen scope and folder and the
"Add Freya to PATH" checkbox, which is on by default. When
it is on, the install folder is added to your user PATH for
a per-user install, or to the system PATH for an all-users
install, so `freya` runs from a new terminal. Uninstalling
removes the PATH entry again.

Silent installs take the same options as properties:

```text
msiexec /i freya-windows-x86_64.msi /qn
msiexec /i freya-windows-x86_64.msi /qn ALLUSERS=1
msiexec /i freya-windows-x86_64.msi /qn ^
  INSTALLFOLDER=C:\Tools\Freya FREYA_ADDTOPATH=0
```

- No properties: per-user install to the default folder,
  PATH updated.
- `ALLUSERS=1`: all-users install (elevated shell required).
  `ALLUSERS=2 MSIINSTALLPERUSER=1` spells out the per-user
  default explicitly.
- `INSTALLFOLDER=<path>`: install folder, in either scope.
- `FREYA_ADDTOPATH=0`: leave PATH unchanged. The default,
  `FREYA_ADDTOPATH=1`, adds the install folder to PATH.

The MSI does not use Windows Installer rollback, so it
never writes `Config.Msi` rollback files at the root of
the destination drive. Rollback file security fails with
error 1926 on some secondary drives; disabling it lets
the destination folder live on any volume. The trade is
that an interrupted install can leave a partial copy:
run the MSI again to repair it, or uninstall. Passing
`DISABLEROLLBACK=""` to `msiexec` re-enables rollback.

Upgrades replace the installed copy in the same scope, and
installing an older version over a newer one is refused.
Windows Installer tracks the per-user and all-users copies
separately: to switch scope, uninstall the copy in the old
scope first, or both copies stay installed side by side.

## Versioning and stability

Freya follows semantic versioning. Before 1.0, minor releases
may break language and library APIs; patch releases do not.
From 1.0, breaking changes require a major release. The
embedding header `Freya.h`, the package manifest and lockfile
formats, and the error codes are part of the stable surface
from the release that introduces them.

---

Previous: [Packages](packages.md) |
Next: [FFI and embedding](ffi-and-embedding.md)
