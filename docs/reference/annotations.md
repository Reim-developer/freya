# Annotations

An annotation is compile-time metadata written before a
declaration. Annotations never run code: their arguments are
constants only (string, integer, float, boolean, or a bare name for an
enumeration-like value), positional or named. Builtin annotations are
enforced by the checker and the JIT;
custom annotations are declared explicitly with their targets,
retention, and repeatability.

## Syntax

Annotations are written in an `ANNOTATIONS` block immediately
before the declaration, one entry per line, every entry after
the first led by `AND`, and the argument parentheses always
written, empty when the annotation takes no arguments.

```freya check
ANNOTATIONS
	must_use()
	AND inline()
END
PRIVATE FUNCTION answer() RETURNS IMMUTABLE VALUE integer:
    RETURN 42
END FUNCTION answer

ANNOTATIONS
	inline()
	AND must_use(reason = "use the value")
END
PRIVATE FUNCTION other() RETURNS IMMUTABLE VALUE integer:
    RETURN 1
END FUNCTION other
```

Annotations attach to functions and methods, structures, classes,
enumerations, traits, type aliases, constants, fields, enumeration variants,
and parameters. An annotation before anything else (an import,
a `USE`, an `IMPLEMENT`, a test block) is a syntax error. A
parameter annotation precedes the parameter:
a block before the parameter inside the parameter list:
`FUNCTION f(ANNOTATIONS tag() END MUTABLE VALUE value: integer) RETURNS IMMUTABLE VALUE void:`
written across lines like any other block.

## Builtin annotations

### `deprecated::warning(since, reason, replacement)`

Marks a function, method, type, field, variant, or constant as
deprecated. Every use site warns with the stable code `W2002`;
the program still builds and runs. All three arguments are
optional strings, named or positional in that order. Plain
`deprecated(...)` is the same annotation; any other level,
such as `deprecated::error()`, is diagnosed. A deprecated
function calling itself does not warn.

```freya run
ANNOTATIONS
	deprecated::warning(since = "0.2.0", reason = "use greet", replacement = "greet")
END
PRIVATE FUNCTION old_greet() RETURNS IMMUTABLE VALUE string:
    RETURN "hi"
END FUNCTION old_greet

PRIVATE FUNCTION greet() RETURNS IMMUTABLE VALUE string:
    RETURN "hello"
END FUNCTION greet

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(greet())
END FUNCTION main
```

**Results**

```text
hello
```

### `must_use()` and `must_use(reason)`

Marks a function or method whose result must not be discarded.
Discarding a call result in an expression statement warns with
the stable code `W2003`; the program still builds and runs.
`must_use()` on a `void` function is an error, because there is
no result to use. The standard library marks its
error-bearing `Result` APIs, such as `fs::write` and
`json::parse`, with `must_use()`.

### `inline()` and `noinline()`

Hints for a function or method, with no arguments. They are
hints, not guarantees, and applying both is an error.
`inline()` raises the JIT small-callee inlining budgets;
`noinline()` forbids JIT inlining of the callee. `inline()`
on a `FOREIGN`, `NATIVE`, `GENERATOR`, or `ASYNCHRONOUS` function is
diagnosed, because the JIT cannot honor it there.

### `REPRESENTATION(C)`, `REPRESENTATION(PACKED)`, and `REPRESENTATION(TRANSPARENT)`

Declares the memory layout of a structure. The layout values
are exactly `C`, `PACKED`, and `TRANSPARENT`, written
positionally. `REPRESENTATION` applies only to a structure,
never to a class, function, enumeration, trait, alias, field,
parameter, variant, or constant, and a structure declares it
at most once: a duplicate, a conflicting second layout, and
an unknown layout value are errors.

- `C` is the C layout: fields in declaration order, each
  field aligned to its natural alignment, padding between
  fields, and the size rounded to the strictest field
  alignment. A `boolean`, `integer`, `boolean` structure is
  24 bytes, with the `integer` at offset 8.
- `PACKED` places fields sequentially with alignment 1 and
  no padding. The same three fields are 10 bytes, with the
  `integer` at offset 1. Field access in Freya is unchanged;
  only the bytes at a foreign boundary are packed.
- `TRANSPARENT` requires exactly one field and shares that
  field's representation and ABI: a transparent wrapper
  around a `float` crosses a foreign boundary exactly as a
  `float`. Zero or multiple fields are an error.

Every structure crossing a `FOREIGN` boundary must declare a
layout, including a nested structure field reachable from
the boundary and a generic structure at its concrete
instantiation. A missing layout is a compile error. Fields
crossing the boundary are scalar, `pointer`, or nested
represented structures; string, container, class, dynamic,
reference, function, and callback fields have no foreign
layout and are rejected. A represented structure is at most
64 bytes at the boundary. An ordinary structure without the
annotation keeps its internal semantics and needs no layout
until it crosses.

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

### Reserved names

`pure()`, `thread_safe()`, `stable()`, and `experimental()` are
reserved and diagnosed with `E2001`, never silently accepted:
`pure` cannot be enforced without effect checking,
`thread_safe` is meaningless under the isolated-heap,
deep-copy sharing model, and `stable` and `experimental`
duplicate semantic versioning plus `deprecated()`. They may be
implemented later, when they can be enforced.

## Custom annotations

A custom annotation is declared like a class, with three
required, explicit options and typed constant parameters.
Parameters without a default are required at every use site.

```freya run
FROM std IMPORT reflect

PUBLIC ANNOTATION Route(target = ARRAY TYPE, METHOD END, retention = runtime, repeatable = TRUE):
    IMMUTABLE VALUE path: string
    IMMUTABLE VALUE priority: integer = 0
END ANNOTATION Route

ANNOTATIONS
	Route(path = "/api")
END
PRIVATE CLASS Server:
    PUBLIC MUTABLE VALUE FIELD port: integer

    PUBLIC CONSTRUCTOR(IMMUTABLE VALUE port: integer):
        BIND port TO SELF.port
      END CONSTRUCTOR
END CLASS Server

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    MATCH reflect::type_info("Server"):
        CASE Some(IMMUTABLE VALUE info):
            print(len(info.annotations))
            print(info.annotations AT 0.name)
          END

        CASE None:
            print("missing")
          END
      END
END FUNCTION main
```

**Results**

```text
1
Route
```

- `target` (or `targets`) is one target name or a list of
  them: `FUNCTION`, `METHOD`, `TYPE` (structure, class, enumeration,
  trait, or alias), `FIELD`, `PARAMETER`, `VARIANT`, and
  `CONSTANT`.
- `retention` is `source` or `runtime`. Source-retention
  annotations exist for the compiler and the language server
  only. Runtime-retention annotations also enter the
  reflection registry (below).
- `repeatable` is `TRUE` or `FALSE`. A non-repeatable
  annotation applied twice to one declaration is an error.
- Parameter types are `string`, `integer`, `float`, `boolean`, and
  `name` (a bare enumeration-like name). An `integer` constant is
  accepted for a `float` parameter.

A `PUBLIC` annotation may be used from another module as
`alias::Name(...)`, or bound into scope with
`FROM crate::module IMPORT Name`. A private annotation used from
another module is an error.
Redeclaring a builtin or reserved name as a custom annotation
is an error.

## Diagnostics

Unknown, misapplied, and malformed annotations are errors with
the stable code `E2001`: an unknown name (with a did-you-mean
suggestion when a close name exists), an annotation applied to
a target it does not declare, an unknown, duplicate,
wrong-kind, or missing required argument, a non-constant
argument, and a missing `target`, `retention`, or `repeatable`
option in a declaration.

```freya compile-error
ANNOTATIONS
	must_use()
END
PRIVATE STRUCTURE Point:
    PUBLIC MUTABLE VALUE FIELD x: integer
END STRUCTURE Point

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(1)
END FUNCTION main
```

**Error**

```text
annotation 'must_use' cannot be applied to a type
```

## Reflection

Runtime-retention custom annotations appear in
[std/reflect](../stdlib/reflect.md) metadata: `TypeInfo`,
`MethodInfo`, `FieldInfo`, and `VariantInfo` each carry
`annotations: ARRAY OF AnnotationInfo`, where `AnnotationInfo` has a
`name` and an `arguments` map from argument name to
`JsonValue`. Declared defaults are materialized for omitted
arguments. Source-retention and builtin annotations never
appear. `reflect::annotations(info, name)` returns the
annotations on a type with that name, matching the exact
registry name or its unqualified suffix. Integer arguments
become JSON
numbers, so integers above 2^53 lose precision, as everywhere
`JsonValue` carries a number.

---

Previous: [Declarations](declarations.md) | Next: [Generics](generics.md)
