# Hippo, the testing framework

Hippo is Freya's testing framework: explicit suites
written in Freya, in the `libs/hippo` package of the
Freya repository. It is the framework layer for tests
that drive a program from outside - spawning the binary
under test, staging files in temporary directories,
comparing output byte for byte. Unit tests inside a
module use the native `TEST "...":` blocks and
`freya test` (see [Native testing](../advanced/testing.md));
Hippo does not replace that runner and registers
nothing by scanning, naming convention, or import side
effect. A suite is a value listing its tests explicitly.

## Depending on Hippo

Name the subdirectory it lives in and the exact
revision in `deps.frey`:

```text
FROM std IMPORT deps

PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest:
    d.package("app", version: "0.1.0")
    IMMUTABLE VALUE VARIABLE hippo: deps::Dependency = d.git("hippo",
        "https://github.com/Reim-developer/freya.git",
        rev: "42eca4a92cbbfa20d6e8ab59603e3efa8cd09faa",
        subdir: "libs/hippo")
    RETURN d.manifest(ARRAY hippo END)
END
```

`freya pkg install` fetches that revision, installs
only `libs/hippo` read-only into the FreyaPackages
store at `FreyaPackages/hippo@0.1.0/`, and records the
pin and the tree hash in `freya.lock`. No `vendor/`
directory is created and no crate declaration in
`build.frey` is needed: the declared dependency
resolves through the store, and an undeclared
`FROM hippo IMPORT hippo` is an error even when the
store holds the package. For local development inside
the Freya repository, a path dependency
(`d.path("hippo", "../..")` from
`libs/hippo/examples/suite`) resolves in place instead.

## Writing a suite

A test is a function returning a `hippo::Outcome`. It
builds one `hippo::Context`, records checks on it, and
returns the outcome; every broken check is reported,
not just the first.

```text
FROM hippo IMPORT hippo

PRIVATE FUNCTION adds() RETURNS IMMUTABLE VALUE hippo::Outcome:
    MUTABLE VALUE VARIABLE ctx: hippo::Context = hippo::context()
    ctx.eq_integer("addition", 1 + 2, 3)
    ctx.eq_string("concatenation", "hip" + "po", "hippo")
    ctx.contains("substring", "hippopotamus", "popo")
    ctx.eq_bytes("bytes", ARRAY 104, 105 END, ARRAY 104, 105 END)
    RETURN ctx.outcome()
END

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE integer:
    RETURN hippo::run_main(ARRAY
        hippo::suite("example", ARRAY
            hippo::test_case("adds", adds),
        END),
    END)
END
```

`Context` checks are `check(name, condition, detail)`,
`check_message(name, message)` (the empty string
passes), `eq_integer`, `eq_string`, `eq_boolean`, `contains`,
`not_contains`, `starts_with`, and `eq_bytes`, which
names the first differing offset. A failure prints as
`FAIL <suite>::<test>: <check>: <detail>` with the
observed values in the detail.

Fixtures are explicit setup and teardown functions on
the suite. Setup returns the empty string on success or
the failure message; teardown always runs after setup
was attempted, so a fixture releases what it took even
when a test failed. `hippo::temp_dir(prefix)` creates a
temporary directory the caller owns; `TempDir` writes,
reads, and joins paths under it, and `cleanup()` removes
the tree. `hippo::files_message(a, b)` compares two
files byte for byte and names the first difference.

## Testing a binary

`hippo::process` spawns the program under test through
the `std::process` Command API: explicit argv, piped
stdin, captured stdout and stderr, environment control,
working directory, and a timeout that kills.

```text
FROM hippo IMPORT hippo

PRIVATE FUNCTION version() RETURNS IMMUTABLE VALUE hippo::Outcome:
    MUTABLE VALUE VARIABLE ctx: hippo::Context = hippo::context()
    MUTABLE VALUE VARIABLE spec: hippo::Spec = hippo::spec("freya", ARRAY "--version" END)
    BIND 30000 TO spec.timeout_ms
    MATCH hippo::run(spec):
        CASE Success(IMMUTABLE VALUE ran):
            ctx.check_message("exit status",
                hippo::expect_status(ran, 0))
            ctx.check_message("version banner",
                hippo::expect_stdout_contains(ran, "freya"))
        END
        CASE Failure(IMMUTABLE VALUE message):
            ctx.check("spawn", FALSE, message)
        END
    END
    RETURN ctx.outcome()
END
```

A `Spec` is built with `hippo::spec(program, args)` and
then adjusted field by field: `cwd`, `env` (a list of
`"name=value"` pairs applied over the inherited
environment), `clear_env`, `stdin`, and `timeout_ms`
(0 is no deadline). The result is a `hippo::Ran` with
`status`, `signal`, `stdout`, `stderr`, and `timed_out`.
The `expect_*` helpers - `expect_status`,
`expect_stdout`, `expect_stdout_contains`,
`expect_stderr_contains` - return the empty string on
success or the failure message, for `check_message`.

## Running

`hippo::run_main(suites)` runs under the process
arguments and returns the exit code; `main` returns it.
`hippo::run_suites(suites, args)` takes the argument
list explicitly, which is how Hippo's own tests drive
the runner.

```sh
freya run src/main.frey
freya run src/main.frey -- --list
freya run src/main.frey -- --filter fixture
freya run src/main.frey -- --shard 1/4
```

`--list` prints the selected tests as
`<suite>::<test>` and runs nothing. `--filter <text>`
selects tests whose `<suite>::<test>` name contains the
text. `--shard <k>/<n>` selects every n-th test
starting at k (1-based): sharding is selection, not
scheduling, so n processes launched in parallel - CI
targets or a shell loop - cover the suite exactly once,
each comfortably inside its own time budget. Selected
tests run sequentially in declaration order, so output
is deterministic. The exit code is 0 when every
selected check passed, 1 on any failure (including a
setup failure), and 2 on a bad argument. The summary
line is
`hippo: <passed>/<checks> checks passed, <failed> failed, <tests> tests selected`.

## Layout

The root `mod.frey` is declarations and re-exports
only. The implementation lives in named module files
declared in `build.frey`: `hippo::assert`
(`src/assert.frey`), `hippo::suite` (`src/suite.frey`
and `src/runner.frey` form the one module),
`hippo::process` (`src/process.frey`), and
`hippo::fixture` (`src/fixture.frey`). Import the crate
for the whole surface, or one module directly, for
example `FROM hippo IMPORT assert`.
The runnable example is
[`libs/hippo/examples/suite`](../../libs/hippo/examples/suite),
and Hippo's own tests are
`libs/hippo/tests/hippo_test.frey`, run with
`freya test`.

---

Previous: [Packages](packages.md) |
Next: [Build system](build-system.md)
