#!/usr/bin/env python3
"""Build-system benchmark: native executor vs CMake and Bazel.

One sample Freya project (a library, a binary, and four
modules) is built clean, rebuilt as a no-op, and rebuilt
after a one-module edit, with each backend on the same
machine in the same session. Times are wall-clock medians
of the requested repetitions; the script prints the exact
tool versions and reports a backend as unavailable rather
than estimating it when its tool is missing or fails.

Usage:
    python3 benchmarks/build_system.py --freya bazel-bin/freya
    python3 benchmarks/build_system.py --freya bazel-bin/freya --runs 5

CMake uses the Ninja generator when ninja is on PATH and
the default generator otherwise, and says which. Bazel
builds the generated workspace; its clean step is
`bazel clean` in that workspace.
"""

import argparse
import shutil
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path


def write_project(root: Path) -> None:
    (root / "src").mkdir(parents=True)
    (root / "lib").mkdir()
    (root / "lib" / "core.frey").write_text(
        "public function base() -> int:\n\treturn 1\nend\n",
        encoding="utf-8")
    for index in range(4):
        previous = "core::base()" if index == 0 else \
            f"m{index - 1}::value()"
        import_line = 'import core from core\n' \
            if index == 0 else f'import m{index - 1} from m{index - 1}\n'
        (root / "src" / f"m{index}.frey").write_text(
            import_line
            + "public function value() -> int:\n"
            + f"\treturn {previous} + {index + 1}\nend\n",
            encoding="utf-8")
    (root / "src" / "main.frey").write_text(
        'import m3 from m3\n'
        "private function main() -> void:\n"
        "\tprint(m3::value())\nend\n",
        encoding="utf-8")
    (root / "build.frey").write_text(
        'import std::build from std as build\n'
        "public function targets(b: build::Builder) -> "
        "build::Graph:\n"
        "\tb.set_backend(build::Backend::Native)\n"
        '\tb.crate("core", root: "lib/core.frey")\n'
        '\tb.crate("m0", root: "src/m0.frey")\n'
        '\tb.crate("m1", root: "src/m1.frey")\n'
        '\tb.crate("m2", root: "src/m2.frey")\n'
        '\tb.crate("m3", root: "src/m3.frey")\n'
        '\tvar core: build::Target = b.freya_library("core", '
        'entry: "lib/core.frey")\n'
        '\tvar app: build::Target = b.freya_binary("app", '
        'entry: "src/main.frey", deps: [":core"], '
        'srcs: ["src/m0.frey", "src/m1.frey", "src/m2.frey", '
        '"src/m3.frey"])\n'
        "\treturn b.graph([core, app])\nend\n",
        encoding="utf-8")


def edit_module(root: Path, value: int) -> None:
    (root / "src" / "m1.frey").write_text(
        'import m0 from m0\n'
        "public function value() -> int:\n"
        f"\treturn m0::value() + {value}\nend\n",
        encoding="utf-8")


def run(argv, cwd):
    started = time.perf_counter()
    result = subprocess.run(argv, cwd=cwd, capture_output=True,
                            text=True, encoding="utf-8",
                            errors="replace", timeout=1800)
    elapsed = time.perf_counter() - started
    if result.returncode != 0:
        raise RuntimeError(
            f"{argv!r} failed with {result.returncode}:\n"
            f"{result.stdout}\n{result.stderr}")
    return elapsed


def measure(label, clean, noop, edit, runs):
    rows = {}
    for name, step in (("clean", clean), ("no-op", noop),
                       ("one-module", edit)):
        samples = []
        for _ in range(runs):
            samples.append(step())
        rows[name] = (statistics.median(samples), samples)
    print(f"{label}: " + ", ".join(
        f"{name} {rows[name][0]:.3f}s "
        f"(runs {', '.join(f'{s:.3f}' for s in rows[name][1])})"
        for name in ("clean", "no-op", "one-module")))
    return rows


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--freya", required=True)
    parser.add_argument("--runs", type=int, default=3)
    parser.add_argument("--work-dir", default=None)
    args = parser.parse_args()
    freya = str(Path(args.freya).resolve())
    print(f"freya: {freya}")
    for tool in ("cmake", "ninja", "bazel", "c++"):
        path = shutil.which(tool)
        if path is None:
            print(f"{tool}: unavailable")
        else:
            version = subprocess.run(
                [path, "--version"], capture_output=True,
                text=True, encoding="utf-8", errors="replace")
            first = (version.stdout or version.stderr).splitlines()
            print(f"{tool}: {path} "
                  f"{first[0] if first else ''}")
    work = Path(args.work_dir) if args.work_dir else Path(
        tempfile.mkdtemp(prefix="freya-build-bench-"))
    work.mkdir(parents=True, exist_ok=True)
    project = work / "project"
    if project.exists():
        shutil.rmtree(project)
    write_project(project)
    print(f"project: {project}")

    def native_clean():
        shutil.rmtree(project / "build", ignore_errors=True)
        edit_module(project, 2)
        return run([freya, "build", "-j", "4"], project)

    def native_noop():
        return run([freya, "build", "-j", "4"], project)

    edit_value = [10]

    def native_edit():
        edit_value[0] += 1
        edit_module(project, edit_value[0])
        return run([freya, "build", "-j", "4"], project)

    measure("native", native_clean, native_noop, native_edit,
            args.runs)

    if shutil.which("cmake"):
        generator = "Ninja" if shutil.which("ninja") else None
        label = "cmake+ninja" if generator else \
            "cmake+default-generator"

        def cmake_generate():
            return run([freya, "build", "--backend", "cmake",
                        "--out-dir", "build-cmake"], project)

        def cmake_build():
            return run(["cmake", "--build",
                        "build-cmake/build"], project)

        def cmake_clean():
            shutil.rmtree(project / "build-cmake",
                          ignore_errors=True)
            edit_module(project, 2)
            total = cmake_generate()
            configure = ["cmake", "-S", "build-cmake", "-B",
                         "build-cmake/build",
                         "-DCMAKE_BUILD_TYPE=Release"]
            if generator:
                configure += ["-G", generator]
            total += run(configure, project)
            total += cmake_build()
            return total

        def cmake_noop():
            return cmake_generate() + cmake_build()

        def cmake_edit():
            edit_value[0] += 1
            edit_module(project, edit_value[0])
            return cmake_generate() + cmake_build()

        measure(label, cmake_clean, cmake_noop, cmake_edit,
                args.runs)

    bazel = shutil.which("bazel") or shutil.which("bazelisk")
    if bazel:
        def bazel_generate():
            return run([freya, "build", "--backend", "bazel",
                        "--out-dir", "build-bazel"], project)

        def bazel_build():
            return run([bazel, "build", "//..."],
                       project / "build-bazel")

        def bazel_clean():
            shutil.rmtree(project / "build-bazel",
                          ignore_errors=True)
            edit_module(project, 2)
            total = bazel_generate()
            total += run([bazel, "clean"],
                         project / "build-bazel")
            total += bazel_build()
            return total

        def bazel_noop():
            return bazel_generate() + bazel_build()

        def bazel_edit():
            edit_value[0] += 1
            edit_module(project, edit_value[0])
            return bazel_generate() + bazel_build()

        try:
            measure("bazel", bazel_clean, bazel_noop,
                    bazel_edit, args.runs)
        except RuntimeError as error:
            print(f"bazel: unavailable in this environment: "
                  f"{error}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
