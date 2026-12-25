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
byte checks, daemon output streaming (incremental pipe
reads Command does not expose), remote-worker checks that
impersonate a hostile worker over a raw socket, the
Windows vcvars environment capture the native executor
inherits, and spawning one shard in a fresh work
directory. Host checks run with the shard whose scenarios
they belong to: language (RSS, invalid UTF-8) and
build_daemon (daemon streaming, remote workers).
"""

import os
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

SHARDS = ("examples", "language", "cli", "build",
          "build_system", "build_cache", "build_daemon",
          "docs", "diagnostics_golden", "std_native",
          "fuzz_replay", "release_assets", "archive_smoke",
          "hippo_native", "coverage_gate")
TIMEOUT_SECONDS = 30
# Liveness bound for a host check waiting on another
# process to produce its first observable output: a cold
# sanitizer-instrumented binary starting, answering, and
# dispatching work under CI load. This is not a latency
# assertion. The daemon streaming witness below does not
# depend on its size (the gated action outlives it, so a
# line seen inside the bound still proves streaming), and
# the daemon's own readiness wait already allows 10
# seconds for one step of the path this covers, while the
# per-build graph and executor work before the first
# streamed line is itself seconds under a sanitizer debug
# build. The bound therefore sits well above that
# measured latency and well inside the shard timeout. A
# larger bound can only delay reporting a genuine hang.
COLD_START_DEADLINE_SECONDS = 120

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
        "import std::fs from std as fs\n"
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


def run_long(freya, args, cwd, env):
    """Run the binary on a real native build (long bound)."""
    return subprocess.run(
        [freya, *args], cwd=cwd, env=env, capture_output=True,
        text=True, encoding="utf-8", errors="replace",
        timeout=600)


def daemon_stream_checks(freya, work, env):
    """Live-streamed daemon output, host-side.

    The executor prints the action line before the action
    runs, and the action cannot finish until the test
    releases its gate file, so the line reaching the client
    while the client process is still running and the gate
    is still shut proves output streams during the build
    instead of arriving at completion. Reading a child's
    stdout incrementally while it runs is exactly what
    std/process Command does not expose (output() collects
    at exit), so this stays in the launcher. The gated
    action then fails: its captured log and the failure
    diagnostic reach stderr and the exit status is the
    build's. A fixed action rebuilds through the same
    daemon.

    A warm-up build runs first, under the long native-build
    bound, so the daemon cold start and readiness wait are
    paid outside the timed window. What remains inside it
    is still not small: the executor prints its first
    action line only after the daemon has analyzed or
    revalidated the graph and planned the build, and under
    a sanitizer debug build that per-build work alone puts
    the first line seconds out, so a short deadline
    anchored at client spawn intermittently expired before
    any line could exist, with the build still running.
    The gated build therefore waits on the cold-start
    liveness bound, and the gate outlives that bound by
    construction, so a line observed inside it cannot have
    been buffered until build completion: completion
    requires the gate to exit, and the gate cannot exit
    before its release file appears or its lifetime ends,
    both after the observation. Output buffered to the end
    therefore still fails this check; it just fails at the
    bound instead of hanging.
    """
    import queue as queue_module
    import threading as threading_module
    stream_proj = work / "daemon-stream-project"
    (stream_proj / "tools").mkdir(parents=True)
    (stream_proj / "tools" / "gate.py").write_text(
        "import sys\n"
        "open(sys.argv[1], 'w').write('warm\\n')\n",
        encoding="utf-8")
    stream_python = freya_string_literal(
        sys.executable if os.name == "nt" else "python3")
    (stream_proj / "build.frey").write_text(
        'import std::build from std as build\n'
        "public function targets(b: build::Builder) -> "
        "build::Graph:\n"
        "\tb.set_backend(build::Backend::Native)\n"
        "\tb.set_daemon(true)\n"
        "\tvar gate: build::Target = b.custom_action("
        f"\"gate\", argv: [{stream_python}, "
        '"tools/gate.py", "@output0@"], '
        'inputs: ["tools/gate.py"], '
        'outputs: ["generated/out.txt"])\n'
        "\treturn b.graph([gate])\nend\n",
        encoding="utf-8")
    # Warm-up: start the daemon and populate its graph
    # cache with a succeeding action, so the timed gated
    # build below measures streaming, not cold startup.
    # The gated and fixed actions differ in content from
    # this one and from each other, so each rebuild
    # re-executes instead of reading as fresh.
    result = run_long(freya, ["build", "--no-hermetic"],
                      cwd=stream_proj, env=env)
    check("daemon streamed project warm-up build succeeds",
          result.returncode == 0
          and "1 executed" in result.stdout,
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
    # The gate lifetime exceeds the first-line bound by a
    # margin, and the gate starts after the client spawns,
    # so the gate is still shut at every moment the bound
    # can observe the streamed line.
    gate_lifetime = COLD_START_DEADLINE_SECONDS + 60
    (stream_proj / "tools" / "gate.py").write_text(
        "import os, sys, time\n"
        "print('gate-action-stdout', flush=True)\n"
        "print('gate-action-stderr', file=sys.stderr,\n"
        "      flush=True)\n"
        f"deadline = time.time() + {gate_lifetime}\n"
        "while not os.path.exists('release-gate'):\n"
        "    if time.time() > deadline:\n"
        "        sys.exit(3)\n"
        "    time.sleep(0.02)\n"
        "sys.exit(7)\n",
        encoding="utf-8")
    stream_proc = subprocess.Popen(
        [freya, "build", "--no-hermetic"], cwd=stream_proj,
        env=env, stdout=subprocess.PIPE,
        stderr=subprocess.PIPE, text=True,
        encoding="utf-8", errors="replace")
    stream_lines = queue_module.Queue()
    stream_stderr = []

    def collect_stream(stream, sink):
        for line in stream:
            sink(line)

    stream_threads = [
        threading_module.Thread(
            target=collect_stream,
            args=(stream_proc.stdout, stream_lines.put),
            daemon=True),
        threading_module.Thread(
            target=collect_stream,
            args=(stream_proc.stderr, stream_stderr.append),
            daemon=True),
    ]
    for stream_thread in stream_threads:
        stream_thread.start()
    stream_early = []
    stream_deadline = time.monotonic() + \
        COLD_START_DEADLINE_SECONDS
    while time.monotonic() < stream_deadline:
        try:
            stream_line = stream_lines.get(timeout=0.5)
        except queue_module.Empty:
            if stream_proc.poll() is not None:
                break
            continue
        stream_early.append(stream_line)
        if "[1] custom:gate" in stream_line:
            break
    check("daemon streamed output arrives before build "
          "finishes",
          any("[1] custom:gate" in line
              for line in stream_early)
          and stream_proc.poll() is None
          and not (stream_proj / "release-gate").exists(),
          f"early={stream_early!r} "
          f"rc={stream_proc.poll()!r}")
    (stream_proj / "release-gate").write_text(
        "release\n", encoding="utf-8")
    try:
        stream_rc = stream_proc.wait(
            timeout=COLD_START_DEADLINE_SECONDS)
    except subprocess.TimeoutExpired:
        stream_proc.kill()
        stream_rc = stream_proc.wait(timeout=10)
    for stream_thread in stream_threads:
        stream_thread.join(timeout=10)
    stream_stderr_text = "".join(stream_stderr)
    check("daemon streamed failure keeps diagnostics "
          "and status",
          stream_rc == 1
          and "custom:gate failed with status 7"
          in stream_stderr_text
          and "gate-action-stdout" in stream_stderr_text
          and "gate-action-stderr" in stream_stderr_text,
          f"rc={stream_rc} err={stream_stderr_text!r}")
    (stream_proj / "tools" / "gate.py").write_text(
        "import sys\n"
        "open(sys.argv[1], 'w').write('streamed\\n')\n",
        encoding="utf-8")
    result = run_long(freya, ["build", "--no-hermetic"],
                      cwd=stream_proj, env=env)
    stream_output = stream_proj / "generated" / "out.txt"
    check("daemon streamed rebuild succeeds",
          result.returncode == 0
          and "1 executed" in result.stdout
          and stream_output.exists()
          and stream_output.read_text(encoding="utf-8")
          == "streamed\n",
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
    result = run_long(freya, ["daemon", "stop"],
                      cwd=stream_proj, env=env)
    check("daemon streamed project stop",
          result.returncode == 0,
          f"rc={result.returncode} err={result.stderr!r}")


def remote_worker_checks(freya, work, env):
    """Remote execution workers, host-side.

    A real worker process executes hermetic actions
    dispatched to the explicitly declared address; the
    worker log and the client "remote <action> via
    <address>" lines are the evidence the action ran
    there. A missing token, a killed worker, a hostile
    output path, and an oversized frame each fall back to
    local execution with a diagnostic naming the worker.
    The hostile cases need a fake worker speaking raw
    length-prefixed frames over a socket, which no Freya
    shard program should have to impersonate, so this
    stays in the launcher beside the daemon streaming
    checks.
    """
    import hashlib as hashlib_module
    import re as re_module
    import shutil as shutil_module
    import socket as socket_module
    import threading as threading_module
    python_literal = freya_string_literal(
        sys.executable if os.name == "nt" else "python3")
    # A worker executes the argv it is handed, so
    # listening beyond loopback without a token is
    # refused at startup, not warned about.
    refused = run_long(
        freya, ["build-worker", "--listen", "0.0.0.0:0"],
        cwd=work, env=env)
    check("non-loopback worker without auth is refused",
          refused.returncode == 2
          and "refusing to listen" in refused.stderr
          and "--auth-env" in refused.stderr
          and "listening on" not in refused.stdout,
          f"rc={refused.returncode} "
          f"out={refused.stdout!r} "
          f"err={refused.stderr!r}")
    worker_env = dict(env)
    worker_env["FREYA_WORKER_TOKEN"] = "worker-secret"
    worker_process = subprocess.Popen(
        [freya, "build-worker", "--listen", "127.0.0.1:0",
         "--auth-env", "FREYA_WORKER_TOKEN"],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        text=True, encoding="utf-8", errors="replace",
        env=worker_env)
    worker_lines = []

    def drain_worker():
        for line in worker_process.stdout:
            worker_lines.append(line)

    worker_thread = threading_module.Thread(
        target=drain_worker, daemon=True)
    worker_thread.start()
    worker_address = None
    # Same cold-start liveness bound as the daemon
    # streaming check: a sanitizer debug binary reaching
    # its first observable output is not a latency
    # assertion.
    deadline = time.time() + COLD_START_DEADLINE_SECONDS
    while time.time() < deadline and worker_address is None:
        for line in worker_lines:
            match = re_module.search(
                r"listening on (127\.0\.0\.1:\d+)", line)
            if match:
                worker_address = match.group(1)
        if worker_address is None:
            time.sleep(0.05)
    check("build worker listens on the declared address",
          worker_address is not None,
          f"lines={worker_lines!r}")
    worker_project = work / "worker-project"
    (worker_project / "tools").mkdir(parents=True)
    (worker_project / "input.txt").write_text(
        "declared\n", encoding="utf-8")
    (worker_project / "tools" / "gen.py").write_text(
        "import os, sys\n"
        "data = open(sys.argv[1]).read()\n"
        "mode = os.environ.get('MODE', 'none')\n"
        "open(sys.argv[2], 'w').write(data + mode + '\\n')\n",
        encoding="utf-8")

    def worker_build_file(address):
        return (
            'import std::build from std as build\n'
            "public function targets(b: build::Builder) -> "
            "build::Graph:\n"
            "\tb.set_backend(build::Backend::Native)\n"
            f'\tb.set_remote_worker("{address}", '
            'auth_env: "FREYA_WORKER_TOKEN")\n'
            "\tvar gen: build::Target = b.custom_action("
            f'"gen", argv: [{python_literal}, '
            '"tools/gen.py", "@input1@", '
            '"@output0@"], '
            'inputs: ["tools/gen.py", "input.txt"], '
            'outputs: ["generated/out.txt"], '
            'env: ["MODE=remote"])\n'
            "\treturn b.graph([gen])\nend\n")

    def clear_worker_project():
        generated = worker_project / "generated" / "out.txt"
        if generated.exists():
            generated.unlink()
        build_dir = worker_project / "build"
        if build_dir.exists():
            shutil_module.rmtree(build_dir)
        return generated

    try:
        if worker_address is not None:
            (worker_project / "build.frey").write_text(
                worker_build_file(worker_address),
                encoding="utf-8")
            result = run_long(freya, ["build"],
                              cwd=worker_project,
                              env=worker_env)
            generated = (worker_project / "generated"
                         / "out.txt")
            deadline = time.time() + \
                COLD_START_DEADLINE_SECONDS
            while (time.time() < deadline and not any(
                    "executed custom:gen" in line
                    for line in worker_lines)):
                time.sleep(0.05)
            check("custom action executes on the worker",
                  result.returncode == 0
                  and generated.exists()
                  and generated.read_text(encoding="utf-8")
                  == "declared\nremote\n"
                  and f"remote custom:gen via {worker_address}"
                  in result.stdout
                  and any("executed custom:gen" in line
                          for line in worker_lines),
                  f"rc={result.returncode} "
                  f"out={result.stdout!r} "
                  f"err={result.stderr!r} "
                  f"worker={worker_lines!r}")

            # A Freya binary through the CLI form: codegen,
            # compile, and link all dispatch to the worker.
            worker_binary = work / "worker-binary"
            (worker_binary / "src").mkdir(parents=True)
            (worker_binary / "src" / "main.frey").write_text(
                "private function main() -> void:\n"
                "\tprint(9)\nend\n", encoding="utf-8")
            (worker_binary / "build.frey").write_text(
                'import std::build from std as build\n'
                "public function targets(b: build::Builder) "
                "-> build::Graph:\n"
                "\tb.set_backend(build::Backend::Native)\n"
                '\tvar app: build::Target = b.freya_binary('
                '"app", entry: "src/main.frey")\n'
                "\treturn b.graph([app])\nend\n",
                encoding="utf-8")
            result = run_long(
                freya,
                ["build", "--remote-worker", worker_address,
                 "--remote-worker-auth-env",
                 "FREYA_WORKER_TOKEN"],
                cwd=worker_binary, env=worker_env)
            worker_artifact = worker_binary / "build" / (
                "app.exe" if os.name == "nt" else "app")
            ran = subprocess.run(
                [str(worker_artifact)], capture_output=True,
                text=True, encoding="utf-8",
                errors="replace", timeout=30) \
                if worker_artifact.exists() else None
            check("binary actions execute on the worker",
                  result.returncode == 0
                  and "remote codegen:app via " in result.stdout
                  and "remote link:app via " in result.stdout
                  and ran is not None and ran.stdout == "9\n",
                  f"rc={result.returncode} "
                  f"out={result.stdout!r} "
                  f"err={result.stderr!r}")

            # --no-remote-worker disables the declaration
            # for one invocation, silently and locally.
            generated = clear_worker_project()
            result = run_long(freya,
                              ["build", "--no-remote-worker"],
                              cwd=worker_project,
                              env=worker_env)
            check("no-remote-worker builds locally",
                  result.returncode == 0
                  and generated.exists()
                  and "remote custom:gen" not in result.stdout
                  and "remote worker" not in result.stderr,
                  f"rc={result.returncode} "
                  f"out={result.stdout!r} "
                  f"err={result.stderr!r}")

            # A missing token is a diagnostic naming the
            # variable and a local execution.
            generated = clear_worker_project()
            no_token_env = dict(env)
            no_token_env.pop("FREYA_WORKER_TOKEN", None)
            result = run_long(freya, ["build"],
                              cwd=worker_project,
                              env=no_token_env)
            check("missing worker token falls back locally",
                  result.returncode == 0
                  and generated.exists()
                  and generated.read_text(encoding="utf-8")
                  == "declared\nremote\n"
                  and f"remote worker {worker_address}"
                  in result.stderr
                  and "FREYA_WORKER_TOKEN is not set"
                  in result.stderr
                  and "executing locally" in result.stderr,
                  f"rc={result.returncode} "
                  f"out={result.stdout!r} "
                  f"err={result.stderr!r}")

            # A killed worker refuses the connection: the
            # same fallback, naming the worker.
            worker_process.terminate()
            worker_process.wait(timeout=30)
            generated = clear_worker_project()
            result = run_long(freya, ["build"],
                              cwd=worker_project,
                              env=worker_env)
            check("killed worker falls back locally",
                  result.returncode == 0
                  and generated.exists()
                  and generated.read_text(encoding="utf-8")
                  == "declared\nremote\n"
                  and f"remote worker {worker_address}"
                  in result.stderr
                  and "executing locally" in result.stderr,
                  f"rc={result.returncode} "
                  f"out={result.stdout!r} "
                  f"err={result.stderr!r}")
    finally:
        if worker_process.poll() is None:
            worker_process.terminate()
            worker_process.wait(timeout=30)

    # Hostile and oversized worker responses are rejected
    # before any byte is trusted: the build falls back
    # locally and nothing escapes the tree.
    def read_message(connection):
        fields = []
        buffer = b""
        while True:
            while b"\n" not in buffer:
                chunk = connection.recv(65536)
                if not chunk:
                    return fields
                buffer += chunk
            header, buffer = buffer.split(b"\n", 1)
            length = int(header)
            if length == -1:
                return fields
            while len(buffer) < length:
                chunk = connection.recv(65536)
                if not chunk:
                    return fields
                buffer += chunk
            fields.append(buffer[:length])
            buffer = buffer[length:]

    def send_message(connection, fields):
        for field in fields:
            if isinstance(field, str):
                field = field.encode("utf-8")
            connection.sendall(
                str(len(field)).encode("ascii") + b"\n"
                + field)
        connection.sendall(b"-1\n")

    def fake_worker(handler):
        listener = socket_module.socket()
        listener.setsockopt(socket_module.SOL_SOCKET,
                            socket_module.SO_REUSEADDR, 1)
        listener.bind(("127.0.0.1", 0))
        listener.listen(1)
        listener.settimeout(60)
        address = "127.0.0.1:" + str(
            listener.getsockname()[1])

        def serve():
            try:
                connection, _ = listener.accept()
                with connection:
                    connection.settimeout(60)
                    # Auth frame first: answer auth-ok,
                    # then read the action body the
                    # client sends only after it.
                    read_message(connection)
                    send_message(connection, [
                        "freya-remote-exec", "1",
                        "auth-ok"])
                    read_message(connection)
                    handler(connection)
            except OSError:
                pass
            finally:
                listener.close()

        thread = threading_module.Thread(target=serve,
                                         daemon=True)
        thread.start()
        return address, thread

    evil = b"evil\n"
    hostile_address, hostile_thread = fake_worker(
        lambda connection: send_message(connection, [
            "freya-remote-exec", "1", "ok", "0", "",
            "/tmp/fake-sandbox", "1", "../evil.txt",
            hashlib_module.sha256(evil).hexdigest(),
            "420", evil]))
    (worker_project / "build.frey").write_text(
        worker_build_file(hostile_address),
        encoding="utf-8")
    generated = clear_worker_project()
    result = run_long(freya, ["build"], cwd=worker_project,
                      env=worker_env)
    hostile_thread.join(timeout=10)
    check("hostile output path is rejected",
          result.returncode == 0
          and generated.exists()
          and generated.read_text(encoding="utf-8")
          == "declared\nremote\n"
          and "not a declared output" in result.stderr
          and "executing locally" in result.stderr
          and not (worker_project / "evil.txt").exists()
          and not (work / "evil.txt").exists(),
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")

    def oversized(connection):
        connection.sendall(b"999999999\n")
        try:
            connection.recv(65536)
        except OSError:
            pass

    oversized_address, oversized_thread = fake_worker(
        oversized)
    (worker_project / "build.frey").write_text(
        worker_build_file(oversized_address),
        encoding="utf-8")
    generated = clear_worker_project()
    result = run_long(freya, ["build"], cwd=worker_project,
                      env=worker_env)
    oversized_thread.join(timeout=10)
    check("oversized frame is rejected",
          result.returncode == 0
          and generated.exists()
          and generated.read_text(encoding="utf-8")
          == "declared\nremote\n"
          and "oversized frame" in result.stderr
          and "executing locally" in result.stderr,
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")


# Host-side check totals, pinned per shard. Language: cycle
# churn and generic cycle churn (100k, 1M, and RSS flatness
# where measurable), fs::read invalid utf-8, and hostile
# bytes. Build_daemon: daemon streamed output (5, warm-up
# included) and remote execution workers (9), which need
# incremental pipe reads and a fake hostile worker socket.
HOST_CHECKS = {"language": 8, "build_daemon": 14}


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
    env = native_build_env()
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
            else:
                daemon_stream_checks(freya, work, env)
                remote_worker_checks(freya, work, env)
                expected = HOST_CHECKS[shard]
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
