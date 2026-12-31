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
 * Every case is loaded, checked, and compiled once, then
 * executed twice by default: once with the JIT forced on
 * at threshold 1 and once with the JIT off, and the two
 * executions must agree with each other and with the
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

/* Output capture. A tmpfile per run costs an open, writes,
   seeks, and a read back through the filesystem for a few
   bytes of output; at tens of millions of cases that is a
   measurable share of the runner. POSIX captures into
   memory instead; Windows keeps the tmpfile. */
typedef struct {
    FILE *stream;
    char *buffer;
    size_t length;
} Capture;

static void capture_open(Capture *capture) {
    capture->buffer = NULL;
    capture->length = 0;
#if defined(_WIN32)
    capture->stream = tmpfile();
#else
    capture->stream =
        open_memstream(&capture->buffer, &capture->length);
#endif
    if (capture->stream == NULL) {
        fprintf(stderr, "corpus runner: capture failed\n");
        exit(2);
    }
}

static char *capture_finish(Capture *capture) {
#if defined(_WIN32)
    long length;
    char *buffer;
    fflush(capture->stream);
    length = ftell(capture->stream);
    rewind(capture->stream);
    buffer = (char *)malloc((size_t)length + 1);
    if (buffer == NULL) {
        fprintf(stderr, "corpus runner: out of memory\n");
        exit(2);
    }
    if (length > 0 &&
        fread(buffer, 1, (size_t)length, capture->stream) !=
            (size_t)length) {
        fprintf(stderr, "corpus runner: short capture\n");
        exit(2);
    }
    buffer[length] = '\0';
    fclose(capture->stream);
    return buffer;
#else
    fclose(capture->stream);
    if (capture->buffer == NULL) {
        capture->buffer = (char *)malloc(1);
        if (capture->buffer == NULL) {
            fprintf(stderr, "corpus runner: out of memory\n");
            exit(2);
        }
        capture->buffer[0] = '\0';
    }
    return capture->buffer;
#endif
}

static char *empty_text(void) {
    char *buffer = (char *)malloc(1);
    if (buffer == NULL) {
        fprintf(stderr, "corpus runner: out of memory\n");
        exit(2);
    }
    buffer[0] = '\0';
    return buffer;
}

static char *duplicate_text(const char *text) {
    char *buffer = (char *)malloc(strlen(text) + 1);
    if (buffer == NULL) {
        fprintf(stderr, "corpus runner: out of memory\n");
        exit(2);
    }
    strcpy(buffer, text);
    return buffer;
}

static Outcome execute(FreyaArena *arena,
                       FreyaCompiledProgram *compiled,
                       int jit_enabled) {
    Outcome outcome;
    FreyaDiagList diags;
    FreyaVmOptions options;
    FreyaVmStats stats;
    Capture capture;

    memset(&outcome, 0, sizeof outcome);
    freya_diag_init(&diags);
    memset(&options, 0, sizeof options);
    options.jit_enabled = jit_enabled;
    options.jit_threshold = 1;
    options.jit = jit_enabled ? freya_jit_interface() : NULL;
    /* Corpus programs run on the unrestricted CLI surface. */
    options.capabilities = FREYA_CAP_ALL;
    capture_open(&capture);
    outcome.status = freya_vm_run_with_options(
        arena, compiled, &diags, capture.stream, options,
        &stats);
    outcome.output = capture_finish(&capture);
    if (freya_diag_has_errors(&diags)) {
        capture_open(&capture);
        freya_diag_print(&diags, "CORPUS.frey", capture.stream);
        outcome.diagnostics = capture_finish(&capture);
        outcome.status = 1;
    } else {
        outcome.diagnostics = empty_text();
    }
    return outcome;
}

/* Load, check, and compile once, then execute the compiled
   program with the JIT forced on and, in differential mode,
   again with it off. The differential is over execution:
   the two runs share one frontend pass, which each case
   still exercises exactly once, and the compiled program is
   treated as read-only by both the VM and the JIT. A
   frontend failure is the outcome of both runs. */
static void run_case(const char *source, size_t source_length,
                     int differential, Outcome *jit_out,
                     Outcome *vm_out) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaParseResult parsed;
    FreyaCompiledProgram *compiled = NULL;

    freya_diag_init(&diags);
    memset(&parsed, 0, sizeof parsed);
    freya_load_program_source_with_policy(
        arena, "CORPUS.frey", source, source_length, NULL,
        &parsed.program, &diags);
    if (!freya_diag_has_errors(&diags)) {
        freya_check(arena, &parsed.program, &diags);
    }
    if (!freya_diag_has_errors(&diags)) {
        compiled = freya_compile(arena, &parsed.program, &diags);
    }
    if (compiled == NULL || freya_diag_has_errors(&diags)) {
        Capture capture;
        if (compiled != NULL) {
            freya_compiled_program_free(compiled);
        }
        memset(jit_out, 0, sizeof *jit_out);
        jit_out->status = 1;
        jit_out->output = empty_text();
        capture_open(&capture);
        freya_diag_print(&diags, "CORPUS.frey", capture.stream);
        jit_out->diagnostics = capture_finish(&capture);
        memset(vm_out, 0, sizeof *vm_out);
        vm_out->status = jit_out->status;
        vm_out->output = empty_text();
        vm_out->diagnostics =
            duplicate_text(jit_out->diagnostics);
    } else {
        *jit_out = execute(arena, compiled, 1);
        if (differential) {
            *vm_out = execute(arena, compiled, 0);
        } else {
            memset(vm_out, 0, sizeof *vm_out);
            vm_out->output = empty_text();
            vm_out->diagnostics = empty_text();
        }
        freya_compiled_program_free(compiled);
    }
    freya_arena_free(arena);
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
        Outcome vm;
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
        run_case(source, source_length, differential, &jit,
                 &vm);
        ok = outcome_matches(&jit, kind, expected);
        if (differential) {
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
        free(vm.output);
        free(vm.diagnostics);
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
