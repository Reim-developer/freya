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
#include <map>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "lsp/features/features.hxx"
#include "lsp/query/query.hxx"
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
    "COMMENT\n"
    "DESCRIPTION\n"
    "Adds two numbers.\n"
    "END DESCRIPTION\n"
    "END COMMENT\n"
    "PUBLIC FUNCTION add(IMMUTABLE VALUE left: integer, IMMUTABLE VALUE right: integer) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN left + right\n"
    "END FUNCTION add\n"
    "\n"
    "PUBLIC STRUCTURE Point:\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
    "END STRUCTURE Point\n"
    "\n"
    "IMPLEMENT Point:\n"
    "\tPUBLIC FUNCTION norm2(IMMUTABLE VALUE SELF: Point) RETURNS IMMUTABLE VALUE integer:\n"
    "\t\tRETURN SELF.x * SELF.x + SELF.y * SELF.y\n"
    "\tEND FUNCTION norm2\n"
    "END IMPLEMENT Point\n"
    "\n"
    "PUBLIC IMMUTABLE VALUE CONSTANT ANSWER: integer = 42\n";

static const char *MAIN =
    "FROM lib IMPORT lib\n"
    "\n"
    "PRIVATE FUNCTION greet(IMMUTABLE VALUE name: string) RETURNS IMMUTABLE VALUE string:\n"
    "\tRETURN \"hi \" + name\n"
    "END FUNCTION greet\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE total: integer = lib::add(20, 22)\n"
    "\tIMMUTABLE VALUE VARIABLE point: lib::Point = NEW lib::Point(x: 3, y: 4)\n"
    "\tprint(greet(\"greet\"))\n"
    "\tprint(total + point.norm2() + lib::ANSWER)\n"
    "END FUNCTION main\n";

static bool write_file(const std::string &path, const char *text) {
    std::FILE *file = std::fopen(path.c_str(), "wb");
    if (file == nullptr) return false;
    bool ok = std::fputs(text, file) >= 0;
    return std::fclose(file) == 0 && ok;
}


/* A second session over one document that walks every
   declaration and expression form the analysis layer
   distinguishes -- enum, trait and implement, generics,
   closures, match patterns, select, generators,
   interpolation -- plus the protocol edges the first
   session does not reach: incremental edits, watched
   files, workspace folders, cancellation, invalid
   rename, unknown documents, and out-of-range positions.
   Assertions name the symbols and messages the answers
   must carry, so a walk that drops a form fails. */
static const char *RICH =
    "COMMENT\n"
    "DESCRIPTION\n"
    "Shapes and vectors.\n"
    "END DESCRIPTION\n"
    "END COMMENT\n"
    "PRIVATE ENUMERATION Shape:\n"
    "\tCircle(float)\n"
    "\tPoint\n"
    "END ENUMERATION Shape\n"
    "\n"
    "PRIVATE TRAIT Show:\n"
    "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string\n"
    "\tPUBLIC FUNCTION label(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string:\n"
    "\t\tRETURN \"[\" + SELF.show() + \"]\"\n"
    "\tEND FUNCTION label\n"
    "END TRAIT Show\n"
    "\n"
    "PRIVATE STRUCTURE Vec:\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
    "\tPUBLIC MUTABLE REFERENCE FIELD next: Maybe OF Vec\n"
    "END STRUCTURE Vec\n"
    "\n"
    "PRIVATE FUNCTION bump(IMMUTABLE REFERENCE vec: Vec) RETURNS IMMUTABLE REFERENCE Vec:\n"
    "\tBIND vec.x + 1 TO vec.x\n"
    "\tRETURN vec\n"
    "END FUNCTION bump\n"
    "\n"
    "IMPLEMENT Show FOR Vec:\n"
    "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: Vec) RETURNS IMMUTABLE VALUE string:\n"
    "\t\tRETURN \"vec {SELF.x},{SELF.y}\"\n"
    "\tEND FUNCTION show\n"
    "END IMPLEMENT Vec\n"
    "\n"
    "PRIVATE GENERIC FUNCTION describe(IMMUTABLE VALUE value: T) WHERE T: Show RETURNS IMMUTABLE VALUE string:\n"
    "\tRETURN value.label()\n"
    "END FUNCTION describe\n"
    "\n"
    "PRIVATE GENERATOR FUNCTION squares(IMMUTABLE VALUE limit: integer) RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..limit:\n"
    "\t\tYIELD i * i\n"
    "\tEND\n"
    "END FUNCTION squares\n"
    "\n"
    "PRIVATE FUNCTION twice(IMMUTABLE VALUE value: integer) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN value + value\n"
    "END FUNCTION twice\n"
    "\n"
    "PRIVATE FUNCTION classify(IMMUTABLE VALUE shape: Shape) RETURNS IMMUTABLE VALUE integer:\n"
    "\tMATCH shape:\n"
    "\t\tCASE Circle(IMMUTABLE VALUE radius) IF radius GREATER THAN 1.0:\n"
    "\t\t\tRETURN 2\n"
    "\t\tEND\n"
    "\t\tCASE Circle(IMMUTABLE VALUE radius):\n"
    "\t\t\tRETURN 1\n"
    "\t\tEND\n"
    "\t\tCASE Point:\n"
    "\t\t\tRETURN 0\n"
    "\t\tEND\n"
    "\tEND\n"
    "END FUNCTION classify\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE vec: Vec = NEW Vec(x: 3, y: 4)\n"
    "\tIMMUTABLE VALUE VARIABLE total: integer = twice(vec.x) + vec.y\n"
    "\tIMMUTABLE VALUE VARIABLE shapes: ARRAY OF Shape = ARRAY Circle(2.0), Point END\n"
    "\tIMMUTABLE VALUE VARIABLE pair: (integer, string) = (total, describe(vec))\n"
    "\tIMMUTABLE VALUE VARIABLE add: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE total (IMMUTABLE VALUE step: integer) RETURNS IMMUTABLE VALUE integer THEN total + step\n"
    "\tprint(pair.1)\n"
    "\tprint(add(classify(shapes AT 0)))\n"
    "\tprint(squares(4).sum())\n"
    "\tMATCH pair:\n"
    "\t\tCASE (10, IMMUTABLE VALUE text):\n"
    "\t\t\tprint(text)\n"
    "\t\tEND\n"
    "\t\tCASE (IMMUTABLE VALUE _, IMMUTABLE VALUE text):\n"
    "\t\t\tprint(text)\n"
    "\t\tEND\n"
    "\tEND\n"
    "\tIMMUTABLE VALUE VARIABLE jobs: Channel OF integer = NEW Channel OF integer(capacity: 1)\n"
    "\tjobs.send(total)\n"
    "\tSELECT:\n"
    "\t\tCASE IMMUTABLE VALUE value = jobs.recv():\n"
    "\t\t\tprint(value.value_or(-1))\n"
    "\t\tEND\n"
    "\t\tDEFAULT:\n"
    "\t\t\tprint(0)\n"
    "\t\tEND\n"
    "\tEND\n"
    "END FUNCTION main\n";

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
                     "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
                     "VALUE void:\n"
                     "\tprint(1e309)\n"
                     "END FUNCTION main\n"),
          "write broken.frey");
    check(write_file(dir + "/empty.frey", ""), "write empty.frey");
    /* The rich document is its own declared project, so the
       parent session's build.frey does not detach it. */
    check(write_file(dir + "/build.frey",
                     "FROM std IMPORT build\n"
                     "\n"
                     "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
                     "\tIMMUTABLE VALUE VARIABLE app: build::Target = b.freya_test(\"app\", entry: \"rich.frey\")\n"
                     "\tIMMUTABLE VALUE VARIABLE broken: "
                     "build::Target = b.freya_test(\"broken\", "
                     "entry: \"broken.frey\")\n"
                     "\tRETURN b.graph(ARRAY app, broken END)\n"
                     "END FUNCTION targets\n"),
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
    open_doc(broken_uri,
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
             "void:\n"
             "\tprint(1e309)\n"
             "END FUNCTION main\n");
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
        position_of(RICH, "PRIVATE FUNCTION main", 0, &line,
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
    check(contains(output, "Shape"), "ENUMERATION SYMBOL");
    check(contains(output, "Circle"), "variant symbol");
    check(contains(output, "Show"), "TRAIT SYMBOL");
    check(contains(output, "Vec"), "STRUCTURE SYMBOL");
    check(contains(output, "describe"), "GENERIC FUNCTION");
    check(contains(output, "squares"), "generator function");
    check(contains(output, "classify"), "match function");
    check(contains(output, "main"), "main symbol");
    /* Reference modes ride in hover and symbol details. */
    check(contains(output, "MUTABLE REFERENCE"),
          "reference field detail");
    check(contains(output, "REFERENCE vec"),
          "reference parameter detail");
    check(contains(output, "RETURNS IMMUTABLE REFERENCE Vec"),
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
    /* The overflowing float literal in broken.frey is
       published with its stable code, exactly as the
       command line reports it. */
    check(contains(output, "\"code\":\"E0106\""),
          "float literal overflow diagnostic published");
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

/* Module cache invalidation over the protocol: an edit to
   an open imported buffer, a signature change, restoring
   it, and removing and re-adding the import must each move
   the importer's diagnostics exactly as an uncached server
   would, while hover, completion, and document symbols
   keep answering from the current text. Diagnostics events
   are read in order, so a stale cache serving the previous
   signature fails the sequence, not just a substring. */
static void cache_session(const std::string &root) {
    std::string dir = root + "/cache";
#if defined(_WIN32)
    _mkdir(dir.c_str());
#else
    mkdir(dir.c_str(), 0777);
#endif
    check(write_file(dir + "/lib.frey", LIB), "cache write lib");
    check(write_file(dir + "/main.frey", MAIN),
          "cache write main");
    check(write_file(dir + "/build.frey",
                     "FROM std IMPORT build\n"
                     "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
                     "\tb.crate(\"lib\", root: \"lib.frey\")\n"
                     "\tIMMUTABLE VALUE VARIABLE app: build::Target = b.freya_test(\"app\", entry: \"main.frey\")\n"
                     "\tRETURN b.graph(ARRAY app END)\n"
                     "END FUNCTION targets\n"),
          "cache write build");
    /* A well-formed file URI: file:///D:/... on Windows,
       file:///tmp/... elsewhere. The two-slash form leaves
       the drive letter in the path the loader searches. */
    std::string root_uri =
        "file:///" +
        (dir[0] == '/' ? dir.substr(1) : dir);
    std::string main_uri = root_uri + "/main.frey";
    std::string lib_uri = root_uri + "/lib.frey";
    std::FILE *in = std::tmpfile();
    std::FILE *out = std::tmpfile();
    std::FILE *err = std::tmpfile();
    if (in == nullptr || out == nullptr || err == nullptr) {
        check(false, "cache session tmpfiles");
        return;
    }
    frame(in, "{\"jsonrpc\":\"2.0\",\"id\":300,\"method\":"
              "\"initialize\",\"params\":{\"rootUri\":\"" +
                  root_uri +
                  "\",\"capabilities\":{},"
                  "\"initializationOptions\":{"
                  "\"backgroundIndex\":false}}}");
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
    auto change_doc = [&](const std::string &uri, int version,
                          const std::string &text) {
        frame(in,
              "{\"jsonrpc\":\"2.0\",\"method\":"
              "\"textDocument/didChange\",\"params\":"
              "{\"textDocument\":{\"uri\":\"" +
                  uri + "\",\"version\":" +
                  std::to_string(version) +
                  "},\"contentChanges\":[{\"text\":\"" +
                  json_escape(text) + "\"}]}}");
    };
    auto request = [&](int id, const char *method,
                       const std::string &params) {
        frame(in, "{\"jsonrpc\":\"2.0\",\"id\":" +
                      std::to_string(id) + ",\"method\":\"" +
                      method + "\",\"params\":" + params + "}");
    };
    open_doc(main_uri, MAIN);
    open_doc(lib_uri, LIB);
    /* Body edit in the importer: clean, cached imports. */
    std::string main_v2 = MAIN;
    main_v2.replace(main_v2.find("add(20, 22)"), 11,
                    "add(21, 22)");
    change_doc(main_uri, 2, main_v2);
    int line = 0;
    int character = 0;
    position_of(MAIN, "lib::add", 0, &line, &character);
    std::string at_add =
        "{\"textDocument\":{\"uri\":\"" + main_uri +
        "\"},\"position\":{\"line\":" + std::to_string(line) +
        ",\"character\":" + std::to_string(character + 6) +
        "}}";
    request(301, "textDocument/hover", at_add);
    request(302, "textDocument/completion", at_add);
    request(303, "textDocument/documentSymbol",
            "{\"textDocument\":{\"uri\":\"" + main_uri +
                "\"}}");
    /* Signature change in the open imported buffer: the
       importer's diagnostics must move. */
    std::string lib_v2 = LIB;
    lib_v2.replace(lib_v2.find(
                       "add(IMMUTABLE VALUE left: integer, "
                       "IMMUTABLE VALUE right: integer)"),
                   66,
                   "add(IMMUTABLE VALUE left: integer)"
                   "                                ");
    lib_v2.replace(lib_v2.find("RETURN left + right"), 19,
                   "RETURN left        ");
    change_doc(lib_uri, 2, lib_v2);
    /* A request between edits: pipelined didChange writes
       for one file coalesce into the latest version, by
       design, so each version needs a read after it. */
    request(305, "textDocument/hover", at_add);
    /* Restoring the buffer restores clean diagnostics. */
    change_doc(lib_uri, 3, LIB);
    request(306, "textDocument/hover", at_add);
    /* Removing the import, then re-adding it with a call
       to a missing member, then fixing the call. */
    change_doc(main_uri, 3,
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
               "\tprint(1)\n"
               "END FUNCTION main\n");
    request(307, "textDocument/documentSymbol",
            "{\"textDocument\":{\"uri\":\"" + main_uri +
                "\"}}");
    std::string main_broken = MAIN;
    main_broken.replace(main_broken.find("lib::add"), 8,
                        "lib::nope");
    change_doc(main_uri, 4, main_broken);
    request(308, "textDocument/hover", at_add);
    change_doc(main_uri, 5, MAIN);
    request(304, "textDocument/hover", at_add);
    frame(in, "{\"jsonrpc\":\"2.0\",\"id\":399,\"method\":"
              "\"shutdown\"}");
    std::rewind(in);
    freya::lsp::Server server(in, out, err);
    int status = server.run();
    check(status == 0, "cache session exits 0 after shutdown");
    std::fflush(out);
    std::rewind(out);
    std::string output;
    char buffer[8192];
    std::size_t got;
    while ((got = std::fread(buffer, 1, sizeof buffer, out)) >
           0) {
        output.append(buffer, got);
    }
    std::fclose(in);
    std::fclose(out);
    std::fclose(err);
    for (int id = 301; id <= 308; id++) {
        check(contains(output,
                       ("\"id\":" + std::to_string(id)).c_str()),
              ("cache request " + std::to_string(id) +
               " answered")
                  .c_str());
    }
    check(contains(output, "add"),
          "cache hover and completion name add");
    check(contains(output, "greet"),
          "cache document symbols name greet");
    /* The diagnostics sequence for main: clean on open and
       on the body edit, dirty after the imported signature
       moved, clean after it moved back, clean without the
       import, dirty on the missing member, clean fixed. */
    std::string sequence;
    std::size_t at = 0;
    while (true) {
        std::size_t found = output.find(
            "publishDiagnostics", at);
        if (found == std::string::npos) {
            break;
        }
        std::size_t end = output.find("Content-Length",
                                      found);
        std::string event = output.substr(
            found, end == std::string::npos
                       ? std::string::npos
                       : end - found);
        if (event.find("/main.frey") != std::string::npos) {
            bool empty =
                event.find("\"diagnostics\":[]") !=
                std::string::npos;
            sequence += empty ? "." : "X";
        }
        at = found + 1;
    }
    std::string first_message;
    {
        std::size_t at_message =
            output.find("\"message\":\"");
        if (at_message != std::string::npos) {
            std::size_t begin = at_message + 11;
            std::size_t end_message =
                output.find("\"", begin);
            first_message = output.substr(
                begin, end_message == std::string::npos
                           ? std::string::npos
                           : end_message - begin);
        }
    }
    check(sequence.find("..X..X.") != std::string::npos,
          ("cache diagnostics sequence " + sequence + " " +
           first_message)
              .c_str());
    std::remove((dir + "/lib.frey").c_str());
    std::remove((dir + "/main.frey").c_str());
    std::remove((dir + "/build.frey").c_str());
#if defined(_WIN32)
    _rmdir(dir.c_str());
#else
    rmdir(dir.c_str());
#endif
}

/* Stamp cache teeth, driven at the index layer where file
   mutations between calls are synchronous. The load and
   resolution caches must prove both directions: a
   same-size edit with the modification instant restored
   is served from cache (a re-read would see the new text
   and fail), invalidation then forces the re-read, and a
   stamp that actually moves is seen with no invalidation
   at all. Deleting and recreating an import, editing the
   manifest and lock that govern a dependency, and an
   unsaved buffer closing over the disk text each move
   the answer exactly once. */
static bool set_mtime(const std::string &path,
                      std::int64_t seconds,
                      std::int64_t nanoseconds) {
#if defined(_WIN32)
    HANDLE handle = CreateFileA(
        path.c_str(), FILE_WRITE_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE |
            FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS,
        nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    ULARGE_INTEGER ticks;
    ticks.QuadPart =
        (static_cast<std::uint64_t>(seconds) + 11644473600ull) *
            10000000ull +
        static_cast<std::uint64_t>(nanoseconds) / 100ull;
    FILETIME written;
    written.dwLowDateTime = ticks.LowPart;
    written.dwHighDateTime = ticks.HighPart;
    bool ok = SetFileTime(handle, nullptr, nullptr,
                          &written) != 0;
    CloseHandle(handle);
    return ok;
#else
    struct timespec times[2];
    times[0].tv_sec = static_cast<time_t>(seconds);
    times[0].tv_nsec = static_cast<long>(nanoseconds);
    times[1] = times[0];
    return utimensat(AT_FDCWD, path.c_str(), times, 0) == 0;
#endif
}

static void make_dir(const std::string &dir) {
#if defined(_WIN32)
    _mkdir(dir.c_str());
#else
    mkdir(dir.c_str(), 0777);
#endif
}

static void remove_dir(const std::string &dir) {
#if defined(_WIN32)
    _rmdir(dir.c_str());
#else
    rmdir(dir.c_str());
#endif
}

static const char *STAMP_LIB_V1 =
    "PUBLIC FUNCTION add(IMMUTABLE VALUE left: integer, IMMUTABLE VALUE right: integer) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN left + right\n"
    "END FUNCTION add\n";
static const char *STAMP_LIB_V2 =
    "PUBLIC FUNCTION add(IMMUTABLE VALUE left: integer, IMMUTABLE VALUE right: integer) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN left - right\n"
    "END FUNCTION add\n";
static const char *STAMP_LIB_V3 =
    "PUBLIC FUNCTION add(IMMUTABLE VALUE left: integer, IMMUTABLE VALUE right: integer) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN left * right\n"
    "END FUNCTION add\n";
static const char *STAMP_ALT =
    "PUBLIC FUNCTION add(IMMUTABLE VALUE left: integer, IMMUTABLE VALUE right: integer, IMMUTABLE VALUE extra: integer) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN left + right + extra\n"
    "END FUNCTION add\n";
static const char *STAMP_MAIN =
    "FROM lib IMPORT lib\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tprint(lib::add(20, 22))\n"
    "END FUNCTION main\n";

static std::string stamp_build(const char *lib_file) {
    return "FROM std IMPORT build\n"
           "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
           "\tb.crate(\"lib\", root: \"" +
           std::string(lib_file) +
           "\")\n"
           "\tIMMUTABLE VALUE VARIABLE app: build::Target = b.freya_test(\"app\", entry: \"main.frey\")\n"
           "\tRETURN b.graph(ARRAY app END)\n"
           "END FUNCTION targets\n";
}

static void stamp_cache_session(const std::string &root) {
    std::string dir = root + "/stamp";
    make_dir(dir);
    make_dir(dir + "/std");
    std::string lib_path = dir + "/lib.frey";
    std::string alt_path = dir + "/alt.frey";
    std::string main_path = dir + "/main.frey";
    std::string build_path = dir + "/build.frey";
    std::string thing_path = dir + "/std/zzthing.frey";
    check(write_file(lib_path, STAMP_LIB_V1), "stamp write lib");
    check(write_file(alt_path, STAMP_ALT), "stamp write alt");
    check(write_file(main_path, STAMP_MAIN), "stamp write main");
    check(write_file(build_path, stamp_build("lib.frey").c_str()),
          "stamp write build");
    check(write_file(thing_path,
                     "PUBLIC FUNCTION thing() RETURNS IMMUTABLE VALUE integer:\n"
                     "\tRETURN 1\n"
                     "END FUNCTION thing\n"),
          "stamp write std thing");

    freya::lsp::Index index;
    index.setStdRoots({dir + "/std"});
    auto loaded = index.loadPath(lib_path);
    check(loaded != nullptr &&
              contains(loaded->text(), "left + right"),
          "stamp first load reads disk");
    freya::lsp::FileStamp lib_stamp = index.stampOf(lib_path);
    check(lib_stamp.present, "stamp present for lib");

    /* Same size, same inode, modification instant restored:
       only the stamp cache can still answer with the old
       text, and only invalidation can move it. */
    check(write_file(lib_path, STAMP_LIB_V2), "stamp edit lib");
    check(set_mtime(lib_path, lib_stamp.mtimeSeconds,
                    lib_stamp.mtimeNanoseconds),
          "stamp restore lib mtime");
    loaded = index.loadPath(lib_path);
    check(loaded != nullptr &&
              contains(loaded->text(), "left + right"),
          "stamp hit serves cached text");
    index.invalidatePath(lib_path);
    loaded = index.loadPath(lib_path);
    check(loaded != nullptr &&
              contains(loaded->text(), "left - right"),
          "stamp invalidation forces re-read");

    /* A stamp that moves is seen with no invalidation. */
    check(write_file(lib_path, STAMP_LIB_V3),
          "stamp edit lib again");
    check(set_mtime(lib_path, lib_stamp.mtimeSeconds + 5,
                    lib_stamp.mtimeNanoseconds),
          "stamp move lib mtime");
    loaded = index.loadPath(lib_path);
    check(loaded != nullptr &&
              contains(loaded->text(), "left * right"),
          "stamp move re-reads without invalidation");

    /* An open buffer shadows the disk; closing it restores
       the disk text as the database input, not the buffer. */
    std::string lib_uri =
        "file:///" +
        (lib_path[0] == '/' ? lib_path.substr(1) : lib_path);
    auto buffer = freya::lsp::ParsedAst::build(
        lib_uri, lib_path, STAMP_LIB_V1, 7, false);
    index.database().setInput(lib_uri, lib_path, STAMP_LIB_V1,
                              7, freya::lsp::Durability::Low);
    index.updateDynamic(buffer);
    loaded = index.loadPath(lib_path);
    check(loaded != nullptr &&
              contains(loaded->text(), "left + right"),
          "stamp open buffer shadows disk");
    index.removeDynamic(lib_uri);
    loaded = index.loadPath(lib_path);
    check(loaded != nullptr &&
              contains(loaded->text(), "left * right"),
          "stamp close returns to disk text");
    check(index.database().inputHash(lib_uri) ==
              freya::lsp::Database::hashText(STAMP_LIB_V3),
          "stamp close restores disk input");

    /* Delete and recreate the imported file. */
    std::remove(lib_path.c_str());
    check(index.loadPath(lib_path) == nullptr,
          "stamp deleted file does not load");
    check(write_file(lib_path, STAMP_LIB_V1),
          "stamp recreate lib");
    loaded = index.loadPath(lib_path);
    check(loaded != nullptr &&
              contains(loaded->text(), "left + right"),
          "stamp recreated file loads");

    /* Declared resolution: same-size build edit with the
       instant restored is a memo hit, invalidation moves
       it, and a moved stamp moves it back unaided. */
    check(index.resolveImport(main_path, "lib") == lib_path,
          "stamp resolve declared lib");
    freya::lsp::FileStamp build_stamp =
        index.stampOf(build_path);
    check(write_file(build_path,
                     stamp_build("alt.frey").c_str()),
          "stamp edit build");
    check(set_mtime(build_path, build_stamp.mtimeSeconds,
                    build_stamp.mtimeNanoseconds),
          "stamp restore build mtime");
    check(index.resolveImport(main_path, "lib") == lib_path,
          "stamp resolve memo hit on restored build");
    index.invalidatePath(build_path);
    check(index.resolveImport(main_path, "lib") == alt_path,
          "stamp build invalidation re-resolves");
    check(write_file(build_path,
                     stamp_build("lib.frey").c_str()),
          "stamp restore build");
    check(set_mtime(build_path, build_stamp.mtimeSeconds + 5,
                    build_stamp.mtimeNanoseconds),
          "stamp move build mtime");
    check(index.resolveImport(main_path, "lib") == lib_path,
          "stamp build move re-resolves unaided");

    /* Std resolution: deleting the resolved file and
       recreating it after a negative answer both move. */
    check(index.resolveImport(main_path, "std::zzthing") ==
              thing_path,
          "stamp resolve std thing");
    std::remove(thing_path.c_str());
    check(index.resolveImport(main_path, "std::zzthing")
              .empty(),
          "stamp deleted std module unresolved");
    check(write_file(thing_path,
                     "PUBLIC FUNCTION thing() RETURNS IMMUTABLE VALUE integer:\n"
                     "\tRETURN 2\n"
                     "END FUNCTION thing\n"),
          "stamp recreate std thing");
    check(index.resolveImport(main_path, "std::zzthing") ==
              thing_path,
          "stamp recreated std module resolves");

    /* Dependency resolution through deps.frey and
       freya.lock: editing either moves the answer. */
    std::string deps_dir = root + "/stamp-deps";
    make_dir(deps_dir);
    make_dir(deps_dir + "/vendor");
    make_dir(deps_dir + "/vendor/dep");
    make_dir(deps_dir + "/vendor/alt");
    std::string deps_main = deps_dir + "/main.frey";
    check(write_file(deps_main, STAMP_MAIN),
          "stamp deps write main");
    check(write_file(deps_dir + "/build.frey",
                     "FROM std IMPORT build\n"
                     "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
                     "\tIMMUTABLE VALUE VARIABLE app: build::Target = b.freya_test(\"app\", entry: \"main.frey\")\n"
                     "\tRETURN b.graph(ARRAY app END)\n"
                     "END FUNCTION targets\n"),
          "stamp deps write build");
    auto deps_text = [](const char *where) {
        return "FROM std IMPORT deps\n"
               "PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest:\n"
               "\td.package(\"stamp-deps\", version: \"0.1.0\")\n"
               "\tIMMUTABLE VALUE VARIABLE dep: deps::Dependency = d.path(\"dep\", \"" +
               std::string(where) +
               "\")\n"
               "\tRETURN d.manifest(ARRAY dep END)\n"
               "END FUNCTION manifest\n";
    };
    check(write_file(deps_dir + "/deps.frey",
                     deps_text("vendor/dep").c_str()),
          "stamp deps write manifest");
    check(write_file(deps_dir + "/freya.lock",
                     "# Generated by freya pkg install. Do not edit.\n"
                     "# name\tversion\tsource\thash\n"
                     "dep\t0.1.0\tpath:vendor/dep\t-\n"),
          "stamp deps write lock");
    for (const char *where : {"dep", "alt"}) {
        std::string package = deps_dir + "/vendor/" + where;
        check(write_file(package + "/build.frey",
                         "FROM std IMPORT build\n"
                         "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
                         "\tb.crate(\"dep\", root: \"dep.frey\")\n"
                         "\tRETURN b.graph(ARRAY END)\n"
                         "END FUNCTION targets\n"),
              "stamp deps write package build");
        check(write_file(package + "/dep.frey", STAMP_LIB_V1),
              "stamp deps write package lib");
    }
    check(index.resolveImport(deps_main, "dep") ==
              deps_dir + "/vendor/dep/dep.frey",
          "stamp resolve dependency");
    freya::lsp::FileStamp deps_stamp =
        index.stampOf(deps_dir + "/deps.frey");
    check(write_file(deps_dir + "/deps.frey",
                     deps_text("vendor/alt").c_str()),
          "stamp deps edit manifest");
    check(set_mtime(deps_dir + "/deps.frey",
                    deps_stamp.mtimeSeconds + 5,
                    deps_stamp.mtimeNanoseconds),
          "stamp deps move manifest mtime");
    check(index.resolveImport(deps_main, "dep") ==
              deps_dir + "/vendor/alt/dep.frey",
          "stamp manifest edit re-resolves dependency");
    freya::lsp::FileStamp lock_stamp =
        index.stampOf(deps_dir + "/freya.lock");
    check(write_file(deps_dir + "/freya.lock",
                     "# Generated by freya pkg install. Do not edit.\n"
                     "# name\tversion\tsource\thash\n"),
          "stamp deps empty lock");
    check(set_mtime(deps_dir + "/freya.lock",
                    lock_stamp.mtimeSeconds + 5,
                    lock_stamp.mtimeNanoseconds),
          "stamp deps move lock mtime");
    check(index.resolveImport(deps_main, "dep").empty(),
          "stamp lock edit unresolves dependency");
    check(write_file(deps_dir + "/freya.lock",
                     "# Generated by freya pkg install. Do not edit.\n"
                     "# name\tversion\tsource\thash\n"
                     "dep\t0.1.0\tpath:vendor/alt\t-\n"),
          "stamp deps restore lock");
    check(set_mtime(deps_dir + "/freya.lock",
                    lock_stamp.mtimeSeconds + 10,
                    lock_stamp.mtimeNanoseconds),
          "stamp deps move lock mtime again");
    check(index.resolveImport(deps_main, "dep") ==
              deps_dir + "/vendor/alt/dep.frey",
          "stamp lock restore re-resolves dependency");

    for (const std::string &path :
         {lib_path, alt_path, main_path, build_path,
          thing_path}) {
        std::remove(path.c_str());
    }
    remove_dir(dir + "/std");
    remove_dir(dir);
    for (const char *where : {"dep", "alt"}) {
        std::string package = deps_dir + "/vendor/" + where;
        std::remove((package + "/build.frey").c_str());
        std::remove((package + "/dep.frey").c_str());
        remove_dir(package);
    }
    remove_dir(deps_dir + "/vendor");
    for (const char *name :
         {"main.frey", "build.frey", "deps.frey",
          "freya.lock"}) {
        std::remove((deps_dir + "/" + name).c_str());
    }
    remove_dir(deps_dir);
}

/* The same invalidation over the protocol, with the file
   mutations a real editor session interleaves: a deep
   module edited on disk, watched events, a build file
   edit retargeting an import, delete and recreate, and an
   unsaved imported buffer opening and closing. A writer
   thread drives the pipes and synchronizes on each
   response, so no step depends on timing. Diagnostics
   for main are read as a sequence: a stale stamp cache,
   resolution memo, or dependency memo anywhere in the
   chain leaves one event clean that must be dirty. */
static const char *PROTO_DEEP_V1 =
    "PUBLIC FUNCTION value() RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN 1\n"
    "END FUNCTION value\n";
static const char *PROTO_DEEP_V2 =
    "PUBLIC FUNCTION value() RETURNS IMMUTABLE VALUE string:\n"
    "\tRETURN \"x\"\n"
    "END FUNCTION value\n";
static const char *PROTO_LIB =
    "FROM deep IMPORT deep\n"
    "\n"
    "PUBLIC FUNCTION add(IMMUTABLE VALUE left: integer, IMMUTABLE VALUE right: integer) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN left + right + deep::value()\n"
    "END FUNCTION add\n";
static const char *PROTO_LIB_BUFFER =
    "FROM deep IMPORT deep\n"
    "\n"
    "PUBLIC FUNCTION add(IMMUTABLE VALUE left: integer) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN left + deep::value()\n"
    "END FUNCTION add\n";
static const char *PROTO_ALT =
    "FROM deep IMPORT deep\n"
    "\n"
    "PUBLIC FUNCTION add(IMMUTABLE VALUE left: integer, IMMUTABLE VALUE right: integer, IMMUTABLE VALUE extra: integer) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN left + right + extra + deep::value()\n"
    "END FUNCTION add\n";
static const char *PROTO_MAIN =
    "FROM lib IMPORT lib\n"
    "FROM deep IMPORT deep\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE total: integer = lib::add(20, 22) + deep::value()\n"
    "\tprint(total)\n"
    "END FUNCTION main\n";

static std::string proto_build(const char *lib_file) {
    return "FROM std IMPORT build\n"
           "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
           "\tb.crate(\"lib\", root: \"" +
           std::string(lib_file) +
           "\")\n"
           "\tb.crate(\"deep\", root: \"deep.frey\")\n"
           "\tIMMUTABLE VALUE VARIABLE app: build::Target = b.freya_test(\"app\", entry: \"main.frey\")\n"
           "\tRETURN b.graph(ARRAY app END)\n"
           "END FUNCTION targets\n";
}

static void stamp_protocol_session(const std::string &root) {
    std::string dir = root + "/stamp-proto";
    make_dir(dir);
    check(write_file(dir + "/deep.frey", PROTO_DEEP_V1),
          "proto write deep");
    check(write_file(dir + "/lib.frey", PROTO_LIB),
          "proto write lib");
    check(write_file(dir + "/alt.frey", PROTO_ALT),
          "proto write alt");
    check(write_file(dir + "/main.frey", PROTO_MAIN),
          "proto write main");
    check(write_file(dir + "/build.frey",
                     proto_build("lib.frey").c_str()),
          "proto write build");
    std::string root_uri =
        "file:///" + (dir[0] == '/' ? dir.substr(1) : dir);
    std::string main_uri = root_uri + "/main.frey";
    std::string lib_uri = root_uri + "/lib.frey";
    std::string alt_uri = root_uri + "/alt.frey";
    std::string deep_uri = root_uri + "/deep.frey";
    std::string build_uri = root_uri + "/build.frey";

    int to_server[2];
    int from_server[2];
#if defined(_WIN32)
    bool pipes = _pipe(to_server, 65536, _O_BINARY) == 0 &&
                 _pipe(from_server, 65536, _O_BINARY) == 0;
#else
    bool pipes = pipe(to_server) == 0 &&
                 pipe(from_server) == 0;
#endif
    check(pipes, "proto pipes");
    if (!pipes) return;
#if defined(_WIN32)
    std::FILE *server_in = _fdopen(to_server[0], "rb");
    std::FILE *client_out = _fdopen(to_server[1], "wb");
    std::FILE *client_in = _fdopen(from_server[0], "rb");
    std::FILE *server_out = _fdopen(from_server[1], "wb");
#else
    std::FILE *server_in = fdopen(to_server[0], "rb");
    std::FILE *client_out = fdopen(to_server[1], "wb");
    std::FILE *client_in = fdopen(from_server[0], "rb");
    std::FILE *server_out = fdopen(from_server[1], "wb");
#endif
    std::FILE *err = std::tmpfile();
    if (server_in == nullptr || client_out == nullptr ||
        client_in == nullptr || server_out == nullptr ||
        err == nullptr) {
        check(false, "proto pipe streams");
        return;
    }

    std::string output;
    std::map<int, std::string> responses;
    std::thread writer([&]() {
        auto send = [&](const std::string &body) {
            std::fprintf(client_out,
                         "Content-Length: %zu\r\n\r\n%s",
                         body.size(), body.c_str());
            std::fflush(client_out);
        };
        auto read_message = [&]() {
            std::size_t length = 0;
            char line[256];
            while (std::fgets(line, sizeof line, client_in) !=
                   nullptr) {
                if (std::strncmp(line, "Content-Length:", 15) ==
                    0) {
                    length = static_cast<std::size_t>(
                        std::atol(line + 15));
                }
                if (line[0] == '\r' || line[0] == '\n') {
                    break;
                }
            }
            std::string body(length, '\0');
            if (length > 0) {
                std::size_t got = std::fread(
                    body.data(), 1, length, client_in);
                body.resize(got);
            }
            output += body;
            output += "\n";
            return body;
        };
        auto request = [&](int id, const char *method,
                           const std::string &params) {
            send("{\"jsonrpc\":\"2.0\",\"id\":" +
                 std::to_string(id) + ",\"method\":\"" +
                 method + "\",\"params\":" + params + "}");
            std::string marker =
                "\"id\":" + std::to_string(id) + ",";
            for (;;) {
                std::string body = read_message();
                if (body.empty() ||
                    body.find(marker) != std::string::npos) {
                    responses[id] = body;
                    return;
                }
            }
        };
        auto notify = [&](const char *method,
                          const std::string &params) {
            send("{\"jsonrpc\":\"2.0\",\"method\":\"" +
                 std::string(method) + "\",\"params\":" +
                 params + "}");
        };
        auto at = [&](const char *needle, int offset) {
            int line = 0;
            int character = 0;
            position_of(PROTO_MAIN, needle, 0, &line,
                        &character);
            return "{\"textDocument\":{\"uri\":\"" +
                   main_uri + "\"},\"position\":{\"line\":" +
                   std::to_string(line) + ",\"character\":" +
                   std::to_string(character + offset) + "}}";
        };
        auto watched = [&](const std::string &uri, int type) {
            notify("workspace/didChangeWatchedFiles",
                   "{\"changes\":[{\"uri\":\"" + uri +
                       "\",\"type\":" + std::to_string(type) +
                       "}]}");
        };
        auto change_main = [&](int version) {
            notify("textDocument/didChange",
                   "{\"textDocument\":{\"uri\":\"" + main_uri +
                       "\",\"version\":" +
                       std::to_string(version) +
                       "},\"contentChanges\":[{\"text\":\"" +
                       json_escape(PROTO_MAIN) + "\"}]}");
        };

        request(400, "initialize",
                "{\"rootUri\":\"" + root_uri +
                    "\",\"capabilities\":{},"
                    "\"initializationOptions\":{"
                    "\"backgroundIndex\":false}}");
        notify("initialized", "{}");
        notify("textDocument/didOpen",
               "{\"textDocument\":{\"uri\":\"" + main_uri +
                   "\",\"languageId\":\"freya\",\"version\":1,"
                   "\"text\":\"" +
                   json_escape(PROTO_MAIN) + "\"}}");
        request(401, "textDocument/hover",
                at("deep::value", 8));
        request(402, "textDocument/hover", at("lib::add", 6));
        /* Deep signature edit on disk plus its watched
           event: the dependent republishes dirty. */
        write_file(dir + "/deep.frey", PROTO_DEEP_V2);
        watched(deep_uri, 2);
        request(403, "textDocument/hover",
                at("deep::value", 8));
        write_file(dir + "/deep.frey", PROTO_DEEP_V1);
        watched(deep_uri, 2);
        request(404, "textDocument/hover",
                at("deep::value", 8));
        /* The same edit with no event at all: hover already
           answers from the new text through the stamp. */
        write_file(dir + "/deep.frey", PROTO_DEEP_V2);
        request(405, "textDocument/hover",
                at("deep::value", 8));
        write_file(dir + "/deep.frey", PROTO_DEEP_V1);
        watched(deep_uri, 2);
        request(413, "textDocument/hover",
                at("deep::value", 8));
        /* Build edit retargets lib at alt.frey. */
        write_file(dir + "/build.frey",
                   proto_build("alt.frey").c_str());
        watched(build_uri, 2);
        request(406, "textDocument/hover", at("lib::add", 6));
        change_main(2);
        request(407, "textDocument/hover", at("lib::add", 6));
        /* Delete and recreate the resolved import. */
        std::remove((dir + "/alt.frey").c_str());
        watched(alt_uri, 3);
        request(408, "textDocument/hover", at("lib::add", 6));
        write_file(dir + "/alt.frey", PROTO_ALT);
        watched(alt_uri, 1);
        request(409, "textDocument/hover", at("lib::add", 6));
        /* Restore the build tree; diagnostics clean again. */
        write_file(dir + "/build.frey",
                   proto_build("lib.frey").c_str());
        watched(build_uri, 2);
        change_main(3);
        request(410, "textDocument/hover", at("lib::add", 6));
        /* Unsaved imported buffer, then close over disk. */
        notify("textDocument/didOpen",
               "{\"textDocument\":{\"uri\":\"" + lib_uri +
                   "\",\"languageId\":\"freya\",\"version\":1,"
                   "\"text\":\"" +
                   json_escape(PROTO_LIB_BUFFER) + "\"}}");
        request(411, "textDocument/hover", at("lib::add", 6));
        notify("textDocument/didClose",
               "{\"textDocument\":{\"uri\":\"" + lib_uri +
                   "\"}}");
        request(412, "textDocument/hover", at("lib::add", 6));
        request(499, "shutdown", "null");
        std::fclose(client_out);
        std::fclose(client_in);
    });

    freya::lsp::Server server(server_in, server_out, err);
    int status = server.run();
    writer.join();
    std::fclose(server_in);
    std::fclose(server_out);
    std::fclose(err);
    check(status == 0, "proto session exits 0 after shutdown");
    auto hover = [&](int id) {
        auto found = responses.find(id);
        return found == responses.end() ? std::string()
                                        : found->second;
    };
    check(contains(hover(401), "RETURNS IMMUTABLE VALUE integer"),
          "proto hover deep integer");
    check(contains(hover(402), "right: integer") &&
              !contains(hover(402), "extra"),
          "proto hover lib before build edit");
    check(contains(hover(403), "RETURNS IMMUTABLE VALUE string"),
          "proto hover deep edit watched");
    check(contains(hover(404), "RETURNS IMMUTABLE VALUE integer"),
          "proto hover deep restored");
    check(contains(hover(405), "RETURNS IMMUTABLE VALUE string"),
          "proto hover deep edit without event");
    check(contains(hover(413), "RETURNS IMMUTABLE VALUE integer"),
          "proto hover deep restored again");
    check(contains(hover(406), "extra: integer"),
          "proto hover lib after build edit");
    check(!contains(hover(408), "extra"),
          "proto hover lib deleted");
    check(contains(hover(409), "extra: integer"),
          "proto hover lib recreated");
    check(contains(hover(410), "right: integer") &&
              !contains(hover(410), "extra"),
          "proto hover lib after build restore");
    check(contains(hover(411), "add(IMMUTABLE VALUE left: integer) RETURNS"),
          "proto hover unsaved imported buffer");
    check(contains(hover(412), "right: integer"),
          "proto hover after buffer close");
    std::string sequence;
    std::size_t at = 0;
    while (true) {
        std::size_t found =
            output.find("publishDiagnostics", at);
        if (found == std::string::npos) break;
        std::size_t end = output.find('\n', found);
        std::string event = output.substr(
            found, end == std::string::npos
                       ? std::string::npos
                       : end - found);
        if (event.find("/main.frey") != std::string::npos) {
            sequence +=
                event.find("\"diagnostics\":[]") !=
                        std::string::npos
                    ? "."
                    : "X";
        }
        at = found + 1;
    }
    /* Open clean, deep edit dirty, restore clean, the
       no-event edit republishing clean on its watched
       restore, build arity dirty, build restore clean,
       unsaved buffer dirty, close clean. */
    check(sequence == ".X..X.X.",
          ("proto diagnostics sequence " + sequence).c_str());
    for (const char *name :
         {"deep.frey", "lib.frey", "alt.frey", "main.frey",
          "build.frey"}) {
        std::remove((dir + "/" + name).c_str());
    }
    remove_dir(dir);
}


/* Query database work bounds behind the didChange rebuild:
   a clean open document retains its entry parse, a broken
   one retains nothing and is not rebuilt hunting for it,
   and the linkage revision advances on import and main
   changes but not on a body edit. */
static void database_session() {
    using namespace freya::lsp;
    Database database;
    const std::string uri = "file:///db/main.frey";
    const std::string path = "/db/main.frey";
    static const char *CLEAN =
        "FROM lib IMPORT lib\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(lib::add(20, 22))\n"
        "END FUNCTION main\n";
    static const char *BODY_EDIT =
        "FROM lib IMPORT lib\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(lib::add(20, 23))\n"
        "END FUNCTION main\n";
    static const char *IMPORT_EDIT =
        "FROM lib IMPORT lib\n"
        "FROM stray IMPORT stray\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(lib::add(20, 23) + stray::value())\n"
        "END FUNCTION main\n";
    static const char *NO_MAIN =
        "FROM lib IMPORT lib\n"
        "FROM stray IMPORT stray\n"
        "\n"
        "PRIVATE FUNCTION run() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(lib::add(20, 23) + stray::value())\n"
        "END FUNCTION run\n";
    static const char *BROKEN =
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1 +\n"
        "END FUNCTION main\n";
    database.setInput(uri, path, CLEAN, 1, Durability::Low);
    auto clean = database.syntax(uri, true);
    check(clean != nullptr && clean->hasEntryParse(),
          "database clean entry parse retained");
    check(database.linkageSettled(),
          "database linkage settled after syntax");
    Revision linkage = database.linkageRevision();
    database.setInput(uri, path, BODY_EDIT, 2,
                      Durability::Low);
    check(!database.linkageSettled(),
          "database linkage unsettled after edit");
    auto body = database.syntax(uri, true);
    check(body != nullptr && body->hasEntryParse(),
          "database body edit entry parse retained");
    check(database.linkageRevision() == linkage,
          "database body edit keeps linkage revision");
    database.setInput(uri, path, IMPORT_EDIT, 3,
                      Durability::Low);
    database.syntax(uri, true);
    check(database.linkageRevision() > linkage,
          "database import edit advances linkage revision");
    linkage = database.linkageRevision();
    database.setInput(uri, path, NO_MAIN, 4, Durability::Low);
    database.syntax(uri, true);
    check(database.linkageRevision() > linkage,
          "database main removal advances linkage revision");
    database.setInput(uri, path, BROKEN, 5, Durability::Low);
    auto broken = database.syntax(uri, true);
    check(broken != nullptr && !broken->hasEntryParse(),
          "database broken entry parse not retained");
    std::size_t recomputes = database.stats().syntaxRecomputes;
    database.syntax(uri, true);
    database.syntax(uri, true);
    check(database.stats().syntaxRecomputes == recomputes,
          "database broken retain does not rebuild");
    database.removeInput(uri);
    check(database.linkageSettled(),
          "database linkage settled after remove");
}

/* Linkage invalidation across edits: the reachable set is
   cached against the linkage revision, which a body edit
   must not advance and an import edit must. A stray module
   starts detached, stays detached across a body edit in
   the entry, links when the entry imports it, and detaches
   again when the import is removed. A cache keyed by the
   wrong revision either republishes the stray on the body
   edit or leaves it linked after the import removal. */
static void linkage_session(const std::string &root) {
    std::string dir = root + "/linkage";
    make_dir(dir);
    static const char *LINK_LIB =
        "PUBLIC FUNCTION add(IMMUTABLE VALUE left: integer, IMMUTABLE VALUE right: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN left + right\n"
        "END FUNCTION add\n";
    static const char *LINK_STRAY =
        "PUBLIC FUNCTION value() RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN 7\n"
        "END FUNCTION value\n";
    static const char *LINK_MAIN_V1 =
        "FROM lib IMPORT lib\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(lib::add(20, 22))\n"
        "END FUNCTION main\n";
    static const char *LINK_MAIN_BODY =
        "FROM lib IMPORT lib\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(lib::add(20, 23))\n"
        "END FUNCTION main\n";
    static const char *LINK_MAIN_V2 =
        "FROM lib IMPORT lib\n"
        "FROM stray IMPORT stray\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(lib::add(20, 22) + stray::value())\n"
        "END FUNCTION main\n";
    check(write_file(dir + "/lib.frey", LINK_LIB),
          "linkage write lib");
    check(write_file(dir + "/stray.frey", LINK_STRAY),
          "linkage write stray");
    check(write_file(dir + "/main.frey", LINK_MAIN_V1),
          "linkage write main");
    check(write_file(
              dir + "/build.frey",
              "FROM std IMPORT build\n"
              "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) "
              "RETURNS IMMUTABLE VALUE build::Graph:\n"
              "\tb.crate(\"lib\", root: \"lib.frey\")\n"
              "\tb.crate(\"stray\", root: \"stray.frey\")\n"
              "\tIMMUTABLE VALUE VARIABLE app: build::Target = "
              "b.freya_test(\"app\", entry: \"main.frey\")\n"
              "\tRETURN b.graph(ARRAY app END)\n"
              "END FUNCTION targets\n"),
          "linkage write build");
    std::string root_uri =
        "file:///" + (dir[0] == '/' ? dir.substr(1) : dir);
    std::string main_uri = root_uri + "/main.frey";
    std::string stray_uri = root_uri + "/stray.frey";
    std::FILE *in = std::tmpfile();
    std::FILE *out = std::tmpfile();
    std::FILE *err = std::tmpfile();
    if (in == nullptr || out == nullptr || err == nullptr) {
        check(false, "linkage tmpfiles");
        return;
    }
    auto open_doc = [&](const std::string &uri,
                        const char *text) {
        frame(in, "{\"jsonrpc\":\"2.0\",\"method\":"
                  "\"textDocument/didOpen\",\"params\":"
                  "{\"textDocument\":{\"uri\":\"" +
                      uri +
                      "\",\"languageId\":\"freya\","
                      "\"version\":1,\"text\":\"" +
                      json_escape(text) + "\"}}}");
    };
    auto change_main = [&](int version, const char *text) {
        frame(in, "{\"jsonrpc\":\"2.0\",\"method\":"
                  "\"textDocument/didChange\",\"params\":"
                  "{\"textDocument\":{\"uri\":\"" +
                      main_uri + "\",\"version\":" +
                      std::to_string(version) +
                      "},\"contentChanges\":[{\"text\":\"" +
                      json_escape(text) + "\"}]}}");
    };
    frame(in, "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":"
              "\"initialize\",\"params\":{\"rootUri\":\"" +
                  root_uri +
                  "\",\"capabilities\":{},"
                  "\"initializationOptions\":{"
                  "\"backgroundIndex\":false}}}");
    frame(in, "{\"jsonrpc\":\"2.0\",\"method\":\"initialized\","
              "\"params\":{}}");
    /* A request between edits stops didChange coalescing,
       as a real client interleaving reads and writes does;
       queued writes alone would collapse to the latest. */
    auto hover_main = [&](int id) {
        frame(in, "{\"jsonrpc\":\"2.0\",\"id\":" +
                      std::to_string(id) +
                      ",\"method\":\"textDocument/hover\","
                      "\"params\":{\"textDocument\":{\"uri\":\"" +
                      main_uri +
                      "\"},\"position\":{\"line\":3,"
                      "\"character\":10}}}");
    };
    open_doc(main_uri, LINK_MAIN_V1);
    open_doc(stray_uri, LINK_STRAY);
    hover_main(10);
    change_main(2, LINK_MAIN_BODY);
    hover_main(11);
    change_main(3, LINK_MAIN_V2);
    hover_main(12);
    change_main(4, LINK_MAIN_V1);
    hover_main(13);
    frame(in, "{\"jsonrpc\":\"2.0\",\"id\":99,\"method\":"
              "\"shutdown\"}");
    std::rewind(in);
    freya::lsp::Server server(in, out, err);
    int status = server.run();
    check(status == 0, "linkage session exits 0");
    std::fflush(out);
    std::rewind(out);
    std::string output;
    char buffer[8192];
    std::size_t got;
    while ((got = std::fread(buffer, 1, sizeof buffer, out)) >
           0) {
        output.append(buffer, got);
    }
    std::fclose(in);
    std::fclose(out);
    std::fclose(err);
    auto sequence_for = [&](const char *name) {
        std::string sequence;
        std::size_t at = 0;
        while (true) {
            std::size_t found =
                output.find("publishDiagnostics", at);
            if (found == std::string::npos) break;
            std::size_t end =
                output.find("publishDiagnostics", found + 1);
            std::string event = output.substr(
                found, end == std::string::npos
                           ? std::string::npos
                           : end - found);
            if (event.find(name) != std::string::npos) {
                sequence +=
                    event.find("\"diagnostics\":[]") !=
                            std::string::npos
                        ? "."
                        : "X";
            }
            at = found + 1;
        }
        return sequence;
    };
    /* Main stays clean through open, body edit, import
       edit, and import removal. The stray publishes
       detached, clean once imported, detached again once
       the import is removed -- and nothing on the body
       edit between. */
    std::string main_sequence = sequence_for("/main.frey");
    std::string stray_sequence = sequence_for("/stray.frey");
    check(main_sequence == "....",
          ("linkage main sequence " + main_sequence).c_str());
    check(stray_sequence == "X.X",
          ("linkage stray sequence " + stray_sequence)
              .c_str());
    for (const char *name :
         {"lib.frey", "stray.frey", "main.frey", "build.frey"}) {
        std::remove((dir + "/" + name).c_str());
    }
    remove_dir(dir);
}

/* Completion item-list cache work bound: the candidate
   sequence is the cache key, so a repeat request and a
   body edit that moved no candidate are hits, while a
   signature change and a rename are misses whose answers
   carry the new detail and label. The edit range is
   spliced per request, so a hit at a different cursor
   still edits the word under that cursor. */
static void completion_cache_session() {
    using namespace freya::lsp;
    static const char *V1 =
        "PRIVATE FUNCTION greet(IMMUTABLE VALUE name: string) RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"hi \" + name\n"
        "END FUNCTION greet\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE total: integer = 42\n"
        "\tprint(greet(\"greet\") + total)\n"
        "END FUNCTION main\n";
    static const char *BODY_EDIT =
        "PRIVATE FUNCTION greet(IMMUTABLE VALUE name: string) RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"hello \" + name\n"
        "END FUNCTION greet\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE total: integer = 42\n"
        "\tprint(greet(\"greet\") + total)\n"
        "END FUNCTION main\n";
    static const char *SIGNATURE_EDIT =
        "PRIVATE FUNCTION greet(IMMUTABLE VALUE name: string) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN 7\n"
        "END FUNCTION greet\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE total: integer = 42\n"
        "\tprint(greet(\"greet\") + total)\n"
        "END FUNCTION main\n";
    static const char *RENAME_EDIT =
        "PRIVATE FUNCTION salute(IMMUTABLE VALUE name: string) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN 7\n"
        "END FUNCTION salute\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE total: integer = 42\n"
        "\tprint(salute(\"greet\") + total)\n"
        "END FUNCTION main\n";
    Index index;
    Features features(index, PositionEncoding::Utf8,
                      ServerOptions{});
    auto complete = [&](const char *text, const char *needle,
                        int offset) {
        auto snapshot = ParsedAst::build(
            "file:///cache/main.frey", "/cache/main.frey", text,
            1, false);
        std::size_t at =
            std::string(text).find(needle) +
            static_cast<std::size_t>(offset);
        JsonBuilder json;
        JsonBuilder::Value result =
            features.completion(json, snapshot, at);
        json.setRoot(result);
        return json.serialize();
    };
    std::string first = complete(V1, "greet(\"greet\")", 2);
    check(contains(first, "\"label\":\"greet\""),
          "completion cache first list names greet");
    check(features.completionCacheStats().misses == 1 &&
              features.completionCacheStats().hits == 0,
          "completion cache first request misses");
    std::string second = complete(V1, "greet(\"greet\")", 2);
    check(second == first,
          "completion cache repeat answer identical");
    check(features.completionCacheStats().hits == 1,
          "completion cache repeat request hits");
    std::string body = complete(BODY_EDIT, "greet(\"greet\")", 2);
    check(body == first,
          "completion cache body edit answer identical");
    check(features.completionCacheStats().hits == 2,
          "completion cache body edit hits");
    /* Same candidates, different word: the spliced range
       names the total word on its own line, and no
       sentinel survives into the answer. */
    std::string spliced = complete(V1, "+ total)", 3);
    check(features.completionCacheStats().hits == 3,
          "completion cache moved cursor hits");
    check(contains(spliced, "\"line\":6") &&
              !contains(spliced, "98765432"),
          "completion cache spliced range is the cursor word");
    std::string signature =
        complete(SIGNATURE_EDIT, "greet(\"greet\")", 2);
    check(features.completionCacheStats().misses == 2,
          "completion cache signature edit misses");
    check(contains(signature, "RETURNS IMMUTABLE VALUE integer"),
          "completion cache signature detail updated");
    std::string renamed =
        complete(RENAME_EDIT, "salute(\"greet\")", 2);
    check(features.completionCacheStats().misses == 3,
          "completion cache rename misses");
    check(contains(renamed, "\"label\":\"salute\"") &&
              !contains(renamed, "\"label\":\"greet\""),
          "completion cache rename label updated");
}


/* Bare and SHARED container trait and inherent implements
   are distinct in hover, completion, document symbols,
   and semantic token resolution: each receiver form
   resolves only to its exact implement, including a
   generic Map pattern. */
static void container_trait_session() {
    using namespace freya::lsp;
    static const char *TEXT =
        "FROM std IMPORT typing\n"
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Show\n"
        "IMPLEMENT Show FOR ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: ARRAY OF integer) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"bare\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT ARRAY\n"
        "IMPLEMENT Show FOR SHARED ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SHARED ARRAY OF integer) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"shared\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT ARRAY\n"
        "GENERIC IMPLEMENT Show FOR Map OF K TO V WHERE K: Hash, V: typing::AnyType:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: Map OF K TO V) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"bare map\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT Map\n"
        "GENERIC IMPLEMENT Show FOR SHARED Map OF K TO V WHERE K: Hash, V: typing::AnyType:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SHARED Map OF K TO V) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"shared map\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT Map\n"
        "IMPLEMENT ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION tag(IMMUTABLE VALUE SELF: ARRAY OF integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN 1\n"
        "\tEND FUNCTION tag\n"
        "END IMPLEMENT ARRAY\n"
        "IMPLEMENT SHARED ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION tag(IMMUTABLE VALUE SELF: SHARED ARRAY OF integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN 2\n"
        "\tEND FUNCTION tag\n"
        "END IMPLEMENT ARRAY\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1 END\n"
        "\tIMMUTABLE VALUE VARIABLE ys: SHARED ARRAY OF integer = xs AS SHARED ARRAY OF integer\n"
        "\tIMMUTABLE VALUE VARIABLE m: Map OF string TO integer = Map OF string TO integer { \"a\": 1 }\n"
        "\tIMMUTABLE VALUE VARIABLE sm: SHARED Map OF string TO integer = m AS SHARED Map OF string TO integer\n"
        "\tprint(xs.show())\n"
        "\tprint(ys.show())\n"
        "\tprint(m.show())\n"
        "\tprint(sm.show())\n"
        "\tprint(xs.tag())\n"
        "\tprint(ys.tag())\n"
        "END FUNCTION main\n";
    Index index;
    Features features(index, PositionEncoding::Utf8,
                      ServerOptions{});
    auto snapshot = ParsedAst::build(
        "file:///containers/main.frey",
        "/containers/main.frey", TEXT, 1, false);
    index.updateDynamic(snapshot);
    auto call = [&](auto method, const char *needle,
                    int offset) {
        JsonBuilder json;
        std::size_t at = std::string(TEXT).find(needle) +
                         static_cast<std::size_t>(offset);
        JsonBuilder::Value result =
            (features.*method)(json, snapshot, at);
        json.setRoot(result);
        return json.serialize();
    };
    std::string bare_hover =
        call(&Features::hover, "xs.show()", 4);
    check(contains(bare_hover, "ARRAY OF integer::show") &&
              !contains(bare_hover,
                        "SHARED ARRAY OF integer::show"),
          "container hover bare exact form");
    std::string shared_hover =
        call(&Features::hover, "ys.show()", 4);
    check(contains(shared_hover,
                   "SHARED ARRAY OF integer::show"),
          "container hover shared exact form");
    std::string map_hover = call(&Features::hover, "m.show()", 3);
    check(contains(map_hover, "Map OF K TO V::show") &&
              !contains(map_hover, "SHARED Map OF K TO V::show"),
          "container hover generic bare map");
    std::string shared_map_hover =
        call(&Features::hover, "sm.show()", 4);
    check(contains(shared_map_hover,
                   "SHARED Map OF K TO V::show"),
          "container hover generic shared map");
    std::string bare_tag_hover =
        call(&Features::hover, "xs.tag()", 4);
    check(contains(bare_tag_hover, "ARRAY OF integer::tag") &&
              !contains(bare_tag_hover,
                        "SHARED ARRAY OF integer::tag"),
          "container hover inherent bare exact form");
    std::string shared_tag_hover =
        call(&Features::hover, "ys.tag()", 4);
    check(contains(shared_tag_hover,
                   "SHARED ARRAY OF integer::tag"),
          "container hover inherent shared exact form");
    std::string bare_completion =
        call(&Features::completion, "xs.show()", 3);
    check(contains(bare_completion, "ARRAY OF integer::show") &&
              !contains(bare_completion,
                        "SHARED ARRAY OF integer::show") &&
              contains(bare_completion, "\"label\":\"push\""),
          "container completion bare exact form");
    std::string shared_completion =
        call(&Features::completion, "ys.show()", 3);
    check(contains(shared_completion,
                   "SHARED ARRAY OF integer::show") &&
              contains(shared_completion, "\"label\":\"push\""),
          "container completion shared exact form");
    {
        JsonBuilder json;
        JsonBuilder::Value result =
            features.documentSymbols(json, snapshot, false);
        json.setRoot(result);
        std::string symbols = json.serialize();
        check(contains(symbols,
                       "\"containerName\":\"ARRAY OF integer\"") &&
                  contains(
                      symbols,
                      "\"containerName\":\"SHARED ARRAY OF "
                      "integer\"") &&
                  contains(symbols,
                           "\"containerName\":\"Map OF K TO V\"") &&
                  contains(symbols,
                           "\"containerName\":\"SHARED Map OF K "
                           "TO V\""),
              "container document symbols exact forms");
    }
    {
        JsonBuilder json;
        JsonBuilder::Value result = features.semanticTokens(
            json, snapshot, std::nullopt);
        json.setRoot(result);
        check(contains(json.serialize(), "\"data\":["),
              "container semantic tokens answered");
    }
}

/* One alias name in three modules names three declarations:
   alpha Rows is the bare form, beta Rows is the SHARED form,
   and the main Rows is a bare string array. Exact-form member
   resolution expands each alias through its own declaration,
   qualified or not, never through a same-named alias in
   another module. */
static void alias_identity_session(const std::string &root) {
    using namespace freya::lsp;
    std::string dir = root + "/alias-identity";
    make_dir(dir);
    static const char *ALPHA =
        "PUBLIC TYPE Rows = ARRAY OF integer\n"
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Show\n"
        "IMPLEMENT Show FOR ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: ARRAY OF integer) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"alpha bare\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT ARRAY\n";
    static const char *BETA =
        "PUBLIC TYPE Rows = SHARED ARRAY OF integer\n"
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Show\n"
        "IMPLEMENT Show FOR SHARED ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SHARED ARRAY OF integer) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"beta shared\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT ARRAY\n";
    static const char *ALIAS_MAIN =
        "FROM alpha IMPORT alpha\n"
        "FROM beta IMPORT beta\n"
        "PRIVATE TYPE Rows = ARRAY OF string\n"
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Show\n"
        "IMPLEMENT Show FOR ARRAY OF string:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: ARRAY OF string) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"main strings\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT ARRAY\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE a: alpha::Rows = ARRAY 1 END\n"
        "\tIMMUTABLE VALUE VARIABLE b: beta::Rows = ARRAY 1 END AS SHARED ARRAY OF integer\n"
        "\tIMMUTABLE VALUE VARIABLE ys: Rows = ARRAY \"x\" END\n"
        "\tprint(a.show())\n"
        "\tprint(b.show())\n"
        "\tprint(ys.show())\n"
        "END FUNCTION main\n";
    check(write_file(dir + "/alpha.frey", ALPHA),
          "alias identity write alpha");
    check(write_file(dir + "/beta.frey", BETA),
          "alias identity write beta");
    check(write_file(dir + "/main.frey", ALIAS_MAIN),
          "alias identity write main");
    check(write_file(
              dir + "/build.frey",
              "FROM std IMPORT build\n"
              "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
              "\tb.crate(\"alpha\", root: \"alpha.frey\")\n"
              "\tb.crate(\"beta\", root: \"beta.frey\")\n"
              "\tIMMUTABLE VALUE VARIABLE app: build::Target = b.freya_test(\"app\", entry: \"main.frey\")\n"
              "\tRETURN b.graph(ARRAY app END)\n"
              "END FUNCTION targets\n"),
          "alias identity write build");
    Index index;
    index.setWorkspaceRoots({dir});
    Features features(index, PositionEncoding::Utf8,
                      ServerOptions{});
    auto add = [&](const char *name, const char *text) {
        std::string path = dir + "/" + name;
        auto snapshot = ParsedAst::build(
            "file://" + path, path, text, 1, false);
        index.updateDynamic(snapshot);
        return snapshot;
    };
    add("alpha.frey", ALPHA);
    add("beta.frey", BETA);
    auto snapshot = add("main.frey", ALIAS_MAIN);
    auto call = [&](auto method, const char *needle,
                    int offset) {
        JsonBuilder json;
        std::size_t at = std::string(ALIAS_MAIN).find(needle) +
                         static_cast<std::size_t>(offset);
        JsonBuilder::Value result =
            (features.*method)(json, snapshot, at);
        json.setRoot(result);
        return json.serialize();
    };
    std::string alpha_hover =
        call(&Features::hover, "a.show()", 3);
    check(contains(alpha_hover, "ARRAY OF integer::show") &&
              !contains(alpha_hover,
                        "SHARED ARRAY OF integer::show"),
          "alias identity alpha qualified bare hover");
    std::string beta_hover =
        call(&Features::hover, "b.show()", 3);
    check(contains(beta_hover,
                   "SHARED ARRAY OF integer::show"),
          "alias identity beta qualified shared hover");
    std::string main_hover =
        call(&Features::hover, "ys.show()", 4);
    check(contains(main_hover, "ARRAY OF string::show"),
          "alias identity main unqualified hover");
    std::string alpha_completion =
        call(&Features::completion, "a.show()", 2);
    check(contains(alpha_completion,
                   "ARRAY OF integer::show") &&
              !contains(alpha_completion,
                        "SHARED ARRAY OF integer::show") &&
              !contains(alpha_completion,
                        "ARRAY OF string::show"),
          "alias identity alpha completion exact form");
    std::string beta_completion =
        call(&Features::completion, "b.show()", 2);
    check(contains(beta_completion,
                   "SHARED ARRAY OF integer::show") &&
              !contains(beta_completion,
                        "ARRAY OF string::show"),
          "alias identity beta completion exact form");
    std::string beta_definition =
        call(&Features::definition, "b.show()", 3);
    check(contains(beta_definition, "beta.frey") &&
              !contains(beta_definition, "alpha.frey"),
          "alias identity beta definition module");
    for (const char *name :
         {"alpha.frey", "beta.frey", "main.frey", "build.frey"}) {
        std::remove((dir + "/" + name).c_str());
    }
    remove_dir(dir);
}


/* Symbol surfaces: EXPORT GENERIC WHERE, CONSTANT,
   IMPLEMENT, lambda CAPTURE, SELECT bindings, core
   methods, Task, Channel, builtins, JsonValue, AnyType,
   and quickfixes must preserve the written form and never
   silently choose a wrong candidate. */
static void symbol_surfaces_session(const std::string &root) {
    using namespace freya::lsp;
    static const char *TEXT =
        "FROM std IMPORT typing\n"
        "FROM std IMPORT asynchronous\n"
        "EXPORT IMMUTABLE VALUE CONSTANT LIMIT: integer = 42\n"
        "EXPORT GENERIC STRUCTURE Box WHERE T: typing::AnyType:\n"
        "\tPUBLIC IMMUTABLE VALUE FIELD value: T\n"
        "END STRUCTURE Box\n"
        "EXPORT GENERIC TRAIT ConvertBox WHERE T: typing::AnyType:\n"
        "\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE T\n"
        "END TRAIT ConvertBox\n"
        "GENERIC IMPLEMENT ConvertBox FOR Box OF T WHERE T: typing::AnyType:\n"
        "\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: Box OF T) RETURNS IMMUTABLE VALUE T:\n"
        "\t\tRETURN SELF.value\n"
        "\tEND FUNCTION convert\n"
        "END IMPLEMENT Box\n"
        "EXPORT GENERIC FUNCTION identity(IMMUTABLE VALUE value: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE T:\n"
        "\tRETURN value\n"
        "END FUNCTION identity\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE total: integer = LIMIT\n"
        "\tIMMUTABLE VALUE VARIABLE add: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE total (IMMUTABLE VALUE step: integer) RETURNS IMMUTABLE VALUE integer THEN step + total\n"
        "\tIMMUTABLE VALUE VARIABLE maybe: Maybe OF integer = Some(total)\n"
        "\tIMMUTABLE VALUE VARIABLE jobs: Channel OF integer = NEW Channel OF integer(capacity: 0)\n"
        "\tIMMUTABLE VALUE VARIABLE task: Task OF integer = asynchronous::spawn_task(ASYNCHRONOUS ANONYMOUS FUNCTION () RETURNS IMMUTABLE VALUE integer THEN total)\n"
        "\tIMMUTABLE VALUE VARIABLE doc: JsonValue = JsonValue::String(\"x\")\n"
        "\tprint(identity(total))\n"
        "\tprint(add(total))\n"
        "\tprint(maybe.value_or(0))\n"
        "\tprint(jobs.send(total))\n"
        "\tprint(task.is_done())\n"
        "\tSELECT:\n"
        "\t\tCASE MUTABLE VALUE received = jobs.recv():\n"
        "\t\t\tprint(received.value_or(0))\n"
        "\t\tEND\n"
        "\t\tCASE MUTABLE VALUE sent = jobs.send(total):\n"
        "\t\t\tprint(sent)\n"
        "\t\tEND\n"
        "\t\tCASE AFTER(50):\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tpanic(\"boom\")\n"
        "END FUNCTION main\n";
    Index index;
    Features features(index, PositionEncoding::Utf8,
                      ServerOptions{});
    auto snapshot = ParsedAst::build(
        "file:///surfaces/main.frey", "/surfaces/main.frey",
        TEXT, 1, false);
    index.updateDynamic(snapshot);
    auto at = [&](const char *needle, int offset) {
        return std::string(TEXT).find(needle) +
               static_cast<std::size_t>(offset);
    };
    auto call = [&](auto method, const char *needle, int offset) {
        JsonBuilder json;
        JsonBuilder::Value result =
            (features.*method)(json, snapshot, at(needle, offset));
        json.setRoot(result);
        return json.serialize();
    };
    auto hover = [&](const char *needle, int offset) {
        return call(&Features::hover, needle, offset);
    };
    check(contains(hover("LIMIT: integer", 1),
                   "EXPORT IMMUTABLE VALUE CONSTANT LIMIT: integer = 42"),
          "surfaces constant hover exact");
    check(contains(hover("total: integer = LIMIT", 17),
                   "EXPORT IMMUTABLE VALUE CONSTANT LIMIT"),
          "surfaces constant use hover");
    check(contains(hover("Box WHERE", 1),
                   "EXPORT GENERIC STRUCTURE Box WHERE T: typing::AnyType"),
          "surfaces generic struct hover");
    check(contains(hover("identity(IMMUTABLE", 2),
                   "EXPORT GENERIC FUNCTION identity(IMMUTABLE VALUE value: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE T"),
          "surfaces generic function hover");
    check(!contains(hover("identity(IMMUTABLE", 2), "identity OF T"),
          "surfaces generic function no invented OF");
    check(contains(hover("identity(total)", 2),
                   "WHERE T: typing::AnyType"),
          "surfaces generic function use hover");
    check(contains(hover("convert(IMMUTABLE VALUE SELF: Box", 2),
                   "GENERIC IMPLEMENT ConvertBox FOR Box OF T WHERE T: typing::AnyType"),
          "surfaces implement hover context");
    check(contains(hover("END FUNCTION identity", 14),
                   "EXPORT GENERIC FUNCTION identity"),
          "surfaces named END hover");
    check(contains(call(&Features::definition,
                        "END FUNCTION identity", 14),
                   "main.frey"),
          "surfaces named END definition");
    {
        JsonBuilder json;
        JsonBuilder::Value result = features.references(
            json, snapshot, at("identity(IMMUTABLE", 2), true);
        json.setRoot(result);
        std::string refs = json.serialize();
        check(contains(refs, "\"line\":16") &&
                  contains(refs, "\"line\":24"),
              "surfaces generic references include END and use");
    }
    check(contains(hover("CAPTURE IMMUTABLE VALUE total", 25),
                   "IMMUTABLE VALUE VARIABLE total: integer"),
          "surfaces capture name hover");
    check(contains(hover("step: integer", 1),
                   "IMMUTABLE VALUE step: integer"),
          "surfaces lambda parameter mode hover");
    check(contains(hover("add: Function", 1), "CAPTURE IMMUTABLE VALUE total") &&
              contains(hover("add: Function", 1), "ANONYMOUS FUNCTION"),
          "surfaces lambda variable captures hover");
    check(contains(call(&Features::signatureHelp, "add(total)", 5),
                   "IMMUTABLE VALUE step: integer"),
          "surfaces lambda signature help");
    check(contains(hover("Some(total)", 1), "Maybe::Some") &&
              !contains(hover("Some(total)", 1), "ENUMERATION Maybe"),
          "surfaces bare Some hover not type");
    check(contains(hover("maybe.value_or", 7),
                   "Maybe OF integer::value_or") &&
              contains(hover("maybe.value_or", 7),
                       "IMMUTABLE VALUE fallback: integer"),
          "surfaces core Maybe hover substituted");
    check(contains(call(&Features::signatureHelp,
                        "maybe.value_or(0)", 16),
                   "fallback: integer"),
          "surfaces core signature help");
    check(contains(hover("jobs.send", 6),
                   "Channel OF integer::send") &&
              contains(hover("jobs.send", 6),
                       "IMMUTABLE VALUE value: integer"),
          "surfaces channel core hover");
    check(contains(hover("task.is_done", 6),
                   "Task OF integer::is_done"),
          "surfaces task core hover");
    check(contains(hover("Channel OF integer = NEW", 1),
                   "Channel OF T"),
          "surfaces channel type hover generic form");
    check(contains(hover("Task OF integer", 1), "Task OF T"),
          "surfaces task type hover generic form");
    check(contains(hover("JsonValue = JsonValue::String", 1),
                   "Object(IMMUTABLE VALUE value: Map OF string TO JsonValue)"),
          "surfaces JsonValue definition hover");
    check(contains(hover("JsonValue::String", 12),
                   "JsonValue::String(IMMUTABLE VALUE value: string)"),
          "surfaces JsonValue variant hover");
    check(contains(call(&Features::definition,
                        "JsonValue::String", 12),
                   "null"),
          "surfaces JsonValue definition no source");
    check(contains(hover("panic(", 1), "FUNCTION panic") &&
              contains(hover("panic(", 1), "never"),
          "surfaces panic hover");
    check(contains(call(&Features::signatureHelp, "print(total)", 7),
                   "FUNCTION print"),
          "surfaces builtin signature help");
    check(contains(hover("received = jobs.recv", 1),
                   "MUTABLE VALUE received: Maybe OF integer"),
          "surfaces select recv binding");
    check(contains(hover("sent = jobs.send", 1),
                   "MUTABLE VALUE sent: boolean"),
          "surfaces select send binding");
    check(contains(hover("received.value_or", 10),
                   "Maybe OF integer::value_or"),
          "surfaces select recv core method");
    /* Completion: member, general, qualified JsonValue. */
    std::string member =
        call(&Features::completion, "jobs.send", 5);
    check(contains(member, "\"label\":\"send\"") &&
              contains(member, "Channel OF integer::send") &&
              contains(member, "\"label\":\"try_recv\""),
          "surfaces channel completion");
    std::string taskMember =
        call(&Features::completion, "task.is_done", 5);
    check(contains(taskMember, "\"label\":\"cancel\"") &&
              contains(taskMember, "Task OF integer::cancel"),
          "surfaces task completion");
    std::string general =
        call(&Features::completion, "print(total)", 2);
    check(contains(general, "\"label\":\"panic\"") &&
              contains(general, "\"label\":\"JsonValue\"") &&
              contains(general, "EXPORT IMMUTABLE VALUE CONSTANT LIMIT") &&
              !contains(general, "\"label\":\"step\"") &&
              !contains(general, "\"label\":\"received\"") &&
              !contains(general, "\"label\":\"convert\""),
          "surfaces general completion scope and builtins");
    std::string qualified =
        call(&Features::completion, "JsonValue::String", 11);
    check(contains(qualified, "\"label\":\"String\"") &&
              contains(qualified, "JsonValue::String(IMMUTABLE"),
          "surfaces JsonValue qualified completion");
    /* Document symbols hierarchy and detail. */
    {
        JsonBuilder json;
        JsonBuilder::Value result =
            features.documentSymbols(json, snapshot, true);
        json.setRoot(result);
        std::string symbols = json.serialize();
        check(contains(symbols, "GENERIC IMPLEMENT ConvertBox FOR Box OF T") &&
                  contains(symbols, "\"name\":\"T\"") &&
                  contains(symbols, "EXPORT IMMUTABLE VALUE CONSTANT LIMIT"),
              "surfaces document symbols implement typeparam constant");
    }
    {
        JsonBuilder json;
        JsonBuilder::Value result =
            features.workspaceSymbols(json, "identity");
        json.setRoot(result);
        check(contains(json.serialize(), "\"name\":\"identity\""),
              "surfaces workspace symbol generic function");
    }
    /* Quickfixes: mutability, type annotation, import
       candidates. */
    {
        static const char *FIX =
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tIMMUTABLE VALUE VARIABLE count: integer = 1\n"
            "\tcount = 2\n"
            "END FUNCTION main\n";
        auto fixSnap = ParsedAst::build(
            "file:///surfaces/fix.frey", "/surfaces/fix.frey",
            FIX, 1, false);
        index.updateDynamic(fixSnap);
        Diagnostic diagnostic;
        diagnostic.range = {std::string(FIX).find("count = 2"), 5};
        diagnostic.message =
            "cannot assign to 'count' because it is immutable";
        JsonBuilder json;
        JsonBuilder::Value result = features.codeActions(
            json, fixSnap, Range{{0, 0}, {10, 0}}, {diagnostic});
        json.setRoot(result);
        std::string actions = json.serialize();
        check(contains(actions, "\"newText\":\"MUTABLE\"") &&
                  !contains(actions, "IMMUTABLE VALUE MUTABLE"),
              "surfaces mutability quickfix replaces token");
    }
    {
        Diagnostic diagnostic;
        diagnostic.range = {at("total: integer", 0), 5};
        diagnostic.message = "missing type annotation for 'total'";
        diagnostic.help =
            "write 'IMMUTABLE VALUE VARIABLE total: ARRAY OF integer'";
        JsonBuilder json;
        JsonBuilder::Value result = features.codeActions(
            json, snapshot, Range{{0, 0}, {40, 0}}, {diagnostic});
        json.setRoot(result);
        check(contains(json.serialize(),
                       ": ARRAY OF integer"),
              "surfaces type annotation quickfix full type");
    }
    {
        std::string dir = root + "/surfaces-import";
        make_dir(dir);
        static const char *ALPHA =
            "EXPORT FUNCTION greet() RETURNS IMMUTABLE VALUE integer:\n"
            "\tRETURN 1\n"
            "END FUNCTION greet\n";
        static const char *BETA =
            "EXPORT FUNCTION greet() RETURNS IMMUTABLE VALUE string:\n"
            "\tRETURN \"x\"\n"
            "END FUNCTION greet\n";
        static const char *MAIN2 =
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(greet())\n"
            "END FUNCTION main\n";
        check(write_file(dir + "/alpha.frey", ALPHA),
              "surfaces import write alpha");
        check(write_file(dir + "/beta.frey", BETA),
              "surfaces import write beta");
        check(write_file(dir + "/main.frey", MAIN2),
              "surfaces import write main");
        check(write_file(
                  dir + "/build.frey",
                  "FROM std IMPORT build\n"
                  "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
                  "\tb.crate(\"alpha\", root: \"alpha.frey\")\n"
                  "\tb.crate(\"beta\", root: \"beta.frey\")\n"
                  "\tIMMUTABLE VALUE VARIABLE app: build::Target = b.freya_test(\"app\", entry: \"main.frey\")\n"
                  "\tRETURN b.graph(ARRAY app END)\n"
                  "END FUNCTION targets\n"),
              "surfaces import write build");
        Index importIndex;
        importIndex.setWorkspaceRoots({dir});
        Features importFeatures(importIndex,
                                PositionEncoding::Utf8,
                                ServerOptions{});
        auto addFile = [&](const char *name, const char *text) {
            std::string path = dir + "/" + name;
            auto snap = ParsedAst::build("file://" + path, path,
                                         text, 1, false);
            importIndex.updateDynamic(snap);
            return snap;
        };
        addFile("alpha.frey", ALPHA);
        addFile("beta.frey", BETA);
        auto mainSnap = addFile("main.frey", MAIN2);
        Diagnostic diagnostic;
        diagnostic.range = {std::string(MAIN2).find("greet()"), 5};
        diagnostic.message = "unknown name 'greet'";
        JsonBuilder json;
        JsonBuilder::Value result = importFeatures.codeActions(
            json, mainSnap, Range{{0, 0}, {10, 0}}, {diagnostic});
        json.setRoot(result);
        std::string actions = json.serialize();
        check(contains(actions, "from alpha") &&
                  contains(actions, "from beta") &&
                  contains(actions, "alpha::greet") &&
                  contains(actions, "beta::greet"),
              "surfaces import quickfix offers every candidate");
        for (const char *name :
             {"alpha.frey", "beta.frey", "main.frey", "build.frey"}) {
            std::remove((dir + "/" + name).c_str());
        }
        remove_dir(dir);
    }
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
                     "FROM std IMPORT build\n"
                     "\n"
                     "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
                     "\tb.crate(\"lib\", root: \"lib.frey\")\n"
                     "\tIMMUTABLE VALUE VARIABLE app: build::Target = b.freya_test(\"app\", entry: \"main.frey\")\n"
                     "\tRETURN b.graph(ARRAY app END)\n"
                     "END FUNCTION targets\n"),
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

    /* On-type formatting dedents ELSE and END to their
       opener as typed: both sit at body indent in this
       edit, and each answer replaces the leading tabs with
       the single tab of the IF line. */
    frame(in, "{\"jsonrpc\":\"2.0\",\"method\":"
              "\"textDocument/didChange\",\"params\":"
              "{\"textDocument\":{\"uri\":\"" +
                  main_uri +
                  "\",\"version\":2},\"contentChanges\":"
                  "[{\"text\":\"" +
                  json_escape(
                      "PRIVATE FUNCTION main() RETURNS "
                      "IMMUTABLE VALUE void:\n"
                      "\tIF TRUE:\n"
                      "\t\tprint(1)\n"
                      "\t\tELSE:\n"
                      "\t\tprint(2)\n"
                      "\t\tEND\n"
                      "END FUNCTION main\n") +
                  "\"}]}}");
    request(27, "textDocument/onTypeFormatting",
            "{\"textDocument\":{\"uri\":\"" + main_uri +
                "\"},\"position\":{\"line\":3,"
                "\"character\":7},\"ch\":\":\","
                "\"options\":{\"tabSize\":4,"
                "\"insertSpaces\":false}}");
    request(28, "textDocument/onTypeFormatting",
            "{\"textDocument\":{\"uri\":\"" + main_uri +
                "\"},\"position\":{\"line\":5,"
                "\"character\":5},\"ch\":\"D\","
                "\"options\":{\"tabSize\":4,"
                "\"insertSpaces\":false}}");
    frame(in, "{\"jsonrpc\":\"2.0\",\"method\":"
              "\"textDocument/didChange\",\"params\":"
              "{\"textDocument\":{\"uri\":\"" +
                  main_uri +
                  "\",\"version\":3},\"contentChanges\":"
                  "[{\"text\":\"" +
                  json_escape(MAIN) + "\"}]}}");

    /* An edit that breaks the file, then one that fixes it:
       diagnostics publish both ways. */
    frame(in, "{\"jsonrpc\":\"2.0\",\"method\":"
              "\"textDocument/didChange\",\"params\":"
              "{\"textDocument\":{\"uri\":\"" +
                  main_uri +
                  "\",\"version\":4},\"contentChanges\":"
                  "[{\"text\":\"" +
                  json_escape(std::string(MAIN) +
                              "\n"
                              "PRIVATE FUNCTION broken(:\n") +
                  "\"}]}}");
    frame(in, "{\"jsonrpc\":\"2.0\",\"method\":"
              "\"textDocument/didChange\",\"params\":"
              "{\"textDocument\":{\"uri\":\"" +
                  main_uri +
                  "\",\"version\":5},\"contentChanges\":"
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
    check(contains(output, "documentOnTypeFormattingProvider"),
          "on-type formatting advertised");
    check(contains(output, "\"id\":27") &&
              contains(output, "\"id\":28") &&
              contains(output, "\"newText\":\"\\t\""),
          "on-type ELSE and END dedent to opener");
    check(contains(output, "\"id\":99"), "shutdown answered");
    check(contains(output, "\"id\":100"),
          "request after shutdown answered with error");

    rich_session(root);
    cache_session(root);
    stamp_cache_session(root);
    stamp_protocol_session(root);
    linkage_session(root);
    database_session();
    completion_cache_session();
    container_trait_session();
    alias_identity_session(root);
    symbol_surfaces_session(root);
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
