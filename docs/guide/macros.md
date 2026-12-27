# Macros

Freya has three macro forms, and every invocation is written
`name!(...)` (or through a bound module name across modules,
`alias::name!(...)` or `crate::module::name!(...)`), so an
expansion is always visible at the call site. A macro expands
in expression, statement, item, type, and pattern position.

- `macro_rules!` declares matcher/transcriber rules over token
  trees, after Rust.
- `template` declares a typed macro: parameters are fragments
  spliced by name or typed values evaluated once, after Nim
  templates.
- `macro` declares an AST macro: ordinary Freya code running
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
private macro_rules! grid:
    ($([$($e:expr),*]),*) => { [$([$($e),*]),*] }
end

private function main() returns void:
    variable rows: integer[][] = grid!([1, 2], [3, 4, 5])
    print(rows[0][1] + rows[1][2])
end
// output:
// 7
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
private template twice(x: integer) returns integer:
    return x + x
end

private template sum_all(values: integer...) returns integer:
    mutable variable total: integer = 0
    for v: integer in values:
        total += v
    end
    return total
end

private function main() returns void:
    print(twice!(21))
    print(sum_all!(1, 2, 3, 4))
end
// output:
// 42
// 10
```

A template with a return type expands to a value; `return` in its body
yields that value. A template without one expands to statements in
statement position, or to declarations in item position when its
parameters are fragments. A statement template preserves the caller's
`return`, `break`, and `continue`. The body must not rebind a parameter
name with `variable`, `mutable variable`, or `for`; substitution is by
name, so a shadowing binding would be ambiguous, and the error says so.

```freya run
private template make_getter(name: ident, value: expr):
    private function name() returns integer:
        return value
    end
end

make_getter!(answer, 42)

private function main() returns void:
    print(answer())
end
// output:
// 42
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
`children: Ast[]`, `line: integer`, `col: integer`, and
`origin: integer`. An argument that parses as a supported
expression arrives structured - kinds include `integer`, `float`,
`string`, `boolean`, `ident`, `binary`, `unary`, `call`,
`method`, `field`, `index`, `array`, `tuple`, `range`,
`ternary`, `structure`, `try`, `await`, and `unsafe` - and any
other argument arrives as a `tokens` node whose children are
`token` nodes, preserved exactly. A `structure` node is a
`new Type(...)` construction: its text is the type name,
module-qualified with a dot when written qualified and
carrying explicit type arguments in angle brackets, and its
children are `field_init` nodes for named arguments and
plain expression nodes for positional ones. The constructors
`ast_ident`, `ast_integer`, `ast_string`, `ast_boolean`,
`ast_binary`, `ast_unary`, `ast_call`, `ast_field`,
`ast_index`, `ast_array`, `ast_block`, `ast_items`,
`ast_tokens`, `ast_token`, `ast_join`, and `ast_node` build
nodes directly.

`quote(expr)` builds an `Ast` from source. Inside a quote,
`$(expr)` and `$name` unquote: they splice an `Ast` value.
`quote_block:` ... `end` builds a statement sequence,
`quote_item:` ... `end` a declaration sequence, and
`quote_type(...)` and `quote_pattern(...)` build a type and
a pattern. An unquote outside a quote form is an error.

```freya run
private comptime function double_node(node: Ast) returns Ast:
    return quote($(node) + $(node))
end

private macro doubled(node: ast) returns ast:
    return double_node(node)
end

private macro make_fn(name: ast, value: ast) returns ast:
    return quote_item:
        private function $(name)() returns integer:
            return $(value)
        end
    end
end

make_fn!(answer, 42)

private function main() returns void:
    print(doubled!(21))
    print(answer())
end
// output:
// 42
// 42
```

A `comptime function` is a helper callable only from AST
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
private macro_rules! integer_type:
    () => { integer }
end

private macro_rules! some_pat:
    ($n:ident) => { Some($n) }
end

private function main() returns void:
    variable x: integer_type!() = 7
    print(x)
    match Some(9):
        case some_pat!(v):
            print(v)
        end
        case None:
            print(0)
        end
    end
end
// output:
// 7
// 9
```

## Hygiene

Identifiers a macro introduces are hygienic: a `variable`, `mutable
variable`, `for` variable, anonymous function parameter, or pattern
binding written in a transcriber, template body, or quote is renamed per
expansion, so it cannot capture or be captured by call-site names.
Captured fragments and unquoted nodes keep their call-site meaning. An
anonymous function written in a transcriber declares its captures as
usual; when a spliced fragment may name call-site bindings, write `[auto
capture]` so the expansion captures what the fragment uses. A value
template's body already runs under `[auto capture]`, so its fragments
keep their meaning. Item names are not hygienic - a generated function
keeps its written name, which is what makes item macros useful - so use
`ast_gensym` when a generated name must be private.

```freya run
private template with_temp(e: expr) returns integer:
    variable temp: integer = e
    return temp * 2
end

private function main() returns void:
    variable temp: integer = 100
    print(with_temp!(temp + 1))
    print(temp)
end
// output:
// 202
// 100
```

Free identifiers in a macro body - names the body uses but
does not bind - resolve at the call site, in the caller's
module. This is a deliberate difference from Rust, where they
resolve at the definition site; write macros whose helpers
are passed in or fully qualified when that matters. AST
macro bodies are the exception: they run in their defining
module's comptime scope, so their helpers resolve there.

## Macros across modules

`public macro_rules!`, `public template`, and `public macro` export a
macro. It is invoked through the bound module name,
`alias::name!(...)` or `crate::module::name!(...)`, or bound into
scope with `uses name from crate::module` or
`private use alias::name`. A private macro invoked from
another module is an error.
Expansion happens per module before name resolution, so an
expansion is checked and compiled exactly like source
written at the call site.

---

Previous: [Threads and channels](threads-and-channels.md) |
Next: [FFI and embedding](ffi-and-embedding.md)
