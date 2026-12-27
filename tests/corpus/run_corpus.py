#!/usr/bin/env python3
"""Run every generated corpus program with the real binary.

Usage: run_corpus.py <freya-binary> <corpus-dir> [shard/count]

Each program states its expected outcome on its first line.
Programs run in parallel; a program that disagrees with its
stated outcome, times out, or crashes fails the run with
the program path and both outcomes named.
"""

import os
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

EXPECTED_PROGRAMS = 28000
TIMEOUT_SECONDS = 10


def expected(path):
    first = path.read_text(encoding="utf-8").split("\n", 1)[0]
    if first.startswith("// expect-output: "):
        raw = first[len("// expect-output: "):]
        return ("output",
                raw.replace("\\n", "\n").replace("\\\\", "\\"))
    if first.startswith("// expect-error: "):
        return ("error", first[len("// expect-error: "):])
    return ("invalid", first)


def run_one(job):
    freya, path, env = job
    kind, want = expected(path)
    if kind == "invalid":
        return (path, f"missing expected outcome: {want}")
    try:
        done = subprocess.run(
            [freya, "run", str(path)], capture_output=True,
            text=True, timeout=TIMEOUT_SECONDS, env=env)
    except subprocess.TimeoutExpired:
        return (path, f"timed out after {TIMEOUT_SECONDS}s")
    if kind == "output":
        if done.returncode != 0:
            return (path, f"exit {done.returncode}, "
                          f"stderr: {done.stderr[:400]}")
        if done.stdout != want:
            return (path, f"stdout {done.stdout!r} "
                          f"!= expected {want!r}")
        return None
    if done.returncode == 0:
        return (path, f"expected error containing {want!r}, "
                      f"ran clean with stdout {done.stdout!r}")
    if want not in done.stderr:
        return (path, f"stderr does not contain {want!r}: "
                      f"{done.stderr[:400]}")
    return None


def main():
    freya = sys.argv[1]
    root = Path(sys.argv[2])
    shard = 0
    shards = 1
    if len(sys.argv) > 3:
        shard_text, shards_text = sys.argv[3].split("/")
        shard = int(shard_text)
        shards = int(shards_text)
    programs = sorted(root.rglob("*.frey"))
    if len(programs) != EXPECTED_PROGRAMS:
        print(f"corpus holds {len(programs)} programs, "
              f"expected {EXPECTED_PROGRAMS}")
        return 1
    selected = [path for index, path in enumerate(programs)
                if index % shards == shard]
    env = dict(os.environ)
    std = root.parent.parent / "std"
    if std.is_dir():
        env.setdefault("FREYA_STD", str(std))
    jobs = [(freya, path, env) for path in selected]
    failures = []
    with ThreadPoolExecutor(max_workers=16) as pool:
        for result in pool.map(run_one, jobs):
            if result is not None:
                failures.append(result)
    for path, detail in failures[:20]:
        print(f"FAIL {path}: {detail}")
    print(f"corpus shard {shard}/{shards}: "
          f"{len(selected) - len(failures)}/{len(selected)} "
          f"programs match their expected outcome")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
