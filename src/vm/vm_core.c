#include "vm/internal.h"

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

/* Copy-on-write uniqueness for array mutating methods. The
   documented semantics write back a new array so aliases never
   observe push/pop/insert/remove/sort/reverse; mutating in place
   is indistinguishable exactly when no alias can observe it:
   either the receiver temporary is the sole owner (refcount 1),
   or the only other owner is the writeback local itself (or its
   captured mutable-variable cell slot) holding this same array (refcount 2).
   Any alias, iterator source, cell, element, or closure capture
   of the array itself adds a reference and forces the copy.
   Returns the writeback slot (cell-aware) or NULL. The pointer
   is only valid until the VM stack can move, so callers refresh
   it after any call; growth itself does not move the stack. */
static FreyaValue *array_writeback_slot(FreyaVm *vm, FreyaVmFrame *frame,
                                        uint16_t writeback) {
    FreyaValue *target;
    if (writeback == 0xFFFFu) {
        return NULL;
    }
    target = &vm->stack[frame->base + writeback];
    while (target->kind == FREYA_TYPE_CELL ||
           target->kind == FREYA_TYPE_REFERENCE) {
        target = &target->array->items[0];
    }
    return target;
}

static int array_receiver_unique(FreyaVm *vm, FreyaVmFrame *frame,
                                 uint16_t writeback, FreyaValue receiver) {
    FreyaValue *slot;
    if (receiver.array->refcount == 1) {
        return 1;
    }
    if (receiver.array->refcount != 2) {
        return 0;
    }
    slot = array_writeback_slot(vm, frame, writeback);
    return slot != NULL && slot->kind == receiver.kind &&
           slot->array == receiver.array;
}

/* After in-place growth the array object may have moved; point
   the writeback slot at the new address immediately so no stale
   copy of the old pointer survives into allocation or writeback.
   Ownership is unchanged: slot and receiver temporary remain the
   two owners the uniqueness proof counted. */
static void array_refresh_writeback(FreyaVm *vm, FreyaVmFrame *frame,
                                    uint16_t writeback,
                                    FreyaValue receiver) {
    FreyaValue *slot = array_writeback_slot(vm, frame, writeback);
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
   mutation. A bare copy alias is a different array under
   value semantics: its mutation copy-on-writes and stands,
   so a bare spine match alone never blocks a core method or
   a plain binding store - only the sorted place, the SHARED
   shell, and a nested place the sort storeback overwrites
   block. */
static int sort_guard_place_matches(const FreyaSortGuard *guard,
                                    const FreyaValue *slot) {
    const FreyaValue *place = guard->place;
    while (place != NULL) {
        if (place == slot) {
            return 1;
        }
        if (place->kind != FREYA_TYPE_CELL &&
            place->kind != FREYA_TYPE_REFERENCE) {
            return 0;
        }
        /* A reference promotion during the comparator wraps
           the sorted place in a cell; writes through the
           alias land in the pointee slot inside it. */
        place = &place->array->items[0];
    }
    return 0;
}

int freya_vm_sort_guard_blocks_array(FreyaVm *vm, FreyaValue receiver,
                                     FreyaValue *writeback_place) {
    FreyaSortGuard *guard;
    int blocked = 0;
    if (vm->sort_guard == NULL || receiver.kind != FREYA_TYPE_ARRAY) {
        return 0;
    }
    for (guard = vm->sort_guard; guard != NULL; guard = guard->prev) {
        if (freya_value_is_shared(&receiver)
                ? guard->shell == receiver.array
                : writeback_place != NULL &&
                      sort_guard_place_matches(guard,
                                               writeback_place)) {
            guard->mutation_failed = 1;
            blocked = 1;
        }
    }
    return blocked;
}

int freya_vm_sort_guard_blocks_place(FreyaVm *vm, FreyaValue *slot,
                                     int nested) {
    FreyaSortGuard *guard;
    int blocked = 0;
    if (vm->sort_guard == NULL || slot == NULL) {
        return 0;
    }
    for (guard = vm->sort_guard; guard != NULL; guard = guard->prev) {
        if (sort_guard_place_matches(guard, slot) ||
            (nested && slot->kind == FREYA_TYPE_ARRAY &&
             !freya_value_is_shared(slot) &&
             guard->spine == slot->array)) {
            guard->mutation_failed = 1;
            blocked = 1;
        }
    }
    return blocked;
}

int freya_vm_sort_guard_blocks_crossing(FreyaVm *vm, FreyaValue *slot,
                                        uint16_t step,
                                        uint16_t step_count,
                                        int64_t index) {
    FreyaSortGuard *guard;
    int blocked = 0;
    if (vm->sort_guard == NULL || slot == NULL ||
        slot->kind != FREYA_TYPE_ARRAY) {
        return 0;
    }
    for (guard = vm->sort_guard; guard != NULL; guard = guard->prev) {
        int target = freya_value_is_shared(slot)
                         ? guard->shell == slot->array
                         : sort_guard_place_matches(guard, slot) ||
                               (step > 0 &&
                                guard->spine == slot->array);
        const FreyaValue *backing;
        FreyaValue element;
        if (!target) {
            continue;
        }
        if (step + 1 < step_count) {
            backing = freya_array_backing(slot);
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
                               FreyaSpan span) {
    FreyaValue args[3] = {freya_value_void(), freya_value_void(),
                          freya_value_void()};
    FreyaValue receiver;
    FreyaValue result = freya_value_void();
    int sort_mutation_failed = 0;
    size_t i;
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
            vm, receiver,
            array_writeback_slot(vm, frame, writeback))) {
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
    if (method >= FREYA_CORE_MAP_GET &&
        method <= FREYA_CORE_COLLECTION_CLEAR) {
        FreyaValue collection_args[3];
        FreyaValue updated = freya_value_void();
        int in_place = freya_value_is_shared(&receiver) ||
                       array_receiver_unique(vm, frame, writeback,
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
        } else if (array_receiver_unique(vm, frame, writeback, receiver)) {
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
            array_receiver_unique(vm, frame, writeback, receiver)) {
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
        if (array_receiver_unique(vm, frame, writeback, receiver)) {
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
                !array_receiver_unique(vm, frame, writeback, receiver)) {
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
        if (array_receiver_unique(vm, frame, writeback, receiver)) {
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
            array_receiver_unique(vm, frame, writeback, receiver)) {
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
                   a captured or reference binding, or a nested
                   place. Guard it for exactly those calls: a
                   mutation attempt inside the comparator is a
                   runtime error, and this sort then installs
                   nothing, leaving the pre-sort contents. A
                   plain local place needs no place identity -
                   the comparator cannot name it - and a field
                   or index place is caught by spine identity
                   at its store destination. */
                FreyaSortGuard guard;
                FreyaValue *slot =
                    writeback == 0xFFFFu
                        ? NULL
                        : &vm->stack[frame->base + writeback];
                guard.prev = vm->sort_guard;
                guard.shell = shared ? receiver.array : NULL;
                guard.spine =
                    freya_array_backing(&receiver)->array;
                guard.place =
                    slot != NULL &&
                            (slot->kind == FREYA_TYPE_CELL ||
                             slot->kind == FREYA_TYPE_REFERENCE)
                        ? array_writeback_slot(vm, frame, writeback)
                        : NULL;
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
        } else if (array_receiver_unique(vm, frame, writeback, receiver)) {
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
            array_receiver_unique(vm, frame, writeback, receiver)) {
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
