#include "vm/internal.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Builtins, closures, lazy iterator adapters, and core methods.
   Iterator state is a heap array whose first item is the adapter
   kind; see docs/grammar.md for the layout contract. Because state
   lives in the same heap graph as arrays and closure environments,
   the cycle collector covers cycles through adapters. */

static FreyaValue option_value(FreyaVm *vm, size_t enum_index, int some,
                               FreyaValue payload) {
    return freya_value_enum(vm->program->enums[enum_index], some ? 0 : 1,
                            payload);
}

/* The one scalar formatting rule, shared by print and string
   interpolation: int decimal, float %.15g, bool true/false. */
static void format_scalar(const FreyaValue *value, char *buffer,
                          size_t size) {
    switch (value->kind) {
    case FREYA_TYPE_INT:
        snprintf(buffer, size, "%lld", (long long)value->int_value);
        break;
    case FREYA_TYPE_FLOAT:
        snprintf(buffer, size, "%.15g", value->float_value);
        break;
    case FREYA_TYPE_BOOL:
        snprintf(buffer, size, "%s", value->bool_value ? "true" : "false");
        break;
    default:
        snprintf(buffer, size, "%s", "");
        break;
    }
}

void freya_vm_to_string(FreyaVm *vm, FreyaOpcode opcode) {
    FreyaValue value = freya_vm_pop(vm);
    char buffer[64];
    (void)opcode; /* typed opcode; the value kind carries the format */
    format_scalar(&value, buffer, sizeof buffer);
    freya_value_release(value);
    freya_vm_push(vm, freya_value_string(buffer, strlen(buffer)));
}

void freya_vm_call_builtin(FreyaVm *vm, FreyaBuiltin builtin, size_t argc,
                           FreyaSpan span) {
    FreyaValue args[2];
    size_t i;
    for (i = argc; i > 0; i--) {
        args[i - 1] = freya_vm_pop(vm);
    }
    switch (builtin) {
    case FREYA_BUILTIN_PRINT: {
        FreyaValue value = args[0];
        if (value.kind == FREYA_TYPE_STRING) {
            fwrite(value.string->data, 1, value.string->length, vm->out);
            fputc('\n', vm->out);
        } else {
            char buffer[64];
            format_scalar(&value, buffer, sizeof buffer);
            fprintf(vm->out, "%s\n", buffer);
        }
        freya_value_release(value);
        freya_vm_push(vm, freya_value_void());
        break;
    }
    case FREYA_BUILTIN_LEN: {
        FreyaValue value = args[0];
        int64_t length;
        if (value.kind == FREYA_TYPE_RANGE) {
            if (value.range_end < value.range_start ||
                (value.range_end == value.range_start &&
                 !value.range_inclusive)) {
                length = 0;
            } else {
                uint64_t diff = (uint64_t)value.range_end -
                                (uint64_t)value.range_start +
                                (value.range_inclusive ? 1u : 0u);
                length = diff > (uint64_t)INT64_MAX ? INT64_MAX
                                                    : (int64_t)diff;
            }
        } else {
            length = value.kind == FREYA_TYPE_STRING
                         ? (int64_t)value.string->length
                         : (int64_t)value.array->length;
        }
        freya_value_release(value);
        freya_vm_push(vm, freya_value_int(length));
        break;
    }
    case FREYA_BUILTIN_INT: {
        FreyaValue value = args[0];
        if (value.kind == FREYA_TYPE_INT) {
            freya_vm_push(vm, value);
        } else if (isnan(value.float_value) || isinf(value.float_value) ||
                   value.float_value >= 9223372036854775808.0 ||
                   value.float_value < -9223372036854775808.0) {
            freya_vm_runtime_error(vm, span, "float value is out of int range");
            freya_value_release(value);
            freya_vm_push(vm, freya_value_void());
        } else {
            int64_t converted = (int64_t)value.float_value;
            freya_value_release(value);
            freya_vm_push(vm, freya_value_int(converted));
        }
        break;
    }
    case FREYA_BUILTIN_FLOAT: {
        FreyaValue value = args[0];
        double converted = value.kind == FREYA_TYPE_FLOAT
                               ? value.float_value
                               : (double)value.int_value;
        freya_value_release(value);
        freya_vm_push(vm, freya_value_float(converted));
        break;
    }
    case FREYA_BUILTIN_ASSERT:
        if (!args[0].bool_value) {
            if (argc == 2) {
                char message[512];
                size_t length = args[1].string->length;
                if (length >= sizeof message) length = sizeof message - 1;
                memcpy(message, args[1].string->data, length);
                message[length] = '\0';
                freya_vm_runtime_error(vm, span, message);
            } else {
                freya_vm_runtime_error(vm, span, "assertion failed");
            }
        }
        for (i = 0; i < argc; i++) freya_value_release(args[i]);
        freya_vm_push(vm, freya_value_void());
        break;
    case FREYA_BUILTIN_ABS_INT:
        if (args[0].int_value == INT64_MIN) {
            freya_vm_runtime_error(vm, span, "integer overflow");
            freya_vm_push(vm, freya_value_void());
        } else {
            freya_vm_push(vm, freya_value_int(
                args[0].int_value < 0 ? -args[0].int_value
                                      : args[0].int_value));
        }
        break;
    case FREYA_BUILTIN_ABS_FLOAT:
        freya_vm_push(vm, freya_value_float(fabs(args[0].float_value)));
        break;
    case FREYA_BUILTIN_MIN_INT:
        freya_vm_push(vm, freya_value_int(args[0].int_value < args[1].int_value
                                              ? args[0].int_value
                                              : args[1].int_value));
        break;
    case FREYA_BUILTIN_MAX_INT:
        freya_vm_push(vm, freya_value_int(args[0].int_value > args[1].int_value
                                              ? args[0].int_value
                                              : args[1].int_value));
        break;
    case FREYA_BUILTIN_MIN_FLOAT:
        freya_vm_push(vm, freya_value_float(
            args[0].float_value < args[1].float_value ? args[0].float_value
                                                      : args[1].float_value));
        break;
    case FREYA_BUILTIN_MAX_FLOAT:
        freya_vm_push(vm, freya_value_float(
            args[0].float_value > args[1].float_value ? args[0].float_value
                                                      : args[1].float_value));
        break;
    case FREYA_BUILTIN_SQRT:
        if (args[0].float_value < 0.0) {
            freya_vm_runtime_error(vm, span, "sqrt of a negative float");
            freya_vm_push(vm, freya_value_void());
        } else {
            freya_vm_push(vm, freya_value_float(sqrt(args[0].float_value)));
        }
        break;
    case FREYA_BUILTIN_FLOOR:
        freya_vm_push(vm, freya_value_float(floor(args[0].float_value)));
        break;
    case FREYA_BUILTIN_CEIL:
        freya_vm_push(vm, freya_value_float(ceil(args[0].float_value)));
        break;
    case FREYA_BUILTIN_POW_FLOAT:
        freya_vm_push(vm, freya_value_float(
            pow(args[0].float_value, args[1].float_value)));
        break;
    }
}

void freya_vm_make_closure(FreyaVm *vm, FreyaVmFrame *frame,
                           const FreyaChunk *chunk) {
    uint16_t index = freya_vm_read_u16(chunk, &frame->ip);
    uint16_t captures = freya_vm_read_u16(chunk, &frame->ip);
    FreyaValue closure = freya_value_heap(FREYA_TYPE_FUNCTION, captures + 1);
    size_t i;
    closure.array->items[0] = freya_value_int(index);
    for (i = 0; i < captures; i++) {
        closure.array->items[i + 1] =
            vm->stack[vm->stack_count - captures + i];
    }
    vm->stack_count -= captures;
    freya_vm_push(vm, closure);
}

void freya_vm_call_value(FreyaVm *vm, FreyaVmFrame *frame,
                         const FreyaChunk *chunk, FreyaSpan span) {
    uint16_t argc = freya_vm_read_u16(chunk, &frame->ip);
    FreyaValue closure = vm->stack[vm->stack_count - argc - 1];
    size_t index = (size_t)closure.array->items[0].int_value;
    size_t i;
    /* Move args down over the callee slot, then enter the frame.
       The closure value is released after its captures are retained
       by enter_function. */
    for (i = 0; i < argc; i++) {
        vm->stack[vm->stack_count - argc - 1 + i] =
            vm->stack[vm->stack_count - argc + i];
    }
    vm->stack_count--;
    if (!freya_vm_enter_function(vm, index, argc, &closure, (size_t)-1,
                                 NULL, span)) {
        for (i = 0; i < argc; i++) {
            freya_value_release(freya_vm_pop(vm));
        }
        freya_vm_push(vm, freya_value_void());
    }
    freya_value_release(closure);
}

static FreyaValue make_iterator_state(FreyaIteratorKind kind, size_t slots) {
    FreyaValue state = freya_value_heap(FREYA_TYPE_ITERATOR, slots);
    state.array->items[0] = freya_value_int(kind);
    return state;
}

void freya_vm_make_iterator(FreyaVm *vm, FreyaVmFrame *frame,
                            const FreyaChunk *chunk) {
    uint8_t kind = chunk->code[frame->ip++];
    uint16_t aux = freya_vm_read_u16(chunk, &frame->ip);
    FreyaValue source = freya_vm_pop(vm);
    FreyaValue state = make_iterator_state((FreyaIteratorKind)kind, 4);
    state.array->items[1] = source;
    if (kind == FREYA_ITER_SOURCE_ARRAY) {
        state.array->items[2] = freya_value_int(0);
        state.array->items[3] = freya_value_int((int64_t)source.array->length);
    } else if (kind == FREYA_ITER_SOURCE_STRING) {
        state.array->items[2] = freya_value_int(0);
        state.array->items[3] = freya_value_int((int64_t)source.string->length);
    } else if (kind == FREYA_ITER_SOURCE_RANGE) {
        state.array->items[2] = freya_value_int(source.range_start);
        state.array->items[3] = freya_value_int(0);
    } else {
        state.array->items[2] = freya_value_void();
        state.array->items[3] = freya_value_int(aux);
    }
    freya_vm_push(vm, state);
}

/* Raw next: returns 1 with an owned element, 0 when exhausted.
   The iterator state array is mutated in place, so every alias of
   the Iterator value observes the same position. */
static int iter_next_raw(FreyaVm *vm, FreyaValue iterator, FreyaSpan span,
                         FreyaValue *out) {
    FreyaArray *state = iterator.array;
    FreyaIteratorKind kind =
        (FreyaIteratorKind)state->items[0].int_value;
    if (vm->failed) return 0;
    switch (kind) {
    case FREYA_ITER_SOURCE_ARRAY: {
        int64_t index = state->items[2].int_value;
        int64_t length = state->items[3].int_value;
        FreyaValue source = state->items[1];
        if (index >= length || index >= (int64_t)source.array->length) {
            return 0;
        }
        *out = freya_value_retain(source.array->items[index]);
        state->items[2].int_value = index + 1;
        return 1;
    }
    case FREYA_ITER_SOURCE_STRING: {
        int64_t index = state->items[2].int_value;
        int64_t length = state->items[3].int_value;
        FreyaValue source = state->items[1];
        if (index >= length || index >= (int64_t)source.string->length) {
            return 0;
        }
        *out = freya_value_string(source.string->data + index, 1);
        state->items[2].int_value = index + 1;
        return 1;
    }
    case FREYA_ITER_SOURCE_RANGE: {
        FreyaValue source = state->items[1];
        int64_t current = state->items[2].int_value;
        int done = state->items[3].int_value != 0;
        if (done || current > source.range_end ||
            (current == source.range_end && !source.range_inclusive)) {
            return 0;
        }
        *out = freya_value_int(current);
        if (current == INT64_MAX) {
            state->items[3].int_value = 1;
        } else {
            state->items[2].int_value = current + 1;
        }
        return 1;
    }
    case FREYA_ITER_SOURCE_USER: {
        size_t index = (size_t)state->items[3].int_value;
        FreyaValue self = freya_value_retain(state->items[1]);
        FreyaValue result = freya_vm_call_sync(
            vm, index, &self, 1, NULL, &state->items[1], span);
        if (vm->failed) {
            freya_value_release(result);
            return 0;
        }
        if (result.enum_variant != 0) {
            freya_value_release(result);
            return 0;
        }
        *out = freya_value_retain(*result.enum_payload);
        freya_value_release(result);
        return 1;
    }
    case FREYA_ITER_MAP: {
        FreyaValue element;
        FreyaValue closure = state->items[2];
        if (!iter_next_raw(vm, state->items[1], span, &element)) return 0;
        *out = freya_vm_call_closure_sync(vm, closure, &element, 1, span);
        return !vm->failed;
    }
    case FREYA_ITER_FILTER: {
        FreyaValue element;
        while (iter_next_raw(vm, state->items[1], span, &element)) {
            FreyaValue copy = freya_value_retain(element);
            FreyaValue verdict = freya_vm_call_closure_sync(
                vm, state->items[2], &copy, 1, span);
            int keep = !vm->failed && verdict.bool_value;
            freya_value_release(verdict);
            if (vm->failed) {
                freya_value_release(element);
                return 0;
            }
            if (keep) {
                *out = element;
                return 1;
            }
            freya_value_release(element);
        }
        return 0;
    }
    case FREYA_ITER_TAKE: {
        if (state->items[2].int_value <= 0) return 0;
        if (!iter_next_raw(vm, state->items[1], span, out)) {
            state->items[2].int_value = 0;
            return 0;
        }
        state->items[2].int_value--;
        return 1;
    }
    case FREYA_ITER_SKIP: {
        FreyaValue skipped;
        while (state->items[2].int_value > 0) {
            if (!iter_next_raw(vm, state->items[1], span, &skipped)) {
                state->items[2].int_value = 0;
                return 0;
            }
            freya_value_release(skipped);
            state->items[2].int_value--;
        }
        return iter_next_raw(vm, state->items[1], span, out);
    }
    case FREYA_ITER_ENUMERATE: {
        FreyaValue element;
        size_t pair_index = (size_t)state->items[3].int_value;
        FreyaValue pair;
        if (!iter_next_raw(vm, state->items[1], span, &element)) return 0;
        pair = freya_value_struct(vm->program->structs[pair_index]);
        pair.struct_fields[0] = freya_value_int(state->items[2].int_value);
        pair.struct_fields[1] = element;
        state->items[2].int_value++;
        *out = pair;
        return 1;
    }
    case FREYA_ITER_ZIP: {
        FreyaValue left;
        FreyaValue right;
        size_t pair_index = (size_t)state->items[3].int_value;
        FreyaValue pair;
        if (!iter_next_raw(vm, state->items[1], span, &left)) return 0;
        if (!iter_next_raw(vm, state->items[2], span, &right)) {
            freya_value_release(left);
            return 0;
        }
        pair = freya_value_struct(vm->program->structs[pair_index]);
        pair.struct_fields[0] = left;
        pair.struct_fields[1] = right;
        *out = pair;
        return 1;
    }
    }
    return 0;
}

void freya_vm_iter_next_op(FreyaVm *vm, FreyaVmFrame *frame,
                           const FreyaChunk *chunk, FreyaSpan span) {
    uint16_t enum_index = freya_vm_read_u16(chunk, &frame->ip);
    FreyaValue iterator = freya_vm_pop(vm);
    FreyaValue element;
    if (iter_next_raw(vm, iterator, span, &element)) {
        freya_vm_push(vm, option_value(vm, enum_index, 1, element));
    } else {
        freya_vm_push(vm, option_value(vm, enum_index, 0, freya_value_void()));
    }
    freya_value_release(iterator);
}

static FreyaValue array_copy(FreyaValue source, size_t length) {
    FreyaValue result = freya_value_array(length);
    size_t i;
    size_t shared = source.array->length < length ? source.array->length
                                                  : length;
    for (i = 0; i < shared; i++) {
        result.array->items[i] = freya_value_retain(source.array->items[i]);
    }
    return result;
}

static int natural_compare(const FreyaValue *left, const FreyaValue *right) {
    if (left->kind == FREYA_TYPE_STRING) {
        return freya_vm_string_compare(left, right);
    }
    if (left->kind == FREYA_TYPE_FLOAT) {
        return left->float_value < right->float_value ? -1
               : left->float_value > right->float_value ? 1 : 0;
    }
    return left->int_value < right->int_value ? -1
           : left->int_value > right->int_value ? 1 : 0;
}

/* Stable merge sort; comparator closures run synchronously. */
static void stable_sort(FreyaVm *vm, FreyaValue *items, FreyaValue *scratch,
                        size_t lo, size_t hi, FreyaValue *comparator,
                        FreyaSpan span) {
    size_t mid;
    size_t i;
    size_t j;
    size_t k;
    if (hi - lo < 2 || vm->failed) return;
    mid = lo + (hi - lo) / 2;
    stable_sort(vm, items, scratch, lo, mid, comparator, span);
    stable_sort(vm, items, scratch, mid, hi, comparator, span);
    i = lo; j = mid; k = lo;
    while (i < mid && j < hi && !vm->failed) {
        int order;
        if (comparator != NULL) {
            FreyaValue args[2];
            FreyaValue verdict;
            args[0] = freya_value_retain(items[i]);
            args[1] = freya_value_retain(items[j]);
            verdict = freya_vm_call_closure_sync(vm, *comparator, args, 2, span);
            order = vm->failed ? 0 : (verdict.int_value < 0 ? -1
                                      : verdict.int_value > 0 ? 1 : 0);
            freya_value_release(verdict);
        } else {
            order = natural_compare(&items[i], &items[j]);
        }
        scratch[k++] = order <= 0 ? items[i++] : items[j++];
    }
    while (i < mid) scratch[k++] = items[i++];
    while (j < hi) scratch[k++] = items[j++];
    for (i = lo; i < hi; i++) items[i] = scratch[i];
}

static FreyaValue string_slice_value(const char *data, size_t length) {
    return freya_value_string(data, length);
}

static int find_substring(const char *haystack, size_t haystack_length,
                          const char *needle, size_t needle_length,
                          size_t from, size_t *at_out) {
    size_t i;
    if (needle_length == 0) {
        *at_out = from <= haystack_length ? from : haystack_length;
        return 1;
    }
    if (needle_length > haystack_length) return 0;
    for (i = from; i + needle_length <= haystack_length; i++) {
        if (memcmp(haystack + i, needle, needle_length) == 0) {
            *at_out = i;
            return 1;
        }
    }
    return 0;
}

void freya_vm_call_core_method(FreyaVm *vm, FreyaVmFrame *frame,
                               const FreyaChunk *chunk, FreyaSpan span) {
    uint16_t method_id = freya_vm_read_u16(chunk, &frame->ip);
    uint16_t argc = freya_vm_read_u16(chunk, &frame->ip);
    uint16_t writeback = freya_vm_read_u16(chunk, &frame->ip);
    uint16_t aux = freya_vm_read_u16(chunk, &frame->ip);
    FreyaCoreMethod method = (FreyaCoreMethod)method_id;
    FreyaValue args[3];
    FreyaValue receiver;
    FreyaValue result = freya_value_void();
    size_t i;
    for (i = argc; i > 0; i--) {
        args[i - 1] = freya_vm_pop(vm);
    }
    receiver = args[0];

    switch (method) {
    case FREYA_CORE_ITER_MAP:
    case FREYA_CORE_ITER_FILTER: {
        FreyaValue state = make_iterator_state(
            method == FREYA_CORE_ITER_MAP ? FREYA_ITER_MAP : FREYA_ITER_FILTER,
            4);
        state.array->items[1] = receiver;
        state.array->items[2] = args[1];
        result = state;
        freya_vm_push(vm, result);
        return;
    }
    case FREYA_CORE_ITER_TAKE:
    case FREYA_CORE_ITER_SKIP: {
        FreyaValue state = make_iterator_state(
            method == FREYA_CORE_ITER_TAKE ? FREYA_ITER_TAKE : FREYA_ITER_SKIP,
            4);
        state.array->items[1] = receiver;
        state.array->items[2] = args[1];
        result = state;
        freya_vm_push(vm, result);
        return;
    }
    case FREYA_CORE_ITER_ENUMERATE: {
        FreyaValue state = make_iterator_state(FREYA_ITER_ENUMERATE, 4);
        state.array->items[1] = receiver;
        state.array->items[2] = freya_value_int(0);
        state.array->items[3] = freya_value_int(aux);
        freya_vm_push(vm, state);
        return;
    }
    case FREYA_CORE_ITER_ZIP: {
        FreyaValue state = make_iterator_state(FREYA_ITER_ZIP, 4);
        state.array->items[1] = receiver;
        state.array->items[2] = args[1];
        state.array->items[3] = freya_value_int(aux);
        freya_vm_push(vm, state);
        return;
    }
    case FREYA_CORE_ITER_COLLECT: {
        FreyaValue element;
        size_t count = 0;
        size_t capacity = 0;
        FreyaValue *items = NULL;
        while (iter_next_raw(vm, receiver, span, &element)) {
            if (count == capacity) {
                capacity = capacity == 0 ? 8 : capacity * 2;
                items = (FreyaValue *)freya_vm_xrealloc(
                    items, capacity * sizeof *items);
            }
            items[count++] = element;
        }
        result = freya_value_array(count);
        for (i = 0; i < count; i++) result.array->items[i] = items[i];
        free(items);
        break;
    }
    case FREYA_CORE_ITER_COUNT: {
        FreyaValue element;
        int64_t count = 0;
        while (iter_next_raw(vm, receiver, span, &element)) {
            freya_value_release(element);
            count++;
        }
        result = freya_value_int(count);
        break;
    }
    case FREYA_CORE_ITER_SUM_INT: {
        FreyaValue element;
        int64_t sum = 0;
        while (iter_next_raw(vm, receiver, span, &element)) {
            int64_t next;
#if defined(__GNUC__) || defined(__clang__)
            if (__builtin_add_overflow(sum, element.int_value, &next)) {
                freya_vm_runtime_error(vm, span, "integer overflow");
                break;
            }
#else
            next = sum + element.int_value;
#endif
            sum = next;
        }
        result = freya_value_int(sum);
        break;
    }
    case FREYA_CORE_ITER_SUM_FLOAT: {
        FreyaValue element;
        double sum = 0.0;
        while (iter_next_raw(vm, receiver, span, &element)) {
            sum += element.float_value;
        }
        result = freya_value_float(sum);
        break;
    }
    case FREYA_CORE_ITER_ANY:
    case FREYA_CORE_ITER_ALL: {
        FreyaValue element;
        int outcome = method == FREYA_CORE_ITER_ALL;
        while (iter_next_raw(vm, receiver, span, &element)) {
            FreyaValue verdict =
                freya_vm_call_closure_sync(vm, args[1], &element, 1, span);
            int value = !vm->failed && verdict.bool_value;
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
        result = freya_value_bool(outcome);
        break;
    }
    case FREYA_CORE_ITER_FIND: {
        FreyaValue element;
        result = option_value(vm, aux, 0, freya_value_void());
        while (iter_next_raw(vm, receiver, span, &element)) {
            FreyaValue copy = freya_value_retain(element);
            FreyaValue verdict =
                freya_vm_call_closure_sync(vm, args[1], &copy, 1, span);
            int value = !vm->failed && verdict.bool_value;
            freya_value_release(verdict);
            if (vm->failed) {
                freya_value_release(element);
                break;
            }
            if (value) {
                freya_value_release(result);
                result = option_value(vm, aux, 1, element);
                break;
            }
            freya_value_release(element);
        }
        break;
    }
    case FREYA_CORE_ITER_FOR_EACH: {
        FreyaValue element;
        while (iter_next_raw(vm, receiver, span, &element)) {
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
        while (iter_next_raw(vm, receiver, span, &element)) {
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
        result = freya_value_bool(receiver.enum_variant == 0);
        break;
    case FREYA_CORE_OPTION_IS_NONE:
        result = freya_value_bool(receiver.enum_variant != 0);
        break;
    case FREYA_CORE_OPTION_UNWRAP_OR:
        result = receiver.enum_variant == 0
                     ? freya_value_retain(*receiver.enum_payload)
                     : freya_value_retain(args[1]);
        break;
    case FREYA_CORE_OPTION_EXPECT:
        if (receiver.enum_variant != 0) {
            char message[512];
            size_t length = args[1].string->length;
            if (length >= sizeof message) length = sizeof message - 1;
            memcpy(message, args[1].string->data, length);
            message[length] = '\0';
            freya_vm_runtime_error(vm, span, message);
            result = freya_value_void();
        } else {
            result = freya_value_retain(*receiver.enum_payload);
        }
        break;
    case FREYA_CORE_OPTION_MAP:
        if (receiver.enum_variant != 0) {
            result = option_value(vm, aux, 0, freya_value_void());
        } else {
            FreyaValue element = freya_value_retain(*receiver.enum_payload);
            FreyaValue mapped =
                freya_vm_call_closure_sync(vm, args[1], &element, 1, span);
            result = option_value(vm, aux, 1, mapped);
        }
        break;
    case FREYA_CORE_OPTION_AND_THEN:
        if (receiver.enum_variant != 0) {
            result = freya_value_retain(receiver);
        } else {
            FreyaValue element = freya_value_retain(*receiver.enum_payload);
            result = freya_vm_call_closure_sync(vm, args[1], &element, 1, span);
        }
        break;
    case FREYA_CORE_RESULT_IS_OK:
        result = freya_value_bool(receiver.enum_variant == 0);
        break;
    case FREYA_CORE_RESULT_IS_ERR:
        result = freya_value_bool(receiver.enum_variant != 0);
        break;
    case FREYA_CORE_RESULT_UNWRAP_OR:
        result = receiver.enum_variant == 0
                     ? freya_value_retain(*receiver.enum_payload)
                     : freya_value_retain(args[1]);
        break;
    case FREYA_CORE_RESULT_EXPECT:
        if (receiver.enum_variant != 0) {
            char message[512];
            size_t length = args[1].string->length;
            if (length >= sizeof message) length = sizeof message - 1;
            memcpy(message, args[1].string->data, length);
            message[length] = '\0';
            freya_vm_runtime_error(vm, span, message);
            result = freya_value_void();
        } else {
            result = freya_value_retain(*receiver.enum_payload);
        }
        break;
    case FREYA_CORE_RESULT_MAP:
        if (receiver.enum_variant != 0) {
            result = freya_value_enum(vm->program->enums[aux], 1,
                                      freya_value_retain(*receiver.enum_payload));
        } else {
            FreyaValue element = freya_value_retain(*receiver.enum_payload);
            FreyaValue mapped =
                freya_vm_call_closure_sync(vm, args[1], &element, 1, span);
            result = freya_value_enum(vm->program->enums[aux], 0, mapped);
        }
        break;
    case FREYA_CORE_RESULT_AND_THEN:
        if (receiver.enum_variant != 0) {
            result = freya_value_retain(receiver);
        } else {
            FreyaValue element = freya_value_retain(*receiver.enum_payload);
            result = freya_vm_call_closure_sync(vm, args[1], &element, 1, span);
        }
        break;
    case FREYA_CORE_ARRAY_PUSH: {
        FreyaValue grown = array_copy(receiver, receiver.array->length + 1);
        grown.array->items[receiver.array->length] =
            freya_value_retain(args[1]);
        result = grown;
        break;
    }
    case FREYA_CORE_ARRAY_POP:
        if (receiver.array->length == 0) {
            result = option_value(vm, aux, 0, freya_value_void());
            /* Receiver is unchanged; write back a copy below. */
            args[0] = array_copy(receiver, receiver.array->length);
            freya_value_release(receiver);
            receiver = args[0];
        } else {
            FreyaValue shrunk =
                array_copy(receiver, receiver.array->length - 1);
            result = option_value(
                vm, aux, 1,
                freya_value_retain(
                    receiver.array->items[receiver.array->length - 1]));
            args[0] = shrunk;
            freya_value_release(receiver);
            receiver = shrunk;
        }
        break;
    case FREYA_CORE_ARRAY_INSERT: {
        int64_t index = args[1].int_value;
        size_t at;
        FreyaValue grown;
        if (index < 0 || (uint64_t)index > receiver.array->length) {
            freya_vm_runtime_error(vm, span, "insert index out of bounds");
            result = freya_value_void();
            break;
        }
        at = (size_t)index;
        grown = freya_value_array(receiver.array->length + 1);
        for (i = 0; i < at; i++) {
            grown.array->items[i] =
                freya_value_retain(receiver.array->items[i]);
        }
        grown.array->items[at] = freya_value_retain(args[2]);
        for (i = at; i < receiver.array->length; i++) {
            grown.array->items[i + 1] =
                freya_value_retain(receiver.array->items[i]);
        }
        result = grown;
        break;
    }
    case FREYA_CORE_ARRAY_REMOVE: {
        int64_t index = args[1].int_value;
        size_t at;
        FreyaValue shrunk;
        size_t write = 0;
        if (index < 0 || (uint64_t)index >= receiver.array->length) {
            result = option_value(vm, aux, 0, freya_value_void());
            args[0] = array_copy(receiver, receiver.array->length);
            freya_value_release(receiver);
            receiver = args[0];
            break;
        }
        at = (size_t)index;
        shrunk = freya_value_array(receiver.array->length - 1);
        for (i = 0; i < receiver.array->length; i++) {
            if (i != at) {
                shrunk.array->items[write++] =
                    freya_value_retain(receiver.array->items[i]);
            }
        }
        result = option_value(
            vm, aux, 1, freya_value_retain(receiver.array->items[at]));
        args[0] = shrunk;
        freya_value_release(receiver);
        receiver = shrunk;
        break;
    }
    case FREYA_CORE_ARRAY_CONTAINS: {
        int found = 0;
        for (i = 0; i < receiver.array->length && !found; i++) {
            found = freya_vm_scalar_equal(&args[1], &receiver.array->items[i]);
        }
        result = freya_value_bool(found);
        break;
    }
    case FREYA_CORE_ARRAY_SORT: {
        FreyaValue sorted = array_copy(receiver, receiver.array->length);
        FreyaValue *scratch = (FreyaValue *)freya_vm_xrealloc(
            NULL, (sorted.array->length == 0 ? 1 : sorted.array->length) *
                      sizeof *scratch);
        stable_sort(vm, sorted.array->items, scratch, 0,
                    sorted.array->length, argc == 2 ? &args[1] : NULL, span);
        free(scratch);
        result = sorted;
        break;
    }
    case FREYA_CORE_ARRAY_REVERSE: {
        FreyaValue reversed = freya_value_array(receiver.array->length);
        for (i = 0; i < receiver.array->length; i++) {
            reversed.array->items[i] = freya_value_retain(
                receiver.array->items[receiver.array->length - 1 - i]);
        }
        result = reversed;
        break;
    }
    case FREYA_CORE_ARRAY_JOIN: {
        size_t total = 0;
        size_t at = 0;
        char *buffer;
        for (i = 0; i < receiver.array->length; i++) {
            total += receiver.array->items[i].string->length;
            if (i > 0) total += args[1].string->length;
        }
        buffer = (char *)freya_vm_xrealloc(NULL, total == 0 ? 1 : total);
        for (i = 0; i < receiver.array->length; i++) {
            FreyaValue part = receiver.array->items[i];
            if (i > 0) {
                memcpy(buffer + at, args[1].string->data,
                       args[1].string->length);
                at += args[1].string->length;
            }
            memcpy(buffer + at, part.string->data, part.string->length);
            at += part.string->length;
        }
        result = freya_value_string(buffer, total);
        free(buffer);
        break;
    }
    case FREYA_CORE_STRING_SPLIT: {
        const char *data = receiver.string->data;
        size_t length = receiver.string->length;
        const char *sep = args[1].string->data;
        size_t sep_length = args[1].string->length;
        size_t count = 0;
        size_t capacity = 0;
        FreyaValue *parts = NULL;
        if (sep_length == 0) {
            for (i = 0; i < length; i++) {
                if (count == capacity) {
                    capacity = capacity == 0 ? 8 : capacity * 2;
                    parts = (FreyaValue *)freya_vm_xrealloc(
                        parts, capacity * sizeof *parts);
                }
                parts[count++] = string_slice_value(data + i, 1);
            }
        } else {
            size_t from = 0;
            for (;;) {
                size_t at;
                if (count == capacity) {
                    capacity = capacity == 0 ? 8 : capacity * 2;
                    parts = (FreyaValue *)freya_vm_xrealloc(
                        parts, capacity * sizeof *parts);
                }
                if (!find_substring(data, length, sep, sep_length, from, &at)) {
                    parts[count++] =
                        string_slice_value(data + from, length - from);
                    break;
                }
                parts[count++] = string_slice_value(data + from, at - from);
                from = at + sep_length;
            }
        }
        result = freya_value_array(count);
        for (i = 0; i < count; i++) result.array->items[i] = parts[i];
        free(parts);
        break;
    }
    case FREYA_CORE_STRING_TRIM: {
        size_t start = 0;
        size_t end = receiver.string->length;
        while (start < end &&
               isspace((unsigned char)receiver.string->data[start])) start++;
        while (end > start &&
               isspace((unsigned char)receiver.string->data[end - 1])) end--;
        result = string_slice_value(receiver.string->data + start, end - start);
        break;
    }
    case FREYA_CORE_STRING_STARTS_WITH:
        result = freya_value_bool(
            args[1].string->length <= receiver.string->length &&
            memcmp(receiver.string->data, args[1].string->data,
                   args[1].string->length) == 0);
        break;
    case FREYA_CORE_STRING_ENDS_WITH:
        result = freya_value_bool(
            args[1].string->length <= receiver.string->length &&
            memcmp(receiver.string->data + receiver.string->length -
                       args[1].string->length,
                   args[1].string->data, args[1].string->length) == 0);
        break;
    case FREYA_CORE_STRING_CONTAINS: {
        size_t at;
        result = freya_value_bool(find_substring(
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
        while (find_substring(data, length, needle, needle_length, from, &at)) {
            total += (at - from) + replacement_length;
            from = at + needle_length;
        }
        total += length - from;
        buffer = (char *)freya_vm_xrealloc(NULL, total == 0 ? 1 : total);
        from = 0;
        while (find_substring(data, length, needle, needle_length, from, &at)) {
            memcpy(buffer + write, data + from, at - from);
            write += at - from;
            memcpy(buffer + write, replacement, replacement_length);
            write += replacement_length;
            from = at + needle_length;
        }
        memcpy(buffer + write, data + from, length - from);
        result = freya_value_string(buffer, total);
        free(buffer);
        break;
    }
    case FREYA_CORE_STRING_UPPER:
    case FREYA_CORE_STRING_LOWER: {
        size_t length = receiver.string->length;
        char *buffer = (char *)freya_vm_xrealloc(NULL, length == 0 ? 1 : length);
        for (i = 0; i < length; i++) {
            unsigned char c = (unsigned char)receiver.string->data[i];
            buffer[i] = (char)(method == FREYA_CORE_STRING_UPPER
                                   ? toupper(c)
                                   : tolower(c));
        }
        result = freya_value_string(buffer, length);
        free(buffer);
        break;
    }
    case FREYA_CORE_STRING_PARSE_INT: {
        const char *data = receiver.string->data;
        size_t length = receiver.string->length;
        size_t at = 0;
        int negative = 0;
        uint64_t value = 0;
        int ok = length > 0;
        if (at < length && (data[at] == '+' || data[at] == '-')) {
            negative = data[at] == '-';
            at++;
        }
        if (at == length) ok = 0;
        for (; ok && at < length; at++) {
            unsigned digit;
            if (!isdigit((unsigned char)data[at])) {
                ok = 0;
                break;
            }
            digit = (unsigned)(data[at] - '0');
            if (value > (UINT64_MAX - digit) / 10) {
                ok = 0;
                break;
            }
            value = value * 10 + digit;
        }
        if (ok && ((!negative && value > (uint64_t)INT64_MAX) ||
                   (negative && value > (uint64_t)INT64_MAX + 1))) {
            ok = 0;
        }
        if (!ok) {
            result = freya_value_enum(vm->program->enums[aux], 1,
                                      freya_value_string("invalid int", 11));
        } else {
            int64_t number = negative
                                 ? (value == (uint64_t)INT64_MAX + 1
                                        ? INT64_MIN
                                        : -(int64_t)value)
                                 : (int64_t)value;
            result = freya_value_enum(vm->program->enums[aux], 0,
                                      freya_value_int(number));
        }
        break;
    }
    case FREYA_CORE_STRING_PARSE_FLOAT: {
        const char *data = receiver.string->data;
        char *end = NULL;
        double value;
        int ok = receiver.string->length > 0 &&
                 (isdigit((unsigned char)data[0]) || data[0] == '+' ||
                  data[0] == '-' || data[0] == '.');
        value = ok ? strtod(data, &end) : 0.0;
        ok = ok && end == data + receiver.string->length && isfinite(value);
        if (!ok) {
            result = freya_value_enum(
                vm->program->enums[aux], 1,
                freya_value_string("invalid float", 13));
        } else {
            result = freya_value_enum(vm->program->enums[aux], 0,
                                      freya_value_float(value));
        }
        break;
    }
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
        if (target->kind == FREYA_TYPE_CELL) {
            freya_value_release(target->array->items[0]);
            target->array->items[0] = updated;
        } else {
            freya_value_release(*target);
            *target = updated;
        }
    }
    for (i = 0; i < argc; i++) {
        freya_value_release(args[i]);
    }
    freya_vm_push(vm, result);
}
