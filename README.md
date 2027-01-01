<p align="center">
  <img src="assets/freya-text-512.png" alt="Freya: a pink hippopotamus" width="220">
</p>

# The Freya Programming Language

Freya is a statically typed programming language implemented in
C. Programs are type-checked before execution and run on a
bytecode virtual machine with a baseline JIT (`freya run`).
There is no ahead-of-time compilation: deployment includes the
interpreter and the program sources. Source files use the
`.frey` extension. Freya is pre-1.0; the latest stable release
is 0.1.1.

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
readability:

- Keywords are full words in uppercase.
- Generic parameters carry explicit bounds, and every generic
  type annotation carries its full type arguments.
- Comparison, binding, indexing, and construction operators
  are words (`EQUAL`, `BIND ... TO ...`, `AT`,
  `ARRAY ... END`, `OF`).
- Assignment is a `BIND` statement, shadowing is marked with
  `SHADOW`, and values are never converted implicitly.

## Install

Download the archive or installer for your platform from the
[releases page](https://github.com/Reim-developer/freya/releases).
See [Installing Freya](docs/guide/install.md) for platform
packages, checksum verification, and the archive layout.
Linux, macOS, and Windows are supported on x86-64 and ARM64.

## Documentation

- [Documentation index](docs/README.md) - guide, language
  reference, standard library reference, and advanced chapters.
- [Getting started](docs/guide/getting-started.md)
- [Command line reference](docs/cli.md)
- [Build system](docs/guide/build-system.md)
- [FreyaLSP: the language server](docs/advanced/lsp.md)
- [Examples](examples/) - runnable example programs.

## Contributing

Build, test, and documentation standards are in
[CONTRIBUTING.md](CONTRIBUTING.md).

## License

Apache-2.0. See [LICENSE](LICENSE) and [NOTICE](NOTICE).
