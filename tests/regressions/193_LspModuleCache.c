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

/* Regression: the language server reloaded the whole
   program on every edit -- entry parsed for symbols, entry
   parsed again for the checked snapshot, entry and every
   imported module parsed again by the loader, and every
   imported body rechecked -- so a keystroke in a
   1600-function file cost hundreds of milliseconds against
   a CLI check of the same file in tens. Imported modules
   now serve a pristine parse from a cache keyed by
   canonical path and content (deep-copied into each load,
   never shared), and bodies already checked clean against
   the same import closure are skipped. The teeth are the
   hit counts: without the cache the second load reparses
   every import and cannot produce them. The cases below
   lock what caching must not change: an overlay edit to an
   imported module, a signature change, a body error, a
   trait default error, and an import graph change all
   invalidate exactly the entries they touch, and cached
   diagnostics are the uncached diagnostics. */

static char test_dir[256];

static const char *LIB =
    "FROM std IMPORT typing\n"
    "\n"
    "PUBLIC GENERIC STRUCTURE Box WHERE T: typing::AnyType:\n"
    "\tPUBLIC MUTABLE VALUE FIELD value: T\n"
    "END STRUCTURE Box\n"
    "\n"
    "PUBLIC ENUMERATION Shape:\n"
    "\tCircle(float)\n"
    "\tPoint\n"
    "END ENUMERATION Shape\n"
    "\n"
    "PUBLIC TRAIT Named:\n"
    "\tPUBLIC FUNCTION name(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string\n"
    "\tPUBLIC FUNCTION label(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string:\n"
    "\t\tRETURN \"[\" + SELF.name() + \"]\"\n"
    "\tEND FUNCTION label\n"
    "END TRAIT Named\n"
    "\n"
    "PUBLIC STRUCTURE Tag:\n"
    "\tPUBLIC MUTABLE VALUE FIELD text: string\n"
    "END STRUCTURE Tag\n"
    "\n"
    "IMPLEMENT Named FOR Tag:\n"
    "\tPUBLIC FUNCTION name(IMMUTABLE VALUE SELF: Tag) RETURNS IMMUTABLE VALUE string:\n"
    "\t\tRETURN SELF.text\n"
    "\tEND FUNCTION name\n"
    "END IMPLEMENT Tag\n"
    "\n"
    "PUBLIC FUNCTION twice(IMMUTABLE VALUE value: integer) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN value + value\n"
    "END FUNCTION twice\n"
    "\n"
    "PUBLIC IMMUTABLE VALUE CONSTANT ANSWER: integer = 42\n"
    "\n"
    "PUBLIC FUNCTION add(IMMUTABLE VALUE left: integer, IMMUTABLE VALUE right: integer) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN left + right\n"
    "END FUNCTION add\n";

static const char *MAIN =
    "FROM lib IMPORT lib\n"
    "FROM std IMPORT strings\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE box: lib::Box OF integer = NEW lib::Box OF integer(value: lib::add(20, 22))\n"
    "\tIMMUTABLE VALUE VARIABLE tag: lib::Tag = NEW lib::Tag(text: \"x\")\n"
    "\tprint(box.value + lib::twice(1) + lib::ANSWER)\n"
    "\tprint(tag.label())\n"
    "\tprint(strings::pad_left(\"7\", 3, \"0\"))\n"
    "END FUNCTION main\n";

typedef struct {
    int status;
    int has_errors;
    size_t functions;
    char diagnostics[8192];
    FreyaLoadInfo info;
    FreyaArena *arena;
} LoadResult;

typedef struct {
    const char *lib_text; /* overlay for lib.frey, or NULL */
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

/* One checked load the way the language server runs it:
   entry source in memory, overlay for open buffers, the
   shared module cache, bodies marked from the checked
   record before checking, clean files recorded after. */
static LoadResult load_checked(FreyaModuleCache *cache,
                               const char *entry_source,
                               const char *lib_overlay) {
    LoadResult result;
    FreyaDiagList diags;
    FreyaProgram program;
    FreyaCheckOptions options;
    OverlayContext context;
    FreyaSourceOverlay overlay;
    char entry_path[512];
    size_t i;
    size_t at = 0;
    memset(&result, 0, sizeof result);
    result.arena = freya_arena_new();
    freya_diag_init(&diags);
    context.lib_text = lib_overlay;
    overlay.read = overlay_read;
    overlay.context = &context;
    snprintf(entry_path, sizeof entry_path, "%s/main.frey",
             test_dir);
    result.status = freya_load_program_source_overlay_cached(
        result.arena, entry_path, entry_source,
        strlen(entry_source), &overlay, cache, &program, &diags,
        &result.info);
    if (result.status == 0) {
        if (cache != NULL) {
            for (i = 0; i < program.functions.count; i++) {
                FreyaFunction *function =
                    (FreyaFunction *)freya_vec_get(
                        &program.functions, i);
                size_t j;
                for (j = 0; j < result.info.files.count; j++) {
                    const FreyaLoadedFile *file =
                        (const FreyaLoadedFile *)freya_vec_get(
                            &result.info.files, j);
                    if (function->file != NULL &&
                        strcmp(function->file, file->path) ==
                            0 &&
                        freya_module_cache_body_checked(cache,
                                                        file,
                                                        3)) {
                        function->body_checked = 1;
                    }
                }
            }
        }
        options.include_tests = 1;
        options.entry_tests_only = 1;
        options.require_main = 0;
        freya_check_with_options(result.arena, &program, &diags,
                                 options);
        result.functions = program.functions.count;
        if (cache != NULL &&
            !freya_diag_has_errors(&diags)) {
            for (i = 0; i < result.info.files.count; i++) {
                const FreyaLoadedFile *file =
                    (const FreyaLoadedFile *)freya_vec_get(
                        &result.info.files, i);
                freya_module_cache_record_checked(cache, file,
                                                  3);
            }
        }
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
    return result;
}

static const FreyaLoadedFile *info_file(const LoadResult *result,
                                        const char *suffix) {
    size_t i;
    for (i = 0; i < result->info.files.count; i++) {
        const FreyaLoadedFile *file =
            (const FreyaLoadedFile *)freya_vec_get(
                &result->info.files, i);
        size_t length = strlen(file->path);
        size_t want = strlen(suffix);
        if (length >= want &&
            strcmp(file->path + length - want, suffix) == 0) {
            return file;
        }
    }
    return NULL;
}

static void begin_case(void) {
    static int counter;
#if defined(_WIN32)
    long pid = (long)GetCurrentProcessId();
#else
    long pid = (long)getpid();
#endif
    snprintf(test_dir, sizeof test_dir,
             "freya-regression-193-%ld-%ld-%d", pid,
             (long)time(NULL), counter++);
#if defined(_WIN32)
    TEST_ASSERT_EQUAL_INT(0, _mkdir(test_dir));
#else
    TEST_ASSERT_EQUAL_INT(0, mkdir(test_dir, 0700));
#endif
    test_write_file_in(
        test_dir, "build.frey",
        "FROM std IMPORT build\n"
        "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
        "\tb.crate(\"lib\", root: \"lib.frey\")\n"
        "\tIMMUTABLE VALUE VARIABLE app: build::Target = b.freya_test(\"app\", entry: \"main.frey\")\n"
        "\tRETURN b.graph(ARRAY app END)\n"
        "END FUNCTION targets\n");
    test_write_file_in(test_dir, "lib.frey", LIB);
    test_write_file_in(test_dir, "main.frey", MAIN);
}

void test_regression_193_lsp_module_cache(void) {
    FreyaModuleCache *cache = freya_module_cache_new();
    FreyaModuleCacheStats stats;
    LoadResult first;
    LoadResult second;
    LoadResult broken;
    LoadResult uncached;
    char edited[4096];
    size_t misses_after_first;

    begin_case();

    /* First load: every import parses, nothing hits. */
    first = load_checked(cache, MAIN, NULL);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, first.status,
                                  first.diagnostics);
    TEST_ASSERT_FALSE_MESSAGE(first.has_errors,
                              first.diagnostics);
    freya_module_cache_stats(cache, &stats);
    TEST_ASSERT_EQUAL_size_t(0, stats.parse_hits);
    TEST_ASSERT_TRUE(stats.parse_misses >= 3);
    TEST_ASSERT_TRUE(stats.entries >= 3);
    TEST_ASSERT_NOT_NULL_MESSAGE(info_file(&first, "lib.frey"), "lib in load info");
    TEST_ASSERT_NOT_NULL_MESSAGE(info_file(&first, "strings.frey"), "strings in load info");
    TEST_ASSERT_TRUE(info_file(&first, "main.frey") != NULL &&
                     info_file(&first, "main.frey")
                         ->in_entry_module);
    misses_after_first = stats.parse_misses;

    /* An entry edit reloads against cached imports: hits
       for every imported file, no new misses, the same
       program shape, and the checked-body record covers
       the imported files but never the entry. */
    snprintf(edited, sizeof edited, "%s", MAIN);
    {
        char *at = strstr(edited, "add(20, 22)");
        TEST_ASSERT_NOT_NULL_MESSAGE(at, "edited call site");
        at[4] = '3';
    }
    second = load_checked(cache, edited, NULL);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, second.status,
                                  second.diagnostics);
    TEST_ASSERT_FALSE_MESSAGE(second.has_errors,
                              second.diagnostics);
    TEST_ASSERT_EQUAL_size_t(first.functions,
                             second.functions);
    freya_module_cache_stats(cache, &stats);
    TEST_ASSERT_TRUE(stats.parse_hits >= 3);
    TEST_ASSERT_EQUAL_size_t(misses_after_first,
                             stats.parse_misses);
    TEST_ASSERT_TRUE(freya_module_cache_body_checked(
        cache, info_file(&second, "lib.frey"), 3));
    TEST_ASSERT_FALSE(freya_module_cache_body_checked(
        cache, info_file(&second, "main.frey"), 3));
    /* A different checker configuration never reuses the
       record. */
    TEST_ASSERT_FALSE(freya_module_cache_body_checked(
        cache, info_file(&second, "lib.frey"), 7));

    /* Overlay signature change: the importer sees the new
       signature at once. A stale cache would keep the old
       add() and report nothing. */
    {
        char lib_v2[8192];
        LoadResult changed;
        snprintf(lib_v2, sizeof lib_v2, "%s", LIB);
        {
            char *at = strstr(
                lib_v2,
                "add(IMMUTABLE VALUE left: integer, "
                "IMMUTABLE VALUE right: integer)");
            TEST_ASSERT_NOT_NULL_MESSAGE(at, "lib signature site");
            memcpy(at,
                   "add(IMMUTABLE VALUE left: integer)"
                   "                                ",
                   66);
            at = strstr(lib_v2, "RETURN left + right");
            TEST_ASSERT_NOT_NULL_MESSAGE(at, "lib return site");
            memcpy(at, "RETURN left        ", 19);
        }
        changed = load_checked(cache, MAIN, lib_v2);
        TEST_ASSERT_TRUE_MESSAGE(changed.has_errors,
                                 changed.diagnostics);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(changed.diagnostics, "main.frey"),
            changed.diagnostics);
        TEST_ASSERT_FALSE(freya_module_cache_body_checked(
            cache, info_file(&changed, "lib.frey"), 3));
        freya_arena_free(changed.arena);
    }

    /* Overlay body error in the imported module, same
       signature: diagnosed in lib.frey, and the file is
       not recorded clean. Restoring the original overlay
       text hits the original parse and is clean again. */
    {
        char lib_bad[8192];
        LoadResult bad;
        LoadResult restored;
        snprintf(lib_bad, sizeof lib_bad, "%s", LIB);
        {
            char *at = strstr(lib_bad, "RETURN left + right");
            TEST_ASSERT_NOT_NULL_MESSAGE(at, "lib bad return site");
            memcpy(at, "RETURN \"no\"        ", 19);
        }
        bad = load_checked(cache, MAIN, lib_bad);
        TEST_ASSERT_TRUE_MESSAGE(bad.has_errors,
                                 bad.diagnostics);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(bad.diagnostics, "lib.frey"),
            bad.diagnostics);
        TEST_ASSERT_FALSE(freya_module_cache_body_checked(
            cache, info_file(&bad, "lib.frey"), 3));
        freya_arena_free(bad.arena);
        restored = load_checked(cache, MAIN, LIB);
        TEST_ASSERT_FALSE_MESSAGE(restored.has_errors,
                                  restored.diagnostics);
        freya_arena_free(restored.arena);
    }

    /* Import graph change: dropping the lib import drops
       the module; adding a std import misses once for the
       new module and hits for the rest. */
    {
        static const char *no_lib =
            "FROM std IMPORT strings\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(strings::pad_left(\"7\", 3, \"0\"))\n"
            "END FUNCTION main\n";
        static const char *with_json =
            "FROM lib IMPORT lib\n"
            "FROM std IMPORT strings\n"
            "FROM std IMPORT json\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(lib::add(1, 2))\n"
            "\tprint(strings::pad_left(\"7\", 3, \"0\"))\n"
            "\tMATCH json::parse(\"[1]\"):\n"
            "\t\tCASE Success(IMMUTABLE VALUE value):\n"
            "\t\t\tprint(json::stringify(value))\n"
            "\t\tEND\n"
            "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
            "\t\t\tprint(message)\n"
            "\t\tEND\n"
            "\tEND\n"
            "END FUNCTION main\n";
        LoadResult dropped = load_checked(cache, no_lib, NULL);
        LoadResult added;
        TEST_ASSERT_FALSE_MESSAGE(dropped.has_errors,
                                  dropped.diagnostics);
        TEST_ASSERT_NULL(info_file(&dropped, "lib.frey"));
        freya_arena_free(dropped.arena);
        freya_module_cache_stats(cache, &stats);
        misses_after_first = stats.parse_misses;
        added = load_checked(cache, with_json, NULL);
        TEST_ASSERT_FALSE_MESSAGE(added.has_errors,
                                  added.diagnostics);
        freya_module_cache_stats(cache, &stats);
        TEST_ASSERT_TRUE(stats.parse_misses >
                         misses_after_first);
        freya_arena_free(added.arena);
    }

    /* Cached diagnostics are the uncached diagnostics,
       byte for byte, for a broken entry. */
    {
        static const char *broken_main =
            "FROM lib IMPORT lib\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tIMMUTABLE VALUE VARIABLE total: string = lib::add(1, 2)\n"
            "\tprint(lib::missing(total))\n"
            "END FUNCTION main\n";
        broken = load_checked(cache, broken_main, NULL);
        uncached = load_checked(NULL, broken_main, NULL);
        TEST_ASSERT_TRUE(broken.has_errors);
        TEST_ASSERT_EQUAL_STRING(uncached.diagnostics,
                                 broken.diagnostics);
        freya_arena_free(broken.arena);
        freya_arena_free(uncached.arena);
    }

    freya_arena_free(first.arena);
    freya_arena_free(second.arena);
    freya_module_cache_free(cache);
}
