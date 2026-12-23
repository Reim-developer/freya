#include "compiler/monomorphize.h"

#include <stdio.h>
#include <string.h>

#define FREYA_MAX_INSTANTIATIONS 512
#define FREYA_MAX_TYPE_DEPTH 32

typedef struct {
    int kind; /* 0 function, 1 struct, 2 enum */
    size_t decl_index;
    const char *mangled;
    FreyaVec args; /* FreyaType* */
    FreyaSpan span;
    const char *file;
} Request;

typedef struct {
    FreyaArena *arena;
    FreyaProgram *program;
    FreyaDiagList *diags;
    FreyaVec queue;     /* Request */
    FreyaVec requested; /* const char* mangled names */
    FreyaVec pending_lambdas; /* FreyaFunction */
    FreyaVec impls; /* FreyaImplDecl copy, for trait dispatch */
    size_t lambda_count;
    int failed;
} Mono;

static void mono_error(Mono *mono, FreyaSpan span, const char *file,
                       FreyaDiagCode code, const char *message) {
    if (!mono->failed) {
        mono->diags->current_file = file;
        freya_diag_add(mono->arena, mono->diags, span, code, "%s",
                       message);
        mono->diags->current_file = NULL;
    }
    mono->failed = 1;
}

static size_t type_depth(const FreyaType *type) {
    size_t deepest = 0;
    size_t i;
    if (type->kind == FREYA_TYPE_ARRAY ||
        type->kind == FREYA_TYPE_ITERATOR) {
        return 1 + type_depth(type->elem);
    }
    if (type->kind == FREYA_TYPE_FUNCTION ||
        type->kind == FREYA_TYPE_TUPLE) {
        size_t j;
        for (j = 0; j < type->params.count; j++) {
            size_t depth = type_depth(
                *(FreyaType *const *)freya_vec_get(&type->params, j));
            if (depth > deepest) deepest = depth;
        }
        if (type->return_type != NULL &&
            type_depth(type->return_type) > deepest) {
            deepest = type_depth(type->return_type);
        }
        return 1 + deepest;
    }
    for (i = 0; i < type->type_args.count; i++) {
        size_t depth = type_depth(
            *(FreyaType *const *)freya_vec_get(&type->type_args, i));
        if (depth > deepest) {
            deepest = depth;
        }
    }
    /* A mangled instantiation name such as Box<Box<int>> carries its
       nesting in the name itself. */
    if ((type->kind == FREYA_TYPE_STRUCT ||
         type->kind == FREYA_TYPE_ENUM) &&
        type->struct_name != NULL) {
        size_t nested = 0;
        const char *at = type->struct_name;
        while ((at = strchr(at, '<')) != NULL) {
            nested++;
            at++;
        }
        if (nested > deepest) {
            deepest = nested;
        }
    }
    return 1 + deepest;
}

static void append_text(Mono *mono, FreyaVec *buffer, const char *text) {
    freya_vec_append(mono->arena, buffer, text, strlen(text));
}

static void append_type_name(Mono *mono, FreyaVec *buffer,
                             const FreyaType *type) {
    size_t i;
    switch (type->kind) {
    case FREYA_TYPE_VOID: append_text(mono, buffer, "void"); return;
    case FREYA_TYPE_INT: append_text(mono, buffer, "int"); return;
    case FREYA_TYPE_FLOAT: append_text(mono, buffer, "float"); return;
    case FREYA_TYPE_I32: append_text(mono, buffer, "i32"); return;
    case FREYA_TYPE_U32: append_text(mono, buffer, "u32"); return;
    case FREYA_TYPE_U64: append_text(mono, buffer, "u64"); return;
    case FREYA_TYPE_F32: append_text(mono, buffer, "f32"); return;
    case FREYA_TYPE_CHAR: append_text(mono, buffer, "char"); return;
    case FREYA_TYPE_BOOL: append_text(mono, buffer, "bool"); return;
    case FREYA_TYPE_STRING: append_text(mono, buffer, "string"); return;
    case FREYA_TYPE_RANGE: append_text(mono, buffer, "range"); return;
    case FREYA_TYPE_ARRAY:
        append_type_name(mono, buffer, type->elem);
        append_text(mono, buffer, "[]");
        return;
    case FREYA_TYPE_ITERATOR:
        append_text(mono, buffer, "Iterator<");
        append_type_name(mono, buffer, type->elem);
        append_text(mono, buffer, ">");
        return;
    case FREYA_TYPE_DYN:
        append_text(mono, buffer, "dyn<");
        if (type->module_alias != NULL) {
            append_text(mono, buffer, type->module_alias);
            append_text(mono, buffer, ".");
        }
        append_text(mono, buffer,
                    type->struct_name == NULL ? "?"
                                              : type->struct_name);
        if (type->type_args.count > 0) {
            append_text(mono, buffer, "<");
            for (i = 0; i < type->type_args.count; i++) {
                if (i > 0) append_text(mono, buffer, ",");
                append_type_name(
                    mono, buffer,
                    *(FreyaType *const *)freya_vec_get(
                        &type->type_args, i));
            }
            append_text(mono, buffer, ">");
        }
        append_text(mono, buffer, ">");
        return;
    case FREYA_TYPE_MAP:
    case FREYA_TYPE_SET:
        append_text(mono, buffer,
                    type->kind == FREYA_TYPE_MAP ? "Map<" : "Set<");
        for (i = 0; i < type->type_args.count; i++) {
            if (i > 0) append_text(mono, buffer, ",");
            append_type_name(
                mono, buffer,
                *(FreyaType *const *)freya_vec_get(&type->type_args, i));
        }
        append_text(mono, buffer, ">");
        return;
    case FREYA_TYPE_TUPLE:
        append_text(mono, buffer, "(");
        for (i = 0; i < type->params.count; i++) {
            if (i > 0) append_text(mono, buffer, ",");
            append_type_name(mono, buffer,
                *(FreyaType *const *)freya_vec_get(&type->params, i));
        }
        if (type->params.count == 1) append_text(mono, buffer, ",");
        append_text(mono, buffer, ")");
        return;
    case FREYA_TYPE_FUNCTION:
        append_text(mono, buffer, "Function(");
        for (i = 0; i < type->params.count; i++) {
            if (i > 0) append_text(mono, buffer, ",");
            append_type_name(mono, buffer,
                *(FreyaType *const *)freya_vec_get(&type->params, i));
        }
        append_text(mono, buffer, ")->");
        append_type_name(mono, buffer, type->return_type);
        return;
    default:
        if (type->module_alias != NULL) {
            append_text(mono, buffer, type->module_alias);
            append_text(mono, buffer, ".");
        }
        append_text(mono, buffer,
                    type->struct_name == NULL ? "?" : type->struct_name);
        if (type->type_args.count > 0) {
            append_text(mono, buffer, "<");
            for (i = 0; i < type->type_args.count; i++) {
                if (i > 0) {
                    append_text(mono, buffer, ",");
                }
                append_type_name(
                    mono, buffer,
                    *(FreyaType *const *)freya_vec_get(&type->type_args,
                                                       i));
            }
            append_text(mono, buffer, ">");
        }
        return;
    }
}

static const char *mangle(Mono *mono, const char *base,
                          const FreyaVec *args) {
    FreyaVec buffer;
    size_t i;
    freya_vec_init(&buffer, sizeof(char));
    append_text(mono, &buffer, base);
    append_text(mono, &buffer, "<");
    for (i = 0; i < args->count; i++) {
        if (i > 0) {
            append_text(mono, &buffer, ",");
        }
        append_type_name(mono, &buffer,
                         *(FreyaType *const *)freya_vec_get(args, i));
    }
    append_text(mono, &buffer, ">");
    FREYA_VEC_PUSH(mono->arena, &buffer, char, '\0');
    return (const char *)buffer.items;
}

static const FreyaFunction *find_function_decl(Mono *mono, const char *name,
                                               size_t *index_out) {
    size_t i;
    for (i = 0; i < mono->program->functions.count; i++) {
        const FreyaFunction *function = (const FreyaFunction *)freya_vec_get(
            &mono->program->functions, i);
        if (function->name != NULL && strcmp(function->name, name) == 0) {
            *index_out = i;
            return function;
        }
    }
    return NULL;
}

static const FreyaStructDecl *find_struct_decl(Mono *mono, const char *name,
                                               size_t *index_out) {
    size_t i;
    for (i = 0; i < mono->program->structs.count; i++) {
        const FreyaStructDecl *decl = (const FreyaStructDecl *)freya_vec_get(
            &mono->program->structs, i);
        if (decl->name != NULL && strcmp(decl->name, name) == 0) {
            *index_out = i;
            return decl;
        }
    }
    return NULL;
}

static const FreyaEnumDecl *find_enum_decl(Mono *mono, const char *name,
                                           size_t *index_out) {
    size_t i;
    for (i = 0; i < mono->program->enums.count; i++) {
        const FreyaEnumDecl *decl = (const FreyaEnumDecl *)freya_vec_get(
            &mono->program->enums, i);
        if (decl->name != NULL && strcmp(decl->name, name) == 0) {
            *index_out = i;
            return decl;
        }
    }
    return NULL;
}

static const char *request_instantiation(Mono *mono, int kind,
                                         size_t decl_index,
                                         const char *base,
                                         const FreyaVec *args,
                                         FreyaSpan span, const char *file) {
    const char *mangled = mangle(mono, base, args);
    size_t i;
    for (i = 0; i < args->count; i++) {
        if (type_depth(*(FreyaType *const *)freya_vec_get(args, i)) >
            FREYA_MAX_TYPE_DEPTH) {
            mono_error(mono, span, file, FREYA_DIAG_GENERIC_LIMIT,
                       "generic instantiation is nested too deeply "
                       "(limit 32); recursive generic expansion is not "
                       "allowed");
            return mangled;
        }
    }
    for (i = 0; i < mono->requested.count; i++) {
        if (strcmp(*(const char **)freya_vec_get(&mono->requested, i),
                   mangled) == 0) {
            return mangled;
        }
    }
    if (mono->requested.count >= FREYA_MAX_INSTANTIATIONS) {
        mono_error(mono, span, file, FREYA_DIAG_GENERIC_LIMIT,
                   "too many generic instantiations (limit 512); "
                   "recursive generic expansion is not allowed");
        return mangled;
    }
    {
        Request request;
        request.kind = kind;
        request.decl_index = decl_index;
        request.mangled = mangled;
        request.args = *args;
        request.span = span;
        request.file = file;
        FREYA_VEC_PUSH(mono->arena, &mono->queue, Request, request);
        FREYA_VEC_PUSH(mono->arena, &mono->requested, const char *,
                       mangled);
    }
    return mangled;
}

/* Deep-clones a type, substituting type parameters. */
static FreyaType *clone_type(Mono *mono, const FreyaType *type,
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
                return clone_type(
                    mono, *(FreyaType **)freya_vec_get(args, i), NULL,
                    NULL);
            }
        }
    }
    result = (FreyaType *)freya_arena_alloc(mono->arena, sizeof *result);
    result->kind = type->kind;
    result->span = type->span;
    result->struct_name = type->struct_name;
    result->module_alias = type->module_alias;
    freya_vec_init(&result->type_args, sizeof(FreyaType *));
    freya_vec_init(&result->params, sizeof(FreyaType *));
    if (type->elem != NULL) {
        result->elem = clone_type(mono, type->elem, params, args);
    }
    for (i = 0; i < type->type_args.count; i++) {
        FreyaType *arg = clone_type(
            mono, *(FreyaType **)freya_vec_get(&type->type_args, i), params,
            args);
        FREYA_VEC_PUSH(mono->arena, &result->type_args, FreyaType *, arg);
    }
    for (i = 0; i < type->params.count; i++) {
        FreyaType *arg = clone_type(
            mono, *(FreyaType **)freya_vec_get(&type->params, i), params,
            args);
        FREYA_VEC_PUSH(mono->arena, &result->params, FreyaType *, arg);
    }
    if (type->return_type != NULL) {
        result->return_type =
            clone_type(mono, type->return_type, params, args);
    }
    return result;
}

static FreyaExpr *clone_expr(Mono *mono, const FreyaExpr *expr,
                             const FreyaVec *params, const FreyaVec *args);
static FreyaStmt *clone_stmt(Mono *mono, const FreyaStmt *stmt,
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
        result->type = clone_type(mono, pattern->type, params, args);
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

static FreyaExpr *clone_expr(Mono *mono, const FreyaExpr *expr,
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
    freya_vec_init(&result->dyn_vtable, sizeof(FreyaDynVtableEntry));
    for (i = 0; i < expr->dyn_vtable.count; i++) {
        FreyaDynVtableEntry entry = *(FreyaDynVtableEntry *)freya_vec_get(
            &expr->dyn_vtable, i);
        size_t j;
        freya_vec_init(&entry.type_args, sizeof(FreyaType *));
        for (j = 0; j < ((FreyaDynVtableEntry *)freya_vec_get(
                             &expr->dyn_vtable, i))
                            ->type_args.count;
             j++) {
            FREYA_VEC_PUSH(
                mono->arena, &entry.type_args, FreyaType *,
                clone_type(mono,
                           *(FreyaType **)freya_vec_get(
                               &((FreyaDynVtableEntry *)freya_vec_get(
                                     &expr->dyn_vtable, i))
                                    ->type_args,
                               j),
                           params, args));
        }
        FREYA_VEC_PUSH(mono->arena, &result->dyn_vtable,
                       FreyaDynVtableEntry, entry);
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
    if (expr->try_return != NULL) {
        result->try_return =
            clone_type(mono, expr->try_return, params, args);
    }
    if (expr->reflect_type != NULL) {
        result->reflect_type =
            clone_type(mono, expr->reflect_type, params, args);
    }
    for (i = 0; i < expr->captures.count; i++) {
        FreyaCapture capture =
            *(FreyaCapture *)freya_vec_get(&expr->captures, i);
        capture.type = clone_type(mono, capture.type, params, args);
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
            clone_type(mono, expr->lambda->return_type, params, args);
        for (i = 0; i < expr->lambda->params.count; i++) {
            FreyaParam param =
                *(FreyaParam *)freya_vec_get(&expr->lambda->params, i);
            param.type = clone_type(mono, param.type, params, args);
            if (param.default_value != NULL) {
                param.default_value =
                    clone_expr(mono, param.default_value, params, args);
            }
            FREYA_VEC_PUSH(mono->arena, &function->params, FreyaParam, param);
        }
        function->captures = result->captures;
        for (i = 0; i < expr->lambda->body.count; i++) {
            FreyaStmt *stmt = clone_stmt(
                mono, *(FreyaStmt **)freya_vec_get(&expr->lambda->body, i),
                params, args);
            FREYA_VEC_PUSH(mono->arena, &function->body, FreyaStmt *, stmt);
        }
        result->lambda = function;
        result->resolved_name = NULL;
    }
    if (expr->type != NULL) {
        result->type = clone_type(mono, expr->type, params, args);
    }
    result->left = clone_expr(mono, expr->left, params, args);
    result->right = clone_expr(mono, expr->right, params, args);
    for (i = 0; i < expr->args.count; i++) {
        FreyaExpr *arg = clone_expr(
            mono, *(FreyaExpr **)freya_vec_get(&expr->args, i), params,
            args);
        FREYA_VEC_PUSH(mono->arena, &result->args, FreyaExpr *, arg);
    }
    for (i = 0; i < expr->fields.count; i++) {
        const FreyaFieldInit *init =
            (const FreyaFieldInit *)freya_vec_get(&expr->fields, i);
        FreyaFieldInit copy = *init;
        copy.value = clone_expr(mono, init->value, params, args);
        FREYA_VEC_PUSH(mono->arena, &result->fields, FreyaFieldInit, copy);
    }
    for (i = 0; i < expr->type_args.count; i++) {
        FreyaType *arg = clone_type(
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
        copy.guard = clone_expr(mono, arm->guard, params, args);
        copy.value = clone_expr(mono, arm->value, params, args);
        FREYA_VEC_PUSH(mono->arena, &result->arms, FreyaMatchArm, copy);
    }
    return result;
}

static FreyaStmt *clone_stmt(Mono *mono, const FreyaStmt *stmt,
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
            binding.type = clone_type(mono, binding.type, params, args);
        }
        FREYA_VEC_PUSH(mono->arena, &result->bindings, FreyaBinding,
                       binding);
    }
    if (stmt->declared != NULL) {
        result->declared = clone_type(mono, stmt->declared, params, args);
    }
    result->expr = clone_expr(mono, stmt->expr, params, args);
    result->target = clone_expr(mono, stmt->target, params, args);
    result->range_end = clone_expr(mono, stmt->range_end, params, args);
    for (i = 0; i < stmt->branches.count; i++) {
        const FreyaBranch *branch =
            (const FreyaBranch *)freya_vec_get(&stmt->branches, i);
        FreyaBranch copy;
        freya_vec_init(&copy.body, sizeof(FreyaStmt *));
        copy.condition = clone_expr(mono, branch->condition, params, args);
        for (j = 0; j < branch->body.count; j++) {
            FreyaStmt *inner = clone_stmt(
                mono, *(FreyaStmt **)freya_vec_get(&branch->body, j),
                params, args);
            FREYA_VEC_PUSH(mono->arena, &copy.body, FreyaStmt *, inner);
        }
        FREYA_VEC_PUSH(mono->arena, &result->branches, FreyaBranch, copy);
    }
    for (i = 0; i < stmt->body.count; i++) {
        FreyaStmt *inner = clone_stmt(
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
        copy.guard = clone_expr(mono, arm->guard, params, args);
        copy.value = clone_expr(mono, arm->value, params, args);
        for (j = 0; j < arm->body.count; j++) {
            FreyaStmt *inner = clone_stmt(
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
                clone_type(mono, arm->binding_type, params, args);
        }
        copy.channel = clone_expr(mono, arm->channel, params, args);
        copy.value = clone_expr(mono, arm->value, params, args);
        for (j = 0; j < arm->body.count; j++) {
            FreyaStmt *inner = clone_stmt(
                mono, *(FreyaStmt **)freya_vec_get(&arm->body, j),
                params, args);
            FREYA_VEC_PUSH(mono->arena, &copy.body, FreyaStmt *,
                           inner);
        }
        FREYA_VEC_PUSH(mono->arena, &result->select_arms,
                       FreyaSelectArm, copy);
    }
    for (i = 0; i < stmt->type_args.count; i++) {
        FreyaType *arg = clone_type(
            mono, *(FreyaType **)freya_vec_get(&stmt->type_args, i),
            params, args);
        FREYA_VEC_PUSH(mono->arena, &result->type_args, FreyaType *, arg);
    }
    return result;
}

static void rewrite_type(Mono *mono, FreyaType *type, const char *file) {
    size_t i;
    size_t index = 0;
    const FreyaStructDecl *decl;
    if (type == NULL) {
        return;
    }
    if (type->elem != NULL) {
        rewrite_type(mono, type->elem, file);
    }
    for (i = 0; i < type->type_args.count; i++) {
        rewrite_type(mono, *(FreyaType **)freya_vec_get(&type->type_args, i),
                     file);
    }
    for (i = 0; i < type->params.count; i++) {
        rewrite_type(mono, *(FreyaType **)freya_vec_get(&type->params, i),
                     file);
    }
    rewrite_type(mono, type->return_type, file);
    if ((type->kind != FREYA_TYPE_STRUCT &&
         type->kind != FREYA_TYPE_ENUM) ||
        type->struct_name == NULL) {
        return;
    }
    if (type->kind == FREYA_TYPE_ENUM) {
        const FreyaEnumDecl *enum_decl =
            find_enum_decl(mono, type->struct_name, &index);
        if (enum_decl != NULL && enum_decl->type_params.count > 0 &&
            type->type_args.count == enum_decl->type_params.count) {
            type->struct_name = request_instantiation(
                mono, 2, index, enum_decl->name, &type->type_args,
                type->span, file);
            type->type_args.count = 0;
            type->module_alias = NULL;
        }
        return;
    }
    decl = find_struct_decl(mono, type->struct_name, &index);
    if (decl != NULL && decl->type_params.count > 0 &&
        type->type_args.count == decl->type_params.count) {
        type->struct_name = request_instantiation(
            mono, 1, index, decl->name, &type->type_args, type->span,
            file);
        type->type_args.count = 0;
        type->module_alias = NULL;
    }
}


/* Parses a mangled type name produced by freya_type_mangled_name
   back into a type. Monomorphization rewrites generic type names
   to their mangled form and clears type_args, so trait dispatch
   resolution on a substituted receiver recovers the impl type
   arguments from the name. Returns NULL on malformed input. */
static FreyaType *parse_mangled_type(Mono *mono, const char **cursor) {
    FreyaType *type;
    const char *start = *cursor;
    size_t length;
    char name[256];
    if (**cursor == '(') {
        (*cursor)++;
        type = (FreyaType *)freya_arena_alloc(mono->arena, sizeof *type);
        memset(type, 0, sizeof *type);
        type->kind = FREYA_TYPE_TUPLE;
        freya_vec_init(&type->type_args, sizeof(FreyaType *));
        freya_vec_init(&type->params, sizeof(FreyaType *));
        if (**cursor != ')') {
            for (;;) {
                FreyaType *elem = parse_mangled_type(mono, cursor);
                if (elem == NULL) {
                    return NULL;
                }
                FREYA_VEC_PUSH(mono->arena, &type->params, FreyaType *,
                               elem);
                if (**cursor == ',') {
                    (*cursor)++;
                    if (**cursor == ')') {
                        break;
                    }
                    continue;
                }
                break;
            }
        }
        if (**cursor != ')') {
            return NULL;
        }
        (*cursor)++;
    } else if (strncmp(*cursor, "Function(", 9) == 0) {
        *cursor += 9;
        type = (FreyaType *)freya_arena_alloc(mono->arena, sizeof *type);
        memset(type, 0, sizeof *type);
        type->kind = FREYA_TYPE_FUNCTION;
        freya_vec_init(&type->type_args, sizeof(FreyaType *));
        freya_vec_init(&type->params, sizeof(FreyaType *));
        if (**cursor != ')') {
            for (;;) {
                FreyaType *elem = parse_mangled_type(mono, cursor);
                if (elem == NULL) {
                    return NULL;
                }
                FREYA_VEC_PUSH(mono->arena, &type->params, FreyaType *,
                               elem);
                if (**cursor == ',') {
                    (*cursor)++;
                    continue;
                }
                break;
            }
        }
        if (strncmp(*cursor, ")->", 3) != 0) {
            return NULL;
        }
        *cursor += 3;
        type->return_type = parse_mangled_type(mono, cursor);
        if (type->return_type == NULL) {
            return NULL;
        }
    } else {
        size_t index = 0;
        while ((**cursor >= 'A' && **cursor <= 'Z') ||
               (**cursor >= 'a' && **cursor <= 'z') ||
               (**cursor >= '0' && **cursor <= '9') || **cursor == '_' ||
               **cursor == '.') {
            (*cursor)++;
        }
        length = (size_t)(*cursor - start);
        if (length == 0 || length >= sizeof name) {
            return NULL;
        }
        memcpy(name, start, length);
        name[length] = '\0';
        type = (FreyaType *)freya_arena_alloc(mono->arena, sizeof *type);
        memset(type, 0, sizeof *type);
        freya_vec_init(&type->type_args, sizeof(FreyaType *));
        freya_vec_init(&type->params, sizeof(FreyaType *));
        if (strcmp(name, "int") == 0) {
            type->kind = FREYA_TYPE_INT;
        } else if (strcmp(name, "float") == 0) {
            type->kind = FREYA_TYPE_FLOAT;
        } else if (strcmp(name, "bool") == 0) {
            type->kind = FREYA_TYPE_BOOL;
        } else if (strcmp(name, "string") == 0) {
            type->kind = FREYA_TYPE_STRING;
        } else if (strcmp(name, "void") == 0) {
            type->kind = FREYA_TYPE_VOID;
        } else if (strcmp(name, "range") == 0) {
            type->kind = FREYA_TYPE_RANGE;
        } else if (strcmp(name, "i32") == 0) {
            type->kind = FREYA_TYPE_I32;
        } else if (strcmp(name, "u32") == 0) {
            type->kind = FREYA_TYPE_U32;
        } else if (strcmp(name, "u64") == 0) {
            type->kind = FREYA_TYPE_U64;
        } else if (strcmp(name, "f32") == 0) {
            type->kind = FREYA_TYPE_F32;
        } else if (strcmp(name, "char") == 0) {
            type->kind = FREYA_TYPE_CHAR;
        } else if (strcmp(name, "dyn") == 0) {
            type->kind = FREYA_TYPE_DYN;
        } else if (strcmp(name, "Map") == 0) {
            type->kind = FREYA_TYPE_MAP;
            type->struct_name = "Map";
        } else if (strcmp(name, "Set") == 0) {
            type->kind = FREYA_TYPE_SET;
            type->struct_name = "Set";
        } else if (find_enum_decl(mono, name, &index) != NULL) {
            type->kind = FREYA_TYPE_ENUM;
            type->struct_name = freya_arena_strdup(mono->arena, name);
        } else {
            type->kind = FREYA_TYPE_STRUCT;
            type->struct_name = freya_arena_strdup(mono->arena, name);
        }
        if (**cursor == '<') {
            (*cursor)++;
            for (;;) {
                FreyaType *arg = parse_mangled_type(mono, cursor);
                if (arg == NULL) {
                    return NULL;
                }
                FREYA_VEC_PUSH(mono->arena, &type->type_args, FreyaType *,
                               arg);
                if (**cursor == ',') {
                    (*cursor)++;
                    continue;
                }
                break;
            }
            if (**cursor != '>') {
                return NULL;
            }
            (*cursor)++;
        }
        if (type->kind == FREYA_TYPE_DYN &&
            type->type_args.count == 1) {
            /* dyn<Trait<args>>: the single parsed argument is the
               trait reference itself. */
            FreyaType *trait_ref =
                *(FreyaType **)freya_vec_get(&type->type_args, 0);
            type->struct_name = trait_ref->struct_name;
            type->type_args = trait_ref->type_args;
        }
    }
    while (strncmp(*cursor, "[]", 2) == 0) {
        FreyaType *array =
            (FreyaType *)freya_arena_alloc(mono->arena, sizeof *array);
        *cursor += 2;
        memset(array, 0, sizeof *array);
        array->kind = FREYA_TYPE_ARRAY;
        array->elem = type;
        freya_vec_init(&array->type_args, sizeof(FreyaType *));
        freya_vec_init(&array->params, sizeof(FreyaType *));
        type = array;
    }
    return type;
}

/* Resolves trait dispatch recorded by the checker on an abstract
   receiver, now that monomorphization has substituted a concrete
   receiver type. Primitive receivers keep resolved_name NULL; the
   compiler emits the builtin operator for them. */
static void resolve_trait_dispatch(Mono *mono, const char *trait_name,
                                   const char *method_name,
                                   const FreyaType *receiver,
                                   const char **resolved_name,
                                   FreyaVec *type_args) {
    size_t i;
    size_t j;
    if (trait_name == NULL || method_name == NULL ||
        *resolved_name != NULL || receiver == NULL ||
        (receiver->kind != FREYA_TYPE_STRUCT &&
         receiver->kind != FREYA_TYPE_ENUM) ||
        receiver->struct_name == NULL) {
        return;
    }
    for (i = 0; i < mono->impls.count; i++) {
        const FreyaImplDecl *impl =
            (const FreyaImplDecl *)freya_vec_get(&mono->impls, i);
        char receiver_name[512];
        char buffer[768];
        {
            /* The receiver name may already be mangled with its
               type arguments (Box<Vec>); compare the base name. */
            const char *lt = strchr(receiver->struct_name, '<');
            size_t base_length =
                lt == NULL ? strlen(receiver->struct_name)
                           : (size_t)(lt - receiver->struct_name);
            if (impl->trait_name == NULL ||
                strcmp(impl->trait_name, trait_name) != 0 ||
                impl->receiver->kind != receiver->kind ||
                impl->receiver->struct_name == NULL ||
                strlen(impl->receiver->struct_name) != base_length ||
                strncmp(impl->receiver->struct_name,
                        receiver->struct_name, base_length) != 0) {
                continue;
            }
        }
        freya_type_mangled_name(impl->receiver, receiver_name,
                                sizeof receiver_name);
        snprintf(buffer, sizeof buffer, "%s.%s.%s", receiver_name,
                 trait_name, method_name);
        *resolved_name = freya_arena_strdup(mono->arena, buffer);
        type_args->count = 0;
        if (impl->type_params.count > 0) {
            if (receiver->type_args.count > 0) {
                for (j = 0; j < receiver->type_args.count; j++) {
                    FREYA_VEC_PUSH(mono->arena, type_args, FreyaType *,
                                   *(FreyaType **)freya_vec_get(
                                       &receiver->type_args, j));
                }
            } else {
                const char *cursor = receiver->struct_name;
                FreyaType *parsed = parse_mangled_type(mono, &cursor);
                if (parsed != NULL) {
                    for (j = 0; j < parsed->type_args.count; j++) {
                        FREYA_VEC_PUSH(
                            mono->arena, type_args, FreyaType *,
                            *(FreyaType **)freya_vec_get(
                                &parsed->type_args, j));
                    }
                }
            }
        }
        return;
    }
}

static const char *operator_method_name(FreyaOp op) {
    switch (op) {
    case FREYA_OP_ADD: return "add";
    case FREYA_OP_SUB: return "sub";
    case FREYA_OP_MUL: return "mul";
    case FREYA_OP_DIV: return "div";
    case FREYA_OP_MOD: return "mod";
    case FREYA_OP_EQ:
    case FREYA_OP_NE: return "eq";
    case FREYA_OP_LT:
    case FREYA_OP_LE:
    case FREYA_OP_GT:
    case FREYA_OP_GE: return "cmp";
    case FREYA_OP_NEG: return "neg";
    default: return NULL;
    }
}

/* Vtable slot of a trait method in a dyn type, mirroring the
   checker's flattening: supertrait methods first in declaration
   order (transitively, deduplicated by trait name), then the
   trait's own methods. Returns -1 when absent. Needed when an
   abstract receiver is instantiated with a dyn type, so dispatch
   recorded as trait dispatch becomes a vtable call. */
static int dyn_slot_walk(Mono *mono, const char *trait_name,
                         const char *declaring, const char *method,
                         const char **seen, size_t *seen_count,
                         int *slot, int *mutable_self_out, int depth) {
    size_t i;
    size_t j;
    const FreyaTraitDecl *trait = NULL;
    if (depth > 64) {
        return 0;
    }
    for (i = 0; i < mono->program->traits.count; i++) {
        const FreyaTraitDecl *candidate =
            (const FreyaTraitDecl *)freya_vec_get(
                &mono->program->traits, i);
        if (candidate->name != NULL &&
            strcmp(candidate->name, trait_name) == 0) {
            trait = candidate;
        }
    }
    if (trait == NULL) {
        return 0;
    }
    for (i = 0; i < trait->supertraits.count; i++) {
        const FreyaBound *super = (const FreyaBound *)freya_vec_get(
            &trait->supertraits, i);
        int duplicate = 0;
        for (j = 0; j < *seen_count; j++) {
            if (strcmp(seen[j], super->trait_name) == 0) {
                duplicate = 1;
            }
        }
        if (duplicate) {
            continue;
        }
        if (*seen_count < 64) {
            seen[(*seen_count)++] = super->trait_name;
        }
        if (dyn_slot_walk(mono, super->trait_name, declaring, method,
                          seen, seen_count, slot, mutable_self_out,
                          depth + 1)) {
            return 1;
        }
    }
    for (j = 0; j < trait->methods.count; j++) {
        const FreyaFunction *candidate =
            (const FreyaFunction *)freya_vec_get(&trait->methods, j);
        if (strcmp(trait->name, declaring) == 0 &&
            strcmp(candidate->name, method) == 0) {
            if (mutable_self_out != NULL && candidate->params.count > 0) {
                *mutable_self_out = ((const FreyaParam *)freya_vec_get(
                                     &candidate->params, 0))
                                    ->is_mutable;
            }
            return 1;
        }
        (*slot)++;
    }
    return 0;
}

static int dyn_method_slot(Mono *mono, const char *dyn_trait,
                           const char *declaring, const char *method,
                           int *mutable_self_out) {
    const char *seen[64];
    size_t seen_count = 0;
    int slot = 0;
    if (mutable_self_out != NULL) {
        *mutable_self_out = 0;
    }
    if (!dyn_slot_walk(mono, dyn_trait, declaring, method, seen,
                       &seen_count, &slot, mutable_self_out, 0)) {
        return -1;
    }
    return slot;
}

static void rewrite_expr(Mono *mono, FreyaExpr *expr, const char *file) {
    size_t i;
    if (expr == NULL) {
        return;
    }
    if (expr->kind == FREYA_EXPR_DYN_COERCE) {
        size_t k;
        rewrite_type(mono, expr->type, file);
        rewrite_expr(mono, expr->left, file);
        for (k = 0; k < expr->dyn_vtable.count; k++) {
            FreyaDynVtableEntry *entry =
                (FreyaDynVtableEntry *)freya_vec_get(&expr->dyn_vtable,
                                                     k);
            size_t a;
            if (expr->dyn_mode == FREYA_DYN_ABSTRACT &&
                entry->name != NULL) {
                const char *resolved = NULL;
                resolve_trait_dispatch(mono, entry->trait_name,
                                       entry->name,
                                       expr->left->type, &resolved,
                                       &entry->type_args);
                if (resolved != NULL) {
                    entry->name = resolved;
                }
            }
            for (a = 0; a < entry->type_args.count; a++) {
                rewrite_type(
                    mono,
                    *(FreyaType **)freya_vec_get(&entry->type_args, a),
                    file);
            }
            if (entry->name != NULL && entry->type_args.count > 0) {
                size_t index = 0;
                const FreyaFunction *decl =
                    find_function_decl(mono, entry->name, &index);
                if (decl != NULL && decl->type_params.count > 0 &&
                    entry->type_args.count ==
                        decl->type_params.count) {
                    entry->name = request_instantiation(
                        mono, 0, index, decl->name, &entry->type_args,
                        expr->span, file);
                    entry->type_args.count = 0;
                }
            }
        }
        if (expr->dyn_mode == FREYA_DYN_ITERATOR &&
            expr->type != NULL && expr->type->type_args.count == 1) {
            /* The Option<T> the iterator next returns. */
            size_t index = 0;
            const FreyaEnumDecl *decl =
                find_enum_decl(mono, "Option", &index);
            if (decl != NULL) {
                request_instantiation(mono, 2, index, decl->name,
                                      &expr->type->type_args,
                                      expr->span, file);
            }
        }
        return;
    }
    if (expr->trait_name != NULL && expr->left != NULL) {
        const char *method_name =
            expr->core_method >= 0
                ? "next"
                : expr->kind == FREYA_EXPR_METHOD_CALL
                      ? expr->text
                      : operator_method_name(expr->op);
        if (expr->left->type != NULL &&
            expr->left->type->kind == FREYA_TYPE_DYN &&
            method_name != NULL) {
            int mutable_self = 0;
            int slot = dyn_method_slot(mono,
                                       expr->left->type->struct_name,
                                       expr->trait_name, method_name,
                                       &mutable_self);
            if (slot >= 0) {
                expr->variant_index = (size_t)slot;
                expr->inclusive = mutable_self;
            }
        } else {
            resolve_trait_dispatch(mono, expr->trait_name, method_name,
                                   expr->left->type,
                                   &expr->resolved_name,
                                   &expr->type_args);
        }
    }
    /* Every expression type is rewritten so generic instantiations
       it names (including std Option/Result results, which no
       source type names) are requested. */
    rewrite_type(mono, expr->type, file);
    rewrite_type(mono, expr->try_return, file);
    rewrite_type(mono, expr->reflect_type, file);
    for (i = 0; i < expr->captures.count; i++) {
        rewrite_type(mono,
                     ((FreyaCapture *)freya_vec_get(&expr->captures, i))->type,
                     file);
    }
    for (i = 0; i < expr->type_args.count; i++) {
        rewrite_type(mono, *(FreyaType **)freya_vec_get(&expr->type_args, i),
                     file);
    }
    rewrite_expr(mono, expr->left, file);
    rewrite_expr(mono, expr->right, file);
    for (i = 0; i < expr->args.count; i++) {
        rewrite_expr(mono, *(FreyaExpr **)freya_vec_get(&expr->args, i),
                     file);
    }
    for (i = 0; i < expr->fields.count; i++) {
        rewrite_expr(mono,
                     ((FreyaFieldInit *)freya_vec_get(&expr->fields, i))
                         ->value,
                     file);
    }
    for (i = 0; i < expr->arms.count; i++) {
        FreyaMatchArm *arm =
            (FreyaMatchArm *)freya_vec_get(&expr->arms, i);
        rewrite_expr(mono, arm->guard, file);
        rewrite_expr(mono, arm->value, file);
    }
    if (expr->kind == FREYA_EXPR_ENUM_VARIANT &&
        expr->resolved_name != NULL) {
        size_t index = 0;
        const FreyaEnumDecl *decl =
            find_enum_decl(mono, expr->resolved_name, &index);
        if (decl != NULL && decl->type_params.count > 0 &&
            expr->type_args.count == decl->type_params.count) {
            expr->resolved_name = request_instantiation(
                mono, 2, index, decl->name, &expr->type_args, expr->span,
                file);
            expr->type_args.count = 0;
            expr->module_alias = NULL;
        }
    }
    if (expr->kind == FREYA_EXPR_METHOD_CALL &&
        expr->resolved_name != NULL && expr->type_args.count > 0) {
        size_t index = 0;
        const FreyaFunction *decl =
            find_function_decl(mono, expr->resolved_name, &index);
        if (decl != NULL && decl->type_params.count > 0 &&
            expr->type_args.count == decl->type_params.count) {
            expr->resolved_name = request_instantiation(
                mono, 0, index, decl->name, &expr->type_args, expr->span,
                file);
            expr->type_args.count = 0;
        }
    }
    if ((expr->kind == FREYA_EXPR_BINARY ||
         expr->kind == FREYA_EXPR_UNARY) &&
        expr->resolved_name != NULL && expr->type_args.count > 0) {
        size_t index = 0;
        const FreyaFunction *decl =
            find_function_decl(mono, expr->resolved_name, &index);
        if (decl != NULL && decl->type_params.count > 0 &&
            expr->type_args.count == decl->type_params.count) {
            expr->resolved_name = request_instantiation(
                mono, 0, index, decl->name, &expr->type_args, expr->span,
                file);
            expr->type_args.count = 0;
        }
    }
    if (expr->kind == FREYA_EXPR_CALL && expr->left != NULL &&
        expr->left->kind == FREYA_EXPR_NAME) {
        size_t index = 0;
        const FreyaFunction *decl =
            find_function_decl(mono, expr->left->text, &index);
        if (decl != NULL && decl->type_params.count > 0 &&
            expr->type_args.count == decl->type_params.count) {
            expr->left->text = request_instantiation(
                mono, 0, index, decl->name, &expr->type_args, expr->span,
                file);
            expr->type_args.count = 0;
            expr->module_alias = NULL;
        }
    }
    if (expr->kind == FREYA_EXPR_LAMBDA && expr->resolved_name == NULL) {
        FreyaFunction function = *expr->lambda;
        char buffer[64];
        function.captures = expr->captures;
        function.file = file;
        snprintf(buffer, sizeof buffer, "<lambda#%zu>", mono->lambda_count++);
        function.name = freya_arena_strdup(mono->arena, buffer);
        expr->resolved_name = function.name;
        FREYA_VEC_PUSH(mono->arena, &mono->pending_lambdas, FreyaFunction,
                       function);
    }
    if (expr->kind == FREYA_EXPR_FUNCTION_REF && expr->type_args.count > 0) {
        size_t index = 0;
        const FreyaFunction *decl =
            find_function_decl(mono, expr->text, &index);
        if (decl != NULL && decl->type_params.count > 0 &&
            expr->type_args.count == decl->type_params.count) {
            expr->resolved_name = request_instantiation(
                mono, 0, index, decl->name, &expr->type_args, expr->span,
                file);
            expr->type_args.count = 0;
            expr->module_alias = NULL;
        }
    }
    if (expr->core_method >= 0 && expr->resolved_name != NULL &&
        expr->type_args.count > 0) {
        const char *lt = strchr(expr->resolved_name, '<');
        const char *dot = strrchr(expr->resolved_name, '.');
        if (lt != NULL && dot != NULL && dot > lt) {
            size_t k;
            for (k = 0; k < mono->program->functions.count; k++) {
                const FreyaFunction *decl =
                    (const FreyaFunction *)freya_vec_get(
                        &mono->program->functions, k);
                const char *decl_lt = strchr(decl->name, '<');
                const char *decl_dot = strrchr(decl->name, '.');
                if (decl_lt == NULL || decl_dot == NULL ||
                    decl->type_params.count != expr->type_args.count) {
                    continue;
                }
                if ((size_t)(decl_lt - decl->name) !=
                        (size_t)(lt - expr->resolved_name) ||
                    strncmp(decl->name, expr->resolved_name,
                            (size_t)(lt - expr->resolved_name)) != 0 ||
                    strcmp(decl_dot, dot) != 0) {
                    continue;
                }
                expr->resolved_name = request_instantiation(
                    mono, 0, k, decl->name, &expr->type_args, expr->span,
                    file);
                expr->type_args.count = 0;
                break;
            }
        }
    }
    if (expr->kind == FREYA_EXPR_STRUCT_LITERAL) {
        size_t index = 0;
        const FreyaStructDecl *decl =
            find_struct_decl(mono, expr->text, &index);
        if (decl != NULL && decl->type_params.count > 0 &&
            expr->type_args.count == decl->type_params.count) {
            expr->text = request_instantiation(
                mono, 1, index, decl->name, &expr->type_args, expr->span,
                file);
            expr->type_args.count = 0;
            expr->module_alias = NULL;
        }
    }
}

static void rewrite_stmt(Mono *mono, FreyaStmt *stmt, const char *file) {
    size_t i;
    size_t j;
    if (stmt->trait_name != NULL && stmt->kind == FREYA_STMT_FOR &&
        stmt->expr != NULL) {
        if (stmt->expr->type != NULL &&
            stmt->expr->type->kind == FREYA_TYPE_DYN) {
            int slot = dyn_method_slot(mono,
                                       stmt->expr->type->struct_name,
                                       "Iterator", "next", NULL);
            stmt->iterable_kind = FREYA_ITERABLE_DYN;
            stmt->dyn_slot = slot >= 0 ? (size_t)slot : 0;
            stmt->type_args.count = 0;
        } else {
            resolve_trait_dispatch(mono, stmt->trait_name, "next",
                                   stmt->expr->type,
                                   &stmt->resolved_name,
                                   &stmt->type_args);
        }
    }
    if (stmt->trait_name != NULL && stmt->kind == FREYA_STMT_ASSIGN &&
        stmt->target != NULL) {
        resolve_trait_dispatch(mono, stmt->trait_name,
                               operator_method_name(stmt->op),
                               stmt->target->type, &stmt->resolved_name,
                               &stmt->type_args);
    }
    rewrite_type(mono, stmt->declared, file);
    for (i = 0; i < stmt->bindings.count; i++) {
        rewrite_type(mono,
                     ((FreyaBinding *)freya_vec_get(&stmt->bindings, i))
                         ->type,
                     file);
    }
    if (stmt->iterable_kind == FREYA_ITERABLE_ADAPTER &&
        stmt->declared != NULL) {
        size_t index = 0;
        const FreyaEnumDecl *decl = find_enum_decl(mono, "Option", &index);
        if (decl != NULL) {
            FreyaVec args;
            freya_vec_init(&args, sizeof(FreyaType *));
            FREYA_VEC_PUSH(mono->arena, &args, FreyaType *, stmt->declared);
            request_instantiation(mono, 2, index, decl->name, &args,
                                  stmt->span, file);
        }
    }
    rewrite_expr(mono, stmt->expr, file);
    rewrite_expr(mono, stmt->target, file);
    rewrite_expr(mono, stmt->range_end, file);
    for (i = 0; i < stmt->branches.count; i++) {
        FreyaBranch *branch =
            (FreyaBranch *)freya_vec_get(&stmt->branches, i);
        rewrite_expr(mono, branch->condition, file);
        for (j = 0; j < branch->body.count; j++) {
            rewrite_stmt(mono,
                         *(FreyaStmt **)freya_vec_get(&branch->body, j),
                         file);
        }
    }
    for (i = 0; i < stmt->body.count; i++) {
        rewrite_stmt(mono, *(FreyaStmt **)freya_vec_get(&stmt->body, i),
                     file);
    }
    for (i = 0; i < stmt->arms.count; i++) {
        FreyaMatchArm *arm =
            (FreyaMatchArm *)freya_vec_get(&stmt->arms, i);
        rewrite_expr(mono, arm->guard, file);
        for (j = 0; j < arm->body.count; j++) {
            rewrite_stmt(mono,
                         *(FreyaStmt **)freya_vec_get(&arm->body, j),
                         file);
        }
    }
    for (i = 0; i < stmt->select_arms.count; i++) {
        FreyaSelectArm *arm =
            (FreyaSelectArm *)freya_vec_get(&stmt->select_arms, i);
        rewrite_type(mono, arm->binding_type, file);
        rewrite_expr(mono, arm->channel, file);
        rewrite_expr(mono, arm->value, file);
        for (j = 0; j < arm->body.count; j++) {
            rewrite_stmt(mono,
                         *(FreyaStmt **)freya_vec_get(&arm->body, j),
                         file);
        }
    }
    if (stmt->resolved_name != NULL &&
        stmt->type_args.count > 0) {
        /* Generic iterator: the resolved name carries the receiver
           instantiation (Repeat<string>.next) while the declaration
           is Repeat<T>.next; instantiate it from the type args. */
        const char *lt = strchr(stmt->resolved_name, '<');
        const char *dot = strrchr(stmt->resolved_name, '.');
        if (lt != NULL && dot != NULL && dot > lt) {
            size_t k;
            for (k = 0; k < mono->program->functions.count; k++) {
                const FreyaFunction *decl =
                    (const FreyaFunction *)freya_vec_get(
                        &mono->program->functions, k);
                const char *decl_lt = strchr(decl->name, '<');
                const char *decl_dot = strrchr(decl->name, '.');
                if (decl_lt == NULL || decl_dot == NULL ||
                    decl->type_params.count !=
                        stmt->type_args.count) {
                    continue;
                }
                if ((size_t)(decl_lt - decl->name) !=
                        (size_t)(lt - stmt->resolved_name) ||
                    strncmp(decl->name, stmt->resolved_name,
                            (size_t)(lt - stmt->resolved_name)) !=
                        0 ||
                    strcmp(decl_dot, dot) != 0) {
                    continue;
                }
                stmt->resolved_name = request_instantiation(
                    mono, 0, k, decl->name, &stmt->type_args,
                    stmt->span, file);
                stmt->type_args.count = 0;
                break;
            }
        }
    }
}

static void rewrite_function(Mono *mono, FreyaFunction *function) {
    size_t i;
    rewrite_type(mono, function->return_type, function->file);
    for (i = 0; i < function->params.count; i++) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&function->params, i);
        rewrite_type(mono, param->type, function->file);
        rewrite_expr(mono, param->default_value, function->file);
    }
    for (i = 0; i < function->body.count; i++) {
        rewrite_stmt(mono,
                     *(FreyaStmt **)freya_vec_get(&function->body, i),
                     function->file);
    }
}

static void rewrite_enum(Mono *mono, FreyaEnumDecl *decl) {
    size_t i;
    for (i = 0; i < decl->variants.count; i++) {
        rewrite_type(mono,
                     ((FreyaEnumVariant *)freya_vec_get(&decl->variants,
                                                        i))
                         ->payload,
                     decl->file);
    }
}

static void rewrite_struct(Mono *mono, FreyaStructDecl *decl) {
    size_t i;
    for (i = 0; i < decl->fields.count; i++) {
        rewrite_type(mono,
                     ((FreyaStructField *)freya_vec_get(&decl->fields, i))
                         ->type,
                     decl->file);
    }
}

int freya_monomorphize(FreyaArena *arena, FreyaProgram *program,
                       FreyaDiagList *diags) {
    Mono mono;
    size_t i;
    size_t queue_pos = 0;
    size_t write;
    mono.arena = arena;
    mono.program = program;
    mono.diags = diags;
    mono.failed = 0;
    freya_vec_init(&mono.queue, sizeof(Request));
    freya_vec_init(&mono.requested, sizeof(const char *));
    freya_vec_init(&mono.pending_lambdas, sizeof(FreyaFunction));
    mono.lambda_count = 0;

    mono.impls = program->impls;
    /* Lower impl methods to ordinary functions named
       Receiver.method (inherent) or Receiver.Trait.method (trait),
       with impl type parameters prepended to the method type
       parameters. The checker has already validated self, trait
       signatures, and duplicate methods. Trait default methods the
       impl does not override are synthesized per impl. */
    for (i = 0; i < program->impls.count; i++) {
        FreyaImplDecl *impl =
            (FreyaImplDecl *)freya_vec_get(&program->impls, i);
        size_t j;
        for (j = 0; j < impl->methods.count; j++) {
            FreyaFunction *method =
                (FreyaFunction *)freya_vec_get(&impl->methods, j);
            FreyaFunction lowered = *method;
            FreyaVec params;
            char receiver_name[512];
            char buffer[768];
            size_t k;
            freya_vec_init(&params, sizeof(FreyaTypeParam));
            for (k = 0; k < impl->type_params.count; k++) {
                FREYA_VEC_PUSH(arena, &params, FreyaTypeParam,
                               *(FreyaTypeParam *)freya_vec_get(
                                   &impl->type_params, k));
            }
            for (k = 0; k < method->type_params.count; k++) {
                FREYA_VEC_PUSH(arena, &params, FreyaTypeParam,
                               *(FreyaTypeParam *)freya_vec_get(
                                   &method->type_params, k));
            }
            lowered.type_params = params;
            lowered.is_method = 1;
            freya_type_mangled_name(impl->receiver, receiver_name,
                                    sizeof receiver_name);
            if (impl->trait_name != NULL) {
                snprintf(buffer, sizeof buffer, "%s.%s.%s",
                         receiver_name, impl->trait_name, method->name);
            } else {
                snprintf(buffer, sizeof buffer, "%s.%s", receiver_name,
                         method->name);
            }
            lowered.name = freya_arena_strdup(arena, buffer);
            if (lowered.file == NULL) {
                lowered.file = impl->file;
            }
            FREYA_VEC_PUSH(arena, &program->functions, FreyaFunction,
                           lowered);
        }
        if (impl->trait_name != NULL) {
            const FreyaTraitDecl *trait = NULL;
            size_t t;
            for (t = 0; t < program->traits.count; t++) {
                const FreyaTraitDecl *candidate =
                    (const FreyaTraitDecl *)freya_vec_get(
                        &program->traits, t);
                if (strcmp(candidate->name, impl->trait_name) == 0) {
                    trait = candidate;
                }
            }
            if (trait != NULL) {
                for (t = 0; t < trait->methods.count; t++) {
                    const FreyaFunction *method =
                        (const FreyaFunction *)freya_vec_get(
                            &trait->methods, t);
                    FreyaFunction lowered;
                    FreyaVec names;
                    FreyaVec args;
                    FreyaTypeParam self_param;
                    char receiver_name[512];
                    char buffer[768];
                    size_t k;
                    int provided = 0;
                    if (!method->has_body) {
                        continue;
                    }
                    for (k = 0; k < impl->methods.count; k++) {
                        const FreyaFunction *candidate =
                            (const FreyaFunction *)freya_vec_get(
                                &impl->methods, k);
                        if (strcmp(candidate->name, method->name) == 0) {
                            provided = 1;
                        }
                    }
                    if (provided) {
                        continue;
                    }
                    freya_vec_init(&names, sizeof(FreyaTypeParam));
                    freya_vec_init(&args, sizeof(FreyaType *));
                    memset(&self_param, 0, sizeof self_param);
                    self_param.name = "Self";
                    freya_vec_init(&self_param.bounds,
                                   sizeof(FreyaBound));
                    FREYA_VEC_PUSH(arena, &names, FreyaTypeParam,
                                   self_param);
                    FREYA_VEC_PUSH(arena, &args, FreyaType *,
                                   impl->receiver);
                    for (k = 0; k < trait->type_params.count &&
                                k < impl->trait_args.count;
                         k++) {
                        FREYA_VEC_PUSH(
                            arena, &names, FreyaTypeParam,
                            *(FreyaTypeParam *)freya_vec_get(
                                &trait->type_params, k));
                        FREYA_VEC_PUSH(
                            arena, &args, FreyaType *,
                            *(FreyaType **)freya_vec_get(
                                &impl->trait_args, k));
                    }
                    memset(&lowered, 0, sizeof lowered);
                    lowered.span = method->span;
                    lowered.is_pub = 1;
                    lowered.is_method = 1;
                    lowered.has_body = 1;
                    lowered.file = impl->file;
                    lowered.type_params = impl->type_params;
                    freya_vec_init(&lowered.params, sizeof(FreyaParam));
                    freya_vec_init(&lowered.captures,
                                   sizeof(FreyaCapture));
                    freya_vec_init(&lowered.body, sizeof(FreyaStmt *));
                    lowered.return_type = clone_type(
                        &mono, method->return_type, &names, &args);
                    for (k = 0; k < method->params.count; k++) {
                        FreyaParam param = *(FreyaParam *)freya_vec_get(
                            &method->params, k);
                        param.type =
                            clone_type(&mono, param.type, &names, &args);
                        param.default_value = NULL;
                        FREYA_VEC_PUSH(arena, &lowered.params,
                                       FreyaParam, param);
                    }
                    for (k = 0; k < method->body.count; k++) {
                        FreyaStmt *stmt = clone_stmt(
                            &mono,
                            *(FreyaStmt **)freya_vec_get(&method->body,
                                                         k),
                            &names, &args);
                        FREYA_VEC_PUSH(arena, &lowered.body,
                                       FreyaStmt *, stmt);
                    }
                    freya_type_mangled_name(impl->receiver,
                                            receiver_name,
                                            sizeof receiver_name);
                    snprintf(buffer, sizeof buffer, "%s.%s.%s",
                             receiver_name, impl->trait_name,
                             method->name);
                    lowered.name = freya_arena_strdup(arena, buffer);
                    FREYA_VEC_PUSH(arena, &program->functions,
                                   FreyaFunction, lowered);
                }
            }
        }
    }
    program->impls.count = 0;

    /* Rewrite concrete declarations; generic declarations are only
       instantiated through clones. Indices stay valid because
       rewriting only queues requests, it never appends. */
    for (i = 0; i < program->structs.count; i++) {
        FreyaStructDecl *decl =
            (FreyaStructDecl *)freya_vec_get(&program->structs, i);
        if (decl->type_params.count == 0) {
            rewrite_struct(&mono, decl);
        }
    }
    for (i = 0; i < program->enums.count; i++) {
        FreyaEnumDecl *decl =
            (FreyaEnumDecl *)freya_vec_get(&program->enums, i);
        if (decl->type_params.count == 0) {
            rewrite_enum(&mono, decl);
        }
    }
    for (i = 0; i < program->functions.count; i++) {
        FreyaFunction *function =
            (FreyaFunction *)freya_vec_get(&program->functions, i);
        if (function->type_params.count == 0) {
            rewrite_function(&mono, function);
        }
    }

    {
    size_t pending_pos = 0;
    while ((queue_pos < mono.queue.count ||
            pending_pos < mono.pending_lambdas.count) && !mono.failed) {
        if (queue_pos >= mono.queue.count) {
            FreyaFunction function = *(FreyaFunction *)freya_vec_get(
                &mono.pending_lambdas, pending_pos++);
            size_t index;
            FREYA_VEC_PUSH(arena, &program->functions, FreyaFunction,
                           function);
            index = program->functions.count - 1;
            rewrite_function(&mono, &function);
            *(FreyaFunction *)freya_vec_get(&program->functions, index) =
                function;
            continue;
        }
        {
        Request request =
            *(Request *)freya_vec_get(&mono.queue, queue_pos++);
        if (request.kind == 2) {
            const FreyaEnumDecl *decl =
                (const FreyaEnumDecl *)freya_vec_get(&program->enums,
                                                     request.decl_index);
            FreyaEnumDecl clone;
            size_t clone_index;
            memset(&clone, 0, sizeof clone);
            clone.name = request.mangled;
            clone.span = decl->span;
            clone.is_pub = 1;
            clone.file = decl->file;
            freya_vec_init(&clone.type_params, sizeof(FreyaTypeParam));
            freya_vec_init(&clone.variants, sizeof(FreyaEnumVariant));
            for (i = 0; i < decl->variants.count; i++) {
                const FreyaEnumVariant *variant =
                    (const FreyaEnumVariant *)freya_vec_get(
                        &decl->variants, i);
                FreyaEnumVariant copy = *variant;
                if (variant->payload != NULL) {
                    copy.payload = clone_type(&mono, variant->payload,
                                              &decl->type_params,
                                              &request.args);
                }
                FREYA_VEC_PUSH(arena, &clone.variants, FreyaEnumVariant,
                               copy);
            }
            FREYA_VEC_PUSH(arena, &program->enums, FreyaEnumDecl, clone);
            clone_index = program->enums.count - 1;
            rewrite_enum(&mono, (FreyaEnumDecl *)freya_vec_get(
                                    &program->enums, clone_index));
        } else if (request.kind == 1) {
            const FreyaStructDecl *decl =
                (const FreyaStructDecl *)freya_vec_get(&program->structs,
                                                       request.decl_index);
            FreyaStructDecl clone;
            size_t clone_index;
            memset(&clone, 0, sizeof clone);
            clone.name = request.mangled;
            clone.span = decl->span;
            clone.is_pub = 1;
            clone.file = decl->file;
            freya_vec_init(&clone.type_params, sizeof(FreyaTypeParam));
            freya_vec_init(&clone.fields, sizeof(FreyaStructField));
            for (i = 0; i < decl->fields.count; i++) {
                const FreyaStructField *field =
                    (const FreyaStructField *)freya_vec_get(&decl->fields,
                                                            i);
                FreyaStructField copy = *field;
                copy.type = clone_type(&mono, field->type,
                                       &decl->type_params, &request.args);
                FREYA_VEC_PUSH(arena, &clone.fields, FreyaStructField,
                               copy);
            }
            FREYA_VEC_PUSH(arena, &program->structs, FreyaStructDecl,
                           clone);
            clone_index = program->structs.count - 1;
            rewrite_struct(&mono, (FreyaStructDecl *)freya_vec_get(
                                      &program->structs, clone_index));
        } else {
            const FreyaFunction *decl =
                (const FreyaFunction *)freya_vec_get(
                    &program->functions, request.decl_index);
            FreyaFunction clone;
            size_t clone_index;
            memset(&clone, 0, sizeof clone);
            clone.name = request.mangled;
            clone.span = decl->span;
            clone.is_pub = 1;
            clone.file = decl->file;
            clone.is_method = decl->is_method;
            clone.is_lambda = decl->is_lambda;
            clone.is_generator = decl->is_generator;
            clone.is_async = decl->is_async;
            clone.has_body = decl->has_body;
            clone.annotations = decl->annotations;
            freya_vec_init(&clone.type_params, sizeof(FreyaTypeParam));
            freya_vec_init(&clone.params, sizeof(FreyaParam));
            freya_vec_init(&clone.captures, sizeof(FreyaCapture));
            for (i = 0; i < decl->captures.count; i++) {
                FreyaCapture capture =
                    *(FreyaCapture *)freya_vec_get(&decl->captures, i);
                capture.type = clone_type(&mono, capture.type,
                                          &decl->type_params, &request.args);
                FREYA_VEC_PUSH(arena, &clone.captures, FreyaCapture, capture);
            }
            freya_vec_init(&clone.body, sizeof(FreyaStmt *));
            clone.return_type = clone_type(&mono, decl->return_type,
                                           &decl->type_params,
                                           &request.args);
            for (i = 0; i < decl->params.count; i++) {
                const FreyaParam *param =
                    (const FreyaParam *)freya_vec_get(&decl->params, i);
                FreyaParam copy = *param;
                copy.type = clone_type(&mono, param->type,
                                       &decl->type_params, &request.args);
                if (copy.default_value != NULL) {
                    copy.default_value = clone_expr(
                        &mono, copy.default_value, &decl->type_params,
                        &request.args);
                }
                FREYA_VEC_PUSH(arena, &clone.params, FreyaParam, copy);
            }
            for (i = 0; i < decl->body.count; i++) {
                FreyaStmt *stmt = clone_stmt(
                    &mono,
                    *(FreyaStmt **)freya_vec_get(&decl->body, i),
                    &decl->type_params, &request.args);
                FREYA_VEC_PUSH(arena, &clone.body, FreyaStmt *, stmt);
            }
            FREYA_VEC_PUSH(arena, &program->functions, FreyaFunction,
                           clone);
            clone_index = program->functions.count - 1;
            rewrite_function(&mono, (FreyaFunction *)freya_vec_get(
                                        &program->functions, clone_index));
        }
        }
    }
    }
    if (mono.failed) {
        return 0;
    }

    /* Remove generic declarations. */
    write = 0;
    for (i = 0; i < program->functions.count; i++) {
        FreyaFunction *function =
            (FreyaFunction *)freya_vec_get(&program->functions, i);
        if (function->type_params.count == 0) {
            if (write != i) {
                *(FreyaFunction *)freya_vec_get(&program->functions,
                                                write) = *function;
            }
            write++;
        }
    }
    program->functions.count = write;
    write = 0;
    for (i = 0; i < program->structs.count; i++) {
        FreyaStructDecl *decl =
            (FreyaStructDecl *)freya_vec_get(&program->structs, i);
        if (decl->type_params.count == 0) {
            if (write != i) {
                *(FreyaStructDecl *)freya_vec_get(&program->structs,
                                                  write) = *decl;
            }
            write++;
        }
    }
    program->structs.count = write;
    write = 0;
    for (i = 0; i < program->enums.count; i++) {
        FreyaEnumDecl *decl =
            (FreyaEnumDecl *)freya_vec_get(&program->enums, i);
        if (decl->type_params.count == 0) {
            if (write != i) {
                *(FreyaEnumDecl *)freya_vec_get(&program->enums, write) =
                    *decl;
            }
            write++;
        }
    }
    program->enums.count = write;
    return 1;
}
