#include "checker/internal.h"

#include <stdlib.h>

/* Whole-program checking: declaration validation order, struct
   cycles, and the freya_check entry points. Function signature
   and body checking live in checker_function.c. */
/* By-value containment cycle search over the struct
   declarations, memoized per declaration: state is 0
   unvisited, 1 on the current path, 2 settled, and cyclic
   records whether a containment cycle is reachable from the
   declaration. Without the memo, a diamond of structs each
   holding two of the previous one re-walked every path and
   checking took time exponential in the declaration count;
   with it each declaration settles once. Arrays, enums
   (heap payload), and function values break the chain:
   their storage is not inline. */
typedef struct {
    FreyaChecker *checker;
    unsigned char *state;
    unsigned char *cyclic;
} StructCycle;

static int struct_cycle(StructCycle *cycle,
                        const FreyaStructDecl *decl);

static int type_contains_struct(StructCycle *cycle,
                                const FreyaType *type) {
    size_t i;
    if (type == NULL) {
        return 0;
    }
    if (type->kind == FREYA_TYPE_TUPLE) {
        for (i = 0; i < type->params.count; i++) {
            if (type_contains_struct(
                    cycle,
                    *(FreyaType *const *)freya_vec_get(&type->params, i))) {
                return 1;
            }
        }
        return 0;
    }
    if (type->kind == FREYA_TYPE_STRUCT) {
        const FreyaStructDecl *inner = freya_checker_find_struct(
            cycle->checker, type->struct_name);
        return inner != NULL && struct_cycle(cycle, inner);
    }
    return 0;
}

/* Detects struct types that contain themselves by value.
   Declarations come from the program struct list (the loop
   below or find_struct), so the position in that list is
   the memo key. */
static int struct_cycle(StructCycle *cycle,
                        const FreyaStructDecl *decl) {
    const FreyaStructDecl *base = (const FreyaStructDecl *)
        cycle->checker->program->structs.items;
    size_t at = (size_t)(decl - base);
    size_t i;
    int result = 0;
    if (at >= cycle->checker->program->structs.count) {
        return 0;
    }
    if (cycle->state[at] == 2) {
        return cycle->cyclic[at];
    }
    if (cycle->state[at] == 1) {
        return 1; /* back edge to a declaration on the path */
    }
    cycle->state[at] = 1;
    for (i = 0; i < decl->fields.count; i++) {
        const FreyaStructField *field =
            (const FreyaStructField *)freya_vec_get(&decl->fields, i);
        if (type_contains_struct(cycle, field->type)) {
            result = 1;
            break;
        }
    }
    cycle->state[at] = 2;
    cycle->cyclic[at] = (unsigned char)result;
    return result;
}

/* Duplicate declaration counting: returns how many previous
   declarations carried this name and records this one, so a
   caller emits one diagnostic per previous declaration --
   the same diagnostics, in the same place, as the pairwise
   scan it replaces, without the quadratic scan. A NULL name
   never duplicates and is never recorded. */
static size_t seen_record(FreyaNameIndex *seen, const char *name) {
    size_t count = 0;
    if (name == NULL) {
        return 0;
    }
    (void)freya_name_index_get(seen, name, &count);
    freya_name_index_put(seen, name, count + 1, NULL, NULL);
    return count;
}

/* Composite duplicate key from up to three parts, each
   length-prefixed so part boundaries cannot collide; a NULL
   part encodes as length -1, distinct from any string. The
   key lives in the arena for the rest of the check. */
static const char *seen_key(FreyaArena *arena, const char *a,
                            const char *b, const char *c) {
    size_t size = (a == NULL ? 0 : strlen(a)) +
                  (b == NULL ? 0 : strlen(b)) +
                  (c == NULL ? 0 : strlen(c)) + 64;
    char *key = (char *)freya_arena_alloc(arena, size);
    snprintf(key, size, "%lld:%s|%lld:%s|%lld:%s",
             a == NULL ? -1LL : (long long)strlen(a),
             a == NULL ? "" : a,
             b == NULL ? -1LL : (long long)strlen(b),
             b == NULL ? "" : b,
             c == NULL ? -1LL : (long long)strlen(c),
             c == NULL ? "" : c);
    return key;
}

/* Member lists (fields, variants, trait methods; each
   carries its name as the first field) are usually
   short enough that building an index costs more than the
   pairwise scan; past this size the scan is the quadratic
   term a hostile declaration exploits. */
#define SEEN_INDEX_THRESHOLD 32

static size_t member_duplicates(FreyaNameIndex *seen, int use_index,
                                const FreyaVec *members, size_t at,
                                const char *name) {
    size_t dups = 0;
    size_t k;
    if (use_index) {
        return seen_record(seen, name);
    }
    for (k = 0; k < at; k++) {
        const char *other =
            *(const char *const *)freya_vec_get(members, k);
        if (name != NULL && other != NULL &&
            strcmp(name, other) == 0) {
            dups++;
        }
    }
    return dups;
}

/* A chain of previous declarations sharing one duplicate
   key: the index holds the latest position plus one, and
   previous links each declaration to the one before it with
   the same key. Walking a chain visits exactly the previous
   declarations a pairwise scan would diagnose, so duplicate
   diagnostics stay identical while the scan over unrelated
   declarations disappears. */
typedef struct {
    FreyaNameIndex index;
    size_t *previous; /* per declaration: previous position
                         plus one, or zero */
} DupChain;

static void dup_chain_init(DupChain *chain, FreyaArena *arena,
                           size_t count) {
    freya_name_index_init(&chain->index, count);
    chain->previous = (size_t *)freya_arena_alloc(
        arena, sizeof(size_t) * (count == 0 ? 1 : count));
    memset(chain->previous, 0,
           sizeof(size_t) * (count == 0 ? 1 : count));
}

static void dup_chain_free(DupChain *chain) {
    freya_name_index_free(&chain->index);
}

static void dup_chain_record(DupChain *chain, const char *key,
                             size_t at) {
    size_t head = 0;
    if (key == NULL) {
        return;
    }
    (void)freya_name_index_get(&chain->index, key, &head);
    chain->previous[at] = head;
    freya_name_index_put(&chain->index, key, at + 1, NULL, NULL);
}

enum {
    DUP_TEST = 0,
    DUP_SETUP_TEARDOWN = 1,
    DUP_NAME = 2,
    DUP_HOST = 3,
    DUP_TEARDOWN_WALK = 4 /* emits as DUP_SETUP_TEARDOWN */
};

typedef struct {
    size_t at; /* previous declaration position */
    int category;
} DupEvent;

static int dup_event_order(const void *left, const void *right) {
    const DupEvent *a = (const DupEvent *)left;
    const DupEvent *b = (const DupEvent *)right;
    if (a->at != b->at) {
        return a->at < b->at ? -1 : 1;
    }
    if (a->category != b->category) {
        return a->category < b->category ? -1 : 1;
    }
    return 0;
}

/* Collect one diagnostic event per previous declaration in
   the chain for key. Two categories filter their chain the
   way the pairwise scan did: a host duplicate is suppressed
   when the names also match (the name diagnostic covers the
   pair), and a block that is both setup and teardown gets
   one diagnostic per previous block, not one per role. */
static void dup_collect(FreyaArena *arena, FreyaVec *events,
                        DupChain *chain, const char *key,
                        int category, const FreyaProgram *program,
                        const FreyaFunction *function) {
    size_t at = 0;
    if (key == NULL ||
        !freya_name_index_get(&chain->index, key, &at)) {
        return;
    }
    while (at != 0) {
        const FreyaFunction *other =
            (const FreyaFunction *)freya_vec_get(
                &program->functions, at - 1);
        int keep = 1;
        if (category == DUP_HOST && function->name != NULL &&
            other->name != NULL &&
            strcmp(function->name, other->name) == 0) {
            keep = 0;
        }
        if (category == DUP_TEARDOWN_WALK && function->is_setup &&
            other->is_setup) {
            /* Both blocks are setup and teardown: the setup
               chain already produced this pair's one event. */
            keep = 0;
        }
        if (keep) {
            DupEvent event;
            event.at = at - 1;
            event.category = category == DUP_TEARDOWN_WALK
                                 ? DUP_SETUP_TEARDOWN
                                 : category;
            FREYA_VEC_PUSH(arena, events, DupEvent, event);
        }
        at = chain->previous[at - 1];
    }
}

void freya_checker_validate_type_params(FreyaChecker *checker, const FreyaVec *params,
                                 const char *owner) {
    size_t i;
    size_t j;
    for (i = 0; i < params->count; i++) {
        const FreyaTypeParam *param =
            (const FreyaTypeParam *)freya_vec_get(params, i);
        if (param->span.length == 0) {
            /* Synthetic builtin declaration (Option, Pair, builtin
               traits): its parameter names never shadow user code. */
            continue;
        }
        if (freya_checker_is_builtin_name(param->name) ||
            strcmp(param->name, "Function") == 0 ||
            strcmp(param->name, "void") == 0 ||
            strcmp(param->name, "bool") == 0 ||
            strcmp(param->name, "string") == 0 ||
            strcmp(param->name, "char") == 0) {
            freya_checker_diag(checker, param->span, FREYA_DIAG_NAME_DUPLICATE,
                 "type parameter '%s' in %s shadows a builtin type",
                 param->name, owner);
        }
        if (freya_checker_find_struct(checker, param->name) != NULL) {
            freya_checker_diag(checker, param->span, FREYA_DIAG_NAME_DUPLICATE,
                 "type parameter '%s' in %s shadows a struct type",
                 param->name, owner);
        }
        if (freya_checker_find_enum(checker, param->name) != NULL) {
            freya_checker_diag(checker, param->span, FREYA_DIAG_NAME_DUPLICATE,
                 "type parameter '%s' in %s shadows an enum type",
                 param->name, owner);
        }
        if (freya_checker_find_trait(checker, param->name) != NULL) {
            freya_checker_diag(checker, param->span, FREYA_DIAG_NAME_DUPLICATE,
                 "type parameter '%s' in %s shadows a trait",
                 param->name, owner);
        }
        for (j = 0; j < i; j++) {
            const FreyaTypeParam *other =
                (const FreyaTypeParam *)freya_vec_get(params, j);
            if (strcmp(param->name, other->name) == 0) {
                freya_checker_diag(checker, param->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                     "type parameter '%s' is declared twice in %s",
                     param->name, owner);
            }
        }
    }
}



static int test_block_included(const FreyaChecker *checker,
                               const FreyaFunction *function) {
    if (!function->is_test && !function->is_setup &&
        !function->is_teardown) {
        return 1;
    }
    if (!checker->options.include_tests) {
        return 0;
    }
    return !checker->options.entry_tests_only ||
           function->in_entry_module;
}

/* Source host declarations carry no index until here. Assign
   each one past every index a synthesized declaration already
   owns (embedding registrations, macro host functions), so an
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
        if (function->is_host &&
            function->host_index != (size_t)-1 &&
            function->host_index >= next) {
            next = function->host_index + 1;
        }
    }
    for (i = 0; i < program->functions.count; i++) {
        FreyaFunction *function =
            (FreyaFunction *)freya_vec_get(&program->functions, i);
        if (function->is_host &&
            function->host_index == (size_t)-1) {
            function->host_index = next++;
        }
    }
}

int freya_check_with_options(FreyaArena *arena, FreyaProgram *program,
                             FreyaDiagList *diags,
                             FreyaCheckOptions options) {
    FreyaChecker checker;
    size_t i;
    size_t j;
    const FreyaFunction *main_function;
    checker.arena = arena;
    checker.program = program;
    checker.diags = diags;
    checker.scope_depth = 0;
    checker.loop_depth = 0;
    checker.return_type = NULL;
    checker.yield_type = NULL;
    checker.function_name = NULL;
    checker.type_params = NULL;
    checker.extra_type_params = NULL;
    checker.current_class_name = NULL;
    checker.current_is_constructor = 0;
    checker.current_file = NULL;
    checker.in_stdlib_module = 0;
    checker.options = options;
    freya_vec_init(&checker.symbols, sizeof(FreyaCheckerSymbol));
    freya_vec_init(&checker.lambdas, sizeof(FreyaExpr *));
    freya_vec_init(&checker.alias_stack, sizeof(const char *));
    freya_checker_build_indexes(&checker);
    assign_host_indices(program);
    freya_checker_validate_annotations(&checker);

    StructCycle cycle;
    size_t struct_bytes =
        program->structs.count == 0 ? 1 : program->structs.count;
    cycle.checker = &checker;
    cycle.state =
        (unsigned char *)freya_arena_alloc(arena, struct_bytes);
    cycle.cyclic =
        (unsigned char *)freya_arena_alloc(arena, struct_bytes);
    memset(cycle.state, 0, struct_bytes);
    memset(cycle.cyclic, 0, struct_bytes);
    FreyaNameIndex seen;
    freya_name_index_init(&seen, program->structs.count);
    for (i = 0; i < program->structs.count; i++) {
        FreyaStructDecl *decl =
            (FreyaStructDecl *)freya_vec_get(&program->structs, i);
        diags->current_file = decl->file;
        checker.type_params = &decl->type_params;
        checker.extra_type_params = NULL;
        freya_checker_validate_type_params(&checker, &decl->type_params, decl->name);
        freya_checker_validate_bounds(&checker, &decl->type_params);
        {
            size_t dups = seen_record(&seen, decl->name);
            while (dups > 0) {
                dups--;
                freya_checker_diag(&checker, decl->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                    "struct '%s' is already declared",
                     decl->name);
            }
        }
        if (!decl->is_builtin && decl->name != NULL &&
            (strcmp(decl->name, "Option") == 0 ||
                 strcmp(decl->name, "Map") == 0 ||
                 strcmp(decl->name, "Set") == 0 ||
             strcmp(decl->name, "Map") == 0 ||
             strcmp(decl->name, "Set") == 0 ||
             strcmp(decl->name, "Result") == 0 ||
             strcmp(decl->name, "Pair") == 0 ||
             strcmp(decl->name, "JsonValue") == 0 ||
             strcmp(decl->name, "Function") == 0 ||
             strcmp(decl->name, "Iterator") == 0 ||
             strcmp(decl->name, "Some") == 0 ||
             strcmp(decl->name, "None") == 0 ||
             strcmp(decl->name, "Ok") == 0 ||
             strcmp(decl->name, "Err") == 0 ||
             freya_checker_is_builtin_trait_name(decl->name) ||
             freya_checker_find_trait(&checker, decl->name) != NULL ||
             freya_checker_find_enum(&checker, decl->name) != NULL)) {
            freya_checker_diag(&checker, decl->span, FREYA_DIAG_NAME_DUPLICATE,
                 "struct name '%s' collides with an enum, trait, or "
                 "builtin type",
                 decl->name);
        }
        if (decl->fields.count == 0 && !decl->is_class) {
            freya_checker_diag(&checker, decl->span, FREYA_DIAG_TYPE_INVALID,
                 "struct '%s' must declare at least one field", decl->name);
        }
        {
            FreyaNameIndex field_seen;
            int field_index =
                decl->fields.count > SEEN_INDEX_THRESHOLD;
            if (field_index) {
                freya_name_index_init(&field_seen,
                                      decl->fields.count);
            }
            for (j = 0; j < decl->fields.count; j++) {
                FreyaStructField *field =
                    (FreyaStructField *)freya_vec_get(&decl->fields, j);
                size_t dups;
                freya_checker_validate_type(&checker, field->type, 0, "a struct field");
                dups = member_duplicates(&field_seen, field_index,
                                         &decl->fields, j,
                                         field->name);
                while (dups > 0) {
                    dups--;
                    freya_checker_diag(&checker, field->span,
                        FREYA_DIAG_NAME_DUPLICATE,
                         "field '%s' is declared twice in struct '%s'",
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
            for (a = 0; a < program->impls.count; a++) {
                const FreyaImplDecl *impl =
                    (const FreyaImplDecl *)freya_vec_get(
                        &program->impls, a);
                size_t b;
                if (!impl->is_class_body ||
                    impl->receiver->struct_name == NULL ||
                    strcmp(impl->receiver->struct_name, decl->name) !=
                        0) {
                    continue;
                }
                for (b = 0; b < impl->methods.count; b++) {
                    const FreyaFunction *method =
                        (const FreyaFunction *)freya_vec_get(
                            &impl->methods, b);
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
                                &checker, method->span,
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
                        for (g = 0; g < impl->methods.count; g++) {
                            const FreyaFunction *getter =
                                (const FreyaFunction *)freya_vec_get(
                                    &impl->methods, g);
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
                                        &checker, value->span,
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
        if (struct_cycle(&cycle, decl)) {
            freya_checker_diag(&checker, decl->span,
                FREYA_DIAG_TYPE_RECURSIVE,
                 "struct '%s' contains itself by value", decl->name);
        }
    }

    freya_name_index_free(&seen);
    freya_name_index_init(&seen, program->enums.count);
    for (i = 0; i < program->enums.count; i++) {
        FreyaEnumDecl *decl =
            (FreyaEnumDecl *)freya_vec_get(&program->enums, i);
        diags->current_file = decl->file;
        checker.type_params = &decl->type_params;
        checker.extra_type_params = NULL;
        freya_checker_validate_type_params(&checker, &decl->type_params, decl->name);
        freya_checker_validate_bounds(&checker, &decl->type_params);
        {
            size_t dups = seen_record(&seen, decl->name);
            while (dups > 0) {
                dups--;
                freya_checker_diag(&checker, decl->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                     "enum '%s' is already declared", decl->name);
            }
        }
        if (!decl->is_builtin && decl->name != NULL &&
            (strcmp(decl->name, "Some") == 0 ||
             strcmp(decl->name, "None") == 0 ||
             strcmp(decl->name, "Ok") == 0 ||
             strcmp(decl->name, "Err") == 0 ||
             strcmp(decl->name, "Option") == 0 ||
                 strcmp(decl->name, "Map") == 0 ||
                 strcmp(decl->name, "Set") == 0 ||
             strcmp(decl->name, "Result") == 0 ||
             strcmp(decl->name, "Pair") == 0 ||
             strcmp(decl->name, "JsonValue") == 0 ||
             strcmp(decl->name, "Function") == 0 ||
             freya_checker_is_builtin_trait_name(decl->name) ||
             freya_checker_find_trait(&checker, decl->name) != NULL ||
             strcmp(decl->name, "Iterator") == 0)) {
            freya_checker_diag(&checker, decl->span, FREYA_DIAG_TYPE_INVALID,
                 "enum name '%s' is reserved for a builtin type, trait, "
                 "or variant",
                 decl->name);
        }
        if (decl->variants.count == 0) {
            freya_checker_diag(&checker, decl->span, FREYA_DIAG_TYPE_INVALID,
                 "enum '%s' must declare at least one variant",
                 decl->name);
        }
        {
            FreyaNameIndex variant_seen;
            int variant_index =
                decl->variants.count > SEEN_INDEX_THRESHOLD;
            if (variant_index) {
                freya_name_index_init(&variant_seen,
                                      decl->variants.count);
            }
            for (j = 0; j < decl->variants.count; j++) {
                FreyaEnumVariant *variant =
                    (FreyaEnumVariant *)freya_vec_get(&decl->variants, j);
                size_t dups;
                if (variant->payload != NULL) {
                    freya_checker_validate_type(&checker, variant->payload, 0,
                                  "a variant payload");
                }
                dups = member_duplicates(&variant_seen, variant_index,
                                         &decl->variants, j,
                                         variant->name);
                while (dups > 0) {
                    dups--;
                    freya_checker_diag(&checker, variant->span,
                        FREYA_DIAG_NAME_DUPLICATE,
                         "variant '%s' is declared twice in enum '%s'",
                         variant->name, decl->name);
                }
            }
            if (variant_index) {
                freya_name_index_free(&variant_seen);
            }
        }
    }

    freya_name_index_free(&seen);
    freya_name_index_init(&seen, program->aliases.count);
    for (i = 0; i < program->aliases.count; i++) {
        FreyaAliasDecl *decl =
            (FreyaAliasDecl *)freya_vec_get(&program->aliases, i);
        diags->current_file = decl->file;
        checker.type_params = NULL;
        checker.extra_type_params = NULL;
        {
            size_t dups = seen_record(&seen, decl->name);
            while (dups > 0) {
                dups--;
                freya_checker_diag(&checker, decl->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                     "type alias '%s' is already declared", decl->name);
            }
        }
        if (freya_checker_find_struct(&checker, decl->name) != NULL ||
            freya_checker_find_enum(&checker, decl->name) != NULL ||
            freya_checker_find_trait(&checker, decl->name) != NULL ||
            freya_checker_is_builtin_name(decl->name)) {
            freya_checker_diag(&checker, decl->span, FREYA_DIAG_NAME_DUPLICATE,
                 "type alias '%s' collides with a declared type", decl->name);
        }
        {
            FreyaType *probe = freya_checker_make_type(
                &checker, FREYA_TYPE_STRUCT, decl->span);
            probe->struct_name = decl->name;
            freya_checker_validate_type(&checker, probe, 0, "a type alias");
        }
    }
    freya_name_index_free(&seen);
    freya_name_index_init(&seen, program->constants.count);
    for (i = 0; i < program->constants.count; i++) {
        FreyaConstDecl *decl =
            (FreyaConstDecl *)freya_vec_get(&program->constants, i);
        FreyaType *actual;
        diags->current_file = decl->file;
        checker.type_params = NULL;
        checker.extra_type_params = NULL;
        {
            size_t dups = seen_record(&seen, decl->name);
            while (dups > 0) {
                dups--;
                freya_checker_diag(&checker, decl->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                     "constant '%s' is already declared", decl->name);
            }
        }
        if (freya_checker_find_function(&checker, decl->name) != NULL ||
            freya_checker_is_builtin_name(decl->name)) {
            freya_checker_diag(&checker, decl->span, FREYA_DIAG_NAME_DUPLICATE,
                 "constant '%s' collides with a function or builtin",
                 decl->name);
        }
        if (decl->type == NULL) {
            freya_checker_symbols_truncate(&checker, 0);
            checker.scope_depth = 0;
            checker.lambdas.count = 0;
            actual = freya_checker_check_expr(&checker, decl->value,
                                              NULL);
            decl->type = actual;
            if (decl->annotation_missing) {
                char what[192];
                char prefix[224];
                snprintf(what, sizeof what, "constant '%s'",
                         decl->name);
                snprintf(prefix, sizeof prefix, "const %s",
                         decl->name);
                freya_checker_diag_missing_annotation(
                    &checker, decl->name_span, what, actual, prefix,
                    " = value");
            }
        }
        freya_checker_validate_type(&checker, decl->type, 0, "a constant");
        if (!freya_kind_is_numeric(decl->type->kind) &&
            decl->type->kind != FREYA_TYPE_BOOL &&
            decl->type->kind != FREYA_TYPE_CHAR &&
            decl->type->kind != FREYA_TYPE_STRING) {
            freya_checker_diag(&checker, decl->span, FREYA_DIAG_TYPE_MISMATCH,
                 "constants must have a numeric, bool, char, or "
                 "string type");
        }
        if (!((decl->value->kind == FREYA_EXPR_INT ||
               decl->value->kind == FREYA_EXPR_FLOAT ||
               decl->value->kind == FREYA_EXPR_BOOL ||
               decl->value->kind == FREYA_EXPR_STRING) ||
              (decl->value->kind == FREYA_EXPR_UNARY &&
               decl->value->op == FREYA_OP_NEG &&
               (decl->value->left->kind == FREYA_EXPR_INT ||
                decl->value->left->kind == FREYA_EXPR_FLOAT)))) {
            freya_checker_diag(&checker, decl->value->span,
                FREYA_DIAG_TYPE_MISMATCH,
                 "constant value must be a literal");
        }
        if (!decl->annotation_missing) {
            freya_checker_symbols_truncate(&checker, 0);
            checker.scope_depth = 0;
            checker.lambdas.count = 0;
            actual = freya_checker_check_expr(&checker, decl->value, decl->type);
            freya_checker_expect_type(&checker, decl->value->span, decl->type,
                                      actual, "constant type mismatch");
        }
    }

    freya_name_index_free(&seen);
    freya_name_index_init(&seen, program->traits.count);
    for (i = 0; i < program->traits.count; i++) {
        FreyaTraitDecl *decl =
            (FreyaTraitDecl *)freya_vec_get(&program->traits, i);
        FreyaVec *context;
        diags->current_file = decl->file;
        context = freya_checker_trait_context(&checker, decl);
        checker.type_params = context;
        checker.extra_type_params = NULL;
        freya_checker_validate_type_params(&checker, &decl->type_params, decl->name);
        freya_checker_validate_bounds(&checker, &decl->type_params);
        if (!decl->is_builtin) {
            freya_checker_validate_supertraits(&checker, decl);
        }
        if (!decl->is_builtin) {
            size_t dups = seen_record(&seen, decl->name);
            while (dups > 0) {
                dups--;
                freya_checker_diag(&checker, decl->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                     "trait '%s' is already declared", decl->name);
            }
            if (decl->name != NULL &&
                (freya_checker_is_builtin_trait_name(decl->name) ||
                 strcmp(decl->name, "Option") == 0 ||
                 strcmp(decl->name, "Map") == 0 ||
                 strcmp(decl->name, "Set") == 0 ||
                 strcmp(decl->name, "Result") == 0 ||
                 strcmp(decl->name, "Pair") == 0 ||
             strcmp(decl->name, "JsonValue") == 0 ||
             strcmp(decl->name, "Function") == 0 ||
                 strcmp(decl->name, "Some") == 0 ||
                 strcmp(decl->name, "None") == 0 ||
                 strcmp(decl->name, "Ok") == 0 ||
                 strcmp(decl->name, "Err") == 0 ||
                 freya_checker_find_struct(&checker, decl->name) != NULL ||
                 freya_checker_find_enum(&checker, decl->name) != NULL ||
                 freya_checker_find_function(&checker, decl->name) !=
                     NULL)) {
                freya_checker_diag(&checker, decl->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                     "trait name '%s' collides with a builtin trait or "
                     "a declared type or function",
                     decl->name);
            }
        }
        FreyaNameIndex method_seen;
        int method_index = decl->methods.count > SEEN_INDEX_THRESHOLD;
        if (method_index) {
            freya_name_index_init(&method_seen, decl->methods.count);
        }
        for (j = 0; j < decl->methods.count; j++) {
            FreyaFunction *method =
                (FreyaFunction *)freya_vec_get(&decl->methods, j);
            size_t k;
            diags->current_file = method->file;
            checker.type_params = context;
            checker.extra_type_params = NULL;
            if (method->type_params.count > 0) {
                freya_checker_diag(&checker, method->span,
                    FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                     "trait method '%s' must not declare its own type "
                     "parameters",
                     method->name);
            }
            {
                size_t dups = member_duplicates(
                    &method_seen, method_index, &decl->methods, j,
                    method->name);
                while (dups > 0) {
                    dups--;
                    freya_checker_diag(&checker, method->span,
                        FREYA_DIAG_NAME_DUPLICATE,
                         "method '%s' is declared twice in trait '%s'",
                         method->name, decl->name);
                }
            }
            freya_checker_validate_type(&checker, method->return_type, 1,
                                        "a return type");
            if (method->params.count == 0) {
                freya_checker_diag(&checker, method->span,
                    FREYA_DIAG_TYPE_MISMATCH,
                     "trait method '%s' must take self as its first "
                     "parameter",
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
                       the placeholder keeps impl signature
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
                                     "%s%s",
                                     param->is_mutable
                                         ? "mutable var "
                                         : "",
                                     param->name);
                            freya_checker_diag_missing_annotation(
                                &checker, param->span, what, NULL,
                                prefix, "");
                        } else {
                            freya_checker_diag_ex(
                                &checker, param->span,
                                FREYA_DIAG_TYPE_MISSING_ANNOTATION,
                                "missing type annotation",
                                "annotate it, as in 'name: int'",
                                "cannot infer the type of "
                                "parameter '%s'; annotate it, as "
                                "in '%s: int'",
                                param->name, param->name);
                        }
                    }
                    param->type = freya_checker_make_type(
                        &checker, FREYA_TYPE_INT, param->span);
                }
                freya_checker_validate_type(&checker, param->type, 0,
                                            "a parameter");
                if (param->default_value != NULL || param->is_variadic) {
                    freya_checker_diag(&checker, param->span,
                        FREYA_DIAG_TYPE_INVALID,
                         "trait method parameter '%s' cannot have a "
                         "default value or be variadic",
                         param->name);
                }
                if (k == 0 &&
                    (strcmp(param->name, "self") != 0 ||
                     param->type->kind != FREYA_TYPE_PARAM ||
                     param->type->struct_name == NULL ||
                     strcmp(param->type->struct_name, "Self") != 0)) {
                    freya_checker_diag(&checker, param->span,
                        FREYA_DIAG_TYPE_MISMATCH,
                         "the first parameter of trait method '%s' "
                         "must be self: Self (or mutable var self: Self)",
                         method->name);
                }
            }
        }
        if (method_index) {
            freya_name_index_free(&method_seen);
        }
    }

    freya_name_index_free(&seen);
    freya_name_index_init(&seen, program->impls.count);
    FreyaNameIndex inherent_seen;
    freya_name_index_init(&inherent_seen, 64);
    const char **receiver_names = (const char **)freya_arena_alloc(
        arena, sizeof(const char *) *
                   (program->impls.count == 0 ? 1
                                              : program->impls.count));
    for (i = 0; i < program->impls.count; i++) {
        const FreyaImplDecl *impl =
            (const FreyaImplDecl *)freya_vec_get(&program->impls, i);
        char mangled[512];
        freya_type_mangled_name(impl->receiver, mangled,
                                sizeof mangled);
        receiver_names[i] = freya_arena_strdup(arena, mangled);
    }
    for (i = 0; i < program->impls.count; i++) {
        FreyaImplDecl *impl =
            (FreyaImplDecl *)freya_vec_get(&program->impls, i);
        const FreyaTraitDecl *trait = NULL;
        diags->current_file = impl->file;
        checker.type_params = &impl->type_params;
        checker.extra_type_params = NULL;
        freya_checker_validate_type_params(&checker, &impl->type_params, "impl");
        freya_checker_validate_bounds(&checker, &impl->type_params);
        freya_checker_validate_type(&checker, impl->receiver, 0,
                                    "an impl receiver");
        if (impl->receiver->kind != FREYA_TYPE_STRUCT &&
            impl->receiver->kind != FREYA_TYPE_ENUM &&
            impl->receiver->kind != FREYA_TYPE_ERROR) {
            freya_checker_diag(&checker, impl->span, FREYA_DIAG_TYPE_MISMATCH,
                 "impl receiver must be a struct or enum type");
        }
        if (impl->type_params.count > 0 &&
            (impl->receiver->kind == FREYA_TYPE_STRUCT ||
             impl->receiver->kind == FREYA_TYPE_ENUM)) {
            size_t k;
            int in_order =
                impl->receiver->type_args.count ==
                impl->type_params.count;
            for (k = 0; in_order && k < impl->type_params.count; k++) {
                const FreyaTypeParam *param =
                    (const FreyaTypeParam *)freya_vec_get(
                        &impl->type_params, k);
                const FreyaType *arg = *(FreyaType *const *)freya_vec_get(
                    &impl->receiver->type_args, k);
                if (arg->kind != FREYA_TYPE_PARAM ||
                    arg->struct_name == NULL ||
                    strcmp(arg->struct_name, param->name) != 0) {
                    in_order = 0;
                }
            }
            if (!in_order) {
                freya_checker_diag(&checker, impl->span,
                    FREYA_DIAG_TYPE_INVALID,
                     "generic impl receiver must apply the impl type "
                     "parameters in order, as in impl<T> Box<T>: or "
                     "impl<T> Show for Box<T>:");
            }
        }
        if (impl->trait_name != NULL) {
            size_t k;
            if (impl->trait_module_alias != NULL) {
                freya_checker_diag(&checker, impl->span,
                    FREYA_DIAG_MODULE_NOT_FOUND,
                     "unknown module '%s'", impl->trait_module_alias);
            }
            trait = freya_checker_find_trait(&checker, impl->trait_name);
            if (strcmp(impl->trait_name, "Hash") == 0) {
                freya_checker_diag(
                    &checker, impl->span, FREYA_DIAG_TYPE_BOUND,
                    "Hash is a builtin marker bound and cannot be "
                    "implemented; hashable types are fixed");
            }
            if (strcmp(impl->trait_name, "Function") == 0) {
                freya_checker_diag(
                    &checker, impl->span,
                    FREYA_DIAG_PARSE_INVALID_DECLARATION,
                    "'Function' is reserved for the function type "
                    "Function(A) -> B and cannot name a trait");
            } else if (trait == NULL) {
                freya_checker_diag(&checker, impl->span,
                    FREYA_DIAG_NAME_UNKNOWN_TYPE,
                     "unknown trait '%s' in impl", impl->trait_name);
            } else {
                if (impl->trait_args.count !=
                    trait->type_params.count) {
                    freya_checker_diag(&checker, impl->span,
                        FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                         "trait '%s' requires %zu type argument(s) in "
                         "an impl, found %zu",
                         trait->name, trait->type_params.count,
                         impl->trait_args.count);
                }
                for (k = 0; k < impl->trait_args.count; k++) {
                    freya_checker_validate_type(
                        &checker,
                        *(FreyaType **)freya_vec_get(&impl->trait_args,
                                                     k),
                        0, "a trait type argument");
                }
                freya_checker_check_bounds(&checker,
                                           &trait->type_params,
                                           &impl->trait_args, impl->span,
                                           trait->name);
                freya_checker_check_impl_supertraits(&checker, impl,
                                                     trait);
            }
            if (impl->receiver->struct_name != NULL) {
                char kind_text[16];
                size_t dups;
                snprintf(kind_text, sizeof kind_text, "%d",
                         (int)impl->receiver->kind);
                dups = seen_record(
                    &seen,
                    seen_key(arena, impl->trait_name, kind_text,
                             impl->receiver->struct_name));
                while (dups > 0) {
                    char name_buffer[160];
                    dups--;
                    freya_checker_diag(&checker, impl->span,
                        FREYA_DIAG_NAME_DUPLICATE,
                         "duplicate impl of trait '%s' for type %s; a "
                         "type implements a trait at most once",
                         impl->trait_name,
                         freya_type_name(impl->receiver, name_buffer,
                                         sizeof name_buffer));
                }
            }
        } else if (impl->methods.count == 0) {
            freya_checker_diag(&checker, impl->span, FREYA_DIAG_TYPE_INVALID,
                 "impl block must declare at least one method");
        }
        FreyaNameIndex impl_method_seen;
        FreyaNameIndex trait_method_index;
        if (impl->trait_name != NULL) {
            freya_name_index_init(&impl_method_seen,
                                  impl->methods.count);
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
        for (j = 0; j < impl->methods.count; j++) {
            FreyaFunction *method =
                (FreyaFunction *)freya_vec_get(&impl->methods, j);
            checker.type_params = &method->type_params;
            checker.extra_type_params = &impl->type_params;
            diags->current_file = method->file;
            freya_checker_validate_function_signature(&checker, method);
            if (method->is_static) {
                size_t k;
                if (method->type_params.count > 0) {
                    freya_checker_diag(
                        &checker, method->span, FREYA_DIAG_TYPE_MISMATCH,
                        "static method '%s' must not declare its own "
                        "type parameters; the class type parameters "
                        "are supplied as in new Point<int>(...)",
                        method->name, method->name);
                }
                for (k = 0; k < method->params.count; k++) {
                    FreyaParam *param = (FreyaParam *)freya_vec_get(
                        &method->params, k);
                    if (strcmp(param->name, "self") == 0) {
                        freya_checker_diag(
                            &checker, param->span,
                                FREYA_DIAG_CONSTRUCTOR_INVALID,
                            method->is_constructor
                                ? "a constructor must not declare a "
                                  "self parameter; self is the value "
                                  "being initialized"
                                : "static method '%s' must not declare "
                                  "a self parameter",
                            method->name);
                    }
                    if (method->is_constructor && param->is_variadic) {
                        const FreyaStructDecl *decl =
                            freya_checker_find_struct(
                                &checker, impl->receiver->struct_name);
                        size_t f;
                        if (decl != NULL) {
                            for (f = 0; f < decl->fields.count; f++) {
                                const FreyaStructField *field =
                                    (const FreyaStructField *)
                                        freya_vec_get(&decl->fields, f);
                                if (strcmp(field->name, param->name) ==
                                    0) {
                                    freya_checker_diag(
                                        &checker, param->span,
                                            FREYA_DIAG_CONSTRUCTOR_INVALID,
                                        "constructor parameter '%s' "
                                        "matches a field and cannot "
                                        "be variadic",
                                        param->name);
                                }
                            }
                        }
                    }
                }
            } else if (method->params.count == 0) {
                freya_checker_diag(&checker, method->span,
                    FREYA_DIAG_TYPE_MISMATCH,
                     "method '%s' must take self as its first "
                     "parameter",
                     method->name);
            } else {
                FreyaParam *self_param =
                    (FreyaParam *)freya_vec_get(&method->params, 0);
                if (self_param->default_value != NULL ||
                    self_param->is_variadic) {
                    freya_checker_diag(
                        &checker, self_param->span, FREYA_DIAG_TYPE_INVALID,
                        "self cannot have a default value or be "
                        "variadic");
                }
                if (strcmp(self_param->name, "self") != 0) {
                    freya_checker_diag(&checker, self_param->span,
                        FREYA_DIAG_TYPE_MISMATCH,
                         "the first parameter of method '%s' must be "
                         "named self",
                         method->name);
                }
                if (!freya_type_equal(self_param->type, impl->receiver)) {
                    char expected[160];
                    char actual[160];
                    freya_checker_diag(&checker, self_param->span,
                        FREYA_DIAG_TYPE_MISMATCH,
                         "self type of method '%s' must be %s, found %s",
                         method->name,
                         freya_type_name(impl->receiver, expected,
                                         sizeof expected),
                         freya_type_name(self_param->type, actual,
                                         sizeof actual));
                }
            }
            if (method->is_property && !method->is_property_setter &&
                method->params.count != 1) {
                freya_checker_diag(
                    &checker, method->span, FREYA_DIAG_CONSTRUCTOR_FIELDS,
                    "property '%s' getter takes only self",
                    method->name);
            }
            if (method->is_property_setter) {
                const char *prop = method->name + 5; /* $set$ */
                if (method->params.count != 2) {
                    freya_checker_diag(
                        &checker, method->span, FREYA_DIAG_CONSTRUCTOR_FIELDS,
                        "property '%s' setter takes exactly one "
                        "value parameter",
                        prop);
                } else {
                    FreyaParam *value = (FreyaParam *)freya_vec_get(
                        &method->params, 1);
                    if (value->default_value != NULL ||
                        value->is_variadic || value->is_mutable) {
                        freya_checker_diag(
                            &checker, value->span, FREYA_DIAG_TYPE_MISMATCH,
                            "property '%s' setter value cannot be "
                            "mutable var, variadic, or have a default",
                            prop);
                    }
                }
            }
            if (trait != NULL) {
                const FreyaFunction *trait_method = NULL;
                size_t k;
                if (method->type_params.count > 0) {
                    freya_checker_diag(&checker, method->span,
                        FREYA_DIAG_TYPE_MISMATCH,
                         "trait impl method '%s' must not declare its "
                         "own type parameters",
                         method->name);
                }
                for (k = 0; k < method->params.count; k++) {
                    FreyaParam *param = (FreyaParam *)freya_vec_get(
                        &method->params, k);
                    if (param->default_value != NULL ||
                        param->is_variadic) {
                        freya_checker_diag(&checker, param->span,
                            FREYA_DIAG_TYPE_INVALID,
                             "trait impl method parameter '%s' cannot "
                             "have a default value or be variadic",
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
                    freya_checker_diag(&checker, method->span,
                        FREYA_DIAG_NAME_UNKNOWN_MEMBER,
                         "method '%s' is not declared in trait '%s'",
                         method->name, trait->name);
                } else {
                    FreyaTraitMethodMatch match;
                    FreyaVec expected_params;
                    FreyaType *expected_return;
                    int matches = 1;
                    memset(&match, 0, sizeof match);
                    match.trait = trait;
                    match.impl = impl;
                    match.method = trait_method;
                    match.impl_method = method;
                    match.trait_args = impl->trait_args;
                    expected_params =
                        freya_checker_trait_signature_params(
                            &checker, &match, impl->receiver);
                    expected_return =
                        freya_checker_substitute_trait_type(
                            &checker, &match, impl->receiver,
                            trait_method->return_type);
                    if (expected_params.count != method->params.count ||
                        !freya_type_equal(expected_return,
                                          method->return_type)) {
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
                            !freya_type_equal(expected->type,
                                              actual->type)) {
                            matches = 0;
                        }
                    }
                    if (!matches) {
                        freya_checker_diag(&checker, method->span,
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
                   collide across every inherent impl of the
                   receiver, trait methods only within their
                   own impl. Counting previous declarations in
                   declaration order emits the same diagnostics
                   as the pairwise scan over all impls. */
                size_t dups =
                    impl->trait_name == NULL
                        ? seen_record(
                              &inherent_seen,
                              seen_key(arena, receiver_names[i],
                                       method->name, NULL))
                        : seen_record(&impl_method_seen,
                                      method->name);
                while (dups > 0) {
                    dups--;
                    freya_checker_diag(&checker, method->span,
                        FREYA_DIAG_NAME_DUPLICATE,
                         "method '%s' is already declared for "
                         "type %s",
                         method->name, receiver_names[i]);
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
                    &impl_method_seen, trait_method->name,
                    &provided_count);
                (void)provided_count;
                if (!provided) {
                    char name_buffer[160];
                    freya_checker_diag(&checker, impl->span,
                        FREYA_DIAG_TYPE_BOUND,
                         "impl of trait '%s' for type %s is missing "
                         "method '%s'",
                         trait->name,
                         freya_type_name(impl->receiver, name_buffer,
                                         sizeof name_buffer),
                         trait_method->name);
                }
            }
        }
        if (impl->trait_name != NULL) {
            freya_name_index_free(&impl_method_seen);
        }
    }
    freya_name_index_free(&inherent_seen);
    freya_name_index_free(&seen);

    checker.extra_type_params = NULL;

    DupChain test_chain;
    DupChain setup_chain;
    DupChain teardown_chain;
    DupChain name_chain;
    DupChain host_chain;
    dup_chain_init(&test_chain, arena, program->functions.count);
    dup_chain_init(&setup_chain, arena, program->functions.count);
    dup_chain_init(&teardown_chain, arena,
                   program->functions.count);
    dup_chain_init(&name_chain, arena, program->functions.count);
    dup_chain_init(&host_chain, arena, program->functions.count);
    for (i = 0; i < program->functions.count; i++) {
        FreyaFunction *function =
            (FreyaFunction *)freya_vec_get(&program->functions, i);
        const char *test_key = NULL;
        const char *setup_key = NULL;
        const char *teardown_key = NULL;
        FreyaVec events;
        size_t e;
        diags->current_file = function->file;
        checker.type_params = &function->type_params;
        checker.extra_type_params = NULL;
        if (!test_block_included(&checker, function)) {
            continue;
        }
        freya_checker_validate_function_signature(&checker, function);
        if (function->is_test &&
            (function->test_name == NULL ||
             function->test_name[0] == '\0' ||
             strchr(function->test_name, '\n') != NULL ||
             strchr(function->test_name, '\r') != NULL)) {
            freya_checker_diag(&checker, function->span,
                FREYA_DIAG_TYPE_MISMATCH,
                 "test name must be non-empty and contain no newline");
        }
        if (function->is_test && function->test_name != NULL) {
            test_key = seen_key(arena, function->file,
                                function->test_name, NULL);
        }
        if (function->is_setup) {
            setup_key = seen_key(arena, function->file, "setup",
                                 NULL);
        }
        if (function->is_teardown) {
            teardown_key = seen_key(arena, function->file,
                                    "teardown", NULL);
        }
        /* Duplicate diagnostics against previous included
           declarations, collected per category chain and
           emitted in previous-declaration order, exactly as
           the pairwise scan emitted them. */
        freya_vec_init(&events, sizeof(DupEvent));
        dup_collect(arena, &events, &test_chain, test_key,
                    DUP_TEST, program, function);
        dup_collect(arena, &events, &setup_chain, setup_key,
                    DUP_SETUP_TEARDOWN, program, function);
        dup_collect(arena, &events, &teardown_chain, teardown_key,
                    DUP_TEARDOWN_WALK, program, function);
        dup_collect(arena, &events, &name_chain, function->name,
                    DUP_NAME, program, function);
        if (function->is_host) {
            dup_collect(arena, &events, &host_chain,
                        function->host_name, DUP_HOST, program,
                        function);
        }
        if (events.count > 1) {
            qsort(events.items, events.count, sizeof(DupEvent),
                  dup_event_order);
        }
        for (e = 0; e < events.count; e++) {
            const DupEvent *event =
                (const DupEvent *)freya_vec_get(&events, e);
            if (event->category == DUP_TEST) {
                freya_checker_diag(&checker, function->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                     "test '%s' is already declared in this file",
                     function->test_name);
            } else if (event->category == DUP_SETUP_TEARDOWN) {
                freya_checker_diag(&checker, function->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                     "only one %s block is allowed per file",
                     function->is_setup ? "setup" : "teardown");
            } else if (event->category == DUP_NAME) {
                freya_checker_diag(&checker, function->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                     "function '%s' is already declared",
                     function->name);
            } else {
                /* Registration is by declared name, in every
                   backend, so the name is global across modules:
                   two declarations would compete for one host
                   callback. Declare it once and import it. */
                freya_checker_diag(
                    &checker, function->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                    "host function '%s' is already declared; "
                    "host registration names are global, so "
                    "declare it in one module and import it",
                    function->host_name);
            }
        }
        dup_chain_record(&test_chain, test_key, i);
        dup_chain_record(&setup_chain, setup_key, i);
        dup_chain_record(&teardown_chain, teardown_key, i);
        dup_chain_record(&name_chain, function->name, i);
        if (function->is_host) {
            dup_chain_record(&host_chain, function->host_name, i);
        }
    }
    dup_chain_free(&test_chain);
    dup_chain_free(&setup_chain);
    dup_chain_free(&teardown_chain);
    dup_chain_free(&name_chain);
    dup_chain_free(&host_chain);

    checker.type_params = NULL;
    main_function = freya_checker_find_function(&checker, "main");
    if (main_function == NULL && !options.require_main) {
        /* freya test: no main required, and none is run. */
    } else if (main_function == NULL) {
        freya_checker_diag(&checker, freya_span_make(0, 0, 1, 1),
            FREYA_DIAG_NAME_UNKNOWN_FUNCTION,
             "program has no main function; declare "
             "private function main() -> void: or private function main() -> int:");
    } else {
        diags->current_file = main_function->file;
        if (main_function->type_params.count != 0) {
            freya_checker_diag(&checker, main_function->span,
                FREYA_DIAG_TYPE_MISMATCH,
                 "main must not be generic");
        }
        if (main_function->params.count != 0) {
            freya_checker_diag(&checker, main_function->span,
                FREYA_DIAG_TYPE_MISMATCH,
                 "main must take no parameters");
        }
        if (main_function->is_generator) {
            freya_checker_diag(&checker, main_function->span,
                FREYA_DIAG_TYPE_MISMATCH,
                 "main cannot be a generator function");
        }
        if (main_function->is_async) {
            freya_checker_diag(&checker, main_function->span,
                FREYA_DIAG_CONCURRENCY_ASYNC,
                 "main cannot be an async function; run the future "
                 "explicitly with block_on");
        }
        if (main_function->is_extern || main_function->is_host) {
            freya_checker_diag(&checker, main_function->span,
                FREYA_DIAG_FFI_HOST_DECLARATION,
                 "main cannot be an extern or host function");
        }
        if (main_function->return_type->kind != FREYA_TYPE_VOID &&
            main_function->return_type->kind != FREYA_TYPE_INT) {
            freya_checker_diag(&checker, main_function->span,
                FREYA_DIAG_TYPE_MISMATCH,
                 "main must return void or int");
        }
    }

    /* Concise inferred-return bodies check first, so every
       call site sees the concrete return type. */
    {
        int pass;
        for (pass = 0; pass < 2; pass++) {
            for (i = 0; i < program->functions.count; i++) {
                FreyaFunction *function =
                    (FreyaFunction *)freya_vec_get(
                        &program->functions, i);
                if (!test_block_included(&checker, function)) {
                    continue;
                }
                if (function->body_checked ||
                    (pass == 0) != (function->return_inferred != 0)) {
                    continue;
                }
                function->body_checked = 1;
                checker.extra_type_params = NULL;
                checker.current_class_name = NULL;
                if (!function->is_extern && !function->is_host) {
                    freya_checker_check_function_body(&checker, function);
                }
            }
            for (i = 0; i < program->impls.count; i++) {
                FreyaImplDecl *impl =
                    (FreyaImplDecl *)freya_vec_get(&program->impls, i);
                for (j = 0; j < impl->methods.count; j++) {
                    FreyaFunction *method =
                        (FreyaFunction *)freya_vec_get(
                            &impl->methods, j);
                    if (method->body_checked ||
                        (pass == 0) !=
                            (method->return_inferred != 0)) {
                        continue;
                    }
                    method->body_checked = 1;
                    checker.extra_type_params = &impl->type_params;
                    checker.current_class_name =
                        impl->is_class_body
                            ? impl->receiver->struct_name
                            : NULL;
                    freya_checker_check_function_body(&checker, method);
                }
            }
        }
    }
    checker.current_class_name = NULL;
    checker.extra_type_params = NULL;
    for (i = 0; i < program->traits.count; i++) {
        FreyaTraitDecl *decl =
            (FreyaTraitDecl *)freya_vec_get(&program->traits, i);
        if (decl->is_builtin) {
            continue;
        }
        for (j = 0; j < decl->methods.count; j++) {
            FreyaFunction *method =
                (FreyaFunction *)freya_vec_get(&decl->methods, j);
            FreyaVec saved_params;
            if (!method->has_body) {
                continue;
            }
            /* Default bodies are checked once, abstractly, with
               Self bounded by the trait itself. */
            saved_params = method->type_params;
            method->type_params =
                *freya_checker_trait_context(&checker, decl);
            checker.extra_type_params = NULL;
            freya_checker_check_function_body(&checker, method);
            method->type_params = saved_params;
        }
    }
    checker.extra_type_params = NULL;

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
