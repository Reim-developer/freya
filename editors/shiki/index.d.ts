/**
 * One TextMate grammar rule. The shape mirrors the raw
 * grammar JSON and is structurally compatible with the
 * rule type Shiki accepts, without depending on Shiki.
 */
export interface FreyaTextMateRule {
  include?: string;
  name?: string;
  contentName?: string;
  match?: string;
  captures?: Record<string, FreyaTextMateRule>;
  begin?: string;
  beginCaptures?: Record<string, FreyaTextMateRule>;
  end?: string;
  endCaptures?: Record<string, FreyaTextMateRule>;
  while?: string;
  whileCaptures?: Record<string, FreyaTextMateRule>;
  patterns?: FreyaTextMateRule[];
  repository?: Record<string, FreyaTextMateRule>;
  applyEndPatternLast?: boolean;
}

/** The Freya TextMate grammar, as a plain JSON object. */
export interface FreyaTextMateGrammar {
  $schema?: string;
  name: string;
  scopeName: string;
  patterns: FreyaTextMateRule[];
  repository: Record<string, FreyaTextMateRule>;
}

/** The raw Freya TextMate grammar. */
export declare const freyaGrammar: FreyaTextMateGrammar;

/**
 * A Shiki language registration for Freya. Pass it in the
 * `langs` array of `createHighlighter`, or to
 * `highlighter.loadLanguage`.
 */
export declare const freyaLanguage: Omit<
  FreyaTextMateGrammar,
  "name"
> & {
  name: "freya";
  displayName: "Freya";
  aliases: string[];
};

export default freyaLanguage;
