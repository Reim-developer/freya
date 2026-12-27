#include "freya/ir.h"

#include <string.h>

/* IR verifier: the invariants in freya/ir.h, checked on every
   lowering before the compiler consumes the tree. A violation is
   a compiler bug, reported as a diagnostic at the node span
   so it surfaces like any other compile error instead of
   reaching the compiler as undefined behavior. */

typedef struct {
    FreyaArena *arena;
    FreyaDiagList *diags;
    int valid;
} Verify;

static void verify_fail(Verify *verify, FreyaSpan span,
                        const char *message) {
    freya_diag_add(verify->arena, verify->diags, span, FREYA_DIAG_IR_INVALID,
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
    /* The error kind is a legitimate placeholder in a
       generic template the monomorphizer instantiates from;
       only a kind outside the enum is a lowering bug. */
    if (type->kind < FREYA_TYPE_VOID ||
        type->kind > FREYA_TYPE_ERROR) {
        verify_fail(verify, type->span,
                    "type kind is out of range");
    }
    if (type->kind == FREYA_TYPE_REFERENCE) {
        verify_fail(verify, type->span,
                    "reference is a binding property and "
                    "reached the IR as a type");
    }
    if (type->kind == FREYA_TYPE_MACRO) {
        verify_fail(verify, type->span,
                    "macro type reached the IR");
    }
    /* Composite kinds carry their operands in fixed slots; a
       missing operand is a lowering bug the compiler would
       dereference. Map and set arguments live in type_args. */
    if ((type->kind == FREYA_TYPE_ARRAY ||
         type->kind == FREYA_TYPE_ITERATOR ||
         type->kind == FREYA_TYPE_FUTURE ||
         type->kind == FREYA_TYPE_TASK ||
         type->kind == FREYA_TYPE_CHANNEL ||
         type->kind == FREYA_TYPE_JOIN_HANDLE ||
         type->kind == FREYA_TYPE_CELL) &&
        type->elem == NULL) {
        verify_fail(verify, type->span,
                    "composite type has no element type");
    }
    if ((type->kind == FREYA_TYPE_MAP &&
         type->type_args.count != 2) ||
        (type->kind == FREYA_TYPE_SET &&
         type->type_args.count != 1)) {
        verify_fail(verify, type->span,
                    "map or set type has the wrong argument count");
    }
    if ((type->kind == FREYA_TYPE_STRUCT ||
         type->kind == FREYA_TYPE_ENUM ||
         type->kind == FREYA_TYPE_DYNAMIC ||
         type->kind == FREYA_TYPE_PARAM) &&
        type->struct_name == NULL) {
        verify_fail(verify, type->span,
                    "named type has no name");
    }
    if (type->kind == FREYA_TYPE_FUNCTION &&
        type->return_type == NULL) {
        verify_fail(verify, type->span,
                    "function type has no return type");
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

static void verify_bounds(Verify *verify, const FreyaVec *bounds) {
    size_t i;
    for (i = 0; i < bounds->count; i++) {
        const FreyaIrBound *bound =
            (const FreyaIrBound *)freya_vec_get(bounds, i);
        if (bound->trait_name == NULL) {
            verify_fail(verify, bound->span,
                        "trait bound has no trait name");
        }
        if (bound->module_alias != NULL) {
            verify_fail(verify, bound->span,
                        "unresolved module qualifier on a bound");
        }
        verify_type_vec(verify, &bound->type_args);
    }
}

static void verify_type_params(Verify *verify,
                               const FreyaVec *params) {
    size_t i;
    for (i = 0; i < params->count; i++) {
        const FreyaIrTypeParam *param =
            (const FreyaIrTypeParam *)freya_vec_get(params, i);
        if (param->name == NULL) {
            verify_fail(verify, param->span,
                        "type parameter has no name");
        }
        verify_bounds(verify, &param->bounds);
    }
}

static void verify_captures(Verify *verify,
                            const FreyaVec *captures,
                            FreyaSpan span) {
    size_t i;
    for (i = 0; i < captures->count; i++) {
        const FreyaIrCapture *capture =
            (const FreyaIrCapture *)freya_vec_get(captures, i);
        if (capture->name == NULL || capture->type == NULL) {
            verify_fail(verify, span,
                        "capture has no name or type");
        }
        verify_type(verify, capture->type);
    }
}

static void verify_pattern(Verify *verify,
                           const FreyaIrPattern *pattern) {
    size_t i;
    if (pattern == NULL) {
        return;
    }
    if (pattern->kind < FREYA_PATTERN_WILDCARD ||
        pattern->kind > FREYA_PATTERN_AT) {
        verify_fail(verify, pattern->span,
                    "pattern kind is out of range or unresolved");
    }
    if (pattern->kind == FREYA_PATTERN_MACRO) {
        verify_fail(verify, pattern->span,
                    "macro pattern reached the IR");
    }
    if (pattern->kind == FREYA_PATTERN_NAME) {
        verify_fail(verify, pattern->span,
                    "unresolved name pattern reached the IR");
    }
    if (pattern->type == NULL) {
        verify_fail(verify, pattern->span,
                    "pattern has no matched type");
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
        if (field->name == NULL || field->pattern == NULL) {
            verify_fail(verify, field->span,
                        "structure pattern field is incomplete");
        }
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
    if (expr->kind < FREYA_EXPR_INTEGER ||
        expr->kind > FREYA_EXPR_CONVERT) {
        verify_fail(verify, expr->span,
                    "expression kind is out of range");
    }
    if (expr->kind == FREYA_EXPR_MACRO_CALL) {
        verify_fail(verify, expr->span,
                    "macro call reached the IR");
    }
    if ((expr->kind == FREYA_EXPR_BINARY ||
         expr->kind == FREYA_EXPR_UNARY) &&
        (expr->op < FREYA_OP_NEG || expr->op > FREYA_OP_NOT_IDENTICAL)) {
        verify_fail(verify, expr->span,
                    "operator is out of range");
    }
    if (expr->core_method < -1 ||
        expr->core_method > FREYA_CORE_CALLBACK_PTR) {
        verify_fail(verify, expr->span,
                    "core method id is out of range");
    }
    if (expr->core_method >= 0 &&
        expr->kind != FREYA_EXPR_METHOD_CALL) {
        verify_fail(verify, expr->span,
                    "core method id on a non-method-call");
    }
    if (expr->std_id < FREYA_STD_NONE ||
        expr->std_id > FREYA_STD_ASYNC_PROCESS_READ_PIPE) {
        verify_fail(verify, expr->span,
                    "std primitive id is out of range");
    }
    /* Parallel vectors must stay parallel: interpolation parts
       bracket the interpolated expressions, argument names are
       absent or one per argument, and a packed variadic call
       packs only trailing arguments it actually has. */
    if (expr->kind == FREYA_EXPR_INTERPOLATE &&
        expr->interp_parts.count != expr->args.count + 1) {
        verify_fail(verify, expr->span,
                    "interpolation parts do not bracket arguments");
    }
    if (expr->kind != FREYA_EXPR_INTERPOLATE &&
        expr->interp_parts.count != 0) {
        verify_fail(verify, expr->span,
                    "interpolation parts on a non-interpolation");
    }
    if (expr->arg_names.count != 0 &&
        expr->arg_names.count != expr->args.count) {
        verify_fail(verify, expr->span,
                    "argument names are not parallel to arguments");
    }
    if (expr->pack_variadic &&
        expr->variadic_count > expr->args.count) {
        verify_fail(verify, expr->span,
                    "variadic pack exceeds the argument count");
    }
    if (expr->kind == FREYA_EXPR_DYNAMIC_COERCE) {
        if (expr->dynamic_mode < FREYA_DYNAMIC_CONCRETE ||
            expr->dynamic_mode > FREYA_DYNAMIC_ITERATOR) {
            verify_fail(verify, expr->span,
                        "dynamic coercion mode is out of range");
        }
        if (expr->dynamic_vtable.count == 0) {
            verify_fail(verify, expr->span,
                        "dynamic coercion has an empty vtable");
        }
        for (i = 0; i < expr->dynamic_vtable.count; i++) {
            const FreyaIrDynamicVtableEntry *entry =
                (const FreyaIrDynamicVtableEntry *)freya_vec_get(
                    &expr->dynamic_vtable, i);
            verify_type_vec(verify, &entry->type_args);
        }
    } else if (expr->dynamic_vtable.count != 0) {
        verify_fail(verify, expr->span,
                    "dynamic vtable on a non-coercion expression");
    }
    if (expr->kind == FREYA_EXPR_LAMBDA && expr->lambda == NULL) {
        verify_fail(verify, expr->span,
                    "lambda expression has no function");
    }
    verify_captures(verify, &expr->captures, expr->span);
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
    if (expr->is_new_expr &&
        expr->kind != FREYA_EXPR_CONSTRUCTION) {
        verify_fail(verify, expr->span,
                    "constructor expression reached the IR "
                    "without desugaring");
    }
    if (expr->kind == FREYA_EXPR_ENUM_VARIANT &&
        expr->variant_index == (size_t)-1) {
        verify_fail(verify, expr->span,
                    "enumeration variant has no variant index");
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
    verify_type(verify, expr->otherwise_return);
    verify_type(verify, expr->reflect_type);
}

static void verify_stmt(Verify *verify, const FreyaIrStmt *stmt) {
    size_t i;
    if (stmt == NULL) {
        return;
    }
    if (stmt->kind < FREYA_STMT_VARIABLE ||
        stmt->kind > FREYA_STMT_DO_NOTHING) {
        verify_fail(verify, stmt->span,
                    "statement kind is out of range");
    }
    if (stmt->kind == FREYA_STMT_MACRO_CALL) {
        verify_fail(verify, stmt->span,
                    "macro call reached the IR");
    }
    if ((stmt->kind == FREYA_STMT_VARIABLE ||
         stmt->kind == FREYA_STMT_FOR ||
         stmt->kind == FREYA_STMT_USING) &&
        stmt->bindings.count == 0 && stmt->declared == NULL) {
        verify_fail(verify, stmt->span,
                    "binding has no declared type");
    }
    if (stmt->is_compound &&
        (stmt->op < FREYA_OP_NEG || stmt->op > FREYA_OP_POS)) {
        verify_fail(verify, stmt->span,
                    "compound assignment operator is out of range");
    }
    if (stmt->kind == FREYA_STMT_FOR &&
        (stmt->iterable_kind < FREYA_ITERABLE_NONE ||
         stmt->iterable_kind > FREYA_ITERABLE_DYNAMIC)) {
        verify_fail(verify, stmt->span,
                    "iterable kind is out of range");
    }
    for (i = 0; i < stmt->bindings.count; i++) {
        const FreyaIrBinding *binding =
            (const FreyaIrBinding *)freya_vec_get(
                &stmt->bindings, i);
        if (binding->name != NULL && binding->type == NULL) {
            verify_fail(verify, binding->span,
                        "destructuring binding has no type");
        }
        verify_type(verify, binding->type);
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
    for (i = 0; i < stmt->select_arms.count; i++) {
        const FreyaIrSelectArm *arm =
            (const FreyaIrSelectArm *)freya_vec_get(
                &stmt->select_arms, i);
        size_t j;
        if (arm->kind < FREYA_SELECT_RECV ||
            arm->kind > FREYA_SELECT_DEFAULT) {
            verify_fail(verify, arm->span,
                        "select case kind is out of range");
        }
        if (arm->binding != NULL && arm->binding_type == NULL) {
            verify_fail(verify, arm->binding_span,
                        "select binding has no type");
        }
        verify_type(verify, arm->binding_type);
        verify_expr(verify, arm->channel);
        verify_expr(verify, arm->value);
        for (j = 0; j < arm->body.count; j++) {
            verify_stmt(
                verify,
                *(FreyaIrStmt *const *)freya_vec_get(&arm->body,
                                                     j));
        }
    }
    verify_type_vec(verify, &stmt->type_args);
}

static void verify_function(Verify *verify,
                            const FreyaIrFunction *function) {
    size_t i;
    if (function->name == NULL) {
        verify_fail(verify, function->span,
                    "function has no name");
    }
    if (function->return_type == NULL) {
        verify_fail(verify, function->span,
                    "function has no return type");
    }
    if (!function->has_body && function->body.count > 0) {
        verify_fail(verify, function->span,
                    "bodyless function carries statements");
    }
    if (function->is_native && function->is_foreign) {
        verify_fail(verify, function->span,
                    "function is both native and foreign");
    }
    if ((function->is_native || function->is_foreign) &&
        function->has_body) {
        verify_fail(verify, function->span,
                    "native or foreign function carries a body");
    }
    if (function->is_foreign &&
        (function->foreign_library == NULL ||
         function->foreign_symbol == NULL)) {
        verify_fail(verify, function->span,
                    "foreign function has no library or symbol");
    }
    if (function->return_is_reference &&
        (function->is_native || function->is_foreign ||
         function->is_async || function->is_generator ||
         function->is_constructor || function->is_lambda)) {
        verify_fail(verify, function->span,
                    "reference return on a function kind that "
                    "cannot return a place");
    }
    if (function->is_async && function->is_generator) {
        verify_fail(verify, function->span,
                    "function is both asynchronous and a generator");
    }
    verify_type_params(verify, &function->type_params);
    verify_captures(verify, &function->captures, function->span);
    verify_type(verify, function->return_type);
    for (i = 0; i < function->params.count; i++) {
        const FreyaIrParam *param =
            (const FreyaIrParam *)freya_vec_get(&function->params, i);
        if (param->name == NULL || param->type == NULL) {
            verify_fail(verify, param->span,
                        "parameter has no name or type");
        }
        if (param->is_reference &&
            (param->is_variadic ||
             param->default_value != NULL || function->is_native ||
             function->is_foreign || function->is_lambda)) {
            verify_fail(verify, param->span,
                        "reference parameter on a function kind "
                        "that cannot take a place");
        }
        if (param->is_variadic &&
            i + 1 != function->params.count) {
            verify_fail(verify, param->span,
                        "variadic parameter is not last");
        }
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
    for (i = 0; i < program->structs.count; i++) {
        const FreyaIrStructDecl *decl =
            (const FreyaIrStructDecl *)freya_vec_get(
                &program->structs, i);
        size_t j;
        if (decl->name == NULL) {
            verify_fail(&verify, decl->span,
                        "structure declaration has no name");
        }
        verify_type_params(&verify, &decl->type_params);
        for (j = 0; j < decl->fields.count; j++) {
            const FreyaIrStructField *field =
                (const FreyaIrStructField *)freya_vec_get(
                    &decl->fields, j);
            if (field->name == NULL || field->type == NULL) {
                verify_fail(&verify, field->span,
                            "structure field has no name or type");
            }
            verify_type(&verify, field->type);
        }
    }
    for (i = 0; i < program->enums.count; i++) {
        const FreyaIrEnumDecl *decl =
            (const FreyaIrEnumDecl *)freya_vec_get(
                &program->enums, i);
        size_t j;
        if (decl->name == NULL) {
            verify_fail(&verify, decl->span,
                        "enumeration declaration has no name");
        }
        verify_type_params(&verify, &decl->type_params);
        for (j = 0; j < decl->variants.count; j++) {
            const FreyaIrEnumVariant *variant =
                (const FreyaIrEnumVariant *)freya_vec_get(
                    &decl->variants, j);
            if (variant->name == NULL) {
                verify_fail(&verify, variant->span,
                            "enumeration variant has no name");
            }
            verify_type(&verify, variant->payload);
        }
    }
    for (i = 0; i < program->aliases.count; i++) {
        const FreyaIrAliasDecl *decl =
            (const FreyaIrAliasDecl *)freya_vec_get(
                &program->aliases, i);
        if (decl->name == NULL || decl->type == NULL) {
            verify_fail(&verify, decl->span,
                        "alias declaration is incomplete");
        }
        verify_type(&verify, decl->type);
    }
    /* Host indices select the registered callback; two host
       functions sharing one index would dispatch to the same
       callback under two signatures. */
    for (i = 0; i < program->functions.count; i++) {
        const FreyaIrFunction *function =
            (const FreyaIrFunction *)freya_vec_get(
                &program->functions, i);
        size_t j;
        if (!function->is_native) continue;
        for (j = i + 1; j < program->functions.count; j++) {
            const FreyaIrFunction *other =
                (const FreyaIrFunction *)freya_vec_get(
                    &program->functions, j);
            if (other->is_native &&
                other->native_index == function->native_index) {
                verify_fail(&verify, other->span,
                            "duplicate native function index");
            }
        }
    }
    for (i = 0; i < program->implement_blocks.count; i++) {
        const FreyaIrImplementDecl *implement =
            (const FreyaIrImplementDecl *)freya_vec_get(&program->implement_blocks, i);
        size_t j;
        verify_type(&verify, implement->receiver);
        verify_type_params(&verify, &implement->type_params);
        verify_type_vec(&verify, &implement->trait_args);
        if (implement->trait_module_alias != NULL) {
            verify_fail(&verify, implement->span,
                        "unresolved module qualifier on an implement");
        }
        for (j = 0; j < implement->methods.count; j++) {
            verify_function(
                &verify,
                (const FreyaIrFunction *)freya_vec_get(&implement->methods,
                                                       j));
        }
    }
    for (i = 0; i < program->traits.count; i++) {
        const FreyaIrTraitDecl *trait =
            (const FreyaIrTraitDecl *)freya_vec_get(&program->traits,
                                                    i);
        size_t j;
        verify_type_params(&verify, &trait->type_params);
        verify_bounds(&verify, &trait->supertraits);
        for (j = 0; j < trait->methods.count; j++) {
            verify_function(
                &verify,
                (const FreyaIrFunction *)freya_vec_get(
                    &trait->methods, j));
        }
    }
    for (i = 0; i < program->constants.count; i++) {
        const FreyaIrConstantDecl *constant =
            (const FreyaIrConstantDecl *)freya_vec_get(
                &program->constants, i);
        if (constant->name == NULL || constant->type == NULL ||
            constant->value == NULL) {
            verify_fail(&verify, constant->span,
                        "constant declaration is incomplete");
        }
        verify_type(&verify, constant->type);
        verify_expr(&verify, constant->value);
    }
    return verify.valid;
}
