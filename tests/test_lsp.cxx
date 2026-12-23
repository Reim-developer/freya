#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE 1
#endif

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#if defined(_WIN32)
#include <direct.h>
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "lsp/server/server.hxx"

/* In-process LSP session test. The Python harness drives
   the shipped binaries over stdio; this test drives the
   same Server class directly over tmpfiles, so the server,
   features, analysis, index, and core layers are exercised
   by a unit test (and therefore by coverage and the
   sanitizer configurations) rather than only through a
   subprocess. Assertions check protocol structure -- ids,
   error codes, result presence -- never diagnostic wording.
   The session mirrors the harness: hostile and out-of-order
   input first, then a full feature sweep over a two-file
   workspace, edits, and shutdown. */

static int failures = 0;

static void check(bool condition, const char *label) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", label);
        failures++;
    } else {
        std::fprintf(stderr, "ok: %s\n", label);
    }
}

static bool contains(const std::string &text, const char *needle) {
    return text.find(needle) != std::string::npos;
}

static std::string json_escape(const std::string &text) {
    std::string out;
    for (char c : text) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\t': out += "\\t"; break;
        default: out += c; break;
        }
    }
    return out;
}

static void frame(std::FILE *in, const std::string &body) {
    std::fprintf(in, "Content-Length: %zu\r\n\r\n%s", body.size(),
                 body.c_str());
}

static const char *LIB =
    "// Adds two numbers.\n"
    "public function add(left: int, right: int) -> int:\n"
    "\treturn left + right\n"
    "end\n"
    "\n"
    "public struct Point:\n"
    "\tpublic x: int\n"
    "\tpublic y: int\n"
    "end\n"
    "\n"
    "impl Point:\n"
    "\tpublic function norm2(self: Point) -> int:\n"
    "\t\treturn self.x * self.x + self.y * self.y\n"
    "\tend\n"
    "end\n"
    "\n"
    "public const ANSWER: int = 42\n";

static const char *MAIN =
    "import \"lib\" as lib\n"
    "\n"
    "private function greet(name: string) -> string:\n"
    "\treturn \"hi \" + name\n"
    "end\n"
    "\n"
    "private function main() -> void:\n"
    "\tvar total: int = lib::add(20, 22)\n"
    "\tvar point: lib::Point = lib::Point { x: 3, y: 4 }\n"
    "\tprint(greet(\"greet\"))\n"
    "\tprint(total + point.norm2() + lib::ANSWER)\n"
    "end\n";

static bool write_file(const std::string &path, const char *text) {
    std::FILE *file = std::fopen(path.c_str(), "wb");
    if (file == nullptr) return false;
    bool ok = std::fputs(text, file) >= 0;
    return std::fclose(file) == 0 && ok;
}

int main() {
    char directory[512];
#if defined(_WIN32)
    std::snprintf(directory, sizeof directory,
                  "freya-lsp-test-%lu",
                  (unsigned long)GetCurrentProcessId());
    if (_mkdir(directory) != 0) return 1;
    char absolute[MAX_PATH];
    if (_fullpath(absolute, directory, sizeof absolute) ==
        nullptr) {
        return 1;
    }
    std::string root = absolute;
    for (char &c : root) {
        if (c == '\\') c = '/';
    }
#else
    std::snprintf(directory, sizeof directory,
                  "freya-lsp-test-XXXXXX");
    if (mkdtemp(directory) == nullptr) return 1;
    char absolute[4096];
    if (realpath(directory, absolute) == nullptr) return 1;
    std::string root = absolute;
#endif
    check(write_file(root + "/lib.frey", LIB), "write lib.frey");
    check(write_file(root + "/main.frey", MAIN), "write main.frey");
    std::string root_uri = "file://" + root;
    std::string main_uri = root_uri + "/main.frey";
    std::string lib_uri = root_uri + "/lib.frey";

    std::FILE *in = std::tmpfile();
    std::FILE *out = std::tmpfile();
    std::FILE *err = std::tmpfile();
    if (in == nullptr || out == nullptr || err == nullptr) {
        return 1;
    }

    /* Hostile and out-of-order protocol first. */
    frame(in, "{\"jsonrpc\":\"2.0\",\"id\":900,\"method\":"
              "\"textDocument/hover\",\"params\":{}}");
    frame(in, "this is not json");
    frame(in, "[{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"x\"}]");
    frame(in, "{\"jsonrpc\":\"2.0\",\"id\":\"init-1\",\"method\":"
              "\"initialize\",\"params\":{\"rootUri\":\"" +
                  root_uri +
                  "\",\"capabilities\":{\"general\":"
                  "{\"positionEncodings\":[\"utf-16\"]},"
                  "\"textDocument\":{\"documentSymbol\":"
                  "{\"hierarchicalDocumentSymbolSupport\":true}}}}}");
    frame(in, "{\"jsonrpc\":\"2.0\",\"method\":\"initialized\","
              "\"params\":{}}");
    frame(in, "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":"
              "\"textDocument/frobnicate\",\"params\":{}}");
    frame(in, "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":"
              "\"textDocument/hover\",\"params\":{\"nope\":1}}");

    auto open_doc = [&](const std::string &uri,
                        const char *text) {
        frame(in,
              "{\"jsonrpc\":\"2.0\",\"method\":"
              "\"textDocument/didOpen\",\"params\":"
              "{\"textDocument\":{\"uri\":\"" +
                  uri +
                  "\",\"languageId\":\"freya\",\"version\":1,"
                  "\"text\":\"" +
                  json_escape(text) + "\"}}}");
    };
    open_doc(main_uri, MAIN);
    open_doc(lib_uri, LIB);

    auto request = [&](int id, const char *method,
                       const std::string &params) {
        frame(in, "{\"jsonrpc\":\"2.0\",\"id\":" +
                      std::to_string(id) + ",\"method\":\"" +
                      method + "\",\"params\":" + params + "}");
    };
    auto at = [&](const std::string &uri, int line,
                  int character) {
        return "{\"textDocument\":{\"uri\":\"" + uri +
               "\"},\"position\":{\"line\":" +
               std::to_string(line) + ",\"character\":" +
               std::to_string(character) + "}}";
    };
    /* MAIN line 7 (0-based): var total = lib::add(20, 22) */
    request(10, "textDocument/hover", at(main_uri, 7, 24));
    request(11, "textDocument/definition", at(main_uri, 7, 24));
    request(12, "textDocument/references",
            "{\"textDocument\":{\"uri\":\"" + main_uri +
                "\"},\"position\":{\"line\":7,\"character\":24},"
                "\"context\":{\"includeDeclaration\":true}}");
    request(13, "workspace/symbol", "{\"query\":\"add\"}");
    request(14, "textDocument/documentSymbol",
            "{\"textDocument\":{\"uri\":\"" + main_uri + "\"}}");
    request(15, "textDocument/completion", at(main_uri, 10, 8));
    request(16, "textDocument/signatureHelp", at(main_uri, 7, 27));
    request(17, "textDocument/semanticTokens/full",
            "{\"textDocument\":{\"uri\":\"" + main_uri + "\"}}");
    request(18, "textDocument/inlayHint",
            "{\"textDocument\":{\"uri\":\"" + main_uri +
                "\"},\"range\":{\"start\":{\"line\":0,"
                "\"character\":0},\"end\":{\"line\":12,"
                "\"character\":0}}}");
    request(19, "textDocument/prepareRename", at(main_uri, 2, 10));
    request(20, "textDocument/rename",
            "{\"textDocument\":{\"uri\":\"" + main_uri +
                "\"},\"position\":{\"line\":2,\"character\":10},"
                "\"newName\":\"salute\"}");
    request(21, "textDocument/codeAction",
            "{\"textDocument\":{\"uri\":\"" + main_uri +
                "\"},\"range\":{\"start\":{\"line\":0,"
                "\"character\":0},\"end\":{\"line\":0,"
                "\"character\":0}},\"context\":"
                "{\"diagnostics\":[]}}");
    request(22, "textDocument/formatting",
            "{\"textDocument\":{\"uri\":\"" + main_uri +
                "\"},\"options\":{\"tabSize\":4,"
                "\"insertSpaces\":false}}");
    request(23, "textDocument/documentHighlight",
            at(main_uri, 7, 24));
    request(24, "textDocument/foldingRange",
            "{\"textDocument\":{\"uri\":\"" + main_uri + "\"}}");
    request(25, "textDocument/selectionRange",
            "{\"textDocument\":{\"uri\":\"" + main_uri +
                "\"},\"positions\":[{\"line\":7,"
                "\"character\":24}]}");

    /* An edit that breaks the file, then one that fixes it:
       diagnostics publish both ways. */
    frame(in, "{\"jsonrpc\":\"2.0\",\"method\":"
              "\"textDocument/didChange\",\"params\":"
              "{\"textDocument\":{\"uri\":\"" +
                  main_uri +
                  "\",\"version\":2},\"contentChanges\":"
                  "[{\"text\":\"" +
                  json_escape(std::string(MAIN) +
                              "\nprivate function broken(:\n") +
                  "\"}]}}");
    frame(in, "{\"jsonrpc\":\"2.0\",\"method\":"
              "\"textDocument/didChange\",\"params\":"
              "{\"textDocument\":{\"uri\":\"" +
                  main_uri +
                  "\",\"version\":3},\"contentChanges\":"
                  "[{\"text\":\"" +
                  json_escape(MAIN) + "\"}]}}");
    request(26, "textDocument/hover", at(main_uri, 7, 24));
    frame(in, "{\"jsonrpc\":\"2.0\",\"method\":"
              "\"textDocument/didClose\",\"params\":"
              "{\"textDocument\":{\"uri\":\"" +
                  lib_uri + "\"}}}");
    frame(in, "{\"jsonrpc\":\"2.0\",\"id\":99,\"method\":"
              "\"shutdown\"}");
    frame(in, "{\"jsonrpc\":\"2.0\",\"id\":100,\"method\":"
              "\"workspace/symbol\",\"params\":"
              "{\"query\":\"add\"}}");
    /* No exit notification: the server treats it as a process
       exit by design (std::_Exit, because the reader thread
       may hold the stream lock), which would end this test
       before its assertions run and flush no coverage. End
       of stream after shutdown returns the same status 0
       through the ordinary path; the subprocess harness
       covers the exit notification itself. */
    std::rewind(in);

    freya::lsp::Server server(in, out, err);
    int status = server.run();
    check(status == 0, "server exits 0 after shutdown");

    std::fflush(out);
    std::rewind(out);
    std::string output;
    char buffer[8192];
    std::size_t got;
    while ((got = std::fread(buffer, 1, sizeof buffer, out)) > 0) {
        output.append(buffer, got);
    }
    std::fclose(in);
    std::fclose(out);
    std::fclose(err);

    check(contains(output, "-32002"), "request before initialize");
    check(contains(output, "-32700"), "parse error");
    check(contains(output, "-32600"), "batch refused");
    check(contains(output, "freya-lsp"), "initialize result");
    check(contains(output, "-32601"), "unknown method");
    check(contains(output, "-32602"), "bad params");
    check(contains(output, "publishDiagnostics"),
          "diagnostics published");
    check(contains(output, "\"id\":10"), "hover answered");
    check(contains(output, "\"id\":11"), "definition answered");
    check(contains(output, "\"id\":13"), "workspace symbol");
    check(contains(output, "\"id\":17"), "semantic tokens");
    check(contains(output, "\"id\":18"), "inlay hints");
    check(contains(output, "\"id\":20"), "rename answered");
    check(contains(output, "\"id\":26"),
          "hover after edit answered");
    check(contains(output, "\"id\":99"), "shutdown answered");
    check(contains(output, "\"id\":100"),
          "request after shutdown answered with error");

    std::remove((root + "/lib.frey").c_str());
    std::remove((root + "/main.frey").c_str());
#if defined(_WIN32)
    _rmdir(directory);
#else
    rmdir(directory);
#endif
    if (failures != 0) {
        std::fprintf(stderr, "lsp session: %d failures\n",
                     failures);
        return 1;
    }
    std::fprintf(stderr, "lsp session: ok\n");
    return 0;
}
