#!/usr/bin/env python3
"""Thin host launcher for the Freya end-to-end shards.

Usage: launcher.py <shard> <freya-binary> <examples-directory>

The shards under tests/e2e/ are Freya programs that drive the
shipped binary through std/process Command. This launcher
owns only what must stay host-side: peak-RSS flatness
(wait4/ru_maxrss, which no Freya API exposes), invalid-UTF-8
byte checks, the Windows vcvars environment capture the
native executor inherits, and spawning one shard in a fresh
work directory. RSS and invalid-UTF-8 checks run with the
language shard, where their scenarios live.
"""

import os
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

SHARDS = ("examples", "language", "cli", "build", "build_system")
TIMEOUT_SECONDS = 30

failures = []
checks = 0


def check(name, condition, detail=""):
    global checks
    checks += 1
    if not condition:
        failures.append(f"{name}: {detail}")


def native_build_env():
    """The environment the native executor inherits.

    On Windows the MSVC toolchain programs need the vcvars
    environment (INCLUDE, LIB, PATH); capture it once from
    the installed Visual Studio, as the C++ differential
    suite does. Elsewhere the ambient environment is the
    toolchain environment.
    """
    env = dict(os.environ)
    if os.name != "nt":
        return env
    import json as json_module
    import platform as platform_module
    import shutil as shutil_module
    if shutil_module.which("cl", path=env.get("PATH")):
        return env
    roots = [env.get("ProgramFiles(x86)", ""),
             env.get("ProgramFiles", ""),
             r"C:\Program Files (x86)", r"C:\Program Files"]
    vswhere = next(
        (Path(root) / "Microsoft Visual Studio" / "Installer" /
         "vswhere.exe" for root in roots if root and
         (Path(root) / "Microsoft Visual Studio" / "Installer" /
          "vswhere.exe").exists()),
        None)
    if vswhere is None:
        return env
    result = subprocess.run(
        [str(vswhere), "-all", "-products", "*", "-requires",
         "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
         "-format", "json"],
        capture_output=True, text=True, timeout=60)
    try:
        installations = json_module.loads(result.stdout)
    except ValueError:
        return env
    if not installations:
        return env
    install = installations[0].get("installationPath", "")
    vcvars = Path(install) / "VC" / "Auxiliary" / "Build" / \
        "vcvarsall.bat"
    if not vcvars.exists():
        return env
    arch = "arm64" if platform_module.machine().lower() in (
        "arm64", "aarch64") else "x64"
    captured = subprocess.run(
        ["cmd", "/c", str(vcvars), arch, "&&", "set"],
        capture_output=True, text=True, timeout=120)
    for line in captured.stdout.splitlines():
        key, separator, value = line.partition("=")
        if separator and key:
            env[key] = value
    return env


def run_with_peak_rss_kib(freya, path):
    """Run a program file; return (exit code, stdout, peak RSS KiB).

    ru_maxrss is KiB on Linux but bytes on macOS, so convert
    to KiB for a platform-independent flatness criterion.
    Windows has no fork/wait4, so no peak-RSS measurement
    there: RSS is 0 and the caller skips the flatness
    assertion, while output and exit code are still checked.
    """
    if not hasattr(os, "fork"):
        done = subprocess.run([freya, "run", path],
                              capture_output=True, text=True,
                              encoding="utf-8", errors="replace",
                              timeout=TIMEOUT_SECONDS)
        return done.returncode, done.stdout, 0
    pid = os.fork()
    if pid == 0:
        out = os.open(path + ".out", os.O_WRONLY | os.O_CREAT
                      | os.O_TRUNC)
        os.dup2(out, 1)
        os.execv(freya, [freya, "run", path])
    deadline = time.monotonic() + TIMEOUT_SECONDS
    while True:
        done_pid, status, usage = os.wait4(pid, os.WNOHANG)
        if done_pid == pid:
            break
        if time.monotonic() >= deadline:
            os.kill(pid, signal.SIGKILL)
            _, status, usage = os.wait4(pid, 0)
            output = Path(path + ".out").read_text(
                encoding="utf-8")
            return 124, output + (
                f"timed out after {TIMEOUT_SECONDS} seconds\n"), 0
        time.sleep(0.01)
    output = Path(path + ".out").read_text(encoding="utf-8")
    rss_kib = usage.ru_maxrss // 1024 if sys.platform == "darwin" \
        else usage.ru_maxrss
    return os.waitstatus_to_exitcode(status), output, rss_kib


def freya_string_literal(value):
    pieces = ['"']
    for char in value:
        if char == '"':
            pieces.append('\\"')
        elif char == "\\":
            pieces.append("\\\\")
        elif char == "\n":
            pieces.append("\\n")
        elif char == "\t":
            pieces.append("\\t")
        elif char == "\r":
            pieces.append("\\r")
        elif ord(char) < 0x20:
            pieces.append("\\u{%x}" % ord(char))
        else:
            pieces.append(char)
    pieces.append('"')
    return "".join(pieces)


def host_side_checks(freya, work):
    """RSS flatness and invalid-UTF-8 checks, host-side.

    Cycle churn stays bounded and peak RSS is flat between
    100k and 1M iterations, for plain and generic-container
    cycles. AddressSanitizer quarantine inflates RSS in
    proportion to allocation volume, so the flatness
    assertion only applies to normal builds.
    """
    is_asan = b"__asan_init" in Path(freya).read_bytes()

    def churn(label, source_template):
        results = []
        for iterations in (100000, 1000000):
            path = str(work / f"{label}-{iterations}.frey")
            Path(path).write_text(
                source_template % iterations, encoding="utf-8")
            results.append(run_with_peak_rss_kib(freya, path))
        (rc_small, out_small, rss_small), \
            (rc_large, out_large, rss_large) = results
        check(f"{label} 100k",
              rc_small == 0 and out_small == "4999950000\n",
              f"rc={rc_small} out={out_small!r}")
        check(f"{label} 1M",
              rc_large == 0 and out_large == "499999500000\n",
              f"rc={rc_large} out={out_large!r}")
        if not is_asan and hasattr(os, "fork"):
            check(f"{label} RSS flat",
                  rss_large <= rss_small + 4096,
                  f"rss 100k={rss_small} KiB 1M={rss_large} KiB")
        print(f"{label} peak RSS: 100k={rss_small} KiB "
              f"1M={rss_large} KiB")

    churn("cycle churn",
          "private struct Node:\n"
          "\tpublic items: Node[]\n"
          "\tpublic value: int\n"
          "end\n"
          "private function main() -> void:\n"
          "\tmutable var total: int = 0\n"
          "\tfor i: int in 0..%d:\n"
          "\t\tmutable var nodes: Node[] = "
          "[Node { items: [], value: i }]\n"
          "\t\tnodes[0].items = nodes\n"
          "\t\ttotal = total + nodes[0].items[0].value\n"
          "\tend\n"
          "\tprint(total)\n"
          "end\n")
    churn("generic cycle churn",
          "private struct Box<T>:\n\tpublic value: T\nend\n"
          "private struct Node:\n\tpublic items: Box<Node>[]\n\tpublic value: int\nend\n"
          "private function main() -> void:\n"
          "\tmutable var total: int = 0\n"
          "\tfor i: int in 0..%d:\n"
          "\t\tmutable var nodes: Node[] = "
          "[Node { items: [], value: i }]\n"
          "\t\tnodes[0].items = [Box<Node> { value: nodes[0] }]\n"
          "\t\ttotal = total + nodes[0].items[0].value.value\n"
          "\tend\n"
          "\tprint(total)\nend\n")

    # Invalid UTF-8 file content is an Err, never lossy.
    bad_data = work / "bad.bin"
    bad_data.write_bytes(b"hello \xff\xfe")
    program = work / "read-invalid.frey"
    program.write_text(
        "import \"std/fs\" as fs\n"
        "private function main() -> void:\n"
        f"\tprint(fs::read({freya_string_literal(str(bad_data))})"
        ".is_err())\n"
        "end\n", encoding="utf-8")
    result = subprocess.run([freya, "run", str(program)],
                            capture_output=True, text=True,
                            encoding="utf-8", errors="replace",
                            timeout=TIMEOUT_SECONDS)
    check("fs::read invalid utf-8",
          result.returncode == 0 and result.stdout == "true\n",
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")

    # Hostile source through the real binary.
    hostile = work / "hostile.frey"
    hostile.write_bytes(
        b"private function main() -> void:\n\tprint(1)\nend\n\x00\xff")
    result = subprocess.run([freya, "run", str(hostile)],
                            capture_output=True, text=True,
                            encoding="utf-8", errors="replace",
                            timeout=TIMEOUT_SECONDS)
    check("hostile bytes",
          result.returncode == 1 and result.stdout == "",
          f"rc={result.returncode} out={result.stdout!r}")


# Host-side check total for the language shard: cycle churn
# and generic cycle churn (100k, 1M, and RSS flatness where
# measurable), fs::read invalid utf-8, and hostile bytes.
HOST_CHECKS = 8


def main():
    shard = sys.argv[1]
    if shard not in SHARDS:
        print(f"launcher: unknown shard {shard!r}", file=sys.stderr)
        return 2
    # Resolve both arguments up front: several checks run the
    # binary from a foreign working directory, where a
    # relative binary or examples path (as Bazel runfiles
    # arguments are) would break.
    freya = str(Path(sys.argv[2]).resolve())
    examples = str(Path(sys.argv[3]).resolve())
    # The shard program is a sibling in the runfiles tree;
    # do not resolve the launcher symlink out of it.
    shard_file = Path(__file__).absolute().parent / \
        f"{shard}_test.frey"
    env = native_build_env()
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        env["FREYA_E2E_BINARY"] = freya
        env["FREYA_E2E_EXAMPLES"] = examples
        env["FREYA_E2E_WORK"] = str(work)
        env["FREYA_E2E_PYTHON"] = sys.executable
        if os.environ.get("FREYA_VERSION"):
            env["FREYA_VERSION"] = os.environ["FREYA_VERSION"]
        result = subprocess.run(
            [freya, "run", str(shard_file)],
            capture_output=True, text=True, encoding="utf-8",
            errors="replace", timeout=1800, env=env, cwd=work)
        sys.stdout.write(result.stdout)
        sys.stderr.write(result.stderr)
        status = result.returncode
        if shard == "language":
            host_side_checks(freya, work)
            # RSS flatness is unmeasurable without fork or
            # under ASan quarantine; the other host checks
            # always run, so the pin drops by exactly two.
            expected = HOST_CHECKS if hasattr(os, "fork") \
                and b"__asan_init" not in \
                Path(freya).read_bytes() else HOST_CHECKS - 2
            if checks != expected:
                print(f"e2e host: check count {checks} does not "
                      f"match the pinned total {expected}")
                status = 1
            if failures:
                print(f"e2e host: {checks - len(failures)}/"
                      f"{checks} passed")
                for failure in failures:
                    print("FAIL", failure)
                status = 1
            else:
                print(f"e2e host: {checks}/{checks} passed")
    return status


if __name__ == "__main__":
    sys.exit(main())
