# std/time

Wall-clock time, sleeping, and duration formatting.

```text
IMPORT std::time FROM std AS time
```

| Function | Semantics |
| --- | --- |
| `now() RETURNS float` | Seconds since the Unix epoch, wall clock. |
| `sleep_ms(ms: integer) RETURNS void` | Sleeps at least `ms` milliseconds. A negative duration is a runtime error. |
| `format_duration_ms(ms: integer) RETURNS string` | `"1h 02m 03s"`, `"2m 05s"`, or `"7s"` for a non-negative duration. Sub-second remainders are dropped. A negative duration formats as `"0s"`. |
| `elapsed_ms(since: float) RETURNS integer` | Milliseconds elapsed since a `now()` reading. |

```freya run
IMPORT std::time FROM std AS time

PRIVATE FUNCTION main() RETURNS void:
    print(time::format_duration_ms(3723000))
    print(time::format_duration_ms(125000))
    print(time::format_duration_ms(7000))
    print(time::format_duration_ms(999))
    print(time::format_duration_ms(-5))
    VARIABLE start: float = time::now()
    time::sleep_ms(1)
    print(time::elapsed_ms(start) GREATER THAN OR EQUAL 0)
END FUNCTION main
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
