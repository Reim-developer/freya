# std/strings

String utilities, written in Freya. All operations are
codepoint-based, matching the core string semantics.

```text
FROM std IMPORT strings
```

| Function | Semantics |
| --- | --- |
| `pad_left(IMMUTABLE VALUE text: string, IMMUTABLE VALUE width: integer, IMMUTABLE VALUE pad: string) RETURNS IMMUTABLE VALUE string` | Pads on the left with the pad string, repeated then truncated, until the result has at least `width` codepoints. An empty pad returns the original string. |
| `pad_right(IMMUTABLE VALUE text: string, IMMUTABLE VALUE width: integer, IMMUTABLE VALUE pad: string) RETURNS IMMUTABLE VALUE string` | The same on the right. |
| `center(IMMUTABLE VALUE text: string, IMMUTABLE VALUE width: integer, IMMUTABLE VALUE pad: string) RETURNS IMMUTABLE VALUE string` | Centers text in `width` codepoints; the extra codepoint of an odd margin goes on the right. |
| `lines(IMMUTABLE VALUE text: string) RETURNS IMMUTABLE VALUE ARRAY OF string` | Splits into lines on `"\n"`, stripping a trailing `"\r"` from each. A trailing newline does not produce a final empty line. The empty string yields an empty array. |
| `words(IMMUTABLE VALUE text: string) RETURNS IMMUTABLE VALUE ARRAY OF string` | Splits on runs of whitespace (space, tab, newline, carriage return), dropping empty parts. |
| `capitalize(IMMUTABLE VALUE text: string) RETURNS IMMUTABLE VALUE string` | Uppercases the first codepoint (full mapping, so it may expand, as sharp s to `SS`), leaving the rest unchanged. |
| `reverse(IMMUTABLE VALUE text: string) RETURNS IMMUTABLE VALUE string` | Reverses by codepoint, not by byte. |
| `count_occurrences(IMMUTABLE VALUE text: string, IMMUTABLE VALUE needle: string) RETURNS IMMUTABLE VALUE integer` | Non-overlapping occurrences of `needle`. An empty needle counts 0. |
| `strip_prefix(IMMUTABLE VALUE text: string, IMMUTABLE VALUE prefix: string) RETURNS IMMUTABLE VALUE Maybe OF string` | The remainder when `text` starts with `prefix`, else `None`. |
| `strip_suffix(IMMUTABLE VALUE text: string, IMMUTABLE VALUE suffix: string) RETURNS IMMUTABLE VALUE Maybe OF string` | The remainder when `text` ends with `suffix`, else `None`. |
| `is_blank(IMMUTABLE VALUE text: string) RETURNS IMMUTABLE VALUE boolean` | Whether the trimmed string is empty. |
| `truncate(IMMUTABLE VALUE text: string, IMMUTABLE VALUE width: integer) RETURNS IMMUTABLE VALUE string` | Truncates to at most `width` codepoints, ending with `"..."` when truncation happened and width leaves room for it. A non-positive width yields `EMPTY STRING`. |
| `from_bytes(IMMUTABLE VALUE bytes: ARRAY OF integer) RETURNS IMMUTABLE VALUE Result OF string AND string` | Validates byte values 0..255 as UTF-8. Invalid input is `Failure("invalid UTF-8")`. |

Core string methods (`split`, `trim`, `upper`, `replace`, parsing,
and the rest) are in [Core methods](core-methods.md#strings).

```freya run
FROM std IMPORT strings

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(strings::pad_left("42", 5, "0"))
    print(strings::pad_right("42", 5, "."))
    print(strings::center("hi", 6, "-"))
    print(len(strings::lines("a\nb\n")))
    print(strings::words("  one  two ") AT 1)
    print(strings::capitalize("freya"))
    print(strings::reverse("abc"))
    print(strings::count_occurrences("aaa", "aa"))
    print(strings::strip_prefix("freya-lang", "freya-").value_or("?"))
    print(strings::strip_suffix("file.frey", ".frey").value_or("?"))
    print(strings::is_blank("   "))
    print(strings::truncate("hello world", 8))
END FUNCTION main
```

**Results**

```text
00042
42...
--hi--
2
two
Freya
cba
1
lang
file
true
hello...
```

---

Previous: [std/collections](collections.md) | Next: [std/math](math.md)
