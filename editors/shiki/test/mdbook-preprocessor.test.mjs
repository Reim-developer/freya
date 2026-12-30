import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import test from "node:test";

import { createHighlighter } from "shiki";

import { freyaLanguage } from "../index.mjs";
import { highlightChapter } from "../mdbook-preprocessor.mjs";

const PREPROCESSOR = new URL("../mdbook-preprocessor.mjs", import.meta.url)
  .pathname;

function run(args, input = "") {
  return new Promise((resolve, reject) => {
    const child = spawn("node", [PREPROCESSOR, ...args]);
    let stdout = "";
    let stderr = "";
    child.stdout.on("data", (chunk) => (stdout += chunk));
    child.stderr.on("data", (chunk) => (stderr += chunk));
    child.on("error", reject);
    child.on("close", (code) =>
      code === 0
        ? resolve({ stdout })
        : reject(new Error(`exit ${code}: ${stderr}`)),
    );
    child.stdin.end(input);
  });
}

async function withHighlighter(fn) {
  const highlighter = await createHighlighter({
    themes: ["github-light", "github-dark"],
    langs: [freyaLanguage],
  });
  try {
    return await fn(highlighter);
  } finally {
    highlighter.dispose();
  }
}

test("checked-example fences highlight keywords, strings, types", async () => {
  await withHighlighter((highlighter) => {
    const chapter = [
      "# Hello",
      "",
      "```freya run",
      "PRIVATE FUNCTION greet(IMMUTABLE VALUE name: string) RETURNS IMMUTABLE VALUE void:",
      '    print("hello, " + name)',
      "END FUNCTION greet",
      "```",
      "",
      "Done.",
    ].join("\n");
    const out = highlightChapter(highlighter, chapter);
    assert.ok(!out.includes("```freya"), "fence is replaced");
    assert.ok(out.includes('class="shiki shiki-themes'), "shiki pre");
    assert.ok(out.includes("freya-code"), "theme CSS hook");
    assert.ok(out.includes('class="nohighlight"'), "hljs opt-out");
    assert.ok(out.includes("--shiki-light:"), "light palette");
    assert.ok(out.includes("--shiki-dark:"), "dark palette");
    // Keyword, string, and type tokens carry distinct colors.
    const colors = new Set(
      [...out.matchAll(/--shiki-light:(#[0-9a-fA-F]+)/g)].map(
        (match) => match[1].toLowerCase(),
      ),
    );
    assert.ok(colors.size >= 4, `token colors: ${[...colors]}`);
    assert.ok(out.includes("PRIVATE"));
    assert.ok(out.includes("hello, "));
    assert.ok(out.startsWith("# Hello"));
    assert.ok(out.endsWith("Done."));
  });
});

test("other fences and their contents pass through verbatim", async () => {
  await withHighlighter((highlighter) => {
    const chapter = [
      "```text",
      "```freya run",
      "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:",
      "```",
      "",
      "```sh",
      "freya run hello.frey",
      "```",
    ].join("\n");
    assert.equal(highlightChapter(highlighter, chapter), chapter);
  });
});

test("tilde fences, frey alias, and blank lines highlight", async () => {
  await withHighlighter((highlighter) => {
    const chapter = [
      "~~~frey",
      "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:",
      "",
      "    print(1)",
      "END FUNCTION main",
      "~~~",
    ].join("\n");
    const out = highlightChapter(highlighter, chapter);
    assert.ok(out.includes("freya-code"));
    // No blank line inside the HTML block, or CommonMark would
    // end the block early and leak the rest as Markdown.
    const html = out.trim();
    assert.ok(!html.includes("\n\n"), "no blank line in HTML block");
  });
});

test("unclosed fence passes through verbatim", async () => {
  await withHighlighter((highlighter) => {
    const chapter = "```freya run\nPRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:";
    assert.equal(highlightChapter(highlighter, chapter), chapter);
  });
});

test("preprocessor protocol: supports and book transform", async () => {
  await run(["supports", "html"]);
  await assert.rejects(run(["supports", "latex"]));

  const book = {
    sections: [
      {
        Chapter: {
          name: "Hello",
          content: "```freya check\nIMMUTABLE VALUE VARIABLE count: integer = 1\n```\n",
          number: [1],
          sub_items: [
            {
              Chapter: {
                name: "Nested",
                content: "```freya\nprint(count)\n```\n",
                number: [1, 1],
                sub_items: [],
                path: "nested.md",
                source_path: "nested.md",
                parent_names: ["Hello"],
              },
            },
          ],
          path: "hello.md",
          source_path: "hello.md",
          parent_names: [],
        },
      },
      "Separator",
    ],
    __non_exhaustive: null,
  };
  const context = { root: ".", config: {}, renderer: "html" };
  const { stdout } = await run([], JSON.stringify([context, book]));
  const out = JSON.parse(stdout);
  assert.ok(out.sections[0].Chapter.content.includes("freya-code"));
  assert.ok(
    out.sections[0].Chapter.sub_items[0].Chapter.content.includes(
      "freya-code",
    ),
  );
  assert.equal(out.sections[1], "Separator");
});
