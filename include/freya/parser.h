#ifndef FREYA_PARSER_H
#define FREYA_PARSER_H

#include "freya/core.h"
#include "freya/lexer.h"
#include "freya/ast.h"

typedef struct {
    FreyaProgram program;
} FreyaParseResult;

/* Parses a token stream into a program. On error, diagnostics are
   appended to diags and the program may be partial. */
FreyaParseResult freya_parse(FreyaArena *arena, const FreyaLexResult *lexed,
                             FreyaDiagList *diags);

#endif
