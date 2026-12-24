#!/usr/bin/env python3
"""Differential tests for the C++ code generation target.

Each corpus program runs twice: through the VM (`freya run
--no-jit`) and as a native binary compiled from the C++20 source
that `freya build --target cpp --single-file` emits. A project
section additionally builds the default multi-file CMake
project form and checks incremental rebuilds. Stdout, stderr, and exit
status must match exactly. Programs that reach std/crypto,
std/tcp, std/tls, or std/https link the bundled support archive that
freya build writes beside the generated file, exactly as the
generated header states; the compile command names only that
sibling archive and platform libraries, never a Freya
distribution path. The third argument is the bundle target
output, used only to verify the written sibling archive is
byte-identical to it. Every other program must neither
mention the archive nor have one written beside it. Local
TCP, HTTP, and
HTTPS servers on 127.0.0.1 serve the networking corpus, so no
external network is touched.

A system C++ compiler is required; when none is found the test
fails loudly instead of silently losing coverage. CXX is honored
first, then a compiler derived from CC, then c++/g++/clang++/cl.

Cases are independent (own temporary directory, shared local
servers only) and run on a bounded thread pool: each case is
dominated by a system-compiler invocation, so sequential
execution left every other core idle and pushed the MSVC
runners past the test timeout. The pool is capped at two
workers per shard: three shards run beside each other (and
beside the other tests), so a larger pool only multiplies
concurrent compiler memory and contention.
"""

import gzip
import json
import os
import platform
import shutil
import socket
import ssl
import subprocess
import sys
import tempfile
import time
import threading
from concurrent.futures import ThreadPoolExecutor, as_completed
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

FREYA = str(Path(sys.argv[1]).resolve())
EXAMPLES = Path(sys.argv[2]).resolve()
SUPPORT_BUNDLE = str(Path(sys.argv[3]).resolve())
# Optional shard "index/count": the Bazel targets split the
# cases round-robin across shards so no single test carries
# the whole compile load on the slowest runner (MSVC 2022,
# where the unsharded suite exceeds the large-test timeout
# even pooled). Without the argument every case runs.
SHARD_INDEX, SHARD_COUNT = (
    (int(part) for part in sys.argv[4].split("/"))
    if len(sys.argv) > 4 else (0, 1))
failures = []
checks = 0
_check_lock = threading.Lock()
_jobs = []
_job_counter = 0
JOBS = max(1, min(2, os.cpu_count() or 1))
print(f"differential shard {SHARD_INDEX}/{SHARD_COUNT}, "
      f"{JOBS} workers, {os.cpu_count()} cpus", flush=True)


def check(name, condition, detail=""):
    global checks
    with _check_lock:
        checks += 1
        if not condition:
            failures.append(f"{name}: {detail}")
            print(f"FAIL {name}: {detail}", flush=True)


def _enqueue(function, *args, **kwargs):
    global _job_counter
    index = _job_counter
    _job_counter += 1
    if index % SHARD_COUNT == SHARD_INDEX:
        _jobs.append((function, args, kwargs))


# Case entry points enqueue; the pool runs them after every
# case (and its server ports) is collected below.
def differential(*args, **kwargs):
    _enqueue(_differential, *args, **kwargs)


def unsupported(*args, **kwargs):
    _enqueue(_unsupported, *args, **kwargs)


def project_differential(*args, **kwargs):
    _enqueue(_project_differential, *args, **kwargs)


def bazel_render_check():
    _enqueue(_bazel_render_check)


CMAKE_GENERATOR_ARGS = []


def find_compiler():
    """Returns (kind, argv_prefix) for the system C++ compiler.
    On Windows it also fills CMAKE_GENERATOR_ARGS with the
    generator matching the MSVC installation it found."""
    candidates = []
    if os.environ.get("CXX"):
        candidates.append(os.environ["CXX"])
    cc = os.environ.get("CC", "")
    base = Path(cc).name if cc else ""
    for prefix, replacement in (("gcc", "g++"), ("clang", "clang++")):
        if base.startswith(prefix):
            candidates.append(replacement + base[len(prefix):])
    candidates += ["c++", "g++", "clang++", "cl"]
    # On Windows prefer MSVC over a MinGW compiler that happens
    # to be on PATH: the documented Windows route is cl.
    if platform.system() != "Windows" or os.environ.get("CXX"):
        for candidate in candidates:
            found = shutil.which(candidate)
            if found:
                kind = "msvc" if Path(found).name.lower(
                ).startswith("cl") else "posix"
                return kind, [found]
    if platform.system() == "Windows":
        roots = [os.environ.get("ProgramFiles(x86)", ""),
                 os.environ.get("ProgramFiles", ""),
                 r"C:\Program Files (x86)", r"C:\Program Files"]
        vswhere = next(
            (Path(root) / "Microsoft Visual Studio" / "Installer" /
             "vswhere.exe" for root in roots if root and
             (Path(root) / "Microsoft Visual Studio" / "Installer" /
              "vswhere.exe").exists()),
            Path("vswhere.exe"))
        if vswhere.exists():
            result = subprocess.run(
                [str(vswhere), "-all", "-products", "*",
                 "-requires",
                 "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                 "-format", "json"],
                capture_output=True, text=True, timeout=60)
            try:
                installations = json.loads(result.stdout)
            except ValueError:
                installations = []

            def version_of(entry):
                parts = entry.get("installationVersion",
                                  "0").split(".")
                return tuple(int(part) if part.isdigit() else 0
                             for part in parts)

            # Name the CMake generator for the exact
            # installation used. CMake's default generator
            # picks the newest Visual Studio on the machine;
            # on the windows-2025 runner that is a Visual
            # Studio 18 installation whose compiler CMake
            # cannot find, even though vcvars and cl from it
            # work and a Visual Studio 17 installation beside
            # it configures cleanly. Prefer the newest
            # installation CMake's generator is known to
            # drive (17 or older) when one is present, and
            # fall back to the newest overall.
            installations.sort(key=version_of, reverse=True)
            chosen = next(
                (entry for entry in installations
                 if version_of(entry)[0] <= 17),
                installations[0] if installations else None)
            install = (chosen.get("installationPath", "")
                       if chosen else "")
            if install:
                arm = platform.machine().lower() in (
                    "arm64", "aarch64")
                arch = "arm64" if arm else "x64"
                # Build generated projects with the Ninja the
                # installation ships, driven by the vcvars
                # environment captured below. CMake's Visual
                # Studio 18 generator cannot find the compiler
                # in the windows-2025 installation, and
                # MSBuild project builds on the MSVC 2022
                # runner are slow enough under shard
                # contention to time the project cases out;
                # Ninja builds the same generated graph
                # directly. Without a shipped Ninja, name the
                # Visual Studio generator for this exact
                # installation instead of CMake's default.
                ninja = (Path(install) / "Common7" / "IDE" /
                         "CommonExtensions" / "Microsoft" /
                         "CMake" / "Ninja" / "ninja.exe")
                found = (str(ninja) if ninja.exists()
                         else shutil.which("ninja"))
                generator = {
                    16: "Visual Studio 16 2019",
                    17: "Visual Studio 17 2022",
                    18: "Visual Studio 18 2026",
                }.get(version_of(chosen)[0])
                if found:
                    CMAKE_GENERATOR_ARGS[:] = [
                        "-G", "Ninja",
                        f"-DCMAKE_MAKE_PROGRAM={found}"]
                elif generator is not None:
                    CMAKE_GENERATOR_ARGS[:] = [
                        "-G", generator, "-A",
                        "ARM64" if arm else "x64"]
                print(f"msvc installation: {install} "
                      f"generator: {CMAKE_GENERATOR_ARGS}",
                      flush=True)
                vcvars = Path(install) / "VC" / "Auxiliary" / \
                    "Build" / "vcvarsall.bat"
                if vcvars.exists():
                    # Run vcvars once and keep its environment:
                    # wrapping every compile in vcvarsall.bat
                    # paid its startup cost per case. With
                    # INCLUDE/LIB/PATH captured, cl runs
                    # directly.
                    captured = subprocess.run(
                        ["cmd", "/c", str(vcvars), arch,
                         "&&", "set"],
                        capture_output=True, text=True,
                        timeout=120)
                    for line in captured.stdout.splitlines():
                        key, separator, value = line.partition("=")
                        if separator and key:
                            os.environ[key] = value
                    cl = shutil.which("cl")
                    if cl:
                        return "msvc", [cl]
                    return "msvc", ["cmd", "/c", str(vcvars), arch,
                                    "&&", "cl"]
        for candidate in candidates:
            found = shutil.which(candidate)
            if found:
                kind = "msvc" if Path(found).name.lower(
                ).startswith("cl") else "posix"
                return kind, [found]
    return None, []


KIND, COMPILER = find_compiler()
if not COMPILER:
    print("FAIL: no system C++ compiler found (set CXX)")
    sys.exit(1)


def sibling_bundle(source_path):
    """The support archive freya build writes beside the
    generated file, under its platform file name."""
    name = ("freya_cpp_support_bundle.lib"
            if platform.system() == "Windows"
            else "libfreya_cpp_support_bundle.a")
    return Path(source_path).parent / name


def compile_cpp(source_path, binary_path, optimize,
                link_support=False, extra=()):
    if KIND == "msvc":
        args = COMPILER + ["/nologo", "/std:c++20", "/EHsc",
                           "/O2" if optimize else "/Od",
                           f"/Fe:{binary_path}",
                           f"/Fo:{Path(binary_path).parent}\\",
                           str(source_path), *extra]
        if link_support:
            # The bundle is built against the static CRT.
            # Only the sibling archive and platform libraries
            # are named: no distribution path.
            args += ["/MT", str(sibling_bundle(source_path)),
                     "ws2_32.lib", "crypt32.lib", "bcrypt.lib"]
    else:
        args = COMPILER + ["-std=c++20",
                           "-O2" if optimize else "-O0",
                           "-Wall", "-Wextra", *extra,
                           str(source_path), "-o", str(binary_path)]
        if link_support:
            args.append(str(sibling_bundle(source_path)))
        args.append("-pthread")
        if platform.system() != "Windows":
            args.append("-ldl")
        elif link_support:
            args += ["-lws2_32", "-lcrypt32", "-lbcrypt"]
    return subprocess.run(args, capture_output=True, timeout=300)


def run_native(binary, args, stdin, env, cwd=None):
    return subprocess.run([str(binary), *args], input=stdin,
                          capture_output=True, timeout=30, env=env,
                          cwd=cwd)


def _differential(name, source, args=(), stdin=b"", env_extra=None,
                 optimize=False, link_support=False,
                 before_run=None, files=None):
    """source is Freya text, or a Path to an existing program.
    files maps relative paths to companion module sources, for
    import-chain programs built from the entry file alone."""
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        if isinstance(source, Path):
            program = source
            # The entry path appears in runtime error messages;
            # both runs use the same path string.
            entry = str(program)
        else:
            program = work / "program.frey"
            program.write_text(source, encoding="utf-8")
            entry = "program.frey"
            for relative, text in (files or {}).items():
                companion = work / relative
                companion.parent.mkdir(parents=True, exist_ok=True)
                companion.write_text(text, encoding="utf-8")
        env = dict(os.environ)
        if env_extra:
            env.update(env_extra)
        if before_run is not None:
            before_run()
        vm = subprocess.run(
            [FREYA, "run", "--no-jit", entry, *args],
            input=stdin, capture_output=True, timeout=30,
            cwd=work if not isinstance(source, Path) else None,
            env=env)
        generated = work / "program.cpp"
        build = subprocess.run(
            [FREYA, "build", "--target", "cpp", entry,
             "--single-file", "-o", str(generated)],
            capture_output=True, timeout=30,
            cwd=work if not isinstance(source, Path) else None,
            env=env)
        check(name + " build", build.returncode == 0,
              build.stderr.decode(errors="replace"))
        if build.returncode != 0:
            return
        # The explicit link story: net programs name the
        # sibling bundle, embed the net template, and have the
        # archive written beside the generated file byte-
        # identical to the bundle target; other programs do
        # none of that. No distribution path may appear.
        generated_text = generated.read_text(encoding="utf-8",
                                             errors="replace")
        sibling = sibling_bundle(generated)
        if link_support:
            check(name + " link-story",
                  "freya_cpp_support_bundle" in generated_text
                  and "runtime template: freya_cpp_net.hpp"
                  in generated_text
                  and "-L<freya>" not in generated_text
                  and "LIBPATH" not in generated_text,
                  "generated header does not name the sibling "
                  "bundle")
            check(name + " sibling-archive",
                  sibling.exists()
                  and sibling.read_bytes()
                  == Path(SUPPORT_BUNDLE).read_bytes(),
                  "sibling archive missing or differs from "
                  "the bundle target")
        else:
            check(name + " link-story",
                  "freya_cpp_support_bundle" not in generated_text
                  and "freya_cpp_net.hpp" not in generated_text
                  and not sibling.exists(),
                  "non-net program mentions or receives the "
                  "support bundle")
        binary = work / ("program.exe" if KIND == "msvc"
                         else "program")
        compiled = compile_cpp(generated, binary, optimize,
                               link_support=link_support)
        check(name + " cxx", compiled.returncode == 0,
              (compiled.stdout + compiled.stderr).decode(
               errors="replace")[-3000:])
        if compiled.returncode != 0:
            return
        if before_run is not None:
            before_run()
        native = run_native(binary, args, stdin, env,
                            cwd=work if not isinstance(source, Path) else None)
        check(name + " match",
              native.stdout == vm.stdout
              and native.stderr == vm.stderr
              and native.returncode == vm.returncode,
              f"vm rc={vm.returncode} out={vm.stdout!r} "
              f"err={vm.stderr!r}; native rc={native.returncode} "
              f"out={native.stdout!r} err={native.stderr!r}")


def _unsupported(name, source, needle):
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        program = work / "program.frey"
        program.write_text(source, encoding="utf-8")
        build = subprocess.run(
            [FREYA, "build", "--target", "cpp", "program.frey",
             "--single-file", "-o", "program.cpp"],
            capture_output=True, timeout=30, cwd=work)
        check(name, build.returncode == 1
              and needle in build.stderr.decode(errors="replace")
              and not (work / "program.cpp").exists(),
              f"rc={build.returncode} "
              f"err={build.stderr.decode(errors='replace')!r}")


CORPUS = [
    ("scalars", """
private function main() -> void:
	print(7 / 2)
	print(-7 % 2)
	print(7 div -2)
	print(2 ** 10)
	print(0.1 + 0.2)
	print(1.0 / 3.0)
	print(i32(-5) * i32(3))
	print(u64(18446744073709549568.0))
	print(f32(0.1) + f32(0.2))
	print(true and false or true)
	print(1 << 10)
	print(-8 >> 2)
	print(5 & 3 | 8)
end
"""),
    ("overflow-error", """
private function main() -> void:
	print(9223372036854775807 + 1)
end
"""),
    ("division-error", """
private function main() -> void:
	var zero: int = 0
	print(1 / zero)
end
"""),
    ("strings", r"""
private function main() -> void:
	var text: string = "héllo, 世界"
	print(len(text))
	print(text[1])
	print(text[7..9])
	print("a,b,,c".split(",").join("|"))
	print("".split(",").join("|"))
	print("aaa".replace("a", "bb"))
	print("Straße".upper())
	print("ΣΣ".lower())
	print("ab" * 3)
	print(3 * "ab")
	print("x{1 + 2}y{3.14159:.2}z")
	print("{42:6}|")
end
"""),
    ("arrays", """
private function main() -> void:
	mutable var xs: int[] = [3, 1, 2]
	mutable var alias: int[] = xs
	xs.push(4)
	print(len(alias))
	xs[0] = 9
	print(alias[0])
	xs.sort()
	print(xs.sum())
	print(xs.pop().unwrap_or(-1))
	print(xs.remove(99).is_none())
	print(xs.contains(2))
	print([1, 2, 3][1..].sum())
	mutable var total: int = 0
	for x: int in xs:
		total = total + x
	end
	print(total)
end
"""),
    ("maps-sets", """
private function main() -> void:
	mutable var counts: Map<string, int> = Map<string, int> { "a": 1, "b": 2, "a": 3 }
	print(counts.get("a").unwrap_or(0))
	print(counts.insert("b", 5).unwrap_or(0))
	print(counts.remove("a").unwrap_or(0))
	counts.insert("a", 7)
	for entry: (string, int) in counts:
		print("{entry.0}={entry.1}")
	end
	mutable var seen: Set<int> = Set<int> { 3, 1, 3, 2 }
	print(len(seen))
	print(seen.add(2))
	print(seen.contains(1))
	mutable var elements: int[] = seen.elements()
	print(elements.sort().sum())
end
"""),
    ("structs-enums-match", """
private struct Point:
	public x: int
	public y: int
end

private enum Shape:
	Circle(int)
	Rect(Point)
	Unit
end

private function area(shape: Shape) -> int:
	match shape:
		Circle(r):
			return r * r * 3
		end
		Rect(p) if p.x > p.y:
			return p.x
		end
		Rect(p):
			return p.y
		end
		Unit:
			return 0
		end
	end
end

private function main() -> void:
	print(area(Shape::Circle(2)))
	print(area(Shape::Rect(Point { x: 3, y: 9 })))
	print(area(Shape::Unit))
	var pair: (int, string) = (7, "seven")
	print("{pair.0} {pair.1}")
	match 15:
		0..10:
			print("small")
		end
		n @ 10..20:
			print("mid {n}")
		end
		_:
			print("big")
		end
	end
end
"""),
    ("explicit-visibility", """
private class Box:
\tprivate value: int
\tprivate constructor(value: int)
\tpublic static function make(value: int) -> Box:
\t\treturn new Box(value)
\tend
\tpublic function get(self: Self) -> int:
\t\treturn self.value
\tend
end

private struct Point:
\tpublic x: int
\tprivate y: int
end

impl Point:
\tprivate function secret(self: Point) -> int:
\t\treturn self.y
\tend
\tpublic function total(self: Point) -> int:
\t\treturn self.x + self.secret()
\tend
end

private function main() -> void:
\tvar p: Point = Point { x: 40, y: 2 }
\tprint(Box::make(p.total()).get())
end
"""),
    ("traits-dyn", """
private trait Show:
	public function show(self: Self) -> string
end

private trait Named: Show:
	public function name(self: Self) -> string
end

private struct Item:
	public label: string
	public count: int
end

impl Show for Item:
	public function show(self: Item) -> string:
		return "{self.label} x{self.count}"
	end
end

impl Named for Item:
	public function name(self: Item) -> string:
		return self.label
	end
end

private function describe(value: dyn Named) -> string:
	return "{value.name()}: {value.show()}"
end

private function main() -> void:
	var item: Item = Item { label: "bolt", count: 4 }
	print(describe(item))
	mutable var items: (dyn Show)[] = [item]
	print(items[0].show())
end
"""),
    ("classes", """
private class Counter:
	private n: int
	public constructor(start: int):
		self.n = start
	end
	public function bump(mutable var self: Self, by: int) -> int:
		self.n = self.n + by
		return self.n
	end
	public property value: int:
		return self.n
	end
	public property value set(next: int):
		self.n = next
	end
end

private function main() -> void:
	mutable var counter: Counter = new Counter(10)
	print(counter.bump(5))
	counter.value = 100
	print(counter.value)
	mutable var copy: Counter = counter
	copy.value = 1
	print(counter.value)
	print(copy.value)
end
"""),
    ("closures-generics", """
private function identity<T>(value: T) -> T:
	return value
end

private struct Box<T>:
	public value: T
end

private function main() -> void:
	print(identity<int>(42))
	print(identity<string>("freya"))
	var boxed: Box<Box<int>> = Box<Box<int>> { value: Box<int> { value: 7 } }
	print(boxed.value.value)
	mutable var callbacks: (Function() -> int)[] = []
	for i: int in 0..3:
		callbacks.push(anonymous function [capture i] () -> int => i * 10)
	end
	print(callbacks[0]() + callbacks[1]() + callbacks[2]())
	mutable var total: int = 0
	var add: Function(int) -> void = anonymous function [capture total] (n: int) -> void:
		total = total + n
	end
	add(5)
	add(6)
	print(total)
end
"""),
    ("option-result-try", """
private function parse(text: string) -> Result<int, string>:
	var value: int = text.parse_int()?
	return Ok(value * 2)
end

private function main() -> void:
	print(parse("21").unwrap_or(-1))
	print(parse("nope").is_err())
	var maybe: Option<int> = Some(3)
	print(maybe.map(anonymous function (n: int) -> int => n + 1).unwrap_or(0))
	var none: Option<int> = None
	print(none.unwrap_or(9))
end
"""),
    ("generators-iterators", """
private generator function squares(limit: int) -> Iterator<int>:
	for i: int in 0..limit:
		yield i * i
	end
end

private function main() -> void:
	print(squares(5).sum())
	print([1, 2, 3, 4].map(anonymous function (n: int) -> int => n * 2)
		.filter(anonymous function (n: int) -> bool => n > 4).sum())
	for pair: Pair<int, string> in ["a", "b"].enumerate():
		print("{pair.first}:{pair.second}")
	end
	print([10, 20, 30].zip([1, 2]).count())
end
"""),
    ("defer-using", """
private struct Guard:
	public name: string
end

impl Guard:
	public function close(mutable var self: Guard) -> void:
		print("close {self.name}")
	end
end

private function work() -> int:
	defer anonymous function () -> void:
		print("deferred")
	end
	using guard: Guard = Guard { name: "g" }:
		print("inside")
		return 7
	end
end

private function main() -> void:
	print(work())
end
"""),
    ("generator-drop-defer", """
private generator function inner() -> Iterator<int>:
	defer print("inner cleanup")
	yield 1
	yield 2
end

private generator function outer() -> Iterator<int>:
	defer print("outer cleanup")
	var it: Iterator<int> = inner()
	print(it.take(1).sum())
	yield 10
	yield 20
end

private function main() -> void:
	print(outer().take(1).sum())
	mutable var it: Iterator<int> = inner()
	print(it.take(1).sum())
	it = [0].map(anonymous function (x: int) -> int => x)
	print("after")
end
"""),
    ("statement-temporary-scope", """
private generator function g() -> Iterator<int>:
	defer print("cleanup")
	yield 1
	yield 2
end

private function main() -> void:
	mutable var it: Iterator<int> = [0].map(anonymous function (x: int) -> int => x)
	it = g()
	print(it.take(1).sum())
	it = [0].map(anonymous function (x: int) -> int => x)
	print("after assign")
	mutable var jt: Iterator<int> = [g()][0]
	print(jt.take(1).sum())
	jt = [0].map(anonymous function (x: int) -> int => x)
	print("after decl")
end
"""),
    ("generator-drop-error", """
private generator function g() -> Iterator<int>:
	defer print([1][9])
	defer print("second")
	yield 1
	yield 2
end

private function main() -> void:
	print(g().take(1).sum())
	print("after")
end
"""),
    ("generator-drop-exit", """
private generator function g() -> Iterator<int>:
	defer exit(7)
	yield 1
	yield 2
end

private function main() -> void:
	print(g().take(1).sum())
	print("after")
end
"""),
    ("defer-unwind-suppression", """
private function main() -> void:
	defer print([1][9])
	defer exit(7)
	print([1][8])
end
"""),
    ("recursion-limit", """
private function dive(n: int) -> int:
	return dive(n + 1)
end

private function main() -> void:
	print(dive(0))
end
"""),
    ("asserts", """
private function main() -> void:
	assert_eq([1, 2], [1, 2])
	assert_ne("a", "b")
	assert_true(1 < 2, "math")
	print("ok")
end
"""),
    ("assert-failure", """
private function main() -> void:
	assert_eq(4, 5, "math")
end
"""),
    ("json", r"""
import std::json from std as json

private function main() -> void:
	var parsed: Result<JsonValue, string> =
		json::parse("{{\"a\": [1, 2.5, null], \"a\": 3}")
	match parsed:
		Ok(value):
			print(json::stringify(value))
		end
		Err(message):
			print(message)
		end
	end
	match json::parse("[1,"):
		Ok(value):
			print("unexpected")
		end
		Err(message):
			print(message)
		end
	end
	print(json::stringify(JsonValue::Number(-0.0)))
end
"""),
    ("async", """
import std::async from std as async

private async function compute(n: int) -> Future<int>:
	await async::sleep(1)
	return n * 2
end

private async function run() -> Future<int>:
	var task: Task<int> = spawn(compute(20))
	var other: int = await compute(1)
	return await task + other
end

private function main() -> void:
	print(block_on(run()))
end
"""),
    ("async-cancel", """
import std::async from std as async

private async function slow() -> Future<int>:
	await async::sleep(10000)
	return 1
end

private async function run() -> Future<string>:
	var task: Task<int> = spawn(slow())
	print(task.cancel())
	await async::yield_now()
	return "cancelled"
end

private function main() -> void:
	print(block_on(run()))
end
"""),
    ("async-pending-drop", """
import std::async from std as async

private async function work() -> Future<void>:
	defer print("task cleanup")
	await async::sleep(1000)
	print("work done")
end

private async function run() -> Future<void>:
	var task: Task<void> = spawn(work())
	await async::yield_now()
	print("main done")
end

private function main() -> void:
	block_on(run())
	print("after")
end
"""),
    ("async-pending-drop-error", """
import std::async from std as async

private async function work() -> Future<void>:
	defer print([1][9])
	await async::sleep(1000)
end

private async function run() -> Future<void>:
	var task: Task<void> = spawn(work())
	await async::yield_now()
end

private function main() -> void:
	block_on(run())
	print("after")
end
"""),
    ("threads-channels", """
private function main() -> void:
	var channel: Channel<int> = new Channel<int>(2)
	var handle: JoinHandle<int> = thread_spawn(anonymous function [capture channel] () -> int:
		channel.send(40)
		channel.send(2)
		channel.close()
		return 7
	end)
	mutable var total: int = 0
	while true:
		match channel.recv():
			Some(value):
				total = total + value
			end
			None:
				break
			end
		end
	end
	print(total)
	match handle.join():
		Ok(value):
			print(value)
		end
		Err(message):
			print(message)
		end
	end
end
"""),
    ("stored-closure-channel", """
private function main() -> void:
	mutable var count: int = 0
	var inc: Function() -> int = anonymous function [capture count] () -> int:
		count = count + 1
		return count
	end
	print(inc())
	var ch: Channel<Function() -> int> = Channel::unbounded()
	print(ch.send(inc))
	print(count)
	match ch.recv():
		Some(f):
			print(f())
			print(f())
		end
		None:
			print(-1)
		end
	end
	print(count)
	print(inc())
end
"""),
    ("stored-closure-boundaries", """
private struct Box:
	public f: Function() -> int
	public n: int
end
private function main() -> void:
	mutable var count: int = 10
	mutable var fact: Function(int) -> int = anonymous function [capture count, fact] (n: int) -> int:
		count = count + 1
		if n <= 1:
			return count
		end
		return fact(n - 1)
	end
	print(fact(3))
	var ch: Channel<Box> = Channel<Box>::unbounded()
	var stored: Function() -> int = anonymous function [capture count] () -> int:
		count = count + 100
		return count
	end
	print(ch.send(Box { f: stored, n: count }))
	print(stored())
	match ch.recv():
		Some(box):
			print(box.n)
			print(box.f())
			print(box.f())
		end
		None:
			print(-1)
		end
	end
	print(count)
	var worker: Function() -> int = anonymous function [capture count] () -> int:
		count = count + 1000
		return count
	end
	var handle: JoinHandle<int> = thread_spawn(worker)
	print(handle.join().unwrap_or(-1))
	print(count)
	print(worker())
	var ch2: Channel<Function(int) -> int> = Channel::unbounded()
	print(ch2.send(fact))
	match ch2.recv():
		Some(f):
			print(f(2))
		end
		None:
			print(-1)
		end
	end
	print(count)
end
"""),
    ("ffi", """
private unsafe extern function labs(x: int) -> int from "c" symbol "labs"
private unsafe extern function c_strlen(s: string) -> u64 from "c" symbol "strlen"

private function main() -> void:
	print(unsafe labs(-42))
	print(unsafe c_strlen("freya"))
end
"""),
    ("host-unregistered", """
private host function host_add(x: int, y: int) -> int

private function main() -> void:
\tprint("before")
\tprint(host_add(20, 22))
end
"""),
    ("ffi-callbacks", r"""
import std::ffi from std as ffi
private unsafe extern function c_qsort(base: ptr, count: u64, size: u64, compare: Function(ptr, ptr) -> int) -> void from "c" symbol "qsort"

private function fill(p: ptr) -> void:
	mutable var values: int[] = [3, 1, 2]
	for i: int in 0..3:
		unsafe ffi::write_int(unsafe ffi::ptr_add(p, i * 8), values[i])
	end
end

private function show(p: ptr) -> void:
	for i: int in 0..3:
		print(unsafe ffi::read_int(unsafe ffi::ptr_add(p, i * 8)))
	end
end

private function main() -> void:
	var p: ptr = unsafe ffi::alloc(24)
	fill(p)
	unsafe c_qsort(p, u64(3), u64(8), anonymous function (a: ptr, b: ptr) -> int:
		var x: int = unsafe ffi::read_int(a)
		var y: int = unsafe ffi::read_int(b)
		if x < y:
			return -1
		end
		if x > y:
			return 1
		end
		return 0
	end)
	show(p)
	var cmp: Callback<Function(ptr, ptr) -> int> = unsafe ffi::callback<Function(ptr, ptr) -> int>(anonymous function (a: ptr, b: ptr) -> int:
		var x: int = unsafe ffi::read_int(a)
		var y: int = unsafe ffi::read_int(b)
		if x > y:
			return -1
		end
		if x < y:
			return 1
		end
		return 0
	end)
	print(cmp.is_released())
	print(unsafe ffi::is_null(unsafe cmp.ptr()))
	unsafe c_qsort(p, u64(3), u64(8), cmp)
	show(p)
	print(cmp.release())
	print(cmp.release())
	print(cmp.is_released())
	print(unsafe ffi::is_null(unsafe cmp.ptr()))
	unsafe ffi::free(p)
end
"""),
    ("ffi-structs-variadic", r"""
import std::ffi from std as ffi
private repr(c) struct DivResult:
	public quot: i32
	public rem: i32
end
private unsafe extern function c_div(numer: i32, denom: i32) -> DivResult from "c" symbol "div"
private unsafe extern function sprintf(buf: ptr, fmt: string, ...) -> i32 from "c" symbol "sprintf"

private function main() -> void:
	var d: DivResult = unsafe c_div(i32(17), i32(5))
	print(d.quot)
	print(d.rem)
	var buf: ptr = unsafe ffi::alloc(128)
	print(unsafe sprintf(buf, "%d %s %.2f %lld", i32(42), "freya", 1.5, 99))
	print(unsafe ffi::read_byte(buf))
	unsafe ffi::free(buf)
end
"""),
    ("ffi-callback-error", r"""
import std::ffi from std as ffi
private unsafe extern function c_qsort(base: ptr, count: u64, size: u64, compare: Function(ptr, ptr) -> int) -> void from "c" symbol "qsort"

private function main() -> void:
	var p: ptr = unsafe ffi::alloc(16)
	defer unsafe ffi::free(p)
	unsafe ffi::write_int(p, 2)
	unsafe ffi::write_int(unsafe ffi::ptr_add(p, 8), 1)
	unsafe c_qsort(p, u64(2), u64(8), anonymous function (a: ptr, b: ptr) -> int:
		print([1][9])
		return 0
	end)
	print("after")
end
"""),
    ("ffi-callback-exit", r"""
import std::ffi from std as ffi
private unsafe extern function c_qsort(base: ptr, count: u64, size: u64, compare: Function(ptr, ptr) -> int) -> void from "c" symbol "qsort"

private function main() -> void:
	var p: ptr = unsafe ffi::alloc(16)
	defer unsafe ffi::free(p)
	unsafe ffi::write_int(p, 2)
	unsafe ffi::write_int(unsafe ffi::ptr_add(p, 8), 1)
	unsafe c_qsort(p, u64(2), u64(8), anonymous function (a: ptr, b: ptr) -> int:
		exit(7)
		return 0
	end)
	print("after")
end
"""),
    ("ffi-nul-string", r"""
private unsafe extern function c_strlen(s: string) -> u64 from "c" symbol "strlen"

private function main() -> void:
	print(unsafe c_strlen("a\u{0}b"))
end
"""),
    ("ffi-missing-symbol", """
private unsafe extern function nope(x: int) -> int from "c" symbol "freya_no_such_symbol_xyz"

private function main() -> void:
	print(unsafe nope(1))
end
"""),
    ("reflection", """
import std::reflect from std as reflect
import std::json from std as json

private struct Config:
	public host: string
	public port: int
end

private function main() -> void:
	var config: Config = Config { host: "localhost", port: 8080 }
	print(reflect::type_name<Config>(config))
	match reflect::to_json<Config>(config):
		Ok(value):
			print(json::stringify(value))
		end
		Err(message):
			print(message)
		end
	end
	match reflect::get_field<Config>(config, "port"):
		Ok(value):
			print(json::stringify(value))
		end
		Err(message):
			print(message)
		end
	end
end
"""),
    ("annotations", """
import std::reflect from std as reflect
import std::json from std as json

public annotation Route(target = [type, method, field], retention = runtime, repeatable = true):
	path: string
	priority: int = 7
end

public annotation Internal(target = type, retention = source, repeatable = false):
end

@must_use
@inline
private function greet(name: string) -> string:
	return "hello, " + name
end

@noinline
private function health() -> int:
	return 200
end

@annotations[Route(path = "/api"), Internal]
private class Server:
	@Route(path = "/port")
	public port: int
	public constructor(port: int):
		self.port = port
	end
	@Route(path = "/health", priority = 1)
	@Route(path = "/ready")
	public function status(self: Self) -> int:
		return health()
	end
end

private function main() -> void:
	print(greet("freya"))
	var server: Server = new Server(8080)
	print(server.status())
	match reflect::type_info("Server"):
		Some(info):
			print(len(info.annotations))
			print(info.annotations[0].name)
			print(json::stringify(info.annotations[0].arguments.get("path").unwrap_or(JsonValue::Null)))
			print(json::stringify(info.annotations[0].arguments.get("priority").unwrap_or(JsonValue::Null)))
			print(len(info.fields[0].annotations))
			for m: reflect::MethodInfo in info.methods:
				if m.name == "status":
					print(len(m.annotations))
				end
			end
		end
		None:
			print("missing")
		end
	end
end
"""),
    ("exit-code", """
import std::env from std as env

private function main() -> int:
	print("before")
	return 7
end
"""),
    ("args-env", """
private function main() -> void:
	print(args().join(","))
	print(env("FREYA_DIFF_MODE").unwrap_or("unset"))
end
"""),
    ("stdin", """
import std::io from std as io

private function main() -> void:
	match io::read_line():
		Some(line):
			print("got {line}")
		end
		None:
			print("eof")
		end
	end
end
"""),
    ("random-seeded", """
import std::random from std as random

private function main() -> void:
	random::seed(42)
	print(random::int(1, 100))
	print(random::int(1, 100))
end
"""),
    ("modules", """
import std::strings from std as strings
import std::math from std as math
import std::collections from std as collections

private function main() -> void:
	print(strings::pad_left("42", 5, "0"))
	print(math::gcd(48, 36))
	mutable var heap: collections::Heap<int> = collections::heap_new<int>()
	for n: int in [5, 1, 9, 3]:
		heap.push<int>(n)
	end
	print(heap.pop<int>().unwrap_or(0))
end
"""),
]

for name, source in CORPUS:
    kwargs = {}
    if name == "args-env":
        kwargs = {"args": ("one", "two"),
                  "env_extra": {"FREYA_DIFF_MODE": "on"}}
    if name == "stdin":
        kwargs = {"stdin": b"hello\n"}
    differential(name, source, **kwargs)

# Import chain: the entry file imports the declared y crate
# (root sub/y.frey), which imports the declared x crate,
# which imports std::strings, declares a private extern,
# a struct, and a generator with defer. Building the entry
# file alone merges every reachable module into one C++
# translation unit; X and Y are never built separately.
differential("import-chain", """
import y from y
import x from x

private function main() -> void:
	print(y::run())
	print(x::magnitude(-7))
	print(x::label(x::Point { x: 3, y: 4 }))
end
""", files={
    "x.frey": """
import std::strings from std as strings

public struct Point:
	public x: int
	public y: int
end

private unsafe extern function c_labs(value: int) -> int from "c" symbol "labs"

public generator function values() -> Iterator<int>:
	defer print("x cleanup")
	yield 3
	yield 4
end

public function label(point: Point) -> string:
	return "{point.x}-{point.y},{strings::pad_left(
		"4", 1, "0")}"
end

public function magnitude(value: int) -> int:
	return unsafe c_labs(value)
end
""",
    "sub/y.frey": """
import x from x

public function run() -> int:
	print(x::label(x::Point { x: 0, y: 3 }))
	print(x::values().take(1).sum())
	return 10
end
""",
    "build.frey": """
import std::build from std as build

public function targets(b: build::Builder) -> build::Graph:
	b.crate("x", root: "x.frey")
	b.crate("y", root: "sub/y.frey")
	var app: build::Target = b.freya_binary("app", entry: "program.frey", srcs: ["x.frey", "sub/y.frey"])
	return b.graph([app])
end
""",
})

# Declared host functions through the CLI, on the shipped
# example: the entry file imports a public host declaration,
# freya build --target cpp generates its wrapper and
# registration slot from the declaration alone, and the
# example host translation unit registering the declared
# name before main supplies the implementation. The VM has
# no registration, so the same program reports the
# not-registered runtime error there.
# Inline checks run on shard 0 only; the pooled
# cases are the sharded part.
if SHARD_INDEX == 0:
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        example = EXAMPLES / "host_functions" / "main.frey"
        vm = subprocess.run(
            [FREYA, "run", "--no-jit", str(example)],
            capture_output=True, timeout=30)
        check("host-registered vm-unregistered",
              vm.returncode == 1
              and b"host function is not registered" in vm.stderr,
              f"rc={vm.returncode} err={vm.stderr!r}")
        build = subprocess.run(
            [FREYA, "build", "--target", "cpp", str(example),
             "--single-file", "-o", str(work / "program.cpp")],
            capture_output=True, timeout=30)
        check("host-registered build", build.returncode == 0,
              build.stderr.decode(errors="replace"))
        if build.returncode == 0:
            generated_text = (work / "program.cpp").read_text(
                encoding="utf-8", errors="replace")
            check("host-registered slot",
                  generated_text.count(
                      '{"host_add", nullptr, nullptr}') == 1
                  and "freya_cpp_register_host" in generated_text,
                  "generated program has no single host_add slot")
            binary = work / ("program.exe" if KIND == "msvc"
                             else "program")
            include = EXAMPLES.parent / "include"
            include_flag = ("/I" if KIND == "msvc" else "-I") + \
                str(include)
            compiled = compile_cpp(
                work / "program.cpp", binary, False,
                extra=(str(EXAMPLES / "host_functions" /
                           "host.cpp"), include_flag))
            check("host-registered cxx", compiled.returncode == 0,
                  (compiled.stdout + compiled.stderr).decode(
                      errors="replace")[-3000:])
            if compiled.returncode == 0:
                native = run_native(binary, (), b"",
                                    dict(os.environ))
                check("host-registered run",
                      native.returncode == 0
                      and native.stdout == b"42\n42\n"
                      and native.stderr == b"",
                      f"rc={native.returncode} "
                      f"out={native.stdout!r} "
                      f"err={native.stderr!r}")


unsupported("host-tree-type", """
private host function host_wait(ch: Channel<int>) -> int

private function main() -> void:
\tvar ch: Channel<int> = new Channel<int>(1)
\tprint(host_wait(ch))
end
""", "host function type 'Channel<int>'")

# Examples through the codegen target: hello and the realistic
# word_count program at -O2, a representative subset at -O0. The
# full example corpus runs through the VM in the e2e examples shard.
for name in ["hello.frey", "word_count.frey"]:
    differential("example-" + name, EXAMPLES / name, optimize=True)
for name in ["core.frey", "collections.frey", "traits.frey",
             "classes.frey", "async.frey", "threads.frey", "select.frey",
             "json.frey", "reflection.frey", "annotations.frey",
             "ffi.frey",
             "generators.frey", "concise.frey"]:
    differential("example-" + name, EXAMPLES / name)

# ----------------------------------------------------------------
# Crypto, TCP, HTTP/HTTPS, and cycle corpus. The servers are
# local and deterministic: responses carry no dates or ports in
# anything the programs print.
# ----------------------------------------------------------------

# Test-only certificates, the same CA and localhost server cert
# tests/test_https.c uses; the private key protects nothing.
TEST_CA_PEM = '-----BEGIN CERTIFICATE-----\nMIIDETCCAfmgAwIBAgIURY5l6GW7xE8/Xn/HZB/X8J5xYAUwDQYJKoZIhvcNAQEL\nBQAwGDEWMBQGA1UEAwwNRnJleWEgVGVzdCBDQTAeFw0yNjEyMjAwNTUwMDBaFw0z\nNjEyMTcwNTUwMDBaMBgxFjAUBgNVBAMMDUZyZXlhIFRlc3QgQ0EwggEiMA0GCSqG\nSIb3DQEBAQUAA4IBDwAwggEKAoIBAQCOKdP13iIJrR/7IqKy3tGG2+srmeHKK/kY\nWMMfyl5TbBhUOEu7Y+VQ95BYbsq5EhuP/+TRdv7F+0TfsYwQt9eTsizSHsmNlfOW\nLma51qgifSvUUPzgV6YxAK6k4JfZnsXdCZWYqCmWTKVASRygao9/2RmyOwVPDPrf\nCoAJPWPk2M2J1lOCWurNwNDbr8b8DYF/9cVpFXvKvreJAJQFfz7HNLsFr01ga20K\nNxUPN9HPtWGYT2iu/IP5pyLJ0CXj2g1TzqRBmcBH1pzVFi9ARnsCGBL7ypVo2/bH\ngsScsH+/NMl4OMUmzWfKrwThHuEk9iVXuXtb7H9nZSa3lo+soa0xAgMBAAGjUzBR\nMB0GA1UdDgQWBBSEkRlAytVbVQj//h8TjGHlz7683TAfBgNVHSMEGDAWgBSEkRlA\nytVbVQj//h8TjGHlz7683TAPBgNVHRMBAf8EBTADAQH/MA0GCSqGSIb3DQEBCwUA\nA4IBAQB+emjrF1/w3fkOutRTvehVzLw4Sn+qq1HvKZzAvmZGTmeu6gR9oBwjjPhD\nga0+HY4+2SxCppguuKxdGFC5Vb2EI6TTBWYJZje6/Ee/dLMYj+FpbW8cu7cWbcR1\n/lmL92clKPYiLSJpkLgUDqzkm//XlVI2BZ2KGFdVeRhp7BIBJzMo5O2A9jTDv5Sn\nLfkYB47b6H2G5iF7mUmhpEXXy+av+MGwz3QAE0fUBruFJZFAg4c9gYDzJj4/nTVl\nz9vG1bjeexYVFhCXhOUmu7t05B6zf8Rl1uy7Ru26LK88DtT9J2QvD39/bPDjVnWo\nt9MNZlikoe/8xqYPGhosjqfILFY8\n-----END CERTIFICATE-----\n'
TEST_OTHER_CA_PEM = '-----BEGIN CERTIFICATE-----\nMIIDBzCCAe+gAwIBAgIUQ0jC6I6L23tRqg7yA1n7oN18G+wwDQYJKoZIhvcNAQEL\nBQAwEzERMA8GA1UEAwwIT3RoZXIgQ0EwHhcNMjYxMjIwMDU1MDAxWhcNMzYxMjE3\nMDU1MDAxWjATMREwDwYDVQQDDAhPdGhlciBDQTCCASIwDQYJKoZIhvcNAQEBBQAD\nggEPADCCAQoCggEBALmJhGurDYZI4w2aZ5oVsbprk/AshwY+yb8mgWJWo4ifUPJY\nOq+iSA9RnME88cao4tlUvip2WgZ2QB+19YBmXQrvoFNH4RVsY15lx1fi6Xm6UChh\nd4BusNMXbBnx7tEUYRpVTjQCTGufzy9nw33b9Q1O1AdScJy80GbLilPcfxU7xhHa\ng2zqScHD8lu/oMqIpgcbTSlTF7wDkEJ7Q1roNxsWsFCoK5PVuoXUGjmIXgt7t2qT\nEgpUYUmKk2A1WAAHJlT9Gx5896bear45+NX6npb9mBwR8dLpzSkbJLDGW+haFqM1\nKbd32mUkeBrvD19/sFbUeard9GzyIzGps93RD9kCAwEAAaNTMFEwHQYDVR0OBBYE\nFLJSzP5fH6DbN/ebtjWQVWVtJzb8MB8GA1UdIwQYMBaAFLJSzP5fH6DbN/ebtjWQ\nVWVtJzb8MA8GA1UdEwEB/wQFMAMBAf8wDQYJKoZIhvcNAQELBQADggEBAHA8majc\n4RF0jOsYAPuKtJkNWS2hMc8tdLibeI3k/8Q0MqM0BmO+Qpel0tvSqWiMAnhsVMHH\nhQM8yXe6r8n2Sf4Eue3M6i381IUCaFZ7s66j8jmdSsceUbL+9XV4exTKTuZgfZa5\nWeuUsHDWXYx3W1xf0nne6kVmRCBuqmAjAbhjGl2huZzgmkBBdKVHvzIRfIpSol39\nDEygrmyhQ92Dm5a2ejaMmzTrP+5HKnTb2GWMAcvrah6uj90mpN4o2sus3xbCsYcL\nDGG5b/OOjBsKZBVTtGoUgLk3i8kivltp3E0cwZsiP5+T8DRsR8ZmnqDk9+Jht8mP\n2GQU80nG1GeTdI0=\n-----END CERTIFICATE-----\n'
TEST_SERVER_PEM = '-----BEGIN CERTIFICATE-----\nMIIDLTCCAhWgAwIBAgIUH7ZUG9rfvCbUcM+oZh4vtdBe8nswDQYJKoZIhvcNAQEL\nBQAwGDEWMBQGA1UEAwwNRnJleWEgVGVzdCBDQTAeFw0yNjEyMjAwNTUwMDFaFw0z\nNjEyMTcwNTUwMDFaMBQxEjAQBgNVBAMMCWxvY2FsaG9zdDCCASIwDQYJKoZIhvcN\nAQEBBQADggEPADCCAQoCggEBAPtZK0tkUIkCFtmbAGnqZQS98NsOFPvPReul/+m7\nVrBWoxwM4OXdFkexCCkD1SQJWk/opvLPbBiytuEAI9Jnp2fP0bn3S7KNKeYU5N0E\nDhewwq+Fuh4ULBQQbJKeATIIbVlAxMC3HRKgqMdED5EytJOd1r+o80D6OXH0gUsA\nyp3Fqtna11NL5/8rWX54bim3zfWsJ2RkRHrPihn6GE2muvTW9xXOJ5s4mKJSzAul\n2C14Vw6s0KcZ3gmEEG2UheCTYwi/QIivevdfAz7JlATruVeSsZ5pt8yz1npwexwA\nwlecdmKZbVHvfVLKe1bmRJC5E1t7u3gTO5T6/W93QchC2qMCAwEAAaNzMHEwGgYD\nVR0RBBMwEYIJbG9jYWxob3N0hwR/AAABMBMGA1UdJQQMMAoGCCsGAQUFBwMBMB0G\nA1UdDgQWBBS5iftCI6Oms61yZiJ0FSvpIqo88TAfBgNVHSMEGDAWgBSEkRlAytVb\nVQj//h8TjGHlz7683TANBgkqhkiG9w0BAQsFAAOCAQEAduKJsbYvrMY75t5ytaFS\nVKKlZunGp77U63C0KbEoSoVPrVYyW6jlpm1vCGZVLbHooBgBKyBrVIRnY5qj4vb3\nIypZCjudatbOaGEvTQPVBKE64c2bmTWNbuUSYyVsaC4BjiCr/rR/wsoobbchdl1L\n4QFbaQFbPoHtn5q6WX7KO+ESOCwov6JyZEwuZfDNUmwUBNn/aY8PPOtciVx14YLU\nj9uqUfKxkes0VT9+fV7tPfrMpKQ5V/Wr3azQBsxR+86Bbq+68V9r6LS3tbiTnZXv\nEW2qKp0NuQry5KUdymzAtQzZMHDK82ImRVtGJZgOXY0POsusYD9yCQITakoANiKa\nYQ==\n-----END CERTIFICATE-----\n'
TEST_SERVER_KEY = '-----BEGIN PRIVATE KEY-----\nMIIEvQIBADANBgkqhkiG9w0BAQEFAASCBKcwggSjAgEAAoIBAQD7WStLZFCJAhbZ\nmwBp6mUEvfDbDhT7z0Xrpf/pu1awVqMcDODl3RZHsQgpA9UkCVpP6Kbyz2wYsrbh\nACPSZ6dnz9G590uyjSnmFOTdBA4XsMKvhboeFCwUEGySngEyCG1ZQMTAtx0SoKjH\nRA+RMrSTnda/qPNA+jlx9IFLAMqdxarZ2tdTS+f/K1l+eG4pt831rCdkZER6z4oZ\n+hhNprr01vcVziebOJiiUswLpdgteFcOrNCnGd4JhBBtlIXgk2MIv0CIr3r3XwM+\nyZQE67lXkrGeabfMs9Z6cHscAMJXnHZimW1R731SyntW5kSQuRNbe7t4EzuU+v1v\nd0HIQtqjAgMBAAECggEAKAokY3YvfiPfD/spLbYxMXgwjjTIEvUJ5mgjRFCblqu2\ngBltGjEGA5Wn/yClK4Bx6pjdP4Dbb3PIvj8Pdc0dVeQ9PKqwXFkwe36Ilsy2kf+O\ng/eBlpkQDIIxSYnyFs5Q3Q78SNbiwrzlJhkpga/aJEnYk9+OIKO70vNoRVJy9H7f\nzwoZWGVuOa8lwYdVgXUEmW+7ZK1y1+6DDybl9PYNb+aiNRqcfrmVw6mEIjy8XnIB\nXQiQSo5KvSklNi4h9/8IArYoD9HiwEvg2LOXU/+UULPZIeZ3uYRdS3OlUH0MR7iY\n/BA//JoppZFkf1jWHUwVHXOTwSDvm4R5gvklPlgAwQKBgQD+tSwNjykYl46cTXzg\nA4BpY2gO2w2d6vP0tN+30Qzwgb/wvoCbAEeyq0yzAYid45lOwtOV/mfl6vhqkn6N\nlHekyn4qv4i6XM0L22Q1yxDxohtbOaGiKca+gyKJ/hYQPgO6xVpy1QsQRb61JISc\nQy3P2nsUsmgj1FKbZTmdrTp4ZwKBgQD8n6I5UyxCk9CKkDIdIwQLWkByRggx5+d5\n/RXvmFu+JCFeuK44nMDsT1E8QgA6mlcXnvoODV1KbOrteU/WA4BgoMabn1HYrdQM\nEeCPq6i/2u4rryOnyEtIns8yu2HZabW/npbDPtmt/Ucpotn4lOU+9FUrqLdu8DoD\nTdqSEhOWZQKBgBQ0rST6OWlhBIgzwXdH79TsdOHQ0Ni5PdcoziKX6+3cbSydADjL\noeRzoGcG9R6JYq0T2ZMplnZv2Hsj2fRDVeZ1xeKARUl7eSy6n82AqXxxvrfS75ac\nt85/Oqs1w+xP7x3O8Cjx66nDzqgyGG8JCUZW77KpoIdPHaqEMjjm+B97AoGBAKdW\nxwraAXOInpdqtQd/7mnmutH3ee41A6xW7XTso7jsDf7ErwNpMpJWaCVWQviOzCol\ncNZmG+n1BBmSRkQpxZw8Y9MqUfkKDHCCVxJUT0/nIeVl+mRl1RihufaNEWAHGhF4\nZ72loGQUZlM6QNDdMI3nI5PsCrY+Au+1XpdryfXRAoGALb3nHYGBFefMkklDi0gm\nTXCdgVG/+Zn+qCF4MLCzyUbtL9aLTrpbEKTAYnye83GCzrBl7RFDu6QJaZs3sJu1\nenakmGtDxMfi+HeD4A20MEYABf0WKDf84Utf7rbI+u/pz8sHPrZUHb7R43BaMrcv\nD/pFHUUQifCAueYIsrVz8vI=\n-----END PRIVATE KEY-----\n'


differential("select-sync", """
private function main() -> void:
\tvar a: Channel<int> = new Channel<int>(1)
\tvar b: Channel<int> = new Channel<int>(1)
\ta.send(10)
\tselect:
\t\tcase value = a.recv():
\t\t\tprint(value.unwrap_or(-1))
\t\tend
\t\tdefault:
\t\t\tprint("default")
\t\tend
\tend
\tselect:
\t\tcase value = b.recv():
\t\t\tprint(value.unwrap_or(-2))
\t\tend
\t\tcase after(20):
\t\t\tprint("timeout")
\t\tend
\tend
\tb.close()
\tselect:
\t\tcase value = b.recv():
\t\t\tprint(value.unwrap_or(-2))
\t\tend
\t\tdefault:
\t\t\tprint("drained-default")
\t\tend
\tend
\tselect:
\t\tcase ok = b.send(1):
\t\t\tprint(ok)
\t\tend
\tend
end
""")

differential("select-rendezvous", """
import std::time from std as time
private function main() -> void:
\tvar ch: Channel<int> = new Channel<int>(0)
\tvar handle: JoinHandle<int> = thread_spawn(anonymous function [capture ch] () -> int:
\t\tmutable var got: int = -1
\t\tselect:
\t\t\tcase value = ch.recv():
\t\t\t\tgot = value.unwrap_or(-1)
\t\t\tend
\t\t\tcase after(2000):
\t\t\t\tgot = -2
\t\t\tend
\t\tend
\t\treturn got
\tend)
\ttime::sleep_ms(50)
\tselect:
\t\tcase ok = ch.send(44):
\t\t\tprint(ok)
\t\tend
\t\tcase after(2000):
\t\t\tprint("timeout")
\t\tend
\tend
\tprint(handle.join().unwrap_or(-1))
end
""")

differential("select-async", """
import std::async from std as async
private async function sender(ch: Channel<int>) -> Future<bool>:
\tawait async::sleep(20)
\treturn await async::send<int>(ch, 33)
end
private async function run() -> Future<int>:
\tvar ch: Channel<int> = new Channel<int>(0)
\tvar task: Task<bool> = spawn(sender(ch))
\tmutable var got: int = -1
\tselect:
\t\tcase value = ch.recv():
\t\t\tgot = value.unwrap_or(-1)
\t\tend
\t\tcase after(2000):
\t\t\tgot = -2
\t\tend
\tend
\tvar sent: bool = await task
\tif sent:
\t\treturn got
\tend
\treturn -3
end
private async function blocked(ch: Channel<int>) -> Future<int>:
\tselect:
\t\tcase ok = ch.send(99):
\t\t\tif ok:
\t\t\t\treturn 1
\t\t\tend
\t\t\treturn 0
\t\tend
\tend
\treturn -1
end
private async function cancel_run() -> Future<int>:
\tvar ch: Channel<int> = new Channel<int>(0)
\tvar task: Task<int> = spawn(blocked(ch))
\tawait async::sleep(20)
\ttask.cancel()
\tawait async::sleep(20)
\tselect:
\t\tcase value = ch.recv():
\t\t\treturn value.unwrap_or(-1)
\t\tend
\t\tdefault:
\t\t\treturn 5
\t\tend
\tend
\treturn -2
end
private function main() -> void:
\tprint(block_on(run()))
\tprint(block_on(cancel_run()))
end
""")

differential("simd-patterns", r'''
private function main() -> void:
	mutable var xs: int[] = []
	mutable var ys: float[] = []
	for i: int in 0..1000:
		xs.push(i - 500)
		ys.push(float(i) * 0.5)
	end
	print(xs.sum())
	print(xs.contains(-500))
	print(xs.contains(500))
	print(ys.contains(499.5))
	print(ys.contains(0.25))
	mutable var small: int[] = [3, 1, 4]
	print(small.sum())
	print(small.contains(1))
end
''')

differential("crypto-hashes", r'''
import std::crypto from std as crypto

private function main() -> void:
	print(crypto::sha256("abc"))
	print(crypto::sha256(""))
	print(crypto::sha256("héllo, 世界"))
	print(crypto::sha256("a\0b"))
	print(crypto::hmac_sha256("key", "abc"))
	print(crypto::hmac_sha256("", ""))
	print(crypto::hmac_sha256("k\0y", "a\0b"))
	print(len(crypto::random_bytes(16)))
end
''', link_support=True)

# Importing std/crypto without reaching a hash primitive needs
# no link: random_bytes stays in the embedded runtime.
differential("crypto-random-only", """
import std::crypto from std as crypto

private function main() -> void:
	print(len(crypto::random_bytes(8)))
end
""")

differential("https-validation", """
import std::https from std as https

private function err_text(result: Result<string, string>) -> string:
	match result:
		Ok(value):
			return "ok:" + value
		end
		Err(message):
			return message
		end
	end
end

private function main() -> void:
	print(err_text(https::get("http://127.0.0.1/")))
	print(https::get("HTTPS://127.0.0.1:1/").is_err())
	print(err_text(https::get_any_scheme("ftp://127.0.0.1/")))
	print(err_text(https::request("GET", "http://127.0.0.1/", [],
		http_version: "3")))
	print(https::request("GET", "http://127.0.0.1/",
		["Bad Header"]).is_err())
	print(https::request("GET", "http://127.0.0.1/", [],
		ca_pem: "not a pem").is_err())
end
""", link_support=True)

differential("https-embedded-nul", r'''
import std::https from std as https

private function err_text(result: Result<string, string>) -> string:
	match result:
		Ok(value):
			return "ok:" + value
		end
		Err(message):
			return message
		end
	end
end

private async function probe() -> Future<void>:
	var upper: Result<string, string> =
		await https::get_async("HTTPS://127.0.0.1:1/")
	print(err_text(upper))
	var nul: Result<string, string> =
		await https::get_async("https://127.0.0.1:1/\0x")
	print(nul.is_err())
end

private function main() -> void:
	print(err_text(https::get("https://127.0.0.1:1/\0x")))
	print(err_text(https::get_ca("https://127.0.0.1:1/",
		"ca\0pem")))
	print(err_text(https::request("GET", "http://127.0.0.1/", [],
		http_version: "auto\0")))
	block_on(probe())
end
''', link_support=True)

differential("tcp-errors", r'''
import std::tcp from std as tcp

private function main() -> void:
	print(tcp::TcpStream::connect("127.0.0.1", 0).is_err())
	print(tcp::TcpStream::connect("127.0.0.1", 70000).is_err())
	print(tcp::TcpStream::connect("bad\0host", 80).is_err())
	print(tcp::TcpListener::bind(-1).is_err())
	print(tcp::TcpListener::bind(70000).is_err())
end
''', link_support=True)


def start_tcp_echo():
    server = socket.socket()
    server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    server.bind(("127.0.0.1", 0))
    server.listen(8)

    def serve():
        while True:
            try:
                conn, _ = server.accept()
            except OSError:
                return
            with conn:
                while True:
                    data = conn.recv(65536)
                    if not data:
                        break
                    conn.sendall(b"echo:" + data)

    threading.Thread(target=serve, daemon=True).start()
    return server.getsockname()[1]


TCP_PORT = start_tcp_echo()

differential("tcp-echo", """
import std::tcp from std as tcp

private function main() -> void:
	var port: int = args()[0].parse_int().expect("port")
	mutable var stream: tcp::TcpStream =
		tcp::TcpStream::connect("127.0.0.1", port).expect("value")
	print(stream.write("hello").expect("value"))
	print(stream.read(64).expect("value"))
	print(stream.write("a\\0b").expect("value"))
	var reply: string = stream.read(64).expect("value")
	print(len(reply))
	stream.close()
	stream.close()
	print(stream.read(1).is_err())
	print(stream.write("x").is_err())
end
""", args=(str(TCP_PORT),), link_support=True)


_listen_reservation = socket.socket()
_listen_reservation.bind(("127.0.0.1", 0))
LISTEN_PORT = _listen_reservation.getsockname()[1]


def tcp_client_once():
    global _listen_reservation
    if _listen_reservation is not None:
        _listen_reservation.close()
        _listen_reservation = None

    def client():
        for _ in range(200):
            try:
                with socket.create_connection(
                        ("127.0.0.1", LISTEN_PORT), timeout=5) as conn:
                    conn.sendall(b"ping")
                    reply = conn.recv(64)
                    assert reply == b"pong", reply
                return
            except OSError:
                threading.Event().wait(0.05)
        raise AssertionError("listener never accepted")

    threading.Thread(target=client, daemon=True).start()


differential("tcp-listener", """
import std::tcp from std as tcp

private function main() -> void:
	var port: int = args()[0].parse_int().expect("port")
	mutable var listener: tcp::TcpListener = tcp::TcpListener::bind(port)
		.expect("value")
	mutable var stream: tcp::TcpStream = listener.accept().expect("value")
	print(stream.read(64).expect("value"))
	print(stream.write("pong").expect("value"))
	stream.close()
	listener.close()
	listener.close()
	print(listener.accept().is_err())
end
""", args=(str(LISTEN_PORT),), link_support=True,
    before_run=tcp_client_once)

# std/fs file IO through generated C++: the exact and text
# forms differ only in newline translation, and the async
# forms are exact-byte. Both runs share the case directory,
# so the second run overwrites the first run's files with
# the same bytes and prints the same lines.
differential("fs-file-io", r'''
import std::fs from std as fs

private async function async_round_trip() -> Future<string>:
	var written: Result<int, string> =
		await fs::write_async("async.txt", "a\nb\n")
	print(written.unwrap_or(-1))
	var read: Result<string, string> = await fs::read_async("async.txt")
	return read.unwrap_or("?")
end

private function main() -> void:
	print(fs::write("exact.txt", "a\r\nb\rc\nd").unwrap_or(-1))
	print(fs::read("exact.txt").unwrap_or("?") == "a\r\nb\rc\nd")
	print(fs::read_text("exact.txt").unwrap_or("?") == "a\nb\nc\nd")
	print(fs::write_text("text.txt", "a\nb\nc\nd").unwrap_or(-1))
	print(fs::read("text.txt").unwrap_or("?") == "a\r\nb\r\nc\rd")
	print(fs::read_text("text.txt").unwrap_or("?") == "a\nb\nc\nd")
	print(fs::read("no-such-file.txt").is_err())
	print(block_on(async_round_trip()) == "a\nb\n")
end
''')

# std/tls listener: the program binds with the test fixture
# certificate, the client verifies it against the test CA
# and speaks one ping/pong over the handshake. Plain HTTP
# validation errors print first, identically on both
# surfaces.
_tls_reservation = socket.socket()
_tls_reservation.bind(("127.0.0.1", 0))
TLS_LISTEN_PORT = _tls_reservation.getsockname()[1]
_tls_ca = tempfile.NamedTemporaryFile(
    "w", suffix=".pem", delete=False)
_tls_ca.write(TEST_CA_PEM)
_tls_ca.close()


def tls_client_once():
    global _tls_reservation
    if _tls_reservation is not None:
        _tls_reservation.close()
        _tls_reservation = None
    context = ssl.create_default_context(cafile=_tls_ca.name)
    # The fixture CA has no key-usage extension, which
    # strict X.509 verification (Python 3.13 default)
    # rejects; chain and hostname checks stay on.
    if hasattr(ssl, "VERIFY_X509_STRICT"):
        context.verify_flags &= ~ssl.VERIFY_X509_STRICT

    def client():
        for _ in range(200):
            try:
                with socket.create_connection(
                        ("127.0.0.1", TLS_LISTEN_PORT),
                        timeout=5) as raw:
                    with context.wrap_socket(
                            raw,
                            server_hostname="127.0.0.1") as conn:
                        conn.sendall(b"ping")
                        reply = conn.recv(64)
                        assert reply == b"pong", reply
                return
            except OSError:
                threading.Event().wait(0.05)
        raise AssertionError("tls listener never accepted")

    threading.Thread(target=client, daemon=True).start()


differential("tls-listener", """
import std::tls from std as tls

private function main() -> void:
\tvar port: int = args()[0].parse_int().expect("port")
\tprint(tls::TlsListener::bind(port, "", "").is_err())
\tprint(tls::TlsListener::bind(port, "garbage", "garbage").is_err())
\tmutable var listener: tls::TlsListener =
\t\ttls::TlsListener::bind(port, "%s", "%s").expect("value")
\tmutable var stream: tls::TlsStream = listener.accept().expect("value")
\tprint(stream.read(64).expect("value"))
\tprint(stream.write("pong").expect("value"))
\tstream.close()
\tlistener.close()
\tlistener.close()
\tprint(listener.accept().is_err())
end
""" % (TEST_SERVER_PEM.replace("\n", "\\n"),
       TEST_SERVER_KEY.replace("\n", "\\n")),
    args=(str(TLS_LISTEN_PORT),), link_support=True,
    before_run=tls_client_once)

# Listener local_port: bind(0) asks the system for a free
# port and local_port reports the assigned one, so a server
# never guesses a fixed port another process may hold (on
# macOS a wildcard SO_REUSEADDR bind can succeed over a
# loopback listener in the ephemeral range, and clients
# then reach that other process). Both listeners report a
# real, distinct, stable port; a closed listener is Err.
differential("listener-local-port", """
import std::tcp from std as tcp
import std::tls from std as tls

private function main() -> void:
\tvar tcp_listener: tcp::TcpListener =
\t\ttcp::TcpListener::bind(0).expect("value")
\tvar tcp_port: int = tcp_listener.local_port().expect("value")
\tprint(tcp_port > 0)
\tprint(tcp_listener.local_port().expect("value") == tcp_port)
\tvar tls_listener: tls::TlsListener =
\t\ttls::TlsListener::bind(0, "%s", "%s").expect("value")
\tvar tls_port: int = tls_listener.local_port().expect("value")
\tprint(tls_port > 0)
\tprint(tls_port != tcp_port)
\ttcp_listener.close()
\ttls_listener.close()
\tprint(tcp_listener.local_port().is_err())
\tprint(tls_listener.local_port().is_err())
end
""" % (TEST_SERVER_PEM.replace("\n", "\\n"),
       TEST_SERVER_KEY.replace("\n", "\\n")),
    link_support=True)


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *ignored):
        pass

    def _send(self, status, body, extra=()):
        self.send_response(status)
        for name, value in extra:
            self.send_header(name, value)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path == "/hello":
            self._send(200, b"hello http",
                       [("X-Freya", "yes")])
        elif self.path == "/redirect":
            self._send(302, b"", [("Location", "/hello")])
        elif self.path == "/gzip":
            self._send(200, gzip.compress(b"zipped body"),
                       [("Content-Encoding", "gzip")])
        elif self.path == "/slow":
            threading.Event().wait(0.3)
            self._send(200, b"slow body")
        elif self.path == "/cookie":
            self._send(200, b"cookie set",
                       [("Set-Cookie", "session=abc; Path=/")])
        else:
            self._send(404, b"not here")

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        body = self.rfile.read(length)
        marker = self.headers.get("X-Marker", "absent")
        self._send(201, b"posted:" + body + b":" +
                   marker.encode())


class DifferentialHTTPServer(ThreadingHTTPServer):
    # socketserver's default listen backlog is 5. The VM runs
    # one worker thread per async HTTP request, so the
    # async-http-many case alone opens dozens of connections
    # at once (and a second differential case may run beside
    # it on the shared server); the generated C++ pool of 4
    # workers never exceeded the backlog, which masked it.
    # On Windows the excess connections are reset instead of
    # queued, so the VM run failed with a connection error
    # while the native run passed. Size the backlog for the
    # concurrency this suite itself creates.
    request_queue_size = 512
    daemon_threads = True

    def handle_error(self, request, client_address):
        # The cancellation cases deliberately abandon running
        # requests, so a reset peer is expected there; it is
        # not a server failure and must not bury real errors
        # under tracebacks.
        if isinstance(sys.exc_info()[1],
                      (ConnectionResetError, BrokenPipeError)):
            return
        super().handle_error(request, client_address)


def start_http(tls=False):
    server = DifferentialHTTPServer(("127.0.0.1", 0), Handler)
    if tls:
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        with tempfile.NamedTemporaryFile(
                "w", suffix=".pem", delete=False) as cert:
            cert.write(TEST_SERVER_PEM)
            cert_path = cert.name
        with tempfile.NamedTemporaryFile(
                "w", suffix=".pem", delete=False) as key:
            key.write(TEST_SERVER_KEY)
            key_path = key.name
        context.load_cert_chain(cert_path, key_path)
        server.socket = context.wrap_socket(server.socket,
                                            server_side=True)
    threading.Thread(target=server.serve_forever,
                     daemon=True).start()
    return server.server_address[1]


HTTP_PORT = start_http()
HTTPS_PORT = start_http(tls=True)

differential("http-local", """
import std::https from std as https

private async function probe(base: string) -> Future<void>:
	var async_body: Result<string, string> = await https::request_async("GET", base + "/hello", [])
	print(async_body.expect("value"))
	var async_full: Result<https::HttpResponse, string> =
		await https::request_full_async(
		"GET", base + "/hello", [])
	print(async_full.expect("value").status)
end

private function main() -> void:
	var base: string = "http://127.0.0.1:" + args()[0]
	print(https::get_any_scheme(base + "/hello").expect("value"))
	print(https::get_any_scheme(base + "/missing").expect("value"))
	print(https::get_follow(base + "/redirect").expect("value"))
	print(https::get_any_scheme(base + "/redirect").expect("value"))
	print(https::request("POST", base + "/echo",
		["X-Marker: present"], body: "payload").expect("value"))
	print(https::request("GET", base + "/gzip", []).expect("value"))
	mutable var full: https::HttpResponse = https::request_full(
		"GET", base + "/hello", []).expect("value")
	print(full.status)
	print(full.body)
	print(full.version)
	print(https::header(full, "x-freya").unwrap_or("missing"))
	mutable var session: https::Session = https::session()
	mutable var first: https::HttpResponse = session.get(base + "/cookie")
		.expect("value")
	print(first.body)
	print(len(session.cookies))
	block_on(probe(base))
end
""", args=(str(HTTP_PORT),), link_support=True)

differential("https-local", """
import std::https from std as https

private async function probe(base: string, ca: string) -> Future<void>:
	var body: Result<string, string> =
		await https::get_ca_async(base + "/hello", ca)
	print(body.expect("value"))
end

private function main() -> void:
	var base: string = "https://localhost:" + args()[0]
	var ca: string = args()[1]
	var other: string = args()[2]
	print(https::get_ca(base + "/hello", ca).expect("value"))
	print(https::get_ca(base + "/hello", other).is_err())
	print(https::get(base + "/hello").is_err())
	mutable var full: https::HttpResponse = https::request_full(
		"GET", base + "/hello", [], ca_pem: ca).expect("value")
	print(full.status)
	print(full.version)
	print(https::get_follow(base + "/redirect",
		ca_pem: ca).expect("value"))
	block_on(probe(base, ca))
end
""", args=(str(HTTPS_PORT), TEST_CA_PEM, TEST_OTHER_CA_PEM),
    link_support=True)


# ----------------------------------------------------------------
# Reactor hostile cases: many concurrent requests on the
# bounded pool, cancellation of queued and running requests,
# total timeout, timer/request race, and shutdown with a
# request still in flight. Observable output must match the
# VM exactly; only the scheduling mechanism differs.
# ----------------------------------------------------------------

differential("async-http-many", """
import std::https from std as https

private async function fetch(base: string) -> Future<int>:
	var body: Result<string, string> = await https::request_async("GET", base + "/slow", [])
	match body:
		Ok(text):
			return len(text)
		end
		Err(message):
			// Surface the transport error itself: an
			// expect() here once hid a Windows
			// connection reset behind the word "value".
			print(message)
			return -1
		end
	end
end

private async function run(base: string) -> Future<int>:
	mutable var tasks: Task<int>[] = []
	mutable var i: int = 0
	while i < 64:
		tasks.push(spawn(fetch(base)))
		i = i + 1
	end
	mutable var total: int = 0
	for task: Task<int> in tasks:
		total = total + await task
	end
	return total
end

private function main() -> void:
	print(block_on(run("http://127.0.0.1:" + args()[0])))
end
""", args=(str(HTTP_PORT),), link_support=True)

differential("async-http-cancel", """
import std::async from std as async
import std::https from std as https

private async function fetch(base: string) -> Future<int>:
	var body: Result<string, string> = await https::request_async("GET", base + "/slow", [])
	return len(body.expect("value"))
end

private async function run(base: string) -> Future<int>:
	mutable var tasks: Task<int>[] = []
	mutable var i: int = 0
	while i < 12:
		tasks.push(spawn(fetch(base)))
		i = i + 1
	end
	// Cancel half before any completes: queued requests are
	// skipped, running ones are discarded on completion.
	mutable var cancelled: int = 0
	i = 0
	while i < 12:
		if i % 2 == 0 and tasks[i].cancel():
			cancelled = cancelled + 1
		end
		i = i + 1
	end
	await async::yield_now()
	mutable var total: int = 0
	i = 0
	while i < 12:
		if i % 2 == 1:
			total = total + await tasks[i]
		end
		i = i + 1
	end
	print(cancelled)
	return total
end

private function main() -> void:
	print(block_on(run("http://127.0.0.1:" + args()[0])))
end
""", args=(str(HTTP_PORT),), link_support=True)

differential("async-http-timeout", """
import std::https from std as https

private async function run(base: string) -> Future<void>:
	var body: Result<string, string> = await https::request_async("GET", base + "/slow", [], total_timeout_ms: 50)
	print(body.is_err())
	var ok: Result<string, string> = await https::request_async("GET", base + "/hello", [], total_timeout_ms: 5000)
	print(ok.expect("value"))
end

private function main() -> void:
	block_on(run("http://127.0.0.1:" + args()[0]))
end
""", args=(str(HTTP_PORT),), link_support=True)

differential("async-timer-http-race", """
import std::async from std as async
import std::https from std as https

private async function fetch(base: string) -> Future<string>:
	var body: Result<string, string> = await https::request_async("GET", base + "/slow", [])
	return body.expect("value")
end

private async function run(base: string) -> Future<void>:
	var task: Task<string> = spawn(fetch(base))
	await async::sleep(10)
	print("slept")
	print(await task)
end

private function main() -> void:
	block_on(run("http://127.0.0.1:" + args()[0]))
end
""", args=(str(HTTP_PORT),), link_support=True)

differential("async-shutdown-pending", """
import std::https from std as https

private async function fetch(base: string) -> Future<void>:
	var body: Result<string, string> = await https::request_async("GET", base + "/slow", [])
	print(body.expect("value"))
end

private async function run(base: string) -> Future<void>:
	var task: Task<void> = spawn(fetch(base))
	print("returning")
end

private function main() -> void:
	block_on(run("http://127.0.0.1:" + args()[0]))
	print("done")
end
""", args=(str(HTTP_PORT),), link_support=True)

# ----------------------------------------------------------------
# Project form: the default multi-file CMake project. The
# generated graph renders CMakeLists.txt, one module library
# per Freya module, a runtime library, and the imported
# support archive when needed. CMake is required; when none
# is found the check fails loudly instead of losing coverage.
# ----------------------------------------------------------------

def project_binary(project):
    for candidate in (project / "build" / "app",
                      project / "build" / "app.exe",
                      project / "build" / "Release" / "app.exe",
                      project / "build" / "Debug" / "app.exe"):
        if candidate.exists():
            return candidate
    return project / "build" / "app"


def _project_differential(name, files, entry, args=(),
                         link_support=False, edit=None):
    """files maps relative paths to Freya sources. edit is
    (relative path, new text, module unit file name): after
    the first build, the module is edited, the project
    regenerated, and the rebuild must recompile only that
    module unit (plus the link), with output matching the VM
    on the edited sources."""
    cmake = shutil.which("cmake")
    check(name + " cmake-present", cmake is not None,
          "cmake is required for the project differential")
    if cmake is None:
        return
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        for relative, text in files.items():
            target = work / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(text, encoding="utf-8")
        env = dict(os.environ)
        vm = subprocess.run([FREYA, "run", "--no-jit", entry,
                             *args], capture_output=True,
                            timeout=60, cwd=work, env=env)
        project = work / "project"
        build = subprocess.run(
            [FREYA, "build", "--target", "cpp", entry,
             "--out-dir", str(project), "--name", "app"],
            capture_output=True, timeout=60, cwd=work, env=env)
        check(name + " generate", build.returncode == 0,
              build.stderr.decode(errors="replace"))
        if build.returncode != 0:
            return
        check(name + " layout",
              (project / "CMakeLists.txt").exists()
              and (project / "src" / "freya_runtime.cpp").exists()
              and (project / "src" / "freya_runtime.hpp").exists()
              and (project / "src" / "freya_program.hpp").exists()
              and (project / "src" / "main.cpp").exists(),
              "generated project layout is incomplete")
        module_units = sorted(
            (project / "src").glob("module_*.cpp"))
        check(name + " module-units", len(module_units) >= 2,
              f"expected per-module units, found "
              f"{[unit.name for unit in module_units]}")
        bundle = project / ("freya_cpp_support_bundle.lib"
                            if platform.system() == "Windows"
                            else "libfreya_cpp_support_bundle.a")
        check(name + " support-archive",
              bundle.exists() == link_support,
              "support archive presence does not match the "
              "program's primitives")
        if link_support:
            check(name + " sibling-archive",
                  bundle.read_bytes()
                  == Path(SUPPORT_BUNDLE).read_bytes(),
                  "project archive differs from the bundle "
                  "target")
        configure = subprocess.run(
            [cmake, "-S", str(project), "-B",
             str(project / "build"),
             "-DCMAKE_BUILD_TYPE=Release",
             *CMAKE_GENERATOR_ARGS],
            capture_output=True, timeout=300, env=env)
        check(name + " configure", configure.returncode == 0,
              (configure.stdout + configure.stderr).decode(
                  errors="replace")[-2000:])
        if configure.returncode != 0:
            return
        compiled = subprocess.run(
            [cmake, "--build", str(project / "build"),
             "--config", "Release", "-j", "2"],
            capture_output=True, timeout=600, env=env)
        check(name + " build", compiled.returncode == 0,
              (compiled.stdout + compiled.stderr).decode(
                  errors="replace")[-3000:])
        if compiled.returncode != 0:
            return
        native = run_native(project_binary(project), args,
                            b"", env, cwd=work)
        check(name + " match",
              native.stdout == vm.stdout
              and native.stderr == vm.stderr
              and native.returncode == vm.returncode,
              f"vm rc={vm.returncode} out={vm.stdout!r} "
              f"err={vm.stderr!r}; native "
              f"rc={native.returncode} out={native.stdout!r} "
              f"err={native.stderr!r}")
        if edit is None:
            return
        relative, new_text, unit_name = edit
        # Simulate the same-second relink hazard
        # deterministically: backdate the generated sources
        # below the oldest object, so only the edited unit
        # (rewritten and stamped at the next whole second by
        # regeneration) can trigger work, then pin the
        # executable late in the regeneration second. The
        # headers keep their stamps: the precompiled header
        # records them and Clang rejects a moved header
        # mtime in either direction. The
        # recompiled object then shares the executable's
        # second, which a second-granularity build tool (the
        # macOS make) compares as no newer: without a link
        # dependency on the generated sources themselves it
        # recompiles the unit, skips the relink, and the
        # stale binary fails edited-match below.
        objects = [path for path in
                   (project / "build").rglob("*")
                   if path.suffix in (".o", ".obj")]
        if objects:
            backdated = min(path.stat().st_mtime
                            for path in objects) - 10
            for path in [project / "CMakeLists.txt",
                         *(project / "src").glob("*.cpp")]:
                stamp = min(backdated,
                            path.stat().st_mtime)
                os.utime(path, (stamp, stamp))
        (work / relative).write_text(new_text,
                                     encoding="utf-8")
        vm = subprocess.run([FREYA, "run", "--no-jit", entry,
                             *args], capture_output=True,
                            timeout=60, cwd=work, env=env)
        # Regenerate early in a second so the rebuild's
        # compile normally finishes inside it, before the
        # changed unit's stamp.
        while time.time() % 1 > 0.3:
            time.sleep(0.01)
        regen = subprocess.run(
            [FREYA, "build", "--target", "cpp", entry,
             "--out-dir", str(project), "--name", "app"],
            capture_output=True, timeout=60, cwd=work, env=env)
        check(name + " regenerate", regen.returncode == 0,
              regen.stderr.decode(errors="replace"))
        edited_unit = next(
            (unit for unit in
             (project / "src").glob("module_*.cpp")
             if unit.name.endswith(unit_name)), None)
        # The pin simulates second-granularity comparison;
        # the Visual Studio generator ignores LINK_DEPENDS
        # and compares at tick granularity, where the real
        # (unpinned) object is newer than the executable.
        if (edited_unit is not None
                and platform.system() != "Windows"):
            pinned = edited_unit.stat().st_mtime - 0.01
            binary = project_binary(project)
            os.utime(binary, (pinned, pinned))
            for archive in (project / "build").rglob("*"):
                if archive.suffix in (".a", ".lib"):
                    os.utime(archive, (pinned, pinned))
        rebuilt = subprocess.run(
            [cmake, "--build", str(project / "build"),
             "--config", "Release", "-j", "2"],
            capture_output=True, timeout=600, env=env)
        log = (rebuilt.stdout + rebuilt.stderr).decode(
            errors="replace")
        check(name + " incremental",
              rebuilt.returncode == 0
              and unit_name in log
              and "freya_runtime.cpp" not in log
              and "freya_helpers.cpp" not in log,
              "one-module edit recompiled more than its "
              f"unit:\n{log[-2000:]}")
        native = run_native(project_binary(project), args,
                            b"", env, cwd=work)
        check(name + " edited-match",
              native.stdout == vm.stdout
              and native.returncode == vm.returncode,
              f"vm out={vm.stdout!r}; native "
              f"out={native.stdout!r}")


project_differential("project-multi-module", {
    "build.frey": """
import std::build from std as build

public function targets(b: build::Builder) -> build::Graph:
	b.crate("mathx", root: "mathx.frey")
	b.crate("textx", root: "textx.frey")
	var app: build::Target = b.freya_binary("app", entry: "main.frey", srcs: ["mathx.frey", "textx.frey"])
	return b.graph([app])
end
""",
    "main.frey": """
import mathx from mathx
import textx from textx

private function main() -> void:
	print(textx::label(mathx::square(9)))
end
""",
    "mathx.frey": """
public function square(x: int) -> int:
	return x * x
end
""",
    "textx.frey": """
public function label(value: int) -> string:
	return "value={value}"
end
""",
}, "main.frey", edit=("mathx.frey", """
public function square(x: int) -> int:
	return x * x + 1
end
""", "_mathx.cpp"))

project_differential("project-support-async", {
    "build.frey": """
import std::build from std as build

public function targets(b: build::Builder) -> build::Graph:
	b.crate("helper", root: "helper.frey")
	var app: build::Target = b.freya_binary("app", entry: "main.frey", srcs: ["helper.frey"])
	return b.graph([app])
end
""",
    "main.frey": """
import std::crypto from std as crypto
import helper from helper

private function main() -> void:
	print(crypto::sha256("abc"))
	print(helper::answer())
end
""",
    "helper.frey": """
public function answer() -> int:
	return 42
end
""",
}, "main.frey", link_support=True)


def _bazel_render_check():
    """The Bazel backend renders the same graph; building it
    needs a Bazel workspace with network-fetched rules, so
    the differential pins the rendered files and leaves the
    build to workspaces that select that backend."""
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        (work / "program.frey").write_text(
            "private function main() -> void:\n\tprint(1)\nend\n",
            encoding="utf-8")
        project = work / "project"
        build = subprocess.run(
            [FREYA, "build", "--target", "cpp", "program.frey",
             "--backend", "bazel", "--out-dir", str(project)],
            capture_output=True, timeout=60, cwd=work)
        check("project-bazel generate",
              build.returncode == 0,
              build.stderr.decode(errors="replace"))
        build_bazel = project / "BUILD.bazel"
        check("project-bazel files",
              build_bazel.exists()
              and (project / "MODULE.bazel").exists()
              and not (project / "CMakeLists.txt").exists(),
              "bazel project files are wrong")
        if build_bazel.exists():
            text = build_bazel.read_text(encoding="utf-8")
            check("project-bazel graph",
                  "freya_runtime" in text
                  and "cc_binary" in text
                  and "add_library" not in text,
                  "BUILD.bazel does not render the graph")
        native = subprocess.run(
            [FREYA, "build", "--target", "cpp", "program.frey",
             "--backend", "native", "--generate-only",
             "--out-dir", str(work / "native-project")],
            capture_output=True, timeout=60, cwd=work)
        check("project-native-generate-only",
              native.returncode == 0
              and (work / "native-project" / "src" /
                   "main.cpp").exists()
              and not (work / "native-project" /
                       "CMakeLists.txt").exists()
              and not (work / "native-project" /
                       "BUILD.bazel").exists(),
              f"rc={native.returncode} "
              f"err={native.stderr.decode(errors='replace')!r}")


bazel_render_check()


# ----------------------------------------------------------------
# Cycles: the generated collector must reclaim what the VM
# collects, with identical observable output.
# ----------------------------------------------------------------

differential("cycle-two-node", """
private struct Node:
	public items: Node[]
	public value: int
end

private function main() -> void:
	mutable var total: int = 0
	mutable var i: int = 0
	while i < 20000:
		mutable var a: Node[] = [Node { items: [], value: i }]
		mutable var b: Node[] = [Node { items: a, value: i + 1 }]
		a[0].items = b
		total = total + a[0].items[0].value
		i = i + 1
	end
	print(total)
end
""")

differential("cycle-map-set", """
private struct Box:
	public held: Map<string, Box>
	public tags: Set<string>
	public value: int
end

private function main() -> void:
	mutable var total: int = 0
	mutable var i: int = 0
	while i < 5000:
		mutable var a: Box = Box { held: Map<string, Box> {}, tags: Set<string> {},
			value: i }
		mutable var b: Box = Box { held: Map<string, Box> {}, tags: Set<string> {},
			value: i + 2 }
		a.held.insert("b", b)
		b.held.insert("a", a)
		a.tags.add("x")
		total = total + a.held.get("b").expect("value").value
		i = i + 1
	end
	print(total)
end
""")

differential("cycle-closure-cell", """
private function main() -> void:
	mutable var total: int = 0
	mutable var i: int = 0
	while i < 5000:
		mutable var box: (Function() -> int)[] = []
		mutable var step: int = i
		mutable var f: Function() -> int = anonymous function [capture box, step] () -> int:
			return len(box) + step
		end
		box.push(f)
		total = total + box[0]()
		i = i + 1
	end
	print(total)
end
""")

differential("cycle-enum-dyn", """
private enum Tree:
	Leaf(int)
	Branch(Tree[])
end

private trait Named:
	public function name(self: Self) -> string
end

private struct Holder:
	public held: dyn Named[]
	public value: int
end

impl Named for Holder:
	public function name(self: Holder) -> string:
		return "holder"
	end
end

private function main() -> void:
	mutable var total: int = 0
	mutable var i: int = 0
	while i < 5000:
		mutable var tree: Tree = Tree::Branch([Tree::Leaf(i)])
		mutable var holder: Holder = Holder { held: [], value: i }
		holder.held = [holder]
		match tree:
			Tree::Branch(children):
				total = total + len(children)
			end
			Tree::Leaf(value):
				total = total + value
			end
		end
		total = total + len(holder.held)
		i = i + 1
	end
	print(total)
end
""")

# Leak evidence on Linux: the cycle programs under ASan/LSan
# must exit clean. Other platforms have no leak sanitizer in
# the documented compiler route, so the check is Linux-only
# and says so instead of silently passing.
if (platform.system() == "Linux" and KIND == "posix"
        and SHARD_INDEX == 0):
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        program = work / "program.frey"
        program.write_text("""
private struct Node:
	public items: Node[]
	public value: int
end

private function main() -> void:
	mutable var i: int = 0
	while i < 20000:
		mutable var a: Node[] = [Node { items: [], value: i }]
		mutable var b: Node[] = [Node { items: a, value: i + 1 }]
		a[0].items = b
		i = i + 1
	end
	print("done")
end
""", encoding="utf-8")
        build = subprocess.run(
            [FREYA, "build", "--target", "cpp", "program.frey",
             "--single-file", "-o", "program.cpp"],
            capture_output=True, timeout=30, cwd=work)
        check("cycle-leak build", build.returncode == 0,
              build.stderr.decode(errors="replace"))
        compiled = compile_cpp(
            work / "program.cpp", work / "program", True,
            extra=("-fsanitize=address,leak",))
        check("cycle-leak cxx", compiled.returncode == 0,
              (compiled.stdout + compiled.stderr).decode(
               errors="replace")[-3000:])
        if compiled.returncode == 0:
            native = run_native(work / "program", (), b"",
                                dict(os.environ))
            check("cycle-leak clean",
                  native.returncode == 0
                  and native.stdout == b"done\n"
                  and b"LeakSanitizer" not in native.stderr,
                  f"rc={native.returncode} "
                  f"err={native.stderr.decode(errors='replace')[:1000]}")

def run_jobs():
    def timed(function, args, kwargs):
        start = time.monotonic()
        try:
            function(*args, **kwargs)
        finally:
            elapsed = time.monotonic() - start
            if elapsed > 20:
                name = args[0] if args else function.__name__
                print(f"slow case {name}: {elapsed:.0f}s",
                      flush=True)

    with ThreadPoolExecutor(max_workers=JOBS) as pool:
        futures = [pool.submit(timed, function, args, kwargs)
                   for function, args, kwargs in _jobs]
        for future in as_completed(futures):
            error = future.exception()
            if error is not None:
                check("job-exception", False, repr(error))


run_jobs()
print(f"{checks} checks, {len(failures)} failures")
sys.exit(1 if failures else 0)
