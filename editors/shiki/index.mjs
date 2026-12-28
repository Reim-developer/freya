import grammar from "./freya.tmLanguage.json" with { type: "json" };

/** The Freya TextMate grammar, as a plain JSON object. */
export const freyaGrammar = grammar;

/**
 * A Shiki language registration for Freya. Pass it in the
 * `langs` array of `createHighlighter`, or to
 * `highlighter.loadLanguage`.
 */
export const freyaLanguage = {
  ...grammar,
  name: "freya",
  displayName: "Freya",
  aliases: ["frey"],
};

export default freyaLanguage;
