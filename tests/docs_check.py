#!/usr/bin/env python3
"""Verify documentation examples and internal Markdown links.

Every fenced Freya block in README.md, CONTRIBUTING.md, and docs/
must declare how it is checked in its info string:

    ```freya run                 complete program; stdout must match
    // output:                   the "// output:" section at the end
    // hello                     of the block, one "// " line per
    ```                          output line

    ```freya check               declarations or a program that must
    ```                          type-check (an empty main is added
                                 when the block declares none)

    ```freya compile-error       must fail checking; the required
    // error: expected int       diagnostic substring is given by
    ```                          a "// error:" line

    ```freya runtime-error       must fail at runtime, likewise
    ```freya test                native tests that must pass;
                                 "// output-contains:" lines, when
                                 present, must appear in stdout

Multi-file examples use a group: companion blocks are marked
"freya file group=<name> file=<path>" and the single entry block
carries the same group plus its own file name.

The script also checks that internal Markdown links and anchors
resolve, that docs/SUMMARY.md (when present) lists every docs page,
that book pages carry Previous/Next navigation, and that repo prose
uses ASCII quotes and hyphens.
"""

import re
import subprocess
import sys
import tempfile
from pathlib import Path

FREYA = str(Path(sys.argv[1]).resolve())
ROOT = Path(sys.argv[2]).resolve()

MODES = {"run", "check", "compile-error", "runtime-error", "test", "file"}
FORBIDDEN = {
    "\u2018": "left single quote",
    "\u2019": "right single quote",
    "\u201c": "left double quote",
    "\u201d": "right double quote",
    "\u2013": "en dash",
    "\u2014": "em dash",
    "\u2026": "ellipsis character",
}

failures = []
counts = {"run": 0, "check": 0, "compile-error": 0,
          "runtime-error": 0, "test": 0, "file": 0}
links_checked = 0


def fail(where, message):
    failures.append(f"{where}: {message}")


def slug(heading):
    text = heading.strip().lower()
    text = re.sub(r"[^a-z0-9 _-]", "", text)
    return text.replace(" ", "-")


def anchors_of(path, cache={}):
    if path not in cache:
        seen = {}
        result = set()
        in_fence = False
        for line in path.read_text(encoding="utf-8").splitlines():
            if line.startswith("```"):
                in_fence = not in_fence
            elif not in_fence:
                match = re.match(r"#{1,6}\s+(.*)", line)
                if match:
                    base = slug(match.group(1))
                    index = seen.get(base, 0)
                    seen[base] = index + 1
                    result.add(base if index == 0 else f"{base}-{index}")
        cache[path] = result
    return cache[path]


class Example:
    def __init__(self, where, mode, options, lines):
        self.where = where
        self.mode = mode
        self.group = options.get("group")
        self.file = options.get("file")
        self.output = None
        self.error = None
        self.contains = []
        source = []
        in_output = False
        for line in lines:
            if line == "// output:":
                if self.output is not None:
                    fail(where, "duplicate // output: section")
                self.output = []
                in_output = True
            elif line == "// output: (none)":
                self.output = []
                in_output = False
            elif in_output:
                if line.startswith("// "):
                    self.output.append(line[3:])
                elif line == "//":
                    self.output.append("")
                else:
                    fail(where, "// output: section must end the block")
                    in_output = False
                    source.append(line)
            elif line.startswith("// error: "):
                self.error = line[len("// error: "):]
            elif line.startswith("// output-contains: "):
                self.contains.append(line[len("// output-contains: "):])
            else:
                source.append(line)
        self.source = "\n".join(source) + "\n"

    def validate(self):
        if self.mode == "run" and self.output is None:
            fail(self.where, "run example needs a // output: section")
        if self.mode in ("check", "compile-error", "file") \
                and self.output is not None:
            fail(self.where, f"{self.mode} example must not declare output")
        if self.mode in ("compile-error", "runtime-error") \
                and not self.error:
            fail(self.where, f"{self.mode} example needs a // error: line")
        if self.mode not in ("compile-error", "runtime-error") \
                and self.error:
            fail(self.where, "// error: only belongs in error examples")
        if self.mode != "test" and self.contains:
            fail(self.where, "// output-contains: only belongs in tests")
        if self.mode == "file" and not (self.group and self.file):
            fail(self.where, "file example needs group= and file=")
        if self.group and not self.file:
            fail(self.where, "grouped example needs file=")
        if self.file and not self.group:
            fail(self.where, "file= needs group=")
        if self.mode == "run" and "private function main(" not in self.source \
                and not re.search(r"^main\s*=", self.source, re.M):
            fail(self.where, "run example must declare function main")


def parse_markdown(path):
    """Return (examples, links) for one Markdown file."""
    examples = []
    links = []
    lines = path.read_text(encoding="utf-8").splitlines()
    for number, line in enumerate(lines, 1):
        for char, name in FORBIDDEN.items():
            if char in line:
                fail(f"{path.relative_to(ROOT)}:{number}",
                     f"non-ASCII {name} in repo prose")
    index = 0
    while index < len(lines):
        line = lines[index]
        if line.startswith("```"):
            info = line[3:].strip().split()
            start = index + 1
            body = []
            index += 1
            while index < len(lines) and not lines[index].startswith("```"):
                body.append(lines[index])
                index += 1
            if index >= len(lines):
                fail(f"{path.relative_to(ROOT)}:{start}", "unclosed fence")
            if info and info[0] == "freya":
                where = f"{path.relative_to(ROOT)}:{start}"
                if len(info) < 2 or info[1] not in MODES:
                    fail(where, "freya block must declare a mode: "
                         + ", ".join(sorted(MODES)))
                else:
                    options = {}
                    for token in info[2:]:
                        if "=" in token:
                            key, value = token.split("=", 1)
                            options[key] = value
                        else:
                            fail(where, f"unknown option {token!r}")
                    example = Example(where, info[1], options, body)
                    example.validate()
                    examples.append(example)
        else:
            for target in re.findall(r"\]\(([^)\s]+)\)", line):
                links.append((index + 1, target))
        index += 1
    return examples, links


def invoke(args, cwd):
    return subprocess.run([FREYA, *args], capture_output=True, text=True,
                          encoding="utf-8", errors="replace", timeout=15,
                          cwd=cwd)


def check_example(example, entry_path, cwd):
    counts[example.mode] += 1
    if example.mode == "run":
        result = invoke(["run", str(entry_path)], cwd)
        expected = "".join(line + "\n" for line in example.output or [])
        if result.returncode != 0 or result.stdout != expected:
            fail(example.where,
                 f"run rc={result.returncode} stdout={result.stdout!r} "
                 f"expected={expected!r} stderr={result.stderr!r}")
    elif example.mode == "check":
        result = invoke(["check", str(entry_path)], cwd)
        if result.returncode != 0:
            fail(example.where,
                 f"check rc={result.returncode} stderr={result.stderr!r}")
    elif example.mode == "compile-error":
        result = invoke(["check", str(entry_path)], cwd)
        if result.returncode != 1 or example.error not in result.stderr:
            fail(example.where,
                 f"compile-error rc={result.returncode} "
                 f"stderr={result.stderr!r} wanted {example.error!r}")
    elif example.mode == "runtime-error":
        result = invoke(["run", str(entry_path)], cwd)
        expected = "".join(line + "\n" for line in example.output or [])
        if result.returncode != 1 or example.error not in result.stderr \
                or (example.output is not None
                    and result.stdout != expected):
            fail(example.where,
                 f"runtime-error rc={result.returncode} "
                 f"stdout={result.stdout!r} stderr={result.stderr!r} "
                 f"wanted {example.error!r}")
    elif example.mode == "test":
        result = invoke(["test", str(entry_path)], cwd)
        missing = [text for text in example.contains
                   if text not in result.stdout]
        if result.returncode != 0 or missing:
            fail(example.where,
                 f"test rc={result.returncode} stdout={result.stdout!r} "
                 f"stderr={result.stderr!r} missing={missing!r}")


def main():
    global links_checked
    pages = [ROOT / "README.md"]
    if (ROOT / "CONTRIBUTING.md").exists():
        pages.append(ROOT / "CONTRIBUTING.md")
    docs = sorted((ROOT / "docs").rglob("*.md"))
    pages.extend(docs)

    examples = []
    for page in pages:
        found, links = parse_markdown(page)
        examples.extend(found)
        for number, target in links:
            if target.startswith(("http://", "https://", "mailto:")):
                continue
            links_checked += 1
            where = f"{page.relative_to(ROOT)}:{number}"
            path_part, _, anchor = target.partition("#")
            resolved = (page.parent / path_part).resolve() \
                if path_part else page.resolve()
            if path_part and not resolved.exists():
                fail(where, f"dead link {target!r}")
            elif anchor and resolved.suffix == ".md" \
                    and anchor not in anchors_of(resolved):
                fail(where, f"dead anchor {target!r}")

    summary = ROOT / "docs" / "SUMMARY.md"
    if summary.exists():
        _, summary_links = parse_markdown(summary)
        listed = {(summary.parent / target.partition("#")[0]).resolve()
                  for _, target in summary_links
                  if not target.startswith(("http://", "https://"))}
        for page in docs:
            if page.name == "SUMMARY.md":
                continue
            if page.resolve() not in listed:
                fail(str(page.relative_to(ROOT)),
                     "page is not listed in docs/SUMMARY.md")
            text = page.read_text(encoding="utf-8")
            if page.name != "README.md" and "Previous:" not in text \
                    and "Next:" not in text:
                fail(str(page.relative_to(ROOT)),
                     "book page has no Previous/Next navigation")

    groups = {}
    singles = []
    for example in examples:
        if example.group:
            groups.setdefault(example.group, []).append(example)
        else:
            singles.append(example)

    with tempfile.TemporaryDirectory() as directory:
        base = Path(directory)
        for number, example in enumerate(singles):
            source = example.source
            if example.mode in ("check", "compile-error") \
                    and "private function main(" not in source:
                source += "\nprivate function main() -> void:\nend\n"
            path = base / f"example-{number}.frey"
            path.write_text(source, encoding="utf-8")
            check_example(example, path, base)
        for name, members in sorted(groups.items()):
            entries = [m for m in members if m.mode != "file"]
            if len(entries) != 1:
                for member in members:
                    fail(member.where,
                         f"group {name!r} needs exactly one entry block")
                continue
            group_dir = base / f"group-{name}"
            group_dir.mkdir()
            for member in members:
                counts["file"] += 1 if member.mode == "file" else 0
                target = group_dir / member.file
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_text(member.source, encoding="utf-8")
            entry = entries[0]
            check_example(entry, group_dir / entry.file, group_dir)

    total = sum(counts.values())
    print(f"docs examples verified: {total} "
          f"({counts['run']} run, {counts['check']} check, "
          f"{counts['compile-error']} compile-error, "
          f"{counts['runtime-error']} runtime-error, "
          f"{counts['test']} test, {counts['file']} companion files); "
          f"{links_checked} internal links checked")
    if failures:
        for failure in failures:
            print(f"FAIL {failure}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
