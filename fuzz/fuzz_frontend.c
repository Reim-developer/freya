#include <stddef.h>
#include <stdint.h>

#include "checker/checker.h"
#include "compiler/compiler.h"
#include "core/core.h"
#include "lexer/lexer.h"
#include "parser/parser.h"

/* Front end plus compiler: lex, parse, type-check, and compile to
   bytecode, once as an ordinary program (test blocks ignored) and
   once in test mode (test blocks checked and compiled, no main
   required), so both paths see hostile input. Execution is not
   fuzzed here because valid programs may loop forever. */
static void run_frontend(const uint8_t *data, size_t size,
                         int test_mode) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaLexResult lexed;
    FreyaParseResult parsed;
    freya_diag_init(&diags);
    lexed = freya_lex(arena, (const char *)data, size, &diags);
    parsed = freya_parse(arena, &lexed, &diags);
    if (!freya_diag_has_errors(&diags)) {
        if (test_mode) {
            FreyaCheckOptions options;
            options.include_tests = 1;
            options.entry_tests_only = 0;
            options.require_main = 0;
            freya_check_with_options(arena, &parsed.program, &diags,
                                     options);
        } else {
            freya_check(arena, &parsed.program, &diags);
        }
    }
    if (!freya_diag_has_errors(&diags)) {
        FreyaCompiledProgram *compiled;
        if (test_mode) {
            FreyaCompileOptions options;
            options.include_tests = 1;
            options.entry_tests_only = 0;
            compiled = freya_compile_with_options(
                arena, &parsed.program, &diags, options);
        } else {
            compiled = freya_compile(arena, &parsed.program, &diags);
        }
        freya_compiled_program_free(compiled);
    }
    freya_arena_free(arena);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    run_frontend(data, size, 0);
    run_frontend(data, size, 1);
    return 0;
}
