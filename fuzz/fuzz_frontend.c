#include <stddef.h>
#include <stdint.h>

#include "checker/checker.h"
#include "compiler/compiler.h"
#include "core/core.h"
#include "lexer/lexer.h"
#include "parser/parser.h"

/* Front end plus compiler: lex, parse, type-check, and compile to
   bytecode. Execution is not fuzzed here because valid programs may
   loop forever. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaLexResult lexed;
    FreyaParseResult parsed;
    freya_diag_init(&diags);
    lexed = freya_lex(arena, (const char *)data, size, &diags);
    parsed = freya_parse(arena, &lexed, &diags);
    if (!freya_diag_has_errors(&diags)) {
        freya_check(arena, &parsed.program, &diags);
    }
    if (!freya_diag_has_errors(&diags)) {
        FreyaCompiledProgram *compiled =
            freya_compile(arena, &parsed.program, &diags);
        freya_compiled_program_free(compiled);
    }
    freya_arena_free(arena);
    return 0;
}
