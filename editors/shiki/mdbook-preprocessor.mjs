#!/usr/bin/env node
// mdBook preprocessor that syntax-highlights Freya code blocks
// with Shiki at book build time, using the same TextMate grammar
// the VS Code extension ships. mdBook's bundled highlight.js has
// no Freya language, so fenced blocks tagged `freya` (including
// the checked-example forms such as `freya run`) would otherwise
// render unhighlighted. Every other fenced block is left for
// highlight.js, and the Markdown sources stay plain fences.
//
// Wired up in the repository root book.toml:
//
//   [preprocessor.freya-highlight]
//   command = "node editors/shiki/mdbook-preprocessor.mjs"
//
// The `shiki` dependency must be installed first
// (`npm ci` in this directory). Highlighted blocks carry both a
// light and a dark theme as CSS variables; theme/
// freya-highlight.css selects between them by mdBook theme.

import { freyaLanguage } from "./index.mjs";

const FREYA_TAGS = new Set(["freya", "frey"]);

// A fence is leading spaces (a list item indents its
// fence to the item; a tab indent is an indented code
// block, not a fence), a run of at
// least three backticks or tildes, and an info string
// that does not contain the fence marker. The tag match
// is case-insensitive and accepts the frey alias, as
// Markdown renderers do; the repository documentation
// extractor is stricter and requires the canonical
// `freya` tag with a checking mode.
function fenceOpen(line) {
  const match = /^( *)(`{3,}|~{3,})(.*)$/.exec(
    line.replace(/\r$/, ""),
  );
  if (!match) {
    return null;
  }
  const [, indent, fence, rest] = match;
  if (rest.includes(fence[0])) {
    return null;
  }
  const info = rest.trim();
  return {
    indent,
    fence,
    tag: info.split(/\s+/, 1)[0].toLowerCase(),
  };
}

async function createFreyaHighlighter() {
  let shiki;
  try {
    shiki = await import("shiki");
  } catch {
    process.stderr.write(
      "mdbook-freya-highlight: the shiki package is not " +
        "installed; run `npm ci` in editors/shiki before " +
        "`mdbook build`.\n",
    );
    process.exit(1);
  }
  return shiki.createHighlighter({
    themes: ["github-light", "github-dark"],
    langs: [freyaLanguage],
  });
}

function highlightBlock(highlighter, code) {
  return highlighter.codeToHtml(code, {
    lang: "freya",
    themes: { light: "github-light", dark: "github-dark" },
    defaultColor: false,
    transformers: [
      {
        // mdBook runs highlight.js over every `pre code` node;
        // the nohighlight class makes it leave Shiki's spans
        // alone. The freya-code class scopes the theme CSS.
        pre(node) {
          this.addClassToHast(node, "freya-code");
        },
        code(node) {
          this.addClassToHast(node, "nohighlight");
        },
      },
    ],
  });
}

// Replace every fenced Freya block in one chapter with its
// highlighted HTML. Fences for other languages are copied
// verbatim, contents included, so a Freya fence shown inside an
// example block is not rewritten. An unclosed fence is copied
// verbatim as well.
export function highlightChapter(highlighter, content) {
  const lines = content.split("\n");
  const out = [];
  let i = 0;
  while (i < lines.length) {
    const open = fenceOpen(lines[i]);
    if (!open) {
      out.push(lines[i]);
      i += 1;
      continue;
    }
    const { indent, fence, tag } = open;
    const close = new RegExp(
      `^ *${fence[0]}{${fence.length},}[ \\t]*\\r?$`,
    );
    let end = i + 1;
    while (end < lines.length && !close.test(lines[end])) {
      end += 1;
    }
    if (end >= lines.length) {
      out.push(...lines.slice(i));
      break;
    }
    if (!FREYA_TAGS.has(tag)) {
      out.push(...lines.slice(i, end + 1));
    } else {
      const code = lines
        .slice(i + 1, end)
        .map((line) =>
          line
            .replace(/\r$/, "")
            .replace(new RegExp(`^ {0,${indent.length}}`), ""),
        )
        .join("\n");
      const html = highlightBlock(highlighter, code);
      out.push("");
      for (const htmlLine of html.split("\n")) {
        out.push(indent + htmlLine);
      }
      out.push("");
    }
    i = end + 1;
  }
  return out.join("\n");
}

function walkSections(highlighter, sections) {
  for (const section of sections) {
    const chapter = section?.Chapter;
    if (!chapter) {
      continue;
    }
    chapter.content = highlightChapter(highlighter, chapter.content);
    walkSections(highlighter, chapter.sub_items ?? []);
  }
}

async function main() {
  if (process.argv[2] === "supports") {
    process.exit(process.argv[3] === "html" ? 0 : 1);
  }
  const chunks = [];
  for await (const chunk of process.stdin) {
    chunks.push(chunk);
  }
  const [, book] = JSON.parse(Buffer.concat(chunks).toString("utf8"));
  const highlighter = await createFreyaHighlighter();
  try {
    walkSections(highlighter, book.sections);
  } finally {
    highlighter.dispose();
  }
  process.stdout.write(JSON.stringify(book));
}

if (import.meta.url === `file://${process.argv[1]}`) {
  await main();
}
