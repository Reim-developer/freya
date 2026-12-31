# std/process

Child processes. Exiting and reading argv are the `exit`
and `args` builtins; running another program is an
explicit import.

```text
FROM std IMPORT process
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
| `output()` | Spawn, capture stdout and stderr, feed any `stdin_data`, and wait. Returns `Result OF Output AND string`. |
| `status()` | Spawn with stdout and stderr inherited and wait. The `Output` carries only status, signal, and `timed_out`. |
| `spawn()` | Spawn with captured stdout and stderr and return the running `Child`. `timeout_ms` does not apply; bound the wait instead. |
| `spawn_piped()` | Spawn with stdin, stdout, and stderr all piped and open for interactive protocols. `stdin_data` is a `Failure` here; the caller owns stdin. |
| `output_asynchronous()` | The asynchronous form of `output()`: `Future OF (Result OF Output AND string)`, waited for on the event loop. |
| `status_asynchronous()` | The asynchronous form of `status()`. |
| `spawn_asynchronous()` | The asynchronous form of `spawn()`: `Future OF (Result OF Child AND string)` with captured streams draining while the loop is driven. |
| `spawn_piped_asynchronous()` | The asynchronous form of `spawn_piped()`. `stdin_data` is a `Failure` here, as `spawn_piped`. |

The environment is inherited unless `env_clear` opts out;
`env` and `env_remove` adjust it by name, and an overridden
`PATH` governs program resolution. Captured output must be
valid UTF-8 and at most 64 MiB per stream; past either, the
run is a `Failure`. Failure to spawn (program not found, bad
working directory) is a `Failure`; a child that exits nonzero
is `Success` with its status. A `Command` may be run more than
once; each run spawns a fresh child.

`Output` is a structure with `status` (the exit code, or -1
when `signal` names the terminating signal on POSIX or the
wait timed out), `signal`, `stdout`, `stderr`, and
`timed_out`.

## Child

| Method | Semantics |
| --- | --- |
| `id()` | The operating-system process id, or 0 once waited on. |
| `write_stdin(text, timeout_ms)` | Write to a `spawn_piped` child's stdin. `timeout_ms` must be positive. `Success` is the bytes written, short of `len(text)` only on timeout. |
| `read_stdout(max_bytes, timeout_ms)` | Read up to `max_bytes` from a `spawn_piped` child's stdout. Returns `Result OF PipeRead AND string`. |
| `read_stderr(max_bytes, timeout_ms)` | The `read_stdout` contract on stderr. |
| `close_stdin()` | Close a `spawn_piped` child's stdin. Closing twice is `Success`. |
| `kill()` | Kill the child. The exit is still collected with `wait`. |
| `wait()` | Wait without a deadline and collect the captured output. |
| `wait_timeout(milliseconds)` | Wait at most `milliseconds` (0 is no deadline); on expiry the child is killed and the `Output` reports `timed_out`. |
| `write_stdin_asynchronous(text, timeout_ms)` | The asynchronous form of `write_stdin` for a `spawn_piped_asynchronous` child: `Future OF (Result OF integer AND string)`. |
| `read_stdout_asynchronous(max_bytes, timeout_ms)` | The asynchronous form of `read_stdout`: `Future OF (Result OF PipeRead AND string)`. |
| `read_stderr_asynchronous(max_bytes, timeout_ms)` | The asynchronous form of `read_stderr`. |
| `wait_asynchronous()` | The asynchronous form of `wait` for a `spawn_asynchronous` or `spawn_piped_asynchronous` child. |
| `wait_timeout_asynchronous(milliseconds)` | The asynchronous form of `wait_timeout`. |

Waiting twice is a `Failure`, never a crash. Pipe operations on
a child that was not `spawn_piped`, a non-positive pipe
timeout, and writing after `close_stdin` are `Failure` values.

`PipeRead` is a structure with `data`, `eof`, and `timed_out`;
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

## Asynchronous forms

The asynchronous forms carry the same `Result` contract, error
text, capture bound, and deadlines as the synchronous
forms, driven by libuv spawn and pipes on the event loop
instead of blocking it, so other tasks and other children
run while one child is waited on. Calling an asynchronous form
does not spawn until the future is awaited or spawned as a
task. Captured stdout and stderr drain into their buffers
while the loop is driven, so a child filling a pipe cannot
deadlock against a caller doing other work; a
`read_stdout_asynchronous`, a `read_stderr_asynchronous`, and a
`write_stdin_asynchronous` on one child may wait at once, while a
second operation in the same direction, or any pipe
operation while a wait is pending, is a `Failure`.

An asynchronous child is bound to the event loop that spawned it:
its asynchronous operations, `kill`, `close_stdin`, and a
synchronous `wait` belong on that loop and fail from
another loop instead of touching the child off-thread;
`id()` works anywhere. A synchronous `spawn` child has no
asynchronous forms and an asynchronous child has no synchronous
`write_stdin` or pipe reads; both misuses are `Failure`
values naming the form to use. A synchronous `wait` on an
asynchronous child pumps the spawning loop until the child is
collected; inside an asynchronous function prefer `wait_asynchronous`,
which lets other tasks run.

Cancellation follows the operation: cancelling the task
awaiting `output_asynchronous` or `status_asynchronous` kills and
discards the child, because nobody else can collect it,
and the future fails cancelled at once while the child is
reaped in the background. Cancelling a `wait_asynchronous`,
`read_stdout_asynchronous`, `read_stderr_asynchronous`, or
`write_stdin_asynchronous` leaves the child running and usable;
wait or read again to collect what was left. A write chunk
still in flight at its deadline or at cancellation is not
recalled: `write_stdin_asynchronous` reports the bytes confirmed
written, short of the request only on timeout, and the
unconfirmed remainder keeps delivering as the child reads,
so it must not be written again; the next write queues
behind it or fails while it is still in flight. A wait or
command deadline kills the child, reports `timed_out`, and
discards the capture pipes, so a grandchild that inherited
them cannot stretch the wait past the deadline; output
already drained is kept. A child still running when the
program ends is killed and reaped, never left as a zombie.

## Shell

| Function | Type | Semantics |
| --- | --- | --- |
| `run_shell(command)` | `Result OF integer AND string` | Runs a shell command and waits for it. `Success` is the shell's exit code, the same status `Command` reports in `Output.status`: -1 when a signal killed the shell (the signal number itself needs `Command`), and a missing command is the shell's own exit code, 127 on POSIX. `Failure` is only a shell that cannot start, or a command string containing a NUL byte. The command is one shell string, with everything that implies: quote untrusted input yourself, or do not put it in the string at all. Prefer `Command`, whose argv needs no quoting. |

```freya check
FROM std IMPORT process

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    MUTABLE VALUE VARIABLE cmd: process::Command = process::command("git")
    cmd.args(ARRAY "status", "--porcelain" END)
    cmd.timeout_ms(10000)
    MATCH cmd.output():
        CASE Success(IMMUTABLE VALUE out):
            print(out.status)
            print(out.stdout)
          END

        CASE Failure(IMMUTABLE VALUE message):
            print(message)
          END
      END
END FUNCTION main
```

---

Previous: [std/env](env.md) | Next: [std/crypto](crypto.md)
