#include "freya/ir.h"

#include <string.h>

/* IR verifier: the invariants in freya/ir.h, checked on every
   lowering before a backend consumes the tree. A violation is
   a compiler bug, reported as a diagnostic at the node span
   so it surfaces like any other compile error instead of
   reaching a backend as undefined behavior. */

typedef struct {
    FreyaArena *arena;
    FreyaDiagList *diags;
    int valid;
} Verify;

static void verify_fail(Verify *verify, FreyaSpan span,
                        const char *message) {
    freya_diag_add(verify->arena, verify->diags, span,
                   "internal error: invalid IR: %s", message);
    verify->valid = 0;
}

static void verify_type(Verify *verify, const FreyaIrType *type);
static void verify_expr(Verify *verify, const FreyaIrExpr *expr);
static void verify_stmt(Verify *verify, const FreyaIrStmt *stmt);
static void verify_function(Verify *verify,
                            const FreyaIrFunction *function);

static void verify_type_vec(Verify *verify, const FreyaVec *types) {
    size_t i;
    for (i = 0; i < types->count; i++) {
        verify_type(verify,
                    *(FreyaIrType *const *)freya_vec_get(types, i));
    }
}

static void verify_type(Verify *verify, const FreyaIrType *type) {
    if (type == NULL) {
        return;
    }
    if (type->kind == FREYA_TYPE_MACRO) {
        verify_fail(verify, type->span,
                    "macro type reached the IR");
    }
    if (type->module_alias != NULL) {
        verify_fail(verify, type->span,
                    "unresolved module qualifier on a type");
    }
    verify_type(verify, type->elem);
    verify_type_vec(verify, &type->type_args);
    verify_type_vec(verify, &type->params);
    verify_type(verify, type->return_type);
}

static void verify_pattern(Verify *verify,
                           const FreyaIrPattern *pattern) {
    size_t i;
    if (pattern == NULL) {
        return;
    }
    if (pattern->kind == FREYA_PATTERN_MACRO) {
        verify_fail(verify, pattern->span,
                    "macro pattern reached the IR");
    }
    if (pattern->module_alias != NULL) {
        verify_fail(verify, pattern->span,
                    "unresolved module qualifier on a pattern");
    }
    if (pattern->kind == FREYA_PATTERN_VARIANT &&
        pattern->variant_index == (size_t)-1) {
        verify_fail(verify, pattern->span,
                    "variant pattern has no variant index");
    }
    verify_type(verify, pattern->type);
    verify_pattern(verify, pattern->sub);
    for (i = 0; i < pattern->fields.count; i++) {
        const FreyaIrPatternField *field =
            (const FreyaIrPatternField *)freya_vec_get(
                &pattern->fields, i);
        verify_pattern(verify, field->pattern);
    }
    for (i = 0; i < pattern->elems.count; i++) {
        verify_pattern(
            verify,
            *(FreyaIrPattern *const *)freya_vec_get(&pattern->elems,
                                                    i));
    }
}

static void verify_arm(Verify *verify, const FreyaIrMatchArm *arm) {
    size_t i;
    verify_pattern(verify, arm->pattern);
    verify_expr(verify, arm->guard);
    verify_expr(verify, arm->value);
    for (i = 0; i < arm->body.count; i++) {
        verify_stmt(verify,
                    *(FreyaIrStmt *const *)freya_vec_get(&arm->body,
                                                         i));
    }
}

static void verify_expr(Verify *verify, const FreyaIrExpr *expr) {
    size_t i;
    if (expr == NULL) {
        return;
    }
    if (expr->kind == FREYA_EXPR_MACRO_CALL) {
        verify_fail(verify, expr->span,
                    "macro call reached the IR");
    }
    /* Callee name nodes carry resolution (resolved_name or a
       primitive id on the call), not a value type; every other
       expression carries its checked type. */
    if (expr->type == NULL && expr->kind != FREYA_EXPR_NAME) {
        verify_fail(verify, expr->span,
                    "expression has no checked type");
    }
    if (expr->module_alias != NULL &&
        strcmp(expr->module_alias, "builtin") != 0) {
        verify_fail(verify, expr->span,
                    "unresolved module qualifier on an expression");
    }
    if (expr->kind == FREYA_EXPR_ENUM_VARIANT &&
        expr->variant_index == (size_t)-1) {
        verify_fail(verify, expr->span,
                    "enum variant has no variant index");
    }
    if (expr->std_id != FREYA_STD_NONE &&
        expr->kind != FREYA_EXPR_CALL) {
        verify_fail(verify, expr->span,
                    "std primitive id on a non-call expression");
    }
    verify_type(verify, expr->type);
    verify_type_vec(verify, &expr->type_args);
    verify_expr(verify, expr->left);
    verify_expr(verify, expr->right);
    for (i = 0; i < expr->args.count; i++) {
        verify_expr(verify,
                    *(FreyaIrExpr *const *)freya_vec_get(&expr->args,
                                                         i));
    }
    for (i = 0; i < expr->fields.count; i++) {
        const FreyaIrFieldInit *field =
            (const FreyaIrFieldInit *)freya_vec_get(&expr->fields, i);
        verify_expr(verify, field->value);
    }
    for (i = 0; i < expr->arms.count; i++) {
        verify_arm(verify,
                   (const FreyaIrMatchArm *)freya_vec_get(&expr->arms,
                                                          i));
    }
    if (expr->lambda != NULL) {
        verify_function(verify, expr->lambda);
    }
    verify_type(verify, expr->try_return);
    verify_type(verify, expr->reflect_type);
}

static void verify_stmt(Verify *verify, const FreyaIrStmt *stmt) {
    size_t i;
    if (stmt == NULL) {
        return;
    }
    if (stmt->kind == FREYA_STMT_MACRO_CALL) {
        verify_fail(verify, stmt->span,
                    "macro call reached the IR");
    }
    verify_type(verify, stmt->declared);
    verify_expr(verify, stmt->expr);
    verify_expr(verify, stmt->target);
    verify_expr(verify, stmt->range_end);
    for (i = 0; i < stmt->branches.count; i++) {
        const FreyaIrBranch *branch =
            (const FreyaIrBranch *)freya_vec_get(&stmt->branches, i);
        size_t j;
        verify_expr(verify, branch->condition);
        for (j = 0; j < branch->body.count; j++) {
            verify_stmt(
                verify,
                *(FreyaIrStmt *const *)freya_vec_get(&branch->body,
                                                     j));
        }
    }
    for (i = 0; i < stmt->body.count; i++) {
        verify_stmt(verify,
                    *(FreyaIrStmt *const *)freya_vec_get(&stmt->body,
                                                         i));
    }
    for (i = 0; i < stmt->arms.count; i++) {
        verify_arm(verify,
                   (const FreyaIrMatchArm *)freya_vec_get(&stmt->arms,
                                                          i));
    }
    verify_type_vec(verify, &stmt->type_args);
}

static void verify_function(Verify *verify,
                            const FreyaIrFunction *function) {
    size_t i;
    if (!function->has_body && !function->is_extern &&
        !function->is_host && function->body.count > 0) {
        verify_fail(verify, function->span,
                    "bodyless function carries statements");
    }
    verify_type(verify, function->return_type);
    for (i = 0; i < function->params.count; i++) {
        const FreyaIrParam *param =
            (const FreyaIrParam *)freya_vec_get(&function->params, i);
        verify_type(verify, param->type);
        /* Default values carry no checked type in the
           declaration; the checker types the copy it inserts
           at each call site, and that copy is verified there. */
    }
    for (i = 0; i < function->body.count; i++) {
        verify_stmt(
            verify,
            *(FreyaIrStmt *const *)freya_vec_get(&function->body, i));
    }
}

int freya_ir_verify(FreyaArena *arena, const FreyaIrProgram *program,
                    FreyaDiagList *diags) {
    Verify verify;
    size_t i;
    verify.arena = arena;
    verify.diags = diags;
    verify.valid = 1;
    for (i = 0; i < program->functions.count; i++) {
        verify_function(
            &verify,
            (const FreyaIrFunction *)freya_vec_get(
                &program->functions, i));
    }
    for (i = 0; i < program->impls.count; i++) {
        const FreyaIrImplDecl *impl =
            (const FreyaIrImplDecl *)freya_vec_get(&program->impls, i);
        size_t j;
        verify_type(&verify, impl->receiver);
        for (j = 0; j < impl->methods.count; j++) {
            verify_function(
                &verify,
                (const FreyaIrFunction *)freya_vec_get(&impl->methods,
                                                       j));
        }
    }
    for (i = 0; i < program->traits.count; i++) {
        const FreyaIrTraitDecl *trait =
            (const FreyaIrTraitDecl *)freya_vec_get(&program->traits,
                                                    i);
        size_t j;
        for (j = 0; j < trait->methods.count; j++) {
            verify_function(
                &verify,
                (const FreyaIrFunction *)freya_vec_get(
                    &trait->methods, j));
        }
    }
    for (i = 0; i < program->constants.count; i++) {
        const FreyaIrConstDecl *constant =
            (const FreyaIrConstDecl *)freya_vec_get(
                &program->constants, i);
        verify_type(&verify, constant->type);
        verify_expr(&verify, constant->value);
    }
    return verify.valid;
}
