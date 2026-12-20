# std/async

Event-loop helpers. The runtime builtins `std.spawn`,
`std.block_on`, and `std.channel` need no import; timers and
channel waits are explicit imports. See
[Async and await](../guide/async.md) for the model.

```text
import "std/async" as async
```

| Function | Type | Semantics |
| --- | --- | --- |
| `sleep(ms)` | `Future<void>` | Timer future; completes after at least `ms` milliseconds on the event loop. A negative duration is a runtime error. |
| `yield_now()` | `Future<void>` | Completes on the next poll, requeueing the caller behind other runnable tasks. |
| `recv<T>(channel)` | `Future<Option<T>>` | Completes with the next message, or `None` when closed and drained, without blocking the loop. |
| `send<T>(channel, value)` | `Future<bool>` | Completes with `true` once the value is queued, parking while a bounded channel is full; `false` when the channel is closed. |

```freya run
import "std/async" as async

async function run() -> Future<int>:
    let channel: Channel<int> = std.channel<int>(0)
    channel.send(41)
    await async.sleep(1)
    await async.yield_now()
    let value: Option<int> = await async.recv<int>(channel)
    return value.unwrap_or(0) + 1
end

function main() -> void:
    print(std.block_on(run()))
end
// output:
// 42
```

---

Previous: [std/io](io.md) | Next: [std/ffi](ffi.md)
