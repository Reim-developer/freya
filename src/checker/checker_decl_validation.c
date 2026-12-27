/* Declaration validation helpers split from
   checker_program.c: by-value struct containment cycles,
   duplicate declaration detection, and type parameter
   validation. The whole-program phase order and diagnostic
   emission stay in checker_program.c. */

#include "checker/internal.h"

#include <stdlib.h>
#include <string.h>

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
int freya_checker_struct_cycle(FreyaCheckerStructCycle *cycle,
                        const FreyaStructDecl *decl);

static int type_contains_struct(FreyaCheckerStructCycle *cycle,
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
        return inner != NULL && freya_checker_struct_cycle(cycle, inner);
    }
    return 0;
}

/* Detects struct types that contain themselves by value.
   Declarations come from the program struct list (the loop
   below or find_struct), so the position in that list is
   the memo key. */
int freya_checker_struct_cycle(FreyaCheckerStructCycle *cycle,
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
        /* A reference field stores a heap cell, so it breaks
           a by-value cycle. */
        if (!field->is_reference &&
            type_contains_struct(cycle, field->type)) {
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
size_t freya_checker_seen_record(FreyaNameIndex *seen, const char *name) {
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
const char *freya_checker_seen_key(FreyaArena *arena, const char *a,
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

size_t freya_checker_member_duplicates(FreyaNameIndex *seen, int use_index,
                                const FreyaVec *members, size_t at,
                                const char *name) {
    size_t dups = 0;
    size_t k;
    if (use_index) {
        return freya_checker_seen_record(seen, name);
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
void freya_checker_dup_chain_init(FreyaCheckerDupChain *chain, FreyaArena *arena,
                           size_t count) {
    freya_name_index_init(&chain->index, count);
    chain->previous = (size_t *)freya_arena_alloc(
        arena, sizeof(size_t) * (count == 0 ? 1 : count));
    memset(chain->previous, 0,
           sizeof(size_t) * (count == 0 ? 1 : count));
}

void freya_checker_dup_chain_free(FreyaCheckerDupChain *chain) {
    freya_name_index_free(&chain->index);
}

void freya_checker_dup_chain_record(FreyaCheckerDupChain *chain, const char *key,
                             size_t at) {
    size_t head = 0;
    if (key == NULL) {
        return;
    }
    (void)freya_name_index_get(&chain->index, key, &head);
    chain->previous[at] = head;
    freya_name_index_put(&chain->index, key, at + 1, NULL, NULL);
}

int freya_checker_dup_event_order(const void *left, const void *right) {
    const FreyaCheckerDupEvent *a = (const FreyaCheckerDupEvent *)left;
    const FreyaCheckerDupEvent *b = (const FreyaCheckerDupEvent *)right;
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
void freya_checker_dup_collect(FreyaArena *arena, FreyaVec *events,
                        FreyaCheckerDupChain *chain, const char *key,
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
        if (category == FREYA_CHECKER_DUP_NAME &&
            (function->is_overload || other->is_overload)) {
            /* Overload set members share the name by design;
               set validation reports a mixed or duplicate
               set. */
            keep = 0;
        }
        if (category == FREYA_CHECKER_DUP_HOST && function->name != NULL &&
            other->name != NULL &&
            strcmp(function->name, other->name) == 0) {
            keep = 0;
        }
        if (category == FREYA_CHECKER_DUP_TEARDOWN_WALK && function->is_setup &&
            other->is_setup) {
            /* Both blocks are setup and teardown: the setup
               chain already produced this pair's one event. */
            keep = 0;
        }
        if (keep) {
            FreyaCheckerDupEvent event;
            event.at = at - 1;
            event.category = category == FREYA_CHECKER_DUP_TEARDOWN_WALK
                                 ? FREYA_CHECKER_DUP_SETUP_TEARDOWN
                                 : category;
            FREYA_VEC_PUSH(arena, events, FreyaCheckerDupEvent, event);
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
            strcmp(param->name, "boolean") == 0 ||
            strcmp(param->name, "string") == 0 ||
            strcmp(param->name, "character") == 0) {
            freya_checker_diag(checker, param->span, FREYA_DIAG_NAME_DUPLICATE,
                 "type parameter '%s' in %s shadows a builtin type",
                 param->name, owner);
        }
        if (freya_checker_find_struct(checker, param->name) != NULL) {
            freya_checker_diag(checker, param->span, FREYA_DIAG_NAME_DUPLICATE,
                 "type parameter '%s' in %s shadows a structure type",
                 param->name, owner);
        }
        if (freya_checker_find_enum(checker, param->name) != NULL) {
            freya_checker_diag(checker, param->span, FREYA_DIAG_NAME_DUPLICATE,
                 "type parameter '%s' in %s shadows an enumeration type",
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

/* Whether a type mentions the named type parameter. */
static int type_uses_param(const FreyaType *type, const char *name) {
    size_t i;
    if (type == NULL || name == NULL) {
        return 0;
    }
    if (type->struct_name != NULL &&
        strcmp(type->struct_name, name) == 0 &&
        type->module_alias == NULL) {
        return 1;
    }
    if (type_uses_param(type->elem, name) ||
        type_uses_param(type->return_type, name)) {
        return 1;
    }
    for (i = 0; i < type->type_args.count; i++) {
        if (type_uses_param(
                *(FreyaType *const *)freya_vec_get(&type->type_args, i),
                name)) {
            return 1;
        }
    }
    for (i = 0; i < type->params.count; i++) {
        if (type_uses_param(
                *(FreyaType *const *)freya_vec_get(&type->params, i),
                name)) {
            return 1;
        }
    }
    return 0;
}

static int bound_expr_uses_param(const FreyaBoundExpr *expr,
                                 const char *name) {
    size_t i;
    if (expr == NULL) {
        return 0;
    }
    if (expr->kind == FREYA_BOUND_EXPR_TRAIT) {
        for (i = 0; i < expr->bound.type_args.count; i++) {
            if (type_uses_param(
                    *(FreyaType *const *)freya_vec_get(
                        &expr->bound.type_args, i),
                    name)) {
                return 1;
            }
        }
        return 0;
    }
    if (expr->kind == FREYA_BOUND_EXPR_TYPE) {
        return type_uses_param(expr->type, name);
    }
    return bound_expr_uses_param(expr->left, name) ||
           bound_expr_uses_param(expr->right, name);
}

/* Every declared type parameter must be used: in one of the
   given signature types, or in a bound of the parameter list
   (where T: Iterator OF U, U: typing::AnyType uses U). */
void freya_checker_check_unused_type_params(
    FreyaChecker *checker, const FreyaVec *params, const char *owner,
    const FreyaVec *types) {
    size_t i;
    size_t j;
    if (params == NULL) {
        return;
    }
    for (i = 0; i < params->count; i++) {
        const FreyaTypeParam *param =
            (const FreyaTypeParam *)freya_vec_get(params, i);
        int used = 0;
        if (param->span.length == 0) {
            continue; /* synthetic builtin parameter */
        }
        for (j = 0; types != NULL && j < types->count && !used; j++) {
            used = type_uses_param(
                *(FreyaType *const *)freya_vec_get(types, j),
                param->name);
        }
        for (j = 0; j < params->count && !used; j++) {
            const FreyaTypeParam *other =
                (const FreyaTypeParam *)freya_vec_get(params, j);
            used = bound_expr_uses_param(other->bound_expr,
                                         param->name);
        }
        if (!used) {
            freya_checker_diag_ex(
                checker, param->span, FREYA_DIAG_NAME_DUPLICATE,
                "unused type parameter",
                "use the parameter in the signature, or remove "
                "it from the where clause",
                "type parameter '%s' of '%s' is never used",
                param->name, owner);
        }
    }
}
