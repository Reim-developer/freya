#!/usr/bin/env python3
"""End-to-end tests driving the real freya binary."""

import os
import re
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

# Resolve both arguments up front: several checks run the binary
# from a foreign working directory, where a relative binary or
# examples path (as Bazel runfiles arguments are) would break.
FREYA = str(Path(sys.argv[1]).resolve())
EXAMPLES = Path(sys.argv[2]).resolve()
failures = []
checks = 0


# Every subprocess here normally finishes in well under a
# second, and the whole suite in a few seconds even on the
# slowest CI runner, so 30 seconds is a hang bound with an
# order of magnitude of headroom, not a budget a healthy run
# approaches. A timeout is reported as the named check that
# was running, with the partial output the process produced
# before it was killed, instead of a traceback that loses
# both; it still fails that check, so no hang is masked.
TIMEOUT_SECONDS = 30


def run_process(argv, **kwargs):
    try:
        return subprocess.run(argv, capture_output=True,
                              timeout=TIMEOUT_SECONDS, **kwargs)
    except subprocess.TimeoutExpired as expired:
        # Partial output arrives as bytes even in text mode.
        stdout = expired.stdout or b""
        stderr = expired.stderr or b""
        note = (f"timed out after {TIMEOUT_SECONDS} seconds: "
                f"{argv!r}\n")
        if kwargs.get("text"):
            stdout = stdout.decode("utf-8", errors="replace")
            stderr = stderr.decode("utf-8", errors="replace") + note
        else:
            stderr = stderr + note.encode("utf-8")
        return subprocess.CompletedProcess(argv, 124, stdout, stderr)


def run(args, **kwargs):
    # Freya output is UTF-8 on every platform; decode it as such
    # instead of the locale encoding (cp1252 on Windows runners
    # mangles non-ASCII output such as the unicode example).
    return run_process([FREYA, *args], text=True,
                       encoding="utf-8", errors="replace", **kwargs)


def freya_string_literal(value):
    """Quote a string as a Freya string literal.

    Filesystem paths interpolated into generated source contain
    backslashes on Windows, which Freya would read as escape
    sequences. Escape with Freya's own escape set: \\n, \\t, \\r,
    \\\\, \\", and \\u{...} for other control characters.
    """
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


def check(name, condition, detail=""):
    global checks
    checks += 1
    if not condition:
        failures.append(f"{name}: {detail}")
        print(f"FAIL {name}: {detail}", flush=True)


def program(source, command="run"):
    with tempfile.NamedTemporaryFile("w", suffix=".frey", encoding="utf-8",
                                     delete=False) as handle:
        handle.write(source)
        path = handle.name
    return run([command, path])


def run_with_peak_rss_kib(path):
    """Run a program file; return (exit code, stdout, peak RSS KiB).

    ru_maxrss is KiB on Linux but bytes on macOS, so convert to KiB
    for a platform-independent flatness criterion. Windows has no
    fork/wait4, so no peak-RSS measurement there: RSS is 0 and the
    caller skips the flatness assertion, while output and exit code
    are still checked.
    """
    if not hasattr(os, "fork"):
        done = run(["run", path])
        return done.returncode, done.stdout, 0
    pid = os.fork()
    if pid == 0:
        out = os.open(path + ".out", os.O_WRONLY | os.O_CREAT | os.O_TRUNC)
        os.dup2(out, 1)
        os.execv(FREYA if os.path.isabs(FREYA) else os.path.abspath(FREYA),
                 [FREYA, "run", path])
    # The same hang bound as run_process: poll instead of
    # blocking in wait4 forever, kill on expiry, and report
    # exit code 124 with whatever output was produced.
    deadline = time.monotonic() + TIMEOUT_SECONDS
    while True:
        done_pid, status, usage = os.wait4(pid, os.WNOHANG)
        if done_pid == pid:
            break
        if time.monotonic() >= deadline:
            os.kill(pid, signal.SIGKILL)
            _, status, usage = os.wait4(pid, 0)
            output = Path(path + ".out").read_text(encoding="utf-8")
            return 124, output + (
                f"timed out after {TIMEOUT_SECONDS} seconds\n"), 0
        time.sleep(0.01)
    output = Path(path + ".out").read_text(encoding="utf-8")
    rss_kib = usage.ru_maxrss // 1024 if sys.platform == "darwin" \
        else usage.ru_maxrss
    return os.waitstatus_to_exitcode(status), output, rss_kib


# Examples run with exact output.
for name, expected in [("hello.frey", "hello, freya\n"),
                       ("fib.frey", "6765\n"),
                       ("structs.frey", "10\n"),
                       ("classes.frey",
                        "10\n20\n25\n3\nmain\n7\n25\n1\n"),
                       ("reflection.frey",
                        "class\n2\nfalse\nTagged\ntrue\nItem\n"
                        "field 'secret' of class Item is private; "
                        "reflection does not bypass visibility\n"
                        "\"tag=item\"\n"
                        "{\"host\":\"localhost\",\"port\":8080,"
                        "\"tags\":[\"a\",\"b\"]}\n"
                        "localhost\n8080\n"),
                       ("annotations.frey",
                        "hello, freya\n200\n1\nRoute\n"
                        "\"/api\"\n0\n2\n"),
                       ("operators.frey",
                        "2\n1024\n-4\n1024\n-4\n-4\nababab\n61\n"
                        "big\ntrue\ntrue\n2\nell\n4\ntrue\n"),
                       ("iterators.frey",
                        "4\n42\n10\n20\n30\na\nb\n0\n1\n2\n"
                        "0\n1\n2\n3\n"),
                       ("closures.frey", "41\n42\n36\n42\n41\n120\n"),
                       ("type_aliases.frey", "60\n42\n7\n"),
                       ("adapters.frey", "56\n6\n0\na\n1\nb\n20\n"),
                       ("core.frey",
                        "apple, fig, pear\n60\nFREYA\n43\ntrue\n42\n"),
                       ("tuples.frey", "42\nfreya\n3\n2\n"),
                       ("propagation.frey", "42\n-1\ntrue\n"),
                       ("arguments.frey",
                        "hello, world!\nhello, world?\n10\n"),
                       ("interpolation.frey",
                        "hello, freya! n=43\n{literal}} brace\n"),
                       ("stdlib.frey", "1\n0\nunset\n"),
                       ("traits.frey",
                        "[vec]\n4\n5\ntrue\ntrue\n4\n6\n"
                        "[vec]\nvec\nvec\n3\n"),
                       ("numeric.frey",
                        "42\n18446744073709551615\n0\n0.300000012\n"
                        "42\n"),
                       ("unicode.frey",
                        "6\n10\n\u00e9\n\U0001f600\n   42|3.14\n"),
                       ("collections.frey", "2\nb\na\ntrue\n3\n"),
                       ("generators.frey", "20\n0\n1\n4\n9\n"),
                       ("json.frey",
                        "{\"name\":\"freya\",\"tags\":"
                        "[1,2.5,true,null]}\n\"freya\"\n"
                        "invalid JSON at byte 3: unexpected end "
                        "of data\n"),
                       ("async.frey", "242\n"),
                       ("ffi.frey", "42\n5\n1234\n"),
                       ("macros.frey", "10\n42\n42\n42\n"),
                       ("threads.frey", "150\n"),
                       ("select.frey", "42\n42\n"),
                       ("word_count.frey",
                        "the: 4\nfox: 2\ndog: 2\nquick: 1\n"
                        "brown: 1\njumps: 1\nover: 1\nlazy: 1\n"
                        "runs: 1\nand: 1\nsleeps: 1\n"
                        "distinct: 11\n"),
                       ("concise.frey", "50\n610\n41\n20\n6\n"),
                       ("patterns.frey",
                        "zero\nbig\nsmall\ninner none\nnone\n"
                        "named\n7\nmid\nnegative\n1\nyes\n18\n"
                        "guarded\n")]:
    result = run(["run", str(EXAMPLES / name)])
    check(f"example {name}", result.returncode == 0
          and result.stdout == expected,
          f"rc={result.returncode} out={result.stdout!r} err={result.stderr!r}")
    result = run(["check", str(EXAMPLES / name)])
    check(f"check {name}", result.returncode == 0 and result.stdout == "",
          f"rc={result.returncode} err={result.stderr!r}")

# Type error blocks execution entirely.
result = program(
    "private function main() -> void:\n"
    "\tprint(\"before\")\n"
    "\tvar x: int = \"nope\"\n"
    "end\n")
check("private type error blocks execution",
      result.returncode == 1 and result.stdout == ""
      and "expected int, found string" in result.stderr,
      f"rc={result.returncode} out={result.stdout!r} err={result.stderr!r}")

# A declared host function type-checks from source alone.
# Running it with no host registration is a runtime error at
# the call site, with and without the JIT, and building the
# C++ target generates the registration contract and slot
# under the declared name.
with tempfile.TemporaryDirectory() as directory:
    work = Path(directory)
    (work / "lib.frey").write_text(
        "public host function host_add(x: int, y: int) -> int\n",
        encoding="utf-8")
    (work / "build.frey").write_text(
        "import std::build from std as build\n\n"
        "public function targets(b: build::Builder) "
        "-> build::Graph:\n"
        '\tb.crate("lib", root: "lib.frey")\n'
        '\tvar app: build::Target = b.freya_binary("app", '
        'entry: "main.frey", srcs: ["lib.frey"])\n'
        "\treturn b.graph([app])\nend\n",
        encoding="utf-8")
    (work / "main.frey").write_text(
        "import lib from lib\n"
        "\n"
        "private function main() -> void:\n"
        "\tprint(lib::host_add(20, 22))\n"
        "end\n", encoding="utf-8")
    result = run(["check", str(work / "main.frey")])
    check("host declaration checks",
          result.returncode == 0 and result.stdout == "",
          f"rc={result.returncode} err={result.stderr!r}")
    for label, args in [("jit", ["run"]), ("no-jit",
                                            ["run", "--no-jit"])]:
        result = run([*args, str(work / "main.frey")])
        check(f"host declaration unregistered {label}",
              result.returncode == 1
              and result.stdout == ""
              and "lib.frey" not in result.stderr
              and ":4:8: error[E1006]: host function is not "
                  "registered" in result.stderr,
              f"rc={result.returncode} out={result.stdout!r} "
              f"err={result.stderr!r}")
    result = run(["build", "--target", "cpp",
                  str(work / "main.frey"), "--single-file",
                  "-o", str(work / "main.cpp")])
    generated = ""
    if (work / "main.cpp").exists():
        generated = (work / "main.cpp").read_text(
            encoding="utf-8", errors="replace")
    check("host declaration builds cpp",
          result.returncode == 0
          and generated.count(
              '{"host_add", nullptr, nullptr}') == 1
          and "freya_cpp_register_host" in generated,
          f"rc={result.returncode} err={result.stderr!r}")
    # The same registration name declared in two modules is a
    # checker error: registration names are global.
    (work / "other.frey").write_text(
        "public host function host_add(x: int, y: int) -> int\n",
        encoding="utf-8")
    (work / "build.frey").write_text(
        "import std::build from std as build\n\n"
        "public function targets(b: build::Builder) "
        "-> build::Graph:\n"
        '\tb.crate("lib", root: "lib.frey")\n'
        '\tb.crate("other", root: "other.frey")\n'
        '\tvar app: build::Target = b.freya_binary("app", '
        'entry: "dup.frey", '
        'srcs: ["lib.frey", "other.frey"])\n'
        "\treturn b.graph([app])\nend\n",
        encoding="utf-8")
    (work / "dup.frey").write_text(
        "import lib from lib\n"
        "import other from other\n"
        "\n"
        "private function main() -> void:\n"
        "\tprint(lib::host_add(1, 2) + other::host_add(3, 4))\n"
        "end\n", encoding="utf-8")
    result = run(["check", str(work / "dup.frey")])
    check("duplicate host registration name",
          result.returncode == 1
          and "host function 'host_add' is already declared"
              in result.stderr,
          f"rc={result.returncode} err={result.stderr!r}")
    # The formatter keeps the declaration on one line with
    # canonical spacing.
    (work / "fmt.frey").write_text(
        "public host function host_add( x:int,y:int )->int\n"
        "\n"
        "private function main() -> void:\n"
        "\tprint(host_add(20,22))\n"
        "end\n", encoding="utf-8")
    result = run(["fmt", str(work / "fmt.frey")])
    formatted = (work / "fmt.frey").read_text(encoding="utf-8")
    check("host declaration formats",
          result.returncode == 0
          and formatted.startswith(
              "public host function host_add(x: int, y: int) "
              "-> int\n"),
          f"rc={result.returncode} formatted={formatted!r}")

# Source files with LF, CRLF, CR, or mixed line endings lex
# identically, and print terminates lines with a single LF byte on
# every platform. These run in binary mode: text mode would
# translate newlines and hide a stray CR.
for label, eol in [("LF", "\n"), ("CRLF", "\r\n"), ("CR", "\r")]:
    source = eol.join([
        "// heading",
        "private function main() -> void:",
        "\tprint(1)",
        "\tprint(2)",
        "end",
        "",
    ])
    with tempfile.NamedTemporaryFile("wb", suffix=".frey",
                                     delete=False) as handle:
        handle.write(source.encode("utf-8"))
        path = handle.name
    done = run_process([FREYA, "run", path])
    check(f"{label} source runs with LF output",
          done.returncode == 0 and done.stdout == b"1\n2\n"
          and done.stderr == b"",
          f"rc={done.returncode} out={done.stdout!r} "
          f"err={done.stderr!r}")
    bad = eol.join([
        "private function main() -> void:",
        "    print(unknown_name)",
        "end",
        "",
    ])
    with tempfile.NamedTemporaryFile("wb", suffix=".frey",
                                     delete=False) as handle:
        handle.write(bad.encode("utf-8"))
        path = handle.name
    done = run_process([FREYA, "run", path])
    check(f"{label} source diagnostic position",
          done.returncode == 1 and b":2:11: error[" in done.stderr,
          f"rc={done.returncode} err={done.stderr!r}")

# Runtime errors carry a location and exit nonzero.
result = program("private function main() -> void:\n\tprint(1 / 0)\nend\n")
check("division by zero",
      result.returncode == 1 and ":2:" in result.stderr
      and "division by zero" in result.stderr,
      f"rc={result.returncode} err={result.stderr!r}")

result = program(
    "private function f(n: int) -> int:\n\treturn f(n + 1)\nend\n"
    "private function main() -> void:\n\tprint(f(0))\nend\n")
check("recursion limit",
      result.returncode == 1 and "recursion limit" in result.stderr,
      f"rc={result.returncode} err={result.stderr!r}")

# Long allocation churn stays bounded under reference counting.
result = program(
    "private struct Bag:\n"
    "\tpublic name: string\n"
    "\tpublic items: string[]\n"
    "end\n"
    "private function main() -> void:\n"
    "\tmutable var bag: Bag = Bag { name: \"\", items: [] }\n"
    "\tfor i: int in 0..1000000:\n"
    "\t\tvar s: string = \"fre\" + \"ya\"\n"
    "\t\tbag = Bag { name: s, items: [s, s] }\n"
    "\tend\n"
    "\tprint(bag.name)\n"
    "\tprint(len(bag.items))\n"
    "end\n")
check("allocation churn",
      result.returncode == 0 and result.stdout == "freya\n2\n",
      f"rc={result.returncode} out={result.stdout!r} err={result.stderr!r}")

# Cycle churn: creating and dropping reference cycles in a long loop
# stays bounded, and peak RSS is flat between 100k and 1M iterations.
def cycle_churn(iterations):
    source = (
        "private struct Node:\n"
        "\tpublic items: Node[]\n"
        "\tpublic value: int\n"
        "end\n"
        "private function main() -> void:\n"
        "\tmutable var total: int = 0\n"
        f"\tfor i: int in 0..{iterations}:\n"
        "\t\tmutable var nodes: Node[] = [Node { items: [], value: i }]\n"
        "\t\tnodes[0].items = nodes\n"
        "\t\ttotal = total + nodes[0].items[0].value\n"
        "\tend\n"
        "\tprint(total)\n"
        "end\n")
    with tempfile.NamedTemporaryFile("w", suffix=".frey", encoding="utf-8",
                                     delete=False) as handle:
        handle.write(source)
        path = handle.name
    return run_with_peak_rss_kib(path)

rc_small, out_small, rss_small = cycle_churn(100000)
rc_large, out_large, rss_large = cycle_churn(1000000)
check("cycle churn 100k", rc_small == 0 and out_small == "4999950000\n",
      f"rc={rc_small} out={out_small!r}")
check("cycle churn 1M", rc_large == 0 and out_large == "499999500000\n",
      f"rc={rc_large} out={out_large!r}")
# Peak RSS is normalized to KiB by run_with_peak_rss_kib. Allow
# generous slack for allocator noise;
# an uncollected cycle per iteration would grow by tens of megabytes.
# AddressSanitizer quarantine inflates RSS in proportion to allocation
# volume, so the flatness assertion only applies to normal builds.
is_asan = b"__asan_init" in Path(FREYA).read_bytes()
if not is_asan and hasattr(os, "fork"):
    check("cycle churn RSS flat", rss_large <= rss_small + 4096,
          f"rss 100k={rss_small} KiB 1M={rss_large} KiB")
print(f"cycle churn peak RSS: 100k={rss_small} KiB 1M={rss_large} KiB")

# Multi-file generic example across modules.
result = run(["run", str(EXAMPLES / "generics" / "main.frey")])
check("example generics/main.frey", result.returncode == 0
      and result.stdout == "42\nfreya\n7\n",
      f"rc={result.returncode} out={result.stdout!r} err={result.stderr!r}")
result = run(["disasm", str(EXAMPLES / "generics" / "main.frey")])
check("disasm qualified instantiations", result.returncode == 0
      and result.stdout.count("function containers.identity<int>") == 1
      and "function containers.wrap<containers.Box<int>>" in result.stdout,
      f"rc={result.returncode} out={result.stdout!r} err={result.stderr!r}")


def module_program(files, entry="main.frey", command="run"):
    directory = tempfile.mkdtemp()
    for name, source in files.items():
        path = Path(directory) / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(source, encoding="utf-8")
    # Imports resolve only through a declared tree: each
    # module file is the root of a crate named for its stem.
    declarations = "".join(
        f'\tb.crate("{Path(name).stem}", root: "{name}")\n'
        for name in files if name.endswith(".frey"))
    srcs = ", ".join(f'"{name}"' for name in files
                     if name.endswith(".frey") and name != entry)
    (Path(directory) / "build.frey").write_text(
        "import std::build from std as build\n\n"
        "public function targets(b: build::Builder) "
        "-> build::Graph:\n"
        + declarations
        + f'\tvar app: build::Target = b.freya_binary("app", '
          f'entry: "{entry}", srcs: [{srcs}])\n'
        "\treturn b.graph([app])\nend\n",
        encoding="utf-8")
    return run([command, str(Path(directory) / entry)])


# Private declarations are not reachable through a module qualifier.
result = module_program({
    "math.frey": "private function secret() -> int:\n\treturn 99\nend\n",
    "main.frey": "import math from math\n"
                 "private function main() -> void:\n"
                 "\tprint(math::secret())\nend\n",
})
check("private access rejected", result.returncode == 1
      and result.stdout == "" and "is private" in result.stderr,
      f"rc={result.returncode} err={result.stderr!r}")

# Public enums and iterators cross module boundaries; private enums
# do not.
result = module_program({
    "shapes.frey": "public enum Shape:\n\tCircle(float)\n\tPoint\nend\n"
                   "public struct Counter:\n\tpublic current: int\n\tpublic limit: int\nend\n"
                   "impl Iterator<int> for Counter:\n"
                   "\tpublic function next(mutable var self: Counter) -> Option<int>:\n"
                   "\t\tif self.current >= self.limit:\n"
                   "\t\t\treturn None\n\t\tend\n"
                   "\t\tvar value: int = self.current\n"
                   "\t\tself.current += 1\n"
                   "\t\treturn Some(value)\n\tend\nend\n",
    "main.frey": "import shapes from shapes\n"
                 "private function main() -> void:\n"
                 "\tvar shape: shapes::Shape = shapes::Shape::Circle(3.0)\n"
                 "\tprint(match shape { shapes::Shape::Circle(r) => r, "
                 "shapes::Shape::Point => 0.0 })\n"
                 "\tmutable var counter: shapes::Counter = shapes::Counter { "
                 "current: 0, limit: 2 }\n"
                 "\tfor n: int in counter:\n\t\tprint(n)\n\tend\nend\n",
})
check("module enum and iterator", result.returncode == 0
      and result.stdout == "3\n0\n1\n",
      f"rc={result.returncode} out={result.stdout!r} err={result.stderr!r}")

# Traits cross module boundaries: a public trait implemented in the
# importing module, and a bound naming a module trait.
result = module_program({
    "show.frey": "public trait Show:\n"
                 "\tpublic function show(self: Self) -> string\n"
                 "\tpublic function label(self: Self) -> string:\n"
                 "\t\treturn \"[\" + self.show() + \"]\"\n"
                 "\tend\nend\n",
    "main.frey": "import show from show\n"
                 "private struct Vec:\n\tpublic x: int\nend\n"
                 "impl show::Show for Vec:\n"
                 "\tpublic function show(self: Vec) -> string:\n"
                 "\t\treturn \"vec\"\n\tend\nend\n"
                 "private function describe<T: show::Show>(value: T) -> string:\n"
                 "\treturn value.label()\nend\n"
                 "private function main() -> void:\n"
                 "\tprint(describe<Vec>(Vec { x: 1 }))\nend\n",
})
check("module trait", result.returncode == 0
      and result.stdout == "[vec]\n",
      f"rc={result.returncode} out={result.stdout!r} err={result.stderr!r}")

# Supertraits: a bound implies supertrait methods and bounds, a
# default method calls a supertrait method, and a missing supertrait
# impl or a supertrait cycle is diagnosed.
result = program(
    "private trait Show:\n\tpublic function show(self: Self) -> string\nend\n"
    "private trait Named: Show:\n\tpublic function name(self: Self) -> string\n"
    "\tpublic function describe(self: Self) -> string:\n"
    "\t\treturn self.name() + \"=\" + self.show()\n\tend\nend\n"
    "private struct Tag:\n\tpublic text: string\nend\n"
    "impl Show for Tag:\n\tpublic function show(self: Tag) -> string:\n"
    "\t\treturn self.text\n\tend\nend\n"
    "impl Named for Tag:\n\tpublic function name(self: Tag) -> string:\n"
    "\t\treturn \"tag\"\n\tend\nend\n"
    "private function render<T: Named>(value: T) -> string:\n"
    "\treturn value.describe() + \" \" + value.show()\nend\n"
    "private function main() -> void:\n"
    "\tprint(render<Tag>(Tag { text: \"x\" }))\nend\n")
check("supertrait bound and default", result.returncode == 0
      and result.stdout == "tag=x x\n",
      f"rc={result.returncode} out={result.stdout!r} err={result.stderr!r}")
result = program(
    "private trait Show:\n\tpublic function show(self: Self) -> string\nend\n"
    "private trait Named: Show:\n\tpublic function name(self: Self) -> string\nend\n"
    "private struct Tag:\n\tpublic text: string\nend\n"
    "impl Named for Tag:\n\tpublic function name(self: Tag) -> string:\n"
    "\t\treturn \"tag\"\n\tend\nend\n"
    "private function main() -> void:\n\tprint(\"hi\")\nend\n", "check")
check("missing supertrait impl diagnosed", result.returncode == 1
      and "requires Tag to implement supertrait Show" in result.stderr,
      f"rc={result.returncode} err={result.stderr!r}")
result = program(
    "private trait A: B:\n\tpublic function a(self: Self) -> int\nend\n"
    "private trait B: A:\n\tpublic function b(self: Self) -> int\nend\n"
    "private function main() -> void:\n\tprint(\"hi\")\nend\n", "check")
check("supertrait cycle diagnosed", result.returncode == 1
      and "is its own supertrait" in result.stderr,
      f"rc={result.returncode} err={result.stderr!r}")

# Trait objects: coercion into arrays and returns, supertrait
# upcast, dyn Iterator from a user iterator and from a generator,
# mutable var self aliasing, and hostile missing-impl / non-object-safe /
# field-access diagnostics. The differential loop below also runs
# the dyn program under JIT and --no-jit.
DYN_SOURCE = (
    "private trait Show:\n\tpublic function show(self: Self) -> string\nend\n"
    "private trait Named: Show:\n\tpublic function name(self: Self) -> string\nend\n"
    "private struct Tag:\n\tpublic text: string\nend\n"
    "impl Show for Tag:\n\tpublic function show(self: Tag) -> string:\n"
    "\t\treturn self.text\n\tend\nend\n"
    "impl Named for Tag:\n\tpublic function name(self: Tag) -> string:\n"
    "\t\treturn \"tag\"\n\tend\nend\n"
    "private struct Countdown:\n\tpublic n: int\nend\n"
    "impl Iterator<int> for Countdown:\n"
    "\tpublic function next(mutable var self: Countdown) -> Option<int>:\n"
    "\t\tif self.n <= 0:\n\t\t\treturn None\n\t\tend\n"
    "\t\tvar v: int = self.n\n\t\tself.n -= 1\n"
    "\t\treturn Some(v)\n\tend\nend\n"
    "private generator function gen() -> Iterator<int>:\n"
    "\tyield 10\n\tyield 20\nend\n"
    "private function main() -> void:\n"
    "\tvar items: dyn Show[] = [Tag { text: \"a\" }]\n"
    "\tprint(items[0].show())\n"
    "\tvar named: dyn Named = Tag { text: \"b\" }\n"
    "\tvar up: dyn Show = named\n"
    "\tprint(up.show())\n"
    "\tmutable var it: dyn Iterator<int> = Countdown { n: 2 }\n"
    "\tfor n: int in it:\n\t\tprint(n)\n\tend\n"
    "\tmutable var g: dyn Iterator<int> = gen()\n"
    "\tprint(len(g.collect()))\nend\n")
result = program(DYN_SOURCE)
check("dyn coercion upcast and iterator", result.returncode == 0
      and result.stdout == "a\nb\n2\n1\n2\n",
      f"rc={result.returncode} out={result.stdout!r} err={result.stderr!r}")
result = program(
    "private trait Show:\n\tpublic function show(self: Self) -> string\nend\n"
    "private struct Tag:\n\tpublic text: string\nend\n"
    "private function main() -> void:\n"
    "\tvar x: dyn Show = Tag { text: \"a\" }\n"
    "\tprint(x.show())\nend\n", "check")
check("dyn missing impl diagnosed", result.returncode == 1
      and "does not implement trait Show" in result.stderr,
      f"rc={result.returncode} err={result.stderr!r}")
result = program(
    "private function main() -> void:\n\tvar x: dyn Eq = 3\n"
    "\tprint(\"hi\")\nend\n", "check")
check("dyn non-object-safe diagnosed", result.returncode == 1
      and "dyn Eq is not allowed" in result.stderr
      and "object-safe" in result.stderr,
      f"rc={result.returncode} err={result.stderr!r}")

# Classes: constructor auto-assign and zero fields, visibility,
# static methods, properties, generic class, copy semantics, and
# hostile private/static/property diagnostics. The differential
# loop below also runs the class program under JIT and --no-jit.
CLASS_SOURCE = (
    "private class Counter:\n\tprivate n: int\n\tpublic name: string\n"
    "\tpublic constructor(name: string):\n\t\tself.n = 10\n\tend\n"
    "\tpublic function get(self: Self) -> int:\n"
    "\t\treturn self.n\n\tend\n"
    "\tpublic property doubled: int:\n\t\treturn self.n * 2\n\tend\n"
    "\tpublic property doubled set(value: int):\n"
    "\t\tself.n = value / 2\n\tend\n"
    "\tpublic static function starting_at(n: int) -> Self:\n"
    "\t\tmutable var c: Counter = new Counter(\"seed\")\n"
    "\t\tc.doubled = n * 2\n\t\treturn c\n\tend\nend\n"
    "private class Box<T>:\n\tprivate value: T\n\tpublic constructor(value: T)\n"
    "\tpublic function get(self: Self) -> T:\n"
    "\t\treturn self.value\n\tend\nend\n"
    "private function main() -> void:\n"
    "\tmutable var c: Counter = new Counter(\"main\")\n"
    "\tprint(c.get())\n\tc.doubled = 50\n\tprint(c.get())\n"
    "\tprint(Counter::starting_at(3).get())\n"
    "\tprint(new Box<int>(7).get())\n"
    "\tmutable var copy: Counter = c\n\tcopy.doubled = 2\n"
    "\tprint(c.get())\n\tprint(copy.get())\nend\n")
result = program(CLASS_SOURCE)
check("private class constructor property static generic copy",
      result.returncode == 0
      and result.stdout == "10\n25\n3\n7\n25\n1\n",
      f"rc={result.returncode} out={result.stdout!r} err={result.stderr!r}")
for label, source, needle in [
        ("private class private field diagnosed",
         "private class P:\n\tprivate x: int\n\tpublic constructor(x: int)\nend\n"
         "private function main() -> void:\n\tvar p: P = new P(1)\n"
         "\tprint(p.x)\nend\n",
         "field 'x' of class 'P' is private"),
        ("private class private method diagnosed",
         "private class P:\n\tpublic x: int\n\tpublic constructor(x: int)\n"
         "\tprivate function hidden(self: Self) -> int:\n"
         "\t\treturn 1\n\tend\nend\n"
         "private function main() -> void:\n\tvar p: P = new P(1)\n"
         "\tprint(p.hidden())\nend\n",
         "method 'hidden' of class 'P' is private"),
        ("private class struct literal with private fields diagnosed",
         "private class P:\n\tprivate x: int\n\tpublic constructor(x: int)\nend\n"
         "private function main() -> void:\n\tvar p: P = P { x: 1 }\n"
         "\tprint(1)\nend\n",
         "cannot be built with a struct literal"),
        ("private class static on instance diagnosed",
         "private class P:\n\tpublic x: int\n\tpublic constructor(x: int)\n"
         "\tpublic static function zero() -> Self:\n"
         "\t\treturn new P(0)\n\tend\nend\n"
         "private function main() -> void:\n\tvar p: P = new P(1)\n"
         "\tprint(p.zero())\nend\n",
         "is static; call it as"),
        ("private class read-only property diagnosed",
         "private class P:\n\tprivate x: int\n\tpublic constructor(x: int)\n"
         "\tpublic property doubled: int:\n"
         "\t\treturn self.x * 2\n\tend\nend\n"
         "private function main() -> void:\n\tmutable var p: P = new P(1)\n"
         "\tp.doubled = 4\nend\n",
         "is read-only"),
        ("private class compound property assignment diagnosed",
         "private class P:\n\tprivate x: int\n\tpublic constructor(x: int)\n"
         "\tpublic property doubled: int:\n"
         "\t\treturn self.x * 2\n\tend\n"
         "\tpublic property doubled set(value: int):\n"
         "\t\tself.x = value\n\tend\nend\n"
         "private function main() -> void:\n\tmutable var p: P = new P(1)\n"
         "\tp.doubled += 4\nend\n",
         "compound assignment to property"),
        ("private class constructor zero-less field diagnosed",
         "private trait Show:\n\tpublic function show(self: Self) -> string\nend\n"
         "private class P:\n\tprivate s: dyn Show\n\tpublic constructor()\nend\n"
         "private function main() -> void:\n\tprint(1)\nend\n",
         "has no zero value")]:
    result = program(source, "check")
    check(label, result.returncode == 1 and needle in result.stderr,
          f"rc={result.returncode} err={result.stderr!r}")

# Controlled reflection: registry lookup, generic declaration and
# instantiation, cyclic types, dyn concrete name and call by name
# (with argument conversion and mutable var self write-back), private
# field denial and serialization exclusion, and hostile unknown
# names and shape mismatches as Err/None values.
REFLECT_SOURCE = (
    'import std::json from std as json\n'
    'import std::reflect from std as reflect\n'
    'private trait Bump:\n'
    '\tpublic function bump(mutable var self: Self, by: int) -> int\n'
    'end\n'
    'private class Counter:\n'
    '\tpublic n: int\n'
    '\tprivate secret: int\n'
    '\tpublic constructor(n: int, secret: int)\n'
    'end\n'
    'impl Bump for Counter:\n'
    '\tpublic function bump(mutable var self: Counter, by: int) -> int:\n'
    '\t\tself.n += by\n'
    '\t\treturn self.n\n'
    '\tend\n'
    'end\n'
    'private struct Box<T>:\n'
    '\tpublic value: T\n'
    'end\n'
    'private struct Node:\n'
    '\tpublic value: int\n'
    '\tpublic next: Option<Node[]>\n'
    'end\n'
    'private function main() -> void:\n'
    '\tprint(reflect::type_info("Nope").is_none())\n'
    '\tmatch reflect::type_info("Box"):\n'
    '\t\tSome(info):\n'
    '\t\t\tprint(reflect::field(info, "value").map(anonymous function (f: reflect::FieldInfo) -> string => f.type_name).unwrap_or("?"))\n'
    '\t\tend\n'
    '\t\tNone:\n'
    '\t\t\tprint("missing")\n'
    '\t\tend\n'
    '\tend\n'
    '\tvar boxed: Box<int> = Box<int> { value: 7 }\n'
    '\tprint(reflect::type_name<Box<int>>(boxed))\n'
    '\tmatch reflect::type_info("Box<int>"):\n'
    '\t\tSome(info):\n'
    '\t\t\tprint(reflect::field(info, "value").map(anonymous function (f: reflect::FieldInfo) -> string => f.type_name).unwrap_or("?"))\n'
    '\t\tend\n'
    '\t\tNone:\n'
    '\t\t\tprint("missing")\n'
    '\t\tend\n'
    '\tend\n'
    '\tmatch reflect::type_info("Node"):\n'
    '\t\tSome(info):\n'
    '\t\t\tprint(len(info.fields))\n'
    '\t\tend\n'
    '\t\tNone:\n'
    '\t\t\tprint("missing")\n'
    '\t\tend\n'
    '\tend\n'
    '\tmutable var counter: Counter = new Counter(1, 9)\n'
    '\tmatch reflect::get_field<Counter>(counter, "secret"):\n'
    '\t\tOk(v):\n'
    '\t\t\tprint(json::stringify(v))\n'
    '\t\tend\n'
    '\t\tErr(m):\n'
    '\t\t\tprint(m)\n'
    '\t\tend\n'
    '\tend\n'
    '\tmatch reflect::get_field<Counter>(counter, "nope"):\n'
    '\t\tOk(v):\n'
    '\t\t\tprint(json::stringify(v))\n'
    '\t\tend\n'
    '\t\tErr(m):\n'
    '\t\t\tprint(m)\n'
    '\t\tend\n'
    '\tend\n'
    '\tmatch reflect::to_json<Counter>(counter):\n'
    '\t\tOk(v):\n'
    '\t\t\tprint(json::stringify(v))\n'
    '\t\tend\n'
    '\t\tErr(m):\n'
    '\t\t\tprint(m)\n'
    '\t\tend\n'
    '\tend\n'
    '\tmutable var dyn_counter: dyn Bump = counter\n'
    '\tprint(reflect::type_name<dyn Bump>(dyn_counter))\n'
    '\tmatch reflect::call_dyn<dyn Bump>(dyn_counter, "bump", [JsonValue::Number(5.0)]):\n'
    '\t\tOk(v):\n'
    '\t\t\tprint(json::stringify(v))\n'
    '\t\tend\n'
    '\t\tErr(m):\n'
    '\t\t\tprint(m)\n'
    '\t\tend\n'
    '\tend\n'
    '\tmatch reflect::call_dyn<dyn Bump>(dyn_counter, "bump", [JsonValue::Number(1.0)]):\n'
    '\t\tOk(v):\n'
    '\t\t\tprint(json::stringify(v))\n'
    '\t\tend\n'
    '\t\tErr(m):\n'
    '\t\t\tprint(m)\n'
    '\t\tend\n'
    '\tend\n'
    '\tmatch reflect::call_dyn<dyn Bump>(dyn_counter, "nope", []):\n'
    '\t\tOk(v):\n'
    '\t\t\tprint(json::stringify(v))\n'
    '\t\tend\n'
    '\t\tErr(m):\n'
    '\t\t\tprint(m)\n'
    '\t\tend\n'
    '\tend\n'
    '\tmatch reflect::from_json<Box<int>>(JsonValue::Number(1.0)):\n'
    '\t\tOk(v):\n'
    '\t\t\tprint(v.value)\n'
    '\t\tend\n'
    '\t\tErr(m):\n'
    '\t\t\tprint(m)\n'
    '\t\tend\n'
    '\tend\n'
    '\tmatch reflect::from_json<Counter>(JsonValue::Null):\n'
    '\t\tOk(v):\n'
    '\t\t\tprint(v.n)\n'
    '\t\tend\n'
    '\t\tErr(m):\n'
    '\t\t\tprint(m)\n'
    '\t\tend\n'
    '\tend\n'
    'end\n'
)
result = program(REFLECT_SOURCE)
check("reflection registry dyn private hostile",
      result.returncode == 0
      and result.stdout == (
          "true\nT\nBox<int>\nint\n2\n"
          "field 'secret' of class Counter is private; reflection "
          "does not bypass visibility\n"
          "type Counter has no field 'nope'\n"
          "{\"n\":1}\nCounter\n6\n7\n"
          "trait Bump has no method 'nope' to call by name\n"
          "JSON value does not match the reflected type: expected "
          "object\n"
          "JSON value does not match the reflected type: expected "
          "object\n"),
      f"rc={result.returncode} out={result.stdout!r} err={result.stderr!r}")

# Import cycles name the cycle path.
result = module_program({
    "a.frey": "import b from b\n"
              "public function a() -> int:\n\treturn b::b()\nend\n"
              "private function main() -> void:\n\tprint(a())\nend\n",
    "b.frey": "import a from a\n"
              "public function b() -> int:\n\treturn a::a()\nend\n",
}, entry="a.frey")
check("import cycle diagnosed", result.returncode == 1
      and "import cycle:" in result.stderr
      and "a.frey" in result.stderr and "b.frey" in result.stderr,
      f"rc={result.returncode} err={result.stderr!r}")

# A type error in an imported module blocks execution entirely and is
# reported in that module's file.
result = module_program({
    "bad.frey": "public function f() -> int:\n"
                "\tvar x: int = \"nope\"\n\treturn x\nend\n",
    "main.frey": "import bad from bad\n"
                 "private function main() -> void:\n"
                 "\tprint(\"before\")\n\tprint(bad::f())\nend\n",
})
check("imported type error blocks execution", result.returncode == 1
      and result.stdout == "" and "bad.frey:2:" in result.stderr,
      f"rc={result.returncode} out={result.stdout!r} err={result.stderr!r}")

# Cycles through a generic container are collected: churn stays bounded.
def generic_cycle_churn(iterations):
    source = (
        "private struct Box<T>:\n\tpublic value: T\nend\n"
        "private struct Node:\n\tpublic items: Box<Node>[]\n\tpublic value: int\nend\n"
        "private function main() -> void:\n"
        "\tmutable var total: int = 0\n"
        f"\tfor i: int in 0..{iterations}:\n"
        "\t\tmutable var nodes: Node[] = [Node { items: [], value: i }]\n"
        "\t\tnodes[0].items = [Box<Node> { value: nodes[0] }]\n"
        "\t\ttotal = total + nodes[0].items[0].value.value\n"
        "\tend\n"
        "\tprint(total)\nend\n")
    with tempfile.NamedTemporaryFile("w", suffix=".frey", encoding="utf-8",
                                     delete=False) as handle:
        handle.write(source)
        path = handle.name
    return run_with_peak_rss_kib(path)


rc_small, out_small, rss_small = generic_cycle_churn(100000)
rc_large, out_large, rss_large = generic_cycle_churn(1000000)
check("generic cycle churn 100k", rc_small == 0
      and out_small == "4999950000\n", f"rc={rc_small} out={out_small!r}")
check("generic cycle churn 1M", rc_large == 0
      and out_large == "499999500000\n", f"rc={rc_large} out={out_large!r}")
if not is_asan and hasattr(os, "fork"):
    check("generic cycle churn RSS flat", rss_large <= rss_small + 4096,
          f"rss 100k={rss_small} KiB 1M={rss_large} KiB")
print(f"generic cycle churn peak RSS: 100k={rss_small} KiB "
      f"1M={rss_large} KiB")


# Differential: JIT (default, hot functions compile) vs --no-jit must
# agree on stdout, stderr, and exit code.
def differential(name, source):
    with tempfile.NamedTemporaryFile("w", suffix=".frey", encoding="utf-8",
                                     delete=False) as handle:
        handle.write(source)
        path = handle.name
    jit = run(["run", path])
    vm = run(["run", "--no-jit", path])
    check(f"differential {name}",
          (jit.returncode, jit.stdout, jit.stderr)
          == (vm.returncode, vm.stdout, vm.stderr),
          f"jit=({jit.returncode},{jit.stdout!r},{jit.stderr!r}) "
          f"vm=({vm.returncode},{vm.stdout!r},{vm.stderr!r})")


differential("fib", Path(EXAMPLES / "fib.frey").read_text(encoding="utf-8"))
differential("dyn trait objects", DYN_SOURCE)
differential("classes", CLASS_SOURCE)
differential("reflection", REFLECT_SOURCE)
# Hot dyn dispatch: the loop body crosses the JIT threshold, so the
# general path compiles MAKE_DYN and CALL_DYN through helpers.
differential("dyn hot loop",
             "private trait Bump:\n\tpublic function bump(mutable var self: Self) -> int\nend\n"
             "private struct Counter:\n\tpublic n: int\nend\n"
             "impl Bump for Counter:\n"
             "\tpublic function bump(mutable var self: Counter) -> int:\n"
             "\t\tself.n += 1\n\t\treturn self.n\n\tend\nend\n"
             "private function main() -> void:\n"
             "\tmutable var total: int = 0\n"
             "\tfor i: int in 0..5000:\n"
             "\t\tmutable var c: dyn Bump = Counter { n: i }\n"
             "\t\ttotal += c.bump()\n\tend\n"
             "\tprint(total)\nend\n")
differential("overflow",
             "private function boom(n: int) -> int:\n\treturn n + 1\nend\n"
             "private function main() -> void:\n"
             "\tmutable var total: int = 0\n"
             "\tfor i: int in 0..200:\n"
             "\t\ttotal = total + boom(i)\n\tend\n"
             "\tprint(boom(9223372036854775807))\nend\n")
differential("div zero",
             "private function div(a: int, b: int) -> int:\n"
             "\treturn a / b\nend\n"
             "private function main() -> void:\n"
             "\tmutable var total: int = 0\n"
             "\tfor i: int in 1..200:\n"
             "\t\ttotal = total + div(i, 2)\n\tend\n"
             "\tprint(div(1, 0))\nend\n")
differential("recursion limit",
             "private function f(n: int) -> int:\n\treturn f(n + 1)\nend\n"
             "private function main() -> void:\n\tprint(f(0))\nend\n")
differential("closures and adapters",
             "private function hot(n: int) -> int:\n"
             "\tmutable var total: int = 0\n"
             "\tfor i: int in 0..n:\n\t\ttotal += i\n\tend\n"
             "\treturn total\nend\n"
             "private function main() -> void:\n"
             "\tvar add: Function(int) -> int = "
             "anonymous function (x: int) -> int => x + hot(10)\n"
             "\tprint((0..200).map(add).sum())\nend\n")
differential("explicit captures",
             "private function main() -> void:\n"
             "\tmutable var count: int = 0\n"
             "\tvar total: int = 40\n"
             "\tvar bump: Function(int) -> int = anonymous function "
             "[capture count, total] (x: int) -> int:\n"
             "\t\tcount += x\n"
             "\t\treturn count + total\n"
             "\tend\n"
             "\tprint((0..200).map(bump).sum())\n"
             "\tprint(count)\nend\n")
result = module_program({
    "lib.frey": "public const LIMIT: int = 40\n"
                "public type IntFn = Function(int) -> int\n"
                "public function double(n: int) -> int:\n"
                "\treturn n * 2\nend\n",
    "main.frey": "import lib from lib\n"
                 "private function main() -> void:\n"
                 "\tvar f: lib::IntFn = lib::double\n"
                 "\tprint(f(1) + lib::LIMIT)\nend\n",
})
check("module const alias function value", result.returncode == 0
      and result.stdout == "42\n",
      f"rc={result.returncode} out={result.stdout!r} err={result.stderr!r}")
result = run(["run", "--no-jit", str(EXAMPLES / "hello.frey")])
check("no-jit hello", result.returncode == 0
      and result.stdout == "hello, freya\n", repr(result.stdout))

# Re-export example: public use chain through a middle module.
result = run(["run", str(EXAMPLES / "reexport" / "main.frey")])
check("example reexport", result.returncode == 0
      and result.stdout == "3\n7\n42\n",
      f"rc={result.returncode} out={result.stdout!r} err={result.stderr!r}")

# Spread import example: public use lib::* and use mid::* bind
# every public declaration under its own name.
result = run(["run", str(EXAMPLES / "glob_import" / "main.frey")])
check("example glob_import", result.returncode == 0
      and result.stdout == "3\n42\n",
      f"rc={result.returncode} out={result.stdout!r} err={result.stderr!r}")

# Crate-qualified imports resolve through the module tree
# declared in build.frey, not relative to the importing file.
result = run(["run", str(EXAMPLES / "crate-modules" / "src" / "main.frey")])
check("example crate-modules", result.returncode == 0
      and result.stdout == "242\n207\nFreya\n",
      f"rc={result.returncode} out={result.stdout!r} err={result.stderr!r}")

# The build-system example imports its library crate by its
# module-tree name; the entry runs through the real binary.
result = run(["run", str(EXAMPLES / "build-system" / "src" / "main.frey")])
check("example build-system", result.returncode == 0
      and result.stdout == "42\n",
      f"rc={result.returncode} out={result.stdout!r} err={result.stderr!r}")

# Stdlib through the real binary: argv, env, stdin, file round-trip,
# file error as Result, and exit code.
with tempfile.TemporaryDirectory() as directory:
    data_path = str(Path(directory) / "data.txt")
    source = (
        "import std::fs from std as fs\n"
        "import std::io from std as io\n"
        "private function main() -> void:\n"
        "\tprint(len(args()))\n"
        "\tprint(args()[0])\n"
        "\tmatch env(\"FREYA_E2E_ENV\"):\n"
        "\t\tSome(value):\n"
        "\t\t\tprint(value)\n"
        "\t\tend\n"
        "\t\tNone:\n"
        "\t\t\tprint(\"missing\")\n"
        "\t\tend\n"
        "\tend\n"
        "\tmatch io::read_line():\n"
        "\t\tSome(line):\n"
        "\t\t\tprint(line)\n"
        "\t\tend\n"
        "\t\tNone:\n"
        "\t\t\tprint(\"eof\")\n"
        "\t\tend\n"
        "\tend\n"
        f"\tmatch fs::write({freya_string_literal(data_path)}, \"payload\\n\"):\n"
        "\t\tOk(n):\n"
        "\t\t\tprint(n)\n"
        "\t\tend\n"
        "\t\tErr(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tend\n"
        "\tend\n"
        f"\tmatch fs::read({freya_string_literal(data_path)}):\n"
        "\t\tOk(content):\n"
        "\t\t\tprint(content)\n"
        "\t\tend\n"
        "\t\tErr(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tend\n"
        "\tend\n"
        "\tmatch fs::read(\"/nonexistent/freya-e2e\"):\n"
        "\t\tOk(content):\n"
        "\t\t\tprint(content)\n"
        "\t\tend\n"
        "\t\tErr(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tend\n"
        "\tend\n"
        "end\n")
    with tempfile.NamedTemporaryFile("w", suffix=".frey", encoding="utf-8",
                                     delete=False) as handle:
        handle.write(source)
        stdlib_path = handle.name
    env = dict(os.environ)
    env["FREYA_E2E_ENV"] = "present"
    result = run(["run", stdlib_path, "alpha", "beta"],
                 input="stdin line\n", env=env)
    check("stdlib argv env stdin file",
          result.returncode == 0
          and result.stdout.startswith(
              "2\nalpha\npresent\nstdin line\n8\npayload\n\n"
              "/nonexistent/freya-e2e: "),
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
result = program(
    "private function main() -> void:\n"
    "\tprint(\"before\")\n"
    "\texit(5)\n"
    "end\n")
check("std exit code", result.returncode == 5
      and result.stdout == "before\n" and result.stderr == "",
      f"rc={result.returncode} out={result.stdout!r} "
      f"err={result.stderr!r}")

# Newline translation is explicit. The plain file pair moves exact
# bytes; the text pair normalizes to LF on read and writes CRLF on
# every platform, simulating Windows text semantics on Linux too.
# All checks here are byte-exact, in binary mode.
with tempfile.TemporaryDirectory() as directory:
    exact_path = str(Path(directory) / "exact.bin")
    text_path = str(Path(directory) / "text.txt")
    content = "a\\r\\nb\\nc\\rd"
    source = (
        "import std::fs from std as fs\n"
        "private function main() -> void:\n"
        f"\tprint(fs::write({freya_string_literal(exact_path)}, \"{content}\").unwrap_or(-1))\n"
        f"\tprint(fs::read({freya_string_literal(exact_path)}).unwrap_or(\"?\") == \"{content}\")\n"
        f"\tprint(fs::read_text({freya_string_literal(exact_path)}).unwrap_or(\"?\") == \"a\\nb\\nc\\nd\")\n"
        f"\tprint(fs::write_text({freya_string_literal(text_path)}, \"{content}\").unwrap_or(-1))\n"
        f"\tprint(fs::read({freya_string_literal(text_path)}).unwrap_or(\"?\") == \"a\\r\\nb\\r\\nc\\rd\")\n"
        f"\tprint(fs::read_text({freya_string_literal(text_path)}).unwrap_or(\"?\") == \"a\\nb\\nc\\nd\")\n"
        "end\n")
    with tempfile.NamedTemporaryFile("w", suffix=".frey",
                                     encoding="utf-8",
                                     delete=False) as handle:
        handle.write(source)
        path = handle.name
    done = run_process([FREYA, "run", path])
    check("file newline modes",
          done.returncode == 0
          and done.stdout == b"8\ntrue\ntrue\n9\ntrue\ntrue\n"
          and Path(exact_path).read_bytes() == b"a\r\nb\nc\rd"
          and Path(text_path).read_bytes() == b"a\r\nb\r\nc\rd",
          f"rc={done.returncode} out={done.stdout!r} "
          f"err={done.stderr!r}")

# print writes string bytes exactly and terminates with one LF,
# even when the string itself contains CRLF.
with tempfile.NamedTemporaryFile("w", suffix=".frey", encoding="utf-8",
                                 delete=False) as handle:
    handle.write("private function main() -> void:\n"
                 "\tprint(\"a\\r\\nb\")\n"
                 "end\n")
    path = handle.name
done = run_process([FREYA, "run", path])
check("print exact bytes, LF terminator",
      done.returncode == 0 and done.stdout == b"a\r\nb\n",
      f"rc={done.returncode} out={done.stdout!r} err={done.stderr!r}")

# io::read_line accepts LF, CRLF, and CR terminators, a final line
# without one, and reports end of input as None.
with tempfile.NamedTemporaryFile("w", suffix=".frey", encoding="utf-8",
                                 delete=False) as handle:
    handle.write(
        "import std::io from std as io\n"
        "private function main() -> void:\n"
        "\tprint(io::read_line().unwrap_or(\"<eof>\"))\n"
        "\tprint(io::read_line().unwrap_or(\"<eof>\"))\n"
        "\tprint(io::read_line().unwrap_or(\"<eof>\"))\n"
        "\tprint(io::read_line().unwrap_or(\"<eof>\"))\n"
        "\tprint(io::read_line().unwrap_or(\"<eof>\"))\n"
        "end\n")
    path = handle.name
done = run_process([FREYA, "run", path],
                     input=b"one\r\ntwo\rthree\nfour")
check("read_line terminators",
      done.returncode == 0
      and done.stdout == b"one\ntwo\nthree\nfour\n<eof>\n",
      f"rc={done.returncode} out={done.stdout!r} err={done.stderr!r}")
done = run_process([FREYA, "run", path],
                     input=b"\r\n\r")
check("read_line empty lines",
      done.returncode == 0
      and done.stdout == b"\n\n<eof>\n<eof>\n<eof>\n",
      f"rc={done.returncode} out={done.stdout!r} err={done.stderr!r}")

# Differentials for the new surface: default/named calls stay
# scalar and JIT-eligible; try, tuples, interpolation, variadic,
# and std calls fall back whole-function. Both modes must agree.
differential("default and named hot",
             "private function add(a: int, b: int = 10) -> int:\n"
             "\treturn a + b\nend\n"
             "private function main() -> void:\n"
             "\tmutable var total: int = 0\n"
             "\tfor i: int in 0..200:\n"
             "\t\ttotal += add(i) + add(b: 1, a: i)\n"
             "\tend\n"
             "\tprint(total)\nend\n")
differential("try propagation",
             "private function half(n: int) -> Option<int>:\n"
             "\treturn n % 2 == 0 ? Some(n / 2) : None\nend\n"
             "private function quarter(n: int) -> Option<int>:\n"
             "\tvar h: int = half(n)?\n"
             "\treturn half(h)\nend\n"
             "private function main() -> void:\n"
             "\tfor i: int in 0..200:\n"
             "\t\tmatch quarter(i * 4):\n"
             "\t\t\tSome(v):\n"
             "\t\t\t\tprint(v)\n"
             "\t\t\tend\n"
             "\t\t\tNone:\n"
             "\t\t\t\tprint(-1)\n"
             "\t\t\tend\n"
             "\t\tend\n"
             "\tend\n"
             "end\n")
differential("tuples interpolation variadic",
             "private function sum(values: int...) -> int:\n"
             "\tmutable var total: int = 0\n"
             "\tfor v: int in values:\n"
             "\t\ttotal += v\n"
             "\tend\n"
             "\treturn total\nend\n"
             "private function main() -> void:\n"
             "\tfor i: int in 0..200:\n"
             "\t\tvar pair: (int, int) = (i, sum(i, 1, 2))\n"
             "\t\tprint(\"{pair.0}:{pair.1}\")\n"
             "\tend\n"
             "end\n")
differential("std exit through hot caller",
             "private function boom(n: int) -> int:\n"
             "\tif n > 150:\n"
             "\t\texit(7)\n"
             "\tend\n"
             "\treturn n\nend\n"
             "private function hot(n: int) -> int:\n"
             "\treturn boom(n) + 1\nend\n"
             "private function main() -> void:\n"
             "\tmutable var total: int = 0\n"
             "\tfor i: int in 0..200:\n"
             "\t\ttotal += hot(i)\n"
             "\tend\n"
             "\tprint(total)\nend\n")


# main returning int sets the exit status.
result = program("private function main() -> int:\n\treturn 7\nend\n")
check("main int exit", result.returncode == 7, f"rc={result.returncode}")

# Disassembly is deterministic and names the compiled functions.
result = run(["disasm", str(EXAMPLES / "fib.frey")])
check("disasm fib", result.returncode == 0
      and "function fib/1" in result.stdout
      and "CALL" in result.stdout
      and "function main/0" in result.stdout,
      f"rc={result.returncode} out={result.stdout!r} err={result.stderr!r}")

# Standard library modules written in Freya: the tour example,
# the Freya test program run from a foreign working directory
# (std imports resolve through the executable, not the cwd), and
# hostile std import paths.
result = run(["run", str(EXAMPLES / "stdlib_modules.frey")])
check("example stdlib_modules", result.returncode == 0
      and result.stdout == "9\n00042\n12\n18\na/c\n64\non\n2m 05s\nhi\n",
      f"rc={result.returncode} out={result.stdout!r} "
      f"err={result.stderr!r}")
with tempfile.TemporaryDirectory() as directory:
    result = run(["test", str(EXAMPLES.parent / "tests" / "freya"
                              / "std_test.frey")], cwd=directory)
    check("std tests from foreign cwd", result.returncode == 0
          and result.stdout.endswith(
              "102 passed, 0 failed, 0 skipped\n")
          and "FAILED" not in result.stdout,
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
result = program(
    "import \"std/../examples/hello.frey\" as escape\n"
    "private function main() -> void:\n\tprint(1)\nend\n")
check("string import rejected plainly", result.returncode == 1
      and "a string is not an import path" in result.stderr
      and "write 'import" not in result.stderr,
      f"rc={result.returncode} err={result.stderr!r}")
result = program(
    "import std::no_such_module from std as missing\n"
    "private function main() -> void:\n\tprint(1)\nend\n")
check("std import missing diagnosed", result.returncode == 1
      and "cannot find standard library module" in result.stderr,
      f"rc={result.returncode} err={result.stderr!r}")

# Native testing: discovery, isolation, capture, filter, list,
# skip, setup/teardown, exit codes, and entry-file-only tests.
with tempfile.TemporaryDirectory() as directory:
    root = Path(directory)
    (root / "sub").mkdir()
    (root / "math_test.frey").write_text(
        "private function double(n: int) -> int:\n"
        "\treturn n * 2\n"
        "end\n"
        "setup:\n"
        "\tprint(\"setup\")\n"
        "end\n"
        "test \"doubles\":\n"
        "\tprint(\"hidden on pass\")\n"
        "\tassert_eq(double(21), 42)\n"
        "end\n"
        "test \"fails\":\n"
        "\tprint(\"shown on failure\")\n"
        "\tassert_eq(double(2), 5, \"math\")\n"
        "end\n"
        "test \"later\" skip:\n"
        "\tassert_eq(1, 2)\n"
        "end\n", encoding="utf-8")
    (root / "sub" / "other_test.frey").write_text(
        "test \"other\":\n\tassert_true(true)\nend\n",
        encoding="utf-8")
    (root / "plain.frey").write_text(
        "test \"not discovered\":\n\tassert_eq(1, 2)\nend\n",
        encoding="utf-8")
    result = run(["test", directory])
    check("freya test discovery and isolation",
          result.returncode == 1
          and "::doubles ... ok" in result.stdout
          and "::fails ... FAILED" in result.stdout
          and "::later ... skipped" in result.stdout
          and "::other ... ok" in result.stdout
          and "not discovered" not in result.stdout
          and "hidden on pass" not in result.stdout
          and "shown on failure" in result.stdout
          and "assert_eq failed: expected 5, got 4: math"
          in result.stdout
          and "2 passed, 1 failed, 1 skipped" in result.stdout,
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
    result = run(["test", "--list", directory])
    check("freya test list",
          result.returncode == 0
          and "::doubles\n" in result.stdout
          and "::later (skipped)" in result.stdout,
          f"rc={result.returncode} out={result.stdout!r}")
    result = run(["test", "--filter", "doubles", directory])
    check("freya test filter",
          result.returncode == 0
          and "1 passed, 0 failed, 0 skipped, 3 filtered out"
          in result.stdout,
          f"rc={result.returncode} out={result.stdout!r}")
    result = run(["test", "--filter=nomatch", directory])
    check("freya test filter matching nothing",
          result.returncode == 1
          and "no tests matched the filter" in result.stderr,
          f"rc={result.returncode} err={result.stderr!r}")
    result = run(["test", "--nocapture", "--filter", "doubles",
                  directory])
    check("freya test nocapture",
          result.returncode == 0
          and "setup\nhidden on pass\n" in result.stdout,
          f"rc={result.returncode} out={result.stdout!r}")
    result = run(["test", "--no-jit", "--filter", "other",
                  directory])
    check("freya test no-jit", result.returncode == 0,
          f"rc={result.returncode} out={result.stdout!r}")
    # An explicit file is tested whatever its name; a compile
    # error in one file does not stop the next file.
    (root / "broken_test.frey").write_text(
        "test \"broken\":\n\tvar x: int = \"nope\"\nend\n",
        encoding="utf-8")
    result = run(["test", str(root / "plain.frey"),
                  str(root / "broken_test.frey"),
                  str(root / "sub" / "other_test.frey")])
    check("freya test explicit files and file errors",
          result.returncode == 1
          and "::not discovered ... FAILED" in result.stdout
          and "expected int, found string" in result.stdout
          and "::other ... ok" in result.stdout
          and "1 file error(s)" in result.stdout,
          f"rc={result.returncode} out={result.stdout!r}")
with tempfile.TemporaryDirectory() as directory:
    result = run(["test", directory])
    check("freya test empty discovery",
          result.returncode == 1
          and "no tests found" in result.stderr,
          f"rc={result.returncode} err={result.stderr!r}")
result = run(["test", "/nonexistent/freya-test"])
check("freya test missing path", result.returncode == 2,
      f"rc={result.returncode}")
result = run(["test", "--bogus"])
check("freya test unknown option", result.returncode == 2,
      f"rc={result.returncode}")
result = run(["test", "--filter"])
check("freya test filter without value", result.returncode == 2,
      f"rc={result.returncode}")
# Imported modules' tests are not run, main is not run, and a
# broken test does not affect freya run.
result = module_program({
    "lib.frey": "public function answer() -> int:\n\treturn 42\nend\n"
                "test \"lib test\":\n\tassert_eq(1, 2)\nend\n",
    "main_test.frey": "import lib from lib\n"
                      "private function main() -> void:\n"
                      "\tprint(\"main\")\nend\n"
                      "test \"uses lib\":\n"
                      "\tassert_eq(lib::answer(), 42)\nend\n",
}, entry="main_test.frey", command="test")
check("freya test entry file only",
      result.returncode == 0
      and "::uses lib ... ok" in result.stdout
      and "lib test" not in result.stdout
      and "main\n" not in result.stdout,
      f"rc={result.returncode} out={result.stdout!r} "
      f"err={result.stderr!r}")
result = program(
    "private function main() -> void:\n\tprint(\"main\")\nend\n"
    "test \"broken\":\n\tvar x: int = \"nope\"\nend\n")
check("broken test does not affect run",
      result.returncode == 0 and result.stdout == "main\n",
      f"rc={result.returncode} out={result.stdout!r} "
      f"err={result.stderr!r}")

result = run(["run", str(EXAMPLES / "testing.frey")])
check("example testing run", result.returncode == 0
      and result.stdout == "10\n",
      f"rc={result.returncode} out={result.stdout!r}")
result = run(["test", str(EXAMPLES / "testing.frey")])
check("example testing test", result.returncode == 0
      and result.stdout.endswith("4 passed, 0 failed, 1 skipped\n"),
      f"rc={result.returncode} out={result.stdout!r}")

# CLI contract.
result = run(["--version"])
# The expected version comes from MODULE.bazel through the
# py_test environment (see FREYA_VERSION in BUILD.bazel), so
# this pin cannot drift from the shipped version. Run outside
# Bazel it falls back to checking the output shape only.
expected_version = os.environ.get("FREYA_VERSION")
if expected_version:
    version_ok = result.stdout == f"freya {expected_version}\n"
else:
    version_ok = bool(re.fullmatch(r"freya \d+\.\d+\.\d+\n",
                                   result.stdout))
check("version", result.returncode == 0 and version_ok,
      repr(result.stdout))
result = run(["run", "/nonexistent/nope.frey"])
check("missing file", result.returncode == 2
      and "cannot read" in result.stderr, f"rc={result.returncode}")
result = run(["bogus", "x.frey"])
check("unknown command", result.returncode == 2, f"rc={result.returncode}")
result = run([])
check("no arguments", result.returncode == 2, f"rc={result.returncode}")

# Invalid UTF-8 file content is an Err, never lossy.
with tempfile.NamedTemporaryFile("wb", suffix=".bin", delete=False) as handle:
    handle.write(b"hello \xff\xfe")
    bad_data = handle.name
result = program(
    "import std::fs from std as fs\n"
    "private function main() -> void:\n"
    f"\tprint(fs::read({freya_string_literal(bad_data)}).is_err())\n"
    "end\n")
check("fs::read invalid utf-8", result.returncode == 0
      and result.stdout == "true\n",
      f"rc={result.returncode} out={result.stdout!r} err={result.stderr!r}")

# Hostile source through the real binary.
with tempfile.NamedTemporaryFile("wb", suffix=".frey", delete=False) as handle:
    handle.write(b"private function main() -> void:\n\tprint(1)\nend\n\x00\xff")
    hostile = handle.name
result = run(["run", hostile])
check("hostile bytes", result.returncode == 1 and result.stdout == "",
      f"rc={result.returncode} out={result.stdout!r}")


# freya build: the default form is a CMake project directory;
# --single-file is the explicit one-translation-unit form.
# Backend and profile selection are explicit and validated,
# and project options are never silently ignored.
with tempfile.TemporaryDirectory() as directory:
    work = Path(directory)
    (work / "hello.frey").write_text(
        "private function main() -> void:\n\tprint(1)\nend\n",
        encoding="utf-8")
    result = run(["build", "--target", "cpp", "hello.frey"],
                 cwd=work)
    check("build default project",
          result.returncode == 0
          and (work / "hello-cpp" / "CMakeLists.txt").exists()
          and (work / "hello-cpp" / "src" /
               "freya_runtime.cpp").exists()
          and not (work / "hello.cpp").exists(),
          f"rc={result.returncode} err={result.stderr!r}")
    result = run(["build", "--target", "cpp", "hello.frey",
                  "--single-file"], cwd=work)
    check("build single-file default output",
          result.returncode == 0
          and (work / "hello.cpp").exists(),
          f"rc={result.returncode} err={result.stderr!r}")
    result = run(["build", "--target", "cpp", "hello.frey",
                  "-o", "out.cpp"], cwd=work)
    check("build -o needs --single-file",
          result.returncode == 2
          and "--single-file" in result.stderr
          and not (work / "out.cpp").exists(),
          f"rc={result.returncode} err={result.stderr!r}")
    result = run(["build", "--target", "cpp", "hello.frey",
                  "--single-file", "--out-dir", "proj"],
                 cwd=work)
    check("build project options rejected single-file",
          result.returncode == 2
          and not (work / "proj").exists(),
          f"rc={result.returncode} err={result.stderr!r}")
    result = run(["build", "--target", "cpp", "hello.frey",
                  "--backend", "native", "--generate-only",
                  "--out-dir", "native-gen"], cwd=work)
    check("build native generate-only",
          result.returncode == 0
          and (work / "native-gen" / "src" /
               "main.cpp").exists()
          and not (work / "native-gen" /
                   "CMakeLists.txt").exists(),
          f"rc={result.returncode} err={result.stderr!r}")
    result = run(["build", "--target", "cpp", "hello.frey",
                  "--backend", "make"], cwd=work)
    check("build unknown backend rejected",
          result.returncode == 2
          and "unsupported backend" in result.stderr,
          f"rc={result.returncode} err={result.stderr!r}")
    result = run(["build", "--target", "cpp", "hello.frey",
                  "--profile", "fast"], cwd=work)
    check("build unknown profile rejected",
          result.returncode == 2
          and "unsupported profile" in result.stderr,
          f"rc={result.returncode} err={result.stderr!r}")
    result = run(["build", "--target", "cpp", "hello.frey",
                  "--backend", "bazel", "--out-dir", "bazel-proj",
                  "--profile", "debug"], cwd=work)
    check("build bazel project",
          result.returncode == 0
          and (work / "bazel-proj" / "BUILD.bazel").exists()
          and (work / "bazel-proj" / "MODULE.bazel").exists()
          and not (work / "bazel-proj" /
                   "CMakeLists.txt").exists(),
          f"rc={result.returncode} err={result.stderr!r}")
    result = run(["build", "--target", "cpp", "hello.frey",
                  "--generator", "Ninja"], cwd=work)
    check("build generator needs configure",
          result.returncode == 2
          and "--configure" in result.stderr,
          f"rc={result.returncode} err={result.stderr!r}")
    # Regeneration writes only changed files: an unchanged
    # project keeps its timestamps.
    cmake_lists = work / "hello-cpp" / "CMakeLists.txt"
    stamp = cmake_lists.stat().st_mtime_ns
    result = run(["build", "--target", "cpp", "hello.frey"],
                 cwd=work)
    check("build regeneration is a no-op write",
          result.returncode == 0
          and cmake_lists.stat().st_mtime_ns == stamp,
          f"rc={result.returncode} err={result.stderr!r}")
    # Editing one module rewrites only its unit: the other
    # module's content and timestamp are untouched, and the
    # changed unit is stamped at the next whole second. The
    # generated link rule depends on the generated sources
    # themselves, so a second-granularity build tool (the
    # macOS make) relinks against that stamp even when the
    # recompiled object shares the previous executable's
    # second.
    (work / "main.frey").write_text(
        'import mathx from mathx\n'
        'import textx from textx\n'
        "\n"
        "private function main() -> void:\n"
        "\tprint(textx::label(mathx::square(9)))\n"
        "end\n",
        encoding="utf-8")
    (work / "mathx.frey").write_text(
        "public function square(x: int) -> int:\n"
        "\treturn x * x\n"
        "end\n",
        encoding="utf-8")
    (work / "textx.frey").write_text(
        "public function label(value: int) -> string:\n"
        '\treturn "value={value}"\n'
        "end\n",
        encoding="utf-8")
    (work / "build.frey").write_text(
        "import std::build from std as build\n\n"
        "public function targets(b: build::Builder) "
        "-> build::Graph:\n"
        '\tb.crate("mathx", root: "mathx.frey")\n'
        '\tb.crate("textx", root: "textx.frey")\n'
        '\tvar app: build::Target = b.freya_binary("app", '
        'entry: "main.frey", '
        'srcs: ["mathx.frey", "textx.frey"])\n'
        "\treturn b.graph([app])\nend\n",
        encoding="utf-8")
    result = run(["build", "--target", "cpp", "main.frey",
                  "--out-dir", "multi-cpp", "--name", "app"],
                 cwd=work)
    units = sorted((work / "multi-cpp" / "src").glob(
        "module_*.cpp"))
    mathx_unit = next((unit for unit in units
                       if unit.name.endswith("_mathx.cpp")),
                      None)
    textx_unit = next((unit for unit in units
                       if unit.name.endswith("_textx.cpp")),
                      None)
    check("build multi-module project",
          result.returncode == 0 and mathx_unit is not None
          and textx_unit is not None,
          f"rc={result.returncode} err={result.stderr!r} "
          f"units={[unit.name for unit in units]}")
    if mathx_unit is not None and textx_unit is not None:
        textx_text = textx_unit.read_text(encoding="utf-8")
        textx_stamp = textx_unit.stat().st_mtime_ns
        (work / "mathx.frey").write_text(
            "public function square(x: int) -> int:\n"
            "\treturn x * x + 1\n"
            "end\n",
            encoding="utf-8")
        regen_start = time.time()
        result = run(["build", "--target", "cpp", "main.frey",
                      "--out-dir", "multi-cpp",
                      "--name", "app"], cwd=work)
        check("build regeneration rewrites one unit",
              result.returncode == 0
              and textx_unit.read_text(encoding="utf-8")
              == textx_text
              and textx_unit.stat().st_mtime_ns == textx_stamp,
              f"rc={result.returncode} err={result.stderr!r}")
        check("build changed unit stamped past the second",
              result.returncode == 0
              and mathx_unit.stat().st_mtime
              >= int(regen_start) + 1,
              f"mtime={mathx_unit.stat().st_mtime} "
              f"regen_start={regen_start}")
        cmake_text = (work / "multi-cpp" /
                      "CMakeLists.txt").read_text(
                          encoding="utf-8")
        check("build link rule depends on generated sources",
              "APPEND PROPERTY LINK_DEPENDS" in cmake_text
              and f"/src/{mathx_unit.name}\")" in cmake_text
              and "/src/freya_runtime.cpp\")" in cmake_text,
              "generated CMakeLists.txt lacks the link "
              "dependency on the generated sources")
        # A changed file's stamp never moves backwards: a
        # unit stamped in the future (an earlier generation
        # or a clock step) keeps that stamp when rewritten,
        # so it cannot compare older than artifacts built
        # from its previous content.
        future = time.time() + 3600
        os.utime(mathx_unit, (future, future))
        (work / "mathx.frey").write_text(
            "public function square(x: int) -> int:\n"
            "\treturn x * x + 2\n"
            "end\n",
            encoding="utf-8")
        result = run(["build", "--target", "cpp", "main.frey",
                      "--out-dir", "multi-cpp",
                      "--name", "app"], cwd=work)
        check("build changed unit stamp never moves back",
              result.returncode == 0
              and mathx_unit.stat().st_mtime >= future - 1
              and textx_unit.stat().st_mtime_ns == textx_stamp,
              f"rc={result.returncode} "
              f"mtime={mathx_unit.stat().st_mtime} "
              f"future={future} err={result.stderr!r}")

# build.frey: sandboxed analysis, explicit backend
# selection, and the native executor. The example project
# builds natively, a no-op rerun executes nothing, one
# module edit recompiles only that module, a deleted
# artifact is restored from the action cache, and hostile
# build files are analysis errors through the real binary.
def run_long(args, **kwargs):
    return subprocess.run([FREYA, *args], capture_output=True,
                          text=True, encoding="utf-8",
                          errors="replace", timeout=600,
                          **kwargs)


def native_build_env():
    """The environment the native executor inherits.

    On Windows the MSVC toolchain programs need the vcvars
    environment (INCLUDE, LIB, PATH); capture it once from
    the installed Visual Studio, as the C++ differential
    suite does. Elsewhere the ambient environment is the
    toolchain environment.
    """
    env = dict(os.environ)
    # Package installs go to an isolated FreyaPackages
    # store, never the developer's per-user store.
    env["FREYA_PACKAGES"] = tempfile.mkdtemp(
        prefix="freya-packages-e2e-")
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
    store = env["FREYA_PACKAGES"]
    for line in captured.stdout.splitlines():
        key, separator, value = line.partition("=")
        if separator and key:
            env[key] = value
    env["FREYA_PACKAGES"] = store
    return env


BUILD_ENV = native_build_env()


with tempfile.TemporaryDirectory() as directory:
    work = Path(directory)
    project = work / "project"
    (project / "src").mkdir(parents=True)
    (project / "lib").mkdir()
    (project / "lib" / "core.frey").write_text(
        "public function answer() -> int:\n\treturn 42\nend\n",
        encoding="utf-8")
    (project / "src" / "main.frey").write_text(
        'import core from core\n'
        "private function main() -> void:\n"
        "\tprint(core::answer())\nend\n",
        encoding="utf-8")
    (project / "build.frey").write_text(
        'import std::build from std as build\n'
        "public function targets(b: build::Builder) -> "
        "build::Graph:\n"
        "\tb.set_backend(build::Backend::Native)\n"
        '\tb.crate("core", root: "lib/core.frey")\n'
        '\tvar core: build::Target = b.freya_library("core", '
        'entry: "lib/core.frey")\n'
        '\tvar app: build::Target = b.freya_binary("app", '
        'entry: "src/main.frey", deps: [":core"])\n'
        "\treturn b.graph([core, app])\nend\n",
        encoding="utf-8")
    result = run_long(["build", "--explain"], cwd=project, env=BUILD_ENV)
    check("build.frey explain",
          result.returncode == 0
          and "run codegen:app" in result.stdout
          and "explain:" in result.stdout
          and not (project / "build").exists(),
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
    result = run_long(["build", "-j", "4"], cwd=project, env=BUILD_ENV)
    artifact = project / "build" / (
        "app.exe" if os.name == "nt" else "app")
    library = project / "build" / (
        "core.lib" if os.name == "nt" else "libcore.a")
    check("build.frey native build",
          result.returncode == 0 and artifact.exists()
          and library.exists()
          and (project / "build" /
               "compile_commands.json").exists(),
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
    if artifact.exists():
        ran = run_process([str(artifact)], text=True,
                          encoding="utf-8", errors="replace")
        check("build.frey native artifact runs",
              ran.returncode == 0 and ran.stdout == "42\n",
              f"rc={ran.returncode} out={ran.stdout!r}")
    result = run_long(["build"], cwd=project, env=BUILD_ENV)
    check("build.frey native no-op",
          result.returncode == 0
          and "0 executed" in result.stdout,
          f"rc={result.returncode} out={result.stdout!r}")
    (project / "lib" / "core.frey").write_text(
        "public function answer() -> int:\n\treturn 43\nend\n",
        encoding="utf-8")
    result = run_long(["build"], cwd=project, env=BUILD_ENV)
    check("build.frey one-module rebuild",
          result.returncode == 0
          and "compile:app:gen/app/src/module_1_core.cpp"
          in result.stdout
          and "freya_runtime.cpp" not in result.stdout,
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
    if artifact.exists():
        artifact.unlink()
        result = run_long(["build"], cwd=project, env=BUILD_ENV)
        ran = run_process([str(artifact)], text=True,
                          encoding="utf-8", errors="replace")
        check("build.frey cache restore",
              result.returncode == 0
              and "restore link:app" in result.stdout
              and ran.stdout == "43\n",
              f"rc={result.returncode} out={result.stdout!r} "
              f"ran={ran.stdout!r}")
    result = run_long(["build", "missing"], cwd=project, env=BUILD_ENV)
    check("build.frey unknown target",
          result.returncode == 1
          and "not declared" in result.stderr,
          f"rc={result.returncode} err={result.stderr!r}")
    result = run_long(
        ["build", "--backend", "bazel", "--out-dir",
         "build-bazel"], cwd=project, env=BUILD_ENV)
    check("build.frey bazel rendering",
          result.returncode == 0
          and (project / "build-bazel" /
               "BUILD.bazel").exists()
          and (project / "build-bazel" /
               "MODULE.bazel").exists(),
          f"rc={result.returncode} err={result.stderr!r}")
    # Hostile build files: environment and filesystem access
    # during analysis, glob and escaping paths, duplicate
    # targets, dependency cycles, and an unknown backend
    # selected on the command line.
    hostile_cases = [
        ("env read",
         'import std::build from std as build\n'
         "public function targets(b: build::Builder) -> "
         "build::Graph:\n"
         '\tvar home: string = env("HOME").unwrap_or("")\n'
         '\tvar app: build::Target = b.freya_binary(home, '
         'entry: "src/main.frey")\n'
         "\treturn b.graph([app])\nend\n",
         "capability"),
        ("fs import",
         'import std::build from std as build\n'
         'import std::fs from std as fs\n'
         "public function targets(b: build::Builder) -> "
         "build::Graph:\n"
         '\tvar app: build::Target = b.freya_binary("app", '
         'entry: "src/main.frey")\n'
         "\treturn b.graph([app])\nend\n",
         "not allowed in a build file"),
        ("glob entry",
         'import std::build from std as build\n'
         "public function targets(b: build::Builder) -> "
         "build::Graph:\n"
         '\tvar app: build::Target = b.freya_binary("app", '
         'entry: "src/*.frey")\n'
         "\treturn b.graph([app])\nend\n",
         "glob"),
        ("escaping entry",
         'import std::build from std as build\n'
         "public function targets(b: build::Builder) -> "
         "build::Graph:\n"
         '\tvar app: build::Target = b.freya_binary("app", '
         'entry: "../outside.frey")\n'
         "\treturn b.graph([app])\nend\n",
         "escapes the project root"),
        ("duplicate target",
         'import std::build from std as build\n'
         "public function targets(b: build::Builder) -> "
         "build::Graph:\n"
         '\tvar a: build::Target = b.freya_binary("app", '
         'entry: "src/main.frey")\n'
         '\tvar c: build::Target = b.freya_library("app", '
         'entry: "lib/core.frey")\n'
         "\treturn b.graph([a, c])\nend\n",
         "duplicate build target"),
        ("dependency cycle",
         'import std::build from std as build\n'
         "public function targets(b: build::Builder) -> "
         "build::Graph:\n"
         '\tvar a: build::Target = b.freya_library("a", '
         'entry: "lib/core.frey", deps: [":c"])\n'
         '\tvar c: build::Target = b.freya_library("c", '
         'entry: "lib/core.frey", deps: [":a"])\n'
         "\treturn b.graph([a, c])\nend\n",
         "dependency cycle"),
    ]
    for name, source, needle in hostile_cases:
        (project / "build.frey").write_text(source,
                                            encoding="utf-8")
        result = run_long(["build"], cwd=project, env=BUILD_ENV)
        check(f"build.frey hostile {name}",
              result.returncode == 1
              and needle in result.stderr,
              f"rc={result.returncode} err={result.stderr!r}")
    result = run_long(["build", "--backend", "make"],
                      cwd=project, env=BUILD_ENV)
    check("build.frey unknown backend",
          result.returncode == 2
          and "unsupported backend" in result.stderr,
          f"rc={result.returncode} err={result.stderr!r}")

    # build.frey is a standard requirement: bare freya new
    # creates the whole standard project shape in the
    # current directory and it builds; the removed
    # freya pkg init is diagnosed with the migration and
    # scaffolds nothing; a package directory without
    # build.frey is refused by build and by pkg install
    # with the migration path.
    scaffold = work / "scaffold"
    scaffold.mkdir()
    result = run_long(["pkg", "init"], cwd=scaffold,
                      env=BUILD_ENV)
    check("pkg init removed with migration",
          result.returncode == 2
          and "freya new" in result.stderr
          and not (scaffold / "deps.frey").exists()
          and not (scaffold / "build.frey").exists(),
          f"rc={result.returncode} err={result.stderr!r}")
    result = run_long(["new"], cwd=scaffold, env=BUILD_ENV)
    check("freya new bare standard project",
          result.returncode == 0
          and (scaffold / "deps.frey").exists()
          and 'd.package("app"' in (scaffold / "deps.frey")
          .read_text(encoding="utf-8")
          and not (scaffold / "freya.toml").exists()
          and (scaffold / "build.frey").exists()
          and (scaffold / "src" / "main.frey").exists()
          and ".freya-git/"
          not in (scaffold / ".gitignore").read_text(
              encoding="utf-8")
          and "build/"
          in (scaffold / ".gitignore").read_text(
              encoding="utf-8")
          and "vendor/"
          not in (scaffold / ".gitignore").read_text(
              encoding="utf-8"),
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
    result = run_long(["new"], cwd=scaffold, env=BUILD_ENV)
    check("freya new bare refuses existing project",
          result.returncode == 1
          and "already exists" in result.stderr,
          f"rc={result.returncode} err={result.stderr!r}")
    result = run_long(["build", "--backend", "native"],
                      cwd=scaffold, env=BUILD_ENV)
    demo = scaffold / "build" / (
        "app.exe" if os.name == "nt" else "app")
    check("freya new bare project builds",
          result.returncode == 0 and demo.exists(),
          f"rc={result.returncode} err={result.stderr!r}")
    if demo.exists():
        ran = run_process([str(demo)], text=True,
                          encoding="utf-8", errors="replace")
        check("freya new bare project runs",
              ran.returncode == 0
              and ran.stdout == "hello, freya\n",
              f"rc={ran.returncode} out={ran.stdout!r}")
    legacy = work / "legacy"
    legacy.mkdir()
    (legacy / "freya.toml").write_text(
        '[package]\nname = "legacy"\nversion = "0.1.0"\n\n'
        "[dependencies]\n", encoding="utf-8")
    result = run_long(["build"], cwd=legacy, env=BUILD_ENV)
    check("build without build.frey refused",
          result.returncode == 2
          and "build.frey is required" in result.stderr,
          f"rc={result.returncode} err={result.stderr!r}")
    result = run_long(["pkg", "install"], cwd=legacy,
                      env=BUILD_ENV)
    check("pkg install with freya.toml refused",
          result.returncode == 2
          and "freya.toml is not read" in result.stderr,
          f"rc={result.returncode} err={result.stderr!r}")
    # deps.frey is the manifest: pkg add records a path
    # dependency declaratively, install locks it in place
    # (no vendor copy, no store entry), and the build
    # imports it by crate name with no crate declaration
    # in build.frey. A stale lock and a hostile deps file
    # are refused.
    greeter = work / "greeter"
    greeter.mkdir()
    (greeter / "deps.frey").write_text(
        'import std::deps from std as deps\n\n'
        "public function manifest(d: deps::Deps) -> "
        "deps::Manifest:\n"
        '\td.package("greeter", version: "0.2.0")\n'
        "\treturn d.manifest([])\nend\n",
        encoding="utf-8")
    (greeter / "mod.frey").write_text(
        "public function greet() -> string:\n"
        '\treturn "hi"\nend\n', encoding="utf-8")
    result = run_long(
        ["pkg", "add", "greeter", "--path", "../greeter"],
        cwd=scaffold, env=BUILD_ENV)
    check("pkg add records deps.frey dependency",
          result.returncode == 0
          and 'd.path("greeter", "../greeter")'
          in (scaffold / "deps.frey").read_text(
              encoding="utf-8")
          and "greeter\t0.2.0\tpath:../greeter\t-"
          in (scaffold / "freya.lock").read_text(
              encoding="utf-8")
          and "path greeter 0.2.0 -> ../greeter"
          in result.stdout
          and not (scaffold / "vendor").exists(),
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
    (scaffold / "build.frey").write_text(
        "import std::build from std as build\n\n"
        "public function targets(b: build::Builder) "
        "-> build::Graph:\n"
        '\tvar app: build::Target = b.freya_binary("app", '
        'entry: "src/main.frey")\n'
        "\treturn b.graph([app])\nend\n",
        encoding="utf-8")
    (scaffold / "src" / "main.frey").write_text(
        'import greeter from greeter as g\n\n'
        "private function main() -> void:\n"
        "\tprint(g::greet())\nend\n", encoding="utf-8")
    result = run_long(["build", "--backend", "native"],
                      cwd=scaffold, env=BUILD_ENV)
    check("build imports path dependency",
          result.returncode == 0,
          f"rc={result.returncode} err={result.stderr!r}")
    if demo.exists():
        ran = run_process([str(demo)], text=True,
                          encoding="utf-8", errors="replace")
        check("path dependency runs",
              ran.returncode == 0 and ran.stdout == "hi\n",
              f"rc={ran.returncode} out={ran.stdout!r}")
    (scaffold / "freya.lock").write_text(
        "# Generated by freya pkg install. Do not edit.\n",
        encoding="utf-8")
    result = run_long(["build", "--backend", "native"],
                      cwd=scaffold, env=BUILD_ENV)
    check("build with stale lock refused",
          result.returncode == 1
          and "not in freya.lock" in result.stderr,
          f"rc={result.returncode} err={result.stderr!r}")
    result = run_long(["pkg", "install"], cwd=scaffold,
                      env=BUILD_ENV)
    check("pkg install relocks",
          result.returncode == 0
          and "greeter\t0.2.0" in (scaffold / "freya.lock")
          .read_text(encoding="utf-8"),
          f"rc={result.returncode} err={result.stderr!r}")
    hostile = work / "hostile-deps"
    hostile.mkdir()
    (hostile / "deps.frey").write_text(
        'import std::deps from std as deps\n'
        'import std::fs from std as fs\n'
        "public function manifest(d: deps::Deps) -> "
        "deps::Manifest:\n"
        '\td.package("hostile", version: "0.1.0")\n'
        "\treturn d.manifest([])\nend\n",
        encoding="utf-8")
    (hostile / "build.frey").write_text(
        'import std::build from std as build\n'
        "public function targets(b: build::Builder) -> "
        "build::Graph:\n"
        '\tvar app: build::Target = b.freya_binary('
        '"hostile", entry: "main.frey")\n'
        "\treturn b.graph([app])\nend\n",
        encoding="utf-8")
    (hostile / "main.frey").write_text(
        "private function main() -> void:\n\tprint(1)\nend\n",
        encoding="utf-8")
    result = run_long(["pkg", "install"], cwd=hostile,
                      env=BUILD_ENV)
    check("hostile deps.frey refused",
          result.returncode == 1
          and "not allowed in a deps file" in result.stderr,
          f"rc={result.returncode} err={result.stderr!r}")

    # A git dependency may name a subdirectory of the
    # repository: only that directory is installed, into
    # the FreyaPackages store at <name>@<version>, read-only,
    # and the lock records the pin and the tree hash. The
    # fixture package is tests/fixtures/freya_package_repo,
    # committed into a local upstream at two tagged versions
    # so the check needs no network and proves two versions
    # coexist in one store. No vendor directory is created
    # in any consumer. Hostile, missing, and symlinked
    # subdirectories are refused, a tampered store entry is
    # a hash mismatch, and an undeclared import is an error
    # even though the store holds the package.
    store = Path(BUILD_ENV["FREYA_PACKAGES"])
    fixture = (Path(__file__).resolve().parent / "fixtures" /
               "freya_package_repo" / "packages" / "greeter")
    upstream = work / "upstream"
    (upstream / "packages" / "greeter").mkdir(parents=True)
    for name in ("deps.frey", "mod.frey"):
        (upstream / "packages" / "greeter" / name).write_text(
            (fixture / name).read_text(encoding="utf-8"),
            encoding="utf-8")
    (upstream / "outside.txt").write_text(
        "not part of the package\n", encoding="utf-8")
    if os.name != "nt":
        (upstream / "packages" / "link").symlink_to(
            upstream / "packages" / "greeter",
            target_is_directory=True)
    for git_args in (["init", "-b", "main"],
                     ["config", "user.email", "e2e@example.com"],
                     ["config", "user.name", "Freya E2E"],
                     ["add", "-A"],
                     ["commit", "-m", "greeter 0.1.0"],
                     ["tag", "greeter/v0.1.0"]):
        git_result = run_process(
            ["git", *git_args], cwd=upstream, text=True,
            encoding="utf-8", errors="replace")
        check(f"git subdir fixture {' '.join(git_args[:2])}",
              git_result.returncode == 0,
              f"rc={git_result.returncode} "
              f"err={git_result.stderr!r}")
    for name in ("deps.frey", "mod.frey"):
        path = upstream / "packages" / "greeter" / name
        path.write_text(
            path.read_text(encoding="utf-8").replace(
                "0.1.0", "0.2.0"),
            encoding="utf-8")
    for git_args in (["add", "-A"],
                     ["commit", "-m", "greeter 0.2.0"],
                     ["tag", "greeter/v0.2.0"]):
        git_result = run_process(
            ["git", *git_args], cwd=upstream, text=True,
            encoding="utf-8", errors="replace")
        check(f"git subdir fixture v2 {' '.join(git_args[:2])}",
              git_result.returncode == 0,
              f"rc={git_result.returncode} "
              f"err={git_result.stderr!r}")

    def greeter_consumer(name, tag):
        consumer = work / name
        (consumer / "src").mkdir(parents=True)
        (consumer / "deps.frey").write_text(
            'import std::deps from std as deps\n\n'
            "public function manifest(d: deps::Deps) -> "
            "deps::Manifest:\n"
            '\td.package("consumer", version: "0.1.0")\n'
            "\treturn d.manifest([])\nend\n",
            encoding="utf-8")
        (consumer / "build.frey").write_text(
            'import std::build from std as build\n\n'
            "public function targets(b: build::Builder) -> "
            "build::Graph:\n"
            '\tvar app: build::Target = b.freya_binary('
            '"consumer", entry: "src/main.frey")\n'
            "\treturn b.graph([app])\nend\n",
            encoding="utf-8")
        (consumer / "src" / "main.frey").write_text(
            "import greeter from greeter\n\n"
            "private function main() -> void:\n"
            "\tprint(greeter::greet())\nend\n",
            encoding="utf-8")
        return consumer, run_long(
            ["pkg", "add", "greeter", "--git",
             upstream.as_posix(), "--tag", tag,
             "--subdir", "packages/greeter"],
            cwd=consumer, env=BUILD_ENV)

    consumer, result = greeter_consumer(
        "greeter-consumer", "greeter/v0.1.0")
    entry_v1 = store / "greeter@0.1.0"
    check("pkg add git subdir installs only the package",
          result.returncode == 0
          and 'subdir: "packages/greeter"'
          in (consumer / "deps.frey").read_text(
              encoding="utf-8")
          and "#subdir=packages/greeter"
          in (consumer / "freya.lock").read_text(
              encoding="utf-8")
          and "greeter\t0.1.0\tgit:"
          in (consumer / "freya.lock").read_text(
              encoding="utf-8")
          and "\tsha256:"
          in (consumer / "freya.lock").read_text(
              encoding="utf-8")
          and f"installed greeter 0.1.0 -> {entry_v1.as_posix()}"
          in result.stdout.replace("\\", "/")
          and (entry_v1 / "mod.frey").exists()
          and not (entry_v1 / "outside.txt").exists()
          and not (entry_v1 / "packages").exists()
          and not (consumer / "vendor").exists(),
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
    result = run_long(["build", "--backend", "native"],
                      cwd=consumer, env=BUILD_ENV)
    consumer_bin = consumer / "build" / (
        "consumer.exe" if os.name == "nt" else "consumer")
    check("git subdir dependency builds",
          result.returncode == 0 and consumer_bin.exists(),
          f"rc={result.returncode} err={result.stderr!r}")
    if consumer_bin.exists():
        ran = run_process([str(consumer_bin)], text=True,
                          encoding="utf-8", errors="replace")
        check("git subdir dependency runs",
              ran.returncode == 0
              and ran.stdout == "hello, greeter 0.1.0\n",
              f"rc={ran.returncode} out={ran.stdout!r}")
    consumer2, result = greeter_consumer(
        "greeter-consumer-v2", "greeter/v0.2.0")
    entry_v2 = store / "greeter@0.2.0"
    ran_v2 = run_long(["run", "src/main.frey"], cwd=consumer2,
                      env=BUILD_ENV)
    ran_v1 = run_long(["run", "src/main.frey"], cwd=consumer,
                      env=BUILD_ENV)
    check("two versions coexist in the store",
          result.returncode == 0
          and (entry_v1 / "mod.frey").exists()
          and (entry_v2 / "mod.frey").exists()
          and ran_v2.returncode == 0
          and ran_v2.stdout == "hello, greeter 0.2.0\n"
          and ran_v1.returncode == 0
          and ran_v1.stdout == "hello, greeter 0.1.0\n"
          and not (consumer2 / "vendor").exists(),
          f"rc={result.returncode} v1={ran_v1.stdout!r} "
          f"v2={ran_v2.stdout!r} err={result.stderr!r}")
    undeclared = work / "greeter-undeclared"
    (undeclared / "src").mkdir(parents=True)
    (undeclared / "deps.frey").write_text(
        'import std::deps from std as deps\n\n'
        "public function manifest(d: deps::Deps) -> "
        "deps::Manifest:\n"
        '\td.package("undeclared", version: "0.1.0")\n'
        "\treturn d.manifest([])\nend\n",
        encoding="utf-8")
    (undeclared / "build.frey").write_text(
        (consumer / "build.frey").read_text(encoding="utf-8"),
        encoding="utf-8")
    (undeclared / "src" / "main.frey").write_text(
        (consumer / "src" / "main.frey").read_text(
            encoding="utf-8"),
        encoding="utf-8")
    result = run_long(["run", "src/main.frey"], cwd=undeclared,
                      env=BUILD_ENV)
    check("undeclared import refused though store holds it",
          result.returncode != 0
          and "unknown crate 'greeter'" in result.stderr,
          f"rc={result.returncode} err={result.stderr!r}")
    tampered = entry_v1 / "mod.frey"
    original = (tampered.read_text(encoding="utf-8")
                if tampered.exists() else "")
    tampered.chmod(0o644)
    tampered.write_text(original + "// tampered\n",
                        encoding="utf-8")
    result = run_long(["pkg", "install"], cwd=consumer,
                      env=BUILD_ENV)
    check("tampered store entry is a hash mismatch",
          result.returncode != 0
          and "hash mismatch for greeter 0.1.0"
          in result.stderr,
          f"rc={result.returncode} err={result.stderr!r}")
    tampered.write_text(original, encoding="utf-8")
    tampered.chmod(0o444)
    result = run_long(["pkg", "install"], cwd=consumer,
                      env=BUILD_ENV)
    check("restored store entry installs clean",
          result.returncode == 0,
          f"rc={result.returncode} err={result.stderr!r}")
    for label, subdir, needle in (
            ("hostile", "../outside",
             "not a valid package subdirectory"),
            ("absolute", "/etc",
             "not a valid package subdirectory"),
            ("missing", "packages/nope", "does not exist"),
            ("symlinked", "packages/link", "symbolic link")):
        if label == "symlinked" and os.name == "nt":
            continue
        refused = work / f"greeter-{label}"
        refused.mkdir()
        (refused / "deps.frey").write_text(
            'import std::deps from std as deps\n\n'
            "public function manifest(d: deps::Deps) -> "
            "deps::Manifest:\n"
            '\td.package("refused", version: "0.1.0")\n'
            "\tvar greeter: deps::Dependency = d.git("
            f'"greeter", {freya_string_literal(upstream.as_posix())}, '
            f'subdir: {freya_string_literal(subdir)})\n'
            "\treturn d.manifest([greeter])\nend\n",
            encoding="utf-8")
        (refused / "build.frey").write_text(
            (consumer / "build.frey").read_text(
                encoding="utf-8"),
            encoding="utf-8")
        result = run_long(["pkg", "install"], cwd=refused,
                          env=BUILD_ENV)
        check(f"git subdir {label} refused",
              result.returncode != 0
              and needle in result.stderr
              and not (refused / "vendor").exists(),
              f"rc={result.returncode} "
              f"err={result.stderr!r}")
    result = run_long(["new", "fresh"], cwd=work,
                      env=BUILD_ENV)
    check("freya new scaffolds standard project",
          result.returncode == 0
          and (work / "fresh" / "deps.frey").exists()
          and (work / "fresh" / "build.frey").exists()
          and (work / "fresh" / "src" / "main.frey").exists()
          and (work / "fresh" / ".gitignore").exists(),
          f"rc={result.returncode} err={result.stderr!r}")
    result = run_long(["new", "fresh"], cwd=work,
                      env=BUILD_ENV)
    check("freya new refuses existing directory",
          result.returncode == 1
          and "already exists" in result.stderr,
          f"rc={result.returncode} err={result.stderr!r}")
    result = run_long(["new", "a", "b"], cwd=work,
                      env=BUILD_ENV)
    check("freya new refuses extra arguments",
          result.returncode == 2
          and "usage: freya new [name]" in result.stderr
          and not (work / "a").exists(),
          f"rc={result.returncode} err={result.stderr!r}")
    result = run_long(["new", "--help"], cwd=work,
                      env=BUILD_ENV)
    check("freya new refuses option name",
          result.returncode == 2
          and not (work / "--help").exists(),
          f"rc={result.returncode} err={result.stderr!r}")
    result = run_long(["build", "--backend", "native"],
                      cwd=work / "fresh", env=BUILD_ENV)
    fresh = work / "fresh" / "build" / (
        "fresh.exe" if os.name == "nt" else "fresh")
    check("freya new project builds",
          result.returncode == 0 and fresh.exists(),
          f"rc={result.returncode} err={result.stderr!r}")
    result = run_long(["doctor"], cwd=work, env=BUILD_ENV)
    check("freya doctor reports toolchains",
          "C++ compiler" in result.stdout
          and "CMake" in result.stdout
          and "doctor:" in result.stdout,
          f"rc={result.returncode} out={result.stdout!r}")
    # Comprehensive build.frey configuration: jobs, shared
    # cache, hermetic declaration, and daemon mode build
    # natively; the JavaScript backend is diagnosed, not
    # silent.
    config_project = work / "config-project"
    (config_project / "src").mkdir(parents=True)
    (config_project / "src" / "main.frey").write_text(
        "private function main() -> void:\n\tprint(7)\nend\n",
        encoding="utf-8")
    (config_project / "build.frey").write_text(
        'import std::build from std as build\n'
        "public function targets(b: build::Builder) -> "
        "build::Graph:\n"
        "\tb.set_backend(build::Backend::Native)\n"
        "\tb.set_jobs(2)\n"
        '\tb.set_cache_dir("shared-cache")\n'
        "\tb.set_hermetic(true)\n"
        '\tvar app: build::Target = b.freya_binary("app", '
        'entry: "src/main.frey")\n'
        "\treturn b.graph([app])\nend\n",
        encoding="utf-8")
    result = run_long(["build"], cwd=config_project,
                      env=BUILD_ENV)
    check("build.frey config builds with shared cache",
          result.returncode == 0
          and (config_project / "shared-cache").exists(),
          f"rc={result.returncode} err={result.stderr!r}")
    # Shared action cache: two checkouts naming the same
    # root-relative cache directory restore each other's
    # actions with nothing executed, a corrupted blob or
    # entry is a miss that reruns and heals, and concurrent
    # writers publishing the same keys both succeed.
    import shutil as shutil_module
    checkouts = []
    for label in ("checkout-a", "checkout-b"):
        checkout = work / label
        (checkout / "src").mkdir(parents=True)
        (checkout / "src" / "main.frey").write_text(
            "private function main() -> void:\n\tprint(11)\nend\n",
            encoding="utf-8")
        (checkout / "build.frey").write_text(
            'import std::build from std as build\n'
            "public function targets(b: build::Builder) -> "
            "build::Graph:\n"
            "\tb.set_backend(build::Backend::Native)\n"
            '\tb.set_cache_dir("../shared-action-cache")\n'
            '\tvar app: build::Target = b.freya_binary("app", '
            'entry: "src/main.frey")\n'
            "\treturn b.graph([app])\nend\n",
            encoding="utf-8")
        checkouts.append(checkout)
    shared_cache = work / "shared-action-cache"
    result = run_long(["build"], cwd=checkouts[0],
                      env=BUILD_ENV)
    check("shared cache first checkout builds",
          result.returncode == 0
          and (shared_cache / "blobs").is_dir()
          and (shared_cache / "entries").is_dir(),
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
    # The second checkout builds from a foreign working
    # directory: the root-relative cache still resolves to
    # the shared directory, and every action restores.
    result = run_long(
        ["build", "--file", "checkout-b/build.frey"],
        cwd=work, env=BUILD_ENV)
    artifact_b = checkouts[1] / "build" / (
        "app.exe" if os.name == "nt" else "app")
    check("shared cache second checkout restores",
          result.returncode == 0
          and "0 executed" in result.stdout
          and "restored" in result.stdout
          and artifact_b.exists(),
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
    if artifact_b.exists():
        ran = run_process([str(artifact_b)], text=True,
                          encoding="utf-8", errors="replace")
        check("shared cache restored artifact runs",
              ran.returncode == 0 and ran.stdout == "11\n",
              f"rc={ran.returncode} out={ran.stdout!r}")
    blobs = sorted((shared_cache / "blobs").iterdir()) \
        if (shared_cache / "blobs").is_dir() else []
    if blobs:
        blob = blobs[0]
        data = bytearray(blob.read_bytes())
        if data:
            data[0] ^= 0xFF
        blob.write_bytes(bytes(data) + b"corrupt")
    shutil_module.rmtree(checkouts[1] / "build",
                         ignore_errors=True)
    result = run_long(["build"], cwd=checkouts[1],
                      env=BUILD_ENV)
    check("shared cache corrupt blob reruns",
          result.returncode == 0 and artifact_b.exists(),
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
    shutil_module.rmtree(checkouts[1] / "build",
                         ignore_errors=True)
    result = run_long(["build"], cwd=checkouts[1],
                      env=BUILD_ENV)
    check("shared cache healed after corrupt blob",
          result.returncode == 0
          and "0 executed" in result.stdout,
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
    entries = sorted((shared_cache / "entries").iterdir()) \
        if (shared_cache / "entries").is_dir() else []
    if entries:
        entries[0].write_text("not a cache entry\n",
                              encoding="utf-8")
    shutil_module.rmtree(checkouts[1] / "build",
                         ignore_errors=True)
    result = run_long(["build"], cwd=checkouts[1],
                      env=BUILD_ENV)
    check("shared cache corrupt entry reruns",
          result.returncode == 0 and artifact_b.exists(),
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
    shutil_module.rmtree(shared_cache, ignore_errors=True)
    processes = [
        subprocess.Popen(
            [FREYA, "build", "--out-dir",
             f"out-concurrent-{index}"],
            cwd=checkout, env=BUILD_ENV,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            text=True, encoding="utf-8", errors="replace")
        for index, checkout in enumerate(checkouts)
    ]
    concurrent = [process.communicate(timeout=600)
                  for process in processes]
    check("shared cache concurrent writers",
          all(process.returncode == 0
              for process in processes),
          f"rc={[p.returncode for p in processes]} "
          f"out={[c[0] for c in concurrent]!r} "
          f"err={[c[1] for c in concurrent]!r}")
    result = run_long(
        ["build", "--out-dir", "out-after-concurrent"],
        cwd=checkouts[1], env=BUILD_ENV)
    check("shared cache restores after concurrent writers",
          result.returncode == 0
          and "0 executed" in result.stdout,
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
    # Build daemon: set_daemon(true) routes builds through
    # a persistent per-project daemon that caches the
    # prepared graph, sees source and build-file edits,
    # recovers from stale state, exits on idle and on stop,
    # and shuts down when the declaration is removed.
    # --daemon forces it, --no-daemon bypasses it.
    def daemon_project(name, daemon_declared, value):
        project = work / name
        (project / "src").mkdir(parents=True)
        (project / "src" / "main.frey").write_text(
            "private function main() -> void:\n"
            f"\tprint({value})\nend\n",
            encoding="utf-8")
        (project / "build.frey").write_text(
            'import std::build from std as build\n'
            "public function targets(b: build::Builder) -> "
            "build::Graph:\n"
            "\tb.set_backend(build::Backend::Native)\n"
            f"\tb.set_daemon({daemon_declared})\n"
            '\tvar app: build::Target = b.freya_binary("app", '
            'entry: "src/main.frey")\n'
            "\treturn b.graph([app])\nend\n",
            encoding="utf-8")
        return project

    def daemon_status(project):
        return run_long(["daemon", "status"], cwd=project,
                        env=BUILD_ENV)

    def artifact_output(project):
        artifact = project / "build" / (
            "app.exe" if os.name == "nt" else "app")
        if not artifact.exists():
            return None
        ran = run_process([str(artifact)], text=True,
                          encoding="utf-8", errors="replace")
        return ran.stdout if ran.returncode == 0 else None

    daemon_proj = daemon_project("daemon-project", "true", 7)
    result = run_long(["build"], cwd=daemon_proj,
                      env=BUILD_ENV)
    check("daemon first build",
          result.returncode == 0
          and artifact_output(daemon_proj) == "7\n",
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
    result = daemon_status(daemon_proj)
    check("daemon status running",
          result.returncode == 0
          and "build daemon running" in result.stdout,
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
    result = run_long(["build"], cwd=daemon_proj,
                      env=BUILD_ENV)
    check("daemon second build is fresh",
          result.returncode == 0
          and "0 executed" in result.stdout,
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
    (daemon_proj / "src" / "main.frey").write_text(
        "private function main() -> void:\n\tprint(8)\nend\n",
        encoding="utf-8")
    result = run_long(["build"], cwd=daemon_proj,
                      env=BUILD_ENV)
    check("daemon sees source edit",
          result.returncode == 0
          and artifact_output(daemon_proj) == "8\n",
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
    (daemon_proj / "build.frey").write_text(
        'import std::build from std as build\n'
        "public function targets(b: build::Builder) -> "
        "build::Graph:\n"
        "\tb.set_backend(build::Backend::Native)\n"
        "\tb.set_daemon(false)\n"
        '\tvar app: build::Target = b.freya_binary("app", '
        'entry: "src/main.frey")\n'
        "\treturn b.graph([app])\nend\n",
        encoding="utf-8")
    result = run_long(["build"], cwd=daemon_proj,
                      env=BUILD_ENV)
    check("daemon declaration removed builds locally",
          result.returncode == 0
          and artifact_output(daemon_proj) == "8\n",
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
    result = daemon_status(daemon_proj)
    check("daemon shut down after declaration removed",
          result.returncode == 1
          and "no build daemon running" in result.stdout,
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
    # Stale state: garbage state file, no daemon. The next
    # daemon build replaces it and succeeds.
    (daemon_proj / "build.frey").write_text(
        'import std::build from std as build\n'
        "public function targets(b: build::Builder) -> "
        "build::Graph:\n"
        "\tb.set_backend(build::Backend::Native)\n"
        "\tb.set_daemon(true)\n"
        '\tvar app: build::Target = b.freya_binary("app", '
        'entry: "src/main.frey")\n'
        "\treturn b.graph([app])\nend\n",
        encoding="utf-8")
    state_dir = daemon_proj / ".freya-daemon"
    state_dir.mkdir(exist_ok=True)
    (state_dir / "state").write_text(
        "port=1\npid=999999\ntoken=deadbeef\n"
        "version=0.0.0\nexecutable=/nonexistent/freya\n",
        encoding="utf-8")
    result = run_long(["build"], cwd=daemon_proj,
                      env=BUILD_ENV)
    check("daemon stale state recovered",
          result.returncode == 0
          and artifact_output(daemon_proj) == "8\n",
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
    result = run_long(["daemon", "stop"], cwd=daemon_proj,
                      env=BUILD_ENV)
    check("daemon stop",
          result.returncode == 0
          and "build daemon stopped" in result.stdout,
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
    result = daemon_status(daemon_proj)
    check("daemon status after stop",
          result.returncode == 1
          and "no build daemon running" in result.stdout,
          f"rc={result.returncode} out={result.stdout!r}")
    # Idle shutdown: a daemon started with a two-second
    # idle timeout exits on its own.
    result = run_long(
        ["build", "--daemon-idle-seconds", "2"],
        cwd=daemon_proj, env=BUILD_ENV)
    check("daemon idle build",
          result.returncode == 0,
          f"rc={result.returncode} err={result.stderr!r}")
    result = daemon_status(daemon_proj)
    check("daemon running before idle timeout",
          result.returncode == 0,
          f"rc={result.returncode} out={result.stdout!r}")
    time.sleep(4)
    result = daemon_status(daemon_proj)
    check("daemon exited after idle timeout",
          result.returncode == 1
          and "no build daemon running" in result.stdout,
          f"rc={result.returncode} out={result.stdout!r}")
    # --no-daemon bypasses a declared daemon and starts
    # nothing; --daemon forces one for a project that does
    # not declare it, and the next plain build shuts it
    # down again.
    result = run_long(["build", "--no-daemon"],
                      cwd=daemon_proj, env=BUILD_ENV)
    status = daemon_status(daemon_proj)
    check("daemon no-daemon bypass",
          result.returncode == 0 and status.returncode == 1,
          f"rc={result.returncode} "
          f"status={status.returncode} "
          f"err={result.stderr!r}")
    forced = daemon_project("daemon-forced", "false", 9)
    result = run_long(["build", "--daemon"], cwd=forced,
                      env=BUILD_ENV)
    status = daemon_status(forced)
    check("daemon forced by flag",
          result.returncode == 0
          and artifact_output(forced) == "9\n"
          and status.returncode == 0,
          f"rc={result.returncode} "
          f"status={status.returncode} "
          f"err={result.stderr!r}")
    result = run_long(["build"], cwd=forced, env=BUILD_ENV)
    status = daemon_status(forced)
    check("daemon forced daemon shuts down on plain build",
          result.returncode == 0 and status.returncode == 1,
          f"rc={result.returncode} "
          f"status={status.returncode} "
          f"err={result.stderr!r}")
    # Live-streamed daemon output: the executor prints the
    # action line before the action runs, and the action
    # cannot finish until the test releases its gate file,
    # so the line reaching the client while the client
    # process is still running and the gate is still shut
    # proves output streams during the build instead of
    # arriving at completion. The gated action then fails:
    # its captured log and the failure diagnostic reach
    # stderr and the exit status is the build's. A fixed
    # action rebuilds through the same daemon.
    import queue as queue_module
    import threading as threading_module
    stream_proj = work / "daemon-stream-project"
    (stream_proj / "tools").mkdir(parents=True)
    (stream_proj / "tools" / "gate.py").write_text(
        "import os, sys, time\n"
        "print('gate-action-stdout', flush=True)\n"
        "print('gate-action-stderr', file=sys.stderr,\n"
        "      flush=True)\n"
        "deadline = time.time() + 60\n"
        "while not os.path.exists('release-gate'):\n"
        "    if time.time() > deadline:\n"
        "        sys.exit(3)\n"
        "    time.sleep(0.02)\n"
        "sys.exit(7)\n",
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
    stream_proc = subprocess.Popen(
        [FREYA, "build", "--no-hermetic"], cwd=stream_proj,
        env=BUILD_ENV, stdout=subprocess.PIPE,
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
    stream_deadline = time.monotonic() + 20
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
        stream_rc = stream_proc.wait(timeout=60)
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
    result = run_long(["build", "--no-hermetic"],
                      cwd=stream_proj, env=BUILD_ENV)
    stream_output = stream_proj / "generated" / "out.txt"
    check("daemon streamed rebuild succeeds",
          result.returncode == 0
          and "1 executed" in result.stdout
          and stream_output.exists()
          and stream_output.read_text(encoding="utf-8")
          == "streamed\n",
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
    result = run_long(["daemon", "stop"], cwd=stream_proj,
                      env=BUILD_ENV)
    check("daemon streamed project stop",
          result.returncode == 0,
          f"rc={result.returncode} err={result.stderr!r}")
    # The shipped example builds through its daemon and
    # shared cache, twice, and stops cleanly.
    example = work / "example-build-system"
    shutil_module.copytree(EXAMPLES / "build-system",
                           example)
    result = run_long(["build"], cwd=example, env=BUILD_ENV)
    check("example build-system daemon build",
          result.returncode == 0
          and artifact_output(example) == "42\n",
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
    result = run_long(["build"], cwd=example, env=BUILD_ENV)
    check("example build-system daemon rebuild",
          result.returncode == 0
          and "0 executed" in result.stdout,
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
    result = run_long(["daemon", "stop"], cwd=example,
                      env=BUILD_ENV)
    check("example build-system daemon stop",
          result.returncode == 0,
          f"rc={result.returncode} err={result.stderr!r}")
    (config_project / "build.frey").write_text(
        'import std::build from std as build\n'
        "public function targets(b: build::Builder) -> "
        "build::Graph:\n"
        "\tb.set_backend(build::Backend::JavaScript)\n"
        '\tvar app: build::Target = b.freya_binary("app", '
        'entry: "src/main.frey")\n'
        "\treturn b.graph([app])\nend\n",
        encoding="utf-8")
    result = run_long(["build"], cwd=config_project,
                      env=BUILD_ENV)
    check("build.frey javascript backend diagnosed",
          result.returncode == 1
          and "not available" in result.stderr,
          f"rc={result.returncode} err={result.stderr!r}")


    # Hermetic execution: a custom action runs in a staging
    # sandbox with only declared inputs and a scrubbed
    # environment. Reading an undeclared project file
    # fails, naming one in argv fails before anything
    # runs, and --no-hermetic is the explicit opt-out.
    hermetic_project = work / "hermetic-project"
    (hermetic_project / "tools").mkdir(parents=True)
    (hermetic_project / "input.txt").write_text(
        "declared\n", encoding="utf-8")
    (hermetic_project / "secret.txt").write_text(
        "undeclared\n", encoding="utf-8")
    gen_script = (
        "import os, sys\n"
        "data = open(sys.argv[1]).read()\n"
        "leak = os.environ.get('FREYA_LEAK', 'scrubbed')\n"
        "mode = os.environ.get('MODE', 'none')\n"
        "open(sys.argv[2], 'w').write(data + leak + ' ' + mode + '\\n')\n")
    (hermetic_project / "tools" / "gen.py").write_text(
        gen_script, encoding="utf-8")
    # A bare python3 resolves through the hermetic PATH
    # allowlist; sys.executable under Bazel names a
    # runfiles interpreter whose libraries the sandbox
    # rightly does not stage. Windows has no Landlock
    # confinement and python3 may be a store stub, so it
    # keeps the running interpreter.
    python_literal = freya_string_literal(
        sys.executable if os.name == "nt" else "python3")
    hermetic_build = (
        'import std::build from std as build\n'
        "public function targets(b: build::Builder) -> "
        "build::Graph:\n"
        "\tb.set_backend(build::Backend::Native)\n"
        "\tvar gen: build::Target = b.custom_action(\"gen\", "
        f"argv: [{python_literal}, \"tools/gen.py\", "
        '\"@input1@\", \"@output0@\"], '
        'inputs: ["tools/gen.py", "input.txt"], '
        'outputs: ["generated/out.txt"], '
        'env: ["MODE=fast"])\n'
        "\treturn b.graph([gen])\nend\n")
    (hermetic_project / "build.frey").write_text(
        hermetic_build, encoding="utf-8")
    leak_env = dict(BUILD_ENV)
    leak_env["FREYA_LEAK"] = "leaked"
    result = run_long(["build"], cwd=hermetic_project,
                      env=leak_env)
    generated = hermetic_project / "generated" / "out.txt"
    check("hermetic custom action scrubs environment",
          result.returncode == 0 and generated.exists()
          and generated.read_text(encoding="utf-8")
          == "declared\nscrubbed fast\n",
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
    (hermetic_project / "tools" / "gen.py").write_text(
        "import sys\n"
        "data = open('secret.txt').read()\n"
        "open(sys.argv[2], 'w').write(data)\n",
        encoding="utf-8")
    if generated.exists():
        generated.unlink()
    result = run_long(["build"], cwd=hermetic_project,
                      env=leak_env)
    check("hermetic undeclared read fails",
          result.returncode != 0 and not generated.exists(),
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
    result = run_long(["build", "--no-hermetic"],
                      cwd=hermetic_project, env=leak_env)
    check("no-hermetic opt-out reads project files",
          result.returncode == 0 and generated.exists()
          and generated.read_text(encoding="utf-8")
          == "undeclared\n",
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
    (hermetic_project / "build.frey").write_text(
        hermetic_build.replace('"@input1@"',
                               '"secret.txt"'),
        encoding="utf-8")
    result = run_long(["build"], cwd=hermetic_project,
                      env=leak_env)
    check("hermetic undeclared argv path refused",
          result.returncode == 1
          and "undeclared project file secret.txt"
          in result.stderr,
          f"rc={result.returncode} err={result.stderr!r}")

    # Remote cache: an HTTP content-addressed cache with
    # explicit bearer auth. A second checkout restores
    # verified outputs, a poisoned entry is a diagnostic
    # and a miss, and an unreachable cache fails open to
    # a local build.
    import http.server
    import shutil as shutil_module
    import threading as threading_module
    cache_entries = {}
    cache_auth = []

    class CacheHandler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            cache_auth.append(
                self.headers.get("Authorization"))
            body = cache_entries.get(self.path)
            if body is None:
                self.send_response(404)
                self.end_headers()
                return
            self.send_response(200)
            self.send_header("Content-Length",
                             str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def do_PUT(self):
            cache_auth.append(
                self.headers.get("Authorization"))
            length = int(self.headers.get(
                "Content-Length", "0"))
            cache_entries[self.path] = self.rfile.read(length)
            self.send_response(201)
            self.end_headers()

        def log_message(self, *args):
            pass

    cache_server = http.server.ThreadingHTTPServer(
        ("127.0.0.1", 0), CacheHandler)
    cache_thread = threading_module.Thread(
        target=cache_server.serve_forever, daemon=True)
    cache_thread.start()
    cache_url = ("http://127.0.0.1:"
                 + str(cache_server.server_address[1]))
    remote_project = work / "remote-project"
    (remote_project / "src").mkdir(parents=True)
    (remote_project / "src" / "main.frey").write_text(
        "private function main() -> void:\n\tprint(7)\nend\n",
        encoding="utf-8")
    (remote_project / "build.frey").write_text(
        'import std::build from std as build\n'
        "public function targets(b: build::Builder) -> "
        "build::Graph:\n"
        "\tb.set_backend(build::Backend::Native)\n"
        '\tvar app: build::Target = b.freya_binary("app", '
        'entry: "src/main.frey")\n'
        "\treturn b.graph([app])\nend\n",
        encoding="utf-8")
    remote_env = dict(BUILD_ENV)
    remote_env["FREYA_CACHE_TOKEN"] = "test-token"
    remote_args = ["build", "--remote-cache", cache_url,
                   "--remote-cache-auth-env",
                   "FREYA_CACHE_TOKEN"]
    result = run_long(remote_args, cwd=remote_project,
                      env=remote_env)
    remote_artifact = remote_project / "build" / (
        "app.exe" if os.name == "nt" else "app")
    check("remote cache stores with bearer auth",
          result.returncode == 0
          and len(cache_entries) > 0
          and all(path.startswith("/freya-cache/v1/")
                  for path in cache_entries)
          and cache_auth
          and all(value == "Bearer test-token"
                  for value in cache_auth)
          and "remote stored" in result.stdout,
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r} entries={len(cache_entries)}")
    shutil_module.rmtree(remote_project / "build")
    result = run_long(remote_args, cwd=remote_project,
                      env=remote_env)
    ran = run_process([str(remote_artifact)], text=True,
                      encoding="utf-8", errors="replace") \
        if remote_artifact.exists() else None
    check("remote cache restores verified outputs",
          result.returncode == 0
          and "remote restored" in result.stdout
          and "0 executed" in result.stdout
          and ran is not None and ran.stdout == "7\n",
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
    poisoned_path = sorted(cache_entries)[0]
    poisoned = bytearray(cache_entries[poisoned_path])
    poisoned[len(poisoned) // 2] ^= 1
    cache_entries[poisoned_path] = bytes(poisoned)
    shutil_module.rmtree(remote_project / "build")
    result = run_long(remote_args, cwd=remote_project,
                      env=remote_env)
    ran = run_process([str(remote_artifact)], text=True,
                      encoding="utf-8", errors="replace") \
        if remote_artifact.exists() else None
    check("poisoned remote entry is a miss, not a hit",
          result.returncode == 0
          and "failed verification" in result.stderr
          and ran is not None and ran.stdout == "7\n",
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
    cache_server.shutdown()
    # Drop only the local cache and artifact: the link
    # action must consult the remote cache, fail open,
    # and relink locally.
    shutil_module.rmtree(remote_project / "build"
                         / ".freya-cache")
    remote_artifact.unlink()
    result = run_long(remote_args, cwd=remote_project,
                      env=remote_env)
    check("unreachable remote cache fails open",
          result.returncode == 0
          and "warning: remote cache" in result.stderr
          and remote_artifact.exists(),
          f"rc={result.returncode} out={result.stdout!r} "
          f"err={result.stderr!r}")
    no_auth_env = dict(BUILD_ENV)
    no_auth_env.pop("FREYA_CACHE_TOKEN", None)
    shutil_module.rmtree(remote_project / "build"
                         / ".freya-cache")
    remote_artifact.unlink()
    result = run_long(remote_args, cwd=remote_project,
                      env=no_auth_env)
    check("missing remote auth variable fails open",
          result.returncode == 0
          and "FREYA_CACHE_TOKEN is not set" in result.stderr
          and remote_artifact.exists(),
          f"rc={result.returncode} err={result.stderr!r}")

    # Remote execution: a real worker process executes
    # hermetic actions dispatched to the explicitly
    # declared address. The worker log and the client
    # "remote <action> via <address>" lines are the
    # evidence the action ran there; a missing token, a
    # killed worker, a hostile output path, and an
    # oversized frame each fall back to local execution
    # with a diagnostic naming the worker.
    import socket as socket_module
    worker_env = dict(BUILD_ENV)
    worker_env["FREYA_WORKER_TOKEN"] = "worker-secret"
    worker_process = subprocess.Popen(
        [FREYA, "build-worker", "--listen", "127.0.0.1:0",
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
    deadline = time.time() + 30
    while time.time() < deadline and worker_address is None:
        for line in worker_lines:
            match = re.search(r"listening on (127\.0\.0\.1:\d+)",
                              line)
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
            f'\"gen\", argv: [{python_literal}, '
            '\"tools/gen.py\", \"@input1@\", '
            '\"@output0@\"], '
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

    if worker_address is not None:
        (worker_project / "build.frey").write_text(
            worker_build_file(worker_address),
            encoding="utf-8")
        result = run_long(["build"], cwd=worker_project,
                          env=worker_env)
        generated = worker_project / "generated" / "out.txt"
        deadline = time.time() + 10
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
              f"rc={result.returncode} out={result.stdout!r} "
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
            "public function targets(b: build::Builder) -> "
            "build::Graph:\n"
            "\tb.set_backend(build::Backend::Native)\n"
            '\tvar app: build::Target = b.freya_binary('
            '"app", entry: "src/main.frey")\n'
            "\treturn b.graph([app])\nend\n",
            encoding="utf-8")
        result = run_long(
            ["build", "--remote-worker", worker_address,
             "--remote-worker-auth-env",
             "FREYA_WORKER_TOKEN"],
            cwd=worker_binary, env=worker_env)
        worker_artifact = worker_binary / "build" / (
            "app.exe" if os.name == "nt" else "app")
        ran = run_process([str(worker_artifact)], text=True,
                          encoding="utf-8",
                          errors="replace") \
            if worker_artifact.exists() else None
        check("binary actions execute on the worker",
              result.returncode == 0
              and "remote codegen:app via " in result.stdout
              and "remote link:app via " in result.stdout
              and ran is not None and ran.stdout == "9\n",
              f"rc={result.returncode} out={result.stdout!r} "
              f"err={result.stderr!r}")

        # --no-remote-worker disables the declaration for
        # one invocation, silently and locally.
        generated = clear_worker_project()
        result = run_long(["build", "--no-remote-worker"],
                          cwd=worker_project, env=worker_env)
        check("no-remote-worker builds locally",
              result.returncode == 0
              and generated.exists()
              and "remote custom:gen" not in result.stdout
              and "remote worker" not in result.stderr,
              f"rc={result.returncode} out={result.stdout!r} "
              f"err={result.stderr!r}")

        # A missing token is a diagnostic naming the
        # variable and a local execution.
        generated = clear_worker_project()
        no_token_env = dict(BUILD_ENV)
        no_token_env.pop("FREYA_WORKER_TOKEN", None)
        result = run_long(["build"], cwd=worker_project,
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
              f"rc={result.returncode} out={result.stdout!r} "
              f"err={result.stderr!r}")

        # A killed worker refuses the connection: the
        # same fallback, naming the worker.
        worker_process.terminate()
        worker_process.wait(timeout=30)
        generated = clear_worker_project()
        result = run_long(["build"], cwd=worker_project,
                          env=worker_env)
        check("killed worker falls back locally",
              result.returncode == 0
              and generated.exists()
              and generated.read_text(encoding="utf-8")
              == "declared\nremote\n"
              and f"remote worker {worker_address}"
              in result.stderr
              and "executing locally" in result.stderr,
              f"rc={result.returncode} out={result.stdout!r} "
              f"err={result.stderr!r}")
    if worker_process.poll() is None:
        worker_process.terminate()
        worker_process.wait(timeout=30)

    # Hostile and oversized worker responses are
    # rejected before any byte is trusted: the build
    # falls back locally and nothing escapes the tree.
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

    import hashlib as hashlib_module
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
    result = run_long(["build"], cwd=worker_project,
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
    result = run_long(["build"], cwd=worker_project,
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


if failures:
    print(f"e2e: {checks - len(failures)}/{checks} passed")
    for failure in failures:
        print("FAIL", failure)
    sys.exit(1)
print(f"e2e: {checks}/{checks} passed")
