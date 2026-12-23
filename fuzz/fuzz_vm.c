#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freya/checker.h"
#include "freya/compiler.h"
#include "freya/comptime.h"
#include "freya/core.h"
#include "freya/loader.h"
#include "freya/parser.h"
#include "freya/vm.h"

/* Execution fuzzing: hostile source through the loader,
   checker, compiler, and VM, run inside the embedding
   sandbox -- an instruction budget so loops terminate, a
   memory cap with setjmp recovery so allocation bombs
   unwind instead of aborting, and no capabilities, so a
   generated program cannot touch files, environment,
   network, FFI, threads, or exit. The JIT stays off: the
   budget disables it by design, and native code generation
   has its own differential suites. Output goes to a
   scratch file so print bombs do not flood the fuzzer. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaParseResult parsed;
    char *source = (char *)malloc(size + 1);
    if (source == NULL) {
        freya_arena_free(arena);
        return 0;
    }
    memcpy(source, data, size);
    source[size] = '\0';
    freya_diag_init(&diags);
    freya_comptime_register();
    memset(&parsed, 0, sizeof parsed);
    freya_load_program_source(arena, "fuzz.frey", source, size,
                              &parsed.program, &diags);
    if (!freya_diag_has_errors(&diags)) {
        freya_check(arena, &parsed.program, &diags);
    }
    if (!freya_diag_has_errors(&diags)) {
        FreyaCompiledProgram *compiled =
            freya_compile(arena, &parsed.program, &diags);
        if (compiled != NULL) {
            FILE *sink = tmpfile();
            if (sink != NULL) {
                FreyaVmOptions options;
                jmp_buf jump;
                int cap_exceeded = 0;
                memset(&options, 0, sizeof options);
                options.instruction_budget = 200000;
                options.memory_cap = 64u * 1024u * 1024u;
                /* Nonzero mask, no capability bits. */
                options.capabilities = (1u << 31);
                options.memory_cap_jump = &jump;
                options.memory_cap_exceeded = &cap_exceeded;
                freya_vm_run_with_options(arena, compiled, &diags,
                                          sink, options, NULL);
                fclose(sink);
            }
            freya_compiled_program_free(compiled);
        }
    }
    free(source);
    freya_arena_free(arena);
    return 0;
}
