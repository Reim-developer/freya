import assert from "node:assert/strict";
import { existsSync, readFileSync } from "node:fs";
import test from "node:test";

// The VS Code surfaces (snippets and language configuration)
// are tested here because this suite is the editor test
// suite CI runs (the docs job runs `npm test` in
// editors/shiki); the VS Code package tests are not wired
// into CI yet. The grammar copies are covered by
// grammar.test.mjs in the same suite.

const vscode = new URL("../../vscode/", import.meta.url);
const readJson = (name) =>
  JSON.parse(readFileSync(new URL(name, vscode), "utf8"));

const snippets = readJson("snippets/freya.json");
const configuration = readJson("language-configuration.json");
const manifest = readJson("package.json");

function expand(body) {
  return body
    .join("\n")
    .replace(/\$\{(\d+):([^}]*)\}/g, "$2")
    .replace(/\$\{\d+\}/g, "")
    .replace(/\$\d+/g, "");
}

test("manifest contributes paths that exist", () => {
  const contributes = manifest.contributes;
  for (const grammar of contributes.grammars) {
    assert.ok(existsSync(new URL(grammar.path, vscode)), grammar.path);
    assert.equal(grammar.scopeName, "source.freya");
  }
  for (const snippet of contributes.snippets) {
    assert.ok(existsSync(new URL(snippet.path, vscode)), snippet.path);
  }
  for (const language of contributes.languages) {
    assert.ok(
      existsSync(new URL(language.configuration, vscode)),
      language.configuration,
    );
    assert.deepEqual(language.extensions, [".frey"]);
  }
});

test("snippets are valid and use current explicit syntax", () => {
  const prefixes = new Set();
  for (const [name, snippet] of Object.entries(snippets)) {
    assert.ok(snippet.prefix, `${name}: prefix`);
    assert.ok(!prefixes.has(snippet.prefix), `${name}: duplicate prefix`);
    prefixes.add(snippet.prefix);
    assert.ok(snippet.description, `${name}: description`);
    assert.ok(Array.isArray(snippet.body), `${name}: body lines`);
    const raw = snippet.body.join("\n");
    // Placeholder syntax: $n, ${n}, ${n:default}, at most one $0.
    assert.ok(
      !/\$(?!\d|\{\d+(?::[^}]*)?\})/.test(raw),
      `${name}: malformed placeholder in ${raw}`,
    );
    assert.ok(
      (raw.match(/\$0|\$\{0(?::[^}]*)?\}/g) ?? []).length <= 1,
      `${name}: more than one final tabstop`,
    );
    const text = expand(snippet.body);
    assert.ok(
      !/^\s*(function|structure|class|trait|if|for|while|match|return|variable)\b/m.test(
        text,
      ),
      `${name}: lowercase keyword in ${text}`,
    );
    for (const match of text.matchAll(/\b(VARIABLE|FIELD|CONSTANT)\b/g)) {
      const before = text.slice(0, match.index);
      assert.ok(
        /(?:VALUE|REFERENCE)\s+(?:SHADOW\s+)?$/.test(before),
        `${name}: ${match[1]} without a binding mode in ${text}`,
      );
    }
  }
  // The named declaration forms all have snippets.
  for (const prefix of [
    "property",
    "property setter",
    "annotation",
    "annotations",
    "trait",
    "while",
    "using",
    "channel",
    "spawn",
    "taskgroup",
    "dynamic",
    "otherwise",
  ]) {
    assert.ok(prefixes.has(prefix), `missing snippet prefix ${prefix}`);
  }
});

const OPENERS =
  /\b(FUNCTION|STRUCTURE|ENUMERATION|TRAIT|CLASS|IMPLEMENT|CONSTRUCTOR|PROPERTY|ANNOTATION|IF|ELSE IF|ELSE|WHILE|FOR|MATCH|SELECT|CASE|DEFAULT|USING|TEST|SETUP|TEARDOWN)\b/;
const NAMED_END = new Set([
  "FUNCTION",
  "STRUCTURE",
  "ENUMERATION",
  "TRAIT",
  "CLASS",
  "IMPLEMENT",
  "PROPERTY",
  "ANNOTATION",
]);

test("snippet bodies are canonical: tabs, straight END, blank groups", () => {
  for (const [name, snippet] of Object.entries(snippets)) {
    const lines = snippet.body;
    for (const line of lines) {
      assert.ok(!/^ /.test(line), `${name}: space indent in ${line}`);
      assert.ok(!/\s$/.test(line), `${name}: trailing space in ${line}`);
    }
    for (let i = 1; i < lines.length; i += 1) {
      assert.ok(
        !(lines[i] === "" && lines[i - 1] === ""),
        `${name}: consecutive blank lines`,
      );
    }
    const stack = [];
    let previousEnd = null;
    for (let i = 0; i < lines.length; i += 1) {
      const line = lines[i];
      if (line === "") {
        continue;
      }
      const indent = line.match(/^\t*/)[0].length;
      const text = line.slice(indent);
      if (previousEnd && text !== "$0" && !text.startsWith("END")) {
        assert.equal(
          lines[i - 1],
          "",
          `${name}: blank line after ${previousEnd} before ${text}`,
        );
      }
      previousEnd = null;
      if (text.startsWith("END")) {
        const opener = stack.pop();
        assert.ok(opener, `${name}: END without an opener: ${text}`);
        assert.equal(
          indent,
          opener.indent,
          `${name}: ${text} does not align with its opener`,
        );
        if (NAMED_END.has(opener.kind)) {
          assert.match(
            text,
            new RegExp(`^END ${opener.kind} \\S`),
            `${name}: named END form for ${opener.kind}`,
          );
        } else if (opener.kind === "CONSTRUCTOR") {
          assert.equal(text, "END CONSTRUCTOR", `${name}: constructor END`);
        } else if (
          ["COMMENT", "DESCRIPTION", "EXAMPLE", "OUTPUT"].includes(
            opener.kind,
          )
        ) {
          assert.equal(text, `END ${opener.kind}`, `${name}: section END`);
        } else {
          assert.equal(text, "END", `${name}: plain END for ${opener.kind}`);
        }
        if (!["ANNOTATIONS", "COMMENT"].includes(opener.kind)) {
          previousEnd = text;
        }
        continue;
      }
      const section = text.match(
        /^(COMMENT|ANNOTATIONS|DESCRIPTION|EXAMPLE|OUTPUT|RETURNS)$/,
      );
      const opener = section
        ? section[1]
        : text.endsWith(":") && OPENERS.test(text)
          ? text.match(OPENERS)[1]
          : null;
      if (opener === "CASE" || opener === "DEFAULT") {
        assert.equal(
          indent,
          stack.at(-1).indent + 1,
          `${name}: arm indent for ${text}`,
        );
      }
      if (opener === "ELSE" || opener === "ELSE IF") {
        assert.equal(
          indent,
          stack.at(-1).indent,
          `${name}: ELSE indent for ${text}`,
        );
      }
      if (opener) {
        stack.push({ kind: opener, indent });
      }
    }
    assert.deepEqual(stack, [], `${name}: unclosed blocks`);
  }
});

test("language configuration indents and folds current forms", () => {
  const increase = new RegExp(
    configuration.indentationRules.increaseIndentPattern,
  );
  const decrease = new RegExp(
    configuration.indentationRules.decreaseIndentPattern,
  );
  const foldStart = new RegExp(configuration.folding.markers.start);
  const foldEnd = new RegExp(configuration.folding.markers.end);
  for (const line of [
    "PUBLIC PROPERTY doubled: IMMUTABLE VALUE integer:",
    "PUBLIC PROPERTY doubled SET(IMMUTABLE VALUE value: integer):",
    "PUBLIC ANNOTATION Route(target = TYPE, retention = runtime, repeatable = FALSE):",
    "USING MUTABLE VALUE conn: Connection = open():",
    'TEST "forms" SKIP:',
    "\tIMMUTABLE VALUE VARIABLE f: Function() RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION () RETURNS IMMUTABLE VALUE integer:",
    "\tIMMUTABLE VALUE VARIABLE f: Function() RETURNS IMMUTABLE VALUE integer = ASYNCHRONOUS ANONYMOUS FUNCTION () RETURNS IMMUTABLE VALUE integer:",
    "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY",
    "ANNOTATIONS",
    "COMMENT",
    "\tOUTPUT WITHOUT TRAILING NEWLINE",
  ]) {
    assert.ok(increase.test(line), `no indent after ${line}`);
  }
  for (const line of [
    "\tEND PROPERTY doubled",
    "END ANNOTATION Route",
    "\tEND CONSTRUCTOR",
    "\tELSE:",
    "\t\tCASE None:",
    "\t\tDEFAULT:",
  ]) {
    assert.ok(decrease.test(line), `no dedent for ${line}`);
    assert.ok(foldEnd.test(line) || !line.includes("END"), line);
  }
  assert.ok(foldStart.test("ANNOTATIONS"));
  assert.ok(foldStart.test("\tOUTPUT WITHOUT TRAILING NEWLINE"));
  assert.ok(!foldStart.test("\tDESCRIPTION = 5"));
  // The dedent-while-typing rules from the formatter round
  // stay: indentOutdent before a closing keyword, and the
  // line after END keeps the END line's indent.
  const actions = configuration.onEnterRules.map(
    (rule) => rule.action.indent,
  );
  assert.deepEqual(actions, ["indentOutdent", "indent", "none", "outdent"]);
  assert.deepEqual(configuration.comments, {
    blockComment: ["/*", "*/"],
  });
});
