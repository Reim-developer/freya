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
    "public function add(left: integer, right: integer) returns integer:\n"
    "\treturn left + right\n"
    "end\n"
    "\n"
    "public structure Point:\n"
    "\tpublic field x: integer\n"
    "\tpublic field y: integer\n"
    "end\n"
    "\n"
    "implement Point:\n"
    "\tpublic function norm2(self: Point) returns integer:\n"
    "\t\treturn self.x * self.x + self.y * self.y\n"
    "\tend\n"
    "end\n"
    "\n"
    "public constant ANSWER: integer = 42\n";

static const char *MAIN =
    "import lib from lib\n"
    "\n"
    "private function greet(name: string) returns string:\n"
    "\treturn \"hi \" + name\n"
    "end\n"
    "\n"
    "private function main() returns void:\n"
    "\tvariable total: integer = lib::add(20, 22)\n"
    "\tvariable point: lib::Point = new lib::Point(x: 3, y: 4)\n"
    "\tprint(greet(\"greet\"))\n"
    "\tprint(total + point.norm2() + lib::ANSWER)\n"
    "end\n";

static bool write_file(const std::string &path, const char *text) {
    std::FILE *file = std::fopen(path.c_str(), "wb");
    if (file == nullptr) return false;
    bool ok = std::fputs(text, file) >= 0;
    return std::fclose(file) == 0 && ok;
}


/* A second session over one document that walks every
   declaration and expression form the analysis layer
   distinguishes -- enum, trait and implement, generics,
   closures, match patterns, select, generators, macros,
   interpolation -- plus the protocol edges the first
   session does not reach: incremental edits, watched
   files, workspace folders, cancellation, invalid
   rename, unknown documents, and out-of-range positions.
   Assertions name the symbols and messages the answers
   must carry, so a walk that drops a form fails. */
static const char *RICH =
    "// Shapes and vectors.\n"
    "private enumeration Shape:\n"
    "\tCircle(float)\n"
    "\tPoint\n"
    "end\n"
    "\n"
    "private trait Show:\n"
    "\tpublic function show(self: Self) returns string\n"
    "\tpublic function label(self: Self) returns string:\n"
    "\t\treturn \"[\" + self.show() + \"]\"\n"
    "\tend\n"
    "end\n"
    "\n"
    "private structure Vec:\n"
    "\tpublic field x: integer\n"
    "\tpublic field y: integer\n"
    "\tpublic mutable reference field next: Option<Vec>\n"
    "end\n"
    "\n"
    "private function bump(reference vec: Vec) returns reference Vec:\n"
    "\tvec.x += 1\n"
    "\treturn vec\n"
    "end\n"
    "\n"
    "implement Show for Vec:\n"
    "\tpublic function show(self: Vec) returns string:\n"
    "\t\treturn \"vec {self.x},{self.y}\"\n"
    "\tend\n"
    "end\n"
    "\n"
    "private generic function describe(value: T) where T: Show returns string:\n"
    "\treturn value.label()\n"
    "end\n"
    "\n"
    "private generator function squares(limit: integer) returns "
    "Iterator<integer>:\n"
    "\tfor i: integer in 0..limit:\n"
    "\t\tyield i * i\n"
    "\tend\n"
    "end\n"
    "\n"
    "private macro_rules! twice:\n"
    "\t($e:expr) => { $e + $e }\n"
    "end\n"
    "\n"
    "private function classify(shape: Shape) returns integer:\n"
    "\tmatch shape:\n"
    "\t\tcase Circle(radius) if radius > 1.0:\n"
    "\t\t\treturn 2\n"
    "\t\tend\n"
    "\t\tcase Circle(radius):\n"
    "\t\t\treturn 1\n"
    "\t\tend\n"
    "\t\tcase Point:\n"
    "\t\t\treturn 0\n"
    "\t\tend\n"
    "\tend\n"
    "end\n"
    "\n"
    "private function main() returns void:\n"
    "\tvariable vec: Vec = new Vec(x: 3, y: 4)\n"
    "\tvariable total: integer = twice!(vec.x) + vec.y\n"
    "\tvariable shapes: Shape[] = [Circle(2.0), Point]\n"
    "\tvariable pair: (integer, string) = (total, describe(vec))\n"
    "\tvariable add: Function(integer) returns integer = anonymous function "
    "[capture total] (step: integer) returns integer => total + step\n"
    "\tprint(pair.1)\n"
    "\tprint(add(classify(shapes[0])))\n"
    "\tprint(squares(4).sum())\n"
    "\tmatch pair:\n"
    "\t\tcase (10, text):\n"
    "\t\t\tprint(text)\n"
    "\t\tend\n"
    "\t\tcase (_, text):\n"
    "\t\t\tprint(text)\n"
    "\t\tend\n"
    "\tend\n"
    "\tvariable jobs: Channel<integer> = new Channel<integer>(capacity: 1)\n"
    "\tjobs.send(total)\n"
    "\tselect:\n"
    "\t\tcase value = jobs.recv():\n"
    "\t\t\tprint(value.value_or(-1))\n"
    "\t\tend\n"
    "\t\tdefault:\n"
    "\t\t\tprint(0)\n"
    "\t\tend\n"
    "\tend\n"
    "end\n";

/* Line and character of the nth occurrence of needle. */
static void position_of(const char *text, const char *needle,
                        int occurrence, int *line,
                        int *character) {
    const char *at = text;
    int seen = 0;
    *line = 0;
    *character = 0;
    while (true) {
        const char *found = std::strstr(at, needle);
        if (found == nullptr) return;
        if (seen == occurrence) {
            const char *cursor = text;
            const char *line_start = text;
            while (cursor < found) {
                if (*cursor == '\n') {
                    (*line)++;
                    line_start = cursor + 1;
                }
                cursor++;
            }
            *character = int(found - line_start);
            return;
        }
        seen++;
        at = found + 1;
    }
}

static void rich_session(const std::string &root) {
    std::string dir = root + "/rich";
#if defined(_WIN32)
    _mkdir(dir.c_str());
#else
    mkdir(dir.c_str(), 0777);
#endif
    check(write_file(dir + "/rich.frey", RICH), "write rich.frey");
    check(write_file(dir + "/broken.frey",
                     "private function broken(:\n"),
          "write broken.frey");
    check(write_file(dir + "/empty.frey", ""), "write empty.frey");
    /* The rich document is its own declared project, so the
       parent session's build.frey does not detach it. */
    check(write_file(dir + "/build.frey",
                     "import std::build from std as build\n\n"
                     "public function targets(b: build::Builder) "
                     "returns build::Graph:\n"
                     "\tvariable app: build::Target = "
                     "b.freya_test(\"app\", entry: "
                     "\"rich.frey\")\n"
                     "\treturn b.graph([app])\nend\n"),
          "write rich build.frey");
    std::string root_uri = "file://" + dir;
    std::string rich_uri = root_uri + "/rich.frey";
    std::string broken_uri = root_uri + "/broken.frey";
    std::string empty_uri = root_uri + "/empty.frey";

    std::FILE *in = std::tmpfile();
    std::FILE *out = std::tmpfile();
    std::FILE *err = std::tmpfile();
    if (in == nullptr || out == nullptr || err == nullptr) {
        check(false, "rich session tmpfiles");
        return;
    }
    frame(in, "{\"jsonrpc\":\"2.0\",\"id\":200,\"method\":"
              "\"initialize\",\"params\":{\"rootUri\":\"" +
                  root_uri +
                  "\",\"capabilities\":{},"
                  "\"initializationOptions\":{"
                  "\"backgroundIndex\":false,"
                  "\"inlayHints\":{\"parameterNames\":true,"
                  "\"typeHints\":true}}}}");
    frame(in, "{\"jsonrpc\":\"2.0\",\"method\":"
              "\"initialized\",\"params\":{}}");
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
    open_doc(rich_uri, RICH);
    open_doc(broken_uri, "private function broken(:\n");
    open_doc(empty_uri, "");
    auto request = [&](int id, const char *method,
                       const std::string &params) {
        frame(in, "{\"jsonrpc\":\"2.0\",\"id\":" +
                      std::to_string(id) + ",\"method\":\"" +
                      method + "\",\"params\":" + params + "}");
    };
    auto at = [&](const std::string &uri, const char *needle,
                  int occurrence, int offset) {
        int line = 0;
        int character = 0;
        position_of(RICH, needle, occurrence, &line, &character);
        return "{\"textDocument\":{\"uri\":\"" + uri +
               "\"},\"position\":{\"line\":" +
               std::to_string(line) + ",\"character\":" +
               std::to_string(character + offset) + "}}";
    };
    auto doc_params = [&](const std::string &uri) {
        return "{\"textDocument\":{\"uri\":\"" + uri + "\"}}";
    };
    request(201, "textDocument/hover",
            at(rich_uri, "describe(vec)", 0, 2));
    request(202, "textDocument/definition",
            at(rich_uri, "describe(vec)", 0, 2));
    request(203, "textDocument/declaration",
            at(rich_uri, "classify(shapes", 0, 2));
    request(204, "textDocument/references",
            at(rich_uri, "new Vec(x: 3", 0, 5));
    request(205, "textDocument/documentHighlight",
            at(rich_uri, "total: integer", 0, 1));
    request(206, "textDocument/prepareRename",
            at(rich_uri, "total: integer", 0, 1));
    {
        int line = 0;
        int character = 0;
        position_of(RICH, "total: integer", 0, &line, &character);
        std::string base =
            "{\"textDocument\":{\"uri\":\"" + rich_uri +
            "\"},\"position\":{\"line\":" +
            std::to_string(line) + ",\"character\":" +
            std::to_string(character + 1) + "},\"newName\":\"";
        request(207, "textDocument/rename", base + "sum\"}");
        request(208, "textDocument/rename", base + "9bad\"}");
    }
    request(209, "textDocument/completion",
            at(rich_uri, "vec.x", 0, 4));
    request(210, "textDocument/signatureHelp",
            at(rich_uri, "describe(vec)", 0, 9));
    request(211, "textDocument/documentSymbol",
            doc_params(rich_uri));
    request(212, "textDocument/documentSymbol",
            doc_params(broken_uri));
    request(213, "textDocument/documentSymbol",
            doc_params(empty_uri));
    request(214, "workspace/symbol", "{\"query\":\"Vec\"}");
    request(215, "workspace/symbol", "{\"query\":\"show\"}");
    request(216, "workspace/symbol", "{\"query\":\"\"}");
    request(217, "textDocument/semanticTokens/full",
            doc_params(rich_uri));
    {
        int line = 0;
        int character = 0;
        position_of(RICH, "private function main", 0, &line,
                    &character);
        std::string range =
            "{\"textDocument\":{\"uri\":\"" + rich_uri +
            "\"},\"range\":{\"start\":{\"line\":" +
            std::to_string(line) +
            ",\"character\":0},\"end\":{\"line\":" +
            std::to_string(line + 5) + ",\"character\":0}}}";
        request(218, "textDocument/semanticTokens/range",
                range);
        request(219, "textDocument/inlayHint", range);
        request(220, "textDocument/codeAction",
                "{\"textDocument\":{\"uri\":\"" + rich_uri +
                    "\"},\"range\":{\"start\":{\"line\":" +
                    std::to_string(line) +
                    ",\"character\":0},\"end\":{\"line\":" +
                    std::to_string(line) +
                    ",\"character\":0}},\"context\":"
                    "{\"diagnostics\":[]}}");
        request(221, "textDocument/selectionRange",
                "{\"textDocument\":{\"uri\":\"" + rich_uri +
                    "\"},\"positions\":[{\"line\":" +
                    std::to_string(line + 1) +
                    ",\"character\":6},{\"line\":" +
                    std::to_string(line + 2) +
                    ",\"character\":6}]}");
    }
    request(222, "textDocument/foldingRange",
            doc_params(rich_uri));
    request(223, "textDocument/formatting",
            "{\"textDocument\":{\"uri\":\"" + rich_uri +
                "\"},\"options\":{\"tabSize\":4,"
                "\"insertSpaces\":false}}");
    request(224, "textDocument/formatting",
            "{\"textDocument\":{\"uri\":\"" + broken_uri +
                "\"},\"options\":{\"tabSize\":4,"
                "\"insertSpaces\":false}}");
    /* Unknown document and out-of-range position answer
       with null or an error, never a crash. */
    request(225, "textDocument/hover",
            "{\"textDocument\":{\"uri\":\"" + root_uri +
                "/absent.frey\"},\"position\":{\"line\":0,"
                "\"character\":0}}");
    request(226, "textDocument/hover",
            "{\"textDocument\":{\"uri\":\"" + rich_uri +
                "\"},\"position\":{\"line\":9999,"
                "\"character\":9999}}");
    /* Notifications the server absorbs: save, config,
       cancellation, watched files, workspace folders. */
    frame(in, "{\"jsonrpc\":\"2.0\",\"method\":"
              "\"textDocument/didSave\",\"params\":"
              "{\"textDocument\":{\"uri\":\"" +
                  rich_uri + "\"}}}");
    frame(in, "{\"jsonrpc\":\"2.0\",\"method\":"
              "\"workspace/didChangeConfiguration\","
              "\"params\":{\"settings\":{}}}");
    frame(in, "{\"jsonrpc\":\"2.0\",\"method\":"
              "\"$/cancelRequest\",\"params\":{\"id\":999}}");
    frame(in, "{\"jsonrpc\":\"2.0\",\"method\":"
              "\"workspace/didChangeWatchedFiles\","
              "\"params\":{\"changes\":[{\"uri\":\"" +
                  broken_uri + "\",\"type\":2},{\"uri\":\"" +
                  root_uri +
                  "/gone.frey\",\"type\":3}]}}");
    frame(in, "{\"jsonrpc\":\"2.0\",\"method\":"
              "\"workspace/didChangeWorkspaceFolders\","
              "\"params\":{\"event\":{\"added\":[{\"uri\":\"" +
                  root_uri +
                  "\",\"name\":\"rich\"}],\"removed\":[]}}}");
    /* An incremental edit: total becomes sum in the
       declaration line only, then hover still answers. */
    {
        int line = 0;
        int character = 0;
        position_of(RICH, "total: integer", 0, &line, &character);
        frame(in,
              "{\"jsonrpc\":\"2.0\",\"method\":"
              "\"textDocument/didChange\",\"params\":"
              "{\"textDocument\":{\"uri\":\"" +
                  rich_uri +
                  "\",\"version\":2},\"contentChanges\":"
                  "[{\"range\":{\"start\":{\"line\":" +
                  std::to_string(line) + ",\"character\":" +
                  std::to_string(character) +
                  "},\"end\":{\"line\":" +
                  std::to_string(line) + ",\"character\":" +
                  std::to_string(character + 5) +
                  "}},\"text\":\"sum\"}]}}");
    }
    /* A hostile incremental edit outside the document is
       refused whole; the document keeps its text. */
    frame(in, "{\"jsonrpc\":\"2.0\",\"method\":"
              "\"textDocument/didChange\",\"params\":"
              "{\"textDocument\":{\"uri\":\"" +
                  rich_uri +
                  "\",\"version\":3},\"contentChanges\":"
                  "[{\"range\":{\"start\":{\"line\":9999,"
                  "\"character\":0},\"end\":{\"line\":9999,"
                  "\"character\":1}},\"text\":\"x\"}]}}");
    request(227, "textDocument/hover",
            at(rich_uri, "describe(vec)", 0, 2));
    request(228, "textDocument/documentSymbol",
            doc_params(rich_uri));
    frame(in, "{\"jsonrpc\":\"2.0\",\"method\":"
              "\"textDocument/didClose\",\"params\":"
              "{\"textDocument\":{\"uri\":\"" +
                  rich_uri + "\"}}}");
    frame(in, "{\"jsonrpc\":\"2.0\",\"id\":299,\"method\":"
              "\"shutdown\"}");
    std::rewind(in);

    freya::lsp::Server server(in, out, err);
    int status = server.run();
    check(status == 0, "rich session exits 0 after shutdown");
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
    for (int id = 200; id <= 228; id++) {
        check(contains(output,
                       ("\"id\":" + std::to_string(id)).c_str()),
              ("rich request " + std::to_string(id) +
               " answered")
                  .c_str());
    }
    check(contains(output, "\"id\":299"), "rich shutdown");
    /* The walk found every declaration form. */
    check(contains(output, "Shape"), "enumeration symbol");
    check(contains(output, "Circle"), "variant symbol");
    check(contains(output, "Show"), "trait symbol");
    check(contains(output, "Vec"), "structure symbol");
    check(contains(output, "describe"), "generic function");
    check(contains(output, "squares"), "generator function");
    check(contains(output, "classify"), "match function");
    check(contains(output, "main"), "main symbol");
    /* Reference modes ride in hover and symbol details. */
    check(contains(output, "mutable reference"),
          "reference field detail");
    check(contains(output, "reference vec"),
          "reference parameter detail");
    check(contains(output, "returns reference Vec"),
          "reference return detail");
    /* Rename produced edits under the new name and the
       invalid name was refused by name. */
    check(contains(output, "\"newText\":\"sum\""),
          "rename edits");
    check(contains(output, "is not a valid Freya identifier"),
          "invalid rename refused");
    /* Diagnostics for the broken document, none of them
       fatal to the session. */
    check(contains(output, "publishDiagnostics"),
          "rich diagnostics published");
    std::remove((dir + "/rich.frey").c_str());
    std::remove((dir + "/broken.frey").c_str());
    std::remove((dir + "/empty.frey").c_str());
    std::remove((dir + "/build.frey").c_str());
#if defined(_WIN32)
    _rmdir(dir.c_str());
#else
    rmdir(dir.c_str());
#endif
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
    check(write_file(root + "/build.frey",
                     "import std::build from std as build\n\n"
                     "public function targets(b: build::Builder) "
                     "returns build::Graph:\n"
                     "\tb.crate(\"lib\", root: \"lib.frey\")\n"
                     "\tvariable app: build::Target = "
                     "b.freya_test(\"app\", "
                     "entry: \"main.frey\")\n"
                     "\treturn b.graph([app])\nend\n"),
          "write build.frey");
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
    /* MAIN line 7 (0-based): variable total = lib::add(20, 22) */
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

    rich_session(root);
    std::remove((root + "/lib.frey").c_str());
    std::remove((root + "/main.frey").c_str());
    std::remove((root + "/build.frey").c_str());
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
