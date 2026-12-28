#ifndef FREYA_PARSER_INTERNAL_H
#define FREYA_PARSER_INTERNAL_H

#include "freya/parser.h"

#include <string.h>

/* Parser internals shared by the translation units that split
   the recursive descent parser by responsibility:
     parser.c            diagnostics and statements
     parser_decl.c       top-level declarations
     parser_program.c    program entry and token slices
     parser_node.c       shared AST node constructors and tables
     parser_expr.c       expressions, patterns, match arms
     parser_type.c       type syntax and type arguments
     parser_macro_decl.c macro/template/comptime declarations
   Cursor helpers are inline here; everything else is declared
   below with a freya_parser_ prefix so no generic names leak
   into the static library symbol table. */

/* Each nesting level recurses through the whole precedence chain
   (parse_expr down to parse_primary), so the depth limit is also
   a stack budget: 256 levels overflow the 1 MiB default Windows
   stack in test_hostile, while 64 stays well inside it on every
   platform and is far beyond hand-written nesting. The limit is
   checked at the entry of every recursive form (unary, power,
   type), not only at the leaf: a chain of prefix operators or
   parenthesized types recurses once per operator before any
   leaf is reached, so a leaf-only check never fires before
   the stack does. Array suffixes build the same spine
   iteratively, so they count against the same total depth. */
#define FREYA_MAX_EXPR_DEPTH 64

/* Left-associative chains (a + a + ...) and postfix chains
   (xs[0][0]..., p.x.x...) parse iteratively but build a
   left-deep AST, and every later walk (checker, compiler,
   compiler, formatter, LSP analysis) recurses down that spine:
   a 5000-term chain segfaulted the checker. The chain bound
   keeps the spine inside every walk's stack budget while
   staying far beyond hand-written expressions. Block nesting
   (if/for/while/match bodies) recurses in the parser itself
   and in the same later walks, so it carries the same bound. */
#define FREYA_MAX_EXPR_CHAIN 512
#define FREYA_MAX_BLOCK_DEPTH 512

/* Diagnostic cap shared by parser.c (which enforces it) and the
   qualified-name sites that would otherwise build a prefix
   string for a diagnostic the cap suppresses. */
#define FREYA_PARSER_MAX_ERRORS 32

typedef struct {
    FreyaArena *arena;
    const FreyaToken *tokens;
    size_t count;
    size_t pos;
    FreyaDiagList *diags;
    int failed; /* sticky: any syntax error in this parse */
    /* Error recovery state. suppress is set by the first
       diagnostic of a construct and cleared only at a
       synchronization point (statement line, declaration
       member line, or next top-level item), so one mistake
       reports once and the next construct reports its own.
       error_count caps the run; past the cap each further
       independent error is counted into the shared
       diagnostic budget's summary (core.h). */
    int suppress;
    size_t error_count;
    int depth;
    int block_depth;
    int no_range; /* slice bounds: .. separates the bounds */
    int suppress_at; /* AT operand: no nested AT without parens */
    int suppress_dot; /* AT operand: dot belongs to indexed value */
    int allow_otherwise; /* next parse_expr may end in otherwise */
    size_t test_count; /* internal names for test/setup/teardown */
    FreyaVec pending_annotations; /* FreyaAnnotation parsed before
                                     the next declaration, which
                                     takes them (parser_annotation.c) */
    FreyaDocComment pending_doc; /* COMMENT block parsed before
                                    the next declaration */
    int has_pending_doc;
    size_t pending_doc_offset;
} Parser;

static inline const FreyaToken *peek(const Parser *parser) {
    return &parser->tokens[parser->pos];
}

static inline const FreyaToken *peek_at(const Parser *parser,
                                        size_t ahead) {
    size_t pos = parser->pos + ahead;
    if (pos >= parser->count) {
        pos = parser->count - 1;
    }
    return &parser->tokens[pos];
}

static inline const FreyaToken *advance(Parser *parser) {
    const FreyaToken *token = &parser->tokens[parser->pos];
    if (parser->pos + 1 < parser->count) {
        parser->pos++;
    }
    return token;
}

static inline int check(const Parser *parser, FreyaTokenKind kind) {
    return peek(parser)->kind == kind;
}

static inline int match(Parser *parser, FreyaTokenKind kind) {
    if (check(parser, kind)) {
        advance(parser);
        return 1;
    }
    return 0;
}

/* Contextual keywords (returns, constant, generic, where,
   shadow, native, foreign, class, reference, ...): ordinary
   identifiers that are special only in the position that
   introduces them, so existing names keep working elsewhere. */
static inline int at_word(const Parser *parser, size_t ahead,
                          const char *word) {
    const FreyaToken *token = peek_at(parser, ahead);
    return token->kind == FREYA_TOK_IDENT && token->text != NULL &&
           strcmp(token->text, word) == 0;
}

static inline int match_word(Parser *parser, const char *word) {
    if (at_word(parser, 0, word)) {
        advance(parser);
        return 1;
    }
    return 0;
}



static inline void skip_newlines(Parser *parser) {
    while (check(parser, FREYA_TOK_NEWLINE)) {
        advance(parser);
    }
}

/* Diagnostics (parser.c) and node constructors
   (parser_node.c). */
void freya_parser_error_at(Parser *parser, FreyaSpan span,
                           FreyaDiagCode code, const char *message);
/* freya_parser_error_at with a caret label and help line. */
void freya_parser_error_ex(Parser *parser, FreyaSpan span,
                           FreyaDiagCode code, const char *label,
                           const char *help, const char *message);
/* One explicit visibility prefix: 'public' or 'private'.
   Returns 1 when a prefix was written and stores the decision
   in *is_pub; a repeated prefix is diagnosed and the first
   decision wins. */
int freya_parser_parse_visibility(Parser *parser, int *is_pub);
void freya_parser_error_ex_recoverable(Parser *parser,
                                       FreyaSpan span,
                                       FreyaDiagCode code,
                                       const char *label,
                                       const char *help,
                                       const char *message);
void freya_parser_require_visibility(Parser *parser, int written,
                                     FreyaSpan span,
                                     const char *what,
                                     const char *help);
int freya_parser_parse_mutable_param(Parser *parser);
/* Contextual 'reference' binding prefix. reference is an ordinary
   identifier; it is a prefix only where a binding form follows. */
int freya_parser_at_reference(const Parser *parser, size_t ahead);
int freya_parser_reference_prefix_ahead(const Parser *parser);
/* Parameter prefix: [mutable] reference, mutable variable, or
   none. Stores both modes; a parameter named reference (colon
   follows) is not a prefix. */
void freya_parser_parse_param_prefix(Parser *parser, int *is_mutable,
                                    int *is_shadow,
                                    int *is_reference);
/* Field prefix: [mutable] [reference] field, in that order.
   The field keyword is mandatory on every storage member. */
void freya_parser_parse_field_prefix(Parser *parser, int *is_mutable,
                                    int *is_reference);
/* Return type after 'returns': optional reference mode, then the type.
   'mutable reference' is diagnosed; the receiving binding decides
   rebindability. A return type named reference still parses. */
FreyaType *freya_parser_parse_return_type(Parser *parser,
                                         int *return_is_reference);
/* The removed alias.name module access: a caret diagnostic
   naming the alias::name form. Parsing continues with the
   qualified node so one error does not cascade. */
void freya_parser_error_module_dot(Parser *parser, FreyaSpan span,
                                   const char *alias,
                                   const char *name);
/* Claims the diagnostic slot for one syntax error: returns 1
   when the caller should add its diagnostic, 0 when an
   earlier error in the same construct (or the error cap)
   suppresses it. Sets failed and suppress either way. */
int freya_parser_report_error(Parser *parser);
/* Synchronization points. synchronize_line skips to the next
   newline (consuming it) or to end/else/EOF, then
   clears suppress unless EOF was reached, so a missing 'end'
   at EOF does not cascade. synchronize_item skips to the
   next top-level declaration starter. Both always make
   progress or stop at a token the caller consumes. */
void freya_parser_synchronize_line(Parser *parser);
void freya_parser_synchronize_member(Parser *parser);
void freya_parser_synchronize_item(Parser *parser);
/* Expect a contextual keyword; a plain expected diagnostic
   when it is absent, with no migration hint for old forms. */
void freya_parser_expect_word(Parser *parser, const char *word,
                              const char *what);
const FreyaToken *freya_parser_expect(Parser *parser,
                                      FreyaTokenKind kind,
                                      const char *what);
/* Close a named block: 'END KIND name', or 'END CONSTRUCTOR'
   with name NULL. A bare END, a wrong kind, or a name that
   does not match the opening declaration is a plain error
   naming both positions. Unnamed blocks keep plain END and
   do not call this. */
void freya_parser_expect_named_end(Parser *parser,
                                   const char *kind,
                                   const char *name,
                                   FreyaSpan opening);
FreyaExpr *freya_parser_new_expr(Parser *parser, FreyaExprKind kind,
                                 FreyaSpan span);
FreyaStmt *freya_parser_new_stmt(Parser *parser, FreyaStmtKind kind,
                                 FreyaSpan span);
FreyaType *freya_parser_new_type(Parser *parser, FreyaTypeKind kind,
                                 FreyaSpan span);
FreyaExpr *freya_parser_make_name_expr(Parser *parser,
                                       const char *name,
                                       FreyaSpan span);
FreyaExpr *freya_parser_make_integer_expr(Parser *parser, int64_t value,
                                      FreyaSpan span,
                                      FreyaTypeKind literal_kind);
FreyaExpr *freya_parser_make_binary_expr(Parser *parser, FreyaOp op,
                                         FreyaExpr *left,
                                         FreyaExpr *right,
                                         FreyaSpan span);
void freya_parser_push_arg(Parser *parser, FreyaExpr *expr,
                           FreyaExpr *arg);
FreyaType *freya_parser_make_array_type(Parser *parser,
                                        FreyaType *elem,
                                        FreyaSpan span);
FreyaType *freya_parser_make_iterator_type(Parser *parser,
                                           FreyaType *elem,
                                           FreyaSpan span);
FreyaType *freya_parser_make_named_type(Parser *parser,
                                        const char *name,
                                        FreyaSpan span);
FreyaType *freya_parser_make_generic_type(Parser *parser,
                                          FreyaTypeKind kind,
                                          const char *name,
                                          FreyaType *a, FreyaType *b,
                                          FreyaSpan span);
FreyaType *freya_parser_make_fn_type(Parser *parser, FreyaType *param,
                                     FreyaType *result,
                                     FreyaSpan span);
void freya_parser_init_function(FreyaFunction *function,
                                const char *name, FreyaSpan span);
FreyaFunction *freya_parser_new_function(Parser *parser,
                                         const char *name,
                                         FreyaSpan span);
FreyaExpr *freya_parser_make_lambda_expr(Parser *parser,
                                         FreyaFunction *function,
                                         FreyaSpan span);
int freya_parser_text_in(const char *text,
                         const char *const *names, size_t count);
#define FREYA_PARSER_TEXT_IN(text, names)                              \
    freya_parser_text_in((text), (names),                              \
                         sizeof(names) / sizeof((names)[0]))
int freya_parser_builtin_type_kind(const char *name,
                                   FreyaTypeKind *kind_out);
const char *freya_parser_builtin_type_name(FreyaTypeKind kind);
int freya_parser_elem_type_kind(const char *name,
                                FreyaTypeKind *kind_out);
const char *freya_parser_elem_type_name(FreyaTypeKind kind);
int freya_parser_compound_op(FreyaTokenKind kind, FreyaOp *op_out);
void freya_parser_expect_statement_end(Parser *parser);
FreyaStmt *freya_parser_parse_stmt(Parser *parser);
void freya_parser_finish_constructor(Parser *parser,
                                     FreyaFunction *function,
                                     const FreyaStructDecl *decl);
void freya_parser_parse_block(Parser *parser, FreyaVec *body);

/* Top-level declarations (parser_decl.c), called by the
   program entry point (parser_program.c). */
void freya_parser_parse_function_into(Parser *parser, FreyaVec *out,
                                      int is_pub,
                                      int allow_signature_only,
                                      int is_generator, int is_async,
                                      int is_unsafe, int is_overload,
                                      int is_generic);
void freya_parser_parse_bodyless_function(Parser *parser,
                                          FreyaProgram *program,
                                          int is_pub, int is_native,
                                          int is_overload,
                                          int is_generic);
void freya_parser_parse_struct(Parser *parser,
                               FreyaProgram *program, int is_pub,
                               int is_generic);
void freya_parser_parse_struct_repr(Parser *parser,
                                    FreyaProgram *program,
                                    int is_pub, int is_repr_c,
                                    int is_generic);
void freya_parser_parse_enum(Parser *parser, FreyaProgram *program,
                             int is_pub, int is_generic);
void freya_parser_parse_trait(Parser *parser, FreyaProgram *program,
                              int is_pub, int is_generic);
void freya_parser_parse_implement(Parser *parser, FreyaProgram *program,
                                  int is_generic);
void freya_parser_parse_class(Parser *parser, FreyaProgram *program,
                              int is_pub, int is_generic);
void freya_parser_parse_import(Parser *parser,
                               FreyaProgram *program);
void freya_parser_parse_use(Parser *parser, FreyaProgram *program,
                            int is_pub);
/* A uses binding ahead of the cursor: uses name from
   crate::module. uses and from are contextual, so both stay
   ordinary identifiers everywhere else. */
int freya_parser_at_uses(const Parser *parser);
void freya_parser_parse_uses(Parser *parser, FreyaProgram *program);
/* Joins two qualified-name parts with "::" in the arena.
   One-shot joins only: building a chain segment by segment
   with this copies the accumulated prefix per segment and
   retains every intermediate in the arena, which is quadratic
   time and memory in the segment count. Chain sites collect
   segments in a FreyaQualifiedName and join once. */
const char *freya_parser_join_qualified(Parser *parser,
                                        const char *left,
                                        const char *right);

/* A qualified name under construction: segments in written
   order, joined once at the end so construction is linear in
   the name length. join(count) joins the first count segments
   (the qualifier before the final name is join(count - 1));
   it returns NULL for count 0 and the segment itself, with no
   copy, for a single segment. Empty segments are skipped, as
   in freya_parser_join_qualified, so malformed chains keep
   their written segments. */
typedef struct {
    FreyaVec segments; /* const char * */
} FreyaQualifiedName;
void freya_parser_qualified_init(FreyaQualifiedName *name);
void freya_parser_qualified_push(Parser *parser,
                                 FreyaQualifiedName *name,
                                 const char *segment);
size_t freya_parser_qualified_count(const FreyaQualifiedName *name);
const char *freya_parser_qualified_segment(
    const FreyaQualifiedName *name, size_t index);
const char *freya_parser_qualified_join(Parser *parser,
                                        const FreyaQualifiedName *name,
                                        size_t count);
void freya_parser_parse_test_block(Parser *parser,
                                   FreyaProgram *program, int kind);
int freya_parser_at_test_block(const Parser *parser, int *kind);
void freya_parser_parse_alias(Parser *parser, FreyaProgram *program,
                              int is_pub);
void freya_parser_parse_constant(Parser *parser, FreyaProgram *program,
                              int is_pub);
FreyaType *freya_parser_builtin_named_type(Parser *parser,
                                           const char *name);
void freya_parser_add_builtin_traits(Parser *parser,
                                     FreyaProgram *program);

/* Annotations (parser_annotation.c). parse_annotations consumes
   leading @name / @annotations[...] forms into
   pending_annotations; the following declaration takes them
   with take_annotations, or the caller rejects them for a
   declaration kind that cannot carry annotations. */
int freya_parser_parse_annotations(Parser *parser);
void freya_parser_take_annotations(Parser *parser, FreyaVec *out);
int freya_parser_annotations_pending(const Parser *parser);
void freya_parser_reject_pending_annotations(Parser *parser,
                                             const char *what);
void freya_parser_parse_annotation_decl(Parser *parser,
                                        FreyaProgram *program,
                                        int is_pub);

/* Structured COMMENT blocks (parser_comment.c). A block
   stands before a top-level or member declaration, in
   either order with an ANNOTATIONS block; the prefix
   helper consumes both forms. The caller attaches the
   pending block to the declaration it parsed, or rejects
   it when no declaration follows. */
int freya_parser_at_comment_block(const Parser *parser);
int freya_parser_doc_pending(const Parser *parser);
void freya_parser_name_comment_examples(Parser *parser,
                                        FreyaProgram *program);
void freya_parser_parse_comment_block(Parser *parser,
                                      FreyaProgram *program);
void freya_parser_parse_doc_prefix(Parser *parser,
                                   FreyaProgram *program);
void freya_parser_attach_doc(Parser *parser,
                             FreyaProgram *program,
                             size_t decl_offset);
void freya_parser_attach_member_doc(Parser *parser,
                                    FreyaProgram *program,
                                    size_t decl_offset,
                                    const char *container,
                                    const char *member);
void freya_parser_reject_pending_doc(Parser *parser,
                                     const char *what);
void freya_parser_clear_pending_doc(Parser *parser);

FreyaPattern *freya_parser_new_pattern(Parser *parser,
                                      FreyaPatternKind kind,
                                      FreyaSpan span);

/* Expressions: parser_primary.c (primary expressions and
   literal tails), parser_pattern.c (patterns and match
   arms), parser_expr.c (postfix and binary operators). */
FreyaExpr *freya_parser_parse_primary(Parser *parser);
FreyaExpr *freya_parser_parse_collection_literal_body(
    Parser *parser, FreyaExpr *expr);
void freya_parser_parse_call_args(Parser *parser, FreyaExpr *expr);
FreyaExpr *freya_parser_parse_enum_variant_tail(
    Parser *parser, const char *enum_name,
    const char *module_alias, FreyaVec type_args, FreyaSpan span);
FreyaExpr *freya_parser_parse_match_expr(Parser *parser,
                                         FreyaSpan span);
FreyaExpr *freya_parser_parse_expr(Parser *parser);
/* An expression position that may end in 'otherwise error' or
   'otherwise absent': a whole initializer, assignment, return,
   condition, iterable, arm value, or expression statement. */
FreyaExpr *freya_parser_parse_expr_otherwise(Parser *parser);
FreyaExpr *freya_parser_parse_binary(Parser *parser,
                                     int min_precedence);
FreyaExpr *freya_parser_parse_postfix(Parser *parser);
FreyaExpr *freya_parser_parse_unary(Parser *parser);
FreyaPattern *freya_parser_parse_pattern(Parser *parser);
FreyaMatchArm freya_parser_parse_match_arm(Parser *parser,
                                           int is_expr);

/* Types (parser_type.c). */
FreyaType *freya_parser_parse_type(Parser *parser);
int freya_parser_try_parse_type_args(Parser *parser, FreyaVec *out,
                                     const char *owner);
void freya_parser_parse_trait_ref(Parser *parser, FreyaBound *bound);
/* The where clause declaring a generic declaration's type
   parameters: where T: Show and Eq, U: typing::AnyType.
   is_generic records the generic keyword; a where clause
   without it, and the keyword without a where clause, are
   both errors. what names the declaration kind. */
void freya_parser_parse_where_clause(Parser *parser, FreyaVec *out,
                                     int is_generic, FreyaSpan span,
                                     const char *what);

/* Macro, template, and comptime declarations
   (parser_macro_decl.c). */
const FreyaToken *freya_parser_collect_delimited(Parser *parser,
                                           size_t *count_out,
                                           FreyaSpan span);
int freya_parser_at_macro_invocation(const Parser *parser);
FreyaExpr *freya_parser_parse_macro_call_expr(Parser *parser);
FreyaStmt *freya_parser_parse_macro_call_stmt(Parser *parser);
void freya_parser_parse_macro_decl(Parser *parser,
                                   FreyaProgram *program, int is_pub);
void freya_parser_parse_template_decl(Parser *parser,
                                      FreyaProgram *program,
                                      int is_pub, int is_ast_macro);
void freya_parser_parse_comptime_decl(Parser *parser,
                                      FreyaProgram *program,
                                      int is_pub);
void freya_parser_parse_item_macro(Parser *parser,
                                   FreyaProgram *program);

#endif
