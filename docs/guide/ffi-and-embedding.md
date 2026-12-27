# FFI and embedding

## Calling C from Freya

A `foreign` declaration names a C function with an explicit
Freya signature and a mandatory library clause:
`private foreign function sqrt(value: float) returns float from library "m"`.
The symbol is the function name unless an explicit
`symbol "c_name"` clause after the library clause renames it.
It has no body, and every call site must be inside an `unsafe`
expression: the unsafe trust boundary is named, never implied,
and the declared signature is trusted, never verified against
the C library.

```freya run
private unsafe foreign function labs(x: integer) returns integer from library "c" symbol "labs"
private unsafe foreign function c_strlen(s: string) returns u64 from library "c" symbol "strlen"

private function main() returns void:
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
| `integer` | `int64_t` |
| `i32`, `u32`, `u64` | the exact-width integer |
| `float` | `double` |
| `f32` | `float` |
| `boolean` | `_Bool` |
| `character` | `uint32_t` (one Unicode scalar) |
| `string` | borrowed `const char *`, NUL-terminated |
| `pointer` | `void *` |
| `void` return | `void` |

At most 12 parameters, at most 8 of them `float`/`f32`, and no
array or enumeration parameters; the checker rejects those
declarations. A structure passes by value only when it is
declared `repr(c)`, which fixes its field layout to C rules
and restricts fields to scalar, `pointer`, and nested `repr(c)`
structure types, at most 16 bytes in total:

```freya run
private repr(c) structure DivResult:
    public field quot: i32
    public field rem: i32
end

private unsafe foreign function c_div(numer: i32, denom: i32) returns DivResult from library "c" symbol "div"

private function main() returns void:
    variable d: DivResult = unsafe c_div(i32(17), i32(5))
    print(d.quot)
    print(d.rem)
end
// output:
// 3
// 2
```

An ordinary structure has no C layout guarantee and is rejected
at a foreign boundary. Declare the fields exactly as the C
structure declares them, including widths: `long` is 64-bit on
POSIX and 32-bit on Windows, so a structure mirroring `ldiv_t`
differs by platform. A variadic C function ends its parameter list
with `...`:

```freya check
import std::ffi from std as ffi

private unsafe foreign function sprintf(buf: pointer, fmt: string, ...) returns i32 from library "c" symbol "sprintf"

private function main() returns void:
    variable buf: pointer = unsafe ffi::alloc(128)
    variable written: i32 = unsafe sprintf(buf, "%d %s %.2f", i32(42), "freya", 1.5)
    print(written)
    unsafe ffi::free(buf)
end
```

On Windows the C runtime inlines `sprintf`, so declare an
exported variadic function such as `wsprintfA` from
`user32.dll` instead.

Variadic arguments are scalar C types checked at the call, with C
default promotions: `f32` promotes to `double`, and narrower integers
travel in a 64-bit slot, so the declared format or signature must still
match what the C function expects. Named arguments are not accepted at
an foreign call. A `string` argument is borrowed for the call only; a
Freya string containing a NUL byte is a runtime error rather than a
truncated C string. A `string` return is copied out of a borrowed `const
char *` the C side keeps owning - it is never freed by Freya - and a
null return is a runtime error.

### Callbacks: C calling Freya

A parameter of function type `Function(...) returns T` passes a Freya
closure as a C function pointer, so C code can call back during
the foreign call:

```freya run
import std::ffi from std as ffi

private unsafe foreign function c_qsort(base: pointer, count: u64, size: u64, compare: Function(pointer, pointer) returns integer) returns void from library "c" symbol "qsort"

private function main() returns void:
    variable p: pointer = unsafe ffi::alloc(40)
    mutable variable values: integer[] = [5, 2, 9, 1, 7]
    for i: integer in 0..5:
        unsafe ffi::write_integer(unsafe ffi::pointer_add(p, i * 8), values[i])
    end
    unsafe c_qsort(p, u64(5), u64(8), anonymous function (a: pointer, b: pointer) returns integer:
        variable x: integer = unsafe ffi::read_integer(a)
        variable y: integer = unsafe ffi::read_integer(b)
        if x < y:
            return -1
        end
        if x > y:
            return 1
        end
        return 0
    end)
    for i: integer in 0..5:
        print(unsafe ffi::read_integer(unsafe ffi::pointer_add(p, i * 8)))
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
`float`/`f32`, `string`, or `pointer`. The function pointer is
valid only for the duration of the foreign call. A runtime
error inside a callback returns the default value to C and
propagates as the foreign call's error afterwards; `exit`
inside a callback is reported the same way and does not end
the process from inside C.

For a callback C keeps beyond one call - an `atexit` handler,
a comparator stored by a library - create an explicit handle:

```freya run
import std::ffi from std as ffi

private unsafe foreign function c_qsort(base: pointer, count: u64, size: u64, compare: Function(pointer, pointer) returns integer) returns void from library "c" symbol "qsort"

private function main() returns void:
    variable cmp: Callback<Function(pointer, pointer) returns integer> = unsafe ffi::callback<Function(pointer, pointer) returns integer>(anonymous function (a: pointer, b: pointer) returns integer:
        variable x: integer = unsafe ffi::read_integer(a)
        variable y: integer = unsafe ffi::read_integer(b)
        if x < y:
            return -1
        end
        if x > y:
            return 1
        end
        return 0
    end)
    variable p: pointer = unsafe ffi::alloc(24)
    mutable variable values: integer[] = [3, 1, 2]
    for i: integer in 0..3:
        unsafe ffi::write_integer(unsafe ffi::pointer_add(p, i * 8), values[i])
    end
    unsafe c_qsort(p, u64(3), u64(8), cmp)
    for i: integer in 0..3:
        print(unsafe ffi::read_integer(unsafe ffi::pointer_add(p, i * 8)))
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
pointer. A handle fills an foreign callback parameter
directly, as above; it is not a Freya function value and
cannot be assigned to, passed as, or returned as an
`Function(...) returns T`. `release()` returns whether this call
released it, and a released or wrong-thread invocation
returns the default value to C instead of touching a dead
heap. Passing a released handle to an foreign call is a
runtime error. `unsafe cmp.pointer()` exposes the raw C
function pointer for APIs that take `pointer`, and returns a
null pointer after release. At most 32 callbacks are in
flight at once.

### Pointer operations

`ffi::alloc(bytes)` returns zeroed memory the program owns
and must release with `ffi::free`; sizes outside
1 byte to 256 MiB are runtime errors. `ffi::pointer_add`,
`ffi::read_integer` / `ffi::write_integer`,
`ffi::read_float` / `ffi::write_float`, and
`ffi::read_byte` / `ffi::write_byte` operate on `pointer`
values; every one requires `unsafe`, and a null dereference is
a runtime error, never a crash. `ffi::null()` and
`ffi::is_null(p)` need no unsafe block. A wild non-null
pointer remains the program's responsibility.

## Declaring native functions in source

A `native function` declaration names a function the embedding
program supplies, with an explicit Freya signature and no
body. It is the safe counterpart of `unsafe foreign`: values
cross as checked embedding trees, so calls need no `unsafe`,
and the signature is verified against the registration
instead of trusted.

```freya check
private native function native_add(x: integer, y: integer) returns integer

private function compute(x: integer) returns integer:
    return native_add(x, 22)
end
```

The declaration type-checks like any function, including as a value:
`variable add: Function(integer, integer) returns integer = native_add` binds
the native function itself. It may be `public` and imported like any other
declaration, so a module declares its native boundary once and importers
call it as `lib::native_add(...)`. The registration name is the declared
name and is global across modules: declaring the same native name in two
modules is an error, because both would compete for one native callback.
Declare it in one module and import it. A native function cannot be
generic and its parameters cannot be variadic, defaulted, or `mutable
variable`, because the native callback receives exactly the declared
parameters; `main` cannot be a native function.

Who supplies the implementation depends on how the program
runs:

- Under `freya run` there is no native registration, so
  calling a declared native function is a runtime error at
  the call site, never an unknown-name diagnostic:

```freya runtime-error
private native function native_add(x: integer, y: integer) returns integer

private function main() returns void:
    print(native_add(20, 22))
end
// error: native function is not registered
```

- Under the embedding API, registering a native of the same
  name satisfies the declaration when the signatures match.
  A declaration whose signature differs from the
  registration is an error when the source loads, and a
  declaration nobody registered loads and
  type-checks, then reports `native function is not
  registered` when called, exactly as under the CLI.

## Embedding Freya in a C program

The public header is `<Freya.h>`, and it is the entire
public C API, like `Python.h`: the `freya_embed` Bazel target
is the supported dependency, and the internal headers in the
source tree are not installed and may change without notice.
An embedder creates a VM,
registers native functions Freya code calls by name, loads
source, and calls functions. Source may declare the same
boundary with `native function`, as above; a registration of
the declared name and signature satisfies the declaration.
Every failure is a status value plus a message from
`freya_embed_last_error`; the embedding layer never exits the
process on a Freya error.

```c
#include <stdio.h>
#include <Freya.h>

static int native_add(void *userdata, const FreyaEmbedValue *args,
                    size_t argc, FreyaEmbedValue *result_out,
                    char *error, size_t error_capacity) {
    *result_out =
        freya_embed_integer(args[0].integer_value + args[1].integer_value);
    return 0;
}

int main(void) {
    FreyaEmbedConfig config;
    FreyaEmbedVm *vm;
    FreyaEmbedKind params[2] = {FREYA_EMBED_INTEGER, FREYA_EMBED_INTEGER};
    FreyaEmbedValue args[1] = {freya_embed_integer(20)};
    FreyaEmbedValue result;
    config.capabilities = 0; /* no file, env, FFI, threads */
    config.instruction_budget = 1000000;
    config.memory_cap = 16 * 1024 * 1024;
    config.jit_enabled = 1;
    config.output = stdout;
    vm = freya_embed_create(&config);
    freya_embed_register_native(vm, "native_add", params, 2,
                                FREYA_EMBED_INTEGER, native_add, NULL);
    freya_embed_load_source(
        vm, "example.frey",
        "function compute(x: integer) returns integer:\n"
        "\treturn native_add(x, 22)\n"
        "end\n");
    freya_embed_call(vm, "compute", args, 1, &result, NULL);
    printf("%lld\n", (long long)result.integer_value); /* 42 */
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

Values crossing the boundary are trees: void, integer, float,
boolean, string, array, map, structure, tuple, enumeration (including
`Option` and `Result`), set, range, and `pointer`. Constructors
such as `freya_embed_array`, `freya_embed_struct`,
`freya_embed_enum`, `freya_embed_set`, `freya_embed_range`,
and `freya_embed_ptr` allocate an owned tree, released with
`freya_embed_value_free`. An enumeration tree (`FREYA_EMBED_ENUM`)
names its type in `type_name` and its variant in
`string_value`, and holds the one payload value in `items`,
or `count` 0 for a variant without a payload. A set tree
(`FREYA_EMBED_SET`) holds its elements in `items`, in
insertion order. A range tree (`FREYA_EMBED_RANGE`) holds
its start in `integer_value`, its end as the one integer in
`items`, and its inclusive flag in `boolean_value`. A `pointer`
tree (`FREYA_EMBED_PTR`) holds the address bits in
`integer_value`. A tree whose kind or enumeration variant does not
match the declared type is the error `embed value kind
does not match the declared type`. Signatures that name
execution state or a synchronized handle instead of data -
a function, a trait object, an iterator, a future or task,
a channel, a join handle, or a callback - have no tree
form.
Arguments are borrowed for the call, so the caller frees its
own tree afterwards; results are owned by the caller. A
native callback receives borrowed arguments and transfers
ownership of its result tree to the VM. Scalar registration
covers scalar signatures; `freya_embed_register_native_typed`
takes a full signature such as
`"Function(integer[], Map<string, integer>) returns Point"` for tree types.
`freya_embed_eval` evaluates one expression against the
loaded program, and `freya_embed_version` reports the library
version. A VM is used from one thread at a time; distinct VMs
on distinct threads are independent.

## Embedding API reference

Every public declaration lives in `<Freya.h>` under the
`freya_embed_` / `FREYA_EMBED_` names; nothing else is
supported API. The surface is:

| Declaration | Purpose |
| --- | --- |
| `FreyaEmbedVm` | Opaque embedding VM handle. |
| `FreyaEmbedConfig` | Explicit capabilities, instruction budget, memory cap, JIT switch, and output stream. |
| `FREYA_EMBED_CAP_*` | Capability bits for the config mask. |
| `FreyaEmbedStatus` | `FREYA_EMBED_OK`, `FREYA_EMBED_ERROR`, `FREYA_EMBED_EXITED`. |
| `FreyaEmbedKind` | Value kinds crossing the boundary. |
| `FreyaEmbedValue` | Owned value tree; constructors `freya_embed_void`, `freya_embed_integer`, `freya_embed_float`, `freya_embed_boolean`, `freya_embed_string`, `freya_embed_array`, `freya_embed_tuple`, `freya_embed_map`, `freya_embed_struct`, `freya_embed_enum`, `freya_embed_set`, `freya_embed_range`, `freya_embed_ptr`, released by `freya_embed_value_free`. |
| `FreyaEmbedNative` | Native callback signature. |
| `freya_embed_create` / `freya_embed_destroy` | VM lifecycle. |
| `freya_embed_register_native` | Register a native function with scalar kinds. |
| `freya_embed_register_native_typed` | Register a native function with a full Freya signature. |
| `freya_embed_load_source` / `freya_embed_load_file` | Load and compile a program. |
| `freya_embed_call` | Call an entry-module function by name. |
| `freya_embed_run_main` | Run `main()` when declared. |
| `freya_embed_eval` | Evaluate one expression against the loaded program. |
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
