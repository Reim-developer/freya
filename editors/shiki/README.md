# Freya grammar for Shiki

The [Freya](https://github.com/Reim-developer/freya) TextMate
grammar packaged for [Shiki](https://shiki.style) syntax
highlighting in TypeScript documentation tooling. The grammar
is the same `freya.tmLanguage.json` the VS Code extension
ships; a test asserts the two copies stay identical.

The package version follows the Freya version whose syntax
the grammar highlights: version `0.3.0` of this package
highlights Freya `0.3.0` syntax.

## Install

```sh
npm install freya-shiki-grammar
```

The bundled mdBook preprocessor uses Shiki 3, which is a
package dependency. Install Shiki separately in projects
that import it directly:

```sh
npm install shiki
```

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

The language registers as `freya` with the alias `frey`.
`freyaGrammar` is the same grammar without the Shiki
registration fields, and the raw grammar JSON is also
exported for other TextMate consumers:

```ts
import grammar from "freya-shiki-grammar/grammar.json" with { type: "json" };
```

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

## License

Apache-2.0. See `LICENSE` and `NOTICE`.
