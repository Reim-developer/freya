# FreyaLSP: the language server

FreyaLSP is the Language Server Protocol server for Freya. It
ships as the `freya-lsp` binary beside `freya`, and
`freya lsp` runs the same server in-process. The transport is
stdio only: there is no socket mode. Point any LSP client at
either command for files with the `.frey` extension.

```sh
freya-lsp --stdio
freya lsp
```

## Features

| Feature | Behavior |
| --- | --- |
| Diagnostics | The real loader and checker run on every open and change, including test blocks. Warnings (`W2001`, `W2002`) publish at severity 2. A module file needs no `main`. Diagnostics in imported files are reported against those files, not the importer. A file outside every module tree gets one `E1901` diagnostic and no services (see Module trees). |
| Hover | Written signature, doc comment, and inferred-type notes for declarations, locals, builtins, core methods, and imported symbols. Visibility (`PRIVATE`, `PUBLIC`, `EXPORT`), `GENERIC` and `WHERE` bounds, binding modes, `RETURNS` mode, `IMPLEMENT` receiver and trait, lambda `CAPTURE` lists, `SELECT` binding mode and type, and generic `OF` forms such as `Task OF T`, `Channel OF T`, and `JsonValue` variants are preserved. `typing::AnyType` resolves to its standard library declaration. An annotated declaration shows its annotations; builtin and custom annotation names hover with their declaration. |
| Definition | Across imports (whole-module, declaration, and `AS` alias bindings), `PUBLIC` and `EXPORT` re-exports, methods, fields, enumeration variants, named `END` names, and into standard library modules. Builtin functions, builtin types including `JsonValue`, and core methods have no source declaration, so definition returns null for them instead of inventing a location. |
| References and highlight | Semantic: occurrences resolve through scope, imports, and containers. Comments, strings, and shadowed bindings are never matches. |
| Rename | Workspace-wide `WorkspaceEdit` with per-document versions, with `prepareRename`. Invalid names and language-fixed names are rejected with an error. |
| Completion | Keywords, builtin functions and types with their generic forms, locals, parameters, and type parameters in the cursor scope only, top-level and imported declarations with their written signatures, module members after a bound module name (`alias::`), enumeration variants after a resolved type name, and fields, methods, and core methods for the receiver type after `.`. An unknown receiver completes nothing rather than every member in the file. Builtin and custom annotations complete inside an `ANNOTATIONS` block. |
| Signature help | Active parameter tracking inside a call, including generic functions, implement and trait methods without the `SELF` parameter, constructors, enumeration variant payloads, anonymous-function values with their captures, builtin functions, and core methods with receiver type parameters substituted. |
| Document and workspace symbols | Hierarchical outline per file with `IMPLEMENT` blocks and type parameters as children of their declaration; workspace search over the background index. |
| Semantic tokens | Full and range requests, classified from the token stream and symbol resolution. |
| Inlay hints | Parameter names at call sites and inferred types for bindings without an annotation. |
| Code actions | The checker's did-you-mean suggestion, visibility, mutability, and full type-annotation quickfixes, and importing an exported workspace symbol. When several declared modules export the unknown name, every candidate is offered as its own titled action, direct or qualified; no candidate is silently chosen. |
| Formatting | The canonical `freya fmt` layout as one whole-document edit. |

Synchronization is incremental with document versions.
Positions use UTF-8 when the client offers it in
`general.positionEncodings`, and UTF-16 otherwise, as the
protocol requires.

## Editor configuration

Neovim (0.11 or later):

```lua
vim.lsp.config("freya", {
  cmd = { "freya-lsp", "--stdio" },
  filetypes = { "freya" },
  root_markers = { "deps.frey", "build.frey", ".git" },
})
vim.lsp.enable("freya")
vim.filetype.add({ extension = { frey = "freya" } })
```

Helix, in `languages.toml`:

```toml
[language-server.freya-lsp]
command = "freya-lsp"
args = ["--stdio"]

[[language]]
name = "freya"
scope = "source.freya"
file-types = ["frey"]
roots = ["deps.frey", "build.frey"]
language-servers = ["freya-lsp"]
```

Emacs with Eglot:

```elisp
(add-to-list 'eglot-server-programs
             '(freya-mode . ("freya-lsp" "--stdio")))
```

VS Code uses the extension in `editors/vscode/`: syntax
highlighting, snippets, and FreyaLSP as its client. The
extension ships on stable and nightly channels. Stable
versions use an even minor number (`0.2.0`); nightly
prereleases use the following odd minor with a monotonic
build counter as the patch number (`0.3.1`, `0.3.2`),
because the Marketplace rejects prerelease version
suffixes. The minor number never rolls over into `1.0.0`:
after `0.98.x` comes `0.100.0`, and `1.0.0` is an explicit
stability decision. Extension nightlies are published
when the extension or the LSP protocol surface changes,
not on every Freya merge, and each is attached to an
immutable `vscode-nightly-v OF version` GitHub prerelease.
Extension `0.2.x` and `0.3.x` require FreyaLSP from
Freya `0.3.0` or a Freya nightly build dated 2026-12-22
or later. Install the stable extension from the
Marketplace, switch to the pre-release version there to
follow nightly builds, or install a `.vsix` asset from a
GitHub prerelease or a stable `vscode-v OF version` release.
Build from source with `npm ci && npm run package:stable`
or `npm run package:nightly` in that directory.

The server binary follows the same channels through the
`freya.channel` setting, also available as the **Freya:
Select Language Server Channel** command; unset, it
defaults from the extension build (odd minor nightly,
even minor stable). An explicit `freya.server.path`
overrides the channel. Otherwise the active channel path
(`freya.server.stablePath` or `freya.server.nightlyPath`)
is used when set, and an empty channel path discovers:
`freya-lsp` on the `PATH` for stable, the nightly install
under `$FREYA_HOME/nightly/bin/` or `~/.freya/nightly/bin/`
and `freya-lsp-nightly` on the `PATH` for nightly, then
common install locations and a `freya` binary launched as
`freya lsp`. A configured path that does not exist fails
the launch naming the setting, and no other binary is
used instead; clear the setting to return to discovery.
Point `freya.server.path` at a `freya` binary when only
that binary is installed, and it is launched as
`freya lsp`.
The same command works in Zed through a custom language
server entry in `settings.json`:

```json
{
  "lsp": {
    "freya-lsp": {
      "binary": { "path": "freya-lsp", "arguments": ["--stdio"] }
    }
  },
  "languages": {
    "Freya": { "language_servers": ["freya-lsp"] }
  }
}
```

## Options

Options are explicit, in `initializationOptions`, and can be
changed later with `workspace/didChangeConfiguration` under
the `freyaLsp` key:

```json
{
  "backgroundIndex": true,
  "inlayHints": { "parameterNames": true, "typeHints": true }
}
```

`backgroundIndex` scans the workspace folders for `.frey`
files on a thread pool so workspace symbols, references,
and rename cover files nobody opened. Files enter the
index as they are scanned, and rescanning unchanged files
reuses cached analysis. Open documents always shadow the
background entry for the same file. The scan skips `.git`,
`node_modules` and Bazel output directories,
and is bounded in file count and file size.

## Module trees

A file receives services only when it belongs to a module
tree, as in Rust, where a file outside every crate's `mod`
tree is detached. Inside a project, the tree is declared:
the target entries in the nearest `build.frey`, everything
they transitively import, and declared target inputs. A
project file no entry reaches -- including one declaring
its own `main` -- is detached. Without a `build.frey`, each
workspace file declaring `main` is a tree root and its
transitive imports are the tree; this needs the background
index, so with `backgroundIndex` off, or while the scan is
still running, linkage is unknown and services proceed
rather than guess. The `build.frey` file itself, standard
library modules, and installed package modules always receive
services.

A detached file publishes one error diagnostic, code
`E1901`, naming the remedy, and every service
request for it is refused: hover, definition, and
signature help return null; references, symbols, semantic
tokens, inlay hints, formatting, and code actions return
empty; completion returns no items; rename is an error.
Detached files are also excluded from workspace symbols,
references, and rename in other files. Linking is live:
importing the file from a tree member, declaring it a
target entry, or giving it a `main` outside a project
clears the diagnostic and resumes services, and removing
its last import detaches it again.

## Architecture

The server combines the two reference designs for language
servers, scaled to Freya: clangd's scheduling and index,
and rust-analyzer's incremental query model (Salsa).

A transport layer frames JSON-RPC strictly: one
`Content-Length`, decimal digits, bounded headers and
bodies, no resync after a protocol error. A reader thread
frames messages into an inbox so the dispatch thread can
see pipelined work, the way clangd's `TUScheduler` queues
per-file operations: consecutive `didChange` writes for one
file that are already queued coalesce into one analysis of
the latest version, superseded writes never build a
snapshot, and a `$/cancelRequest` that arrives before its
request answers that request with the cancellation error.
Reads dispatch in arrival order after the writes issued
before them, so a request always sees the latest document
version.

Analysis is a query database, not a pipeline. Inputs are
file texts -- open buffers, workspace files, standard
library modules -- set only from outside a query. Derived
queries are memoized: `syntax` (lex, parse, extract),
`signature` (a fingerprint of the public field surface: exported
names, kinds, parameter and return types, fields, variants,
re-exports), and `checked` (the loader and checker, with
the signatures of everything the file transitively imports
recorded as dependencies). Setting an input whose text is
unchanged advances nothing. When a query is asked again it
revalidates red-green: unchanged inputs verify green and
reuse the memo, changed inputs recompute. A recomputation
whose signature is unchanged -- an edit inside a function
body, a comment, a private helper -- backdates its
changed-at revision, so importers recorded against that
signature stay green and are not rechecked or republished.
Only a public-surface change rechecks open importers.
Inputs carry durability: open buffers are volatile,
standard library and installed package files are durable, and a memo
that read only durable inputs skips revalidation while no
durable input has changed, however many keystrokes land
elsewhere. Each snapshot is immutable -- tokens, symbols,
references, diagnostics, no compiler pointer escaping the
analysis layer -- so a stale snapshot can be read while a
newer version is analyzed. An open document's syntax
snapshot also retains its clean entry parse inside the
analysis layer, and the checked build of the same text
hands that tree to the loader instead of lexing and
parsing the entry file a second time; the loader compares
the supplied source byte for byte, so a parse retained
from a previous version is refused, and a parse with
diagnostics is never retained. The reachable module set
behind linkage is keyed by a linkage revision that only
an import change, a `main` appearing or disappearing, a
file entering or leaving the input set, or a wholesale
resolution invalidation advances, so a body edit does not
re-walk the import graph. Completion item lists are cached
the same way: candidates are collected as views into the
snapshot and the index, the exact candidate sequence is
fingerprinted, and the serialized items are reused behind
that fingerprint with the edit range spliced in per
request. A body edit that moved no candidate therefore
reuses the list, while a rename, a signature change, or an
overlay edit in an imported file changes the sequence and
misses at once.

Checking sees the editor's text, not the disk's. The
database inputs form a virtual filesystem overlay for the
module loader: an import resolves to the open buffer for
its path when there is one, including a module that exists
only as an unsaved buffer, and falls through to disk
otherwise. Overlay probes resolve through an index by
normalized path, maintained as inputs are set, rather
than scanning every input per probe.

The index is clangd's merged shape: a dynamic layer of
open documents, always fresh and shadowing everything,
over a background layer built by scanning the workspace on
a bounded thread pool. Each background file is published
as soon as it is indexed, syntax-only, through the same
query database, so a rescan of unchanged files reuses
memos instead of reparsing. Features query one merged view
and resolve names through scopes, imports, and containers,
never by text search. Watched-file events reload through
the hash-checked input path: an event for unchanged
content invalidates nothing, and a signature change on
disk rechecks open importers exactly like an edit.

The server is C++20 (`src/lsp/`, `.hxx` and `.cxx`, one
module directory per responsibility: `core`, `analysis`,
`query`, `index`, `features`, `server`) over the C core,
whose internal headers carry `extern "C"` guards. The
tier-2 armv7 and riscv64 cross builds have no C++
compiler in their toolchain, so `freya lsp` there reports
that the server is unavailable in that build and exits with
status 2; every other platform, including the musl and
FreeBSD tier-2 builds, runs the full server.

## Limits

- A receiver whose type cannot be determined from a declared
  or inferred type offers no member completion and no member
  definition, rather than guessing a same-named member of
  another type.
- Builtin functions, builtin types including `JsonValue`,
  builtin traits, and core methods hover, complete, take
  part in references and highlight, and give signature help,
  but they have no source declaration: definition returns
  null and rename is rejected as language-fixed.
  `typing::AnyType` and `typing::Convert` are ordinary
  standard library declarations and navigate normally.
- An `AUTO CAPTURE` anonymous function shows an inlay hint
  naming the bindings it captures, with `(shared cell)`
  after each `MUTABLE VALUE VARIABLE` capture, under the
  `typeHints` option. Capture-list names are references:
  hover, definition, references, and rename treat them as
  uses of the captured binding, and a variable holding an
  anonymous function hovers with its capture list.
- Type inference is deliberately shallow: literals, known
  calls, constructions, core-method results, channel and
  `SELECT` results, and simple operators. When it is
  unsure, it shows nothing instead of an invented type.

---

Previous: [Machine description and SIMD kernels](machine.md)
