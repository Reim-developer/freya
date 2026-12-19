# Standard library

The standard library has two layers.

The native `std` namespace needs no import and holds only host
primitives that cannot be written in Freya: file text read/write
as `Result`, stdin line, argv, env, wall time, sleep, seeded
random, `std.exit`, byte-string conversion, and JSON parse and
stringify over `JsonValue`. Its functions are specified in
[grammar.md](grammar.md#core-standard-library).

Everything else is written in Freya and ships as source modules
in the `std/` directory. Import one with a `std/` path:

```text
import "std/collections.frey" as collections

function main() -> void:
	var heap: collections.Heap<int> = collections.heap_new<int>()
	heap.push<int>(3)
	print(heap.pop<int>().unwrap_or(0))
end
```

Generic methods take explicit type arguments, as everywhere in
Freya: `heap.push<int>(3)`, not `heap.push(3)`.

## Resolution

`import "std/<name>.frey"` searches, in order:

1. `$FREYA_STD/<name>.frey`
2. `<exe-dir>/std/<name>.frey` (the build tree: the build copies
   `std/` next to the binary)
3. `<exe-dir>/../std/<name>.frey` (a binary in `build/` inside a
   source checkout)
4. `<exe-dir>/../share/freya/std/<name>.frey` (the installed
   layout: `bin/freya` with `share/freya/std/`, which is what
   `cmake --install` produces)
5. `./std/<name>.frey` relative to the working directory

The first candidate that exists wins. The part after `std/` must
stay inside the std directory: empty, `.`, and `..` components
are an error, and a missing module is an error naming the
searched locations, never a silent fallback to a relative file.
Ordinary imports stay relative to the importing file.

## Modules

| Module | Contents |
| --- | --- |
| `std/collections.frey` | `lower_bound`, `upper_bound`, `binary_search` over sorted arrays; `Heap<T: Ord>` max-heap (`heap_new`, `push`, `pop`, `peek`, `size`, `is_empty`); `Deque<T>` (`deque_new`, `push_back`, `push_front`, `pop_front`, `pop_back`, `peek_front`, `peek_back`, `to_array`, `clear`, `size`, `is_empty`); `frequencies`, `group_by` |
| `std/strings.frey` | `pad_left`, `pad_right`, `center`, `lines`, `words`, `capitalize`, `reverse` (by codepoint), `count_occurrences`, `strip_prefix`, `strip_suffix`, `is_blank`, `truncate` |
| `std/math.frey` | `clamp`, `sign`, `gcd`, `lcm`, `pow_int`, `factorial`, `is_prime`, `sum_to`, `lerp`, `average`, `median` |
| `std/option.frey` | `zip`, `flatten`, `filter`, `or_else`, `map_or`, `contains`, `transpose` |
| `std/result.frey` | `map_err`, `or_else`, `unwrap_or_else`, `is_ok_and`, `transpose`, `collect` |
| `std/iter.frey` | Generators `take_while`, `drop_while`, `scan`, `range_step`, `repeat`, `cycle`; `chunks`, `windows`, `unique`, `partition` |
| `std/json.frey` | `JsonValue` accessors `as_string`, `as_number`, `as_bool`, `as_array`, `as_object`, `is_null`, `get`, `string_field`, `number_field`; builders `from_strings`, `from_pairs` |
| `std/path.frey` | Lexical `basename`, `dirname`, `extension`, `stem`, `is_absolute`, `join`, `normalize`; both `/` and `\` separate on input, output uses `/`, and no function touches the filesystem |
| `std/testing.frey` | Legacy harness helpers kept for compatibility: `assert_eq_int`, `assert_eq_string`, `assert_eq_bool`, `assert_true`, `assert_false`; `Harness` with `check`, `check_eq_int`, `check_eq_string`, and `summary`. New tests use native `test` blocks and the builtin assertions; see [testing.md](testing.md) |
| `std/random.frey` | `shuffle` in place, `choice`, `sample`, `boolean`, over the native seeded generator |
| `std/time.frey` | `format_duration_ms`, `elapsed_ms` |

Semantics that matter:

- `Heap` is a max-heap; `pop` and `peek` return `Option`.
  `Deque` `push_front` is O(n), the other ends amortized O(1).
- `binary_search` returns the first matching index.
- `range_step` with a zero step yields nothing; `repeat` and
  `cycle` are infinite and compose with `take`.
- `sample` clamps `k` to the array length and does not modify
  its input; `shuffle` modifies in place through the shared
  array.
- Overflow in `lcm`, `pow_int`, and `factorial` is a runtime
  error, like all checked `int` arithmetic.

The modules are type-checked and tested by
`tests/freya/std_test.frey`, 82 native tests run through the real
binary in the end-to-end suite (`freya test
tests/freya/std_test.frey`), and `examples/stdlib_modules.frey`
is a runnable tour.
