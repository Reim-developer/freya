# std/time

Wall-clock time, sleeping, and duration formatting.

```text
import std::time from std as time
```

| Function | Semantics |
| --- | --- |
| `now() returns float` | Seconds since the Unix epoch, wall clock. |
| `sleep_ms(ms: integer) returns void` | Sleeps at least `ms` milliseconds. A negative duration is a runtime error. |
| `format_duration_ms(ms: integer) returns string` | `"1h 02m 03s"`, `"2m 05s"`, or `"7s"` for a non-negative duration. Sub-second remainders are dropped. A negative duration formats as `"0s"`. |
| `elapsed_ms(since: float) returns integer` | Milliseconds elapsed since a `now()` reading. |

```freya run
import std::time from std as time

private function main() returns void:
    print(time::format_duration_ms(3723000))
    print(time::format_duration_ms(125000))
    print(time::format_duration_ms(7000))
    print(time::format_duration_ms(999))
    print(time::format_duration_ms(-5))
    variable start: float = time::now()
    time::sleep_ms(1)
    print(time::elapsed_ms(start) >= 0)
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

Previous: [std/random](random.md) | Next: [std/fs](fs.md)
