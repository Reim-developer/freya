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
private function greet(name: string) returns void:
    print("hello, " + name)
end

private function main() returns void:
    greet("freya")
end
// output:
// hello, freya
```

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
