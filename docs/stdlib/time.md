# std/time

Wall-clock time, sleeping, and duration formatting.

```text
FROM std IMPORT time
```

| Function | Semantics |
| --- | --- |
| `now() RETURNS IMMUTABLE VALUE float` | Seconds since the Unix epoch, wall clock. |
| `sleep_ms(IMMUTABLE VALUE ms: integer) RETURNS IMMUTABLE VALUE void` | Sleeps at least `ms` milliseconds. A negative duration is a runtime error. |
| `format_duration_ms(IMMUTABLE VALUE ms: integer) RETURNS IMMUTABLE VALUE string` | `"1h 02m 03s"`, `"2m 05s"`, or `"7s"` for a non-negative duration. Sub-second remainders are dropped. A negative duration formats as `"0s"`. |
| `elapsed_ms(IMMUTABLE VALUE since: float) RETURNS IMMUTABLE VALUE integer` | Milliseconds elapsed since a `now()` reading. |

```freya run
FROM std IMPORT time

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(time::format_duration_ms(3723000))
    print(time::format_duration_ms(125000))
    print(time::format_duration_ms(7000))
    print(time::format_duration_ms(999))
    print(time::format_duration_ms(-5))

    IMMUTABLE VALUE VARIABLE start: float = time::now()

    time::sleep_ms(1)
    print(time::elapsed_ms(start) GREATER THAN OR EQUAL 0)
END FUNCTION main
```

**Results**

```text
1h 02m 03s
2m 05s
7s
0s
0s
true
```

---

Previous: [std/random](random.md) | Next: [std/fs](fs.md)
