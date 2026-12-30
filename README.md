<p align="center">
  <img src="assets/freya-text-512.png" alt="Freya: a pink hippopotamus" width="220">
</p>

# The Freya Programming Language

Freya is a statically typed programming language implemented in
C. Programs are type-checked as a whole before anything runs,
compile to bytecode for a stack-based virtual machine with a
baseline JIT. Freya is VM and JIT only: programs run with
`freya run`, and deployment ships the interpreter with the
program sources. Source files use the `.frey` extension.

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

## Design principles

Freya is oriented toward explicitness, consistency, and
readability. The surface syntax states what a program does
instead of leaving it to convention or inference:

- Keywords are full words in uppercase, so declarations,
  control flow, and binding forms are visible at a glance.
- Generic parameters carry explicit bounds, and every generic
  type annotation carries its full type arguments.
- Operators that compare, bind, index, or construct are words
  (`EQUAL`, `BIND ... TO ...`, `AT`, `ARRAY ... END`,
  `OF`), so no symbol carries a second, hidden meaning.
- Mutation and conversion are written out: assignment is a
  `BIND` statement, shadowing is marked with `SHADOW`, and
  values are never converted implicitly.

The same form means the same thing everywhere it appears, and
a reader should be able to tell what a line does from the line
itself.

## Install

Download the archive or installer for your platform from the
release page, or build from source with Bazel:

```sh
bazel build //:freya
./bazel-bin/freya run examples/hello.frey
```

See [Installing Freya](docs/guide/install.md) for platform
packages and the archive layout. Linux, macOS, and Windows are
supported on x86-64 and ARM64.

## Documentation

- [Documentation index](docs/README.md) - guide, language
  reference, standard library reference, and advanced chapters.
- [Getting started](docs/guide/getting-started.md)
- [Command line reference](docs/cli.md)
- [Build system](docs/guide/build-system.md)
- [FreyaLSP: the language server](docs/advanced/lsp.md)
- [Examples](examples/) - one runnable program per feature.

## Contributing

Build, test, and documentation standards are in
[CONTRIBUTING.md](CONTRIBUTING.md).

## License

Apache-2.0. See [LICENSE](LICENSE) and [NOTICE](NOTICE).
