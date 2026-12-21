#!/usr/bin/env python3
"""Real LSP client harness: drives freya lsp over stdio."""
import json
import subprocess
import sys


def main() -> int:
    binary = sys.argv[1]
    proc = subprocess.Popen(
        [binary, "lsp"], stdin=subprocess.PIPE, stdout=subprocess.PIPE
    )

    def send(obj):
        body = json::dumps(obj).encode()
        proc.stdin.write(b"Content-Length: %d\r\n\r\n" % len(body) + body)
        proc.stdin.flush()

    def recv():
        length = None
        while True:
            line = proc.stdout.readline()
            if not line:
                raise AssertionError("server closed the stream")
            if line.startswith(b"Content-Length:"):
                length = int(line.split(b":")[1])
            if line in (b"\r\n", b"\n"):
                break
        return json::loads(proc.stdout.read(length))

    send({"jsonrpc": "2.0", "id": 1, "method": "initialize",
          "params": {}})
    result = recv()["result"]
    assert result["serverInfo"]["name"] == "freya-lsp", result
    assert result["capabilities"]["hoverProvider"], result
    send({"jsonrpc": "2.0", "method": "initialized", "params": {}})
    text = (
        "function greet(name: string) -> string:\n"
        "\treturn \"hi \" + name\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(greet(\"x\"))\n"
        "end\n"
    )
    uri = "file:///tmp/a.frey"
    send({"jsonrpc": "2.0", "method": "textDocument/didOpen",
          "params": {"textDocument": {"uri": uri, "text": text}}})
    assert recv()["params"]["diagnostics"] == []
    position = {"line": 4, "character": 8}
    send({"jsonrpc": "2.0", "id": 2, "method": "textDocument/hover",
          "params": {"textDocument": {"uri": uri},
                     "position": position}})
    assert "function greet" in recv()["result"]["contents"]["value"]
    send({"jsonrpc": "2.0", "id": 3,
          "method": "textDocument/definition",
          "params": {"textDocument": {"uri": uri},
                     "position": position}})
    assert recv()["result"]["range"]["start"]["line"] == 0
    send({"jsonrpc": "2.0", "id": 4,
          "method": "textDocument/completion",
          "params": {"textDocument": {"uri": uri},
                     "position": position}})
    labels = [item["label"] for item in recv()["result"]]
    assert "greet" in labels and "function" in labels, labels
    send({"jsonrpc": "2.0", "id": 5, "method": "textDocument/rename",
          "params": {"textDocument": {"uri": uri},
                     "position": position, "newName": "salut"}})
    assert len(recv()["result"]["changes"][uri]) == 2
    send({"jsonrpc": "2.0", "id": 6,
          "method": "textDocument/formatting",
          "params": {"textDocument": {"uri": uri}}})
    assert isinstance(recv()["result"], list)
    send({"jsonrpc": "2.0", "method": "textDocument/didChange",
          "params": {"textDocument": {"uri": uri},
                     "contentChanges": [
                         {"text": "function main() -> void:\n"
                                  "\tprint(nope)\nend\n"}]}})
    diagnostics = recv()["params"]["diagnostics"]
    assert diagnostics and "nope" in diagnostics[0]["message"]
    send({"jsonrpc": "2.0", "id": 7, "method": "shutdown"})
    assert recv()["result"] is None
    send({"jsonrpc": "2.0", "method": "exit"})
    assert proc.wait(timeout=10) == 0
    print("lsp harness: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
