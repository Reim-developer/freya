# Language builtins in std

The `std` namespace needs no import and holds exactly the
language builtins below: process entry and exit, environment
reading, and the asynchronous and thread runtime. The list is closed.
Everything else in the standard library is a module imported
with a `std/` path, so a program's native surface is visible in
its imports: files through `std::fs`, stdin through `std::io`,
JSON through `std/json`, and so on. A local variable named
`std` or a module imported as `std` shadows the namespace.
Only functions exist in the namespace; `std` alone is not a
value. Named arguments are not accepted for these functions.

| Function | Type | Semantics |
| --- | --- | --- |
| `args()` | `string[]` | Arguments after the script path. An argument that is not valid UTF-8 is a runtime error. |
| `env(name)` | `Option<string>` | Environment value; `Some("")` when set but empty, `None` when unset. A value that is not valid UTF-8 is a runtime error. Setting a variable is [std/env](env.md). |
| `panic(value)` | diverging | Ends the program with a runtime error carrying `value`, displayed structurally. It has the expected type where one is known, so `case Failure(error) => panic(error)` type-checks as a match arm value, and a path ending in `panic(...)` counts as returning. |
| `exit(code)` | diverging | Ends the program with `code` as the exit status, unwinding and releasing every live value. It has the expected type where one is known, so `variable x: integer = exit(1)` and `return exit(1)` type-check, and a path ending in `exit(...)` counts as returning. |
| `spawn(future)` | `Task<T>` | Schedules a future on the event loop. Tasks run only while `block_on` drives the loop. |
| `block_on(future)` | `T` | Drives the event loop until the future or task completes; re-raises its error. A type error inside an asynchronous function. |
| `new Channel<T>(capacity)` | `Channel<T>` | Message queue with explicit capacity: 0 is a rendezvous channel (a send completes only when a receiver takes the value), a positive capacity bounds the queue and blocks `send` while full. |
| `Channel<T>::unbounded()` | `Channel<T>` | An unbounded message queue; `send` never blocks for space. The element type may come from the binding annotation: `Channel::unbounded()`. |
| `thread_spawn(closure)` | `JoinHandle<T>` | Runs the closure on a new OS thread with an isolated heap; captures are deep-copied. |

```freya run
private function main() returns void:
    print(len(args()))
    print(env("FREYA_EXAMPLE_UNSET").is_none())
    variable channel: Channel<integer> = Channel<integer>::unbounded()
    channel.send(7)
    print(channel.recv().value_or(0))
end
// output:
// 0
// true
// 7
```

---

Previous: [Standard library overview](index.md) | Next: [Core methods](core-methods.md)
