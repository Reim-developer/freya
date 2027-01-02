#include "freya/jit.h"

#include <stddef.h>
#include <string.h>

#include "jit/internal.h"
#include "vm/internal.h"

/* Runtime helpers for general-path native code. Native code
   synchronizes the VM stack count to locals plus the proven operand
   depth before a helper call, so the shared VM opcode handlers see
   exactly the operand stack native code built; operands arrive as
   packed immediates and no helper re-reads bytecode. A handler
   consumes its operands exactly once and pushes its result (void on a
   recorded error). Helpers are finalizer safepoints: queued generator
   and future drop cleanups drain before and after a helper runs,
   matching the VM drain between instructions. Call-like handlers may
   leave nested VM frames on failure; every slot below the stack count
   is then owned exactly once, so the wrapper can release the buffer
   without double release. Helpers restore the frame fields (slots may
   have moved; sp is the exact owned top) on both paths. */

/* The layout constants below are baked into x86-64 and ARM64
   native code; on VM-only architectures (armv7, riscv64, ...)
   pointer-sized fields move and no native code reads them. */
#if FREYA_JIT_SUPPORTED
_Static_assert(sizeof(FreyaValue) == 32, "FreyaValue layout");
_Static_assert(offsetof(FreyaJitFrame, slots) == 0, "frame layout");
_Static_assert(offsetof(FreyaJitFrame, sp) == 8, "frame layout");
_Static_assert(offsetof(FreyaJitFrame, count_ptr) == 88, "frame layout");
_Static_assert(offsetof(FreyaJitFrame, resume_offset) == 96,
               "frame layout");
_Static_assert(offsetof(FreyaJitFrame, suspended) == 104,
               "frame layout");
_Static_assert(offsetof(FreyaJitFrame, yield_value) == 112,
               "frame layout");
_Static_assert(offsetof(FreyaJitFrame, helper_function) == 144,
               "frame layout");
_Static_assert(offsetof(FreyaValue, kind) == 0, "value layout");
_Static_assert(offsetof(FreyaValue, value_aux) == 4,
               "value layout");
_Static_assert(offsetof(FreyaValue, enum_decl) == 8,
               "value layout");
_Static_assert(offsetof(FreyaValue, enum_variant) == 16,
               "value layout");
_Static_assert(offsetof(FreyaValue, enum_payload) == 24,
               "value layout");
_Static_assert(offsetof(FreyaValue, enum_inline_bits) == 24,
               "value layout");
_Static_assert(offsetof(FreyaValue, struct_fields) == 16,
               "value layout");
_Static_assert(offsetof(FreyaValue, tuple_fields) == 16,
               "value layout");
_Static_assert(offsetof(FreyaArray, refcount) == 0, "array layout");
_Static_assert(offsetof(FreyaArray, length) == 8, "array layout");
_Static_assert(offsetof(FreyaArray, gc_color) == 24, "array layout");
_Static_assert(offsetof(FreyaArray, gc_buffered) == 28, "array layout");
_Static_assert(offsetof(FreyaArray, capacity) == 32,
               "array layout");
_Static_assert(offsetof(FreyaArray, items) == 40, "array layout");
_Static_assert(offsetof(FreyaString, length) == 8, "string layout");
_Static_assert(offsetof(FreyaString, hash) == 24, "string layout");
_Static_assert(offsetof(FreyaString, data) == 32, "string layout");
_Static_assert(offsetof(FreyaJitContext, error_code) == 8, "ctx layout");
_Static_assert(offsetof(FreyaJitContext, depth_ptr) == 24, "ctx layout");
_Static_assert(offsetof(FreyaJitContext, scalar_entries) == 32,
               "ctx layout");
_Static_assert(offsetof(FreyaJitContext, jit_calls_ptr) == 40,
               "ctx layout");
_Static_assert(offsetof(FreyaJitContext, osr_offset) == 48,
               "ctx layout");
_Static_assert(offsetof(FreyaJitContext, gc_roots_ptr) == 64,
               "ctx layout");
_Static_assert(offsetof(FreyaJitContext, gc_threshold_ptr) == 72,
               "ctx layout");
_Static_assert(offsetof(FreyaJitContext, finalizers_ptr) == 56,
               "ctx layout");
_Static_assert(offsetof(FreyaJitContext, sort_guard_ptr) == 80,
               "ctx layout");
_Static_assert(offsetof(FreyaJitContext, defers_ptr) == 88,
               "ctx layout");
_Static_assert(offsetof(FreyaJitContext, defer_count_ptr) == 96,
               "ctx layout");
_Static_assert(offsetof(FreyaJitContext, defer_capacity_ptr) ==
                   104,
               "ctx layout");
_Static_assert(offsetof(FreyaJitContext, frame_count_ptr) == 112,
               "ctx layout");
_Static_assert(sizeof(FreyaVmDefer) ==
                   FREYA_JIT_DEFER_RECORD_SIZE,
               "defer record layout");
_Static_assert(offsetof(FreyaVmDefer, watermark) ==
                   FREYA_JIT_DEFER_WATERMARK_OFFSET,
               "defer record layout");
_Static_assert(offsetof(FreyaVmDefer, locals_end) ==
                   FREYA_JIT_DEFER_LOCALS_END_OFFSET,
               "defer record layout");
_Static_assert(offsetof(FreyaVmDefer, operand_base) ==
                   FREYA_JIT_DEFER_OPERAND_BASE_OFFSET,
               "defer record layout");
_Static_assert(offsetof(FreyaVmDefer, owner) ==
                   FREYA_JIT_DEFER_OWNER_OFFSET,
               "defer record layout");
_Static_assert(offsetof(FreyaVmDefer, cleanup) ==
                   FREYA_JIT_DEFER_CLEANUP_OFFSET,
               "defer record layout");
_Static_assert(offsetof(FreyaVmDefer, capture_count) ==
                   FREYA_JIT_DEFER_CAPTURE_COUNT_OFFSET,
               "defer record layout");
_Static_assert(offsetof(FreyaVmDefer, captures) ==
                   FREYA_JIT_DEFER_CAPTURES_OFFSET,
               "defer record layout");
#endif /* FREYA_JIT_SUPPORTED */

/* Slot stores void or store the new value before releasing the old
   one: the target can be a heap slot (a cell), and release can
   collect synchronously, so a stale slot would make trial deletion
   subtract the old edge twice. */
void freya_jit_release_slot(FreyaValue *slot) {
    FreyaValue old = *slot;
    *slot = freya_value_void();
    freya_value_release(old);
}

void freya_jit_retain_into(FreyaValue *destination,
                           const FreyaValue *source) {
    *destination = freya_value_retain(*source);
}

void freya_jit_store_slot(FreyaValue *target, FreyaValue *value) {
    FreyaValue old = *target;
    *target = *value;
    *value = freya_value_void();
    freya_value_release(old);
}

static FreyaVm *helper_vm(FreyaJitContext *context) {
    return (FreyaVm *)context->vm;
}

/* The function a helper call is attributed to: the inlined
   callee when generated code stored its index plus one in the
   frame (see vm.h), otherwise the frame's own function. The
   attribution is consumed here so a later helper call from the
   caller body can never inherit a stale callee. */
static size_t helper_function(FreyaJitFrame *frame) {
    size_t function = frame->helper_function == 0
                          ? frame->function_index
                          : frame->helper_function - 1;
    frame->helper_function = 0;
    return function;
}

static FreyaSpan helper_span(FreyaVm *vm, FreyaJitFrame *frame,
                             int offset) {
    return vm->program->functions[helper_function(frame)]
        .chunk.spans[offset];
}

static int helper_sync(FreyaVm *vm, FreyaJitFrame *frame) {
    frame->slots = vm->stack;
    frame->capacity = vm->stack_capacity;
    frame->sp = vm->stack + vm->stack_count;
    return vm->failed || vm->exited ? -1 : 0;
}

/* Drain only when a finalizer is actually queued: the
   pending count is the same one generated code checks at
   inlined call sites, and an empty queue makes the drain a
   no-op, so the common helper entry pays one load instead
   of a call into the VM. */
static void helper_drain(FreyaVm *vm) {
    if (vm->jit_ctx.finalizers_ptr == NULL ||
        *vm->jit_ctx.finalizers_ptr != 0) {
        freya_vm_drain_finalizers(vm);
    }
}

static int helper_begin(FreyaVm *vm, FreyaJitFrame *frame) {
    if (vm->stats != NULL) {
        vm->stats->jit_helper_calls++;
    }
    helper_drain(vm);
    return helper_sync(vm, frame);
}

static int helper_finish(FreyaVm *vm, FreyaJitFrame *frame) {
    helper_drain(vm);
    return helper_sync(vm, frame);
}

static uint16_t packed_u16(uint64_t packed, unsigned shift) {
    return (uint16_t)(packed >> shift);
}

/* Binary operations whose semantics live in the shared handlers:
   sized-numeric arithmetic, exponent, floor division, string
   repeat and comparison, membership, slicing is unary-packed,
   concatenation, enum/range/tuple/collection comparison, and
   reference identity. The packed operand is the opcode. Every
   opcode is named: an unlisted opcode is invalid bytecode, never
   a comparison by default. */
int freya_jit_op_binary(FreyaJitContext *context, FreyaJitFrame *frame,
                        uint64_t packed, int offset) {
    FreyaVm *vm = helper_vm(context);
    FreyaOpcode opcode = (FreyaOpcode)packed;
    FreyaSpan span = helper_span(vm, frame, offset);
    if (helper_begin(vm, frame) != 0) {
        return -1;
    }
    switch (opcode) {
    case FREYA_OPCODE_ADD_INTEGER:
    case FREYA_OPCODE_SUB_INTEGER:
    case FREYA_OPCODE_MUL_INTEGER:
    case FREYA_OPCODE_DIV_INTEGER:
    case FREYA_OPCODE_MOD_INTEGER:
    case FREYA_OPCODE_BIT_AND_INTEGER:
    case FREYA_OPCODE_BIT_OR_INTEGER:
    case FREYA_OPCODE_BIT_XOR_INTEGER:
    case FREYA_OPCODE_SHL_INTEGER:
    case FREYA_OPCODE_SHR_INTEGER:
    case FREYA_OPCODE_POW_INTEGER:
    case FREYA_OPCODE_FLOOR_DIV_INTEGER:
        freya_vm_op_integer_arithmetic(vm, opcode, span);
        break;
    case FREYA_OPCODE_ADD_FLOAT:
    case FREYA_OPCODE_SUB_FLOAT:
    case FREYA_OPCODE_MUL_FLOAT:
    case FREYA_OPCODE_DIV_FLOAT:
    case FREYA_OPCODE_POW_FLOAT:
    case FREYA_OPCODE_FLOOR_DIV_FLOAT:
        freya_vm_op_float_arithmetic(vm, opcode, span);
        break;
    case FREYA_OPCODE_CONCAT:
        freya_vm_op_concat(vm);
        break;
    case FREYA_OPCODE_REPEAT_STRING:
        freya_vm_op_repeat_string(vm, span);
        break;
    case FREYA_OPCODE_CONTAINS_INTEGER:
    case FREYA_OPCODE_CONTAINS_FLOAT:
    case FREYA_OPCODE_CONTAINS_BOOLEAN:
    case FREYA_OPCODE_CONTAINS_STRING:
    case FREYA_OPCODE_CONTAINS_ENUM:
    case FREYA_OPCODE_CONTAINS_RANGE:
    case FREYA_OPCODE_CONTAINS_TUPLE:
    case FREYA_OPCODE_SUBSTRING:
    case FREYA_OPCODE_IN_RANGE:
        freya_vm_op_contains(vm, opcode);
        break;
    case FREYA_OPCODE_EQ_COLLECTION:
    case FREYA_OPCODE_CONTAINS_COLLECTION:
        freya_vm_op_collection_compare(vm, opcode);
        break;
    case FREYA_OPCODE_INDEX_LOAD:
        freya_vm_op_index_load(vm, span);
        break;
    case FREYA_OPCODE_MAP_GET_OR_PROBE:
        freya_vm_op_map_get_or_probe(vm);
        break;
    case FREYA_OPCODE_MAP_GET_OR_SELECT:
        freya_vm_op_map_get_or_select(vm);
        break;
    case FREYA_OPCODE_EQ_IDENTITY:
    case FREYA_OPCODE_NE_IDENTITY:
        freya_vm_op_identity(vm, opcode);
        break;
    case FREYA_OPCODE_EQ_INTEGER:
    case FREYA_OPCODE_NE_INTEGER:
    case FREYA_OPCODE_LT_INTEGER:
    case FREYA_OPCODE_LE_INTEGER:
    case FREYA_OPCODE_GT_INTEGER:
    case FREYA_OPCODE_GE_INTEGER:
    case FREYA_OPCODE_EQ_FLOAT:
    case FREYA_OPCODE_NE_FLOAT:
    case FREYA_OPCODE_LT_FLOAT:
    case FREYA_OPCODE_LE_FLOAT:
    case FREYA_OPCODE_GT_FLOAT:
    case FREYA_OPCODE_GE_FLOAT:
    case FREYA_OPCODE_EQ_BOOLEAN:
    case FREYA_OPCODE_NE_BOOLEAN:
    case FREYA_OPCODE_EQ_STRING:
    case FREYA_OPCODE_NE_STRING:
    case FREYA_OPCODE_LT_STRING:
    case FREYA_OPCODE_LE_STRING:
    case FREYA_OPCODE_GT_STRING:
    case FREYA_OPCODE_GE_STRING:
    case FREYA_OPCODE_EQ_ENUM:
    case FREYA_OPCODE_NE_ENUM:
    case FREYA_OPCODE_EQ_RANGE:
    case FREYA_OPCODE_NE_RANGE:
    case FREYA_OPCODE_EQ_TUPLE:
    case FREYA_OPCODE_NE_TUPLE:
        freya_vm_op_comparison(vm, opcode);
        break;
    default:
        freya_vm_runtime_error(vm, span,
            FREYA_DIAG_RUNTIME_INVALID, "invalid bytecode instruction");
        freya_vm_push(vm, freya_value_void());
        break;
    }
    return helper_finish(vm, frame);
}

/* Unary and small-operand operations. Packed layout: opcode in
   bits 0..15, then up to three u16 operands. */
int freya_jit_op_unary(FreyaJitContext *context, FreyaJitFrame *frame,
                       uint64_t packed, int offset) {
    FreyaVm *vm = helper_vm(context);
    FreyaOpcode opcode = (FreyaOpcode)packed_u16(packed, 0);
    uint16_t first = packed_u16(packed, 16);
    uint16_t second = packed_u16(packed, 32);
    uint16_t third = packed_u16(packed, 48);
    FreyaSpan span = helper_span(vm, frame, offset);
    if (helper_begin(vm, frame) != 0) {
        return -1;
    }
    switch (opcode) {
    case FREYA_OPCODE_NEG_INTEGER:
    case FREYA_OPCODE_BIT_NOT_INTEGER:
        freya_vm_op_integer_arithmetic(vm, opcode, span);
        break;
    case FREYA_OPCODE_NEG_FLOAT:
        freya_vm_op_float_arithmetic(vm, opcode, span);
        break;
    case FREYA_OPCODE_ENUM_TAG:
        freya_vm_op_enum_tag(vm);
        break;
    case FREYA_OPCODE_ENUM_PAYLOAD:
        freya_vm_op_enum_payload(vm);
        break;
    case FREYA_OPCODE_MAKE_CELL: {
        FreyaValue value = freya_vm_pop(vm);
        FreyaValue cell = freya_value_heap(FREYA_TYPE_CELL, 1);
        cell.array->items[0] = value;
        freya_vm_push(vm, cell);
        break;
    }
    case FREYA_OPCODE_MAKE_REFERENCE:
        freya_vm_op_make_reference(vm);
        break;
    case FREYA_OPCODE_DEREF_REFERENCE:
        freya_vm_op_deref_reference(vm);
        break;
    case FREYA_OPCODE_TO_STRING_INTEGER:
    case FREYA_OPCODE_TO_STRING_FLOAT:
    case FREYA_OPCODE_TO_STRING_BOOLEAN:
    case FREYA_OPCODE_TO_STRING_CHARACTER:
        freya_vm_to_string(vm, opcode);
        break;
    case FREYA_OPCODE_FORMAT_VALUE:
        freya_vm_format_value(vm, first, second);
        break;
    case FREYA_OPCODE_FIELD_LOAD:
        freya_vm_op_field_load(vm, first);
        break;
    case FREYA_OPCODE_BUILD_ENUM:
        freya_vm_op_build_enum(vm, first, second);
        break;
    case FREYA_OPCODE_SLICE_ARRAY:
    case FREYA_OPCODE_SLICE_STRING:
        freya_vm_op_slice(vm, (uint8_t)first, span,
                          opcode == FREYA_OPCODE_SLICE_STRING);
        break;
    case FREYA_OPCODE_MAKE_ITERATOR:
        freya_vm_make_iterator(vm, (uint8_t)first, second);
        break;
    case FREYA_OPCODE_ITER_NEXT:
        freya_vm_iter_next_op(vm, first, span);
        break;
    case FREYA_OPCODE_CALL_BUILTIN:
        freya_vm_call_builtin(vm, (FreyaBuiltin)first, second, span);
        break;
    case FREYA_OPCODE_CALL_STD:
        freya_vm_call_std(vm, (FreyaStdFn)first, second, third, span);
        break;
    case FREYA_OPCODE_MAKE_CLOSURE:
        freya_vm_make_closure(vm, first, second);
        break;
    case FREYA_OPCODE_CALL_DYNAMIC:
        freya_vm_call_dynamic(vm, first, second, (uint8_t)third, span);
        break;
    default:
        freya_vm_runtime_error(vm, span,
            FREYA_DIAG_RUNTIME_INVALID, "invalid bytecode instruction");
        freya_vm_push(vm, freya_value_void());
        break;
    }
    return helper_finish(vm, frame);
}

/* Aggregate construction and path operations. Packed layout:
   opcode, then operands; BUILD_STRUCT and the path operations
   also carry the chunk offset of their trailing operand list,
   which the shared handler reads through the shared decoding.
   The general frame is at base 0 in its own buffer, so the path
   handlers take base 0 exactly as the VM dispatch passes the
   frame base. */
int freya_jit_op_build(FreyaJitContext *context, FreyaJitFrame *frame,
                       uint64_t packed, int offset) {
    FreyaVm *vm = helper_vm(context);
    FreyaOpcode opcode = (FreyaOpcode)packed_u16(packed, 0);
    uint16_t first = packed_u16(packed, 16);
    uint16_t second = packed_u16(packed, 32);
    uint16_t third = packed_u16(packed, 48);
    size_t function = helper_function(frame);
    const FreyaChunk *chunk =
        &vm->program->functions[function].chunk;
    FreyaSpan span = chunk->spans[offset];
    if (helper_begin(vm, frame) != 0) {
        return -1;
    }
    switch (opcode) {
    case FREYA_OPCODE_BUILD_ARRAY:
        freya_vm_op_build_array(vm, first);
        break;
    case FREYA_OPCODE_BUILD_TUPLE:
        freya_vm_op_build_tuple(vm, first);
        break;
    case FREYA_OPCODE_BUILD_STRUCT:
        freya_vm_op_build_struct(vm, chunk, (size_t)offset + 5, first,
                                 second);
        break;
    case FREYA_OPCODE_BUILD_STRUCT_FUSED:
        freya_vm_op_build_struct_fused(vm, chunk,
                                       (size_t)offset + 5, first,
                                       second);
        break;
    case FREYA_OPCODE_BUILD_TUPLE_FUSED:
        freya_vm_op_build_tuple_fused(vm, chunk,
                                      (size_t)offset + 3, first);
        break;
    case FREYA_OPCODE_BUILD_ARRAY_FUSED:
        freya_vm_op_build_array_fused(vm, chunk,
                                      (size_t)offset + 3, first);
        break;
    case FREYA_OPCODE_BUILD_ENUM_FUSED:
        freya_vm_op_build_enum_fused(vm, chunk,
                                     (size_t)offset + 5, first,
                                     second);
        break;
    case FREYA_OPCODE_BUILD_COLLECTION:
        freya_vm_build_collection(vm, (uint8_t)first, second);
        break;
    case FREYA_OPCODE_BUILD_STRING:
        freya_vm_build_string(vm, chunk, (size_t)offset + 1, span);
        break;
    case FREYA_OPCODE_STORE_LOCAL:
    case FREYA_OPCODE_STORE_RAW_LOCAL:
        freya_vm_op_store_local(
            vm, 0, first,
            opcode == FREYA_OPCODE_STORE_RAW_LOCAL, span);
        break;
    case FREYA_OPCODE_STORE_PATH:
        freya_vm_op_store_path(vm, 0, chunk, (size_t)offset + 5, first,
                               second, span);
        break;
    case FREYA_OPCODE_STORE_PATH_RAW:
        freya_vm_op_store_path_raw(vm, 0, chunk, (size_t)offset + 5,
                                   first, second, span);
        break;
    case FREYA_OPCODE_LOAD_REFERENCE_PATH:
        freya_vm_op_load_reference_path(vm, 0, chunk,
                                        (size_t)offset + 5, first,
                                        second, span);
        break;
    case FREYA_OPCODE_LOAD_PATH:
        freya_vm_op_load_path(vm, 0, chunk, (size_t)offset + 5,
                              first, second, span);
        break;
    case FREYA_OPCODE_TAKE_PATH:
        freya_vm_op_take_path(vm, 0, chunk, (size_t)offset + 5,
                              first, second, span);
        break;
    case FREYA_OPCODE_ENUM_TAG_PATH:
        freya_vm_op_enum_tag_path(vm, 0, chunk,
                                  (size_t)offset + 5, first,
                                  second, span);
        break;
    case FREYA_OPCODE_MAKE_DYNAMIC:
        freya_vm_make_dynamic(vm, (uint8_t)first, chunk,
                          (size_t)offset + 4, second);
        break;
    default:
        (void)third;
        freya_vm_runtime_error(vm, span,
            FREYA_DIAG_RUNTIME_INVALID, "invalid bytecode instruction");
        freya_vm_push(vm, freya_value_void());
        break;
    }
    return helper_finish(vm, frame);
}

/* Direct and method calls. Packed: callee, argc, writeback slot or
   0xFFFF. Arguments are already on the operand stack; entering the
   callee (native scalar, native general, VM frame, or generator
   packaging) is the shared enter path, and a pushed VM frame runs
   to completion here exactly as the dispatch loop would run it. */
int freya_jit_op_call(FreyaJitContext *context, FreyaJitFrame *frame,
                      uint64_t packed, int offset) {
    FreyaVm *vm = helper_vm(context);
    uint16_t callee = packed_u16(packed, 0);
    uint16_t argc = packed_u16(packed, 16);
    uint16_t writeback = packed_u16(packed, 32);
    FreyaSpan span = helper_span(vm, frame, offset);
    size_t saved_frames;
    if (helper_begin(vm, frame) != 0) {
        return -1;
    }
    saved_frames = vm->frame_count;
    if (freya_vm_enter_function(
            vm, callee, argc, NULL,
            writeback == 0xFFFFu ? (size_t)-1 : writeback, NULL, span) &&
        vm->frame_count > saved_frames) {
        freya_vm_execute(vm, saved_frames);
    }
    return helper_finish(vm, frame);
}

/* Inlined call site: drain queued finalizers before the spliced
   body can observe the program, exactly as op_call's begin
   drain does before entering a real frame. The arguments stay
   on the operand stack; a drain failure or exit reports through
   the synchronized owned top, which still holds them. */
int freya_jit_op_drain(FreyaJitContext *context, FreyaJitFrame *frame,
                       uint64_t packed, int offset) {
    FreyaVm *vm = helper_vm(context);
    (void)packed;
    (void)offset;
    return helper_begin(vm, frame);
}

int freya_jit_op_call_value(FreyaJitContext *context,
                            FreyaJitFrame *frame, uint64_t packed,
                            int offset) {
    FreyaVm *vm = helper_vm(context);
    FreyaSpan span = helper_span(vm, frame, offset);
    size_t saved_frames;
    if (helper_begin(vm, frame) != 0) {
        return -1;
    }
    saved_frames = vm->frame_count;
    freya_vm_call_value(vm, packed_u16(packed, 0), span);
    if (!vm->failed && !vm->exited &&
        vm->frame_count > saved_frames) {
        freya_vm_execute(vm, saved_frames);
    }
    return helper_finish(vm, frame);
}

/* Dynamic splice exit writeback while a sort comparator
   guard is active. Packed: the inline self slot and the
   inline local holding the dynamic value. The shared
   writeback is the authority on the guard: it abandons the
   writeback with the sort diagnostic when the self copy
   mutated the array being sorted, and otherwise moves self
   into the dynamic value exactly as the RETURN handler
   does. The dynamic value then releases; the result stays
   on the operand stack above the locals. */
int freya_jit_op_dynamic_writeback(FreyaJitContext *context,
                                   FreyaJitFrame *frame,
                                   uint64_t packed, int offset) {
    FreyaVm *vm = helper_vm(context);
    FreyaSpan span = helper_span(vm, frame, offset);
    FreyaValue *dynamic;
    if (helper_begin(vm, frame) != 0) {
        return -1;
    }
    dynamic = &vm->stack[packed_u16(packed, 16)];
    freya_vm_writeback_self(vm, &vm->stack[packed_u16(packed, 0)],
                            &dynamic->array->items[0], span);
    freya_jit_release_slot(dynamic);
    return helper_finish(vm, frame);
}

/* Core methods. Packed: method, argc, writeback slot, aux. The
   frame argument is this function's VM frame (base 0 in its own
   buffer), which the handler uses for mutating-receiver writeback. */
int freya_jit_op_core_method(FreyaJitContext *context,
                             FreyaJitFrame *frame, uint64_t packed,
                             int offset) {
    FreyaVm *vm = helper_vm(context);
    size_t function = helper_function(frame);
    const FreyaChunk *chunk =
        &vm->program->functions[function].chunk;
    FreyaSpan span = chunk->spans[offset];
    FreyaSortPlaceOperands place;
    const FreyaSortPlaceOperands *place_ptr = NULL;
    if (packed_u16(packed, 48) & FREYA_CORE_AUX_SORT_PLACE) {
        freya_vm_decode_sort_place(chunk, (size_t)offset + 9,
                                   &place);
        place_ptr = &place;
    }
    if (helper_begin(vm, frame) != 0) {
        return -1;
    }
    freya_vm_call_core_method(vm, &vm->frames[vm->frame_count - 1],
                              (FreyaCoreMethod)packed_u16(packed, 0),
                              packed_u16(packed, 16),
                              packed_u16(packed, 32),
                              packed_u16(packed, 48), place_ptr,
                              span);
    return helper_finish(vm, frame);
}

/* Deferred cleanups in a general frame. Packed: opcode,
   watermark or count, segment locals end. The operand
   stack count native code synchronized names the closure
   on top for a push, so the segment operand base is the
   count below it: the temporaries of the expression a
   spliced body sits in stay below that index and release
   with the outer segment on an error unwind. */
int freya_jit_op_defer(FreyaJitContext *context,
                       FreyaJitFrame *frame, uint64_t packed,
                       int offset) {
    FreyaVm *vm = helper_vm(context);
    FreyaOpcode opcode = (FreyaOpcode)packed_u16(packed, 0);
    FreyaSpan span = helper_span(vm, frame, offset);
    if (helper_begin(vm, frame) != 0) {
        return -1;
    }
    if (opcode == FREYA_OPCODE_DEFER_PUSH) {
        size_t operand_base = vm->stack_count - 1;
        freya_vm_defer_push_segment(
            vm, freya_vm_pop(vm), packed_u16(packed, 16),
            packed_u16(packed, 32), operand_base);
    } else if (opcode == FREYA_OPCODE_DEFER_RUN) {
        freya_vm_defer_run_segment(vm, packed_u16(packed, 16),
                                   span);
    } else {
        freya_vm_runtime_error(
            vm, span, FREYA_DIAG_RUNTIME_INVALID,
            "invalid bytecode instruction");
    }
    return helper_finish(vm, frame);
}

/* Proven-local cleanup registration the native record
   write could not take: a finalizer is queued (the drain
   at entry is the drain the closure creation helper
   performed, and its failure leaves the captures on the
   operand stack for the error unwind, unregistered) or
   the record array is full and grows here. Packed: the
   cleanup function, its capture count, the segment
   watermark, and the segment locals end. The captures
   stand on top of the operand stack and move into the
   record inline; the operand base is the stack index
   below them, where the segment temporaries start. */
int freya_jit_op_defer_register(FreyaJitContext *context,
                                FreyaJitFrame *frame,
                                uint64_t packed, int offset) {
    FreyaVm *vm = helper_vm(context);
    uint32_t captures = packed_u16(packed, 16);
    (void)offset;
    if (helper_begin(vm, frame) != 0) {
        return -1;
    }
    freya_vm_defer_push_inline(
        vm, (int32_t)packed_u16(packed, 0), captures,
        packed_u16(packed, 32), packed_u16(packed, 48),
        vm->stack_count - captures);
    return helper_finish(vm, frame);
}

/* Return: move self back for a variable-self method, move the return
   value into the frame result, and release every local and operand
   temporary below it (the ? early return fires mid-expression).
   Mirrors the VM RETURN handler with base 0. */
int freya_jit_op_return(FreyaJitContext *context, FreyaJitFrame *frame,
                        uint64_t packed, int offset) {
    FreyaVm *vm = helper_vm(context);
    FreyaValue value;
    size_t i;
    FreyaSpan span = helper_span(vm, frame, offset);
    (void)packed;
    if (helper_begin(vm, frame) != 0) {
        return -1;
    }
    value = freya_vm_pop(vm);
    if (frame->writeback_value != NULL && frame->locals > 0) {
        /* Move self back exactly as the VM RETURN handler
           does, through a capture or reference cell in the
           target; a self slot shared through a cell copies
           instead. See freya_vm_writeback_self. */
        freya_vm_writeback_self(vm, &vm->stack[0],
                                frame->writeback_value, span);
    }
    /* Reverse order, mirroring the VM RETURN handler:
       operand temporaries first, then locals newest
       first, so queued finalizers drain in destruction
       order. */
    i = vm->stack_count;
    while (i > 0) {
        FreyaValue old;
        i--;
        old = vm->stack[i];
        vm->stack[i] = freya_value_void();
        freya_value_release(old);
    }
    vm->stack_count = 0;
    frame->result = value;
    frame->returned = 1;
    return helper_finish(vm, frame);
}

/* Yield: move the yielded value out of the operand stack into
   the frame, record where the next pull resumes, and report
   suspension. The locals and remaining operand slots stay owned
   in the heap buffer; the wrapper copies them into the suspended
   generator state, where they are ordinary GC edges. Mirrors the
   VM YIELD handler, which pops the value and stops the loop. */
int freya_jit_op_yield(FreyaJitContext *context, FreyaJitFrame *frame,
                       uint64_t packed, int offset) {
    FreyaVm *vm = helper_vm(context);
    (void)offset;
    if (helper_begin(vm, frame) != 0) {
        return -1;
    }
    frame->yield_value = freya_vm_pop(vm);
    frame->resume_offset = (size_t)packed;
    frame->suspended = 1;
    return helper_finish(vm, frame);
}

/* Await, mirroring the VM AWAIT handler: ready pushes the
   result and native execution continues; failed records the
   stored error; pending suspends with the future as the yield
   value and a nonzero return so native code exits through its
   epilogue with locals and operands owned in the buffer. */
int freya_jit_op_await(FreyaJitContext *context, FreyaJitFrame *frame,
                       uint64_t packed, int offset) {
    FreyaVm *vm = helper_vm(context);
    FreyaValue future;
    int64_t state;
    if (helper_begin(vm, frame) != 0) {
        return -1;
    }
    future = freya_vm_pop(vm);
    state = future.array->items[0].integer_value;
    if (state == 3) {
        freya_vm_push(vm,
                      freya_value_retain(future.array->items[5]));
        freya_vm_task_observe(future);
        freya_value_release(future);
        return helper_finish(vm, frame);
    }
    if (state == 4 || state == 5) {
        char message[512];
        FreyaValue error = future.array->items[5];
        if (error.kind == FREYA_TYPE_STRING) {
            size_t length = error.string->length;
            if (length >= sizeof message) {
                length = sizeof message - 1;
            }
            memcpy(message, error.string->data, length);
            message[length] = '\0';
        } else {
            memcpy(message, "task cancelled", 15);
        }
        freya_vm_task_observe(future);
        freya_value_release(future);
        freya_vm_runtime_error(vm, helper_span(vm, frame, offset),
            FREYA_DIAG_RUNTIME_CONCURRENCY,
                               message);
        return helper_finish(vm, frame);
    }
    if (freya_vm_future_eager_channel_poll(
            vm, future, helper_span(vm, frame, offset))) {
        /* A channel transfer that could proceed completed
           at the await point, in FIFO order, without
           suspending this frame; mirrors the VM handler. */
        freya_vm_push(vm,
                      freya_value_retain(future.array->items[5]));
        freya_vm_task_observe(future);
        freya_value_release(future);
        return helper_finish(vm, frame);
    }
    frame->yield_value = future;
    frame->resume_offset = (size_t)packed;
    frame->suspended = 1;
    (void)helper_finish(vm, frame);
    return 1;
}

/* Specialized stack-top helpers; see jit.h. These mirror the
   shared VM handlers for the same opcodes without the dispatch,
   span, and stack synchronization the general helpers need. */

void freya_jit_field_load(FreyaValue *sp, uint16_t field) {
    FreyaValue base = sp[-1];
    FreyaValue value = freya_value_retain(
        base.kind == FREYA_TYPE_TUPLE ? base.tuple_fields[field]
                                      : base.struct_fields[field]);
    freya_value_release(base);
    sp[-1] = value;
}

void freya_jit_enum_tag(FreyaValue *sp) {
    FreyaValue value = sp[-1];
    int64_t tag = (int64_t)value.enum_variant;
    freya_value_release(value);
    sp[-1] = freya_value_integer(tag);
}

void freya_jit_enum_payload(FreyaValue *sp) {
    FreyaValue value = sp[-1];
    FreyaValue payload = freya_value_enum_payload_retained(&value);
    freya_value_release(value);
    sp[-1] = payload;
}

/* value_or on a slotted enumeration: the receiver at sp[-2]
   is an owned temporary, so the winning payload or default
   transfers into the result slot instead of being retained
   as a second copy while the receiver copy is released.
   The result is in place before the loser releases, so a
   collection triggered by that release still sees the
   winner as an owned operand-stack root, exactly as the
   shared handler's retained result. The payload slot is
   pooled with its contents moved out. A payload place a
   reference pattern promoted holds a reference cell in
   the slot instead of the payload itself: the winner is
   then the retained pointee the shared payload reader
   names, and the cell releases after the result is in
   place, exactly as releasing the receiver copy would
   release it. Generated code drains any finalizer the
   loser release queued before the next instruction, as
   the shared handler would. */
void freya_jit_enum_value_or_slotted(FreyaValue *sp) {
    FreyaValue receiver = sp[-2];
    FreyaValue fallback = sp[-1];
    if (receiver.enum_variant == 0) {
        FreyaValue slot = *receiver.enum_payload;
        FreyaValue payload =
            slot.kind == FREYA_TYPE_REFERENCE
                ? freya_value_enum_payload_retained(&receiver)
                : slot;
        if (freya_value_enum_is_fused(&receiver)) {
            /* Void the fused slot instead of pooling
               storage the containing allocation owns: a
               structure tail pools with its structure,
               and a payload slab pools with the payload
               moving out here. */
            *receiver.enum_payload = freya_value_void();
        } else {
            freya_runtime_pool_slots(receiver.enum_payload, 1);
        }
        sp[-2] = payload;
        sp[-1] = freya_value_void();
        if (slot.kind == FREYA_TYPE_REFERENCE) {
            freya_value_release(slot);
        }
        freya_value_release(fallback);
    } else {
        sp[-2] = fallback;
        sp[-1] = freya_value_void();
        freya_value_release(receiver);
    }
}

/* is_some/is_none/is_success/is_failure on a slotted
   enumeration: read the variant, release the owned
   receiver exactly once, and leave the boolean. Generated
   code drains any finalizer the release queued before
   the next instruction, as the shared handler would. */
void freya_jit_enum_is_slotted(FreyaValue *sp, uint16_t variant_zero) {
    FreyaValue receiver = sp[-1];
    int outcome = (receiver.enum_variant == 0) == (variant_zero != 0);
    sp[-1] = freya_value_boolean(outcome);
    freya_value_release(receiver);
}

void freya_jit_build_array(FreyaValue *sp, uint16_t count) {
    FreyaValue array = freya_value_array(count);
    memcpy(array.array->items, sp - count,
           count * sizeof *array.array->items);
    sp[-(int)count] = array;
}

void freya_jit_build_tuple(FreyaValue *sp, uint16_t count) {
    FreyaValue tuple = freya_value_tuple(count);
    memcpy(tuple.tuple_fields, sp - count,
           count * sizeof *tuple.tuple_fields);
    sp[-(int)count] = tuple;
}

void freya_jit_build_enum(FreyaValue *sp, const FreyaIrEnumDecl *decl,
                          uint16_t variant) {
    sp[-1] = freya_value_enum(decl, variant, sp[-1]);
}

/* The wider-payload map get and get_or probe result, as
   declared in jit.h. The result is built before either
   operand releases, exactly as the VM get retains the
   stored value and builds its option result before
   releasing the receiver and key, and it lands in the
   receiver slot before the releases so a collection a
   release triggers sees it as an owned operand root.
   The key slot voids before its release for the same
   stale-edge reason. */
void freya_jit_option_wide(FreyaValue *slots,
                           const FreyaValue *stored,
                           const FreyaIrEnumDecl *decl) {
    FreyaValue receiver = slots[0];
    FreyaValue key = slots[1];
    FreyaValue result = freya_value_retain(*stored);
    if (decl != NULL) {
        result = freya_value_enum(decl, 0, result);
    }
    slots[0] = result;
    slots[1] = freya_value_void();
    freya_value_release(receiver);
    freya_value_release(key);
}

/* End the receiver temporary's ownership for a mutating
   probe whose writeback slot already holds the mutated
   receiver, exactly as the VM operands writeback does:
   when the object is already a buffered purple collector
   root and another owner keeps it alive, the decrement
   finishes inline and the skipped hook only delays a
   collection trigger; every other shape releases in
   full. */
static void release_mutated_receiver(FreyaValue receiver) {
    if (receiver.array->refcount > 1 &&
        receiver.array->gc_buffered &&
        receiver.array->gc_color == FREYA_GC_PURPLE) {
        receiver.array->refcount--;
    } else {
        freya_value_release(receiver);
    }
}

/* The wider-payload map insert probe result, as declared
   in jit.h. The order is the VM operands path exactly:
   collection_insert releases the key operand before the
   previous value leaves the entry and the new value
   lands in it, option_result then wraps the transferred
   previous value, and the receiver temporary releases
   last, the writeback slot already holding the mutated
   receiver. The key slot voids before its release and
   the result lands in the receiver slot before the
   receiver release, so a collection either triggers
   sees no stale operand edge and sees the result as an
   owned root. The previous value is transferred, never
   retained: the entry held its one ownership and the
   option payload holds it now. */
void freya_jit_map_insert_wide(FreyaValue *slots,
                               FreyaValue *entry,
                               const FreyaIrEnumDecl *decl) {
    FreyaValue receiver = slots[0];
    FreyaValue key = slots[1];
    FreyaValue value = slots[2];
    FreyaValue previous;
    FreyaValue result;
    slots[1] = freya_value_void();
    freya_value_release(key);
    previous = entry[1];
    entry[1] = value;
    result = freya_value_enum(decl, 0, previous);
    slots[0] = result;
    slots[2] = freya_value_void();
    release_mutated_receiver(receiver);
}

/* The wider-payload map remove probe result, as declared
   in jit.h. The order is the VM operands path exactly:
   the previous value and removed key leave the entry,
   the entry and bucket tombstone and the live count
   drops - the shell count slot and tombstone shapes
   vm_collection.c defines, generated code having
   already proved the compaction trigger clear, so no
   compaction runs here - the removed key releases,
   option_result wraps the transferred previous value,
   and the key operand and receiver temporary release
   last in that order, the writeback slot already
   holding the mutated receiver. The shell is fully
   consistent before the removed key release, so a
   collection it triggers walks live entries and
   tombstone no-ops only, and the result lands in the
   receiver slot before the operand releases for the
   same root reason as the insert above. */
void freya_jit_map_remove_wide(FreyaValue *slots,
                               FreyaValue *entry,
                               uint64_t *bucket,
                               const FreyaIrEnumDecl *decl) {
    FreyaValue receiver = slots[0];
    FreyaValue key = slots[1];
    FreyaValue removed_key = entry[0];
    FreyaValue previous = entry[1];
    FreyaValue result;
    entry[1] = freya_value_void();
    entry[0] = freya_value_void();
    entry[0].kind = FREYA_TYPE_ERROR;
    entry[0].value_aux = UINT32_MAX;
    *bucket = UINT64_C(0xFFFFFFFF00000000);
    receiver.array->items[2].integer_value--;
    freya_value_release(removed_key);
    result = freya_value_enum(decl, 0, previous);
    slots[0] = result;
    slots[1] = freya_value_void();
    freya_value_release(key);
    release_mutated_receiver(receiver);
}

void freya_jit_build_struct(FreyaValue *sp,
                            const FreyaIrStructDecl *decl,
                            const uint8_t *fields, uint16_t count) {
    FreyaValue value = freya_value_struct(decl);
    uint16_t i;
    for (i = 0; i < count; i++) {
        uint16_t field =
            (uint16_t)(fields[i * 2] | ((uint16_t)fields[i * 2 + 1] << 8));
        value.struct_fields[field] = sp[i - (int)count];
    }
    sp[-(int)count] = value;
}

void freya_jit_build_struct_fused(FreyaValue *sp,
                                  const FreyaCompiledProgram *program,
                                  const uint8_t *operands,
                                  uint16_t count) {
    uint16_t index = (uint16_t)(operands[0] |
                                ((uint16_t)operands[1] << 8));
    sp[-(int)count] = freya_value_struct_fused(
        program->structs[index],
        (const FreyaIrEnumDecl *const *)program->enums,
        program->enum_count, sp - count, operands + 4, count);
}

void freya_jit_build_tuple_fused(FreyaValue *sp,
                                 const FreyaCompiledProgram *program,
                                 const uint8_t *operands,
                                 uint16_t count) {
    sp[-(int)count] = freya_value_tuple_fused(
        (const FreyaIrEnumDecl *const *)program->enums,
        program->enum_count, sp - count, operands + 2, count);
}

void freya_jit_build_array_fused(FreyaValue *sp,
                                 const FreyaCompiledProgram *program,
                                 const uint8_t *operands,
                                 uint16_t count) {
    sp[-(int)count] = freya_value_array_fused(
        (const FreyaIrEnumDecl *const *)program->enums,
        program->enum_count, sp - count, operands + 2, count);
}

void freya_jit_build_enum_fused(FreyaValue *sp,
                                const FreyaCompiledProgram *program,
                                const uint8_t *operands,
                                uint16_t count) {
    uint16_t index = (uint16_t)(operands[0] |
                                ((uint16_t)operands[1] << 8));
    uint16_t variant = (uint16_t)(operands[2] |
                                  ((uint16_t)operands[3] << 8));
    uint16_t struct_index = (uint16_t)(operands[4] |
                                       ((uint16_t)operands[5] << 8));
    sp[-(int)count] = freya_value_enum_fused(
        program->enums[index], variant,
        struct_index == 0xFFFFu
            ? NULL
            : program->structs[struct_index],
        (const FreyaIrEnumDecl *const *)program->enums,
        program->enum_count, sp - count, operands + 8, count);
}

void freya_jit_make_cell(FreyaValue *sp) {
    FreyaValue cell = freya_value_heap(FREYA_TYPE_CELL, 1);
    cell.array->items[0] = sp[-1];
    sp[-1] = cell;
}

void freya_jit_concat(FreyaValue *sp) {
    /* Append consumes both operands and grows a uniquely owned
       left temporary in place; a shared left is copied. */
    sp[-2] = freya_value_string_append(sp[-2], sp[-1]);
}

void freya_jit_concat_storeback(FreyaValue *sp, FreyaValue *target) {
    /* Mirror of the VM CONCAT store-back peek (vm.c): when the
       left string's only owners are the store target local (or
       its captured mutable-variable cell slot) and the operand
       temporary (refcount 2), no alias can observe an in-place
       append, so release the local's reference first and let
       the append grow geometrically. Any alias -- a second
       variable, a capture, or the right operand itself in
       s += s -- makes the refcount 3 or more and the concat
       copies, exactly as the VM does. The store that follows
       writes the result into the voided slot; no Freya code
       runs between here and that store. */
    FreyaValue *held = target;
    while (held->kind == FREYA_TYPE_CELL ||
           held->kind == FREYA_TYPE_REFERENCE) {
        held = &held->array->items[0];
    }
    FreyaValue left = sp[-2];
    if (left.kind == FREYA_TYPE_STRING &&
        left.string->refcount == 2 &&
        held->kind == FREYA_TYPE_STRING &&
        held->string == left.string) {
        *held = freya_value_void();
        freya_value_release(left);
    }
    sp[-2] = freya_value_string_append(sp[-2], sp[-1]);
}
