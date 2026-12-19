#include <stddef.h>
#include <stdint.h>

#include "checker/checker.h"
#include "core/core.h"
#include "lexer/lexer.h"
#include "parser/parser.h"

/* Front end only: lex, parse, and type-check. The interpreter is not
   fuzzed here because valid programs may loop forever. */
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
    freya_arena_free(arena);
    return 0;
}
