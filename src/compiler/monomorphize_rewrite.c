#include "compiler/monomorphize_internal.h"

#include <stdio.h>
#include <string.h>

/* Rewriting concrete generic uses to their instantiations:
   type references request the instantiation they name,
   calls and constructions follow, and trait and dynamic
   dispatch resolve against the concrete receiver. */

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
            freya_mono_find_enum_decl(mono, type->struct_name, &index);
        if (enum_decl != NULL && enum_decl->type_params.count > 0 &&
            type->type_args.count == enum_decl->type_params.count) {
            type->struct_name = freya_mono_request_instantiation(
                mono, 2, index, enum_decl->name, &type->type_args,
                type->span, file);
            type->type_args.count = 0;
            type->module_alias = NULL;
        }
        return;
    }
    decl = freya_mono_find_struct_decl(mono, type->struct_name, &index);
    if (decl != NULL && decl->type_params.count > 0 &&
        type->type_args.count == decl->type_params.count) {
        type->struct_name = freya_mono_request_instantiation(
            mono, 1, index, decl->name, &type->type_args, type->span,
            file);
        type->type_args.count = 0;
        type->module_alias = NULL;
    }
}


/* Parses a mangled type name produced by freya_type_mangled_name
   back into a type. Monomorphization rewrites generic type names
   to their mangled form and clears type_args, so trait dispatch
   resolution on a substituted receiver recovers the implement type
   arguments from the name. Returns NULL on malformed input. */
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

static FreyaType *parse_mangled_type(Mono *mono, const char **cursor) {
    FreyaType *type;
    const char *start = *cursor;
    size_t length;
    char name[256];
    if (strncmp(*cursor, "SHARED ", 7) == 0) {
        FreyaType *inner;
        *cursor += 7;
        inner = parse_mangled_type(mono, cursor);
        if (inner == NULL) return NULL;
        inner->is_shared = 1;
        return inner;
    }
    if (strncmp(*cursor, "ARRAY OF ", 9) == 0) {
        FreyaType *elem;
        *cursor += 9;
        elem = parse_mangled_type(mono, cursor);
        if (elem == NULL) return NULL;
        type = (FreyaType *)freya_arena_alloc(mono->arena, sizeof *type);
        memset(type, 0, sizeof *type);
        type->kind = FREYA_TYPE_ARRAY;
        type->elem = elem;
        freya_vec_init(&type->type_args, sizeof(FreyaType *));
        freya_vec_init(&type->params, sizeof(FreyaType *));
        return type;
    }
    if (strncmp(*cursor, "DYNAMIC ", 8) == 0) {
        FreyaType *trait_ref;
        *cursor += 8;
        trait_ref = parse_mangled_type(mono, cursor);
        if (trait_ref == NULL) return NULL;
        type = (FreyaType *)freya_arena_alloc(mono->arena, sizeof *type);
        memset(type, 0, sizeof *type);
        type->kind = FREYA_TYPE_DYNAMIC;
        type->struct_name = trait_ref->struct_name;
        type->type_args = trait_ref->type_args;
        freya_vec_init(&type->params, sizeof(FreyaType *));
        return type;
    }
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
    } else if (strncmp(*cursor, "Function(IMMUTABLE VALUE ", 9) == 0) {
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
        if (strncmp(*cursor, ") RETURNS IMMUTABLE VALUE ", 10) != 0) {
            return NULL;
        }
        *cursor += 10;
        {
            int is_mutable = 0;
            int is_reference = 0;
            if (!parse_mangled_binding_mode(
                    cursor, &is_mutable, &is_reference)) {
                return NULL;
            }
            type->return_type = parse_mangled_type(mono, cursor);
            if (type->return_type == NULL) {
                return NULL;
            }
            type->return_type->binding_is_mutable = is_mutable;
            type->return_type->binding_is_reference = is_reference;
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
        if (strcmp(name, "integer") == 0) {
            type->kind = FREYA_TYPE_INTEGER;
        } else if (strcmp(name, "float") == 0) {
            type->kind = FREYA_TYPE_FLOAT;
        } else if (strcmp(name, "boolean") == 0) {
            type->kind = FREYA_TYPE_BOOLEAN;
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
        } else if (strcmp(name, "character") == 0) {
            type->kind = FREYA_TYPE_CHARACTER;
        } else if (strcmp(name, "DYNAMIC") == 0) {
            type->kind = FREYA_TYPE_DYNAMIC;
        } else if (strcmp(name, "Map") == 0) {
            type->kind = FREYA_TYPE_MAP;
            type->struct_name = "Map";
        } else if (strcmp(name, "Set") == 0) {
            type->kind = FREYA_TYPE_SET;
            type->struct_name = "Set";
        } else if (freya_mono_find_enum_decl(mono, name, &index) != NULL) {
            type->kind = FREYA_TYPE_ENUM;
            type->struct_name = freya_arena_strdup(mono->arena, name);
        } else {
            type->kind = FREYA_TYPE_STRUCT;
            type->struct_name = freya_arena_strdup(mono->arena, name);
        }
        if (strncmp(*cursor, " OF ", 4) == 0) {
            *cursor += 4;
            for (;;) {
                FreyaType *arg = parse_mangled_type(mono, cursor);
                if (arg == NULL) {
                    return NULL;
                }
                FREYA_VEC_PUSH(mono->arena, &type->type_args, FreyaType *,
                               arg);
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
        if (type->kind == FREYA_TYPE_DYNAMIC &&
            type->type_args.count == 1) {
            /* DYNAMIC Trait OF args: the single parsed argument is
               the trait reference itself. */
            FreyaType *trait_ref =
                *(FreyaType **)freya_vec_get(&type->type_args, 0);
            type->struct_name = trait_ref->struct_name;
            type->type_args = trait_ref->type_args;
        }
    }
    return type;
}


static FreyaType *normalize_receiver_type(Mono *mono,
                                          const FreyaType *type,
                                          int depth) {
    FreyaType *copy;
    size_t i;
    if (type == NULL || depth > 512) {
        return (FreyaType *)type;
    }
    if ((type->kind == FREYA_TYPE_STRUCT ||
         type->kind == FREYA_TYPE_ENUM) &&
        type->struct_name != NULL && type->type_args.count == 0 &&
        strstr(type->struct_name, " OF ") != NULL) {
        const char *cursor = type->struct_name;
        FreyaType *parsed = parse_mangled_type(mono, &cursor);
        if (parsed != NULL && *cursor == '\0') {
            parsed->kind = type->kind;
            parsed->is_shared = type->is_shared;
            parsed->binding_is_mutable =
                type->binding_is_mutable;
            parsed->binding_is_reference =
                type->binding_is_reference;
            parsed->span = type->span;
            type = parsed;
        }
    }
    copy = (FreyaType *)freya_arena_alloc(mono->arena, sizeof *copy);
    *copy = *type;
    freya_vec_init(&copy->type_args, sizeof(FreyaType *));
    freya_vec_init(&copy->params, sizeof(FreyaType *));
    copy->elem = normalize_receiver_type(mono, type->elem,
                                         depth + 1);
    copy->return_type = normalize_receiver_type(
        mono, type->return_type, depth + 1);
    for (i = 0; i < type->type_args.count; i++) {
        FreyaType *arg = normalize_receiver_type(
            mono,
            *(FreyaType *const *)freya_vec_get(&type->type_args, i),
            depth + 1);
        FREYA_VEC_PUSH(mono->arena, &copy->type_args, FreyaType *,
                       arg);
    }
    for (i = 0; i < type->params.count; i++) {
        FreyaType *arg = normalize_receiver_type(
            mono,
            *(FreyaType *const *)freya_vec_get(&type->params, i),
            depth + 1);
        FREYA_VEC_PUSH(mono->arena, &copy->params, FreyaType *,
                       arg);
    }
    return copy;
}

static int mono_implement_param_index(
    const FreyaImplementDecl *implement, const FreyaType *type,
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

static int mono_pattern_contains_param(
    const FreyaImplementDecl *implement, const FreyaType *type,
    int depth) {
    size_t index;
    size_t i;
    if (type == NULL || depth > 512) {
        return 0;
    }
    if (mono_implement_param_index(implement, type, &index)) {
        return 1;
    }
    if (mono_pattern_contains_param(implement, type->elem,
                                    depth + 1) ||
        mono_pattern_contains_param(implement, type->return_type,
                                    depth + 1)) {
        return 1;
    }
    for (i = 0; i < type->type_args.count; i++) {
        if (mono_pattern_contains_param(
                implement,
                *(FreyaType *const *)freya_vec_get(
                    &type->type_args, i),
                depth + 1)) {
            return 1;
        }
    }
    for (i = 0; i < type->params.count; i++) {
        if (mono_pattern_contains_param(
                implement,
                *(FreyaType *const *)freya_vec_get(&type->params, i),
                depth + 1)) {
            return 1;
        }
    }
    return 0;
}

static int mono_unify_receiver_pattern(
    const FreyaImplementDecl *implement, const FreyaType *pattern,
    const FreyaType *receiver, FreyaType **bindings, int depth) {
    size_t index;
    size_t i;
    if (pattern == NULL || receiver == NULL) {
        return pattern == receiver;
    }
    if (depth > 512) {
        return 0;
    }
    if (mono_implement_param_index(implement, pattern, &index)) {
        if (bindings[index] == NULL) {
            bindings[index] = (FreyaType *)receiver;
            return 1;
        }
        return freya_type_equal(bindings[index], receiver);
    }
    if (!mono_pattern_contains_param(implement, pattern, 0)) {
        return freya_type_equal(pattern, receiver);
    }
    if (pattern->kind != receiver->kind ||
        pattern->is_shared != receiver->is_shared ||
        pattern->type_args.count != receiver->type_args.count ||
        pattern->params.count != receiver->params.count ||
        (depth > 0 &&
         (pattern->binding_is_mutable !=
              receiver->binding_is_mutable ||
          pattern->binding_is_reference !=
              receiver->binding_is_reference)) ||
        (pattern->struct_name == NULL) !=
            (receiver->struct_name == NULL) ||
        (pattern->struct_name != NULL &&
         strcmp(pattern->struct_name, receiver->struct_name) != 0) ||
        (pattern->module_alias == NULL) !=
            (receiver->module_alias == NULL) ||
        (pattern->module_alias != NULL &&
         strcmp(pattern->module_alias, receiver->module_alias) != 0)) {
        return 0;
    }
    if (!mono_unify_receiver_pattern(implement, pattern->elem,
                                     receiver->elem, bindings,
                                     depth + 1) ||
        !mono_unify_receiver_pattern(implement,
                                     pattern->return_type,
                                     receiver->return_type,
                                     bindings, depth + 1)) {
        return 0;
    }
    for (i = 0; i < pattern->type_args.count; i++) {
        if (!mono_unify_receiver_pattern(
                implement,
                *(FreyaType *const *)freya_vec_get(
                    &pattern->type_args, i),
                *(FreyaType *const *)freya_vec_get(
                    &receiver->type_args, i),
                bindings, depth + 1)) {
            return 0;
        }
    }
    for (i = 0; i < pattern->params.count; i++) {
        if (!mono_unify_receiver_pattern(
                implement,
                *(FreyaType *const *)freya_vec_get(
                    &pattern->params, i),
                *(FreyaType *const *)freya_vec_get(
                    &receiver->params, i),
                bindings, depth + 1)) {
            return 0;
        }
    }
    return 1;
}

/* Resolves trait dispatch recorded by the checker on an abstract
   receiver, now that monomorphization has substituted a concrete
   receiver type. Primitive receivers keep resolved_name NULL; the
   compiler emits the builtin operator for them. wanted_args,
   when given, are the trait arguments the checker recorded for
   the dispatch (a Convert target, a dynamic entry's trait
   arguments): only the implement whose substituted trait
   arguments equal them resolves, because one receiver may
   implement Convert once per target. */
static void resolve_trait_dispatch(Mono *mono, const char *trait_name,
                                   const char *method_name,
                                   const FreyaType *receiver,
                                   const FreyaVec *wanted_args,
                                   const char **resolved_name,
                                   FreyaVec *type_args) {
    size_t i;
    size_t j;
    if (wanted_args != NULL && *resolved_name == NULL) {
        /* A dynamic entry carries its wanted trait arguments
           in type_args until resolution replaces them with the
           implement instantiation arguments. */
        type_args->count = 0;
    }
    if (trait_name == NULL || method_name == NULL ||
        *resolved_name != NULL || receiver == NULL ||
        (receiver->kind != FREYA_TYPE_STRUCT &&
         receiver->kind != FREYA_TYPE_ENUM &&
         receiver->kind != FREYA_TYPE_ARRAY &&
         receiver->kind != FREYA_TYPE_MAP &&
         receiver->kind != FREYA_TYPE_SET)) {
        return;
    }
    receiver = normalize_receiver_type(mono, receiver, 0);
    for (i = 0; i < mono->implement_blocks.count; i++) {
        const FreyaImplementDecl *implement =
            (const FreyaImplementDecl *)freya_vec_get(&mono->implement_blocks, i);
        char receiver_name[512];
        char buffer[1536];
        FreyaVec receiver_args;
        if (implement->trait_name == NULL ||
            strcmp(implement->trait_name, trait_name) != 0 ||
            implement->receiver->kind != receiver->kind ||
            implement->receiver->is_shared != receiver->is_shared) {
            continue;
        }
        freya_vec_init(&receiver_args, sizeof(FreyaType *));
        {
            FreyaType **bindings = (FreyaType **)freya_arena_alloc(
                mono->arena,
                sizeof(FreyaType *) *
                    (implement->type_params.count == 0
                         ? 1
                         : implement->type_params.count));
            int bound = 1;
            memset(bindings, 0,
                   sizeof(FreyaType *) *
                       (implement->type_params.count == 0
                            ? 1
                            : implement->type_params.count));
            if (!mono_unify_receiver_pattern(
                    implement, implement->receiver, receiver,
                    bindings, 0)) {
                continue;
            }
            for (j = 0; j < implement->type_params.count; j++) {
                if (bindings[j] == NULL) {
                    bound = 0;
                    break;
                }
                FREYA_VEC_PUSH(mono->arena, &receiver_args,
                               FreyaType *, bindings[j]);
            }
            if (!bound) {
                continue;
            }
        }
        if (wanted_args != NULL) {
            int matches =
                implement->trait_args.count == wanted_args->count;
            for (j = 0; matches && j < wanted_args->count; j++) {
                FreyaType *substituted = freya_mono_clone_type(
                    mono,
                    *(FreyaType **)freya_vec_get(
                        &implement->trait_args, j),
                    &implement->type_params, &receiver_args);
                char have_name[512];
                char want_name[512];
                freya_type_mangled_name(substituted, have_name,
                                        sizeof have_name);
                freya_type_mangled_name(
                    *(FreyaType **)freya_vec_get(wanted_args, j),
                    want_name, sizeof want_name);
                matches = strcmp(have_name, want_name) == 0;
            }
            if (!matches) {
                continue;
            }
        }
        freya_type_mangled_name(implement->receiver, receiver_name,
                                sizeof receiver_name);
        if (strcmp(method_name, "convert") == 0 &&
            implement->trait_args.count == 1) {
            char target_name[512];
            freya_type_mangled_name(
                *(FreyaType **)freya_vec_get(
                    &implement->trait_args, 0),
                target_name, sizeof target_name);
            snprintf(buffer, sizeof buffer,
                     "%s.%s.convert OF %s", receiver_name,
                     trait_name, target_name);
        } else {
            snprintf(buffer, sizeof buffer, "%s.%s.%s",
                     receiver_name, trait_name, method_name);
        }
        *resolved_name = freya_arena_strdup(mono->arena, buffer);
        type_args->count = 0;
        for (j = 0; j < receiver_args.count; j++) {
            FREYA_VEC_PUSH(mono->arena, type_args, FreyaType *,
                           *(FreyaType **)freya_vec_get(
                               &receiver_args, j));
        }
        return;
    }
    if (wanted_args != NULL) {
        /* The wanted arguments rode in type_args for a dynamic
           entry; they are not instantiation arguments, so a
           dispatch that resolves to no implement (a primitive
           receiver) must not keep them. */
        type_args->count = 0;
    }
}

static const char *operator_method_name(FreyaOp op) {
    switch (op) {
    case FREYA_OP_ADD: return "add";
    case FREYA_OP_SUB: return "sub";
    case FREYA_OP_MUL: return "mul";
    case FREYA_OP_DIV: return "DIV";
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

/* Vtable slot of a trait method in a dynamic type, mirroring the
   checker's flattening: supertrait methods first in declaration
   order (transitively, deduplicated by trait name and
   arguments), then the trait's own methods. Returns -1 when
   absent. Needed when an abstract receiver is instantiated with
   a dynamic type, so dispatch recorded as trait dispatch becomes
   a vtable call. wanted_target selects between Convert entries
   for different targets: a trait with Convert supertraits for
   integer and string has two convert slots, and the AS target
   (or the convert call's recorded target) chooses. */
static int dynamic_slot_walk(Mono *mono, const char *trait_name,
                         const FreyaVec *trait_args,
                         const char *declaring, const char *method,
                         const FreyaType *wanted_target,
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
        FreyaVec super_args;
        char key[1024];
        size_t used;
        int duplicate = 0;
        freya_vec_init(&super_args, sizeof(FreyaType *));
        for (j = 0; j < super->type_args.count; j++) {
            FREYA_VEC_PUSH(
                mono->arena, &super_args, FreyaType *,
                freya_mono_clone_type(
                    mono,
                    *(FreyaType **)freya_vec_get(
                        &super->type_args, j),
                    &trait->type_params, trait_args));
        }
        snprintf(key, sizeof key, "%s", super->trait_name);
        for (j = 0; j < super_args.count; j++) {
            char arg_name[512];
            freya_type_mangled_name(
                *(FreyaType **)freya_vec_get(&super_args, j),
                arg_name, sizeof arg_name);
            used = strlen(key);
            if (used + 1 < sizeof key) {
                snprintf(key + used, sizeof key - used, " OF %s",
                         arg_name);
            }
        }
        for (j = 0; j < *seen_count; j++) {
            if (strcmp(seen[j], key) == 0) {
                duplicate = 1;
            }
        }
        if (duplicate) {
            continue;
        }
        if (*seen_count < 64) {
            seen[(*seen_count)++] =
                freya_arena_strdup(mono->arena, key);
        }
        if (dynamic_slot_walk(mono, super->trait_name, &super_args,
                              declaring, method, wanted_target,
                              seen, seen_count, slot,
                              mutable_self_out, depth + 1)) {
            return 1;
        }
    }
    for (j = 0; j < trait->methods.count; j++) {
        const FreyaFunction *candidate =
            (const FreyaFunction *)freya_vec_get(&trait->methods, j);
        int target_matches = wanted_target == NULL;
        if (!target_matches && trait_args->count == 1) {
            char have_name[512];
            char want_name[512];
            freya_type_mangled_name(
                *(FreyaType **)freya_vec_get(trait_args, 0),
                have_name, sizeof have_name);
            freya_type_mangled_name(wanted_target, want_name,
                                    sizeof want_name);
            target_matches = strcmp(have_name, want_name) == 0;
        }
        if (strcmp(trait->name, declaring) == 0 &&
            strcmp(candidate->name, method) == 0 &&
            target_matches) {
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

static int dynamic_method_slot(Mono *mono, const char *dynamic_trait,
                           const FreyaVec *dynamic_args,
                           const char *declaring, const char *method,
                           const FreyaType *wanted_target,
                           int *mutable_self_out) {
    const char *seen[64];
    size_t seen_count = 0;
    int slot = 0;
    if (mutable_self_out != NULL) {
        *mutable_self_out = 0;
    }
    if (!dynamic_slot_walk(mono, dynamic_trait, dynamic_args,
                           declaring, method, wanted_target, seen,
                           &seen_count, &slot, mutable_self_out,
                           0)) {
        return -1;
    }
    return slot;
}

static void rewrite_expr(Mono *mono, FreyaExpr *expr, const char *file) {
    size_t i;
    if (expr == NULL) {
        return;
    }
    if (expr->kind == FREYA_EXPR_DYNAMIC_COERCE) {
        size_t k;
        rewrite_type(mono, expr->type, file);
        rewrite_expr(mono, expr->left, file);
        for (k = 0; k < expr->dynamic_vtable.count; k++) {
            FreyaDynamicVtableEntry *entry =
                (FreyaDynamicVtableEntry *)freya_vec_get(&expr->dynamic_vtable,
                                                     k);
            size_t a;
            if (expr->dynamic_mode == FREYA_DYNAMIC_ABSTRACT &&
                entry->name != NULL) {
                const char *resolved = NULL;
                FreyaVec wanted_args = entry->type_args;
                resolve_trait_dispatch(mono, entry->trait_name,
                                       entry->name,
                                       expr->left->type,
                                       &wanted_args, &resolved,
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
                    freya_mono_find_function_decl(mono, entry->name, &index);
                if (decl != NULL && decl->type_params.count > 0 &&
                    entry->type_args.count ==
                        decl->type_params.count) {
                    entry->name = freya_mono_request_instantiation(
                        mono, 0, index, decl->name, &entry->type_args,
                        expr->span, file);
                    entry->type_args.count = 0;
                }
            }
        }
        if (expr->dynamic_mode == FREYA_DYNAMIC_ITERATOR &&
            expr->type != NULL && expr->type->type_args.count == 1) {
            /* The Maybe OF T the iterator next returns. */
            size_t index = 0;
            const FreyaEnumDecl *decl =
                freya_mono_find_enum_decl(mono, "Maybe", &index);
            if (decl != NULL) {
                freya_mono_request_instantiation(mono, 2, index, decl->name,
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
                      : expr->kind == FREYA_EXPR_CONVERT
                            ? "convert"
                            : operator_method_name(expr->op);
        if (expr->left->type != NULL &&
            expr->left->type->kind == FREYA_TYPE_DYNAMIC &&
            method_name != NULL) {
            int mutable_self = 0;
            int slot = dynamic_method_slot(
                mono, expr->left->type->struct_name,
                &expr->left->type->type_args, expr->trait_name,
                method_name,
                strcmp(method_name, "convert") == 0
                    ? expr->convert_type
                    : NULL,
                &mutable_self);
            if (slot >= 0) {
                expr->variant_index = (size_t)slot;
                expr->inclusive = mutable_self;
            }
        } else {
            /* An AS conversion records its lowered name in
               convert_method, not resolved_name. A convert
               dispatch records its target in convert_type, so
               the implement for that target resolves when the
               concrete receiver converts to several. */
            FreyaVec wanted_args;
            const FreyaVec *wanted = NULL;
            freya_vec_init(&wanted_args, sizeof(FreyaType *));
            if (method_name != NULL &&
                strcmp(method_name, "convert") == 0 &&
                expr->convert_type != NULL) {
                FREYA_VEC_PUSH(mono->arena, &wanted_args,
                               FreyaType *, expr->convert_type);
                wanted = &wanted_args;
            }
            resolve_trait_dispatch(
                mono, expr->trait_name, method_name, expr->left->type,
                wanted,
                expr->kind == FREYA_EXPR_CONVERT
                    ? &expr->convert_method
                    : &expr->resolved_name,
                &expr->type_args);
        }
    }
    /* Every expression type is rewritten so generic instantiations
       it names (including std Maybe/Result results, which no
       source type names) are requested. */
    rewrite_type(mono, expr->type, file);
    rewrite_type(mono, expr->otherwise_return, file);
    rewrite_type(mono, expr->reflect_type, file);
    rewrite_type(mono, expr->convert_type, file);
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
            freya_mono_find_enum_decl(mono, expr->resolved_name, &index);
        if (decl != NULL && decl->type_params.count > 0 &&
            expr->type_args.count == decl->type_params.count) {
            expr->resolved_name = freya_mono_request_instantiation(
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
            freya_mono_find_function_decl(mono, expr->resolved_name, &index);
        if (decl != NULL && decl->type_params.count > 0 &&
            expr->type_args.count == decl->type_params.count) {
            expr->resolved_name = freya_mono_request_instantiation(
                mono, 0, index, decl->name, &expr->type_args, expr->span,
                file);
            expr->type_args.count = 0;
        }
    }
    if (expr->kind == FREYA_EXPR_CONVERT &&
        expr->convert_method != NULL && expr->type_args.count > 0) {
        size_t index = 0;
        const FreyaFunction *decl =
            freya_mono_find_function_decl(mono, expr->convert_method,
                                         &index);
        if (decl != NULL && decl->type_params.count > 0 &&
            expr->type_args.count == decl->type_params.count) {
            expr->convert_method = freya_mono_request_instantiation(
                mono, 0, index, decl->name, &expr->type_args,
                expr->span, file);
            expr->type_args.count = 0;
        }
    }
    if ((expr->kind == FREYA_EXPR_BINARY ||
         expr->kind == FREYA_EXPR_UNARY) &&
        expr->resolved_name != NULL && expr->type_args.count > 0) {
        size_t index = 0;
        const FreyaFunction *decl =
            freya_mono_find_function_decl(mono, expr->resolved_name, &index);
        if (decl != NULL && decl->type_params.count > 0 &&
            expr->type_args.count == decl->type_params.count) {
            expr->resolved_name = freya_mono_request_instantiation(
                mono, 0, index, decl->name, &expr->type_args, expr->span,
                file);
            expr->type_args.count = 0;
        }
    }
    if (expr->kind == FREYA_EXPR_CALL && expr->left != NULL &&
        expr->left->kind == FREYA_EXPR_NAME) {
        size_t index = 0;
        const FreyaFunction *decl =
            freya_mono_find_function_decl(mono, expr->left->text, &index);
        if (decl != NULL && decl->type_params.count > 0 &&
            expr->type_args.count == decl->type_params.count) {
            expr->left->text = freya_mono_request_instantiation(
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
        /* An overload member is named by its resolved
           mangled name; the written text is the set name. */
        const FreyaFunction *decl = freya_mono_find_function_decl(
            mono,
            expr->resolved_name != NULL ? expr->resolved_name
                                        : expr->text,
            &index);
        if (decl != NULL && decl->type_params.count > 0 &&
            expr->type_args.count == decl->type_params.count) {
            expr->resolved_name = freya_mono_request_instantiation(
                mono, 0, index, decl->name, &expr->type_args, expr->span,
                file);
            expr->type_args.count = 0;
            expr->module_alias = NULL;
        }
    }
    if (expr->core_method >= 0 && expr->resolved_name != NULL &&
        expr->type_args.count > 0) {
        const char *lt = strstr(expr->resolved_name, " OF ");
        const char *dot = strrchr(expr->resolved_name, '.');
        if (lt != NULL && dot != NULL && dot > lt) {
            size_t k;
            for (k = 0; k < mono->program->functions.count; k++) {
                const FreyaFunction *decl =
                    (const FreyaFunction *)freya_vec_get(
                        &mono->program->functions, k);
                const char *decl_lt = strstr(decl->name, " OF ");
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
                expr->resolved_name = freya_mono_request_instantiation(
                    mono, 0, k, decl->name, &expr->type_args, expr->span,
                    file);
                expr->type_args.count = 0;
                break;
            }
        }
    }
    if (expr->kind == FREYA_EXPR_CONSTRUCTION) {
        size_t index = 0;
        const FreyaStructDecl *decl =
            freya_mono_find_struct_decl(mono, expr->text, &index);
        if (decl != NULL && decl->type_params.count > 0 &&
            expr->type_args.count == decl->type_params.count) {
            expr->text = freya_mono_request_instantiation(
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
            stmt->expr->type->kind == FREYA_TYPE_DYNAMIC) {
            int slot = dynamic_method_slot(
                mono, stmt->expr->type->struct_name,
                &stmt->expr->type->type_args, "Iterator", "next",
                NULL, NULL);
            stmt->iterable_kind = FREYA_ITERABLE_DYNAMIC;
            stmt->dynamic_slot = slot >= 0 ? (size_t)slot : 0;
            stmt->type_args.count = 0;
        } else {
            resolve_trait_dispatch(mono, stmt->trait_name, "next",
                                   stmt->expr->type, NULL,
                                   &stmt->resolved_name,
                                   &stmt->type_args);
        }
    }
    if (stmt->trait_name != NULL && stmt->kind == FREYA_STMT_ASSIGN &&
        stmt->target != NULL) {
        resolve_trait_dispatch(mono, stmt->trait_name,
                               operator_method_name(stmt->op),
                               stmt->target->type, NULL,
                               &stmt->resolved_name,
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
        const FreyaEnumDecl *decl = freya_mono_find_enum_decl(mono, "Maybe", &index);
        if (decl != NULL) {
            FreyaVec args;
            freya_vec_init(&args, sizeof(FreyaType *));
            FREYA_VEC_PUSH(mono->arena, &args, FreyaType *, stmt->declared);
            freya_mono_request_instantiation(mono, 2, index, decl->name, &args,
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
           instantiation (Repeat OF string.next) while the
           declaration is Repeat OF T.next; instantiate it from
           the type args. */
        const char *lt = strstr(stmt->resolved_name, " OF ");
        const char *dot = strrchr(stmt->resolved_name, '.');
        if (lt != NULL && dot != NULL && dot > lt) {
            size_t k;
            for (k = 0; k < mono->program->functions.count; k++) {
                const FreyaFunction *decl =
                    (const FreyaFunction *)freya_vec_get(
                        &mono->program->functions, k);
                const char *decl_lt = strstr(decl->name, " OF ");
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
                stmt->resolved_name = freya_mono_request_instantiation(
                    mono, 0, k, decl->name, &stmt->type_args,
                    stmt->span, file);
                stmt->type_args.count = 0;
                break;
            }
        }
    }
}

void freya_mono_rewrite_function(Mono *mono, FreyaFunction *function) {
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

void freya_mono_rewrite_enum(Mono *mono, FreyaEnumDecl *decl) {
    size_t i;
    for (i = 0; i < decl->variants.count; i++) {
        rewrite_type(mono,
                     ((FreyaEnumVariant *)freya_vec_get(&decl->variants,
                                                        i))
                         ->payload,
                     decl->file);
    }
}

void freya_mono_rewrite_struct(Mono *mono, FreyaStructDecl *decl) {
    size_t i;
    for (i = 0; i < decl->fields.count; i++) {
        FreyaStructField *field =
            (FreyaStructField *)freya_vec_get(&decl->fields, i);
        rewrite_type(mono, field->type, decl->file);
        rewrite_expr(mono, field->initializer, decl->file);
    }
}
