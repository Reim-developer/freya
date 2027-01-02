#include "vm/internal.h"

#include "core/utf8.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Closures, lazy iterator adapters, and trait objects.
   Iterator state is a heap array whose first item is the adapter
   kind; see docs/advanced/bytecode.md for the layout contract.
   Because state lives in the same heap graph as arrays and
   closure environments, the cycle collector covers cycles
   through adapters. */
void freya_vm_make_closure(FreyaVm *vm, uint16_t index,
                           uint16_t captures) {
    FreyaValue closure = freya_value_heap(FREYA_TYPE_FUNCTION, captures + 1);
    closure.array->items[0] = freya_value_integer(index);
    memcpy(closure.array->items + 1,
           vm->stack + vm->stack_count - captures,
           captures * sizeof *closure.array->items);
    vm->stack_count -= captures;
    freya_vm_push(vm, closure);
}

void freya_vm_call_value(FreyaVm *vm, uint16_t argc, FreyaSpan span) {
    FreyaValue closure = vm->stack[vm->stack_count - argc - 1];
    size_t index = (size_t)closure.array->items[0].integer_value;
    const FreyaCompiledFunction *callee =
        &vm->program->functions[index];
    size_t i;
    /* Hot closure call: a normal callee already compiled on
       the general path enters directly, skipping the shared
       enter chain (async, foreign, native, and generator
       packaging checks, the compile check, and the code-kind
       queries). Depth, call counting, capture retention, and
       closure release match enter_function exactly; anything
       else, including the recursion limit, takes the shared
       path below so its diagnostic span is unchanged. */
    if (vm->jit_cache[index].kind == FREYA_JIT_GENERAL &&
        !callee->is_async && !callee->is_foreign &&
        !callee->is_native && !callee->is_generator &&
        vm->call_depth < FREYA_MAX_CALL_DEPTH &&
        vm->frame_count < FREYA_MAX_FRAMES) {
        FreyaValue result;
        vm->call_counts[index]++;
        if (argc > 0) {
            memmove(vm->stack + vm->stack_count - argc - 1,
                    vm->stack + vm->stack_count - argc,
                    argc * sizeof *vm->stack);
        }
        vm->stack_count--;
        result = freya_vm_invoke_general(vm, index, argc, &closure,
                                         (size_t)-1, NULL);
        freya_vm_push(vm, result);
        freya_value_release(closure);
        return;
    }
    /* Move args down over the callee slot, then enter the frame.
       The closure value is released after its captures are retained
       by enter_function. */
    if (argc > 0) {
        memmove(vm->stack + vm->stack_count - argc - 1,
                vm->stack + vm->stack_count - argc,
                argc * sizeof *vm->stack);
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

FreyaValue freya_vm_make_iterator_state(FreyaIteratorKind kind, size_t slots) {
    FreyaValue state = freya_value_heap(FREYA_TYPE_ITERATOR, slots);
    state.array->items[0] = freya_value_integer(kind);
    return state;
}

void freya_vm_make_iterator(FreyaVm *vm, uint8_t kind, uint16_t aux) {
    FreyaValue source = freya_vm_pop(vm);
    FreyaValue state = freya_vm_make_iterator_state((FreyaIteratorKind)kind, 4);
    state.array->items[1] = source;
    if (kind == FREYA_ITER_SOURCE_ARRAY) {
        state.array->items[2] = freya_value_integer(0);
        /* A bare source snapshots through copy-on-write: the
           iterator retains the spine, so a later bare mutation
           clones away from it. A SHARED source stores the
           shell and resolves the backing at each next, so
           element writes are observed, growth past the
           snapshot length is not, and shrinking below the
           position ends iteration. */
        state.array->items[3] =
            freya_value_integer((int64_t)freya_array_length(&source));
    } else if (kind == FREYA_ITER_SOURCE_STRING) {
        state.array->items[2] = freya_value_integer(0);
        state.array->items[3] = freya_value_integer((int64_t)source.string->length);
    } else if (kind == FREYA_ITER_SOURCE_RANGE) {
        state.array->items[2] = freya_value_integer(source.range_start);
        state.array->items[3] = freya_value_integer(0);
    } else {
        state.array->items[2] = freya_value_void();
        state.array->items[3] = freya_value_integer(aux);
    }
    freya_vm_push(vm, state);
}

/* Raw next: returns 1 with an owned element, 0 when exhausted.
   The iterator state array is mutated in place, so every alias of
   the Iterator value observes the same position. */
int freya_vm_iter_next_raw(FreyaVm *vm, FreyaValue iterator, FreyaSpan span,
                         FreyaValue *out) {
    FreyaArray *state = iterator.array;
    FreyaIteratorKind kind =
        (FreyaIteratorKind)state->items[0].integer_value;
    if (vm->failed) return 0;
    switch (kind) {
    case FREYA_ITER_SOURCE_ARRAY: {
        int64_t index = state->items[2].integer_value;
        int64_t length = state->items[3].integer_value;
        FreyaValue source = state->items[1];
        if (index >= length ||
            index >= (int64_t)freya_array_length(&source)) {
            return 0;
        }
        *out = freya_value_retain(freya_array_items(&source)[index]);
        state->items[2].integer_value = index + 1;
        return 1;
    }
    case FREYA_ITER_SOURCE_STRING: {
        int64_t index = state->items[2].integer_value;
        int64_t length = state->items[3].integer_value;
        FreyaValue source = state->items[1];
        if (index >= length || index >= (int64_t)source.string->length) {
            return 0;
        }
        {
            uint32_t codepoint = 0;
            size_t step = freya_utf8_decode(
                source.string->data + index,
                source.string->length - (size_t)index, &codepoint);
            *out = freya_value_character(codepoint);
            state->items[2].integer_value = index + (int64_t)step;
        }
        return 1;
    }
    case FREYA_ITER_SOURCE_RANGE: {
        FreyaValue source = state->items[1];
        int64_t current = state->items[2].integer_value;
        int done = state->items[3].integer_value != 0;
        if (done || current > source.range_end ||
            (current == source.range_end && !source.range_inclusive)) {
            return 0;
        }
        *out = freya_value_integer(current);
        if (current == INT64_MAX) {
            state->items[3].integer_value = 1;
        } else {
            state->items[2].integer_value = current + 1;
        }
        return 1;
    }
    case FREYA_ITER_SOURCE_USER: {
        size_t index = (size_t)state->items[3].integer_value;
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
        *out = freya_value_enum_payload_retained(&result);
        freya_value_release(result);
        return 1;
    }
    case FREYA_ITER_SOURCE_DYNAMIC: {
        /* Pull next through the dynamic vtable; the dynamic value in the
           state is mutated in place for mutable variable self. */
        size_t slot = (size_t)state->items[3].integer_value;
        FreyaValue dynamic = freya_value_retain(state->items[1]);
        FreyaValue result = freya_vm_dynamic_call_value(
            vm, dynamic, slot, NULL, 0, 1, span);
        if (vm->failed) {
            freya_value_release(result);
            return 0;
        }
        if (result.enum_variant != 0) {
            freya_value_release(result);
            return 0;
        }
        *out = freya_value_enum_payload_retained(&result);
        freya_value_release(result);
        return 1;
    }
    case FREYA_ITER_GENERATOR:
        return freya_vm_generator_next(vm, iterator, span, out);
    case FREYA_ITER_MAP: {
        FreyaValue element;
        FreyaValue closure = state->items[2];
        if (!freya_vm_iter_next_raw(vm, state->items[1], span, &element)) return 0;
        *out = freya_vm_call_closure_sync(vm, closure, &element, 1, span);
        return !vm->failed;
    }
    case FREYA_ITER_FILTER: {
        FreyaValue element;
        while (freya_vm_iter_next_raw(vm, state->items[1], span, &element)) {
            FreyaValue copy = freya_value_retain(element);
            FreyaValue verdict = freya_vm_call_closure_sync(
                vm, state->items[2], &copy, 1, span);
            int keep = !vm->failed && verdict.boolean_value;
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
        if (state->items[2].integer_value <= 0) return 0;
        if (!freya_vm_iter_next_raw(vm, state->items[1], span, out)) {
            state->items[2].integer_value = 0;
            return 0;
        }
        state->items[2].integer_value--;
        return 1;
    }
    case FREYA_ITER_SKIP: {
        FreyaValue skipped;
        while (state->items[2].integer_value > 0) {
            if (!freya_vm_iter_next_raw(vm, state->items[1], span, &skipped)) {
                state->items[2].integer_value = 0;
                return 0;
            }
            freya_value_release(skipped);
            state->items[2].integer_value--;
        }
        return freya_vm_iter_next_raw(vm, state->items[1], span, out);
    }
    case FREYA_ITER_ENUMERATE: {
        FreyaValue element;
        size_t pair_index = (size_t)state->items[3].integer_value;
        FreyaValue pair;
        if (!freya_vm_iter_next_raw(vm, state->items[1], span, &element)) return 0;
        pair = freya_value_struct(vm->program->structs[pair_index]);
        pair.struct_fields[0] = freya_value_integer(state->items[2].integer_value);
        pair.struct_fields[1] = element;
        state->items[2].integer_value++;
        *out = pair;
        return 1;
    }
    case FREYA_ITER_ZIP: {
        FreyaValue left;
        FreyaValue right;
        size_t pair_index = (size_t)state->items[3].integer_value;
        FreyaValue pair;
        if (!freya_vm_iter_next_raw(vm, state->items[1], span, &left)) return 0;
        if (!freya_vm_iter_next_raw(vm, state->items[2], span, &right)) {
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

void freya_vm_iter_next_op(FreyaVm *vm, uint16_t enum_index,
                           FreyaSpan span) {
    FreyaValue iterator = freya_vm_pop(vm);
    FreyaValue element;
    if (freya_vm_iter_next_raw(vm, iterator, span, &element)) {
        freya_vm_push(vm, freya_vm_option_value(vm, enum_index, 1, element));
    } else {
        freya_vm_push(vm, freya_vm_option_value(vm, enum_index, 0, freya_value_void()));
    }
    freya_value_release(iterator);
}

void freya_vm_make_dynamic(FreyaVm *vm, uint8_t mode,
                       const FreyaChunk *chunk, size_t entries_offset,
                       uint16_t count) {
    FreyaValue dynamic = freya_value_heap(FREYA_TYPE_DYNAMIC, 3 + count);
    dynamic.value_aux = FREYA_VALUE_SHARED;
    size_t i;
    if (mode == FREYA_DYNAMIC_UPCAST) {
        FreyaValue source = freya_vm_pop(vm);
        FreyaValue trait_name = freya_vm_pop(vm);
        dynamic.array->items[0] =
            freya_value_retain(source.array->items[0]);
        dynamic.array->items[1] = trait_name;
        dynamic.array->items[2] =
            freya_value_retain(source.array->items[2]);
        for (i = 0; i < count; i++) {
            uint16_t slot = freya_bytecode_read_u16(
                chunk, entries_offset + i * 2);
            dynamic.array->items[3 + i] = source.array->items[3 + slot];
        }
        freya_value_release(source);
    } else {
        FreyaValue value = freya_vm_pop(vm);
        FreyaValue concrete_name = freya_vm_pop(vm);
        FreyaValue trait_name = freya_vm_pop(vm);
        dynamic.array->items[0] = value;
        dynamic.array->items[1] = trait_name;
        dynamic.array->items[2] = concrete_name;
        for (i = 0; i < count; i++) {
            dynamic.array->items[3 + i] = freya_value_integer(
                freya_bytecode_read_u16(chunk,
                                        entries_offset + i * 2));
        }
    }
    freya_vm_push(vm, dynamic);
}

FreyaValue freya_vm_dynamic_call_value(FreyaVm *vm, FreyaValue dynamic,
                                   size_t slot, FreyaValue *args,
                                   size_t argc, int mutable_self,
                                   FreyaSpan span) {
    FreyaValue concrete = dynamic.array->items[0];
    FreyaValue result;
    size_t i;
    if (concrete.kind == FREYA_TYPE_ITERATOR) {
        /* dynamic Iterator OF T built from an iterable value: next pulls
           the iterator state directly. */
        size_t enum_index =
            (size_t)dynamic.array->items[3 + slot].integer_value;
        FreyaValue element;
        for (i = 0; i < argc; i++) {
            freya_value_release(args[i]);
        }
        if (freya_vm_iter_next_raw(vm, concrete, span, &element)) {
            result = freya_vm_option_value(vm, enum_index, 1, element);
        } else {
            result = freya_vm_option_value(vm, enum_index, 0,
                                  freya_value_void());
        }
        freya_value_release(dynamic);
        return result;
    }
    {
        size_t index = (size_t)dynamic.array->items[3 + slot].integer_value;
        FreyaValue *call_args = (FreyaValue *)freya_vm_xrealloc(
            NULL, (argc + 1) * sizeof *call_args);
        call_args[0] = freya_value_retain(concrete);
        for (i = 0; i < argc; i++) {
            call_args[i + 1] = args[i];
        }
        /* The owned dynamic reference keeps the heap object alive for
           the mutable variable self write-back into items[0] across the call,
           including reentrant mutation through an alias. */
        result = freya_vm_call_sync(
            vm, index, call_args, argc + 1, NULL,
            mutable_self ? &dynamic.array->items[0] : NULL, span);
        free(call_args);
    }
    freya_value_release(dynamic);
    return result;
}

void freya_vm_call_dynamic(FreyaVm *vm, uint16_t slot, uint16_t argc,
                       uint8_t mutable_self, FreyaSpan span) {
    FreyaValue *args = NULL;
    FreyaValue dynamic;
    size_t i;
    if (argc > 0) {
        args = (FreyaValue *)freya_vm_xrealloc(
            NULL, argc * sizeof *args);
        for (i = 0; i < argc; i++) {
            args[argc - 1 - i] = freya_vm_pop(vm);
        }
    }
    dynamic = freya_vm_pop(vm);
    freya_vm_push(vm, freya_vm_dynamic_call_value(vm, dynamic, slot, args,
                                              argc, mutable_self, span));
    free(args);
}

