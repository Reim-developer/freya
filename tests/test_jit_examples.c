#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freya/checker.h"
#include "freya/compiler.h"
#include "freya/core.h"
#include "freya/jit.h"
#include "freya/loader.h"
#include "freya/value.h"
#include "freya/vm.h"

/* Forced-JIT differential over the example corpus: every example
   runs at threshold 1 (every eligible function compiles, including
   main and heap functions) and with the JIT disabled; status,
   stdout, and diagnostics must agree, heap objects must return to
   baseline, and on every supported JIT platform at least one
   function must compile per example. */

static const char *const EXAMPLES[] = {
    "hello.frey",      "fib.frey",        "structs.frey",
    "closures.frey",   "adapters.frey",   "collections.frey",
    "core.frey",       "generators.frey", "interpolation.frey",
    "iterators.frey",  "json.frey",       "numeric.frey",
    "operators.frey",  "patterns.frey",   "propagation.frey",
    "stdlib.frey",     "stdlib_modules.frey", "traits.frey",
    "tuples.frey",     "unicode.frey",    "arguments.frey",
    "generics/main.frey", "reexport/main.frey",
};

typedef struct {
    int status;
    char output[8192];
    char diagnostics[8192];
    FreyaVmStats stats;
} Run;

static void read_capture(FILE *capture, char *buffer, size_t size) {
    long length;
    fflush(capture);
    length = ftell(capture);
    rewind(capture);
    if (length > 0) {
        size_t want = (size_t)length < size - 1 ? (size_t)length
                                                : size - 1;
        size_t got = fread(buffer, 1, want, capture);
        buffer[got] = '\0';
    }
}

static Run run_example(const char *path, int jit_enabled) {
    Run run;
    FreyaArena *arena = freya_arena_new();
    FreyaProgram program;
    FreyaDiagList diags;
    FILE *capture = tmpfile();
    memset(&run, 0, sizeof run);
    freya_diag_init(&diags);
    if (freya_load_program(arena, path, &program, &diags) != 0 ||
        !freya_check(arena, &program, &diags)) {
        run.status = 2;
    } else {
        FreyaCompiledProgram *compiled =
            freya_compile(arena, &program, &diags);
        if (compiled == NULL) {
            run.status = 2;
        } else {
            FreyaVmOptions options;
            options.jit_enabled = jit_enabled;
            options.jit_threshold = 1;
            options.program_args = NULL;
            options.program_arg_count = 0;
            options.jit =
                jit_enabled ? freya_jit_interface() : NULL;
            run.status = freya_vm_run_with_options(
                arena, compiled, &diags, capture, options, &run.stats);
            freya_compiled_program_free(compiled);
        }
    }
    read_capture(capture, run.output, sizeof run.output);
    fclose(capture);
    if (freya_diag_has_errors(&diags)) {
        capture = tmpfile();
        freya_diag_print(&diags, path, capture);
        read_capture(capture, run.diagnostics, sizeof run.diagnostics);
        fclose(capture);
    }
    freya_arena_free(arena);
    return run;
}

/* Bazel runfiles: on POSIX the test cwd is the runfiles root of
   the main repository, so the examples directory resolves
   relative to it; on Windows runfiles are manifest-only and the
   files live under TEST_SRCDIR. Probe both layouts and fail
   loudly when neither holds the corpus, instead of comparing
   two load failures. */
static int resolve_examples_dir(const char *arg, char *out,
                                size_t size) {
    const char *srcdir = getenv("TEST_SRCDIR");
    char probe[2048];
    FILE *file;
    snprintf(probe, sizeof probe, "%s/hello.frey", arg);
    file = fopen(probe, "rb");
    if (file != NULL) {
        fclose(file);
        snprintf(out, size, "%s", arg);
        return 1;
    }
    if (srcdir != NULL) {
        snprintf(out, size, "%s/_main/%s", srcdir, arg);
        snprintf(probe, sizeof probe, "%s/hello.frey", out);
        file = fopen(probe, "rb");
        if (file != NULL) {
            fclose(file);
            return 1;
        }
        snprintf(out, size, "%s/%s", srcdir, arg);
        snprintf(probe, sizeof probe, "%s/hello.frey", out);
        file = fopen(probe, "rb");
        if (file != NULL) {
            fclose(file);
            return 1;
        }
    }
    return 0;
}

int main(int argc, char **argv) {
    size_t i;
    int failures = 0;
    char examples_dir[1024];
    if (argc != 2) {
        fprintf(stderr, "usage: test_jit_examples <examples dir>\n");
        return 2;
    }
    if (!resolve_examples_dir(argv[1], examples_dir,
                              sizeof examples_dir)) {
        fprintf(stderr,
                "examples corpus not found at %s "
                "(TEST_SRCDIR=%s TEST_WORKSPACE=%s)\n",
                argv[1],
                getenv("TEST_SRCDIR") != NULL
                    ? getenv("TEST_SRCDIR")
                    : "(unset)",
                getenv("TEST_WORKSPACE") != NULL
                    ? getenv("TEST_WORKSPACE")
                    : "(unset)");
        return 2;
    }
    for (i = 0; i < sizeof EXAMPLES / sizeof EXAMPLES[0]; i++) {
        char path[2048];
        size_t baseline = freya_runtime_live_objects();
        Run jit;
        Run vm;
        snprintf(path, sizeof path, "%s/%s", examples_dir, EXAMPLES[i]);
        jit = run_example(path, 1);
        if (freya_runtime_live_objects() != baseline) {
            fprintf(stderr, "%s: heap objects leaked under JIT\n",
                    EXAMPLES[i]);
            failures++;
        }
        vm = run_example(path, 0);
        if (freya_runtime_live_objects() != baseline) {
            fprintf(stderr, "%s: heap objects leaked under VM\n",
                    EXAMPLES[i]);
            failures++;
        }
        if (jit.status == 2 || vm.status == 2) {
            fprintf(stderr, "%s: example failed to load\n",
                    EXAMPLES[i]);
            failures++;
        }
        if (jit.status != vm.status ||
            strcmp(jit.output, vm.output) != 0 ||
            strcmp(jit.diagnostics, vm.diagnostics) != 0) {
            fprintf(stderr,
                    "%s: differential mismatch jit=(%d,%s,%s) "
                    "vm=(%d,%s,%s)\n",
                    EXAMPLES[i], jit.status, jit.output,
                    jit.diagnostics, vm.status, vm.output,
                    vm.diagnostics);
            failures++;
        }
#if FREYA_JIT_SUPPORTED
        if (jit.stats.jit_compiled == 0) {
            fprintf(stderr, "%s: no function compiled\n", EXAMPLES[i]);
            failures++;
        }
#endif
    }
    if (failures == 0) {
        printf("jit examples differential: %zu examples agree\n",
               sizeof EXAMPLES / sizeof EXAMPLES[0]);
    }
    return failures == 0 ? 0 : 1;
}
