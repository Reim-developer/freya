#define _POSIX_C_SOURCE 200809L

#include "testing/runner.h"
#include "core/util.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <io.h>
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "core/alloc.h"
#include "freya/build_file.h"
#include "freya/checker.h"
#include "freya/compiler.h"
#include "freya/core.h"
#include "freya/loader.h"
#include "freya/jit.h"
#include "freya/vm.h"

/* The freya test runner: discovery, per-file loading, and
   per-test execution with captured stdout. Test semantics live in
   the checker/compiler/VM; this file owns only the command-line
   surface: which files, which tests, what is printed, and the
   exit status.

   Which files: explicit paths name files or directories to
   discover in. With no paths inside a project (a build.frey
   in the working directory) the declared freya_test targets
   are the suite, exactly as declared; a *_test.frey file in
   the project that no target declares is a diagnostic, not
   a silent skip. With no paths and no build.frey, the
   current directory is discovered as before. */

typedef struct {
    char **items;
    size_t count;
    size_t capacity;
} PathList;

static char *xstrdup(const char *text) {
    size_t length = strlen(text) + 1;
    char *copy = (char *)freya_xrealloc(NULL, length);
    memcpy(copy, text, length);
    return copy;
}

static void path_list_push(PathList *list, char *path) {
    if (list->count == list->capacity) {
        list->capacity = list->capacity == 0 ? 16 : list->capacity * 2;
        list->items = (char **)freya_xrealloc(
            list->items, list->capacity * sizeof *list->items);
    }
    list->items[list->count++] = path;
}

static int has_suffix(const char *path, const char *suffix) {
    size_t path_length = strlen(path);
    size_t suffix_length = strlen(suffix);
    return path_length >= suffix_length &&
           strcmp(path + path_length - suffix_length, suffix) == 0;
}

/* Discovery paths have no failure channel: allocation
   failure is fatal here, unlike freya_join_path's NULL. */
static char *join_path_or_oom(const char *directory,
                              const char *name) {
    char *joined = freya_join_path(directory, name);
    if (joined == NULL) {
        freya_oom();
    }
    return joined;
}

#define FREYA_TEST_MAX_DEPTH 64

/* Recursive *_test.frey discovery. Hidden directories are skipped
   and symlinked directories are not followed, so a search cannot
   wander into .git or loop through a link cycle; a symlinked
   test file is discovered, because runfiles trees (Bazel) link
   every source file. With
   project_scan, the project root's build/ output and vendor/
   dependencies are skipped too: neither is project source, so
   a test file there is not an undeclared project test.
   Returns 0 on a directory that cannot be read. */
static int discover_in_directory(PathList *list, const char *directory,
                                 size_t depth, int project_scan) {
    int ok = 1;
    if (depth > FREYA_TEST_MAX_DEPTH) {
        return 1;
    }
#if defined(_WIN32)
    {
        char *pattern = join_path_or_oom(directory, "*");
        WIN32_FIND_DATAA found;
        HANDLE handle = FindFirstFileA(pattern, &found);
        free(pattern);
        if (handle == INVALID_HANDLE_VALUE) {
            return 0;
        }
        do {
            char *path;
            if (strcmp(found.cFileName, ".") == 0 ||
                strcmp(found.cFileName, "..") == 0) {
                continue;
            }
            path = join_path_or_oom(directory, found.cFileName);
            if ((found.dwFileAttributes &
                 FILE_ATTRIBUTE_DIRECTORY) != 0) {
                if (found.cFileName[0] != '.' &&
                    (found.dwFileAttributes &
                     FILE_ATTRIBUTE_REPARSE_POINT) == 0 &&
                    !(project_scan && depth == 0 &&
                      (strcmp(found.cFileName, "build") == 0 ||
                       strcmp(found.cFileName, "vendor") == 0))) {
                    if (!discover_in_directory(list, path,
                                               depth + 1,
                                               project_scan)) {
                        ok = 0;
                    }
                }
                free(path);
            } else if (has_suffix(found.cFileName, "_test.frey")) {
                path_list_push(list, path);
            } else {
                free(path);
            }
        } while (FindNextFileA(handle, &found));
        FindClose(handle);
    }
#else
    {
        DIR *handle = opendir(directory);
        struct dirent *entry;
        if (handle == NULL) {
            return 0;
        }
        while ((entry = readdir(handle)) != NULL) {
            char *path;
            struct stat info;
            if (strcmp(entry->d_name, ".") == 0 ||
                strcmp(entry->d_name, "..") == 0) {
                continue;
            }
            path = join_path_or_oom(directory, entry->d_name);
            if (lstat(path, &info) != 0) {
                free(path);
                continue;
            }
            if (S_ISLNK(info.st_mode)) {
                struct stat target;
                if (stat(path, &target) == 0 &&
                    S_ISREG(target.st_mode) &&
                    has_suffix(entry->d_name, "_test.frey")) {
                    path_list_push(list, path);
                } else {
                    free(path);
                }
                continue;
            }
            if (S_ISDIR(info.st_mode)) {
                if (entry->d_name[0] != '.' &&
                    !(project_scan && depth == 0 &&
                      (strcmp(entry->d_name, "build") == 0 ||
                       strcmp(entry->d_name, "vendor") == 0))) {
                    if (!discover_in_directory(list, path,
                                               depth + 1,
                                               project_scan)) {
                        ok = 0;
                    }
                }
                free(path);
            } else if (S_ISREG(info.st_mode) &&
                       has_suffix(entry->d_name, "_test.frey")) {
                path_list_push(list, path);
            } else {
                free(path);
            }
        }
        closedir(handle);
    }
#endif
    return ok;
}

static int path_is_directory(const char *path, int *exists) {
#if defined(_WIN32)
    DWORD attributes = GetFileAttributesA(path);
    *exists = attributes != INVALID_FILE_ATTRIBUTES;
    return *exists &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
    struct stat info;
    *exists = stat(path, &info) == 0;
    return *exists && S_ISDIR(info.st_mode);
#endif
}

static int compare_paths(const void *left, const void *right) {
    return strcmp(*(char *const *)left, *(char *const *)right);
}

typedef struct {
    size_t passed;
    size_t failed;
    size_t skipped;
    size_t filtered_out;
    size_t file_errors;
    size_t selected;
} Totals;

static int test_selected(const FreyaTestOptions *options,
                         const char *path, const char *name) {
    char qualified[1024];
    if (options->filter == NULL) {
        return 1;
    }
    snprintf(qualified, sizeof qualified, "%s::%s", path, name);
    return strstr(qualified, options->filter) != NULL;
}

static void print_captured(FILE *capture) {
    char buffer[4096];
    size_t got;
    fflush(capture);
    if (ftell(capture) <= 0) {
        return;
    }
    rewind(capture);
    while ((got = fread(buffer, 1, sizeof buffer, capture)) > 0) {
        fwrite(buffer, 1, got, stdout);
    }
}

/* Reads a capture file into a NUL-terminated buffer. */
static char *read_capture(FILE *capture) {
    long size;
    char *text;
    size_t got;
    fflush(capture);
    size = ftell(capture);
    if (size < 0) {
        size = 0;
    }
    text = (char *)freya_xrealloc(NULL, (size_t)size + 1);
    rewind(capture);
    got = size > 0 ? fread(text, 1, (size_t)size, capture) : 0;
    text[got] = '\0';
    return text;
}

/* Prints one side of an example output mismatch. The exact
   ending is stated: empty stdout and stdout without a
   trailing newline are marked, since the raw text alone
   cannot show either. */
static void print_stdout_block(const char *label,
                               const char *text) {
    size_t length = strlen(text);
    printf("%s stdout:\n%s", label, text);
    if (length == 0) {
        printf("(empty)\n");
    } else if (text[length - 1] != '\n') {
        printf("\n(no trailing newline)\n");
    }
}

/* Descriptor-level stdout capture for one example test.
   The VM writes print output to the capture file, but an
   example can also write stdout without a trailing
   newline through a foreign putchar or a child process
   inheriting stdout: both write descriptor 1, not the
   VM stream. Redirecting descriptor 1 to the same capture
   file makes the OUTPUT comparison exact for every stdout
   writer, in both OUTPUT forms. The C stdout stream is
   flushed on both sides of the redirect so buffered
   runner output is never captured and buffered example
   output is never lost. A failed redirect leaves capture
   as it was: the comparison then reports the mismatch. */
typedef struct {
    int saved;
    int active;
} StdoutCapture;

static StdoutCapture stdout_capture_begin(FILE *capture) {
    StdoutCapture state;
    state.saved = -1;
    state.active = 0;
    fflush(stdout);
#if defined(_WIN32)
    state.saved = _dup(1);
    if (state.saved >= 0 &&
        _dup2(_fileno(capture), 1) == 0) {
        SetStdHandle(STD_OUTPUT_HANDLE,
                     (HANDLE)_get_osfhandle(1));
        state.active = 1;
    }
#else
    state.saved = dup(1);
    if (state.saved >= 0 && dup2(fileno(capture), 1) >= 0) {
        state.active = 1;
    }
#endif
    if (!state.active && state.saved >= 0) {
#if defined(_WIN32)
        _close(state.saved);
#else
        close(state.saved);
#endif
        state.saved = -1;
    }
    return state;
}

static void stdout_capture_end(StdoutCapture *state) {
    if (!state->active) {
        return;
    }
    fflush(stdout);
#if defined(_WIN32)
    _dup2(state->saved, 1);
    SetStdHandle(STD_OUTPUT_HANDLE,
                 (HANDLE)_get_osfhandle(1));
    _close(state->saved);
#else
    dup2(state->saved, 1);
    close(state->saved);
#endif
    state->active = 0;
    state->saved = -1;
}

/* Loads, checks, and compiles one file in test mode, then lists
   or runs its selected tests. A file that fails to load, check,
   or compile counts as one file error and the suite continues
   with the next file. */
static void run_file(const char *path, const FreyaTestOptions *options,
                     Totals *totals) {
    FreyaArena *arena = freya_arena_new();
    FreyaProgram program;
    FreyaDiagList diags;
    FreyaCompiledProgram *compiled;
    FreyaCheckOptions check_options;
    FreyaCompileOptions compile_options;
    int status;
    size_t i;
    freya_diag_init(&diags);
    status = freya_load_program(arena, path, &program, &diags);
    if (status == 2) {
        freya_diag_cannot_read(stderr, "freya test", path);
        totals->file_errors++;
        freya_arena_free(arena);
        return;
    }
    if (status == 0) {
        check_options.include_tests = 1;
        check_options.entry_tests_only = 1;
        check_options.require_main = 0;
        freya_check_with_options(arena, &program, &diags,
                                 check_options);
    }
    if (freya_diag_has_errors(&diags)) {
        freya_diag_print(&diags, path, stdout);
        totals->file_errors++;
        freya_arena_free(arena);
        return;
    }
    compile_options.include_tests = 1;
    compile_options.entry_tests_only = 1;
    compiled = freya_compile_with_options(arena, &program, &diags,
                                          compile_options);
    if (compiled == NULL) {
        freya_diag_print(&diags, path, stdout);
        totals->file_errors++;
        freya_arena_free(arena);
        return;
    }
    for (i = 0; i < compiled->test_count; i++) {
        const FreyaCompiledTest *test = &compiled->tests[i];
        if (!test_selected(options, path, test->name)) {
            totals->filtered_out++;
            continue;
        }
        totals->selected++;
        if (options->list_only) {
            printf("%s::%s%s\n", path, test->name,
                   test->skip ? " (skipped)" : "");
            continue;
        }
        if (test->skip) {
            printf("TEST %s::%s ... skipped\n", path, test->name);
            fflush(stdout);
            totals->skipped++;
            continue;
        }
        {
            FreyaDiagList test_diags;
            FreyaVmOptions vm_options;
            memset(&vm_options, 0, sizeof vm_options);
            /* An example test is always captured: its stdout
               is compared exactly with the OUTPUT section. */
            FILE *capture =
                options->nocapture &&
                        test->expected_output == NULL
                    ? stdout
                    : tmpfile();
            int result;
            if (capture == NULL) {
                capture = stdout;
            }
            freya_diag_init(&test_diags);
            vm_options.jit_enabled = options->jit_enabled;
            vm_options.jit_threshold = FREYA_JIT_DEFAULT_THRESHOLD;
            vm_options.program_args = NULL;
            vm_options.program_arg_count = 0;
            vm_options.jit = options->jit_enabled
                                 ? freya_jit_interface()
                                 : NULL;
            /* Tests run the user's own program unrestricted,
               like the CLI. */
            vm_options.capabilities = FREYA_CAP_ALL;
            {
                StdoutCapture stdout_capture;
                stdout_capture.saved = -1;
                stdout_capture.active = 0;
                if (test->expected_output != NULL &&
                    capture != stdout) {
                    stdout_capture =
                        stdout_capture_begin(capture);
                }
                result = freya_vm_run_test(arena, compiled, i,
                                           &test_diags, capture,
                                           vm_options);
                stdout_capture_end(&stdout_capture);
            }
            if (result == 0 && test->expected_output != NULL &&
                capture != stdout) {
                char *actual = read_capture(capture);
                if (strcmp(actual, test->expected_output) != 0) {
                    printf("TEST %s::%s ... FAILED\n", path,
                           test->name);
                    totals->failed++;
                    printf("%s: example output mismatch for "
                           "'%s'\n",
                           path, test->name);
                    print_stdout_block(
                        "expected", test->expected_output);
                    print_stdout_block("actual", actual);
                    result = 1;
                }
                free(actual);
            }
            if (result == 0) {
                printf("TEST %s::%s ... ok\n", path, test->name);
                totals->passed++;
                if (options->nocapture && capture != stdout) {
                    print_captured(capture);
                }
            } else if (test->expected_output == NULL ||
                       freya_diag_has_errors(&test_diags)) {
                printf("TEST %s::%s ... FAILED\n", path, test->name);
                totals->failed++;
                if (!options->nocapture && capture != stdout) {
                    print_captured(capture);
                }
                freya_diag_print(&test_diags, path, stdout);
            }
            if (capture != stdout) {
                fclose(capture);
            }
            /* Flush per test: stdout is fully buffered when
               piped, and a test that hangs must leave the
               completed results visible, naming the test
               after the last line as the one that hung. */
            fflush(stdout);
        }
    }
    freya_compiled_program_free(compiled);
    freya_arena_free(arena);
}

/* The declared suite of the project in the working
   directory: every freya_test target's entry (the
   caller sorts them into the usual path order). A declared entry that does not exist
   is a diagnostic and counts as a file error while the
   rest of the suite still runs. A *_test.frey file in the
   project that no test target declares, and a project
   declaring no test target at all, are diagnostics that
   run nothing: in a project the suite is what build.frey
   declares, never whatever the filesystem happens to
   hold. Returns 0 with files filled, or the exit status. */
static int declared_project_files(PathList *files,
                                  size_t *file_errors) {
    FreyaArena *arena = freya_arena_new();
    FreyaDeclaredGraph graph;
    FreyaDiagList diags;
    PathList found;
    size_t i;
    size_t declared = 0;
    size_t undeclared = 0;
    int status;
    memset(&found, 0, sizeof found);
    freya_diag_init(&diags);
    status = freya_analyze_build_file(arena, "build.frey",
                                      &graph, &diags);
    if (status != 0) {
        freya_diag_print(&diags, "build.frey", stderr);
        freya_declared_graph_free(&graph);
        freya_arena_free(arena);
        return 1;
    }
    if (!discover_in_directory(&found, ".", 0, 1)) {
        fprintf(stderr,
                "freya test: error[E1102]: cannot read "
                "directory '.': %s\n", strerror(errno));
        freya_declared_graph_free(&graph);
        freya_arena_free(arena);
        return 2;
    }
    if (found.count > 1) {
        qsort(found.items, found.count, sizeof *found.items,
              compare_paths);
    }
    for (i = 0; i < found.count; i++) {
        const char *relative = found.items[i];
        size_t t;
        int is_declared = 0;
        if (strncmp(relative, "./", 2) == 0) relative += 2;
        for (t = 0; t < graph.target_count; t++) {
            const FreyaDeclaredTarget *target =
                &graph.targets[t];
            if (target->entry != NULL &&
                strcmp(target->entry, relative) == 0) {
                is_declared = 1;
            }
        }
        if (!is_declared) {
            fprintf(stderr,
                    "freya test: '%s' is not declared in "
                    "build.frey; declare it with "
                    "b.freya_test(\"...\", entry: \"%s\") "
                    "or remove it, so the project suite is "
                    "never a silent subset\n",
                    relative, relative);
            undeclared++;
        }
        free(found.items[i]);
    }
    free(found.items);
    if (undeclared > 0) {
        freya_declared_graph_free(&graph);
        freya_arena_free(arena);
        return 1;
    }
    for (i = 0; i < graph.target_count; i++) {
        const FreyaDeclaredTarget *target = &graph.targets[i];
        int exists = 0;
        declared++;
        path_is_directory(target->entry, &exists);
        if (!exists) {
            fprintf(stderr,
                    "freya test: test target '%s' entry "
                    "'%s' does not exist; declare the file "
                    "it names or fix the entry in "
                    "build.frey\n",
                    target->name, target->entry);
            (*file_errors)++;
            continue;
        }
        path_list_push(files, xstrdup(target->entry));
    }
    freya_declared_graph_free(&graph);
    freya_arena_free(arena);
    if (declared == 0) {
        fprintf(stderr,
                "freya test: build.frey declares no test "
                "targets; declare one with "
                "b.freya_test(\"...\", entry: "
                "\"tests/..._test.frey\"), or pass a "
                "file or directory to test explicitly\n");
        return 1;
    }
    return 0;
}

int freya_test_command(const char *const *paths, size_t path_count,
                       FreyaTestOptions options) {
    PathList files;
    Totals totals;
    size_t i;
    memset(&files, 0, sizeof files);
    memset(&totals, 0, sizeof totals);
    if (path_count == 0) {
        int exists = 0;
        int is_directory =
            path_is_directory("build.frey", &exists);
        if (exists && !is_directory) {
            int status = declared_project_files(
                &files, &totals.file_errors);
            if (status != 0) {
                for (i = 0; i < files.count; i++) {
                    free(files.items[i]);
                }
                free(files.items);
                return status;
            }
            path_count = 0;
        } else {
            static const char *const current[] = {"."};
            paths = current;
            path_count = 1;
        }
    }
    for (i = 0; i < path_count; i++) {
        int exists = 0;
        int is_directory = path_is_directory(paths[i], &exists);
        if (!exists) {
            fprintf(stderr, "freya test: error[E1102]: no such file or directory "
                            "'%s'\n",
                    paths[i]);
            return 2;
        }
        if (is_directory) {
            if (!discover_in_directory(&files, paths[i], 0,
                                       0)) {
                fprintf(stderr,
                        "freya test: error[E1102]: cannot read "
                        "directory '%s': %s\n",
                        paths[i], strerror(errno));
                return 2;
            }
        } else if (has_suffix(paths[i], ".frey")) {
            path_list_push(&files, xstrdup(paths[i]));
        } else {
            fprintf(stderr,
                    "freya test: error[E1902]: '%s' is not a .frey file or a "
                    "directory\n",
                    paths[i]);
            return 2;
        }
    }
    /* Deterministic order: sorted paths, duplicates removed. */
    if (files.count > 1) {
        qsort(files.items, files.count, sizeof *files.items,
              compare_paths);
    }
    {
        size_t write = 0;
        for (i = 0; i < files.count; i++) {
            if (write > 0 &&
                strcmp(files.items[write - 1], files.items[i]) == 0) {
                free(files.items[i]);
                continue;
            }
            files.items[write++] = files.items[i];
        }
        files.count = write;
    }
    for (i = 0; i < files.count; i++) {
        run_file(files.items[i], &options, &totals);
        free(files.items[i]);
    }
    free(files.items);
    if (options.list_only) {
        if (totals.selected == 0 && totals.file_errors == 0) {
            fprintf(stderr, "freya test: error[E1102]: no tests %s\n",
                    options.filter != NULL
                        ? "matched the filter"
                        : "found");
            return 1;
        }
        return totals.file_errors > 0 ? 1 : 0;
    }
    printf("\n%zu passed, %zu failed, %zu skipped", totals.passed,
           totals.failed, totals.skipped);
    if (totals.filtered_out > 0) {
        printf(", %zu filtered out", totals.filtered_out);
    }
    if (totals.file_errors > 0) {
        printf(", %zu file error(s)", totals.file_errors);
    }
    printf("\n");
    if (totals.selected == 0 && totals.file_errors == 0) {
        fprintf(stderr, "freya test: error[E1102]: no tests %s\n",
                options.filter != NULL ? "matched the filter"
                                       : "found");
        return 1;
    }
    return totals.failed > 0 || totals.file_errors > 0 ? 1 : 0;
}
