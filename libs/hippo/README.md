# Hippo

Hippo is the Freya testing framework: explicit test
suites written in Freya, with assertions that report
every failure, fixture setup and teardown, process
spawning for testing a binary end to end, temporary
directories, and a runner with filter, list, and shard
selection. It is a package in `libs/hippo` of the Freya
repository, not part of the standard library.

Hippo is the framework layer for suites that drive a
program from outside - spawning processes, staging
files, comparing bytes. Unit tests inside a module use
the native `TEST "...":` blocks and `freya test`; the
two do not duplicate each other, and Hippo registers
nothing by scanning or naming convention: a suite is a
value listing its tests explicitly.

Depend on it explicitly from `deps.frey`, naming the
subdirectory and the exact revision:

```freya fragment
FROM std IMPORT deps

PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest:
	d.package("app", version: "0.1.0")

	IMMUTABLE VALUE VARIABLE hippo: deps::Dependency =
		d.git("hippo", "https://github.com/Reim-developer/freya.git",
		rev: "42eca4a92cbbfa20d6e8ab59603e3efa8cd09faa", subdir: "libs/hippo")

	RETURN d.manifest(ARRAY hippo END)
END FUNCTION manifest
```

`freya pkg install` installs only this directory,
read-only, into the FreyaPackages store at
`FreyaPackages/hippo@0.1.0/` and locks the pin and tree
hash in `freya.lock`. No `vendor/` directory is created
and no crate declaration in `build.frey` is needed: the
declared dependency resolves through the store. Then
import it by crate name:

```freya fragment
FROM hippo IMPORT hippo

PRIVATE FUNCTION adds() RETURNS IMMUTABLE VALUE hippo::Outcome:
	MUTABLE VALUE VARIABLE ctx: hippo::Context = hippo::context()

	ctx.eq_integer("addition", 1 + 2, 3)
	ctx.contains("substring", "hippopotamus", "popo")

	RETURN ctx.outcome()
END FUNCTION adds

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE integer:
	RETURN hippo::run_main(ARRAY hippo::suite("example", ARRAY hippo::test_case("adds", adds), END),
	END)
END FUNCTION main
```

The runner takes `--list`, `--filter <text>`, and
`--shard <k>/<n>`; sharding is selection, so n processes
launched in parallel cover the suite exactly once. The
exit code is 0 when every selected check passed, 1 on
any failure, 2 on a bad argument. Each failure prints
as `FAIL <suite>::<test>: <check>: <detail>` and the
run ends with a summary line.

The modules are `hippo::assert` (Context, Outcome, byte
comparison), `hippo::suite` (TestCase, Suite, the
runner; split across `src/suite.frey` and
`src/runner.frey`, which form the one module),
`hippo::process` (spawning the program under test
through `std::process` Command, with captured output,
environment control, and timeout), and `hippo::fixture`
(temporary directories and file comparison). The root
`mod.frey` re-exports all of them; import one module
directly with `FROM hippo IMPORT assert`.

The full guide is
[docs/guide/hippo.md](../../docs/guide/hippo.md). The
runnable example suite is
[examples/suite](examples/suite) (`freya pkg install`,
then `freya run src/main.frey` from that directory), and
Hippo's own tests are
[tests/hippo_test.frey](tests/hippo_test.frey)
(`freya test libs/hippo/tests/hippo_test.frey` from the
repository root).

## License

Apache-2.0. See the repository LICENSE and NOTICE.
