#define _POSIX_C_SOURCE 200809L

#include "testing/runner.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#endif

#include "core/alloc.h"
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
   exit status. */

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

static char *join_path(const char *directory, const char *name) {
    size_t directory_length = strlen(directory);
    size_t name_length = strlen(name);
    int slash = directory_length > 0 &&
                directory[directory_length - 1] != '/' &&
                directory[directory_length - 1] != '\\';
    char *joined =
        (char *)freya_xrealloc(NULL, directory_length + name_length + 2);
    memcpy(joined, directory, directory_length);
    if (slash) {
        joined[directory_length++] = '/';
    }
    memcpy(joined + directory_length, name, name_length + 1);
    return joined;
}

#define FREYA_TEST_MAX_DEPTH 64

/* Recursive *_test.frey discovery. Hidden directories are skipped
   and symlinked directories are not followed, so a search cannot
   wander into .git or loop through a link cycle. Returns 0 on a
   directory that cannot be read. */
static int discover_in_directory(PathList *list, const char *directory,
                                 size_t depth) {
    int ok = 1;
    if (depth > FREYA_TEST_MAX_DEPTH) {
        return 1;
    }
#if defined(_WIN32)
    {
        char *pattern = join_path(directory, "*");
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
            path = join_path(directory, found.cFileName);
            if ((found.dwFileAttributes &
                 FILE_ATTRIBUTE_DIRECTORY) != 0) {
                if (found.cFileName[0] != '.' &&
                    (found.dwFileAttributes &
                     FILE_ATTRIBUTE_REPARSE_POINT) == 0) {
                    if (!discover_in_directory(list, path,
                                               depth + 1)) {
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
            path = join_path(directory, entry->d_name);
            if (lstat(path, &info) != 0) {
                free(path);
                continue;
            }
            if (S_ISDIR(info.st_mode)) {
                if (entry->d_name[0] != '.') {
                    if (!discover_in_directory(list, path,
                                               depth + 1)) {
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
        fprintf(stderr, "freya test: error[E1102]: cannot read '%s'\n", path);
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
            printf("test %s::%s ... skipped\n", path, test->name);
            fflush(stdout);
            totals->skipped++;
            continue;
        }
        {
            FreyaDiagList test_diags;
            FreyaVmOptions vm_options;
            memset(&vm_options, 0, sizeof vm_options);
            FILE *capture = options->nocapture ? stdout : tmpfile();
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
            result = freya_vm_run_test(arena, compiled, i,
                                       &test_diags, capture,
                                       vm_options);
            if (result == 0) {
                printf("test %s::%s ... ok\n", path, test->name);
                totals->passed++;
            } else {
                printf("test %s::%s ... FAILED\n", path, test->name);
                totals->failed++;
                if (!options->nocapture && capture != stdout) {
                    print_captured(capture);
                }
                freya_diag_print(&test_diags, path, stdout);
            }
            if (!options->nocapture && capture != stdout) {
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

int freya_test_command(const char *const *paths, size_t path_count,
                       FreyaTestOptions options) {
    PathList files;
    Totals totals;
    size_t i;
    memset(&files, 0, sizeof files);
    memset(&totals, 0, sizeof totals);
    if (path_count == 0) {
        static const char *const current[] = {"."};
        paths = current;
        path_count = 1;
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
            if (!discover_in_directory(&files, paths[i], 0)) {
                fprintf(stderr,
                        "freya test: error[E1102]: cannot read directory '%s'\n",
                        paths[i]);
                return 2;
            }
        } else if (has_suffix(paths[i], ".frey")) {
            path_list_push(&files, xstrdup(paths[i]));
        } else {
            fprintf(stderr,
                    "freya test: error[E1105]: '%s' is not a .frey file or a "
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
