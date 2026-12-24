# FFI and embedding

## Calling C from Freya

An `extern` declaration names a C function with an explicit
Freya signature, a library, and a symbol. It has no body, and
every call site must be inside an `unsafe` expression: the
unsafe boundary is named, never implied.

```freya run
private unsafe extern function labs(x: int) -> int from "c" symbol "labs"
private unsafe extern function c_strlen(s: string) -> u64 from "c" symbol "strlen"

private function main() -> void:
    print(unsafe labs(-42))
    print(unsafe c_strlen("hello"))
end
// output:
// 42
// 5
```

The library `"c"` is the process C library. On Windows it
searches the main executable, then `ucrtbase.dll`, then the
legacy `msvcrt.dll` for stdio symbols the universal CRT does
not export. Any other name is passed to the platform loader
as written (`dlopen` / `LoadLibrary`). Loading is lazy, at
the first call; a missing library or symbol is a runtime
error at that call, not a crash.
The declared signature is trusted, never verified against the
real function: a wrong declaration is undefined behavior, as in
C. That is what `unsafe` marks.

The type mapping is exact, with no implicit conversions:

| Freya | C |
| --- | --- |
| `int` | `int64_t` |
| `i32`, `u32`, `u64` | the exact-width integer |
| `float` | `double` |
| `f32` | `float` |
| `bool` | `_Bool` |
| `char` | `uint32_t` (one Unicode scalar) |
| `string` | borrowed `const char *`, NUL-terminated |
| `ptr` | `void *` |
| `void` return | `void` |

At most 12 parameters, at most 8 of them `float`/`f32`, and no
array or enum parameters; the checker rejects those
declarations. A struct passes by value only when it is
declared `repr(c)`, which fixes its field layout to C rules
and restricts fields to scalar, `ptr`, and nested `repr(c)`
struct types, at most 16 bytes in total:

```freya run
private repr(c) struct DivResult:
    public quot: i32
    public rem: i32
end

private unsafe extern function c_div(numer: i32, denom: i32) -> DivResult from "c" symbol "div"

private function main() -> void:
    var d: DivResult = unsafe c_div(i32(17), i32(5))
    print(d.quot)
    print(d.rem)
end
// output:
// 3
// 2
```

An ordinary struct has no C layout guarantee and is rejected
at an extern boundary. Declare the fields exactly as the C
struct declares them, including widths: `long` is 64-bit on
POSIX and 32-bit on Windows, so a struct mirroring `ldiv_t`
differs by platform. A variadic C function ends its parameter list
with `...`:

```freya check
import std::ffi from std as ffi

private unsafe extern function sprintf(buf: ptr, fmt: string, ...) -> i32 from "c" symbol "sprintf"

private function main() -> void:
    var buf: ptr = unsafe ffi::alloc(128)
    var written: i32 = unsafe sprintf(buf, "%d %s %.2f", i32(42), "freya", 1.5)
    print(written)
    unsafe ffi::free(buf)
end
```

On Windows the C runtime inlines `sprintf`, so declare an
exported variadic function such as `wsprintfA` from
`user32.dll` instead.

Variadic arguments are scalar C types checked at the call,
with C default promotions: `f32` promotes to `double`, and
narrower integers travel in a 64-bit slot, so the declared
format or signature must still match what the C function
expects. Named arguments are not accepted at an extern call. A `string` argument is
borrowed for the call only; a Freya string containing a NUL
byte is a runtime error rather than a truncated C string. A
`string` return is copied out of a borrowed `const char *` the
C side keeps owning - it is never freed by Freya - and a null
return is a runtime error.

### Callbacks: C calling Freya

A parameter of function type `Function(...) -> T` passes a Freya
closure as a C function pointer, so C code can call back during
the extern call:

```freya run
import std::ffi from std as ffi

private unsafe extern function c_qsort(base: ptr, count: u64, size: u64, compare: Function(ptr, ptr) -> int) -> void from "c" symbol "qsort"

private function main() -> void:
    var p: ptr = unsafe ffi::alloc(40)
    mutable var values: int[] = [5, 2, 9, 1, 7]
    for i: int in 0..5:
        unsafe ffi::write_int(unsafe ffi::ptr_add(p, i * 8), values[i])
    end
    unsafe c_qsort(p, u64(5), u64(8), anonymous function (a: ptr, b: ptr) -> int:
        var x: int = unsafe ffi::read_int(a)
        var y: int = unsafe ffi::read_int(b)
        if x < y:
            return -1
        end
        if x > y:
            return 1
        end
        return 0
    end)
    for i: int in 0..5:
        print(unsafe ffi::read_int(unsafe ffi::ptr_add(p, i * 8)))
    end
    unsafe ffi::free(p)
end
// output:
// 1
// 2
// 5
// 7
// 9
```

Callback parameters and results may be integer-class,
`float`/`f32`, `string`, or `ptr`. The function pointer is
valid only for the duration of the extern call. A runtime
error inside a callback returns the default value to C and
propagates as the extern call's error afterwards; `exit`
inside a callback is reported the same way and does not end
the process from inside C.

For a callback C keeps beyond one call - an `atexit` handler,
a comparator stored by a library - create an explicit handle:

```freya run
import std::ffi from std as ffi

private unsafe extern function c_qsort(base: ptr, count: u64, size: u64, compare: Function(ptr, ptr) -> int) -> void from "c" symbol "qsort"

private function main() -> void:
    var cmp: Callback<Function(ptr, ptr) -> int> = unsafe ffi::callback<Function(ptr, ptr) -> int>(anonymous function (a: ptr, b: ptr) -> int:
        var x: int = unsafe ffi::read_int(a)
        var y: int = unsafe ffi::read_int(b)
        if x < y:
            return -1
        end
        if x > y:
            return 1
        end
        return 0
    end)
    var p: ptr = unsafe ffi::alloc(24)
    mutable var values: int[] = [3, 1, 2]
    for i: int in 0..3:
        unsafe ffi::write_int(unsafe ffi::ptr_add(p, i * 8), values[i])
    end
    unsafe c_qsort(p, u64(3), u64(8), cmp)
    for i: int in 0..3:
        print(unsafe ffi::read_int(unsafe ffi::ptr_add(p, i * 8)))
    end
    print(cmp.release())
    print(cmp.is_released())
    unsafe ffi::free(p)
end
// output:
// 1
// 2
// 3
// true
// true
```

The handle owns the closure until `release()`; dropping the
handle does not release it, because C may still hold the
pointer. A handle fills an extern callback parameter
directly, as above; it is not a Freya function value and
cannot be assigned to, passed as, or returned as an
`Function(...) -> T`. `release()` returns whether this call
released it, and a released or wrong-thread invocation
returns the default value to C instead of touching a dead
heap. Passing a released handle to an extern call is a
runtime error. `unsafe cmp.ptr()` exposes the raw C
function pointer for APIs that take `ptr`, and returns a
null pointer after release. At most 32 callbacks are in
flight at once.

### Pointer operations

`ffi::alloc(bytes)` returns zeroed memory the program owns
and must release with `ffi::free`; sizes outside
1 byte to 256 MiB are runtime errors. `ffi::ptr_add`,
`ffi::read_int` / `ffi::write_int`,
`ffi::read_float` / `ffi::write_float`, and
`ffi::read_byte` / `ffi::write_byte` operate on `ptr`
values; every one requires `unsafe`, and a null dereference is
a runtime error, never a crash. `ffi::null()` and
`ffi::is_null(p)` need no unsafe block. A wild non-null
pointer remains the program's responsibility.

## Declaring host functions in source

A `host function` declaration names a function the host
program supplies, with an explicit Freya signature and no
body. It is the safe counterpart of `unsafe extern`: values
cross as checked embedding trees, so calls need no `unsafe`,
and the signature is verified against the registration
instead of trusted.

```freya check
private host function host_add(x: int, y: int) -> int

private function compute(x: int) -> int:
    return host_add(x, 22)
end
```

The declaration type-checks like any function, including as
a value: `var add: Function(int, int) -> int = host_add` binds the
host function itself. It may be `public` and imported like any
other declaration, so a module declares its host boundary
once and importers call it as `lib::host_add(...)`. The
registration name is the declared name and is global across
modules: declaring the same host name in two modules is an
error, because both would compete for one host callback.
Declare it in one module and import it. A host function
cannot be generic and its parameters cannot be variadic,
defaulted, or `mutable var`, because the host callback receives
exactly the declared parameters; `main` cannot be a host
function.

Who supplies the implementation depends on how the program
runs:

- Under `freya run` there is no host registration, so
  calling a declared host function is a runtime error at
  the call site, never an unknown-name diagnostic:

```freya runtime-error
private host function host_add(x: int, y: int) -> int

private function main() -> void:
    print(host_add(20, 22))
end
// error: host function is not registered
```

- Under `freya build --target cpp` the declaration alone
  generates the wrapper and its registration slot. Link a
  host translation unit that registers a callback under the
  declared name with `freya_cpp_register_host` before `main`
  runs, for example from a static initializer. The callback
  and value-tree types are the embedding types below, so one
  callback serves both backends. See
  [C++ code generation](../advanced/cpp-codegen.md#host-functions)
  for the registration contract, and
  `examples/host_functions/` for a complete program.

- Under the embedding API, registering a native of the same
  name satisfies the declaration when the signatures match.
  A declaration whose signature differs from the
  registration is an error when the source loads or
  generates, and a declaration nobody registered loads and
  type-checks, then reports `host function is not
  registered` when called, exactly as under the CLI.

## Embedding Freya in a C host

The public header is `<Freya.h>`, and it is the entire
public C API, like `Python.h`: the `freya_embed` Bazel target
is the supported dependency, and the internal headers in the
source tree are not installed and may change without notice.
A host creates a VM,
registers native functions Freya code calls by name, loads
source, and calls functions. Source may declare the same
boundary with `host function`, as above; a registration of
the declared name and signature satisfies the declaration.
Every failure is a status value plus a message from
`freya_embed_last_error`; the embedding layer never exits the
process on a Freya error.

```c
#include <stdio.h>
#include <Freya.h>

static int host_add(void *userdata, const FreyaEmbedValue *args,
                    size_t argc, FreyaEmbedValue *result_out,
                    char *error, size_t error_capacity) {
    *result_out =
        freya_embed_int(args[0].int_value + args[1].int_value);
    return 0;
}

int main(void) {
    FreyaEmbedConfig config;
    FreyaEmbedVm *vm;
    FreyaEmbedKind params[2] = {FREYA_EMBED_INT, FREYA_EMBED_INT};
    FreyaEmbedValue args[1] = {freya_embed_int(20)};
    FreyaEmbedValue result;
    config.capabilities = 0; /* no file, env, FFI, threads */
    config.instruction_budget = 1000000;
    config.memory_cap = 16 * 1024 * 1024;
    config.jit_enabled = 1;
    config.output = stdout;
    vm = freya_embed_create(&config);
    freya_embed_register_native(vm, "host_add", params, 2,
                                FREYA_EMBED_INT, host_add, NULL);
    freya_embed_load_source(
        vm, "example.frey",
        "function compute(x: int) -> int:\n"
        "\treturn host_add(x, 22)\n"
        "end\n");
    freya_embed_call(vm, "compute", args, 1, &result, NULL);
    printf("%lld\n", (long long)result::int_value); /* 42 */
    freya_embed_destroy(vm);
    return 0;
}
```

This program is `examples/embedding/main.c`, built and run in
CI. The sandbox is explicit in `FreyaEmbedConfig`:

- `capabilities` is a mask of `FREYA_EMBED_CAP_FILE`,
  `FREYA_EMBED_CAP_ENV`, `FREYA_EMBED_CAP_EXIT`,
  `FREYA_EMBED_CAP_FFI`, `FREYA_EMBED_CAP_THREAD`, and
  `FREYA_EMBED_CAP_STDIN`. An omitted capability makes the
  corresponding std operation a runtime error at its call
  site. A NULL config grants everything, like the CLI.
- `instruction_budget` counts bytecode instructions and
  disables the JIT for the run, so native loops cannot bypass
  the count. Exceeding it is an ordinary runtime error.
- `memory_cap` bounds accounted live heap bytes. Exceeding it
  unwinds the call and releases its heap; the VM stays usable
  for the next call.

Values crossing the boundary are trees: void, int, float,
bool, string, array, map, struct, tuple, enum (including
`Option` and `Result`), set, range, and `ptr`. Constructors
such as `freya_embed_array`, `freya_embed_struct`,
`freya_embed_enum`, `freya_embed_set`, `freya_embed_range`,
and `freya_embed_ptr` allocate an owned tree, released with
`freya_embed_value_free`. An enum tree (`FREYA_EMBED_ENUM`)
names its type in `type_name` and its variant in
`string_value`, and holds the one payload value in `items`,
or `count` 0 for a variant without a payload. A set tree
(`FREYA_EMBED_SET`) holds its elements in `items`, in
insertion order. A range tree (`FREYA_EMBED_RANGE`) holds
its start in `int_value`, its end as the one int in
`items`, and its inclusive flag in `bool_value`. A `ptr`
tree (`FREYA_EMBED_PTR`) holds the address bits in
`int_value`. A tree whose kind or enum variant does not
match the declared type is the error `embed value kind
does not match the declared type`. Signatures that name
execution state or a synchronized handle instead of data -
a function, a trait object, an iterator, a future or task,
a channel, a join handle, or a callback - have no tree
form in either backend.
Arguments are borrowed for the call, so the caller frees its
own tree afterwards; results are owned by the caller. A
native callback receives borrowed arguments and transfers
ownership of its result tree to the VM. Scalar registration
covers scalar signatures; `freya_embed_register_native_typed`
takes a full signature such as
`"Function(int[], Map<string, int>) -> Point"` for tree types.
`freya_embed_eval` evaluates one expression against the
loaded program, and `freya_embed_version` reports the library
version. A VM is used from one thread at a time; distinct VMs
on distinct threads are independent.

`freya_embed_generate_cpp` generates a self-contained C++20
translation unit from source that declares `main`, with
every host function reachable from `main` in generated
form, whether it was registered here, declared in source,
or both; `freya build --target cpp` generates the same form
from source declarations alone. The generated program links
beside a host translation unit that registers each reachable
host function by its declared name with
`freya_cpp_register_host` before `main` runs; the callback
and value-tree types are the embedding types above, so one
callback serves both backends. See
[C++ code generation](../advanced/cpp-codegen.md#host-functions)
for the registration contract and its error behavior.


## Embedding API reference

Every public declaration lives in `<Freya.h>` under the
`freya_embed_` / `FREYA_EMBED_` names; nothing else is
supported API. The surface is:

| Declaration | Purpose |
| --- | --- |
| `FreyaEmbedVm` | Opaque host VM handle. |
| `FreyaEmbedConfig` | Explicit capabilities, instruction budget, memory cap, JIT switch, and output stream. |
| `FREYA_EMBED_CAP_*` | Capability bits for the config mask. |
| `FreyaEmbedStatus` | `FREYA_EMBED_OK`, `FREYA_EMBED_ERROR`, `FREYA_EMBED_EXITED`. |
| `FreyaEmbedKind` | Value kinds crossing the boundary. |
| `FreyaEmbedValue` | Owned value tree; constructors `freya_embed_void`, `freya_embed_int`, `freya_embed_float`, `freya_embed_bool`, `freya_embed_string`, `freya_embed_array`, `freya_embed_tuple`, `freya_embed_map`, `freya_embed_struct`, `freya_embed_enum`, `freya_embed_set`, `freya_embed_range`, `freya_embed_ptr`, released by `freya_embed_value_free`. |
| `FreyaEmbedNative` | Native callback signature. |
| `freya_embed_create` / `freya_embed_destroy` | VM lifecycle. |
| `freya_embed_register_native` | Register a native function with scalar kinds. |
| `freya_embed_register_native_typed` | Register a native function with a full Freya signature. |
| `freya_embed_load_source` / `freya_embed_load_file` | Load and compile a program. |
| `freya_embed_call` | Call an entry-module function by name. |
| `freya_embed_run_main` | Run `main()` when declared. |
| `freya_embed_eval` | Evaluate one expression against the loaded program. |
| `freya_embed_generate_cpp` | Generate C++20 from source, with reachable host functions in generated form. |
| `freya_embed_generate_cpp_ex` | Generate C++20 and report whether the program reaches the support primitives. |
| `freya_embed_cpp_support_bundle_filename` / `freya_embed_cpp_support_bundle_length` / `freya_embed_cpp_support_bundle_copy` | Name, length, and bytes of the bundled support archive to write beside a generated file that reaches `std/crypto` hashes, `std/tcp`, or `std/https`. |
| `freya_cpp_register_host` | Register a host callback by name in a generated program; implemented by the generated file. |
| `freya_embed_last_error` | Message for the most recent error. |
| `freya_embed_version` | Library version string. |
| `FREYA_VERSION_MAJOR` / `MINOR` / `PATCH` | Header version macros. |

Versioning follows semantic versioning: before 1.0, minor
releases may break this API and patch releases do not; from
1.0, breaking changes require a major release. The header
version macros and `freya_embed_version` must agree in major
and minor for a supported pairing.

---

Previous: [Macros](macros.md) |
Next: [Errors and testing](errors-and-testing.md)
