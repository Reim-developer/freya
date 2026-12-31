# Getting started

Freya is a statically typed programming language. A program is
type-checked as a whole before anything runs, so a type error means
no part of the program executes. Checked programs compile to
bytecode for a stack-based virtual machine, and hot functions
compile further to native code with a baseline JIT on supported
platforms. Source files use the `.frey` extension.

This guide teaches the language in reading order. The
[language reference](../reference/lexical.md) states the exact
rules, and the [standard library reference](../stdlib/index.md)
documents every library function. Every Freya example in this
documentation is extracted and run or checked by the test suite,
so the output shown is the output produced, and every example
stands in the canonical `freya fmt` layout.

## Building Freya

Freya is implemented in C11 and builds with Bazel:

```sh
bazel build //:freya
bazel test //...
bazel run //:freya -- --version
```

`bazel build //:dist` produces a distribution archive
(`bazel-bin/dist.tar.gz`) with `bin/freya` and the standard
library modules under `share/freya/std/`. Linux, macOS, and
Windows are supported on x86-64 and ARM64 with GCC, Clang, or
MSVC. The commands below write `freya` for the built binary;
substitute `bazel-bin/freya` when running from a build tree, or
`bazel run //:freya --` to run through Bazel.

## Hello, Freya

Save this program as `hello.frey`:

```freya run
PRIVATE FUNCTION greet(IMMUTABLE VALUE name: string) RETURNS IMMUTABLE VALUE void:
	print("hello, " + name)
END FUNCTION greet

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
	greet("freya")
END FUNCTION main
```

**Results**

```text
hello, freya
```

Run it, check it without running, or inspect its bytecode:

```sh
freya run hello.frey
freya check hello.frey
freya disasm hello.frey
```

Four ideas are already visible:

- Execution starts at `main`, which takes no parameters and returns
  `void` or `integer`. An `integer` result becomes the exit status.
- Blocks open with a colon and close with `END`. Indentation is for
  reading only and carries no meaning.
- Every parameter, variable, and return type carries an explicit
  annotation (`name: string`, `RETURNS IMMUTABLE VALUE void`). Freya has no type
  inference for declarations.
- `print` writes one value and a newline. The `+` operator
  concatenates strings.

Functions may be called before their definition in the same module,
so declaration order does not matter.

## A first tour

The next program uses variables, a loop, and string interpolation.
`IMMUTABLE VALUE VARIABLE` declares an immutable binding and
`MUTABLE VALUE VARIABLE` a mutable one:

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
	IMMUTABLE VALUE VARIABLE limit: integer = 5
	MUTABLE VALUE VARIABLE total: integer = 0

	FOR IMMUTABLE VALUE i: integer IN 1..=limit:
		BIND total + i TO total
	END

	print("sum 1..={limit} is {total}")
END FUNCTION main
```

**Results**

```text
sum 1..=5 is 15
```

`1..=limit` is an inclusive range; `1..limit` would stop before
`limit`. Inside a string, `{expr}` interpolates an expression,
formatted the way `print` formats it.

## Errors stop the program before it starts

Because checking happens first, this program prints nothing at all.
The diagnostic names the file, line, and column:

```freya compile-error
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
	print("before")

	IMMUTABLE VALUE VARIABLE count: integer = "three"

	print(count)
END FUNCTION main
```

**Error**

```text
expected integer, found string
```

Runtime errors are reported the same way and exit with status 1:

```freya runtime-error
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
	print(1 / 0)
END FUNCTION main
```

**Error**

```text
division by zero
```

There is no implicit numeric conversion either: `1 + 2.5` is a type
error, and the conversion is written out as `1 AS float + 2.5` or
`1 + (2.5 AS integer)`. Explicitness is a theme of the language: what the
program does is what the source says.

## A standard project

A project, as opposed to a single file, carries two
standard files: `deps.frey` (package name, version, and
dependencies, declared through `std/deps`) and
`build.frey` (the declared targets).
`freya new <name>` creates both plus `src/main.frey`
and a declared `tests/<name>_test.frey` test module in a
new directory (bare `freya new` does the same in
the current directory), and
`freya build` in that directory builds every declared
target while `freya test` runs the declared test target. See [Build system](build-system.md) and
[Packages](packages.md).

The everyday project workflow needs no CMake or other
build-system knowledge:

```sh
freya new demo
cd demo
freya run src/main.frey
freya build
freya test
freya doctor
```

`freya build` produces no artifact: it checks the declared
targets, and programs run with `freya run`. `freya doctor`
checks that this install resolves its standard library and
names the fix when it does not.

## Where to go next

- [Values and control flow](values-and-control-flow.md) covers the
  scalar types, strings, arrays, and loops.
- [Functions and closures](functions-and-closures.md) covers
  parameters, function values, and capture rules.
- The runnable programs in the repository `examples/` directory
  tour one feature each, from `examples/fib.frey` to
  `examples/generators.frey`.

---

Previous: [Introduction](../README.md) | Next: [Values and control flow](values-and-control-flow.md)
