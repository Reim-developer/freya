# Command line reference

```text
freya run [--no-jit] <file.frey> [args...]
freya check <file.frey>
freya disasm [--ir] <file.frey>
freya new [name]
freya doctor
freya daemon <stop|status> [--file <build.frey>]
freya pkg <add|install>
freya build [target] [--file <build.frey>]
                  [--backend cmake|bazel|native]
                  [--out-dir <dir>] [--profile debug|release]
                  [--configure] [--build] [--explain] [-j <jobs>]
                  [--cache-dir <dir>]
                  [--daemon|--no-daemon]
                  [--daemon-idle-seconds <seconds>]
freya build --target cpp <file.frey>
                  [--backend cmake|bazel|native]
                  [--out-dir <dir>] [--profile debug|release]
                  [--name <name>] [--kind binary|library]
                  [--configure] [--build] [--generator <name>]
freya build --target cpp <file.frey> --single-file
                  [-o <output.cpp>]
freya test [--no-jit] [--list] [--nocapture] [--filter <text>]
           [path ...]
freya fmt [--check] <file.frey> [file.frey ...]
freya repl
freya lsp
freya-lsp [--stdio] [--version]
freya debug <file.frey>
freya --help
freya --version
```

`freya --help` (or `-h`) prints the full usage text to stdout and
exits 0; `freya --version` prints the version, for example
`freya 0.2.0`, and exits 0. Every command also accepts
`freya <command> --help` (or `-h`), which prints that command's
usage and a short description to stdout and exits 0; the same
holds in the option positions before a file or subcommand, such
as `freya run --no-jit --help` and `freya pkg add --help`.
Arguments after the entry file of `freya run` belong to the
program, so `freya run hello.frey --help` passes `--help` to
`args()` instead.

An unknown command is an error naming the command, with a
did-you-mean suggestion when a command name is close:
`freya chek` reports `unknown command 'chek'; did you mean
'check'?`. Any other malformed command line shape is a usage
error with code `E1902`: the error line and the offending
command's usage go to stderr (the full usage only when no
command was named or `--help`/`--version` was misused), and
the exit status is 2. Exit status 1 is a program, check, test,
or build failure, or a refused file; 0 is success, with the
per-command exceptions stated below (`freya run` returns the
program's status, `freya daemon status` answers on stdout and
exits 1 when no daemon is running, and `freya doctor` exits 1
when a required check fails). Help, version, reports, and
requested output go to stdout; diagnostics and usage errors go
to stderr. A program's own stdout is never mixed with the
tool's diagnostics: `freya bench`, for example, writes its
summary to stderr.

The entry file extension is not enforced; any readable file is
accepted. Imports name a crate and a module in its declared tree
(`import std::strings from std`);
see [Modules](reference/modules.md#import-rules). `run`, `check`, and
`disasm` all operate on the whole multi-file program. Diagnostics
have the form `file:line:column: error[E0401]: message`, followed
by the source snippet with a caret label, the expected and found
types when both are known, a `= help:` line naming the fix, and
a `= note:` block when the error carries one (for example the
standard library roots searched). A file that cannot be read is
reported with the operating-system reason, so a missing file and
a directory read differently: `cannot read 'x.frey': No such
file or directory` against `cannot read '.': Is a directory`.
The codes are catalogued in [Error codes](reference/errors.md). Source files may
carry LF, CRLF, or CR line endings, mixed in one file; see
[Lexical structure](reference/lexical.md#source-text). The standard
streams are binary on every platform: `print` terminates lines
with one LF byte, string data is written exactly, and
`io::read_line` accepts LF, CRLF, and CR terminators.

## freya new

```sh
freya new demo
cd demo
freya build --backend native
./build/demo
```

Creates `./demo/` with the standard project shape:
`deps.frey` declaring the package, a `build.frey`
declaring one `freya_binary` target named `demo`, and
`src/main.frey`. It refuses a name that already exists.
Without a name, `freya new` creates the same shape in
the current directory, as package `app` with a target
named `app`; it refuses a directory where `deps.frey`,
`build.frey`, or `src/main.frey` already exists. The
removed `freya pkg init` is diagnosed with this
migration instead of scaffolding.

## freya doctor

```sh
freya doctor
```

Probes this install before a build needs it. The first check
is the standard library itself: `standard library: ok (<root>)`
when module resolution finds it, or `standard library: not
found (searched N roots)` with the reinstall-or-`FREYA_STD`
fix, which fails doctor with exit status 1 - an install whose
`import std::fs from std` would fail never reports ready. It
then probes the C++ build toolchains on this machine: the C++
compiler and archiver the native
backend selects by default (`c++`/`ar`, or `cl`/`lib` on
Windows), CMake (the generated projects require 3.20 or
newer), and Bazel (optional, only the Bazel backend needs
it). Each line names the tool, the version it reported,
and a verdict; a missing or too-old required tool names
the fix and the exit status is 1. The report is on stdout and
ends with `doctor: toolchains ready`, or `doctor: N required
check(s) failed` when any required check failed. `doctor`
takes no arguments.

## freya run

```sh
freya run hello.frey
freya run --no-jit hello.frey
freya run hello.frey first second
```

Type-checks, compiles, and executes `main` in the entry module.
Arguments after the script path are available to the program as
`args()`; everything after the path is an argument, including
text starting with `-`. `--no-jit` is recognized only immediately
after `run` and disables the baseline JIT, running on the bytecode
VM with identical semantics. See [Baseline JIT](advanced/jit.md).

Exit status is 0 on success, the `int` returned by `main`, or the
code passed to `exit`. It is 1 on a parse, type, or runtime
error, and 2 on a command-line or file error such as a missing
entry file.

## freya check

```sh
freya check hello.frey
```

Parses and type-checks the whole program, including every imported
module, and runs nothing. Test blocks are ignored entirely: they
are not type-checked by `check`. Exit status is 0 when the program
checks, 1 on a parse or type error, and 2 on a command-line or
file error.

## freya disasm

```sh
freya disasm hello.frey
```

Type-checks and compiles the program, then prints the bytecode
listing: functions from every module under module-qualified names,
with generic instantiations named by their concrete type arguments.
Each function shows its arity and local slot count, then one line
per instruction with byte offset, opcode, operands, constant
annotation, and source line. The instruction set is specified in
[Bytecode reference](advanced/bytecode.md). With `--ir`, the
command prints the typed intermediate representation both
backends consume instead of bytecode; see
[Intermediate representation](advanced/ir.md). Exit status
follows `check`.

## freya build

```sh
freya build
freya build app --explain
freya build --backend cmake --build
freya build --target cpp hello.frey
freya build --target=cpp hello.frey --out-dir build/hello
freya build --target cpp hello.frey --backend bazel --build
freya build --target cpp hello.frey --backend native
freya build --target cpp hello.frey --single-file -o hello.cpp
```

Without `--target`, the command builds the declared graph
in `./build.frey`, which is a standard requirement for a
project (`--file <path>` names another build file; the
project root is its directory). With no `build.frey`
present the command fails naming the missing file;
`freya new` creates the standard project shape. A positional
target builds that target and its transitive
dependencies; without one, every declared target builds.
Analysis runs in the sandbox with no file, environment,
process, or network capability. The backend is selected
in the graph, CMake by default, and `--backend
cmake|bazel|native` overrides it for one invocation;
`--profile debug|release` overrides every target profile,
and `--out-dir <dir>` selects the output directory
(default `build/` under the project root). The CMake
backend writes the generated project and runs CMake only
under `--configure` or `--build`, with `--generator
<name>` naming the generator. The Bazel backend writes a
generated workspace and runs `bazel build` only under
`--build`; `--configure` is an error with Bazel. The
native backend executes the action graph with the Freya
executor: `-j <jobs>` or `--jobs <jobs>` bounds parallel
actions (default 4), `--explain` prints what would run
and why without executing, and `--toolchain gnu|msvc`,
`--cxx <program>`, `--ar <program>`, `--target-triple
<triple>`, and `--sysroot <path>` select the toolchain
explicitly. `--cache-dir <dir>` overrides the shared
action cache directory `set_cache_dir` declares in
`build.frey` for one invocation (native backend only).
`--daemon` routes the build through the per-project
build daemon and `--no-daemon` bypasses it, overriding
`set_daemon` in `build.frey` for one invocation;
`--daemon-idle-seconds <seconds>` sets the idle timeout
of a daemon that invocation starts. A daemon build
streams its stdout and stderr to the client as the build
produces them, each stream to the matching client stream
and in order, with the exit status following at
completion; forwarding is chunked with backpressure, so
output is neither buffered whole in the daemon nor
truncated at a size limit. See
[Build system](guide/build-system.md).

With `--target cpp <file.frey>`, the command generates
one entry module's C++20 project: an intermediate target
graph (runtime library, one module library per Freya
module, executable or static library, and the imported
support archive when needed) rendered for the explicitly
selected backend, CMake by default. The default project
directory is `<stem>-cpp` beside the entry file;
`--out-dir` selects it, `--name` the target and project
name, `--kind binary|library` the target kind (binary by
default; a library roots at the entry module's public
functions and needs no `main`), and `--profile
debug|release` the graph profile (release by default).
Generation never runs a build system implicitly:
`--configure` additionally runs the CMake configure step,
`--build` also builds (CMake, or `bazel build` in the
generated workspace), and `--generator <name>` names the
CMake generator for those steps. With `--backend native`
the entry builds through the native executor into
`--out-dir` (default `<stem>-native`), taking the same
`-j`, `--explain`, and toolchain options as the
build.frey form; `--generate-only` instead writes only
the generated sources, with no build file. Regenerating
rewrites only files whose content changed, so editing
one module recompiles one translation unit.

`--single-file` writes one self-contained C++20 translation
unit instead, the explicit embedding form; its default
output path replaces the `.frey` extension with `.cpp`, and
`-o` selects the output path. Project options are rejected
with `--single-file`, and `-o` is rejected without it.

A program reaching the `std/crypto` hash functions,
`std/tcp` sockets, or `std/https` requests also gets the
bundled support archive written into the project root (or
beside the single generated file) -
`libfreya_cpp_support_bundle.a`, or
`freya_cpp_support_bundle.lib` on Windows - and the graph
links it as an imported target; no distribution library
path is involved. A program reaching none of those
primitives gets no archive. See
[C++ code generation](advanced/cpp-codegen.md) for the
project layout, the supported subset, the memory model, and
the constructs that are diagnosed instead of generated.

`--hermetic` and `--no-hermetic` select or explicitly refuse
hermetic native execution for one invocation, overriding
`set_hermetic` in `build.frey`; a hermetic action runs in its
declared sandbox, not the project root. `--remote-cache <url>`
(with `--remote-cache-auth-env <name>` naming the environment
variable holding the token) and `--remote-worker <host:port>`
(with `--remote-worker-auth-env <name>`) select the remote
action cache and a remote build worker for one invocation,
replacing any declared in `build.frey`; `--no-remote-worker`
disables a declared worker. Value options accept both
`--name value` and `--name=value`; `--jobs` and `-j` take the
same range, 1..1024, and report the same `E1902` usage error
for a bad value. An option that does not apply to the chosen
form - `--generate-only` outside the `--target cpp` native
form, `-o` without `--single-file`, a project option with
`--single-file`, and the like - is an `E1902` usage error
naming the conflict, never silently ignored. See
[Build system](guide/build-system.md) for hermetic execution,
the remote cache, and remote workers in full.

Exit status is 0 on success, 1 on a parse, type, analysis,
code generation, or build action failure, and 2 on a
command-line or file error, including an unsupported
`--target`, `--backend`, `--profile`, `--kind`, or
`--toolchain` value.

## freya daemon

```sh
freya daemon status
freya daemon stop
freya daemon stop --file path/to/build.frey
```

Reports or ends the per-project build daemon that
`set_daemon(true)` in `build.frey` (or `--daemon`)
routes builds through; daemon builds stream stdout and
stderr live to the client as described under
`freya build` above. The `status` answer is printed on
stdout - it is the requested output, not a diagnostic - and
`status` exits 0 when a daemon is
running for the project and 1 when none is; `stop` waits
for a running build to finish, then ends the daemon and
exits 0, including when none was running. The daemon
also exits after its idle period (600 seconds by
default). See [Build system](guide/build-system.md).

## freya build-worker

```sh
freya build-worker --listen worker.example.com:4711 \
    --auth-env FREYA_WORKER_TOKEN
freya build --remote-worker worker.example.com:4711 \
    --remote-worker-auth-env FREYA_WORKER_TOKEN
```

Serves remote build actions on the named address for
`freya build --remote-worker`. `--listen <host:port>` is
required (`--listen=<host:port>` is also accepted), and
`--auth-env <name>` names an environment variable holding
the shared auth token; the token itself is never written on
the command line. Listening beyond loopback without a token
is refused at startup, because the worker executes build
actions for whoever connects; loopback without a token stays
available for local testing. The transport has no encryption
in this version, so even with a token the address belongs on
a trusted network. A missing `--listen`, a repeated option,
or an unknown option is an `E1902` usage error; an
unparseable address, an unset or invalid token variable, or
a listen failure exits 1. See
[Build system](guide/build-system.md).

## freya pkg

```sh
freya pkg add json
freya pkg add json ^1.2
freya pkg add local-lib --path ../local-lib
freya pkg add remote-lib --git https://example.com/lib.git --tag v1.0
freya pkg install
```

Manages the package dependencies declared in `deps.frey`.
`add` records one dependency and installs it: with no source
it is a registry dependency under the given constraint (`*`
when none is written), `--path <dir>` names a local package
directory, and `--git <url>` a git source pinned by
`--tag <tag>` or `--rev <rev>` (one of the two, not both),
with `--subdir <dir>` selecting a package inside the
repository. `install` resolves and installs every declared
dependency and writes `freya.lock` with the exact version,
source, and tree hash of each, so the install is
reproducible from `deps.frey` and `freya.lock`. `install`
takes no further arguments, and an unknown subcommand names
the supported `add` and `install`; both are `E1902` usage
errors. Scaffolding a new package is `freya new`, not a `pkg`
subcommand. Exit status is 0 on success, 1 on a resolution,
fetch, or manifest failure, and 2 on a usage error or a
`deps.frey` that cannot be read.

## freya test

```sh
freya test
freya test tests/
freya test math_test.frey
freya test --filter clamp examples/testing.frey
freya test --list
freya test --nocapture
freya test --no-jit
```

Discovers and runs native `test "...":` blocks. A directory
argument is searched recursively for files whose name ends in
`_test.frey`; hidden directories are skipped and symlinked
directories are not followed. An explicit `.frey` file argument is
tested whatever its name. With no path arguments in a project
(a `build.frey` in the working directory) the declared
`b.freya_test` targets run, and a `*_test.frey` file in the
project that no target declares is a diagnostic; with no path
arguments and no `build.frey` the current directory is searched.
`--` ends option parsing, so later arguments
are paths even when they start with `-`.

| Flag | Meaning |
| --- | --- |
| `--filter <text>` or `--filter=<text>` | Run only tests whose `path::name` contains the text. |
| `--list` | List selected tests, run nothing. Skipped tests are marked. |
| `--nocapture` | Stream test stdout live instead of capturing it per test. |
| `--no-jit` | Run tests on the bytecode VM only. |

Exit status is 0 only when every selected test passes. It is 1 on
any test failure, any file error, or an empty selection (no tests
found, or a filter matching nothing), so a misconfigured suite
cannot pass silently. It is 2 on a usage or discovery error:
unknown option, a missing `--filter` value, a missing path, or a
path that is neither a `.frey` file nor a directory. Discovery,
order, setup and teardown, output capture, and the summary format
are specified in [Native testing](advanced/testing.md).

## freya fmt

```sh
freya fmt main.frey
freya fmt --check main.frey lib.frey
```

Formats each file into the canonical layout, in the shape of
`rustfmt`: tab indentation by block depth, canonical spacing
between tokens, comments preserved in place, blank lines collapsed
to one, and a final newline.

The formatter reflows each logical statement. A statement split
across physical lines -- inside brackets it opened, after a
trailing binary operator or assignment, or before a leading
`.method` -- is joined when it fits within 100 columns, counting
a tab as four columns. A statement past that width wraps, filling
each line before breaking at the shallowest available point.
Wrapping breaks only where the parser skips newlines: after a
binary operator or assignment, after a comma inside brackets, or
before a method or field dot. It never breaks inside a string or
an interpolation, inside a generic argument list, or after a
match colon, and a statement with no legal break point stays
long. Continuation lines indent one tab past their statement. A
comment or a blank line inside a statement forces a break and
stays attached to the segment it followed, so nothing joins
across it.

The formatted token stream is the original modulo newlines, so
formatting cannot change what a program does, and it is
idempotent: formatting formatted source returns it unchanged.
Without `--check`, files
whose formatting differs are rewritten in place. With `--check`,
nothing is written, each unformatted file is named on stdout, and
the exit status is 1 when any file is not formatted, which makes it
usable as a script gate. A file that does not lex or parse is refused:
its diagnostics are reported, it is left untouched, and the exit
status is 1, with or without `--check`. Type errors do not refuse
formatting; parsing is the gate, not checking, and `freya lint`
owns checker diagnostics.

Exit status is 0 when every file is formatted, or was rewritten
successfully. It is 1 when `--check` finds an unformatted file or a
file does not lex or parse. It is 2 on a usage error (an unknown option, or
no file) or a file error (a file that cannot be read or written).

## freya lint

```sh
freya lint main.frey lib.frey
```

Reports the checker diagnostics for each file (the same
diagnostics `freya check` prints, on stderr) plus two style
warnings, printed on stdout as `path:line: warning: ...`:
trailing whitespace, and a line over 100 columns. Lint is a
report, not a rewrite; `freya fmt` owns layout. Exit status
is 0 when every file is clean, 1 when any file has a checker
diagnostic or a style warning, and 2 on a usage error (no
file, or an unknown option) or a file that cannot be read,
which names the operating-system reason.

## freya doc

```sh
freya doc lib.frey > lib.md
```

Prints a Markdown API reference for one file to stdout: a
heading naming the file, then each public declaration with
its signature and the `//` comments immediately preceding
it. Private declarations are omitted. Exactly one file is
accepted; a second argument is an `E1902` usage error. A
file that does not lex or parse is refused the way
`freya fmt` refuses it: diagnostics on stderr, no page
emitted, exit status 1. A file that cannot be read exits 2
with the operating-system reason.

## freya bench

```sh
freya bench main.frey
freya bench --runs 50 main.frey
```

Runs `main` repeatedly in this process - 5 runs by default,
`--runs <count>` (or `--runs=<count>`) taking 1..100000 -
and reports the mean wall time per run as
`bench: N runs, X ms per run`. The program's own stdout is
unchanged, once per run; the summary goes to stderr so it
cannot pollute the measured program's output or a pipe
reading it. The file is loaded, checked, and compiled once
before timing starts, so process startup and front-end cost
are excluded; each run executes the compiled program on a
fresh VM, so JIT compilation inside the run is timed. This
answers a different question than timing the `freya run`
process; see [Benchmarks](advanced/benchmarks.md).
Exactly one file is accepted. A run that fails ends the
bench with that run's exit status and no summary; a bad
`--runs` value, an unknown option, or a missing or extra
file is an `E1902` usage error with exit status 2.

## freya repl

```text
$ freya repl
>>> var x: int = 40
>>> x + 2
42
>>> function double(n: int) -> int:
...     return n * 2
... end
>>> double(x)
80
```

An interactive session in the shape of the Python REPL.
Declarations (functions, structs, imports, and the rest) and
bindings persist across inputs, a bare expression prints its
value, and a multiline block continues with the `...` prompt
until its `end`. Prompts appear only on a terminal; piped input
runs without them.

Each input is checked against everything committed so far, so
redeclaration is an error and a generic declaration can be
instantiated by a later input, and then executed exactly once
against the persistent session bindings. Side effects therefore
happen once: writing a file appends once, and `io::read_line()`
consumes one line from the session input. An anonymous
function captures a session variable by naming it in its
capture list, as in an ordinary program; a captured
`mutable var` session binding shares its cell, so the
closure observes later assignments. An
input that fails to check is reported and not committed. An
input that fails while running is reported, its bindings do not
commit, and assignments it made to session bindings are rolled
back; side effects it already performed outside the session,
such as a file write, are not undone.

Exit status is 0 when the session ends at end of input or with
`exit` or `quit`; an input that fails to check or run is reported
and does not change the exit status. Extra arguments are a usage
error with exit status 2.

## freya debug

```text
$ freya debug main.frey
main.frey:6 in main
(freya-db) break 3
breakpoint at line 3
(freya-db) continue
main.frey:3 in add
(freya-db) locals
  a = 20
  b = 22
  sum = 42
(freya-db) print sum
sum = 42
(freya-db) continue
42
```

Runs the program on the bytecode VM under a pdb-style command
loop. The JIT is disabled while debugging, so every source line
is observable; semantics are otherwise identical. Execution
pauses at the first line of `main`. Commands are `break <line>`,
`step` (into calls), `next` (over calls), `continue`, `locals`
(or `local`), `print <name>`, `print <slot>` (or
`print $<slot>`), and `quit`,
with the one-letter forms `b`, `s`, `n`, `c`, `l`, `p`, `q`.
`locals` lists the named locals in scope at the paused line --
parameters, captures, and bindings, with the innermost binding
winning under shadowing -- and `print <name>` resolves the same
way. Hidden compiler slots have no name and are reachable only
by slot number. End of input quits, as in pdb. The underlying
mechanism is a VM hook invoked at every source-line change,
exposed to embedders as `FreyaVmOptions.debug_hook` in
`freya/vm.h`; the event carries the frame's named-local ranges
and the paused instruction offset.

Exit status follows `freya run`: 0 on success, the `int` returned
by `main`, or the code passed to `exit`; 1 on a parse, type, or
runtime error; and 2 on a command-line or file error such as a
missing entry file.

## freya lsp and freya-lsp

```sh
freya lsp
freya-lsp --stdio
freya-lsp --version
```

Runs FreyaLSP, the Language Server Protocol server, on
stdio: diagnostics from the real checker, hover, definition,
references, semantic rename, completion, signature help,
document and workspace symbols over a background index,
semantic tokens, inlay hints, code actions, and formatting.
`freya lsp` and the standalone `freya-lsp` binary are the
same server; editors usually launch `freya-lsp --stdio`.
See [FreyaLSP: the language server](advanced/lsp.md) for
editor configuration and options.

Exit status is 0 after a clean `shutdown` and `exit`
sequence, 1 when the client exits without shutdown or the
framing is malformed, and 2 on a usage error. On the tier-2
armv7 and riscv64 cross builds, which have no C++ compiler
in their toolchain, the command reports that the server is
unavailable in that build and exits with status 2.

## Installing and the install layout

An install contains `bin/freya` and `bin/freya-lsp`, the
static libraries under `lib/`, the public headers under
`include/freya/`, and the Freya standard library under
`share/freya/std/`. No configuration is needed for the
standard library: `import std::<name> from std` searches
`$FREYA_STD` when set, then the executable directory and its
ancestors for `std/` and `share/freya/std/`, then `./std`;
see [Standard library overview](stdlib/index.md#resolution).
When no standard library is found, the diagnostic says so,
lists the roots searched in a note block, and names the fix:
reinstall Freya, or set `FREYA_STD` to the directory
containing the standard library modules. `freya doctor`
verifies an install, standard library included, before a
build depends on it.

---

Previous: [std/testing](stdlib/testing.md) | Next: [Native testing](advanced/testing.md)

