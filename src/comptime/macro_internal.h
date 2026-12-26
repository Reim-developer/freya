#ifndef FREYA_COMPTIME_MACRO_INTERNAL_H
#define FREYA_COMPTIME_MACRO_INTERNAL_H

#include "freya/comptime.h"

#include "freya/ast.h"
#include "freya/bytecode.h"
#include "freya/checker.h"
#include "freya/compiler.h"
#include "freya/core.h"
#include "freya/lexer.h"
#include "freya/parser.h"
#include "freya/value.h"
#include "freya/vm.h"

/* Shared internals of AST macro evaluation, split by
 * responsibility:
 *
 *   macro_quote.c     token vectors, token and operator
 *                     spelling, the Ast prelude, and
 *                     emitting Ast construction tokens
 *   macro_transform.c quote forms in a macro body become
 *                     Ast construction tokens
 *   macro_ast.c       invocation arguments to Ast values,
 *                     returned Ast values back to tokens
 *   macro_eval.c      the sandboxed evaluator and the
 *                     parser hook registration
 */

#define FREYA_MACRO_EVAL_BUDGET 20000000u
#define FREYA_MACRO_EVAL_MEMORY_CAP (64u * 1024u * 1024u)
#define FREYA_MACRO_MAX_NODES 100000
#define FREYA_MACRO_MAX_NODE_DEPTH 512

/* Growable token buffer. Invariant: failed is sticky and
   message names the first failure, so callers check once
   at the end. */
typedef struct {
    FreyaToken *tokens;
    size_t count;
    size_t capacity;
    int failed;
    char message[256];
} TokenVec;

void freya_macro_tv_push(TokenVec *vec, FreyaToken token);
FreyaToken freya_macro_make_token(FreyaTokenKind kind,
                                  const char *text,
                                  FreyaSpan span);
void freya_macro_tv_ident(TokenVec *vec, const char *text,
                          FreyaSpan span);
void freya_macro_tv_kind(TokenVec *vec, FreyaTokenKind kind,
                         FreyaSpan span);
void freya_macro_tv_string(TokenVec *vec, const char *text,
                           size_t length, FreyaSpan span);
void freya_macro_tv_integer(TokenVec *vec, int64_t value,
                        FreyaSpan span);

/* Spelling of one token, for token Ast nodes. The spelling
   lexes back to the same token. Arena-owned. */
const char *freya_macro_token_spelling(FreyaArena *arena,
                                       const FreyaToken *token);
const char *freya_macro_op_spelling(FreyaOp op);

/* The Ast prelude: the node type and constructors available
   in every macro body. */
extern const char *FREYA_MACRO_AST_PRELUDE;

/* Whether an expression converts to a structured Ast node.
   Anything else converts to token nodes. */
int freya_macro_expr_supported(const FreyaExpr *expr);

/* The struct Ast node text for a construction expression:
   the type name, module-qualified with a dot when written
   qualified, with explicit type arguments in angle
   brackets. Handles both the checked construction node
   and the parsed new Type(...) form. */
void freya_macro_construction_name(const FreyaExpr *expr,
                                   char *buffer, size_t size);

/* Emits Ast construction tokens for one expression, with
   unquote placeholders splicing the recorded unquote
   expression tokens. */
typedef struct {
    FreyaArena *arena;
    const FreyaToken **unquotes;
    const size_t *unquote_counts;
    size_t unquote_count;
    int failed;
    char message[256];
} QuoteEmit;

void freya_macro_emit_expr_ast(QuoteEmit *quote, TokenVec *out,
                               const FreyaExpr *expr);
/* Emits a tokens-node construction from raw tokens,
   splicing $(...) and $name unquotes as Ast expressions. */
void freya_macro_emit_tokens_ast(FreyaArena *arena,
                                 TokenVec *out,
                                 const FreyaToken *tokens,
                                 size_t count, const char *kind,
                                 FreyaSpan span);

/* Transforms quote forms in a macro body to Ast
   construction tokens. Returns 0 with a message on
   malformed quote use. */
int freya_macro_transform_body(FreyaArena *arena,
                               const FreyaToken *body,
                               size_t body_count, TokenVec *out,
                               char *message,
                               size_t message_capacity,
                               FreyaSpan *error_span);

/* One invocation argument as an Ast value: structured for
   supported expressions, token nodes otherwise. */
FreyaValue freya_macro_arg_ast_value(FreyaArena *arena,
                                     const FreyaIrStructDecl *decl,
                                     const FreyaToken *tokens,
                                     size_t count,
                                     FreyaSpan span);

/* A returned Ast value back to tokens. Invariant: failed
   is sticky and message names the first failure; nodes
   and depth are capped so a hostile Ast cannot expand
   without bound. */
typedef struct {
    FreyaArena *arena;
    FreyaSpan invocation;
    int origin;
    size_t nodes;
    int failed;
    char message[256];
} AstEmit;

void freya_macro_emit_ast_value(AstEmit *emit, TokenVec *out,
                                const FreyaValue *value,
                                int depth);

#endif
