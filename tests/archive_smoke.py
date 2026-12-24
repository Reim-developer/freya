#!/usr/bin/env python3
"""Installed-artifact smoke test.

Extracts the distribution archive and runs the installed
binary the way a user does, in both shipped layouts:

- archive layout: bin/freya beside share/freya/std
- MSI layout: freya(.exe) at the install root, std under
  share/freya/std (the Windows installer shape, reproduced
  here so every platform's CI covers it)

Each layout runs with FREYA_STD unset and with FREYA_STD
empty: std discovery must come from the installed layout,
never from the environment or the working directory. The
checks are a program importing std modules and a scaffolded
project built with `freya build`, whose build.frey imports
std/build. This is the class of failure unit tests cannot
see: the loader was correct for every layout except the
one the installer produces.
"""

import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path

STD_PROGRAM = (
    'import std::strings from std as strings\n'
    'import std::random from std as random\n'
    "\n"
    "private function main() -> void:\n"
    "\trandom::seed(7)\n"
    '\tprint(strings::capitalize("freya"))\n'
    "\tprint(random::int(1, 1))\n"
    "end\n"
)


def run(argv, cwd, env):
    result = subprocess.run(
        argv,
        cwd=cwd,
        env=env,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=180,
    )
    return result


def check(label, condition, detail=""):
    if not condition:
        print(f"FAIL: {label}: {detail}")
        return False
    print(f"ok: {label}")
    return True


def smoke_layout(label, exe, work):
    ok = True
    for freya_std in (None, ""):
        env = dict(os.environ)
        if freya_std is None:
            env.pop("FREYA_STD", None)
            env_label = "FREYA_STD unset"
        else:
            env["FREYA_STD"] = freya_std
            env_label = "FREYA_STD empty"
        project = work / f"{label}-{env_label.split()[-1]}"
        project.mkdir(parents=True)
        (project / "main.frey").write_text(
            STD_PROGRAM, encoding="utf-8"
        )
        result = run([str(exe), "run", "main.frey"], project, env)
        ok &= check(
            f"{label} std import ({env_label})",
            result.returncode == 0
            and result.stdout == "Freya\n1\n",
            f"rc={result.returncode} out={result.stdout!r} "
            f"err={result.stderr!r}",
        )
        result = run([str(exe), "new", "app"], project, env)
        ok &= check(
            f"{label} freya new ({env_label})",
            result.returncode == 0,
            f"rc={result.returncode} err={result.stderr!r}",
        )
        if result.returncode == 0:
            result = run(
                [str(exe), "build"],
                project / "app",
                env,
            )
            ok &= check(
                f"{label} freya build ({env_label})",
                result.returncode == 0,
                f"rc={result.returncode} out={result.stdout!r} "
                f"err={result.stderr!r}",
            )
    return ok


def main():
    archive = Path(sys.argv[1]).resolve()
    exe_name = "freya.exe" if os.name == "nt" else "freya"
    ok = True
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        with tarfile.open(archive, "r:gz") as tar:
            tar.extractall(work, filter="data")
        roots = [p for p in work.iterdir() if p.is_dir()]
        if len(roots) != 1:
            print(f"FAIL: archive roots {roots}")
            return 1
        root = roots[0]
        archive_exe = root / "bin" / exe_name
        ok &= check(
            "archive layout shape",
            archive_exe.exists()
            and (root / "share" / "freya" / "std").is_dir(),
            f"root={root}",
        )
        if archive_exe.exists():
            archive_exe.chmod(0o755)
            ok &= smoke_layout("archive", archive_exe, work)
        # MSI layout: executable at the install root, std
        # under share/freya/std, DLL beside the executable.
        msi_root = work / "msi-layout"
        msi_root.mkdir()
        msi_exe = msi_root / exe_name
        shutil.copy2(archive_exe, msi_exe)
        msi_exe.chmod(0o755)
        dll = root / "bin" / "libfreya.dll"
        if dll.exists():
            shutil.copy2(dll, msi_root / "libfreya.dll")
        shutil.copytree(
            root / "share", msi_root / "share"
        )
        ok &= smoke_layout("msi", msi_exe, work)
    print("archive smoke: ok" if ok else "archive smoke: FAILED")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
