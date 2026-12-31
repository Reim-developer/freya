# Command line reference

```text
freya run [--no-jit] <file.frey> [args...]
freya check <file.frey>
freya disasm [--ir] <file.frey>
freya new [name]
freya doctor
freya pkg <add|install>
freya build [target] [--file <build.frey>]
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
`freya 0.3.0`, and exits 0. Every command also accepts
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
program's status, and `freya doctor` exits 1 when a required
check fails). Help, version, reports, and
requested output go to stdout; diagnostics and usage errors go
to stderr. A program's own stdout is never mixed with the
tool's diagnostics: `freya bench`, for example, writes its
summary to stderr.

The entry file extension is not enforced; any readable file is
accepted. Imports name a crate and a module in its declared tree
(`FROM std IMPORT strings`);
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
freya build
freya test
freya run src/main.frey
```

Creates `./demo/` with the standard project shape:
`deps.frey` declaring the package, a `build.frey`
declaring one test target named `demo-tests`,
`src/main.frey`, and `tests/demo_test.frey`. It refuses a
name that already exists. Without a name, `freya new`
creates the same shape in the current directory, as
package `app` with a test target named `app-tests`; it
refuses a directory where `deps.frey`, `build.frey`, or
`src/main.frey` already exists.

## freya doctor

```sh
freya doctor
```

Probes this install and prints the resolved paths: the
standard library root, the package store (`$FREYA_PACKAGES`
or the default per-user location, with whether it exists
yet), the registry (`$FREYA_REGISTRY`, or not set), and
the `freya-lsp` binary beside this executable (or that
none sits there, in which case `freya lsp` runs the same
server in this binary). The check that gates the exit
status is the standard library itself: `standard library:
ok (<root>)` when module resolution finds it, or a
failure line with the fix, which fails doctor with exit
status 1 - an install whose `FROM std IMPORT fs` would
fail never reports ready. A non-empty `FREYA_STD` is the
only location searched, so an invalid explicit value
fails doctor naming `FREYA_STD` instead of falling back
to the installed library. The report is on stdout and
ends with `doctor: ready`, or `doctor: N required
check(s) failed` when the check failed. `doctor` takes
no arguments.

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

Exit status is 0 on success, the `integer` returned by `main`, or the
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
JIT consume instead of bytecode; see
[Intermediate representation](advanced/ir.md). Exit status
follows `check`.

## freya build

```sh
freya build
freya build app-tests
freya build --file path/to/build.frey
```

Checks the declared graph in `./build.frey`, which is a
standard requirement for a project (`--file <path>` names
another build file; the project root is its directory,
and `--file=<path>` is also accepted). With no
`build.frey` present the command fails naming the missing
file; `freya new` creates the standard project shape.
Analysis runs in the sandbox with no file, environment,
process, or network capability. The command validates the
module tree and the package locks, then loads and
type-checks each selected test entry including its test
blocks, printing one `checked <name> (<entry>)` line per
target. A positional target selects that declared test
target; without one, every declared target is checked. A
project that declares only a module tree checks the tree
and says so. No artifact is produced: programs run with
`freya run`, and deployment ships the interpreter with
the program sources. See
[Build system](guide/build-system.md).

Exit status is 0 on success, 1 on a parse, type,
analysis, or check failure (including an unknown
positional target, reported as not declared), and 2 on a
command-line or file error. An unknown option is an
`E1902` usage error naming the option, never silently
ignored.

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
exactly one of `--tag <tag>`, `--rev <rev>`, or
`--branch <branch>`, with `--subdir <dir>` selecting a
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

Discovers and runs native `TEST "...":` blocks and `COMMENT`
example tests: an `EXAMPLE` section with an `OUTPUT` section,
or with `OUTPUT WITHOUT TRAILING NEWLINE` for stdout with no
final newline, compared exactly. A directory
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
between tokens, comments preserved in place, and a final
newline. A block body indents one tab past its opener; its
`END` and `ELSE` lines align with the opener at every
depth. One blank line separates sibling declarations,
a `COMMENT` or `ANNOTATIONS` prefix from what precedes it, a
completed block from the next sibling, the sections of a
`COMMENT` block, a variable-declaration group from the
statement before or after it, a control header or match arm
from a preceding simple statement, and a `RETURN`, `YIELD`,
`BREAK`, or `CONTINUE` from what precedes it; no blank line
stands after an opener, before `END` or `ELSE`, between
consecutive variable declarations, or between an attached
prefix or standalone comment and the statement it
introduces; a file-header comment keeps its separation. Other blank lines collapse to one and stay.
A `COMMENT` block indents its section headers and content one
tab past the `COMMENT` line and closes each section aligned
with its header; `END COMMENT` aligns with `COMMENT`.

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
its signature and the structured `COMMENT` block
immediately preceding it, and each documented
public member (a field, method, property, constructor, or
enumeration variant) under its container. Private
declarations and private members are omitted. Exactly one
file is accepted; a second argument is an `E1902` usage
error. A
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
>>> IMMUTABLE VALUE VARIABLE x: integer = 40
>>> x + 2
42
>>> PRIVATE FUNCTION double(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:
...     RETURN n * 2
... END FUNCTION double
>>> double(x)
80
```

An interactive session in the shape of the Python REPL.
Declarations (functions, structures, imports, and the rest) and
bindings persist across inputs, a bare expression prints its
value, and a multiline block continues with the `...` prompt
until its `END`. Prompts appear only on a terminal; piped input
runs without them.

Each input is checked against everything committed so far, so
redeclaration is an error and a generic declaration can be
instantiated by a later input, and then executed exactly once
against the persistent session bindings. Side effects therefore
happen once: writing a file appends once, and `io::read_line()`
consumes one line from the session input. An anonymous
function captures a session variable by naming it in its
capture list, as in an ordinary program; a captured
`MUTABLE VALUE VARIABLE` session binding shares its cell, so the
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

Exit status follows `freya run`: 0 on success, the `integer` returned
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
standard library: `FROM std IMPORT <name>` searches
a non-empty `$FREYA_STD` alone when set (an invalid value
fails naming `FREYA_STD`, with no fallback), otherwise
the executable directory and its ancestors for `std/` and
`share/freya/std/`, then `./std`;
see [Standard library overview](stdlib/index.md#resolution).
When no standard library is found, the diagnostic says so,
lists the roots searched in a note block, and names the fix:
reinstall Freya, or set `FREYA_STD` to the directory
containing the standard library modules. `freya doctor`
verifies an install, standard library included, before a
build depends on it.

---

Previous: [std/testing](stdlib/testing.md) | Next: [Native testing](advanced/testing.md)

