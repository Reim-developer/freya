#include "vm/internal.h"

#include "core/alloc.h"
#include "core/bytes.h"
#include "core/utf8.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Core methods on builtin types: arrays, strings, maps, sets,
   options, results, and iterator adapters. */

/* Bounded echo of a parse input for its Failure text: the first
   32 bytes, quoted, with control bytes, quotes, and
   backslashes escaped and a byte count when truncated, so
   a hostile megabyte input cannot flood the message.
*/
static void parse_echo(char *buffer, size_t capacity,
                       const char *data, size_t length) {
    size_t shown = length < 32 ? length : 32;
    size_t at = 0;
    size_t i;
    at += (size_t)snprintf(buffer + at, capacity - at, "'");
    for (i = 0; i < shown; i++) {
        unsigned char c = (unsigned char)data[i];
        if (c == '\'' || c == '\\') {
            at += (size_t)snprintf(buffer + at, capacity - at,
                                   "\\%c", c);
        } else if (c >= 0x20 && c < 0x7f) {
            at += (size_t)snprintf(buffer + at, capacity - at,
                                   "%c", c);
        } else {
            at += (size_t)snprintf(buffer + at, capacity - at,
                                   "\\x%02x", c);
        }
    }
    if (length > shown) {
        snprintf(buffer + at, capacity - at,
                 "...' (%zu bytes)", length);
    } else {
        snprintf(buffer + at, capacity - at, "'");
    }
}

/* One unexpected byte, rendered as parse_echo renders it. */
static void parse_byte_text(char *buffer, size_t capacity,
                            unsigned char c) {
    if (c == '\'' || c == '\\') {
        snprintf(buffer, capacity, "'\\%c'", c);
    } else if (c >= 0x20 && c < 0x7f) {
        snprintf(buffer, capacity, "'%c'", c);
    } else {
        snprintf(buffer, capacity, "'\\x%02x'", c);
    }
}

static FreyaValue parse_error_value(const FreyaIrEnumDecl *decl,
                                    const char *kind,
                                    const char *data,
                                    size_t length,
                                    const char *reason) {
    char echo[192];
    char message[512];
    parse_echo(echo, sizeof echo, data, length);
    snprintf(message, sizeof message, "invalid %s %s: %s",
             kind, echo, reason);
    return freya_value_enum(decl, 1,
                            freya_value_string(message,
                                               strlen(message)));
}

/* A bare shallow copy of the first length elements of an
   array in either form; the result is always bare. */
static FreyaValue array_copy(FreyaValue source, size_t length) {
    const FreyaValue *backing = freya_array_backing(&source);
    FreyaValue result = freya_value_array(length);
    size_t i;
    size_t shared = backing->array->length < length
                        ? backing->array->length
                        : length;
    for (i = 0; i < shared; i++) {
        result.array->items[i] =
            freya_value_retain(backing->array->items[i]);
    }
    return result;
}

/* After in-place growth the array object may have moved; point
   the writeback slot at the new address immediately so no stale
   copy of the old pointer survives into allocation or writeback.
   Ownership is unchanged: slot and receiver temporary remain the
   two owners the uniqueness proof counted. */
static void array_refresh_writeback(FreyaVm *vm, FreyaVmFrame *frame,
                                    uint16_t writeback,
                                    FreyaValue receiver) {
    FreyaValue *slot = freya_vm_writeback_slot(vm, frame, writeback);
    if (slot != NULL && slot->kind == receiver.kind) {
        *slot = receiver;
    }
}

/* Sort-comparator mutation guard: see FreyaSortGuard in
   vm/internal.h. The predicates mark every guard they match
   so the owning sort installs nothing; the caller records
   the error and abandons the mutation before it happens,
   which is what leaves the array in its pre-sort contents
   instead of a permutation or a silently overwritten
   mutation. Identity is exact: the SHARED shell, the
   physical place slot, and the logical root-plus-steps
   path. The bare spine alone never blocks, because a bare
   copy at another field, index, or payload place shares it
   under value semantics and mutates freely. */

size_t freya_vm_decode_sort_place(const FreyaChunk *chunk,
                                  size_t operands_offset,
                                  FreyaSortPlaceOperands *out) {
    size_t at = operands_offset;
    size_t i;
    size_t index_at = 0;
    memset(out, 0, sizeof *out);
    out->root_slot = freya_bytecode_read_u16(chunk, at);
    out->step_count = freya_bytecode_read_u16(chunk, at + 2);
    at += 4;
    if (out->step_count > FREYA_PLACE_MAX_STEPS) {
        out->step_count = FREYA_PLACE_MAX_STEPS;
    }
    for (i = 0; i < out->step_count; i++) {
        out->kinds[i] = chunk->code[at];
        out->fields[i] = freya_bytecode_read_u16(chunk, at + 1);
        at += 3;
    }
    for (i = 0; i < out->step_count; i++) {
        if (out->kinds[i] == 1) {
            out->index_slots[i] =
                freya_bytecode_read_u16(chunk, at);
            at += 2;
            index_at++;
        }
    }
    (void)index_at;
    return at - operands_offset;
}

FreyaPlaceId freya_vm_place_id(FreyaVm *vm, FreyaValue *slot) {
    FreyaPlaceId id;
    uintptr_t at = (uintptr_t)slot;
    uintptr_t base = (uintptr_t)vm->stack;
    memset(&id, 0, sizeof id);
    if (slot == NULL) {
        return id;
    }
    if (vm->stack != NULL && at >= base &&
        at < base + vm->stack_capacity * sizeof *vm->stack &&
        (at - base) % sizeof *vm->stack == 0) {
        id.kind = 2;
        id.stack_index = (at - base) / sizeof *vm->stack;
    } else {
        id.kind = 1;
        id.heap = slot;
    }
    return id;
}

static FreyaValue *place_deref_slot(FreyaValue *slot) {
    while (slot != NULL &&
           (slot->kind == FREYA_TYPE_CELL ||
            slot->kind == FREYA_TYPE_REFERENCE)) {
        slot = &slot->array->items[0];
    }
    return slot;
}

FreyaPlaceId freya_vm_place_root_id(FreyaVm *vm, FreyaValue *slot) {
    return freya_vm_place_id(vm, place_deref_slot(slot));
}

static int place_id_equal(FreyaPlaceId left, FreyaPlaceId right) {
    if (left.kind == 0 || left.kind != right.kind) {
        return 0;
    }
    return left.kind == 1 ? left.heap == right.heap
                          : left.stack_index == right.stack_index;
}

static int place_key_equal(const FreyaValue *left,
                           const FreyaValue *right);

static int place_step_equal(const FreyaPlaceStep *left,
                            const FreyaPlaceStep *right) {
    if (left->kind != right->kind) {
        return 0;
    }
    if (left->kind == 1) {
        return left->index == right->index;
    }
    if (left->kind == 3) {
        return place_key_equal(&left->key, &right->key);
    }
    return left->field == right->field;
}

static int place_key_equal(const FreyaValue *left,
                           const FreyaValue *right) {
    size_t i;
    left = place_deref_slot((FreyaValue *)left);
    right = place_deref_slot((FreyaValue *)right);
    if (left->kind != right->kind) {
        return 0;
    }
    switch (left->kind) {
    case FREYA_TYPE_STRING:
        return left->string->length == right->string->length &&
               memcmp(left->string->data, right->string->data,
                      left->string->length) == 0;
    case FREYA_TYPE_U64:
        return left->uint_value == right->uint_value;
    case FREYA_TYPE_FLOAT:
    case FREYA_TYPE_F32: {
        uint64_t a;
        uint64_t b;
        memcpy(&a, &left->float_value, sizeof a);
        memcpy(&b, &right->float_value, sizeof b);
        return a == b;
    }
    case FREYA_TYPE_RANGE:
        return left->range_start == right->range_start &&
               left->range_end == right->range_end &&
               left->range_inclusive == right->range_inclusive;
    case FREYA_TYPE_TUPLE:
        if (left->tuple_length != right->tuple_length) {
            return 0;
        }
        for (i = 0; i < left->tuple_length; i++) {
            if (!place_key_equal(&left->tuple_fields[i],
                                 &right->tuple_fields[i])) {
                return 0;
            }
        }
        return 1;
    case FREYA_TYPE_ENUM: {
        FreyaValue a = freya_value_enum_payload_borrowed(left);
        FreyaValue b = freya_value_enum_payload_borrowed(right);
        return left->enum_decl == right->enum_decl &&
               left->enum_variant == right->enum_variant &&
               place_key_equal(&a, &b);
    }
    default:
        return left->integer_value == right->integer_value;
    }
}

/* Matching leading steps between a presented path and the
   guard path, or -1 when the roots differ. */
static int place_path_match(const FreyaSortGuard *guard,
                            const FreyaPlacePath *path) {
    uint16_t limit;
    uint16_t i;
    if (!guard->has_path || path == NULL || !path->has_path ||
        !place_id_equal(guard->root, path->root)) {
        return -1;
    }
    limit = guard->step_count < path->step_count
                ? guard->step_count
                : path->step_count;
    for (i = 0; i < limit; i++) {
        if (!place_step_equal(&guard->steps[i], &path->steps[i])) {
            return -1;
        }
    }
    return limit;
}

static int place_slot_depth(const FreyaSortGuard *guard,
                            FreyaPlaceId id) {
    uint16_t i;
    if (!guard->has_path) {
        return place_id_equal(guard->place, id) ? 0 : -1;
    }
    for (i = 0; i <= guard->step_count; i++) {
        if (place_id_equal(guard->ids[i], id)) {
            return i;
        }
    }
    return -1;
}

static FreyaValue place_deref_value(FreyaValue value) {
    while (value.kind == FREYA_TYPE_CELL ||
           value.kind == FREYA_TYPE_REFERENCE) {
        value = value.array->items[0];
    }
    if (value.kind == FREYA_TYPE_DYNAMIC) {
        value = value.array->items[0];
        while (value.kind == FREYA_TYPE_CELL ||
               value.kind == FREYA_TYPE_REFERENCE) {
            value = value.array->items[0];
        }
    }
    return value;
}

/* The child slot one step names inside a value, or NULL
   when the step cannot resolve (a replaced ancestor whose
   sorted place is gone, an inline payload with no slot). */
static FreyaValue *place_child_slot(FreyaValue value,
                                    const FreyaPlaceStep *step) {
    value = place_deref_value(value);
    if (step->kind == 0) {
        if (value.kind == FREYA_TYPE_STRUCT &&
            step->field < value.struct_decl->fields.count) {
            return &value.struct_fields[step->field];
        }
        if (value.kind == FREYA_TYPE_TUPLE &&
            step->field < value.tuple_length) {
            return &value.tuple_fields[step->field];
        }
        return NULL;
    }
    if (step->kind == 1) {
        const FreyaValue *backing;
        if (value.kind == FREYA_TYPE_SET) {
            size_t count;
            FreyaValue *entries =
                freya_vm_collection_entries(&value, &count);
            if (step->index < 0 ||
                (uint64_t)step->index >= count) {
                return NULL;
            }
            return &entries[step->index];
        }
        if (value.kind != FREYA_TYPE_ARRAY) {
            return NULL;
        }
        backing = freya_array_backing(&value);
        if (step->index < 0 ||
            (uint64_t)step->index >= backing->array->length) {
            return NULL;
        }
        return &backing->array->items[step->index];
    }
    if (step->kind == 2) {
        if (value.kind != FREYA_TYPE_ENUM ||
            freya_value_enum_is_inline(&value)) {
            return NULL;
        }
        return value.enum_payload;
    }
    if (step->kind == 3) {
        size_t count;
        size_t i;
        FreyaValue *entries;
        if (value.kind != FREYA_TYPE_MAP) {
            return NULL;
        }
        entries = freya_vm_collection_entries(&value, &count);
        for (i = 0; i < count; i++) {
            if (place_key_equal(&entries[i * 2], &step->key)) {
                return &entries[i * 2 + 1];
            }
        }
        return NULL;
    }
    return NULL;
}

static int place_navigate(FreyaValue value,
                          const FreyaPlaceStep *steps,
                          size_t step_count,
                          FreyaValue *value_out,
                          FreyaValue **slot_out) {
    size_t i;
    FreyaValue *slot = NULL;
    for (i = 0; i < step_count; i++) {
        if (steps[i].kind == 2 &&
            value.kind == FREYA_TYPE_ENUM &&
            freya_value_enum_is_inline(&value)) {
            /* An inline payload has no slot to navigate
               through; the decoded value carries the
               walk, SHARED form included, and a later
               step may still land on a real slot. */
            value = freya_value_enum_payload_borrowed(&value);
            slot = NULL;
            continue;
        }
        slot = place_child_slot(value, &steps[i]);
        if (slot == NULL) {
            return 0;
        }
        value = *slot;
    }
    if (value_out != NULL) {
        *value_out = value;
    }
    if (slot_out != NULL) {
        *slot_out = slot;
    }
    return 1;
}

static int guard_array_identity(const FreyaSortGuard *guard,
                                FreyaValue value) {
    value = place_deref_value(value);
    if (value.kind != FREYA_TYPE_ARRAY) {
        return 0;
    }
    if (guard->shell != NULL) {
        return freya_value_is_shared(&value) &&
               value.array == guard->shell;
    }
    return !freya_value_is_shared(&value) &&
           value.array == guard->spine;
}

/* Refresh the physical slot identities from depth onward
   by navigating the value now at that depth: an ancestor
   clone, growth, or replacement moved the deeper slots,
   and the logical path is unchanged. */
static void guard_refresh_ids(FreyaVm *vm, FreyaSortGuard *guard,
                              uint16_t depth, FreyaValue value) {
    uint16_t i;
    if (!guard->has_path || depth > guard->step_count) {
        return;
    }
    for (i = depth; i < guard->step_count; i++) {
        FreyaValue *slot;
        if (guard->steps[i].kind == 2 &&
            value.kind == FREYA_TYPE_ENUM &&
            freya_value_enum_is_inline(&value)) {
            /* No slot identity to refresh at an inline
               payload step; the parent identity plus the
               step names the place, and deeper steps
               refresh from the decoded value. */
            value = freya_value_enum_payload_borrowed(&value);
            continue;
        }
        slot = place_child_slot(value, &guard->steps[i]);
        if (slot == NULL) {
            return;
        }
        guard->ids[i + 1] = freya_vm_place_root_id(vm, slot);
        value = *slot;
    }
    guard->place = guard->ids[guard->step_count];
}

/* Route search: find the sorted place or shell inside an
   old ancestor value whose path identity is unknown (a
   pattern payload, a shared field, a map entry), and report
   the route steps that reach it so the caller can navigate
   the replacement ancestor and prove the sorted place
   survives there. The search is iterative over heap frames
   with a heap route and a hashed visited set, so neither
   the route length nor the ancestor depth has a fixed
   bound: a hostile chain nested far past any written path
   proves identity exactly as a shallow one does, and the
   C stack never grows with it. The visited set keeps
   shared cycles finite. Allocation failure is fatal
   through freya_xrealloc, like the other VM buffers, so a
   search never silently stops short and misses the sorted
   place. On success the route is heap owned by the caller;
   on failure nothing is returned. */
typedef struct {
    const void **items; /* open addressing, power-of-two size */
    size_t count;
    size_t capacity;
} PlaceVisited;

static void *place_grow(void *items, size_t *capacity,
                        size_t element_size) {
    size_t next = *capacity == 0 ? 64 : *capacity * 2;
    if (next < *capacity || next > SIZE_MAX / element_size) {
        freya_oom();
    }
    *capacity = next;
    return freya_xrealloc(items, next * element_size);
}

static size_t place_visited_slot(const PlaceVisited *visited,
                                 const void *item) {
    uintptr_t bits = (uintptr_t)item >> 4;
    size_t at;
    bits *= (uintptr_t)0x9E3779B9u;
    at = (size_t)(bits ^ (bits >> 16)) &
         (visited->capacity - 1);
    while (visited->items[at] != NULL &&
           visited->items[at] != item) {
        at = (at + 1) & (visited->capacity - 1);
    }
    return at;
}

/* Returns 1 when item was already visited (or is NULL, so
   the branch stops), 0 when this call records it. */
static int place_visited_add(PlaceVisited *visited,
                             const void *item) {
    size_t at;
    if (item == NULL) {
        return 1;
    }
    if (visited->capacity == 0 ||
        (visited->count + 1) * 10 >= visited->capacity * 7) {
        PlaceVisited grown;
        size_t i;
        memset(&grown, 0, sizeof grown);
        grown.capacity = visited->capacity;
        grown.items = (const void **)place_grow(
            NULL, &grown.capacity, sizeof *grown.items);
        memset((void *)grown.items, 0,
               grown.capacity * sizeof *grown.items);
        for (i = 0; i < visited->capacity; i++) {
            if (visited->items[i] != NULL) {
                grown.items[place_visited_slot(
                    &grown, visited->items[i])] =
                    visited->items[i];
            }
        }
        grown.count = visited->count;
        free((void *)visited->items);
        *visited = grown;
    }
    at = place_visited_slot(visited, item);
    if (visited->items[at] == item) {
        return 1;
    }
    visited->items[at] = item;
    visited->count++;
    return 0;
}

typedef struct {
    FreyaValue value; /* container value, once entered */
    FreyaValue *slot; /* slot the frame was reached through */
    FreyaValue carried; /* inline payload value, when the
                           frame has no slot */
    int has_carried;
    size_t child;     /* next child to search */
    size_t child_count;
    size_t route_length; /* route steps reaching this frame */
    int entered;
} PlaceRouteFrame;

static int guard_find_route(FreyaVm *vm,
                            const FreyaSortGuard *guard,
                            FreyaValue *slot,
                            FreyaPlaceStep **route_out,
                            size_t *count_out) {
    PlaceVisited visited;
    PlaceRouteFrame *frames = NULL;
    size_t frame_count = 0;
    size_t frame_capacity = 0;
    FreyaPlaceStep *route = NULL;
    size_t route_count = 0;
    size_t route_capacity = 0;
    int found = 0;
    memset(&visited, 0, sizeof visited);
    *route_out = NULL;
    *count_out = 0;
    frames = (PlaceRouteFrame *)place_grow(
        frames, &frame_capacity, sizeof *frames);
    memset(&frames[0], 0, sizeof frames[0]);
    frames[0].slot = slot;
    frame_count = 1;
    while (frame_count > 0 && !found) {
        PlaceRouteFrame *frame = &frames[frame_count - 1];
        if (!frame->entered) {
            FreyaValue value;
            FreyaValue *at = frame->slot;
            int stop = 0;
            frame->entered = 1;
            if (at == NULL && !frame->has_carried) {
                stop = 1;
                value = freya_value_void();
            } else if (at != NULL &&
                       (place_id_equal(
                           guard->place,
                           freya_vm_place_id(vm, at)) ||
                       place_id_equal(
                           guard->place,
                           freya_vm_place_root_id(vm, at)))) {
                found = 1;
                break;
            } else {
                value = at != NULL ? *at : frame->carried;
                for (;;) {
                    while (value.kind == FREYA_TYPE_CELL ||
                           value.kind ==
                               FREYA_TYPE_REFERENCE) {
                        if (place_visited_add(&visited,
                                              value.array)) {
                            stop = 1;
                            break;
                        }
                        at = &value.array->items[0];
                        if (place_id_equal(
                                guard->place,
                                freya_vm_place_id(vm, at))) {
                            found = 1;
                            break;
                        }
                        value = *at;
                    }
                    if (found || stop ||
                        value.kind != FREYA_TYPE_DYNAMIC) {
                        break;
                    }
                    if (place_visited_add(&visited,
                                          value.array)) {
                        stop = 1;
                        break;
                    }
                    at = &value.array->items[0];
                    if (place_id_equal(
                            guard->place,
                            freya_vm_place_id(vm, at)) ||
                        place_id_equal(
                            guard->place,
                            freya_vm_place_root_id(vm, at))) {
                        found = 1;
                        break;
                    }
                    value = *at;
                }
            }
            if (found) {
                break;
            }
            if (stop) {
                frame_count--;
                route_count = frame_count > 0
                                  ? frames[frame_count - 1]
                                        .route_length
                                  : 0;
                continue;
            }
            if (guard->shell != NULL &&
                value.kind == FREYA_TYPE_ARRAY &&
                freya_value_is_shared(&value) &&
                value.array == guard->shell) {
                found = 1;
                break;
            }
            frame->value = value;
            switch (value.kind) {
            case FREYA_TYPE_STRUCT:
                stop = place_visited_add(
                    &visited, value.struct_fields);
                frame->child_count =
                    value.struct_decl->fields.count;
                break;
            case FREYA_TYPE_TUPLE:
                stop = place_visited_add(
                    &visited, value.tuple_fields);
                frame->child_count = value.tuple_length;
                break;
            case FREYA_TYPE_ARRAY: {
                const FreyaValue *backing =
                    freya_array_backing(&value);
                stop = place_visited_add(&visited,
                                         backing->array);
                frame->child_count = backing->array->length;
                break;
            }
            case FREYA_TYPE_ENUM:
                if (freya_value_enum_is_inline(&value)) {
                    /* A SHARED container or dynamic payload
                       rides the inline word and can still
                       reach the sorted place, so the walk
                       descends into the decoded payload;
                       a scalar or string payload cannot. */
                    FreyaValue payload =
                        freya_value_enum_payload_borrowed(
                            &value);
                    if (payload.kind == FREYA_TYPE_ARRAY ||
                        payload.kind == FREYA_TYPE_MAP ||
                        payload.kind == FREYA_TYPE_SET ||
                        payload.kind == FREYA_TYPE_DYNAMIC ||
                        payload.kind == FREYA_TYPE_CELL ||
                        payload.kind ==
                            FREYA_TYPE_REFERENCE) {
                        frame->child_count = 1;
                    } else {
                        stop = 1;
                    }
                } else {
                    stop = place_visited_add(
                        &visited, value.enum_payload);
                    frame->child_count = 1;
                }
                break;
            case FREYA_TYPE_MAP:
            case FREYA_TYPE_SET: {
                size_t count;
                (void)freya_vm_collection_entries(&value,
                                                  &count);
                stop = place_visited_add(&visited,
                                         value.array);
                frame->child_count = count;
                break;
            }
            default:
                stop = 1;
                break;
            }
            if (stop) {
                frame_count--;
                route_count = frame_count > 0
                                  ? frames[frame_count - 1]
                                        .route_length
                                  : 0;
            }
            continue;
        }
        if (frame->child >= frame->child_count) {
            frame_count--;
            route_count = frame_count > 0
                              ? frames[frame_count - 1]
                                    .route_length
                              : 0;
            continue;
        }
        {
            FreyaValue value = frame->value;
            size_t i = frame->child++;
            size_t route_length = frame->route_length;
            FreyaValue *child_slot = NULL;
            FreyaValue child_carried = freya_value_void();
            int child_has_carried = 0;
            FreyaPlaceStep step;
            memset(&step, 0, sizeof step);
            switch (value.kind) {
            case FREYA_TYPE_STRUCT:
                step.kind = 0;
                step.field = (uint16_t)i;
                child_slot = &value.struct_fields[i];
                break;
            case FREYA_TYPE_TUPLE:
                step.kind = 0;
                step.field = (uint16_t)i;
                child_slot = &value.tuple_fields[i];
                break;
            case FREYA_TYPE_ARRAY: {
                const FreyaValue *backing =
                    freya_array_backing(&value);
                FreyaValue element = backing->array->items[i];
                if (element.kind != FREYA_TYPE_STRUCT &&
                    element.kind != FREYA_TYPE_TUPLE &&
                    element.kind != FREYA_TYPE_ARRAY &&
                    element.kind != FREYA_TYPE_MAP &&
                    element.kind != FREYA_TYPE_SET &&
                    element.kind != FREYA_TYPE_ENUM &&
                    element.kind != FREYA_TYPE_DYNAMIC &&
                    element.kind != FREYA_TYPE_CELL &&
                    element.kind != FREYA_TYPE_REFERENCE) {
                    continue;
                }
                step.kind = 1;
                step.index = (int64_t)i;
                child_slot = &backing->array->items[i];
                break;
            }
            case FREYA_TYPE_ENUM:
                step.kind = 2;
                if (freya_value_enum_is_inline(&value)) {
                    child_carried =
                        freya_value_enum_payload_borrowed(
                            &value);
                    child_has_carried = 1;
                } else {
                    child_slot = value.enum_payload;
                }
                break;
            case FREYA_TYPE_MAP: {
                size_t count;
                FreyaValue *entries =
                    freya_vm_collection_entries(&value, &count);
                (void)count;
                step.kind = 3;
                step.key = entries[i * 2];
                child_slot = &entries[i * 2 + 1];
                break;
            }
            case FREYA_TYPE_SET: {
                size_t count;
                FreyaValue *entries =
                    freya_vm_collection_entries(&value, &count);
                (void)count;
                step.kind = 1;
                step.index = (int64_t)i;
                child_slot = &entries[i];
                break;
            }
            default:
                continue;
            }
            route_count = route_length;
            if (route_count == route_capacity) {
                route = (FreyaPlaceStep *)place_grow(
                    route, &route_capacity, sizeof *route);
            }
            route[route_count++] = step;
            if (frame_count == frame_capacity) {
                frames = (PlaceRouteFrame *)place_grow(
                    frames, &frame_capacity, sizeof *frames);
            }
            memset(&frames[frame_count], 0,
                   sizeof frames[frame_count]);
            frames[frame_count].slot = child_slot;
            frames[frame_count].carried = child_carried;
            frames[frame_count].has_carried =
                child_has_carried;
            frames[frame_count].route_length = route_count;
            frame_count++;
        }
    }
    if (found) {
        *count_out = frames[frame_count - 1].route_length;
        *route_out = route;
        route = NULL;
    }
    free(route);
    free(frames);
    free((void *)visited.items);
    return found;
}

int freya_vm_sort_guard_blocks_array(FreyaVm *vm,
                                     FreyaCoreMethod method,
                                     FreyaValue receiver,
                                     FreyaValue *writeback_slot,
                                     const FreyaValue *args,
                                     size_t argc) {
    FreyaSortGuard *guard;
    int blocked = 0;
    FreyaPlaceId writeback_id;
    (void)argc;
    if (vm->sort_guard == NULL ||
        receiver.kind != FREYA_TYPE_ARRAY) {
        return 0;
    }
    writeback_id = writeback_slot == NULL
                       ? freya_vm_place_id(vm, NULL)
                       : freya_vm_place_root_id(vm, writeback_slot);
    for (guard = vm->sort_guard; guard != NULL; guard = guard->prev) {
        int depth;
        if (freya_value_is_shared(&receiver) &&
            guard->shell == receiver.array) {
            guard->mutation_failed = 1;
            blocked = 1;
            continue;
        }
        depth = place_slot_depth(guard, writeback_id);
        if (depth < 0) {
            continue;
        }
        if (depth == guard->step_count) {
            guard->mutation_failed = 1;
            blocked = 1;
            continue;
        }
        /* An ancestor array method: appending, or inserting
           or removing past the sorted element, keeps the
           sorted place at its index and stands; anything
           that shifts, removes, or reorders it blocks. */
        if (guard->steps[depth].kind != 1) {
            continue;
        }
        {
            int64_t at = guard->steps[depth].index;
            int64_t length = (int64_t)freya_array_length(&receiver);
            int moves = 0;
            switch (method) {
            case FREYA_CORE_ARRAY_PUSH:
                moves = 0;
                break;
            case FREYA_CORE_ARRAY_INSERT:
                moves = argc > 1 &&
                        args[1].integer_value <= at;
                break;
            case FREYA_CORE_ARRAY_REMOVE:
                moves = argc > 1 &&
                        args[1].integer_value <= at;
                break;
            case FREYA_CORE_ARRAY_POP:
                moves = at == length - 1;
                break;
            default:
                moves = 1;
                break;
            }
            if (moves) {
                guard->mutation_failed = 1;
                blocked = 1;
            }
        }
    }
    return blocked;
}

int freya_vm_sort_guard_blocks_collection(FreyaVm *vm,
                                          FreyaCoreMethod method,
                                          FreyaValue receiver,
                                          const FreyaValue *args,
                                          size_t argc) {
    FreyaSortGuard *guard;
    int blocked = 0;
    if (vm->sort_guard == NULL) {
        return 0;
    }
    for (guard = vm->sort_guard; guard != NULL; guard = guard->prev) {
        FreyaPlaceStep *route = NULL;
        size_t count = 0;
        FreyaValue slot = receiver;
        int moves = 0;
        if (!guard_find_route(vm, guard, &slot, &route,
                              &count) ||
            count == 0) {
            free(route);
            continue;
        }
        if (method == FREYA_CORE_COLLECTION_CLEAR) {
            moves = 1;
        } else if (route[0].kind == 3 && argc > 1) {
            moves = place_key_equal(&route[0].key, &args[1]) &&
                    (method == FREYA_CORE_MAP_INSERT ||
                     method == FREYA_CORE_MAP_REMOVE);
        } else if (receiver.kind == FREYA_TYPE_SET &&
                   method == FREYA_CORE_SET_REMOVE && argc > 1) {
            size_t entries_count;
            FreyaValue *entries = freya_vm_collection_entries(
                &receiver, &entries_count);
            if (route[0].kind == 1 && route[0].index >= 0 &&
                (uint64_t)route[0].index < entries_count) {
                moves = place_key_equal(
                    &entries[route[0].index], &args[1]);
            }
        }
        free(route);
        if (moves) {
            guard->mutation_failed = 1;
            blocked = 1;
        }
    }
    return blocked;
}

int freya_vm_sort_guard_blocks_store(FreyaVm *vm,
                                     const FreyaPlacePath *path,
                                     FreyaValue *slot,
                                     FreyaValue new_value, int raw) {
    FreyaSortGuard *guard;
    int blocked = 0;
    if (vm->sort_guard == NULL || slot == NULL) {
        return 0;
    }
    for (guard = vm->sort_guard; guard != NULL; guard = guard->prev) {
        int match = place_path_match(guard, path);
        int depth = -1;
        int inside = 0;
        if (match >= 0) {
            if (path->step_count <= guard->step_count) {
                depth = path->step_count;
            } else {
                inside = 1;
            }
        }
        {
            int slot_depth = place_slot_depth(
                guard, freya_vm_place_root_id(vm, slot));
            int raw_depth = place_slot_depth(
                guard, freya_vm_place_id(vm, slot));
            if (slot_depth > depth) {
                depth = slot_depth;
            }
            if (raw_depth > depth && raw) {
                depth = raw_depth;
            }
        }
        if (inside) {
            /* A store inside the sorted array: through a
               SHARED or reference element it aliases that
               element and stands; into a value-copy element
               the sort storeback would overwrite it. */
            FreyaValue element;
            int aliases = 0;
            if (guard->step_count < path->step_count &&
                path->steps[guard->step_count].kind == 1) {
                const FreyaValue *backing =
                    freya_array_backing(
                        &(FreyaValue){.kind = FREYA_TYPE_ARRAY,
                                      .array = guard->spine});
                int64_t index =
                    path->steps[guard->step_count].index;
                if (index >= 0 &&
                    (uint64_t)index < backing->array->length) {
                    element = backing->array->items[index];
                    aliases =
                        freya_value_is_shared(&element) ||
                        element.kind == FREYA_TYPE_CELL ||
                        element.kind == FREYA_TYPE_REFERENCE;
                }
            }
            if (!aliases) {
                guard->mutation_failed = 1;
                blocked = 1;
            }
            continue;
        }
        if (depth == guard->step_count && guard->has_path) {
            /* Rebinding the sorted place itself. A raw
               rebind to the same place stands. */
            if (raw && new_value.kind == FREYA_TYPE_REFERENCE &&
                place_id_equal(
                    guard->place,
                    freya_vm_place_id(
                        vm, &new_value.array->items[0]))) {
                continue;
            }
            guard->mutation_failed = 1;
            blocked = 1;
            continue;
        }
        if (depth >= 0 && depth < guard->step_count) {
            /* Replacing an ancestor place: the sorted place
               inside the new ancestor must be the same
               array, or the sort storeback overwrites the
               replacement. */
            FreyaValue at;
            if (!place_navigate(new_value,
                                &guard->steps[depth],
                                (uint16_t)(guard->step_count -
                                           depth),
                                &at, NULL) ||
                !guard_array_identity(guard, at)) {
                guard->mutation_failed = 1;
                blocked = 1;
            } else {
                guard_refresh_ids(vm, guard, (uint16_t)depth,
                                  new_value);
            }
            continue;
        }
        if (!guard->has_path &&
            place_id_equal(guard->place,
                           freya_vm_place_root_id(vm, slot))) {
            if (!(raw &&
                  new_value.kind == FREYA_TYPE_REFERENCE &&
                  place_id_equal(
                      guard->place,
                      freya_vm_place_id(
                          vm, &new_value.array->items[0])))) {
                guard->mutation_failed = 1;
                blocked = 1;
            }
            continue;
        }
        {
            /* Unknown-path ancestor: the old destination
               value contains the sorted place or shell. */
            FreyaPlaceStep *route = NULL;
            size_t count = 0;
            if (guard_find_route(vm, guard, slot, &route,
                                 &count)) {
                FreyaValue at;
                FreyaValue *at_slot = NULL;
                if (count == 0) {
                    if (!(raw &&
                          new_value.kind ==
                              FREYA_TYPE_REFERENCE &&
                          place_id_equal(
                              guard->place,
                              freya_vm_place_id(
                                  vm,
                                  &new_value.array->items[0])))) {
                        guard->mutation_failed = 1;
                        blocked = 1;
                    }
                } else if (!place_navigate(new_value, route,
                                           count, &at,
                                           &at_slot) ||
                           !guard_array_identity(guard, at)) {
                    guard->mutation_failed = 1;
                    blocked = 1;
                } else if (at_slot != NULL &&
                           guard->shell == NULL) {
                    guard->place =
                        freya_vm_place_root_id(vm, at_slot);
                    if (guard->has_path) {
                        guard->ids[guard->step_count] =
                            guard->place;
                    }
                }
            }
            free(route);
        }
    }
    return blocked;
}

int freya_vm_sort_guard_blocks_crossing(
    FreyaVm *vm, const FreyaPlacePath *prefix, FreyaValue *slot,
    int64_t index, int deeper) {
    FreyaSortGuard *guard;
    int blocked = 0;
    if (vm->sort_guard == NULL || slot == NULL ||
        slot->kind != FREYA_TYPE_ARRAY) {
        return 0;
    }
    for (guard = vm->sort_guard; guard != NULL; guard = guard->prev) {
        int target = 0;
        int match;
        if (freya_value_is_shared(slot) &&
            guard->shell == slot->array) {
            target = 1;
        }
        if (place_id_equal(guard->place,
                           freya_vm_place_root_id(vm, slot))) {
            target = 1;
        }
        match = place_path_match(guard, prefix);
        if (match >= 0 && prefix->step_count ==
                               guard->step_count + 1) {
            target = 1;
        }
        if (!target) {
            continue;
        }
        if (deeper) {
            const FreyaValue *backing = freya_array_backing(slot);
            FreyaValue element;
            if (index < 0 ||
                (uint64_t)index >= backing->array->length) {
                continue; /* the bounds error reports instead */
            }
            element = backing->array->items[index];
            if (freya_value_is_shared(&element) ||
                element.kind == FREYA_TYPE_CELL ||
                element.kind == FREYA_TYPE_REFERENCE) {
                continue; /* the deeper store aliases it */
            }
        }
        guard->mutation_failed = 1;
        blocked = 1;
    }
    return blocked;
}

void freya_vm_sort_guard_promoted(FreyaVm *vm,
                                  const FreyaPlacePath *path,
                                  FreyaValue *pointee_slot) {
    FreyaSortGuard *guard;
    if (vm->sort_guard == NULL || pointee_slot == NULL) {
        return;
    }
    for (guard = vm->sort_guard; guard != NULL; guard = guard->prev) {
        int match = place_path_match(guard, path);
        uint16_t depth;
        uint16_t remaining;
        uint16_t i;
        FreyaPlaceStep steps[FREYA_PLACE_MAX_STEPS];
        FreyaPlaceId ids[FREYA_PLACE_MAX_STEPS + 1];
        if (match < 0 || path->step_count > guard->step_count) {
            continue;
        }
        depth = path->step_count;
        remaining = (uint16_t)(guard->step_count - depth);
        memcpy(steps, &guard->steps[depth],
               remaining * sizeof *steps);
        ids[0] = freya_vm_place_id(vm, pointee_slot);
        for (i = 0; i < remaining; i++) {
            ids[i + 1] = guard->ids[depth + i + 1];
        }
        guard->root = ids[0];
        guard->step_count = remaining;
        memcpy(guard->steps, steps, remaining * sizeof *steps);
        memcpy(guard->ids, ids,
               (remaining + 1) * sizeof *ids);
        guard->place = guard->ids[remaining];
        guard->has_path = 1;
    }
}

void freya_vm_sort_guard_array_cloned(FreyaVm *vm,
                                      const FreyaPlacePath *path,
                                      FreyaValue *slot,
                                      FreyaValue clone) {
    FreyaSortGuard *guard;
    if (vm->sort_guard == NULL) {
        return;
    }
    for (guard = vm->sort_guard; guard != NULL; guard = guard->prev) {
        int match = place_path_match(guard, path);
        int depth = -1;
        if (match >= 0 && path->step_count < guard->step_count) {
            depth = path->step_count;
        } else if (slot != NULL) {
            int slot_depth = place_slot_depth(
                guard, freya_vm_place_root_id(vm, slot));
            if (slot_depth >= 0 &&
                slot_depth < guard->step_count) {
                depth = slot_depth;
            }
        }
        if (depth >= 0) {
            guard_refresh_ids(vm, guard, (uint16_t)depth, clone);
        }
    }
}

int freya_vm_sort_guard_blocks_writeback(FreyaVm *vm,
                                         FreyaValue *self_slot,
                                         FreyaValue *target_slot) {
    FreyaSortGuard *guard;
    int blocked = 0;
    if (vm->sort_guard == NULL || self_slot == NULL ||
        target_slot == NULL) {
        return 0;
    }
    for (guard = vm->sort_guard; guard != NULL; guard = guard->prev) {
        int depth = place_slot_depth(
            guard, freya_vm_place_root_id(vm, target_slot));
        FreyaValue at;
        if (depth >= 0) {
            if (depth == guard->step_count) {
                if (!guard_array_identity(guard, *self_slot)) {
                    guard->mutation_failed = 1;
                    blocked = 1;
                }
            } else if (!place_navigate(
                           *self_slot, &guard->steps[depth],
                           (uint16_t)(guard->step_count - depth),
                           &at, NULL) ||
                       !guard_array_identity(guard, at)) {
                /* The self copy mutated the sorted place;
                   writing it back would install the mutation
                   where the sort storeback overwrites it. A
                   sibling-only mutation keeps the same spine
                   at the sorted place and stands. */
                guard->mutation_failed = 1;
                blocked = 1;
            }
            continue;
        }
        {
            FreyaPlaceStep *route = NULL;
            size_t count = 0;
            FreyaValue *old_slot = place_deref_slot(target_slot);
            if (guard_find_route(vm, guard, old_slot, &route,
                                 &count)) {
                if (count == 0) {
                    if (!guard_array_identity(guard,
                                              *self_slot)) {
                        guard->mutation_failed = 1;
                        blocked = 1;
                    }
                } else if (!place_navigate(*self_slot, route,
                                           count, &at, NULL) ||
                           !guard_array_identity(guard, at)) {
                    guard->mutation_failed = 1;
                    blocked = 1;
                }
            }
            free(route);
        }
    }
    return blocked;
}

void freya_vm_sort_guard_writeback_done(FreyaVm *vm,
                                        FreyaValue *target_slot) {
    FreyaSortGuard *guard;
    if (vm->sort_guard == NULL || target_slot == NULL) {
        return;
    }
    for (guard = vm->sort_guard; guard != NULL; guard = guard->prev) {
        int depth = place_slot_depth(
            guard, freya_vm_place_root_id(vm, target_slot));
        FreyaValue *slot = place_deref_slot(target_slot);
        if (depth >= 0 && depth < guard->step_count) {
            guard_refresh_ids(vm, guard, (uint16_t)depth, *slot);
            continue;
        }
        {
            FreyaPlaceStep *route = NULL;
            size_t count = 0;
            FreyaValue at;
            FreyaValue *at_slot = NULL;
            if (guard_find_route(vm, guard, slot, &route,
                                 &count) &&
                count > 0 &&
                place_navigate(*slot, route, count, &at,
                               &at_slot) &&
                at_slot != NULL && guard->shell == NULL) {
                guard->place =
                    freya_vm_place_root_id(vm, at_slot);
                if (guard->has_path) {
                    guard->ids[guard->step_count] = guard->place;
                }
            }
            free(route);
        }
    }
}

void freya_vm_sort_guard_error(FreyaVm *vm, FreyaSpan span) {
    freya_vm_runtime_error_ex(
        vm, span, FREYA_DIAG_RUNTIME_INVALID,
        "sort comparator mutation",
        "mutate the array before or after the sort, or sort "
        "a clone",
        "sort comparator mutated the array being sorted");
}

static int natural_compare(const FreyaValue *left, const FreyaValue *right) {
    if (left->kind == FREYA_TYPE_STRING) {
        return freya_vm_string_compare(left, right);
    }
    if (freya_kind_is_float(left->kind)) {
        return left->float_value < right->float_value ? -1
               : left->float_value > right->float_value ? 1 : 0;
    }
    if (left->kind == FREYA_TYPE_U64) {
        return left->uint_value < right->uint_value ? -1
               : left->uint_value > right->uint_value ? 1 : 0;
    }
    return left->integer_value < right->integer_value ? -1
           : left->integer_value > right->integer_value ? 1 : 0;
}

/* Stable merge sort; comparator closures run synchronously.
   qsort cannot express this: it is not stable and its comparator
   receives no context for the VM or the closure.

   The merge ping-pongs between the item array and scratch:
   each level writes every element once, where copying the
   merged run back after every merge wrote it twice. Runs under
   the threshold insertion-sort in place in the destination.
   A comparator failure still leaves a permutation of the
   elements in the destination: comparisons stop, but every
   element is copied exactly once, so ownership accounting in
   the sorted array stays exact on the error path. */
#define FREYA_SORT_INSERTION_MAX 8

static inline int sort_compare(FreyaVm *vm, const FreyaValue *left,
                        const FreyaValue *right,
                        FreyaValue *comparator, FreyaSpan span) {
    FreyaValue args[2];
    FreyaValue verdict;
    int order;
    if (comparator == NULL) {
        return natural_compare(left, right);
    }
    if (vm->failed) {
        return 0;
    }
    args[0] = freya_value_retain(*left);
    args[1] = freya_value_retain(*right);
    verdict = freya_vm_call_closure_sync(vm, *comparator, args, 2, span);
    order = vm->failed ? 0
                       : (verdict.integer_value < 0 ? -1
                          : verdict.integer_value > 0 ? 1 : 0);
    freya_value_release(verdict);
    return order;
}

/* Sorts src[lo..hi) into dst[lo..hi). src and dst are the item
   array and scratch in some order; the halves recurse with the
   roles swapped so the merge reads sorted halves from src. */
static void stable_sort_into(FreyaVm *vm, FreyaValue *dst,
                             FreyaValue *src, size_t lo, size_t hi,
                             FreyaValue *comparator, FreyaSpan span) {
    size_t mid;
    size_t i;
    size_t j;
    size_t k;
    if (hi - lo <= FREYA_SORT_INSERTION_MAX) {
        for (i = lo; i < hi; i++) {
            FreyaValue value = src[i];
            j = i;
            while (j > lo &&
                   sort_compare(vm, &dst[j - 1], &value, comparator,
                                span) > 0) {
                dst[j] = dst[j - 1];
                j--;
            }
            dst[j] = value;
        }
        return;
    }
    mid = lo + (hi - lo) / 2;
    stable_sort_into(vm, src, dst, lo, mid, comparator, span);
    stable_sort_into(vm, src, dst, mid, hi, comparator, span);
    i = lo;
    j = mid;
    k = lo;
    while (i < mid && j < hi) {
        int order = sort_compare(vm, &src[i], &src[j], comparator, span);
        dst[k++] = order <= 0 ? src[i++] : src[j++];
    }
    if (i < mid) {
        memcpy(dst + k, src + i, (mid - i) * sizeof *dst);
        k += mid - i;
    }
    if (j < hi) {
        memcpy(dst + k, src + j, (hi - j) * sizeof *dst);
    }
}

static void stable_sort(FreyaVm *vm, FreyaValue *items,
                        FreyaValue *scratch, size_t length,
                        FreyaValue *comparator, FreyaSpan span) {
    if (length < 2) {
        return;
    }
    memcpy(scratch, items, length * sizeof *items);
    stable_sort_into(vm, items, scratch, 0, length, comparator, span);
}

static FreyaValue string_slice_value(const char *data, size_t length) {
    return freya_value_string(data, length);
}

/* Appends an owned part to a split result being built. The
   result array is uniquely owned and unrooted while parts are
   allocated; that is safe because it has never been decremented
   (so it is not a collector root) and its elements are strings,
   which are leaves. */
static void split_push(FreyaValue *result, FreyaValue part) {
    freya_value_array_reserve(result, result->array->length + 1);
    result->array->items[result->array->length++] = part;
}

void freya_vm_call_core_method(FreyaVm *vm, FreyaVmFrame *frame,
                               FreyaCoreMethod method, size_t argc,
                               uint16_t writeback, uint16_t aux,
                               const FreyaSortPlaceOperands *place,
                               FreyaSpan span) {
    FreyaValue args[3] = {freya_value_void(), freya_value_void(),
                          freya_value_void()};
    FreyaValue receiver;
    FreyaValue result = freya_value_void();
    int sort_mutation_failed = 0;
    size_t i;
    if (method >= FREYA_CORE_MAP_GET &&
        method <= FREYA_CORE_COLLECTION_CLEAR &&
        freya_vm_collection_method_operands(vm, frame, method,
                                            argc, writeback,
                                            aux)) {
        return;
    }
    for (i = argc; i > 0; i--) {
        args[i - 1] = freya_vm_pop(vm);
    }
    freya_vm_cap_roots_push(vm, args, argc);
    receiver = args[0];
    if ((method == FREYA_CORE_ARRAY_PUSH ||
         method == FREYA_CORE_ARRAY_POP ||
         method == FREYA_CORE_ARRAY_INSERT ||
         method == FREYA_CORE_ARRAY_REMOVE ||
         method == FREYA_CORE_ARRAY_SORT ||
         method == FREYA_CORE_ARRAY_REVERSE ||
         method == FREYA_CORE_ARRAY_CLEAR) &&
        freya_vm_sort_guard_blocks_array(
            vm, method, receiver,
            writeback == 0xFFFFu
                ? NULL
                : &vm->stack[frame->base + writeback],
            args, argc)) {
        /* The comparator mutated the array being sorted:
           abandon this mutation and its writeback, so the
           sort installs nothing over the pre-sort contents. */
        freya_vm_sort_guard_error(vm, span);
        freya_vm_cap_roots_clear(vm, argc);
        for (i = 0; i < argc; i++) {
            freya_value_release(args[i]);
        }
        freya_vm_cap_roots_pop(vm, argc);
        freya_vm_push(vm, freya_value_void());
        return;
    }
    if ((method == FREYA_CORE_MAP_INSERT ||
         method == FREYA_CORE_MAP_REMOVE ||
         method == FREYA_CORE_SET_ADD ||
         method == FREYA_CORE_SET_REMOVE ||
         method == FREYA_CORE_COLLECTION_CLEAR) &&
        freya_vm_sort_guard_blocks_collection(vm, method, receiver,
                                              args, argc)) {
        freya_vm_sort_guard_error(vm, span);
        freya_vm_cap_roots_clear(vm, argc);
        for (i = 0; i < argc; i++) {
            freya_value_release(args[i]);
        }
        freya_vm_cap_roots_pop(vm, argc);
        freya_vm_push(vm, freya_value_void());
        return;
    }
    if (method >= FREYA_CORE_MAP_GET &&
        method <= FREYA_CORE_COLLECTION_CLEAR) {
        FreyaValue collection_args[3];
        if (vm->stats != NULL) {
            vm->stats->collection_generic_dispatches++;
        }
        FreyaValue updated = freya_value_void();
        int in_place = freya_value_is_shared(&receiver) ||
                       freya_vm_receiver_unique(vm, frame, writeback,
                                             receiver);
        collection_args[0] = freya_value_void();
        collection_args[1] = argc > 1 ? args[1] : freya_value_void();
        collection_args[2] = argc > 2 ? args[2] : freya_value_void();
        freya_vm_collection_method(vm, method, receiver,
                                   collection_args, aux, span,
                                   in_place, &result, &updated);
        if (writeback != 0xFFFFu &&
            updated.kind != FREYA_TYPE_VOID) {
            FreyaValue *target =
                &vm->stack[frame->base + writeback];
            FreyaValue old;
            while (target->kind == FREYA_TYPE_CELL ||
                   target->kind == FREYA_TYPE_REFERENCE) {
                target = &target->array->items[0];
            }
            old = *target;
            *target = updated;
            freya_value_release(old);
        } else {
            freya_value_release(updated);
        }
        freya_vm_cap_roots_pop(vm, argc);
        freya_vm_push(vm, result);
        return;
    }
    if (method == FREYA_CORE_CONTAINER_CLONE ||
        method == FREYA_CORE_CONTAINER_SHARE) {
        result = method == FREYA_CORE_CONTAINER_CLONE
                     ? freya_vm_container_clone(&receiver)
                     : freya_vm_container_share(&receiver);
        freya_vm_cap_roots_clear(vm, argc);
        for (i = 0; i < argc; i++) {
            freya_value_release(args[i]);
        }
        freya_vm_cap_roots_pop(vm, argc);
        freya_vm_push(vm, result);
        return;
    }

    switch (method) {
    case FREYA_CORE_ITER_MAP:
    case FREYA_CORE_ITER_FILTER: {
        FreyaValue state = freya_vm_make_iterator_state(
            method == FREYA_CORE_ITER_MAP ? FREYA_ITER_MAP : FREYA_ITER_FILTER,
            4);
        state.array->items[1] = receiver;
        state.array->items[2] = args[1];
        result = state;
        freya_vm_cap_roots_pop(vm, argc);
        freya_vm_push(vm, result);
        return;
    }
    case FREYA_CORE_ITER_TAKE:
    case FREYA_CORE_ITER_SKIP: {
        FreyaValue state = freya_vm_make_iterator_state(
            method == FREYA_CORE_ITER_TAKE ? FREYA_ITER_TAKE : FREYA_ITER_SKIP,
            4);
        state.array->items[1] = receiver;
        state.array->items[2] = args[1];
        result = state;
        freya_vm_cap_roots_pop(vm, argc);
        freya_vm_push(vm, result);
        return;
    }
    case FREYA_CORE_ITER_ENUMERATE: {
        FreyaValue state = freya_vm_make_iterator_state(FREYA_ITER_ENUMERATE, 4);
        state.array->items[1] = receiver;
        state.array->items[2] = freya_value_integer(0);
        state.array->items[3] = freya_value_integer(aux);
        freya_vm_cap_roots_pop(vm, argc);
        freya_vm_push(vm, state);
        return;
    }
    case FREYA_CORE_ITER_ZIP: {
        FreyaValue state = freya_vm_make_iterator_state(FREYA_ITER_ZIP, 4);
        state.array->items[1] = receiver;
        state.array->items[2] = args[1];
        state.array->items[3] = freya_value_integer(aux);
        freya_vm_cap_roots_pop(vm, argc);
        freya_vm_push(vm, state);
        return;
    }
    case FREYA_CORE_ITER_COLLECT: {
        FreyaValue element;
        size_t count = 0;
        size_t capacity = 0;
        FreyaValue *items = NULL;
        while (freya_vm_iter_next_raw(vm, receiver, span, &element)) {
            if (count == capacity) {
                capacity = capacity == 0 ? 8 : capacity * 2;
                items = (FreyaValue *)freya_vm_xrealloc(
                    items, capacity * sizeof *items);
            }
            items[count++] = element;
        }
        result = freya_value_array(count);
        if (count > 0) {
            memcpy(result.array->items, items,
                   count * sizeof *result.array->items);
        }
        free(items);
        break;
    }
    case FREYA_CORE_ITER_COUNT: {
        FreyaValue element;
        int64_t count = 0;
        while (freya_vm_iter_next_raw(vm, receiver, span, &element)) {
            freya_value_release(element);
            count++;
        }
        result = freya_value_integer(count);
        break;
    }
    case FREYA_CORE_ITER_SUM_INTEGER: {
        FreyaValue element;
        FreyaTypeKind kind = (FreyaTypeKind)aux;
        int64_t sum = 0;
        uint64_t usum = 0;
        while (freya_vm_iter_next_raw(vm, receiver, span, &element)) {
            if (kind == FREYA_TYPE_U64) {
                uint64_t next = usum + element.uint_value;
                if (next < usum) {
                    freya_vm_runtime_error(vm, span,
                        FREYA_DIAG_RUNTIME_ARITHMETIC,
                                           "integer overflow");
                    break;
                }
                usum = next;
            } else {
                int64_t next;
                if (freya_add_overflows(sum, element.integer_value,
                                        &next) ||
                    (kind == FREYA_TYPE_I32 &&
                     (next < INT32_MIN || next > INT32_MAX)) ||
                    (kind == FREYA_TYPE_U32 &&
                     next > (int64_t)UINT32_MAX)) {
                    freya_vm_runtime_error(vm, span,
                        FREYA_DIAG_RUNTIME_ARITHMETIC,
                                           "integer overflow");
                    break;
                }
                sum = next;
            }
        }
        result = kind == FREYA_TYPE_U64
                     ? freya_value_u64(usum)
                     : freya_value_sized_integer(kind, sum);
        break;
    }
    case FREYA_CORE_ITER_SUM_FLOAT: {
        FreyaValue element;
        FreyaTypeKind kind = (FreyaTypeKind)aux;
        double sum = 0.0;
        float fsum = 0.0f;
        while (freya_vm_iter_next_raw(vm, receiver, span, &element)) {
            if (kind == FREYA_TYPE_F32) {
                fsum += (float)element.float_value;
            } else {
                sum += element.float_value;
            }
        }
        result = kind == FREYA_TYPE_F32 ? freya_value_f32(fsum)
                                        : freya_value_float(sum);
        break;
    }
    case FREYA_CORE_ITER_ANY:
    case FREYA_CORE_ITER_ALL: {
        FreyaValue element;
        int outcome = method == FREYA_CORE_ITER_ALL;
        while (freya_vm_iter_next_raw(vm, receiver, span, &element)) {
            FreyaValue verdict =
                freya_vm_call_closure_sync(vm, args[1], &element, 1, span);
            int value = !vm->failed && verdict.boolean_value;
            freya_value_release(verdict);
            if (vm->failed) break;
            if (method == FREYA_CORE_ITER_ANY && value) {
                outcome = 1;
                break;
            }
            if (method == FREYA_CORE_ITER_ALL && !value) {
                outcome = 0;
                break;
            }
        }
        result = freya_value_boolean(outcome);
        break;
    }
    case FREYA_CORE_ITER_FIND: {
        FreyaValue element;
        result = freya_vm_option_value(vm, aux, 0, freya_value_void());
        while (freya_vm_iter_next_raw(vm, receiver, span, &element)) {
            FreyaValue copy = freya_value_retain(element);
            FreyaValue verdict =
                freya_vm_call_closure_sync(vm, args[1], &copy, 1, span);
            int value = !vm->failed && verdict.boolean_value;
            freya_value_release(verdict);
            if (vm->failed) {
                freya_value_release(element);
                break;
            }
            if (value) {
                freya_value_release(result);
                result = freya_vm_option_value(vm, aux, 1, element);
                break;
            }
            freya_value_release(element);
        }
        break;
    }
    case FREYA_CORE_ITER_FOR_EACH: {
        FreyaValue element;
        while (freya_vm_iter_next_raw(vm, receiver, span, &element)) {
            FreyaValue verdict =
                freya_vm_call_closure_sync(vm, args[1], &element, 1, span);
            freya_value_release(verdict);
            if (vm->failed) break;
        }
        result = freya_value_void();
        break;
    }
    case FREYA_CORE_ITER_FOLD: {
        FreyaValue element;
        FreyaValue accumulator = args[1];
        args[1] = freya_value_void();
        while (freya_vm_iter_next_raw(vm, receiver, span, &element)) {
            FreyaValue call_args[2];
            call_args[0] = accumulator;
            call_args[1] = element;
            accumulator = freya_vm_call_closure_sync(vm, args[2], call_args,
                                                     2, span);
            if (vm->failed) break;
        }
        result = accumulator;
        break;
    }
    case FREYA_CORE_OPTION_IS_SOME:
        result = freya_value_boolean(receiver.enum_variant == 0);
        break;
    case FREYA_CORE_OPTION_IS_NONE:
        result = freya_value_boolean(receiver.enum_variant != 0);
        break;
    case FREYA_CORE_OPTION_VALUE_OR:
        result = receiver.enum_variant == 0
                     ? freya_value_enum_payload_retained(&receiver)
                     : freya_value_retain(args[1]);
        break;
    case FREYA_CORE_OPTION_MAP:
        if (receiver.enum_variant != 0) {
            result = freya_vm_option_value(vm, aux, 0, freya_value_void());
        } else {
            FreyaValue element = freya_value_enum_payload_retained(&receiver);
            FreyaValue mapped =
                freya_vm_call_closure_sync(vm, args[1], &element, 1, span);
            result = freya_vm_option_value(vm, aux, 1, mapped);
        }
        break;
    case FREYA_CORE_OPTION_AND_THEN:
        if (receiver.enum_variant != 0) {
            result = freya_value_retain(receiver);
        } else {
            FreyaValue element = freya_value_enum_payload_retained(&receiver);
            result = freya_vm_call_closure_sync(vm, args[1], &element, 1, span);
        }
        break;
    case FREYA_CORE_RESULT_IS_SUCCESS:
        result = freya_value_boolean(receiver.enum_variant == 0);
        break;
    case FREYA_CORE_RESULT_IS_FAILURE:
        result = freya_value_boolean(receiver.enum_variant != 0);
        break;
    case FREYA_CORE_RESULT_VALUE_OR:
        result = receiver.enum_variant == 0
                     ? freya_value_enum_payload_retained(&receiver)
                     : freya_value_retain(args[1]);
        break;
    case FREYA_CORE_RESULT_MAP:
        if (receiver.enum_variant != 0) {
            result = freya_value_enum(vm->program->enums[aux], 1,
                                      freya_value_enum_payload_retained(&receiver));
        } else {
            FreyaValue element = freya_value_enum_payload_retained(&receiver);
            FreyaValue mapped =
                freya_vm_call_closure_sync(vm, args[1], &element, 1, span);
            result = freya_value_enum(vm->program->enums[aux], 0, mapped);
        }
        break;
    case FREYA_CORE_RESULT_AND_THEN:
        if (receiver.enum_variant != 0) {
            result = freya_value_retain(receiver);
        } else {
            FreyaValue element = freya_value_enum_payload_retained(&receiver);
            result = freya_vm_call_closure_sync(vm, args[1], &element, 1, span);
        }
        break;
    case FREYA_CORE_ARRAY_PUSH: {
        if (freya_value_is_shared(&receiver)) {
            FreyaValue *backing = &receiver.array->items[0];
            freya_value_array_reserve(backing,
                                      backing->array->length + 1);
            backing->array->items[backing->array->length] =
                freya_value_retain(args[1]);
            backing->array->length++;
            result = receiver;
            args[0] = freya_value_void();
        } else if (freya_vm_receiver_unique(vm, frame, writeback, receiver)) {
            freya_value_array_reserve(&receiver,
                                      receiver.array->length + 1);
            array_refresh_writeback(vm, frame, writeback, receiver);
            receiver.array->items[receiver.array->length] =
                freya_value_retain(args[1]);
            receiver.array->length++;
            result = receiver;
            args[0] = freya_value_void();
        } else {
            FreyaValue grown =
                array_copy(receiver, receiver.array->length + 1);
            grown.array->items[receiver.array->length] =
                freya_value_retain(args[1]);
            result = grown;
        }
        break;
    }
    case FREYA_CORE_ARRAY_POP: {
        FreyaValue *backing = freya_value_is_shared(&receiver)
                                  ? &receiver.array->items[0]
                                  : &receiver;
        if (freya_value_is_shared(&receiver) ||
            freya_vm_receiver_unique(vm, frame, writeback, receiver)) {
            if (backing->array->length == 0) {
                result = freya_vm_option_value(vm, aux, 0, freya_value_void());
            } else {
                FreyaValue last = backing->array
                                      ->items[backing->array->length - 1];
                backing->array->length--;
                backing->array->items[backing->array->length] =
                    freya_value_void();
                result = freya_vm_option_value(vm, aux, 1, last);
            }
            /* Receiver stays in args[0] for the writeback below. */
        } else if (receiver.array->length == 0) {
            result = freya_vm_option_value(vm, aux, 0, freya_value_void());
            args[0] = array_copy(receiver, receiver.array->length);
            freya_value_release(receiver);
            receiver = args[0];
        } else {
            FreyaValue shrunk =
                array_copy(receiver, receiver.array->length - 1);
            result = freya_vm_option_value(
                vm, aux, 1,
                freya_value_retain(
                    receiver.array->items[receiver.array->length - 1]));
            args[0] = shrunk;
            freya_value_release(receiver);
            receiver = shrunk;
        }
        break;
    }
    case FREYA_CORE_ARRAY_INSERT: {
        int64_t index = args[1].integer_value;
        size_t at;
        size_t length = freya_array_length(&receiver);
        FreyaValue grown;
        if (index < 0 || (uint64_t)index > length) {
            freya_vm_runtime_error(vm, span,
                FREYA_DIAG_RUNTIME_BOUNDS, "insert index out of bounds");
            result = freya_value_void();
            break;
        }
        at = (size_t)index;
        if (freya_value_is_shared(&receiver)) {
            FreyaValue *backing = &receiver.array->items[0];
            freya_value_array_reserve(backing, length + 1);
            memmove(backing->array->items + at + 1,
                    backing->array->items + at,
                    (length - at) * sizeof *backing->array->items);
            backing->array->items[at] = freya_value_retain(args[2]);
            backing->array->length++;
            result = receiver;
            args[0] = freya_value_void();
            break;
        }
        if (freya_vm_receiver_unique(vm, frame, writeback, receiver)) {
            freya_value_array_reserve(&receiver, length + 1);
            array_refresh_writeback(vm, frame, writeback, receiver);
            memmove(receiver.array->items + at + 1,
                    receiver.array->items + at,
                    (length - at) * sizeof *receiver.array->items);
            receiver.array->items[at] = freya_value_retain(args[2]);
            receiver.array->length++;
            result = receiver;
            args[0] = freya_value_void();
            break;
        }
        grown = freya_value_array(length + 1);
        for (i = 0; i < at; i++) {
            grown.array->items[i] =
                freya_value_retain(receiver.array->items[i]);
        }
        grown.array->items[at] = freya_value_retain(args[2]);
        for (i = at; i < length; i++) {
            grown.array->items[i + 1] =
                freya_value_retain(receiver.array->items[i]);
        }
        result = grown;
        break;
    }
    case FREYA_CORE_ARRAY_REMOVE: {
        int64_t index = args[1].integer_value;
        size_t at;
        size_t length = freya_array_length(&receiver);
        FreyaValue shrunk;
        size_t write = 0;
        if (index < 0 || (uint64_t)index >= length) {
            result = freya_vm_option_value(vm, aux, 0, freya_value_void());
            if (!freya_value_is_shared(&receiver) &&
                !freya_vm_receiver_unique(vm, frame, writeback, receiver)) {
                args[0] = array_copy(receiver, length);
                freya_value_release(receiver);
                receiver = args[0];
            }
            break;
        }
        at = (size_t)index;
        if (freya_value_is_shared(&receiver)) {
            FreyaValue *backing = &receiver.array->items[0];
            FreyaValue removed = backing->array->items[at];
            memmove(backing->array->items + at,
                    backing->array->items + at + 1,
                    (length - at - 1) * sizeof *backing->array->items);
            backing->array->length--;
            backing->array->items[backing->array->length] =
                freya_value_void();
            result = freya_vm_option_value(vm, aux, 1, removed);
            break;
        }
        if (freya_vm_receiver_unique(vm, frame, writeback, receiver)) {
            FreyaValue removed = receiver.array->items[at];
            memmove(receiver.array->items + at,
                    receiver.array->items + at + 1,
                    (length - at - 1) * sizeof *receiver.array->items);
            receiver.array->length--;
            receiver.array->items[receiver.array->length] =
                freya_value_void();
            result = freya_vm_option_value(vm, aux, 1, removed);
            break;
        }
        shrunk = freya_value_array(length - 1);
        for (i = 0; i < length; i++) {
            if (i != at) {
                shrunk.array->items[write++] =
                    freya_value_retain(receiver.array->items[i]);
            }
        }
        result = freya_vm_option_value(
            vm, aux, 1, freya_value_retain(receiver.array->items[at]));
        args[0] = shrunk;
        freya_value_release(receiver);
        receiver = shrunk;
        break;
    }
    case FREYA_CORE_ARRAY_CONTAINS: {
        int found = 0;
        size_t length = freya_array_length(&receiver);
        const FreyaValue *items = freya_array_items(&receiver);
        for (i = 0; i < length && !found; i++) {
            found = freya_vm_scalar_equal(&args[1], &items[i]);
        }
        result = freya_value_boolean(found);
        break;
    }
    case FREYA_CORE_ARRAY_SORT: {
        FreyaValue sorted;
        size_t length = freya_array_length(&receiver);
        int shared = freya_value_is_shared(&receiver);
        if (!shared && argc == 1 &&
            freya_vm_receiver_unique(vm, frame, writeback, receiver)) {
            sorted = freya_value_retain(receiver);
        } else {
            sorted = array_copy(receiver, length);
        }
        {
            FreyaValue *scratch = (FreyaValue *)freya_vm_xrealloc(
                NULL, (length == 0 ? 1 : length) * sizeof *scratch);
            if (argc == 2) {
                /* Comparator closures run synchronously and
                   can reach this array through a SHARED alias,
                   a captured or reference binding, or a field,
                   index, or payload place. Guard it for
                   exactly those calls by its exact identity:
                   the shell, the physical place slot, and the
                   logical root-plus-steps path the storeback
                   writes through. A bare copy at another place
                   shares only the spine and mutates freely. A
                   mutation attempt inside the comparator is a
                   runtime error, and this sort then installs
                   nothing, leaving the pre-sort contents. */
                FreyaSortGuard guard;
                memset(&guard, 0, sizeof guard);
                guard.prev = vm->sort_guard;
                guard.shell = shared ? receiver.array : NULL;
                guard.spine =
                    freya_array_backing(&receiver)->array;
                if (place != NULL) {
                    FreyaValue *root_slot =
                        &vm->stack[frame->base + place->root_slot];
                    FreyaValue *slot = place_deref_slot(root_slot);
                    uint16_t step;
                    guard.has_path = 1;
                    guard.root =
                        freya_vm_place_root_id(vm, root_slot);
                    guard.step_count = place->step_count;
                    guard.ids[0] = guard.root;
                    for (step = 0; step < place->step_count;
                         step++) {
                        guard.steps[step].kind =
                            place->kinds[step];
                        guard.steps[step].field =
                            place->fields[step];
                        guard.steps[step].index =
                            place->kinds[step] == 1
                                ? vm->stack[frame->base +
                                            place->index_slots[step]]
                                      .integer_value
                                : 0;
                        slot = slot == NULL
                                   ? NULL
                                   : place_child_slot(
                                         *slot,
                                         &guard.steps[step]);
                        guard.ids[step + 1] =
                            freya_vm_place_root_id(vm, slot);
                        slot = place_deref_slot(slot);
                    }
                    guard.place =
                        guard.ids[guard.step_count];
                } else if (writeback != 0xFFFFu) {
                    FreyaValue *slot =
                        &vm->stack[frame->base + writeback];
                    guard.has_path = 1;
                    guard.root =
                        freya_vm_place_root_id(vm, slot);
                    guard.place = guard.root;
                    guard.ids[0] = guard.root;
                }
                guard.mutation_failed = 0;
                vm->sort_guard = &guard;
                stable_sort(vm, sorted.array->items, scratch,
                            length, &args[1], span);
                vm->sort_guard = guard.prev;
                sort_mutation_failed = guard.mutation_failed;
            } else {
                stable_sort(vm, sorted.array->items, scratch,
                            length, NULL, span);
            }
            free(scratch);
        }
        if (sort_mutation_failed) {
            freya_value_release(sorted);
            result = freya_value_void();
        } else if (shared) {
            /* The sorted spine swaps into the shell, so every
               alias observes the new order. */
            FreyaValue old = receiver.array->items[0];
            receiver.array->items[0] = sorted;
            freya_value_release(old);
            result = freya_value_retain(receiver);
        } else {
            result = sorted;
        }
        break;
    }
    case FREYA_CORE_ARRAY_REVERSE: {
        size_t length = freya_array_length(&receiver);
        if (freya_value_is_shared(&receiver)) {
            FreyaValue *backing = &receiver.array->items[0];
            for (i = 0; i < length / 2; i++) {
                FreyaValue swap = backing->array->items[i];
                backing->array->items[i] =
                    backing->array->items[length - 1 - i];
                backing->array->items[length - 1 - i] = swap;
            }
            result = freya_value_retain(receiver);
        } else if (freya_vm_receiver_unique(vm, frame, writeback, receiver)) {
            for (i = 0; i < length / 2; i++) {
                FreyaValue swap = receiver.array->items[i];
                receiver.array->items[i] =
                    receiver.array->items[length - 1 - i];
                receiver.array->items[length - 1 - i] = swap;
            }
            result = freya_value_retain(receiver);
        } else {
            FreyaValue reversed = freya_value_array(length);
            for (i = 0; i < length; i++) {
                reversed.array->items[i] = freya_value_retain(
                    receiver.array->items[length - 1 - i]);
            }
            result = reversed;
        }
        break;
    }
    case FREYA_CORE_ARRAY_CLEAR: {
        if (freya_value_is_shared(&receiver) ||
            freya_vm_receiver_unique(vm, frame, writeback, receiver)) {
            FreyaValue *backing =
                freya_value_is_shared(&receiver)
                    ? &receiver.array->items[0]
                    : &receiver;
            size_t length = backing->array->length;
            backing->array->length = 0;
            for (i = 0; i < length; i++) {
                FreyaValue old = backing->array->items[i];
                backing->array->items[i] = freya_value_void();
                freya_value_release(old);
            }
            result = receiver;
            args[0] = freya_value_void();
        } else {
            result = freya_value_array(0);
        }
        break;
    }
    case FREYA_CORE_ARRAY_JOIN: {
        size_t total = 0;
        size_t at = 0;
        size_t length = freya_array_length(&receiver);
        const FreyaValue *items = freya_array_items(&receiver);
        char *buffer;
        for (i = 0; i < length; i++) {
            total += items[i].string->length;
            if (i > 0) total += args[1].string->length;
        }
        result = freya_value_string_buffer(total, &buffer);
        for (i = 0; i < length; i++) {
            FreyaValue part = items[i];
            if (i > 0) {
                memcpy(buffer + at, args[1].string->data,
                       args[1].string->length);
                at += args[1].string->length;
            }
            memcpy(buffer + at, part.string->data, part.string->length);
            at += part.string->length;
        }
        break;
    }
    case FREYA_CORE_STRING_SPLIT: {
        const char *data = receiver.string->data;
        size_t length = receiver.string->length;
        const char *sep = args[1].string->data;
        size_t sep_length = args[1].string->length;
        result = freya_value_array_with_capacity(0, 8);
        if (sep_length == 0) {
            size_t at = 0;
            while (at < length) {
                uint32_t codepoint = 0;
                size_t step =
                    freya_utf8_decode(data + at, length - at, &codepoint);
                split_push(&result, string_slice_value(data + at, step));
                at += step;
            }
        } else {
            size_t from = 0;
            for (;;) {
                size_t at;
                if (!freya_vm_find_substring(data, length, sep,
                                             sep_length, from, &at)) {
                    split_push(&result, string_slice_value(
                                            data + from, length - from));
                    break;
                }
                split_push(&result,
                           string_slice_value(data + from, at - from));
                from = at + sep_length;
            }
        }
        break;
    }
    case FREYA_CORE_STRING_TRIM: {
        const char *data = receiver.string->data;
        size_t start = 0;
        size_t end = receiver.string->length;
        while (start < end) {
            uint32_t codepoint = 0;
            size_t step =
                freya_utf8_decode(data + start, end - start, &codepoint);
            if (!freya_utf8_is_space(codepoint)) break;
            start += step;
        }
        /* Walk the trailing edge backwards over continuation
           bytes to each codepoint start. Rescanning from start
           for every trailing space made trim quadratic on
           space-padded input. */
        while (end > start) {
            size_t at = end - 1;
            uint32_t codepoint = 0;
            while (at > start &&
                   ((unsigned char)data[at] & 0xC0) == 0x80) {
                at--;
            }
            freya_utf8_decode(data + at, end - at, &codepoint);
            if (!freya_utf8_is_space(codepoint)) break;
            end = at;
        }
        result = string_slice_value(data + start, end - start);
        break;
    }
    case FREYA_CORE_STRING_STARTS_WITH:
        result = freya_value_boolean(
            args[1].string->length <= receiver.string->length &&
            memcmp(receiver.string->data, args[1].string->data,
                   args[1].string->length) == 0);
        break;
    case FREYA_CORE_STRING_ENDS_WITH:
        result = freya_value_boolean(
            args[1].string->length <= receiver.string->length &&
            memcmp(receiver.string->data + receiver.string->length -
                       args[1].string->length,
                   args[1].string->data, args[1].string->length) == 0);
        break;
    case FREYA_CORE_STRING_CONTAINS: {
        size_t at;
        result = freya_value_boolean(freya_vm_find_substring(
            receiver.string->data, receiver.string->length,
            args[1].string->data, args[1].string->length, 0, &at));
        break;
    }
    case FREYA_CORE_STRING_REPLACE: {
        const char *data = receiver.string->data;
        size_t length = receiver.string->length;
        const char *needle = args[1].string->data;
        size_t needle_length = args[1].string->length;
        const char *replacement = args[2].string->data;
        size_t replacement_length = args[2].string->length;
        size_t from = 0;
        size_t total = 0;
        size_t at;
        char *buffer;
        size_t write = 0;
        if (needle_length == 0) {
            result = freya_value_retain(receiver);
            break;
        }
        while (freya_vm_find_substring(data, length, needle, needle_length, from, &at)) {
            total += (at - from) + replacement_length;
            from = at + needle_length;
        }
        total += length - from;
        result = freya_value_string_buffer(total, &buffer);
        from = 0;
        while (freya_vm_find_substring(data, length, needle, needle_length, from, &at)) {
            memcpy(buffer + write, data + from, at - from);
            write += at - from;
            memcpy(buffer + write, replacement, replacement_length);
            write += replacement_length;
            from = at + needle_length;
        }
        memcpy(buffer + write, data + from, length - from);
        break;
    }
    case FREYA_CORE_STRING_UPPER:
    case FREYA_CORE_STRING_LOWER: {
        const char *data = receiver.string->data;
        size_t length = receiver.string->length;
        char *buffer;
        int upper = method == FREYA_CORE_STRING_UPPER;
        /* ASCII case mapping keeps the byte length and takes
           the assembly kernel. Anything else takes the full
           Unicode mapping, whose result may be longer or
           shorter than the receiver (sharp s to SS, U+0130 to
           i plus U+0307), so its buffer is sized after mapping
           instead of allocating a same-length string first and
           discarding it. */
        if (freya_utf8_is_ascii(data, length)) {
            result = freya_value_string_buffer(length, &buffer);
            freya_ascii_case(data, buffer, length, upper);
        } else {
            size_t mapped_length = 0;
            char *mapped = freya_utf8_case_map(data, length, upper,
                                               &mapped_length);
            result = freya_value_string_buffer(mapped_length,
                                               &buffer);
            memcpy(buffer, mapped, mapped_length);
            free(mapped);
        }
        break;
    }
    case FREYA_CORE_STRING_BYTE_LEN:
        result = freya_value_integer((int64_t)receiver.string->length);
        break;
    case FREYA_CORE_STRING_BYTES: {
        size_t length = receiver.string->length;
        result = freya_value_array(length);
        for (i = 0; i < length; i++) {
            result.array->items[i] = freya_value_integer(
                (unsigned char)receiver.string->data[i]);
        }
        break;
    }
    case FREYA_CORE_STRING_BYTE_AT: {
        int64_t index = args[1].integer_value;
        if (index < 0 || (uint64_t)index >= receiver.string->length) {
            char message[128];
            snprintf(message, sizeof message,
                     "byte index %lld is out of bounds for byte "
                     "length %zu",
                     (long long)index, receiver.string->length);
            freya_vm_runtime_error(vm, span,
                FREYA_DIAG_RUNTIME_BOUNDS, message);
            result = freya_value_void();
        } else {
            result = freya_value_integer(
                (unsigned char)receiver.string->data[index]);
        }
        break;
    }
    case FREYA_CORE_STRING_CHARS: {
        const char *data = receiver.string->data;
        size_t length = receiver.string->length;
        size_t at = 0;
        size_t index = 0;
        result = freya_value_array(freya_utf8_count(data, length));
        while (at < length) {
            uint32_t codepoint = 0;
            at += freya_utf8_decode(data + at, length - at, &codepoint);
            result.array->items[index++] = freya_value_character(codepoint);
        }
        break;
    }
    case FREYA_CORE_STRING_PARSE_INTEGER:
    case FREYA_CORE_STRING_PARSE_I32:
    case FREYA_CORE_STRING_PARSE_U32:
    case FREYA_CORE_STRING_PARSE_U64: {
        const char *data = receiver.string->data;
        size_t length = receiver.string->length;
        size_t at = 0;
        int negative = 0;
        uint64_t value = 0;
        const char *reason = NULL;
        char reason_buffer[128];
        FreyaTypeKind target =
            method == FREYA_CORE_STRING_PARSE_INTEGER   ? FREYA_TYPE_INTEGER
            : method == FREYA_CORE_STRING_PARSE_I32 ? FREYA_TYPE_I32
            : method == FREYA_CORE_STRING_PARSE_U32 ? FREYA_TYPE_U32
                                                    : FREYA_TYPE_U64;
        const char *target_name =
            target == FREYA_TYPE_INTEGER   ? "integer"
            : target == FREYA_TYPE_I32 ? "i32"
            : target == FREYA_TYPE_U32 ? "u32"
                                       : "u64";
        /* Hand-rolled on purpose: the string is length-bounded
           and may contain NUL bytes, the sign rules differ per
           target kind (-0 is accepted for unsigned, other
           negatives are not), and each kind has its own range.
           No single strto* call expresses that. The Failure names
           the input (bounded) and the reason class: empty,
           sign with no digits, the unexpected byte and its
           offset, or out of range for the target. */
        if (length == 0) {
            reason = "input is empty";
        }
        if (reason == NULL && at < length &&
            (data[at] == '+' || data[at] == '-')) {
            negative = data[at] == '-';
            at++;
        }
        if (reason == NULL && at == length) {
            reason = "sign with no digits";
        }
        for (; reason == NULL && at < length; at++) {
            unsigned digit;
            if (!isdigit((unsigned char)data[at])) {
                char byte_text[8];
                parse_byte_text(byte_text, sizeof byte_text,
                                (unsigned char)data[at]);
                snprintf(reason_buffer, sizeof reason_buffer,
                         "unexpected character %s at byte %zu",
                         byte_text, at);
                reason = reason_buffer;
                break;
            }
            digit = (unsigned)(data[at] - '0');
            if (value > (UINT64_MAX - digit) / 10) {
                snprintf(reason_buffer, sizeof reason_buffer,
                         "value is out of range for %s",
                         target_name);
                reason = reason_buffer;
                break;
            }
            value = value * 10 + digit;
        }
        if (reason == NULL) {
            int in_range;
            if (target == FREYA_TYPE_U64) {
                in_range = !negative || value == 0;
            } else if (target == FREYA_TYPE_U32) {
                in_range =
                    (!negative || value == 0) && value <= UINT32_MAX;
            } else if (target == FREYA_TYPE_I32) {
                in_range = negative
                               ? value <= (uint64_t)INT32_MAX + 1
                               : value <= (uint64_t)INT32_MAX;
            } else {
                in_range = negative
                               ? value <= (uint64_t)INT64_MAX + 1
                               : value <= (uint64_t)INT64_MAX;
            }
            if (!in_range) {
                snprintf(reason_buffer, sizeof reason_buffer,
                         negative && value != 0 &&
                                 (target == FREYA_TYPE_U32 ||
                                  target == FREYA_TYPE_U64)
                             ? "negative value is out of range "
                               "for %s"
                             : "value is out of range for %s",
                         target_name);
                reason = reason_buffer;
            }
        }
        if (reason != NULL) {
            result = parse_error_value(vm->program->enums[aux],
                                       "integer", data, length,
                                       reason);
        } else if (target == FREYA_TYPE_U64) {
            result = freya_value_enum(vm->program->enums[aux], 0,
                                      freya_value_u64(value));
        } else {
            int64_t number = negative
                                 ? (value == (uint64_t)INT64_MAX + 1
                                        ? INT64_MIN
                                        : -(int64_t)value)
                                 : (int64_t)value;
            result = freya_value_enum(
                vm->program->enums[aux], 0,
                freya_value_sized_integer(target, number));
        }
        break;
    }
    case FREYA_CORE_STRING_PARSE_FLOAT:
    case FREYA_CORE_STRING_PARSE_F32: {
        const char *data = receiver.string->data;
        size_t length = receiver.string->length;
        size_t at = 0;
        size_t digits = 0;
        const char *reason = NULL;
        char reason_buffer[128];
        double value = 0.0;
        const char *target_name =
            method == FREYA_CORE_STRING_PARSE_F32 ? "f32"
                                                  : "float";
        /* The decimal grammar: strtod
           alone would also take hexadecimal floats and
           inf/nan, which the language rejects. The Failure
           names the input (bounded) and the reason class. */
        if (length == 0) {
            reason = "input is empty";
        }
        if (reason == NULL && at < length &&
            (data[at] == '+' || data[at] == '-')) {
            at++;
        }
        while (reason == NULL && at < length &&
               isdigit((unsigned char)data[at])) {
            at++;
            digits++;
        }
        if (reason == NULL && at < length && data[at] == '.') {
            at++;
            while (at < length &&
                   isdigit((unsigned char)data[at])) {
                at++;
                digits++;
            }
        }
        if (reason == NULL && digits == 0) {
            if (at < length) {
                char byte_text[8];
                parse_byte_text(byte_text, sizeof byte_text,
                                (unsigned char)data[at]);
                snprintf(reason_buffer, sizeof reason_buffer,
                         "unexpected character %s at byte %zu",
                         byte_text, at);
                reason = reason_buffer;
            } else if (length > 0 && data[length - 1] == '.') {
                reason = "decimal point with no digits";
            } else {
                reason = "sign with no digits";
            }
        }
        if (reason == NULL && at < length &&
            (data[at] == 'e' || data[at] == 'E')) {
            size_t exponent_digits = 0;
            at++;
            if (at < length &&
                (data[at] == '+' || data[at] == '-')) {
                at++;
            }
            while (at < length &&
                   isdigit((unsigned char)data[at])) {
                at++;
                exponent_digits++;
            }
            if (exponent_digits == 0) {
                reason = "exponent with no digits";
            }
        }
        if (reason == NULL && at != length) {
            char byte_text[8];
            parse_byte_text(byte_text, sizeof byte_text,
                            (unsigned char)data[at]);
            snprintf(reason_buffer, sizeof reason_buffer,
                     "unexpected character %s at byte %zu",
                     byte_text, at);
            reason = reason_buffer;
        }
        if (reason == NULL) {
            char *copy = (char *)malloc(length + 1);
            if (copy == NULL) {
                reason = "out of memory";
            } else {
                memcpy(copy, data, length);
                copy[length] = '\0';
                value = strtod(copy, NULL);
                free(copy);
                if (!isfinite(value) ||
                    (method == FREYA_CORE_STRING_PARSE_F32 &&
                     isinf((float)value))) {
                    snprintf(reason_buffer,
                             sizeof reason_buffer,
                             "value is out of range for %s",
                             target_name);
                    reason = reason_buffer;
                }
            }
        }
        if (reason != NULL) {
            result = parse_error_value(vm->program->enums[aux],
                                       "float", data, length,
                                       reason);
        } else {
            result = freya_value_enum(
                vm->program->enums[aux], 0,
                method == FREYA_CORE_STRING_PARSE_F32
                    ? freya_value_f32((float)value)
                    : freya_value_float(value));
        }
        break;
    }
    case FREYA_CORE_WRAPPING_ADD:
    case FREYA_CORE_WRAPPING_SUB:
    case FREYA_CORE_WRAPPING_MUL: {
        /* Explicit wrapping arithmetic modulo 2^width. */
        if (receiver.kind == FREYA_TYPE_U64) {
            uint64_t a = receiver.uint_value;
            uint64_t b = args[1].uint_value;
            result = freya_value_u64(
                method == FREYA_CORE_WRAPPING_ADD ? a + b
                : method == FREYA_CORE_WRAPPING_SUB ? a - b
                                                    : a * b);
        } else {
            uint64_t mask = receiver.kind == FREYA_TYPE_I32 ||
                                    receiver.kind == FREYA_TYPE_U32
                                ? UINT64_C(0xFFFFFFFF)
                                : UINT64_MAX;
            uint64_t a = (uint64_t)receiver.integer_value & mask;
            uint64_t b = (uint64_t)args[1].integer_value & mask;
            uint64_t bits = (method == FREYA_CORE_WRAPPING_ADD
                                 ? a + b
                                 : method == FREYA_CORE_WRAPPING_SUB
                                       ? a - b
                                       : a * b) &
                            mask;
            result = freya_value_sized_integer(
                receiver.kind,
                receiver.kind == FREYA_TYPE_I32
                    ? (int64_t)(int32_t)(uint32_t)bits
                    : (int64_t)bits);
        }
        break;
    }
    case FREYA_CORE_TASK_CANCEL:
        result = freya_value_boolean(freya_vm_task_cancel(vm, receiver));
        break;
    case FREYA_CORE_TASK_IS_DONE:
    case FREYA_CORE_FUTURE_IS_DONE:
        result = freya_value_boolean(freya_vm_future_is_done(receiver));
        break;
    case FREYA_CORE_CHANNEL_SEND:
        result = freya_value_boolean(
            freya_vm_channel_send(vm, receiver, args[1], span));
        break;
    case FREYA_CORE_CHANNEL_RECV:
        result = freya_vm_channel_recv(vm, receiver, aux, 1, span);
        break;
    case FREYA_CORE_CHANNEL_TRY_RECV:
        result = freya_vm_channel_recv(vm, receiver, aux, 0, span);
        break;
    case FREYA_CORE_CHANNEL_CLOSE:
        freya_vm_channel_close(receiver);
        result = freya_value_void();
        break;
    case FREYA_CORE_CHANNEL_IS_CLOSED:
        result = freya_value_boolean(freya_vm_channel_is_closed(receiver));
        break;
    case FREYA_CORE_JOIN_HANDLE_JOIN:
        result = freya_vm_join_handle_join(vm, receiver, aux, span);
        break;
    case FREYA_CORE_CALLBACK_RELEASE:
    case FREYA_CORE_CALLBACK_IS_RELEASED:
    case FREYA_CORE_CALLBACK_PTR:
        result = freya_vm_callback_method(vm, method, receiver, span);
        break;
    default:
        /* Collection methods return above. */
        break;
    }

    if (writeback != 0xFFFFu) {
        FreyaValue *target = &vm->stack[frame->base + writeback];
        FreyaValue updated;
        if (method == FREYA_CORE_ARRAY_POP ||
            method == FREYA_CORE_ARRAY_REMOVE) {
            updated = receiver;
            args[0] = freya_value_void();
        } else if (method == FREYA_CORE_ARRAY_SORT ||
                   method == FREYA_CORE_ARRAY_REVERSE) {
            updated = freya_value_retain(result);
        } else {
            updated = result;
            result = freya_value_void();
        }
        if (updated.kind != FREYA_TYPE_VOID) {
            /* Store before releasing the old value: a cell
               target is a heap slot, and release can collect
               synchronously. A void updated value is the
               recorded-error result (insert out of bounds):
               the receiver place keeps its value. */
            while (target->kind == FREYA_TYPE_CELL ||
                   target->kind == FREYA_TYPE_REFERENCE) {
                target = &target->array->items[0];
            }
            {
                FreyaValue old = *target;
                *target = updated;
                if (vm->sort_guard != NULL &&
                    updated.kind == FREYA_TYPE_ARRAY) {
                    /* An allowed ancestor array mutation may
                       have cloned or grown the backing; the
                       sorted place slot moved with it. */
                    FreyaPlacePath path;
                    memset(&path, 0, sizeof path);
                    path.has_path = 1;
                    path.root =
                        freya_vm_place_root_id(vm, target);
                    path.slot = path.root;
                    freya_vm_sort_guard_array_cloned(
                        vm, &path, target, updated);
                }
                freya_value_release(old);
            }
        }
    }
    freya_vm_cap_roots_clear(vm, argc);
    for (i = 0; i < argc; i++) {
        freya_value_release(args[i]);
    }
    freya_vm_cap_roots_pop(vm, argc);
    freya_vm_push(vm, result);
}
