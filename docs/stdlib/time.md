# std/time

Time formatting helpers over the native `std.time_now` and
`std.sleep_ms` primitives, written in Freya. The native primitives
are in [The native std namespace](native.md#functions).

```text
import "std/time.frey" as time
```

| Function | Semantics |
| --- | --- |
| `format_duration_ms(ms: int) -> string` | `"1h 02m 03s"`, `"2m 05s"`, or `"7s"` for a non-negative duration. Sub-second remainders are dropped. A negative duration formats as `"0s"`. |
| `elapsed_ms(since: float) -> int` | Milliseconds elapsed since a `std.time_now()` reading. |

```freya run
import "std/time.frey" as time

function main() -> void:
    print(time.format_duration_ms(3723000))
    print(time.format_duration_ms(125000))
    print(time.format_duration_ms(7000))
    print(time.format_duration_ms(999))
    print(time.format_duration_ms(-5))
    let start: float = std.time_now()
    std.sleep_ms(1)
    print(time.elapsed_ms(start) >= 0)
end
// output:
// 1h 02m 03s
// 2m 05s
// 7s
// 0s
// 0s
// true
```

---

Previous: [std/random](random.md) | Next: [std/testing](testing.md)
