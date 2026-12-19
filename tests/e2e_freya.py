#!/usr/bin/env python3
"""End-to-end tests driving the real freya binary."""

import os
import subprocess
import sys
import tempfile
from pathlib import Path

FREYA = sys.argv[1]
EXAMPLES = Path(sys.argv[2])
failures = []
checks = 0


def run(args, **kwargs):
    return subprocess.run([FREYA, *args], capture_output=True, text=True, errors="replace",
                          timeout=30, **kwargs)


def check(name, condition, detail=""):
    global checks
    checks += 1
    if not condition:
        failures.append(f"{name}: {detail}")


def program(source, command="run"):
    with tempfile.NamedTemporaryFile("w", suffix=".frey",
                                     delete=False) as handle:
        handle.write(source)
        path = handle.name
    return run([command, path])


# Examples run with exact output.
for name, expected in [("hello.frey", "hello, freya\n"),
                       ("fib.frey", "6765\n"),
                       ("structs.frey", "10\n")]:
    result = run(["run", str(EXAMPLES / name)])
    check(f"example {name}", result.returncode == 0
          and result.stdout == expected,
          f"rc={result.returncode} out={result.stdout!r} err={result.stderr!r}")
    result = run(["check", str(EXAMPLES / name)])
    check(f"check {name}", result.returncode == 0 and result.stdout == "",
          f"rc={result.returncode} err={result.stderr!r}")

# Type error blocks execution entirely.
result = program(
    "function main() -> void:\n"
    "\tprint(\"before\")\n"
    "\tlet x: int = \"nope\"\n"
    "end\n")
check("type error blocks execution",
      result.returncode == 1 and result.stdout == ""
      and "expected int, found string" in result.stderr,
      f"rc={result.returncode} out={result.stdout!r} err={result.stderr!r}")

# Runtime errors carry a location and exit nonzero.
result = program("function main() -> void:\n\tprint(1 / 0)\nend\n")
check("division by zero",
      result.returncode == 1 and ":2:" in result.stderr
      and "division by zero" in result.stderr,
      f"rc={result.returncode} err={result.stderr!r}")

result = program(
    "function f(n: int) -> int:\n\treturn f(n + 1)\nend\n"
    "function main() -> void:\n\tprint(f(0))\nend\n")
check("recursion limit",
      result.returncode == 1 and "recursion limit" in result.stderr,
      f"rc={result.returncode} err={result.stderr!r}")

# Long allocation churn stays bounded under reference counting.
result = program(
    "struct Bag:\n"
    "\tname: string\n"
    "\titems: string[]\n"
    "end\n"
    "function main() -> void:\n"
    "\tvar bag: Bag = Bag { name: \"\", items: [] }\n"
    "\tfor i: int in 0..1000000:\n"
    "\t\tlet s: string = \"fre\" + \"ya\"\n"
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
        "struct Node:\n"
        "\titems: Node[]\n"
        "\tvalue: int\n"
        "end\n"
        "function main() -> void:\n"
        "\tvar total: int = 0\n"
        f"\tfor i: int in 0..{iterations}:\n"
        "\t\tvar nodes: Node[] = [Node { items: [], value: i }]\n"
        "\t\tnodes[0].items = nodes\n"
        "\t\ttotal = total + nodes[0].items[0].value\n"
        "\tend\n"
        "\tprint(total)\n"
        "end\n")
    with tempfile.NamedTemporaryFile("w", suffix=".frey",
                                     delete=False) as handle:
        handle.write(source)
        path = handle.name
    pid = os.fork()
    if pid == 0:
        out = os.open(path + ".out", os.O_WRONLY | os.O_CREAT | os.O_TRUNC)
        os.dup2(out, 1)
        os.execv(FREYA if os.path.isabs(FREYA) else os.path.abspath(FREYA),
                 [FREYA, "run", path])
    _, status, usage = os.wait4(pid, 0)
    output = Path(path + ".out").read_text()
    return os.waitstatus_to_exitcode(status), output, usage.ru_maxrss

rc_small, out_small, rss_small = cycle_churn(100000)
rc_large, out_large, rss_large = cycle_churn(1000000)
check("cycle churn 100k", rc_small == 0 and out_small == "4999950000\n",
      f"rc={rc_small} out={out_small!r}")
check("cycle churn 1M", rc_large == 0 and out_large == "499999500000\n",
      f"rc={rc_large} out={out_large!r}")
# ru_maxrss is KiB on Linux. Allow generous slack for allocator noise;
# an uncollected cycle per iteration would grow by tens of megabytes.
# AddressSanitizer quarantine inflates RSS in proportion to allocation
# volume, so the flatness assertion only applies to normal builds.
is_asan = b"__asan_init" in Path(FREYA).read_bytes()
if not is_asan:
    check("cycle churn RSS flat", rss_large <= rss_small + 4096,
          f"rss 100k={rss_small} KiB 1M={rss_large} KiB")
print(f"cycle churn peak RSS: 100k={rss_small} KiB 1M={rss_large} KiB")

# main returning int sets the exit status.
result = program("function main() -> int:\n\treturn 7\nend\n")
check("main int exit", result.returncode == 7, f"rc={result.returncode}")

# Disassembly is deterministic and names the compiled functions.
result = run(["disasm", str(EXAMPLES / "fib.frey")])
check("disasm fib", result.returncode == 0
      and "function fib/1" in result.stdout
      and "CALL" in result.stdout
      and "function main/0" in result.stdout,
      f"rc={result.returncode} out={result.stdout!r} err={result.stderr!r}")

# CLI contract.
result = run(["--version"])
check("version", result.returncode == 0
      and result.stdout == "freya 0.1.0\n", repr(result.stdout))
result = run(["run", "/nonexistent/nope.frey"])
check("missing file", result.returncode == 2
      and "cannot read" in result.stderr, f"rc={result.returncode}")
result = run(["bogus", "x.frey"])
check("unknown command", result.returncode == 2, f"rc={result.returncode}")
result = run([])
check("no arguments", result.returncode == 2, f"rc={result.returncode}")

# Hostile source through the real binary.
with tempfile.NamedTemporaryFile("wb", suffix=".frey", delete=False) as handle:
    handle.write(b"function main() -> void:\n\tprint(1)\nend\n\x00\xff")
    hostile = handle.name
result = run(["run", hostile])
check("hostile bytes", result.returncode == 1 and result.stdout == "",
      f"rc={result.returncode} out={result.stdout!r}")

if failures:
    print(f"e2e: {checks - len(failures)}/{checks} passed")
    for failure in failures:
        print("FAIL", failure)
    sys.exit(1)
print(f"e2e: {checks}/{checks} passed")
