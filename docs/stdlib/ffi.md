# std/ffi

Raw pointer operations for the FFI boundary. Every operation
except `null` and `is_null` is an unsafe function: each call
site must be written inside an `UNSAFE` expression, exactly
like an foreign call. The unsafe boundary is named, never
implied. See [FFI and embedding](../guide/ffi-and-embedding.md).

```text
FROM std IMPORT ffi
```

| Function | Type | Semantics |
| --- | --- | --- |
| `null()` | `pointer` | The null pointer. Needs no `UNSAFE`. |
| `is_null(p)` | `boolean` | Whether `p` is null. Needs no `UNSAFE`. |
| `alloc(bytes)` | `pointer` | Zeroed owned memory, 1 byte to 256 MiB; other sizes are runtime errors. Requires `UNSAFE`. |
| `free(p)` | `void` | Releases `alloc` memory. Requires `UNSAFE`. |
| `pointer_add(p, offset)` | `pointer` | Byte offset from `p`; a null base is a runtime error. Requires `UNSAFE`. |
| `read_integer(p)` / `write_integer(p, v)` | `integer` / `void` | 8-byte integer at `p`; null is a runtime error. Requires `UNSAFE`. |
| `read_float(p)` / `write_float(p, v)` | `float` / `void` | 8-byte float at `p`; null is a runtime error. Requires `UNSAFE`. |
| `read_byte(p)` / `write_byte(p, v)` | `integer` / `void` | One byte at `p`; null is a runtime error. Requires `UNSAFE`. |
| `callback(closure) WHERE F: typing::AnyType` | `Callback OF F` | A persistent C callback from a closure whose parameters and result have C ABI mappings. Requires `UNSAFE`. |

An unsafe function is declared with `UNSAFE FUNCTION` and
cannot be used as a value; calling one outside an `UNSAFE`
expression is a type error. The body of an unsafe function is
not implicitly unsafe: each unsafe operation inside it is
written with its own `UNSAFE`.

```freya run
FROM std IMPORT ffi

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(ffi::is_null(ffi::null()))

    IMMUTABLE VALUE VARIABLE p: pointer = UNSAFE ffi::alloc(16)

    UNSAFE ffi::write_integer(p, 42)
    print(UNSAFE ffi::read_integer(p))
    UNSAFE ffi::free(p)
END FUNCTION main
```

**Results**

```text
true
42
```

---

Previous: [std/asynchronous](asynchronous.md) | Next: [std/env](env.md)
