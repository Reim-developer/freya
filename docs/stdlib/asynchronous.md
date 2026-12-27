# std/asynchronous

Event-loop helpers. The runtime builtins `spawn` and
`block_on` need no import; timers and
channel waits are explicit imports. See
[Asynchronous and await](../guide/asynchronous.md) for the model.

```text
import std::asynchronous from std as asynchronous
```

| Function | Type | Semantics |
| --- | --- | --- |
| `sleep(ms)` | `Future<void>` | Timer future; completes after at least `ms` milliseconds on the event loop. A negative duration is a runtime error. |
| `yield_now()` | `Future<void>` | Completes on the next poll, requeueing the caller behind other runnable tasks. |
| `recv(channel) where T: typing::AnyType` | `Future<Option<T>>` | Completes with the next message, or `None` when closed and drained, without blocking the loop. |
| `send(channel, value) where T: typing::AnyType` | `Future<boolean>` | Completes with `true` once the value is queued or taken, parking while a bounded channel is full or a rendezvous channel has no receiver; `false` when the channel is closed. |

```freya run
import std::asynchronous from std as asynchronous

private asynchronous function run() returns Future<integer>:
    variable channel: Channel<integer> = new Channel<integer>(capacity: unbounded)
    channel.send(41)
    await asynchronous::sleep(1)
    await asynchronous::yield_now()
    variable value: Option<integer> = await asynchronous::recv<integer>(channel)
    return value.value_or(0) + 1
end

private function main() returns void:
    print(block_on(run()))
end
// output:
// 42
```

---

Previous: [std/io](io.md) | Next: [std/ffi](ffi.md)
