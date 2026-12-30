#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <direct.h>
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "../test_util.h"
#include "unity.h"

/* Regression: every didChange rebuilt the checked snapshot
   from scratch even though the syntax snapshot of the same
   text had just lexed and parsed the entry file -- the
   loader lexed and parsed it a second time, so an edit in
   a 1600-function file paid the entry front end twice.
   The checked load now accepts the syntax snapshot's clean
   entry parse and deep-copies it into the load arena
   instead. The teeth are the reuse count and the stale
   guard: a supplied parse whose source does not match the
   entry source byte for byte is never reused, so an edit
   can never be checked against the previous version's
   tree, and an overlay signature change or an import
   change is seen at once through the reused entry. */

static char test_dir[256];

static const char *LIB =
    "PUBLIC FUNCTION add(IMMUTABLE VALUE left: integer, IMMUTABLE VALUE right: integer) "
    "RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN left + right\n"
    "END FUNCTION add\n";

static const char *MAIN =
    "FROM lib IMPORT lib\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tprint(lib::add(20, 22))\n"
    "END FUNCTION main\n";

typedef struct {
    int status;
    int has_errors;
    size_t functions;
    char diagnostics[8192];
    FreyaArena *arena;
} LoadResult;

typedef struct {
    const char *lib_text;
} OverlayContext;

static const char *overlay_read(void *raw, const char *path,
                                size_t *length_out) {
    OverlayContext *context = (OverlayContext *)raw;
    size_t length = strlen(path);
    if (context->lib_text == NULL || length < 8 ||
        strcmp(path + length - 8, "lib.frey") != 0) {
        return NULL;
    }
    *length_out = strlen(context->lib_text);
    return context->lib_text;
}

/* One checked load the way the language server runs it,
   with the entry parse the syntax snapshot retained. The
   supplied parse is built here from parse_source, which
   the stale case deliberately sets to the previous text. */
static LoadResult load_checked(FreyaModuleCache *cache,
                               const char *entry_source,
                               const char *parse_source,
                               const char *lib_overlay) {
    LoadResult result;
    FreyaDiagList diags;
    FreyaProgram program;
    FreyaCheckOptions options;
    OverlayContext context;
    FreyaSourceOverlay overlay;
    FreyaArena *parse_arena = freya_arena_new();
    FreyaDiagList parse_diags;
    FreyaLexResult lexed;
    FreyaParseResult parsed;
    FreyaEntryParse entry_parse;
    char entry_path[512];
    size_t i;
    size_t at = 0;
    memset(&result, 0, sizeof result);
    result.arena = freya_arena_new();
    freya_diag_init(&diags);
    freya_diag_init(&parse_diags);
    lexed = freya_lex(parse_arena, parse_source,
                      strlen(parse_source), &parse_diags);
    parsed = freya_parse(parse_arena, &lexed, &parse_diags);
    TEST_ASSERT_FALSE_MESSAGE(
        freya_diag_has_errors(&parse_diags),
        "supplied entry parse must be clean");
    entry_parse.program = &parsed.program;
    entry_parse.source = parse_source;
    entry_parse.length = strlen(parse_source);
    context.lib_text = lib_overlay;
    overlay.read = overlay_read;
    overlay.context = &context;
    snprintf(entry_path, sizeof entry_path, "%s/main.frey",
             test_dir);
    result.status =
        freya_load_program_source_overlay_cached_with_entry_parse(
            result.arena, entry_path, entry_source,
            strlen(entry_source), &overlay, cache, &entry_parse,
            &program, &diags, NULL);
    if (result.status == 0) {
        options.include_tests = 1;
        options.entry_tests_only = 1;
        options.require_main = 0;
        freya_check_with_options(result.arena, &program, &diags,
                                 options);
        result.functions = program.functions.count;
    }
    result.has_errors = freya_diag_has_errors(&diags);
    for (i = 0; i < diags.items.count; i++) {
        const FreyaDiag *diag =
            (const FreyaDiag *)freya_vec_get(&diags.items, i);
        const char *file = diag->file == NULL ? "" : diag->file;
        const char *base = strrchr(file, '/');
        int written = snprintf(
            result.diagnostics + at,
            sizeof result.diagnostics - at, "%s %s %s\n",
            diag->code_name, base == NULL ? file : base + 1,
            diag->message);
        if (written < 0) {
            break;
        }
        at += (size_t)written;
        if (at >= sizeof result.diagnostics) {
            break;
        }
    }
    freya_arena_free(parse_arena);
    return result;
}

static void begin_case(void) {
    static int counter;
#if defined(_WIN32)
    long pid = (long)GetCurrentProcessId();
#else
    long pid = (long)getpid();
#endif
    snprintf(test_dir, sizeof test_dir,
             "freya-regression-205-%ld-%ld-%d", pid,
             (long)time(NULL), counter++);
#if defined(_WIN32)
    TEST_ASSERT_EQUAL_INT(0, _mkdir(test_dir));
#else
    TEST_ASSERT_EQUAL_INT(0, mkdir(test_dir, 0700));
#endif
    test_write_file_in(
        test_dir, "build.frey",
        "FROM std IMPORT build\n"
        "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE "
        "build::Graph:\n"
        "\tb.crate(\"lib\", root: \"lib.frey\")\n"
        "\tIMMUTABLE VALUE VARIABLE app: build::Target = "
        "b.freya_test(\"app\", entry: \"main.frey\")\n"
        "\tRETURN b.graph(ARRAY app END)\n"
        "END FUNCTION targets\n");
    test_write_file_in(test_dir, "lib.frey", LIB);
    test_write_file_in(test_dir, "main.frey", MAIN);
}

void test_regression_205_lsp_didchange_rebuild(void) {
    FreyaModuleCache *cache = freya_module_cache_new();
    FreyaModuleCacheStats stats;
    LoadResult first;
    LoadResult edited;
    LoadResult stale;
    LoadResult broken;
    static const char *edited_main =
        "FROM lib IMPORT lib\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE total: string = lib::add(20, 22)\n"
        "\tprint(total)\n"
        "END FUNCTION main\n";

    begin_case();

    /* A clean supplied parse of the exact entry source is
       reused once; the checked result is the ordinary one. */
    first = load_checked(cache, MAIN, MAIN, NULL);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, first.status,
                                  first.diagnostics);
    TEST_ASSERT_FALSE_MESSAGE(first.has_errors,
                              first.diagnostics);
    freya_module_cache_stats(cache, &stats);
    TEST_ASSERT_EQUAL_size_t(1, stats.entry_parse_reuses);
    freya_arena_free(first.arena);

    /* An edit checked against its own new parse reuses
       again and reports the new body's error: reuse never
       serves the previous version's diagnostics. */
    edited = load_checked(cache, edited_main, edited_main,
                          NULL);
    TEST_ASSERT_TRUE_MESSAGE(edited.has_errors,
                             edited.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(edited.diagnostics, "main.frey"),
        edited.diagnostics);
    freya_module_cache_stats(cache, &stats);
    TEST_ASSERT_EQUAL_size_t(2, stats.entry_parse_reuses);
    freya_arena_free(edited.arena);

    /* The stale guard: the previous version's parse
       supplied beside the edited source is refused, the
       loader parses fresh, and the error is still the
       edited source's error. Without the byte comparison
       this load would check the old tree and report
       nothing. */
    stale = load_checked(cache, edited_main, MAIN, NULL);
    TEST_ASSERT_TRUE_MESSAGE(stale.has_errors,
                             stale.diagnostics);
    freya_module_cache_stats(cache, &stats);
    TEST_ASSERT_EQUAL_size_t(2, stats.entry_parse_reuses);
    freya_arena_free(stale.arena);

    /* An overlay signature change is seen through the
       reused entry at once: the importer error names the
       entry file, exactly as an uncached load reports. */
    {
        static const char *lib_v2 =
            "PUBLIC FUNCTION add(IMMUTABLE VALUE left: integer) RETURNS IMMUTABLE VALUE "
            "integer:\n"
            "\tRETURN left\n"
            "END FUNCTION add\n";
        LoadResult changed =
            load_checked(cache, MAIN, MAIN, lib_v2);
        TEST_ASSERT_TRUE_MESSAGE(changed.has_errors,
                                 changed.diagnostics);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(changed.diagnostics, "main.frey"),
            changed.diagnostics);
        freya_module_cache_stats(cache, &stats);
        TEST_ASSERT_EQUAL_size_t(3, stats.entry_parse_reuses);
        freya_arena_free(changed.arena);
    }

    /* An import change in the entry is the new parse's
       import graph, not the reused tree's old one:
       dropping the lib import drops the module and the
       call to it is diagnosed in the entry. */
    {
        static const char *no_lib =
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(lib::add(20, 22))\n"
            "END FUNCTION main\n";
        LoadResult dropped =
            load_checked(cache, no_lib, no_lib, NULL);
        TEST_ASSERT_TRUE_MESSAGE(dropped.has_errors,
                                 dropped.diagnostics);
        freya_arena_free(dropped.arena);
    }

    /* A broken entry never reaches reuse: the language
       server supplies no parse for it, and the ordinary
       cached load reports the parse diagnostic. */
    {
        static const char *broken_main =
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(1 +\n"
            "END FUNCTION main\n";
        FreyaDiagList diags;
        FreyaProgram program;
        char entry_path[512];
        int status;
        freya_diag_init(&diags);
        snprintf(entry_path, sizeof entry_path,
                 "%s/main.frey", test_dir);
        broken.arena = freya_arena_new();
        status = freya_load_program_source_overlay_cached(
            broken.arena, entry_path, broken_main,
            strlen(broken_main), NULL, cache, &program, &diags,
            NULL);
        TEST_ASSERT_EQUAL_INT(1, status);
        TEST_ASSERT_TRUE(freya_diag_has_errors(&diags));
        freya_arena_free(broken.arena);
    }

    freya_module_cache_free(cache);
}
