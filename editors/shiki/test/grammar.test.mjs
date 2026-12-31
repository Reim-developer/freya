import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import test from "node:test";

import { createHighlighter } from "shiki";

import { freyaGrammar, freyaLanguage } from "../index.mjs";

const SAMPLE = `COMMENT
\tDESCRIPTION
\tAdds two integers.
\tEND DESCRIPTION

\tEXAMPLE
\tprint(add(2, 3))
\tEND EXAMPLE

\tOUTPUT WITHOUT TRAILING NEWLINE
\t5
\tEND OUTPUT WITHOUT TRAILING NEWLINE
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
\tEND FUNCTION convert
END IMPLEMENT Box

IMPLEMENT Show FOR ARRAY OF integer:
\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: ARRAY OF integer) RETURNS IMMUTABLE VALUE string:
\t\tRETURN "bare"
\tEND FUNCTION show
END IMPLEMENT ARRAY

IMPLEMENT Show FOR SHARED ARRAY OF integer:
\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SHARED ARRAY OF integer) RETURNS IMMUTABLE VALUE string:
\t\tRETURN "shared"
\tEND FUNCTION show
END IMPLEMENT ARRAY

GENERIC IMPLEMENT Show FOR Map OF K TO V WHERE K: Hash, V: typing::AnyType:
\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: Map OF K TO V) RETURNS IMMUTABLE VALUE string:
\t\tRETURN "map"
\tEND FUNCTION show
END IMPLEMENT Map

GENERIC IMPLEMENT Show FOR SHARED Set OF T WHERE T: Hash:
\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SHARED Set OF T) RETURNS IMMUTABLE VALUE string:
\t\tRETURN "set"
\tEND FUNCTION show
END IMPLEMENT Set

IMPLEMENT ARRAY OF integer:
\tPUBLIC FUNCTION tag(IMMUTABLE VALUE SELF: ARRAY OF integer) RETURNS IMMUTABLE VALUE integer:
\t\tRETURN 1
\tEND FUNCTION tag
END IMPLEMENT ARRAY

GENERIC IMPLEMENT SHARED Map OF K TO V WHERE K: Hash, V: typing::AnyType:
\tPUBLIC FUNCTION tag(IMMUTABLE VALUE SELF: SHARED Map OF K TO V) RETURNS IMMUTABLE VALUE integer:
\t\tRETURN 2
\tEND FUNCTION tag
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
\tEND CONSTRUCTOR
END CLASS Counter

PUBLIC ANNOTATION Route(target = ARRAY TYPE, METHOD END, retention = runtime, repeatable = TRUE):
\tIMMUTABLE VALUE path: string
\tIMMUTABLE VALUE kind: name
END ANNOTATION Route

ANNOTATIONS
\tdeprecated::warning(since = "0.2.0")
\tAND REPRESENTATION(C)
\tAND Route(path = "/api")
END
PRIVATE CLASS Counter2:
\tPUBLIC MUTABLE VALUE FIELD n: integer = 0

\tPUBLIC PROPERTY doubled: IMMUTABLE VALUE integer:
\t\tRETURN SELF.n * 2
\tEND PROPERTY doubled

\tPUBLIC PROPERTY doubled SET(IMMUTABLE VALUE value: integer):
\t\tBIND value / 2 TO SELF.n
\tEND PROPERTY doubled
END CLASS Counter2

FROM std IMPORT typing
PUBLIC FROM crate::module IMPORT Name AS Alias

PRIVATE FUNCTION forms(IMMUTABLE VALUE xs: ARRAY OF integer) RETURNS IMMUTABLE VALUE void:
\tIMMUTABLE VALUE VARIABLE task: Task OF integer = spawn_task(work())
\tIMMUTABLE VALUE VARIABLE group: TaskGroup = NEW TaskGroup()
\tIMMUTABLE VALUE VARIABLE channel: Channel OF integer = NEW Channel OF integer(capacity: unbounded)
\tIMMUTABLE VALUE VARIABLE value: JsonValue = JsonValue::Object(EMPTY MAP OF string TO JsonValue)
\tIMMUTABLE VALUE VARIABLE span: range = 1..=5
\tIMMUTABLE VALUE VARIABLE raw: pointer = UNSAFE ffi::null()
\tIMMUTABLE VALUE VARIABLE handler: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = inc
\tIMMUTABLE VALUE VARIABLE bound: SHARED DYNAMIC typing::AnyType = xs AS SHARED DYNAMIC typing::AnyType
\tIMMUTABLE VALUE VARIABLE total: integer = 0
\tIMMUTABLE VALUE VARIABLE closure: Function() RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE total () RETURNS IMMUTABLE VALUE integer THEN total
\tprint(xs AT 0)
\tprint(-7 DIV 2)
\tprint(3 IN span)
\tprint(3 NOT IN span)
\tprint(total NOT EQUAL 1)
\tprint(total LESS THAN OR EQUAL 1)
\tprint(total GREATER THAN OR EQUAL 1)
\tprint(xs IDENTICAL TO xs)
\tprint(xs NOT IDENTICAL TO xs)
\tprint(fetch() OTHERWISE ERROR)
\tprint(maybe() OTHERWISE ABSENT)
\tprint("total {total} {{literal}}")
\tprint('x')
\tFOR IMMUTABLE VALUE item: integer IN xs:
\t\tprint(item)
\tEND
\tprint(abs(total) + min(total, 1) + max(total, 2))
END FUNCTION forms

PRIVATE FUNCTION invalid() RETURNS IMMUTABLE VALUE void:
\tprint(1 == 1)
\tprint(0x10)
\tprint(42i8)
END FUNCTION invalid

TEST "forms" SKIP:
\tassert(TRUE)
END

SELECT:
\tCASE AFTER(100):
\t\tDO NOTHING
\tEND

\tDEFAULT:
\t\tDO NOTHING
\tEND
END
`;

async function tokenScopes(grammar = freyaGrammar) {
  const highlighter = await createHighlighter({
    themes: ["github-dark"],
    langs: [{ ...grammar, name: "freya", scopeName: "source.freya", aliases: ["frey"] }],
  });
  const { tokens } = highlighter.codeToTokens(SAMPLE, {
    lang: "freya",
    theme: "github-dark",
    includeExplanation: true,
  });
  const scopes = new Map();
  for (const line of tokens) {
    for (const token of line) {
      for (const part of token.explanation ?? []) {
        const names = part.scopes.map((scope) => scope.scopeName);
        if (!scopes.has(part.content)) {
          scopes.set(part.content, []);
        }
        scopes.get(part.content).push(names);
      }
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

test("token scopes cover the current syntax in both grammar copies", async () => {
  const vscode = JSON.parse(
    await readFile(
      new URL("../../vscode/syntaxes/freya.tmLanguage.json", import.meta.url),
      "utf8",
    ),
  );
  for (const grammar of [freyaGrammar, vscode]) {
  const { highlighter, scopes } = await tokenScopes(grammar);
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
  assertScope(scopes, "WHERE", "keyword.declaration.generic.freya");
  assertScope(scopes, "Maybe", "support.type.builtin.freya");
  assertScope(scopes, "OF", "keyword.declaration.generic.freya");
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
  assertScope(scopes, "Convert", "support.type.builtin.freya");
  assertScope(scopes, "FOR", "keyword.control.flow.freya");
  assertScope(scopes, "Box", "entity.name.type.freya");
  assertScope(scopes, "ARRAY", "entity.name.type.freya");
  assertScope(scopes, "ARRAY", "keyword.declaration.freya");
  assertScope(scopes, "SHARED", "keyword.declaration.freya");
  assertScope(scopes, "DYNAMIC", "keyword.declaration.freya");
  assertScope(scopes, "Map", "support.type.builtin.freya");
  assertScope(scopes, "Set", "support.type.builtin.freya");
  assertScope(
    scopes,
    "1.7976931348623157e308",
    "constant.numeric.float.freya",
  );
  assertScope(scopes, "5e-324", "constant.numeric.float.freya");
  assertScope(scopes, "2f32", "constant.numeric.float.freya");
  assertScope(scopes, "1.5e-3f32", "constant.numeric.float.freya");
  assertScope(scopes, "42u64", "constant.numeric.integer.freya");
  assertScope(scopes, "CLASS", "keyword.declaration.type.freya");
  assertScope(scopes, "FIELD", "keyword.declaration.field.freya");
  assertScope(scopes, "CONSTRUCTOR", "keyword.declaration.constructor.freya");
  // Named END variants and annotation forms.
  assertScope(scopes, "PROPERTY", "keyword.declaration.property.freya");
  assertScope(scopes, "doubled", "variable.other.property.freya");
  assertScope(scopes, "SET", "keyword.declaration.property.freya");
  assertScope(scopes, "ANNOTATION", "keyword.declaration.annotation.freya");
  assertScope(scopes, "Route", "entity.name.type.annotation.freya");
  assertScope(scopes, "target", "variable.parameter.annotation.freya");
  assertScope(scopes, "METHOD", "constant.language.annotation-target.freya");
  assertScope(scopes, "retention", "variable.parameter.annotation.freya");
  assertScope(scopes, "runtime", "constant.language.annotation-value.freya");
  assertScope(scopes, "repeatable", "variable.parameter.annotation.freya");
  assertScope(scopes, "name", "support.type.builtin.freya");
  assertScope(scopes, "deprecated", "entity.name.namespace.freya");
  assertScope(scopes, "warning", "entity.name.function.annotation.freya");
  assertScope(scopes, "since", "variable.parameter.annotation.freya");
  assertScope(scopes, "REPRESENTATION", "entity.name.function.annotation.freya");
  assertScope(scopes, "C", "constant.language.annotation-value.freya");
  assertScope(scopes, "path", "variable.parameter.annotation.freya");
  assertScope(scopes, "AND", "keyword.operator.logical.freya");
  // Imports: module items are namespaces, declaration items types.
  assertScope(scopes, "typing", "entity.name.namespace.freya");
  assertScope(scopes, "Name", "entity.name.type.freya");
  assertScope(scopes, "Alias", "entity.name.type.freya");
  assertScope(scopes, "AS", "keyword.control.import.freya");
  // Word operators are single operator tokens.
  assertScope(scopes, "NOT EQUAL", "keyword.operator.comparison.freya");
  assertScope(scopes, "LESS THAN OR EQUAL", "keyword.operator.comparison.freya");
  assertScope(scopes, "GREATER THAN OR EQUAL", "keyword.operator.comparison.freya");
  assertScope(scopes, "IDENTICAL TO", "keyword.operator.comparison.freya");
  assertScope(scopes, "NOT IDENTICAL TO", "keyword.operator.comparison.freya");
  assertScope(scopes, "IN", "keyword.operator.comparison.freya");
  assertScope(scopes, "NOT IN", "keyword.operator.comparison.freya");
  assertScope(scopes, "IN", "keyword.control.flow.freya");
  assertScope(scopes, "DIV", "keyword.operator.arithmetic.freya");
  assertScope(scopes, "AT", "keyword.operator.index.freya");
  assertScope(scopes, "AS", "keyword.operator.conversion.freya");
  assertScope(scopes, "OTHERWISE ERROR", "keyword.operator.propagation.freya");
  assertScope(scopes, "OTHERWISE ABSENT", "keyword.operator.propagation.freya");
  assertScope(scopes, "..=", "keyword.operator.range.freya");
  assertScope(scopes, "::", "punctuation.separator.namespace.freya");
  assertScope(scopes, "==", "invalid.illegal.freya");
  assertScope(scopes, "0x10", "invalid.illegal.numeric.freya");
  assertScope(scopes, "42i8", "invalid.illegal.numeric.freya");
  // Type forms.
  assertScope(scopes, "Task", "support.type.builtin.freya");
  assertScope(scopes, "TaskGroup", "support.type.builtin.freya");
  assertScope(scopes, "Channel", "support.type.builtin.freya");
  assertScope(scopes, "capacity", "variable.parameter.freya");
  assertScope(scopes, "unbounded", "constant.language.freya");
  assertScope(scopes, "JsonValue", "support.type.builtin.freya");
  assertScope(scopes, "Object", "constant.language.variant.freya");
  assertScope(scopes, "MAP", "support.type.builtin.freya");
  assertScope(scopes, "TO", "keyword.declaration.generic.freya");
  assertScope(scopes, "range", "support.type.builtin.freya");
  assertScope(scopes, "pointer", "support.type.builtin.freya");
  assertScope(scopes, "Function", "support.type.builtin.freya");
  assertScope(scopes, "AnyType", "support.type.builtin.freya");
  assertScope(scopes, "total", "variable.parameter.freya");
  assertScope(scopes, "abs", "support.function.builtin.freya");
  assertScope(scopes, "min", "support.function.builtin.freya");
  assertScope(scopes, "max", "support.function.builtin.freya");
  assertScope(scopes, "{{", "constant.character.escape.interpolation.freya");
  assertScope(scopes, "'", "constant.character.freya");
  assertScope(scopes, "SKIP", "keyword.declaration.test.freya");
  assertScope(scopes, "SELECT", "keyword.control.flow.freya");
  assertScope(scopes, "AFTER", "keyword.control.flow.freya");
  assertScope(scopes, "DEFAULT", "keyword.control.flow.freya");
  highlighter.dispose();
  }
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
