# Threads and channels

`thread_spawn(closure)` runs a `Function() returns T` closure on a real
OS thread and returns a `JoinHandle<T>`. `handle.join()` waits
and returns `Result<T, string>`: `Success` with the closure result,
or `Failure` with the thread's runtime error message. Joining twice
is `Failure("join handle was already joined")`. Dropping a handle
detaches the thread. A thread calling `exit(code)` joins as
`Failure("thread exited with code N")`; it cannot exit the process.

```freya run
private function main() returns void:
    variable ch: Channel<integer> = Channel<integer>::unbounded()
    variable handle: JoinHandle<integer> = thread_spawn(anonymous function [capture ch] () returns integer:
        mutable variable total: integer = 0
        for i: integer in 0..5:
            match ch.recv():
                case Some(v):
                    total += v
                end
                case None:
                    total += 0
                end
            end
        end
        return total
    end)
    for i: integer in 1..6:
        ch.send(i * 10)
    end
    match handle.join():
        case Success(v):
            print(v)
        end
        case Failure(e):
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
The closure given to `thread_spawn` is deep-copied into the
worker (captures included), the join result is deep-copied
back, and channel messages are deep-copied at send. Sharing and
cycles inside a copied graph are preserved. Mutating a received
array cannot touch the sender's copy. Data races on Freya
values are therefore impossible by construction; there is no
shared mutable state to lock.

A `mutable variable` capture is a shared cell, and a shared cell
cannot cross to the worker heap: deep-copying it would
silently detach the sharing. The same holds for a reference
binding capture, which shares a place. A literal closure passed
directly to `thread_spawn` that captures a `mutable variable`
or a reference binding is therefore a compile error. Sending a
structure with reference fields over a channel snapshots the
graph: aliasing and cycles inside the copy are preserved, and
identity with the sender is cut. Capture a snapshot instead --
`variable count_snapshot: integer = count`, then
`[capture count_snapshot]` -- or send updates over a channel.
A closure value stored in a variable first and then spawned
is deep-copied with its environment, cell included, so the
worker's copy is detached from the original; that copy is
the documented semantics for indirect closures.

Three things cross by reference, deliberately:

- A `Channel<T>` value is a handle to a synchronized queue;
  copying it (including into a spawned closure) shares the same
  channel. Channels are the communication mechanism.
- A `JoinHandle<T>` is a handle to synchronized join state, so
  it can be sent to another thread and joined there. A second
  `join()` still reports `Failure("join handle was already
  joined")`, and dropping every handle detaches the worker.
- A `pointer` crosses as a raw address. That is an FFI value; using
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

Capacity is explicit at construction, with Go semantics.
`new Channel<T>(capacity)` requires the capacity: 0 is a
rendezvous channel, where `send` completes only when a
receiver takes the value, and a positive capacity bounds the
queue, with `send` blocking while it is full (backpressure).
An unbounded queue is written `Channel<T>::unbounded()`, or
`Channel::unbounded()` where the element type comes from the
binding annotation. There is no default capacity and no
magic number for unbounded. A negative capacity is a runtime
error. `send` returns `false` when the channel is closed,
including a rendezvous or bounded send still waiting when
`close` happens. `recv` blocks and returns `Option<T>`:
`None` once the channel is closed and drained. `try_recv`
never blocks. `close` wakes every waiter; queued messages
still drain before `recv` reports `None`. `is_closed`
reports the flag. In asynchronous code, `await asynchronous::recv(channel)`
and `await asynchronous::send(channel, value)` wait without blocking
the event loop, including on a rendezvous channel.

A `using` binding scopes the close, not the workers:
`using jobs: Channel<integer> = new Channel<integer>(0):` closes the
channel when the block exits, on every exit path, and
receivers drain what is queued before reporting `None`.
Joining worker threads spawned inside the block is still the
program's explicit `join()`; structured concurrency with an
automatic join is a separate facility, not part of `using`.

```freya run
private function main() returns void:
    variable ch: Channel<integer> = new Channel<integer>(2)
    print(ch.try_recv().is_some())
    print(ch.send(7))
    print(ch.recv().value_or(-1))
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

## Select

`select` waits on several channel operations at once and runs
exactly one arm: the first communication case that can
proceed, an `after(milliseconds)` timeout, or `default` when
no communication case is ready. A receive case binds
`Option<T>`, a send case binds the `boolean` result, and either
binding may be omitted or written `_ =` to discard it. Case
operands are evaluated once, in source order, before waiting.
When several communication cases are ready, the choice
rotates between executions instead of following source order,
so a busy first case cannot starve the rest.

```freya run
private function main() returns void:
    variable jobs: Channel<integer> = new Channel<integer>(1)
    variable results: Channel<integer> = new Channel<integer>(1)
    print(jobs.send(20))
    select:
        case value = jobs.recv():
            print(value.value_or(-1))
        end
        case ok = results.send(1):
            print(ok)
        end
        default:
            print("idle")
        end
    end
    select:
        case value = jobs.recv():
            print(value.value_or(-1))
        end
        case after(10):
            print("timeout")
        end
    end
end
// output:
// true
// 20
// timeout
```

A receive case on a closed and drained channel leaves the
wait set: it never delivers `None` and cannot spin. Queued
messages on a closed channel still deliver `Some`. When
every case is a closed and drained receive and no send,
`after`, or `default` case remains, select fails with a
runtime error instead of waiting forever. A send case on a
closed channel is ready immediately and binds `false`; a
send still waiting when its channel closes also binds
`false`. Ready communication cases win over an expired
`after`, and an expired `after` wins over `default`, so
`after(0)` is a non-blocking timeout that beats `default`;
a `default` next to a positive `after` fires first. Inside
an asynchronous function select suspends the task without blocking
the event loop; elsewhere it blocks the current thread like
`recv`. `break` and `continue` in an arm apply to the
enclosing loop.

Printing from several threads interleaves at line granularity
of each `print` call's output as the operating system schedules
it; order between threads is not specified.

---

Previous: [Asynchronous and await](asynchronous.md) |
Next: [Macros](macros.md)
