#include "compiler/monomorphize.h"

#include <string.h>

#define FREYA_MAX_INSTANTIATIONS 512
#define FREYA_MAX_TYPE_DEPTH 32

typedef struct {
    int is_struct;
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
    int failed;
} Mono;

static void mono_error(Mono *mono, FreyaSpan span, const char *file,
                       const char *message) {
    if (!mono->failed) {
        mono->diags->current_file = file;
        freya_diag_add(mono->arena, mono->diags, span, "%s", message);
        mono->diags->current_file = NULL;
    }
    mono->failed = 1;
}

static size_t type_depth(const FreyaType *type) {
    size_t deepest = 0;
    size_t i;
    if (type->kind == FREYA_TYPE_ARRAY) {
        return 1 + type_depth(type->elem);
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
    if (type->kind == FREYA_TYPE_STRUCT && type->struct_name != NULL) {
        size_t nested = 0;
        size_t j;
        for (j = 0; type->struct_name[j] != '\0'; j++) {
            if (type->struct_name[j] == '<') {
                nested++;
            }
        }
        if (nested > deepest) {
            deepest = nested;
        }
    }
    return 1 + deepest;
}

static void append_text(Mono *mono, FreyaVec *buffer, const char *text) {
    size_t i;
    for (i = 0; text[i] != '\0'; i++) {
        FREYA_VEC_PUSH(mono->arena, buffer, char, text[i]);
    }
}

static void append_type_name(Mono *mono, FreyaVec *buffer,
                             const FreyaType *type) {
    size_t i;
    switch (type->kind) {
    case FREYA_TYPE_VOID: append_text(mono, buffer, "void"); return;
    case FREYA_TYPE_INT: append_text(mono, buffer, "int"); return;
    case FREYA_TYPE_FLOAT: append_text(mono, buffer, "float"); return;
    case FREYA_TYPE_BOOL: append_text(mono, buffer, "bool"); return;
    case FREYA_TYPE_STRING: append_text(mono, buffer, "string"); return;
    case FREYA_TYPE_ARRAY:
        append_type_name(mono, buffer, type->elem);
        append_text(mono, buffer, "[]");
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

static const char *request_instantiation(Mono *mono, int is_struct,
                                         size_t decl_index,
                                         const char *base,
                                         const FreyaVec *args,
                                         FreyaSpan span, const char *file) {
    const char *mangled = mangle(mono, base, args);
    size_t i;
    for (i = 0; i < args->count; i++) {
        if (type_depth(*(FreyaType *const *)freya_vec_get(args, i)) >
            FREYA_MAX_TYPE_DEPTH) {
            mono_error(mono, span, file,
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
        mono_error(mono, span, file,
                   "too many generic instantiations (limit 512); "
                   "recursive generic expansion is not allowed");
        return mangled;
    }
    {
        Request request;
        request.is_struct = is_struct;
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
    if (type->elem != NULL) {
        result->elem = clone_type(mono, type->elem, params, args);
    }
    for (i = 0; i < type->type_args.count; i++) {
        FreyaType *arg = clone_type(
            mono, *(FreyaType **)freya_vec_get(&type->type_args, i), params,
            args);
        FREYA_VEC_PUSH(mono->arena, &result->type_args, FreyaType *, arg);
    }
    return result;
}

static FreyaExpr *clone_expr(Mono *mono, const FreyaExpr *expr,
                             const FreyaVec *params, const FreyaVec *args);
static FreyaStmt *clone_stmt(Mono *mono, const FreyaStmt *stmt,
                             const FreyaVec *params, const FreyaVec *args);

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
    if (type->kind != FREYA_TYPE_STRUCT || type->struct_name == NULL) {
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

static void rewrite_expr(Mono *mono, FreyaExpr *expr, const char *file) {
    size_t i;
    if (expr == NULL) {
        return;
    }
    rewrite_type(mono, expr->type, file);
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
    rewrite_type(mono, stmt->declared, file);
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
}

static void rewrite_function(Mono *mono, FreyaFunction *function) {
    size_t i;
    rewrite_type(mono, function->return_type, function->file);
    for (i = 0; i < function->params.count; i++) {
        rewrite_type(mono,
                     ((FreyaParam *)freya_vec_get(&function->params, i))
                         ->type,
                     function->file);
    }
    for (i = 0; i < function->body.count; i++) {
        rewrite_stmt(mono,
                     *(FreyaStmt **)freya_vec_get(&function->body, i),
                     function->file);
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
    for (i = 0; i < program->functions.count; i++) {
        FreyaFunction *function =
            (FreyaFunction *)freya_vec_get(&program->functions, i);
        if (function->type_params.count == 0) {
            rewrite_function(&mono, function);
        }
    }

    while (queue_pos < mono.queue.count && !mono.failed) {
        Request request =
            *(Request *)freya_vec_get(&mono.queue, queue_pos++);
        if (request.is_struct) {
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
            freya_vec_init(&clone.type_params, sizeof(FreyaTypeParam));
            freya_vec_init(&clone.params, sizeof(FreyaParam));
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
    return 1;
}
