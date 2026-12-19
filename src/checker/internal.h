#ifndef FREYA_CHECKER_INTERNAL_H
#define FREYA_CHECKER_INTERNAL_H

#include "checker/checker.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    const char *name;
    FreyaType *type;
    int mutable;
    int depth;
    size_t lambda_depth;
    int *captured_flag;
} FreyaCheckerSymbol;

typedef struct {
    FreyaArena *arena;
    FreyaProgram *program;
    FreyaDiagList *diags;
    FreyaVec symbols; /* FreyaCheckerSymbol */
    int scope_depth;
    int loop_depth;
    FreyaType *return_type;
    const char *function_name;
    const FreyaVec *type_params;
    const FreyaVec *extra_type_params;
    FreyaVec lambdas; /* FreyaExpr* currently being checked */
    FreyaVec alias_stack; /* const char* */
} FreyaChecker;

FreyaType *freya_checker_make_type(FreyaChecker *checker, FreyaTypeKind kind,
                                   FreyaSpan span);
FreyaType *freya_checker_error_type(FreyaChecker *checker, FreyaSpan span);
void freya_checker_diag(FreyaChecker *checker, FreyaSpan span,
                        const char *format, ...);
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
const FreyaCheckerSymbol *freya_checker_find_symbol(const FreyaChecker *checker,
                                        const char *name);
const FreyaCheckerSymbol *freya_checker_lookup_symbol(FreyaChecker *checker,
                                        const char *name);
FreyaType *freya_checker_clone_type(FreyaChecker *checker, const FreyaType *type);
FreyaType *freya_checker_function_type(FreyaChecker *checker,
                                      const FreyaFunction *function,
                                      const FreyaVec *type_args);
FreyaType *freya_checker_check_lambda(FreyaChecker *checker, FreyaExpr *expr);
FreyaType *freya_checker_check_function_ref(FreyaChecker *checker, FreyaExpr *expr);
int freya_checker_check_core_method(FreyaChecker *checker, FreyaExpr *expr,
                                    FreyaType *receiver, FreyaType **result_out);
int freya_checker_iterable_elem(FreyaChecker *checker, FreyaExpr *expr,
                                FreyaType *receiver, FreyaType **elem_out);
const FreyaConstDecl *freya_checker_find_const(const FreyaChecker *checker,
                                               const char *name);
void freya_checker_declare_symbol(FreyaChecker *checker, const char *name,
                                  FreyaType *type, int mutable,
                                  FreyaSpan span);
void freya_checker_declare_symbol_flag(FreyaChecker *checker, const char *name,
                                       FreyaType *type, int mutable,
                                       FreyaSpan span, int *captured_flag);
size_t freya_checker_scope_enter(FreyaChecker *checker);
void freya_checker_scope_leave(FreyaChecker *checker, size_t mark);
FreyaType *freya_checker_check_expr(FreyaChecker *checker, FreyaExpr *expr,
                                    FreyaType *expected);
int freya_checker_check_block(FreyaChecker *checker, FreyaVec *body);
FreyaType *freya_checker_binary_result_type(FreyaChecker *checker, FreyaOp op,
                                            FreyaType *left,
                                            FreyaType *right,
                                            FreyaSpan span);
FreyaType *freya_checker_check_match_arms(FreyaChecker *checker,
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
void freya_checker_normalize_args(FreyaChecker *checker, FreyaExpr *expr,
                                  const FreyaVec *params, size_t offset,
                                  const FreyaVec *type_params,
                                  const FreyaVec *type_args,
                                  const char *callee_kind,
                                  const char *callee_name);

typedef struct {
    const FreyaImplDecl *impl;
    const FreyaFunction *method;
} FreyaMethodMatch;

int freya_checker_find_method(FreyaChecker *checker,
                              const FreyaType *receiver, const char *name,
                              FreyaMethodMatch *out);
void freya_checker_method_signature(FreyaChecker *checker,
                                    const FreyaMethodMatch *match,
                                    FreyaVec *params_out,
                                    const char **name_out);

#endif
