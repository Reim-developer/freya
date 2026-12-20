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

/* Token-slice sub-parsers used by macro expansion. Each succeeds
   only when the whole slice is consumed by one construct. */
FreyaExpr *freya_parse_expr_tokens(FreyaArena *arena,
                                   const FreyaToken *tokens,
                                   size_t count, FreyaDiagList *diags);
FreyaType *freya_parse_type_tokens(FreyaArena *arena,
                                   const FreyaToken *tokens,
                                   size_t count, FreyaDiagList *diags);
int freya_parse_stmts_tokens(FreyaArena *arena,
                             const FreyaToken *tokens, size_t count,
                             FreyaDiagList *diags, FreyaVec *body_out);
int freya_parse_stmt_tokens(FreyaArena *arena,
                            const FreyaToken *tokens, size_t count,
                            FreyaDiagList *diags,
                            FreyaStmt **stmt_out);

/* Expands every macro invocation in a merged program in place.
   Returns 0 and appends diagnostics on expansion failure. The
   loader calls this after name qualification; the checker and
   compiler never see an unexpanded invocation. */
int freya_expand_macros(FreyaArena *arena, FreyaProgram *program,
                        FreyaDiagList *diags);

/* Expansion with an external macro registry and name resolver,
   used by the loader: invocations in one module resolve through
   its imports and use bindings to qualified macro names in the
   registry program, and expansion runs before name rewriting so
   transcriber identifiers qualify like source identifiers. The
   resolver returns the qualified name, or NULL after recording
   a diagnostic. */
typedef const char *(*FreyaMacroResolver)(void *context,
                                          const char *module_alias,
                                          const char *name,
                                          FreyaSpan span);
int freya_expand_macros_with(FreyaArena *arena, FreyaProgram *program,
                             FreyaProgram *registry,
                             FreyaMacroResolver resolver,
                             void *resolver_context,
                             FreyaDiagList *diags);

#endif
