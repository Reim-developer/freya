// Compile-time check that the documented usage typechecks
// against Shiki. Run with `npm run typecheck`; this file is
// not a runtime test and is not published.
import { createHighlighter } from "shiki";

import freyaLanguageDefault, {
  freyaGrammar,
  freyaLanguage,
} from "freya-shiki-grammar";
import grammar from "freya-shiki-grammar/grammar.json" with { type: "json" };

const highlighter = await createHighlighter({
  themes: ["github-dark"],
  langs: [freyaLanguage, freyaLanguageDefault],
});

export const html: string = highlighter.codeToHtml("RETURN 1", {
  lang: "freya",
  theme: "github-dark",
});
export const scopeName: string = freyaGrammar.scopeName;
export const grammarScopeName: string = grammar.scopeName;
export const languageName: "freya" = freyaLanguage.name;
