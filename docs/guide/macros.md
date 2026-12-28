# Macros

Freya has three macro forms, and every invocation is written
`name!(...)` (or through a bound module name across modules,
`alias::name!(...)` or `crate::module::name!(...)`), so an
expansion is always visible at the call site. A macro expands
in expression, statement, item, type, and pattern position.

- `macro_rules!` declares matcher/transcriber rules over token
  trees, after Rust.
- `TEMPLATE` declares a typed macro: parameters are fragments
  spliced by name or typed values evaluated once, after Nim
  templates.
- `MACRO` declares an AST macro: ordinary Freya code running
  at compile time over `Ast` nodes, with `quote` and unquote,
  after Nim macros.

`macro_rules!` remains fully supported alongside the other
forms; the three are complementary, not successive versions
of one mechanism.

## Declarative macros

A matcher is a token sequence. Literal tokens match
themselves. `$name:kind` captures a fragment: `expr` (an
expression), `ident` (one identifier), `ty` (a type),
`literal` (one literal token), `tt` (one token tree), `stmt`
(one statement), or `pat` (one pattern). Fragments are
validated by parsing them as that kind, so a matcher never
captures half an expression. `$$` matches and emits a literal
`$`.

Repetition is `$( pattern )sep?quantifier`, where the
separator is one optional token and the quantifier is `*`
(zero or more), `+` (one or more), or `?` (zero or one).
Repetitions nest, and the transcriber repeats a group once
per captured iteration:

```freya run
PRIVATE MACRO_RULES! grid:
    ($(ARRAY $($e:EXPR),* END),*) THEN { ARRAY $(ARRAY $($e),* END),* END }
END MACRO_RULES grid

PRIVATE FUNCTION main() RETURNS void:
    VARIABLE rows: ARRAY OF (ARRAY OF integer) = grid!(ARRAY 1, 2 END, ARRAY 3, 4, 5 END)
    print(rows AT 0 AT 1 + rows AT 1 AT 2)
END FUNCTION main
```

**Results**

```text
7
```

Rules are tried in order; the first whose matcher matches the
whole invocation wins. When none matches, the error is
`no rule of macro 'name' matches this invocation` at the
invocation span. An unknown name is `unknown macro 'name'`.
Expansion is bounded: nesting deeper than 64 (a recursive
macro with no base case) is an error naming the macro, as are
an unknown `$name` in a transcriber and an expansion that
does not parse in the invocation position.

## Templates

A template parameter is either a fragment kind (`expr`,
`ident`, `ty`, `stmt`, `literal`, `tt`, `pat`), spliced at
each use of its name in the body, or a real type, in which
case the argument is evaluated once and type-checked against
that type. A trailing parameter may be variadic with `...`:
a variadic fragment splices as an array literal, and a
variadic typed parameter binds as an array of its type.

```freya run
PRIVATE TEMPLATE twice(x: integer) RETURNS integer:
    RETURN x + x
END

PRIVATE TEMPLATE sum_all(values: integer...) RETURNS integer:
    MUTABLE VARIABLE total: integer = 0
    FOR v: integer IN values:
        BIND total + v TO total
    END
    RETURN total
END

PRIVATE FUNCTION main() RETURNS void:
    print(twice!(21))
    print(sum_all!(1, 2, 3, 4))
END FUNCTION main
```

**Results**

```text
42
10
```

A template with a return type expands to a value; `RETURN` in its body
yields that value. A template without one expands to statements in
statement position, or to declarations in item position when its
parameters are fragments. A statement template preserves the caller's
`RETURN`, `BREAK`, and `CONTINUE`. The body must not rebind a parameter
name with `VARIABLE`, `MUTABLE VARIABLE`, or `FOR`; substitution is by
name, so a shadowing binding would be ambiguous, and the error says so.

```freya run
PRIVATE TEMPLATE make_getter(name: IDENT, value: EXPR):
    PRIVATE FUNCTION name() RETURNS integer:
        RETURN value
    END FUNCTION name
END

make_getter!(answer, 42)

PRIVATE FUNCTION main() RETURNS void:
    print(answer())
END FUNCTION main
```

**Results**

```text
42
```

## AST macros

An AST macro parameter has kind `ast` (or `ast...` for an
array of nodes) and receives the invocation argument as an
`Ast` node; the body returns an `Ast`, which is converted
back to tokens and parsed in the invocation position. The
body is ordinary Freya code - loops, branches, and helper
functions all work - running at compile time in a sandbox:
no file, environment, FFI, thread, stdin, or exit access, an
instruction budget, and a memory cap. A body that exceeds a
limit is a diagnostic at the invocation, never a hung build.

`Ast` is a structure with fields `kind: string`, `text: string`,
`children: ARRAY OF Ast`, `line: integer`, `col: integer`, and
`origin: integer`. An argument that parses as a supported
expression arrives structured - kinds include `integer`, `float`,
`string`, `boolean`, `ident`, `binary`, `unary`, `call`,
`method`, `field`, `index`, `array`, `tuple`, `range`,
`conditional`, `STRUCTURE`, `try`, `AWAIT`, and `UNSAFE` - and any
other argument arrives as a `tokens` node whose children are
`token` nodes, preserved exactly. A `STRUCTURE` node is a
`NEW Type(...)` construction: its text is the type name,
module-qualified with a dot when written qualified and
carrying explicit type arguments after OF, and its
children are `field_init` nodes for named arguments and
plain expression nodes for positional ones. The constructors
`ast_ident`, `ast_integer`, `ast_string`, `ast_boolean`,
`ast_binary`, `ast_unary`, `ast_call`, `ast_field`,
`ast_index`, `ast_array`, `ast_block`, `ast_items`,
`ast_tokens`, `ast_token`, `ast_join`, and `ast_node` build
nodes directly.

`quote(expr)` builds an `Ast` from source. Inside a quote,
`$(expr)` and `$name` unquote: they splice an `Ast` value.
`quote_block:` ... `END` builds a statement sequence,
`quote_item:` ... `END` a declaration sequence, and
`quote_type(...)` and `quote_pattern(...)` build a type and
a pattern. An unquote outside a quote form is an error.

```freya run
PRIVATE COMPTIME FUNCTION double_node(node: Ast) RETURNS Ast:
    RETURN quote($(node) + $(node))
END FUNCTION double_node

PRIVATE MACRO doubled(node: AST) RETURNS AST:
    RETURN double_node(node)
END

PRIVATE MACRO make_fn(name: AST, value: AST) RETURNS AST:
    RETURN quote_item:
        PRIVATE FUNCTION $(name)() RETURNS integer:
            RETURN $(value)
        END FUNCTION $(name)
    END
END

make_fn!(answer, 42)

PRIVATE FUNCTION main() RETURNS void:
    print(doubled!(21))
    print(answer())
END FUNCTION main
```

**Results**

```text
42
42
```

A `COMPTIME FUNCTION` is a helper callable only from AST
macro bodies and other comptime functions, never at runtime;
calling one from ordinary code is an unknown-function error.
Comptime helpers belong to the module that defines them, and
a cross-module AST macro carries its defining module's
helpers with it.

Two native functions are available in every macro body.
`ast_gensym(prefix)` returns a fresh identifier name that no
source code can spell, for names that must not collide with
anything. `ast_error(message)` fails expansion with that
message as a diagnostic at the invocation span. Errors in
the body itself - a type error, a runtime failure, a
malformed returned node - are likewise reported at the
invocation, naming the macro.

## Item, type, and pattern position

All three forms expand beyond expression and statement
position. An item invocation stands at top level and expands
to zero or more declarations; a type invocation appears
where a type is written, including before an array suffix;
a pattern invocation appears where a match pattern is
written. A macro generated by an item macro is usable later
in the same module under its written name.

```freya run
PRIVATE MACRO_RULES! integer_type:
    () THEN { integer }
END MACRO_RULES integer_type

PRIVATE MACRO_RULES! some_pat:
    ($n:IDENT) THEN { Some($n) }
END MACRO_RULES some_pat

PRIVATE FUNCTION main() RETURNS void:
    VARIABLE x: integer_type!() = 7
    print(x)
    MATCH Some(9):
        CASE some_pat!(v):
            print(v)
        END
        CASE None:
            print(0)
        END
    END
END FUNCTION main
```

**Results**

```text
7
9
```

## Hygiene

Identifiers a macro introduces are hygienic: a `VARIABLE`, `MUTABLE
VARIABLE`, `FOR` variable, anonymous function parameter, or pattern
binding written in a transcriber, template body, or quote is renamed per
expansion, so it cannot capture or be captured by call-site names.
Captured fragments and unquoted nodes keep their call-site meaning. An
anonymous function written in a transcriber declares its captures as
usual; when a spliced fragment may name call-site bindings, write `AUTO
CAPTURE` so the expansion captures what the fragment uses. A value
template's body already runs under `AUTO CAPTURE`, so its fragments
keep their meaning. Item names are not hygienic - a generated function
keeps its written name, which is what makes item macros useful - so use
`ast_gensym` when a generated name must be private.

```freya run
PRIVATE TEMPLATE with_temp(e: EXPR) RETURNS integer:
    VARIABLE temp: integer = e
    RETURN temp * 2
END

PRIVATE FUNCTION main() RETURNS void:
    VARIABLE temp: integer = 100
    print(with_temp!(temp + 1))
    print(temp)
END FUNCTION main
```

**Results**

```text
202
100
```

Free identifiers in a macro body - names the body uses but
does not bind - resolve at the call site, in the caller's
module. This is a deliberate difference from Rust, where they
resolve at the definition site; write macros whose helpers
are passed in or fully qualified when that matters. AST
macro bodies are the exception: they run in their defining
module's comptime scope, so their helpers resolve there.

## Macros across modules

`PUBLIC MACRO_RULES!`, `PUBLIC TEMPLATE`, and `PUBLIC MACRO` export a
macro. It is invoked through the bound module name,
`alias::name!(...)` or `crate::module::name!(...)`, or bound into
scope with `USES name FROM crate::module` or
`PRIVATE USE alias::name`. A private macro invoked from
another module is an error.
Expansion happens per module before name resolution, so an
expansion is checked and compiled exactly like source
written at the call site.

---

Previous: [Threads and channels](threads-and-channels.md) |
Next: [FFI and embedding](ffi-and-embedding.md)
