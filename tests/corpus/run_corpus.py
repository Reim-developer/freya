#!/usr/bin/env python3
"""Run a deterministic shard of the combinatorial corpus.

Usage:
    run_corpus.py <freya-binary> <corpus-runner-binary>
        [--count N] [--start N] [--workers N]
        [--family NAME] [--no-special]

The generated space is defined by generate_corpus.py: tens
of millions of cases addressed by global integer id, never
committed as files. The default shard is stratified: the
count is split evenly across the eight families, each
family contributing cases from --start onward, so a small
CI shard still exercises every family and, through the
generator permutation, spreads across every axis. With
--family, --start and --count address one family's raw
range instead, which is how a local tens-of-millions run
is driven.

Generated cases run in process through corpus_runner,
which executes each case twice, once with the JIT forced
on and once with it off, and compares both against the
generator oracle and against each other. The special
families (live asynchronous programs, real foreign calls,
and the multi-package fixture) run through the shipped
binary because they exercise process-level behavior.

A failure names the case id; regenerate the exact program
with: generate_corpus.py --case <id>
"""

import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import generate_corpus as gen  # noqa: E402

TIMEOUT_SECONDS = 30


class Case:
    def __init__(self, case_id, kind, expected, source):
        self.case_id = case_id
        self.kind = kind
        self.expected = expected
        self.source = source


def family_offset(name):
    offset = 0
    for family, sizes, _ in gen.FAMILIES:
        if family == name:
            return offset
        offset += gen.family_space(sizes)
    raise KeyError(name)


def batch_bytes(cases):
    out = bytearray()
    for case in cases:
        expected = case.expected.encode("utf-8")
        source = case.source.encode("utf-8")
        header = (f"CASE {case.case_id} {case.kind} "
                  f"{len(expected)} {len(source)}\n")
        out += header.encode("ascii")
        out += expected
        out += source
    return bytes(out)


def run_batch(job):
    runner, cases = job
    if not cases:
        return (0, "")
    done = subprocess.run(
        [runner], input=batch_bytes(cases),
        capture_output=True, timeout=3600)
    text = done.stdout.decode("utf-8", "replace")
    if done.returncode != 0:
        return (len(cases),
                text + done.stderr.decode("utf-8", "replace"))
    return (len(cases), "")


def materialize(job):
    runner, family, start, count = job
    offset = family_offset(family)
    cases = []
    for i in range(start, start + count):
        case_id, source, kind, expected = gen.generate(
            offset + i)
        cases.append(Case(case_id, kind, expected, source))
    return run_batch((runner, cases))


def run_generated(runner, ranges, workers):
    """ranges: list of (family, start, count)."""
    jobs = []
    total = 0
    for family, start, count in ranges:
        if count <= 0:
            continue
        total += count
        chunk = max(1, min(20000, count // (workers * 4)))
        pos = start
        while pos < start + count:
            take = min(chunk, start + count - pos)
            jobs.append((family, pos, take))
            pos += take

    failures = []
    with ProcessPoolExecutor(max_workers=workers) as pool:
        for _, failure in pool.map(
                materialize,
                [(runner,) + job for job in jobs]):
            if failure:
                failures.append(failure)
    return total, failures


def run_binary_case(freya, case, env, cwd=None):
    with tempfile.NamedTemporaryFile(
            "w", suffix=".frey", delete=False,
            encoding="utf-8") as handle:
        handle.write(case.source)
        path = handle.name
    try:
        done = subprocess.run(
            [freya, "run", path], capture_output=True,
            timeout=TIMEOUT_SECONDS, env=env, cwd=cwd)
    except subprocess.TimeoutExpired:
        return f"{case.case_id}: timeout"
    finally:
        os.unlink(path)
    stdout = done.stdout.decode("utf-8", "replace")
    stderr = done.stderr.decode("utf-8", "replace")
    if case.kind == "output":
        if done.returncode != 0 or stdout != case.expected:
            return (f"{case.case_id}: exit {done.returncode}, "
                    f"stdout {stdout!r}, expected "
                    f"{case.expected!r}, stderr {stderr!r}")
    else:
        if done.returncode == 0 or case.expected not in stderr:
            return (f"{case.case_id}: exit {done.returncode}, "
                    f"stderr {stderr!r}, expected substring "
                    f"{case.expected!r}")
    return ""


def package_cases():
    """Entry variants over the alpha/beta fixture: the app
    path-depends on alpha, alpha path-depends on beta, and
    alpha::value() is 42 through the transitive chain."""
    variants = [
        ("print(alpha::value())", "42\n"),
        ("print(alpha::value() + 1)", "43\n"),
        ("print(alpha::value() * 2)", "84\n"),
        ("VARIABLE xs: ARRAY OF integer = ARRAY "
         "alpha::value(), 1 END\n\tprint(xs AT 0 + xs AT 1)",
         "43\n"),
        ("VARIABLE picked: integer = CHOOSE 1 WHEN "
         "alpha::value() EQUAL 42 OTHERWISE 0\nprint(picked)",
         "1\n"),
        ("VARIABLE ch: Channel OF integer = NEW Channel "
         "OF integer(capacity: 1)\n\tch.send(alpha::value())"
         "\n\tVARIABLE received: integer = ch.recv() "
         "OTHERWISE ABSENT\n\tprint(received)", "42\n"),
        ("print(alpha::value() GREATER THAN 41 AND "
         "alpha::value() LESS THAN 43)", "true\n"),
        ("MUTABLE VARIABLE total: integer = 0\n"
         "\tFOR i: integer IN 0..3:\n"
         "\t\tBIND total + alpha::value() TO total\n"
         "\tEND\n\tprint(total)", "126\n"),
    ]
    cases = []
    for index, (body, expected) in enumerate(variants):
        source = ("IMPORT alpha FROM alpha\n\n"
                  "PRIVATE FUNCTION main() RETURNS void:\n\t"
                  + body + "\nEND FUNCTION main\n")
        cases.append(Case(f"package-{index}", "output",
                              expected, source))
    return cases


def run_packages(freya, env):
    fixture = (Path(__file__).resolve().parent
               / "fixtures" / "packages")
    failures = []
    cases = package_cases()
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp) / "packages"
        shutil.copytree(fixture, root)
        app = root / "app"
        run_env = dict(env)
        run_env["FREYA_PACKAGES"] = str(Path(tmp) / "store")
        install = subprocess.run(
            [freya, "pkg", "install"], capture_output=True,
            timeout=TIMEOUT_SECONDS, env=run_env, cwd=app)
        if install.returncode != 0:
            return len(cases), [
                "package install failed: "
                + install.stderr.decode("utf-8", "replace")
                + install.stdout.decode("utf-8", "replace")]
        for case in cases:
            entry = app / "main.frey"
            entry.write_text(case.source, encoding="utf-8")
            try:
                done = subprocess.run(
                    [freya, "run", "main.frey"],
                    capture_output=True,
                    timeout=TIMEOUT_SECONDS, env=run_env,
                    cwd=app)
            except subprocess.TimeoutExpired:
                failures.append(f"{case.case_id}: timeout")
                continue
            stdout = done.stdout.decode("utf-8", "replace")
            if done.returncode != 0 or stdout != case.expected:
                failures.append(
                    f"{case.case_id}: exit {done.returncode}, "
                    f"stdout {stdout!r}, expected "
                    f"{case.expected!r}, stderr "
                    f"{done.stderr.decode('utf-8', 'replace')!r}")
    return len(cases), failures


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("freya")
    parser.add_argument("runner")
    parser.add_argument("--count", type=int, default=60000)
    parser.add_argument("--start", type=int, default=0)
    parser.add_argument("--workers", type=int, default=4)
    parser.add_argument("--family", default=None)
    parser.add_argument("--no-special", action="store_true")
    args = parser.parse_args()

    freya = str(Path(args.freya).resolve())
    runner = str(Path(args.runner).resolve())
    env = dict(os.environ)
    std = Path(__file__).resolve().parents[2] / "std"
    if std.is_dir():
        env.setdefault("FREYA_STD", str(std))

    if args.family:
        ranges = [(args.family, args.start, args.count)]
    else:
        per = args.count // len(gen.FAMILIES)
        ranges = []
        for name, sizes, _ in gen.FAMILIES:
            space = gen.family_space(sizes)
            take = min(per, space - args.start)
            ranges.append((name, args.start, max(0, take)))
    total, failures = run_generated(runner, ranges,
                                    args.workers)
    for family, start, count in ranges:
        print(f"corpus {family}: {count} cases from {start}")
    print(f"corpus generated: {total} cases, differential "
          f"VM/JIT")
    if not args.no_special:
        special = [Case(case_id, "output", expected, source)
                   for case_id, source, expected in
                   gen.asynchronous_cases()
                   + gen.ffi_cases()]
        for case in special:
            failure = run_binary_case(freya, case, env)
            if failure:
                failures.append(failure)
        print(f"corpus special: {len(special)} asynchronous "
              f"and foreign cases through the binary")
        count, package_failures = run_packages(freya, env)
        failures.extend(package_failures)
        print(f"corpus packages: {count} multi-package cases "
              f"through the binary")
        total += len(special) + count
    if failures:
        for failure in failures[:20]:
            print(failure)
        print(f"corpus FAILED: {len(failures)} failing "
              f"batch(es) or case(s) of {total}")
        return 1
    print(f"corpus passed: {total} cases")
    return 0


if __name__ == "__main__":
    sys.exit(main())
