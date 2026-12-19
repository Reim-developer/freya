#!/usr/bin/env python3
"""End-to-end tests driving the real freya binary."""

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

# main returning int sets the exit status.
result = program("function main() -> int:\n\treturn 7\nend\n")
check("main int exit", result.returncode == 7, f"rc={result.returncode}")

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
