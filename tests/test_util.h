#ifndef FREYA_TEST_UTIL_H
#define FREYA_TEST_UTIL_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freya/checker.h"
#include "freya/comptime.h"
#include "freya/core.h"
#include "freya/compiler.h"
#include "freya/jit.h"
#include "freya/vm.h"
#include "freya/loader.h"
#include "freya/parser.h"

typedef struct {
    int status; /* 0 ok, 1 program error */
    char output[4096];
    char diagnostics[4096];
    FreyaVmStats stats;
} RunResult;

static inline RunResult run_source_options(const char *source,
                                           int jit_enabled,
                                           size_t jit_threshold) {
    RunResult result;
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaParseResult parsed;
    FILE *capture;
    long size;
    memset(&result, 0, sizeof result);
    freya_diag_init(&diags);
    freya_comptime_register();
    /* Load through the module loader, exactly like the CLI, so a
       test program imports std/<module> the way user code does.
       The entry name is test.frey in the working directory;
       std imports resolve through the runfiles std_files data. */
    memset(&parsed, 0, sizeof parsed);
    if (freya_load_program_source(arena, "test.frey", source,
                                  strlen(source), &parsed.program,
                                  &diags) != 0) {
        /* Diagnostics already recorded; checking is skipped by
           the error test below. */
    }
    if (!freya_diag_has_errors(&diags)) {
        freya_check(arena, &parsed.program, &diags);
    }
    if (freya_diag_has_errors(&diags)) {
        capture = tmpfile();
        freya_diag_print(&diags, "test.frey", capture);
        fflush(capture);
        size = ftell(capture);
        rewind(capture);
        if (size > 0) {
            size_t want = (size_t)size < sizeof result.diagnostics - 1
                              ? (size_t)size
                              : sizeof result.diagnostics - 1;
            size_t got = fread(result.diagnostics, 1, want, capture);
            result.diagnostics[got] = '\0';
        }
        fclose(capture);
        result.status = 1;
        freya_arena_free(arena);
        return result;
    }
    capture = tmpfile();
    {
        FreyaCompiledProgram *compiled =
            freya_compile(arena, &parsed.program, &diags);
        if (compiled == NULL) {
            result.status = 1;
        } else {
            {
                FreyaVmOptions options;

                memset(&options, 0, sizeof options);
                options.jit_enabled = jit_enabled;
                options.program_args = NULL;
                options.program_arg_count = 0;
                options.jit_threshold = jit_threshold;
                options.jit =
                    jit_enabled ? freya_jit_interface() : NULL;
                result.status = freya_vm_run_with_options(
                    arena, compiled, &diags, capture, options,
                    &result.stats);
            }
            freya_compiled_program_free(compiled);
        }
    }
    fflush(capture);
    size = ftell(capture);
    rewind(capture);
    if (size > 0) {
        size_t want = (size_t)size < sizeof result.output - 1
                          ? (size_t)size
                          : sizeof result.output - 1;
        size_t got = fread(result.output, 1, want, capture);
        result.output[got] = '\0';
    }
    fclose(capture);
    if (freya_diag_has_errors(&diags)) {
        capture = tmpfile();
        freya_diag_print(&diags, "test.frey", capture);
        fflush(capture);
        size = ftell(capture);
        rewind(capture);
        if (size > 0) {
            size_t want = (size_t)size < sizeof result.diagnostics - 1
                              ? (size_t)size
                              : sizeof result.diagnostics - 1;
            size_t got = fread(result.diagnostics, 1, want, capture);
            result.diagnostics[got] = '\0';
        }
        fclose(capture);
        result.status = 1;
    }
    freya_arena_free(arena);
    return result;
}

#endif

static inline RunResult run_source(const char *source) {
    return run_source_options(source, 1, FREYA_JIT_DEFAULT_THRESHOLD);
}
