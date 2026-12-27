# std/ffi

Raw pointer operations for the FFI boundary. Every operation
except `null` and `is_null` is an unsafe function: each call
site must be written inside an `unsafe` expression, exactly
like an foreign call. The unsafe boundary is named, never
implied. See [FFI and embedding](../guide/ffi-and-embedding.md).

```text
import std::ffi from std as ffi
```

| Function | Type | Semantics |
| --- | --- | --- |
| `null()` | `pointer` | The null pointer. Needs no `unsafe`. |
| `is_null(p)` | `boolean` | Whether `p` is null. Needs no `unsafe`. |
| `alloc(bytes)` | `pointer` | Zeroed owned memory, 1 byte to 256 MiB; other sizes are runtime errors. Requires `unsafe`. |
| `free(p)` | `void` | Releases `alloc` memory. Requires `unsafe`. |
| `pointer_add(p, offset)` | `pointer` | Byte offset from `p`; a null base is a runtime error. Requires `unsafe`. |
| `read_integer(p)` / `write_integer(p, v)` | `integer` / `void` | 8-byte integer at `p`; null is a runtime error. Requires `unsafe`. |
| `read_float(p)` / `write_float(p, v)` | `float` / `void` | 8-byte float at `p`; null is a runtime error. Requires `unsafe`. |
| `read_byte(p)` / `write_byte(p, v)` | `integer` / `void` | One byte at `p`; null is a runtime error. Requires `unsafe`. |
| `callback(closure) where F: typing::AnyType` | `Callback<F>` | A persistent C callback from a closure whose parameters and result have C ABI mappings. Requires `unsafe`. |

An unsafe function is declared with `unsafe function` and
cannot be used as a value; calling one outside an `unsafe`
expression is a type error. The body of an unsafe function is
not implicitly unsafe: each unsafe operation inside it is
written with its own `unsafe`.

```freya run
import std::ffi from std as ffi

private function main() returns void:
    print(ffi::is_null(ffi::null()))
    variable p: pointer = unsafe ffi::alloc(16)
    unsafe ffi::write_integer(p, 42)
    print(unsafe ffi::read_integer(p))
    unsafe ffi::free(p)
end
// output:
// true
// 42
```

---

Previous: [std/asynchronous](asynchronous.md) | Next: [std/env](env.md)
