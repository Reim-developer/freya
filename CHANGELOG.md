# Changelog

## 0.3.0

The 0.2.0 stable release was never published. The changes
accumulated under the 0.2.0 heading below, together with
the entries in this section, are superseded as a release
line by 0.3.0: nightly builds carry the
`0.3.0-nightly.<date>` stamp, and the next stable release
is 0.3.0. The latest stable release remains 0.1.1 until
then. Breaking changes since 0.1.1 include the removal of
concise mode and the pipeline operator, the removal of
C++ code generation (Freya is VM and JIT only), the
`VARIABLE` and `integer` spellings with struct and class
construction only through `NEW`, the `IMPLEMENT`,
`DYNAMIC`, `boolean`, and `character` spellings, the
libcurl HTTP client engine, c-ares DNS resolution for
std/tcp, the libuv async reactor behind block_on_task, full
Unicode case mapping through utf8proc, and explicit error
handling:
`Success` and `Failure` variants, `OTHERWISE ERROR`, no
`?` propagation and no `unwrap` or `expect`, `CASE` match
arms, and must-use `Result` values. Function overloading
is added. Each change is described in its entry below or
in the superseded 0.2.0 section.

- Tuple and enumeration construction fuse their payload
  slots into the containing allocation: a tuple built
  with wider-payload enumeration elements carries those
  payloads in the tail of its slab allocation instead
  of a private slot per element, and an enumeration
  built directly over a tuple or structure construction
  carries its payload slot in the payload field slab,
  with wider-payload enumeration elements or fields of
  that construction in the slab tail. Construction of
  such a value is one allocation where the field
  allocation and the payload slot were two. Values,
  evaluation order, and ownership are unchanged: a
  retained copy allocates its own storage, and a take
  that moves an enumeration out of its element, field,
  or payload materializes a private slot before it
  escapes.

- A `Maybe` or `Result` `map` or `and_then` callback
  reached through a variable, a factory, a parameter,
  or a container read now names the receiver payload
  the same way a literal or named callback does: the
  candidate search scans a bounded number of callers
  whose callback the bytecode does not name and
  verifies against the callback each site actually
  names, so a callback returning its parameter, or a
  `Some` or `Success` wrapping it, guards the payload
  at the call site instead of guard-missing into the
  shared helper on every present call. A caller past
  the bound, a payload swapped for one no filling
  named, and an absent receiver keep the exact
  behavior they had, and error and defer behavior is
  unchanged.

- A closure or dynamic value read out of a `Maybe` or
  `Result` `map` or `and_then` result now splices at
  the call site: the candidate search carries the
  callback result for a present receiver - including a
  callback returning its parameter or a `Some` or
  `Success` wrapping it, whose parameter the receiver
  payload fills - and the error payload for an absent
  receiver, so the value a later `value_or` selects
  guards beside the default instead of the default
  guarding alone and every present call paying the
  shared helper. The guard remains the authority: a
  payload swapped for one no filling named
  guard-misses into the shared path with exact
  results, an absent receiver still never calls the
  callback, and error and defer behavior is unchanged.

- A closure or dynamic value read with an unfused
  `Maybe` or `Result` `value_or(default)` now splices
  at the call site: the candidate search merges the
  payload a `Some` or `Success` receiver carries - or
  the element a bound map `get` or array `pop` named
  directly - with the default, so both values guard
  instead of naming neither and paying the shared
  helper on every call. A `None` or `Failure` receiver
  contributes no candidate of its own: its payload is
  void or the error, never the value `value_or`
  returns, and naming error values would crowd the
  payload and the default out of the guards. The guard
  remains the authority: a payload swapped for one no
  filling named guard-misses into the shared path with
  exact results, the default still evaluates whether
  or not the payload is present, and error and defer
  behavior is unchanged.

- A closure or dynamic value read with `map.get_or`
  or `map.get(key).value_or(default)` now splices at
  the call site: the candidate search carries the
  stored element through the probe and merges it with
  the default at the select, so both the present-key
  and absent-key values guard instead of naming
  neither and paying the shared helper on every call.
  The guard remains the authority: a stored value
  swapped for one no filling named guard-misses into
  the shared path with exact results, a default that
  mutates the map cannot change the probed answer,
  and error and defer behavior is unchanged.

- A guarded candidate search now collects up to 256
  distinct fillings of a parameter, capture, or trait
  self slot, coalesced through a hash index, where it
  stopped at the first 32: a frequent closure or
  concrete type behind dozens of distinct earlier
  fillings is counted and can take a guard from a
  filling seen once, instead of guard-missing every
  guard into the shared helper on every call. The
  guard remains the authority: a filling past the
  collected bound, an evicted filling, and a value
  swapped for a type no filling named guard-miss into
  the shared path with exact results, and error and
  defer behavior inside the splice is unchanged.

- A trait method delegating to a dynamic field now
  splices the inner call for every inner concrete type
  its fillings hold, not only the first filling's: a
  place read merges the element of every filling into
  one candidate set, ordered and selected by filling
  frequency, and repeated constructions of the same
  outer value coalesce into one frequent filling
  instead of crowding a different inner type out of
  the guards. The set survives a factory return, an
  array element read at a variable index, and an
  upcast. The guard remains the authority: an inner
  value swapped for a type no filling named
  guard-misses into the shared path with exact
  results, and error and defer behavior inside the
  nested splice is unchanged.

- The Windows MSI disables Windows Installer rollback
  (`DISABLEROLLBACK=1`), so it never writes `Config.Msi`
  rollback files at the root of the destination drive.
  Setting rollback file security failed with error 1926
  (access denied) when the destination folder was on a
  secondary drive whose root ACL, filesystem, or
  antivirus refused it. An interrupted install can leave
  a partial copy, repaired by running the MSI again or
  uninstalling; `DISABLEROLLBACK=""` re-enables rollback.

- A trait method delegating to a dynamic field now
  splices the inner call inside its own splice: the
  concrete value a dynamic build carries fills the
  self slot of every trait method its vtable names, so
  a load or store path rooted at self reads the
  concrete place the filling built and the dynamic
  field inside it names its candidate, where the inner
  call previously paid the shared dynamic helper on
  every iteration. The guard remains the authority: an
  inner value replaced with a different concrete type,
  or a second outer value whose inner field holds a
  different type than the first filling named,
  guard-misses into the shared path with exact
  results, and error and defer behavior inside the
  nested splice is unchanged.

- A borrowed mutable-self dynamic splice now covers a
  concrete structure with up to sixteen heap fields,
  matching the callee locals and captures bounds, where
  five or more heap fields previously kept the retained
  concrete copy and its writeback on every call. Each
  heap field is snapshot-retained into an inline local
  on entry and released in reverse field order on exit,
  so a replaced field keeps its old value alive until
  the exit and its finalizer lands where the writeback
  release lands it; a structure past the bound, an error
  after a heap mutation, and a store through a heap
  field keep the retained copy with exact results.
  Helper attribution at a splice entry is now stored
  unconditionally, so a spanless finalizer drain inside
  a nested splice cannot leave the inner function's
  attribution behind for a caller helper.

- Guarded JIT candidates are now ordered and selected by
  filling frequency, counted at compile time from the
  filling sites in the program, with filling program
  order breaking ties. A closure or dynamic parameter,
  capture, or factory filled with more than eight
  different closures or concrete types splices the eight
  most frequent fillings behind chained guards, most
  frequent first, where the ninth filling previously
  guard-missed every guard into the shared call path on
  every iteration even when it filled its slot at more
  sites than the earlier fillings, and a frequent later
  filling no longer pays one guard miss per earlier
  candidate or stands past its guarded chain's fair
  budget share. The guards remain the authority: an
  evicted or unnamed filling takes the shared path with
  exact results, and every spliced body still counts
  against the same total spliced-byte budget per caller,
  shared fairly among the guarded sites of one caller.

- The map snapshot lifecycle no longer pays per tuple
  past the entries slab: cloning an array of tuples -
  an `entries()` snapshot above all - builds a fresh
  slab of its own instead of a private field allocation
  per tuple, the snapshot, clone, and keys paths copy
  their slots in bulk and retain them in place, a bare
  array, map, or set of scalar, string, or tuple leaves
  tears down in one reverse pass with a shared slab
  count dropped once, and `clear` skips the release
  call for slots that own nothing. A place write
  through a clone's tuple fields lands in the clone
  alone, exactly as the private copies kept it. The
  JIT collection probe also compares a string
  candidate under 4 bytes by byte loads on x86-64 and
  ARM64 instead of falling back to the helper for the
  whole operation, every byte compared with no load
  leaving the string.

- A closure parameter, capture, or factory filled with up
  to eight different closures, and a dynamic value filled
  with up to eight concrete types, now splice all eight
  candidates behind chained guards in filling program
  order at a JIT call site, where the fifth to eighth
  fillings previously guard-missed into the shared call
  path on every iteration; a ninth filling still takes
  the shared path. Every spliced body counts against the
  same total spliced-byte budget per caller as before,
  and a guarded chain shares that budget fairly with the
  other guarded sites of its caller, unused share
  rolling forward, so one wide chain of large bodies
  cannot starve a later site of every splice.

- A mutable-self trait method inlined at a dynamic call
  whose body is a narrow leaf over a structure with heap
  fields now borrows the concrete value instead of
  retaining a copy of it and writing it back, as scalar
  field structures already did: each string or array-like
  field, up to four, is snapshot-retained into an inline
  local on entry and released in reverse field order at
  the exit, and a plain nested structure, tuple, or
  enumeration field whose only heap leaves are strings
  needs no snapshot, so the hot loop allocates no field
  array per call. A replaced heap field keeps its old
  value alive in the snapshot until the exit, so its
  finalizer and collector buffering land where the shared
  path lands them; aliases, errors, and diagnostics match
  the shared path exactly, and every other candidate
  keeps the retained copy.

- A deferred cleanup that entered native code after a JIT
  error - a dynamic `get` in a `DEFER` after an inlined
  body errored - stopped before observing its result,
  because the recorded JIT error was translated again on
  the cleanup frame's return under the cleared failure.
  The recorded error is now consumed exactly once, so
  cleanups and finalizers behave identically on the VM
  and the JIT.

- The hot map and set methods - get, insert, remove,
  contains, add - dispatch straight off the operand stack
  instead of through the generic core-method path with its
  popped-argument copies, memory-cap root registration,
  and sort-guard chain, whenever no sort comparator is
  running and no memory-cap recovery is armed; the probe
  hashes and compares flat keys inline, the option result
  builds inline for a single-word payload, and the
  `get_or` select is inline native code on x86-64 and
  ARM64 with the shared helper as its fallback. Semantics,
  copy-on-write and SHARED behavior, insertion order, and
  diagnostics are unchanged.

- A closure that calls a captured closure now inlines
  into its caller on the general JIT path, with the inner
  closure call inlined inside it, instead of paying a
  native frame for the outer call on every iteration; a
  wrapper closure wrapping a wrapper inlines level by
  level to a nesting bound. A parameter, capture, or
  factory filled with up to four different closures, and
  a dynamic value filled with up to four concrete types,
  splice every candidate behind chained run-time guards
  in filling program order, so no named filling takes
  the shared call path; a fifth filling guard-misses
  every guard. Semantics are unchanged, including the
  recursion limit: a spliced frame whose body contains a
  call counts in the shared call depth while its body
  runs.

- A mutable-self trait method inlined at a dynamic call
  whose body is a narrow leaf over a structure with only
  scalar fields now borrows the concrete value instead of
  retaining a copy of it and writing it back: the guard
  proves the concrete structure and that no sort
  comparator is running, the concrete value moves into
  the inline self slot for the body, and the exit moves
  it back, so the hot loop allocates no field array per
  call. The proof bars a failing instruction after the
  first self mutation, so an error exit restores the
  concrete value before deferred cleanups run; aliases,
  errors, and diagnostics match the shared path exactly,
  and every other candidate keeps the retained copy.

- The hot map and set methods and the `get_or` probe now
  run their bucket walk in native code on x86-64 and
  ARM64 instead of one JIT helper call per operation:
  triangular probing over the packed bucket slots,
  tombstones stepped over and remembered for placement,
  flat keys hashed inline, and appends and removes
  landing exactly as the shared handler lands them.
  Every shape the inline walk cannot finish with the
  handler's exact semantics - a queued finalizer, an
  active sort comparator, a copy-on-write receiver, a
  release that would free, a wide or SHARED option
  payload, a growth, a compaction - takes the shared
  helper with the operands intact. Semantics,
  copy-on-write and SHARED behavior, insertion order, and
  diagnostics are unchanged.

- The cold map and set methods dispatch straight off the
  operand stack like the hot ones, instead of through the
  generic core-method path, whenever no sort comparator is
  running and no memory-cap recovery is armed. `is_empty`
  reads the live count in native code on x86-64 and ARM64,
  and a `clear` of a collection with no used entries -
  already in its cleared state - finishes there too; a
  clear with entries to release, a copy-on-write receiver,
  a queued finalizer, and an active sort comparator take
  the shared handler with the operands intact. Semantics,
  copy-on-write and SHARED behavior, insertion order, and
  diagnostics are unchanged.

- Cloning a map or set spine - the copy-on-write clone
  behind a bare mutation, `clone()`, and `share()` - copies
  the dense entries in bulk in insertion order and takes
  its bucket region from the source packed hash bits,
  instead of re-inserting every entry through a hash, a
  probe walk, and an equality check. The clone carries one
  entry of headroom, so the first insert it was made to
  absorb lands in place instead of growing through a second
  allocation and a copy of both regions. Semantics,
  copy-on-write and SHARED behavior, insertion order, and
  diagnostics are unchanged.

- A map `entries()` snapshot shares one slab allocation
  for every tuple's fields instead of allocating a tuple
  field array per entry, so the snapshot is two heap
  objects - the array and the slab - however many entries
  it holds. A tuple that moves out of the array keeps the
  slab alive through its own release, a retained tuple
  copy owns private field storage as any tuple copy does,
  and tuple and structure teardown releases leaf fields
  inline instead of pushing a worklist frame per tuple.
  Semantics, insertion order, and diagnostics are
  unchanged.

- The JIT inline map and set probe now finishes string
  keys past 16 bytes in native code on x86-64 and ARM64
  instead of falling back to the shared helper for the
  whole operation: an uncached long key hashes through
  the same 16-byte fold loop and tail load the shared
  handler runs, into the header cache, and a long
  candidate key compares in 8-byte chunks under the same
  final overlapping head and tail pair. Hash values,
  bucket placement, copy-on-write and SHARED behavior,
  insertion order, and diagnostics are unchanged.

- Removing a map or set entry no longer shifts every
  later entry and rebuilds the bucket region. A remove
  tombstones the entry in place, survivors keep exact
  insertion order, and a compaction reclaims tombstones
  only when they outnumber live entries, so draining a
  collection is linear instead of quadratic.

- A small leaf closure returned by a factory function now
  inlines at its hot call sites on the general JIT path,
  behind the same run-time guard as a locally created
  closure: provenance flows through direct call results,
  transitively through factories returning factories and
  closures returning closures, and any other closure value
  takes the shared call path unchanged. Provenance also
  flows through parameter and capture filling sites,
  array elements, structure fields, tuple elements, and
  map entries, and factory chains of any depth, and a
  small leaf trait method inlines at a dynamic call
  behind a guard on the dynamic value's vtable slot, with
  mutable self writing back into the dynamic value at the
  splice exit. A field call on a place receiver reads the
  closure through one borrowed place load instead of
  copying the receiver structure on every call.

- String map keys and set elements hash their bytes once.
  A string caches its hash in its header at the first
  computation, so a reused key object - a variable, a
  literal, an interned JSON key, or a stored key a growth,
  clone, remove, or equality walk rehashes - probes without
  hashing again, and flat string and scalar keys hash
  directly instead of building the nested-key worklist.
  Hash values, iteration order, and every observable
  behavior are unchanged.

- FreyaLSP symbol surfaces preserve the written declaration.
  Hover, completion, signature help, definition, references,
  highlight, rename, and document symbols now keep exact
  visibility, `GENERIC` and `WHERE` bounds, binding modes,
  `RETURNS` mode, `IMPLEMENT` receiver and trait context,
  lambda captures, `SELECT` binding mode and inferred type,
  and generic `OF` forms for `Task`, `Channel`, and the
  other builtin types. Core methods complete, hover, and
  give signature help with receiver type parameters
  substituted, including `Task`, `Channel`, `Future`,
  `JoinHandle`, and `Callback` receivers; builtin functions
  including `panic` and the numeric conversions, builtin
  traits, and `JsonValue` with its variants are known, while
  `typing::AnyType` navigates to its standard library
  declaration. Member lookup no longer falls back to a
  same-named member of another type, locals no longer leak
  out of lambda, match, select, loop, and block scopes, and
  named `END` names resolve to their declaration. Import
  quickfixes offer every declared candidate explicitly,
  direct or qualified, instead of silently choosing the
  first module; mutability and type-annotation quickfixes
  edit the resolved declaration and preserve the full
  written type.

- Hashing a deeply nested map key or set element no longer
  recurses with its depth, and a recursive enumeration is a
  hashable key type. Hashing a key nested 200,000 levels deep
  overflowed the C stack and segfaulted on insert and on lookup,
  and the hashable check recursed through a recursive
  enumeration payload with no seen set, so any recursive
  enumeration key type segfaulted the checker however shallow
  the value. Hashing now runs on an explicit heap worklist
  mirroring the recursive definition step for step, so every
  existing key hashes exactly as it did, and the hashable check
  is coinductive over the enumeration declarations on its path:
  an instantiation that reaches a non-hashable payload through
  a different instantiation of the same enumeration stays
  non-hashable, and a type parameter no payload hashes through
  does not constrain the instantiation. The worklist is runtime
  scratch not charged to an embedding memory cap and grows only
  through the fatal out-of-memory path.
- The formatter's blank-line layout is canonical inside a
  variable-declaration group and at every exit statement:
  an author blank line between consecutive variable
  declarations is removed, including around a standalone
  comment between them, no blank line stands between a
  standalone comment and the statement it introduces
  (a file-header comment keeps its separation), and
  `YIELD`, `BREAK`, and `CONTINUE` stand apart from what
  precedes them exactly as `RETURN` does. VS Code
  auto-indent no longer outdents the line after `END`;
  `END`, `ELSE`, `ELSE IF`, `CASE`, and `DEFAULT` dedent
  to their opener while typing, and the line after an
  opener, `ELSE`, or arm indents into its body.
- Every Freya example in the documentation, the README,
  and the Hippo README now stands in that canonical
  layout exactly as written, tab indentation included,
  and the documentation suite proves it with
  `freya fmt --check` on each extracted block. Import
  lists and examples against a package the suite does
  not install are explicit fragments, held to the
  formatter alone instead of hiding in text fences; the
  one example that does not lex, the out-of-range float
  literal, is marked unformatted and the suite proves
  the formatter refuses it. The documentation theme
  renders a canonical tab as four columns.
- Copying, comparing, and deep-copying a deeply nested value no
  longer recurse with its depth either. Retaining a structure,
  tuple, or enumeration nested 200,000 levels deep overflowed the
  C stack, comparing two such values did the same while
  `assert_eq` depth-capped at 64 and reported deep values unequal
  however identical, and sending a deep value over a channel was
  refused past depth 512. Retain, scalar and contents equality,
  channel and thread serialization and materialization, and
  serialized-tree disposal now run on explicit heap worklists
  with no depth cap, preserving field and entry order, fresh
  copied levels against shared children, coinductive cycle
  equality, order-insensitive map and set comparison, and shared
  identity and cycles across a thread boundary. The worklists are
  runtime scratch not charged to an embedding memory cap and grow
  only through the fatal out-of-memory path; only the `assert_eq`
  failure display stays capped and truncated.
- The Hippo guide, the build-system and packages guides,
  and the Hippo README now show current syntax only:
  binding modes on every binding, `FROM ... IMPORT`,
  named `END` aligned with its opener, tab indentation,
  and blank lines between logic groups. Their
  `build.frey` and `deps.frey` examples are checked
  `freya` blocks the documentation suite executes, the
  documentation suite also scans the Hippo README and
  rejects stale spellings hiding in text fences, and
  `freya new` scaffolds a `build.frey` that passes
  `freya fmt --check`. LSP semantic tokens classify
  every current keyword, completion and hover tables
  know `TaskGroup` and the `REPRESENTATION` layout
  words and no longer offer the removed conversion
  calls, the TextMate grammars highlight the current
  builtin and task names, and VS Code indentation,
  folding, and snippets follow the same forms.

- Dropping a deeply nested value no longer recurses with
  its depth. Releasing a chain built iteratively in a loop
  (200,000 linked nodes, say) overflowed the C stack and
  segfaulted, and cycle collection descended recursively
  through nested contents the same way. Teardown, collector
  edge marking, and garbage contents release now run on
  explicit heap worklists, preserving reverse construction
  order for children, newest-first generator finalizer
  order, pooling after children, shared identity, and cycle
  reclamation. The worklist is runtime scratch not charged
  to an embedding memory cap, so a teardown in progress
  completes; growing it can fail only through the fatal
  out-of-memory path.
- `FOR` over an iterator stored in a place advances the
  place. A user iterator or a container `Iterator` implement
  in a mutable field, tuple element, array element, or map
  entry (nested, or through a reference field) reloads
  before each `next` call and writes the advanced iterator
  back right after it, before the body and before the `None`
  exit, so `BREAK`, `RETURN`, and a body error observe each
  advance exactly once and a second loop resumes. The index
  and key operands evaluate once, the write-back
  copy-on-writes a bare spine so a bare alias does not
  observe the advance, and a `SHARED` container iterator
  drains through its aliases. The place must be mutable
  under the mutable-self receiver rule (`E0601` for an
  immutable root or field); a temporary, a named binding,
  builtin snapshot iteration, and the shared-cursor advance
  of an `Iterator OF T` or `SHARED DYNAMIC` iterator in a
  place are unchanged.
- Asynchronous HTTP and TCP readiness no longer reuses a
  poll watcher across socket lifetimes. On Windows a new
  socket reusing a closed socket's value could inherit
  the dead socket's watcher and wait out the connect
  timeout, so a slow response inside its read deadline
  failed as `connect timeout exceeded`; each socket
  lifetime now gets a fresh watcher, and the timeout
  failure names the deadline that actually fired.
- Async task ownership is explicit. A `Task OF T` and a
  `TaskGroup` are owned values consumed exactly once, by
  `AWAIT`, `detach_task`, transfer to a return, field,
  container, or value parameter, or a group join; discarding,
  overwriting, branch-only consumption, and scope exit with
  an unconsumed binding are compile errors (`E1604`).
  `task.is_done()`, `task.cancel()`, and a reference parameter
  borrow without consuming. `detach_task`, `detach_group`,
  and `TaskGroup` are explicit imports from
  `std::asynchronous`: a detached task pending at the
  outermost `block_on_task` return is cancelled with its
  cleanup failure suppressed, while a pending owned task at
  that boundary is a runtime error whose cleanup failure
  chains. `group.spawn(future)` returns the must-use task
  handle, and `AWAIT group.join()` waits for every child to
  settle, propagates the first failure by completion order
  after cancelling the remaining children, and propagates
  cleanup failures. Cancelling a join cancels its children.
  Storing a task or group in a local container, struct field,
  tuple, or enum payload transfers the obligation to that
  place: scope exit, overwrite, clear, and removal without
  consuming each stored task are `E1604` naming the place,
  reading an element or field out transfers it exactly once,
  and a reference alias shares its owner's state, so spawning
  into a joined, detached, or transferred group is a compile
  error through every name. Untrackable stores and reads
  (`SHARED` containers, dynamic map keys and indexes,
  reference parameters and captures, map `get`, `clone()` and
  `share()`) are plain compile errors. Inside an asynchronous
  function `DEFER` may await: `DEFER AWAIT task`, `DEFER
  detach_task(task)`, and `DEFER AWAIT group.join()` count as
  the one consumption at scope exit, borrowing before exit is
  fine, and a borrow-only cleanup consumes nothing.
- A mutating method receiver is a mutable place, not only a
  mutable variable. A `MUTABLE VALUE SELF` method, a property
  setter, a trait or dynamic method, and a mutating core
  container method write back through a mutable field, tuple
  element, array element, or map entry of a mutable or
  reference root, so a stored `TaskGroup` spawns and joins
  directly through its place (`holder.group.spawn(future)`,
  `AWAIT (groups AT 0).join()`, `AWAIT (by_name AT "g").join()`)
  with no reference alias workaround. An immutable root, an
  immutable value field on the path, a set or string element,
  and a temporary are plain errors (`E0601`/`E0602`), and
  spawning or joining a group through a dynamic index is
  `E1604`, because the exact group cannot be tracked.
- The canonical layout aligns a block `END` and `ELSE` with
  their opener at every depth: the body indents one tab
  past the opener, and the closing line returns to the
  opener's column. `freya fmt` and the language server
  formatting request emit this layout, with one blank line
  between sibling declarations, before an attached
  `COMMENT` or `ANNOTATIONS` prefix, after a completed
  block, between the sections of a `COMMENT` block, around
  a variable-declaration group, before a control header or
  match arm that follows a simple statement, and before a
  `RETURN`,
  whose headers and content indent one tab past the
  `COMMENT` line and whose section closers align with
  their headers. Blank
  lines between `COMMENT` sections are accepted by the
  parser; blank lines inside a section remain content, so
  `OUTPUT` comparisons are unchanged.
- Container sharing is explicit in the type. A bare
  `ARRAY OF T`, `Map OF K TO V`, or `Set OF T` is a value
  container: assignment, argument passing, return, and field
  storage copy it shallowly, and no mutation through one
  binding, including element `BIND` and mutating methods on
  field and index places, is observable through another;
  the spine is shared internally only as copy-on-write.
  `SHARED ARRAY OF T`, `SHARED Map OF K TO V`, and
  `SHARED Set OF T` alias one shell, and every mutation,
  including array growth, is visible through every alias.
  A trait object is written `SHARED DYNAMIC Trait`; a bare
  `DYNAMIC Trait` is a plain error, as is `SHARED` on any
  other type, including `string`. Conversion between forms
  is explicit only, through `AS`, `clone()` (the bare form),
  and `share()` (the `SHARED` form); container literals are
  bare, and no implicit form mixing exists. Equality is by
  contents and compares across forms; containers remain
  non-hashable. A bare array iterator sees a spine snapshot,
  a `SHARED` array iterator observes element writes within
  its snapshot length, and map and set iterators snapshot in
  both forms. Channel transfer preserves the sharing graph
  inside the transferred value and cuts sender identity.
  JSON and standard library APIs return bare containers;
  the std builder and deps state declares `SHARED` fields,
  and `random::shuffle` takes a reference parameter.
- Trait implements distinguish container form. A trait may be
  implemented for a bare `ARRAY`, `Map`, or `Set` receiver pattern
  and for the corresponding `SHARED` pattern at once, including
  generic and nested patterns; dispatch, bounds, supertraits,
  `Convert`, operator traits, `Iterator`, `FOR` iteration, and
  `AS SHARED DYNAMIC Trait` conversion use the exact form with no
  fallback to the other form. `FOR` over a container form with
  an `Iterator` implement calls that implement and binds its
  `Item` type, and iterator adapters (`map`, `filter`, and the
  rest, including a `zip` argument) dispatch the same
  exact-form implement; a form with no implement keeps builtin
  element iteration. Overlapping patterns in one form are
  duplicate implements. An inherent implement may also name an
  exact bare or `SHARED` container receiver pattern, with
  pattern-bound generic parameters, overlap duplicate
  detection, and overload sets per exact form; resolution is
  inherent, then trait, then core, so an inherent container
  method shadows a trait or core method of the same name.
  A container or `SHARED DYNAMIC` value has
  no C ABI mapping in either form: crossing a `FOREIGN` boundary
  directly, through a type alias or alias chain, as a represented
  structure field, inside a callback, or in a variadic tail is a
  plain checker error naming the expanded exact form.
- A sort comparator must not mutate the array being sorted.
  Mutating it from inside the comparator, through a `SHARED`
  alias, a captured or reference binding, or a field or index
  place - `push`, `pop`, `insert`, `remove`, `reverse`,
  `clear`, a nested `sort`, an element `BIND`, or rebinding
  the sorted binding - is a runtime error naming the sort
  comparator mutation, where the mutation was previously
  overwritten silently by the sorted spine swap or the place
  writeback. The attempted mutation does not happen and the
  sort installs nothing, so the array keeps its pre-sort
  contents. Mutating or sorting a different array inside the
  comparator, including a bare copy of the sorted array reached
  through another field, index, tuple, or payload place, is
  unaffected: only the exact sorted place, or a `SHARED` alias
  of the sorted shell, is protected. Replacing an ancestor
  place, or moving or removing the sorted element inside an
  ancestor array, so the sorted place would change is the same
  mutation; sibling changes and identity-preserving ancestor
  replacements stand, at any ancestor depth.
- Trait-object conversion is explicit. A concrete, bounded,
  subtrait, or iterable value no longer converts implicitly
  where a `SHARED DYNAMIC Trait` type is expected: declaration
  and `BIND` assignment, function, method, static, and
  constructor arguments, return, conditional branches, match
  arms, enumeration payloads, array, map, and set literal
  elements, field initializers, default arguments, property
  assignment, channel send, and select send are plain type
  mismatches, and overload resolution matches exact types
  only, so a concrete argument no longer makes a dynamic
  member viable. The written form is
  `value AS SHARED DYNAMIC Trait`, which boxes a concrete or
  bounded value once, upcasts a subtrait object to a
  supertrait view of the same shared object, and wraps an
  iterable as `value AS SHARED DYNAMIC Iterator OF T`.
  Converting a trait object to itself, to an unrelated
  trait, or from a type that does not implement the trait is
  a plain error, and a user `Convert` implement cannot
  replace the checker-recognized conversion.
- Constructor initialization is explicit. A constructor
  parameter whose name matches a field no longer assigns
  that field, and a field without a matching parameter no
  longer takes a zero value or a fresh wrapped zero cell.
  A structure or class field may declare an initializer
  after its type, as in
  `PUBLIC MUTABLE VALUE FIELD count: integer = 0`; the
  initializer is evaluated fresh for every construction,
  in field declaration order, before the constructor body,
  and may reference constants, functions, and imports of
  the declaring module, never `SELF`, constructor
  parameters, or other fields. Every field without an
  initializer must be assigned by a direct
  `BIND ... TO SELF.field` on every path through the
  constructor body, and reading `SELF` or a field before
  it is initialized on every path to the read is a
  compile error. An immutable field is initialized once,
  by its initializer or by one direct `BIND`; a mutable
  field with an initializer may be reassigned in the
  constructor. A field with an initializer may be omitted
  only in named construction of a structure or a class
  without a constructor; positional construction supplies
  every field. The constructor body is optional only when
  every field declares an initializer.
- A structure construction whose field initializer builds
  a wider-payload enumeration variant, such as
  `NEW Holder(inner: Some(NEW Wide(...)), tag: 2)`, no
  longer allocates a separate payload slot for the
  variant on top of the structure field array: the
  payload slot fuses into the tail of the field array
  allocation, the enumeration field points into that
  tail, and releasing the structure releases the payload
  contents and pools the whole allocation once, in the
  VM and natively in the JIT on x86-64 and ARM64. A
  retained copy of the structure or the enumeration
  allocates its own payload slot exactly as before, a
  take that moves the enumeration out of its field
  materializes a private slot before the enumeration
  escapes, and replacing the field releases the fused
  payload without pooling the tail, so identity,
  mutation through a reference binding, and cycle
  collection are unchanged. A field initializer that is
  not a direct wider-payload variant construction, a
  `REFERENCE` field, and more than sixteen fused fields
  in one construction keep the ordinary build exactly
  as before.
- An explicit path that does not resolve now fails fast
  instead of silently falling back. A non-empty
  `FREYA_STD` is the only standard library location
  searched by the loader, the language server index, and
  `freya doctor`: a missing directory, a file, or a tree
  without the imported module is an error naming
  `FREYA_STD`, never a run against the installed library
  behind it. An empty `FREYA_STD` remains treated as
  unset. `freya doctor` prints the resolved standard
  library root, package store, registry, and `freya-lsp`
  binary beside the executable, each with its state. In
  the VS Code extension, a configured `freya.server.path`
  (or active channel path) that does not exist fails the
  launch naming the setting, and no other binary is used
  instead; discovery applies only to empty settings.
- Embedding is deny-by-default: `freya_embed_create(NULL)`
  no longer grants every capability. A NULL config is
  exactly the new `freya_embed_config_default()` - no
  capabilities, no instruction budget, no memory cap, JIT
  enabled, output to stdout - and a zero capability mask
  grants nothing at every layer, with no zero-means-all
  encoding inside the VM. The only grant-everything
  configuration is the explicitly named
  `freya_embed_config_unrestricted()`, so a full grant is
  visible at the call site by name. Bits outside
  `FREYA_EMBED_CAP_ALL` grant nothing.
- A git dependency in `deps.frey` names exactly one
  revision -- `tag:`, `rev:`, or the new `branch:` --
  and naming none or more than one is an analysis
  error, so no manifest resolves to whatever a remote
  default branch holds on the day of the install; a
  branch is written out, `main` included. `freya pkg
  add --git` likewise requires exactly one of `--tag`,
  `--rev`, or `--branch` and records the pin it was
  given. Pinned dependencies install and lock exactly
  as before, a branch as `git:<url>@<branch>`.
- A decimal float literal that would round to infinity is
  now a compile-time diagnostic (`E0106`) instead of a
  silent `inf`, for the plain `float` form and the `f32`
  suffix alike, in every context a literal can appear.
  The largest finite spellings, subnormal results, and
  gradual underflow to zero are unchanged; the `f32` form
  converts directly from the decimal text, so a spelling
  just below the binary32 overflow threshold rounds to
  the largest finite `f32` instead of being rejected by
  double rounding through binary64.
- A wider `IMMUTABLE VALUE` variable reload that the
  rest of its block only reads through its fields no
  longer copies the bound value: when the remaining
  block runs no user code that could mutate the root
  place - no call, trait dispatch, identity test, or
  reference-context use, and assignments only rebind
  plain value locals - the declaration aliases the
  place its initializer names, a plain local or a field
  path from one, and each field read walks it in place,
  in the VM and natively in the JIT. A remaining block
  that calls user code, rebinds the root, stores
  through a reference alias, or captures or whole-reads
  the binding keeps the copy exactly as before, and a
  declaration in the outermost block of `main` keeps
  its slot materialized for the REPL session bindings.
  The debugger now shows an aliased binding - pattern
  or declaration - as the place it aliases instead of
  the void slot the alias leaves behind.
- A wider `IMMUTABLE VALUE` pattern binding that an arm
  only reads through its fields no longer copies the
  bound value: when the guard and the arm run no user
  code that could mutate the scrutinee place - no call,
  trait dispatch, identity test, or reference-context
  use, and assignments only rebind plain value locals -
  the binding aliases the borrowed scrutinee place and
  each field read walks it in place, in the VM and
  natively in the JIT. The same stability proof lets a
  guarded arm borrow the scrutinee place instead of
  snapshotting it into a hidden local, so a guard that
  only reads binding fields pays neither copy. A guard
  or arm that calls user code, rebinds the scrutinee,
  stores through a reference alias, or captures or
  whole-reads the binding keeps the snapshot and the
  copy exactly as before.
- A match over a retained wider scrutinee no longer copies
  it: when the scrutinee is a plain local or a field path
  from one, no arm has a guard, and no pattern binds by
  `REFERENCE`, the compiler borrows the scrutinee place
  itself instead of copying it into a hidden local, and
  each variant test reads only the tag through the new
  `ENUM_TAG_PATH` walk, natively in the JIT on x86-64 and
  ARM64 and without a copy in the VM. A guard, which runs
  user code before the next arm tests again, and a
  `REFERENCE` binding, which promotes the place it names,
  keep the hidden local and its snapshot exactly, and
  bindings from a borrowed place copy as before.
- A `REFERENCE` pattern binding over a place an earlier
  match already promoted now loads natively in the JIT:
  the field and payload walk to the destination runs in
  native code on x86-64 and ARM64 and pushes a retained
  copy of the reference cell the place already holds, so
  a non-elidable reference binding over a prebuilt
  scrutinee no longer calls the shared path handler on
  every trip. A destination not yet promoted, an inline
  payload, an index step, and a longer walk keep the
  shared handler exactly as before, so promotion,
  sharing, and diagnostics are unchanged.
- A wider pattern binding now moves out of the match
  scrutinee instead of copying it: when the scrutinee
  compiles to a value in the hidden local the compiler
  owns outright, the arm has no guard, and the arm
  bindings name pairwise disjoint places, a structure,
  tuple, or enumeration binding takes its place with no
  fresh field array, in the `VALUE` form and in the
  read-only `REFERENCE` form whose promotion is elided.
  A binding reached through a reference or capture
  place, an overlapping at binding, and a guarded arm
  keep the copy exactly as before. A wider destructuring
  element, select result, and iterator option payload
  move out of their private hidden locals the same way.
- A read-only `REFERENCE` pattern binding no longer
  promotes the payload place when nothing can observe
  it: when the scrutinee is a plain local `VALUE`
  binding that was never aliased and is never used after
  the match, and the arms only read the binding without
  calls, the binding loads by value and the scrutinee
  read moves as its last use, so a scalar payload loop
  allocates neither the materialized payload slot nor
  the reference cell. A binding written through,
  captured, passed or returned by reference, compared
  by identity, or read in an arm that calls out, and a
  scrutinee used after the match, keep the promotion
  exactly as before.
- A function with a `REFERENCE` parameter or `REFERENCE`
  return can now be used as a function value: the `Function`
  type spells the modes, a named, overloaded, generic, or
  anonymous function with that signature has that type, and
  a call through the value passes and returns places
  exactly as a direct call does.
- A channel leaf value - a scalar, a string, a flat scalar
  array, or a channel or join handle - now crosses with no
  serialized tree node: scalars inline, a string or flat
  array as one transit block the receiver heap adopts, and
  a handle as its retained native state. Values with nested
  heap values still deep-copy through the tree, preserving
  sharing and cycles.
- A function containing a reference pattern binding now
  compiles on the general JIT path: eligibility admits
  the enumeration payload step on a reference load, whose
  promotion walks the payload through the same shared
  handler the VM uses, instead of keeping the whole
  function on the VM. The slotted `value_or` transfer
  also reads through a payload place a reference pattern
  promoted, yielding the pointee instead of the promotion
  cell, which a promoted enumeration returned to a
  compiled caller could already reach.
- The proven last read of an `IMMUTABLE VALUE`
  structure, tuple, or enumeration binding now moves
  the value instead of copying it, the same elision a
  `MUTABLE VALUE` binding already had: an immutable
  binding cannot be rebound and its place cannot be
  aliased, so a wider enumeration payload read as a
  match scrutinee or transferred to another binding
  allocates no fresh payload array. A binding read
  again afterwards, declared outside the loop that
  reads it, captured, passed by reference, or observed
  by a deferred cleanup keeps the copy.
- The proven last read of a `MUTABLE VALUE` structure,
  tuple, or enumeration binding now moves the value
  instead of copying it, so returning or transferring a
  local allocates no fresh field array. A binding read
  again afterwards, declared outside the loop that reads
  it, captured, aliased by a reference, or observed by a
  deferred cleanup keeps the copy.
- A method writeback now moves self back into the
  caller's slot instead of copying it there and then
  releasing the self copy, in the inlined splice, the
  VM frame return, and the JIT return helper alike. A
  self slot shared through a capture or reference cell
  still copies its pointee, so a closure capturing self
  keeps reading it after the return.
- Structure and tuple copies now memcpy the field slots
  and retain only heap fields, instead of zeroing the
  fresh slots and retaining every scalar field.
- The async scheduler no longer runs the reactor between
  turns of pure channel or spawn work: with no pending io
  the non-blocking run could only deliver the no-op async
  wake, so it is skipped and channel readiness is rechecked
  synchronously as before.
- Done spawned tasks now compact out of the scheduler
  retained list as it fills, so sequential spawn-and-await
  returns leaf futures to the allocation pool instead of
  keeping every one live until block_on_task exits.
- JSON stringify now walks the value once into a plain
  buffer instead of building a second yyjson mutable tree
  with a copy of every key and string; output bytes are
  unchanged, escapes included.
- An async poll now recycles its defer buffer and
  suspended stack shell instead of freeing and
  reallocating both on every suspend.
- Array push now appends inline in the general JIT when
  the receiver is the uniquely owned local array with
  spare capacity; a shared receiver or a full array takes
  the shared handler exactly as before.
- The JIT leaf-inline callee budget doubled, so a small
  enumeration match function inlines into its caller
  instead of taking the call helper on every trip; the
  total spliced-byte budget per caller is unchanged.
- A generator pull now recycles its execution stack
  buffer, saved caller frames, defer buffer, and the
  suspended stack shell instead of allocating and freeing
  them on every element.
- A small leaf method call now inlines into a general JIT
  caller like a small leaf function or closure, with the
  mutable-self writeback copied back through a capture or
  reference cell in the receiver slot; the non-inlined
  writeback likewise writes through the cell instead of
  replacing it, so a closure capturing the receiver no
  longer reads a stale value after the caller tiers up.
- Local cleanup order is now identical in the VM and the
  JIT and on runtime-error unwind: locals release newest
  first on scope, return, break, and continue exits,
  interleaved with `DEFER` and `USING` cleanups in
  last-registered-first order, and a suspended generator
  or future held by a local runs its cleanups at its place
  in that order. Generated code previously queued
  generator-drop finalizers and drained a later one nested
  inside an earlier cleanup, reversing the observable
  order; containers likewise release their contents in
  reverse construction order.
- Imports have one form: `FROM std::build IMPORT Builder`,
  several names in one statement with an `AS` alias each
  (`FROM std::build IMPORT Builder, Runner AS
  BuildRunner`), and a whole module by naming it from its
  parent (`FROM std IMPORT build`, a crate root as `FROM
  core IMPORT core`). A visibility before `FROM` re-exports
  a declaration item (`PUBLIC FROM math IMPORT add`,
  `EXPORT FROM math IMPORT add`); a whole-module binding is
  always local. There is no star item, and nothing is
  imported or re-exported implicitly. A bound name that
  collides with a declaration or another bound name is
  renamed with `AS`. The old `IMPORT ... FROM ...`,
  `USES ... FROM ...`, and `USE alias::name` forms,
  including the spread `USE alias::*`, are plain parse
  errors with no migration hint, and `USE` is an ordinary
  identifier.
- Scheduling and driving asynchronous tasks are explicit
  imports, not plain builtins: `FROM std::asynchronous
  IMPORT spawn_task, block_on_task`. The bare `spawn` and
  `block_on` names are plain errors with no migration hint.
  Semantics are unchanged: a spawned task runs only while
  `block_on_task` drives the loop, `block_on_task` accepts a
  `Future OF T` or a `Task OF T`, and driving the loop from
  inside an asynchronous function is a type error. The whole
  module form (`FROM std IMPORT asynchronous`, then
  `asynchronous::spawn_task`) and `AS` aliases work as for
  every other import.
- The macro system is removed: `MACRO_RULES`, `MACRO` with
  `COMPTIME` helpers and quote forms, and the `TEMPLATE`
  typed macro no longer exist, because expansion hides the
  code a call site runs. Every old form is a plain parse
  error with no migration hint, the `E1201` and `E1202`
  diagnostic codes are retired, and `MACRO`, `TEMPLATE`,
  `MACRO_RULES`, and `COMPTIME` are ordinary identifiers.
  Write an explicit function or generic instead; the old
  macro example is now `examples/explicit_functions.frey`
  with the same output.
- Structures declare their foreign layout with the builtin
  `REPRESENTATION(C)`, `REPRESENTATION(PACKED)`, or
  `REPRESENTATION(TRANSPARENT)` annotation, replacing the
  `REPR(c)` prefix, which is now a plain parse error. Every
  structure crossing a `FOREIGN` boundary must declare a
  layout, including nested structure fields and generic
  structures at their concrete instantiation; a missing
  layout is a compile error. `C` is the C field order,
  alignment, padding, and size, `PACKED` is sequential
  fields with alignment 1 and no padding, and
  `TRANSPARENT` requires exactly one field and shares its
  representation and ABI. Marshaling covers structures up
  to 64 bytes on the SysV, AAPCS64, and Win64 ABIs,
  including MEMORY-class packed structures, register
  exhaustion, variadic fixed parameters, and homogeneous
  float aggregates, verified against a real compiled C
  library on the VM and under forced JIT.
- Maps gain `get_or(key, default)`, and
  `map.get(key).value_or(default)` compiles to the same fused
  probe-and-select sequence instead of allocating a `Maybe`
  for every lookup and dispatching `value_or` on it. The
  lookup still happens before the default expression
  evaluates, the default still evaluates whether or not the
  key is present, and an error in the default still
  propagates, in the VM and on the general JIT path.
- String interpolation with at most 64 pieces compiles to one
  `BUILD_STRING` instruction instead of a formatted string and
  a concatenation per piece. Every interpolated expression
  still evaluates once in source order, width still pads in
  codepoints, and precision keeps its float, string, and
  character meanings; the result is built in a single
  allocation with integers formatted directly into it, in the
  VM and on the general JIT path. Wider interpolations keep
  the piece-by-piece sequence.
- Reading a field or element through a local no longer copies
  every intermediate structure: the compiler emits one borrowed
  `LOAD_PATH` walk from the root local and retains only the
  final value, in the VM and on the general JIT path (x86-64
  and ARM64 inline for field walks and a single index step),
  and a one-step field or array element store is emitted
  inline on both, with the shared handler as the bounds
  error path. The borrow is restricted to shapes where
  the old load-then-step sequence could not observe a
  difference: a computed index keeps the old sequence
  and its snapshot, bounds errors keep
  their exact span and diagnostic, and reference fields,
  aliases, pattern bindings, and compound assignment observe
  the same places as before.
- The scalar JIT path emits the `print`, `assert`, `abs`,
  `min`, `max`, `sqrt`, `floor`, and `ceil` builtins on
  x86-64 and ARM64 when eligibility proves the operand kind
  by dataflow over locals and the operand stack, with the VM
  semantics exactly: `print` formats and flushes through the
  shared handler, a failed `assert` reports at its own span,
  `abs` of the smallest integer overflows, `min` and `max`
  take the second operand unless the first strictly wins,
  and `sqrt` of a negative float is a runtime error. A hot
  `main` whose only non-scalar operation was printing its
  result now compiles on the scalar path; a `print` of a
  string, character, or sized numeric value, an `assert`
  with a message, and every other builtin still compile on
  the general path.

- There is no line comment. Two slashes are two division
  tokens and a plain parse error; documentation is a
  structured `COMMENT` block, which may also stand before
  a test, setup, or teardown block, and an internal note
  is a block comment. The standard library, examples,
  benchmarks, and tests carry structured `COMMENT`
  documentation instead of line comments. Documentation
  examples state their stdout in a Results block below
  the code, and `freya doc` emits an `EXAMPLE` followed
  by a Results block holding its `OUTPUT`.

- The general JIT path compiles `REFERENCE` parameters,
  returns, locals, and fields, including `IDENTICAL TO`
  place identity, on x86-64 and ARM64. The reference
  opcodes run through the shared VM handlers, and local
  load and store dereference reference cells inline, so a
  hot alias loop or `REFERENCE` parameter call no longer
  stays on the VM. The scalar path still declines every
  reference signature. A closure capturing a reference
  compiles on the general path too: the captured slot holds
  the reference cell, inside a capture cell when the binding
  can rebind, and mutation and rebinding stay visible
  through every alias.

- Small leaf callees inline into general JIT callers, as they
  already did into scalar callers, so a hot `REFERENCE`
  parameter leaf pays no per-call native frame setup. The
  finalizer drain and recursion depth check still run at the
  call site, errors report the callee span, and on-stack
  replacement enters inlined code through an entry map. A
  known small leaf closure inlines the same way behind a
  run-time guard on the closure value: its arguments and
  retained cell or `REFERENCE` captures bind in the inline
  area, and a rebound, generator, or async closure keeps the
  shared call path. Heap slot releases decrement inline with
  collector timing unchanged.

- An enumeration whose payload is a single word (a scalar,
  a string, an array, a map, a function, or any other
  shared heap object) now carries the payload in the value
  itself instead of an owned payload slot, so building
  `Some(i)` or `Some(name)`, matching on it, and
  `value_or` no longer allocate, retain, or release a slot
  per trip, in the VM and on the general JIT path (x86-64
  and ARM64 inline). A wider payload (a structure, a tuple,
  a nested enumeration, or a range) keeps the owned slot.
  Semantics are unchanged: a copy made before a reference
  pattern binding stays independent, a copy made after
  shares the place, `value_or` after a reference write
  reads the written value, and cycles, finalizers, and
  diagnostics behave as before. On the general JIT path,
  `value_or` and the `is_some`, `is_none`, `is_success`,
  and `is_failure` tests on a wider-payload receiver now
  transfer the winning payload or default out of the
  owned receiver through a specialized helper instead of
  retaining a second copy through the general core-method
  helper, on x86-64 and ARM64; a finalizer queued by the
  losing value's release still runs before the next
  instruction.

- `LIBRARY "c"` and `LIBRARY "m"` resolve a finite,
  documented registry of C library symbols (the
  `labs`/`strlen`/`sqrt`/`qsort`/`div`/`sprintf` class,
  listed in the FFI guide) in every build, including static
  binaries with no dynamic symbol table. A symbol outside
  the registry still resolves through the platform loader
  in a dynamic build and is a plain error naming the static
  limit in a static build.

- Keywords are full words in uppercase, and operators that
  compare, bind, index, or construct are words. Assignment
  is `BIND value TO target`; comparisons are `EQUAL`,
  `NOT EQUAL`, `GREATER THAN`, `LESS THAN`,
  `GREATER THAN OR EQUAL`, and `LESS THAN OR EQUAL`, with
  `IDENTICAL TO` and `NOT IDENTICAL TO` for reference
  identity. Match and select arms use `CASE pattern THEN
  expression`. Arrays are written `ARRAY OF integer`,
  `ARRAY 1, 3, 5 END`, and `values AT index`. Generic type
  arguments use `OF`, as in `ServiceClient OF integer` and
  `Result OF string AND Error`. A nested generic argument
  is parenthesized, as in `Maybe OF (Result OF string AND
  Error)` and `Map OF string TO (ARRAY OF integer)`; a flat
  `OF` chain is a plain error. The symbolic spellings and
  lowercase keywords are plain errors.

- Annotations are written in an `ANNOTATIONS` block
  immediately before the declaration, one entry per line,
  each entry after the first led by `AND`, with mandatory
  argument parentheses. The `@` annotation form is a plain
  error. An intentionally empty body is the `DO NOTHING`
  statement; an empty function, method, constructor,
  branch, loop, or case block is a plain error. A named
  block closes with its kind and name: `END FUNCTION
  main`, `END CLASS Counter`, `END STRUCTURE Point`,
  `END ENUMERATION Shape`, `END TRAIT Named`, `END
  IMPLEMENT Point`, and `END CONSTRUCTOR` with no name; a
  bare `END` or a mismatched name is a plain error, and
  unnamed blocks keep plain `END`.

- The empty string is `EMPTY STRING`, and typed empties
  are `EMPTY ARRAY OF integer`, `EMPTY MAP OF string TO
  integer`, and `EMPTY SET OF string`. The quoted empty
  string literal is a plain error; non-empty string
  literals are unchanged. The optional type is `Maybe`:
  `Maybe OF string`, nested `Maybe OF (Result OF string
  AND Error)`, with `Some` and `None` unchanged and
  `OTHERWISE ABSENT` unchanged. The `Option` spelling is a
  plain unknown-type error, and the standard module is
  `std::maybe`.

- Conversion is the `AS` form: `BIND source AS TargetType
  TO target` when the types differ, and a same-type `BIND`
  writes no `AS`; a same-type `AS` is an error. Primitive
  conversions are numeric to numeric and integer to
  character and back, range-checked at runtime. A custom
  conversion is `IMPLEMENT typing::Convert OF Target FOR
  Source` with a `convert` method, and `source AS Target`
  runs it; unrelated types are a compile error naming both
  types. The implement may be generic, a parameter bounded
  by `typing::Convert OF Target` converts to `Target`, and
  a `DYNAMIC typing::Convert OF Target` value converts
  through its vtable. The conversion calls `float(x)`,
  `integer(x)`, and
  `character(x)` are plain errors.

- Visibility is three tiers, one per declaration:
  `PRIVATE` is the module, `PUBLIC` is the project (the
  defining package), and `EXPORT` is outside the package,
  the stable API. `EXPORT` includes `PUBLIC` includes
  `PRIVATE` for access, and stacking tiers is a compile
  error. Only `EXPORT` declarations are reachable across
  the package boundary; `EXPORT USE` re-exports only
  `EXPORT` declarations, so a package root re-exports only
  `EXPORT` items, and `b.export_module` declares a module
  importable from outside the package while
  `b.public_module` stays inside the project. The
  standard library surface is `EXPORT`.

- Every type annotation involving generics carries the
  full explicit type arguments, including the builtin
  generic types `Map`, `Set`, `Channel`, `Future`, `Task`,
  `JoinHandle`, `Iterator`, and `Callback`. An omitted
  argument list is an error naming the type and the
  expected argument count.

- A channel is constructed only with `NEW` and an explicit
  named capacity: `NEW Channel OF integer(capacity:
  unbounded)`, `NEW Channel OF integer(capacity: 16)`, and
  `NEW Channel OF integer(capacity: 0)` for a rendezvous
  channel. There is no default capacity and no static
  factory form.

- Storage members of a structure or class carry the
  `FIELD` keyword, in modifier order visibility, mutable,
  reference, field: `PUBLIC FIELD x: integer`, `PUBLIC
  MUTABLE REFERENCE FIELD previous: Maybe OF Counter`.
  Enumeration variant payloads and property getters are not
  fields. A missing `FIELD` keyword is a plain error.

- The declaration keywords are spelled in full:
  `STRUCTURE` and `ENUMERATION` replace the abbreviated
  spellings, conditional chains use `ELSE IF`, and the FFI
  pointer type is `pointer` with `ffi::pointer_add`. The
  abbreviated spellings are plain errors.

- The bodyless declarations are `NATIVE FUNCTION` and
  `UNSAFE FOREIGN FUNCTION`: `PRIVATE NATIVE FUNCTION add(x:
  integer, y: integer) RETURNS integer` is registered by the
  embedder through the C embedding API, and `PRIVATE UNSAFE
  FOREIGN FUNCTION sqrt(value: float) RETURNS float FROM
  LIBRARY "m"` names a library symbol, with an optional
  `SYMBOL "..."` clause after the mandatory library clause
  renaming it. The `host` and `extern` spellings are plain
  errors.

- The `UNSAFE` marker before `FOREIGN` is mandatory: a bare
  `FOREIGN FUNCTION` declaration is a plain error. The trust
  boundary is named at the declaration exactly as it is at
  every call site.

- Shadowing a visible outer binding must be declared with
  the `SHADOW` keyword, in modifier order mutable, shadow,
  reference, variable: `SHADOW VARIABLE count: integer =
  count + 1`, `FOR SHADOW item: string IN items:`, `CASE
  Success(SHADOW value):`. The visible outer names include
  the module-level value names of the binding's own
  module: its constants and functions (an overload set
  under its shared name) and its `USE` and `USES` bindings
  of functions and constants. Shadowing without `SHADOW`
  is a compile error naming the original declaration, and
  `SHADOW` on a binding that shadows nothing is a compile
  error. Same-scope redeclaration remains a duplicate.

- The conditional expression is spelled in full:
  `CHOOSE value WHEN condition OTHERWISE other`. Only the
  selected branch evaluates, both branches must have the
  same type, and a nested conditional groups in
  parentheses. The symbolic conditional form is a plain
  error, and `CHOOSE` and `WHEN` are reserved keywords.

- Structured documentation blocks stand before a
  declaration or a member declaration (a structure or
  class field, a class, trait, or implement method, a
  property, a constructor, or an enumeration variant):
  `COMMENT`, then optional `DESCRIPTION`, `EXAMPLE`, and
  `RETURNS` sections each closed by its `END` line, then
  `END COMMENT`. The `EXAMPLE` statements are syntax- and
  type-checked in module scope on every build and are
  never executed without an `OUTPUT` section. Hover,
  completion, and `freya doc` render the sections for
  declarations and members alike. The standard library
  documentation uses the block form.

- The asynchronous keyword is spelled in full:
  `PRIVATE ASYNCHRONOUS FUNCTION`, `ASYNCHRONOUS ANONYMOUS
  FUNCTION`, and the `std/asynchronous` module imported with
  `FROM std IMPORT asynchronous`. The
  asynchronous standard library functions carry the full
  suffix, as in `fs::read_asynchronous`. The abbreviated
  spelling is a plain error.

- Type parameters are declared with the `GENERIC` keyword and
  a `WHERE` clause on every generic declaration:
  `PRIVATE GENERIC FUNCTION identity(value: T) WHERE T:
  typing::AnyType RETURNS T:` and `PRIVATE GENERIC CLASS Box
  WHERE T: typing::AnyType:`. Bounds combine with `AND` and
  `OR`, with explicit parentheses for mixed bounds, and a
  closed set of concrete types is written `WHERE T: integer
  OR string`. The new `std/typing` module provides
  `typing::AnyType`, the explicitly unconstrained bound.
  The angle-bracket declaration form is a plain error.

- Return types are written with `RETURNS` and constants with
  `CONSTANT`: `PRIVATE FUNCTION main() RETURNS void:`,
  `Function(integer) RETURNS integer`, and
  `PRIVATE CONSTANT LIMIT: integer = 100`. The `->` arrow and
  the `const`, `pub`, `let`, and `fn` spellings are plain
  errors with no migration hint; `pub`, `let`, and `fn` are
  ordinary identifiers again.

- Reference binding is added. `REFERENCE` is a binding
  property, not a type: `reference variable alias: Counter =
  counter` aliases a place so mutation through either name is
  visible through both, while a plain copy still copies.
  `MUTABLE REFERENCE` governs rebinding only. Reference
  parameters, fields (`PUBLIC REFERENCE next: Maybe OF Node`),
  returns (`-> reference T`), reference self, pattern,
  destructuring, and for-reference bindings are included, and
  `EQUAL` compares place identity when an operand is a reference
  place. Channel sends snapshot the graph and cut identity at
  the thread boundary.

- Error handling is explicit and spelled in full words. The
  `Result` variants are `Success(value)` and `Failure(error)`
  (the old `Ok` and `Err` are gone; `Error` remains a free
  type name, and the void success of `Result OF void AND E` is
  `Success()`). Postfix `?` propagation is removed: write
  `expr otherwise error` to take the `Success` value or return
  the `Failure` unchanged from a `Result`-returning function,
  and `expr otherwise absent` for the `Maybe` form. In a
  `void`-returning function, including `main`, both forms are
  an explicit panic boundary carrying the error value. Match
  arms start with `CASE` in both registers
  (`CASE Success(value) THEN expression`, `CASE Failure(error):`
  block, `MATCH value { CASE Some(n) THEN n, CASE None THEN 0 }`),
  and exhaustiveness is enforced in both. `unwrap` and
  `expect` are removed from `Result` and `Maybe`;
  `unwrap_or` is `value_or`, `is_ok` and `is_err` are
  `is_success` and `is_failure`, and the manual panic path is
  `CASE Failure(error) THEN panic(error)`. A discarded or
  unused-binding `Result` value is a compile error. Hippo's
  `expect_status`, `expect_stdout`, `expect_stdout_contains`,
  and `expect_stderr_contains` test assertions keep their
  names.

- String `upper()` and `lower()` are full Unicode case
  mapping (Unicode 18.0.0, via utf8proc): sharp s uppercases
  to `SS`, U+0130 lowercases to `i` plus combining dot
  above, word-final sigma takes the final form, and scripts
  beyond Latin-1, Greek, and Cyrillic map. `trim()` also
  removes U+0085, completing the White_Space set. Diagnostic
  carets align by terminal cell width, so wide characters
  before a span no longer shift the caret.

- The HTTP/HTTPS client engine is libcurl (mbedTLS TLS
  backend, HTTP/2 through nghttp2), replacing the
  hand-rolled client. The `std/https` surface and its
  explicit redirect, proxy, cookie, timeout, and
  verification policy are unchanged. libcurl owns transfer
  semantics end to end; Freya is the thin explicit wrapper.
  Behavior follows libcurl where the old client differed:
  proxy credentials answer challenges instead of being sent
  preemptively, redirect loops exhaust the redirect budget
  instead of being detected, caller `Content-Type` is kept
  when a redirect drops the body, `NO_PROXY` matching is
  libcurl's (no port entries, no bracketed IPv6 CIDR, no IP
  suffix match), a `Secure` cookie may travel over http to
  a loopback origin, and an NTLM proxy that does not offer
  extended session security may be answered with NTLMv1.

- DNS name resolution for `std/tcp` is c-ares, replacing
  the blocking system resolver call parked on a helper
  thread. The 30 second budget shared by resolution and
  connection establishment, the error shape, and trying
  every resolved address in order are unchanged; expiry
  now cancels the in-flight query instead of abandoning a
  thread. Behavior follows c-ares where the system
  resolver differed: the hosts file and the system DNS
  configuration (resolv.conf, adapter DNS) are read by
  c-ares for each resolution, while name-service-switch
  sources beyond them (NSS modules, mDNS, split-DNS
  policy the platform resolver applies internally) do not
  answer, shorthand IPv4 forms such as `127.1` are names
  rather than literals, and internationalized names must
  be given in punycode. `std/https` resolution remains
  libcurl's.

- The async reactor behind `block_on` is libuv, replacing
  the process-wide condition broadcast and the deadline
  scan. One loop per VM is driven by the scheduler, timers
  and select `AFTER` deadlines are one-shot libuv timers,
  and cross-thread channel readiness wakes only the VMs
  waiting on that channel. Task, channel, select,
  cooperative cancellation, deadlock, error-capture, and
  spawned-task-drop semantics are unchanged; a blocking
  select outside `block_on` still blocks its thread. A
  huge `async::sleep` duration now waits instead of
  overflowing into the past. Async file and HTTP work now
  queues on the libuv threadpool instead of spawning a
  thread per operation: the pool is process-global, sized
  by `UV_THREADPOOL_SIZE` (default 4, read once when the
  pool initializes, decimal digits from 1 to 1024, every
  other value an explicit operation `Failure`), queued
  work that is cancelled never runs, and running work
  that is cancelled discards its result. Async HTTPS then
  moved off the pool onto libcurl's multi handle in the
  reactor (socket readiness through libuv, one timer for
  libcurl's timeout and the policy deadlines): concurrent
  transfers are bounded by sockets, a saturated pool
  cannot delay a fetch, and cancelling a fetch closes its
  sockets mid-transfer. The `std/https` surface, policy,
  timeouts, and error text are unchanged. `FreyaVmStats`
  counts async channel primitive polls, the most HTTPS
  transfers active at once, and threadpool work queued,
  so scheduler and reactor behavior is observable as
  counts instead of timings.

- `std/tcp` gains async forms: `TcpStream::connect_async`,
  `read_async`, `write_async`, `read_bytes_async`,
  `write_bytes_async`, and `TcpListener::accept_async`,
  with the synchronous `Result` contract, error text,
  partial counts, and deadlines unchanged, waiting on
  libuv socket readiness instead of blocking the event
  loop. A stream moves between the synchronous and async
  forms freely, a read and a write on one stream wait at
  once, cancelling the awaiting task cancels the
  operation (a cancelled accept takes no connection), and
  closing a stream or listener fails its pending
  operations promptly. Hostname resolution for
  `connect_async` is the same c-ares path, queued on the
  threadpool; numeric literals resolve locally.
  Cancellation now propagates through the futures a task
  awaits, so a cancelled helper awaiting an async
  operation no longer leaves the operation armed.

- `std/process` gains async forms: `Command::output_async`,
  `status_async`, `spawn_async`, and `spawn_piped_async`,
  and `Child::wait_async`, `wait_timeout_async`,
  `write_stdin_async`, `read_stdout_async`, and
  `read_stderr_async`, with the synchronous `Result`
  contract, error text, capture bound, and deadlines
  unchanged, driven by libuv spawn and pipes on the event
  loop instead of blocking it. An async child is bound to
  the loop that spawned it; cancelling an output or status
  form kills and discards its child, cancelling a wait,
  read, or write leaves the child usable, a write chunk in
  flight at its deadline keeps delivering and must not be
  rewritten, and a deadline discards the capture pipes so
  a grandchild holding them cannot stretch the wait. The
  synchronous forms are unchanged.

- The trait implementation keyword is `IMPLEMENT`
  (`IMPLEMENT Show FOR Vec:`, inherent `IMPLEMENT Counter:`,
  generic `IMPLEMENT LESS THAN T GREATER THAN Show FOR Box OF T:`), the trait object
  type is `DYNAMIC Trait`, and the boolean and character
  types are `boolean` and `character`, with conversion
  `character(n)` and the string method `characters()`
  returning `ARRAY OF character`. The old spellings `impl`, `dyn`,
  `bool`, and `char` are plain errors with no migration
  hint and are ordinary identifiers again. Type-derived
  public names follow: `testing::assert_eq_boolean`, Hippo
  `Context.eq_boolean`, `json::as_boolean`,
  `reflect::call_dynamic`, the `JsonValue::Boolean` variant,
  and the C embedding `freya_embed_boolean`,
  `FREYA_EMBED_BOOLEAN`,
  `boolean_value`, `freya_value_boolean`, and
  `freya_value_character`.

- The binding keyword is `VARIABLE` and the 64-bit integer
  type is `integer`: `MUTABLE VARIABLE`, `mutable variable
  self`, destructuring, for bindings, and parameters use the
  new spelling, conversion is `integer(x)`, and diagnostics
  name `integer`. The old spellings are plain errors with no
  migration hint, and `var` and `int` are ordinary
  identifiers. Type-derived public names follow:
  `parse_integer`, `ffi::read_integer`/`write_integer`,
  `random::integer`, `math::pow_integer`,
  `testing::assert_eq_integer` and `Harness.check_eq_integer`,
  Hippo `Context.eq_integer`, the macro `ast_integer`
  constructor, and the C embedding `freya_embed_integer`,
  `FREYA_EMBED_INTEGER`, `integer_value`,
  `freya_value_integer`, and `freya_value_sized_integer`.
  Struct and class construction is written only with `NEW`,
  positional or named: brace construction is a plain error,
  including the all-public class form that bypassed the
  constructor. Struct patterns and `Map`/`Set` literals keep
  their braces. Assertion display of a struct value is the
  constructor form, as in `NEW Point(x: 1, y: 2)`.

- C++ code generation is removed. Freya is VM and JIT
  only: `freya build --target cpp` is a plain
  unknown-target error, the CMake, Bazel, and native
  backends and the build executor, daemon, remote cache,
  and remote worker are gone, and `build.frey` declares
  only the module tree and test targets. `freya build`
  checks the declared graph and produces no artifact;
  programs run with `freya run`, and deployment ships the
  interpreter with the program sources. The embedding API
  no longer generates C++ or ships a support archive;
  host functions are supplied through the embedding API.
  `freya doctor` probes the standard library only.

- Concise mode and the pipeline operator are removed. The
  `enable: concise;` header, equation definitions, guards,
  juxtaposition application and currying, operator sections,
  `>>` composition, `|>` pipelines, `$` application,
  backslash lambdas, comprehensions, bare prelude names
  (`map`, `filter`, `fold`, `sum`, `count`, `collect`,
  `even`, `odd`), and annotation omission are plain errors.
  Explicit forms are unchanged: method calls such as
  `xs.map(...)`, partial application through an anonymous
  function, `>>` as right shift, and macro `$` forms.

- A `COMMENT` `EXAMPLE` may carry an `OUTPUT` section
  closed by `END OUTPUT`: `freya test` executes the example
  as a test named for its declaration, or for its member
  as `example for Point.x`, and compares its stdout
  exactly with the `OUTPUT` text, each line terminated by
  a newline, blank lines included. The long form `OUTPUT
  WITHOUT TRAILING NEWLINE`, closed by `END OUTPUT
  WITHOUT TRAILING NEWLINE`, compares exactly with no
  final newline. An example without `OUTPUT` is checked
  and never executed, as before, and an ordinary run never
  executes an example.

- Function overloading: free functions, class methods, and
  inherent `IMPLEMENT` methods may form an overload set
  sharing one name, visibility, and module, each declared
  with the `OVERLOAD` marker (`PUBLIC OVERLOAD FUNCTION
  render(value: integer) RETURNS string:`; `STATIC`,
  `ASYNCHRONOUS`, and `GENERATOR` forms included). Members
  differ in their parameter types, no other module extends
  the set, and a plain function or method sharing the set
  name, or a lone member with no partner, is an error.
  Members may be generic: a call without type arguments
  selects only non-generic members and a call with type
  arguments only generic members of that arity, matched by
  substituted parameter types, including method sets on a
  generic receiver, static sets on a generic class, and
  members used as values.

- The `TcpStream`, `TcpListener`, `TlsStream`, `TlsListener`,
  and `Child` constructors are private, so an arbitrary
  int can no longer alias a live socket or child process;
  obtain values from `connect`, `bind`, `accept`, and
  `spawn` as documented. Only code relying on the
  previously documented-impossible raw-handle
  construction breaks.

- One wrong type-argument count reports once per written
  site instead of cascading: the unresolved type becomes
  the error type at the root diagnostic, so field access,
  printing, and argument checks downstream no longer leak
  the parameter name as a real type ("expected T",
  "print cannot print a value of type T"). Class, enum,
  and method argument-count errors now carry E0403 like
  struct and function ones.

- The language server stops re-analyzing the declared
  build graph for every indexed file on every request:
  the reachable-module cache is consulted before build
  analysis, the cached set is shared instead of copied per
  file, workspace symbol matching allocates no lowered
  name copies, and symbol locations reuse one line index
  per file. Invalidation is unchanged -- the cache key
  still hashes `build.frey` and the database revision
  still advances on every document change -- so renames
  and watched-file edits are reflected immediately.

- An edit no longer pays the entry front end twice or
  re-walks the import graph for linkage: the syntax
  snapshot of an open document retains its clean entry
  parse for the checked load (guarded by a byte comparison,
  so a stale parse is refused), overlay probes resolve
  through a normalized path index instead of scanning every
  input, and the reachable module set is keyed by a linkage
  revision that only import, `main`, membership, and
  resolution changes advance. Diagnostics, hover,
  completion, definition, and references are unchanged.

- Completion no longer rebuilds its item list on every
  request: candidates are collected as views, fingerprinted
  as an exact sequence, and the serialized items are cached
  behind that fingerprint with the edit range spliced in
  per request. A repeat request, and a body edit that moved
  no candidate, reuse the list; a rename, a signature
  change, an added or removed declaration, and an overlay
  edit in an imported file each produce the new list at
  once, because the sequence they change is the cache key.

- `freya bench` now does what its documentation claimed:
  the file is loaded, checked, and compiled once before
  timing, and each timed run executes the compiled program
  on a fresh VM. Process startup and front-end cost are
  excluded; JIT compilation inside a run is included,
  because each run starts with empty JIT state. A run that
  fails still ends the bench with that run's status.

- The bytecode VM no longer calls into the finalizer queue
  after every instruction: it checks the pending count
  inline and drains only when a generator-drop cleanup is
  actually queued. Cleanup ordering and promptness are
  unchanged; scalar VM loops stop paying two calls per
  instruction for an empty queue.

- String append is linear under the JIT as on the VM:
  `BIND s + chunk TO s` under the JIT used to copy the whole string
  per append (quadratic, where the VM already grew in
  place). The JIT applies the VM store-back copy-on-write
  check, so an aliased string still copies and only a
  uniquely owned accumulator grows geometrically. Values
  are unchanged, including
  self-append and a right side that mutates the target
  through a capture.

- `std/process` gains interactive pipes for protocols like
  a language server or a REPL: `Command::spawn_piped`
  keeps stdin, stdout, and stderr open, and the child
  takes `write_stdin(text, timeout_ms)`,
  `read_stdout(max_bytes, timeout_ms)`,
  `read_stderr(max_bytes, timeout_ms)`, and
  `close_stdin()`. Pipe timeouts are explicit and must be
  positive, so a pipe operation never blocks without a
  bound the caller named; a read reports data, `eof`, or
  `timed_out` in a `PipeRead`, and `wait` closes stdin and
  collects the output left unread. The LSP harness is now
  a Hippo suite in Freya driving both servers through
  these pipes, replacing the Python harness at the same
  pinned 216 checks. `print` now flushes per line in the
  VM, so a Freya child answers a pipe-reading parent
  before blocking on stdin.

- `std/env` names the platform explicitly: `env::os()`
  returns the documented operating-system name
  (`"windows"`, `"macos"`, `"linux"`, `"freebsd"`,
  `"netbsd"`, `"openbsd"`, `"dragonfly"`, or `"unknown"`)
  and `env::arch()` the documented architecture name
  (`"x86_64"`, `"aarch64"`, `"x86"`, `"arm"`, `"riscv64"`,
  or `"unknown"`). Branch on these instead of probing
  variables only
  some platforms set. `std/tcp` and `std/tls` streams gain
  the binary forms `read_bytes(max)` and
  `write_bytes(bytes)` moving byte values 0..255, because
  strings are UTF-8 text and a binary protocol payload is
  not; writing validates every value before sending, so
  an out-of-range value is an `Err` and sends nothing.
  `std/crypto` gains `sha256_file(path)`, the streaming
  SHA-256 digest of a file's exact bytes as lowercase hex,
  so hashing a large file never materializes it as an
  `ARRAY OF int`; an unreadable file is an `Err`.

- Socket close is graceful: `std/tcp` and `std/tls` stream
  `close()` shuts down the write side and drains pending
  input briefly before closing, so unread received data
  cannot turn the close into a reset that discards a
  response the peer has not read yet (intermittent
  connection resets for Windows clients of a Freya
  server). The process socket tables also size past
  connection bursts (4096 TCP handles, 512 TLS), so a
  server accepting dozens of concurrent connections no
  longer runs out of handles, and Windows thread stacks
  reserve instead of committing 8 MiB per thread.

- Imports name a crate and a module in its declared tree,
  in exactly three forms: `FROM std IMPORT build`
  binds the full path (`build::Builder`, no short
  name), `FROM std IMPORT build` binds the
  alias (`build::Builder`), and `FROM std::build IMPORT Builder` binds that one declaration directly. String
  imports are removed and are a plain error. Resolution is
  explicit only, through the tree declared in `build.frey`,
  a dependency declared in `deps.frey` and pinned in
  `freya.lock`, or the builtin `std` crate: nothing
  resolves relative to the importing file or by directory
  guessing, and `mod.frey` is a module only as an
  explicitly declared crate root file or the root of a
  dependency package with no `build.frey`. See the modules
  reference.

- Packages install into the FreyaPackages store instead of
  a per-project `vendor/` directory: `freya pkg install`
  resolves `deps.frey` transitively and installs each
  package read-only at `FreyaPackages/<name>@<version>/`
  in the per-user store (`$FREYA_PACKAGES`, else the XDG
  data directory on Linux, `Library/Application Support`
  on macOS, LocalAppData on Windows), so versions coexist
  and projects share one copy. `freya.lock` pins name,
  version, source, and the SHA-256 tree hash of each
  package; install, build, and loading verify the hash
  (the loader checks a store entry against its lock hash
  before reading any file in it, so `freya run` cannot
  execute tampered package code), and a tampered store
  entry is a hash mismatch error, never an overwrite. A
  `path` dependency the consumer project itself declares
  stays in place for local development
  (lock hash `-`); transitive path, git (including
  `subdir:`), and registry dependencies install into the
  store. The loader resolves a dependency crate only when
  the importing package's `deps.frey` declares it and the
  consumer lock pins it: the store is never scanned by
  name, an undeclared import is an error even when the
  store holds the package, and `build.frey` declares no
  crate over an installed package. The `vendor` and
  `update` spellings of `freya pkg install` are removed,
  git clones stage inside the store and are removed after
  install, and no `vendor/` or `.freya-git/` directory is
  created in a project. See the packages guide.

- A module may be split across several files, declared in
  one files list: `b.module("core::net", files:
  ["lib/core/net/tcp.frey", "lib/core/net/http.frey"])`.
  The files form one module: declarations merge, a
  declaration in one file calls the others directly, and
  `PRIVATE` is module-private across the files and visible
  nowhere else. A name defined in two files of one module
  is an error naming both files, and one file belongs to
  one module. `b.public_module` and `b.module` take
  `files:`; the single-file `file:` spelling is removed.
  Crate roots stay one thin file of declarations and
  re-exports, with logic in the named module files. See
  the modules reference.

- `std::process` gains the explicit argv `Command` API:
  `process::command(program)` with `arg`/`args`,
  `stdin_data` piped input, captured or inherited
  stdout/stderr, `env`/`env_remove`/`env_clear`,
  `current_dir`, `timeout_ms` with kill on expiry, and
  `spawn` returning a `Child` with `id`, `kill`, `wait`,
  and `wait_timeout`. Nothing is a shell string unless
  the caller asks for `run_shell`. `std::fs` gains
  `read_bytes`/`write_bytes`, `remove_all`, `rename`,
  `is_dir`, `mkdir_all`, `modified_ms`/`set_modified_ms`,
  `temp_dir`, and `glob`. See the process and fs
  references.

- `std::tls` is the TLS server mirror of `std::tcp` and of
  the `std::https` client, over the mbedTLS engine:
  `tls::TlsListener::bind`
  takes an explicit certificate chain and private key in
  PEM form (no implicit discovery, no plaintext fallback),
  validates parse, validity window, and key pairing
  before binding, and floors at TLS 1.2 with ALPN
  `http/1.1`, no client certificate, and no session
  resumption. The handshake completes on a stream's first
  read or write, so a hostile peer - plain HTTP to a TLS
  port - fails that connection with a diagnostic naming
  the handshake and never stalls the accept loop. See
  `docs/stdlib/tls.md`.

- `TcpListener` and `TlsListener` report the port they
  are bound to with `local_port()`, so `bind(0)` - ask
  the system for a free port - is usable end to end: a
  server no longer guesses a fixed port another process
  may already hold. The std socket tests bind
  port 0 this way; a guessed port in the ephemeral range
  could be a parallel test process's assigned port, and
  on macOS the wildcard bind could succeed over that
  process's loopback listener and send clients to it.

- Hippo is the Freya testing framework, shipping as the
  `libs/hippo` package: explicit suites with assertions
  that report every failure, fixture setup and teardown,
  process spawning through the new `std::process`
  Command API for testing a binary end to end, temporary
  directories, and a runner with filter, list, and shard
  selection. It is split across module files
  (`hippo::assert`, `hippo::suite`, `hippo::process`,
  `hippo::fixture`) behind a thin re-export root, and is
  depended on explicitly, not through the standard
  library: a git dependency names a `subdir:` inside the
  repository
  (`d.git("hippo", "https://github.com/Reim-developer/freya.git", rev: "42eca4a92cbbfa20d6e8ab59603e3efa8cd09faa", subdir: "libs/hippo")`),
  only that directory is installed into the FreyaPackages
  store, and `freya.lock` records the pin as
  `git:<url>@<rev>#subdir=<dir>` with the tree hash. A
  subdir that could escape the clone is an analysis
  error; `freya pkg add` records `--tag`, `--rev`, and
  `--subdir` for git dependencies, and a failed add
  restores `deps.frey` instead of leaving a dependency
  that cannot install. See the Hippo guide.

- The end-to-end suite is Hippo shards under `tests/e2e/`
  (examples, language, cli, build, build_system), each a
  separate CI target pinning its check count, replacing
  `tests/e2e_freya.py`. A thin Python launcher keeps only
  the host-side checks no Freya API exposes: peak-RSS
  flatness and invalid-UTF-8 bytes.

- Visibility is explicit: every declaration, field, method,
  property, and constructor is declared `PUBLIC` or `PRIVATE`,
  with no default. The removed `pub` spelling and the class
  `init(...)` constructor spelling are diagnosed with the
  migration; a constructor is declared
  `PUBLIC CONSTRUCTOR(...)` or `PRIVATE CONSTRUCTOR(...)` and
  called with `NEW Type(...)`. Private struct fields and
  inherent impl methods are scoped to their declaring module,
  private class members to the class body, and trait methods
  are always public. `b.pub_module` is now `b.public_module`,
  and reflection metadata reports `is_public`.

- The Freya mascot is now the project icon everywhere:
  a goofy pink hippopotamus with buck teeth, replacing
  the generic letterform. The hippo with the word
  "Freya" marks the VS Code extension, the documentation,
  and the README; the text-free hippo is the MSI product
  icon and installer artwork, the macOS package artwork
  and shipped `.icns`, the Linux hicolor icon, the
  `.frey` file icon, and the documentation favicon.
  `assets/derive.py` regenerates every size from the
  supplied source artwork.
- Declared test targets: `b.freya_test(name, entry: ...)` in
  `build.frey` declares a native test module, and `freya test`
  with no path in a project runs exactly the declared entries
  with the same per-test reporting and `--filter` as
  discovery. A `*_test.frey` file in the project that no
  target declares and a declared entry that does not exist
  are diagnostics, never silent skips. `freya build` checks
  test entries with their test blocks and produces no
  artifact. `freya new` scaffolds `tests/<name>_test.frey`
  with its declaration. The standard library suite is split
  from one `std_test.frey` into one `<module>_test.frey` file
  per std module under `tests/freya/`, declared in its
  `build.frey`, with 113 tests and 280 assertions;
  the CI gate pins the total.

- Standard library discovery now matches every shipped
  layout: the executable directory and its ancestors are
  each probed for `std/` and `share/freya/std/`, so the
  Windows MSI install (executable in the install folder,
  `share/freya/std` beside it) finds `std::build` and every
  other std module with no `FREYA_STD` override, as the
  archive `bin/` layout already did. An empty `FREYA_STD`
  is treated as unset, and a missing std module diagnostic
  names every root searched and the `FREYA_STD` state.

- Diagnostics are structured at every call site: lexer,
  parser, checker, module, build, macro, runtime, code
  generation, and language-server errors name a stable code
  from the grouped index in the error reference (`E01xx`
  lexer through `E20xx` annotations), with a caret span, label,
  help line, and structured expected/found values where the
  mismatch has them. The old flat codes and the
  message-text classification behind them are removed;
  generated C++ programs and the language server report the
  same codes as the virtual machine.

- Channels and select: capacity is explicit and required.
  `NEW Channel OF T(capacity)` makes capacity 0 a rendezvous
  channel (send completes when a receiver takes the value)
  and a positive capacity a bounded queue; unbounded is
  `Channel OF T::unbounded()`, or `Channel::unbounded()` with
  the element type from the annotation. The removed
  `channel OF T(capacity)` spelling is diagnosed with the
  migration, and a negative capacity is a runtime error.
  The new `SELECT` statement waits on receive and send
  cases with optional bindings, `AFTER(milliseconds)`
  timeouts, and a `DEFAULT` arm; a closed and drained
  receive case leaves the wait set instead of delivering
  `None`, a send on a closed channel binds `FALSE`, and
  inside an async function select suspends the task. A
  `USING` channel binding closes on block exit; joining
  workers remains explicit.
- Anonymous functions and explicit captures: the literal is
  `ANONYMOUS FUNCTION CAPTURE total (x: int) - GREATER THAN int THEN x + total`
  (block form with `:` and `END`; `async` and `GENERATOR`
  prefixes included), and the function type is
  `Function(T) -> U` only. The capture list names every
  outer binding the body uses; `[auto capture]` opts in to
  every free variable the body uses, with an LSP inlay hint
  naming them. A
  captured `var` is copied by value and a captured
  `MUTABLE var` shares one cell. Undeclared, unused,
  duplicate, and global captures are E1401/E1402 diagnostics with
  the exact list to write, `SELF` is captured explicitly, and
  a literal closure capturing a `MUTABLE var` passed directly
  to `thread_spawn` is diagnosed instead of silently
  detaching the shared cell. The removed `fn(...)` literal
  spelling is diagnosed with the migration. Concise lambdas
  remain exempt from capture lists.
- The function type is spelled `Function(A) -> B` everywhere:
  source in both explicit and concise files, diagnostics,
  reflect type names, LSP hover, and embedding registration
  signatures such as `"Function(int) -> int"`. The removed
  `fn(A) -> B` spelling is diagnosed with the migration, and
  `Function` is reserved in type position, so a bare or
  generic `Function` and a user type named `Function` are
  errors. An array of functions is
  `ARRAY OF (Function(int) - GREATER THAN int)`; `Function(int) - GREATER THAN ARRAY OF int` returns
  an array.
- `freya pkg init` is removed; its scaffolding merges
  into `freya new`, whose name is now optional: bare
  `freya new` scaffolds the standard project in the
  current directory as package `app`, and
  `freya new <name>` scaffolds it in `./<name>`. The old
  command is diagnosed with the migration instead of
  scaffolding.
- Package installation copies and removes directory trees
  natively instead of through a shell command, so a package
  path containing spaces, quotes, or shell syntax names a
  directory instead of executing; symlinks inside a package
  tree are never followed, and a store entry that does not
  hash to the fetched package is an error instead of being
  installed over.
- The HTTP client caps interim 1xx responses at 16 before
  the final response; a peer flooding `100 Continue` is
  `Err` ("too many interim responses") instead of holding
  the request open.
- Explicit constructors and mutability: values are constructed
  with `NEW Point(10, 20)` (named arguments and generic type
  arguments included) instead of `Point::new(...)`, `let` is
  removed, `var` declares an immutable binding, and
  `MUTABLE var` declares a mutable one, including parameters,
  `MUTABLE var SELF`, loop variables, and concise-mode
  bindings. The removed spellings and assignment to an
  immutable binding are diagnosed with migration help.
  Diagnostics are Rust-style across lexer, parser, checker,
  module, build, LSP, and runtime errors: stable error codes
  by class, caret spans with labels, expected/found wording,
  and `= help:` suggestions, including concrete suggested
  types for missing annotations.
- Packages declare themselves in `deps.frey`, analyzed in
  the same capability-free sandbox as `build.frey`:
  `std/deps` declares the package identity and its path,
  git, and registry dependencies, each naming its source
  kind explicitly. `freya.toml` and its TOML parser are
  removed; a leftover `freya.toml` is diagnosed with the
  migration instead of being read. `freya new [name]`
  scaffolds `deps.frey`, `freya pkg add`
  records declarations in it, and `freya.lock` is
  generated tab-separated name, version, source, and hash
  lines that a build requires to cover every declared
  dependency, installed in the FreyaPackages store.
- FreyaLSP refuses services for a file outside every module
  tree, as rust-analyzer refuses detached files: inside a
  project the tree is the declared `build.frey` target
  entries and their transitive imports, and without a
  project each workspace `main` is a root. A detached file
  publishes one `unlinked-file` diagnostic naming the
  remedy, hover/definition/completion/symbols/tokens/
  formatting return empty, rename errors, and the file is
  excluded from workspace search and references. Linking
  it by import, target declaration, or a `main` clears the
  diagnostic and resumes services live.

- FreyaLSP: the language server is now a C++20 server with a
  clangd-shaped architecture (immutable per-version analysis
  snapshots, a merged open-document and background index,
  requests in arrival order), shipped as the `freya-lsp`
  binary beside `freya` and as `freya lsp`. Diagnostics come
  from the real loader and checker (module files no longer
  need a `main`), rename and references are semantic and
  never touch comments, strings, or shadowed bindings, and
  completion, signature help, document and workspace
  symbols, semantic tokens, inlay hints, code actions, and
  formatting are all served over incremental sync. The
  tier-2 armv7 and riscv64 cross builds, whose toolchain has
  no C++ compiler, report the server as unavailable instead
  of shipping the old text-based one. Analysis is
  incremental in the rust-analyzer/Salsa sense: file texts
  are inputs to a memoized query database (syntax, public
  signature, checked), revalidated red-green with
  durability tiers and signature backdating, so an edit
  inside a function body never rechecks or republishes its
  importers and only a public-surface change does. Checking
  resolves imports through an overlay of the open buffers,
  so unsaved edits are what importers are judged against.
  Scheduling follows clangd: a reader thread makes
  pipelined writes visible, superseded `didChange` writes
  coalesce into one analysis, and the background index
  scans on a thread pool, publishing each file as it lands
  and reusing cached analysis for unchanged files. A VS
  Code extension in `editors/vscode/` provides syntax
  highlighting, snippets, and the FreyaLSP client.

- Crate-qualified imports resolve through an explicit
  module tree instead of a path relative to the importing
  file: `IMPORT core::net::http AS http` names the `core`
  crate and its `net::http` submodule, and
  `IMPORT std::strings AS strings` names the builtin `std`
  crate. The tree is declared in `build.frey` beside the
  targets: `b.crate` names a crate root file,
  `b.public_module` a module importable from outside its
  crate, and `b.module` a private module, each naming its
  files as a list. Every node names its files directly;
  there is no `lib.frey` convention, a file no declaration
  names is not part of any crate, and the nearest
  `build.frey` at or above the importing file
  governs, so an installed package with its own `build.frey`
  resolves against its own tree. Unknown crates list the
  declared crates, undeclared submodules name the
  declaration to add, and duplicate paths, undeclared
  parents, reserved `std`, non-literal declarations, and
  files escaping the project are errors.

## 0.2.0

Never released as a stable version and superseded by
0.3.0 above; the entries below are kept as the record of
the changes accumulated under this heading, and nightly
builds carried the `0.2.0-nightly.<date>` stamp until the
0.3.0 bump.

- `build.frey` is now a standard requirement for a Freya
  project: `freya new [name]` creates `deps.frey`,
  `build.frey`, and `src/main.frey` together, `freya build`
  with no build file fails naming the missing file, and
  `freya pkg add`/`install` refuse a package directory
  without `build.frey`. Single-file programs are unchanged:
  `freya run` and `freya build --target cpp` need no
  project. Migrating an older package means adding a
  `build.frey` declaring its targets explicitly.

- Projects declare targets in `build.frey`: analysis runs
  in the embedding sandbox with no file, environment,
  process, or network capability and returns a declarative
  graph (`freya_binary`, `freya_library`, `custom_action`)
  through `std/build`. The same intermediate graph builds
  with the CMake backend (default), the Bazel backend, or
  the native executor written in Freya, selected
  explicitly in the graph or with `--backend`. The native
  executor provides content-hash freshness, early cutoff,
  a verified action cache, depfile inputs, parallel
  fail-fast scheduling, `--explain`, and
  `compile_commands.json`, with an explicit toolchain and
  no shell. `freya build --target cpp --backend native`
  builds one entry through the same executor, and
  `--kind library` generates a static library rooted at
  the entry module's public functions.

- TCP streams and listeners may be created, used, and closed
  concurrently from several threads: accepting on one thread
  while connecting on another no longer races the socket
  handle table, which could hand both sides the same handle
  and park both threads in a read. Accepted streams carry the
  same 30 second inactivity timeout as connected streams.
  `freya test` flushes each test result as it completes, so a
  hanging test leaves the completed results visible.
- Host functions can be declared in source:
  `host function host_add(x: int, y: int) -> int` names the
  safe host boundary the way `UNSAFE extern` names the unsafe
  one. `freya build --target cpp` generates the wrapper and
  registration slot from the declaration alone, including a
  `PUBLIC` declaration imported from another module, and a host
  translation unit registers the callback by the declared
  name with `freya_cpp_register_host` before `main`. Under
  `freya run`, and in an embedding that registered no such
  native, calling a declared host function is the runtime
  error `host function is not registered` at the call site.
  An embedding registration of the same name and signature
  satisfies the declaration; a differing signature is an
  error at load and generation.

- `freya build --target cpp` now generates a multi-file C++
  project by default: code generation produces an
  intermediate target graph (runtime library, one module
  library per Freya module, executable, imported support
  archive when needed) and an explicitly selected backend
  renders it - CMake by default, Bazel with `--backend
  bazel`; the native executor consumes the same graph. `--out-dir`, `--name`, and `--profile`
  select the project directory, executable name, and graph
  profile; `--configure` and `--build` run CMake explicitly,
  and regeneration rewrites only changed files so one
  edited module recompiles one translation unit. The former
  single translation unit remains as the explicit
  `--single-file` form (and the embedding API form); `-o`
  now requires it. Generated async code waits on a platform
  reactor (epoll, kqueue, I/O completion port) with timers
  and cancellation on the same scheduler, and HTTP and file
  blocking work runs on a bounded pool instead of one
  thread per request; a request cancelled while queued
  never starts.

- Generated C++ programs reaching `std/crypto` hashes,
  `std/tcp`, or `std/https` are self-contained with respect to
  the support bundle: `freya build --target cpp` writes the
  bundled support archive beside the generated file, and the
  generated header names the one compile command linking that
  sibling archive and platform libraries only. No distribution
  library path is located or linked, and programs reaching
  none of those primitives get no archive. The embedding API
  reports the same need through `freya_embed_generate_cpp_ex`
  and returns the archive bytes through
  `freya_embed_cpp_support_bundle_copy`.

- The C++ target collects reference cycles through suspended
  coroutine and generator frames while they are suspended,
  and cycle collection runs while threads are active instead
  of pausing until they finish. A closure stored in a
  variable and then sent on a channel or spawned on a thread
  deep-copies its captured environment, matching the VM.
  Host functions may now take and return enums (including
  `Option` and `Result`), sets, ranges, and `ptr` values in
  both backends; signatures naming execution state or a
  synchronized handle are a generation diagnostic naming the
  type and the reason.

- Host functions registered through the embedding API now
  generate in the C++ target: `freya_embed_generate_cpp`
  emits wrappers for every reachable native, and the host
  program registers callbacks by name with
  `freya_cpp_register_host` before `main`. Generated string
  operations and startup are faster, and the IR verifier
  checks every declaration family.

- Declarative machine descriptions per target (registers,
  calling convention, SIMD width and features, instruction
  selection patterns) now drive kernel dispatch, the JIT
  target check, and C++ code generation pattern recognition:
  array `contains` over `int`/`float` and iterator `sum`
  over an `int` array lower to SIMD kernels (AVX2 with
  runtime dispatch, SSE2/NEON baselines with assembly and
  MASM twins, portable fallback) with scalar-identical
  semantics.

- The bytecode compiler and the C++ code generator now consume
  one typed intermediate representation lowered from the
  checked, monomorphized program, verified on every lowering.
  `freya disasm --ir` prints it.

- Module access is `alias::name` for functions, types,
  constants, macros, and `USE` bindings; the `alias.name` and
  `std.name` forms are removed with a diagnostic naming the
  new form. The seven language builtins (`exit`, `args`, `env`,
  `block_on`, `spawn`, `channel`, `thread_spawn`) are plain
  names with no qualifier.

- The C++ target now covers `std/crypto` hashes, `std/tcp`
  sockets, and `std/https` requests through a support library
  linking mbedTLS, nghttp2, zlib, and brotli; generated programs
  that reach them link the bundled support archive named in the
  generated header. Reference cycles in generated code are
  collected instead of leaking until process exit.

- Fix three JIT defects found by the combinatorial corpus:
  a scalar-JIT caller with no VM frame read a VM callee
  result from below the stack buffer, a zero-argument
  scalar call overwrote a hot local with the stack pointer
  through a wrong REX prefix, and a mutating method called
  through a reference alias lost its writeback on the
  general JIT path.

## 0.1.1

- Fix a JIT generator error-path defect that could release an
  uninitialized frame slot and segfault, most visibly on macOS x86-64.
- Bound DNS resolution by the HTTP connect and total timeouts.
- Add opt-in NTLMv2 proxy authentication; NTLMv1 is refused.
- Author each Windows MSI for its payload architecture and smoke-test
  installation and uninstallation on the Windows release runners.

## 0.1.0

- Initial public release for Linux, macOS, and Windows on x86-64 and
  ARM64.
