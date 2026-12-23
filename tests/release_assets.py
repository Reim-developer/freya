#!/usr/bin/env python3
"""Static checks for the release and nightly asset wiring.

The distribution workflow builds one installer set per
platform and the nightly workflow publishes every artifact
file into a single rolling prerelease, so asset basenames
must be unique per platform and every installer build must
private use the same tooling contract as its smoke script. These
checks pin that wiring: the Windows MSI is built with the
pinned WixToolset.UI extension its authoring requires and
smoke-tested through the both-scope smoke script (the
package defaults to a per-user install, so a hard-coded
Program Files path is wrong), and the macOS package is
renamed per architecture instead of colliding on one
version-only name.
"""

import sys
from pathlib import Path

ROOT = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else Path.cwd()
RELEASE = ROOT / ".github" / "workflows" / "release.yml"
NIGHTLY = ROOT / ".github" / "workflows" / "nightly.yml"

failures = []


def check(condition, message):
    if condition:
        print(f"ok: {message}")
    else:
        failures.append(message)
        print(f"FAIL: {message}")


def main():
    check(RELEASE.is_file(), ".github/workflows/release.yml exists")
    check(NIGHTLY.is_file(), ".github/workflows/nightly.yml exists")
    if failures:
        return 1

    release = RELEASE.read_text(encoding="utf-8")
    nightly = NIGHTLY.read_text(encoding="utf-8")

    for needle, message in (
            ("WixToolset.UI.wixext/5.0.2",
             "release workflow installs the pinned UI extension"),
            ("-ext WixToolset.UI.wixext",
             "release workflow builds the MSI with the UI extension"),
            ("smoke-msi.ps1",
             "release workflow smoke-tests the MSI through the "
             "both-scope smoke script"),
            ('mv "freya-$version.pkg" "freya-${{ matrix.slug }}.pkg"',
             "macOS package renamed per architecture so nightly "
             "asset names cannot collide"),
            ("-nightly.$(date -u +%Y%m%d)",
             "nightly version stamp carries the build date")):
        check(needle in release, message)

    check("ProgramFiles" not in release,
          "release workflow does not assume a per-machine "
          "Program Files install")

    for needle, message in (
            ("--prerelease",
             "nightly publishes as a prerelease"),
            ("channel: nightly",
             "nightly builds through the release workflow")):
        check(needle in nightly, message)

    if failures:
        print(f"\n{len(failures)} release asset check(s) failed")
        return 1
    print("\nrelease asset checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
