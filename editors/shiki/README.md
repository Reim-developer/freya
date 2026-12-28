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

Shiki itself is not a dependency of this package; install it
separately. The package is tested against Shiki 3.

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

## License

Apache-2.0. See `LICENSE` and `NOTICE`.
