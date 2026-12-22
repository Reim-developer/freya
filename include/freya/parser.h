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

/* Token-slice sub-parsers used by macro expansion. Each succeeds
   only when the whole slice is consumed by one construct. */
FreyaExpr *freya_parse_expr_tokens(FreyaArena *arena,
                                   const FreyaToken *tokens,
                                   size_t count, FreyaDiagList *diags);
FreyaType *freya_parse_type_tokens(FreyaArena *arena,
                                   const FreyaToken *tokens,
                                   size_t count, FreyaDiagList *diags);
FreyaPattern *freya_parse_pattern_tokens(FreyaArena *arena,
                                         const FreyaToken *tokens,
                                         size_t count,
                                         FreyaDiagList *diags);
int freya_parse_stmts_tokens(FreyaArena *arena,
                             const FreyaToken *tokens, size_t count,
                             FreyaDiagList *diags, FreyaVec *body_out);
int freya_parse_stmt_tokens(FreyaArena *arena,
                            const FreyaToken *tokens, size_t count,
                            FreyaDiagList *diags,
                            FreyaStmt **stmt_out);
/* Parses a token slice as top-level declarations (item macro
   expansion). Builtin declarations are not included. */
int freya_parse_items_tokens(FreyaArena *arena,
                             const FreyaToken *tokens, size_t count,
                             FreyaDiagList *diags,
                             FreyaProgram *program_out);

/* Expands every macro invocation in a merged program in place:
   macro_rules, templates, and AST macros, in expression,
   statement, item, type, and pattern position. Returns 0 and
   appends diagnostics on expansion failure. The loader calls
   this after name qualification; the checker and compiler
   never see an unexpanded invocation. */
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

/* AST macro evaluation hook. Running a macro body at compile
   time needs the checker, compiler, and VM, which sit above
   the parser in the library graph, so the evaluator registers
   itself here (src/comptime/macro_eval.c, registered by the
   loader) instead of the parser depending on them. The
   evaluator receives the declaration, the registry program
   (for comptime helpers), the invocation argument tokens, and
   the expansion origin id for hygiene; it appends the emitted
   tokens to a malloc'd array the caller frees and returns 1,
   or records diagnostics and returns 0. Expanding an AST macro
   with no evaluator registered is a diagnostic naming the
   missing registration, never a silent skip. */
typedef int (*FreyaMacroEvaluator)(FreyaArena *arena,
                                   const FreyaMacroDecl *decl,
                                   FreyaProgram *registry,
                                   const FreyaToken *input,
                                   size_t input_count,
                                   FreyaSpan span, int origin,
                                   FreyaDiagList *diags,
                                   FreyaToken **tokens_out,
                                   size_t *count_out);
void freya_set_macro_evaluator(FreyaMacroEvaluator evaluator);

#ifdef __cplusplus
}
#endif

#endif
