# Installing Freya

Download the archive or installer for your platform from the
release page, or build from source with Bazel:

```text
bazel build --config=release //:dist
```

Installers:

- Linux: `freya_<version>_<arch>.deb` with
  `sudo dpkg -i`, or the `.rpm` with `sudo rpm -i`.
- macOS: `freya-<version>.pkg`, or the tarball. If Gatekeeper
  asks, right-click the binary and choose Open once.
- Windows: `freya-windows-<arch>.msi`, or the tarball. If
  SmartScreen asks, choose More info, then Run anyway.
- Homebrew: `brew install freya` from the project tap.
- winget: `winget install Scheherazade.Freya`.

Every release artifact ships with a SHA-256 checksum file;
verify it before installing:

```text
sha256sum -c freya-<platform>.tar.gz.sha256
```

The archive layout is `bin/freya`, `share/freya/std/`,
`include/Freya.h`, and `lib/`. The binary finds its standard
library beside itself, so the archive works unpacked anywhere.

## Versioning and stability

Freya follows semantic versioning. Before 1.0, minor releases
may break language and library APIs; patch releases do not.
From 1.0, breaking changes require a major release. The
embedding header `Freya.h`, the package manifest and lockfile
formats, and the error codes are part of the stable surface
from the release that introduces them.

---

Previous: [Packages](packages.md) |
Next: [Macros](macros.md)
