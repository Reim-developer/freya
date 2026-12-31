import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import test from "node:test";

import { createHighlighter } from "shiki";

import { freyaGrammar, freyaLanguage } from "../index.mjs";

const SAMPLE = `COMMENT
\tDESCRIPTION
\tAdds two integers.
\t  END DESCRIPTION

\tEXAMPLE
\tprint(add(2, 3))
\t  END EXAMPLE

\tOUTPUT WITHOUT TRAILING NEWLINE
\t5
\t  END OUTPUT WITHOUT TRAILING NEWLINE
END COMMENT
ANNOTATIONS
\tmust_use(reason = "the point")
END
EXPORT GENERIC FUNCTION add(IMMUTABLE VALUE value: T) WHERE T: Ord RETURNS IMMUTABLE VALUE Maybe OF T:
\tMUTABLE VALUE VARIABLE result: T = value
\tBIND CHOOSE value WHEN value GREATER THAN 0 OTHERWISE value TO result
\tMUTABLE REFERENCE VARIABLE alias: T = result
\tIMMUTABLE VALUE VARIABLE empty: string = EMPTY STRING
\tRETURN Some(result)
END FUNCTION add

GENERIC IMPLEMENT Convert OF T FOR Box OF T WHERE T: Ord:
\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: Box OF T) RETURNS IMMUTABLE VALUE T:
\t\tRETURN SELF.value
\t  END FUNCTION convert
END IMPLEMENT Box

IMPLEMENT Show FOR ARRAY OF integer:
\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: ARRAY OF integer) RETURNS IMMUTABLE VALUE string:
\t\tRETURN "bare"
\t  END FUNCTION show
END IMPLEMENT ARRAY

IMPLEMENT Show FOR SHARED ARRAY OF integer:
\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SHARED ARRAY OF integer) RETURNS IMMUTABLE VALUE string:
\t\tRETURN "shared"
\t  END FUNCTION show
END IMPLEMENT ARRAY

GENERIC IMPLEMENT Show FOR Map OF K TO V WHERE K: Hash, V: typing::AnyType:
\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: Map OF K TO V) RETURNS IMMUTABLE VALUE string:
\t\tRETURN "map"
\t  END FUNCTION show
END IMPLEMENT Map

GENERIC IMPLEMENT Show FOR SHARED Set OF T WHERE T: Hash:
\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SHARED Set OF T) RETURNS IMMUTABLE VALUE string:
\t\tRETURN "set"
\t  END FUNCTION show
END IMPLEMENT Set

IMPLEMENT ARRAY OF integer:
\tPUBLIC FUNCTION tag(IMMUTABLE VALUE SELF: ARRAY OF integer) RETURNS IMMUTABLE VALUE integer:
\t\tRETURN 1
\t  END FUNCTION tag
END IMPLEMENT ARRAY

GENERIC IMPLEMENT SHARED Map OF K TO V WHERE K: Hash, V: typing::AnyType:
\tPUBLIC FUNCTION tag(IMMUTABLE VALUE SELF: SHARED Map OF K TO V) RETURNS IMMUTABLE VALUE integer:
\t\tRETURN 2
\t  END FUNCTION tag
END IMPLEMENT Map

PRIVATE FUNCTION limits() RETURNS IMMUTABLE VALUE void:
\tIMMUTABLE VALUE VARIABLE biggest: float = 1.7976931348623157e308
\tIMMUTABLE VALUE VARIABLE smallest: float = 5e-324
\tIMMUTABLE VALUE VARIABLE narrow: f32 = 2f32
\tIMMUTABLE VALUE VARIABLE scaled: f32 = 1.5e-3f32
\tIMMUTABLE VALUE VARIABLE count: u64 = 42u64
END FUNCTION limits

PRIVATE CLASS Counter:
\tPUBLIC MUTABLE VALUE FIELD count: integer = 0

\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE start: integer):
\t\tBIND start TO SELF.count
\t  END CONSTRUCTOR
END CLASS Counter
`;

async function tokenScopes() {
  const highlighter = await createHighlighter({
    themes: ["github-dark"],
    langs: [freyaLanguage],
  });
  const { tokens } = highlighter.codeToTokens(SAMPLE, {
    lang: "freya",
    theme: "github-dark",
    includeExplanation: true,
  });
  const scopes = new Map();
  for (const line of tokens) {
    for (const token of line) {
      const names = (token.explanation ?? []).flatMap((part) =>
        part.scopes.map((scope) => scope.scopeName),
      );
      if (!scopes.has(token.content)) {
        scopes.set(token.content, []);
      }
      scopes.get(token.content).push(names);
    }
  }
  return { highlighter, scopes };
}

function assertScope(scopes, content, scope) {
  const entries = scopes.get(content) ?? [];
  assert.ok(
    entries.some((names) => names.includes(scope)),
    `${JSON.stringify(content)} should carry ${scope}, got ` +
      JSON.stringify(entries),
  );
}

test("grammar copy matches the VS Code grammar", async () => {
  const vscode = JSON.parse(
    await readFile(
      new URL(
        "../../vscode/syntaxes/freya.tmLanguage.json",
        import.meta.url,
      ),
      "utf8",
    ),
  );
  assert.deepEqual(freyaGrammar, vscode);
  assert.equal(freyaLanguage.name, "freya");
  assert.equal(freyaLanguage.scopeName, "source.freya");
});

test("token scopes cover the current syntax", async () => {
  const { scopes } = await tokenScopes();
  assertScope(scopes, "COMMENT", "keyword.control.documentation.freya");
  assertScope(
    scopes,
    "DESCRIPTION",
    "keyword.control.documentation.section.freya",
  );
  assertScope(
    scopes,
    "EXAMPLE",
    "keyword.control.documentation.section.freya",
  );
  assertScope(
    scopes,
    "OUTPUT WITHOUT TRAILING NEWLINE",
    "keyword.control.documentation.section.freya",
  );
  assertScope(scopes, "\t5", "markup.raw.output.freya");
  assertScope(scopes, "ANNOTATIONS", "keyword.declaration.annotation.freya");
  assertScope(scopes, "must_use", "entity.name.function.annotation.freya");
  assertScope(scopes, "EXPORT", "keyword.declaration.freya");
  assertScope(scopes, "GENERIC", "keyword.declaration.freya");
  assertScope(scopes, "FUNCTION", "keyword.declaration.function.freya");
  assertScope(scopes, "add", "entity.name.function.freya");
  assertScope(scopes, "WHERE", "keyword.declaration.freya");
  assertScope(scopes, "Maybe", "support.type.builtin.freya");
  assertScope(scopes, "OF", "keyword.declaration.freya");
  assertScope(scopes, "IMMUTABLE VALUE", "keyword.declaration.freya");
  assertScope(scopes, "MUTABLE REFERENCE", "keyword.declaration.freya");
  assertScope(scopes, "BIND", "keyword.operator.assignment.freya");
  assertScope(scopes, "TO", "keyword.operator.assignment.freya");
  assertScope(scopes, "CHOOSE", "keyword.control.flow.freya");
  assertScope(scopes, "WHEN", "keyword.control.flow.freya");
  assertScope(scopes, "OTHERWISE", "keyword.control.flow.freya");
  assertScope(scopes, "EMPTY", "keyword.declaration.empty.freya");
  assertScope(scopes, "STRING", "support.type.builtin.freya");
  assertScope(scopes, "Some", "constant.language.variant.freya");
  assertScope(scopes, "END", "keyword.control.flow.freya");
  assertScope(scopes, "Convert", "entity.name.type.trait.freya");
  assertScope(scopes, "FOR", "keyword.control.freya");
  assertScope(scopes, "Box", "entity.name.type.freya");
  assertScope(scopes, "ARRAY", "entity.name.type.freya");
  assertScope(scopes, "SHARED ", "keyword.declaration.freya");
  assertScope(scopes, "Map", "entity.name.type.freya");
  assertScope(scopes, "Set", "entity.name.type.freya");
  assertScope(
    scopes,
    "1.7976931348623157e308",
    "constant.numeric.float.freya",
  );
  assertScope(scopes, "5e-324", "constant.numeric.float.freya");
  assertScope(scopes, "2f32", "constant.numeric.float.freya");
  assertScope(scopes, "1.5e-3f32", "constant.numeric.float.freya");
  assertScope(scopes, "42u64", "constant.numeric.integer.freya");
  assertScope(scopes, "CLASS", "keyword.declaration.freya");
  assertScope(scopes, "FIELD", "keyword.declaration.field.freya");
  assertScope(scopes, "CONSTRUCTOR", "keyword.declaration.freya");
});

test("shiki renders highlighted HTML", async () => {
  const { highlighter } = await tokenScopes();
  const html = highlighter.codeToHtml(SAMPLE, {
    lang: "freya",
    theme: "github-dark",
  });
  assert.match(html, /<pre class="shiki/);
  assert.match(html, /COMMENT/);
  assert.match(html, /OUTPUT/);
  assert.ok((html.match(/<span style=/g) ?? []).length > 20);
});
