export interface FreyaTextMateGrammar {
  $schema?: string;
  name: string;
  scopeName: string;
  patterns: unknown[];
  repository: Record<string, unknown>;
}

export declare const freyaGrammar: FreyaTextMateGrammar;

export declare const freyaLanguage: FreyaTextMateGrammar & {
  displayName: string;
  aliases: string[];
};

export default freyaLanguage;
