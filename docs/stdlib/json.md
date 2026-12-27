# std/json

JSON parsing and stringifying over the builtin `JsonValue`
enumeration, plus accessors and builders written in Freya. Parsing
and stringifying run in yyjson behind the typed surface.

```text
IMPORT std::json FROM std AS json
```

| Function | Type | Semantics |
| --- | --- | --- |
| `parse(text)` | `Result OF JsonValue AND string` | Parses JSON (below). Failure is `Failure("invalid JSON at byte N: ...")`, never a runtime error. |
| `stringify(value)` | `string` | Compact JSON for a `JsonValue`. A non-finite number or nesting deeper than 128 is a runtime error. |

## JsonValue and JSON semantics

`JsonValue` is a builtin enumeration, constructed and matched like any
enumeration: `JsonValue::Null`, `JsonValue::Boolean(boolean)`,
`JsonValue::Number(float)`, `JsonValue::String(string)`,
`JsonValue::Array(ARRAY OF JsonValue)`, and
`JsonValue::Object(Map OF string TO JsonValue)`. The name is reserved.

- Numbers are `float`. Integers above 2^53 lose precision
  (`9007199254740993` parses to the float printed as
  `9007199254740992`), a number overflowing `float` such as `1e999`
  is a `Failure`, and stringifying a non-finite number is a runtime
  error, never a fabricated `null`. Integral numbers stringify as
  integers; other numbers use the `float` print rule.
- Objects preserve insertion order in the map; a duplicate key
  takes the last value at the first position, as map literals do.
  Stringify emits compact JSON in that order, escaping quotes,
  backslashes, and control characters (`\u00XX` where no short
  escape exists) and emitting other codepoints as raw UTF-8.
- Parsing is strict JSON: no trailing commas, no leading zeros, no
  `+1` or `.5`, no unescaped control characters in strings, no lone
  surrogates in `\u` escapes (valid surrogate pairs decode), and no
  trailing characters after the top-level value. Whitespace is
  space, tab, newline, and carriage return.
- Nesting deeper than 128 arrays or objects is a `Failure` when
  parsing and a runtime error when stringifying, so hostile input,
  hand-built deep values, and cyclic objects (a map containing
  itself through `JsonValue::Object`) fail explicitly instead of
  overflowing the stack or looping forever.

## Accessors

Each accessor returns a `Maybe`: the extracted value when the
`JsonValue` has the matching variant, else `None`.

| Function | Semantics |
| --- | --- |
| `as_string(value: JsonValue) RETURNS Maybe OF string` | The string payload. |
| `as_number(value: JsonValue) RETURNS Maybe OF float` | The number payload. |
| `as_boolean(value: JsonValue) RETURNS Maybe OF boolean` | The boolean payload. |
| `as_array(value: JsonValue) RETURNS Maybe OF (ARRAY OF JsonValue)` | The array payload. |
| `as_object(value: JsonValue) RETURNS Maybe OF (Map OF string TO JsonValue)` | The object payload. |
| `is_null(value: JsonValue) RETURNS boolean` | Whether the value is `JsonValue::Null`. |
| `get(value: JsonValue, field: string) RETURNS Maybe OF JsonValue` | Field of an object value, or `None` when the value is not an object or the field is absent. |
| `string_field(value: JsonValue, field: string) RETURNS Maybe OF string` | A string field of an object value. |
| `number_field(value: JsonValue, field: string) RETURNS Maybe OF float` | A number field of an object value. |

## Builders

| Function | Semantics |
| --- | --- |
| `from_strings(values: ARRAY OF string) RETURNS JsonValue` | Builds a `JsonValue` array from strings. |
| `from_pairs(keys: ARRAY OF string, values: ARRAY OF JsonValue) RETURNS JsonValue` | Builds a `JsonValue` object from parallel key and value arrays. Later duplicate keys win, matching the parser. The shorter array bounds the pairs. |

```freya run
IMPORT std::json FROM std AS json

PRIVATE FUNCTION main() RETURNS void:
    VARIABLE text: string = "{{\"name\": \"freya\", \"count\": 3, \"tags\": [\"a\", \"b\"]}"
    MATCH json::parse(text):
        CASE Success(value):
            print(json::string_field(value, "name").value_or("?"))
            print(json::number_field(value, "count").value_or(0.0))
            print(json::get(value, "missing").is_none())
            print(json::is_null(JsonValue::Null))
            print(json::stringify(json::from_strings(ARRAY "x", "y" END)))
            print(json::stringify(json::from_pairs(
                ARRAY "a" END, ARRAY JsonValue::Number(1.0) END)))
        END
        CASE Failure(message):
            print(message)
        END
    END
END FUNCTION main
// output:
// freya
// 3
// true
// true
// ["x","y"]
// {"a":1}
```

---

Previous: [std/iter](iter.md) | Next: [HTTP and HTTPS](https.md)
