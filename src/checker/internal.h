#ifndef FREYA_CHECKER_INTERNAL_H
#define FREYA_CHECKER_INTERNAL_H

#include "freya/checker.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "core/name_index.h"

typedef struct {
    const char *name;
    FreyaType *type;
    int mutable; /* plain binding: rebindable; reference
                    binding: rebindable alias */
    int is_reference; /* mutation through the alias is always
                         allowed; mutable governs rebinding */
    int depth;
    size_t lambda_depth;
    int *captured_flag;
    FreyaSpan span;
    int *result_used_flag; /* variable bindings only: set on read,
                              checked at scope exit for Result */
} FreyaCheckerSymbol;

/* One scoped-symbol declaration's effect on the symbol index,
   undone when the scope that declared it leaves: the binding
   the name had before, if any. */
typedef struct {
    const char *name;
    size_t previous; /* symbol position plus one */
    int had_previous;
} FreyaCheckerSymbolUndo;

/* Did-you-mean candidate trie. Suggestion search walked
   every declaration with a bounded edit-distance DP per
   unknown name, quadratic in a generated program with
   tens of thousands of declarations and unknowns. The
   trie shares candidate prefixes and the search carries
   one banded DP row per depth, pruning subtrees whose
   row minimum cannot beat the best distance so far.
   seq is the candidate's position in scan order (the
   tie-break), live_count its live declarations of that
   exact name (scoped symbols enter and leave), and
   min_seq the smallest seq in the subtree, never raised
   on removal, which only weakens pruning. */
typedef struct {
    int child;
    int sibling;
    int seq;
    int min_seq;
    int live_count;
    unsigned char ch;
} FreyaSuggestNode;

typedef struct {
    FreyaSuggestNode *nodes;
    size_t count;
    size_t capacity;
    const char **names; /* by seq */
    size_t name_count;
    size_t name_capacity;
    int built;
} FreyaSuggestTrie;

/* One enumeration variant a scoped binding can shadow: the
   index key is the defining module qualifier and variant name
   joined by a dot (the variant name alone for a builtin
   variant and for an entry-module variant), so a binding
   probes its own module key and, for a builtin variant, the
   bare name. */
typedef struct {
    const char *enum_name; /* short declaration name */
    const char *variant_name;
    const char *file;
    FreyaSpan span;
    int is_builtin;
} FreyaCheckerVariantShadow;

/* Definite assignment state for the class constructor body
   being checked. definite[i] means field i is initialized on
   every path to the current point (by its field initializer
   or a direct BIND to SELF.field); maybe[i] means some path
   to the current point initialized it, which is what makes a
   second assignment to an immutable field an error even when
   the first assignment was conditional. */
typedef struct {
    const FreyaStructDecl *decl;
    FreyaSpan self_span; /* prologue SELF binding identity */
    unsigned char *definite;
    unsigned char *maybe;
    int suppress_self_whole; /* checking SELF.field base or a
                                direct assignment target */
    long exempt_field; /* direct assignment target field index
                          exempt from the definite read check,
                          or -1 */
} FreyaCheckerConstructor;

typedef struct {
    FreyaArena *arena;
    FreyaProgram *program;
    FreyaDiagList *diags;
    FreyaVec symbols; /* FreyaCheckerSymbol */
    int scope_depth;
    int loop_depth;
    /* Current recursive-walk depth (blocks, expressions, and
       types share the counter) against FREYA_MAX_AST_DEPTH.
       The counter also counts the function block and call
       levels the walk starts below, so its guard sits three
       levels past the shared bound. A combined tree past the
       total is a diagnostic, not a stack overflow in
       check_expr/check_block/validate_type. */
    int ast_depth;
    int ast_depth_reported;
    FreyaType *return_type;
    int return_is_reference;
    FreyaType *yield_type; /* non-NULL inside a generator body */
    int in_async;  /* inside an async function or async lambda */
    int in_unsafe; /* inside an unsafe expression (FFI boundary) */
    /* Inside a function defined in a std::<name> module: hidden
       std.* primitives are callable only there. Lambdas inherit
       the defining function's context. */
    int in_stdlib_module;
    /* Checking a call that resolved to std::asynchronous
       spawn_task or block_on_task: the checker lowers it to
       the hidden primitive, whose element type comes from the
       future or task argument. Set only around that one call,
       so writing the primitive name directly stays rejected. */
    int in_task_primitive_call;
    const char *function_name;
    const FreyaVec *type_params;
    const FreyaVec *extra_type_params;
    FreyaVec lambdas; /* FreyaExpr* currently being checked */
    FreyaVec alias_stack; /* const char* */
    FreyaCheckOptions options;
    /* Class body context: the internal name of the class whose
       body is being checked, or NULL. Only code in that context
       may touch private members of that class; trait implement_blocks and
       separate inherent implement_blocks do not gain private access. */
    const char *current_class_name;
    int current_is_constructor;
    FreyaCheckerConstructor *constructor; /* non-NULL only while
                                             checking a
                                             constructor body */
    /* Defining module path of the function being checked, or
       NULL in a single-module program: private struct fields
       and private inherent methods are accessible only from
       the module that declares them. */
    const char *current_file;
    const char *current_package;
    /* Defining module qualifier of the function being
       checked, from FreyaFunction.module_name: NULL in a
       single-module program, "" in the entry module, the
       internal name prefix in an imported module. The
       module-level names visible bare in the body are the
       constants, functions, and resolved USE bindings whose
       merged name is this qualifier and the written name
       joined by a dot, or the written name alone when the
       qualifier is empty. */
    const char *current_module;
    /* Name indexes over the program declaration lists, built
       once when checking starts (the lists do not grow while
       checking): name to first declaration position. A linear
       scan per lookup made resolution quadratic in the
       declaration count. The symbol index maps a name to its
       latest scoped symbol position plus one and is maintained
       through declarations and scope exits by the undo stack,
       one entry per live symbol. */
    FreyaNameIndex function_index;
    FreyaNameIndex struct_index;
    FreyaNameIndex enum_index;
    FreyaNameIndex trait_index;
    FreyaNameIndex alias_index;
    FreyaNameIndex constant_index;
    /* Resolved USE value bindings by merged name (qualifier
       and bound name joined by a dot), to first binding
       position. */
    FreyaNameIndex module_binding_index;
    /* Enumeration variants by shadow key, to first entry
       position in variant_shadows. */
    FreyaNameIndex variant_index;
    FreyaVec variant_shadows; /* FreyaCheckerVariantShadow */
    FreyaNameIndex symbol_index;
    FreyaVec symbol_undo; /* FreyaCheckerSymbolUndo */
    /* Overload set members collected by validation, so call
       resolution scans sets rather than every declaration:
       free members as FreyaFunction*, method members as
       FreyaOverloadCandidate. */
    FreyaVec overload_functions;
    FreyaVec overload_methods;
    FreyaSuggestTrie function_trie;
    FreyaSuggestTrie type_trie;
    FreyaSuggestTrie symbol_trie;
    unsigned char *suggest_rows;
    size_t suggest_rows_capacity;
} FreyaChecker;

/* Builds and releases the declaration and symbol indexes.
   Called by the check entry point around the whole check. */
void freya_checker_build_indexes(FreyaChecker *checker);
void freya_checker_free_indexes(FreyaChecker *checker);
/* Truncates the scoped symbols to mark, restoring the symbol
   index bindings the truncated declarations replaced. Every
   symbols.count assignment goes through here. */
void freya_checker_symbols_truncate(FreyaChecker *checker, size_t mark);
/* First declaration of name in a name-first declaration list,
   through its index when built, by scan otherwise. */
const void *freya_checker_find_decl(const FreyaNameIndex *index,
                                    const FreyaVec *decls,
                                    const char *name);

FreyaType *freya_checker_make_type(FreyaChecker *checker, FreyaTypeKind kind,
                                   FreyaSpan span);
/* Short spelling for the checker translation units that build
   result types throughout (checker_core.c, checker_lambda.c,
   checker_core_method.c). */
static inline FreyaType *make_kind(FreyaChecker *checker,
                                   FreyaTypeKind kind,
                                   FreyaSpan span) {
    return freya_checker_make_type(checker, kind, span);
}
/* Type construction helpers (checker_core.c). */
FreyaType *freya_checker_array_of(FreyaChecker *checker,
                                  FreyaType *elem, FreyaSpan span);
FreyaType *freya_checker_iterator_of(FreyaChecker *checker,
                                     FreyaType *elem,
                                     FreyaSpan span);
FreyaType *freya_checker_generic_of(FreyaChecker *checker,
                                    FreyaTypeKind kind,
                                    const char *name, FreyaType *a,
                                    FreyaType *b, FreyaSpan span);
FreyaType *freya_checker_option_of(FreyaChecker *checker,
                                   FreyaType *elem, FreyaSpan span);
FreyaType *freya_checker_pair_of(FreyaChecker *checker, FreyaType *a,
                                 FreyaType *b, FreyaSpan span);
FreyaType *freya_checker_error_type(FreyaChecker *checker, FreyaSpan span);
const char *freya_checker_suggest_name(FreyaChecker *checker,
                                       const char *name);
/* Closest candidate within edit distance 2, or NULL: the
   did-you-mean engine behind unknown variable, function,
   type, field, variant, and std function diagnostics. */
const char *freya_checker_suggest_candidate(
    const char *name, const char *const *candidates, size_t count);
/* Closest declared type name (struct, enum, trait, alias, or
   builtin), or NULL. */
const char *freya_checker_suggest_type(FreyaChecker *checker,
                                       const char *name);
void freya_checker_diag(FreyaChecker *checker, FreyaSpan span,
                        FreyaDiagCode code, const char *format, ...);
/* freya_checker_diag with a caret label and help line. */
void freya_checker_diag_ex(FreyaChecker *checker, FreyaSpan span,
                           FreyaDiagCode code, const char *label,
                           const char *help, const char *format, ...);
/* freya_checker_diag with structured expected/found types. */
void freya_checker_diag_expected(FreyaChecker *checker, FreyaSpan span,
                                 FreyaDiagCode code,
                                 const char *expected,
                                 const char *found,
                                 const char *help,
                                 const char *format, ...);
/* Immutable-binding diagnostic: the caller's message plus the
   'mutable variable' migration help for name. */
void freya_checker_diag_immutable(FreyaChecker *checker,
                                  FreyaSpan span, const char *name,
                                  const char *format, ...);
/* Missing type annotation: what names the binding ("variable
   'x'"), found is the inferred type or NULL, and the example is
   prefix + ": " + type + suffix, as in "variable x" / " = value". */
void freya_checker_diag_missing_annotation(
    FreyaChecker *checker, FreyaSpan span, const char *what,
    const FreyaType *found, const char *example_prefix,
    const char *example_suffix);
const FreyaFunction *freya_checker_find_function(const FreyaChecker *checker,
                                                 const char *name);
const FreyaStructDecl *freya_checker_find_struct(const FreyaChecker *checker,
                                                 const char *name);
const FreyaEnumDecl *freya_checker_find_enum(const FreyaChecker *checker,
                                             const char *name);
int freya_checker_is_builtin_name(const char *name);
int freya_checker_is_type_param(const FreyaChecker *checker, const char *name);
FreyaType *freya_checker_substitute_type(FreyaChecker *checker,
                                         const FreyaType *type,
                                         const FreyaVec *params,
                                         const FreyaVec *args);
void freya_checker_validate_type(FreyaChecker *checker, FreyaType *type,
                                 int allow_void, const char *context);
void freya_checker_expect_type(FreyaChecker *checker, FreyaSpan span,
                               const FreyaType *expected,
                               const FreyaType *actual,
                               const char *context);
/* The one context where Callback<F> fills a Function parameter:
   a fixed argument of an extern call. */
void freya_checker_expect_extern_arg(FreyaChecker *checker,
                                     FreyaSpan span,
                                     const FreyaType *expected,
                                     const FreyaType *actual);
const FreyaCheckerSymbol *freya_checker_find_symbol(const FreyaChecker *checker,
                                        const char *name);
const FreyaCheckerSymbol *freya_checker_lookup_symbol(FreyaChecker *checker,
                                        const char *name,
                                        FreyaSpan span);
FreyaType *freya_checker_clone_type(FreyaChecker *checker, const FreyaType *type);
FreyaType *freya_checker_function_type(FreyaChecker *checker,
                                      const FreyaFunction *function,
                                      const FreyaVec *type_args);
FreyaType *freya_checker_check_lambda(FreyaChecker *checker,
                                      FreyaExpr *expr,
                                      FreyaType *expected);
int freya_checker_extern_type_ok(const FreyaType *type, int is_return);
/* Function signature and body checking (checker_function.c),
   driven per declaration by checker_program.c. */
void freya_checker_validate_function_signature(
    FreyaChecker *checker, FreyaFunction *function);
void freya_checker_check_function_body(FreyaChecker *checker,
                                       FreyaFunction *function);
/* Explicit task ownership pass (checker_ownership.c). */
void freya_checker_check_ownership(FreyaChecker *checker,
                                   const FreyaFunction *function);
void freya_checker_check_ownership_lambda(
    FreyaChecker *checker, const FreyaExpr *expr);
void freya_checker_validate_type_params(FreyaChecker *checker,
                                        const FreyaVec *params,
                                        const char *owner);
void freya_checker_check_unused_type_params(
    FreyaChecker *checker, const FreyaVec *params, const char *owner,
    const FreyaVec *types);

/* Declaration validation helpers (checker_decl_validation.c):
   by-value struct containment cycles and duplicate
   declaration detection for the whole-program phase. */
#define FREYA_CHECKER_SEEN_INDEX_THRESHOLD 32

typedef struct {
    FreyaChecker *checker;
    unsigned char *state;
    unsigned char *cyclic;
} FreyaCheckerStructCycle;

int freya_checker_struct_cycle(FreyaCheckerStructCycle *cycle,
                               const FreyaStructDecl *decl);
size_t freya_checker_seen_record(FreyaNameIndex *seen,
                                 const char *name);
const char *freya_checker_seen_key(FreyaArena *arena, const char *a,
                                   const char *b, const char *c);
size_t freya_checker_member_duplicates(FreyaNameIndex *seen,
                                       int use_index,
                                       const FreyaVec *members,
                                       size_t at, const char *name);

typedef struct {
    FreyaNameIndex index;
    size_t *previous; /* per declaration: previous position
                         plus one, or zero */
} FreyaCheckerDupChain;

enum {
    FREYA_CHECKER_DUP_TEST = 0,
    FREYA_CHECKER_DUP_SETUP_TEARDOWN = 1,
    FREYA_CHECKER_DUP_NAME = 2,
    FREYA_CHECKER_DUP_HOST = 3,
    FREYA_CHECKER_DUP_TEARDOWN_WALK = 4 /* emits as
                                           FREYA_CHECKER_DUP_SETUP_TEARDOWN */
};

typedef struct {
    size_t at; /* previous declaration position */
    int category;
} FreyaCheckerDupEvent;

int freya_checker_dup_event_order(const void *left,
                                  const void *right);
void freya_checker_dup_chain_init(FreyaCheckerDupChain *chain,
                                  FreyaArena *arena, size_t count);
void freya_checker_dup_chain_free(FreyaCheckerDupChain *chain);
void freya_checker_dup_chain_record(FreyaCheckerDupChain *chain,
                                    const char *key, size_t at);
void freya_checker_dup_collect(FreyaArena *arena, FreyaVec *events,
                               FreyaCheckerDupChain *chain,
                               const char *key, int category,
                               const FreyaProgram *program,
                               const FreyaFunction *function);
/* Name of the first non-transferable kind inside a type
   ("Future", "Task", "Iterator", "Callback"), or NULL when
   the type may cross a thread boundary. JoinHandle and
   Channel cross by reference and are transferable. */
const char *freya_checker_nontransferable_kind(
    const FreyaChecker *checker, const FreyaType *type);
FreyaType *freya_checker_check_function_ref(FreyaChecker *checker,
                                            FreyaExpr *expr,
                                            FreyaType *expected);
/* Explicit overloading (checker_overload.c): set validation
   and mangling, candidate collection, call resolution, and
   function-as-value selection. */
typedef struct {
    FreyaFunction *function;
    const FreyaImplementDecl *implement; /* NULL for a free function */
    /* Combined implement-first type arguments, filled by
       resolution on the chosen candidate. */
    FreyaVec type_args;
    /* Implement arguments unified from the call receiver
       pattern, filled by candidate collection for a method
       set; empty for a free function or a static set. */
    FreyaVec implement_args;
} FreyaOverloadCandidate;

const char *freya_checker_function_display_name(
    const FreyaFunction *function);
void freya_checker_validate_overloads(FreyaChecker *checker);
size_t freya_checker_overload_candidates(FreyaChecker *checker,
                                         const char *name,
                                         FreyaVec *out);
size_t freya_checker_method_overload_candidates(
    FreyaChecker *checker, const FreyaType *receiver,
    const char *name, int is_static, FreyaVec *out);
/* receiver is NULL for a free call; for a static call the
   expression type arguments are the class type arguments. */
const FreyaOverloadCandidate *freya_checker_resolve_overload(
    FreyaChecker *checker, FreyaExpr *expr,
    FreyaVec *candidates, const char *display_name,
    const FreyaType *receiver, int is_static);
const FreyaOverloadCandidate *freya_checker_select_overload_value(
    FreyaChecker *checker, FreyaExpr *expr,
    FreyaVec *candidates, const char *display_name,
    FreyaType *expected);
/* A candidate signature type with its combined type
   arguments substituted. */
FreyaType *freya_checker_overload_substituted(
    FreyaChecker *checker,
    const FreyaOverloadCandidate *candidate,
    const FreyaType *type);
/* Appends the bound expression text to buffer. */
void freya_checker_bound_expr_name(const FreyaBoundExpr *expr,
                                   char *buffer, size_t size);
int freya_checker_check_core_method(FreyaChecker *checker, FreyaExpr *expr,
                                    FreyaType *receiver, FreyaType **result_out);
int freya_checker_iterable_elem(FreyaChecker *checker, FreyaExpr *expr,
                                FreyaType *receiver, FreyaType **elem_out);
const FreyaConstantDecl *freya_checker_find_constant(const FreyaChecker *checker,
                                               const char *name);
void freya_checker_declare_symbol(FreyaChecker *checker, const char *name,
                                  FreyaType *type, int mutable,
                                  FreyaSpan span);
void freya_checker_declare_symbol_flag(FreyaChecker *checker, const char *name,
                                       FreyaType *type, int mutable,
                                       FreyaSpan span, int *captured_flag);
void freya_checker_declare_symbol_used(FreyaChecker *checker, const char *name,
                                       FreyaType *type, int mutable,
                                       FreyaSpan span, int *captured_flag,
                                       int *result_used_flag);
void freya_checker_declare_symbol_reference(
    FreyaChecker *checker, const char *name, FreyaType *type,
    int mutable, int is_reference, FreyaSpan span,
    int *captured_flag, int *result_used_flag);
/* A user-written binding: is_shadow records the 'shadow'
   keyword, checked against the visible outer bindings. */
void freya_checker_declare_symbol_shadow(
    FreyaChecker *checker, const char *name, FreyaType *type,
    int mutable, int is_reference, int is_shadow, FreyaSpan span,
    int *captured_flag, int *result_used_flag);
/* Reference binding checking (checker_reference.c). */
int freya_checker_reference_kind_allowed(FreyaChecker *checker,
                                         const FreyaType *type,
                                         FreyaSpan span,
                                         const char *what);
int freya_checker_expr_is_reference_place(FreyaChecker *checker,
                                          const FreyaExpr *expr);
void freya_checker_mark_reference_place(FreyaChecker *checker,
                                        FreyaExpr *expr,
                                        const FreyaType *expected,
                                        int allow_wrap,
                                        const char *what);
FreyaType *freya_checker_check_reference_expr(FreyaChecker *checker,
                                              FreyaExpr *expr,
                                              FreyaType *expected,
                                              int allow_wrap,
                                              const char *what);
FreyaType *freya_checker_check_function_value_args(
    FreyaChecker *checker, FreyaExpr *expr, FreyaType *callee);
int freya_checker_pattern_has_reference(const FreyaPattern *pattern);
void freya_checker_check_receiver_mode(FreyaChecker *checker,
                                       FreyaExpr *expr,
                                       const FreyaParam *self_param,
                                       const char *method_name,
                                       int allow_reference_self);
int freya_checker_check_mutable_receiver(
    FreyaChecker *checker, FreyaExpr *expr,
    const char *method_name, const char *requirement);
int freya_checker_check_mutable_place(
    FreyaChecker *checker, FreyaExpr *receiver,
    FreyaSpan span, const char *method_name,
    const char *requirement, int diagnose_temporary);
FreyaType *freya_checker_analyze_assignment(FreyaChecker *checker,
                                            FreyaStmt *stmt);
int freya_checker_type_is_result(const FreyaType *type);
int freya_checker_type_is_task_group(const FreyaChecker *checker,
                                     const FreyaType *type);
size_t freya_checker_scope_enter(FreyaChecker *checker);
void freya_checker_scope_leave(FreyaChecker *checker, size_t mark);
FreyaType *freya_checker_check_expr(FreyaChecker *checker, FreyaExpr *expr,
                                    FreyaType *expected);
FreyaType *freya_checker_check_call(FreyaChecker *checker, FreyaExpr *expr,
                                    FreyaType *expected);
FreyaType *freya_checker_check_method_call(FreyaChecker *checker,
                                           FreyaExpr *expr);
int freya_checker_check_block(FreyaChecker *checker, FreyaVec *body);
FreyaType *freya_checker_binary_result_type(FreyaChecker *checker, FreyaOp op,
                                            FreyaType *left,
                                            FreyaType *right,
                                            FreyaSpan span);
/* Binary operator expression, with operator-trait dispatch
   (checker_binary.c). */
FreyaType *freya_checker_check_binary(FreyaChecker *checker,
                                      FreyaExpr *expr);
/* Construction (checker_construct.c): enum variant and
   new Type(args) construction. */
FreyaType *freya_checker_check_enum_variant(FreyaChecker *checker,
                                            FreyaExpr *expr,
                                            FreyaType *expected);
/* Explicit constructor initialization
   (checker_constructor.c): field initializer checking and
   definite assignment analysis for constructor bodies. */
void freya_checker_check_field_initializers(FreyaChecker *checker);
void freya_checker_constructor_begin(FreyaChecker *checker,
                                     const FreyaFunction *function);
void freya_checker_constructor_end(FreyaChecker *checker,
                                   const FreyaFunction *function,
                                   int definitely_returns);
int freya_checker_is_constructor_self(
    const FreyaChecker *checker, const FreyaCheckerSymbol *symbol);
long freya_checker_constructor_field_index(
    const FreyaChecker *checker, const char *name);
void freya_checker_constructor_read_self(FreyaChecker *checker,
                                         FreyaSpan span,
                                         const FreyaCheckerSymbol *symbol);
void freya_checker_constructor_read_field(FreyaChecker *checker,
                                          FreyaSpan span,
                                          const char *name);
void freya_checker_constructor_assign(FreyaChecker *checker,
                                      const FreyaStmt *stmt,
                                      const char *field_name);
unsigned char *freya_checker_constructor_snapshot(
    FreyaChecker *checker);
void freya_checker_constructor_restore(FreyaChecker *checker,
                                       const unsigned char *snapshot);
void freya_checker_constructor_merge(
    FreyaChecker *checker, const unsigned char *entry,
    unsigned char **exits, const int *returns, size_t count,
    int entry_fallthrough);
void freya_checker_constructor_loop_exit(
    FreyaChecker *checker, const unsigned char *entry);
FreyaType *freya_checker_check_match_arms(FreyaChecker *checker,
                                          FreyaExpr *scrutinee_expr,
                                          FreyaType *scrutinee,
                                          FreyaVec *arms,
                                          FreyaType *expected,
                                          int is_expr, FreyaSpan span,
                                          int *all_return_out);

void freya_checker_reject_named_args(FreyaChecker *checker,
                                     FreyaExpr *expr, const char *what);
FreyaType *freya_checker_check_std_call(FreyaChecker *checker,
                                        FreyaExpr *expr,
                                        FreyaType *expected);
int freya_checker_is_plain_builtin(const char *name);
void freya_checker_diag_removed_std(FreyaChecker *checker,
                                    FreyaSpan span,
                                    const char *name);
void freya_checker_normalize_args(FreyaChecker *checker, FreyaExpr *expr,
                                  const FreyaVec *params, size_t offset,
                                  const FreyaVec *type_params,
                                  const FreyaVec *type_args,
                                  const char *callee_kind,
                                  const char *callee_name,
                                  int allow_callback);

typedef struct {
    const FreyaImplementDecl *implement;
    const FreyaFunction *method;
    /* Implement arguments unified from the receiver: the
       receiver type arguments for a structure or
       enumeration, the pattern bindings for a container. */
    FreyaVec implement_args;
} FreyaMethodMatch;

typedef struct {
    const FreyaTraitDecl *trait;
    const FreyaImplementDecl *implement; /* NULL abstract or primitive */
    const FreyaFunction *method;      /* trait signature */
    const FreyaFunction *implement_method; /* NULL default or abstract */
    FreyaVec trait_args; /* FreyaType*, substituted for the receiver */
    FreyaVec implement_args; /* FreyaType*, unified from the receiver */
} FreyaTraitMethodMatch;

const FreyaTraitDecl *freya_checker_find_trait(
    const FreyaChecker *checker, const char *name);
int freya_checker_is_builtin_trait_name(const char *name);
const FreyaTypeParam *freya_checker_find_type_param(
    const FreyaChecker *checker, const char *name);
FreyaVec *freya_checker_trait_context(FreyaChecker *checker,
                                      const FreyaTraitDecl *trait);
int freya_checker_is_any_type_bound(FreyaChecker *checker,
                                    const FreyaBound *bound);
void freya_checker_validate_bounds(FreyaChecker *checker,
                                   const FreyaVec *params);
void freya_checker_check_bounds(FreyaChecker *checker,
                                const FreyaVec *params,
                                const FreyaVec *args, FreyaSpan span,
                                const char *owner);
/* Whether every bound of params holds for the corresponding
   argument, without diagnosing. Callers that choose among
   candidates test first and diagnose the chosen failure
   with freya_checker_check_bounds. */
int freya_checker_bounds_satisfied(FreyaChecker *checker,
                                   const FreyaVec *params,
                                   const FreyaVec *args);
int freya_checker_type_is_hashable(FreyaChecker *checker,
                                   const FreyaType *type);
int freya_checker_type_satisfies(FreyaChecker *checker,
                                 const FreyaType *type,
                                 const FreyaBound *bound);
/* A Convert trait is typing::Convert or a local trait named
   Convert; both drive AS. A receiver may implement Convert
   once per target, so every lookup that knows the target
   passes it as the wanted trait arguments. */
int freya_checker_is_convert_trait_name(const char *trait_name);
const FreyaImplementDecl *freya_checker_find_trait_implement(
    FreyaChecker *checker, const FreyaType *receiver,
    const char *trait_name, FreyaVec *trait_args_out,
    FreyaVec *implement_args_out);
/* As above, selecting the implement whose substituted trait
   arguments equal wanted_args (NULL accepts any). Sets
   ambiguous_out when more than one implement matches with
   different substituted trait arguments, or when two match
   the wanted arguments exactly. The first match is returned
   either way so callers can still diagnose against it. */
const FreyaImplementDecl *freya_checker_find_trait_implement_for(
    FreyaChecker *checker, const FreyaType *receiver,
    const char *trait_name, const FreyaVec *wanted_args,
    FreyaVec *trait_args_out, FreyaVec *implement_args_out,
    int *ambiguous_out);
int freya_checker_is_trait_receiver_type(const FreyaType *type);
/* Unifies an implement receiver pattern with a receiver
   type, exact in the bare or SHARED form at every nesting
   level. On success args_out receives the implement
   parameter bindings in declaration order. */
int freya_checker_unify_receiver_pattern(
    FreyaChecker *checker, const FreyaImplementDecl *implement,
    const FreyaType *receiver, FreyaVec *args_out);
/* Whether two implement receiver patterns can match one
   receiver type in the same bare or SHARED form. */
int freya_checker_receiver_patterns_overlap(
    FreyaChecker *checker, const FreyaImplementDecl *left,
    const FreyaImplementDecl *right);
int freya_checker_find_trait_method_in(FreyaChecker *checker,
                                       const FreyaType *receiver,
                                       const char *trait_name,
                                       const char *method_name,
                                       FreyaTraitMethodMatch *out);
int freya_checker_find_trait_method_in_for(
    FreyaChecker *checker, const FreyaType *receiver,
    const char *trait_name, const char *method_name,
    const FreyaVec *wanted_args, FreyaTraitMethodMatch *out,
    int *ambiguous_out);
int freya_checker_find_trait_method(FreyaChecker *checker,
                                    const FreyaType *receiver,
                                    const char *method_name,
                                    FreyaTraitMethodMatch *out,
                                    int *ambiguous_out);
void freya_checker_annotate_trait_dispatch(
    FreyaChecker *checker, FreyaExpr *expr,
    const FreyaTraitMethodMatch *match, const FreyaType *receiver,
    const char *method_name);
FreyaType *freya_checker_substitute_trait_type(
    FreyaChecker *checker, const FreyaTraitMethodMatch *match,
    FreyaType *receiver, const FreyaType *type);
FreyaVec freya_checker_trait_signature_params(
    FreyaChecker *checker, const FreyaTraitMethodMatch *match,
    FreyaType *receiver);
int freya_checker_bound_equal(const FreyaBound *left,
                              const FreyaBound *right);
/* Appends the direct and transitive supertraits of trait, with
   trait parameters substituted by args (identity when args is
   NULL), deduplicated by trait name and arguments. Cycle-safe:
   a cyclic declaration terminates through the dedupe. */
void freya_checker_trait_supertrait_bounds(FreyaChecker *checker,
                                           const FreyaTraitDecl *trait,
                                           const FreyaVec *args,
                                           FreyaVec *out);
void freya_checker_validate_supertraits(FreyaChecker *checker,
                                        const FreyaTraitDecl *trait);
void freya_checker_check_implement_supertraits(FreyaChecker *checker,
                                          const FreyaImplementDecl *implement,
                                          const FreyaTraitDecl *trait);
int freya_checker_operator_trait(FreyaOp op, const char **trait_out,
                                 const char **method_out);
FreyaType *freya_checker_check_trait_method_call(
    FreyaChecker *checker, FreyaExpr *expr, FreyaType *receiver,
    const FreyaTraitMethodMatch *match);

/* One flattened dynamic vtable method: supertrait methods first in
   supertrait declaration order, then the trait's own methods.
   trait_args are the declaring trait's arguments for this dynamic
   type. */
typedef struct {
    const FreyaTraitDecl *trait;
    const FreyaFunction *method;
    FreyaVec trait_args; /* FreyaType* */
} FreyaDynamicMethod;

void freya_checker_dynamic_methods(FreyaChecker *checker,
                               const FreyaTraitDecl *trait,
                               const FreyaVec *args, FreyaVec *out);
void freya_checker_validate_dynamic_type(FreyaChecker *checker,
                                     FreyaType *type);
/* The explicit AS dynamic conversion: wraps expr in a dynamic
   conversion to the SHARED DYNAMIC target when the actual type
   converts to it; diagnoses a failed conversion with the
   reason. No expected-type context calls this: boxing and
   upcasting are written with AS, never implicit. Returns the
   resulting type. */
FreyaType *freya_checker_convert_dynamic_as(FreyaChecker *checker,
                                          FreyaExpr *expr,
                                          FreyaType *expected,
                                          FreyaType *actual);
int freya_checker_check_dynamic_method_call(FreyaChecker *checker,
                                        FreyaExpr *expr,
                                        FreyaType *receiver,
                                        FreyaType **result_out);
/* When type is dynamic Iterator<T> (or a dynamic trait extending it),
   returns the element type and the vtable slot of next. */
int freya_checker_dynamic_iterator_elem(FreyaChecker *checker,
                                    const FreyaType *type,
                                    FreyaType **elem_out,
                                    size_t *slot_out);

FreyaType *freya_checker_check_method_call_receiver(
    FreyaChecker *checker, FreyaExpr *expr, FreyaType *receiver);
int freya_checker_find_method(FreyaChecker *checker,
                              const FreyaType *receiver, const char *name,
                              FreyaMethodMatch *out);
void freya_checker_method_signature(FreyaChecker *checker,
                                    const FreyaMethodMatch *match,
                                    FreyaVec *params_out,
                                    const char **name_out);
/* Member visibility: public members are always accessible.
   A private class member is accessible only from the same
   class body; a private struct field or inherent method only
   from the module that declares it. */
int freya_checker_member_accessible(const FreyaChecker *checker,
                                    const char *decl_name, int is_pub);
int freya_checker_field_accessible(const FreyaChecker *checker,
                                   const FreyaStructDecl *decl,
                                   int is_pub);
int freya_checker_method_accessible(const FreyaChecker *checker,
                                    const FreyaImplementDecl *implement,
                                    const FreyaFunction *method,
                                    const char *receiver_name);
/* Annotations (checker_annotations.c): whole-program
   validation, deprecated use-site warnings (W2002), and
   discarded must_use() results (W2003). */
void freya_checker_validate_annotations(FreyaChecker *checker);
int freya_checker_annotation_has(const FreyaVec *annotations,
                                 const char *name);
void freya_checker_annotation_use_site(
    FreyaChecker *checker, FreyaSpan span,
    const FreyaVec *annotations, const char *kind,
    const char *display_name, const char *internal_name);
void freya_checker_annotation_discarded(FreyaChecker *checker,
                                        FreyaExpr *expr);
void freya_checker_diag_private_member(FreyaChecker *checker,
                                       FreyaSpan span,
                                       const char *kind,
                                       const char *decl_name,
                                       const char *member_name,
                                       int is_class);

#endif
