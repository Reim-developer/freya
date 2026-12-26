# std/process

Child processes. Exiting and reading argv are the `exit`
and `args` builtins; running another program is an
explicit import.

```text
import std::process from std as process
```

## Command

`command(program)` starts an explicit argv specification,
modeled on Rust's `std::process::Command`: the program and
its arguments are separate values, never a shell string, so
nothing is quoted or expanded implicitly. The program is
resolved against the effective `PATH` at spawn time; a
program containing a path separator is used as given.

| Method | Semantics |
| --- | --- |
| `arg(argument)`, `args(arguments)` | Append arguments. |
| `stdin_data(text)` | Pipe `text` to the child's stdin and close it. Without it, stdin is the null device. |
| `env(name, value)` | Set one variable for the child, overriding any inherited value. |
| `env_remove(name)` | Remove one variable from the child's environment. |
| `env_clear()` | Start from an empty environment instead of inheriting. Explicit `env` entries still apply. |
| `current_dir(dir)` | Run the child in `dir` instead of the current directory. |
| `timeout_ms(milliseconds)` | Bound the whole run; on expiry the child is killed and the `Output` reports `timed_out`. Zero, the default, is no deadline. A negative value is a `Failure` at run time. |
| `output()` | Spawn, capture stdout and stderr, feed any `stdin_data`, and wait. Returns `Result<Output, string>`. |
| `status()` | Spawn with stdout and stderr inherited and wait. The `Output` carries only status, signal, and `timed_out`. |
| `spawn()` | Spawn with captured stdout and stderr and return the running `Child`. `timeout_ms` does not apply; bound the wait instead. |
| `spawn_piped()` | Spawn with stdin, stdout, and stderr all piped and open for interactive protocols. `stdin_data` is a `Failure` here; the caller owns stdin. |

The environment is inherited unless `env_clear` opts out;
`env` and `env_remove` adjust it by name, and an overridden
`PATH` governs program resolution. Captured output must be
valid UTF-8 and at most 64 MiB per stream; past either, the
run is a `Failure`. Failure to spawn (program not found, bad
working directory) is a `Failure`; a child that exits nonzero
is `Success` with its status. A `Command` may be run more than
once; each run spawns a fresh child.

`Output` is a struct with `status` (the exit code, or -1
when `signal` names the terminating signal on POSIX or the
wait timed out), `signal`, `stdout`, `stderr`, and
`timed_out`.

## Child

| Method | Semantics |
| --- | --- |
| `id()` | The operating-system process id, or 0 once waited on. |
| `write_stdin(text, timeout_ms)` | Write to a `spawn_piped` child's stdin. `timeout_ms` must be positive. `Success` is the bytes written, short of `len(text)` only on timeout. |
| `read_stdout(max_bytes, timeout_ms)` | Read up to `max_bytes` from a `spawn_piped` child's stdout. Returns `Result<PipeRead, string>`. |
| `read_stderr(max_bytes, timeout_ms)` | The `read_stdout` contract on stderr. |
| `close_stdin()` | Close a `spawn_piped` child's stdin. Closing twice is `Success`. |
| `kill()` | Kill the child. The exit is still collected with `wait`. |
| `wait()` | Wait without a deadline and collect the captured output. |
| `wait_timeout(milliseconds)` | Wait at most `milliseconds` (0 is no deadline); on expiry the child is killed and the `Output` reports `timed_out`. |

Waiting twice is a `Failure`, never a crash. Pipe operations on
a child that was not `spawn_piped`, a non-positive pipe
timeout, and writing after `close_stdin` are `Failure` values.

`PipeRead` is a struct with `data`, `eof`, and `timed_out`;
exactly one outcome holds per read: non-empty `data`, `eof`
(the stream is closed and drained), or `timed_out` (the
deadline passed with no data). `data` is raw bytes and may
split a multi-byte UTF-8 sequence, so frame by length or
accumulate before decoding. Reading one stream drains the
other into its buffer meanwhile, so a child filling stderr
cannot deadlock a stdout read; unread buffered output is
bounded at 64 MiB per stream. `wait` on a `spawn_piped`
child closes stdin first and collects the output left
unread, as raw bytes.

## Shell

| Function | Type | Semantics |
| --- | --- | --- |
| `run_shell(command)` | `Result<integer, string>` | Runs a shell command and waits for it. `Success` is the shell's exit code, the same status `Command` reports in `Output.status`: -1 when a signal killed the shell (the signal number itself needs `Command`), and a missing command is the shell's own exit code, 127 on POSIX. `Failure` is only a shell that cannot start, or a command string containing a NUL byte. The command is one shell string, with everything that implies: quote untrusted input yourself, or do not put it in the string at all. Prefer `Command`, whose argv needs no quoting. |

```freya check
import std::process from std as process

private function main() -> void:
    mutable variable cmd: process::Command = process::command("git")
    cmd.args(["status", "--porcelain"])
    cmd.timeout_ms(10000)
    match cmd.output():
        case Success(out):
            print(out.status)
            print(out.stdout)
        end
        case Failure(message):
            print(message)
        end
    end
end
```

---

Previous: [std/env](env.md) | Next: [std/crypto](crypto.md)
