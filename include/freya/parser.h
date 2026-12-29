#ifndef FREYA_PARSER_H
#define FREYA_PARSER_H

#include "freya/core.h"
#include "freya/lexer.h"
#include "freya/ast.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    FreyaProgram program;
} FreyaParseResult;

/* Parses a token stream into a program. On error, diagnostics are
   appended to diags and the program may be partial. The parser
   recovers at statement, member, and declaration boundaries, so
   one run reports independent syntax errors across the file;
   errors inside one construct are suppressed after the first
   instead of cascading. */
FreyaParseResult freya_parse(FreyaArena *arena, const FreyaLexResult *lexed,
                             FreyaDiagList *diags);

/* Token-slice sub-parsers. Each succeeds only when the whole
   slice is consumed by one construct: a type (the embedding
   API parses host function signatures) or a statement list
   (a COMMENT EXAMPLE block). */
FreyaType *freya_parse_type_tokens(FreyaArena *arena,
                                   const FreyaToken *tokens,
                                   size_t count, FreyaDiagList *diags);
int freya_parse_stmts_tokens(FreyaArena *arena,
                             const FreyaToken *tokens, size_t count,
                             FreyaDiagList *diags, FreyaVec *body_out);

#ifdef __cplusplus
}
#endif

#endif
