# std/json

`JsonValue` helpers over the native `std.json_parse` and
`std.json_stringify` primitives, written in Freya, merged with
the typed declaration of the native hot path (yyjson) as
`parse` and `stringify`: one import, `std/json`, exposes both.
JSON semantics
(numbers as `float`, insertion order, strict parsing, the 128
nesting cap) are specified in
[The native std namespace](native.md#jsonvalue-and-json-semantics).

```text
import "std/json" as json
```

## Accessors

Each accessor returns an `Option`: the extracted value when the
`JsonValue` has the matching variant, else `None`.

| Function | Semantics |
| --- | --- |
| `as_string(value: JsonValue) -> Option<string>` | The string payload. |
| `as_number(value: JsonValue) -> Option<float>` | The number payload. |
| `as_bool(value: JsonValue) -> Option<bool>` | The boolean payload. |
| `as_array(value: JsonValue) -> Option<JsonValue[]>` | The array payload. |
| `as_object(value: JsonValue) -> Option<Map<string, JsonValue>>` | The object payload. |
| `is_null(value: JsonValue) -> bool` | Whether the value is `JsonValue::Null`. |
| `get(value: JsonValue, field: string) -> Option<JsonValue>` | Field of an object value, or `None` when the value is not an object or the field is absent. |
| `string_field(value: JsonValue, field: string) -> Option<string>` | A string field of an object value. |
| `number_field(value: JsonValue, field: string) -> Option<float>` | A number field of an object value. |

## Builders

| Function | Semantics |
| --- | --- |
| `from_strings(values: string[]) -> JsonValue` | Builds a `JsonValue` array from strings. |
| `from_pairs(keys: string[], values: JsonValue[]) -> JsonValue` | Builds a `JsonValue` object from parallel key and value arrays. Later duplicate keys win, matching the parser. The shorter array bounds the pairs. |

```freya run
import "std/json" as json

function main() -> void:
    let text: string = "{{\"name\": \"freya\", \"count\": 3, \"tags\": [\"a\", \"b\"]}"
    match std.json_parse(text):
        Ok(value):
            print(json.string_field(value, "name").unwrap_or("?"))
            print(json.number_field(value, "count").unwrap_or(0.0))
            print(json.get(value, "missing").is_none())
            print(json.is_null(JsonValue::Null))
            print(std.json_stringify(json.from_strings(["x", "y"])))
            print(std.json_stringify(json.from_pairs(
                ["a"], [JsonValue::Number(1.0)])))
        end
        Err(message):
            print(message)
        end
    end
end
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
