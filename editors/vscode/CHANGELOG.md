# Changelog

All notable changes to the Freya VS Code extension are
documented here. Stable releases use an even minor version;
nightly prereleases use the following odd minor with a
monotonic build counter as the patch number (for example
`0.3.1` and `0.3.2` are the first nightlies between
stable `0.2.x` and stable `0.4.0`). Nightly date and
commit identity are recorded in the GitHub prerelease
notes.

## Unreleased

## 0.3.5 (nightly)

- Syntax highlighting covers the full current syntax:
  named `END PROPERTY`, `END ANNOTATION`,
  `END CONSTRUCTOR`, and primitive `END IMPLEMENT`
  receivers; `ANNOTATIONS` entries in block and
  parameter position with qualified names, argument
  names, and bare constant values; word operators as
  single operators, including comparisons, `NOT IN`,
  `DIV`, `AT`, `AS`, and `OTHERWISE ERROR` or
  `OTHERWISE ABSENT` propagation; generic `OF`,
  `WHERE`, and map `TO`; `SHARED` and `DYNAMIC` only
  in type position; and `Task`, `Channel`,
  `JsonValue`, and `AnyType` as builtin types. The
  non-types `i8`, `i16`, `u8`, `u16`, and `byte` no
  longer highlight as types, `range` does, and absent
  symbol operators and numeric forms are marked
  invalid.
- Snippets add property, property setter, annotation
  declaration, trait, `WHILE`, `USING`, type alias,
  constant, asynchronous, generator, foreign, and
  `OTHERWISE ERROR` forms; the match snippet uses
  block arms with blank-separated cases, and the
  annotations snippet has a named default entry.
  Indentation follows anonymous-function and `ARRAY`
  literal openers, and `ANNOTATIONS`, `COMMENT`
  sections, and `ARRAY` literals fold.
- FreyaLSP symbol surfaces preserve the written
  declaration: hover, completion, signature help,
  definition, references, highlight, rename, and
  document symbols keep exact visibility, `GENERIC`
  and `WHERE` bounds, binding modes, `RETURNS` mode,
  `CONSTANT` values, and `IMPLEMENT` receiver and
  trait context. Lambda captures, `SELECT` bindings,
  core methods, `Task` and `Channel` generic forms,
  and builtin functions and types including
  `JsonValue` resolve, and `typing::AnyType`
  navigates to its standard library declaration.
- Member lookup, completion, and import quickfixes
  no longer silently choose a same-named candidate
  from another type, scope, or module; import
  quickfixes offer every declared candidate
  explicitly, direct or qualified. A receiver whose
  type cannot be determined offers no member
  completion or definition rather than guessing.
- Compatibility: pair with the Freya nightly
  installers, which contain `freya-lsp` beside
  `freya`; the language server behavior above needs
  a current nightly FreyaLSP. Builtin and core
  declarations have no source location: definition
  returns null and rename is rejected as
  language-fixed.

## 0.3.4 (nightly)

- Auto-indent follows the canonical layout while typing:
  `END`, `ELSE`, `ELSE IF`, `CASE`, and `DEFAULT` dedent
  to their opener, the line after an opener, `ELSE`, or
  arm indents into its body, and the line after `END`
  keeps the `END` line's indent instead of outdenting
  past it. Formatting also removes author blank lines
  inside a variable-declaration group and separates
  `YIELD`, `BREAK`, and `CONTINUE` from what precedes
  them, as it already did for `RETURN`.

## 0.3.3 (nightly)

- Grammar, snippets, semantic tokens, completion, hover,
  and signature help cover explicit binding modes
  (`MUTABLE`/`IMMUTABLE` with `VALUE`/`REFERENCE`),
  `SHARED` container and `DYNAMIC` types with explicit
  `AS` conversion, field initializers, and the
  `std::asynchronous` task imports (`spawn_task`,
  `block_on_task`, `detach_task`, `detach_group`,
  `TaskGroup`) with must-use task ownership diagnostics.
- Formatting aligns every block `END` and `ELSE` with its
  opener at each nesting depth and separates logical
  groups with one blank line, including `COMMENT`
  sections.
- Compatibility: pair with the Freya nightly installers,
  which contain `freya-lsp` beside `freya`; the language
  forms above need a current nightly FreyaLSP.
- A configured server path that does not exist now fails
  the launch naming the setting (`freya.server.path`, or
  the active `freya.server.stablePath` /
  `freya.server.nightlyPath`), and no other binary is
  used instead. Discovery and channel fallback apply
  only when the setting is empty.

- Separate stable and nightly release channels for the
  extension package and for the FreyaLSP binary it launches.
- Compatibility: requires FreyaLSP from Freya `0.2.0` or a
  Freya nightly build dated 2026-12-22 or later.
- `freya.channel`, `freya.server.stablePath`, and
  `freya.server.nightlyPath` settings, plus the
  **Freya: Select Language Server Channel** command. An
  explicit `freya.server.path` is still checked first.
- Server discovery verifies every candidate before
  launching it, instead of spawning a bare `freya-lsp` or
  `freya-lsp-nightly` name and failing with a spawn error
  when it is not on the `PATH`. Discovery checks the
  explicit path, the channel path, the nightly install
  under `~/.freya/nightly/bin`, common install locations,
  a sibling `freya` binary launched as `freya lsp`, and
  finally `freya` on the `PATH`. A total discovery
  failure names every location searched. This
  matters with stable Freya `0.1.1`, which predates
  FreyaLSP and contains no `freya-lsp` binary.
- An unset `freya.channel` now defaults from the
  extension build: nightly (odd-minor) builds prefer the
  nightly server, stable (even-minor) builds prefer the
  stable server. An explicit setting always wins.
  `freya.server.stablePath` now defaults to empty, meaning
  discovery; the historical value `freya-lsp` still means
  a `PATH` search.

## 0.2.0

- First stable-channel release version. The extension
  version moves from `0.1.0` to the even-minor stable
  scheme; no language server behavior changes with the
  renumbering itself.

## 0.1.0

- Syntax highlighting, snippets, and the FreyaLSP client:
  diagnostics, hover, definition, references, rename,
  completion, signature help, symbols, semantic tokens,
  inlay hints, code actions, and formatting.
