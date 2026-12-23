#!/usr/bin/env python3
"""Hippo native tests and example application, driven
through the real freya binary: the framework's Freya test
suite, then the hello example installed from its path
dependency, built natively, served, and answered over a
real socket."""

import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

FREYA = str(Path(sys.argv[1]).resolve())
HIPPO = Path(sys.argv[2]).resolve()
# The native build's hermetic codegen action discovers the
# standard library through FREYA_STD when the compiler is
# a Bazel runfiles binary rather than an installed layout
# with share/freya/std beside it; name it explicitly.
STD = HIPPO.parent.parent / "std"
ENV = dict(os.environ)
if STD.is_dir():
    ENV["FREYA_STD"] = str(STD)
failures = []


def check(name, condition, detail=""):
    print(f"{'ok' if condition else 'FAIL'}: {name}"
          + (f" -- {detail}" if detail and not condition else ""))
    if not condition:
        failures.append(name)


def native_build_env(env):
    """The environment the native executor inherits.

    On Windows the MSVC toolchain programs need the vcvars
    environment (INCLUDE, LIB, PATH), which a Bazel test
    process does not carry; capture it once from the
    installed Visual Studio, as the e2e suite does.
    Elsewhere the ambient environment is the toolchain
    environment.
    """
    env = dict(env)
    if os.name != "nt":
        return env
    import json as json_module
    import platform as platform_module
    if shutil.which("cl", path=env.get("PATH")):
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


def build_log_tails(hello):
    """The tail of each native build action log, so a CI
    failure shows the compiler's own words instead of a
    path inside a deleted temporary directory."""
    tails = []
    logs = hello / "build" / "logs"
    if logs.is_dir():
        for log in sorted(logs.glob("*.log")):
            text = log.read_text(encoding="utf-8",
                                 errors="replace").strip()
            if text:
                tails.append(f"--- {log.name} ---\n"
                             + text[-2000:])
    return "\n".join(tails)


def run(args, cwd=None, env=ENV, timeout=120):
    return subprocess.run(
        [FREYA, *args], cwd=cwd, env=env, capture_output=True,
        text=True, encoding="utf-8", errors="replace",
        timeout=timeout)


def http(port, request):
    deadline = time.time() + 15
    while True:
        try:
            with socket.create_connection(
                    ("127.0.0.1", port), timeout=5) as sock:
                sock.sendall(request.encode("utf-8"))
                chunks = []
                while True:
                    chunk = sock.recv(8192)
                    if not chunk:
                        break
                    chunks.append(chunk)
                return b"".join(chunks).decode(
                    "utf-8", errors="replace")
        except OSError:
            if time.time() >= deadline:
                raise
            time.sleep(0.1)


result = run(["test", str(HIPPO / "tests" / "hippo_test.frey")])
print(result.stdout, end="")
check("hippo native test suite", result.returncode == 0,
      f"rc={result.returncode} err={result.stderr!r}")

with tempfile.TemporaryDirectory() as directory:
    # The example installs Hippo from ../.. by path, so
    # copy the whole package and build in the copy: the
    # vendored tree and lockfile are build products, not
    # sources.
    package = Path(directory) / "hippo"
    shutil.copytree(
        HIPPO, package,
        ignore=shutil.ignore_patterns(
            "vendor", "build", "freya.lock", ".freya-git"))
    hello = package / "examples" / "hello"
    # The hermetic codegen sandbox confines reads to the
    # FREYA_STD directory itself, so it must hold real
    # files: a Bazel runfiles std tree is symlinks out of
    # the sandbox. Copy it beside the package.
    env = dict(ENV)
    if STD.is_dir():
        std_copy = Path(directory) / "std"
        shutil.copytree(STD, std_copy)
        env["FREYA_STD"] = str(std_copy)
    result = run(["pkg", "install"], cwd=hello, env=env)
    check("hello example installs hippo by path",
          result.returncode == 0
          and (hello / "vendor" / "hippo" / "mod.frey").exists()
          and "hippo\t0.1.0\tpath:../.."
          in (hello / "freya.lock").read_text(encoding="utf-8"),
          f"rc={result.returncode} err={result.stderr!r}")
    result = run(["build", "--backend", "native"], cwd=hello,
                 env=native_build_env(env), timeout=300)
    binary = hello / "build" / (
        "hello.exe" if os.name == "nt" else "hello")
    check("hello example builds natively",
          result.returncode == 0 and binary.exists(),
          f"rc={result.returncode} err={result.stderr!r}\n"
          + build_log_tails(hello))
    if binary.exists():
        with socket.socket() as probe:
            probe.bind(("127.0.0.1", 0))
            port = probe.getsockname()[1]
        env = dict(ENV, PORT=str(port))
        server = subprocess.Popen(
            [str(binary)], cwd=hello, env=env,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            text=True, encoding="utf-8", errors="replace")
        try:
            wire = http(port, "GET / HTTP/1.1\r\n"
                              "Host: localhost\r\n\r\n")
            check("hello example serves text route",
                  wire.startswith("HTTP/1.1 200 OK\r\n")
                  and "X-Powered-By: Hippo" in wire
                  and wire.endswith("hello, hippo"),
                  repr(wire))
            wire = http(port, "GET /users/42?name=big+hippo "
                              "HTTP/1.1\r\nHost: localhost\r\n\r\n")
            check("hello example serves json route",
                  wire.endswith(
                      '{"id":"42","name":"big hippo"}'),
                  repr(wire))
            body = '{"hi":true}'
            wire = http(
                port,
                "POST /echo HTTP/1.1\r\nHost: localhost\r\n"
                "Content-Type: application/json\r\n"
                f"Content-Length: {len(body)}\r\n\r\n{body}")
            check("hello example echoes posted json",
                  wire.startswith("HTTP/1.1 201 Created\r\n")
                  and wire.endswith(body),
                  repr(wire))
        finally:
            server.terminate()
            try:
                server.wait(timeout=10)
            except subprocess.TimeoutExpired:
                server.kill()
                server.wait(timeout=10)

if failures:
    print(f"{len(failures)} hippo check(s) failed: {failures}")
    sys.exit(1)
print("all hippo checks passed")
