# Hippo

Hippo is the Freya testing framework: explicit test
suites, with assertions that report
every failure, fixture setup and teardown, process
spawning for testing a binary end to end, temporary
directories, and a runner with filter, list, and shard
selection. It is a package in `libs/hippo` of the Freya
repository, not part of the standard library.

A Hippo suite is a value listing its tests explicitly;
registration does not use scanning or naming conventions.
Unit tests inside a module use native `TEST "...":` blocks
and `freya test`.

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

`freya pkg install` installs only this directory into the
FreyaPackages store and locks the pin and tree hash in
`freya.lock`. Then import it by crate name:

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

The modules are `hippo::assert`, `hippo::suite`,
`hippo::process`, and `hippo::fixture`; import one module
directly with `FROM hippo IMPORT assert`. The full guide is
[docs/guide/hippo.md](../../docs/guide/hippo.md), and the
runnable example suite is [examples/suite](examples/suite).

## License

Apache-2.0. See the repository LICENSE and NOTICE.
