#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#endif

#include "freya/checker.h"
#include "freya/compiler.h"
#include "freya/comptime.h"
#include "freya/core.h"
#include "freya/jit.h"
#include "freya/loader.h"
#include "freya/parser.h"
#include "freya/vm.h"

/* In-process corpus runner.
 *
 * A corpus case is one complete Freya program with a stated
 * expected outcome. Spawning the shipped binary per case
 * costs tens of milliseconds of process startup, which caps
 * a corpus at tens of thousands of cases; this runner loads,
 * checks, compiles, and runs each case in-process through
 * the same loader, checker, compiler, and VM the CLI uses,
 * which is what makes a tens-of-millions case space
 * executable at all. The shipped binary still runs the
 * special families (asynchronous, FFI, multi-package) and a
 * sample of every family through run_corpus.py.
 *
 * Input is a length-prefixed batch on stdin, generated
 * deterministically by generate_corpus.py:
 *
 *   CASE <id> <kind> <expected-length> <source-length>\n
 *   <expected bytes><source bytes>
 *
 * kind is "output" (exact stdout, exit 0) or "error"
 * (diagnostics contain the expected substring, exit 1).
 * Every case runs twice by default: once with the JIT
 * forced on at threshold 1 and once with the JIT off, and
 * the two runs must agree with each other and with the
 * stated outcome. A failure names the case id, which
 * regenerates the exact program:
 *
 *   python3 tests/corpus/generate_corpus.py --case <id>
 */

typedef struct {
    int status;
    char *output;
    char *diagnostics;
} Outcome;

static char *read_stream(FILE *stream, long *length_out) {
    long length;
    char *buffer;
    fflush(stream);
    length = ftell(stream);
    rewind(stream);
    buffer = (char *)malloc((size_t)length + 1);
    if (buffer == NULL) {
        fprintf(stderr, "corpus runner: out of memory\n");
        exit(2);
    }
    if (length > 0 &&
        fread(buffer, 1, (size_t)length, stream) !=
            (size_t)length) {
        fprintf(stderr, "corpus runner: short capture\n");
        exit(2);
    }
    buffer[length] = '\0';
    *length_out = length;
    return buffer;
}

static Outcome run_case(const char *source, size_t source_length,
                        int jit_enabled) {
    Outcome outcome;
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaParseResult parsed;
    FILE *capture;
    long length;

    memset(&outcome, 0, sizeof outcome);
    freya_diag_init(&diags);
    freya_comptime_register();
    memset(&parsed, 0, sizeof parsed);
    freya_load_program_source_with_policy(
        arena, "CORPUS.frey", source, source_length, NULL,
        &parsed.program, &diags);
    if (!freya_diag_has_errors(&diags)) {
        freya_check(arena, &parsed.program, &diags);
    }
    capture = tmpfile();
    if (capture == NULL) {
        fprintf(stderr, "corpus runner: tmpfile failed\n");
        exit(2);
    }
    if (freya_diag_has_errors(&diags)) {
        outcome.status = 1;
    } else {
        FreyaCompiledProgram *compiled =
            freya_compile(arena, &parsed.program, &diags);
        if (compiled == NULL) {
            outcome.status = 1;
        } else {
            FreyaVmOptions options;
            FreyaVmStats stats;
            memset(&options, 0, sizeof options);
            options.jit_enabled = jit_enabled;
            options.jit_threshold = 1;
            options.jit =
                jit_enabled ? freya_jit_interface() : NULL;
            outcome.status = freya_vm_run_with_options(
                arena, compiled, &diags, capture, options,
                &stats);
            freya_compiled_program_free(compiled);
        }
    }
    outcome.output = read_stream(capture, &length);
    fclose(capture);
    capture = tmpfile();
    if (capture == NULL) {
        fprintf(stderr, "corpus runner: tmpfile failed\n");
        exit(2);
    }
    if (freya_diag_has_errors(&diags)) {
        freya_diag_print(&diags, "CORPUS.frey", capture);
        outcome.status = 1;
    }
    outcome.diagnostics = read_stream(capture, &length);
    fclose(capture);
    freya_arena_free(arena);
    return outcome;
}

static int outcome_matches(const Outcome *outcome,
                           const char *kind,
                           const char *expected) {
    if (strcmp(kind, "output") == 0) {
        return outcome->status == 0 &&
               strcmp(outcome->output, expected) == 0;
    }
    return outcome->status == 1 &&
           strstr(outcome->diagnostics, expected) != NULL;
}

static char *read_exact(size_t length) {
    char *buffer = (char *)malloc(length + 1);
    if (buffer == NULL) {
        fprintf(stderr, "corpus runner: out of memory\n");
        exit(2);
    }
    if (length > 0 && fread(buffer, 1, length, stdin) != length) {
        fprintf(stderr, "corpus runner: truncated batch\n");
        exit(2);
    }
    buffer[length] = '\0';
    return buffer;
}

int main(int argc, char **argv) {
    int differential = 1;
    long cases = 0;
    long failures = 0;
    struct timespec start;
    char header[256];

    if (argc > 1 && strcmp(argv[1], "--single") == 0) {
        differential = 0;
    }
#if defined(_WIN32)
    /* The batch is binary length-prefixed data; keep the
       CRT from translating newlines under the lengths. */
    _setmode(_fileno(stdin), _O_BINARY);
#endif
    timespec_get(&start, TIME_UTC);
    while (fgets(header, sizeof header, stdin) != NULL) {
        char id[128];
        char kind[16];
        size_t expected_length;
        size_t source_length;
        char *expected;
        char *source;
        Outcome jit;
        int ok;

        if (sscanf(header, "CASE %127s %15s %zu %zu", id, kind,
                   &expected_length, &source_length) != 4) {
            fprintf(stderr, "corpus runner: bad header: %s",
                    header);
            return 2;
        }
        expected = read_exact(expected_length);
        source = read_exact(source_length);
        cases++;
        jit = run_case(source, source_length, 1);
        ok = outcome_matches(&jit, kind, expected);
        if (differential) {
            Outcome vm = run_case(source, source_length, 0);
            if (!outcome_matches(&vm, kind, expected) ||
                vm.status != jit.status ||
                strcmp(vm.output, jit.output) != 0) {
                ok = 0;
                if (failures < 20) {
                    fprintf(stderr,
                            "FAIL %s: VM/JIT disagree: jit "
                            "status %d stdout %.200s, vm "
                            "status %d stdout %.200s, "
                            "expected %s %.200s, "
                            "diagnostics %.400s\n",
                            id, jit.status, jit.output,
                            vm.status, vm.output, kind,
                            expected, jit.diagnostics);
                }
            }
            free(vm.output);
            free(vm.diagnostics);
        } else if (!ok && failures < 20) {
            fprintf(stderr,
                    "FAIL %s: status %d stdout %.200s "
                    "diagnostics %.400s, expected %s %.200s\n",
                    id, jit.status, jit.output,
                    jit.diagnostics, kind, expected);
        }
        if (!ok) {
            failures++;
        }
        free(jit.output);
        free(jit.diagnostics);
        free(expected);
        free(source);
    }
    {
        struct timespec now;
        double elapsed;
        timespec_get(&now, TIME_UTC);
        elapsed = (double)(now.tv_sec - start.tv_sec) +
                  (double)(now.tv_nsec - start.tv_nsec) / 1e9;
        printf("corpus runner: %ld/%ld cases match (%s) in "
               "%.2f s\n",
               cases - failures, cases,
               differential ? "VM and JIT" : "JIT", elapsed);
    }
    return failures == 0 ? 0 : 1;
}
