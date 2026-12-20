# The native std namespace

The `std` namespace needs no import. A local variable named `std`
or a module imported as `std` shadows it. Only functions exist in
the namespace; `std` alone is not a value. Named arguments are not
accepted for std functions.

## Functions

| Function | Type | Semantics |
| --- | --- | --- |
| `std.read_file(path)` | `Result<string, string>` | Whole file, exact bytes, no newline translation on any platform. Failure is `Err("path: os error")`, never a runtime error; invalid UTF-8 content is `Err("path: invalid UTF-8")`. Files over 64 MiB are `Err`. |
| `std.read_text_file(path)` | `Result<string, string>` | Like `std.read_file`, then CRLF and CR line endings are normalized to LF. The only newline translation on read, and it is explicit in the name. |
| `std.write_file(path, content)` | `Result<int, string>` | Creates or truncates and writes the exact string bytes, no newline translation on any platform; `Ok` is bytes written. Failure is `Err` as above. |
| `std.write_text_file(path, content)` | `Result<int, string>` | Like `std.write_file`, but LF line endings are written as CRLF, the Windows text convention, on every platform. An existing CRLF stays one CRLF and a lone CR is written as data. `Ok` is the byte count on disk, after translation. |
| `std.read_line()` | `Option<string>` | One stdin line without its terminator. LF, CRLF, and CR each terminate a line. `None` at end of input; a final line without a terminator is `Some`, and an empty line is `Some("")`. Invalid UTF-8 input is a runtime error. |
| `std.args()` | `string[]` | Arguments after the script path. An argument that is not valid UTF-8 is a runtime error. |
| `std.env(name)` | `Option<string>` | Environment value; `Some("")` when set but empty, `None` when unset. A value that is not valid UTF-8 is a runtime error. |
| `std.time_now()` | `float` | Seconds since the Unix epoch, wall clock. |
| `std.sleep_ms(ms)` | `void` | Sleeps at least `ms` milliseconds. A negative duration is a runtime error. |
| `std.random_seed(seed)` | `void` | Reseeds the generator. Seed 0 selects the default state. |
| `std.random_int(min, max)` | `int` | Uniform in the inclusive range, without modulo bias. `min > max` is a runtime error. |
| `std.exit(code)` | diverging | Ends the program with `code` as the exit status, unwinding and releasing every live value. It has the expected type where one is known, so `let x: int = std.exit(1)` and `return std.exit(1)` type-check, and a path ending in `std.exit(...)` counts as returning. |
| `std.string_from_bytes(bytes)` | `Result<string, string>` | Validates byte values 0..255 as UTF-8. Invalid input is `Err("invalid UTF-8")`. |
| `std.json_parse(text)` | `Result<JsonValue, string>` | Parses JSON (below). Failure is `Err("invalid JSON at byte N: ...")`, never a runtime error. |
| `std.json_stringify(value)` | `string` | Compact JSON for a `JsonValue`. A non-finite number or nesting deeper than 128 is a runtime error. |
| `std.reflect_type_names()` | `string[]` | Registry names of the declared struct, class, enum, and trait types, in declaration order. See [std/reflect](reflect.md). |
| `std.reflect_type_info(name)` | `JsonValue` | Registry entry as a JSON object, or null for an unknown or ambiguous name. |
| `std.reflect_type_name(value)` | `string` | Declared type name of a value; a `dyn` value reports its concrete type. |
| `std.reflect_get_field(value, name)` | `Result<JsonValue, string>` | Public field by name. Private class fields are `Err`; reflection does not bypass visibility. |
| `std.reflect_call_dyn(value, name, args)` | `Result<JsonValue, string>` | Trait method of a `dyn` value by name, with `JsonValue` arguments. |
| `std.reflect_to_json(value)` | `Result<JsonValue, string>` | Serialize a value by reflection. |
| `std.reflect_from_json<T>(value)` | `Result<T, string>` | Deserialize a `JsonValue` into `T` by reflection. One of two generic std functions; `std.channel<T>` is the other. |
| `std.async_sleep(ms)` | `Future<void>` | Timer future; completes after at least `ms` milliseconds on the event loop. |
| `std.async_yield()` | `Future<void>` | Completes on the next poll, requeueing the caller behind other runnable tasks. |
| `std.spawn(future)` | `Task<T>` | Schedules a future on the event loop. Tasks run only while `std.block_on` drives the loop. |
| `std.block_on(future)` | `T` | Drives the event loop until the future or task completes; re-raises its error. A type error inside an async function. |
| `std.channel<T>(capacity)` | `Channel<T>` | Message queue; capacity 0 is unbounded, positive capacity blocks `send` while full. |
| `std.thread_spawn(closure)` | `JoinHandle<T>` | Runs the closure on a new OS thread with an isolated heap; captures are deep-copied. |
| `std.async_recv(channel)` | `Future<Option<T>>` | Completes with the next message, or `None` when closed and drained, without blocking the loop. |
| `std.async_read_file(path)` | `Future<Result<string, string>>` | Reads the whole file off the event loop; same result contract as `std.read_file`. |
| `std.ffi_null()` | `ptr` | The null pointer. Needs no `unsafe`. |
| `std.ffi_is_null(p)` | `bool` | Whether `p` is null. Needs no `unsafe`. |
| `std.ffi_alloc(bytes)` | `ptr` | Zeroed owned memory, 1 byte to 256 MiB; other sizes are runtime errors. Requires `unsafe`. |
| `std.ffi_free(p)` | `void` | Releases `std.ffi_alloc` memory. Requires `unsafe`. |
| `std.ffi_ptr_add(p, offset)` | `ptr` | Byte offset from `p`; null base is a runtime error. Requires `unsafe`. |
| `std.ffi_read_int(p)` / `std.ffi_write_int(p, v)` | `int` / `void` | 8-byte integer at `p`; null is a runtime error. Requires `unsafe`. |
| `std.ffi_read_float(p)` / `std.ffi_write_float(p, v)` | `float` / `void` | 8-byte float at `p`; null is a runtime error. Requires `unsafe`. |
| `std.ffi_read_byte(p)` / `std.ffi_write_byte(p, v)` | `int` / `void` | One byte at `p`; null is a runtime error. Requires `unsafe`. |
| `std.fs_exists(path)` | `bool` | Whether the path exists. |
| `std.fs_remove(path)` | `Result<int, string>` | Removes a file or empty directory. |
| `std.fs_mkdir(path)` | `Result<int, string>` | Creates one directory. |
| `std.fs_read_dir(path)` | `Result<string[], string>` | Entry names, excluding dot entries. |
| `std.env_set(name, value)` | `void` | Sets an environment variable for this process. |
| `std.process_run(command)` | `Result<int, string>` | Runs a shell command; `Ok` is the system status. |
| `std.crypto_sha256(text)` | `string` | SHA-256 digest as lowercase hex, computed by mbedTLS. |
| `std.crypto_hmac_sha256(key, text)` | `string` | HMAC-SHA-256 as lowercase hex. |
| `std.random_bytes(count)` | `string` | Cryptographic random bytes as lowercase hex, from the mbedTLS entropy source. Failure is a runtime error, never a seeded-PRNG fallback. |
| `std.tcp_connect(host, port)` | `Result<int, string>` | TCP connection; `Ok` is a socket handle. |
| `std.tcp_listen(port)` | `Result<int, string>` | Listening socket handle on all interfaces. |
| `std.tcp_accept(listener)` | `Result<int, string>` | Next connection handle; blocks. |
| `std.tcp_read(socket, max)` | `Result<string, string>` | Up to `max` bytes; empty at end of stream. |
| `std.tcp_write(socket, text)` | `Result<int, string>` | Bytes sent. |
| `std.tcp_close(socket)` | `void` | Closes a socket handle; closing twice is a no-op. |
| `std.http_get(url)` | `Result<string, string>` | HTTP/1.1 GET body for an `http://` or `https://` URL; redirects are not followed. |
| `std.https_get(url)` | `Result<string, string>` | GET an `https://` URL with certificate verification always required, against the system root store or `SSL_CERT_FILE`. See [HTTP and HTTPS](https.md). |
| `std.https_get_ca(url, ca_pem)` | `Result<string, string>` | Like `std.https_get`, verified against an explicit CA bundle in PEM form. |
| `std.async_https_get(url)` | `Future<Result<string, string>>` | Async `std.https_get`; the fetch runs off the event loop. |
| `std.async_https_get_ca(url, ca_pem)` | `Future<Result<string, string>>` | Async `std.https_get_ca`. |
| `std.http_request(method, url, headers, body, max_redirects, allow_https_downgrade, ca_pem, proxy_url, proxy_username, proxy_password, use_env_proxy, connect_timeout_ms, read_timeout_ms, total_timeout_ms, http_version, accept_encoding, client_cert_pem, client_key_pem, use_cookie_jar, cookie_jar)` | `Result<string, string>` | One HTTP/HTTPS request with explicit redirect and proxy policy. See [HTTP and HTTPS](https.md). |
| `std.async_http_request(...)` | `Future<Result<string, string>>` | Async `std.http_request` with the same arguments. |
| `std.http_request_full(...)` | `Result<(int, string[], string, string[], string), string>` | The same arguments as `std.http_request`; `Ok` is `(status, headers, body, cookies, version)` for the final response. See [HTTP and HTTPS](https.md). |
| `std.async_http_request_full(...)` | `Future<Result<(int, string[], string, string[], string), string>>` | Async `std.http_request_full` with the same arguments. |

Random is xorshift64* with a fixed default seed: an unseeded
program draws the same sequence on every run, and
`std.random_seed` makes a sequence reproducible. It is not
cryptographic. File contents are text: `std.write_file` writes the
string bytes exactly and `std.read_file` validates them as UTF-8.
Newline translation is never silent: the plain pair moves exact
bytes on Linux, macOS, and Windows alike, so a CRLF file read with
`std.read_file` keeps its CR bytes and a string written with
`std.write_file` lands byte for byte. The `text` pair is the
explicit translation: `std.read_text_file` normalizes CRLF and CR
to LF, and `std.write_text_file` writes LF as CRLF, identically on
every platform. A text round trip therefore preserves LF line
endings as CRLF on disk and reads them back as LF.

```freya run
function main() -> void:
    std.random_seed(42)
    print(std.random_int(1, 100))
    print(std.random_int(1, 100))
    print(len(std.args()))
    print(std.env("FREYA_EXAMPLE_UNSET").is_none())
    print(std.string_from_bytes([104, 105]).unwrap_or("?"))
end
// output:
// 1
// 99
// 0
// true
// hi
```

A file round trip through a `Result`, with failure as a value:

```freya check
function load(path: string) -> Result<string, string>:
    let text: string = std.read_file(path)?
    let written: int = std.write_file(path + ".copy", text)?
    print(written)
    return Ok(text)
end

function main() -> void:
    print(load("notes.txt").is_ok())
end
```

## JsonValue and JSON semantics

`JsonValue` is a builtin enum, constructed and matched like any
enum: `JsonValue::Null`, `JsonValue::Bool(bool)`,
`JsonValue::Number(float)`, `JsonValue::String(string)`,
`JsonValue::Array(JsonValue[])`, and
`JsonValue::Object(Map<string, JsonValue>)`. The name is reserved.

- Numbers are `float`. Integers above 2^53 lose precision
  (`9007199254740993` parses to the float printed as
  `9007199254740992`), a number overflowing `float` such as `1e999`
  is an `Err`, and stringifying a non-finite number is a runtime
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
- Nesting deeper than 128 arrays or objects is an `Err` when
  parsing and a runtime error when stringifying, so hostile input,
  hand-built deep values, and cyclic objects (a map containing
  itself through `JsonValue::Object`) fail explicitly instead of
  overflowing the stack or looping forever.
- Parsing and stringifying run in yyjson behind a thin wrapper
  that preserves the semantics above. Parse failures are
  `Err("invalid JSON at byte N: ...")` with the byte offset of
  the failure, including invalid UTF-8. The typed surface for
  import is `std/json`, which merges the typed declaration
  (`parse`, `stringify`) with the helpers written in Freya.

```freya run
function main() -> void:
    let text: string = "{{\"name\": \"freya\", \"tags\": [1, 2.5, true, null]}"
    match std.json_parse(text):
        Ok(value):
            print(std.json_stringify(value))
            match value:
                JsonValue::Object(fields):
                    print(std.json_stringify(fields["name"]))
                end
                _:
                    print("not an object")
                end
            end
        end
        Err(message):
            print(message)
        end
    end
    print(std.json_parse("[1,").is_err())
end
// output:
// {"name":"freya","tags":[1,2.5,true,null]}
// "freya"
// true
```

---

Previous: [Standard library overview](index.md) | Next: [Core methods](core-methods.md)
