#include "compiler/monomorphize_internal.h"

#include <stdio.h>
#include <string.h>

#define FREYA_MAX_INSTANTIATIONS 512
#define FREYA_MAX_TYPE_DEPTH 32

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
    /* A mangled instantiation name such as Box OF Box OF integer carries its
       nesting in the name itself. */
    if ((type->kind == FREYA_TYPE_STRUCT ||
         type->kind == FREYA_TYPE_ENUM) &&
        type->struct_name != NULL) {
        size_t nested = 0;
        const char *at = type->struct_name;
        while ((at = strstr(at, " OF ")) != NULL) {
            nested++;
            at += 4;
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
    case FREYA_TYPE_INTEGER: append_text(mono, buffer, "integer"); return;
    case FREYA_TYPE_FLOAT: append_text(mono, buffer, "float"); return;
    case FREYA_TYPE_I32: append_text(mono, buffer, "i32"); return;
    case FREYA_TYPE_U32: append_text(mono, buffer, "u32"); return;
    case FREYA_TYPE_U64: append_text(mono, buffer, "u64"); return;
    case FREYA_TYPE_F32: append_text(mono, buffer, "f32"); return;
    case FREYA_TYPE_CHARACTER: append_text(mono, buffer, "character"); return;
    case FREYA_TYPE_BOOLEAN: append_text(mono, buffer, "boolean"); return;
    case FREYA_TYPE_STRING: append_text(mono, buffer, "string"); return;
    case FREYA_TYPE_RANGE: append_text(mono, buffer, "range"); return;
    case FREYA_TYPE_ARRAY:
        if (type->is_shared) append_text(mono, buffer, "SHARED ");
        append_text(mono, buffer, "ARRAY OF ");
        append_type_name(mono, buffer, type->elem);
        return;
    case FREYA_TYPE_ITERATOR:
        append_text(mono, buffer, "Iterator OF ");
        append_type_name(mono, buffer, type->elem);
        append_text(mono, buffer, "");
        return;
    case FREYA_TYPE_DYNAMIC:
        append_text(mono, buffer, "SHARED DYNAMIC ");
        if (type->module_alias != NULL) {
            append_text(mono, buffer, type->module_alias);
            append_text(mono, buffer, ".");
        }
        append_text(mono, buffer,
                    type->struct_name == NULL ? "?"
                                              : type->struct_name);
        if (type->type_args.count > 0) {
            append_text(mono, buffer, " OF ");
            for (i = 0; i < type->type_args.count; i++) {
                if (i > 0) append_text(mono, buffer, " AND ");
                append_type_name(
                    mono, buffer,
                    *(FreyaType *const *)freya_vec_get(
                        &type->type_args, i));
            }
            append_text(mono, buffer, "");
        }
        append_text(mono, buffer, "");
        return;
    case FREYA_TYPE_MAP:
    case FREYA_TYPE_SET:
        if (type->is_shared) append_text(mono, buffer, "SHARED ");
        append_text(mono, buffer,
                    type->kind == FREYA_TYPE_MAP ? "Map OF " : "Set OF ");
        for (i = 0; i < type->type_args.count; i++) {
            if (i > 0) {
                append_text(mono, buffer,
                            i == 1 && type->kind == FREYA_TYPE_MAP
                                ? " TO "
                                : " AND ");
            }
            append_type_name(
                mono, buffer,
                *(FreyaType *const *)freya_vec_get(&type->type_args, i));
        }
        return;
    case FREYA_TYPE_TUPLE:
        append_text(mono, buffer, "(");
        for (i = 0; i < type->params.count; i++) {
            if (i > 0) append_text(mono, buffer, " AND ");
            append_type_name(mono, buffer,
                *(FreyaType *const *)freya_vec_get(&type->params, i));
        }
        if (type->params.count == 1) append_text(mono, buffer, ",");
        append_text(mono, buffer, ")");
        return;
    case FREYA_TYPE_FUNCTION:
        append_text(mono, buffer, "Function(IMMUTABLE VALUE ");
        for (i = 0; i < type->params.count; i++) {
            if (i > 0) append_text(mono, buffer, " AND ");
            append_type_name(mono, buffer,
                *(FreyaType *const *)freya_vec_get(&type->params, i));
        }
        append_text(mono, buffer, ") RETURNS IMMUTABLE VALUE ");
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
            append_text(mono, buffer, " OF ");
            for (i = 0; i < type->type_args.count; i++) {
                if (i > 0) {
                    append_text(mono, buffer, " AND ");
                }
                append_type_name(
                    mono, buffer,
                    *(FreyaType *const *)freya_vec_get(&type->type_args,
                                                       i));
            }
            append_text(mono, buffer, "");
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
    append_text(mono, &buffer, " OF ");
    for (i = 0; i < args->count; i++) {
        if (i > 0) {
            append_text(mono, &buffer, " AND ");
        }
        append_type_name(mono, &buffer,
                         *(FreyaType *const *)freya_vec_get(args, i));
    }
    append_text(mono, &buffer, "");
    FREYA_VEC_PUSH(mono->arena, &buffer, char, '\0');
    return (const char *)buffer.items;
}

const FreyaFunction *freya_mono_find_function_decl(Mono *mono, const char *name,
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

const FreyaStructDecl *freya_mono_find_struct_decl(Mono *mono, const char *name,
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

const FreyaEnumDecl *freya_mono_find_enum_decl(Mono *mono, const char *name,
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

const char *freya_mono_request_instantiation(Mono *mono, int kind,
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
                       "generic instantiation is nested too deeply (limit 32); recursive generic expansion is not allowed");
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

    mono.implement_blocks = program->implement_blocks;
    /* Lower implement methods to ordinary functions named
       Receiver.method (inherent) or Receiver.Trait.method (trait),
       with implement type parameters prepended to the method type
       parameters. The checker has already validated self, trait
       signatures, and duplicate methods. Trait default methods the
       implement does not override are synthesized per implement. */
    for (i = 0; i < program->implement_blocks.count; i++) {
        FreyaImplementDecl *implement =
            (FreyaImplementDecl *)freya_vec_get(&program->implement_blocks, i);
        size_t j;
        for (j = 0; j < implement->methods.count; j++) {
            FreyaFunction *method =
                (FreyaFunction *)freya_vec_get(&implement->methods, j);
            FreyaFunction lowered = *method;
            FreyaVec params;
            char receiver_name[512];
            char buffer[1536];
            size_t k;
            freya_vec_init(&params, sizeof(FreyaTypeParam));
            for (k = 0; k < implement->type_params.count; k++) {
                FREYA_VEC_PUSH(arena, &params, FreyaTypeParam,
                               *(FreyaTypeParam *)freya_vec_get(
                                   &implement->type_params, k));
            }
            for (k = 0; k < method->type_params.count; k++) {
                FREYA_VEC_PUSH(arena, &params, FreyaTypeParam,
                               *(FreyaTypeParam *)freya_vec_get(
                                   &method->type_params, k));
            }
            lowered.type_params = params;
            lowered.is_method = 1;
            freya_type_mangled_name(implement->receiver, receiver_name,
                                    sizeof receiver_name);
            if (implement->trait_name != NULL &&
                implement->trait_args.count == 1 &&
                strcmp(method->name, "convert") == 0) {
                /* Convert OF Target: one receiver may convert to
                   several targets, so the target is part of the
                   lowered name. */
                char target_name[512];
                freya_type_mangled_name(
                    *(FreyaType **)freya_vec_get(
                        &implement->trait_args, 0),
                    target_name, sizeof target_name);
                snprintf(buffer, sizeof buffer, "%s.%s.convert OF %s",
                         receiver_name, implement->trait_name,
                         target_name);
            } else if (implement->trait_name != NULL) {
                snprintf(buffer, sizeof buffer, "%s.%s.%s",
                         receiver_name, implement->trait_name, method->name);
            } else {
                snprintf(buffer, sizeof buffer, "%s.%s", receiver_name,
                         method->name);
            }
            lowered.name = freya_arena_strdup(arena, buffer);
            if (lowered.file == NULL) {
                lowered.file = implement->file;
            }
            FREYA_VEC_PUSH(arena, &program->functions, FreyaFunction,
                           lowered);
        }
        if (implement->trait_name != NULL) {
            const FreyaTraitDecl *trait = NULL;
            size_t t;
            for (t = 0; t < program->traits.count; t++) {
                const FreyaTraitDecl *candidate =
                    (const FreyaTraitDecl *)freya_vec_get(
                        &program->traits, t);
                if (strcmp(candidate->name, implement->trait_name) == 0) {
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
                    char buffer[1536];
                    size_t k;
                    int provided = 0;
                    if (!method->has_body) {
                        continue;
                    }
                    for (k = 0; k < implement->methods.count; k++) {
                        const FreyaFunction *candidate =
                            (const FreyaFunction *)freya_vec_get(
                                &implement->methods, k);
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
                    self_param.name = "SELF";
                    freya_vec_init(&self_param.bounds,
                                   sizeof(FreyaBound));
                    FREYA_VEC_PUSH(arena, &names, FreyaTypeParam,
                                   self_param);
                    FREYA_VEC_PUSH(arena, &args, FreyaType *,
                                   implement->receiver);
                    for (k = 0; k < trait->type_params.count &&
                                k < implement->trait_args.count;
                         k++) {
                        FREYA_VEC_PUSH(
                            arena, &names, FreyaTypeParam,
                            *(FreyaTypeParam *)freya_vec_get(
                                &trait->type_params, k));
                        FREYA_VEC_PUSH(
                            arena, &args, FreyaType *,
                            *(FreyaType **)freya_vec_get(
                                &implement->trait_args, k));
                    }
                    memset(&lowered, 0, sizeof lowered);
                    lowered.span = method->span;
                    lowered.is_pub = 1;
                    lowered.is_method = 1;
                    lowered.has_body = 1;
                    lowered.file = implement->file;
                    lowered.type_params = implement->type_params;
                    freya_vec_init(&lowered.params, sizeof(FreyaParam));
                    freya_vec_init(&lowered.captures,
                                   sizeof(FreyaCapture));
                    freya_vec_init(&lowered.body, sizeof(FreyaStmt *));
                    lowered.return_type = freya_mono_clone_type(
                        &mono, method->return_type, &names, &args);
                    lowered.return_is_reference =
                        method->return_is_reference;
                    for (k = 0; k < method->params.count; k++) {
                        FreyaParam param = *(FreyaParam *)freya_vec_get(
                            &method->params, k);
                        param.type =
                            freya_mono_clone_type(&mono, param.type, &names, &args);
                        param.default_value = NULL;
                        FREYA_VEC_PUSH(arena, &lowered.params,
                                       FreyaParam, param);
                    }
                    for (k = 0; k < method->body.count; k++) {
                        FreyaStmt *stmt = freya_mono_clone_stmt(
                            &mono,
                            *(FreyaStmt **)freya_vec_get(&method->body,
                                                         k),
                            &names, &args);
                        FREYA_VEC_PUSH(arena, &lowered.body,
                                       FreyaStmt *, stmt);
                    }
                    freya_type_mangled_name(implement->receiver,
                                            receiver_name,
                                            sizeof receiver_name);
                    if (implement->trait_args.count == 1 &&
                        strcmp(method->name, "convert") == 0) {
                        /* Convert OF Target: the target is
                           part of the lowered name, matching
                           the implement method lowering. */
                        char target_name[512];
                        freya_type_mangled_name(
                            *(FreyaType **)freya_vec_get(
                                &implement->trait_args, 0),
                            target_name, sizeof target_name);
                        snprintf(buffer, sizeof buffer,
                                 "%s.%s.convert OF %s",
                                 receiver_name,
                                 implement->trait_name,
                                 target_name);
                    } else {
                        snprintf(buffer, sizeof buffer, "%s.%s.%s",
                                 receiver_name,
                                 implement->trait_name,
                                 method->name);
                    }
                    lowered.name = freya_arena_strdup(arena, buffer);
                    FREYA_VEC_PUSH(arena, &program->functions,
                                   FreyaFunction, lowered);
                }
            }
        }
    }
    program->implement_blocks.count = 0;

    /* Rewrite concrete declarations; generic declarations are only
       instantiated through clones. Indices stay valid because
       rewriting only queues requests, it never appends. */
    for (i = 0; i < program->structs.count; i++) {
        FreyaStructDecl *decl =
            (FreyaStructDecl *)freya_vec_get(&program->structs, i);
        if (decl->type_params.count == 0) {
            freya_mono_rewrite_struct(&mono, decl);
        }
    }
    for (i = 0; i < program->enums.count; i++) {
        FreyaEnumDecl *decl =
            (FreyaEnumDecl *)freya_vec_get(&program->enums, i);
        if (decl->type_params.count == 0) {
            freya_mono_rewrite_enum(&mono, decl);
        }
    }
    for (i = 0; i < program->functions.count; i++) {
        FreyaFunction *function =
            (FreyaFunction *)freya_vec_get(&program->functions, i);
        if (function->type_params.count == 0) {
            freya_mono_rewrite_function(&mono, function);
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
            freya_mono_rewrite_function(&mono, &function);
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
                    copy.payload = freya_mono_clone_type(&mono, variant->payload,
                                              &decl->type_params,
                                              &request.args);
                }
                FREYA_VEC_PUSH(arena, &clone.variants, FreyaEnumVariant,
                               copy);
            }
            FREYA_VEC_PUSH(arena, &program->enums, FreyaEnumDecl, clone);
            clone_index = program->enums.count - 1;
            freya_mono_rewrite_enum(&mono, (FreyaEnumDecl *)freya_vec_get(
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
            clone.representation = decl->representation;
            freya_vec_init(&clone.type_params, sizeof(FreyaTypeParam));
            freya_vec_init(&clone.fields, sizeof(FreyaStructField));
            for (i = 0; i < decl->fields.count; i++) {
                const FreyaStructField *field =
                    (const FreyaStructField *)freya_vec_get(&decl->fields,
                                                            i);
                FreyaStructField copy = *field;
                copy.type = freya_mono_clone_type(&mono, field->type,
                                       &decl->type_params, &request.args);
                copy.initializer = freya_mono_clone_expr(
                    &mono, field->initializer, &decl->type_params,
                    &request.args);
                FREYA_VEC_PUSH(arena, &clone.fields, FreyaStructField,
                               copy);
            }
            FREYA_VEC_PUSH(arena, &program->structs, FreyaStructDecl,
                           clone);
            clone_index = program->structs.count - 1;
            freya_mono_rewrite_struct(&mono, (FreyaStructDecl *)freya_vec_get(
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
                capture.type = freya_mono_clone_type(&mono, capture.type,
                                          &decl->type_params, &request.args);
                FREYA_VEC_PUSH(arena, &clone.captures, FreyaCapture, capture);
            }
            freya_vec_init(&clone.body, sizeof(FreyaStmt *));
            clone.return_type = freya_mono_clone_type(&mono, decl->return_type,
                                           &decl->type_params,
                                           &request.args);
            clone.return_is_reference = decl->return_is_reference;
            for (i = 0; i < decl->params.count; i++) {
                const FreyaParam *param =
                    (const FreyaParam *)freya_vec_get(&decl->params, i);
                FreyaParam copy = *param;
                copy.type = freya_mono_clone_type(&mono, param->type,
                                       &decl->type_params, &request.args);
                if (copy.default_value != NULL) {
                    copy.default_value = freya_mono_clone_expr(
                        &mono, copy.default_value, &decl->type_params,
                        &request.args);
                }
                FREYA_VEC_PUSH(arena, &clone.params, FreyaParam, copy);
            }
            for (i = 0; i < decl->body.count; i++) {
                FreyaStmt *stmt = freya_mono_clone_stmt(
                    &mono,
                    *(FreyaStmt **)freya_vec_get(&decl->body, i),
                    &decl->type_params, &request.args);
                FREYA_VEC_PUSH(arena, &clone.body, FreyaStmt *, stmt);
            }
            FREYA_VEC_PUSH(arena, &program->functions, FreyaFunction,
                           clone);
            clone_index = program->functions.count - 1;
            freya_mono_rewrite_function(&mono, (FreyaFunction *)freya_vec_get(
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
