# Threads and channels

`std.thread_spawn(closure)` runs a `fn() -> T` closure on a real
OS thread and returns a `JoinHandle<T>`. `handle.join()` waits
and returns `Result<T, string>`: `Ok` with the closure result,
or `Err` with the thread's runtime error message. Joining twice
is `Err("join handle was already joined")`. Dropping a handle
detaches the thread. A thread calling `std.exit(code)` joins as
`Err("thread exited with code N")`; it cannot exit the process.

```freya run
function main() -> void:
    let ch: Channel<int> = std.channel<int>(0)
    let handle: JoinHandle<int> = std.thread_spawn(fn() -> int:
        var total: int = 0
        for i: int in 0..5:
            match ch.recv():
                Some(v):
                    total += v
                end
                None:
                    total += 0
                end
            end
        end
        return total
    end)
    for i: int in 1..6:
        ch.send(i * 10)
    end
    match handle.join():
        Ok(v):
            print(v)
        end
        Err(e):
            print(e)
        end
    end
end
// output:
// 150
```

## The shared-state model

Each thread owns an isolated heap. Reference counts are
non-atomic and never shared, because no Freya value is ever
shared between threads: values cross only as deep copies.
The closure given to `std.thread_spawn` is deep-copied into the
worker (captures included), the join result is deep-copied
back, and channel messages are deep-copied at send. Sharing and
cycles inside a copied graph are preserved. Mutating a received
array cannot touch the sender's copy. Data races on Freya
values are therefore impossible by construction; there is no
shared mutable state to lock.

Three things cross by reference, deliberately:

- A `Channel<T>` value is a handle to a synchronized queue;
  copying it (including into a spawned closure) shares the same
  channel. Channels are the communication mechanism.
- A `JoinHandle<T>` is a handle to synchronized join state, so
  it can be sent to another thread and joined there. A second
  `join()` still reports `Err("join handle was already
  joined")`, and dropping every handle detaches the worker.
- A `ptr` crosses as a raw address. That is an FFI value; using
  it from two threads is the program's responsibility, inside
  `unsafe`, exactly as in C.

`Future`, `Task`, iterator, and `Callback` values cannot
cross: they name suspended execution (or a native trampoline)
in one heap. The checker rejects them statically wherever the
type is known - a channel element type, a channel send, a
thread return type - and a value hidden behind a dynamic type
is a runtime error naming the kind. Futures belong to one
thread's event loop; spawn a thread and use a channel when
work must move.

## Channels

`std.channel<T>(capacity)` creates a channel; capacity 0 is
unbounded, a positive capacity bounds the queue and `send`
blocks while it is full (backpressure). `send` returns `false`
when the channel is closed. `recv` blocks and returns
`Option<T>`: `None` once the channel is closed and drained.
`try_recv` never blocks. `close` wakes every waiter; queued
messages still drain before `recv` reports `None`.
`is_closed` reports the flag. In async code,
`await std.async_recv(channel)` waits without blocking the
event loop.

```freya run
function main() -> void:
    let ch: Channel<int> = std.channel<int>(2)
    print(ch.try_recv().is_some())
    print(ch.send(7))
    print(ch.recv().unwrap_or(-1))
    ch.close()
    print(ch.send(1))
    print(ch.recv().is_some())
end
// output:
// false
// true
// 7
// false
// false
```

Printing from several threads interleaves at line granularity
of each `print` call's output as the operating system schedules
it; order between threads is not specified.

---

Previous: [Async and await](async.md) |
Next: [Macros](macros.md)
