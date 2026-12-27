# Annotations

An annotation is compile-time metadata written before a
declaration. Annotations never run code: their arguments are
constants only (string, integer, float, boolean, or a bare name for an
enumeration-like value), positional or named. Builtin annotations are
enforced by the checker and the JIT;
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
private function answer() returns integer:
    return 42
end

@annotations[inline, must_use(reason = "use the value")]
private function other() returns integer:
    return 1
end
```

Annotations attach to functions and methods, structures, classes,
enumerations, traits, type aliases, constants, fields, enumeration variants,
and parameters. An annotation before anything else (an import,
a `use`, an `implement`, a test block) is a syntax error. A
parameter annotation precedes the parameter:
`function f(@tag mutable variable value: integer) returns void:`.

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
private function old_greet() returns string:
    return "hi"
end

private function greet() returns string:
    return "hello"
end

private function main() returns void:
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
`@inline` raises the JIT small-callee inlining budgets;
`@noinline` forbids JIT inlining of the callee. `@inline`
on a `foreign`, `native`, generator, or `asynchronous` function is
diagnosed, because the JIT cannot honor it there.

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
    priority: integer = 0
end

@Route(path = "/api")
private class Server:
    public field port: integer
    public constructor(port: integer):
        self.port = port
    end
end

private function main() returns void:
    match reflect::type_info("Server"):
        case Some(info):
            print(len(info.annotations))
            print(info.annotations[0].name)
        end
        case None:
            print("missing")
        end
    end
end
// output:
// 1
// Route
```

- `target` (or `targets`) is one target name or a list of
  them: `function`, `method`, `type` (structure, class, enumeration,
  trait, or alias), `field`, `parameter`, `variant`, and
  `constant`.
- `retention` is `source` or `runtime`. Source-retention
  annotations exist for the compiler and the language server
  only. Runtime-retention annotations also enter the
  reflection registry (below).
- `repeatable` is `true` or `false`. A non-repeatable
  annotation applied twice to one declaration is an error.
- Parameter types are `string`, `integer`, `float`, `boolean`, and
  `name` (a bare enumeration-like name). An `integer` constant is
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
private structure Point:
    public field x: integer
end

private function main() returns void:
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
registry name or its unqualified suffix. Integer arguments
become JSON
numbers, so integers above 2^53 lose precision, as everywhere
`JsonValue` carries a number.

---

Previous: [Declarations](declarations.md) | Next: [Generics](generics.md)
