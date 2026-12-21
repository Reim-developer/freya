#!/usr/bin/env python3
"""Differential tests for the C++ code generation target.

Each corpus program runs twice: through the VM (`freya run
--no-jit`) and as a native binary compiled from the C++20 source
that `freya build --target cpp` emits. Stdout, stderr, and exit
status must match exactly. Unsupported constructs must fail at
build time with a diagnostic naming the construct.

A system C++ compiler is required; when none is found the test
fails loudly instead of silently losing coverage. CXX is honored
first, then a compiler derived from CC, then c++/g++/clang++/cl.
"""

import os
import platform
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

FREYA = str(Path(sys.argv[1]).resolve())
EXAMPLES = Path(sys.argv[2]).resolve()
failures = []
checks = 0


def check(name, condition, detail=""):
    global checks
    checks += 1
    if not condition:
        failures.append(f"{name}: {detail}")
        print(f"FAIL {name}: {detail}")


def find_compiler():
    """Returns (kind, argv_prefix) for the system C++ compiler."""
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
                [str(vswhere), "-latest", "-products", "*",
                 "-requires",
                 "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                 "-property", "installationPath"],
                capture_output=True, text=True, timeout=60)
            install = result.stdout.strip()
            if install:
                arch = "arm64" if platform.machine().lower() in (
                    "arm64", "aarch64") else "x64"
                vcvars = Path(install) / "VC" / "Auxiliary" / \
                    "Build" / "vcvarsall.bat"
                if vcvars.exists():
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


def compile_cpp(source_path, binary_path, optimize):
    if KIND == "msvc":
        args = COMPILER + ["/nologo", "/std:c++20", "/EHsc",
                           "/O2" if optimize else "/Od",
                           f"/Fe:{binary_path}", str(source_path)]
    else:
        args = COMPILER + ["-std=c++20",
                           "-O2" if optimize else "-O0",
                           "-Wall", "-Wextra",
                           str(source_path), "-o", str(binary_path),
                           "-pthread"] + \
            ([] if platform.system() == "Windows" else ["-ldl"])
    return subprocess.run(args, capture_output=True, timeout=300)


def run_native(binary, args, stdin, env):
    return subprocess.run([str(binary), *args], input=stdin,
                          capture_output=True, timeout=30, env=env)


def differential(name, source, args=(), stdin=b"", env_extra=None,
                 optimize=False):
    """source is Freya text, or a Path to an existing program."""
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
        env = dict(os.environ)
        if env_extra:
            env.update(env_extra)
        vm = subprocess.run(
            [FREYA, "run", "--no-jit", entry, *args],
            input=stdin, capture_output=True, timeout=30,
            cwd=work if not isinstance(source, Path) else None,
            env=env)
        generated = work / "program.cpp"
        build = subprocess.run(
            [FREYA, "build", "--target", "cpp", entry,
             "-o", str(generated)],
            capture_output=True, timeout=30,
            cwd=work if not isinstance(source, Path) else None,
            env=env)
        check(name + " build", build.returncode == 0,
              build.stderr.decode(errors="replace"))
        if build.returncode != 0:
            return
        binary = work / ("program.exe" if KIND == "msvc"
                         else "program")
        compiled = compile_cpp(generated, binary, optimize)
        check(name + " cxx", compiled.returncode == 0,
              (compiled.stdout + compiled.stderr).decode(
               errors="replace")[:2000])
        if compiled.returncode != 0:
            return
        native = run_native(binary, args, stdin, env)
        check(name + " match",
              native.stdout == vm.stdout
              and native.stderr == vm.stderr
              and native.returncode == vm.returncode,
              f"vm rc={vm.returncode} out={vm.stdout!r} "
              f"err={vm.stderr!r}; native rc={native.returncode} "
              f"out={native.stdout!r} err={native.stderr!r}")


def unsupported(name, source, needle):
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        program = work / "program.frey"
        program.write_text(source, encoding="utf-8")
        build = subprocess.run(
            [FREYA, "build", "--target", "cpp", "program.frey",
             "-o", "program.cpp"],
            capture_output=True, timeout=30, cwd=work)
        check(name, build.returncode == 1
              and needle in build.stderr.decode(errors="replace")
              and not (work / "program.cpp").exists(),
              f"rc={build.returncode} "
              f"err={build.stderr.decode(errors='replace')!r}")


CORPUS = [
    ("scalars", """
function main() -> void:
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
function main() -> void:
	print(9223372036854775807 + 1)
end
"""),
    ("division-error", """
function main() -> void:
	let zero: int = 0
	print(1 / zero)
end
"""),
    ("strings", r"""
function main() -> void:
	let text: string = "héllo, 世界"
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
function main() -> void:
	var xs: int[] = [3, 1, 2]
	var alias: int[] = xs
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
	var total: int = 0
	for x: int in xs:
		total = total + x
	end
	print(total)
end
"""),
    ("maps-sets", """
function main() -> void:
	var counts: Map<string, int> = Map<string, int> { "a": 1, "b": 2, "a": 3 }
	print(counts.get("a").unwrap_or(0))
	print(counts.insert("b", 5).unwrap_or(0))
	print(counts.remove("a").unwrap_or(0))
	counts.insert("a", 7)
	for entry: (string, int) in counts:
		print("{entry.0}={entry.1}")
	end
	var seen: Set<int> = Set<int> { 3, 1, 3, 2 }
	print(len(seen))
	print(seen.add(2))
	print(seen.contains(1))
	var elements: int[] = seen.elements()
	print(elements.sort().sum())
end
"""),
    ("structs-enums-match", """
struct Point:
	x: int
	y: int
end

enum Shape:
	Circle(int)
	Rect(Point)
	Unit
end

function area(shape: Shape) -> int:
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

function main() -> void:
	print(area(Shape::Circle(2)))
	print(area(Shape::Rect(Point { x: 3, y: 9 })))
	print(area(Shape::Unit))
	let pair: (int, string) = (7, "seven")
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
    ("traits-dyn", """
trait Show:
	function show(self: Self) -> string
end

trait Named: Show:
	function name(self: Self) -> string
end

struct Item:
	label: string
	count: int
end

impl Show for Item:
	function show(self: Item) -> string:
		return "{self.label} x{self.count}"
	end
end

impl Named for Item:
	function name(self: Item) -> string:
		return self.label
	end
end

function describe(value: dyn Named) -> string:
	return "{value.name()}: {value.show()}"
end

function main() -> void:
	let item: Item = Item { label: "bolt", count: 4 }
	print(describe(item))
	var items: (dyn Show)[] = [item]
	print(items[0].show())
end
"""),
    ("classes", """
class Counter:
	n: int
	pub init(start: int):
		self.n = start
	end
	pub function bump(var self: Self, by: int) -> int:
		self.n = self.n + by
		return self.n
	end
	pub property value: int:
		return self.n
	end
	pub property value set(next: int):
		self.n = next
	end
end

function main() -> void:
	var counter: Counter = Counter::new(10)
	print(counter.bump(5))
	counter.value = 100
	print(counter.value)
	var copy: Counter = counter
	copy.value = 1
	print(counter.value)
	print(copy.value)
end
"""),
    ("closures-generics", """
function identity<T>(value: T) -> T:
	return value
end

struct Box<T>:
	value: T
end

function main() -> void:
	print(identity<int>(42))
	print(identity<string>("freya"))
	let boxed: Box<Box<int>> = Box<Box<int>> { value: Box<int> { value: 7 } }
	print(boxed.value.value)
	var callbacks: (fn() -> int)[] = []
	for i: int in 0..3:
		callbacks.push(fn() -> int => i * 10)
	end
	print(callbacks[0]() + callbacks[1]() + callbacks[2]())
	var total: int = 0
	let add: fn(int) -> void = fn(n: int) -> void:
		total = total + n
	end
	add(5)
	add(6)
	print(total)
end
"""),
    ("option-result-try", """
function parse(text: string) -> Result<int, string>:
	let value: int = text.parse_int()?
	return Ok(value * 2)
end

function main() -> void:
	print(parse("21").unwrap_or(-1))
	print(parse("nope").is_err())
	let maybe: Option<int> = Some(3)
	print(maybe.map(fn(n: int) -> int => n + 1).unwrap_or(0))
	let none: Option<int> = None
	print(none.unwrap_or(9))
end
"""),
    ("generators-iterators", """
generator function squares(limit: int) -> Iterator<int>:
	for i: int in 0..limit:
		yield i * i
	end
end

function main() -> void:
	print(squares(5).sum())
	print([1, 2, 3, 4].map(fn(n: int) -> int => n * 2)
		.filter(fn(n: int) -> bool => n > 4).sum())
	for pair: Pair<int, string> in ["a", "b"].enumerate():
		print("{pair.first}:{pair.second}")
	end
	print([10, 20, 30].zip([1, 2]).count())
end
"""),
    ("defer-using", """
struct Guard:
	name: string
end

impl Guard:
	function close(var self: Guard) -> void:
		print("close {self.name}")
	end
end

function work() -> int:
	defer fn() -> void:
		print("deferred")
	end
	using guard: Guard = Guard { name: "g" }:
		print("inside")
		return 7
	end
end

function main() -> void:
	print(work())
end
"""),
    ("recursion-limit", """
function dive(n: int) -> int:
	return dive(n + 1)
end

function main() -> void:
	print(dive(0))
end
"""),
    ("asserts", """
function main() -> void:
	assert_eq([1, 2], [1, 2])
	assert_ne("a", "b")
	assert_true(1 < 2, "math")
	print("ok")
end
"""),
    ("assert-failure", """
function main() -> void:
	assert_eq(4, 5, "math")
end
"""),
    ("json", r"""
import "std/json" as json

function main() -> void:
	let parsed: Result<JsonValue, string> =
		json.parse("{{\"a\": [1, 2.5, null], \"a\": 3}")
	match parsed:
		Ok(value):
			print(json.stringify(value))
		end
		Err(message):
			print(message)
		end
	end
	match json.parse("[1,"):
		Ok(value):
			print("unexpected")
		end
		Err(message):
			print(message)
		end
	end
	print(json.stringify(JsonValue::Number(-0.0)))
end
"""),
    ("async", """
import "std/async" as async

async function compute(n: int) -> Future<int>:
	await async.sleep(1)
	return n * 2
end

async function run() -> Future<int>:
	let task: Task<int> = std.spawn(compute(20))
	let other: int = await compute(1)
	return await task + other
end

function main() -> void:
	print(std.block_on(run()))
end
"""),
    ("async-cancel", """
import "std/async" as async

async function slow() -> Future<int>:
	await async.sleep(10000)
	return 1
end

async function run() -> Future<string>:
	let task: Task<int> = std.spawn(slow())
	print(task.cancel())
	await async.yield_now()
	return "cancelled"
end

function main() -> void:
	print(std.block_on(run()))
end
"""),
    ("threads-channels", """
function main() -> void:
	let channel: Channel<int> = std.channel<int>(2)
	let handle: JoinHandle<int> = std.thread_spawn(fn() -> int:
		channel.send(40)
		channel.send(2)
		channel.close()
		return 7
	end)
	var total: int = 0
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
    ("ffi", """
unsafe extern function labs(x: int) -> int from "c" symbol "labs"
unsafe extern function c_strlen(s: string) -> u64 from "c" symbol "strlen"

function main() -> void:
	print(unsafe labs(-42))
	print(unsafe c_strlen("freya"))
end
"""),
    ("reflection", """
import "std/reflect" as reflect
import "std/json" as json

struct Config:
	host: string
	port: int
end

function main() -> void:
	let config: Config = Config { host: "localhost", port: 8080 }
	print(reflect.type_name<Config>(config))
	match reflect.to_json<Config>(config):
		Ok(value):
			print(json.stringify(value))
		end
		Err(message):
			print(message)
		end
	end
	match reflect.get_field<Config>(config, "port"):
		Ok(value):
			print(json.stringify(value))
		end
		Err(message):
			print(message)
		end
	end
end
"""),
    ("exit-code", """
import "std/env" as env

function main() -> int:
	print("before")
	return 7
end
"""),
    ("args-env", """
function main() -> void:
	print(std.args().join(","))
	print(std.env("FREYA_DIFF_MODE").unwrap_or("unset"))
end
"""),
    ("stdin", """
import "std/io" as io

function main() -> void:
	match io.read_line():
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
import "std/random" as random

function main() -> void:
	random.seed(42)
	print(random.int(1, 100))
	print(random.int(1, 100))
end
"""),
    ("modules", """
import "std/strings" as strings
import "std/math" as math
import "std/collections" as collections

function main() -> void:
	print(strings.pad_left("42", 5, "0"))
	print(math.gcd(48, 36))
	var heap: collections.Heap<int> = collections.heap_new<int>()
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

# Examples through the codegen target: hello and the realistic
# word_count program at -O2, a representative subset at -O0. The
# full example corpus runs through the VM in e2e_freya.
for name in ["hello.frey", "word_count.frey"]:
    differential("example-" + name, EXAMPLES / name, optimize=True)
for name in ["core.frey", "collections.frey", "traits.frey",
             "classes.frey", "async.frey", "threads.frey",
             "json.frey", "reflection.frey", "ffi.frey",
             "generators.frey"]:
    differential("example-" + name, EXAMPLES / name)

unsupported("unsupported-crypto", """
import "std/crypto" as crypto

function main() -> void:
	print(crypto.sha256("freya"))
end
""", "crypto.sha256")

unsupported("unsupported-https", """
import "std/https" as https

function main() -> void:
	print(https.get("https://example.com").is_ok())
end
""", "std/https")

print(f"{checks} checks, {len(failures)} failures")
sys.exit(1 if failures else 0)
