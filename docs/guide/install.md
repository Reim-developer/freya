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

Every package installs `freya-lsp` beside `freya`; see
[FreyaLSP](../advanced/lsp.md).

Each release includes `CHECKSUMS.txt`, with one SHA-256 digest
per artifact. Verify a downloaded artifact before installing:

```text
grep 'freya-<platform>.tar.gz' CHECKSUMS.txt | sha256sum -c -
```

Verify every downloaded artifact:

```text
sha256sum -c CHECKSUMS.txt
```

The archive layout is `bin/freya`, `bin/freya-lsp`,
`share/freya/std/`, `include/Freya.h`, and `lib/`. The binary
locates its standard library relative to its own location.
`FREYA_STD` overrides that search; see [Standard library
resolution](../stdlib/index.md#resolution) for the search order
and `freya doctor` output.

## Windows installer

Keep `freya.exe`, `libfreya.dll`, and `freya-lsp.exe` in the
same directory. The MSI places them in the install folder,
with the standard library under `share\freya\std`; the
tarball places them under `bin\`, with `share\freya\std` at
the archive root.

Scope and folder defaults:

- Just for you (the default): no administrator rights needed,
  installed under `%LOCALAPPDATA%\Programs\Freya`.
- All users: administrator rights required, installed under
  `%ProgramFiles%\Freya`.

"Add Freya to PATH" is on by default. It adds the install
folder to the user PATH for a per-user install or the system
PATH for an all-users install. Uninstalling removes the entry.

Silent install properties:

```text
msiexec /i freya-windows-x86_64.msi /qn
msiexec /i freya-windows-x86_64.msi /qn ALLUSERS=1
msiexec /i freya-windows-x86_64.msi /qn ^
  INSTALLFOLDER=C:\Tools\Freya FREYA_ADDTOPATH=0
```

- No properties: per-user install to the default folder,
  PATH updated.
- `ALLUSERS=1`: all-users install (elevated shell required).
  `ALLUSERS=2 MSIINSTALLPERUSER=1` selects per-user scope.
- `INSTALLFOLDER=<path>`: install folder, in either scope.
- `FREYA_ADDTOPATH=0`: leave PATH unchanged. The default,
  `FREYA_ADDTOPATH=1`, adds the install folder to PATH.

The MSI disables Windows Installer rollback. An interrupted
install can therefore leave a partial copy; run the MSI again
to repair it, or uninstall. Passing `DISABLEROLLBACK=""` to
`msiexec` re-enables rollback.

Upgrades replace the installed copy in the same scope, and
installing an older version over a newer one is refused.
Windows Installer tracks the per-user and all-users copies
separately: to switch scope, uninstall the copy in the old
scope first, or both copies stay installed side by side.

## Versioning and stability

Freya follows semantic versioning. Before 1.0, minor releases
may break language and library APIs; patch releases do not.
From 1.0, breaking changes require a major release.

---

Previous: [Build system](build-system.md) |
Next: [Lexical structure](../reference/lexical.md)
