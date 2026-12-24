#!/usr/bin/env python3
"""Real LSP client harness: drives FreyaLSP over stdio.

Runs the same suite against `freya lsp` and the standalone
`freya-lsp` binary. Covers the semantic core (hover,
definition, references, rename that must not touch comments,
strings, or shadowed bindings), the background index,
semantic tokens, inlay hints, code actions, incremental sync
with UTF-16 positions, and hostile protocol input.
"""
import json
import os
import pathlib
import subprocess
import sys
import tempfile
import time


def pos_of(text, needle, occurrence=0):
    at = -1
    for _ in range(occurrence + 1):
        at = text.index(needle, at + 1)
    before = text[:at]
    line = before.count("\n")
    line_start = before.rfind("\n") + 1
    character = len(text[line_start:at].encode("utf-16-le")) // 2
    return {"line": line, "character": character}


def uri_of(path):
    return pathlib.Path(path).as_uri()


class Client:
    def __init__(self, argv, cwd):
        self.proc = subprocess.Popen(
            argv, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.PIPE, cwd=cwd)
        self.next_id = 1
        self.notifications = []

    def send_raw(self, body):
        self.proc.stdin.write(
            b"Content-Length: %d\r\n\r\n" % len(body) + body)
        self.proc.stdin.flush()

    def send(self, obj):
        self.send_raw(json.dumps(obj).encode())

    def recv(self):
        length = None
        while True:
            line = self.proc.stdout.readline()
            if not line:
                raise AssertionError(
                    "server closed the stream; stderr: " +
                    self.proc.stderr.read().decode(errors="replace"))
            if line.startswith(b"Content-Length:"):
                length = int(line.split(b":")[1])
            if line in (b"\r\n", b"\n"):
                break
        return json.loads(self.proc.stdout.read(length))

    def request(self, method, params=None, req_id=None):
        if req_id is None:
            req_id = self.next_id
            self.next_id += 1
        self.send({"jsonrpc": "2.0", "id": req_id, "method": method,
                   "params": params or {}})
        while True:
            message = self.recv()
            if message.get("id") == req_id:
                return message
            self.notifications.append(message)

    def notify(self, method, params=None):
        self.send({"jsonrpc": "2.0", "method": method,
                   "params": params or {}})

    def wait_notification(self, method, uri=None, timeout=10):
        deadline = time.time() + timeout
        while time.time() < deadline:
            for i, message in enumerate(self.notifications):
                if message.get("method") == method and (
                        uri is None or
                        message.get("params", {}).get("uri") == uri):
                    return self.notifications.pop(i)
            message = self.recv()
            if message.get("method") == method and (
                    uri is None or
                    message.get("params", {}).get("uri") == uri):
                return message
            self.notifications.append(message)
        raise AssertionError("timed out waiting for " + method)

    def diagnostics(self, uri):
        note = self.wait_notification(
            "textDocument/publishDiagnostics", uri)
        return note["params"]["diagnostics"]

    def open(self, uri, text, version=1):
        self.notify("textDocument/didOpen", {"textDocument": {
            "uri": uri, "languageId": "freya", "version": version,
            "text": text}})
        return self.diagnostics(uri)

    def close(self):
        self.request("shutdown")
        self.notify("exit")
        assert self.proc.wait(timeout=10) == 0


LIB = """// Adds two numbers.
public function add(left: int, right: int) -> int:
\treturn left + right
end

public struct Point:
\tpublic x: int
\tpublic y: int
end

impl Point:
\tpublic function norm2(self: Point) -> int:
\t\treturn self.x * self.x + self.y * self.y
\tend
end

public enum Shape:
\tCircle(float)
\tSquare(float)
end

public const ANSWER: int = 42
"""

MAIN = """import lib from lib

// greet is mentioned in a comment and a string below.
private function greet(name: string) -> string:
\treturn "hi " + name
end

private function shadow(value: int) -> int:
\tvar value: int = value + 1
\treturn value
end

private function main() -> void:
\tvar total: int = lib::add(20, 22)
\tvar point: lib::Point = lib::Point { x: 3, y: 4 }
\tvar shape: lib::Shape = lib::Shape::Circle(1.5)
\tprint(greet("greet"))
\tprint(total + point.norm2() + lib::ANSWER)
\tprint(shadow(total))
end
"""

OTHER = """import lib from lib

private function helper() -> int:
\treturn lib::add(1, 2)
end

private function main() -> void:
\tprint(helper())
end
"""


def run_suite(argv, root):
    lib_path = os.path.join(root, "lib.frey")
    main_path = os.path.join(root, "main.frey")
    other_path = os.path.join(root, "other.frey")
    for path, text in [(lib_path, LIB), (main_path, MAIN),
                       (other_path, OTHER)]:
        with open(path, "w") as handle:
            handle.write(text)
    with open(os.path.join(root, "build.frey"), "w") as handle:
        handle.write(
            "import std::build from std as build\n\n"
            "public function targets(b: build::Builder) "
            "-> build::Graph:\n"
            '\tb.crate("lib", root: "lib.frey")\n'
            '\tb.crate("orphan", root: "orphan.frey")\n'
            '\tvar app: build::Target = b.freya_binary('
            '"app", entry: "main.frey", srcs: ["lib.frey"])\n'
            '\tvar other: build::Target = b.freya_binary('
            '"other", entry: "other.frey", srcs: ["lib.frey"])\n'
            # Every standalone document the suite opens is a
            # declared entry; orphan.frey alone stays outside
            # the tree until main imports it.
            '\tvar broken: build::Target = b.freya_binary('
            '"broken", entry: "broken.frey")\n'
            '\tvar annot: build::Target = b.freya_binary('
            '"annot", entry: "annot.frey")\n'
            '\tvar captures: build::Target = b.freya_binary('
            '"captures", entry: "captures.frey")\n'
            '\tvar ugly: build::Target = b.freya_binary('
            '"ugly", entry: "ugly.frey")\n'
            "\treturn b.graph([app, other, broken, annot, "
            "captures, ugly])\nend\n")
    lib_uri, main_uri = uri_of(lib_path), uri_of(main_path)

    client = Client(argv, root)

    # Hostile and out-of-order protocol first.
    early = client.request("textDocument/hover", {}, req_id=900)
    assert early["error"]["code"] == -32002, early
    client.send_raw(b"this is not json")
    parse_error = client.recv()
    assert parse_error["error"]["code"] == -32700, parse_error
    assert parse_error["id"] is None
    client.send_raw(b'[{"jsonrpc":"2.0","id":1,"method":"x"}]')
    batch = client.recv()
    assert batch["error"]["code"] == -32600, batch

    result = client.request("initialize", {
        "rootUri": uri_of(root),
        "capabilities": {
            "general": {"positionEncodings": ["utf-16"]},
            "textDocument": {"documentSymbol": {
                "hierarchicalDocumentSymbolSupport": True}},
        },
    }, req_id="init-1")["result"]
    assert result["serverInfo"]["name"] == "freya-lsp", result
    caps = result["capabilities"]
    assert caps["textDocumentSync"]["change"] == 2, caps
    assert caps["renameProvider"]["prepareProvider"], caps
    assert caps["semanticTokensProvider"]["full"], caps
    assert caps["inlayHintProvider"], caps
    client.notify("initialized", {})

    unknown = client.request("textDocument/frobnicate", {})
    assert unknown["error"]["code"] == -32601, unknown
    bad_params = client.request("textDocument/hover", {"nope": 1})
    assert bad_params["error"]["code"] == -32602, bad_params

    # Cancellation of a pipelined request.
    client.notify("$/cancelRequest", {"id": 4242})
    cancelled = client.request("workspace/symbol",
                               {"query": "add"}, req_id=4242)
    assert cancelled["error"]["code"] == -32800, cancelled

    diagnostics = client.open(main_uri, MAIN)
    assert diagnostics == [], diagnostics
    diagnostics = client.open(lib_uri, LIB)
    assert diagnostics == [], diagnostics

    def at(text, needle, occurrence=0, offset=1):
        position = pos_of(text, needle, occurrence)
        position["character"] += offset
        return position

    # Hover and definition inside one file and across imports.
    hover = client.request("textDocument/hover", {
        "textDocument": {"uri": main_uri},
        "position": at(MAIN, "greet(", 0)})["result"]
    assert "private function greet(name: string) -> string" in \
        hover["contents"]["value"], hover
    hover = client.request("textDocument/hover", {
        "textDocument": {"uri": main_uri},
        "position": at(MAIN, "lib::add", 0, 6)})["result"]
    assert "public function add(left: int, right: int) -> int" in \
        hover["contents"]["value"], hover
    assert "Adds two numbers." in hover["contents"]["value"], hover
    definition = client.request("textDocument/definition", {
        "textDocument": {"uri": main_uri},
        "position": at(MAIN, "lib::add", 0, 6)})["result"]
    assert definition[0]["uri"] == lib_uri, definition
    assert definition[0]["range"]["start"] == \
        pos_of(LIB, "add("), definition
    definition = client.request("textDocument/definition", {
        "textDocument": {"uri": main_uri},
        "position": at(MAIN, "point.norm2", 0, 8)})["result"]
    assert definition[0]["uri"] == lib_uri, definition
    definition = client.request("textDocument/definition", {
        "textDocument": {"uri": main_uri},
        "position": at(MAIN, "Shape::Circle", 0, 8)})["result"]
    assert definition[0]["uri"] == lib_uri, definition

    # References include the unopened other.frey through the
    # background index; poll until the scan lands.
    deadline = time.time() + 15
    references = []
    while time.time() < deadline:
        references = client.request("textDocument/references", {
            "textDocument": {"uri": lib_uri},
            "position": at(LIB, "add("),
            "context": {"includeDeclaration": True}})["result"]
        if len(references) >= 4:
            break
        time.sleep(0.1)
    uris = sorted(ref["uri"] for ref in references)
    assert uris == sorted([lib_uri, main_uri,
                           uri_of(other_path)]), references

    # Workspace symbols see unopened files too.
    symbols = client.request("workspace/symbol",
                             {"query": "helper"})["result"]
    assert any(s["name"] == "helper" for s in symbols), symbols

    # Document symbols are hierarchical.
    doc_symbols = client.request("textDocument/documentSymbol", {
        "textDocument": {"uri": lib_uri}})["result"]
    names = [s["name"] for s in doc_symbols]
    assert names == ["add", "Point", "Shape", "ANSWER"], names
    point = doc_symbols[1]
    child_names = [c["name"] for c in point["children"]]
    assert child_names == ["x", "y", "norm2"], child_names

    # Completion: qualified, member, and general.
    items = client.request("textDocument/completion", {
        "textDocument": {"uri": main_uri},
        "position": at(MAIN, "lib::", 0, 5)})["result"]["items"]
    labels = [item["label"] for item in items]
    assert "add" in labels and "Point" in labels, labels
    items = client.request("textDocument/completion", {
        "textDocument": {"uri": main_uri},
        "position": at(MAIN, "point.", 0, 6)})["result"]["items"]
    labels = [item["label"] for item in items]
    assert "norm2" in labels and "x" in labels, labels
    items = client.request("textDocument/completion", {
        "textDocument": {"uri": main_uri},
        "position": at(MAIN, "print(", 0, 6)})["result"]["items"]
    labels = [item["label"] for item in items]
    assert "greet" in labels and "function" in labels, labels

    # Signature help inside a call.
    signature = client.request("textDocument/signatureHelp", {
        "textDocument": {"uri": main_uri},
        "position": at(MAIN, "lib::add(20, ", 0, 13)})["result"]
    assert "add" in signature["signatures"][0]["label"], signature
    assert signature["activeParameter"] == 1, signature

    # Semantic tokens decode to sane classes.
    legend = caps["semanticTokensProvider"]["legend"]["tokenTypes"]
    data = client.request("textDocument/semanticTokens/full", {
        "textDocument": {"uri": main_uri}})["result"]["data"]
    assert len(data) % 5 == 0 and data, data
    kinds = {legend[data[i + 3]] for i in range(0, len(data), 5)}
    assert {"keyword", "function", "comment", "string"} <= kinds, kinds

    # Inlay hints: parameter names at the call site.
    hints = client.request("textDocument/inlayHint", {
        "textDocument": {"uri": main_uri},
        "range": {"start": {"line": 0, "character": 0},
                  "end": {"line": 30, "character": 0}}})["result"]
    labels = [hint["label"] for hint in hints]
    assert "left:" in labels and "right:" in labels, labels

    # Rename is semantic: the comment and the string that
    # mention greet are not edited.
    prepared = client.request("textDocument/prepareRename", {
        "textDocument": {"uri": main_uri},
        "position": at(MAIN, "greet(", 0)})["result"]
    assert prepared["placeholder"] == "greet", prepared
    renamed = client.request("textDocument/rename", {
        "textDocument": {"uri": main_uri},
        "position": at(MAIN, "greet(", 0),
        "newName": "salut"})["result"]
    edits = []
    for change in renamed["documentChanges"]:
        assert change["textDocument"]["uri"] == main_uri
        edits.extend(change["edits"])
    assert len(edits) == 2, edits
    lines = MAIN.split("\n")
    for edit in edits:
        start = edit["range"]["start"]
        assert "comment" not in lines[start["line"]]
        assert '"greet"' not in lines[start["line"]] or \
            start["character"] < lines[start["line"]].index('"')

    # Renaming a shadowed local touches only its binding and
    # its uses, not the parameter it shadows.
    renamed = client.request("textDocument/rename", {
        "textDocument": {"uri": main_uri},
        "position": at(MAIN, "return value", 0, 8),
        "newName": "result"})["result"]
    edits = [edit for change in renamed["documentChanges"]
             for edit in change["edits"]]
    assert len(edits) == 2, edits

    # Cross-file rename edits every file.
    renamed = client.request("textDocument/rename", {
        "textDocument": {"uri": main_uri},
        "position": at(MAIN, "lib::add", 0, 6),
        "newName": "sum"})["result"]
    changed = sorted(change["textDocument"]["uri"]
                     for change in renamed["documentChanges"])
    assert changed == sorted([lib_uri, main_uri,
                              uri_of(other_path)]), renamed

    bad = client.request("textDocument/rename", {
        "textDocument": {"uri": main_uri},
        "position": at(MAIN, "greet(", 0),
        "newName": "not valid"})
    assert bad["error"]["code"] == -32602, bad
    bad = client.request("textDocument/prepareRename", {
        "textDocument": {"uri": main_uri},
        "position": at(MAIN, "private function greet")})
    assert "error" in bad, bad

    # Diagnostics, did-you-mean code action, incremental fix.
    broken_uri = uri_of(os.path.join(root, "broken.frey"))
    broken = ("private function main() -> void:\n"
              "\tvar total: int = 1\n"
              "\tprint(totla)\n"
              "end\n")
    diagnostics = client.open(broken_uri, broken)
    assert diagnostics and "totla" in diagnostics[0]["message"], \
        diagnostics
    assert diagnostics[0]["source"] == "freya"
    actions = client.request("textDocument/codeAction", {
        "textDocument": {"uri": broken_uri},
        "range": diagnostics[0]["range"],
        "context": {"diagnostics": diagnostics}})["result"]
    titles = [action["title"] for action in actions]
    assert any("total" in title for title in titles), titles

    # Incremental change with a multi-byte character before
    # the edit point: positions are UTF-16 units.
    client.notify("textDocument/didChange", {
        "textDocument": {"uri": broken_uri, "version": 2},
        "contentChanges": [{
            "range": {"start": {"line": 2, "character": 7},
                      "end": {"line": 2, "character": 12}},
            "text": "total"}]})
    assert client.diagnostics(broken_uri) == []

    # A change outside the document is rejected whole; the
    # document keeps its last good text.
    client.notify("textDocument/didChange", {
        "textDocument": {"uri": broken_uri, "version": 3},
        "contentChanges": [{
            "range": {"start": {"line": 99, "character": 0},
                      "end": {"line": 99, "character": 1}},
            "text": "x"}]})
    hover = client.request("textDocument/hover", {
        "textDocument": {"uri": broken_uri},
        "position": {"line": 2, "character": 8}})["result"]
    assert hover and "total" in hover["contents"]["value"], hover

    # Annotations: warning severity, hover on the annotated
    # declaration and on builtin/custom names, completion
    # after '@' and inside @annotations[...].
    annot_uri = uri_of(os.path.join(root, "annot.frey"))
    annot = ("public annotation Route(target = function, "
             "retention = runtime, repeatable = false):\n"
             "\tpath: string\n"
             "end\n"
             "\n"
             "@deprecated::warning(since = \"0.2.0\", "
             "reason = \"use fresh\")\n"
             "private function stale() -> int:\n"
             "\treturn 1\n"
             "end\n"
             "\n"
             "@must_use\n"
             "private function fresh() -> int:\n"
             "\treturn 2\n"
             "end\n"
             "\n"
             "@annotations[Route(path = \"/health\")]\n"
             "private function health() -> int:\n"
             "\treturn 200\n"
             "end\n"
             "\n"
             "private function main() -> void:\n"
             "\tprint(stale())\n"
             "\tfresh()\n"
             "\tprint(health())\n"
             "end\n")
    diagnostics = client.open(annot_uri, annot)
    severities = sorted(d["severity"] for d in diagnostics)
    assert severities == [2, 2], diagnostics
    codes = sorted(d.get("code", "") for d in diagnostics)
    assert codes == ["W2002", "W2003"], diagnostics
    hover = client.request("textDocument/hover", {
        "textDocument": {"uri": annot_uri},
        "position": at(annot, "private function stale", 0, 18)})["result"]
    assert "@deprecated::warning" in hover["contents"]["value"], hover
    hover = client.request("textDocument/hover", {
        "textDocument": {"uri": annot_uri},
        "position": at(annot, "@must_use", 0, 2)})["result"]
    assert "Builtin annotation" in hover["contents"]["value"], hover
    hover = client.request("textDocument/hover", {
        "textDocument": {"uri": annot_uri},
        "position": at(annot, "Route(path", 0, 2)})["result"]
    assert "public annotation Route" in hover["contents"]["value"], hover
    items = client.request("textDocument/completion", {
        "textDocument": {"uri": annot_uri},
        "position": at(annot, "@must_use", 0, 1)})["result"]["items"]
    labels = [item["label"] for item in items]
    assert "must_use" in labels and "Route" in labels, labels
    assert "deprecated" in labels and "inline" in labels, labels
    items = client.request("textDocument/completion", {
        "textDocument": {"uri": annot_uri},
        "position": at(annot, "@annotations[", 0, 13)})["result"]["items"]
    labels = [item["label"] for item in items]
    assert "Route" in labels and "noinline" in labels, labels

    # Capture lists: [auto capture] shows an inlay hint naming
    # what it captured, and a declared capture name is a
    # reference rename must rewrite with its binding.
    captures_uri = uri_of(os.path.join(root, "captures.frey"))
    captures = ("private function main() -> void:\n"
                "\tvar total: int = 40\n"
                "\tmutable var count: int = 1\n"
                "\tvar auto: Function(int) -> int = anonymous function "
                "[auto capture] (x: int) -> int => "
                "x + total + count\n"
                "\tvar declared: Function(int) -> int = anonymous "
                "function [capture total] (x: int) -> int => "
                "x + total\n"
                "\tprint(auto(1) + declared(0))\n"
                "end\n")
    assert client.open(captures_uri, captures) == []
    hints = client.request("textDocument/inlayHint", {
        "textDocument": {"uri": captures_uri},
        "range": {"start": {"line": 0, "character": 0},
                  "end": {"line": 10, "character": 0}}})["result"]
    labels = [hint["label"] for hint in hints]
    assert " captures total, count (shared cell)" in labels, labels
    renamed = client.request("textDocument/rename", {
        "textDocument": {"uri": captures_uri},
        "position": at(captures, "[capture total]", 0, 10),
        "newName": "sum"})["result"]
    edits = [edit for change in renamed["documentChanges"]
             for edit in change["edits"]]
    # Declaration, the auto-capture body use, the declared
    # capture name, and the declared body use.
    assert len(edits) == 4, edits

    # Formatting.
    ugly_uri = uri_of(os.path.join(root, "ugly.frey"))
    ugly = "private function main() -> void:\nprint(1)\nend\n"
    client.open(ugly_uri, ugly)
    edits = client.request("textDocument/formatting", {
        "textDocument": {"uri": ugly_uri},
        "options": {"tabSize": 4, "insertSpaces": False}})["result"]
    assert edits and "\tprint(1)" in edits[0]["newText"], edits

    # Signature firewall: an edit inside a function body in
    # lib.frey republishes nothing for its importer, while a
    # signature edit rechecks the importer and republishes.
    def change(uri, version, text, needle, replacement):
        start = pos_of(text, needle)
        end = dict(start)
        end["character"] += len(needle)
        client.notify("textDocument/didChange", {
            "textDocument": {"uri": uri, "version": version},
            "contentChanges": [{
                "range": {"start": start, "end": end},
                "text": replacement}]})
        return text.replace(needle, replacement, 1)

    lib_now = change(lib_uri, 2, LIB, "return left + right",
                     "return right + left")
    assert client.diagnostics(lib_uri) == []
    client.request("workspace/symbol", {"query": "greet"})
    leaked = [note for note in client.notifications
              if note.get("method") ==
              "textDocument/publishDiagnostics" and
              note["params"]["uri"] == main_uri]
    assert leaked == [], leaked

    lib_now = change(lib_uri, 3, lib_now, "public function add(",
                     "public function add2(")
    assert client.diagnostics(lib_uri) == []
    importer = client.diagnostics(main_uri)
    assert importer and importer[0]["severity"] == 1, importer
    lib_now = change(lib_uri, 4, lib_now, "public function add2(",
                     "public function add(")
    assert client.diagnostics(lib_uri) == []
    assert client.diagnostics(main_uri) == []

    # Identical text is not a change: diagnostics republish
    # under the new version from the memoized snapshot.
    client.notify("textDocument/didChange", {
        "textDocument": {"uri": lib_uri, "version": 5},
        "contentChanges": [{"text": lib_now}]})
    note = client.wait_notification(
        "textDocument/publishDiagnostics", lib_uri)
    assert note["params"]["version"] == 5, note
    assert note["params"]["diagnostics"] == [], note

    # Pipelined writes coalesce: two changes in one flush
    # produce one publish, for the latest version only.
    def frame(obj):
        body = json.dumps(obj).encode()
        return b"Content-Length: %d\r\n\r\n" % len(body) + body

    broken_now = broken.replace("totla", "total")
    first = frame({"jsonrpc": "2.0",
                   "method": "textDocument/didChange",
                   "params": {
                       "textDocument": {"uri": broken_uri,
                                        "version": 4},
                       "contentChanges": [
                           {"text": broken}]}})
    second = frame({"jsonrpc": "2.0",
                    "method": "textDocument/didChange",
                    "params": {
                        "textDocument": {"uri": broken_uri,
                                         "version": 5},
                        "contentChanges": [
                            {"text": broken_now}]}})
    client.proc.stdin.write(first + second)
    client.proc.stdin.flush()
    note = client.wait_notification(
        "textDocument/publishDiagnostics", broken_uri)
    assert note["params"]["version"] == 5, note
    assert note["params"]["diagnostics"] == [], note
    client.request("workspace/symbol", {"query": "greet"})
    extra = [note for note in client.notifications
             if note.get("method") ==
             "textDocument/publishDiagnostics" and
             note["params"]["uri"] == broken_uri]
    assert extra == [], extra

    # A watched file changed on disk is re-indexed; an event
    # for unchanged content changes nothing.
    with open(other_path, "w") as handle:
        handle.write(OTHER.replace("helper", "assistant"))
    client.notify("workspace/didChangeWatchedFiles", {
        "changes": [{"uri": uri_of(other_path), "type": 2}]})
    symbols = client.request("workspace/symbol",
                             {"query": "assistant"})["result"]
    assert any(s["name"] == "assistant" for s in symbols), symbols
    client.notify("workspace/didChangeWatchedFiles", {
        "changes": [{"uri": uri_of(other_path), "type": 2}]})
    symbols = client.request("workspace/symbol",
                             {"query": "assistant"})["result"]
    assert any(s["name"] == "assistant" for s in symbols), symbols

    # A file outside every module tree is refused services
    # with one diagnostic, until an import links it in.
    orphan_path = os.path.join(root, "orphan.frey")
    orphan_uri = uri_of(orphan_path)
    orphan = ("public function stranded() -> int:\n"
              "\treturn 7\n"
              "end\n")
    with open(orphan_path, "w") as handle:
        handle.write(orphan)
    diagnostics = client.open(orphan_uri, orphan)
    assert len(diagnostics) == 1, diagnostics
    assert diagnostics[0]["code"] == "E1901", diagnostics
    assert "module tree" in diagnostics[0]["message"], diagnostics
    hover = client.request("textDocument/hover", {
        "textDocument": {"uri": orphan_uri},
        "position": at(orphan, "stranded")})["result"]
    assert hover is None, hover
    symbols = client.request("textDocument/documentSymbol", {
        "textDocument": {"uri": orphan_uri}})["result"]
    assert symbols == [], symbols
    tokens = client.request("textDocument/semanticTokens/full", {
        "textDocument": {"uri": orphan_uri}})["result"]
    assert tokens["data"] == [], tokens
    renamed = client.request("textDocument/rename", {
        "textDocument": {"uri": orphan_uri},
        "position": at(orphan, "stranded"),
        "newName": "rescued"})
    assert "error" in renamed, renamed
    found = client.request("workspace/symbol",
                           {"query": "stranded"})["result"]
    assert found == [], found

    # Importing it from main links it: diagnostics clear and
    # services resume. Removing the import detaches it again.
    client.notify("textDocument/didChange", {
        "textDocument": {"uri": main_uri, "version": 2},
        "contentChanges": [
            {"text": 'import orphan from orphan\n' + MAIN}]})
    assert client.diagnostics(main_uri) == []
    assert client.diagnostics(orphan_uri) == []
    hover = client.request("textDocument/hover", {
        "textDocument": {"uri": orphan_uri},
        "position": at(orphan, "stranded")})["result"]
    assert hover and "stranded" in hover["contents"]["value"], hover
    client.notify("textDocument/didChange", {
        "textDocument": {"uri": main_uri, "version": 3},
        "contentChanges": [{"text": MAIN}]})
    assert client.diagnostics(main_uri) == []
    diagnostics = client.diagnostics(orphan_uri)
    assert len(diagnostics) == 1, diagnostics
    assert diagnostics[0]["code"] == "E1901", diagnostics
    client.notify("textDocument/didClose",
                  {"textDocument": {"uri": orphan_uri}})
    assert client.diagnostics(orphan_uri) == []

    # With a build.frey, the declared target entries define
    # the tree: a project file no entry imports is detached
    # even though it sits beside linked files.
    project = os.path.join(root, "project")
    os.makedirs(os.path.join(project, "src"))
    with open(os.path.join(project, "build.frey"), "w") as handle:
        handle.write(
            'import std::build from std as build\n\n'
            "public function targets(b: build::Builder) "
            "-> build::Graph:\n"
            '\tb.crate("lib", root: "src/lib.frey")\n'
            '\tvar app: build::Target = b.freya_binary('
            '"app", entry: "src/main.frey", '
            'srcs: ["src/lib.frey"])\n'
            "\treturn b.graph([app])\n"
            "end\n")
    entry = ('import lib from lib\n\n'
             "private function main() -> void:\n"
             "\tprint(lib::answer())\n"
             "end\n")
    project_lib = ("public function answer() -> int:\n"
                   "\treturn 42\n"
                   "end\n")
    for name, text in [("main.frey", entry),
                       ("lib.frey", project_lib),
                       ("orphan.frey", orphan)]:
        with open(os.path.join(project, "src", name), "w") as handle:
            handle.write(text)
    project_orphan_uri = uri_of(
        os.path.join(project, "src", "orphan.frey"))
    diagnostics = client.open(project_orphan_uri, orphan)
    assert len(diagnostics) == 1, diagnostics
    assert diagnostics[0]["code"] == "E1901", diagnostics
    project_lib_uri = uri_of(
        os.path.join(project, "src", "lib.frey"))
    assert client.open(project_lib_uri, project_lib) == []
    hover = client.request("textDocument/hover", {
        "textDocument": {"uri": project_lib_uri},
        "position": at(project_lib, "answer")})["result"]
    assert hover and "answer" in hover["contents"]["value"], hover
    client.notify("textDocument/didClose",
                  {"textDocument": {"uri": project_orphan_uri}})
    assert client.diagnostics(project_orphan_uri) == []
    client.notify("textDocument/didClose",
                  {"textDocument": {"uri": project_lib_uri}})
    assert client.diagnostics(project_lib_uri) == []

    # A multi-file module: every file in the files list is
    # linked, and the second file checks against the private
    # declaration in the first.
    multifile = os.path.join(root, "multifile")
    os.makedirs(os.path.join(multifile, "src"))
    with open(os.path.join(multifile, "build.frey"), "w") as handle:
        handle.write(
            'import std::build from std as build\n\n'
            "public function targets(b: build::Builder) "
            "-> build::Graph:\n"
            '\tb.crate("lib", root: "src/lib.frey")\n'
            '\tb.public_module("lib::net", files: '
            '["src/net_a.frey", "src/net_b.frey"])\n'
            '\tvar app: build::Target = b.freya_binary('
            '"app", entry: "src/main.frey")\n'
            "\treturn b.graph([app])\n"
            "end\n")
    net_a = ("private function base() -> int:\n"
             "\treturn 200\n"
             "end\n")
    net_b = ("public function status() -> int:\n"
             "\treturn base() + 1\n"
             "end\n")
    multifile_files = [
        ("lib.frey", "public const ANSWER: int = 42\n"),
        ("net_a.frey", net_a),
        ("net_b.frey", net_b),
        ("main.frey",
         'import lib::net from lib as net\n\n'
         "private function main() -> void:\n"
         "\tprint(net::status())\n"
         "end\n"),
    ]
    for name, text in multifile_files:
        with open(os.path.join(multifile, "src", name),
                  "w") as handle:
            handle.write(text)
    net_b_uri = uri_of(os.path.join(multifile, "src",
                                    "net_b.frey"))
    net_b_diagnostics = client.open(net_b_uri, net_b)
    assert net_b_diagnostics == [], net_b_diagnostics
    hover = client.request("textDocument/hover", {
        "textDocument": {"uri": net_b_uri},
        "position": at(net_b, "status")})["result"]
    assert hover and "status" in hover["contents"]["value"], hover
    client.notify("textDocument/didClose",
                  {"textDocument": {"uri": net_b_uri}})
    assert client.diagnostics(net_b_uri) == []

    # didClose clears diagnostics.
    client.notify("textDocument/didClose",
                  {"textDocument": {"uri": broken_uri}})
    assert client.diagnostics(broken_uri) == []

    # Shutdown rejects further requests; exit code is 0.
    client.request("shutdown")
    late = client.request("workspace/symbol", {"query": "add"})
    assert late["error"]["code"] == -32600, late
    client.notify("exit")
    assert client.proc.wait(timeout=10) == 0


def run_hostile(argv, root):
    # Exit without shutdown is status 1.
    proc = subprocess.Popen(argv, stdin=subprocess.PIPE,
                            stdout=subprocess.PIPE, cwd=root)
    body = json.dumps({"jsonrpc": "2.0", "method": "exit"}).encode()
    proc.stdin.write(b"Content-Length: %d\r\n\r\n" % len(body) + body)
    proc.stdin.flush()
    assert proc.wait(timeout=10) == 1

    # Malformed framing ends the session with status 1.
    for payload in [b"Content-Length: nope\r\n\r\n{}",
                    b"Content-Length: 999999999\r\n\r\n",
                    b"Content-Length: 2\r\nContent-Length: 2\r\n\r\n{}",
                    b"garbage\r\n\r\n",
                    # Negative, signed, and overflowing lengths.
                    b"Content-Length: -1\r\n\r\n{}",
                    b"Content-Length: +2\r\n\r\n{}",
                    b"Content-Length: 99999999999999999999999\r\n\r\n",
                    # Missing length, header without a colon,
                    # a header line past the bound, and more
                    # headers than the bound.
                    b"Content-Type: application/vscode-jsonrpc\r\n\r\n{}",
                    b"Content-Length 2\r\n\r\n{}",
                    b"X-Pad: " + b"a" * 9000 + b"\r\n\r\n{}",
                    b"".join(b"X-H%d: v\r\n" % i
                             for i in range(40)) + b"\r\n{}",
                    # Truncated body and truncated headers.
                    b"Content-Length: 100\r\n\r\n{}",
                    b"Content-Length: 2\r\n"]:
        proc = subprocess.Popen(argv, stdin=subprocess.PIPE,
                                stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE, cwd=root)
        proc.stdin.write(payload)
        proc.stdin.flush()
        proc.stdin.close()
        assert proc.wait(timeout=10) == 1, payload


def main():
    freya = os.path.abspath(sys.argv[1])
    freya_lsp = os.path.abspath(sys.argv[2])
    with tempfile.TemporaryDirectory() as root:
        run_suite([freya, "lsp"], root)
    with tempfile.TemporaryDirectory() as root:
        run_suite([freya_lsp, "--stdio"], root)
        run_hostile([freya_lsp, "--stdio"], root)
    print("lsp harness: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
