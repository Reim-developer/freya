#include "checker/internal.h"

#include <stdlib.h>

/* Whole-program checking: declaration validation order, struct
   cycles, and the freya_check entry points. Function signature
   and body checking live in checker_function.c. */

/* A constant string may be written as a concatenation of
   string literals across lines; fold it to one literal so
   the constant stays a compile-time literal. */
static int fold_constant_string(FreyaChecker *checker,
                                FreyaExpr *expr, char **out,
                                size_t *length) {
    if (expr->kind == FREYA_EXPR_STRING) {
        *out = freya_arena_strndup(checker->arena, expr->text,
                                   expr->text_length);
        *length = expr->text_length;
        return 1;
    }
    if (expr->kind == FREYA_EXPR_BINARY &&
        expr->op == FREYA_OP_ADD) {
        char *left = NULL;
        char *right = NULL;
        size_t left_length = 0;
        size_t right_length = 0;
        if (!fold_constant_string(checker, expr->left, &left,
                                  &left_length) ||
            !fold_constant_string(checker, expr->right, &right,
                                  &right_length)) {
            return 0;
        }
        *out = freya_arena_alloc(checker->arena,
                                 left_length + right_length + 1);
        memcpy(*out, left, left_length);
        memcpy(*out + left_length, right, right_length);
        (*out)[left_length + right_length] = '\0';
        *length = left_length + right_length;
        return 1;
    }
    return 0;
}

static int test_block_included(const FreyaChecker *checker,
                               const FreyaFunction *function) {
    if (function->is_comment_example ||
        (!function->is_test && !function->is_setup &&
         !function->is_teardown)) {
        return 1;
    }
    if (!checker->options.include_tests) {
        return 0;
    }
    return !checker->options.entry_tests_only ||
           function->in_entry_module;
}

/* Source native declarations carry no index until here. Assign
   each one past every index a synthesized declaration already
   owns (embedding registrations), so an
   unregistered declaration selects no callback and the VM
   reports it at the call site, and a registered declaration
   the embedding layer already matched keeps its index. */
static void assign_host_indices(FreyaProgram *program) {
    size_t next = 0;
    size_t i;
    for (i = 0; i < program->functions.count; i++) {
        const FreyaFunction *function =
            (const FreyaFunction *)freya_vec_get(
                &program->functions, i);
        if (function->is_native &&
            function->native_index != (size_t)-1 &&
            function->native_index >= next) {
            next = function->native_index + 1;
        }
    }
    for (i = 0; i < program->functions.count; i++) {
        FreyaFunction *function =
            (FreyaFunction *)freya_vec_get(&program->functions, i);
        if (function->is_native &&
            function->native_index == (size_t)-1) {
            function->native_index = next++;
        }
    }
}

/* Struct names a user declaration may not take: the builtin
   generic types and enum variants the checker resolves by
   name, plus any trait or enum already declared. The table
   is the whole list; a name absent here (Channel, Future,
   Task) is an ordinary struct name. */
static int struct_name_is_reserved(FreyaChecker *checker,
                                   const char *name) {
    static const char *const RESERVED[] = {
        "Maybe", "Map",    "Set",      "Result",
        "Pair",   "JsonValue", "Function", "Iterator",
        "Some",   "None",   "Success",       "Failure",
    };
    size_t i;
    for (i = 0; i < sizeof RESERVED / sizeof RESERVED[0]; i++) {
        if (strcmp(name, RESERVED[i]) == 0) {
            return 1;
        }
    }
    return freya_checker_is_builtin_trait_name(name) ||
           freya_checker_find_trait(checker, name) != NULL ||
           freya_checker_find_enum(checker, name) != NULL;
}

static void validate_structs(FreyaChecker *checker) {
    size_t i;
    size_t j;
    FreyaCheckerStructCycle cycle;
    size_t struct_bytes =
        checker->program->structs.count == 0 ? 1 : checker->program->structs.count;
    cycle.checker = checker;
    cycle.state =
        (unsigned char *)freya_arena_alloc(checker->arena, struct_bytes);
    cycle.cyclic =
        (unsigned char *)freya_arena_alloc(checker->arena, struct_bytes);
    memset(cycle.state, 0, struct_bytes);
    memset(cycle.cyclic, 0, struct_bytes);
    FreyaNameIndex seen;
    freya_name_index_init(&seen, checker->program->structs.count);
    for (i = 0; i < checker->program->structs.count; i++) {
        FreyaStructDecl *decl =
            (FreyaStructDecl *)freya_vec_get(&checker->program->structs, i);
        checker->diags->current_file = decl->file;
        checker->type_params = &decl->type_params;
        checker->extra_type_params = NULL;
        freya_checker_validate_type_params(checker, &decl->type_params, decl->name);
        freya_checker_validate_bounds(checker, &decl->type_params);
        {
            FreyaVec types;
            size_t t;
            freya_vec_init(&types, sizeof(FreyaType *));
            for (t = 0; t < decl->fields.count; t++) {
                const FreyaStructField *field =
                    (const FreyaStructField *)freya_vec_get(
                        &decl->fields, t);
                if (field->type != NULL) {
                    FREYA_VEC_PUSH(checker->arena, &types, FreyaType *,
                                   field->type);
                }
            }
            if (decl->is_class) {
                /* A class parameter may be used only by a
                   method signature. */
                size_t b;
                for (b = 0;
                     b < checker->program->implement_blocks.count;
                     b++) {
                    const FreyaImplementDecl *body =
                        (const FreyaImplementDecl *)freya_vec_get(
                            &checker->program->implement_blocks, b);
                    size_t m;
                    if (!body->is_class_body ||
                        body->receiver == NULL ||
                        body->receiver->struct_name == NULL ||
                        strcmp(body->receiver->struct_name,
                               decl->name) != 0) {
                        continue;
                    }
                    for (m = 0; m < body->methods.count; m++) {
                        const FreyaFunction *method =
                            (const FreyaFunction *)freya_vec_get(
                                &body->methods, m);
                        size_t q;
                        for (q = 0; q < method->params.count; q++) {
                            const FreyaParam *param =
                                (const FreyaParam *)freya_vec_get(
                                    &method->params, q);
                            if (param->type != NULL) {
                                FREYA_VEC_PUSH(checker->arena, &types,
                                               FreyaType *,
                                               param->type);
                            }
                        }
                        if (method->return_type != NULL) {
                            FREYA_VEC_PUSH(checker->arena, &types,
                                           FreyaType *,
                                           method->return_type);
                        }
                    }
                }
            }
            freya_checker_check_unused_type_params(
                checker, &decl->type_params, decl->name, &types);
        }
        {
            size_t dups = freya_checker_seen_record(&seen, decl->name);
            while (dups > 0) {
                dups--;
                freya_checker_diag(checker, decl->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                    "structure '%s' is already declared",
                     decl->name);
            }
        }
        if (!decl->is_builtin && decl->name != NULL &&
            struct_name_is_reserved(checker, decl->name)) {
            freya_checker_diag(checker, decl->span, FREYA_DIAG_NAME_DUPLICATE,
                 "structure name '%s' collides with an enumeration, trait, or builtin type",
                 decl->name);
        }
        if (decl->fields.count == 0 && !decl->is_class) {
            freya_checker_diag(checker, decl->span, FREYA_DIAG_TYPE_INVALID,
                 "structure '%s' must declare at least one field", decl->name);
        }
        {
            FreyaNameIndex field_seen;
            int field_index =
                decl->fields.count > FREYA_CHECKER_SEEN_INDEX_THRESHOLD;
            if (field_index) {
                freya_name_index_init(&field_seen,
                                      decl->fields.count);
            }
            for (j = 0; j < decl->fields.count; j++) {
                FreyaStructField *field =
                    (FreyaStructField *)freya_vec_get(&decl->fields, j);
                size_t dups;
                freya_checker_validate_type(checker, field->type, 0, "a structure field");
                if (field->is_reference) {
                    freya_checker_reference_kind_allowed(
                        checker, field->type, field->span,
                        "a reference field");
                    if (decl->representation != FREYA_REPR_NONE) {
                        freya_checker_diag(
                            checker, field->span,
                            FREYA_DIAG_FFI_SIGNATURE,
                            "represented structure '%s' cannot "
                            "have reference field '%s'; a "
                            "reference cell has no declared "
                            "layout",
                            decl->name, field->name);
                    }
                }
                dups = freya_checker_member_duplicates(&field_seen, field_index,
                                         &decl->fields, j,
                                         field->name);
                while (dups > 0) {
                    dups--;
                    freya_checker_diag(checker, field->span,
                        FREYA_DIAG_NAME_DUPLICATE,
                         "field '%s' is declared twice in structure '%s'",
                         field->name, decl->name);
                }
            }
            if (field_index) {
                freya_name_index_free(&field_seen);
            }
        }
        if (decl->is_class) {
            /* Property names share the member namespace with
               fields, and a getter/setter pair must agree on the
               property type. */
            size_t a;
            for (a = 0; a < checker->program->implement_blocks.count; a++) {
                const FreyaImplementDecl *implement =
                    (const FreyaImplementDecl *)freya_vec_get(
                        &checker->program->implement_blocks, a);
                size_t b;
                if (!implement->is_class_body ||
                    implement->receiver->struct_name == NULL ||
                    strcmp(implement->receiver->struct_name, decl->name) !=
                        0) {
                    continue;
                }
                for (b = 0; b < implement->methods.count; b++) {
                    const FreyaFunction *method =
                        (const FreyaFunction *)freya_vec_get(
                            &implement->methods, b);
                    const char *prop;
                    size_t f;
                    if (!method->is_property) {
                        continue;
                    }
                    prop = method->is_property_setter
                               ? method->name + 5
                               : method->name;
                    for (f = 0; f < decl->fields.count; f++) {
                        const FreyaStructField *field =
                            (const FreyaStructField *)freya_vec_get(
                                &decl->fields, f);
                        if (strcmp(field->name, prop) == 0) {
                            freya_checker_diag(
                                checker, method->span,
                                    FREYA_DIAG_NAME_DUPLICATE,
                                "property '%s' collides with the "
                                "field of the same name in class "
                                "'%s'",
                                prop, decl->name);
                        }
                    }
                    if (method->is_property_setter &&
                        method->params.count == 2) {
                        size_t g;
                        for (g = 0; g < implement->methods.count; g++) {
                            const FreyaFunction *getter =
                                (const FreyaFunction *)freya_vec_get(
                                    &implement->methods, g);
                            if (getter->is_property &&
                                !getter->is_property_setter &&
                                strcmp(getter->name, prop) == 0) {
                                const FreyaParam *value =
                                    (const FreyaParam *)freya_vec_get(
                                        &method->params, 1);
                                if (!freya_type_equal(
                                        getter->return_type,
                                        value->type)) {
                                    char expected[160];
                                    char actual[160];
                                    freya_checker_diag(
                                        checker, value->span,
                                            FREYA_DIAG_TYPE_MISMATCH,
                                        "property '%s' setter value "
                                        "type %s does not match the "
                                        "getter type %s",
                                        prop,
                                        freya_type_name(
                                            value->type, actual,
                                            sizeof actual),
                                        freya_type_name(
                                            getter->return_type,
                                            expected,
                                            sizeof expected));
                                }
                            }
                        }
                    }
                }
            }
        }
        if (freya_checker_struct_cycle(&cycle, decl)) {
            freya_checker_diag(checker, decl->span,
                FREYA_DIAG_TYPE_RECURSIVE,
                 "structure '%s' contains itself by value", decl->name);
        }
    }

    freya_name_index_free(&seen);
}

static void validate_enums(FreyaChecker *checker) {
    size_t i;
    size_t j;
    FreyaNameIndex seen;
    freya_name_index_init(&seen, checker->program->enums.count);
    for (i = 0; i < checker->program->enums.count; i++) {
        FreyaEnumDecl *decl =
            (FreyaEnumDecl *)freya_vec_get(&checker->program->enums, i);
        checker->diags->current_file = decl->file;
        checker->type_params = &decl->type_params;
        checker->extra_type_params = NULL;
        freya_checker_validate_type_params(checker, &decl->type_params, decl->name);
        freya_checker_validate_bounds(checker, &decl->type_params);
        {
            FreyaVec types;
            size_t t;
            freya_vec_init(&types, sizeof(FreyaType *));
            for (t = 0; t < decl->variants.count; t++) {
                const FreyaEnumVariant *variant =
                    (const FreyaEnumVariant *)freya_vec_get(
                        &decl->variants, t);
                if (variant->payload != NULL) {
                    FREYA_VEC_PUSH(checker->arena, &types, FreyaType *,
                                   variant->payload);
                }
            }
            freya_checker_check_unused_type_params(
                checker, &decl->type_params, decl->name, &types);
        }
        {
            size_t dups = freya_checker_seen_record(&seen, decl->name);
            while (dups > 0) {
                dups--;
                freya_checker_diag(checker, decl->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                     "enumeration '%s' is already declared", decl->name);
            }
        }
        if (!decl->is_builtin && decl->name != NULL &&
            (strcmp(decl->name, "Some") == 0 ||
             strcmp(decl->name, "None") == 0 ||
             strcmp(decl->name, "Success") == 0 ||
             strcmp(decl->name, "Failure") == 0 ||
             strcmp(decl->name, "Maybe") == 0 ||
                 strcmp(decl->name, "Map") == 0 ||
                 strcmp(decl->name, "Set") == 0 ||
             strcmp(decl->name, "Result") == 0 ||
             strcmp(decl->name, "Pair") == 0 ||
             strcmp(decl->name, "JsonValue") == 0 ||
             strcmp(decl->name, "Function") == 0 ||
             freya_checker_is_builtin_trait_name(decl->name) ||
             freya_checker_find_trait(checker, decl->name) != NULL ||
             strcmp(decl->name, "Iterator") == 0)) {
            freya_checker_diag(checker, decl->span, FREYA_DIAG_TYPE_INVALID,
                 "enumeration name '%s' is reserved for a builtin type, trait, or variant",
                 decl->name);
        }
        if (decl->variants.count == 0) {
            freya_checker_diag(checker, decl->span, FREYA_DIAG_TYPE_INVALID,
                 "enumeration '%s' must declare at least one variant",
                 decl->name);
        }
        {
            FreyaNameIndex variant_seen;
            int variant_index =
                decl->variants.count > FREYA_CHECKER_SEEN_INDEX_THRESHOLD;
            if (variant_index) {
                freya_name_index_init(&variant_seen,
                                      decl->variants.count);
            }
            for (j = 0; j < decl->variants.count; j++) {
                FreyaEnumVariant *variant =
                    (FreyaEnumVariant *)freya_vec_get(&decl->variants, j);
                size_t dups;
                if (variant->payload != NULL) {
                    freya_checker_validate_type(checker, variant->payload, 0,
                                  "a variant payload");
                }
                dups = freya_checker_member_duplicates(&variant_seen, variant_index,
                                         &decl->variants, j,
                                         variant->name);
                while (dups > 0) {
                    dups--;
                    freya_checker_diag(checker, variant->span,
                        FREYA_DIAG_NAME_DUPLICATE,
                         "variant '%s' is declared twice in enumeration '%s'",
                         variant->name, decl->name);
                }
            }
            if (variant_index) {
                freya_name_index_free(&variant_seen);
            }
        }
    }

    freya_name_index_free(&seen);
}

static void validate_aliases(FreyaChecker *checker) {
    size_t i;
    FreyaNameIndex seen;
    freya_name_index_init(&seen, checker->program->aliases.count);
    for (i = 0; i < checker->program->aliases.count; i++) {
        FreyaAliasDecl *decl =
            (FreyaAliasDecl *)freya_vec_get(&checker->program->aliases, i);
        checker->diags->current_file = decl->file;
        checker->type_params = NULL;
        checker->extra_type_params = NULL;
        {
            size_t dups = freya_checker_seen_record(&seen, decl->name);
            while (dups > 0) {
                dups--;
                freya_checker_diag(checker, decl->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                     "type alias '%s' is already declared", decl->name);
            }
        }
        if (freya_checker_find_struct(checker, decl->name) != NULL ||
            freya_checker_find_enum(checker, decl->name) != NULL ||
            freya_checker_find_trait(checker, decl->name) != NULL ||
            freya_checker_is_builtin_name(decl->name)) {
            freya_checker_diag(checker, decl->span, FREYA_DIAG_NAME_DUPLICATE,
                 "type alias '%s' collides with a declared type", decl->name);
        }
        {
            FreyaType *probe = freya_checker_make_type(
                checker, FREYA_TYPE_STRUCT, decl->span);
            probe->struct_name = decl->name;
            freya_checker_validate_type(checker, probe, 0, "a type alias");
        }
    }
    freya_name_index_free(&seen);
}

static void validate_constants(FreyaChecker *checker) {
    size_t i;
    FreyaNameIndex seen;
    freya_name_index_init(&seen, checker->program->constants.count);
    for (i = 0; i < checker->program->constants.count; i++) {
        FreyaConstantDecl *decl =
            (FreyaConstantDecl *)freya_vec_get(&checker->program->constants, i);
        FreyaType *actual;
        checker->diags->current_file = decl->file;
        checker->type_params = NULL;
        checker->extra_type_params = NULL;
        {
            size_t dups = freya_checker_seen_record(&seen, decl->name);
            while (dups > 0) {
                dups--;
                freya_checker_diag(checker, decl->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                     "constant '%s' is already declared", decl->name);
            }
        }
        if (freya_checker_find_function(checker, decl->name) != NULL ||
            freya_checker_is_builtin_name(decl->name)) {
            freya_checker_diag(checker, decl->span, FREYA_DIAG_NAME_DUPLICATE,
                 "constant '%s' collides with a function or builtin",
                 decl->name);
        }
        if (decl->type == NULL) {
            freya_checker_symbols_truncate(checker, 0);
            checker->scope_depth = 0;
            checker->lambdas.count = 0;
            actual = freya_checker_check_expr(checker, decl->value,
                                              NULL);
            decl->type = actual;
            if (decl->annotation_missing) {
                char what[192];
                char prefix[224];
                snprintf(what, sizeof what, "constant '%s'",
                         decl->name);
                snprintf(prefix, sizeof prefix, "CONSTANT %s",
                         decl->name);
                freya_checker_diag_missing_annotation(
                    checker, decl->name_span, what, actual, prefix,
                    " = value");
            }
        }
        freya_checker_validate_type(checker, decl->type, 0, "a constant");
        if (!freya_kind_is_numeric(decl->type->kind) &&
            decl->type->kind != FREYA_TYPE_BOOLEAN &&
            decl->type->kind != FREYA_TYPE_CHARACTER &&
            decl->type->kind != FREYA_TYPE_STRING) {
            freya_checker_diag(checker, decl->span, FREYA_DIAG_TYPE_MISMATCH,
                 "constants must have a numeric, boolean, character, or "
                 "string type");
        }
        if (decl->value->kind == FREYA_EXPR_BINARY) {
            char *folded = NULL;
            size_t folded_length = 0;
            if (fold_constant_string(checker, decl->value, &folded,
                                     &folded_length)) {
                FreyaExpr *literal = freya_arena_alloc(
                    checker->arena, sizeof *literal);
                memset(literal, 0, sizeof *literal);
                literal->kind = FREYA_EXPR_STRING;
                literal->span = decl->value->span;
                literal->text = folded;
                literal->text_length = folded_length;
                literal->core_method = -1;
                decl->value = literal;
            }
        }
        if (!((decl->value->kind == FREYA_EXPR_INTEGER ||
               decl->value->kind == FREYA_EXPR_FLOAT ||
               decl->value->kind == FREYA_EXPR_BOOLEAN ||
               decl->value->kind == FREYA_EXPR_STRING) ||
              (decl->value->kind == FREYA_EXPR_UNARY &&
               decl->value->op == FREYA_OP_NEG &&
               (decl->value->left->kind == FREYA_EXPR_INTEGER ||
                decl->value->left->kind == FREYA_EXPR_FLOAT)))) {
            freya_checker_diag(checker, decl->value->span,
                FREYA_DIAG_TYPE_MISMATCH,
                 "constant value must be a literal");
        }
        if (!decl->annotation_missing) {
            freya_checker_symbols_truncate(checker, 0);
            checker->scope_depth = 0;
            checker->lambdas.count = 0;
            actual = freya_checker_check_expr(checker, decl->value, decl->type);
            freya_checker_expect_type(checker, decl->value->span, decl->type,
                                      actual, "constant type mismatch");
        }
    }

    freya_name_index_free(&seen);
}

static void validate_traits(FreyaChecker *checker) {
    size_t i;
    size_t j;
    FreyaNameIndex seen;
    freya_name_index_init(&seen, checker->program->traits.count);
    for (i = 0; i < checker->program->traits.count; i++) {
        FreyaTraitDecl *decl =
            (FreyaTraitDecl *)freya_vec_get(&checker->program->traits, i);
        FreyaVec *context;
        checker->diags->current_file = decl->file;
        context = freya_checker_trait_context(checker, decl);
        checker->type_params = context;
        checker->extra_type_params = NULL;
        freya_checker_validate_type_params(checker, &decl->type_params, decl->name);
        freya_checker_validate_bounds(checker, &decl->type_params);
        {
            FreyaVec types;
            size_t t;
            freya_vec_init(&types, sizeof(FreyaType *));
            for (t = 0; t < decl->supertraits.count; t++) {
                const FreyaBound *super =
                    (const FreyaBound *)freya_vec_get(
                        &decl->supertraits, t);
                size_t q;
                for (q = 0; q < super->type_args.count; q++) {
                    FREYA_VEC_PUSH(
                        checker->arena, &types, FreyaType *,
                        *(FreyaType *const *)freya_vec_get(
                            &super->type_args, q));
                }
            }
            for (t = 0; t < decl->methods.count; t++) {
                const FreyaFunction *method =
                    (const FreyaFunction *)freya_vec_get(
                        &decl->methods, t);
                size_t q;
                for (q = 0; q < method->params.count; q++) {
                    const FreyaParam *param =
                        (const FreyaParam *)freya_vec_get(
                            &method->params, q);
                    if (param->type != NULL) {
                        FREYA_VEC_PUSH(checker->arena, &types,
                                       FreyaType *, param->type);
                    }
                }
                if (method->return_type != NULL) {
                    FREYA_VEC_PUSH(checker->arena, &types, FreyaType *,
                                   method->return_type);
                }
            }
            freya_checker_check_unused_type_params(
                checker, &decl->type_params, decl->name, &types);
        }
        if (!decl->is_builtin) {
            freya_checker_validate_supertraits(checker, decl);
        }
        if (!decl->is_builtin) {
            size_t dups = freya_checker_seen_record(&seen, decl->name);
            while (dups > 0) {
                dups--;
                freya_checker_diag(checker, decl->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                     "trait '%s' is already declared", decl->name);
            }
            if (decl->name != NULL &&
                (freya_checker_is_builtin_trait_name(decl->name) ||
                 strcmp(decl->name, "Maybe") == 0 ||
                 strcmp(decl->name, "Map") == 0 ||
                 strcmp(decl->name, "Set") == 0 ||
                 strcmp(decl->name, "Result") == 0 ||
                 strcmp(decl->name, "Pair") == 0 ||
             strcmp(decl->name, "JsonValue") == 0 ||
             strcmp(decl->name, "Function") == 0 ||
                 strcmp(decl->name, "Some") == 0 ||
                 strcmp(decl->name, "None") == 0 ||
                 strcmp(decl->name, "Success") == 0 ||
                 strcmp(decl->name, "Failure") == 0 ||
                 freya_checker_find_struct(checker, decl->name) != NULL ||
                 freya_checker_find_enum(checker, decl->name) != NULL ||
                 freya_checker_find_function(checker, decl->name) !=
                     NULL)) {
                freya_checker_diag(checker, decl->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                     "trait name '%s' collides with a builtin trait or a declared type or function",
                     decl->name);
            }
        }
        FreyaNameIndex method_seen;
        int method_index = decl->methods.count > FREYA_CHECKER_SEEN_INDEX_THRESHOLD;
        if (method_index) {
            freya_name_index_init(&method_seen, decl->methods.count);
        }
        for (j = 0; j < decl->methods.count; j++) {
            FreyaFunction *method =
                (FreyaFunction *)freya_vec_get(&decl->methods, j);
            size_t k;
            checker->diags->current_file = method->file;
            checker->type_params = context;
            checker->extra_type_params = NULL;
            if (method->type_params.count > 0) {
                freya_checker_diag(checker, method->span,
                    FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                     "trait method '%s' must not declare its own type parameters",
                     method->name);
            }
            {
                size_t dups = freya_checker_member_duplicates(
                    &method_seen, method_index, &decl->methods, j,
                    method->is_overload ? NULL : method->name);
                while (dups > 0) {
                    dups--;
                    freya_checker_diag(checker, method->span,
                        FREYA_DIAG_NAME_DUPLICATE,
                         "method '%s' is declared twice in trait '%s'",
                         method->name, decl->name);
                }
            }
            freya_checker_validate_type(checker, method->return_type, 1,
                                        "a return type");
            if (method->params.count == 0) {
                freya_checker_diag(checker, method->span,
                    FREYA_DIAG_TYPE_MISMATCH,
                     "trait method '%s' must take SELF as its first parameter",
                     method->name);
            }
            for (k = 0; k < method->params.count; k++) {
                FreyaParam *param =
                    (FreyaParam *)freya_vec_get(&method->params, k);
                if (param->type == NULL) {
                    /* An omitted annotation is a NULL type, as
                       in a function signature, where
                       checker_function.c diagnoses it and
                       substitutes a placeholder so later
                       phases never dereference NULL. A trait
                       signature needs the same treatment: the
                       first parameter is diagnosed by the
                       self: Self check below, every later
                       parameter is a missing annotation, and
                       the placeholder keeps implement signature
                       comparison (which substitutes trait
                       parameter types) from crashing on a
                       program that is already diagnosed. */
                    if (k > 0) {
                        if (param->annotation_missing) {
                            char what[192];
                            char prefix[224];
                            snprintf(what, sizeof what,
                                     "parameter '%s'",
                                     param->name);
                            snprintf(prefix, sizeof prefix,
                                     "%s %s %s%s",
                                     param->is_mutable ? "MUTABLE"
                                                       : "IMMUTABLE",
                                     param->is_reference ? "REFERENCE"
                                                         : "VALUE",
                                     param->is_shadow ? "SHADOW " : "",
                                     param->name);
                            freya_checker_diag_missing_annotation(
                                checker, param->span, what, NULL,
                                prefix, "");
                        } else {
                            freya_checker_diag_ex(
                                checker, param->span,
                                FREYA_DIAG_TYPE_MISSING_ANNOTATION,
                                "missing type annotation",
                                "annotate it, as in 'name: integer'",
                                "cannot infer the type of "
                                "parameter '%s'; annotate it, as "
                                "in '%s: integer'",
                                param->name, param->name);
                        }
                    }
                    param->type = freya_checker_make_type(
                        checker, FREYA_TYPE_INTEGER, param->span);
                }
                freya_checker_validate_type(checker, param->type, 0,
                                            "a parameter");
                if (param->default_value != NULL || param->is_variadic) {
                    freya_checker_diag(checker, param->span,
                        FREYA_DIAG_TYPE_INVALID,
                         "trait method parameter '%s' cannot have a default value or be variadic",
                         param->name);
                }
                if (k == 0 && param->is_reference) {
                    freya_checker_diag(
                        checker, param->span, FREYA_DIAG_TYPE_INVALID,
                        "trait method '%s' cannot take reference SELF; trait and dynamic dispatch cannot express it, so declare reference SELF only on an inherent or class method",
                        method->name);
                }
                if (k == 0 &&
                    (strcmp(param->name, "SELF") != 0 ||
                     param->type->kind != FREYA_TYPE_PARAM ||
                     param->type->struct_name == NULL ||
                     strcmp(param->type->struct_name, "SELF") != 0)) {
                    freya_checker_diag(checker, param->span,
                        FREYA_DIAG_TYPE_MISMATCH,
                         "the first parameter of trait method '%s' "
                         "must be self: Self (or mutable variable self: Self)",
                         method->name);
                }
            }
        }
        if (method_index) {
            freya_name_index_free(&method_seen);
        }
    }

    freya_name_index_free(&seen);
}


/* Convert implement overlap: a receiver may implement Convert
   once per target, so two Convert implements for one receiver
   are duplicates only when some instantiation of both would
   convert the same source to the same target. That is a
   unification of the two receivers and trait arguments, with
   each implement's type parameters as variables: Convert OF T
   FOR Box OF T overlaps Convert OF integer FOR Box OF T at
   Box OF integer, while Convert OF integer and Convert OF
   string for one receiver never overlap. Bounds do not narrow
   the overlap; coherence is decided on the shapes alone. */
typedef struct {
    int side;
    size_t index;
    const FreyaType *type;
    int type_side;
} ConvertBinding;

typedef struct {
    const FreyaImplementDecl *implement[2];
    FreyaVec bindings; /* ConvertBinding */
} ConvertOverlap;

static int convert_param_index(const FreyaImplementDecl *implement,
                               const FreyaType *type,
                               size_t *index_out) {
    size_t i;
    if (type == NULL || type->kind != FREYA_TYPE_PARAM ||
        type->struct_name == NULL) {
        return 0;
    }
    for (i = 0; i < implement->type_params.count; i++) {
        const FreyaTypeParam *param =
            (const FreyaTypeParam *)freya_vec_get(
                &implement->type_params, i);
        if (strcmp(param->name, type->struct_name) == 0) {
            *index_out = i;
            return 1;
        }
    }
    return 0;
}

static const ConvertBinding *convert_binding_for(
    const ConvertOverlap *overlap, int side, size_t index) {
    size_t i;
    for (i = 0; i < overlap->bindings.count; i++) {
        const ConvertBinding *binding =
            (const ConvertBinding *)freya_vec_get(
                &overlap->bindings, i);
        if (binding->side == side && binding->index == index) {
            return binding;
        }
    }
    return NULL;
}

/* Follows variable bindings to the type a variable stands for,
   or the type itself when it is not a bound variable. */
static const FreyaType *convert_deref(ConvertOverlap *overlap,
                                      const FreyaType *type,
                                      int *side_io, int depth) {
    size_t index;
    const ConvertBinding *binding;
    if (depth > 512 ||
        !convert_param_index(overlap->implement[*side_io], type,
                             &index)) {
        return type;
    }
    binding = convert_binding_for(overlap, *side_io, index);
    if (binding == NULL) {
        return type;
    }
    *side_io = binding->type_side;
    return convert_deref(overlap, binding->type, side_io,
                         depth + 1);
}

static int convert_occurs(ConvertOverlap *overlap, int side,
                          size_t index, const FreyaType *type,
                          int type_side, int depth) {
    size_t found;
    size_t i;
    if (type == NULL || depth > 512) {
        return 0;
    }
    type = convert_deref(overlap, type, &type_side, depth);
    if (convert_param_index(overlap->implement[type_side], type,
                            &found)) {
        return type_side == side && found == index;
    }
    if (convert_occurs(overlap, side, index, type->elem,
                       type_side, depth + 1) ||
        convert_occurs(overlap, side, index, type->return_type,
                       type_side, depth + 1)) {
        return 1;
    }
    for (i = 0; i < type->type_args.count; i++) {
        if (convert_occurs(
                overlap, side, index,
                *(FreyaType *const *)freya_vec_get(
                    &type->type_args, i),
                type_side, depth + 1)) {
            return 1;
        }
    }
    for (i = 0; i < type->params.count; i++) {
        if (convert_occurs(
                overlap, side, index,
                *(FreyaType *const *)freya_vec_get(&type->params, i),
                type_side, depth + 1)) {
            return 1;
        }
    }
    return 0;
}

static int convert_unify(FreyaChecker *checker,
                         ConvertOverlap *overlap,
                         const FreyaType *left, int left_side,
                         const FreyaType *right, int right_side,
                         int depth) {
    size_t left_index;
    size_t right_index;
    size_t i;
    if (left == NULL || right == NULL) {
        return left == right;
    }
    if (depth > 512) {
        return 0;
    }
    left = convert_deref(overlap, left, &left_side, depth);
    right = convert_deref(overlap, right, &right_side, depth);
    if (convert_param_index(overlap->implement[left_side], left,
                            &left_index)) {
        ConvertBinding binding;
        if (convert_param_index(overlap->implement[right_side],
                                right, &right_index) &&
            left_side == right_side && left_index == right_index) {
            return 1;
        }
        if (convert_occurs(overlap, left_side, left_index, right,
                           right_side, depth)) {
            return 0;
        }
        binding.side = left_side;
        binding.index = left_index;
        binding.type = right;
        binding.type_side = right_side;
        FREYA_VEC_PUSH(checker->arena, &overlap->bindings,
                       ConvertBinding, binding);
        return 1;
    }
    if (convert_param_index(overlap->implement[right_side], right,
                            &right_index)) {
        return convert_unify(checker, overlap, right, right_side,
                             left, left_side, depth + 1);
    }
    if (left->kind != right->kind ||
        left->is_shared != right->is_shared ||
        left->type_args.count != right->type_args.count ||
        left->params.count != right->params.count) {
        return 0;
    }
    if ((left->struct_name == NULL) !=
            (right->struct_name == NULL) ||
        (left->struct_name != NULL &&
         strcmp(left->struct_name, right->struct_name) != 0) ||
        (left->module_alias == NULL) !=
            (right->module_alias == NULL) ||
        (left->module_alias != NULL &&
         strcmp(left->module_alias, right->module_alias) != 0)) {
        return 0;
    }
    if (!convert_unify(checker, overlap, left->elem, left_side,
                       right->elem, right_side, depth + 1) ||
        !convert_unify(checker, overlap, left->return_type,
                       left_side, right->return_type, right_side,
                       depth + 1)) {
        return 0;
    }
    for (i = 0; i < left->type_args.count; i++) {
        if (!convert_unify(
                checker, overlap,
                *(FreyaType *const *)freya_vec_get(
                    &left->type_args, i),
                left_side,
                *(FreyaType *const *)freya_vec_get(
                    &right->type_args, i),
                right_side, depth + 1)) {
            return 0;
        }
    }
    for (i = 0; i < left->params.count; i++) {
        if (!convert_unify(
                checker, overlap,
                *(FreyaType *const *)freya_vec_get(&left->params, i),
                left_side,
                *(FreyaType *const *)freya_vec_get(&right->params,
                                                   i),
                right_side, depth + 1)) {
            return 0;
        }
    }
    return 1;
}

int freya_checker_receiver_patterns_overlap(
    FreyaChecker *checker, const FreyaImplementDecl *left,
    const FreyaImplementDecl *right) {
    ConvertOverlap overlap;
    if (!freya_checker_is_trait_receiver_type(left->receiver) ||
        !freya_checker_is_trait_receiver_type(right->receiver) ||
        left->receiver->kind != right->receiver->kind ||
        left->receiver->is_shared != right->receiver->is_shared) {
        return 0;
    }
    overlap.implement[0] = left;
    overlap.implement[1] = right;
    freya_vec_init(&overlap.bindings, sizeof(ConvertBinding));
    return convert_unify(checker, &overlap, left->receiver, 0,
                         right->receiver, 1, 0);
}

static int trait_implements_overlap(
    FreyaChecker *checker, const FreyaImplementDecl *left,
    const FreyaImplementDecl *right, int include_trait_args) {
    ConvertOverlap overlap;
    size_t i;
    if (left->trait_name == NULL || right->trait_name == NULL ||
        strcmp(left->trait_name, right->trait_name) != 0 ||
        (include_trait_args &&
         left->trait_args.count != right->trait_args.count) ||
        !freya_checker_receiver_patterns_overlap(checker, left,
                                                 right)) {
        return 0;
    }
    overlap.implement[0] = left;
    overlap.implement[1] = right;
    freya_vec_init(&overlap.bindings, sizeof(ConvertBinding));
    if (!convert_unify(checker, &overlap, left->receiver, 0,
                       right->receiver, 1, 0)) {
        return 0;
    }
    if (!include_trait_args) {
        return 1;
    }
    for (i = 0; i < left->trait_args.count; i++) {
        if (!convert_unify(
                checker, &overlap,
                *(FreyaType *const *)freya_vec_get(
                    &left->trait_args, i),
                0,
                *(FreyaType *const *)freya_vec_get(
                    &right->trait_args, i),
                1, 0)) {
            return 0;
        }
    }
    return 1;
}

static int receiver_pattern_mentions_param(const FreyaType *type,
                                           const char *name,
                                           int depth) {
    size_t i;
    if (type == NULL || depth > 512) {
        return 0;
    }
    if (type->kind == FREYA_TYPE_PARAM &&
        type->struct_name != NULL &&
        strcmp(type->struct_name, name) == 0) {
        return 1;
    }
    if (receiver_pattern_mentions_param(type->elem, name,
                                        depth + 1) ||
        receiver_pattern_mentions_param(type->return_type, name,
                                        depth + 1)) {
        return 1;
    }
    for (i = 0; i < type->type_args.count; i++) {
        if (receiver_pattern_mentions_param(
                *(FreyaType *const *)freya_vec_get(
                    &type->type_args, i),
                name, depth + 1)) {
            return 1;
        }
    }
    for (i = 0; i < type->params.count; i++) {
        if (receiver_pattern_mentions_param(
                *(FreyaType *const *)freya_vec_get(&type->params, i),
                name, depth + 1)) {
            return 1;
        }
    }
    return 0;
}

typedef struct {
    const FreyaImplementDecl *implement;
    const FreyaFunction *method;
    size_t implement_index;
} ContainerInherentMethod;

static void validate_impls(FreyaChecker *checker) {
    size_t i;
    size_t j;
    FreyaNameIndex seen;
    freya_name_index_init(&seen, checker->program->implement_blocks.count);
    FreyaNameIndex inherent_seen;
    freya_name_index_init(&inherent_seen, 64);
    /* Earlier Convert implements, for the per-target
       duplicate check: one receiver may convert to several
       targets, so Convert duplicates are overlaps, not a
       second implement of the trait. */
    FreyaVec convert_seen;
    freya_vec_init(&convert_seen,
                   sizeof(const FreyaImplementDecl *));
    /* Earlier non-Convert trait implements for container
       receivers, whose duplicate rule is receiver-pattern
       overlap in the exact bare or SHARED form. */
    FreyaVec container_trait_seen;
    freya_vec_init(&container_trait_seen,
                   sizeof(const FreyaImplementDecl *));
    /* Earlier plain inherent methods on container
       receivers, with their implement index: the duplicate
       rule is receiver-pattern overlap in the exact form,
       so a generic pattern beside a concrete receiver it
       covers is one method declared twice, while concrete
       receivers with different element types coexist. */
    FreyaVec container_inherent_seen;
    freya_vec_init(&container_inherent_seen,
                   sizeof(ContainerInherentMethod));
    const char **receiver_names = (const char **)freya_arena_alloc(
        checker->arena, sizeof(const char *) *
                   (checker->program->implement_blocks.count == 0 ? 1
                                              : checker->program->implement_blocks.count));
    for (i = 0; i < checker->program->implement_blocks.count; i++) {
        const FreyaImplementDecl *implement =
            (const FreyaImplementDecl *)freya_vec_get(&checker->program->implement_blocks, i);
        char mangled[512];
        freya_type_mangled_name(implement->receiver, mangled,
                                sizeof mangled);
        receiver_names[i] = freya_arena_strdup(checker->arena, mangled);
    }
    for (i = 0; i < checker->program->implement_blocks.count; i++) {
        FreyaImplementDecl *implement =
            (FreyaImplementDecl *)freya_vec_get(&checker->program->implement_blocks, i);
        const FreyaTraitDecl *trait = NULL;
        checker->diags->current_file = implement->file;
        checker->type_params = &implement->type_params;
        checker->extra_type_params = NULL;
        freya_checker_validate_type_params(checker, &implement->type_params, "IMPLEMENT");
        freya_checker_validate_bounds(checker, &implement->type_params);
        if (!implement->is_class_body) {
            FreyaVec types;
            size_t t;
            freya_vec_init(&types, sizeof(FreyaType *));
            if (implement->receiver != NULL) {
                FREYA_VEC_PUSH(checker->arena, &types, FreyaType *,
                               implement->receiver);
            }
            for (t = 0; t < implement->trait_args.count; t++) {
                FREYA_VEC_PUSH(checker->arena, &types, FreyaType *,
                               *(FreyaType *const *)freya_vec_get(
                                   &implement->trait_args, t));
            }
            for (t = 0; t < implement->methods.count; t++) {
                const FreyaFunction *method =
                    (const FreyaFunction *)freya_vec_get(
                        &implement->methods, t);
                size_t q;
                for (q = 0; q < method->params.count; q++) {
                    const FreyaParam *param =
                        (const FreyaParam *)freya_vec_get(
                            &method->params, q);
                    if (param->type != NULL) {
                        FREYA_VEC_PUSH(checker->arena, &types,
                                       FreyaType *, param->type);
                    }
                }
                if (method->return_type != NULL) {
                    FREYA_VEC_PUSH(checker->arena, &types, FreyaType *,
                                   method->return_type);
                }
            }
            freya_checker_check_unused_type_params(
                checker, &implement->type_params, "IMPLEMENT",
                &types);
        }
        freya_checker_validate_type(checker, implement->receiver, 0,
                                    "an implement receiver");
        if (implement->trait_name != NULL) {
            if (!freya_checker_is_trait_receiver_type(
                    implement->receiver) &&
                implement->receiver->kind != FREYA_TYPE_ERROR) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, implement->span,
                    FREYA_DIAG_TYPE_MISMATCH,
                    "trait implement receiver must be a structure, "
                    "enumeration, ARRAY, Map, or Set type, found %s",
                    freya_type_name(implement->receiver,
                                    name_buffer,
                                    sizeof name_buffer));
            }
        } else if (!freya_checker_is_trait_receiver_type(
                       implement->receiver) &&
                   implement->receiver->kind != FREYA_TYPE_ERROR) {
            char name_buffer[160];
            freya_checker_diag(
                checker, implement->span, FREYA_DIAG_TYPE_MISMATCH,
                "inherent implement receiver must be a structure, "
                "enumeration, ARRAY, Map, or Set type, found %s",
                freya_type_name(implement->receiver, name_buffer,
                                sizeof name_buffer));
        }
        if (implement->type_params.count > 0 &&
            (implement->receiver->kind == FREYA_TYPE_STRUCT ||
             implement->receiver->kind == FREYA_TYPE_ENUM)) {
            size_t k;
            int in_order =
                implement->receiver->type_args.count ==
                implement->type_params.count;
            for (k = 0; in_order && k < implement->type_params.count; k++) {
                const FreyaTypeParam *param =
                    (const FreyaTypeParam *)freya_vec_get(
                        &implement->type_params, k);
                const FreyaType *arg = *(FreyaType *const *)freya_vec_get(
                    &implement->receiver->type_args, k);
                if (arg->kind != FREYA_TYPE_PARAM ||
                    arg->struct_name == NULL ||
                    strcmp(arg->struct_name, param->name) != 0) {
                    in_order = 0;
                }
            }
            if (!in_order) {
                freya_checker_diag(checker, implement->span,
                    FREYA_DIAG_TYPE_INVALID,
                     "generic implement receiver must apply the IMPLEMENT TYPE parameters IN order, AS IN generic implement Box OF T WHERE T: typing::AnyType:");
            }
        }
        if (implement->type_params.count > 0 &&
            (implement->receiver->kind == FREYA_TYPE_ARRAY ||
             implement->receiver->kind == FREYA_TYPE_MAP ||
             implement->receiver->kind == FREYA_TYPE_SET)) {
            size_t k;
            for (k = 0; k < implement->type_params.count; k++) {
                const FreyaTypeParam *param =
                    (const FreyaTypeParam *)freya_vec_get(
                        &implement->type_params, k);
                if (!receiver_pattern_mentions_param(
                        implement->receiver, param->name, 0)) {
                    char name_buffer[160];
                    freya_checker_diag(
                        checker, implement->span,
                        FREYA_DIAG_TYPE_INVALID,
                        "generic implement type parameter '%s' does "
                        "not occur in receiver %s; every implement "
                        "type parameter is determined by the "
                        "receiver pattern",
                        param->name,
                        freya_type_name(implement->receiver,
                                        name_buffer,
                                        sizeof name_buffer));
                }
            }
        }
        if (implement->trait_name != NULL) {
            size_t k;
            if (implement->trait_module_alias != NULL) {
                freya_checker_diag(checker, implement->span,
                    FREYA_DIAG_MODULE_NOT_FOUND,
                     "unknown module '%s'", implement->trait_module_alias);
            }
            trait = freya_checker_find_trait(checker, implement->trait_name);
            {
                FreyaBound any_type;
                memset(&any_type, 0, sizeof any_type);
                any_type.trait_name = implement->trait_name;
                any_type.module_alias = implement->trait_module_alias;
                freya_vec_init(&any_type.type_args,
                               sizeof(FreyaType *));
                if (freya_checker_is_any_type_bound(checker,
                                                    &any_type)) {
                    freya_checker_diag(
                        checker, implement->span, FREYA_DIAG_TYPE_BOUND,
                        "typing::AnyType is satisfied by every type "
                        "and cannot be implemented");
                }
            }
            if (strcmp(implement->trait_name, "Hash") == 0) {
                freya_checker_diag(
                    checker, implement->span, FREYA_DIAG_TYPE_BOUND,
                    "Hash is a builtin marker bound and cannot be "
                    "implemented; hashable types are fixed");
            }
            if (strcmp(implement->trait_name, "Function") == 0) {
                freya_checker_diag(
                    checker, implement->span,
                    FREYA_DIAG_PARSE_INVALID_DECLARATION,
                    "'Function' is reserved for the function type "
                    "Function(IMMUTABLE VALUE A) returns B and cannot name a trait");
            } else if (trait == NULL) {
                freya_checker_diag(checker, implement->span,
                    FREYA_DIAG_NAME_UNKNOWN_TYPE,
                     "unknown trait '%s' in implement", implement->trait_name);
            } else {
                if (implement->trait_args.count !=
                    trait->type_params.count) {
                    freya_checker_diag(checker, implement->span,
                        FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                         "TRAIT '%s' requires %zu type argument(s) in an implement, found %zu",
                         trait->name, trait->type_params.count,
                         implement->trait_args.count);
                }
                for (k = 0; k < implement->trait_args.count; k++) {
                    freya_checker_validate_type(
                        checker,
                        *(FreyaType **)freya_vec_get(&implement->trait_args,
                                                     k),
                        0, "a trait type argument");
                }
                freya_checker_check_bounds(checker,
                                           &trait->type_params,
                                           &implement->trait_args, implement->span,
                                           trait->name);
                freya_checker_check_implement_supertraits(checker, implement,
                                                     trait);
            }
            if (trait != NULL &&
                freya_checker_is_convert_trait_name(
                    implement->trait_name)) {
                size_t earlier_index;
                for (earlier_index = 0;
                     earlier_index < convert_seen.count;
                     earlier_index++) {
                    const FreyaImplementDecl *earlier =
                        *(const FreyaImplementDecl *const *)
                            freya_vec_get(&convert_seen,
                                          earlier_index);
                    if (trait_implements_overlap(
                            checker, earlier, implement, 1)) {
                        char name_buffer[160];
                        char trait_buffer[192];
                        char target_buffer[160];
                        const char *target_name =
                            implement->trait_args.count == 1
                                ? freya_type_name(
                                      *(FreyaType *const *)
                                          freya_vec_get(
                                              &implement
                                                   ->trait_args,
                                              0),
                                      target_buffer,
                                      sizeof target_buffer)
                                : "?";
                        freya_checker_diag(
                            checker, implement->span,
                            FREYA_DIAG_NAME_DUPLICATE,
                            "duplicate implement of trait '%s' "
                            "for type %s converting to %s; a "
                            "type implements Convert at most "
                            "once per target",
                            freya_display_qualified_name(
                                implement->trait_name,
                                trait_buffer,
                                sizeof trait_buffer),
                            freya_type_name(
                                implement->receiver, name_buffer,
                                sizeof name_buffer),
                            target_name);
                        break;
                    }
                }
                FREYA_VEC_PUSH(checker->arena, &convert_seen,
                               const FreyaImplementDecl *,
                               implement);
            } else if (implement->receiver->kind ==
                           FREYA_TYPE_ARRAY ||
                       implement->receiver->kind == FREYA_TYPE_MAP ||
                       implement->receiver->kind == FREYA_TYPE_SET) {
                size_t earlier_index;
                for (earlier_index = 0;
                     earlier_index < container_trait_seen.count;
                     earlier_index++) {
                    const FreyaImplementDecl *earlier =
                        *(const FreyaImplementDecl *const *)
                            freya_vec_get(&container_trait_seen,
                                          earlier_index);
                    if (trait_implements_overlap(
                            checker, earlier, implement, 0)) {
                        char name_buffer[160];
                        freya_checker_diag(
                            checker, implement->span,
                            FREYA_DIAG_NAME_DUPLICATE,
                            "duplicate implement of trait '%s' "
                            "for type %s; a type implements a "
                            "trait at most once",
                            implement->trait_name,
                            freya_type_name(
                                implement->receiver, name_buffer,
                                sizeof name_buffer));
                        break;
                    }
                }
                FREYA_VEC_PUSH(checker->arena,
                               &container_trait_seen,
                               const FreyaImplementDecl *,
                               implement);
            } else if (implement->receiver->struct_name != NULL) {
                char kind_text[16];
                size_t dups;
                snprintf(kind_text, sizeof kind_text, "%d",
                         (int)implement->receiver->kind);
                dups = freya_checker_seen_record(
                    &seen,
                    freya_checker_seen_key(checker->arena, implement->trait_name, kind_text,
                             implement->receiver->struct_name));
                while (dups > 0) {
                    char name_buffer[160];
                    dups--;
                    freya_checker_diag(checker, implement->span,
                        FREYA_DIAG_NAME_DUPLICATE,
                         "duplicate implement of trait '%s' for type %s; a "
                         "type implements a trait at most once",
                         implement->trait_name,
                         freya_type_name(implement->receiver, name_buffer,
                                         sizeof name_buffer));
                }
            }
        } else if (implement->methods.count == 0) {
            freya_checker_diag(checker, implement->span, FREYA_DIAG_TYPE_INVALID,
                 "implement block must declare at least one method");
        }
        FreyaNameIndex implement_method_seen;
        FreyaNameIndex trait_method_index;
        if (implement->trait_name != NULL) {
            freya_name_index_init(&implement_method_seen,
                                  implement->methods.count);
        }
        if (trait != NULL) {
            size_t k;
            freya_name_index_init(&trait_method_index,
                                  trait->methods.count);
            for (k = 0; k < trait->methods.count; k++) {
                const FreyaFunction *candidate =
                    (const FreyaFunction *)freya_vec_get(
                        &trait->methods, k);
                /* Overwrite: the scan this replaces kept the
                   last declaration of a duplicated name. */
                freya_name_index_put(&trait_method_index,
                                     candidate->name, k + 1,
                                     NULL, NULL);
            }
        }
        for (j = 0; j < implement->methods.count; j++) {
            FreyaFunction *method =
                (FreyaFunction *)freya_vec_get(&implement->methods, j);
            checker->type_params = &method->type_params;
            checker->extra_type_params = &implement->type_params;
            checker->diags->current_file = method->file;
            freya_checker_validate_function_signature(checker, method);
            if (method->is_static) {
                size_t k;
                if (method->type_params.count > 0) {
                    freya_checker_diag(
                        checker, method->span, FREYA_DIAG_TYPE_MISMATCH,
                        "static method '%s' must not declare its own "
                        "type parameters; the class type parameters "
                        "are supplied as in new Point<integer>(...)",
                        method->name, method->name);
                }
                for (k = 0; k < method->params.count; k++) {
                    FreyaParam *param = (FreyaParam *)freya_vec_get(
                        &method->params, k);
                    if (strcmp(param->name, "SELF") == 0) {
                        freya_checker_diag(
                            checker, param->span,
                                FREYA_DIAG_CONSTRUCTOR_INVALID,
                            method->is_constructor
                                ? "a constructor must not declare a "
                                  "self parameter; self is the value "
                                  "being initialized"
                                : "static method '%s' must not declare "
                                  "a self parameter",
                            method->name);
                    }
                }
            } else if (method->params.count == 0) {
                freya_checker_diag(checker, method->span,
                    FREYA_DIAG_TYPE_MISMATCH,
                     "method '%s' must take self as its first "
                     "PARAMETER",
                     method->name);
            } else {
                FreyaParam *self_param =
                    (FreyaParam *)freya_vec_get(&method->params, 0);
                if (self_param->default_value != NULL ||
                    self_param->is_variadic) {
                    freya_checker_diag(
                        checker, self_param->span, FREYA_DIAG_TYPE_INVALID,
                        "self cannot have a default value or be "
                        "variadic");
                }
                if (strcmp(self_param->name, "SELF") != 0) {
                    freya_checker_diag(checker, self_param->span,
                        FREYA_DIAG_TYPE_MISMATCH,
                         "the first parameter of method '%s' must be "
                         "named self",
                         method->name);
                }
                if (!freya_type_equal(self_param->type, implement->receiver)) {
                    char expected[160];
                    char actual[160];
                    freya_checker_diag(checker, self_param->span,
                        FREYA_DIAG_TYPE_MISMATCH,
                         "self type of method '%s' must be %s, found %s",
                         method->name,
                         freya_type_name(implement->receiver, expected,
                                         sizeof expected),
                         freya_type_name(self_param->type, actual,
                                         sizeof actual));
                }
            }
            if (method->is_property && !method->is_property_setter &&
                method->params.count != 1) {
                freya_checker_diag(
                    checker, method->span, FREYA_DIAG_CONSTRUCTOR_FIELDS,
                    "property '%s' getter takes only self",
                    method->name);
            }
            if (method->is_property_setter) {
                const char *prop = method->name + 5; /* $set$ */
                if (method->params.count != 2) {
                    freya_checker_diag(
                        checker, method->span, FREYA_DIAG_CONSTRUCTOR_FIELDS,
                        "property '%s' setter takes exactly one "
                        "value parameter",
                        prop);
                } else {
                    FreyaParam *value = (FreyaParam *)freya_vec_get(
                        &method->params, 1);
                    if (value->default_value != NULL ||
                        value->is_variadic || value->is_mutable ||
                        value->is_reference) {
                        freya_checker_diag(
                            checker, value->span, FREYA_DIAG_TYPE_MISMATCH,
                            "property '%s' setter value cannot be "
                            "mutable variable, reference, variadic, "
                            "or have a default",
                            prop);
                    }
                }
            }
            if (trait != NULL) {
                const FreyaFunction *trait_method = NULL;
                size_t k;
                if (method->type_params.count > 0) {
                    freya_checker_diag(checker, method->span,
                        FREYA_DIAG_TYPE_MISMATCH,
                         "trait implement method '%s' must not declare its own type parameters",
                         method->name);
                }
                for (k = 0; k < method->params.count; k++) {
                    FreyaParam *param = (FreyaParam *)freya_vec_get(
                        &method->params, k);
                    if (param->default_value != NULL ||
                        param->is_variadic) {
                        freya_checker_diag(checker, param->span,
                            FREYA_DIAG_TYPE_INVALID,
                             "trait implement method parameter '%s' cannot have a default value or be variadic",
                             param->name);
                    }
                }
                {
                    size_t at;
                    if (freya_name_index_get(&trait_method_index,
                                             method->name, &at)) {
                        trait_method =
                            (const FreyaFunction *)freya_vec_get(
                                &trait->methods, at - 1);
                    }
                }
                if (trait_method == NULL) {
                    if (!method->is_overload) {
                        freya_checker_diag(
                            checker, method->span,
                            FREYA_DIAG_NAME_UNKNOWN_MEMBER,
                            "method '%s' is not declared in "
                            "trait '%s'",
                            method->name, trait->name);
                    }
                } else if (method->is_overload) {
                    /* Diagnosed as an excluded overload form;
                       signature conformance would only
                       cascade. */
                } else {
                    FreyaTraitMethodMatch match;
                    FreyaVec expected_params;
                    FreyaType *expected_return;
                    int matches = 1;
                    memset(&match, 0, sizeof match);
                    match.trait = trait;
                    match.implement = implement;
                    match.method = trait_method;
                    match.implement_method = method;
                    match.trait_args = implement->trait_args;
                    expected_params =
                        freya_checker_trait_signature_params(
                            checker, &match, implement->receiver);
                    expected_return =
                        freya_checker_substitute_trait_type(
                            checker, &match, implement->receiver,
                            trait_method->return_type);
                    if (expected_params.count != method->params.count ||
                        !freya_type_equal(expected_return,
                                          method->return_type) ||
                        trait_method->return_is_reference !=
                            method->return_is_reference) {
                        matches = 0;
                    }
                    for (k = 0; matches &&
                                k < expected_params.count;
                         k++) {
                        const FreyaParam *expected =
                            (const FreyaParam *)freya_vec_get(
                                &expected_params, k);
                        const FreyaParam *actual =
                            (const FreyaParam *)freya_vec_get(
                                &method->params, k);
                        if (expected->is_mutable != actual->is_mutable ||
                            expected->is_reference !=
                                actual->is_reference ||
                            !freya_type_equal(expected->type,
                                              actual->type)) {
                            matches = 0;
                        }
                    }
                    if (!matches) {
                        freya_checker_diag(checker, method->span,
                            FREYA_DIAG_TYPE_MISMATCH,
                             "method '%s' does not match the signature "
                             "declared in trait '%s'",
                             method->name, trait->name);
                    }
                }
            }
            {
                /* A duplicate is a previous method of the same
                   name in the same category: inherent methods
                   collide across every inherent implement of the
                   receiver, trait methods only within their
                   own implement. Counting previous declarations in
                   declaration order emits the same diagnostics
                   as the pairwise scan over all implement_blocks. */
                size_t dups;
                if (method->is_overload) {
                    /* Set validation owns duplicate and mixed
                       overload diagnostics. */
                    dups = 0;
                    if (implement->trait_name != NULL) {
                        freya_checker_seen_record(
                            &implement_method_seen, method->name);
                    }
                } else {
                    dups =
                        implement->trait_name == NULL
                            ? freya_checker_seen_record(
                                  &inherent_seen,
                                  freya_checker_seen_key(
                                      checker->arena,
                                      receiver_names[i],
                                      method->name, NULL))
                            : freya_checker_seen_record(
                                  &implement_method_seen, method->name);
                }
                while (dups > 0) {
                    dups--;
                    freya_checker_diag(checker, method->span,
                        FREYA_DIAG_NAME_DUPLICATE,
                         "method '%s' is already declared for "
                         "type %s",
                         method->name, receiver_names[i]);
                }
                if (implement->trait_name == NULL &&
                    !method->is_overload &&
                    (implement->receiver->kind ==
                         FREYA_TYPE_ARRAY ||
                     implement->receiver->kind == FREYA_TYPE_MAP ||
                     implement->receiver->kind ==
                         FREYA_TYPE_SET)) {
                    size_t earlier_index;
                    for (earlier_index = 0;
                         earlier_index <
                             container_inherent_seen.count;
                         earlier_index++) {
                        const ContainerInherentMethod *earlier =
                            (const ContainerInherentMethod *)
                                freya_vec_get(
                                    &container_inherent_seen,
                                    earlier_index);
                        if (strcmp(earlier->method->name,
                                   method->name) != 0 ||
                            strcmp(receiver_names
                                       [earlier
                                            ->implement_index],
                                   receiver_names[i]) == 0) {
                            /* The identical receiver pattern
                               is the inherent_seen duplicate
                               above. */
                            continue;
                        }
                        if (freya_checker_receiver_patterns_overlap(
                                checker, earlier->implement,
                                implement)) {
                            freya_checker_diag(
                                checker, method->span,
                                FREYA_DIAG_NAME_DUPLICATE,
                                "method '%s' is already "
                                "declared for type %s",
                                method->name,
                                receiver_names[i]);
                            break;
                        }
                    }
                    {
                        ContainerInherentMethod record;
                        record.implement = implement;
                        record.method = method;
                        record.implement_index = i;
                        FREYA_VEC_PUSH(checker->arena,
                                       &container_inherent_seen,
                                       ContainerInherentMethod,
                                       record);
                    }
                }
            }
        }
        if (trait != NULL) {
            freya_name_index_free(&trait_method_index);
            size_t k;
            for (k = 0; k < trait->methods.count; k++) {
                const FreyaFunction *trait_method =
                    (const FreyaFunction *)freya_vec_get(&trait->methods,
                                                         k);
                size_t provided_count = 0;
                int provided;
                if (trait_method->has_body) {
                    continue;
                }
                provided = freya_name_index_get(
                    &implement_method_seen, trait_method->name,
                    &provided_count);
                (void)provided_count;
                if (!provided) {
                    char name_buffer[160];
                    freya_checker_diag(checker, implement->span,
                        FREYA_DIAG_TYPE_BOUND,
                         "implement of trait '%s' for type %s is missing method '%s'",
                         trait->name,
                         freya_type_name(implement->receiver, name_buffer,
                                         sizeof name_buffer),
                         trait_method->name);
                }
            }
        }
        if (implement->trait_name != NULL) {
            freya_name_index_free(&implement_method_seen);
        }
    }
    freya_name_index_free(&inherent_seen);
    freya_name_index_free(&seen);
}

static void validate_functions(FreyaChecker *checker) {
    size_t i;
    checker->extra_type_params = NULL;

    FreyaCheckerDupChain test_chain;
    FreyaCheckerDupChain setup_chain;
    FreyaCheckerDupChain teardown_chain;
    FreyaCheckerDupChain name_chain;
    FreyaCheckerDupChain host_chain;
    freya_checker_dup_chain_init(&test_chain, checker->arena, checker->program->functions.count);
    freya_checker_dup_chain_init(&setup_chain, checker->arena, checker->program->functions.count);
    freya_checker_dup_chain_init(&teardown_chain, checker->arena,
                   checker->program->functions.count);
    freya_checker_dup_chain_init(&name_chain, checker->arena, checker->program->functions.count);
    freya_checker_dup_chain_init(&host_chain, checker->arena, checker->program->functions.count);
    for (i = 0; i < checker->program->functions.count; i++) {
        FreyaFunction *function =
            (FreyaFunction *)freya_vec_get(&checker->program->functions, i);
        const char *test_key = NULL;
        const char *setup_key = NULL;
        const char *teardown_key = NULL;
        FreyaVec events;
        size_t e;
        checker->diags->current_file = function->file;
        checker->type_params = &function->type_params;
        checker->extra_type_params = NULL;
        if (!test_block_included(checker, function)) {
            continue;
        }
        freya_checker_validate_function_signature(checker, function);
        if (function->is_test &&
            (function->test_name == NULL ||
             function->test_name[0] == '\0' ||
             strchr(function->test_name, '\n') != NULL ||
             strchr(function->test_name, '\r') != NULL)) {
            freya_checker_diag(checker, function->span,
                FREYA_DIAG_TYPE_MISMATCH,
                 "test name must be non-empty and contain no newline");
        }
        if (function->is_test && function->test_name != NULL) {
            test_key = freya_checker_seen_key(checker->arena, function->file,
                                function->test_name, NULL);
        }
        if (function->is_setup) {
            setup_key = freya_checker_seen_key(checker->arena, function->file, "SETUP",
                                 NULL);
        }
        if (function->is_teardown) {
            teardown_key = freya_checker_seen_key(checker->arena, function->file,
                                    "TEARDOWN", NULL);
        }
        /* Duplicate diagnostics against previous included
           declarations, collected per category chain and
           emitted in previous-declaration order, exactly as
           the pairwise scan emitted them. */
        freya_vec_init(&events, sizeof(FreyaCheckerDupEvent));
        freya_checker_dup_collect(checker->arena, &events, &test_chain, test_key,
                    FREYA_CHECKER_DUP_TEST, checker->program, function);
        freya_checker_dup_collect(checker->arena, &events, &setup_chain, setup_key,
                    FREYA_CHECKER_DUP_SETUP_TEARDOWN, checker->program, function);
        freya_checker_dup_collect(checker->arena, &events, &teardown_chain, teardown_key,
                    FREYA_CHECKER_DUP_TEARDOWN_WALK, checker->program, function);
        freya_checker_dup_collect(checker->arena, &events, &name_chain, function->name,
                    FREYA_CHECKER_DUP_NAME, checker->program, function);
        if (function->is_native) {
            freya_checker_dup_collect(checker->arena, &events, &host_chain,
                        function->native_name, FREYA_CHECKER_DUP_HOST, checker->program,
                        function);
        }
        if (events.count > 1) {
            qsort(events.items, events.count, sizeof(FreyaCheckerDupEvent),
                  freya_checker_dup_event_order);
        }
        for (e = 0; e < events.count; e++) {
            const FreyaCheckerDupEvent *event =
                (const FreyaCheckerDupEvent *)freya_vec_get(&events, e);
            if (event->category == FREYA_CHECKER_DUP_TEST) {
                freya_checker_diag(checker, function->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                     "test '%s' is already declared in this file",
                     function->test_name);
            } else if (event->category == FREYA_CHECKER_DUP_SETUP_TEARDOWN) {
                freya_checker_diag(checker, function->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                     "only one %s block is allowed per file",
                     function->is_setup ? "SETUP" : "TEARDOWN");
            } else if (event->category == FREYA_CHECKER_DUP_NAME) {
                freya_checker_diag(checker, function->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                     "function '%s' is already declared",
                     function->name);
            } else {
                /* Registration is by declared name in the VM,
                   so the name is global across modules:
                   two declarations would compete for one host
                   callback. Declare it once and import it. */
                freya_checker_diag(
                    checker, function->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                    "native function '%s' is already declared; "
                    "native registration names are global, so "
                    "declare it in one module and import it",
                    function->native_name);
            }
        }
        freya_checker_dup_chain_record(&test_chain, test_key, i);
        freya_checker_dup_chain_record(&setup_chain, setup_key, i);
        freya_checker_dup_chain_record(&teardown_chain, teardown_key, i);
        freya_checker_dup_chain_record(&name_chain, function->name, i);
        if (function->is_native) {
            freya_checker_dup_chain_record(&host_chain, function->native_name, i);
        }
    }
    freya_checker_dup_chain_free(&test_chain);
    freya_checker_dup_chain_free(&setup_chain);
    freya_checker_dup_chain_free(&teardown_chain);
    freya_checker_dup_chain_free(&name_chain);
    freya_checker_dup_chain_free(&host_chain);
}

static void validate_main(FreyaChecker *checker) {
    const FreyaFunction *main_function;
    checker->type_params = NULL;
    main_function = freya_checker_find_function(checker, "main");
    if (main_function != NULL && main_function->is_overload) {
        /* Already diagnosed: main cannot be overloaded. */
        return;
    }
    if (main_function == NULL && !checker->options.require_main) {
        /* freya test: no main required, and none is run. */
    } else if (main_function == NULL) {
        freya_checker_diag_ex(
            checker, freya_span_make(0, 0, 1, 1),
            FREYA_DIAG_NAME_UNKNOWN_FUNCTION,
            "missing entry point",
            "declare 'PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:' or "
            "'PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE integer:'",
            "program has no main function");
    } else {
        checker->diags->current_file = main_function->file;
        if (main_function->type_params.count != 0) {
            freya_checker_diag_ex(
                checker, main_function->span,
                FREYA_DIAG_TYPE_MISMATCH, "invalid main signature",
                "remove the type parameters: declare "
                "'PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:' or "
                "'PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE integer:'",
                "main must not be generic");
        }
        if (main_function->params.count != 0) {
            freya_checker_diag_ex(
                checker, main_function->span,
                FREYA_DIAG_TYPE_MISMATCH, "invalid main signature",
                "remove the parameters: declare 'private "
                "FUNCTION main() RETURNS IMMUTABLE VALUE void:' or 'PRIVATE "
                "FUNCTION main() RETURNS IMMUTABLE VALUE integer:' and read program "
                "arguments with args()",
                "main must take no parameters");
        }
        if (main_function->return_is_reference) {
            freya_checker_diag_ex(
                checker, main_function->span,
                FREYA_DIAG_TYPE_MISMATCH, "invalid main signature",
                "return a value from main; there is no caller "
                "place to alias",
                "main cannot return a reference");
        }
        if (main_function->is_generator) {
            freya_checker_diag_ex(
                checker, main_function->span,
                FREYA_DIAG_TYPE_MISMATCH, "invalid main signature",
                "declare main as an ordinary function and "
                "iterate the generator inside it",
                "main cannot be a generator function");
        }
        if (main_function->is_async) {
            freya_checker_diag_ex(
                checker, main_function->span,
                FREYA_DIAG_CONCURRENCY_ASYNC,
                "invalid main signature",
                "declare main as an ordinary function and "
                "run the future explicitly with block_on_task",
                "main cannot be an asynchronous function; run the future "
                "explicitly with block_on_task");
        }
        if (main_function->is_foreign || main_function->is_native) {
            freya_checker_diag_ex(
                checker, main_function->span,
                FREYA_DIAG_FFI_NATIVE_DECLARATION,
                "invalid main signature",
                "declare main in Freya and call the foreign or "
                "native function from it",
                "main cannot be a foreign or native function");
        }
        if (main_function->return_type->kind != FREYA_TYPE_VOID &&
            main_function->return_type->kind != FREYA_TYPE_INTEGER) {
            freya_checker_diag_ex(
                checker, main_function->span,
                FREYA_DIAG_TYPE_MISMATCH, "invalid main signature",
                "change the return type to void, or to integer "
                "for a process exit code",
                "main must return void or integer");
        }
    }
}

static void check_bodies(FreyaChecker *checker) {
    size_t i;
    size_t j;
    freya_checker_check_field_initializers(checker);
    for (i = 0; i < checker->program->functions.count; i++) {
        FreyaFunction *function =
            (FreyaFunction *)freya_vec_get(
                &checker->program->functions, i);
        if (!test_block_included(checker, function)) {
            continue;
        }
        if (function->body_checked) {
            continue;
        }
        function->body_checked = 1;
        checker->extra_type_params = NULL;
        checker->current_class_name = NULL;
        if (!function->is_foreign && !function->is_native) {
            freya_checker_check_function_body(checker, function);
        }
    }
    for (i = 0; i < checker->program->implement_blocks.count; i++) {
        FreyaImplementDecl *implement =
            (FreyaImplementDecl *)freya_vec_get(&checker->program->implement_blocks, i);
        for (j = 0; j < implement->methods.count; j++) {
            FreyaFunction *method =
                (FreyaFunction *)freya_vec_get(
                    &implement->methods, j);
            if (method->body_checked) {
                continue;
            }
            method->body_checked = 1;
            checker->extra_type_params = &implement->type_params;
            checker->current_class_name =
                implement->is_class_body
                    ? implement->receiver->struct_name
                    : NULL;
            freya_checker_check_function_body(checker, method);
        }
    }
    checker->current_class_name = NULL;
    checker->extra_type_params = NULL;
    for (i = 0; i < checker->program->traits.count; i++) {
        FreyaTraitDecl *decl =
            (FreyaTraitDecl *)freya_vec_get(&checker->program->traits, i);
        if (decl->is_builtin) {
            continue;
        }
        for (j = 0; j < decl->methods.count; j++) {
            FreyaFunction *method =
                (FreyaFunction *)freya_vec_get(&decl->methods, j);
            FreyaVec saved_params;
            if (!method->has_body || method->body_checked) {
                continue;
            }
            method->body_checked = 1;
            /* Default bodies are checked once, abstractly, with
               Self bounded by the trait itself. */
            saved_params = method->type_params;
            method->type_params =
                *freya_checker_trait_context(checker, decl);
            checker->extra_type_params = NULL;
            freya_checker_check_function_body(checker, method);
            method->type_params = saved_params;
        }
    }
    checker->extra_type_params = NULL;
}

int freya_check_with_options(FreyaArena *arena, FreyaProgram *program,
                             FreyaDiagList *diags,
                             FreyaCheckOptions options) {
    FreyaChecker checker;
    /* Zero first: every flag starts off, including ones only
       set around a single call. A field added without an
       initializer here reads stack garbage, which differs by
       platform. */
    memset(&checker, 0, sizeof checker);
    checker.arena = arena;
    checker.program = program;
    checker.diags = diags;
    checker.scope_depth = 0;
    checker.loop_depth = 0;
    checker.ast_depth = 0;
    checker.ast_depth_reported = 0;
    checker.return_type = NULL;
    checker.yield_type = NULL;
    checker.function_name = NULL;
    checker.type_params = NULL;
    checker.extra_type_params = NULL;
    checker.current_class_name = NULL;
    checker.current_is_constructor = 0;
    checker.current_file = NULL;
    checker.current_package = NULL;
    checker.current_module = NULL;
    checker.in_stdlib_module = 0;
    checker.in_task_primitive_call = 0;
    checker.options = options;
    freya_vec_init(&checker.symbols, sizeof(FreyaCheckerSymbol));
    freya_vec_init(&checker.lambdas, sizeof(FreyaExpr *));
    freya_vec_init(&checker.alias_stack, sizeof(const char *));
    freya_vec_init(&checker.overload_functions,
                   sizeof(FreyaFunction *));
    freya_vec_init(&checker.overload_methods,
                   sizeof(FreyaOverloadCandidate));
    freya_checker_build_indexes(&checker);
    assign_host_indices(program);
    freya_checker_validate_annotations(&checker);

    validate_structs(&checker);
    validate_enums(&checker);
    validate_aliases(&checker);
    validate_constants(&checker);
    validate_traits(&checker);
    validate_impls(&checker);
    validate_functions(&checker);
    freya_checker_validate_overloads(&checker);
    validate_main(&checker);
    check_bodies(&checker);
    checker.type_params = NULL;
    diags->current_file = NULL;
    freya_checker_free_indexes(&checker);
    return !freya_diag_has_errors(diags);
}

int freya_check(FreyaArena *arena, FreyaProgram *program,
                FreyaDiagList *diags) {
    FreyaCheckOptions options;
    options.include_tests = 0;
    options.entry_tests_only = 0;
    options.require_main = 1;
    return freya_check_with_options(arena, program, diags, options);
}
