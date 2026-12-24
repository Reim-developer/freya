#!/usr/bin/env python3
"""Hippo native tests and example applications, driven
through the real freya binary: the framework's Freya test
suite, then the hello and https examples installed from
their path dependency, built natively, served, and
answered over real sockets - the https one through a
verified TLS handshake, with plain HTTP to the same port
refused."""

import ast
import os
import re
import shutil
import socket
import ssl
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


def build_example(package, env, name):
    """Installs Hippo by path into examples/<name> in the
    copied package and builds it natively. Returns the
    binary path, or None when a check already failed."""
    example = package / "examples" / name
    result = run(["pkg", "install"], cwd=example, env=env)
    check(f"{name} example installs hippo by path",
          result.returncode == 0
          and not (example / "vendor").exists()
          and "hippo\t0.1.0\tpath:../..\t-"
          in (example / "freya.lock").read_text(encoding="utf-8"),
          f"rc={result.returncode} err={result.stderr!r}")
    result = run(["build", "--backend", "native"], cwd=example,
                 env=native_build_env(env), timeout=300)
    binary = example / "build" / (
        f"{name}.exe" if os.name == "nt" else name)
    check(f"{name} example builds natively",
          result.returncode == 0 and binary.exists(),
          f"rc={result.returncode} err={result.stderr!r}\n"
          + build_log_tails(example))
    return binary if binary.exists() else None


def free_port():
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


def stop(server):
    server.terminate()
    try:
        server.wait(timeout=10)
    except subprocess.TimeoutExpired:
        server.kill()
        server.wait(timeout=10)


def fixture_pem(function):
    """The test-only PEM a fixture function in
    hippo_test.frey returns, so the native https run
    presents exactly the certificate the Freya suite
    verifies against, from the one checked-in copy."""
    source = (HIPPO / "tests" / "hippo_test.frey").read_text(
        encoding="utf-8")
    match = re.search(
        r"private function " + function + r"\(\) -> string:\n"
        r"(.*?)\nend\n", source, re.S)
    chunks = re.findall(r'"(?:[^"\\]|\\.)*"', match.group(1))
    return "".join(ast.literal_eval(chunk) for chunk in chunks)


def https(port, ca_path, request):
    context = ssl.create_default_context(cafile=str(ca_path))
    # The test fixture CA carries no key-usage extension,
    # which strict X.509 verification (the Python 3.13
    # default) rejects before the chain is even checked.
    # Chain and hostname verification stay on; only the
    # strict extension profile is relaxed for the fixture.
    if hasattr(ssl, "VERIFY_X509_STRICT"):
        context.verify_flags &= ~ssl.VERIFY_X509_STRICT
    deadline = time.time() + 15
    while True:
        try:
            with socket.create_connection(
                    ("127.0.0.1", port), timeout=5) as raw:
                with context.wrap_socket(
                        raw, server_hostname="127.0.0.1") as sock:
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
    # The examples depend on Hippo from ../.. by path, so
    # copy the whole package and build in the copy: the
    # lockfile is a build product, not a source, and the
    # path dependency stays in place in the copy.
    package = Path(directory) / "hippo"
    shutil.copytree(
        HIPPO, package,
        ignore=shutil.ignore_patterns(
            "build", "freya.lock"))
    # The hermetic codegen sandbox confines reads to the
    # FREYA_STD directory itself, so it must hold real
    # files: a Bazel runfiles std tree is symlinks out of
    # the sandbox. Copy it beside the package.
    env = dict(ENV)
    env["FREYA_PACKAGES"] = str(Path(directory) / "FreyaPackages")
    if STD.is_dir():
        std_copy = Path(directory) / "std"
        shutil.copytree(STD, std_copy)
        env["FREYA_STD"] = str(std_copy)

    binary = build_example(package, env, "hello")
    if binary is not None:
        port = free_port()
        server = subprocess.Popen(
            [str(binary)], cwd=package / "examples" / "hello",
            env=dict(ENV, PORT=str(port)),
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
            stop(server)

    binary = build_example(package, env, "https")
    if binary is not None:
        # The test-only fixture from hippo_test.frey,
        # written where the example's explicit CERT_PATH
        # and KEY_PATH name it.
        cert_path = Path(directory) / "server.pem"
        key_path = Path(directory) / "server-key.pem"
        ca_path = Path(directory) / "ca.pem"
        cert_path.write_text(fixture_pem("test_server_pem"),
                             encoding="utf-8")
        key_path.write_text(fixture_pem("test_server_key"),
                            encoding="utf-8")
        ca_path.write_text(fixture_pem("test_ca_pem"),
                           encoding="utf-8")
        port = free_port()
        server = subprocess.Popen(
            [str(binary)], cwd=package / "examples" / "https",
            env=dict(ENV, PORT=str(port),
                     CERT_PATH=str(cert_path),
                     KEY_PATH=str(key_path)),
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            text=True, encoding="utf-8", errors="replace")
        try:
            wire = https(port, ca_path,
                         "GET / HTTP/1.1\r\n"
                         "Host: localhost\r\n\r\n")
            check("https example serves text route over "
                  "verified TLS",
                  wire.startswith("HTTP/1.1 200 OK\r\n")
                  and "X-Powered-By: Hippo" in wire
                  and wire.endswith("hello, hippo over tls"),
                  repr(wire))
            wire = https(port, ca_path,
                         "GET /users/42 HTTP/1.1\r\n"
                         "Host: localhost\r\n\r\n")
            check("https example serves json route",
                  wire.endswith('{"id":"42"}'), repr(wire))
            # Plain HTTP to the TLS port: the handshake
            # fails and no HTTP response is ever written.
            refused = b""
            try:
                with socket.create_connection(
                        ("127.0.0.1", port), timeout=5) as sock:
                    sock.sendall(b"GET / HTTP/1.1\r\n"
                                 b"Host: localhost\r\n\r\n")
                    while True:
                        chunk = sock.recv(8192)
                        if not chunk:
                            break
                        refused += chunk
            except OSError:
                pass
            check("https example refuses plain http",
                  not refused.startswith(b"HTTP/1.1")
                  and b"hello, hippo" not in refused,
                  repr(refused))
            wire = https(port, ca_path,
                         "GET / HTTP/1.1\r\n"
                         "Host: localhost\r\n\r\n")
            check("https example keeps serving after plain "
                  "http attempt",
                  wire.endswith("hello, hippo over tls"),
                  repr(wire))
        finally:
            stop(server)

if failures:
    print(f"{len(failures)} hippo check(s) failed: {failures}")
    sys.exit(1)
print("all hippo checks passed")
