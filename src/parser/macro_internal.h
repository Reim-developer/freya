#ifndef FREYA_PARSER_MACRO_INTERNAL_H
#define FREYA_PARSER_MACRO_INTERNAL_H

#include "core/name_index.h"
#include "freya/parser.h"
#include "parser/internal.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Macro expansion internals shared by the translation units
   that split expansion by responsibility:
     macro.c          rule matcher and transcriber emission
     macro_hygiene.c  hygiene renaming of introduced bindings
     macro_template.c template and AST macro token emission
     macro_expand.c   invocation contexts and AST rewriting
   Types keep their short names inside this header; functions
   crossing a file boundary carry a freya_macro_ prefix so no
   generic names leak into the static library symbol table. */

/* Macro expansion: macro_rules (after Rust), templates and
 * AST macros (after Nim), in expression, statement, item,
 * type, and pattern position.
 *
 * A rule matcher is a token tree: literal tokens, fragment
 * captures ($name:expr, :ident, :ty, :literal, :tt, :stmt),
 * and repetitions ($( ... ),* / + / ? with an optional
 * separator). Matching is structural over tokens with
 * backtracking; fragment extents are validated by parsing the
 * candidate slice with the real expression, type, or statement
 * parser, so a capture always holds a well-formed fragment.
 * The transcriber emits a new token stream (captures spliced
 * as token slices, never as text), which is parsed in the
 * invocation context. Nested invocations expand recursively
 * under a depth limit.
 *
 * Hygiene: tokens the transcriber introduces carry the
 * expansion id in their span; fragment tokens keep the
 * call-site origin. Bindings introduced by the transcriber
 * (variable/mutable variable, for, lambda parameters, destructuring, match
 * patterns) are renamed to a name no source identifier can
 * spell, together with their uses, so a macro-local cannot
 * capture or be captured by call-site names. Free identifiers
 * in the transcriber resolve at the call site; that is the
 * one deliberate difference from Rust, whose definition-site
 * resolution needs module-aware name resolution at expansion
 * time. It is documented in the guide.
 */

#define FREYA_MACRO_MAX_DEPTH 64
#define FREYA_MACRO_MAX_INPUT_TOKENS 8192
#define FREYA_MACRO_MAX_OUTPUT_TOKENS 65536
#define FREYA_MACRO_MAX_ATTEMPTS 200000
#define FREYA_MACRO_MAX_REP_DEPTH 8

typedef enum {
    FRAG_EXPR,
    FRAG_IDENT,
    FRAG_TY,
    FRAG_LITERAL,
    FRAG_TT,
    FRAG_STMT,
    FRAG_PAT
} FragKind;

typedef struct {
    const FreyaToken *tokens;
    size_t count;
    size_t rep_path[FREYA_MACRO_MAX_REP_DEPTH];
    size_t rep_depth;
} Capture;

typedef struct {
    const char *name;
    FragKind kind;
    Capture *captures;
    size_t count;
    size_t capacity;
} Binding;

typedef struct {
    FreyaArena *arena;
    Binding *bindings;
    size_t binding_count;
    size_t binding_capacity;
    size_t rep_indices[FREYA_MACRO_MAX_REP_DEPTH];
    size_t rep_depth;
    size_t attempts;
    int failed; /* malformed matcher, not just no match */
    char message[256];
} Matcher;

typedef struct Expand Expand;
struct Expand {
    FreyaArena *arena;
    FreyaProgram *program;
    FreyaProgram *registry;
    FreyaMacroResolver resolver;
    void *resolver_context;
    FreyaDiagList *diags;
    int next_origin;
    int failed;
    /* Macro name indexes over the registry and program
       lists, refreshed as item macros append generated
       declarations: invocation lookup was a linear scan
       per invocation, quadratic in a file with tens of
       thousands of macros and invocations. First
       declaration wins, as the scan resolved. */
    FreyaNameIndex registry_index;
    size_t registry_indexed_count;
    const void *registry_indexed_items;
    FreyaNameIndex program_index;
    size_t program_indexed_count;
    const void *program_indexed_items;
};

/* Transcriber emission. Output tokens accumulate in a malloc
   vector; transcriber tokens get the expansion origin in their
   span, capture tokens keep their call-site spans. */
typedef struct {
    FreyaToken *tokens;
    size_t count;
    size_t capacity;
    int failed;
    char message[256];
} Emit;

typedef enum {
    MACRO_CTX_EXPR,
    MACRO_CTX_STMT,
    MACRO_CTX_ITEM,
    MACRO_CTX_TYPE,
    MACRO_CTX_PATTERN
} MacroContext;

typedef struct {
    size_t input_end;
} FreyaMacroEndContext;

typedef int (*FreyaMacroMatchCont)(void *context, size_t input_pos);

/* Matcher and transcriber (macro.c). */
int freya_macro_frag_kind(const char *name, FragKind *kind_out);
int freya_macro_is_open(FreyaTokenKind kind);
int freya_macro_is_close(FreyaTokenKind kind);
size_t freya_macro_group_end(const FreyaToken *tokens, size_t pos,
                             size_t end);
int freya_macro_match_seq(Matcher *matcher, const FreyaToken *pattern,
                          size_t pattern_pos, size_t pattern_end,
                          const FreyaToken *input, size_t input_pos,
                          size_t input_end, FreyaMacroMatchCont cont,
                          void *cont_context);
/* Context is a FreyaMacroEndContext. */
int freya_macro_end_cont(void *context, size_t input_pos);
void freya_macro_emit_token(Emit *emit, FreyaToken token);
void freya_macro_emit_seq(Emit *emit, const Matcher *matcher,
                          const FreyaToken *tokens, size_t begin,
                          size_t end, size_t *path, size_t depth,
                          int origin);

/* Hygiene renaming (macro_hygiene.c). */
void freya_macro_apply_hygiene(Expand *expand, int origin,
                               FreyaExpr *expr, FreyaVec *body);

/* Template expansion (macro_template.c). */
int freya_macro_expand_template(Expand *expand,
                                const FreyaMacroDecl *decl,
                                const FreyaToken *input,
                                size_t input_count, FreyaSpan span,
                                MacroContext context, Emit *emit,
                                int origin);

#endif
