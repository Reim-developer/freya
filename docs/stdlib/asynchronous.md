# std/asynchronous

Event-loop helpers. The runtime builtins `spawn` and
`block_on` need no import; timers and
channel waits are explicit imports. See
[Asynchronous and await](../guide/asynchronous.md) for the model.

```text
IMPORT std::asynchronous FROM std AS asynchronous
```

| Function | Type | Semantics |
| --- | --- | --- |
| `sleep(ms)` | `Future OF void` | Timer future; completes after at least `ms` milliseconds on the event loop. A negative duration is a runtime error. |
| `yield_now()` | `Future OF void` | Completes on the next poll, requeueing the caller behind other runnable tasks. |
| `recv(channel) WHERE T: typing::AnyType` | `Future OF (Maybe OF T)` | Completes with the next message, or `None` when closed and drained, without blocking the loop. |
| `send(channel, value) WHERE T: typing::AnyType` | `Future OF boolean` | Completes with `TRUE` once the value is queued or taken, parking while a bounded channel is full or a rendezvous channel has no receiver; `FALSE` when the channel is closed. |

```freya run
IMPORT std::asynchronous FROM std AS asynchronous

PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS Future OF integer:
    VARIABLE channel: Channel OF integer = NEW Channel OF integer(capacity: unbounded)
    channel.send(41)
    AWAIT asynchronous::sleep(1)
    AWAIT asynchronous::yield_now()
    VARIABLE value: Maybe OF integer = AWAIT asynchronous::recv OF integer(channel)
    RETURN value.value_or(0) + 1
END FUNCTION run

PRIVATE FUNCTION main() RETURNS void:
    print(block_on(run()))
END FUNCTION main
```

**Results**

```text
42
```

---

Previous: [std/io](io.md) | Next: [std/ffi](ffi.md)
