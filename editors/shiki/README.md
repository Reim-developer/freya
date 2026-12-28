# Freya grammar for Shiki

The Freya TextMate grammar packaged for
[Shiki](https://shiki.style) syntax highlighting in
TypeScript documentation tooling. The grammar is the same
`freya.tmLanguage.json` the VS Code extension ships; a test
asserts the two copies stay identical.

## Usage

```ts
import { createHighlighter } from "shiki";
import { freyaLanguage } from "freya-shiki-grammar";

const highlighter = await createHighlighter({
  themes: ["github-dark"],
  langs: [freyaLanguage],
});

const html = highlighter.codeToHtml(source, {
  lang: "freya",
  theme: "github-dark",
});
```

The raw grammar JSON is also exported for other TextMate
consumers:

```ts
import grammar from "freya-shiki-grammar/grammar.json" with { type: "json" };
```

This package lives in the Freya repository under
`editors/shiki` and is not published to npm; consume it from
the repository (for example as a workspace or file
dependency) until a published package exists.

## Documentation site

`mdbook-preprocessor.mjs` is the mdBook preprocessor that
highlights Freya code blocks on the Freya documentation site
at build time, with a light and a dark palette selected by
`theme/freya-highlight.css` in the repository root. The root
`book.toml` wires it up; building the book requires the
dependency installed once:

```sh
npm ci --prefix editors/shiki
mdbook build
```
