# Getting started

Install Freya as described in [Installing Freya](install.md),
or build it from source with Bazel:

```sh
bazel build //:freya
bazel run //:freya -- --version
```

The commands below write `freya` for the installed or built
binary. Source files use the `.frey` extension.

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

## Variables, loops, and interpolation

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

## Compile-time and runtime errors

A type error prevents execution, so this program prints
nothing:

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

There is no implicit numeric conversion: `1 + 2.5` is a type
error. Write the conversion explicitly, as `1 AS float + 2.5`
or `1 + (2.5 AS integer)`.

## Projects

A project contains `deps.frey` (package name, version, and
dependencies) and `build.frey` (declared targets).
`freya new <name>` creates both, `src/main.frey`, and
`tests/<name>_test.frey` in a new directory; bare `freya new`
uses the current directory. See [Build system](build-system.md)
and [Packages](packages.md).

```sh
freya new demo
cd demo
freya run src/main.frey
freya build
freya test
freya doctor
```

`freya build` checks the declared targets and produces no
artifact. `freya doctor` prints the resolved standard library
root, package store, registry, and `freya-lsp` binary.

## Where to go next

- [Values and control flow](values-and-control-flow.md) covers the
  scalar types, strings, arrays, and loops.
- [Functions and closures](functions-and-closures.md) covers
  parameters, function values, and capture rules.
- Runnable programs are in the repository `examples/`
  directory.

---

Previous: [Introduction](../README.md) | Next: [Values and control flow](values-and-control-flow.md)
