# Changelog

## 0.3.0

0.3.0 is the next stable release after 0.1.1. Nightly builds
carry the `0.3.0-nightly.<date>` stamp. No 0.2.0 stable
release was published; the changes accumulated since 0.1.1
are released as 0.3.0. Freya is pre-1.0, so this release
contains breaking language and library changes. The
language reference and the standard library reference state
the current forms.

### Language

- Every binding declares its mode in full: mutability
  (`MUTABLE` or `IMMUTABLE`) and binding kind (`VALUE` or
  `REFERENCE`), at locals, parameters, fields, loop
  variables, pattern bindings, captures, and returns. There
  is no default mode.
- Keywords and operators are full words in uppercase.
  Assignment is the `BIND value TO target` statement,
  comparisons are `EQUAL`, `NOT EQUAL`, `LESS THAN`,
  `GREATER THAN`, and their inclusive forms, reference
  identity is `IDENTICAL TO`, indexing is `AT`, and match
  and select arms use `CASE`. Declarations use
  `STRUCTURE`, `ENUMERATION`, `IMPLEMENT`, `ASYNCHRONOUS`,
  `GENERIC` with a `WHERE` clause, `RETURNS`, `CONSTANT`,
  `VARIABLE`, and `FIELD`. The conditional expression is
  `CHOOSE value WHEN condition OTHERWISE other`.
- Type annotations carry full explicit type arguments,
  including for the builtin generic types. Generic type
  arguments are never inferred, apart from the stated
  enumeration, array literal, and iterator adapter
  exceptions.
- Visibility has three tiers: `PRIVATE` (the module),
  `PUBLIC` (the defining package), and `EXPORT` (outside
  the package). Every declaration states its tier.
- Imports have one form. `FROM parent IMPORT name` binds a
  declaration or a submodule, each item with an optional
  `AS` alias, and a visibility before `FROM` re-exports a
  declaration item. Imports resolve through the module
  tree declared in `build.frey`, a declared dependency, or
  the builtin `std` crate, never beside the importing
  file. A module may be split across several files named
  in one declaration.
- Error handling is explicit. `Result OF T AND E` has
  `Success` and `Failure` variants, `expr OTHERWISE ERROR`
  propagates a `Failure` unchanged, `expr OTHERWISE
  ABSENT` is the `Maybe` form, and a `Result` value is
  must-use. There is no `?` operator and no `unwrap` or
  `expect`.
- Container sharing is stated in the type. A bare
  `ARRAY OF T`, `Map OF K TO V`, or `Set OF T` is a value
  container; the `SHARED` forms alias one shell.
  Conversion between the forms is explicit, through `AS`,
  `clone()`, and `share()`. A trait may be implemented
  for each exact bare or `SHARED` container form.
- Conversion to a trait object is explicit:
  `value AS SHARED DYNAMIC Trait`. No context converts a
  concrete value implicitly. Other conversions use the
  `AS` form; a conversion between unrelated types is
  declared with an `IMPLEMENT typing::Convert OF Target
  FOR Source` block, and a same-type `AS` is an error.
- Construction is explicit. Values are built with `NEW`,
  a constructor parameter matching a field name assigns
  nothing by itself, and every field is initialized by an
  initializer or a direct `BIND ... TO SELF.field`.
- Reference bindings alias a place instead of copying
  it, including reference parameters, returns, fields,
  pattern bindings, and function types that spell the
  modes. A function with reference parameters or a
  reference return can be used as a function value.
- Anonymous functions name their captures explicitly in
  a `CAPTURE` list. A captured mutable binding is shared
  through a cell; a captured immutable binding is copied
  at creation.
- Function overloading is available for free functions,
  class methods, and inherent implement methods. Every
  member of a set carries the `OVERLOAD` marker, and a
  call resolves by exact argument types.
- Shadowing a visible outer binding is declared with
  `SHADOW`. The empty string is `EMPTY STRING`, with
  typed empty forms for arrays, maps, and sets.
- Annotations are written in an `ANNOTATIONS` block
  before a declaration. Builtin annotations cover
  deprecation warnings, must-use results, inlining hints,
  and structure layout through `REPRESENTATION(C)`,
  `REPRESENTATION(PACKED)`, and
  `REPRESENTATION(TRANSPARENT)`. Custom annotations
  declare their targets, retention, and repeatability.
- Structured `COMMENT` blocks document declarations and
  members. An `EXAMPLE` section is type-checked on every
  build, and an `EXAMPLE` with an `OUTPUT` section runs
  as an example test under `freya test`. There is no
  line comment.
- Asynchronous tasks are owned. A `Task OF T` and a
  `TaskGroup` are consumed exactly once, by `AWAIT`,
  `detach_task` or `detach_group`, transfer, or a group
  join. Scheduling and driving tasks are explicit
  imports from `std::asynchronous`: `spawn_task`,
  `block_on_task`, `detach_task`, `detach_group`, and
  `TaskGroup`.
- A mutating method receiver is a mutable place, not
  only a mutable variable. `FOR` over an iterator stored
  in a mutable place advances that place. A sort
  comparator must not mutate the array being sorted.
- Channels state their capacity at construction:
  `NEW Channel OF T(capacity: 0)` is a rendezvous
  channel, a positive capacity bounds the queue, and
  `capacity: unbounded` never blocks a sender for space.
  `SELECT` waits on channel operations, an `AFTER`
  timeout, or a `DEFAULT` arm.
- The bodyless declarations are `NATIVE FUNCTION` and
  `UNSAFE FOREIGN FUNCTION`. The `UNSAFE` marker and the
  library clause are mandatory for a foreign declaration.
  `LIBRARY "c"` and `LIBRARY "m"` resolve a documented
  registry of C library symbols in every build,
  including static binaries.
- A float literal that would round to infinity is a
  compile-time diagnostic (`E0106`).
- Deeply nested values hash, copy, compare, and release
  without recursion limits tied to their depth. A
  recursive enumeration with hashable payloads is a
  hashable map key and set element type.
- String `upper()` and `lower()` perform full Unicode
  case mapping.
- Concise mode, the pipeline operator, and the macro
  system are removed.
- C++ code generation is removed. Freya runs on the
  bytecode virtual machine with a baseline JIT; there is
  no ahead-of-time compilation and no bytecode file
  format.

### Standard library and packages

- `std/https` speaks HTTP/1.1 and HTTP/2 through libcurl
  on its mbedTLS backend, with explicit redirect, proxy,
  cookie, timeout, and content-encoding policy, mutual
  TLS, sessions and verb helpers, and asynchronous
  forms. Certificate verification is always required.
  Interim 1xx responses are capped at 16.
- `std/tcp` resolves names through c-ares inside the
  connect budget and gains asynchronous forms. Streams
  and listeners may be used concurrently from several
  threads. `std/tls` provides TLS server streams and
  listeners with an explicit certificate chain and key.
  Listeners report their bound port with `local_port()`,
  and stream close is graceful. Socket, listener, and
  child-process handles cannot be forged from an
  integer.
- `std/process` provides the explicit argv `Command`
  API with captured, inherited, and interactive piped
  forms, timeouts, and asynchronous forms.
- `std/env` names the platform with `env::os()` and
  `env::arch()`. Maps gain `get_or(key, default)`.
- A project declares `deps.frey` and `build.frey`.
  `freya new [name]` creates the standard project shape;
  `freya build` checks the declared module tree and test
  targets and produces no artifact. Declared test
  targets run under `freya test` with no path arguments.
- Packages install into the per-user FreyaPackages
  store, one read-only directory per package version,
  pinned by `freya.lock` with a tree hash. A git
  dependency names exactly one revision: `tag:`, `rev:`,
  or `branch:`, with an optional `subdir:`.
- Hippo, the testing framework for suites that drive a
  program from outside, ships as the `libs/hippo`
  package.

### Tooling and embedding

- FreyaLSP, the language server, ships as `freya-lsp`
  beside `freya` and through `freya lsp`: diagnostics,
  hover, definition, references, rename, completion,
  signature help, symbols, semantic tokens, inlay hints,
  code actions, and formatting over stdio. A file
  outside every module tree receives one diagnostic and
  no services.
- The formatter writes the canonical layout: tab
  indentation, `END` and `ELSE` aligned with their
  opener, and logic-group blank lines. `freya fmt
  --check` reports unformatted files without writing.
- `freya bench` loads, checks, and compiles the file
  once, then executes `main` once per run on a fresh
  virtual machine and reports the mean time per run.
- Diagnostics carry a stable code, a caret span with a
  label, expected and found values where applicable, and
  a help line. One mistake reports once, and a run
  reports at most 32 errors and 32 warnings.
- Standard library resolution searches a non-empty
  `FREYA_STD` alone when set, otherwise the executable
  directory and its ancestors, then `./std`. An explicit
  path that does not resolve is an error, never a silent
  fallback. `freya doctor` reports the resolved install.
- Embedding is deny-by-default. A null configuration
  grants no capability; the grant-everything
  configuration is the explicitly named
  `freya_embed_config_unrestricted()`.
- The Windows MSI disables Windows Installer rollback,
  so installation never writes rollback files at the
  root of the destination drive. An interrupted install
  can leave a partial copy, repaired by running the MSI
  again or uninstalling.

### Fixes and performance

- A deferred cleanup after a JIT error, local cleanup
  order on error unwinding, and asynchronous socket
  readiness after socket reuse now behave identically
  on the virtual machine and the JIT.
- The JIT and virtual machine received an optimization
  round covering closure and trait-method calls, map and
  set operations, string handling, and allocation
  elision. Semantics, diagnostics, and observable
  behavior are unchanged.
- The copy-on-write `insert`, `remove`, and `reverse`
  of a bare array copy the spine in bulk, as the clone,
  `push`, `pop`, and `sort` copies already did, and an
  array of tuples of one length lands on one slab
  allocation instead of a private field allocation per
  tuple. Values, evaluation order, and ownership are
  unchanged.
- A `Maybe` or `Result` `map` or `and_then` callback
  splices in JIT-compiled code instead of entering the
  core-method helper and a synchronous callback frame
  on every present call; an absent receiver still never
  calls the callback, and error, defer, finalizer, and
  recursion-limit behavior are unchanged.
- An array literal built with wider-payload enumeration
  elements carries their payload slots in the tail of
  the array allocation instead of a private slot per
  element, growth moving the tail and repointing the
  fused elements. A copy-on-write spine copy and a
  keys, values, or elements snapshot carry the same
  tail into the fresh allocation, fusing at most
  sixteen range or nested-enumeration elements
  whether the source held them fused or behind
  private slots. Values, evaluation order, and
  ownership are unchanged: every other element
  retains into its own storage, and an element moved
  out of the array materializes a private slot
  before it escapes.
- A copy-on-write spine copy of an array of structures
  of one declaration, and a keys, values, or elements
  snapshot of such structures, land on one slab
  allocation instead of a private field allocation per
  structure, as an array of tuples of one length
  already did, with range and nested-enumeration
  fields fusing into the slab tail. Values, evaluation
  order, and ownership are unchanged: the slab is new
  storage, a place write through the copy lands in the
  copy alone, and a structure moved out keeps the slab
  alive through its own release.
- A clone of a map whose values are structures of one
  declaration - the copy-on-write write, `clone()`, and
  the shared conversion alike - lands those values on
  one slab allocation instead of a private field
  allocation per value, with range and
  nested-enumeration fields fusing into the slab tail.
  Values, evaluation order, and ownership are
  unchanged: the slab is new storage following the
  value descriptors, so growth and compaction move
  descriptors alone, and a value moved out by `remove`
  or a replacing `insert` keeps the slab alive through
  its own release.
- An `entries()` snapshot of a map whose values are
  structures of one declaration lands those values on
  one slab allocation of their own instead of a private
  field allocation per value, beside the tuple slab the
  snapshot already carried, with range and
  nested-enumeration fields fusing into the structure
  slab tail. Values, evaluation order, and ownership
  are unchanged: both slabs are new storage, a place
  write through the snapshot lands in the snapshot
  alone, and a tuple moved out by `pop` or `remove`
  keeps both slabs alive through its own release.
- A spine copy of an array of tuples whose one field
  is a structure of one declaration in every element
  - cloning, reversing, inserting into, removing
  from, or sharing an `entries()` snapshot above all
  - lands those structures on a second slab
  allocation of their own instead of a private field
  allocation per element, beside the tuple slab the
  copy already carried, with range and
  nested-enumeration fields fusing into the
  structure slab tail. Values, evaluation order, and
  ownership are unchanged: both slabs are new
  storage, a place write through the copy lands in
  the copy alone, and a tuple moved out by `pop` or
  `remove` keeps both slabs alive through its own
  release.
- A clone of a map with tuple keys or tuple values,
  or of a set of tuples - the copy-on-write write,
  `clone()`, and the shared conversion alike - lands
  those tuples on one slab allocation of their own
  instead of a private field allocation per entry,
  beside the slab structure values already carried,
  with range and nested-enumeration fields fusing
  into the slab tail. Values, evaluation order, and
  ownership are unchanged: each slab is new storage
  following the entry descriptors, so growth and
  compaction move descriptors alone, a key hashes
  and compares by the same fields, and a value
  moved out by `remove` or a replacing `insert`
  keeps its slab alive through its own release.
- Every uniform tuple or structure field of a slabbed
  copy lands on a slab allocation of its own instead
  of a private field allocation per element, and
  every uniform field of those one level down: the
  second and third structure fields of a tuple array
  copy, the tuple and structure fields of a structure
  array copy, a map clone, and a `keys()`, `values()`,
  or `entries()` snapshot, with range and
  nested-enumeration fields fusing into each slab
  tail. Values, evaluation order, and ownership are
  unchanged: each slab is new storage following the
  field descriptors, a place write through the copy
  lands in the copy alone, and a value moved out
  keeps every slab it names alive through its own
  release.
- The fused payload tail holds thirty-one slots, the
  whole count its five-bit record names, instead of
  sixteen: a wide enumeration array, tuple, or
  structure construction, its retained copy, a
  copy-on-write spine copy, and a `keys()`,
  `values()`, or `entries()` snapshot fuse every
  wider-payload enumeration slot up to the
  thirty-first into the containing allocation
  instead of paying a private slot past the
  sixteenth. Values, evaluation order, and ownership
  are unchanged: growth moves the tail and repoints
  every fused element, and a value moved out
  materializes a private slot before it escapes.
- A `map` or `and_then` callback reached through a
  variable, a factory, a parameter, or a container read
  names its payload candidate however many such callers
  precede it in the program: wildcard callers are
  scanned once and hashed by the callback they resolve
  to, instead of a bounded rescan per parameter search
  that left a later hot caller guard-missing on every
  call.
- A factory function that creates and returns a closure
  splices into its caller instead of paying a native
  frame per created closure: closure creation takes its
  capture values from the operand stack and names no
  frame, so a direct or method factory, a
  closure-creating callback, and a `map` or `and_then`
  callback creating a closure all splice under the same
  guard, depth count, and exit release as any other
  body. Capture modes, writeback, error spans, defer
  order, and the recursion limit are unchanged.
- A synchronous body carrying `DEFER` or `USING`
  compiles in the JIT and splices into a synchronous
  caller instead of running the whole body on the
  virtual machine: the deferred cleanup watermark
  rebases into the inline locals, and the eligible
  cleanups a run site pops splice there in reverse
  registration order instead of entering a cleanup
  frame each. A cleanup capturing at most four values
  registers with its captures inline in the defer
  record instead of allocating a closure for the
  synthesized cleanup lambda, and the spliced run binds
  those captures directly. Cleanup order on normal,
  return, break, continue, and error paths, finalizer
  order,
  error spans, exit status, and the recursion limit
  are unchanged. A generator or asynchronous body
  carrying `DEFER` keeps its suspended-frame cleanup
  order on the virtual machine.
- A callee or callback that mutates or probes a local
  collection through a core method - `push`, `pop`,
  `insert`, `remove`, `contains`, map and set operations,
  and the other methods that enter no function - splices
  into its caller in JIT-compiled code instead of paying
  a native frame per call, as the same body written in
  the caller already ran inline. The writeback slot
  rebases into the inline locals, so copy-on-write and
  shared aliasing, error spans, defer order, the sort
  comparator guard, and the recursion limit are
  unchanged. Iterator methods, array `sort`, and the
  task and channel methods keep their own frame.

## 0.1.1

- Fix a JIT generator error-path defect that could
  release an uninitialized frame slot and segfault, most
  visibly on macOS x86-64.
- Bound DNS resolution by the HTTP connect and total
  timeouts.
- Add opt-in NTLMv2 proxy authentication; NTLMv1 is
  refused.
- Author each Windows MSI for its payload architecture.

## 0.1.0

- Initial public release for Linux, macOS, and Windows
  on x86-64 and ARM64.
