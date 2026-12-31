#include "compiler/monomorphize_internal.h"

#include <string.h>

/* Deep cloning of types, patterns, expressions, and
   statements with type parameters substituted by the
   instantiation arguments. The driver clones each queued
   generic declaration once per concrete argument set. */

/* Deep-clones a type, substituting type parameters. */
FreyaType *freya_mono_clone_type(Mono *mono, const FreyaType *type,
                             const FreyaVec *params, const FreyaVec *args) {
    FreyaType *result;
    size_t i;
    if (params != NULL &&
        (type->kind == FREYA_TYPE_PARAM ||
         (type->kind == FREYA_TYPE_STRUCT && type->module_alias == NULL &&
          type->type_args.count == 0))) {
        for (i = 0; i < params->count && i < args->count; i++) {
            const FreyaTypeParam *param =
                (const FreyaTypeParam *)freya_vec_get(params, i);
            if (type->struct_name != NULL &&
                strcmp(param->name, type->struct_name) == 0) {
                FreyaType *substituted = freya_mono_clone_type(
                    mono, *(FreyaType **)freya_vec_get(args, i), NULL,
                    NULL);
                substituted->binding_is_mutable =
                    type->binding_is_mutable;
                substituted->binding_is_reference =
                    type->binding_is_reference;
                return substituted;
            }
        }
    }
    result = (FreyaType *)freya_arena_alloc(mono->arena, sizeof *result);
    result->kind = type->kind;
    result->span = type->span;
    result->struct_name = type->struct_name;
    result->module_alias = type->module_alias;
    result->binding_is_mutable = type->binding_is_mutable;
    result->binding_is_reference = type->binding_is_reference;
    result->is_shared = type->is_shared;
    freya_vec_init(&result->type_args, sizeof(FreyaType *));
    freya_vec_init(&result->params, sizeof(FreyaType *));
    if (type->elem != NULL) {
        result->elem = freya_mono_clone_type(mono, type->elem, params, args);
    }
    for (i = 0; i < type->type_args.count; i++) {
        FreyaType *arg = freya_mono_clone_type(
            mono, *(FreyaType **)freya_vec_get(&type->type_args, i), params,
            args);
        FREYA_VEC_PUSH(mono->arena, &result->type_args, FreyaType *, arg);
    }
    for (i = 0; i < type->params.count; i++) {
        FreyaType *arg = freya_mono_clone_type(
            mono, *(FreyaType **)freya_vec_get(&type->params, i), params,
            args);
        FREYA_VEC_PUSH(mono->arena, &result->params, FreyaType *, arg);
    }
    if (type->return_type != NULL) {
        result->return_type =
            freya_mono_clone_type(mono, type->return_type, params, args);
    }
    return result;
}

FreyaExpr *freya_mono_clone_expr(Mono *mono, const FreyaExpr *expr,
                             const FreyaVec *params, const FreyaVec *args);
FreyaStmt *freya_mono_clone_stmt(Mono *mono, const FreyaStmt *stmt,
                             const FreyaVec *params, const FreyaVec *args);


/* Deep-clones a pattern, substituting the matched type. Variant and
   field indices were resolved by the checker and carry over. */
static FreyaPattern *clone_pattern(Mono *mono, const FreyaPattern *pattern,
                                   const FreyaVec *params,
                                   const FreyaVec *args) {
    FreyaPattern *result;
    size_t i;
    if (pattern == NULL) {
        return NULL;
    }
    result = (FreyaPattern *)freya_arena_alloc(mono->arena, sizeof *result);
    *result = *pattern;
    freya_vec_init(&result->fields, sizeof(FreyaPatternField));
    freya_vec_init(&result->elems, sizeof(FreyaPattern *));
    if (pattern->type != NULL) {
        result->type = freya_mono_clone_type(mono, pattern->type, params, args);
    }
    result->sub = clone_pattern(mono, pattern->sub, params, args);
    for (i = 0; i < pattern->fields.count; i++) {
        FreyaPatternField field =
            *(const FreyaPatternField *)freya_vec_get(&pattern->fields, i);
        field.pattern = clone_pattern(mono, field.pattern, params, args);
        FREYA_VEC_PUSH(mono->arena, &result->fields, FreyaPatternField,
                       field);
    }
    for (i = 0; i < pattern->elems.count; i++) {
        FreyaPattern *elem = clone_pattern(
            mono, *(FreyaPattern *const *)freya_vec_get(&pattern->elems, i),
            params, args);
        FREYA_VEC_PUSH(mono->arena, &result->elems, FreyaPattern *, elem);
    }
    return result;
}

FreyaExpr *freya_mono_clone_expr(Mono *mono, const FreyaExpr *expr,
                             const FreyaVec *params, const FreyaVec *args) {
    FreyaExpr *result;
    size_t i;
    if (expr == NULL) {
        return NULL;
    }
    result = (FreyaExpr *)freya_arena_alloc(mono->arena, sizeof *result);
    *result = *expr;
    freya_vec_init(&result->args, sizeof(FreyaExpr *));
    freya_vec_init(&result->fields, sizeof(FreyaFieldInit));
    freya_vec_init(&result->type_args, sizeof(FreyaType *));
    freya_vec_init(&result->arms, sizeof(FreyaMatchArm));
    freya_vec_init(&result->captures, sizeof(FreyaCapture));
    freya_vec_init(&result->arg_names, sizeof(const char *));
    freya_vec_init(&result->interp_parts, sizeof(FreyaInterpPart));
    freya_vec_init(&result->dynamic_vtable, sizeof(FreyaDynamicVtableEntry));
    for (i = 0; i < expr->dynamic_vtable.count; i++) {
        FreyaDynamicVtableEntry entry = *(FreyaDynamicVtableEntry *)freya_vec_get(
            &expr->dynamic_vtable, i);
        size_t j;
        freya_vec_init(&entry.type_args, sizeof(FreyaType *));
        for (j = 0; j < ((FreyaDynamicVtableEntry *)freya_vec_get(
                             &expr->dynamic_vtable, i))
                            ->type_args.count;
             j++) {
            FREYA_VEC_PUSH(
                mono->arena, &entry.type_args, FreyaType *,
                freya_mono_clone_type(mono,
                           *(FreyaType **)freya_vec_get(
                               &((FreyaDynamicVtableEntry *)freya_vec_get(
                                     &expr->dynamic_vtable, i))
                                    ->type_args,
                               j),
                           params, args));
        }
        FREYA_VEC_PUSH(mono->arena, &result->dynamic_vtable,
                       FreyaDynamicVtableEntry, entry);
    }
    for (i = 0; i < expr->arg_names.count; i++) {
        FREYA_VEC_PUSH(mono->arena, &result->arg_names, const char *,
                       *(const char **)freya_vec_get(&expr->arg_names, i));
    }
    for (i = 0; i < expr->interp_parts.count; i++) {
        FREYA_VEC_PUSH(mono->arena, &result->interp_parts, FreyaInterpPart,
                       *(FreyaInterpPart *)freya_vec_get(
                           &expr->interp_parts, i));
    }
    if (expr->otherwise_return != NULL) {
        result->otherwise_return =
            freya_mono_clone_type(mono, expr->otherwise_return, params, args);
    }
    if (expr->reflect_type != NULL) {
        result->reflect_type =
            freya_mono_clone_type(mono, expr->reflect_type, params, args);
    }
    if (expr->convert_type != NULL) {
        result->convert_type =
            freya_mono_clone_type(mono, expr->convert_type, params, args);
    }
    for (i = 0; i < expr->captures.count; i++) {
        FreyaCapture capture =
            *(FreyaCapture *)freya_vec_get(&expr->captures, i);
        capture.type = freya_mono_clone_type(mono, capture.type, params, args);
        FREYA_VEC_PUSH(mono->arena, &result->captures, FreyaCapture, capture);
    }
    if (expr->lambda != NULL) {
        FreyaFunction *function = (FreyaFunction *)freya_arena_alloc(
            mono->arena, sizeof *function);
        *function = *expr->lambda;
        freya_vec_init(&function->type_params, sizeof(FreyaTypeParam));
        freya_vec_init(&function->params, sizeof(FreyaParam));
        freya_vec_init(&function->captures, sizeof(FreyaCapture));
        freya_vec_init(&function->body, sizeof(FreyaStmt *));
        function->return_type =
            freya_mono_clone_type(mono, expr->lambda->return_type, params, args);
        for (i = 0; i < expr->lambda->params.count; i++) {
            FreyaParam param =
                *(FreyaParam *)freya_vec_get(&expr->lambda->params, i);
            param.type = freya_mono_clone_type(mono, param.type, params, args);
            if (param.default_value != NULL) {
                param.default_value =
                    freya_mono_clone_expr(mono, param.default_value, params, args);
            }
            FREYA_VEC_PUSH(mono->arena, &function->params, FreyaParam, param);
        }
        function->captures = result->captures;
        for (i = 0; i < expr->lambda->body.count; i++) {
            FreyaStmt *stmt = freya_mono_clone_stmt(
                mono, *(FreyaStmt **)freya_vec_get(&expr->lambda->body, i),
                params, args);
            FREYA_VEC_PUSH(mono->arena, &function->body, FreyaStmt *, stmt);
        }
        result->lambda = function;
        result->resolved_name = NULL;
    }
    if (expr->type != NULL) {
        result->type = freya_mono_clone_type(mono, expr->type, params, args);
    }
    result->left = freya_mono_clone_expr(mono, expr->left, params, args);
    result->right = freya_mono_clone_expr(mono, expr->right, params, args);
    for (i = 0; i < expr->args.count; i++) {
        FreyaExpr *arg = freya_mono_clone_expr(
            mono, *(FreyaExpr **)freya_vec_get(&expr->args, i), params,
            args);
        FREYA_VEC_PUSH(mono->arena, &result->args, FreyaExpr *, arg);
    }
    for (i = 0; i < expr->fields.count; i++) {
        const FreyaFieldInit *init =
            (const FreyaFieldInit *)freya_vec_get(&expr->fields, i);
        FreyaFieldInit copy = *init;
        copy.value = freya_mono_clone_expr(mono, init->value, params, args);
        FREYA_VEC_PUSH(mono->arena, &result->fields, FreyaFieldInit, copy);
    }
    for (i = 0; i < expr->type_args.count; i++) {
        FreyaType *arg = freya_mono_clone_type(
            mono, *(FreyaType **)freya_vec_get(&expr->type_args, i), params,
            args);
        FREYA_VEC_PUSH(mono->arena, &result->type_args, FreyaType *, arg);
    }
    for (i = 0; i < expr->arms.count; i++) {
        const FreyaMatchArm *arm =
            (const FreyaMatchArm *)freya_vec_get(&expr->arms, i);
        FreyaMatchArm copy = *arm;
        freya_vec_init(&copy.body, sizeof(FreyaStmt *));
        copy.pattern = clone_pattern(mono, arm->pattern, params, args);
        copy.guard = freya_mono_clone_expr(mono, arm->guard, params, args);
        copy.value = freya_mono_clone_expr(mono, arm->value, params, args);
        FREYA_VEC_PUSH(mono->arena, &result->arms, FreyaMatchArm, copy);
    }
    return result;
}

FreyaStmt *freya_mono_clone_stmt(Mono *mono, const FreyaStmt *stmt,
                             const FreyaVec *params, const FreyaVec *args) {
    FreyaStmt *result;
    size_t i;
    size_t j;
    result = (FreyaStmt *)freya_arena_alloc(mono->arena, sizeof *result);
    *result = *stmt;
    freya_vec_init(&result->branches, sizeof(FreyaBranch));
    freya_vec_init(&result->body, sizeof(FreyaStmt *));
    freya_vec_init(&result->arms, sizeof(FreyaMatchArm));
    freya_vec_init(&result->select_arms, sizeof(FreyaSelectArm));
    freya_vec_init(&result->type_args, sizeof(FreyaType *));
    freya_vec_init(&result->bindings, sizeof(FreyaBinding));
    for (i = 0; i < stmt->bindings.count; i++) {
        FreyaBinding binding =
            *(FreyaBinding *)freya_vec_get(&stmt->bindings, i);
        if (binding.type != NULL) {
            binding.type = freya_mono_clone_type(mono, binding.type, params, args);
        }
        FREYA_VEC_PUSH(mono->arena, &result->bindings, FreyaBinding,
                       binding);
    }
    if (stmt->declared != NULL) {
        result->declared = freya_mono_clone_type(mono, stmt->declared, params, args);
    }
    result->expr = freya_mono_clone_expr(mono, stmt->expr, params, args);
    result->target = freya_mono_clone_expr(mono, stmt->target, params, args);
    result->range_end = freya_mono_clone_expr(mono, stmt->range_end, params, args);
    for (i = 0; i < stmt->branches.count; i++) {
        const FreyaBranch *branch =
            (const FreyaBranch *)freya_vec_get(&stmt->branches, i);
        FreyaBranch copy;
        freya_vec_init(&copy.body, sizeof(FreyaStmt *));
        copy.condition = freya_mono_clone_expr(mono, branch->condition, params, args);
        for (j = 0; j < branch->body.count; j++) {
            FreyaStmt *inner = freya_mono_clone_stmt(
                mono, *(FreyaStmt **)freya_vec_get(&branch->body, j),
                params, args);
            FREYA_VEC_PUSH(mono->arena, &copy.body, FreyaStmt *, inner);
        }
        FREYA_VEC_PUSH(mono->arena, &result->branches, FreyaBranch, copy);
    }
    for (i = 0; i < stmt->body.count; i++) {
        FreyaStmt *inner = freya_mono_clone_stmt(
            mono, *(FreyaStmt **)freya_vec_get(&stmt->body, i), params,
            args);
        FREYA_VEC_PUSH(mono->arena, &result->body, FreyaStmt *, inner);
    }
    for (i = 0; i < stmt->arms.count; i++) {
        const FreyaMatchArm *arm =
            (const FreyaMatchArm *)freya_vec_get(&stmt->arms, i);
        FreyaMatchArm copy = *arm;
        freya_vec_init(&copy.body, sizeof(FreyaStmt *));
        copy.pattern = clone_pattern(mono, arm->pattern, params, args);
        copy.guard = freya_mono_clone_expr(mono, arm->guard, params, args);
        copy.value = freya_mono_clone_expr(mono, arm->value, params, args);
        for (j = 0; j < arm->body.count; j++) {
            FreyaStmt *inner = freya_mono_clone_stmt(
                mono, *(FreyaStmt **)freya_vec_get(&arm->body, j), params,
                args);
            FREYA_VEC_PUSH(mono->arena, &copy.body, FreyaStmt *, inner);
        }
        FREYA_VEC_PUSH(mono->arena, &result->arms, FreyaMatchArm, copy);
    }
    for (i = 0; i < stmt->select_arms.count; i++) {
        const FreyaSelectArm *arm = (const FreyaSelectArm *)
            freya_vec_get(&stmt->select_arms, i);
        FreyaSelectArm copy = *arm;
        freya_vec_init(&copy.body, sizeof(FreyaStmt *));
        if (arm->binding_type != NULL) {
            copy.binding_type =
                freya_mono_clone_type(mono, arm->binding_type, params, args);
        }
        copy.channel = freya_mono_clone_expr(mono, arm->channel, params, args);
        copy.value = freya_mono_clone_expr(mono, arm->value, params, args);
        for (j = 0; j < arm->body.count; j++) {
            FreyaStmt *inner = freya_mono_clone_stmt(
                mono, *(FreyaStmt **)freya_vec_get(&arm->body, j),
                params, args);
            FREYA_VEC_PUSH(mono->arena, &copy.body, FreyaStmt *,
                           inner);
        }
        FREYA_VEC_PUSH(mono->arena, &result->select_arms,
                       FreyaSelectArm, copy);
    }
    for (i = 0; i < stmt->type_args.count; i++) {
        FreyaType *arg = freya_mono_clone_type(
            mono, *(FreyaType **)freya_vec_get(&stmt->type_args, i),
            params, args);
        FREYA_VEC_PUSH(mono->arena, &result->type_args, FreyaType *, arg);
    }
    return result;
}
