#include "checker/ownership_internal.h"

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

void own_diag(Own *own, FreyaSpan span, const char *format, ...) {
    char message[384];
    va_list args;
    va_start(args, format);
    vsnprintf(message, sizeof message, format, args);
    va_end(args);
    freya_checker_diag(own->checker, span,
                       FREYA_DIAG_CONCURRENCY_OWNERSHIP, "%s",
                       message);
}

int own_kind_of(Own *own, const FreyaType *type) {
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

const char *own_kind_name(int kind) {
    return kind == OWN_GROUP ? "task group" : "task";
}

/* Whether a type holds a task or group somewhere inside it,
   through containers, tuples, enum payloads, and struct
   fields, with generic arguments substituted. Recursive
   types stop at the repeated declaration. */
int own_type_contains(Own *own, const FreyaType *type,
                      const FreyaType *subst_decl,
                      const FreyaType *subst_args, const char **seen,
                      size_t seen_count) {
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

int own_contains(Own *own, const FreyaType *type) {
    return own_type_contains(own, type, NULL, NULL, NULL, 0);
}

int own_entry_kind(Own *own, const FreyaType *type) {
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
int own_fresh_held(Own *own, const FreyaType *type) {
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

int own_push(Own *own, const char *name, FreyaSpan span, int kind,
             const FreyaType *type) {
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
int own_lookup_raw(Own *own, const char *name) {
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

int own_resolve(Own *own, int index) {
    int guard = 0;
    while (index >= 0 && index < (int)own->count &&
           own->items[index].kind == OWN_ALIAS &&
           own->items[index].owner >= 0 && guard++ < 64) {
        index = own->items[index].owner;
    }
    return index;
}

int own_lookup(Own *own, const char *name) {
    return own_resolve(own, own_lookup_raw(own, name));
}

char *own_place_key(Own *own, const char *base,
                           const char *suffix) {
    size_t size = strlen(base) + strlen(suffix) + 1;
    char *key = (char *)freya_arena_alloc(own->checker->arena,
                                          size);
    snprintf(key, size, "%s%s", base, suffix);
    return key;
}

/* The place entry for key under root, creating it with the
   given initial held count (-1 for unknown) when absent. */
int own_place(Own *own, int root, int parent, const char *key,
              FreyaSpan span, const FreyaType *type,
              int initial_held) {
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

int own_place_existing(Own *own, int root, const char *key) {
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
void own_adjust_held(Own *own, int index, int delta, int unknown) {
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
void own_root_recheck(Own *own, int root) {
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

int own_entry_live(Own *own, int index) {
    OwnBinding *entry = &own->items[index];
    if (entry->kind == OWN_HOLDER) {
        return entry->held > 0 || entry->held_unknown;
    }
    return entry->state == ST_LIVE || entry->state == ST_MAYBE ||
           entry->state == ST_DEFERRED;
}

void own_report_unconsumed(Own *own, int index, const char *where) {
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

void own_consume_entry(Own *own, int index, FreyaSpan span) {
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

void own_borrow_check(Own *own, int index, FreyaSpan span) {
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

OwnSnapshot own_snapshot(Own *own) {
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

void own_restore(Own *own, const OwnSnapshot *snap) {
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
void own_merge(Own *own, const OwnSnapshot *snaps, size_t snap_count,
               size_t binding_count) {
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
