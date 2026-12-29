#include "module/loader_internal.h"

/* Deep copy of a pristine parsed program, for the module
   cache: the cached parse is never mutated by a load, so
   every load copies it into its own arena and macro
   expansion, rewriting, and checking mutate the copy.
   Strings are interned into the destination arena, never
   shared with the source arena, whose lifetime the copy
   must not depend on. Checker-filled fields of a pristine
   parse are empty; the copy keeps them empty rather than
   sharing a node another phase filled, so a copy is
   indistinguishable from a fresh parse of the same text.
   Adding an AST field with a pointer in it means copying
   it here; the walks in ast.h name the other places. */

typedef void (*CopyElem)(FreyaArena *arena, void *dst,
                         const void *src);

static FreyaVec copy_vec(FreyaArena *arena, const FreyaVec *src,
                         CopyElem copy) {
    FreyaVec dst;
    size_t i;
    freya_vec_init(&dst, src->elem_size);
    if (src->count == 0) {
        return dst;
    }
    freya_vec_append(arena, &dst, src->items, src->count);
    for (i = 0; i < src->count; i++) {
        copy(arena, freya_vec_get(&dst, i),
             freya_vec_get(src, i));
    }
    return dst;
}

static const char *copy_str(FreyaArena *arena, const char *text) {
    if (text == NULL) {
        return NULL;
    }
    return freya_arena_intern(arena, text, strlen(text));
}

static const char *copy_text(FreyaArena *arena, const char *text,
                             size_t length) {
    if (text == NULL) {
        return NULL;
    }
    return freya_arena_intern(arena, text, length);
}

/* Macro token slices: token text is interned with its
   length when the lexer recorded one (string literals,
   whose bytes may contain NUL) and by its NUL terminator
   otherwise (identifiers carry no length). */
static const void *copy_tokens(FreyaArena *arena,
                               const void *tokens, size_t count) {
    FreyaToken *dst;
    size_t i;
    if (tokens == NULL || count == 0) {
        return NULL;
    }
    dst = (FreyaToken *)freya_arena_alloc(
        arena, count * sizeof *dst);
    memcpy(dst, tokens, count * sizeof *dst);
    for (i = 0; i < count; i++) {
        if (dst[i].text != NULL) {
            dst[i].text = dst[i].text_length > 0
                              ? copy_text(arena, dst[i].text,
                                          dst[i].text_length)
                              : copy_str(arena, dst[i].text);
        }
    }
    return dst;
}

static FreyaType *copy_type(FreyaArena *arena,
                            const FreyaType *src);
static FreyaExpr *copy_expr(FreyaArena *arena,
                            const FreyaExpr *src);
static FreyaStmt *copy_stmt(FreyaArena *arena,
                            const FreyaStmt *src);
static FreyaPattern *copy_pattern(FreyaArena *arena,
                                  const FreyaPattern *src);
static void copy_function(FreyaArena *arena, void *dst,
                          const void *src);

static void copy_type_ptr(FreyaArena *arena, void *dst,
                          const void *src) {
    *(FreyaType **)dst =
        copy_type(arena, *(FreyaType *const *)src);
}

static void copy_expr_ptr(FreyaArena *arena, void *dst,
                          const void *src) {
    *(FreyaExpr **)dst =
        copy_expr(arena, *(FreyaExpr *const *)src);
}

static void copy_stmt_ptr(FreyaArena *arena, void *dst,
                          const void *src) {
    *(FreyaStmt **)dst =
        copy_stmt(arena, *(FreyaStmt *const *)src);
}

static void copy_pattern_ptr(FreyaArena *arena, void *dst,
                             const void *src) {
    *(FreyaPattern **)dst =
        copy_pattern(arena, *(FreyaPattern *const *)src);
}

static void copy_str_ptr(FreyaArena *arena, void *dst,
                         const void *src) {
    *(const char **)dst =
        copy_str(arena, *(const char *const *)src);
}

static FreyaType *copy_type(FreyaArena *arena,
                            const FreyaType *src) {
    FreyaType *dst;
    if (src == NULL) {
        return NULL;
    }
    dst = (FreyaType *)freya_arena_alloc(arena, sizeof *dst);
    *dst = *src;
    dst->elem = copy_type(arena, src->elem);
    dst->struct_name = copy_str(arena, src->struct_name);
    dst->module_alias = copy_str(arena, src->module_alias);
    dst->type_args = copy_vec(arena, &src->type_args,
                              copy_type_ptr);
    dst->params = copy_vec(arena, &src->params, copy_type_ptr);
    dst->return_type = copy_type(arena, src->return_type);
    dst->macro_name = copy_str(arena, src->macro_name);
    dst->macro_module_alias =
        copy_str(arena, src->macro_module_alias);
    dst->macro_tokens = copy_tokens(arena, src->macro_tokens,
                                    src->macro_token_count);
    return dst;
}

static void copy_annotation_arg(FreyaArena *arena, void *dst,
                                const void *src) {
    FreyaAnnotationArg *out = (FreyaAnnotationArg *)dst;
    const FreyaAnnotationArg *in =
        (const FreyaAnnotationArg *)src;
    *out = *in;
    out->name = copy_str(arena, in->name);
    out->text = copy_text(arena, in->text, in->text_length);
}

static void copy_annotation(FreyaArena *arena, void *dst,
                            const void *src) {
    FreyaAnnotation *out = (FreyaAnnotation *)dst;
    const FreyaAnnotation *in = (const FreyaAnnotation *)src;
    *out = *in;
    out->name = copy_str(arena, in->name);
    out->resolved_name = copy_str(arena, in->resolved_name);
    out->args = copy_vec(arena, &in->args, copy_annotation_arg);
}

static FreyaVec copy_annotations(FreyaArena *arena,
                                 const FreyaVec *src) {
    return copy_vec(arena, src, copy_annotation);
}

static void copy_bound(FreyaArena *arena, void *dst,
                       const void *src) {
    FreyaBound *out = (FreyaBound *)dst;
    const FreyaBound *in = (const FreyaBound *)src;
    *out = *in;
    out->trait_name = copy_str(arena, in->trait_name);
    out->module_alias = copy_str(arena, in->module_alias);
    out->type_args = copy_vec(arena, &in->type_args,
                              copy_type_ptr);
}

static FreyaBoundExpr *copy_bound_expr(
    FreyaArena *arena, const FreyaBoundExpr *src) {
    FreyaBoundExpr *dst;
    if (src == NULL) {
        return NULL;
    }
    dst = (FreyaBoundExpr *)freya_arena_alloc(arena,
                                              sizeof *dst);
    *dst = *src;
    copy_bound(arena, &dst->bound, &src->bound);
    dst->type = copy_type(arena, src->type);
    dst->left = copy_bound_expr(arena, src->left);
    dst->right = copy_bound_expr(arena, src->right);
    return dst;
}

static void copy_type_param(FreyaArena *arena, void *dst,
                            const void *src) {
    FreyaTypeParam *out = (FreyaTypeParam *)dst;
    const FreyaTypeParam *in = (const FreyaTypeParam *)src;
    *out = *in;
    out->name = copy_str(arena, in->name);
    out->bounds = copy_vec(arena, &in->bounds, copy_bound);
    out->bound_expr = copy_bound_expr(arena, in->bound_expr);
}

static FreyaVec copy_type_params(FreyaArena *arena,
                                 const FreyaVec *src) {
    return copy_vec(arena, src, copy_type_param);
}

static void copy_pattern_field(FreyaArena *arena, void *dst,
                               const void *src) {
    FreyaPatternField *out = (FreyaPatternField *)dst;
    const FreyaPatternField *in =
        (const FreyaPatternField *)src;
    *out = *in;
    out->name = copy_str(arena, in->name);
    out->pattern = copy_pattern(arena, in->pattern);
}

static FreyaPattern *copy_pattern(FreyaArena *arena,
                                  const FreyaPattern *src) {
    FreyaPattern *dst;
    if (src == NULL) {
        return NULL;
    }
    dst = (FreyaPattern *)freya_arena_alloc(arena, sizeof *dst);
    *dst = *src;
    dst->name = copy_str(arena, src->name);
    dst->qualifier = copy_str(arena, src->qualifier);
    dst->module_alias = copy_str(arena, src->module_alias);
    dst->text = copy_text(arena, src->text, src->text_length);
    dst->sub = copy_pattern(arena, src->sub);
    dst->fields = copy_vec(arena, &src->fields,
                           copy_pattern_field);
    dst->elems = copy_vec(arena, &src->elems, copy_pattern_ptr);
    /* Checker-filled: a fresh parse has neither. */
    dst->type = NULL;
    dst->macro_tokens = copy_tokens(arena, src->macro_tokens,
                                    src->macro_token_count);
    return dst;
}

static void copy_match_arm(FreyaArena *arena, void *dst,
                           const void *src) {
    FreyaMatchArm *out = (FreyaMatchArm *)dst;
    const FreyaMatchArm *in = (const FreyaMatchArm *)src;
    *out = *in;
    out->pattern = copy_pattern(arena, in->pattern);
    out->guard = copy_expr(arena, in->guard);
    out->value = copy_expr(arena, in->value);
    out->body = copy_vec(arena, &in->body, copy_stmt_ptr);
}

static void copy_field_init(FreyaArena *arena, void *dst,
                            const void *src) {
    FreyaFieldInit *out = (FreyaFieldInit *)dst;
    const FreyaFieldInit *in = (const FreyaFieldInit *)src;
    *out = *in;
    out->name = copy_str(arena, in->name);
    out->value = copy_expr(arena, in->value);
}

static void copy_capture(FreyaArena *arena, void *dst,
                         const void *src) {
    FreyaCapture *out = (FreyaCapture *)dst;
    const FreyaCapture *in = (const FreyaCapture *)src;
    *out = *in;
    out->name = copy_str(arena, in->name);
    out->type = copy_type(arena, in->type);
}

static void copy_interp_part(FreyaArena *arena, void *dst,
                             const void *src) {
    FreyaInterpPart *out = (FreyaInterpPart *)dst;
    const FreyaInterpPart *in = (const FreyaInterpPart *)src;
    *out = *in;
    out->text = copy_text(arena, in->text, in->length);
}

static FreyaExpr *copy_expr(FreyaArena *arena,
                            const FreyaExpr *src) {
    FreyaExpr *dst;
    if (src == NULL) {
        return NULL;
    }
    dst = (FreyaExpr *)freya_arena_alloc(arena, sizeof *dst);
    *dst = *src;
    /* Checker-filled fields return to their fresh-parse
       state; every other pointer is copied below. */
    dst->type = NULL;
    dst->resolved_name = copy_str(arena, src->resolved_name);
    dst->otherwise_return = NULL;
    dst->trait_name = copy_str(arena, src->trait_name);
    dst->reflect_type = copy_type(arena, src->reflect_type);
    dst->convert_type = copy_type(arena, src->convert_type);
    dst->convert_method = copy_str(arena, src->convert_method);
    dst->callee_function = NULL;
    dst->text = src->kind == FREYA_EXPR_STRING
                    ? copy_text(arena, src->text,
                                src->text_length)
                    : copy_str(arena, src->text);
    dst->module_alias = copy_str(arena, src->module_alias);
    dst->type_args = copy_vec(arena, &src->type_args,
                              copy_type_ptr);
    dst->left = copy_expr(arena, src->left);
    dst->right = copy_expr(arena, src->right);
    dst->args = copy_vec(arena, &src->args, copy_expr_ptr);
    dst->fields = copy_vec(arena, &src->fields,
                           copy_field_init);
    dst->arms = copy_vec(arena, &src->arms, copy_match_arm);
    if (src->lambda != NULL) {
        dst->lambda = (FreyaFunction *)freya_arena_alloc(
            arena, sizeof *dst->lambda);
        copy_function(arena, dst->lambda, src->lambda);
    }
    dst->captures = copy_vec(arena, &src->captures,
                             copy_capture);
    dst->arg_names = copy_vec(arena, &src->arg_names,
                              copy_str_ptr);
    dst->interp_parts = copy_vec(arena, &src->interp_parts,
                                 copy_interp_part);
    /* A dynamic coercion is checker-inserted; a pristine
       parse never carries one, so the vtable stays empty
       exactly as a fresh parse leaves it. */
    freya_vec_init(&dst->dynamic_vtable,
                   sizeof(FreyaDynamicVtableEntry));
    dst->macro_tokens = copy_tokens(arena, src->macro_tokens,
                                    src->macro_token_count);
    return dst;
}

static void copy_branch(FreyaArena *arena, void *dst,
                        const void *src) {
    FreyaBranch *out = (FreyaBranch *)dst;
    const FreyaBranch *in = (const FreyaBranch *)src;
    *out = *in;
    out->condition = copy_expr(arena, in->condition);
    out->body = copy_vec(arena, &in->body, copy_stmt_ptr);
}

static void copy_select_arm(FreyaArena *arena, void *dst,
                            const void *src) {
    FreyaSelectArm *out = (FreyaSelectArm *)dst;
    const FreyaSelectArm *in = (const FreyaSelectArm *)src;
    *out = *in;
    out->binding = copy_str(arena, in->binding);
    out->binding_type = NULL; /* checker-filled */
    out->channel = copy_expr(arena, in->channel);
    out->value = copy_expr(arena, in->value);
    out->body = copy_vec(arena, &in->body, copy_stmt_ptr);
}

static void copy_binding(FreyaArena *arena, void *dst,
                         const void *src) {
    FreyaBinding *out = (FreyaBinding *)dst;
    const FreyaBinding *in = (const FreyaBinding *)src;
    *out = *in;
    out->name = copy_str(arena, in->name);
    out->type = copy_type(arena, in->type);
}

static FreyaStmt *copy_stmt(FreyaArena *arena,
                            const FreyaStmt *src) {
    FreyaStmt *dst;
    if (src == NULL) {
        return NULL;
    }
    dst = (FreyaStmt *)freya_arena_alloc(arena, sizeof *dst);
    *dst = *src;
    dst->name = copy_str(arena, src->name);
    dst->declared = copy_type(arena, src->declared);
    dst->expr = copy_expr(arena, src->expr);
    dst->target = copy_expr(arena, src->target);
    dst->range_end = copy_expr(arena, src->range_end);
    dst->branches = copy_vec(arena, &src->branches,
                             copy_branch);
    dst->body = copy_vec(arena, &src->body, copy_stmt_ptr);
    dst->arms = copy_vec(arena, &src->arms, copy_match_arm);
    dst->select_arms = copy_vec(arena, &src->select_arms,
                                copy_select_arm);
    dst->type_args = copy_vec(arena, &src->type_args,
                              copy_type_ptr);
    dst->resolved_name = copy_str(arena, src->resolved_name);
    dst->trait_name = copy_str(arena, src->trait_name);
    dst->bindings = copy_vec(arena, &src->bindings,
                             copy_binding);
    dst->macro_module_alias =
        copy_str(arena, src->macro_module_alias);
    dst->macro_tokens = copy_tokens(arena, src->macro_tokens,
                                    src->macro_token_count);
    return dst;
}

static void copy_param(FreyaArena *arena, void *dst,
                       const void *src) {
    FreyaParam *out = (FreyaParam *)dst;
    const FreyaParam *in = (const FreyaParam *)src;
    *out = *in;
    out->name = copy_str(arena, in->name);
    out->type = copy_type(arena, in->type);
    out->default_value = copy_expr(arena, in->default_value);
    out->annotations = copy_annotations(arena,
                                        &in->annotations);
}

static void copy_capture_decl(FreyaArena *arena, void *dst,
                              const void *src) {
    FreyaCaptureDecl *out = (FreyaCaptureDecl *)dst;
    const FreyaCaptureDecl *in = (const FreyaCaptureDecl *)src;
    *out = *in;
    out->name = copy_str(arena, in->name);
}

static void copy_function(FreyaArena *arena, void *dst,
                          const void *src) {
    FreyaFunction *out = (FreyaFunction *)dst;
    const FreyaFunction *in = (const FreyaFunction *)src;
    *out = *in;
    out->name = copy_str(arena, in->name);
    out->file = copy_str(arena, in->file);
    out->package_root = copy_str(arena, in->package_root);
    out->type_params = copy_type_params(arena,
                                        &in->type_params);
    out->params = copy_vec(arena, &in->params, copy_param);
    out->captures = copy_vec(arena, &in->captures,
                             copy_capture);
    out->declared_captures = copy_vec(
        arena, &in->declared_captures, copy_capture_decl);
    out->return_type = copy_type(arena, in->return_type);
    out->body_checked = 0;
    out->body = copy_vec(arena, &in->body, copy_stmt_ptr);
    out->foreign_library = copy_str(arena, in->foreign_library);
    out->foreign_symbol = copy_str(arena, in->foreign_symbol);
    out->native_name = copy_str(arena, in->native_name);
    out->comment_output = copy_str(arena, in->comment_output);
    out->test_name = copy_str(arena, in->test_name);
    out->overload_name = copy_str(arena, in->overload_name);
    out->module_name = copy_str(arena, in->module_name);
    out->annotations = copy_annotations(arena,
                                        &in->annotations);
}

static void copy_struct_field(FreyaArena *arena, void *dst,
                              const void *src) {
    FreyaStructField *out = (FreyaStructField *)dst;
    const FreyaStructField *in = (const FreyaStructField *)src;
    *out = *in;
    out->name = copy_str(arena, in->name);
    out->type = copy_type(arena, in->type);
    out->annotations = copy_annotations(arena,
                                        &in->annotations);
}

static void copy_struct(FreyaArena *arena, void *dst,
                        const void *src) {
    FreyaStructDecl *out = (FreyaStructDecl *)dst;
    const FreyaStructDecl *in = (const FreyaStructDecl *)src;
    *out = *in;
    out->name = copy_str(arena, in->name);
    out->file = copy_str(arena, in->file);
    out->package_root = copy_str(arena, in->package_root);
    out->type_params = copy_type_params(arena,
                                        &in->type_params);
    out->fields = copy_vec(arena, &in->fields,
                           copy_struct_field);
    out->annotations = copy_annotations(arena,
                                        &in->annotations);
}

static void copy_enum_variant(FreyaArena *arena, void *dst,
                              const void *src) {
    FreyaEnumVariant *out = (FreyaEnumVariant *)dst;
    const FreyaEnumVariant *in = (const FreyaEnumVariant *)src;
    *out = *in;
    out->name = copy_str(arena, in->name);
    out->payload = copy_type(arena, in->payload);
    out->annotations = copy_annotations(arena,
                                        &in->annotations);
}

static void copy_enum(FreyaArena *arena, void *dst,
                      const void *src) {
    FreyaEnumDecl *out = (FreyaEnumDecl *)dst;
    const FreyaEnumDecl *in = (const FreyaEnumDecl *)src;
    *out = *in;
    out->name = copy_str(arena, in->name);
    out->file = copy_str(arena, in->file);
    out->type_params = copy_type_params(arena,
                                        &in->type_params);
    out->variants = copy_vec(arena, &in->variants,
                             copy_enum_variant);
    out->annotations = copy_annotations(arena,
                                        &in->annotations);
}

static void copy_implement(FreyaArena *arena, void *dst,
                           const void *src) {
    FreyaImplementDecl *out = (FreyaImplementDecl *)dst;
    const FreyaImplementDecl *in =
        (const FreyaImplementDecl *)src;
    *out = *in;
    out->receiver = copy_type(arena, in->receiver);
    out->file = copy_str(arena, in->file);
    out->package_root = copy_str(arena, in->package_root);
    out->type_params = copy_type_params(arena,
                                        &in->type_params);
    out->methods = copy_vec(arena, &in->methods,
                            copy_function);
    out->trait_name = copy_str(arena, in->trait_name);
    out->trait_module_alias =
        copy_str(arena, in->trait_module_alias);
    out->trait_args = copy_vec(arena, &in->trait_args,
                               copy_type_ptr);
}

static void copy_trait(FreyaArena *arena, void *dst,
                       const void *src) {
    FreyaTraitDecl *out = (FreyaTraitDecl *)dst;
    const FreyaTraitDecl *in = (const FreyaTraitDecl *)src;
    *out = *in;
    out->name = copy_str(arena, in->name);
    out->file = copy_str(arena, in->file);
    out->type_params = copy_type_params(arena,
                                        &in->type_params);
    out->supertraits = copy_vec(arena, &in->supertraits,
                                copy_bound);
    out->methods = copy_vec(arena, &in->methods,
                            copy_function);
    out->annotations = copy_annotations(arena,
                                        &in->annotations);
}

static void copy_import(FreyaArena *arena, void *dst,
                        const void *src) {
    FreyaImport *out = (FreyaImport *)dst;
    const FreyaImport *in = (const FreyaImport *)src;
    *out = *in;
    out->path = copy_str(arena, in->path);
    out->crate_name = copy_str(arena, in->crate_name);
    out->alias = copy_str(arena, in->alias);
    out->file = copy_str(arena, in->file);
}

static void copy_alias(FreyaArena *arena, void *dst,
                       const void *src) {
    FreyaAliasDecl *out = (FreyaAliasDecl *)dst;
    const FreyaAliasDecl *in = (const FreyaAliasDecl *)src;
    *out = *in;
    out->name = copy_str(arena, in->name);
    out->file = copy_str(arena, in->file);
    out->type = copy_type(arena, in->type);
    out->annotations = copy_annotations(arena,
                                        &in->annotations);
}

static void copy_constant(FreyaArena *arena, void *dst,
                          const void *src) {
    FreyaConstantDecl *out = (FreyaConstantDecl *)dst;
    const FreyaConstantDecl *in =
        (const FreyaConstantDecl *)src;
    *out = *in;
    out->name = copy_str(arena, in->name);
    out->file = copy_str(arena, in->file);
    out->type = copy_type(arena, in->type);
    out->value = copy_expr(arena, in->value);
    out->annotations = copy_annotations(arena,
                                        &in->annotations);
    out->module_name = copy_str(arena, in->module_name);
}

static void copy_use(FreyaArena *arena, void *dst,
                     const void *src) {
    FreyaUse *out = (FreyaUse *)dst;
    const FreyaUse *in = (const FreyaUse *)src;
    *out = *in;
    out->module_alias = copy_str(arena, in->module_alias);
    out->name = copy_str(arena, in->name);
    out->as_name = copy_str(arena, in->as_name);
    out->from_path = copy_str(arena, in->from_path);
    out->file = copy_str(arena, in->file);
}

static void copy_module_binding(FreyaArena *arena, void *dst,
                                const void *src) {
    FreyaModuleBinding *out = (FreyaModuleBinding *)dst;
    const FreyaModuleBinding *in =
        (const FreyaModuleBinding *)src;
    *out = *in;
    out->name = copy_str(arena, in->name);
    out->module_name = copy_str(arena, in->module_name);
    out->file = copy_str(arena, in->file);
}

static void copy_macro_rule(FreyaArena *arena, void *dst,
                            const void *src) {
    FreyaMacroRule *out = (FreyaMacroRule *)dst;
    const FreyaMacroRule *in = (const FreyaMacroRule *)src;
    *out = *in;
    out->matcher = copy_tokens(arena, in->matcher,
                               in->matcher_count);
    out->transcriber = copy_tokens(arena, in->transcriber,
                                   in->transcriber_count);
}

static void copy_macro_param(FreyaArena *arena, void *dst,
                             const void *src) {
    FreyaMacroParam *out = (FreyaMacroParam *)dst;
    const FreyaMacroParam *in = (const FreyaMacroParam *)src;
    *out = *in;
    out->name = copy_str(arena, in->name);
    out->fragment_kind = copy_str(arena, in->fragment_kind);
    out->type = copy_type(arena, in->type);
}

static void copy_comptime(FreyaArena *arena, void *dst,
                          const void *src) {
    FreyaComptimeDecl *out = (FreyaComptimeDecl *)dst;
    const FreyaComptimeDecl *in =
        (const FreyaComptimeDecl *)src;
    *out = *in;
    out->name = copy_str(arena, in->name);
    out->file = copy_str(arena, in->file);
    out->tokens = copy_tokens(arena, in->tokens,
                              in->token_count);
}

static void copy_macro(FreyaArena *arena, void *dst,
                       const void *src) {
    FreyaMacroDecl *out = (FreyaMacroDecl *)dst;
    const FreyaMacroDecl *in = (const FreyaMacroDecl *)src;
    *out = *in;
    out->name = copy_str(arena, in->name);
    out->file = copy_str(arena, in->file);
    out->rules = copy_vec(arena, &in->rules, copy_macro_rule);
    out->params = copy_vec(arena, &in->params,
                           copy_macro_param);
    out->return_type = copy_type(arena, in->return_type);
    out->body = copy_tokens(arena, in->body, in->body_count);
    out->comptime_helpers = copy_vec(arena,
                                     &in->comptime_helpers,
                                     copy_comptime);
}

static void copy_item_macro(FreyaArena *arena, void *dst,
                            const void *src) {
    FreyaItemMacro *out = (FreyaItemMacro *)dst;
    const FreyaItemMacro *in = (const FreyaItemMacro *)src;
    *out = *in;
    out->name = copy_str(arena, in->name);
    out->module_alias = copy_str(arena, in->module_alias);
    out->tokens = copy_tokens(arena, in->tokens,
                              in->token_count);
}

static void copy_annotation_param(FreyaArena *arena, void *dst,
                                  const void *src) {
    FreyaAnnotationParam *out = (FreyaAnnotationParam *)dst;
    const FreyaAnnotationParam *in =
        (const FreyaAnnotationParam *)src;
    *out = *in;
    out->name = copy_str(arena, in->name);
    out->type_name = copy_str(arena, in->type_name);
    copy_annotation_arg(arena, &out->default_value,
                        &in->default_value);
}

static void copy_annotation_decl(FreyaArena *arena, void *dst,
                                 const void *src) {
    FreyaAnnotationDecl *out = (FreyaAnnotationDecl *)dst;
    const FreyaAnnotationDecl *in =
        (const FreyaAnnotationDecl *)src;
    *out = *in;
    out->name = copy_str(arena, in->name);
    out->file = copy_str(arena, in->file);
    out->params = copy_vec(arena, &in->params,
                           copy_annotation_param);
}

static void copy_doc(FreyaArena *arena, void *dst,
                     const void *src) {
    FreyaDocComment *out = (FreyaDocComment *)dst;
    const FreyaDocComment *in = (const FreyaDocComment *)src;
    *out = *in;
    out->decl_name = copy_str(arena, in->decl_name);
    out->description = copy_str(arena, in->description);
    out->example = copy_str(arena, in->example);
    out->output = copy_str(arena, in->output);
    out->returns = copy_str(arena, in->returns);
    out->file = copy_str(arena, in->file);
}

FreyaProgram freya_loader_copy_program(
    FreyaArena *arena, const FreyaProgram *src) {
    FreyaProgram dst;
    dst.imports = copy_vec(arena, &src->imports, copy_import);
    dst.uses = copy_vec(arena, &src->uses, copy_use);
    dst.functions = copy_vec(arena, &src->functions,
                             copy_function);
    dst.structs = copy_vec(arena, &src->structs, copy_struct);
    dst.enums = copy_vec(arena, &src->enums, copy_enum);
    dst.implement_blocks = copy_vec(arena,
                                    &src->implement_blocks,
                                    copy_implement);
    dst.traits = copy_vec(arena, &src->traits, copy_trait);
    dst.aliases = copy_vec(arena, &src->aliases, copy_alias);
    dst.constants = copy_vec(arena, &src->constants,
                             copy_constant);
    dst.macros = copy_vec(arena, &src->macros, copy_macro);
    dst.item_macros = copy_vec(arena, &src->item_macros,
                               copy_item_macro);
    dst.comptime_functions = copy_vec(
        arena, &src->comptime_functions, copy_comptime);
    dst.annotation_decls = copy_vec(arena,
                                    &src->annotation_decls,
                                    copy_annotation_decl);
    dst.module_bindings = copy_vec(arena,
                                   &src->module_bindings,
                                   copy_module_binding);
    dst.docs = copy_vec(arena, &src->docs, copy_doc);
    return dst;
}
