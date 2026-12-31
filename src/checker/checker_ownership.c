#include "checker/internal.h"
#include "core/util.h"

#include <stdlib.h>

/* Explicit async task ownership: a Task or TaskGroup is
   consumed exactly once on every path, wherever it is
   stored. This pass runs after a function or lambda body is
   type-checked, over the typed AST: callee_function carries
   parameter modes, so a value argument transfers and a
   reference argument borrows. is_done and cancel borrow;
   AWAIT, detach_task, detach_group, and group join consume.

   Places: storing a task or group into a local array, map,
   set, tuple, enum payload, or struct field transfers the
   obligation to that place. The root binding carries the
   count of live obligations stored under it, each named
   place (holder.task, tasks AT 0, by_name AT "a") carries
   its own state, and scope exit, overwrite, clear, and
   removal without consuming every stored task are E1604
   naming the place. Reading an element or field into a
   binding, awaiting it, or detaching it transfers the
   obligation out of the place exactly once; transferring
   the whole container or struct (return, value parameter,
   field or element store, binding) transfers every
   obligation under it. A reference alias names the same
   place as its owner: consuming through either name marks
   the place consumed, borrowing through either is fine,
   and spawning into a group after it was joined, detached,
   or transferred is a static error through any name.

   DEFER: a cleanup that awaits, detaches, or joins counts
   as the one consumption, deferred to scope exit. Borrowing
   in the body before exit is fine; a second consumption
   anywhere, and a cleanup capturing an already consumed
   task, are errors. A borrow-only cleanup consumes nothing.

   What cannot be tracked is rejected plainly, never left
   silent: storing into a SHARED container, through a
   reference parameter or capture, into SELF outside a
   constructor, or under a dynamic map key; consuming
   through a reference parameter or capture, a dynamic
   index, a map get, a clone or share, or a reference
   result; and mutating a holder inside DEFER. The
   block_on_task runtime boundary remains the backstop for
   a pending owned task that reaches it any other way. */

enum {
    OWN_TASK = 1,
    OWN_GROUP = 2,
    OWN_HOLDER = 3,
    OWN_ALIAS = 4
};

enum {
    ST_LIVE = 0,
    ST_CONSUMED = 1,
    ST_MAYBE = 2,
    /* Consumed inside a loop body on a path that may exit
       the loop (return or break) before another iteration:
       definite for that exit, indefinite if the iteration
       falls through to a next one. */
    ST_LOOP_CONSUMED = 3,
    /* Consumed by a DEFER cleanup at the exit of the block
       at defer_depth: borrowing before that exit is fine,
       any other consumption is a second consumption. */
    ST_DEFERRED = 4
};

enum {
    CTX_CONSUME = 0,
    CTX_BORROW = 1,
    CTX_DISCARD = 2
};

enum {
    EXIT_FALL = 1,
    EXIT_RETURN = 2,
    EXIT_BREAK = 4,
    EXIT_CONTINUE = 8
};

typedef struct {
    const char *name; /* binding name or place path */
    FreyaSpan span;
    int kind;
    int state;
    int depth;
    int reported;
    int held;         /* live obligations at/under this entry */
    int held_unknown; /* held is a lower bound; more may live */
    int length;       /* container length, -1 when unknown */
    int owner;        /* OWN_ALIAS: entry it names, else -1 */
    int root;         /* root binding entry index */
    int parent;       /* container entry a slot belongs to */
    int borrowed;     /* reference param/capture or SELF in a
                         method: borrow only, never consume
                         or store through it */
    int report_exit;  /* root bindings report at scope exit */
    int is_place;
    int defer_depth;  /* block depth of the DEFER, else -1 */
    int keys_known;   /* map keys are exactly the slot keys */
    const FreyaType *type;
} OwnBinding;

typedef struct {
    FreyaChecker *checker;
    OwnBinding *items;
    size_t count;
    size_t capacity;
    int depth;
    int loop_depth;
    int loop_base_depth;
    int in_defer;
    int is_constructor;
    int transferring; /* whole-holder transfer: keep places */
} Own;

static void own_diag(Own *own, FreyaSpan span, const char *format,
                     ...) {
    char message[384];
    va_list args;
    va_start(args, format);
    vsnprintf(message, sizeof message, format, args);
    va_end(args);
    freya_checker_diag(own->checker, span,
                       FREYA_DIAG_CONCURRENCY_OWNERSHIP, "%s",
                       message);
}

static int own_kind_of(Own *own, const FreyaType *type) {
    if (type == NULL) {
        return 0;
    }
    if (type->kind == FREYA_TYPE_TASK) {
        return OWN_TASK;
    }
    if (freya_checker_type_is_task_group(own->checker, type)) {
        return OWN_GROUP;
    }
    return 0;
}

static const char *own_kind_name(int kind) {
    return kind == OWN_GROUP ? "task group" : "task";
}

/* Whether a type holds a task or group somewhere inside it,
   through containers, tuples, enum payloads, and struct
   fields, with generic arguments substituted. Recursive
   types stop at the repeated declaration. */
static int own_type_contains(Own *own, const FreyaType *type,
                             const FreyaType *subst_decl,
                             const FreyaType *subst_args,
                             const char **seen, size_t seen_count) {
    size_t i;
    if (type == NULL) {
        return 0;
    }
    if (own_kind_of(own, type) != 0) {
        return 1;
    }
    switch (type->kind) {
    case FREYA_TYPE_ARRAY:
    case FREYA_TYPE_ITERATOR:
        return type->kind == FREYA_TYPE_ARRAY &&
               own_type_contains(own, type->elem, subst_decl,
                                 subst_args, seen, seen_count);
    case FREYA_TYPE_MAP:
        return type->type_args.count > 1 &&
               own_type_contains(
                   own,
                   *(FreyaType **)freya_vec_get(&type->type_args, 1),
                   subst_decl, subst_args, seen, seen_count);
    case FREYA_TYPE_SET:
        return type->type_args.count > 0 &&
               own_type_contains(
                   own,
                   *(FreyaType **)freya_vec_get(&type->type_args, 0),
                   subst_decl, subst_args, seen, seen_count);
    case FREYA_TYPE_TUPLE:
        for (i = 0; i < type->params.count; i++) {
            if (own_type_contains(
                    own,
                    *(FreyaType **)freya_vec_get(&type->params, i),
                    subst_decl, subst_args, seen, seen_count)) {
                return 1;
            }
        }
        return 0;
    case FREYA_TYPE_PARAM:
        if (subst_decl != NULL && subst_args != NULL &&
            type->struct_name != NULL) {
            const FreyaStructDecl *decl =
                freya_checker_find_struct(own->checker,
                                          subst_decl->struct_name);
            const FreyaEnumDecl *edecl =
                decl == NULL
                    ? freya_checker_find_enum(
                          own->checker, subst_decl->struct_name)
                    : NULL;
            const FreyaVec *params = decl != NULL
                                         ? &decl->type_params
                                         : edecl != NULL
                                               ? &edecl->type_params
                                               : NULL;
            if (params != NULL) {
                for (i = 0; i < params->count &&
                            i < subst_args->type_args.count;
                     i++) {
                    FreyaTypeParam *param = (FreyaTypeParam *)
                        freya_vec_get(params, i);
                    if (param->name != NULL &&
                        strcmp(param->name, type->struct_name) ==
                            0) {
                        return own_type_contains(
                            own,
                            *(FreyaType **)freya_vec_get(
                                &subst_args->type_args, i),
                            NULL, NULL, seen, seen_count);
                    }
                }
            }
        }
        return 0;
    case FREYA_TYPE_STRUCT: {
        const FreyaStructDecl *decl;
        const char *next_seen[16];
        if (type->struct_name == NULL || seen_count >= 16) {
            return 0;
        }
        for (i = 0; i < seen_count; i++) {
            if (strcmp(seen[i], type->struct_name) == 0) {
                return 0;
            }
        }
        decl = freya_checker_find_struct(own->checker,
                                         type->struct_name);
        if (decl == NULL) {
            return 0;
        }
        for (i = 0; i < seen_count; i++) {
            next_seen[i] = seen[i];
        }
        next_seen[seen_count] = type->struct_name;
        for (i = 0; i < decl->fields.count; i++) {
            FreyaStructField *field = (FreyaStructField *)
                freya_vec_get(&decl->fields, i);
            if (own_type_contains(own, field->type, type, type,
                                  next_seen, seen_count + 1)) {
                return 1;
            }
        }
        return 0;
    }
    case FREYA_TYPE_ENUM: {
        const FreyaEnumDecl *decl;
        const char *next_seen[16];
        if (type->struct_name == NULL || seen_count >= 16) {
            return 0;
        }
        for (i = 0; i < seen_count; i++) {
            if (strcmp(seen[i], type->struct_name) == 0) {
                return 0;
            }
        }
        decl = freya_checker_find_enum(own->checker,
                                       type->struct_name);
        if (decl == NULL) {
            return 0;
        }
        for (i = 0; i < seen_count; i++) {
            next_seen[i] = seen[i];
        }
        next_seen[seen_count] = type->struct_name;
        for (i = 0; i < decl->variants.count; i++) {
            FreyaEnumVariant *variant = (FreyaEnumVariant *)
                freya_vec_get(&decl->variants, i);
            if (own_type_contains(own, variant->payload, type,
                                  type, next_seen,
                                  seen_count + 1)) {
                return 1;
            }
        }
        return 0;
    }
    default:
        return 0;
    }
}

static int own_contains(Own *own, const FreyaType *type) {
    return own_type_contains(own, type, NULL, NULL, NULL, 0);
}

static int own_entry_kind(Own *own, const FreyaType *type) {
    int kind = own_kind_of(own, type);
    if (kind != 0) {
        return kind;
    }
    return own_contains(own, type) ? OWN_HOLDER : 0;
}

/* The obligations a fresh value of this type carries when
   its count is not known from its construction: a direct
   task or group is one, a struct or tuple is the sum of its
   direct fields, anything else is unknown (-1). */
static int own_fresh_held(Own *own, const FreyaType *type) {
    size_t i;
    int total = 0;
    if (type == NULL || !own_contains(own, type)) {
        return 0;
    }
    if (own_kind_of(own, type) != 0) {
        return 1;
    }
    if (type->kind == FREYA_TYPE_TUPLE) {
        for (i = 0; i < type->params.count; i++) {
            int held = own_fresh_held(
                own, *(FreyaType **)freya_vec_get(&type->params, i));
            if (held < 0) {
                return -1;
            }
            total += held;
        }
        return total;
    }
    if (type->kind == FREYA_TYPE_STRUCT) {
        const FreyaStructDecl *decl =
            type->struct_name == NULL
                ? NULL
                : freya_checker_find_struct(own->checker,
                                            type->struct_name);
        if (decl != NULL) {
            for (i = 0; i < decl->fields.count; i++) {
                FreyaStructField *field = (FreyaStructField *)
                    freya_vec_get(&decl->fields, i);
                int held;
                if (!own_type_contains(own, field->type, type,
                                       type, NULL, 0)) {
                    continue;
                }
                if (field->type != NULL &&
                    field->type->kind == FREYA_TYPE_PARAM &&
                    field->type->struct_name != NULL) {
                    size_t p;
                    held = -1;
                    for (p = 0; p < decl->type_params.count &&
                                p < type->type_args.count;
                         p++) {
                        FreyaTypeParam *param =
                            (FreyaTypeParam *)freya_vec_get(
                                &decl->type_params, p);
                        if (param->name != NULL &&
                            strcmp(param->name,
                                   field->type->struct_name) ==
                                0) {
                            held = own_fresh_held(
                                own,
                                *(FreyaType **)freya_vec_get(
                                    &type->type_args, p));
                        }
                    }
                } else {
                    held = own_kind_of(own, field->type) != 0
                               ? 1
                               : own_fresh_held(own, field->type);
                }
                if (held < 0) {
                    return -1;
                }
                total += held;
            }
            return total;
        }
    }
    return -1;
}

static int own_push(Own *own, const char *name, FreyaSpan span,
                    int kind, const FreyaType *type) {
    OwnBinding *entry;
    if (name == NULL || kind == 0) {
        return -1;
    }
    if (own->count == own->capacity) {
        size_t next = own->capacity == 0 ? 16 : own->capacity * 2;
        own->items = (OwnBinding *)freya_xrealloc(
            own->items, next * sizeof(OwnBinding));
        own->capacity = next;
    }
    entry = &own->items[own->count];
    memset(entry, 0, sizeof *entry);
    entry->name = name;
    entry->span = span;
    entry->kind = kind;
    entry->state = ST_LIVE;
    entry->depth = own->depth;
    entry->length = -1;
    entry->owner = -1;
    entry->root = (int)own->count;
    entry->parent = -1;
    entry->report_exit = 1;
    entry->defer_depth = -1;
    entry->type = type;
    if (kind == OWN_TASK || kind == OWN_GROUP) {
        entry->held = 1;
    }
    return (int)own->count++;
}

/* Newest entry with this exact name, alias or not. */
static int own_lookup_raw(Own *own, const char *name) {
    size_t i = own->count;
    if (name == NULL) {
        return -1;
    }
    while (i > 0) {
        i--;
        if (own->items[i].kind != 0 &&
            strcmp(own->items[i].name, name) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static int own_resolve(Own *own, int index) {
    int guard = 0;
    while (index >= 0 && index < (int)own->count &&
           own->items[index].kind == OWN_ALIAS &&
           own->items[index].owner >= 0 && guard++ < 64) {
        index = own->items[index].owner;
    }
    return index;
}

static int own_lookup(Own *own, const char *name) {
    return own_resolve(own, own_lookup_raw(own, name));
}

static char *own_place_key(Own *own, const char *base,
                           const char *suffix) {
    size_t size = strlen(base) + strlen(suffix) + 1;
    char *key = (char *)freya_arena_alloc(own->checker->arena,
                                          size);
    snprintf(key, size, "%s%s", base, suffix);
    return key;
}

/* The place entry for key under root, creating it with the
   given initial held count (-1 for unknown) when absent. */
static int own_place(Own *own, int root, int parent,
                     const char *key, FreyaSpan span,
                     const FreyaType *type, int initial_held) {
    size_t i;
    int index;
    for (i = own->count; i > 0; i--) {
        OwnBinding *entry = &own->items[i - 1];
        if (entry->kind != 0 && entry->is_place &&
            entry->root == root &&
            strcmp(entry->name, key) == 0) {
            return (int)(i - 1);
        }
    }
    index = own_push(own, key, span,
                     own_entry_kind(own, type), type);
    if (index < 0) {
        return -1;
    }
    own->items[index].is_place = 1;
    own->items[index].report_exit = 0;
    own->items[index].root = root;
    own->items[index].parent = parent;
    own->items[index].depth =
        root >= 0 ? own->items[root].depth : own->depth;
    if (initial_held < 0) {
        own->items[index].held = 0;
        own->items[index].held_unknown = 1;
    } else {
        own->items[index].held = initial_held;
        own->items[index].held_unknown = 0;
        if (initial_held == 0) {
            own->items[index].state = ST_CONSUMED;
        }
    }
    return index;
}

static int own_place_existing(Own *own, int root,
                              const char *key) {
    size_t i;
    for (i = own->count; i > 0; i--) {
        OwnBinding *entry = &own->items[i - 1];
        if (entry->kind != 0 && entry->is_place &&
            entry->root == root &&
            strcmp(entry->name, key) == 0) {
            return (int)(i - 1);
        }
    }
    return -1;
}

/* Adjust the live count of an entry and, for a place, of its
   root and parent container. A negative delta on an unknown
   count keeps it unknown: some obligation may remain. */
static void own_adjust_held(Own *own, int index, int delta,
                            int unknown) {
    OwnBinding *entry;
    if (index < 0 || index >= (int)own->count) {
        return;
    }
    entry = &own->items[index];
    if (unknown) {
        entry->held_unknown = 1;
    }
    if (delta > 0) {
        entry->held += delta;
        if (entry->state == ST_CONSUMED) {
            entry->state = ST_LIVE;
        }
    } else if (delta < 0) {
        entry->held += delta;
        if (entry->held < 0) {
            entry->held = 0;
        }
    }
}

static void own_place_delta(Own *own, int index, int delta,
                            int unknown) {
    int root;
    int parent;
    if (index < 0) {
        return;
    }
    root = own->items[index].root;
    parent = own->items[index].parent;
    own_adjust_held(own, index, delta, unknown);
    if (parent >= 0 && parent != index) {
        own_adjust_held(own, parent, delta, unknown);
    }
    if (root >= 0 && root != index && root != parent) {
        own_adjust_held(own, root, delta, unknown);
    }
}

/* When every owned field place of a struct root is known
   empty, the root itself is empty. */
static void own_root_recheck(Own *own, int root) {
    OwnBinding *entry;
    const FreyaStructDecl *decl;
    size_t i;
    if (root < 0 || root >= (int)own->count) {
        return;
    }
    entry = &own->items[root];
    if (entry->kind != OWN_HOLDER || entry->type == NULL ||
        entry->type->kind != FREYA_TYPE_STRUCT ||
        entry->type->struct_name == NULL) {
        return;
    }
    decl = freya_checker_find_struct(own->checker,
                                    entry->type->struct_name);
    if (decl == NULL) {
        return;
    }
    for (i = 0; i < decl->fields.count; i++) {
        FreyaStructField *field =
            (FreyaStructField *)freya_vec_get(&decl->fields, i);
        char suffix[128];
        int place;
        if (!own_type_contains(own, field->type, entry->type,
                               entry->type, NULL, 0)) {
            continue;
        }
        snprintf(suffix, sizeof suffix, ".%s", field->name);
        place = own_place_existing(
            own, root, own_place_key(own, entry->name, suffix));
        if (place < 0 || own->items[place].held > 0 ||
            own->items[place].held_unknown) {
            return;
        }
    }
    entry->held = 0;
    entry->held_unknown = 0;
}

static int own_entry_live(Own *own, int index) {
    OwnBinding *entry = &own->items[index];
    if (entry->kind == OWN_HOLDER) {
        return entry->held > 0 || entry->held_unknown;
    }
    return entry->state == ST_LIVE || entry->state == ST_MAYBE ||
           entry->state == ST_DEFERRED;
}

static void own_report_unconsumed(Own *own, int index,
                                  const char *where) {
    OwnBinding *entry = &own->items[index];
    size_t i;
    if (entry->reported || !entry->report_exit ||
        entry->borrowed) {
        return;
    }
    if (entry->kind == OWN_HOLDER) {
        const char *place = NULL;
        if (entry->held == 0 && !entry->held_unknown) {
            return;
        }
        if (entry->state == ST_DEFERRED) {
            return;
        }
        for (i = 0; i < own->count; i++) {
            OwnBinding *candidate = &own->items[i];
            if (candidate->is_place &&
                candidate->root == index &&
                candidate->kind != 0 &&
                own_entry_live(own, (int)i) &&
                candidate->state != ST_DEFERRED) {
                place = candidate->name;
                break;
            }
        }
        if (place == NULL) {
            int deferred = 0;
            for (i = 0; i < own->count; i++) {
                OwnBinding *candidate = &own->items[i];
                if (candidate->is_place &&
                    candidate->root == index &&
                    candidate->kind != 0 &&
                    candidate->state == ST_DEFERRED) {
                    deferred++;
                }
            }
            if (deferred && !entry->held_unknown &&
                entry->held <= deferred) {
                return;
            }
        }
        entry->reported = 1;
        if (place != NULL) {
            own_diag(own, entry->span,
                     "a task or task group stored in '%s' is "
                     "not consumed %s: await it, detach it, "
                     "transfer it, or join its task group",
                     place, where);
        } else if (entry->held > 1) {
            own_diag(own, entry->span,
                     "%d tasks or task groups stored in '%s' "
                     "are not consumed %s: await, detach, or "
                     "transfer each stored task",
                     entry->held, entry->name, where);
        } else {
            own_diag(own, entry->span,
                     "a task or task group stored in '%s' is "
                     "not consumed %s: await it, detach it, "
                     "transfer it, or join its task group",
                     entry->name, where);
        }
        return;
    }
    if (entry->state == ST_CONSUMED ||
        entry->state == ST_LOOP_CONSUMED ||
        entry->state == ST_DEFERRED) {
        return;
    }
    entry->reported = 1;
    own_diag(own, entry->span,
             "%s '%s' is not consumed %s: await it, detach it, "
             "transfer it, or join its task group",
             own_kind_name(entry->kind), entry->name, where);
}

static void own_consume_entry(Own *own, int index,
                              FreyaSpan span) {
    OwnBinding *entry;
    if (index < 0) {
        return;
    }
    entry = &own->items[index];
    if (entry->borrowed) {
        own_diag(own, span,
                 "%s '%s' is borrowed through a reference and "
                 "cannot be consumed here; the owner still "
                 "consumes it exactly once",
                 entry->kind == OWN_HOLDER ? "a task stored in"
                                           : own_kind_name(
                                                 entry->kind),
                 entry->name);
        return;
    }
    if (entry->kind == OWN_HOLDER) {
        size_t i;
        if (own->in_defer) {
            own_diag(own, span,
                     "a task or task group stored in '%s' "
                     "cannot be transferred inside DEFER; "
                     "await, detach, or join it there",
                     entry->name);
            return;
        }
        if (entry->state == ST_DEFERRED) {
            own_diag(own, span,
                     "a task or task group stored in '%s' is "
                     "already consumed by a DEFER cleanup",
                     entry->name);
            return;
        }
        entry->held = 0;
        entry->held_unknown = 0;
        entry->state = ST_CONSUMED;
        entry->length = -1;
        for (i = 0; i < own->count && !own->transferring; i++) {
            OwnBinding *place = &own->items[i];
            if (place->is_place && place->root == entry->root &&
                place->kind != 0 &&
                (entry->is_place
                     ? strncmp(place->name, entry->name,
                               strlen(entry->name)) == 0
                     : 1)) {
                place->held = 0;
                place->held_unknown = 0;
                place->state = ST_CONSUMED;
            }
        }
        if (entry->is_place) {
            /* The obligations moved out of the root too. */
            int root = entry->root;
            int parent = entry->parent;
            if (parent >= 0 && parent != index) {
                own->items[parent].held = 0;
                own->items[parent].held_unknown = 0;
            }
            if (root >= 0 && root != index && root != parent) {
                own_root_recheck(own, root);
            }
        }
        return;
    }
    if (entry->state == ST_CONSUMED ||
        entry->state == ST_LOOP_CONSUMED) {
        own_diag(own, span,
                 "%s '%s' is already consumed; a task is "
                 "consumed exactly once",
                 own_kind_name(entry->kind), entry->name);
        return;
    }
    if (entry->state == ST_DEFERRED) {
        own_diag(own, span,
                 "%s '%s' is already consumed by a DEFER "
                 "cleanup; a task is consumed exactly once",
                 own_kind_name(entry->kind), entry->name);
        return;
    }
    if (entry->state == ST_MAYBE) {
        own_diag(own, span,
                 "%s '%s' may already be consumed on another "
                 "path; consumption must be definite",
                 own_kind_name(entry->kind), entry->name);
        entry->state = ST_CONSUMED;
        entry->held = 0;
        entry->held_unknown = 0;
        if (entry->is_place || entry->parent >= 0) {
            own_place_delta(own, index, 0, 0);
            if (entry->parent >= 0) {
                own_adjust_held(own, entry->parent, -1, 0);
            }
            if (entry->root >= 0 && entry->root != index &&
                entry->root != entry->parent) {
                own_adjust_held(own, entry->root, -1, 0);
                own_root_recheck(own, entry->root);
            }
        }
        return;
    }
    if (own->in_defer) {
        entry->state = ST_DEFERRED;
        entry->defer_depth = own->depth;
        return;
    }
    if (own->loop_depth > 0 &&
        entry->depth <= own->loop_base_depth &&
        !entry->is_place) {
        /* Legal on a path that leaves the loop before the
           next iteration; own_loop_body and the for case
           diagnose it when an iteration can fall through. */
        entry->state = ST_LOOP_CONSUMED;
        entry->held = 0;
        return;
    }
    entry->state = ST_CONSUMED;
    entry->held = 0;
    entry->held_unknown = 0;
    if (entry->parent >= 0) {
        own_adjust_held(own, entry->parent, -1, 0);
    }
    if (entry->root >= 0 && entry->root != index &&
        entry->root != entry->parent) {
        own_adjust_held(own, entry->root, -1, 0);
        own_root_recheck(own, entry->root);
    }
}

static void own_borrow_check(Own *own, int index, FreyaSpan span) {
    OwnBinding *entry;
    if (index < 0) {
        return;
    }
    entry = &own->items[index];
    if (entry->kind == OWN_HOLDER) {
        return;
    }
    if (entry->state == ST_LIVE || entry->state == ST_DEFERRED) {
        return;
    }
    own_diag(own, span, "%s '%s' is used after it was consumed",
             own_kind_name(entry->kind), entry->name);
}

/* Snapshot of the first count entries. */
typedef struct {
    OwnBinding *entries;
    size_t count;
} OwnSnapshot;

static OwnSnapshot own_snapshot(Own *own) {
    OwnSnapshot snap;
    snap.count = own->count;
    snap.entries = (OwnBinding *)freya_arena_alloc(
        own->checker->arena,
        (snap.count == 0 ? 1 : snap.count) * sizeof(OwnBinding));
    if (snap.count > 0) {
        memcpy(snap.entries, own->items,
               snap.count * sizeof(OwnBinding));
    }
    return snap;
}

static void own_restore(Own *own, const OwnSnapshot *snap) {
    own->count = snap->count;
    if (snap->count > 0) {
        memcpy(own->items, snap->entries,
               snap->count * sizeof(OwnBinding));
    }
}

/* Merge fallthrough snapshots into the current bindings:
   consumed only when every path consumed, live only when
   every path left it live, maybe otherwise. Held counts
   merge to the largest, unknown when paths disagree. */
static void own_merge(Own *own, const OwnSnapshot *snaps,
                      size_t snap_count, size_t binding_count) {
    size_t i;
    size_t j;
    own->count = binding_count;
    for (i = 0; i < binding_count; i++) {
        OwnBinding merged = snaps[0].entries[i];
        for (j = 1; j < snap_count; j++) {
            const OwnBinding *other = &snaps[j].entries[i];
            if (other->state != merged.state) {
                if (!((merged.state == ST_DEFERRED &&
                       other->state == ST_CONSUMED) ||
                      (merged.state == ST_CONSUMED &&
                       other->state == ST_DEFERRED))) {
                    merged.state = ST_MAYBE;
                } else {
                    merged.state = ST_CONSUMED;
                }
            }
            if (other->held != merged.held) {
                merged.held_unknown = 1;
                if (other->held > merged.held) {
                    merged.held = other->held;
                }
            }
            merged.held_unknown =
                merged.held_unknown || other->held_unknown;
            merged.reported = merged.reported || other->reported;
            if (other->length != merged.length) {
                merged.length = -1;
            }
            merged.keys_known =
                merged.keys_known && other->keys_known;
            if (other->owner != merged.owner) {
                merged.owner = -2;
            }
        }
        own->items[i] = merged;
    }
}

static int own_block(Own *own, const FreyaVec *body);
static int own_stmt(Own *own, FreyaStmt *stmt);
static int own_expr(Own *own, FreyaExpr *expr, int ctx);
static int own_method_call(Own *own, FreyaExpr *expr, int ctx);
static int own_resolve_place_key(Own *own, int parent,
                                 const char *parent_key,
                                 const char *suffix,
                                 FreyaSpan span,
                                 const FreyaType *type);

/* Resolve a place expression (name, field chain, literal
   index chain) to its entry, creating place entries on the
   way. Returns -1 when the root is not a tracked binding or
   the index is dynamic. initial_held applies to a newly
   created final place; intermediate places start unknown
   when their parent may hold obligations, empty when the
   parent is known empty. */
static int own_resolve_place(Own *own, FreyaExpr *expr,
                             int initial_held) {
    if (expr == NULL) {
        return -1;
    }
    if (expr->kind == FREYA_EXPR_NAME) {
        return own_lookup(own, expr->text);
    }
    if (expr->kind == FREYA_EXPR_FIELD) {
        int parent = own_resolve_place(own, expr->left, -2);
        char suffix[160];
        const char *key;
        int root;
        int held;
        if (parent < 0) {
            return -1;
        }
        if (expr->text != NULL) {
            snprintf(suffix, sizeof suffix, ".%s", expr->text);
        } else {
            /* Tuple element access carries its index in
               integer_value and no field name. */
            snprintf(suffix, sizeof suffix, ".%lld",
                     (long long)expr->integer_value);
        }
        key = own_place_key(own, own->items[parent].name, suffix);
        root = own->items[parent].root;
        if (own_place_existing(own, root, key) >= 0) {
            return own_place_existing(own, root, key);
        }
        if (initial_held != -2) {
            held = initial_held;
        } else if (own->items[parent].held == 0 &&
                   !own->items[parent].held_unknown) {
            held = 0;
        } else {
            held = own_fresh_held(own, expr->type);
        }
        return own_place(own, root, parent, key, expr->span,
                         expr->type, held);
    }
    if (expr->kind == FREYA_EXPR_INDEX && expr->right != NULL &&
        (expr->right->kind == FREYA_EXPR_INTEGER ||
         expr->right->kind == FREYA_EXPR_STRING)) {
        int parent = own_resolve_place(own, expr->left, -2);
        char suffix[192];
        const char *key;
        int root;
        int held;
        if (parent < 0) {
            return -1;
        }
        if (expr->right->kind == FREYA_EXPR_INTEGER) {
            snprintf(suffix, sizeof suffix, " AT %lld",
                     (long long)expr->right->integer_value);
        } else {
            snprintf(suffix, sizeof suffix, " AT \"%s\"",
                     expr->right->text == NULL
                         ? ""
                         : expr->right->text);
        }
        key = own_place_key(own, own->items[parent].name, suffix);
        root = own->items[parent].root;
        if (own_place_existing(own, root, key) >= 0) {
            return own_place_existing(own, root, key);
        }
        if (initial_held != -2) {
            held = initial_held;
        } else if (own->items[parent].held == 0 &&
                   !own->items[parent].held_unknown) {
            held = 0;
        } else {
            held = own_fresh_held(own, expr->type);
        }
        return own_place(own, root, parent, key, expr->span,
                         expr->type, held);
    }
    return -1;
}

static int own_resolve_place_key(Own *own, int parent,
                                 const char *parent_key,
                                 const char *suffix,
                                 FreyaSpan span,
                                 const FreyaType *type) {
    const char *key = own_place_key(own, parent_key, suffix);
    int root = own->items[parent].root;
    int existing = own_place_existing(own, root, key);
    int held;
    if (existing >= 0) {
        return existing;
    }
    if (own->items[parent].held == 0 &&
        !own->items[parent].held_unknown) {
        held = 0;
    } else {
        held = own_fresh_held(own, type);
    }
    return own_place(own, root, parent, key, span, type, held);
}

static int own_is_place_expr(FreyaExpr *expr) {
    return expr != NULL &&
           (expr->kind == FREYA_EXPR_NAME ||
            expr->kind == FREYA_EXPR_FIELD ||
            expr->kind == FREYA_EXPR_INDEX);
}

/* Create the place entries an initializer establishes under
   a fresh binding: struct fields, tuple elements, array and
   map literal slots, nested constructions. helds[i] is the
   obligation count of the i-th supplied part, already
   analyzed by the caller through own_expr. */
static void own_bind_places(Own *own, int root, const char *key,
                            FreyaExpr *init, const int *helds,
                            size_t held_count) {
    size_t i;
    if (init == NULL || root < 0) {
        return;
    }
    if (init->kind == FREYA_EXPR_CONSTRUCTION) {
        for (i = 0; i < init->fields.count; i++) {
            FreyaFieldInit *field =
                (FreyaFieldInit *)freya_vec_get(&init->fields, i);
            char suffix[160];
            const char *place_key;
            int place;
            int held = i < held_count && helds != NULL
                           ? helds[i]
                           : own_fresh_held(
                                 own, field->value == NULL
                                          ? NULL
                                          : field->value->type);
            if (field->name == NULL ||
                !own_contains(own, field->value == NULL
                                        ? NULL
                                        : field->value->type)) {
                continue;
            }
            snprintf(suffix, sizeof suffix, ".%s", field->name);
            place_key = own_place_key(own, key, suffix);
            place = own_place(own, root, root, place_key,
                              field->span,
                              field->value->type, held);
            if (place >= 0 && field->value != NULL &&
                own_entry_kind(own, field->value->type) ==
                    OWN_HOLDER) {
                own_bind_places(own, root, place_key,
                                field->value, NULL, 0);
            }
        }
        return;
    }
    if (init->kind == FREYA_EXPR_ARRAY_LITERAL ||
        init->kind == FREYA_EXPR_TUPLE) {
        for (i = 0; i < init->args.count; i++) {
            FreyaExpr *arg =
                *(FreyaExpr **)freya_vec_get(&init->args, i);
            char suffix[64];
            const char *place_key;
            int held = i < held_count && helds != NULL
                           ? helds[i]
                           : own_fresh_held(own, arg->type);
            if (!own_contains(own, arg->type)) {
                continue;
            }
            if (init->kind == FREYA_EXPR_TUPLE) {
                snprintf(suffix, sizeof suffix, ".%zu", i);
            } else {
                snprintf(suffix, sizeof suffix, " AT %zu", i);
            }
            place_key = own_place_key(own, key, suffix);
            own_place(own, root, root, place_key, arg->span,
                      arg->type, held);
        }
        return;
    }
    if (init->kind == FREYA_EXPR_COLLECTION_LITERAL) {
        /* Map entries flatten as key, value pairs. */
        for (i = 0; i + 1 < init->args.count; i += 2) {
            FreyaExpr *map_key =
                *(FreyaExpr **)freya_vec_get(&init->args, i);
            FreyaExpr *value =
                *(FreyaExpr **)freya_vec_get(&init->args, i + 1);
            char suffix[192];
            const char *place_key;
            int held = i / 2 < held_count && helds != NULL
                           ? helds[i / 2]
                           : own_fresh_held(own, value->type);
            if (!own_contains(own, value->type) ||
                (map_key->kind != FREYA_EXPR_STRING &&
                 map_key->kind != FREYA_EXPR_INTEGER)) {
                continue;
            }
            if (map_key->kind == FREYA_EXPR_STRING) {
                snprintf(suffix, sizeof suffix, " AT \"%s\"",
                         map_key->text == NULL ? ""
                                               : map_key->text);
            } else {
                snprintf(suffix, sizeof suffix, " AT %lld",
                         (long long)map_key->integer_value);
            }
            place_key = own_place_key(own, key, suffix);
            own_place(own, root, root, place_key, value->span,
                      value->type, held);
        }
        return;
    }
}

/* Move every place under a source root to a destination
   binding, preserving state, and mark the source places
   consumed. Used when a whole holder is bound to a new
   name. */
static void own_transfer_places(Own *own, int source_root,
                                int dest_root,
                                const char *source_key,
                                const char *dest_key) {
    size_t count = own->count;
    size_t i;
    size_t source_length = strlen(source_key);
    for (i = 0; i < count; i++) {
        OwnBinding *place = &own->items[i];
        const char *key;
        int copy;
        if (!place->is_place || place->root != source_root ||
            place->kind == 0 ||
            strncmp(place->name, source_key, source_length) !=
                0) {
            continue;
        }
        key = own_place_key(own, dest_key,
                            place->name + source_length);
        copy = own_place(own, dest_root, dest_root, key,
                         place->span, place->type, 0);
        if (copy >= 0) {
            own->items[copy].state = own->items[i].state;
            own->items[copy].held = own->items[i].held;
            own->items[copy].held_unknown =
                own->items[i].held_unknown;
            own->items[copy].length = own->items[i].length;
            own->items[copy].defer_depth =
                own->items[i].defer_depth;
        }
        own->items[i].held = 0;
        own->items[i].held_unknown = 0;
        own->items[i].state = ST_CONSUMED;
    }
}

static void own_pattern(Own *own, FreyaPattern *pattern,
                        int scrutinee, const char *scrutinee_key) {
    size_t i;
    if (pattern == NULL) {
        return;
    }
    switch (pattern->kind) {
    case FREYA_PATTERN_WILDCARD: {
        int kind = own_entry_kind(own, pattern->type);
        if (kind != 0) {
            own_diag(own, pattern->span,
                     "a %s value is discarded by a wildcard "
                     "pattern; bind it and consume it",
                     kind == OWN_HOLDER
                         ? "task-holding"
                         : own_kind_name(kind));
        }
        return;
    }
    case FREYA_PATTERN_BINDING:
    case FREYA_PATTERN_NAME: {
        int kind = own_entry_kind(own, pattern->type);
        int index;
        if (kind == 0) {
            return;
        }
        if (pattern->is_reference) {
            /* Alias the scrutinee place itself when it is
               one; otherwise a borrowed entry that cannot be
               consumed out of a temporary. */
            index = own_push(own, pattern->name, pattern->span,
                             OWN_ALIAS, pattern->type);
            if (index >= 0) {
                own->items[index].report_exit = 0;
                if (scrutinee >= 0 &&
                    own->items[scrutinee].kind == kind) {
                    own->items[index].owner = scrutinee;
                    own->items[index].root =
                        own->items[scrutinee].root;
                } else {
                    int borrowed = own_push(
                        own, pattern->name, pattern->span, kind,
                        pattern->type);
                    if (borrowed >= 0) {
                        own->items[borrowed].borrowed = 1;
                        own->items[borrowed].report_exit = 0;
                        own->items[index].owner = borrowed;
                    }
                }
            }
            return;
        }
        index = own_push(own, pattern->name, pattern->span, kind,
                         pattern->type);
        if (index >= 0 && kind == OWN_HOLDER) {
            int held = own_fresh_held(own, pattern->type);
            if (held < 0) {
                own->items[index].held_unknown = 1;
            } else {
                own->items[index].held = held;
            }
        }
        return;
    }
    case FREYA_PATTERN_AT: {
        int kind = own_entry_kind(own, pattern->type);
        if (kind != 0 && !pattern->is_reference) {
            int index = own_push(own, pattern->name,
                                 pattern->span, kind,
                                 pattern->type);
            if (index >= 0 && kind == OWN_HOLDER) {
                int held = own_fresh_held(own, pattern->type);
                if (held < 0) {
                    own->items[index].held_unknown = 1;
                } else {
                    own->items[index].held = held;
                }
            }
            if (pattern->sub != NULL &&
                pattern->sub->kind != FREYA_PATTERN_WILDCARD) {
                own_pattern(own, pattern->sub, scrutinee,
                            scrutinee_key);
            }
        } else {
            own_pattern(own, pattern->sub, scrutinee,
                        scrutinee_key);
        }
        return;
    }
    case FREYA_PATTERN_VARIANT:
        own_pattern(own, pattern->sub, -1, NULL);
        return;
    case FREYA_PATTERN_STRUCT:
        for (i = 0; i < pattern->fields.count; i++) {
            FreyaPatternField *field = (FreyaPatternField *)
                freya_vec_get(&pattern->fields, i);
            int place = -1;
            if (scrutinee >= 0 && scrutinee_key != NULL &&
                field->name != NULL &&
                field->pattern != NULL &&
                own_contains(own, field->pattern->type)) {
                char suffix[160];
                snprintf(suffix, sizeof suffix, ".%s",
                         field->name);
                place = own_resolve_place_key(
                    own, scrutinee, scrutinee_key, suffix,
                    field->pattern->span, field->pattern->type);
            }
            own_pattern(own, field->pattern, place, NULL);
        }
        return;
    case FREYA_PATTERN_TUPLE:
        for (i = 0; i < pattern->elems.count; i++) {
            own_pattern(own,
                        *(FreyaPattern **)freya_vec_get(
                            &pattern->elems, i),
                        -1, NULL);
        }
        return;
    default:
        return;
    }
}

static int own_pattern_binds_owned(Own *own,
                                   FreyaPattern *pattern) {
    size_t i;
    if (pattern == NULL) {
        return 0;
    }
    if (pattern->kind == FREYA_PATTERN_WILDCARD &&
        own_contains(own, pattern->type)) {
        return 1;
    }
    if ((pattern->kind == FREYA_PATTERN_BINDING ||
         pattern->kind == FREYA_PATTERN_NAME ||
         pattern->kind == FREYA_PATTERN_AT) &&
        !pattern->is_reference &&
        own_contains(own, pattern->type)) {
        return 1;
    }
    if (own_pattern_binds_owned(own, pattern->sub)) {
        return 1;
    }
    for (i = 0; i < pattern->fields.count; i++) {
        FreyaPatternField *field =
            (FreyaPatternField *)freya_vec_get(&pattern->fields, i);
        if (own_pattern_binds_owned(own, field->pattern)) {
            return 1;
        }
    }
    for (i = 0; i < pattern->elems.count; i++) {
        if (own_pattern_binds_owned(
                own,
                *(FreyaPattern **)freya_vec_get(&pattern->elems,
                                                i))) {
            return 1;
        }
    }
    return 0;
}

/* One match arm set, shared by the statement and expression
   forms. value_ctx applies to arm values; a NULL value is a
   statement arm body. Returns exits; held_out receives the
   obligation count of an expression match result. */
static int own_match_arms(Own *own, FreyaExpr *scrutinee,
                          const FreyaVec *arms, int value_ctx,
                          int is_expr, int *held_out) {
    OwnSnapshot entry;
    OwnSnapshot *falls;
    size_t fall_count = 0;
    size_t i;
    int exits = 0;
    int scrutinee_index = -1;
    const char *scrutinee_key = NULL;
    int result_held = 0;
    int result_unknown = 0;
    if (held_out != NULL) {
        *held_out = 0;
    }
    if (scrutinee != NULL) {
        int binds = 0;
        for (i = 0; i < arms->count; i++) {
            FreyaMatchArm *arm =
                (FreyaMatchArm *)freya_vec_get(arms, i);
            if (own_pattern_binds_owned(own, arm->pattern)) {
                binds = 1;
            }
        }
        if (own_contains(own, scrutinee->type) && binds) {
            own_expr(own, scrutinee, CTX_CONSUME);
        } else {
            if (own_is_place_expr(scrutinee)) {
                scrutinee_index =
                    own_resolve_place(own, scrutinee, -2);
                if (scrutinee_index >= 0) {
                    scrutinee_key =
                        own->items[scrutinee_index].name;
                }
            }
            own_expr(own, scrutinee, CTX_BORROW);
        }
    }
    entry = own_snapshot(own);
    falls = (OwnSnapshot *)freya_arena_alloc(
        own->checker->arena,
        (arms->count == 0 ? 1 : arms->count) *
            sizeof(OwnSnapshot));
    for (i = 0; i < arms->count; i++) {
        FreyaMatchArm *arm =
            (FreyaMatchArm *)freya_vec_get(arms, i);
        size_t mark;
        int arm_exits;
        own_restore(own, &entry);
        own->depth++;
        mark = own->count;
        own_pattern(own, arm->pattern, scrutinee_index,
                    scrutinee_key);
        if (arm->guard != NULL) {
            own_expr(own, arm->guard, CTX_DISCARD);
        }
        if (is_expr) {
            int held = own_expr(own, arm->value, value_ctx);
            if (held < 0) {
                result_unknown = 1;
            } else if (i == 0 || held > result_held) {
                if (i > 0 && held != result_held) {
                    result_unknown = 1;
                }
                result_held = held;
            } else if (held != result_held) {
                result_unknown = 1;
            }
            arm_exits = EXIT_FALL;
        } else {
            arm_exits = own_block(own, &arm->body);
        }
        if (arm_exits & EXIT_FALL) {
            size_t j;
            for (j = mark; j < own->count; j++) {
                own_report_unconsumed(own, (int)j,
                                      "in this match arm");
            }
            own->count = entry.count;
            falls[fall_count++] = own_snapshot(own);
        }
        exits |= arm_exits;
        own->depth--;
    }
    if (fall_count > 0) {
        own_merge(own, falls, fall_count, entry.count);
    } else {
        own_restore(own, &entry);
    }
    if (held_out != NULL) {
        *held_out = result_unknown ? -1 : result_held;
    }
    return exits;
}

static void own_args(Own *own, FreyaExpr *expr,
                     const FreyaFunction *callee, size_t offset) {
    size_t i;
    for (i = 0; i < expr->args.count; i++) {
        FreyaExpr *arg =
            *(FreyaExpr **)freya_vec_get(&expr->args, i);
        int ctx = CTX_CONSUME;
        if (callee != NULL && offset + i < callee->params.count) {
            FreyaParam *param = (FreyaParam *)freya_vec_get(
                &callee->params, offset + i);
            if (param->is_reference) {
                ctx = CTX_BORROW;
            }
        } else if (callee == NULL && expr->left != NULL &&
                   expr->left->type != NULL &&
                   expr->left->type->kind == FREYA_TYPE_FUNCTION &&
                   i < expr->left->type->params.count) {
            FreyaType *param = *(FreyaType **)freya_vec_get(
                &expr->left->type->params, i);
            if (param->binding_is_reference) {
                ctx = CTX_BORROW;
            }
        }
        own_expr(own, arg, ctx);
    }
}

static int own_held_sum(int total, int held) {
    if (total < 0 || held < 0) {
        return -1;
    }
    return total + held;
}

/* The result obligation count for a value produced without
   a tracked source: direct is one, a holder is its fresh
   count or unknown, anything else is zero. */
static int own_result_held(Own *own, const FreyaType *type) {
    if (!own_contains(own, type)) {
        return 0;
    }
    return own_fresh_held(own, type);
}

static void own_discard_check(Own *own, FreyaExpr *expr, int ctx,
                              int held) {
    if (ctx != CTX_DISCARD || held == 0 ||
        !own_contains(own, expr->type)) {
        return;
    }
    if (own_kind_of(own, expr->type) != 0) {
        own_diag(own, expr->span,
                 "a %s value is discarded; consume it exactly "
                 "once",
                 own_kind_name(own_kind_of(own, expr->type)));
    } else {
        own_diag(own, expr->span,
                 "a value holding a task or task group is "
                 "discarded; store it or consume each stored "
                 "task");
    }
}

/* Invalidate element slots under a container place after a
   structural change that shifts or drops elements. */
static void own_invalidate_slots(Own *own, int container) {
    size_t i;
    size_t length;
    if (container < 0) {
        return;
    }
    length = strlen(own->items[container].name);
    for (i = 0; i < own->count; i++) {
        OwnBinding *place = &own->items[i];
        if (place->is_place && place->kind != 0 &&
            place->root == own->items[container].root &&
            strncmp(place->name, own->items[container].name,
                    length) == 0 &&
            strncmp(place->name + length, " AT ", 4) == 0) {
            place->kind = 0;
            place->held = 0;
            place->held_unknown = 0;
        }
    }
}

static int own_receiver_entry(Own *own, FreyaExpr *receiver) {
    if (receiver == NULL || !own_is_place_expr(receiver)) {
        return -1;
    }
    if (receiver->kind == FREYA_EXPR_INDEX &&
        receiver->right != NULL &&
        receiver->right->kind != FREYA_EXPR_INTEGER &&
        receiver->right->kind != FREYA_EXPR_STRING) {
        return -1;
    }
    return own_resolve_place(own, receiver, -2);
}

static void own_store_reject(Own *own, FreyaSpan span,
                             const char *what) {
    own_diag(own, span,
             "a task or task group cannot be stored %s: the "
             "obligation cannot be tracked there; store it in "
             "a local container or field and consume it from "
             "that place",
             what);
}

static int own_expr(Own *own, FreyaExpr *expr, int ctx) {
    size_t i;
    int kind;
    int held = 0;
    if (expr == NULL) {
        return 0;
    }
    kind = own_kind_of(own, expr->type);
    switch (expr->kind) {
    case FREYA_EXPR_NAME: {
        int raw = own_lookup_raw(own, expr->text);
        int index = own_resolve(own, raw);
        if (index >= 0 && own->items[index].kind == OWN_ALIAS) {
            own_diag(own, expr->span,
                     "'%s' may name a different task or task "
                     "group on another path; consumption must "
                     "be definite",
                     expr->text);
            return own_result_held(own, expr->type);
        }
        if (index >= 0) {
            if (ctx == CTX_BORROW) {
                own_borrow_check(own, index, expr->span);
                return 0;
            }
            if (ctx == CTX_DISCARD) {
                if (own_entry_live(own, index)) {
                    own_diag(own, expr->span,
                             "%s '%s' is discarded; consume it "
                             "exactly once",
                             own->items[index].kind == OWN_HOLDER
                                 ? "a task stored in"
                                 : own_kind_name(
                                       own->items[index].kind),
                             own->items[index].name);
                    own->items[index].state = ST_CONSUMED;
                    own->items[index].held = 0;
                    own->items[index].held_unknown = 0;
                    own->items[index].reported = 1;
                }
                return 0;
            }
            held = own->items[index].kind == OWN_HOLDER
                       ? (own->items[index].held_unknown
                              ? -1
                              : own->items[index].held)
                       : 1;
            if (own->items[index].borrowed &&
                own_contains(own, expr->type)) {
                own_consume_entry(own, index, expr->span);
                return held;
            }
            own_consume_entry(own, index, expr->span);
            return held;
        }
        if (ctx == CTX_DISCARD && own_contains(own, expr->type)) {
            own_discard_check(own, expr, ctx, 1);
            return 0;
        }
        return ctx == CTX_CONSUME
                   ? own_result_held(own, expr->type)
                   : 0;
    }
    case FREYA_EXPR_FIELD:
    case FREYA_EXPR_INDEX: {
        int index = own_receiver_entry(own, expr);
        int dynamic_index =
            expr->kind == FREYA_EXPR_INDEX &&
            expr->right != NULL &&
            expr->right->kind != FREYA_EXPR_INTEGER &&
            expr->right->kind != FREYA_EXPR_STRING;
        if (expr->kind == FREYA_EXPR_INDEX) {
            own_expr(own, expr->right, CTX_CONSUME);
        }
        if (index >= 0) {
            if (ctx == CTX_BORROW) {
                own_borrow_check(own, index, expr->span);
                return 0;
            }
            if (ctx == CTX_DISCARD) {
                if (own_entry_live(own, index)) {
                    own_diag(own, expr->span,
                             "a task or task group stored in "
                             "'%s' is discarded; consume it "
                             "exactly once",
                             own->items[index].name);
                    own->items[index].reported = 1;
                }
                return 0;
            }
            held = own->items[index].kind == OWN_HOLDER
                       ? (own->items[index].held_unknown
                              ? -1
                              : own->items[index].held)
                       : 1;
            if (own->items[own->items[index].root].borrowed) {
                own_diag(own, expr->span,
                         "a task or task group stored in '%s' "
                         "is borrowed through a reference and "
                         "cannot be consumed here; the owner "
                         "still consumes it exactly once",
                         own->items[index].name);
                return held;
            }
            own_consume_entry(own, index, expr->span);
            return held;
        }
        /* Dynamic index or an untracked root. */
        if (expr->left != NULL &&
            own_contains(own, expr->left->type)) {
            int container = own_receiver_entry(own, expr->left);
            if (container >= 0 && dynamic_index) {
                if (ctx == CTX_CONSUME &&
                    own_contains(own, expr->type)) {
                    own_diag(own, expr->span,
                             "a task or task group cannot be "
                             "consumed through a dynamic index "
                             "into '%s': the element cannot be "
                             "tracked; iterate the container or "
                             "read a literal element",
                             own->items[container].name);
                    return own_result_held(own, expr->type);
                }
                if (ctx == CTX_BORROW &&
                    own_kind_of(own, expr->type) != 0 &&
                    own->items[container].held == 0 &&
                    !own->items[container].held_unknown) {
                    own_diag(own, expr->span,
                             "a task or task group stored in "
                             "'%s' is used after it was "
                             "consumed",
                             own->items[container].name);
                }
                return 0;
            }
            if (container < 0) {
                int left_held =
                    own_expr(own, expr->left, CTX_CONSUME);
                if (ctx == CTX_CONSUME &&
                    own_contains(own, expr->type)) {
                    if (left_held > 1) {
                        own_diag(own, expr->span,
                                 "the other tasks stored in "
                                 "this value are discarded; "
                                 "bind it and consume each "
                                 "stored task");
                    }
                    return own_result_held(own, expr->type);
                }
                if (ctx == CTX_BORROW &&
                    own_contains(own, expr->type)) {
                    own_diag(own, expr->span,
                             "a temporary task or task group "
                             "is borrowed and then dropped; "
                             "bind it and consume it");
                }
                if (ctx == CTX_DISCARD && left_held != 0) {
                    own_discard_check(own, expr, ctx, left_held);
                }
                return 0;
            }
            own_expr(own, expr->left, CTX_BORROW);
            return ctx == CTX_CONSUME
                       ? own_result_held(own, expr->type)
                       : 0;
        }
        own_expr(own, expr->left, CTX_BORROW);
        return ctx == CTX_CONSUME
                   ? own_result_held(own, expr->type)
                   : 0;
    }
    case FREYA_EXPR_AWAIT:
        own_expr(own, expr->left, CTX_CONSUME);
        held = own_result_held(own, expr->type);
        own_discard_check(own, expr, ctx, held);
        return ctx == CTX_CONSUME ? held : 0;
    case FREYA_EXPR_CALL: {
        if (expr->left != NULL &&
            expr->left->kind != FREYA_EXPR_NAME) {
            own_expr(own, expr->left, CTX_BORROW);
        }
        if (expr->is_reference_result &&
            own_contains(own, expr->type) && ctx == CTX_CONSUME) {
            own_diag(own, expr->span,
                     "a task or task group returned by "
                     "reference cannot be consumed here: the "
                     "owner cannot be tracked; return it by "
                     "value to transfer it");
        }
        if (expr->callee_function == NULL && expr->left != NULL &&
            expr->left->kind == FREYA_EXPR_NAME &&
            expr->left->text != NULL &&
            (strcmp(expr->left->text, "len") == 0 ||
             strcmp(expr->left->text, "print") == 0 ||
             strcmp(expr->left->text, "assert") == 0 ||
             strcmp(expr->left->text, "assert_eq") == 0 ||
             strcmp(expr->left->text, "assert_ne") == 0 ||
             strcmp(expr->left->text, "assert_true") == 0 ||
             strcmp(expr->left->text, "assert_false") == 0)) {
            for (i = 0; i < expr->args.count; i++) {
                own_expr(own,
                         *(FreyaExpr **)freya_vec_get(
                             &expr->args, i),
                         CTX_BORROW);
            }
        } else {
            own_args(own, expr, expr->callee_function, 0);
        }
        held = own_result_held(own, expr->type);
        own_discard_check(own, expr, ctx, held);
        return ctx == CTX_CONSUME ? held : 0;
    }
    case FREYA_EXPR_METHOD_CALL:
        held = own_method_call(own, expr, ctx);
        return held;
    case FREYA_EXPR_SLICE:
        own_expr(own, expr->left, CTX_BORROW);
        own_expr(own, expr->right, CTX_CONSUME);
        for (i = 0; i < expr->args.count; i++) {
            own_expr(own,
                     *(FreyaExpr **)freya_vec_get(&expr->args, i),
                     CTX_CONSUME);
        }
        if (own_contains(own, expr->type)) {
            own_diag(own, expr->span,
                     "a slice holding a task or task group "
                     "copies the stored tasks and cannot be "
                     "tracked; iterate the container instead");
        }
        return 0;
    case FREYA_EXPR_RANGE:
        own_expr(own, expr->left, CTX_CONSUME);
        own_expr(own, expr->right, CTX_CONSUME);
        return 0;
    case FREYA_EXPR_UNARY:
        own_expr(own, expr->left, CTX_BORROW);
        return 0;
    case FREYA_EXPR_BINARY:
        if (expr->op == FREYA_OP_AND || expr->op == FREYA_OP_OR) {
            OwnSnapshot entry;
            OwnSnapshot falls[2];
            own_expr(own, expr->left, CTX_DISCARD);
            entry = own_snapshot(own);
            falls[0] = entry;
            own_expr(own, expr->right, CTX_DISCARD);
            falls[1] = own_snapshot(own);
            own_merge(own, falls, 2, entry.count);
        } else if (expr->op == FREYA_OP_EQ ||
                   expr->op == FREYA_OP_NE ||
                   expr->op == FREYA_OP_IDENTICAL ||
                   expr->op == FREYA_OP_NOT_IDENTICAL ||
                   expr->op == FREYA_OP_IN ||
                   expr->op == FREYA_OP_NOT_IN) {
            own_expr(own, expr->left, CTX_BORROW);
            own_expr(own, expr->right, CTX_BORROW);
        } else {
            own_expr(own, expr->left, CTX_CONSUME);
            own_expr(own, expr->right, CTX_CONSUME);
        }
        return 0;
    case FREYA_EXPR_CONDITIONAL: {
        OwnSnapshot entry;
        OwnSnapshot falls[2];
        int helds[2] = {0, 0};
        own_expr(own, expr->left, CTX_DISCARD);
        entry = own_snapshot(own);
        if (expr->args.count > 0) {
            helds[0] = own_expr(
                own, *(FreyaExpr **)freya_vec_get(&expr->args, 0),
                ctx);
        }
        falls[0] = own_snapshot(own);
        own_restore(own, &entry);
        if (expr->args.count > 1) {
            helds[1] = own_expr(
                own, *(FreyaExpr **)freya_vec_get(&expr->args, 1),
                ctx);
        }
        falls[1] = own_snapshot(own);
        own_merge(own, falls, 2, entry.count);
        if (ctx != CTX_CONSUME) {
            return 0;
        }
        return helds[0] == helds[1] ? helds[0] : -1;
    }
    case FREYA_EXPR_MATCH: {
        int match_held = 0;
        own_match_arms(own, expr->left, &expr->arms, ctx, 1,
                       &match_held);
        return ctx == CTX_CONSUME ? match_held : 0;
    }
    case FREYA_EXPR_LAMBDA:
        for (i = 0; i < expr->captures.count; i++) {
            FreyaCapture *capture =
                (FreyaCapture *)freya_vec_get(&expr->captures, i);
            int index = own_lookup(own, capture->name);
            if (index >= 0) {
                if (capture->is_reference) {
                    own_borrow_check(own, index, expr->span);
                } else if (own->items[index].borrowed) {
                    own_diag(own, expr->span,
                             "a task or task group borrowed "
                             "through a reference cannot be "
                             "captured by value; the owner "
                             "still consumes it exactly once");
                } else {
                    own_consume_entry(own, index, expr->span);
                }
            }
        }
        return 0;
    case FREYA_EXPR_CONSTRUCTION:
    case FREYA_EXPR_ARRAY_LITERAL:
    case FREYA_EXPR_TUPLE:
    case FREYA_EXPR_COLLECTION_LITERAL:
    case FREYA_EXPR_ENUM_VARIANT: {
        int total = 0;
        if (expr->kind == FREYA_EXPR_COLLECTION_LITERAL &&
            expr->type != NULL &&
            expr->type->kind == FREYA_TYPE_MAP) {
            size_t a;
            size_t b;
            for (a = 0; a + 1 < expr->args.count; a += 2) {
                FreyaExpr *key_a =
                    *(FreyaExpr **)freya_vec_get(&expr->args, a);
                FreyaExpr *value_a = *(FreyaExpr **)freya_vec_get(
                    &expr->args, a + 1);
                for (b = a + 2; b + 1 < expr->args.count;
                     b += 2) {
                    FreyaExpr *key_b = *(FreyaExpr **)freya_vec_get(
                        &expr->args, b);
                    int same = 0;
                    if (key_a->kind == FREYA_EXPR_STRING &&
                        key_b->kind == FREYA_EXPR_STRING &&
                        key_a->text != NULL &&
                        key_b->text != NULL &&
                        strcmp(key_a->text, key_b->text) == 0) {
                        same = 1;
                    }
                    if (key_a->kind == FREYA_EXPR_INTEGER &&
                        key_b->kind == FREYA_EXPR_INTEGER &&
                        key_a->integer_value ==
                            key_b->integer_value) {
                        same = 1;
                    }
                    if (same && own_contains(own, value_a->type)) {
                        own_diag(own, value_a->span,
                                 "a task or task group stored "
                                 "under a duplicate map key is "
                                 "overwritten before it is "
                                 "consumed");
                    }
                }
            }
        }
        for (i = 0; i < expr->args.count; i++) {
            FreyaExpr *arg =
                *(FreyaExpr **)freya_vec_get(&expr->args, i);
            int arg_held = own_expr(own, arg, CTX_CONSUME);
            if (expr->kind == FREYA_EXPR_COLLECTION_LITERAL &&
                expr->type != NULL &&
                expr->type->kind == FREYA_TYPE_MAP &&
                i % 2 == 0) {
                continue;
            }
            total = own_held_sum(total, arg_held);
        }
        for (i = 0; i < expr->fields.count; i++) {
            FreyaFieldInit *field =
                (FreyaFieldInit *)freya_vec_get(&expr->fields, i);
            total = own_held_sum(
                total, own_expr(own, field->value, CTX_CONSUME));
        }
        if (expr->kind == FREYA_EXPR_CONSTRUCTION &&
            expr->type != NULL &&
            expr->type->kind == FREYA_TYPE_STRUCT &&
            expr->type->struct_name != NULL) {
            /* Omitted fields take their initializer: an
               owned field supplied by an initializer is an
               obligation of the constructed value. */
            const FreyaStructDecl *decl =
                freya_checker_find_struct(own->checker,
                                          expr->type->struct_name);
            if (decl != NULL) {
                size_t f;
                for (f = 0; f < decl->fields.count; f++) {
                    FreyaStructField *field =
                        (FreyaStructField *)freya_vec_get(
                            &decl->fields, f);
                    int supplied = 0;
                    if (field->initializer == NULL ||
                        !own_type_contains(own, field->type,
                                           expr->type,
                                           expr->type, NULL, 0)) {
                        continue;
                    }
                    for (i = 0; i < expr->fields.count; i++) {
                        FreyaFieldInit *init = (FreyaFieldInit *)
                            freya_vec_get(&expr->fields, i);
                        if (init->name != NULL &&
                            strcmp(init->name, field->name) ==
                                0) {
                            supplied = 1;
                        }
                    }
                    if (!supplied) {
                        total = own_held_sum(total, 1);
                    }
                }
            }
        }
        if (ctx == CTX_DISCARD) {
            own_discard_check(own, expr, ctx, total);
            return 0;
        }
        if (ctx == CTX_BORROW && total != 0) {
            own_diag(own, expr->span,
                     "a temporary value holding a task or "
                     "task group is borrowed and then "
                     "dropped; bind it and consume each "
                     "stored task");
            return 0;
        }
        return total;
    }
    case FREYA_EXPR_OTHERWISE:
        own_expr(own, expr->left, CTX_CONSUME);
        held = own_expr(own, expr->right, ctx);
        if (ctx == CTX_CONSUME &&
            own_contains(own, expr->type) && held == 0) {
            held = own_result_held(own, expr->type);
        }
        return held;
    case FREYA_EXPR_INTERPOLATE:
        for (i = 0; i < expr->args.count; i++) {
            own_expr(own,
                     *(FreyaExpr **)freya_vec_get(&expr->args, i),
                     CTX_BORROW);
        }
        return 0;
    case FREYA_EXPR_DYNAMIC_COERCE:
        held = own_expr(own, expr->left, CTX_CONSUME);
        if (held != 0) {
            own_diag(own, expr->span,
                     "a value holding a task or task group "
                     "cannot convert to a dynamic trait "
                     "object: the obligation cannot be "
                     "tracked through it");
        }
        return 0;
    case FREYA_EXPR_UNSAFE:
        return own_expr(own, expr->left, ctx);
    case FREYA_EXPR_CONVERT: {
        int shared_target = expr->convert_type != NULL &&
                            expr->convert_type->is_shared;
        held = own_expr(own, expr->left, ctx);
        if (shared_target && ctx == CTX_CONSUME &&
            (held != 0)) {
            own_diag(own, expr->span,
                     "a task or task group cannot be stored "
                     "in a SHARED container: aliases would "
                     "share the obligation; keep it in a "
                     "local container and consume it from "
                     "that place");
            return 0;
        }
        if (expr->convert_method != NULL &&
            own_contains(own, expr->type)) {
            return ctx == CTX_CONSUME
                       ? own_result_held(own, expr->type)
                       : 0;
        }
        return held;
    }
    default:
        break;
    }
    if (kind != 0 && ctx == CTX_DISCARD) {
        own_discard_check(own, expr, ctx, 1);
    } else if (kind != 0 && ctx == CTX_BORROW) {
        own_diag(own, expr->span,
                 "a temporary %s value is borrowed and then "
                 "dropped; bind it and consume it",
                 own_kind_name(kind));
    }
    return ctx == CTX_CONSUME ? own_result_held(own, expr->type)
                              : 0;
}

static void own_store_delta(Own *own, int entry, int delta,
                            int unknown) {
    int root;
    if (entry < 0) {
        return;
    }
    root = own->items[entry].root;
    own_adjust_held(own, entry, delta, unknown);
    if (root >= 0 && root != entry) {
        own_adjust_held(own, root, delta, unknown);
    }
}

static int own_can_store(Own *own, int entry,
                         const FreyaType *receiver_type,
                         FreyaSpan span, int arg_held) {
    if (arg_held == 0) {
        return 1;
    }
    if (own->in_defer) {
        own_diag(own, span,
                 "a task or task group cannot be stored "
                 "inside DEFER: the place would hold it "
                 "after scope exit; await, detach, or join "
                 "it there");
        return 0;
    }
    if (receiver_type != NULL && receiver_type->is_shared) {
        own_store_reject(own, span, "in a SHARED container");
        return 0;
    }
    if (entry < 0) {
        own_store_reject(own, span,
                         "in a temporary or untracked container");
        return 0;
    }
    if (own->items[entry].borrowed ||
        own->items[own->items[entry].root].borrowed) {
        own_store_reject(own, span,
                         "through a reference parameter or "
                         "capture");
        return 0;
    }
    return 1;
}

static int own_can_remove(Own *own, int entry,
                          const FreyaType *receiver_type,
                          FreyaSpan span, const char *what) {
    if (!own_contains(own, receiver_type)) {
        return 1;
    }
    if (receiver_type != NULL && receiver_type->is_shared) {
        own_diag(own, span,
                 "a task or task group cannot be %s through "
                 "a SHARED container: aliases share the "
                 "obligation",
                 what);
        return 0;
    }
    if (entry >= 0 &&
        (own->items[entry].borrowed ||
         own->items[own->items[entry].root].borrowed)) {
        own_diag(own, span,
                 "a task or task group cannot be %s through "
                 "a reference parameter or capture: the "
                 "owner still consumes it exactly once",
                 what);
        return 0;
    }
    return 1;
}

static int own_method_call(Own *own, FreyaExpr *expr, int ctx) {
    FreyaExpr *receiver = expr->left;
    int receiver_kind =
        receiver == NULL ? 0 : own_kind_of(own, receiver->type);
    int entry = own_receiver_entry(own, receiver);
    int receiver_contains =
        receiver != NULL && own_contains(own, receiver->type);
    int held = 0;
    size_t i;

    /* Task and future borrowing queries. */
    if (expr->core_method == FREYA_CORE_TASK_CANCEL ||
        expr->core_method == FREYA_CORE_TASK_IS_DONE ||
        expr->core_method == FREYA_CORE_FUTURE_IS_DONE) {
        own_expr(own, receiver, CTX_BORROW);
        own_args(own, expr, expr->callee_function, 1);
        return 0;
    }

    /* Task group spawn and join, through any place or alias. */
    if (receiver_kind == OWN_GROUP && expr->text != NULL &&
        strcmp(expr->text, "spawn") == 0) {
        if (own->in_defer) {
            own_diag(own, expr->span,
                     "cannot spawn into task group '%s' "
                     "inside DEFER: the group may already be "
                     "joined or detached at scope exit",
                     entry >= 0 ? own->items[entry].name
                                : "group");
        } else if (entry >= 0) {
            int state = own->items[entry].state;
            if (state == ST_CONSUMED ||
                state == ST_LOOP_CONSUMED || state == ST_MAYBE) {
                own_diag(own, expr->span,
                         "cannot spawn into task group '%s' "
                         "after it was joined, detached, or "
                         "transferred",
                         own->items[entry].name);
            }
        } else {
            own_expr(own, receiver, CTX_BORROW);
        }
        own_args(own, expr, expr->callee_function, 1);
        held = 1;
        own_discard_check(own, expr, ctx, held);
        return ctx == CTX_CONSUME ? held : 0;
    }
    if (receiver_kind == OWN_GROUP && expr->text != NULL &&
        strcmp(expr->text, "join") == 0) {
        if (entry >= 0) {
            if (own->items[own->items[entry].root].borrowed &&
                !own->items[entry].borrowed) {
                own_diag(own, expr->span,
                         "task group '%s' is borrowed through "
                         "a reference and cannot be joined "
                         "here; the owner still consumes it "
                         "exactly once",
                         own->items[entry].name);
            } else {
                own_consume_entry(own, entry, expr->span);
            }
        } else {
            own_expr(own, receiver, CTX_CONSUME);
        }
        own_args(own, expr, expr->callee_function, 1);
        return 0;
    }

    /* Channels deep-copy: a task cannot cross one. */
    if (expr->core_method == FREYA_CORE_CHANNEL_SEND) {
        own_expr(own, receiver, CTX_BORROW);
        for (i = 0; i < expr->args.count; i++) {
            FreyaExpr *arg =
                *(FreyaExpr **)freya_vec_get(&expr->args, i);
            if (own_contains(own, arg->type)) {
                own_diag(own, arg->span,
                         "a task or task group cannot cross "
                         "a channel: it names suspended "
                         "execution in one heap");
            }
            own_expr(own, arg, CTX_CONSUME);
        }
        return 0;
    }
    if (expr->core_method == FREYA_CORE_CHANNEL_RECV ||
        expr->core_method == FREYA_CORE_CHANNEL_TRY_RECV ||
        expr->core_method == FREYA_CORE_CHANNEL_CLOSE ||
        expr->core_method == FREYA_CORE_CHANNEL_IS_CLOSED) {
        own_expr(own, receiver, CTX_BORROW);
        own_args(own, expr, expr->callee_function, 1);
        if (own_contains(own, expr->type)) {
            own_diag(own, expr->span,
                     "a task or task group cannot cross a "
                     "channel: it names suspended execution "
                     "in one heap");
        }
        return 0;
    }

    /* Maybe and Result combinators consume the wrapper. */
    if (expr->core_method == FREYA_CORE_OPTION_VALUE_OR ||
        expr->core_method == FREYA_CORE_RESULT_VALUE_OR ||
        expr->core_method == FREYA_CORE_OPTION_MAP ||
        expr->core_method == FREYA_CORE_OPTION_AND_THEN ||
        expr->core_method == FREYA_CORE_RESULT_MAP ||
        expr->core_method == FREYA_CORE_RESULT_AND_THEN) {
        own_expr(own, receiver, CTX_CONSUME);
        own_args(own, expr, expr->callee_function, 1);
        held = own_result_held(own, expr->type);
        own_discard_check(own, expr, ctx, held);
        return ctx == CTX_CONSUME ? held : 0;
    }
    if (expr->core_method == FREYA_CORE_OPTION_IS_SOME ||
        expr->core_method == FREYA_CORE_OPTION_IS_NONE ||
        expr->core_method == FREYA_CORE_RESULT_IS_SUCCESS ||
        expr->core_method == FREYA_CORE_RESULT_IS_FAILURE) {
        own_expr(own, receiver, CTX_BORROW);
        own_args(own, expr, expr->callee_function, 1);
        return 0;
    }

    /* Container core methods. */
    switch (expr->core_method) {
    case FREYA_CORE_ARRAY_PUSH:
    case FREYA_CORE_ARRAY_INSERT: {
        FreyaExpr *value = NULL;
        int arg_held = 0;
        for (i = 0; i < expr->args.count; i++) {
            FreyaExpr *arg =
                *(FreyaExpr **)freya_vec_get(&expr->args, i);
            int is_value =
                expr->core_method == FREYA_CORE_ARRAY_PUSH
                    ? i == 0
                    : i == 1;
            int this_held = own_expr(own, arg, CTX_CONSUME);
            if (is_value) {
                value = arg;
                arg_held = this_held;
            }
        }
        if (own_can_store(own, entry,
                          receiver == NULL ? NULL
                                           : receiver->type,
                          expr->span, arg_held) &&
            entry >= 0 && arg_held != 0) {
            if (expr->core_method == FREYA_CORE_ARRAY_PUSH &&
                own->items[entry].length >= 0 &&
                value != NULL) {
                char suffix[64];
                const char *key;
                snprintf(suffix, sizeof suffix, " AT %d",
                         own->items[entry].length);
                key = own_place_key(own, own->items[entry].name,
                                    suffix);
                own_place(own, own->items[entry].root, entry,
                          key, value->span, value->type,
                          arg_held);
                own_store_delta(own, entry,
                                arg_held < 0 ? 0 : arg_held,
                                arg_held < 0);
            } else {
                if (expr->core_method ==
                    FREYA_CORE_ARRAY_INSERT) {
                    own_invalidate_slots(own, entry);
                }
                own_store_delta(own, entry,
                                arg_held < 0 ? 0 : arg_held,
                                arg_held < 0);
            }
        }
        if (entry >= 0 && own->items[entry].length >= 0) {
            own->items[entry].length++;
        }
        return 0;
    }
    case FREYA_CORE_ARRAY_POP:
    case FREYA_CORE_ARRAY_REMOVE: {
        int can = own_can_remove(
            own, entry, receiver == NULL ? NULL : receiver->type,
            expr->span, "removed");
        for (i = 0; i < expr->args.count; i++) {
            own_expr(own,
                     *(FreyaExpr **)freya_vec_get(&expr->args, i),
                     CTX_CONSUME);
        }
        if (entry >= 0) {
            if (own->items[entry].held > 0 ||
                own->items[entry].held_unknown) {
                held = 1;
                if (can) {
                    own_store_delta(own, entry, -1, 0);
                }
            }
            if (own->items[entry].length > 0) {
                own->items[entry].length--;
            }
            own_invalidate_slots(own, entry);
        } else if (receiver_contains) {
            held = 1;
        }
        own_discard_check(own, expr, ctx, held);
        return ctx == CTX_CONSUME ? held : 0;
    }
    case FREYA_CORE_MAP_INSERT: {
        FreyaExpr *key_expr = expr->args.count > 0
                                  ? *(FreyaExpr **)freya_vec_get(
                                        &expr->args, 0)
                                  : NULL;
        FreyaExpr *value = expr->args.count > 1
                               ? *(FreyaExpr **)freya_vec_get(
                                     &expr->args, 1)
                               : NULL;
        int arg_held = 0;
        int literal_key =
            key_expr != NULL &&
            (key_expr->kind == FREYA_EXPR_STRING ||
             key_expr->kind == FREYA_EXPR_INTEGER);
        if (key_expr != NULL) {
            own_expr(own, key_expr, CTX_CONSUME);
        }
        if (value != NULL) {
            arg_held = own_expr(own, value, CTX_CONSUME);
        }
        if (arg_held != 0 && !literal_key) {
            own_store_reject(own, expr->span,
                             "under a dynamic map key");
        } else if (own_can_store(
                       own, entry,
                       receiver == NULL ? NULL : receiver->type,
                       expr->span, arg_held) &&
                   entry >= 0 && arg_held != 0 && value != NULL) {
            char suffix[192];
            const char *key;
            int slot;
            if (key_expr->kind == FREYA_EXPR_STRING) {
                snprintf(suffix, sizeof suffix, " AT \"%s\"",
                         key_expr->text == NULL
                             ? ""
                             : key_expr->text);
            } else {
                snprintf(suffix, sizeof suffix, " AT %lld",
                         (long long)key_expr->integer_value);
            }
            key = own_place_key(own, own->items[entry].name,
                                suffix);
            slot = own_place_existing(
                own, own->items[entry].root, key);
            if (slot >= 0 && own_entry_live(own, slot)) {
                held = own->items[slot].held_unknown
                           ? -1
                           : own->items[slot].held;
                if (own->items[slot].state == ST_DEFERRED) {
                    own_diag(own, expr->span,
                             "a task or task group stored in "
                             "'%s' is overwritten before its "
                             "DEFER cleanup consumes it",
                             own->items[slot].name);
                    held = 0;
                }
                own->items[slot].held =
                    arg_held < 0 ? 0 : arg_held;
                own->items[slot].held_unknown = arg_held < 0;
                own->items[slot].state = ST_LIVE;
                own_store_delta(
                    own, entry,
                    (arg_held < 0 ? 0 : arg_held) -
                        (held < 0 ? 0 : held),
                    arg_held < 0 || held < 0);
            } else {
                int absent_known =
                    own->items[entry].keys_known ||
                    (own->items[entry].held == 0 &&
                     !own->items[entry].held_unknown);
                slot = own_place(own, own->items[entry].root,
                                 entry, key, value->span,
                                 value->type, arg_held);
                (void)slot;
                if (!absent_known) {
                    held = -1;
                }
                own_store_delta(own, entry,
                                arg_held < 0 ? 0 : arg_held,
                                arg_held < 0 || !absent_known);
                if (own->items[entry].length >= 0) {
                    own->items[entry].length++;
                }
            }
        }
        own_discard_check(own, expr, ctx, held);
        return ctx == CTX_CONSUME ? held : 0;
    }
    case FREYA_CORE_MAP_REMOVE: {
        FreyaExpr *key_expr = expr->args.count > 0
                                  ? *(FreyaExpr **)freya_vec_get(
                                        &expr->args, 0)
                                  : NULL;
        int can = own_can_remove(
            own, entry, receiver == NULL ? NULL : receiver->type,
            expr->span, "removed");
        if (key_expr != NULL) {
            own_expr(own, key_expr, CTX_CONSUME);
        }
        if (entry >= 0 && key_expr != NULL &&
            (key_expr->kind == FREYA_EXPR_STRING ||
             key_expr->kind == FREYA_EXPR_INTEGER)) {
            char suffix[192];
            const char *key;
            int slot;
            if (key_expr->kind == FREYA_EXPR_STRING) {
                snprintf(suffix, sizeof suffix, " AT \"%s\"",
                         key_expr->text == NULL
                             ? ""
                             : key_expr->text);
            } else {
                snprintf(suffix, sizeof suffix, " AT %lld",
                         (long long)key_expr->integer_value);
            }
            key = own_place_key(own, own->items[entry].name,
                                suffix);
            slot = own_place_existing(
                own, own->items[entry].root, key);
            if (slot >= 0 && own_entry_live(own, slot)) {
                held = own->items[slot].held_unknown
                           ? -1
                           : own->items[slot].held;
                if (can) {
                    own->items[slot].held = 0;
                    own->items[slot].held_unknown = 0;
                    own->items[slot].state = ST_CONSUMED;
                    own_store_delta(own, entry,
                                    held < 0 ? 0 : -held, 0);
                }
            } else if (!own->items[entry].keys_known &&
                       (own->items[entry].held > 0 ||
                        own->items[entry].held_unknown)) {
                held = -1;
                if (can) {
                    own_store_delta(own, entry, -1, 0);
                }
            }
            if (own->items[entry].length > 0) {
                own->items[entry].length--;
            }
        } else if (entry >= 0 &&
                   (own->items[entry].held > 0 ||
                    own->items[entry].held_unknown)) {
            held = -1;
            if (can) {
                own_store_delta(own, entry, -1, 0);
            }
            own->items[entry].length = -1;
            own->items[entry].keys_known = 0;
        }
        own_discard_check(own, expr, ctx, held);
        return ctx == CTX_CONSUME ? held : 0;
    }
    case FREYA_CORE_MAP_GET:
    case FREYA_CORE_MAP_GET_OR:
        own_expr(own, receiver, CTX_BORROW);
        own_args(own, expr, expr->callee_function, 1);
        if (own_contains(own, expr->type)) {
            own_diag(own, expr->span,
                     "reading a task or task group with get "
                     "copies it out of the map and cannot be "
                     "tracked; read the element place or "
                     "iterate the map");
        }
        return 0;
    case FREYA_CORE_MAP_VALUES:
    case FREYA_CORE_MAP_ENTRIES:
    case FREYA_CORE_SET_ELEMENTS:
        own_expr(own, receiver, CTX_BORROW);
        own_args(own, expr, expr->callee_function, 1);
        if (receiver_contains) {
            own_diag(own, expr->span,
                     "a snapshot holding a task or task "
                     "group copies the stored tasks and "
                     "cannot be tracked; iterate the "
                     "container instead");
        }
        return 0;
    case FREYA_CORE_SET_ADD: {
        int arg_held = 0;
        for (i = 0; i < expr->args.count; i++) {
            arg_held = own_expr(
                own, *(FreyaExpr **)freya_vec_get(&expr->args, i),
                CTX_CONSUME);
        }
        if (arg_held != 0) {
            own_store_reject(own, expr->span,
                             "in a set with add, where a "
                             "duplicate would discard it");
        }
        return 0;
    }
    case FREYA_CORE_SET_REMOVE:
        own_args(own, expr, expr->callee_function, 1);
        if (entry >= 0 &&
            (own->items[entry].held > 0 ||
             own->items[entry].held_unknown)) {
            own_diag(own, expr->span,
                     "a task or task group stored in '%s' "
                     "is removed without being consumed",
                     own->items[entry].name);
            own_store_delta(own, entry,
                            -own->items[entry].held, 0);
            own->items[entry].held_unknown = 0;
        }
        return 0;
    case FREYA_CORE_COLLECTION_CLEAR:
    case FREYA_CORE_ARRAY_CLEAR:
        own_args(own, expr, expr->callee_function, 1);
        if (entry >= 0 &&
            (own->items[entry].held > 0 ||
             own->items[entry].held_unknown)) {
            if (own_can_remove(
                    own, entry,
                    receiver == NULL ? NULL : receiver->type,
                    expr->span, "cleared")) {
                own_diag(own, expr->span,
                         "a task or task group stored in "
                         "'%s' is removed by clear without "
                         "being consumed",
                         own->items[entry].name);
            }
            own_store_delta(own, entry,
                            -own->items[entry].held, 0);
            own->items[entry].held_unknown = 0;
            own->items[entry].length = 0;
            own_invalidate_slots(own, entry);
            own_root_recheck(own, own->items[entry].root);
        } else if (entry >= 0) {
            own->items[entry].length = 0;
            own_invalidate_slots(own, entry);
        }
        return 0;
    case FREYA_CORE_CONTAINER_CLONE:
    case FREYA_CORE_CONTAINER_SHARE: {
        int receiver_held = 0;
        if (entry >= 0) {
            receiver_held = own->items[entry].held_unknown
                                ? -1
                                : own->items[entry].held;
        } else if (receiver != NULL) {
            receiver_held = own_expr(own, receiver, CTX_CONSUME);
        }
        own_args(own, expr, expr->callee_function, 1);
        if (receiver_contains && receiver_held != 0) {
            own_diag(own, expr->span,
                     "a container holding a task or task "
                     "group cannot be %s: aliases would "
                     "share the obligation; consume each "
                     "stored task from its place",
                     expr->core_method ==
                             FREYA_CORE_CONTAINER_CLONE
                         ? "cloned"
                         : "shared");
        }
        return 0;
    }
    case FREYA_CORE_ARRAY_SORT:
    case FREYA_CORE_ARRAY_REVERSE:
        own_args(own, expr, expr->callee_function, 1);
        if (ctx == CTX_CONSUME && entry >= 0) {
            held = own->items[entry].held_unknown
                       ? -1
                       : own->items[entry].held;
            own_store_delta(own, entry,
                            -own->items[entry].held, 0);
            own->items[entry].held_unknown = 0;
            own_invalidate_slots(own, entry);
            return held;
        }
        if (ctx == CTX_CONSUME && receiver != NULL) {
            return own_expr(own, receiver, CTX_CONSUME);
        }
        return 0;
    case FREYA_CORE_ARRAY_CONTAINS:
    case FREYA_CORE_MAP_CONTAINS:
    case FREYA_CORE_SET_CONTAINS:
        own_expr(own, receiver, CTX_BORROW);
        for (i = 0; i < expr->args.count; i++) {
            own_expr(own,
                     *(FreyaExpr **)freya_vec_get(&expr->args, i),
                     CTX_BORROW);
        }
        return 0;
    case FREYA_CORE_MAP_KEYS:
    case FREYA_CORE_COLLECTION_IS_EMPTY:
    case FREYA_CORE_ARRAY_JOIN:
        own_expr(own, receiver, CTX_BORROW);
        own_args(own, expr, expr->callee_function, 1);
        return 0;
    default:
        break;
    }

    /* Iterator adapters snapshot-copy their source. */
    if (expr->text != NULL && receiver_contains &&
        (strcmp(expr->text, "map") == 0 ||
         strcmp(expr->text, "filter") == 0 ||
         strcmp(expr->text, "take") == 0 ||
         strcmp(expr->text, "skip") == 0 ||
         strcmp(expr->text, "enumerate") == 0 ||
         strcmp(expr->text, "zip") == 0 ||
         strcmp(expr->text, "any") == 0 ||
         strcmp(expr->text, "all") == 0 ||
         strcmp(expr->text, "find") == 0 ||
         strcmp(expr->text, "fold") == 0 ||
         strcmp(expr->text, "reduce") == 0 ||
         strcmp(expr->text, "count") == 0 ||
         strcmp(expr->text, "sum") == 0)) {
        own_expr(own, receiver, CTX_BORROW);
        own_args(own, expr, expr->callee_function, 1);
        own_diag(own, expr->span,
                 "an iterator adapter over a container "
                 "holding a task or task group copies the "
                 "stored tasks and cannot be tracked; "
                 "iterate the container with FOR instead");
        return 0;
    }
    if (expr->text != NULL &&
        strcmp(expr->text, "for_each") == 0 &&
        receiver_contains) {
        /* The closure parameter is consumed exactly once
           per element inside the closure, which the lambda
           pass enforces; the container is drained. */
        own_args(own, expr, expr->callee_function, 1);
        if (entry >= 0) {
            own_store_delta(own, entry,
                            -own->items[entry].held, 0);
            own->items[entry].held_unknown = 0;
            own_invalidate_slots(own, entry);
            own_root_recheck(own, own->items[entry].root);
        } else {
            own_expr(own, receiver, CTX_CONSUME);
        }
        return 0;
    }
    if (expr->text != NULL &&
        strcmp(expr->text, "collect") == 0) {
        own_expr(own, receiver, CTX_BORROW);
        own_args(own, expr, expr->callee_function, 1);
        held = own_result_held(own, expr->type);
        own_discard_check(own, expr, ctx, held);
        return ctx == CTX_CONSUME ? held : 0;
    }

    /* Ordinary method: a holder receiver borrows (consuming
       or storing through SELF inside the method is rejected
       there), a direct task or group receiver follows its
       SELF mode. */
    if (entry >= 0 && own->items[entry].kind == OWN_HOLDER) {
        own_borrow_check(own, entry, expr->span);
    } else if (entry >= 0 &&
               expr->callee_function != NULL &&
               expr->callee_function->params.count > 0 &&
               ((FreyaParam *)freya_vec_get(
                    &expr->callee_function->params, 0))
                   ->is_reference) {
        own_borrow_check(own, entry, expr->span);
    } else if (entry >= 0 && receiver_contains) {
        own_consume_entry(own, entry, expr->span);
    } else if (receiver != NULL &&
               receiver->kind != FREYA_EXPR_NAME) {
        own_expr(own, receiver,
                 receiver_contains ? CTX_CONSUME : CTX_BORROW);
    }
    if (expr->is_reference_result &&
        own_contains(own, expr->type) && ctx == CTX_CONSUME) {
        own_diag(own, expr->span,
                 "a task or task group returned by "
                 "reference cannot be consumed here: the "
                 "owner cannot be tracked; return it by "
                 "value to transfer it");
    }
    own_args(own, expr, expr->callee_function, 1);
    held = own_result_held(own, expr->type);
    own_discard_check(own, expr, ctx, held);
    return ctx == CTX_CONSUME ? held : 0;
}

static int own_block(Own *own, const FreyaVec *body) {
    size_t mark = own->count;
    size_t i;
    int exits = EXIT_FALL;
    own->depth++;
    for (i = 0; i < body->count; i++) {
        exits = own_stmt(
            own, *(FreyaStmt **)freya_vec_get(body, i));
        if (!(exits & EXIT_FALL)) {
            break;
        }
    }
    if (exits & EXIT_FALL) {
        for (i = mark; i < own->count; i++) {
            own_report_unconsumed(own, (int)i, "at scope exit");
        }
    }
    /* DEFER cleanups registered in this block run on every
       exit from it: deferred consumption becomes definite. */
    for (i = 0; i < own->count; i++) {
        OwnBinding *entry = &own->items[i];
        if (entry->kind != 0 && entry->state == ST_DEFERRED &&
            entry->defer_depth == own->depth) {
            entry->state = ST_CONSUMED;
            entry->held = 0;
            entry->defer_depth = -1;
            if (entry->parent >= 0) {
                own_adjust_held(own, entry->parent, -1, 0);
            }
            if (entry->root >= 0 && entry->root != (int)i &&
                entry->root != entry->parent) {
                own_adjust_held(own, entry->root, -1, 0);
                own_root_recheck(own, entry->root);
            }
        }
    }
    own->count = mark;
    own->depth--;
    return exits;
}

/* An iteration that can fall through after consuming an
   outer binding would consume it again on the next
   iteration, and zero iterations would leave it live. */
static void own_loop_fallthrough_check(Own *own,
                                       const OwnSnapshot *entry,
                                       FreyaSpan span) {
    size_t i;
    for (i = 0; i < entry->count; i++) {
        if (entry->entries[i].state == ST_LIVE &&
            (own->items[i].state == ST_LOOP_CONSUMED ||
             own->items[i].state == ST_MAYBE ||
             own->items[i].state == ST_CONSUMED) &&
            own->items[i].kind != OWN_HOLDER &&
            !own->items[i].reported) {
            own->items[i].reported = 1;
            own_diag(own, span,
                     "%s '%s' is consumed inside a loop, "
                     "which may run zero or many times; "
                     "consume it outside the loop",
                     own_kind_name(own->items[i].kind),
                     own->items[i].name);
        }
    }
}

static int own_loop_body(Own *own, FreyaStmt *stmt,
                         FreyaExpr *condition) {
    OwnSnapshot entry = own_snapshot(own);
    int saved_base = own->loop_base_depth;
    int exits;
    own->loop_depth++;
    own->loop_base_depth = own->depth;
    if (condition != NULL) {
        own_expr(own, condition, CTX_DISCARD);
    }
    exits = own_block(own, &stmt->body);
    if (exits & EXIT_FALL) {
        own_loop_fallthrough_check(own, &entry, stmt->span);
    }
    own->loop_depth--;
    own->loop_base_depth = saved_base;
    {
        OwnSnapshot falls[2];
        falls[0] = entry;
        falls[1] = own_snapshot(own);
        own_merge(own, falls, 2, entry.count);
    }
    return EXIT_FALL | (exits & EXIT_RETURN);
}

static void own_report_scope(Own *own, const char *where,
                             int min_depth) {
    size_t i;
    for (i = 0; i < own->count; i++) {
        if (own->items[i].depth > min_depth) {
            own_report_unconsumed(own, (int)i, where);
        }
    }
}

static int own_stmt(Own *own, FreyaStmt *stmt) {
    size_t i;
    switch (stmt->kind) {
    case FREYA_STMT_VARIABLE: {
        if (stmt->bindings.count > 0) {
            int tuple_literal =
                stmt->expr != NULL &&
                stmt->expr->kind == FREYA_EXPR_TUPLE;
            int init_place = own_receiver_entry(own, stmt->expr);
            int *helds = (int *)freya_arena_alloc(
                own->checker->arena,
                (stmt->bindings.count == 0
                     ? 1
                     : stmt->bindings.count) *
                    sizeof(int));
            if (tuple_literal) {
                for (i = 0; i < stmt->expr->args.count &&
                            i < stmt->bindings.count;
                     i++) {
                    helds[i] = own_expr(
                        own,
                        *(FreyaExpr **)freya_vec_get(
                            &stmt->expr->args, i),
                        CTX_CONSUME);
                }
            } else {
                own_expr(own, stmt->expr, CTX_CONSUME);
                for (i = 0; i < stmt->bindings.count; i++) {
                    helds[i] = -2;
                }
            }
            for (i = 0; i < stmt->bindings.count; i++) {
                FreyaBinding *binding = (FreyaBinding *)
                    freya_vec_get(&stmt->bindings, i);
                int kind = own_entry_kind(own, binding->type);
                int index;
                if (kind == 0) {
                    continue;
                }
                if (binding->name == NULL) {
                    own_diag(own, binding->span,
                             "a %s value is discarded by a "
                             "destructuring binding; bind it "
                             "and consume it",
                             kind == OWN_HOLDER
                                 ? "task-holding"
                                 : own_kind_name(kind));
                    continue;
                }
                if (binding->is_reference) {
                    int slot = -1;
                    if (init_place >= 0) {
                        char suffix[64];
                        snprintf(suffix, sizeof suffix, ".%zu",
                                 i);
                        slot = own_resolve_place_key(
                            own, init_place,
                            own->items[init_place].name, suffix,
                            binding->span, binding->type);
                    }
                    index = own_push(own, binding->name,
                                     binding->span, OWN_ALIAS,
                                     binding->type);
                    if (index >= 0) {
                        own->items[index].report_exit = 0;
                        if (slot >= 0) {
                            own->items[index].owner = slot;
                            own->items[index].root =
                                own->items[slot].root;
                        } else {
                            int borrowed = own_push(
                                own, binding->name,
                                binding->span, kind,
                                binding->type);
                            if (borrowed >= 0) {
                                own->items[borrowed].borrowed = 1;
                                own->items[borrowed]
                                    .report_exit = 0;
                                own->items[index].owner = borrowed;
                            }
                        }
                    }
                    continue;
                }
                index = own_push(own, binding->name,
                                 binding->span, kind,
                                 binding->type);
                if (index >= 0) {
                    int held = helds[i];
                    if (held == -2) {
                        held = own_fresh_held(own, binding->type);
                    }
                    if (kind == OWN_HOLDER) {
                        if (held < 0) {
                            own->items[index].held_unknown = 1;
                        } else {
                            own->items[index].held = held;
                        }
                    }
                }
            }
            return EXIT_FALL;
        }
        if (stmt->is_reference) {
            int kind = own_entry_kind(own, stmt->declared);
            int place = own_receiver_entry(own, stmt->expr);
            if (kind == 0) {
                own_expr(own, stmt->expr, CTX_BORROW);
                return EXIT_FALL;
            }
            if (place >= 0) {
                int index;
                own_borrow_check(own, place, stmt->span);
                index = own_push(own, stmt->name,
                                 stmt->name_span, OWN_ALIAS,
                                 stmt->declared);
                if (index >= 0) {
                    own->items[index].report_exit = 0;
                    own->items[index].owner = place;
                    own->items[index].root =
                        own->items[place].root;
                }
                return EXIT_FALL;
            }
            if (stmt->expr != NULL &&
                stmt->expr->kind == FREYA_EXPR_INDEX) {
                int container =
                    own_receiver_entry(own, stmt->expr->left);
                int index;
                own_expr(own, stmt->expr->right, CTX_CONSUME);
                if (container >= 0) {
                    if (own->items[container].held == 0 &&
                        !own->items[container].held_unknown) {
                        own_diag(own, stmt->span,
                                 "a task or task group stored "
                                 "in '%s' is used after it was "
                                 "consumed",
                                 own->items[container].name);
                    }
                    index = own_push(own, stmt->name,
                                     stmt->name_span, kind,
                                     stmt->declared);
                    if (index >= 0) {
                        own->items[index].is_place = 1;
                        own->items[index].report_exit = 0;
                        own->items[index].root =
                            own->items[container].root;
                        own->items[index].parent = container;
                        if (kind == OWN_HOLDER) {
                            own->items[index].held_unknown = 1;
                        }
                    }
                    return EXIT_FALL;
                }
            }
            if (stmt->expr != NULL &&
                stmt->expr->is_reference_result) {
                own_diag(own, stmt->span,
                         "a task or task group returned by "
                         "reference cannot be aliased here: "
                         "the owner cannot be tracked; return "
                         "it by value to transfer it");
                own_expr(own, stmt->expr, CTX_BORROW);
                return EXIT_FALL;
            }
            {
                int held = own_expr(own, stmt->expr, CTX_CONSUME);
                int index = own_push(own, stmt->name,
                                     stmt->name_span, kind,
                                     stmt->declared);
                if (index >= 0 && kind == OWN_HOLDER) {
                    if (held < 0) {
                        own->items[index].held_unknown = 1;
                    } else {
                        own->items[index].held = held;
                    }
                }
            }
            return EXIT_FALL;
        }
        {
            int kind = own_entry_kind(own, stmt->declared);
            int source = own_receiver_entry(own, stmt->expr);
            const char *source_key =
                source >= 0 ? own->items[source].name : NULL;
            int source_root =
                source >= 0 ? own->items[source].root : -1;
            int source_length =
                source >= 0 ? own->items[source].length : -1;
            int source_keys =
                source >= 0 ? own->items[source].keys_known : 0;
            int held;
            own->transferring = source >= 0;
            held = own_expr(own, stmt->expr, CTX_CONSUME);
            own->transferring = 0;
            int index = own_push(own, stmt->name,
                                 stmt->name_span, kind,
                                 stmt->declared);
            if (index >= 0) {
                if (kind == OWN_HOLDER) {
                    if (held < 0) {
                        own->items[index].held_unknown = 1;
                    } else {
                        own->items[index].held = held;
                    }
                    if (stmt->declared != NULL &&
                        stmt->declared->is_shared) {
                        own->items[index].borrowed = 1;
                        own->items[index].report_exit = 0;
                    }
                    if (stmt->expr != NULL &&
                        (stmt->expr->kind ==
                             FREYA_EXPR_ARRAY_LITERAL ||
                         stmt->expr->kind == FREYA_EXPR_TUPLE)) {
                        own->items[index].length =
                            (int)stmt->expr->args.count;
                    } else if (stmt->expr != NULL &&
                               stmt->expr->kind ==
                                   FREYA_EXPR_COLLECTION_LITERAL) {
                        own->items[index].length =
                            stmt->declared != NULL &&
                                    stmt->declared->kind ==
                                        FREYA_TYPE_MAP
                                ? (int)(stmt->expr->args.count / 2)
                                : (int)stmt->expr->args.count;
                        own->items[index].keys_known = 1;
                    } else if (source >= 0) {
                        own->items[index].length = source_length;
                        own->items[index].keys_known = source_keys;
                    }
                    if (source >= 0 && source_key != NULL &&
                        stmt->name != NULL &&
                        strcmp(source_key, stmt->name) != 0) {
                        own_transfer_places(
                            own, source_root, index, source_key,
                            stmt->name);
                    } else {
                        own_bind_places(own, index, stmt->name,
                                        stmt->expr, NULL, 0);
                    }
                }
            }
            return EXIT_FALL;
        }
    }
    case FREYA_STMT_ASSIGN: {
        int raw = -1;
        if (stmt->target != NULL &&
            stmt->target->kind == FREYA_EXPR_NAME) {
            raw = own_lookup_raw(own, stmt->target->text);
        }
        if (stmt->is_compound) {
            own_expr(own, stmt->target, CTX_BORROW);
            own_expr(own, stmt->expr, CTX_CONSUME);
            return EXIT_FALL;
        }
        if (raw >= 0 && own->items[raw].kind == OWN_ALIAS) {
            int place = own_receiver_entry(own, stmt->expr);
            if (place >= 0) {
                own_borrow_check(own, place, stmt->span);
                own->items[raw].owner = place;
                own->items[raw].root = own->items[place].root;
            } else {
                if (stmt->expr != NULL &&
                    own_contains(own, stmt->expr->type)) {
                    own_diag(own, stmt->span,
                             "a reference alias cannot rebind "
                             "to an untracked task or task "
                             "group place");
                }
                own_expr(own, stmt->expr, CTX_BORROW);
            }
            return EXIT_FALL;
        }
        if (raw >= 0) {
            int source = own_receiver_entry(own, stmt->expr);
            const char *source_key =
                source >= 0 ? own->items[source].name : NULL;
            int source_root =
                source >= 0 ? own->items[source].root : -1;
            int held;
            own->transferring = source >= 0;
            held = own_expr(own, stmt->expr, CTX_CONSUME);
            own->transferring = 0;
            OwnBinding *entry = &own->items[raw];
            int kind = stmt->expr == NULL
                           ? 0
                           : own_entry_kind(own, stmt->expr->type);
            if (own_entry_live(own, raw) && !entry->reported) {
                if (entry->kind == OWN_HOLDER) {
                    own_diag(own, stmt->span,
                             "a task or task group stored in "
                             "'%s' is overwritten before it is "
                             "consumed",
                             entry->name);
                } else if (entry->state == ST_DEFERRED) {
                    own_diag(own, stmt->span,
                             "%s '%s' is overwritten before "
                             "its DEFER cleanup consumes it",
                             own_kind_name(entry->kind),
                             entry->name);
                } else {
                    own_diag(own, stmt->span,
                             "%s '%s' is overwritten before "
                             "it is consumed",
                             own_kind_name(entry->kind),
                             entry->name);
                }
            }
            for (i = 0; i < own->count; i++) {
                if (own->items[i].is_place &&
                    own->items[i].root == raw) {
                    own->items[i].kind = 0;
                }
            }
            if (kind == 0) {
                entry->kind = 0;
                entry->held = 0;
                entry->held_unknown = 0;
                return EXIT_FALL;
            }
            entry->kind = kind;
            entry->type = stmt->expr->type;
            entry->state = ST_LIVE;
            entry->reported = 0;
            entry->defer_depth = -1;
            entry->span = stmt->name_span.line != 0
                              ? stmt->name_span
                              : stmt->span;
            if (kind == OWN_HOLDER) {
                entry->held = held < 0 ? 0 : held;
                entry->held_unknown = held < 0;
                entry->length = -1;
                entry->keys_known = 0;
                if (stmt->expr->kind ==
                        FREYA_EXPR_ARRAY_LITERAL ||
                    stmt->expr->kind == FREYA_EXPR_TUPLE) {
                    entry->length = (int)stmt->expr->args.count;
                } else if (stmt->expr->kind ==
                           FREYA_EXPR_COLLECTION_LITERAL) {
                    entry->length =
                        stmt->expr->type != NULL &&
                                stmt->expr->type->kind ==
                                    FREYA_TYPE_MAP
                            ? (int)(stmt->expr->args.count / 2)
                            : (int)stmt->expr->args.count;
                    entry->keys_known = 1;
                }
                if (source >= 0 && source_key != NULL &&
                    strcmp(source_key, entry->name) != 0) {
                    own_transfer_places(own, source_root, raw,
                                        source_key, entry->name);
                } else {
                    own_bind_places(own, raw, entry->name,
                                    stmt->expr, NULL, 0);
                }
            } else {
                entry->held = 1;
                entry->held_unknown = 0;
            }
            return EXIT_FALL;
        }
        if (stmt->target != NULL &&
            (stmt->target->kind == FREYA_EXPR_FIELD ||
             stmt->target->kind == FREYA_EXPR_INDEX)) {
            int dynamic_index =
                stmt->target->kind == FREYA_EXPR_INDEX &&
                stmt->target->right != NULL &&
                stmt->target->right->kind !=
                    FREYA_EXPR_INTEGER &&
                stmt->target->right->kind != FREYA_EXPR_STRING;
            int place = dynamic_index
                            ? -1
                            : own_receiver_entry(own,
                                                 stmt->target);
            int container =
                own_receiver_entry(own, stmt->target->left);
            int source = own_receiver_entry(own, stmt->expr);
            const char *source_key =
                source >= 0 ? own->items[source].name : NULL;
            int source_root =
                source >= 0 ? own->items[source].root : -1;
            int held;
            if (stmt->target->kind == FREYA_EXPR_INDEX) {
                own_expr(own, stmt->target->right, CTX_CONSUME);
            }
            own->transferring = source >= 0;
            held = own_expr(own, stmt->expr, CTX_CONSUME);
            own->transferring = 0;
            if (dynamic_index) {
                if (held != 0) {
                    own_store_reject(
                        own, stmt->span,
                        "through a dynamic index");
                } else if (container >= 0 &&
                           own_entry_live(own, container) &&
                           stmt->expr != NULL &&
                           own_contains(own, stmt->expr->type)) {
                    own_diag(own, stmt->span,
                             "a task or task group stored in "
                             "'%s' is overwritten through a "
                             "dynamic index before it is "
                             "consumed",
                             own->items[container].name);
                }
                return EXIT_FALL;
            }
            if (place < 0) {
                if (held != 0) {
                    own_store_reject(
                        own, stmt->span,
                        "in an untracked field or element");
                }
                return EXIT_FALL;
            }
            if (held != 0 &&
                !own_can_store(
                    own, place,
                    stmt->target->left == NULL
                        ? NULL
                        : stmt->target->left->type,
                    stmt->span, held)) {
                return EXIT_FALL;
            }
            {
                OwnBinding *entry = &own->items[place];
                int old_held = entry->held;
                int old_unknown = entry->held_unknown;
                if (own_entry_live(own, place) &&
                    !entry->reported) {
                    if (entry->state == ST_DEFERRED) {
                        own_diag(own, stmt->span,
                                 "a task or task group stored "
                                 "in '%s' is overwritten "
                                 "before its DEFER cleanup "
                                 "consumes it",
                                 entry->name);
                    } else {
                        own_diag(own, stmt->span,
                                 "a task or task group stored "
                                 "in '%s' is overwritten "
                                 "before it is consumed",
                                 entry->name);
                    }
                }
                entry->kind = own_entry_kind(
                    own, stmt->expr == NULL ? NULL
                                            : stmt->expr->type);
                if (entry->kind == 0) {
                    entry->kind = OWN_HOLDER;
                }
                entry->type = stmt->expr == NULL
                                  ? entry->type
                                  : stmt->expr->type;
                entry->state = ST_LIVE;
                entry->reported = 0;
                entry->defer_depth = -1;
                entry->held = held < 0 ? 0 : held;
                entry->held_unknown = held < 0;
                if (entry->parent >= 0) {
                    own_adjust_held(
                        own, entry->parent,
                        (held < 0 ? 0 : held) - old_held,
                        held < 0 || old_unknown);
                }
                if (entry->root >= 0 && entry->root != place &&
                    entry->root != entry->parent) {
                    own_adjust_held(
                        own, entry->root,
                        (held < 0 ? 0 : held) - old_held,
                        held < 0 || old_unknown);
                }
                if (source >= 0 && source_key != NULL &&
                    own_entry_kind(own, stmt->expr->type) ==
                        OWN_HOLDER) {
                    own_transfer_places(own, source_root,
                                        entry->root, source_key,
                                        entry->name);
                } else if (own_entry_kind(
                               own, stmt->expr == NULL
                                        ? NULL
                                        : stmt->expr->type) ==
                           OWN_HOLDER) {
                    own_bind_places(own, entry->root,
                                    entry->name, stmt->expr,
                                    NULL, 0);
                }
            }
            return EXIT_FALL;
        }
        {
            int held = own_expr(own, stmt->expr, CTX_CONSUME);
            own_expr(own, stmt->target, CTX_BORROW);
            if (held != 0) {
                own_store_reject(own, stmt->span,
                                 "in an untracked place");
            }
            return EXIT_FALL;
        }
    }
    case FREYA_STMT_EXPR:
        own_expr(own, stmt->expr, CTX_DISCARD);
        if (stmt->expr != NULL &&
            stmt->expr->kind == FREYA_EXPR_CALL &&
            (stmt->expr->std_id == FREYA_STD_EXIT ||
             (stmt->expr->left != NULL &&
              stmt->expr->left->kind == FREYA_EXPR_NAME &&
              stmt->expr->left->text != NULL &&
              strcmp(stmt->expr->left->text, "panic") == 0 &&
              stmt->expr->module_alias == NULL))) {
            own_report_scope(own, "before this exit", -1);
            return EXIT_RETURN;
        }
        return EXIT_FALL;
    case FREYA_STMT_IF: {
        OwnSnapshot entry = own_snapshot(own);
        OwnSnapshot *falls = (OwnSnapshot *)freya_arena_alloc(
            own->checker->arena,
            (stmt->branches.count + 1) * sizeof(OwnSnapshot));
        size_t fall_count = 0;
        int has_else = 0;
        int exits = 0;
        {
            OwnSnapshot state = entry;
            for (i = 0; i < stmt->branches.count; i++) {
                FreyaBranch *branch = (FreyaBranch *)freya_vec_get(
                    &stmt->branches, i);
                int branch_exits;
                own_restore(own, &state);
                if (branch->condition != NULL) {
                    own_expr(own, branch->condition, CTX_DISCARD);
                    state = own_snapshot(own);
                } else {
                    has_else = 1;
                }
                branch_exits = own_block(own, &branch->body);
                if (branch_exits & EXIT_FALL) {
                    own->count = entry.count;
                    falls[fall_count++] = own_snapshot(own);
                }
                exits |= branch_exits;
            }
            if (!has_else) {
                falls[fall_count++] = state;
                exits |= EXIT_FALL;
            }
        }
        if (fall_count > 0) {
            own_merge(own, falls, fall_count, entry.count);
        } else {
            own_restore(own, &entry);
        }
        return exits;
    }
    case FREYA_STMT_WHILE:
        return own_loop_body(own, stmt, stmt->expr);
    case FREYA_STMT_FOR: {
        OwnSnapshot entry;
        int saved_base;
        int exits;
        int iterable = own_receiver_entry(own, stmt->expr);
        int iterable_held = 0;
        int binding = -1;
        int binding_kind = own_entry_kind(own, stmt->declared);
        int shared_iterable =
            stmt->expr != NULL && stmt->expr->type != NULL &&
            stmt->expr->type->is_shared;
        int borrowed_iterable =
            iterable >= 0 &&
            (own->items[iterable].borrowed ||
             own->items[own->items[iterable].root].borrowed);
        if (iterable >= 0) {
            iterable_held = own->items[iterable].held_unknown
                                ? -1
                                : own->items[iterable].held;
        } else {
            iterable_held = own_expr(own, stmt->expr, CTX_CONSUME);
        }
        own_expr(own, stmt->range_end, CTX_CONSUME);
        if (binding_kind != 0 && shared_iterable &&
            !stmt->is_reference) {
            own_diag(own, stmt->span,
                     "a task or task group cannot be "
                     "consumed by iterating a SHARED "
                     "container: aliases share the "
                     "obligation");
        }
        if (binding_kind != 0 && borrowed_iterable &&
            !stmt->is_reference) {
            own_diag(own, stmt->span,
                     "a task or task group cannot be "
                     "consumed by iterating a borrowed "
                     "container: the owner still consumes "
                     "each stored task exactly once");
        }
        entry = own_snapshot(own);
        saved_base = own->loop_base_depth;
        own->loop_depth++;
        own->loop_base_depth = own->depth;
        own->depth++;
        if (binding_kind != 0) {
            if (stmt->is_reference) {
                binding = own_push(own, stmt->name,
                                   stmt->name_span, binding_kind,
                                   stmt->declared);
                if (binding >= 0) {
                    own->items[binding].is_place = 1;
                    own->items[binding].report_exit = 0;
                    own->items[binding].parent = iterable;
                    own->items[binding].root =
                        iterable >= 0
                            ? own->items[iterable].root
                            : binding;
                    if (binding_kind == OWN_HOLDER) {
                        own->items[binding].held_unknown = 1;
                    }
                    if (shared_iterable || borrowed_iterable) {
                        own->items[binding].borrowed = 1;
                    }
                }
            } else {
                binding = own_push(own, stmt->name,
                                   stmt->name_span, binding_kind,
                                   stmt->declared);
                if (binding >= 0 &&
                    binding_kind == OWN_HOLDER) {
                    int held =
                        own_fresh_held(own, stmt->declared);
                    if (held < 0) {
                        own->items[binding].held_unknown = 1;
                    } else {
                        own->items[binding].held = held;
                    }
                }
            }
        }
        exits = own_block(own, &stmt->body);
        if ((exits & (EXIT_FALL | EXIT_CONTINUE)) &&
            binding >= 0 && !stmt->is_reference) {
            own_report_unconsumed(
                own, binding, "at the end of this loop iteration");
        }
        {
            int binding_consumed =
                binding < 0 ||
                own->items[binding].state == ST_CONSUMED ||
                own->items[binding].state == ST_DEFERRED ||
                (binding_kind == OWN_HOLDER &&
                 own->items[binding].held == 0 &&
                 !own->items[binding].held_unknown);
            own->count = entry.count;
            if (exits & EXIT_FALL) {
                own_loop_fallthrough_check(own, &entry,
                                           stmt->span);
            }
            own->depth--;
            own->loop_depth--;
            own->loop_base_depth = saved_base;
            {
                OwnSnapshot falls[2];
                OwnBinding cleared;
                int have_cleared = 0;
                memset(&cleared, 0, sizeof cleared);
                falls[0] = entry;
                falls[1] = own_snapshot(own);
                if (iterable >= 0 && binding_kind != 0 &&
                    binding_consumed &&
                    !(exits & EXIT_BREAK) &&
                    !shared_iterable && !borrowed_iterable) {
                    cleared = own->items[iterable];
                    cleared.held = 0;
                    cleared.held_unknown = 0;
                    cleared.state = ST_LIVE;
                    have_cleared = 1;
                }
                own_merge(own, falls, 2, entry.count);
                if (have_cleared) {
                    int root = own->items[iterable].root;
                    own->items[iterable] = cleared;
                    own_invalidate_slots(own, iterable);
                    if (root >= 0 && root != iterable) {
                        own_root_recheck(own, root);
                    }
                } else if (iterable >= 0 &&
                           binding_kind != 0 &&
                           (exits & EXIT_BREAK) &&
                           iterable_held != 0) {
                    own->items[iterable].held_unknown = 1;
                    own->items[iterable].length = -1;
                }
                if (iterable < 0 && iterable_held != 0 &&
                    binding_kind != 0 &&
                    ((exits & EXIT_BREAK) || !binding_consumed)) {
                    own_diag(own, stmt->span,
                             "a task or task group stored in "
                             "the iterated value is not "
                             "consumed before this loop exits");
                }
            }
        }
        return EXIT_FALL | (exits & EXIT_RETURN);
    }
    case FREYA_STMT_BREAK:
    case FREYA_STMT_CONTINUE:
        for (i = 0; i < own->count; i++) {
            if (stmt->kind == FREYA_STMT_CONTINUE &&
                own->items[i].depth <= own->loop_base_depth &&
                own->items[i].state == ST_LOOP_CONSUMED &&
                !own->items[i].reported) {
                own->items[i].reported = 1;
                own_diag(own, stmt->span,
                         "%s '%s' is consumed inside a loop "
                         "before this continue, so the next "
                         "iteration would consume it again",
                         own_kind_name(own->items[i].kind),
                         own->items[i].name);
            }
            if (own->items[i].depth > own->loop_base_depth) {
                own_report_unconsumed(
                    own, (int)i,
                    stmt->kind == FREYA_STMT_BREAK
                        ? "before this break"
                        : "before this continue");
            }
        }
        return stmt->kind == FREYA_STMT_BREAK ? EXIT_BREAK
                                              : EXIT_CONTINUE;
    case FREYA_STMT_RETURN:
        own_expr(own, stmt->expr, CTX_CONSUME);
        own_report_scope(own, "before this return", -1);
        return EXIT_RETURN;
    case FREYA_STMT_YIELD:
        own_expr(own, stmt->expr, CTX_CONSUME);
        return EXIT_FALL;
    case FREYA_STMT_MATCH:
        return own_match_arms(own, stmt->expr, &stmt->arms,
                              CTX_DISCARD, 0, NULL);
    case FREYA_STMT_DEFER: {
        FreyaFunction *cleanup =
            stmt->expr == NULL ? NULL : stmt->expr->lambda;
        if (cleanup != NULL && cleanup->body.count == 1) {
            FreyaStmt *body = *(FreyaStmt **)freya_vec_get(
                &cleanup->body, 0);
            own->in_defer++;
            own_expr(own, body->expr, CTX_DISCARD);
            own->in_defer--;
        } else {
            own_expr(own, stmt->expr, CTX_DISCARD);
        }
        return EXIT_FALL;
    }
    case FREYA_STMT_USING: {
        size_t mark;
        int exits;
        int held = own_expr(own, stmt->expr, CTX_CONSUME);
        int kind = own_entry_kind(own, stmt->declared);
        mark = own->count;
        if (!stmt->is_reference && kind != 0) {
            int index = own_push(own, stmt->name,
                                 stmt->name_span, kind,
                                 stmt->declared);
            if (index >= 0 && kind == OWN_HOLDER) {
                if (held < 0) {
                    own->items[index].held_unknown = 1;
                } else {
                    own->items[index].held = held;
                }
            }
        }
        exits = own_block(own, &stmt->body);
        if (exits & EXIT_FALL) {
            for (i = mark; i < own->count; i++) {
                own_report_unconsumed(own, (int)i,
                                      "at the end of this "
                                      "using block");
            }
        }
        own->count = mark;
        return exits;
    }
    case FREYA_STMT_SELECT: {
        OwnSnapshot entry;
        OwnSnapshot *falls;
        size_t fall_count = 0;
        int exits = 0;
        entry = own_snapshot(own);
        falls = (OwnSnapshot *)freya_arena_alloc(
            own->checker->arena,
            (stmt->select_arms.count == 0
                 ? 1
                 : stmt->select_arms.count) *
                sizeof(OwnSnapshot));
        for (i = 0; i < stmt->select_arms.count; i++) {
            FreyaSelectArm *arm = (FreyaSelectArm *)freya_vec_get(
                &stmt->select_arms, i);
            size_t mark;
            int arm_exits;
            own_restore(own, &entry);
            own_expr(own, arm->channel, CTX_BORROW);
            if (arm->value != NULL &&
                own_contains(own, arm->value->type)) {
                own_diag(own, arm->value->span,
                         "a task or task group cannot cross "
                         "a channel: it names suspended "
                         "execution in one heap");
            }
            own_expr(own, arm->value, CTX_CONSUME);
            own->depth++;
            mark = own->count;
            if (!arm->binding_is_reference) {
                int kind =
                    own_entry_kind(own, arm->binding_type);
                int index = own_push(own, arm->binding,
                                     arm->binding_span, kind,
                                     arm->binding_type);
                if (index >= 0 && kind == OWN_HOLDER) {
                    own->items[index].held_unknown = 1;
                }
            }
            arm_exits = own_block(own, &arm->body);
            if (arm_exits & EXIT_FALL) {
                size_t j;
                for (j = mark; j < own->count; j++) {
                    own_report_unconsumed(
                        own, (int)j, "in this select arm");
                }
                own->count = entry.count;
                falls[fall_count++] = own_snapshot(own);
            }
            exits |= arm_exits;
            own->depth--;
        }
        if (fall_count > 0) {
            own_merge(own, falls, fall_count, entry.count);
        } else {
            own_restore(own, &entry);
        }
        return exits;
    }
    case FREYA_STMT_DO_NOTHING:
    default:
        return EXIT_FALL;
    }
}

static void own_params(Own *own, const FreyaFunction *function) {
    size_t i;
    for (i = 0; i < function->params.count; i++) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&function->params, i);
        int kind = own_entry_kind(own, param->type);
        int index;
        if (param->is_variadic && kind != 0) {
            kind = OWN_HOLDER;
        }
        if (kind == 0) {
            continue;
        }
        index = own_push(own, param->name, param->span, kind,
                         param->type);
        if (index < 0) {
            continue;
        }
        if (strcmp(param->name, "SELF") == 0) {
            own->items[index].report_exit = 0;
            if (own->is_constructor) {
                own->items[index].held = 0;
                own->items[index].held_unknown = 0;
            } else {
                own->items[index].borrowed = 1;
                if (kind == OWN_HOLDER) {
                    own->items[index].held_unknown = 1;
                }
            }
            continue;
        }
        if (param->is_reference) {
            own->items[index].borrowed = 1;
            own->items[index].report_exit = 0;
        }
        if (kind == OWN_HOLDER) {
            int held = param->is_variadic
                           ? -1
                           : own_fresh_held(own, param->type);
            if (held < 0) {
                own->items[index].held_unknown = 1;
            } else {
                own->items[index].held = held;
            }
        }
    }
}

void freya_checker_check_ownership(FreyaChecker *checker,
                                   const FreyaFunction *function) {
    Own own;
    int exits;
    size_t i;
    memset(&own, 0, sizeof own);
    own.checker = checker;
    own.is_constructor = function->is_constructor;
    own_params(&own, function);
    exits = own_block(&own, &function->body);
    if (exits & EXIT_FALL) {
        for (i = 0; i < own.count; i++) {
            own_report_unconsumed(&own, (int)i, "at scope exit");
        }
    }
    free(own.items);
}

void freya_checker_check_ownership_lambda(
    FreyaChecker *checker, const FreyaExpr *expr) {
    Own own;
    const FreyaFunction *function = expr->lambda;
    int exits;
    size_t i;
    int is_defer = function->name != NULL &&
                   strcmp(function->name, "<defer>") == 0;
    if (is_defer) {
        /* The DEFER statement analyzes the cleanup body
           against the enclosing entries, where consumption
           is deferred to scope exit. Analyzing the
           synthesized lambda again here, with its captures
           absent, would invent drops of the other tasks
           stored beside the consumed place. */
        return;
    }
    memset(&own, 0, sizeof own);
    own.checker = checker;
    {
        for (i = 0; i < expr->captures.count; i++) {
            FreyaCapture *capture =
                (FreyaCapture *)freya_vec_get(&expr->captures, i);
            int kind = own_entry_kind(&own, capture->type);
            int index;
            if (kind == 0 ||
                strcmp(capture->name, "SELF") == 0) {
                continue;
            }
            index = own_push(&own, capture->name, expr->span,
                             kind, capture->type);
            if (index < 0) {
                continue;
            }
            if (capture->is_reference) {
                own.items[index].borrowed = 1;
                own.items[index].report_exit = 0;
            }
            if (kind == OWN_HOLDER) {
                int held = own_fresh_held(&own, capture->type);
                if (held < 0) {
                    own.items[index].held_unknown = 1;
                } else {
                    own.items[index].held = held;
                }
            }
        }
    }
    own_params(&own, function);
    exits = own_block(&own, &function->body);
    if (exits & EXIT_FALL) {
        for (i = 0; i < own.count; i++) {
            own_report_unconsumed(&own, (int)i, "at scope exit");
        }
    }
    free(own.items);
}
