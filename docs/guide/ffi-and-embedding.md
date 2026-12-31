# FFI and embedding

## Calling C from Freya

An `UNSAFE FOREIGN` declaration names a C function with an
explicit Freya signature and a mandatory library clause:
`PRIVATE UNSAFE FOREIGN FUNCTION sqrt(IMMUTABLE VALUE value: float) RETURNS IMMUTABLE VALUE float FROM LIBRARY "m"`.
The `UNSAFE` marker is mandatory. The symbol is the function
name unless an explicit `SYMBOL "c_name"` clause after the
library clause renames it. It has no body, and every call site
must be inside an `UNSAFE` expression: the unsafe trust
boundary is named at the declaration and at the call, never
implied, and the declared signature is trusted, never verified
against the C library.

```freya run
PRIVATE UNSAFE FOREIGN FUNCTION labs(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer FROM LIBRARY "c" SYMBOL "labs"

PRIVATE UNSAFE FOREIGN FUNCTION c_strlen(IMMUTABLE VALUE s: string) RETURNS IMMUTABLE VALUE u64 FROM LIBRARY "c" SYMBOL "strlen"

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(UNSAFE labs(-42))
    print(UNSAFE c_strlen("hello"))
END FUNCTION main
```

**Results**

```text
42
5
```

The library `"c"` is the process C library, and `"m"` is the
process math library. On Windows they search the main
executable, then `ucrtbase.dll`, then the legacy `msvcrt.dll`
for stdio symbols the universal CRT does not export. Any
other name is passed to the platform loader as written
(`dlopen` / `LoadLibrary`). Loading is lazy, at the first
call; a missing library or symbol is a runtime error at
that call, not a crash.

A static binary has no dynamic symbol table for the loader
to search, so `"c"` and `"m"` first consult a finite
registry of C library symbols that resolve in every build,
static or dynamic. The registry is exactly: `abs`, `labs`,
`llabs`, `div`, `ldiv`, `atoi`, `atof`, `strtol`, `strtoll`,
`strtod`, `malloc`, `calloc`, `realloc`, `free`, `qsort`,
`bsearch`, `rand`, `srand`, `getenv`, `strlen`, `strcmp`,
`strncmp`, `strcpy`, `strncpy`, `strcat`, `strchr`,
`strrchr`, `strstr`, `memcpy`, `memmove`, `memset`,
`memcmp`, `memchr`, `sqrt`, `fabs`, `floor`, `ceil`,
`round`, `trunc`, `exp`, `log`, `log10`, `pow`, `sin`,
`cos`, `tan`, `asin`, `acos`, `atan`, `atan2`, `sinh`,
`cosh`, `tanh`, `fmod`, and `hypot`, plus `sprintf`,
`snprintf`, `printf`, `fprintf`, `puts`, and `putchar` on
non-Windows platforms (the MSVC runtime inlines the stdio
entry points; on Windows they resolve through the CRT DLLs
above). A symbol outside the registry still resolves
through the platform loader in a dynamic build; in a static
build it is a plain runtime error naming this limit. Any
other library name requires a dynamic loader. On 32-bit
platforms a scalar signature calls correctly when the
declared widths match the C function (`long` and `size_t`
are 32-bit there, so declare `i32` and `u32`), but a
structure passed or returned by value and a variadic
foreign call are a plain runtime error: the dispatch slots
are 64-bit and those shapes do not travel in them.
The declared signature is trusted, never verified against the
real function: a wrong declaration is undefined behavior, as in
C. That is what `UNSAFE` marks.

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

At most 12 parameters, at most 8 float-class slots, and no
array, map, set, dynamic, or enumeration parameters or returns, in
either bare or `SHARED` form; the checker rejects those declarations
at the declaration. A type alias is expanded before this check, so
an alias or alias chain naming a container or `SHARED DYNAMIC`
value is rejected in its expanded exact form, as is such a type
inside a callback `Function` type or a variadic tail. A structure passes by value only when it
declares its layout with the `REPRESENTATION` annotation,
and every nested structure field reachable from the
boundary declares its own layout. A missing layout, on the
outer structure or a nested one, is a compile error.

- `REPRESENTATION(C)` is the C layout: declaration order,
  natural field alignment, padding, and size rounded to the
  strictest field alignment.
- `REPRESENTATION(PACKED)` places fields sequentially with
  alignment 1 and no padding, matching a packed C structure.
- `REPRESENTATION(TRANSPARENT)` requires exactly one field
  and crosses exactly as that field, representation and ABI
  alike.

Fields are scalar, `pointer`, or nested represented
structures. String, container, class, dynamic, reference,
function, and callback fields are rejected at the boundary,
a generic structure is validated at its concrete
instantiation, and a represented structure is at most 64
bytes:

```freya run
ANNOTATIONS
	REPRESENTATION(C)
END
PRIVATE STRUCTURE DivResult:
    PUBLIC MUTABLE VALUE FIELD quot: i32
    PUBLIC MUTABLE VALUE FIELD rem: i32
END STRUCTURE DivResult

PRIVATE UNSAFE FOREIGN FUNCTION c_div(IMMUTABLE VALUE numer: i32, IMMUTABLE VALUE denom: i32) RETURNS IMMUTABLE VALUE DivResult FROM LIBRARY "c" SYMBOL "div"

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE d: DivResult = UNSAFE c_div(17 AS i32, 5 AS i32)
    print(d.quot)
    print(d.rem)
END FUNCTION main
```

**Results**

```text
3
2
```

An ordinary structure has no layout guarantee and is rejected
at a foreign boundary. Declare the fields exactly as the C
structure declares them, including widths and packing:
`long` is 64-bit on POSIX and 32-bit on Windows, so a
structure mirroring `ldiv_t` differs by platform, and a
packed C structure needs `REPRESENTATION(PACKED)`, not `C`. A variadic C function ends its parameter list
with `...`:

```freya check
FROM std IMPORT ffi

PRIVATE UNSAFE FOREIGN FUNCTION sprintf(IMMUTABLE VALUE buf: pointer, IMMUTABLE VALUE fmt: string, ...) RETURNS IMMUTABLE VALUE i32 FROM LIBRARY "c" SYMBOL "sprintf"

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE buf: pointer = UNSAFE ffi::alloc(128)
    IMMUTABLE VALUE VARIABLE written: i32 = UNSAFE sprintf(buf, "%d %s %.2f", 42 AS i32, "freya", 1.5)
    print(written)
    UNSAFE ffi::free(buf)
END FUNCTION main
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

A parameter of function type `Function(IMMUTABLE VALUE ...) RETURNS IMMUTABLE VALUE T` passes a Freya
closure as a C function pointer, so C code can call back during
the foreign call:

```freya run
FROM std IMPORT ffi

PRIVATE UNSAFE FOREIGN FUNCTION c_qsort(IMMUTABLE VALUE base: pointer, IMMUTABLE VALUE count: u64, IMMUTABLE VALUE size: u64, IMMUTABLE VALUE compare: Function(IMMUTABLE VALUE pointer, IMMUTABLE VALUE pointer) RETURNS IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE void FROM LIBRARY "c" SYMBOL "qsort"

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE p: pointer = UNSAFE ffi::alloc(40)
    MUTABLE VALUE VARIABLE values: ARRAY OF integer = ARRAY 5, 2, 9, 1, 7 END
    FOR IMMUTABLE VALUE i: integer IN 0..5:
        UNSAFE ffi::write_integer(UNSAFE ffi::pointer_add(p, i * 8), values AT i)
      END

    UNSAFE c_qsort(p, 5 AS u64, 8 AS u64, ANONYMOUS FUNCTION (IMMUTABLE VALUE a: pointer, IMMUTABLE VALUE b: pointer) RETURNS IMMUTABLE VALUE integer:
        IMMUTABLE VALUE VARIABLE x: integer = UNSAFE ffi::read_integer(a)
        IMMUTABLE VALUE VARIABLE y: integer = UNSAFE ffi::read_integer(b)
        IF x LESS THAN y:
            RETURN -1
          END

        IF x GREATER THAN y:
            RETURN 1
          END

        RETURN 0
      END)

    FOR IMMUTABLE VALUE i: integer IN 0..5:
        print(UNSAFE ffi::read_integer(UNSAFE ffi::pointer_add(p, i * 8)))
      END

    UNSAFE ffi::free(p)
END FUNCTION main
```

**Results**

```text
1
2
5
7
9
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
FROM std IMPORT ffi

PRIVATE UNSAFE FOREIGN FUNCTION c_qsort(IMMUTABLE VALUE base: pointer, IMMUTABLE VALUE count: u64, IMMUTABLE VALUE size: u64, IMMUTABLE VALUE compare: Function(IMMUTABLE VALUE pointer, IMMUTABLE VALUE pointer) RETURNS IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE void FROM LIBRARY "c" SYMBOL "qsort"

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    IMMUTABLE VALUE VARIABLE cmp: Callback OF Function(IMMUTABLE VALUE pointer, IMMUTABLE VALUE pointer) RETURNS IMMUTABLE VALUE integer = UNSAFE ffi::callback OF Function(IMMUTABLE VALUE pointer, IMMUTABLE VALUE pointer) RETURNS IMMUTABLE VALUE integer(ANONYMOUS FUNCTION (IMMUTABLE VALUE a: pointer, IMMUTABLE VALUE b: pointer) RETURNS IMMUTABLE VALUE integer:
        IMMUTABLE VALUE VARIABLE x: integer = UNSAFE ffi::read_integer(a)
        IMMUTABLE VALUE VARIABLE y: integer = UNSAFE ffi::read_integer(b)
        IF x LESS THAN y:
            RETURN -1
          END

        IF x GREATER THAN y:
            RETURN 1
          END

        RETURN 0
      END)

    IMMUTABLE VALUE VARIABLE p: pointer = UNSAFE ffi::alloc(24)
    MUTABLE VALUE VARIABLE values: ARRAY OF integer = ARRAY 3, 1, 2 END
    FOR IMMUTABLE VALUE i: integer IN 0..3:
        UNSAFE ffi::write_integer(UNSAFE ffi::pointer_add(p, i * 8), values AT i)
      END

    UNSAFE c_qsort(p, 3 AS u64, 8 AS u64, cmp)
    FOR IMMUTABLE VALUE i: integer IN 0..3:
        print(UNSAFE ffi::read_integer(UNSAFE ffi::pointer_add(p, i * 8)))
      END

    print(cmp.release())
    print(cmp.is_released())
    UNSAFE ffi::free(p)
END FUNCTION main
```

**Results**

```text
1
2
3
true
true
```

The handle owns the closure until `release()`; dropping the
handle does not release it, because C may still hold the
pointer. A handle fills an foreign callback parameter
directly, as above; it is not a Freya function value and
cannot be assigned to, passed as, or returned as an
`Function(IMMUTABLE VALUE ...) RETURNS IMMUTABLE VALUE T`. `release()` returns whether this call
released it, and a released or wrong-thread invocation
returns the default value to C instead of touching a dead
heap. Passing a released handle to an foreign call is a
runtime error. `UNSAFE cmp.pointer()` exposes the raw C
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
values; every one requires `UNSAFE`, and a null dereference is
a runtime error, never a crash. `ffi::null()` and
`ffi::is_null(p)` need no unsafe block. A wild non-null
pointer remains the program's responsibility.

## Declaring native functions in source

A `NATIVE FUNCTION` declaration names a function the embedding
program supplies, with an explicit Freya signature and no
body. It is the safe counterpart of `UNSAFE FOREIGN`: values
cross as checked embedding trees, so calls need no `UNSAFE`,
and the signature is verified against the registration
instead of trusted.

```freya check
PRIVATE NATIVE FUNCTION native_add(IMMUTABLE VALUE x: integer, IMMUTABLE VALUE y: integer) RETURNS IMMUTABLE VALUE integer

PRIVATE FUNCTION compute(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer:
    RETURN native_add(x, 22)
END FUNCTION compute
```

The declaration type-checks like any function, including as a value:
`IMMUTABLE VALUE VARIABLE add: Function(IMMUTABLE VALUE integer, IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = native_add` binds
the native function itself. It may be `PUBLIC` and imported like any other
declaration, so a module declares its native boundary once and importers
call it as `lib::native_add(...)`. The registration name is the declared
name and is global across modules: declaring the same native name in two
modules is an error, because both would compete for one native callback.
Declare it in one module and import it. A native function cannot be
generic and its parameters cannot be variadic, defaulted, or `MUTABLE VALUE VARIABLE`, because the native callback receives exactly the declared
parameters; `main` cannot be a native function.

Who supplies the implementation depends on how the program
runs:

- Under `freya run` there is no native registration, so
  calling a declared native function is a runtime error at
  the call site, never an unknown-name diagnostic:

```freya runtime-error
PRIVATE NATIVE FUNCTION native_add(IMMUTABLE VALUE x: integer, IMMUTABLE VALUE y: integer) RETURNS IMMUTABLE VALUE integer

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(native_add(20, 22))
END FUNCTION main
```

**Error**

```text
native function 'native_add' is not registered
```

- Under the embedding API, registering a native of the same
  name satisfies the declaration when the signatures match.
  A declaration whose signature differs from the
  registration is an error when the source loads, and a
  declaration nobody registered loads and
  type-checks, then reports `native function 'name' is not
  registered` when called, exactly as under the CLI.

## Embedding Freya in a C program

The public header is `<Freya.h>`, and it is the entire
public C API, like `Python.h`: the `freya_embed` Bazel target
is the supported dependency, and the internal headers in the
source tree are not installed and may change without notice.
An embedder creates a VM,
registers native functions Freya code calls by name, loads
source, and calls functions. Source may declare the same
boundary with `NATIVE FUNCTION`, as above; a registration of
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
    /* Deny by default: no file, env, FFI, or thread
       capability. Add capability bits explicitly to grant. */
    config = freya_embed_config_default();
    config.instruction_budget = 1000000;
    config.memory_cap = 16 * 1024 * 1024;
    config.output = stdout;
    vm = freya_embed_create(&config);
    freya_embed_register_native(vm, "native_add", params, 2,
                                FREYA_EMBED_INTEGER, native_add, NULL);
    freya_embed_load_source(
        vm, "example.frey",
        "PRIVATE NATIVE FUNCTION native_add(IMMUTABLE VALUE x: integer, IMMUTABLE VALUE y: integer) RETURNS IMMUTABLE VALUE integer\n"
        "PRIVATE FUNCTION compute(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN native_add(x, 22)\n"
        "END FUNCTION compute\n");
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
  `FREYA_EMBED_CAP_FFI`, `FREYA_EMBED_CAP_THREAD`,
  `FREYA_EMBED_CAP_STDIN`, and `FREYA_EMBED_CAP_NET`; 0
  grants nothing, and bits outside
  `FREYA_EMBED_CAP_ALL` grant nothing. An omitted
  capability makes the corresponding std operation a
  runtime error at its call site. Embedding is
  deny-by-default: a NULL config is exactly
  `freya_embed_config_default()` (no capabilities, no
  instruction budget, no memory cap, JIT enabled, output
  to stdout) and grants nothing. The only grant-everything
  configuration is the explicitly named
  `freya_embed_config_unrestricted()` - every capability,
  no budget, no memory cap, JIT enabled, output to
  stdout, like the CLI - so the grant is visible at the
  call site by name.
- `instruction_budget` counts bytecode instructions and
  disables the JIT for the run, so native loops cannot bypass
  the count. Exceeding it is an ordinary runtime error.
- `memory_cap` bounds accounted live heap bytes and disables
  the JIT for the run, so cap recovery unwinds on the
  bytecode VM. Exceeding it unwinds the call and releases
  its heap; the VM stays usable for the next call.

Values crossing the boundary are trees: void, integer, float,
boolean, string, array, map, structure, tuple, enumeration (including
`Maybe` and `Result`), set, range, and `pointer`. Constructors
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
`"Function(IMMUTABLE VALUE ARRAY OF integer, IMMUTABLE VALUE Map OF string TO integer) RETURNS IMMUTABLE VALUE Point"` for tree types.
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
| `freya_embed_config_default` | The deny-by-default configuration: no capabilities, no limits, JIT enabled, output to stdout. A NULL config means exactly this. |
| `freya_embed_config_unrestricted` | The explicit grant-everything configuration: `FREYA_EMBED_CAP_ALL`, no limits, JIT enabled, output to stdout. |
| `freya_embed_create` / `freya_embed_destroy` | VM lifecycle. A NULL config grants no capability. |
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

Previous: [Threads and channels](threads-and-channels.md) |
Next: [Errors and testing](errors-and-testing.md)
