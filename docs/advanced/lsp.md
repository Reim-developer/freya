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
| Diagnostics | The real loader and checker run on every open and change, including test blocks. A module file needs no `main`. Diagnostics in imported files are reported against those files, not the importer. |
| Hover | Signature, doc comment, and inferred-type notes for declarations, locals, builtins, and imported symbols. |
| Definition | Across imports, `pub use` re-exports, methods, fields, enum variants, and into standard library modules. |
| References and highlight | Semantic: occurrences resolve through scope, imports, and containers. Comments, strings, and shadowed bindings are never matches. |
| Rename | Workspace-wide `WorkspaceEdit` with per-document versions, with `prepareRename`. Invalid names and language-fixed names are rejected with an error. |
| Completion | Keywords, builtins, locals in scope, declarations, module members after `alias::`, and fields, methods, and core methods after `.`. |
| Signature help | Active parameter tracking inside a call. |
| Document and workspace symbols | Hierarchical outline per file; workspace search over the background index. |
| Semantic tokens | Full and range requests, classified from the token stream and symbol resolution. |
| Inlay hints | Parameter names at call sites and inferred types for bindings without an annotation. |
| Code actions | The checker's did-you-mean suggestion as a quickfix, and importing an exported workspace symbol. |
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
  root_markers = { "freya.toml", "build.frey", ".git" },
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
roots = ["freya.toml", "build.frey"]
language-servers = ["freya-lsp"]
```

Emacs with Eglot:

```elisp
(add-to-list 'eglot-server-programs
             '(freya-mode . ("freya-lsp" "--stdio")))
```

VS Code has no built-in generic LSP client; use a generic
LSP client extension and register the server for the
`freya` language with the command `freya-lsp --stdio`, or
run `freya lsp` when only the `freya` binary is installed.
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
files on a worker thread so workspace symbols, references,
and rename cover files nobody opened. Open documents always
shadow the background entry for the same file. The scan
skips `.git`, `vendor`, `node_modules`, and Bazel output
directories, and is bounded in file count and file size.

## Architecture

The server follows the clangd shape, scaled to Freya. A
transport layer frames JSON-RPC strictly: one
`Content-Length`, decimal digits, bounded headers and
bodies, no resync after a protocol error. A document store
tracks text, version, and a line index per open file. Each
document version is analyzed into an immutable snapshot:
tokens, extracted symbols and references, and checker
diagnostics, with no compiler pointer escaping the analysis
layer. Features consume snapshots and a merged index (open
documents over the background scan) and resolve names
through scopes, imports, and containers, never by text
search. Requests run in arrival order on the main thread,
so a request always sees the latest version; the only other
thread is the background scan. A `$/cancelRequest` for a
pipelined request is answered with the cancellation error
code when that request arrives.

The server is C++20 (`src/lsp/`, `.hxx` and `.cxx`) over the
C core, whose internal headers carry `extern "C"` guards.
The tier-2 armv7 and riscv64 cross builds have no C++
compiler in their toolchain, so `freya lsp` there reports
that the server is unavailable in that build and exits with
status 2; every other platform, including the musl and
FreeBSD tier-2 builds, runs the full server.

## Limits

- Names introduced only by macro expansion have no source
  occurrence to navigate to; the macro invocation itself
  resolves to its declaration.
- A receiver whose type cannot be determined from a declared
  or inferred local type completes from member names in the
  file, and definition may offer every declaration with that
  member name.
- Type inference for inlay hints is deliberately shallow:
  literals, known calls, struct literals, and simple
  operators. When it is unsure, it shows nothing.

---

Previous: [Machine description and SIMD kernels](machine.md)
