# Freya for Visual Studio Code

Syntax highlighting, snippets, and the FreyaLSP language
server for `.frey` files: diagnostics from the real Freya
checker, hover, go to definition, references, semantic
rename, completion, signature help, document and workspace
symbols, semantic tokens, inlay hints, code actions, and
formatting.

## Requirements

Install Freya so `freya-lsp` is on your `PATH`. The server
ships beside the `freya` binary in every distribution
archive. When only `freya` is installed, point the
extension at it instead:

```json
{
  "freya.server.path": "freya",
  "freya.server.args": ["lsp"]
}
```

## Settings

- `freya.server.path`: server binary, default `freya-lsp`.
- `freya.server.args`: server arguments, default
  `["--stdio"]`.
- `freya.backgroundIndex`: scan the workspace in the
  background so symbols, references, and rename cover
  unopened files. Default on.
- `freya.inlayHints.parameterNames`: parameter names at
  call sites. Default on.
- `freya.inlayHints.typeHints`: inferred types for bindings
  without an annotation. Default on.

Run **Freya: Restart Language Server** from the command
palette after changing the server path.

## Building from source

```sh
cd editors/vscode
npm install
npm run compile
npm run package
```

`npm run package` produces a `.vsix` that installs with
`code --install-extension freya-0.1.0.vsix`.
