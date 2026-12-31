# Language builtins in std

The `std` namespace needs no import and holds exactly the
language builtins below: process entry and exit, environment
reading, and the thread runtime. The list is closed. Scheduling
and driving asynchronous tasks are explicit imports,
`spawn_task`, `block_on_task`, `detach_task`,
`detach_group`, and `TaskGroup` from
[std/asynchronous](asynchronous.md).
Everything else in the standard library is a module imported
from `std`, so a program's native surface is visible in its
imports: `FROM std IMPORT fs` for files, `FROM std IMPORT io`
for stdin, `FROM std IMPORT json` for JSON, and so on. A local variable named
`std` or a module imported as `std` shadows the namespace.
Only functions exist in the namespace; `std` alone is not a
value. Named arguments are not accepted for these functions.

| Function | Type | Semantics |
| --- | --- | --- |
| `args()` | `ARRAY OF string` | Arguments after the script path. An argument that is not valid UTF-8 is a runtime error. |
| `env(name)` | `Maybe OF string` | Environment value; `Some(EMPTY STRING)` when set but empty, `None` when unset. A value that is not valid UTF-8 is a runtime error. Setting a variable is [std/env](env.md). |
| `panic(value)` | diverging | Ends the program with a runtime error carrying `value`, displayed structurally. It has the expected type where one is known, so `CASE Failure(IMMUTABLE VALUE error) THEN panic(error)` type-checks as a match arm value, and a path ending in `panic(...)` counts as returning. |
| `exit(code)` | diverging | Ends the program with `code` as the exit status, unwinding and releasing every live value. It has the expected type where one is known, so `IMMUTABLE VALUE VARIABLE x: integer = exit(1)` and `RETURN exit(1)` type-check, and a path ending in `exit(...)` counts as returning. |
| `NEW Channel OF T(capacity: capacity)` | `Channel OF T` | Message queue with explicit capacity: 0 is a rendezvous channel (a send completes only when a receiver takes the value), a positive capacity bounds the queue and blocks `send` while full. |
| `NEW Channel OF T(capacity: unbounded)` | `Channel OF T` | An unbounded message queue; `send` never blocks for space. |
| `thread_spawn(closure)` | `JoinHandle OF T` | Runs the closure on a new OS thread with an isolated heap; captures are deep-copied. |

```freya run
PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(len(args()))
    print(env("FREYA_EXAMPLE_UNSET").is_none())

    IMMUTABLE VALUE VARIABLE channel: Channel OF integer = NEW Channel OF integer(capacity: unbounded)

    channel.send(7)
    print(channel.recv().value_or(0))
END FUNCTION main
```

**Results**

```text
0
true
7
```

---

Previous: [Standard library overview](index.md) | Next: [Core methods](core-methods.md)
