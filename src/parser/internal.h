#ifndef FREYA_PARSER_INTERNAL_H
#define FREYA_PARSER_INTERNAL_H

#include "freya/parser.h"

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
   type, concise binding), not only at the leaf: a chain of
   prefix operators or parenthesized types recurses once per
   operator before any leaf is reached, so a leaf-only check
   never fires before the stack does. Array suffixes and
   concise lambda parameters build the same spine iteratively,
   so they count against the same total depth. */
#define FREYA_MAX_EXPR_DEPTH 64

/* Left-associative chains (a + a + ...) and postfix chains
   (xs[0][0]..., p.x.x...) parse iteratively but build a
   left-deep AST, and every later walk (checker, compiler,
   codegen, formatter, LSP analysis) recurses down that spine:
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
    int pending_gt; /* second '>' of a '>>' split in type arguments */
    int no_struct_literal; /* match scrutinee: { opens the arms */
    int no_range; /* slice bounds: .. separates the bounds */
    size_t test_count; /* internal names for test/setup/teardown */
    int concise; /* enable: concise; header seen for this file */
    int no_application; /* equation parameter list: juxtaposition
                           is pattern application, not a call */
    int no_pipe; /* comprehension element: | separates, not or */
    int no_in; /* var initializer: in separates, not membership */
    FreyaVec pending_annotations; /* FreyaAnnotation parsed before
                                     the next declaration, which
                                     takes them (parser_annotation.c) */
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

static inline void skip_newlines(Parser *parser) {
    while (check(parser, FREYA_TOK_NEWLINE)) {
        advance(parser);
    }
}

/* Diagnostics (parser.c) and node constructors
   (parser_node.c, shared with concise mode). */
void freya_parser_error_at(Parser *parser, FreyaSpan span,
                           FreyaDiagCode code, const char *message);
/* freya_parser_error_at with a caret label and help line. */
void freya_parser_error_ex(Parser *parser, FreyaSpan span,
                           FreyaDiagCode code, const char *label,
                           const char *help, const char *message);
/* Removed-syntax diagnostics with migration help: 'let' bindings
   and bare 'var' parameters. Parsing continues with the new
   meaning so one error does not cascade. */
void freya_parser_error_let(Parser *parser, FreyaSpan span);
/* One explicit visibility prefix: 'public' or 'private' (the
   removed 'pub' spelling still parses as public here and is
   diagnosed by the migration round). Returns 1 when a prefix
   was written and stores the decision in *is_pub; a repeated
   prefix is diagnosed and the first decision wins. */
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
   newline (consuming it) or to end/elif/else/EOF, then
   clears suppress unless EOF was reached, so a missing 'end'
   at EOF does not cascade. synchronize_item skips to the
   next top-level declaration starter. Both always make
   progress or stop at a token the caller consumes. */
void freya_parser_synchronize_line(Parser *parser);
void freya_parser_synchronize_member(Parser *parser);
void freya_parser_synchronize_item(Parser *parser);
const FreyaToken *freya_parser_expect(Parser *parser,
                                      FreyaTokenKind kind,
                                      const char *what);
int freya_parser_expect_gt(Parser *parser);
FreyaExpr *freya_parser_new_expr(Parser *parser, FreyaExprKind kind,
                                 FreyaSpan span);
FreyaStmt *freya_parser_new_stmt(Parser *parser, FreyaStmtKind kind,
                                 FreyaSpan span);
FreyaType *freya_parser_new_type(Parser *parser, FreyaTypeKind kind,
                                 FreyaSpan span);
FreyaExpr *freya_parser_make_name_expr(Parser *parser,
                                       const char *name,
                                       FreyaSpan span);
FreyaExpr *freya_parser_make_int_expr(Parser *parser, int64_t value,
                                      FreyaSpan span,
                                      FreyaTypeKind literal_kind);
FreyaExpr *freya_parser_make_binary_expr(Parser *parser, FreyaOp op,
                                         FreyaExpr *left,
                                         FreyaExpr *right,
                                         FreyaSpan span);
void freya_parser_push_arg(Parser *parser, FreyaExpr *expr,
                           FreyaExpr *arg);
FreyaExpr *freya_parser_make_call_expr(Parser *parser,
                                       FreyaExpr *callee,
                                       FreyaVec *args,
                                       FreyaSpan span);
FreyaExpr *freya_parser_make_method_expr(Parser *parser,
                                         FreyaExpr *receiver,
                                         const char *name,
                                         FreyaExpr *arg,
                                         FreyaSpan span);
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
void freya_parser_push_param(Parser *parser, FreyaFunction *function,
                             const char *name, FreyaSpan span,
                             FreyaType *type, int is_inferred);
FreyaExpr *freya_parser_make_lambda_expr(Parser *parser,
                                         FreyaFunction *function,
                                         FreyaSpan span);
FreyaExpr *freya_parser_make_inferred_lambda(Parser *parser,
                                             const char *param_name,
                                             FreyaType *param_type,
                                             FreyaExpr *body,
                                             FreyaSpan span);
FreyaExpr *freya_parser_make_operator_lambda(Parser *parser,
                                             FreyaExpr *body,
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
int freya_parser_section_op(FreyaTokenKind kind, FreyaOp *op_out);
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
                                      int is_unsafe);
void freya_parser_parse_bodyless_function(Parser *parser,
                                          FreyaProgram *program,
                                          int is_pub, int is_host);
void freya_parser_parse_struct(Parser *parser,
                               FreyaProgram *program, int is_pub);
void freya_parser_parse_struct_repr(Parser *parser,
                                    FreyaProgram *program,
                                    int is_pub, int is_repr_c);
void freya_parser_parse_enum(Parser *parser, FreyaProgram *program,
                             int is_pub);
void freya_parser_parse_trait(Parser *parser, FreyaProgram *program,
                              int is_pub);
void freya_parser_parse_impl(Parser *parser, FreyaProgram *program);
void freya_parser_parse_class(Parser *parser, FreyaProgram *program,
                              int is_pub);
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
void freya_parser_parse_const(Parser *parser, FreyaProgram *program,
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

/* Concise mode: pure syntax sugar that desugars to the
   ordinary AST, so no backend knows it exists.
   parser_concise.c       expression desugaring
   parser_concise_decl.c  equation declarations, inference
   parser_concise_class.c classes, dispatch, file header */
FreyaType *freya_parser_concise_closure_elem(Parser *parser,
                                             FreyaExpr *closure,
                                             FreyaSpan span);
FreyaType *freya_parser_concise_literal_type(Parser *parser,
                                             const FreyaExpr *expr);
FreyaType *freya_parser_concise_infer_from_uses(Parser *parser,
                                                const char *name,
                                                FreyaVec *guards,
                                                FreyaVec *bodies,
                                                FreyaSpan span);
void freya_parser_concise_parse_equations(Parser *parser,
                                          FreyaProgram *program,
                                          const FreyaToken *name,
                                          int is_pub);
int freya_parser_concise_header(Parser *parser);
int freya_parser_at_concise_decl(const Parser *parser);
void freya_parser_parse_concise_decl(Parser *parser,
                                    FreyaProgram *program,
                                    int is_pub);
FreyaExpr *freya_parser_concise_lambda(Parser *parser,
                                      FreyaSpan span);
FreyaExpr *freya_parser_concise_section(Parser *parser);
FreyaExpr *freya_parser_concise_prelude(Parser *parser,
                                       const FreyaToken *name);
FreyaExpr *freya_parser_concise_apply(Parser *parser,
                                     FreyaExpr *callee,
                                     FreyaVec *args);
FreyaExpr *freya_parser_concise_compose(Parser *parser,
                                       FreyaExpr *left,
                                       FreyaExpr *right);
FreyaExpr *freya_parser_concise_var(Parser *parser, int is_mutable,
                                   FreyaSpan span);
FreyaExpr *freya_parser_concise_do(Parser *parser,
                                   FreyaSpan span);
FreyaExpr *freya_parser_concise_comprehension(Parser *parser,
                                             FreyaSpan span,
                                             FreyaExpr *element);
FreyaPattern *freya_parser_new_pattern(Parser *parser,
                                      FreyaPatternKind kind,
                                      FreyaSpan span);

/* Expressions: parser_primary.c (primary expressions and
   literal tails), parser_pattern.c (patterns and match
   arms), parser_expr.c (postfix and binary operators). */
FreyaExpr *freya_parser_parse_primary(Parser *parser);
FreyaExpr *freya_parser_parse_collection_literal_body(
    Parser *parser, FreyaExpr *expr);
FreyaExpr *freya_parser_parse_struct_literal_body(Parser *parser,
                                                  FreyaExpr *expr);
void freya_parser_parse_call_args(Parser *parser, FreyaExpr *expr);
FreyaExpr *freya_parser_parse_enum_variant_tail(
    Parser *parser, const char *enum_name,
    const char *module_alias, FreyaVec type_args, FreyaSpan span);
FreyaExpr *freya_parser_parse_match_expr(Parser *parser,
                                         FreyaSpan span);
FreyaExpr *freya_parser_parse_expr(Parser *parser);
FreyaExpr *freya_parser_parse_binary(Parser *parser,
                                     int min_precedence);
FreyaExpr *freya_parser_parse_conditional_no_range(Parser *parser);
FreyaExpr *freya_parser_parse_postfix(Parser *parser);
FreyaExpr *freya_parser_parse_unary(Parser *parser);
FreyaPattern *freya_parser_parse_pattern(Parser *parser);
FreyaMatchArm freya_parser_parse_match_arm(Parser *parser,
                                           int is_expr);

/* Types (parser_type.c). */
FreyaType *freya_parser_parse_type(Parser *parser);
int freya_parser_try_parse_type_args(Parser *parser, FreyaVec *out);
void freya_parser_parse_trait_ref(Parser *parser, FreyaBound *bound);
void freya_parser_parse_type_params(Parser *parser, FreyaVec *out);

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
