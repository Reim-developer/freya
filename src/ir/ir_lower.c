#include "freya/ir.h"

#include <string.h>

/* AST to IR lowering: a field-by-field transcription of the
   checked, monomorphized tree. Resolution already happened
   (loader, checker, monomorphizer); this pass only changes
   the representation, dropping imports and use bindings,
   which cannot exist after checking. It
   must never invent or drop semantics: every resolved field
   the compiler reads is copied, and the verifier rejects the
   result if a resolution field is missing. */

typedef struct {
    FreyaArena *arena;
    const FreyaProgram *program;
} Lower;

static FreyaIrType *lower_type(Lower *lower, const FreyaType *type);
static FreyaIrExpr *lower_expr(Lower *lower, const FreyaExpr *expr);
static FreyaIrStmt *lower_stmt(Lower *lower, const FreyaStmt *stmt);
static FreyaIrPattern *lower_pattern(Lower *lower,
                                     const FreyaPattern *pattern);
static void lower_function(Lower *lower, const FreyaFunction *from,
                           FreyaIrFunction *to);

static void lower_type_vec(Lower *lower, const FreyaVec *from,
                           FreyaVec *to) {
    size_t i;
    freya_vec_init(to, sizeof(FreyaIrType *));
    for (i = 0; i < from->count; i++) {
        FreyaIrType *type = lower_type(
            lower, *(FreyaType *const *)freya_vec_get(from, i));
        FREYA_VEC_PUSH(lower->arena, to, FreyaIrType *, type);
    }
}


/* Monomorphization rewrites a generic struct/enum type to its
   mangled name (Result OF integer AND string) and clears type_args; the
   stale vec buffer was the only place the arguments survived,
   and the compiler reads them through it. The IR makes the
   arguments explicit again by parsing them back out of the
   mangled name, so an IR type carries both the instantiation
   name and its arguments. */
static int parse_mangled_binding_mode(const char **cursor,
                                      int *is_mutable,
                                      int *is_reference) {
    if (strncmp(*cursor, "MUTABLE ", 8) == 0) {
        *is_mutable = 1;
        *cursor += 8;
    } else if (strncmp(*cursor, "IMMUTABLE ", 10) == 0) {
        *is_mutable = 0;
        *cursor += 10;
    } else {
        return 0;
    }
    if (strncmp(*cursor, "REFERENCE ", 10) == 0) {
        *is_reference = 1;
        *cursor += 10;
    } else if (strncmp(*cursor, "VALUE ", 6) == 0) {
        *is_reference = 0;
        *cursor += 6;
    } else {
        return 0;
    }
    return 1;
}

static FreyaIrType *parse_mangled_type(Lower *lower,
                                       const char **cursor,
                                       FreyaSpan span);

static int is_enum_name(Lower *lower, const char *name) {
    size_t i;
    if (lower->program == NULL) {
        return 0;
    }
    for (i = 0; i < lower->program->enums.count; i++) {
        const FreyaEnumDecl *decl = (const FreyaEnumDecl *)
            freya_vec_get(&lower->program->enums, i);
        const char *lt = strstr(decl->name, " OF ");
        size_t length = lt == NULL ? strlen(decl->name)
                                   : (size_t)(lt - decl->name);
        if (strlen(name) == length &&
            strncmp(decl->name, name, length) == 0) {
            return 1;
        }
    }
    return 0;
}

static const struct {
    const char *name;
    FreyaTypeKind kind;
} PRIMITIVE_TYPES[] = {
    {"void", FREYA_TYPE_VOID},   {"integer", FREYA_TYPE_INTEGER},
    {"float", FREYA_TYPE_FLOAT}, {"i32", FREYA_TYPE_I32},
    {"u32", FREYA_TYPE_U32},     {"u64", FREYA_TYPE_U64},
    {"f32", FREYA_TYPE_F32},     {"character", FREYA_TYPE_CHARACTER},
    {"boolean", FREYA_TYPE_BOOLEAN},   {"string", FREYA_TYPE_STRING},
    {"range", FREYA_TYPE_RANGE}, {"pointer", FREYA_TYPE_PTR},
};

static FreyaIrType *parse_mangled_type(Lower *lower,
                                       const char **cursor,
                                       FreyaSpan span) {
    FreyaIrType *type;
    const char *start = *cursor;
    char name[256];
    size_t length;
    size_t i;
    if (strncmp(*cursor, "SHARED ", 7) == 0) {
        FreyaIrType *inner;
        *cursor += 7;
        inner = parse_mangled_type(lower, cursor, span);
        if (inner == NULL) return NULL;
        inner->is_shared = 1;
        return inner;
    }
    if (strncmp(*cursor, "ARRAY OF ", 9) == 0) {
        FreyaIrType *elem;
        *cursor += 9;
        elem = parse_mangled_type(lower, cursor, span);
        if (elem == NULL) return NULL;
        type = freya_ir_type_new(lower->arena, FREYA_TYPE_ARRAY, span);
        type->elem = elem;
        return type;
    }
    if (strncmp(*cursor, "DYNAMIC ", 8) == 0) {
        FreyaIrType *trait_ref;
        *cursor += 8;
        trait_ref = parse_mangled_type(lower, cursor, span);
        if (trait_ref == NULL) return NULL;
        type = freya_ir_type_new(lower->arena, FREYA_TYPE_DYNAMIC,
                                 span);
        type->struct_name = trait_ref->struct_name;
        type->type_args = trait_ref->type_args;
        return type;
    }
    if (**cursor == '(') {
        (*cursor)++;
        type = freya_ir_type_new(lower->arena, FREYA_TYPE_TUPLE,
                                 span);
        if (**cursor != ')') {
            for (;;) {
                int is_mutable = 0;
                int is_reference = 0;
                FreyaIrType *elem;
                if (!parse_mangled_binding_mode(
                        cursor, &is_mutable, &is_reference)) {
                    return NULL;
                }
                elem = parse_mangled_type(lower, cursor, span);
                if (elem == NULL) return NULL;
                elem->binding_is_mutable = is_mutable;
                elem->binding_is_reference = is_reference;
                FREYA_VEC_PUSH(lower->arena, &type->params,
                               FreyaIrType *, elem);
                if (**cursor == ',') {
                    (*cursor)++;
                    if (**cursor == ')') break;
                    continue;
                }
                break;
            }
        }
        if (**cursor != ')') return NULL;
        (*cursor)++;
    } else if (strncmp(*cursor, "Function(IMMUTABLE VALUE ", 9) == 0) {
        *cursor += 9;
        type = freya_ir_type_new(lower->arena, FREYA_TYPE_FUNCTION,
                                 span);
        if (**cursor != ')') {
            for (;;) {
                int is_mutable = 0;
                int is_reference = 0;
                FreyaIrType *elem;
                if (!parse_mangled_binding_mode(
                        cursor, &is_mutable, &is_reference)) {
                    return NULL;
                }
                elem = parse_mangled_type(lower, cursor, span);
                if (elem == NULL) return NULL;
                elem->binding_is_mutable = is_mutable;
                elem->binding_is_reference = is_reference;
                FREYA_VEC_PUSH(lower->arena, &type->params,
                               FreyaIrType *, elem);
                if (**cursor == ',') {
                    (*cursor)++;
                    continue;
                }
                break;
            }
        }
        if (strncmp(*cursor, ") RETURNS IMMUTABLE VALUE ", 10) != 0) return NULL;
        *cursor += 10;
        {
            int is_mutable = 0;
            int is_reference = 0;
            if (!parse_mangled_binding_mode(
                    cursor, &is_mutable, &is_reference)) {
                return NULL;
            }
            type->return_type =
                parse_mangled_type(lower, cursor, span);
            if (type->return_type == NULL) return NULL;
            type->return_type->binding_is_mutable = is_mutable;
            type->return_type->binding_is_reference = is_reference;
        }
    } else {
        while ((**cursor >= 'A' && **cursor <= 'Z') ||
               (**cursor >= 'a' && **cursor <= 'z') ||
               (**cursor >= '0' && **cursor <= '9') ||
               **cursor == '_' || **cursor == '.') {
            (*cursor)++;
        }
        length = (size_t)(*cursor - start);
        if (length == 0 || length >= sizeof name) return NULL;
        memcpy(name, start, length);
        name[length] = '\0';
        type = freya_ir_type_new(lower->arena, FREYA_TYPE_STRUCT,
                                 span);
        for (i = 0; i < sizeof PRIMITIVE_TYPES /
                            sizeof PRIMITIVE_TYPES[0];
             i++) {
            if (strcmp(name, PRIMITIVE_TYPES[i].name) == 0) {
                type->kind = PRIMITIVE_TYPES[i].kind;
                break;
            }
        }
        if (type->kind == FREYA_TYPE_STRUCT) {
            if (strcmp(name, "Map") == 0) {
                type->kind = FREYA_TYPE_MAP;
            } else if (strcmp(name, "Set") == 0) {
                type->kind = FREYA_TYPE_SET;
            } else if (strcmp(name, "DYNAMIC") == 0) {
                type->kind = FREYA_TYPE_DYNAMIC;
            } else if (is_enum_name(lower, name)) {
                type->kind = FREYA_TYPE_ENUM;
            }
            type->struct_name =
                freya_arena_strdup(lower->arena, name);
        }
        if (strncmp(*cursor, " OF ", 4) == 0) {
            *cursor += 4;
            for (;;) {
                FreyaIrType *arg =
                    parse_mangled_type(lower, cursor, span);
                if (arg == NULL) return NULL;
                FREYA_VEC_PUSH(lower->arena, &type->type_args,
                               FreyaIrType *, arg);
                if (strncmp(*cursor, " AND ", 5) == 0) {
                    *cursor += 5;
                    continue;
                }
                if (strncmp(*cursor, " TO ", 4) == 0) {
                    *cursor += 4;
                    continue;
                }
                break;
            }
        }
        /* Wrapper kinds spell as Name OF elem in mangled names. */
        {
            static const struct {
                const char *name;
                FreyaTypeKind kind;
            } WRAPPERS[] = {
                {"Iterator", FREYA_TYPE_ITERATOR},
                {"Future", FREYA_TYPE_FUTURE},
                {"Task", FREYA_TYPE_TASK},
                {"Channel", FREYA_TYPE_CHANNEL},
                {"Callback", FREYA_TYPE_CALLBACK},
                {"JoinHandle", FREYA_TYPE_JOIN_HANDLE},
            };
            for (i = 0; i < sizeof WRAPPERS / sizeof WRAPPERS[0];
                 i++) {
                if (strcmp(name, WRAPPERS[i].name) == 0 &&
                    type->type_args.count == 1) {
                    type->kind = WRAPPERS[i].kind;
                    type->elem = *(FreyaIrType **)freya_vec_get(
                        &type->type_args, 0);
                    type->type_args.count = 0;
                    type->struct_name = NULL;
                    break;
                }
            }
        }
        if (type->kind == FREYA_TYPE_DYNAMIC &&
            type->type_args.count == 1) {
            FreyaIrType *trait_ref = *(FreyaIrType **)freya_vec_get(
                &type->type_args, 0);
            type->struct_name = trait_ref->struct_name;
            type->type_args = trait_ref->type_args;
        }
    }
    return type;
}

static FreyaIrType *lower_type(Lower *lower, const FreyaType *type) {
    FreyaIrType *out;
    if (type == NULL) {
        return NULL;
    }
    out = freya_ir_type_new(lower->arena, type->kind, type->span);
    out->elem = lower_type(lower, type->elem);
    out->struct_name = type->struct_name;
    out->module_alias = type->module_alias;
    out->binding_is_mutable = type->binding_is_mutable;
    out->binding_is_reference = type->binding_is_reference;
    out->is_shared = type->is_shared;
    lower_type_vec(lower, &type->type_args, &out->type_args);
    if (out->type_args.count == 0 && type->struct_name != NULL &&
        strstr(type->struct_name, " OF ") != NULL &&
        (type->kind == FREYA_TYPE_STRUCT ||
         type->kind == FREYA_TYPE_ENUM)) {
        const char *cursor = strstr(type->struct_name, " OF ") + 4;
        for (;;) {
            FreyaIrType *arg =
                parse_mangled_type(lower, &cursor, type->span);
            if (arg == NULL) {
                out->type_args.count = 0;
                break;
            }
            FREYA_VEC_PUSH(lower->arena, &out->type_args,
                           FreyaIrType *, arg);
            if (strncmp(cursor, " AND ", 5) == 0) {
                cursor += 5;
                continue;
            }
            if (strncmp(cursor, " TO ", 4) == 0) {
                cursor += 4;
                continue;
            }
            break;
        }
    }
    lower_type_vec(lower, &type->params, &out->params);
    out->return_type = lower_type(lower, type->return_type);
    return out;
}

static void lower_bounds(Lower *lower, const FreyaVec *from,
                         FreyaVec *to) {
    size_t i;
    freya_vec_init(to, sizeof(FreyaIrBound));
    for (i = 0; i < from->count; i++) {
        const FreyaBound *bound =
            (const FreyaBound *)freya_vec_get(from, i);
        FreyaIrBound out;
        memset(&out, 0, sizeof out);
        out.trait_name = bound->trait_name;
        out.module_alias = bound->module_alias;
        out.span = bound->span;
        lower_type_vec(lower, &bound->type_args, &out.type_args);
        FREYA_VEC_PUSH(lower->arena, to, FreyaIrBound, out);
    }
}

static void lower_type_params(Lower *lower, const FreyaVec *from,
                              FreyaVec *to) {
    size_t i;
    freya_vec_init(to, sizeof(FreyaIrTypeParam));
    for (i = 0; i < from->count; i++) {
        const FreyaTypeParam *param =
            (const FreyaTypeParam *)freya_vec_get(from, i);
        FreyaIrTypeParam out;
        memset(&out, 0, sizeof out);
        out.name = param->name;
        out.span = param->span;
        lower_bounds(lower, &param->bounds, &out.bounds);
        FREYA_VEC_PUSH(lower->arena, to, FreyaIrTypeParam, out);
    }
}

static void lower_captures(Lower *lower, const FreyaVec *from,
                           FreyaVec *to) {
    size_t i;
    freya_vec_init(to, sizeof(FreyaIrCapture));
    for (i = 0; i < from->count; i++) {
        const FreyaCapture *capture =
            (const FreyaCapture *)freya_vec_get(from, i);
        FreyaIrCapture out;
        out.name = capture->name;
        out.type = lower_type(lower, capture->type);
        out.is_mutable = capture->is_mutable;
        out.is_reference = capture->is_reference;
        FREYA_VEC_PUSH(lower->arena, to, FreyaIrCapture, out);
    }
}

static FreyaIrPattern *lower_pattern(Lower *lower,
                                     const FreyaPattern *pattern) {
    FreyaIrPattern *out;
    size_t i;
    if (pattern == NULL) {
        return NULL;
    }
    out = freya_ir_pattern_new(lower->arena, pattern->kind,
                               pattern->span);
    out->name = pattern->name;
    out->qualifier = pattern->qualifier;
    out->module_alias = pattern->module_alias;
    out->literal_kind = pattern->literal_kind;
    out->integer_value = pattern->integer_value;
    out->uint_value = pattern->uint_value;
    out->float_value = pattern->float_value;
    out->boolean_value = pattern->boolean_value;
    out->text = pattern->text;
    out->text_length = pattern->text_length;
    out->has_lo = pattern->has_lo;
    out->has_hi = pattern->has_hi;
    out->inclusive = pattern->inclusive;
    out->lo = pattern->lo;
    out->hi = pattern->hi;
    out->sub = lower_pattern(lower, pattern->sub);
    for (i = 0; i < pattern->fields.count; i++) {
        const FreyaPatternField *field =
            (const FreyaPatternField *)freya_vec_get(
                &pattern->fields, i);
        FreyaIrPatternField out_field;
        out_field.name = field->name;
        out_field.span = field->span;
        out_field.pattern = lower_pattern(lower, field->pattern);
        out_field.field_index = field->field_index;
        FREYA_VEC_PUSH(lower->arena, &out->fields,
                       FreyaIrPatternField, out_field);
    }
    for (i = 0; i < pattern->elems.count; i++) {
        FreyaIrPattern *elem = lower_pattern(
            lower,
            *(FreyaPattern *const *)freya_vec_get(&pattern->elems, i));
        FREYA_VEC_PUSH(lower->arena, &out->elems, FreyaIrPattern *,
                       elem);
    }
    out->has_rest = pattern->has_rest;
    out->is_reference = pattern->is_reference;
    out->is_mutable = pattern->is_mutable;
    out->is_captured = pattern->is_captured;
    out->variant_index = pattern->variant_index;
    out->type = lower_type(lower, pattern->type);
    return out;
}

static void lower_arm(Lower *lower, const FreyaMatchArm *arm,
                      FreyaIrMatchArm *out) {
    size_t i;
    memset(out, 0, sizeof *out);
    out->pattern = lower_pattern(lower, arm->pattern);
    out->guard = lower_expr(lower, arm->guard);
    out->span = arm->span;
    out->value = lower_expr(lower, arm->value);
    freya_vec_init(&out->body, sizeof(FreyaIrStmt *));
    for (i = 0; i < arm->body.count; i++) {
        FreyaIrStmt *stmt = lower_stmt(
            lower, *(FreyaStmt *const *)freya_vec_get(&arm->body, i));
        FREYA_VEC_PUSH(lower->arena, &out->body, FreyaIrStmt *, stmt);
    }
}

static FreyaIrExpr *lower_expr(Lower *lower, const FreyaExpr *expr) {
    FreyaIrExpr *out;
    size_t i;
    if (expr == NULL) {
        return NULL;
    }
    out = freya_ir_expr_new(lower->arena, expr->kind, expr->span);
    out->type = lower_type(lower, expr->type);
    out->integer_value = expr->integer_value;
    out->uint_value = expr->uint_value;
    out->literal_kind = expr->literal_kind;
    out->float_value = expr->float_value;
    out->boolean_value = expr->boolean_value;
    out->text = expr->text;
    out->module_alias = expr->module_alias;
    lower_type_vec(lower, &expr->type_args, &out->type_args);
    out->text_length = expr->text_length;
    out->op = expr->op;
    out->left = lower_expr(lower, expr->left);
    out->right = lower_expr(lower, expr->right);
    for (i = 0; i < expr->args.count; i++) {
        FreyaIrExpr *arg = lower_expr(
            lower, *(FreyaExpr *const *)freya_vec_get(&expr->args, i));
        FREYA_VEC_PUSH(lower->arena, &out->args, FreyaIrExpr *, arg);
    }
    for (i = 0; i < expr->fields.count; i++) {
        const FreyaFieldInit *field =
            (const FreyaFieldInit *)freya_vec_get(&expr->fields, i);
        FreyaIrFieldInit out_field;
        out_field.name = field->name;
        out_field.span = field->span;
        out_field.value = lower_expr(lower, field->value);
        FREYA_VEC_PUSH(lower->arena, &out->fields, FreyaIrFieldInit,
                       out_field);
    }
    for (i = 0; i < expr->arms.count; i++) {
        FreyaIrMatchArm arm;
        lower_arm(lower,
                  (const FreyaMatchArm *)freya_vec_get(&expr->arms, i),
                  &arm);
        FREYA_VEC_PUSH(lower->arena, &out->arms, FreyaIrMatchArm, arm);
    }
    out->resolved_name = expr->resolved_name;
    out->variant_index = expr->variant_index;
    out->inclusive = expr->inclusive;
    out->has_start = expr->has_start;
    out->has_end = expr->has_end;
    if (expr->lambda != NULL) {
        out->lambda = (FreyaIrFunction *)freya_arena_alloc(
            lower->arena, sizeof *out->lambda);
        lower_function(lower, expr->lambda, out->lambda);
    }
    lower_captures(lower, &expr->captures, &out->captures);
    out->core_method = expr->core_method;
    out->is_field_call = expr->is_field_call;
    for (i = 0; i < expr->arg_names.count; i++) {
        const char *name =
            *(const char *const *)freya_vec_get(&expr->arg_names, i);
        FREYA_VEC_PUSH(lower->arena, &out->arg_names, const char *,
                       name);
    }
    out->pack_variadic = expr->pack_variadic;
    out->variadic_count = expr->variadic_count;
    out->otherwise_return = lower_type(lower, expr->otherwise_return);
    out->otherwise_is_result = expr->otherwise_is_result;
    out->otherwise_absent = expr->otherwise_absent;
    out->otherwise_boundary = expr->otherwise_boundary;
    out->std_id = expr->std_id;
    out->trait_name = expr->trait_name;
    for (i = 0; i < expr->interp_parts.count; i++) {
        const FreyaInterpPart *part =
            (const FreyaInterpPart *)freya_vec_get(
                &expr->interp_parts, i);
        FreyaIrInterpPart out_part;
        out_part.text = part->text;
        out_part.length = part->length;
        out_part.format_width = part->format_width;
        out_part.format_precision = part->format_precision;
        FREYA_VEC_PUSH(lower->arena, &out->interp_parts,
                       FreyaIrInterpPart, out_part);
    }
    for (i = 0; i < expr->dynamic_vtable.count; i++) {
        const FreyaDynamicVtableEntry *entry =
            (const FreyaDynamicVtableEntry *)freya_vec_get(
                &expr->dynamic_vtable, i);
        FreyaIrDynamicVtableEntry out_entry;
        memset(&out_entry, 0, sizeof out_entry);
        out_entry.name = entry->name;
        out_entry.trait_name = entry->trait_name;
        out_entry.slot = entry->slot;
        lower_type_vec(lower, &entry->type_args, &out_entry.type_args);
        FREYA_VEC_PUSH(lower->arena, &out->dynamic_vtable,
                       FreyaIrDynamicVtableEntry, out_entry);
    }
    out->dynamic_mode = expr->dynamic_mode;
    out->is_constructor_construction = expr->is_constructor_construction;
    out->construction_omits_fields = expr->construction_omits_fields;
    out->reflect_type = lower_type(lower, expr->reflect_type);
    out->convert_type = lower_type(lower, expr->convert_type);
    out->convert_method = expr->convert_method;
    out->qualified_call = expr->qualified_call;
    out->is_new_expr = expr->is_new_expr;
    out->is_reference_context = expr->is_reference_context;
    out->reference_wrap = expr->reference_wrap;
    out->is_reference_result = expr->is_reference_result;
    out->identity_equality = expr->identity_equality;
    out->receiver_is_reference = expr->receiver_is_reference;
    out->receiver_is_reference_self =
        expr->receiver_is_reference_self;
    out->receiver_is_place = expr->receiver_is_place;
    return out;
}

static FreyaIrStmt *lower_stmt(Lower *lower, const FreyaStmt *stmt) {
    FreyaIrStmt *out;
    size_t i;
    if (stmt == NULL) {
        return NULL;
    }
    out = freya_ir_stmt_new(lower->arena, stmt->kind, stmt->span);
    out->name = stmt->name;
    out->is_mutable = stmt->is_mutable;
    out->is_reference = stmt->is_reference;
    out->is_rebind = stmt->is_rebind;
    out->declared = lower_type(lower, stmt->declared);
    out->expr = lower_expr(lower, stmt->expr);
    out->target = lower_expr(lower, stmt->target);
    out->range_end = lower_expr(lower, stmt->range_end);
    for (i = 0; i < stmt->branches.count; i++) {
        const FreyaBranch *branch =
            (const FreyaBranch *)freya_vec_get(&stmt->branches, i);
        FreyaIrBranch out_branch;
        size_t j;
        memset(&out_branch, 0, sizeof out_branch);
        out_branch.condition = lower_expr(lower, branch->condition);
        freya_vec_init(&out_branch.body, sizeof(FreyaIrStmt *));
        for (j = 0; j < branch->body.count; j++) {
            FreyaIrStmt *inner = lower_stmt(
                lower,
                *(FreyaStmt *const *)freya_vec_get(&branch->body, j));
            FREYA_VEC_PUSH(lower->arena, &out_branch.body,
                           FreyaIrStmt *, inner);
        }
        FREYA_VEC_PUSH(lower->arena, &out->branches, FreyaIrBranch,
                       out_branch);
    }
    for (i = 0; i < stmt->body.count; i++) {
        FreyaIrStmt *inner = lower_stmt(
            lower, *(FreyaStmt *const *)freya_vec_get(&stmt->body, i));
        FREYA_VEC_PUSH(lower->arena, &out->body, FreyaIrStmt *, inner);
    }
    for (i = 0; i < stmt->arms.count; i++) {
        FreyaIrMatchArm arm;
        lower_arm(lower,
                  (const FreyaMatchArm *)freya_vec_get(&stmt->arms, i),
                  &arm);
        FREYA_VEC_PUSH(lower->arena, &out->arms, FreyaIrMatchArm, arm);
    }
    for (i = 0; i < stmt->select_arms.count; i++) {
        const FreyaSelectArm *arm = (const FreyaSelectArm *)
            freya_vec_get(&stmt->select_arms, i);
        FreyaIrSelectArm out_arm;
        size_t j;
        memset(&out_arm, 0, sizeof out_arm);
        out_arm.kind = arm->kind;
        out_arm.span = arm->span;
        out_arm.binding = arm->binding;
        out_arm.binding_span = arm->binding_span;
        out_arm.binding_type = lower_type(lower, arm->binding_type);
        out_arm.binding_is_captured = arm->binding_is_captured;
        out_arm.binding_is_mutable = arm->binding_is_mutable;
        out_arm.binding_is_reference = arm->binding_is_reference;
        out_arm.channel = lower_expr(lower, arm->channel);
        out_arm.value = lower_expr(lower, arm->value);
        freya_vec_init(&out_arm.body, sizeof(FreyaIrStmt *));
        for (j = 0; j < arm->body.count; j++) {
            FreyaIrStmt *inner = lower_stmt(
                lower,
                *(FreyaStmt *const *)freya_vec_get(&arm->body, j));
            FREYA_VEC_PUSH(lower->arena, &out_arm.body,
                           FreyaIrStmt *, inner);
        }
        FREYA_VEC_PUSH(lower->arena, &out->select_arms,
                       FreyaIrSelectArm, out_arm);
    }
    lower_type_vec(lower, &stmt->type_args, &out->type_args);
    out->op = stmt->op;
    out->is_compound = stmt->is_compound;
    out->iterable_kind = stmt->iterable_kind;
    out->is_captured = stmt->is_captured;
    out->resolved_name = stmt->resolved_name;
    out->trait_name = stmt->trait_name;
    for (i = 0; i < stmt->bindings.count; i++) {
        const FreyaBinding *binding =
            (const FreyaBinding *)freya_vec_get(&stmt->bindings, i);
        FreyaIrBinding out_binding;
        out_binding.name = binding->name;
        out_binding.span = binding->span;
        out_binding.type = lower_type(lower, binding->type);
        out_binding.is_captured = binding->is_captured;
        out_binding.is_reference = binding->is_reference;
        out_binding.is_mutable = binding->is_mutable;
        FREYA_VEC_PUSH(lower->arena, &out->bindings, FreyaIrBinding,
                       out_binding);
    }
    out->dynamic_slot = stmt->dynamic_slot;
    return out;
}

static void lower_function(Lower *lower, const FreyaFunction *from,
                           FreyaIrFunction *to) {
    size_t i;
    memset(to, 0, sizeof *to);
    to->name = from->name;
    to->span = from->span;
    to->is_pub = from->is_pub;
    to->file = from->file;
    lower_type_params(lower, &from->type_params, &to->type_params);
    freya_vec_init(&to->params, sizeof(FreyaIrParam));
    for (i = 0; i < from->params.count; i++) {
        const FreyaParam *param =
            (const FreyaParam *)freya_vec_get(&from->params, i);
        FreyaIrParam out;
        memset(&out, 0, sizeof out);
        out.name = param->name;
        out.span = param->span;
        out.type = lower_type(lower, param->type);
        out.is_mutable = param->is_mutable;
        out.is_reference = param->is_reference;
        out.is_captured = param->is_captured;
        out.default_value = lower_expr(lower, param->default_value);
        out.is_variadic = param->is_variadic;
        FREYA_VEC_PUSH(lower->arena, &to->params, FreyaIrParam, out);
    }
    lower_captures(lower, &from->captures, &to->captures);
    to->return_type = lower_type(lower, from->return_type);
    to->return_is_reference = from->return_is_reference;
    freya_vec_init(&to->body, sizeof(FreyaIrStmt *));
    for (i = 0; i < from->body.count; i++) {
        FreyaIrStmt *stmt = lower_stmt(
            lower, *(FreyaStmt *const *)freya_vec_get(&from->body, i));
        FREYA_VEC_PUSH(lower->arena, &to->body, FreyaIrStmt *, stmt);
    }
    to->inline_hint =
        freya_annotation_inline_hint(&from->annotations);
    to->is_method = from->is_method;
    to->is_lambda = from->is_lambda;
    to->is_generator = from->is_generator;
    to->is_async = from->is_async;
    to->is_foreign = from->is_foreign;
    to->is_foreign_variadic = from->is_foreign_variadic;
    to->foreign_library = from->foreign_library;
    to->foreign_symbol = from->foreign_symbol;
    to->is_native = from->is_native;
    to->native_name = from->native_name;
    to->native_index = from->native_index;
    to->has_body = from->has_body;
    to->is_test = from->is_test;
    to->test_skip = from->test_skip;
    to->test_name = from->test_name;
    to->comment_output = from->comment_output;
    to->is_setup = from->is_setup;
    to->is_teardown = from->is_teardown;
    to->is_class_member = from->is_class_member;
    to->is_static = from->is_static;
    to->is_constructor = from->is_constructor;
    to->is_property = from->is_property;
    to->is_property_setter = from->is_property_setter;
    to->in_entry_module = from->in_entry_module;
    to->is_unsafe = from->is_unsafe;
    to->in_stdlib_module = from->in_stdlib_module;
}

void freya_ir_lower_program(FreyaArena *arena,
                            const FreyaProgram *program,
                            FreyaIrProgram *out) {
    Lower lower;
    size_t i;
    lower.arena = arena;
    lower.program = program;
    freya_ir_program_init(out);
    for (i = 0; i < program->functions.count; i++) {
        FreyaIrFunction function;
        lower_function(
            &lower,
            (const FreyaFunction *)freya_vec_get(&program->functions,
                                                 i),
            &function);
        FREYA_VEC_PUSH(arena, &out->functions, FreyaIrFunction,
                       function);
    }
    for (i = 0; i < program->structs.count; i++) {
        const FreyaStructDecl *decl =
            (const FreyaStructDecl *)freya_vec_get(&program->structs,
                                                   i);
        FreyaIrStructDecl out_decl;
        size_t j;
        memset(&out_decl, 0, sizeof out_decl);
        out_decl.name = decl->name;
        out_decl.span = decl->span;
        out_decl.is_pub = decl->is_pub;
        out_decl.file = decl->file;
        lower_type_params(&lower, &decl->type_params,
                          &out_decl.type_params);
        freya_vec_init(&out_decl.fields, sizeof(FreyaIrStructField));
        for (j = 0; j < decl->fields.count; j++) {
            const FreyaStructField *field =
                (const FreyaStructField *)freya_vec_get(&decl->fields,
                                                        j);
            FreyaIrStructField out_field;
            out_field.name = field->name;
            out_field.span = field->span;
            out_field.type = lower_type(&lower, field->type);
            out_field.is_pub = field->is_pub;
            out_field.is_reference = field->is_reference;
            out_field.is_mutable = field->is_mutable;
            out_field.initializer =
                lower_expr(&lower, field->initializer);
            FREYA_VEC_PUSH(arena, &out_decl.fields,
                           FreyaIrStructField, out_field);
        }
        out_decl.is_builtin = decl->is_builtin;
        out_decl.representation = decl->representation;
        out_decl.is_class = decl->is_class;
        FREYA_VEC_PUSH(arena, &out->structs, FreyaIrStructDecl,
                       out_decl);
    }
    for (i = 0; i < program->enums.count; i++) {
        const FreyaEnumDecl *decl =
            (const FreyaEnumDecl *)freya_vec_get(&program->enums, i);
        FreyaIrEnumDecl out_decl;
        size_t j;
        memset(&out_decl, 0, sizeof out_decl);
        out_decl.name = decl->name;
        out_decl.span = decl->span;
        out_decl.is_pub = decl->is_pub;
        out_decl.is_builtin = decl->is_builtin;
        out_decl.file = decl->file;
        lower_type_params(&lower, &decl->type_params,
                          &out_decl.type_params);
        freya_vec_init(&out_decl.variants,
                       sizeof(FreyaIrEnumVariant));
        for (j = 0; j < decl->variants.count; j++) {
            const FreyaEnumVariant *variant =
                (const FreyaEnumVariant *)freya_vec_get(
                    &decl->variants, j);
            FreyaIrEnumVariant out_variant;
            out_variant.name = variant->name;
            out_variant.span = variant->span;
            out_variant.payload = lower_type(&lower, variant->payload);
            FREYA_VEC_PUSH(arena, &out_decl.variants,
                           FreyaIrEnumVariant, out_variant);
        }
        FREYA_VEC_PUSH(arena, &out->enums, FreyaIrEnumDecl, out_decl);
    }
    for (i = 0; i < program->implement_blocks.count; i++) {
        const FreyaImplementDecl *decl =
            (const FreyaImplementDecl *)freya_vec_get(&program->implement_blocks, i);
        FreyaIrImplementDecl out_decl;
        size_t j;
        memset(&out_decl, 0, sizeof out_decl);
        out_decl.receiver = lower_type(&lower, decl->receiver);
        out_decl.span = decl->span;
        out_decl.file = decl->file;
        lower_type_params(&lower, &decl->type_params,
                          &out_decl.type_params);
        freya_vec_init(&out_decl.methods, sizeof(FreyaIrFunction));
        for (j = 0; j < decl->methods.count; j++) {
            FreyaIrFunction method;
            lower_function(
                &lower,
                (const FreyaFunction *)freya_vec_get(&decl->methods,
                                                     j),
                &method);
            FREYA_VEC_PUSH(arena, &out_decl.methods, FreyaIrFunction,
                           method);
        }
        out_decl.trait_name = decl->trait_name;
        out_decl.trait_module_alias = decl->trait_module_alias;
        lower_type_vec(&lower, &decl->trait_args,
                       &out_decl.trait_args);
        out_decl.is_class_body = decl->is_class_body;
        FREYA_VEC_PUSH(arena, &out->implement_blocks, FreyaIrImplementDecl, out_decl);
    }
    for (i = 0; i < program->traits.count; i++) {
        const FreyaTraitDecl *decl =
            (const FreyaTraitDecl *)freya_vec_get(&program->traits, i);
        FreyaIrTraitDecl out_decl;
        size_t j;
        memset(&out_decl, 0, sizeof out_decl);
        out_decl.name = decl->name;
        out_decl.span = decl->span;
        out_decl.is_pub = decl->is_pub;
        out_decl.is_builtin = decl->is_builtin;
        out_decl.file = decl->file;
        lower_type_params(&lower, &decl->type_params,
                          &out_decl.type_params);
        lower_bounds(&lower, &decl->supertraits,
                     &out_decl.supertraits);
        freya_vec_init(&out_decl.methods, sizeof(FreyaIrFunction));
        for (j = 0; j < decl->methods.count; j++) {
            FreyaIrFunction method;
            lower_function(
                &lower,
                (const FreyaFunction *)freya_vec_get(&decl->methods,
                                                     j),
                &method);
            FREYA_VEC_PUSH(arena, &out_decl.methods, FreyaIrFunction,
                           method);
        }
        FREYA_VEC_PUSH(arena, &out->traits, FreyaIrTraitDecl,
                       out_decl);
    }
    for (i = 0; i < program->aliases.count; i++) {
        const FreyaAliasDecl *decl =
            (const FreyaAliasDecl *)freya_vec_get(&program->aliases,
                                                  i);
        FreyaIrAliasDecl out_decl;
        memset(&out_decl, 0, sizeof out_decl);
        out_decl.name = decl->name;
        out_decl.span = decl->span;
        out_decl.is_pub = decl->is_pub;
        out_decl.file = decl->file;
        out_decl.type = lower_type(&lower, decl->type);
        FREYA_VEC_PUSH(arena, &out->aliases, FreyaIrAliasDecl,
                       out_decl);
    }
    for (i = 0; i < program->constants.count; i++) {
        const FreyaConstantDecl *decl =
            (const FreyaConstantDecl *)freya_vec_get(&program->constants,
                                                  i);
        FreyaIrConstantDecl out_decl;
        memset(&out_decl, 0, sizeof out_decl);
        out_decl.name = decl->name;
        out_decl.span = decl->span;
        out_decl.is_pub = decl->is_pub;
        out_decl.file = decl->file;
        out_decl.type = lower_type(&lower, decl->type);
        out_decl.value = lower_expr(&lower, decl->value);
        FREYA_VEC_PUSH(arena, &out->constants, FreyaIrConstantDecl,
                       out_decl);
    }
}
