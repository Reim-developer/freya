# std/asynchronous

Event-loop helpers: scheduling and driving tasks, timers, and
channel waits, all explicit imports. See
[Asynchronous and await](../guide/asynchronous.md) for the model.

```text
FROM std::asynchronous IMPORT spawn_task, block_on_task, detach_task, detach_group, TaskGroup
FROM std IMPORT asynchronous
```

| Function | Type | Semantics |
| --- | --- | --- |
| `spawn_task(future)` | `Task OF T` | Schedules a `Future OF T` on the current thread's scheduler. Tasks run only while `block_on_task` drives the loop. The task is owned and consumed exactly once, by `AWAIT`, `detach_task`, transfer, or a `TaskGroup` join; storing it in a container or field transfers the obligation to that place. The element type comes from the future, so the call writes no type argument. |
| `block_on_task(future)` | `T` | Drives the event loop until the `Future OF T` or `Task OF T` completes; re-raises its error. A pending owned task at the outermost return is a runtime error; a pending detached task is cancelled with its cleanup failure suppressed. A type error inside an asynchronous function. The element type comes from the argument, so the call writes no type argument. |
| `detach_task(task)` | `void` | Consumes a `Task OF T` and lets it run unobserved while `block_on_task` drives the loop. A detached task still pending at the outermost `block_on_task` return is cancelled, its deferred cleanups run, and its cleanup failure or `exit` is suppressed under the `block_on_task` result. Detaching a settled task is a no-op. The element type comes from the task, so the call writes no type argument. |
| `TaskGroup` | class | Structured concurrency: `NEW TaskGroup()` creates a group, `group.spawn(future)` registers a task and returns its must-use `Task OF T` handle, and `AWAIT group.join()` consumes the group, waits for every spawned task to settle, and propagates the first failure by completion order after cancelling the remaining tasks. The group is owned: leaving it unjoined and undetached, or spawning into it after it was joined, detached, or transferred, is a compile error through every name for the group. A stored group spawns and joins directly through its mutable place, as in `holder.group.spawn(future)` or `AWAIT (groups AT 0).join()`. |
| `detach_group(group)` | `void` | Consumes a `TaskGroup` and detaches every task spawned into it, as `detach_task` does for one task. |
| `sleep(ms)` | `Future OF void` | Timer future; completes after at least `ms` milliseconds on the event loop. A negative duration is a runtime error. |
| `yield_now()` | `Future OF void` | Completes on the next poll, requeueing the caller behind other runnable tasks. |
| `recv(channel) WHERE T: typing::AnyType` | `Future OF (Maybe OF T)` | Completes with the next message, or `None` when closed and drained, without blocking the loop. |
| `send(channel, value) WHERE T: typing::AnyType` | `Future OF boolean` | Completes with `TRUE` once the value is queued or taken, parking while a bounded channel is full or a rendezvous channel has no receiver; `FALSE` when the channel is closed. |

```freya run
FROM std IMPORT asynchronous
FROM std::asynchronous IMPORT block_on_task

PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF integer:
    IMMUTABLE VALUE VARIABLE channel: Channel OF integer = NEW Channel OF integer(capacity: unbounded)

    channel.send(41)
    AWAIT asynchronous::sleep(1)
    AWAIT asynchronous::yield_now()

    IMMUTABLE VALUE VARIABLE value: Maybe OF integer = AWAIT asynchronous::recv OF integer(channel)

    RETURN value.value_or(0) + 1
END FUNCTION run

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(block_on_task(run()))
END FUNCTION main
```

**Results**

```text
42
```

---

Previous: [std/io](io.md) | Next: [std/ffi](ffi.md)
