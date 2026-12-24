# Annotations

An annotation is compile-time metadata written before a
declaration. Annotations never run code: their arguments are
constants only (string, int, float, bool, or a bare name for an
enum-like value), positional or named. Builtin annotations are
enforced by the checker, the JIT, and the C++ code generator;
custom annotations are declared explicitly with their targets,
retention, and repeatability.

## Syntax

One annotation is `@name` or `@name(arguments)`. Several
annotations may be written one per line, on the declaration
line, or grouped in one block. Annotations may precede or
follow `public` or `private`.

```freya check
@must_use
@inline
private function answer() -> int:
    return 42
end

@annotations[inline, must_use(reason = "use the value")]
private function other() -> int:
    return 1
end
```

Annotations attach to functions and methods, structs, classes,
enums, traits, type aliases, constants, fields, enum variants,
and parameters. An annotation before anything else (an import,
a `use`, an `impl`, a test block) is a syntax error. A
parameter annotation precedes the parameter:
`function f(@tag mutable var value: int) -> void:`.

## Builtin annotations

### `@deprecated::warning(since, reason, replacement)`

Marks a function, method, type, field, variant, or constant as
deprecated. Every use site warns with the stable code `W2002`;
the program still builds and runs. All three arguments are
optional strings, named or positional in that order. Plain
`@deprecated(...)` is the same annotation; any other level,
such as `@deprecated::error`, is diagnosed. A deprecated
function calling itself does not warn.

```freya run
@deprecated::warning(since = "0.2.0", reason = "use greet", replacement = "greet")
private function old_greet() -> string:
    return "hi"
end

private function greet() -> string:
    return "hello"
end

private function main() -> void:
    print(greet())
end
// output:
// hello
```

### `@must_use` and `@must_use(reason)`

Marks a function or method whose result must not be discarded.
Discarding a call result in an expression statement warns with
the stable code `W2003`; the program still builds and runs.
`@must_use` on a `void` function is an error, because there is
no result to use. The standard library marks its
error-bearing `Result` APIs, such as `fs::write` and
`json::parse`, with `@must_use`.

### `@inline` and `@noinline`

Hints for a function or method, with no arguments. They are
hints, not guarantees, and applying both is an error.
`@inline` raises the JIT small-callee inlining budgets and
emits the C++ `inline` specifier in generated code;
`@noinline` forbids JIT inlining of the callee and emits the
platform noinline attribute in generated C++. `@inline` on an
`extern`, `host`, generator, or `async` function is diagnosed,
because no backend can honor it there.

### Reserved names

`@pure`, `@thread_safe`, `@stable`, and `@experimental` are
reserved and diagnosed with `E2001`, never silently accepted:
`pure` cannot be enforced without effect checking,
`thread_safe` is meaningless under the isolated-heap,
deep-copy sharing model, and `stable` and `experimental`
duplicate semantic versioning plus `@deprecated`. They may be
implemented later, when they can be enforced.

## Custom annotations

A custom annotation is declared like a class, with three
required, explicit options and typed constant parameters.
Parameters without a default are required at every use site.

```freya run
import std::reflect from std as reflect

public annotation Route(target = [type, method], retention = runtime, repeatable = true):
    path: string
    priority: int = 0
end

@Route(path = "/api")
private class Server:
    public port: int
    public constructor(port: int):
        self.port = port
    end
end

private function main() -> void:
    match reflect::type_info("Server"):
        Some(info):
            print(len(info.annotations))
            print(info.annotations[0].name)
        end
        None:
            print("missing")
        end
    end
end
// output:
// 1
// Route
```

- `target` (or `targets`) is one target name or a list of
  them: `function`, `method`, `type` (struct, class, enum,
  trait, or alias), `field`, `parameter`, `variant`, and
  `constant`.
- `retention` is `source` or `runtime`. Source-retention
  annotations exist for the compiler and the language server
  only. Runtime-retention annotations also enter the
  reflection registry (below).
- `repeatable` is `true` or `false`. A non-repeatable
  annotation applied twice to one declaration is an error.
- Parameter types are `string`, `int`, `float`, `bool`, and
  `name` (a bare enum-like name). An `int` constant is
  accepted for a `float` parameter.

A `public` annotation may be used from another module as
`@alias::Name(...)` or `@crate::module::Name(...)`, or bound into
scope with `uses Name from crate::module` or
`private use alias::Name`. A private annotation used from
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
@must_use
private struct Point:
    public x: int
end

private function main() -> void:
    print(1)
end
// error: annotation '@must_use' cannot be applied to a type
```

## Reflection

Runtime-retention custom annotations appear in
[std/reflect](../stdlib/reflect.md) metadata: `TypeInfo`,
`MethodInfo`, `FieldInfo`, and `VariantInfo` each carry
`annotations: AnnotationInfo[]`, where `AnnotationInfo` has a
`name` and an `arguments` map from argument name to
`JsonValue`. Declared defaults are materialized for omitted
arguments. Source-retention and builtin annotations never
appear. `reflect::annotations(info, name)` returns the
annotations on a type with that name, matching the exact
registry name or its unqualified suffix. The VM and generated
C++ produce identical metadata. Integer arguments become JSON
numbers, so integers above 2^53 lose precision, as everywhere
`JsonValue` carries a number.

---

Previous: [Declarations](declarations.md) | Next: [Generics](generics.md)
