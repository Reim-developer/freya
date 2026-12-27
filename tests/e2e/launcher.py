#!/usr/bin/env python3
"""Thin host launcher for the Freya end-to-end shards.

Usage: launcher.py <shard> <freya-binary> <subject-path>
       [program-args...]

The shards under tests/e2e/ are Hippo suites (Freya
programs on libs/hippo) that drive the shipped binary
through std/process Command. The subject path is the
examples directory for the end-to-end shards and the
suite's own input (a diagnostics directory, the
repository root, the distribution archive, the Hippo
package) for the migrated suites; extra program
arguments reach the shard through args(), exactly as
the Python suites they replaced received them, and
FREYA_E2E_ROOT names the directory those relative
arguments resolve against. This launcher owns only what
must stay host-side: peak-RSS flatness
(wait4/ru_maxrss, which no Freya API exposes), invalid-UTF-8
byte checks, and spawning one shard in a fresh work
directory. Host checks run with the language shard.
"""

import os
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

SHARDS = ("examples", "language", "cli", "build",
          "build_system",
          "docs", "diagnostics_golden", "std_native",
          "fuzz_replay", "release_assets", "archive_smoke",
          "hippo_native", "coverage_gate")
TIMEOUT_SECONDS = 30
failures = []
checks = 0


def check(name, condition, detail=""):
    global checks
    checks += 1
    if not condition:
        failures.append(f"{name}: {detail}")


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
          "PRIVATE STRUCTURE Node:\n"
          "\tPUBLIC FIELD items: ARRAY OF Node\n"
          "\tPUBLIC FIELD value: integer\n"
          "END STRUCTURE Node\n"
          "PRIVATE FUNCTION main() RETURNS void:\n"
          "\tMUTABLE VARIABLE total: integer = 0\n"
          "\tFOR i: integer IN 0..%d:\n"
          "\t\tMUTABLE VARIABLE nodes: ARRAY OF Node = "
          "ARRAY NEW Node(items: ARRAY END, value: i) END\n"
          "\t\tBIND nodes TO nodes AT (0).items\n"
          "\t\tBIND total + nodes AT (0).items AT (0).value TO total\n"
          "\tEND\n"
          "\tprint(total)\n"
          "END FUNCTION main\n")
    churn("generic cycle churn",
          "IMPORT std::typing FROM std AS typing\nPRIVATE GENERIC STRUCTURE Box WHERE T: typing::AnyType:\n\tPUBLIC FIELD value: T\nEND STRUCTURE Box\n"
          "PRIVATE STRUCTURE Node:\n\tPUBLIC FIELD items: ARRAY OF (Box OF Node)\n\tPUBLIC FIELD value: integer\nEND STRUCTURE Node\n"
          "PRIVATE FUNCTION main() RETURNS void:\n"
          "\tMUTABLE VARIABLE total: integer = 0\n"
          "\tFOR i: integer IN 0..%d:\n"
          "\t\tMUTABLE VARIABLE nodes: ARRAY OF Node = "
          "ARRAY NEW Node(items: ARRAY END, value: i) END\n"
          "\t\tBIND ARRAY NEW Box OF Node(value: nodes AT 0) END TO nodes AT (0).items\n"
          "\t\tBIND total + nodes AT (0).items AT (0).value.value TO total\n"
          "\tEND\n"
          "\tprint(total)\nEND FUNCTION main\n")

    # Invalid UTF-8 file content is a Failure, never lossy.
    bad_data = work / "bad.bin"
    bad_data.write_bytes(b"hello \xff\xfe")
    program = work / "read-invalid.frey"
    program.write_text(
        "IMPORT std::fs FROM std AS fs\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        f"\tprint(fs::read({freya_string_literal(str(bad_data))})"
        ".is_failure())\n"
        "END FUNCTION main\n", encoding="utf-8")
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
        b"PRIVATE FUNCTION main() RETURNS void:\n\tprint(1)\nEND\n\x00\xff")
    result = subprocess.run([freya, "run", str(hostile)],
                            capture_output=True, text=True,
                            encoding="utf-8", errors="replace",
                            timeout=TIMEOUT_SECONDS)
    check("hostile bytes",
          result.returncode == 1 and result.stdout == "",
          f"rc={result.returncode} out={result.stdout!r}")


# Host-side check totals, pinned per shard. Language: cycle
# churn and generic cycle churn (100k, 1M, and RSS flatness
# where measurable), fs::read invalid utf-8, and hostile
# bytes.
HOST_CHECKS = {"language": 8}


def main():
    shard = sys.argv[1]
    if shard not in SHARDS:
        print(f"launcher: unknown shard {shard!r}", file=sys.stderr)
        return 2
    # Resolve both arguments up front: several checks run the
    # binary from a foreign working directory, where a
    # relative binary or subject path (as Bazel runfiles
    # arguments are) would break. The launch directory is
    # the root the forwarded program arguments resolve
    # against, for the same reason.
    freya = str(Path(sys.argv[2]).resolve())
    subject = str(Path(sys.argv[3]).resolve())
    root = str(Path.cwd().resolve())
    # The shard program is a sibling in the runfiles tree;
    # do not resolve the launcher symlink out of it.
    shard_file = Path(__file__).absolute().parent / \
        f"{shard}_test.frey"
    env = dict(os.environ)
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        env["FREYA_E2E_BINARY"] = freya
        env["FREYA_E2E_SUBJECT"] = subject
        env["FREYA_E2E_WORK"] = str(work)
        env["FREYA_E2E_ROOT"] = root
        env["FREYA_E2E_PYTHON"] = sys.executable
        # Package installs in the shards land in an isolated
        # FreyaPackages store inside the work directory.
        env["FREYA_PACKAGES"] = str(work / "FreyaPackages")
        if os.environ.get("FREYA_VERSION"):
            env["FREYA_VERSION"] = os.environ["FREYA_VERSION"]
        # Forwarded arguments follow the shard file directly:
        # `freya run <file> a b` puts a and b in args(), and
        # a "--" separator would land in args() itself.
        command = [freya, "run", str(shard_file), *sys.argv[4:]]
        result = subprocess.run(
            command,
            capture_output=True, text=True, encoding="utf-8",
            errors="replace", timeout=1800, env=env, cwd=work)
        sys.stdout.write(result.stdout)
        sys.stderr.write(result.stderr)
        status = result.returncode
        if shard in HOST_CHECKS:
            if shard == "language":
                host_side_checks(freya, work)
                # RSS flatness is unmeasurable without fork
                # or under ASan quarantine; the other host
                # checks always run, so the pin drops by
                # exactly two.
                expected = HOST_CHECKS[shard] \
                    if hasattr(os, "fork") \
                    and b"__asan_init" not in \
                    Path(freya).read_bytes() \
                    else HOST_CHECKS[shard] - 2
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
