# Async and await

An `async function` declares a return type of `Future<T>` and
produces a `T` from its `return` statements, the same convention
generators use with `Iterator<T>`. Calling it does not run the
body; it creates a future. Inside an async function, `await`
suspends until a `Future<T>` or `Task<T>` completes and evaluates
to its `T`. Outside one, `block_on` drives a future to
completion and returns its value.

```freya run
import std::async from std as async

private async function fetch(x: int) -> Future<int>:
    await async::sleep(1)
    return x * 2
end

private async function both() -> Future<int>:
    var a: int = await fetch(21)
    var task: Task<int> = spawn(fetch(100))
    var b: int = await task
    return a + b
end

private function main() -> void:
    print(block_on(both()))
end
// output:
// 242
```

## Spawning and the event loop

`spawn(future)` turns a future into a `Task<T>`: the same
computation, scheduled on the event loop. Tasks run only while a
`block_on` call is driving the loop; there is no background
thread quietly finishing work after `main` returns. A spawned
task nobody awaits still runs while the loop is driven for other
work, and a task still pending when the outermost `block_on`
returns is dropped, releasing its locals. Awaiting a future that
was never spawned schedules it the same way.

Scheduling is cooperative and single-threaded: a task runs until
it awaits something incomplete, completes, or fails. `await`
on an already-completed future does not suspend.
`async::yield_now()` completes on the next turn, which requeues
the caller behind other runnable tasks. Timers
(`async::sleep(ms)`), channel receives and sends
(`async::recv<T>(channel)`, completing with `Option<T>`;
`async::send<T>(channel, value)`, completing with `bool` -
`false` when the channel closed before the send landed), and
file reads and writes (`fs::read_async(path)`, completing
with `Result<string, string>`; `fs::write_async(path,
text)`, completing with `Result<int, string>`, the byte count),
and HTTP/HTTPS fetches (`https::get_async(url)`,
`https::get_ca_async(url, ca_pem)`, and
`https::request_async(...)` with its explicit redirect and
proxy policy, completing with
`Result<string, string>`; see
[HTTP and HTTPS](../stdlib/https.md)) are the readiness
sources. In generated C++ the loop parks on a platform
reactor (epoll, kqueue, or an I/O completion port) until a
readiness signal or the nearest timer deadline, and file
and HTTP work runs on a bounded worker pool, so the loop
never blocks on it and no thread is spawned per request. A
request cancelled while queued never starts; cancelling a
running one completes its future and discards the result.
Waiting costs no polling in either backend. An async
anonymous function uses the same capture rules as any other:
`async anonymous function [capture total] (x: int) -> Future<int> => x + total`,
or the block form ending with `end`. The expression body may
`await`; its value is the future's result.

A `select` statement inside an async function suspends the
task until a case is ready, its `after` timeout expires, or
its `default` arm runs, without blocking the event loop;
other tasks keep running. Cancelling the task removes a
select send that has not landed. In synchronous code the
same statement blocks the current thread. See
[Threads and channels](threads-and-channels.md#select).

Methods can be async in impl blocks, class bodies (including
`static async function`), and trait declarations:
`async function name(self: Self) -> Future<T>: ... end`.
Calling one creates the future without running the body, and
`self` is captured by value at the call, so the future may
outlive the receiver expression; mutations of `self` inside
the body do not write back to the caller.

## Errors and cancellation

A runtime error inside a task is captured into its future and
re-raised at the `await` or `block_on` that observes it, with
the original location. `exit` is not captured; it ends the
program.

`task.cancel()` requests cooperative cancellation and returns
whether this call made the request: `false` when the task is
already done or cancellation was already requested. Cancellation
is delivered at the next await point; awaiting a cancelled task
fails with `task cancelled`. Code between await points always
runs to the next suspension, so cancellation never interrupts a
half-updated structure. Deferred cleanups (`defer` and `using`)
registered by the task run when cancellation is delivered.
`task.is_done()` and
`future.is_done()` report completion without suspending.

```freya run
import std::async from std as async

private async function slow() -> Future<int>:
    await async::sleep(10000)
    return 1
end

private async function run() -> Future<void>:
    var task: Task<int> = spawn(slow())
    print(task.cancel())
    print(task.cancel())
end

private function main() -> void:
    block_on(run())
end
// output:
// true
// false
```

A spawned task still pending when the outermost `block_on`
returns is dropped as cancellation: its deferred cleanups run,
their failure or `exit` is suppressed under the `block_on`
result, and no background executor keeps it alive for a later
`block_on`. Awaiting it afterwards fails with `task cancelled`.

A wait cycle with no readiness source - a task awaiting itself,
directly or through others - is an `async deadlock` runtime
error, never a spin. Waiting on a channel is not a deadlock: a
send from another thread can satisfy it.

`await` outside an async function and `block_on` inside one
are type errors; the diagnostic names the form to use instead.
`main` cannot be async; drive the entry future with
`block_on`.

---

Previous: [Iterators and generators](iterators-and-generators.md) |
Next: [Threads and channels](threads-and-channels.md)
