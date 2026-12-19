#include "vm/internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/utf8.h"
#include "jit/jit.h"
#include "runtime/gc.h"
#include "runtime/value.h"


/* Stack VM. Operand-stack values and frame locals are owned
   references: loading a local retains, storing transfers, and every
   instruction consumes its operands exactly once. Because owned
   references contribute to reference counts, the cycle collector
   sees VM stack and frame values as external references and never
   collects reachable cycles or mid-expression temporaries.
   Call frames live in a fixed array and locals live on the value
   stack, so recursion is bounded by the frame limit, never by the
   C call stack. */

typedef FreyaVmFrame Frame;
typedef FreyaVm Vm;

void *freya_vm_xrealloc(void *ptr, size_t size) {
    void *grown = realloc(ptr, size == 0 ? 1 : size);
    if (grown == NULL) {
        fputs("freya: out of memory\n", stderr);
        exit(2);
    }
    return grown;
}

void freya_vm_ensure_stack(Vm *vm, size_t extra) {
    if (vm->stack_count + extra > vm->stack_capacity) {
        size_t capacity = vm->stack_capacity == 0 ? 256 : vm->stack_capacity;
        while (capacity < vm->stack_count + extra) {
            capacity *= 2;
        }
        vm->stack = (FreyaValue *)freya_vm_xrealloc(vm->stack,
                                           capacity * sizeof *vm->stack);
        vm->stack_capacity = capacity;
    }
}

void freya_vm_push(Vm *vm, FreyaValue value) {
    freya_vm_ensure_stack(vm, 1);
    vm->stack[vm->stack_count++] = value;
}

FreyaValue freya_vm_pop(Vm *vm) {
    return vm->stack[--vm->stack_count];
}

void freya_vm_runtime_error(Vm *vm, FreyaSpan span, const char *message) {
    if (!vm->failed) {
        if (vm->frame_count > 0) {
            vm->diags->current_file =
                vm->frames[vm->frame_count - 1].function->file;
        }
        freya_diag_add(vm->arena, vm->diags, span, "%s", message);
        vm->diags->current_file = NULL;
    }
    vm->failed = 1;
}

static void runtime_error_at(Vm *vm, const FreyaCompiledFunction *function,
                             FreyaSpan span, const char *message) {
    if (!vm->failed) {
        vm->diags->current_file = function->file;
        freya_diag_add(vm->arena, vm->diags, span, "%s", message);
        vm->diags->current_file = NULL;
    }
    vm->failed = 1;
}

uint16_t freya_vm_read_u16(const FreyaChunk *chunk, size_t *ip) {
    uint16_t value = (uint16_t)(chunk->code[*ip] |
                                ((uint16_t)chunk->code[*ip + 1] << 8));
    *ip += 2;
    return value;
}

static int32_t read_i32(const FreyaChunk *chunk, size_t *ip) {
    uint32_t encoded = (uint32_t)chunk->code[*ip] |
                       ((uint32_t)chunk->code[*ip + 1] << 8) |
                       ((uint32_t)chunk->code[*ip + 2] << 16) |
                       ((uint32_t)chunk->code[*ip + 3] << 24);
    *ip += 4;
    return (int32_t)encoded;
}

static int add_overflows(int64_t a, int64_t b, int64_t *result) {
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_add_overflow(a, b, result);
#else
    *result = a + b;
    return 0;
#endif
}

static int sub_overflows(int64_t a, int64_t b, int64_t *result) {
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_sub_overflow(a, b, result);
#else
    *result = a - b;
    return 0;
#endif
}

static int mul_overflows(int64_t a, int64_t b, int64_t *result) {
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_mul_overflow(a, b, result);
#else
    *result = a * b;
    return 0;
#endif
}

int freya_vm_string_compare(const FreyaValue *left, const FreyaValue *right) {
    size_t shared = left->string->length < right->string->length
                        ? left->string->length
                        : right->string->length;
    int order = memcmp(left->string->data, right->string->data, shared);
    if (order != 0) {
        return order;
    }
    if (left->string->length < right->string->length) {
        return -1;
    }
    if (left->string->length > right->string->length) {
        return 1;
    }
    return 0;
}

/* STORE_PATH: stack holds [value, index0, index1, ...] for the index
   steps in path order. Traverses from the root local through field
   and index steps to the destination slot, then stores value,
   releasing the old contents. The root local keeps the container
   alive throughout, and value is an owned reference distinct from
   the slot, so self-assignment and aliasing overwrites are safe. */
static void store_path(Vm *vm, Frame *frame, const FreyaChunk *chunk,
                       size_t *ip, FreyaSpan span) {
    uint16_t root_slot = freya_vm_read_u16(chunk, ip);
    uint16_t step_count = freya_vm_read_u16(chunk, ip);
    size_t instruction_end = *ip + (size_t)step_count * 3;
    size_t index_count = 0;
    size_t i;
    size_t value_pos;
    FreyaValue *slot;
    int ok = 1;
    for (i = 0; i < step_count; i++) {
        if (chunk->code[*ip + i * 3] == 1) {
            index_count++;
        }
    }
    value_pos = vm->stack_count - 1 - index_count;
    slot = &vm->stack[frame->base + root_slot];
    if (slot->kind == FREYA_TYPE_CELL) {
        slot = &slot->array->items[0];
    }
    {
        size_t index_pos = value_pos + 1;
        for (i = 0; i < step_count && ok; i++) {
            uint8_t is_index = chunk->code[*ip + i * 3];
            uint16_t field = (uint16_t)(
                chunk->code[*ip + i * 3 + 1] |
                ((uint16_t)chunk->code[*ip + i * 3 + 2] << 8));
            if (is_index) {
                FreyaValue index = vm->stack[index_pos++];
                if (index.int_value < 0 ||
                    (uint64_t)index.int_value >= slot->array->length) {
                    char message[128];
                    snprintf(message, sizeof message,
                             "array index %lld is out of bounds for "
                             "length %zu",
                             (long long)index.int_value,
                             slot->array->length);
                    freya_vm_runtime_error(vm, span, message);
                    ok = 0;
                } else {
                    slot = &slot->array->items[index.int_value];
                }
            } else if (slot->kind == FREYA_TYPE_TUPLE) {
                slot = &slot->tuple_fields[field];
            } else {
                slot = &slot->struct_fields[field];
            }
        }
    }
    *ip = instruction_end;
    if (ok) {
        FreyaValue value = vm->stack[value_pos];
        freya_value_release(*slot);
        *slot = value; /* ownership moves into the slot */
        vm->stack[value_pos] = freya_value_void();
    }
    while (vm->stack_count > value_pos) {
        freya_value_release(freya_vm_pop(vm));
    }
}

static void unwind(Vm *vm) {
    while (vm->stack_count > 0) {
        freya_value_release(freya_vm_pop(vm));
    }
    vm->frame_count = 0;
}

void freya_vm_execute(Vm *vm, size_t stop_frame_count);

void freya_vm_maybe_compile(Vm *vm, size_t index) {
    if (!vm->options.jit_enabled || vm->jit_state[index] != 0 ||
        vm->call_counts[index] < vm->options.jit_threshold) {
        return;
    }
    vm->jit_codes[index] = freya_jit_compile(vm->program, index);
    vm->jit_state[index] = vm->jit_codes[index] != NULL ? 1 : 2;
    if (vm->jit_codes[index] != NULL && vm->stats != NULL) {
        vm->stats->jit_compiled++;
    }
}

static const char *jit_error_message(int code) {
    switch (code) {
    case FREYA_JIT_ERROR_OVERFLOW:
        return "integer overflow";
    case FREYA_JIT_ERROR_DIVISION_BY_ZERO:
        return "division by zero";
    case FREYA_JIT_ERROR_MODULO_BY_ZERO:
        return "modulo by zero";
    case FREYA_JIT_ERROR_SHIFT:
        return "shift count out of range";
    case FREYA_JIT_ERROR_RECURSION_LIMIT:
        return "recursion limit exceeded (256 nested calls)";
    default:
        return "runtime error";
    }
}

/* Enters native code. Caller has checked the depth limit; this
   accounts the native frame and translates a recorded JIT error
   into a diagnostic exactly once. */
int64_t freya_vm_invoke_native(Vm *vm, size_t index, const int64_t *args) {
    FreyaJitEntry entry = freya_jit_code_entry(vm->jit_codes[index]);
    int64_t result;
    vm->call_depth++;
    if (vm->stats != NULL) {
        vm->stats->jit_calls++;
    }
    result = entry(&vm->jit_ctx, args);
    vm->call_depth--;
    if (vm->jit_ctx.error_code != FREYA_JIT_OK &&
        vm->jit_ctx.error_code != FREYA_JIT_ERROR_VM_FAILED &&
        !vm->failed) {
        const FreyaCompiledFunction *function =
            &vm->program->functions[vm->jit_ctx.error_function];
        runtime_error_at(
            vm, function,
            function->chunk.spans[vm->jit_ctx.error_offset],
            jit_error_message(vm->jit_ctx.error_code));
    }
    return result;
}

/* Called from generated code for every Freya call. Hot callees run
   native; unsupported callees run as a VM frame on the shared
   stack, so mixed JIT/VM call graphs keep one depth limit and one
   diagnostic path. */
int64_t freya_jit_call_helper(FreyaJitContext *context,
                              const int64_t *args, int callee_index,
                              int caller_index, int call_offset) {
    Vm *vm = (Vm *)context->vm;
    const FreyaCompiledFunction *callee =
        &vm->program->functions[callee_index];
    size_t saved_frames;
    size_t i;
    FreyaValue value;
    int64_t bits;
    if (vm->call_depth >= FREYA_MAX_CALL_DEPTH) {
        context->error_code = FREYA_JIT_ERROR_RECURSION_LIMIT;
        context->error_function = caller_index;
        context->error_offset = call_offset;
        return 0;
    }
    vm->call_counts[callee_index]++;
    freya_vm_maybe_compile(vm, (size_t)callee_index);
    if (vm->jit_codes[callee_index] != NULL) {
        return freya_vm_invoke_native(vm, (size_t)callee_index, args);
    }
    saved_frames = vm->frame_count;
    freya_vm_ensure_stack(vm, callee->max_locals + 64);
    vm->frames[vm->frame_count].function = callee;
    vm->frames[vm->frame_count].ip = 0;
    vm->frames[vm->frame_count].base = vm->stack_count;
    vm->frames[vm->frame_count].writeback_slot = (size_t)-1;
    vm->frames[vm->frame_count].writeback_value = NULL;
    vm->frame_count++;
    vm->call_depth++;
    for (i = 0; i < callee->arity; i++) {
        freya_vm_push(vm, freya_jit_bits_value(callee->param_kinds[i], args[i]));
    }
    for (i = callee->arity; i < callee->max_locals; i++) {
        freya_vm_push(vm, freya_value_void());
    }
    freya_vm_execute(vm, saved_frames);
    if (vm->failed) {
        context->error_code = FREYA_JIT_ERROR_VM_FAILED;
        return 0;
    }
    value = freya_vm_pop(vm);
    bits = freya_jit_value_bits(value);
    freya_value_release(value);
    return bits;
}



/* Opcode handler groups. vm_execute is dispatch only; each group
   below owns one category of instruction semantics. Helpers are
   static inline so dispatch stays a single switch with no handler
   table or call overhead in optimized builds. */

/* Checked integer arithmetic for int/i32/u32/u64. Every operation
   is checked against the operand type: overflow, division by zero,
   and out-of-range shift counts are runtime errors, never wraps.
   wrapping_add/sub/mul core methods are the explicit wrapping
   forms. i32/u32 values live in int_value, u64 in uint_value. */
static int64_t int_kind_min(FreyaTypeKind kind) {
    return kind == FREYA_TYPE_I32   ? INT32_MIN
           : kind == FREYA_TYPE_U32 || kind == FREYA_TYPE_U64
               ? 0
               : INT64_MIN;
}
static int64_t int_kind_max(FreyaTypeKind kind) {
    return kind == FREYA_TYPE_I32   ? INT32_MAX
           : kind == FREYA_TYPE_U32 ? (int64_t)UINT32_MAX
                                    : INT64_MAX;
}
static uint64_t int_kind_mask(FreyaTypeKind kind) {
    return kind == FREYA_TYPE_I32 || kind == FREYA_TYPE_U32
               ? UINT64_C(0xFFFFFFFF)
               : UINT64_MAX;
}
static unsigned int_kind_width(FreyaTypeKind kind) {
    return kind == FREYA_TYPE_I32 || kind == FREYA_TYPE_U32 ? 32 : 64;
}
static FreyaValue make_int_kind(FreyaTypeKind kind, int64_t value) {
    return freya_value_sized_int(kind, value);
}
static void push_int_result(Vm *vm, FreyaTypeKind kind, int64_t value,
                            int overflow, FreyaSpan span) {
    if (overflow || value < int_kind_min(kind) ||
        (kind != FREYA_TYPE_U64 && value > int_kind_max(kind))) {
        freya_vm_runtime_error(vm, span, "integer overflow");
        freya_vm_push(vm, freya_value_void());
    } else {
        freya_vm_push(vm, make_int_kind(kind, value));
    }
}

static inline void exec_int_arithmetic(Vm *vm, FreyaOpcode opcode,
                                       FreyaSpan span) {
    if (opcode == FREYA_OPCODE_NEG_INT) {
        FreyaValue operand = freya_vm_pop(vm);
        if (operand.int_value == int_kind_min(operand.kind)) {
            freya_vm_runtime_error(vm, span, "integer overflow");
            freya_vm_push(vm, freya_value_void());
        } else {
            freya_vm_push(vm, make_int_kind(operand.kind,
                                            -operand.int_value));
        }
        return;
    }
    if (opcode == FREYA_OPCODE_BIT_NOT_INT) {
        FreyaValue operand = freya_vm_pop(vm);
        uint64_t bits = operand.kind == FREYA_TYPE_U64
                            ? operand.uint_value
                            : (uint64_t)operand.int_value;
        bits = ~bits & int_kind_mask(operand.kind);
        if (operand.kind == FREYA_TYPE_U64) {
            freya_vm_push(vm, freya_value_u64(bits));
        } else if (operand.kind == FREYA_TYPE_I32) {
            freya_vm_push(vm, make_int_kind(
                                  operand.kind,
                                  (int64_t)(int32_t)(uint32_t)bits));
        } else {
            freya_vm_push(vm, make_int_kind(operand.kind,
                                            (int64_t)bits));
        }
        return;
    }
    {
        FreyaValue right = freya_vm_pop(vm);
        FreyaValue left = freya_vm_pop(vm);
        FreyaTypeKind kind = left.kind;
        if (opcode == FREYA_OPCODE_SHL_INT ||
            opcode == FREYA_OPCODE_SHR_INT) {
            int64_t count = right.kind == FREYA_TYPE_U64
                                ? (right.uint_value > 1000000
                                       ? 1000001
                                       : (int64_t)right.uint_value)
                                : right.int_value;
            if (count < 0 || count >= (int64_t)int_kind_width(kind)) {
                freya_vm_runtime_error(vm, span,
                                       "shift count out of range");
                freya_vm_push(vm, freya_value_void());
            } else if (kind == FREYA_TYPE_U64) {
                freya_vm_push(
                    vm, freya_value_u64(opcode == FREYA_OPCODE_SHL_INT
                                            ? left.uint_value
                                                  << (unsigned)count
                                            : left.uint_value >>
                                                  (unsigned)count));
            } else if (opcode == FREYA_OPCODE_SHL_INT) {
                uint64_t bits = ((uint64_t)left.int_value &
                                 int_kind_mask(kind))
                                << (unsigned)count;
                bits &= int_kind_mask(kind);
                freya_vm_push(
                    vm, make_int_kind(
                            kind, kind == FREYA_TYPE_I32
                                      ? (int64_t)(int32_t)(uint32_t)bits
                                      : (int64_t)bits));
            } else if (kind == FREYA_TYPE_U32) {
                freya_vm_push(vm, make_int_kind(
                                      kind,
                                      (int64_t)((uint32_t)left.int_value >>
                                                (unsigned)count)));
            } else {
                /* Arithmetic shift: sign-extend from the top. */
                uint64_t bits = (uint64_t)left.int_value >>
                                (unsigned)count;
                if (left.int_value < 0 && count > 0) {
                    bits |= ~(uint64_t)0 << (64 - (unsigned)count);
                }
                freya_vm_push(vm, make_int_kind(kind, (int64_t)bits));
            }
            return;
        }
        if (kind == FREYA_TYPE_U64) {
            uint64_t a = left.uint_value;
            uint64_t b = right.uint_value;
            uint64_t result = 0;
            int overflow = 0;
            switch (opcode) {
            case FREYA_OPCODE_ADD_INT:
                result = a + b;
                overflow = result < a;
                break;
            case FREYA_OPCODE_SUB_INT:
                result = a - b;
                overflow = a < b;
                break;
            case FREYA_OPCODE_MUL_INT:
                result = a * b;
                overflow = a != 0 && result / a != b;
                break;
            case FREYA_OPCODE_DIV_INT:
            case FREYA_OPCODE_FLOOR_DIV_INT:
                if (b == 0) {
                    freya_vm_runtime_error(vm, span, "division by zero");
                    freya_vm_push(vm, freya_value_void());
                    return;
                }
                result = a / b;
                break;
            case FREYA_OPCODE_MOD_INT:
                if (b == 0) {
                    freya_vm_runtime_error(vm, span, "modulo by zero");
                    freya_vm_push(vm, freya_value_void());
                    return;
                }
                result = a % b;
                break;
            case FREYA_OPCODE_BIT_AND_INT: result = a & b; break;
            case FREYA_OPCODE_BIT_OR_INT: result = a | b; break;
            case FREYA_OPCODE_BIT_XOR_INT: result = a ^ b; break;
            case FREYA_OPCODE_POW_INT: {
                uint64_t base = a;
                uint64_t exponent = b;
                result = 1;
                while (exponent > 0 && !overflow) {
                    if (exponent & 1) {
                        uint64_t next = result * base;
                        overflow = result != 0 && next / result != base;
                        result = next;
                    }
                    exponent >>= 1;
                    if (exponent > 0 && !overflow) {
                        uint64_t next = base * base;
                        overflow = base != 0 && next / base != base;
                        base = next;
                    }
                }
                break;
            }
            default: break;
            }
            if (overflow) {
                freya_vm_runtime_error(vm, span, "integer overflow");
                freya_vm_push(vm, freya_value_void());
            } else {
                freya_vm_push(vm, freya_value_u64(result));
            }
            return;
        }
        {
            int64_t a = left.int_value;
            int64_t b = right.int_value;
            int64_t computed = 0;
            int overflow = 0;
            if (opcode == FREYA_OPCODE_BIT_AND_INT ||
                opcode == FREYA_OPCODE_BIT_OR_INT ||
                opcode == FREYA_OPCODE_BIT_XOR_INT) {
                uint64_t bits = opcode == FREYA_OPCODE_BIT_AND_INT
                                    ? (uint64_t)a & (uint64_t)b
                                    : opcode == FREYA_OPCODE_BIT_OR_INT
                                          ? (uint64_t)a | (uint64_t)b
                                          : (uint64_t)a ^ (uint64_t)b;
                bits &= int_kind_mask(kind);
                freya_vm_push(
                    vm, make_int_kind(
                            kind, kind == FREYA_TYPE_I32
                                      ? (int64_t)(int32_t)(uint32_t)bits
                                      : (int64_t)bits));
                return;
            }
            if (opcode == FREYA_OPCODE_DIV_INT ||
                opcode == FREYA_OPCODE_MOD_INT ||
                opcode == FREYA_OPCODE_FLOOR_DIV_INT) {
                int64_t quotient;
                int64_t remainder;
                if (b == 0) {
                    freya_vm_runtime_error(
                        vm, span,
                        opcode == FREYA_OPCODE_MOD_INT
                            ? "modulo by zero"
                            : "division by zero");
                    freya_vm_push(vm, freya_value_void());
                    return;
                }
                if (a == int_kind_min(kind) && b == -1 &&
                    opcode != FREYA_OPCODE_MOD_INT) {
                    freya_vm_runtime_error(vm, span, "integer overflow");
                    freya_vm_push(vm, freya_value_void());
                    return;
                }
                quotient = (a == int_kind_min(kind) && b == -1)
                               ? 0
                               : a / b;
                remainder = (a == int_kind_min(kind) && b == -1)
                                ? 0
                                : a % b;
                if (opcode == FREYA_OPCODE_MOD_INT) {
                    computed = remainder;
                } else if (opcode == FREYA_OPCODE_FLOOR_DIV_INT &&
                           remainder != 0 &&
                           ((remainder < 0) != (b < 0))) {
                    computed = quotient - 1;
                } else {
                    computed = quotient;
                }
                push_int_result(vm, kind, computed, 0, span);
                return;
            }
            if (opcode == FREYA_OPCODE_POW_INT) {
                int64_t base = a;
                int64_t exponent = b;
                int64_t result = 1;
                int failed = 0;
                if (exponent < 0) {
                    freya_vm_runtime_error(
                        vm, span,
                        "negative exponent for integer power; use "
                        "float power for fractional results");
                    freya_vm_push(vm, freya_value_void());
                    return;
                }
                while (exponent > 0 && !failed) {
                    if (exponent & 1) {
                        int64_t next;
                        failed = mul_overflows(result, base, &next) ||
                                 next < int_kind_min(kind) ||
                                 next > int_kind_max(kind);
                        result = next;
                    }
                    exponent >>= 1;
                    if (exponent > 0 && !failed) {
                        int64_t next;
                        failed = mul_overflows(base, base, &next);
                        base = next;
                    }
                }
                push_int_result(vm, kind, result, failed, span);
                return;
            }
            if (opcode == FREYA_OPCODE_ADD_INT) {
                overflow = add_overflows(a, b, &computed);
            } else if (opcode == FREYA_OPCODE_SUB_INT) {
                overflow = sub_overflows(a, b, &computed);
            } else {
                overflow = mul_overflows(a, b, &computed);
            }
            push_int_result(vm, kind, computed, overflow, span);
        }
    }
}

static inline void exec_float_arithmetic(Vm *vm, FreyaOpcode opcode,
                                         FreyaSpan span) {
    if (opcode == FREYA_OPCODE_NEG_FLOAT) {
        FreyaValue operand = freya_vm_pop(vm);
        if (operand.kind == FREYA_TYPE_F32) {
            freya_vm_push(vm, freya_value_f32(-(float)operand.float_value));
        } else {
            freya_vm_push(vm, freya_value_float(-operand.float_value));
        }
        return;
    }
    {
        FreyaValue right = freya_vm_pop(vm);
        FreyaValue left = freya_vm_pop(vm);
        double computed = 0.0;
        int is_f32 = left.kind == FREYA_TYPE_F32;
        if ((opcode == FREYA_OPCODE_DIV_FLOAT ||
             opcode == FREYA_OPCODE_FLOOR_DIV_FLOAT) &&
            right.float_value == 0.0) {
            freya_vm_runtime_error(vm, span, "division by zero");
            freya_vm_push(vm, freya_value_void());
            return;
        }
        if (is_f32) {
            float a = (float)left.float_value;
            float b = (float)right.float_value;
            float result;
            switch (opcode) {
            case FREYA_OPCODE_ADD_FLOAT: result = a + b; break;
            case FREYA_OPCODE_SUB_FLOAT: result = a - b; break;
            case FREYA_OPCODE_MUL_FLOAT: result = a * b; break;
            case FREYA_OPCODE_POW_FLOAT: result = powf(a, b); break;
            case FREYA_OPCODE_FLOOR_DIV_FLOAT:
                result = floorf(a / b);
                break;
            default: result = a / b; break;
            }
            freya_vm_push(vm, freya_value_f32(result));
            return;
        }
        if (opcode == FREYA_OPCODE_ADD_FLOAT) {
            computed = left.float_value + right.float_value;
        } else if (opcode == FREYA_OPCODE_SUB_FLOAT) {
            computed = left.float_value - right.float_value;
        } else if (opcode == FREYA_OPCODE_MUL_FLOAT) {
            computed = left.float_value * right.float_value;
        } else if (opcode == FREYA_OPCODE_POW_FLOAT) {
            computed = pow(left.float_value, right.float_value);
        } else if (opcode == FREYA_OPCODE_FLOOR_DIV_FLOAT) {
            computed = floor(left.float_value / right.float_value);
        } else {
            computed = left.float_value / right.float_value;
        }
        freya_vm_push(vm, freya_value_float(computed));
    }
}

int freya_vm_scalar_equal(const FreyaValue *left,
                               const FreyaValue *right) {
    if (left->kind != right->kind) {
        return 0;
    }
    switch (left->kind) {
    case FREYA_TYPE_VOID:
        return 1; /* payload-free enum variants */
    case FREYA_TYPE_INT:
    case FREYA_TYPE_I32:
    case FREYA_TYPE_U32:
    case FREYA_TYPE_CHAR:
        return left->int_value == right->int_value;
    case FREYA_TYPE_U64:
        return left->uint_value == right->uint_value;
    case FREYA_TYPE_FLOAT:
    case FREYA_TYPE_F32:
        return left->float_value == right->float_value;
    case FREYA_TYPE_BOOL:
        return left->bool_value == right->bool_value;
    case FREYA_TYPE_STRING:
        return freya_vm_string_compare(left, right) == 0;
    case FREYA_TYPE_RANGE:
        return left->range_start == right->range_start &&
               left->range_end == right->range_end &&
               left->range_inclusive == right->range_inclusive;
    case FREYA_TYPE_ENUM:
        return left->enum_decl == right->enum_decl &&
               left->enum_variant == right->enum_variant &&
               freya_vm_scalar_equal(left->enum_payload,
                                   right->enum_payload);
    case FREYA_TYPE_TUPLE: {
        size_t i;
        if (left->tuple_length != right->tuple_length) {
            return 0;
        }
        for (i = 0; i < left->tuple_length; i++) {
            if (!freya_vm_scalar_equal(&left->tuple_fields[i],
                                       &right->tuple_fields[i])) {
                return 0;
            }
        }
        return 1;
    }
    default:
        return 0;
    }
}

static inline void exec_comparison(Vm *vm, FreyaOpcode opcode) {
    FreyaValue right = freya_vm_pop(vm);
    FreyaValue left = freya_vm_pop(vm);
    int outcome;
    if (opcode == FREYA_OPCODE_EQ_ENUM ||
        opcode == FREYA_OPCODE_NE_ENUM ||
        opcode == FREYA_OPCODE_EQ_RANGE ||
        opcode == FREYA_OPCODE_NE_RANGE ||
        opcode == FREYA_OPCODE_EQ_TUPLE ||
        opcode == FREYA_OPCODE_NE_TUPLE) {
        int equal = freya_vm_scalar_equal(&left, &right);
        outcome = (opcode == FREYA_OPCODE_EQ_ENUM ||
                   opcode == FREYA_OPCODE_EQ_RANGE ||
                   opcode == FREYA_OPCODE_EQ_TUPLE)
                      ? equal
                      : !equal;
        freya_value_release(left);
        freya_value_release(right);
        freya_vm_push(vm, freya_value_bool(outcome));
        return;
    }
    if (opcode == FREYA_OPCODE_EQ_STRING ||
        opcode == FREYA_OPCODE_NE_STRING ||
        opcode == FREYA_OPCODE_LT_STRING ||
        opcode == FREYA_OPCODE_LE_STRING ||
        opcode == FREYA_OPCODE_GT_STRING ||
        opcode == FREYA_OPCODE_GE_STRING) {
        int comparison = freya_vm_string_compare(&left, &right);
        freya_value_release(left);
        freya_value_release(right);
        switch (opcode) {
        case FREYA_OPCODE_EQ_STRING: outcome = comparison == 0; break;
        case FREYA_OPCODE_NE_STRING: outcome = comparison != 0; break;
        case FREYA_OPCODE_LT_STRING: outcome = comparison < 0; break;
        case FREYA_OPCODE_LE_STRING: outcome = comparison <= 0; break;
        case FREYA_OPCODE_GT_STRING: outcome = comparison > 0; break;
        default: outcome = comparison >= 0; break;
        }
    } else if (opcode == FREYA_OPCODE_EQ_BOOL ||
               opcode == FREYA_OPCODE_NE_BOOL) {
        int equal = left.bool_value == right.bool_value;
        outcome = opcode == FREYA_OPCODE_EQ_BOOL ? equal : !equal;
    } else if (opcode == FREYA_OPCODE_EQ_FLOAT ||
               opcode == FREYA_OPCODE_NE_FLOAT ||
               opcode == FREYA_OPCODE_LT_FLOAT ||
               opcode == FREYA_OPCODE_LE_FLOAT ||
               opcode == FREYA_OPCODE_GT_FLOAT ||
               opcode == FREYA_OPCODE_GE_FLOAT) {
        switch (opcode) {
        case FREYA_OPCODE_EQ_FLOAT:
            outcome = left.float_value == right.float_value;
            break;
        case FREYA_OPCODE_NE_FLOAT:
            outcome = left.float_value != right.float_value;
            break;
        case FREYA_OPCODE_LT_FLOAT:
            outcome = left.float_value < right.float_value;
            break;
        case FREYA_OPCODE_LE_FLOAT:
            outcome = left.float_value <= right.float_value;
            break;
        case FREYA_OPCODE_GT_FLOAT:
            outcome = left.float_value > right.float_value;
            break;
        default:
            outcome = left.float_value >= right.float_value;
            break;
        }
    } else {
        int comparison =
            left.kind == FREYA_TYPE_U64
                ? (left.uint_value < right.uint_value   ? -1
                   : left.uint_value > right.uint_value ? 1
                                                        : 0)
                : (left.int_value < right.int_value   ? -1
                   : left.int_value > right.int_value ? 1
                                                      : 0);
        switch (opcode) {
        case FREYA_OPCODE_EQ_INT: outcome = comparison == 0; break;
        case FREYA_OPCODE_NE_INT: outcome = comparison != 0; break;
        case FREYA_OPCODE_LT_INT: outcome = comparison < 0; break;
        case FREYA_OPCODE_LE_INT: outcome = comparison <= 0; break;
        case FREYA_OPCODE_GT_INT: outcome = comparison > 0; break;
        default: outcome = comparison >= 0; break;
        }
    }
    freya_vm_push(vm, freya_value_bool(outcome));
}

int freya_vm_enter_function(Vm *vm, size_t index, size_t argc,
                            FreyaValue *closure_env,
                            size_t writeback_slot,
                            FreyaValue *writeback_value, FreyaSpan span) {
    const FreyaCompiledFunction *callee = &vm->program->functions[index];
    Frame *next;
    size_t i;
    if (vm->call_depth >= FREYA_MAX_CALL_DEPTH) {
        freya_vm_runtime_error(vm, span,
                               "recursion limit exceeded (256 nested calls)");
        return 0;
    }
    vm->call_counts[index]++;
    if (callee->is_generator) {
        /* Calling a generator never runs its body and never enters
           native code: it packages the arguments (and captures) as a
           suspended Iterator value. */
        freya_vm_make_generator(vm, index, argc, closure_env);
        return 1;
    }
    if (closure_env == NULL) {
        freya_vm_maybe_compile(vm, index);
        if (vm->jit_codes[index] != NULL) {
            int64_t *args = (int64_t *)freya_vm_xrealloc(
                NULL, (argc == 0 ? 1 : argc) * sizeof *args);
            int64_t bits;
            for (i = 0; i < argc; i++) {
                args[i] = freya_jit_value_bits(
                    vm->stack[vm->stack_count - argc + i]);
            }
            for (i = 0; i < argc; i++) {
                freya_value_release(freya_vm_pop(vm));
            }
            bits = freya_vm_invoke_native(vm, index, args);
            free(args);
            if (!vm->failed) {
                freya_vm_push(vm, freya_jit_bits_value(callee->return_kind, bits));
            } else {
                freya_vm_push(vm, freya_value_void());
            }
            return 1;
        }
    }
    freya_vm_ensure_stack(vm, callee->max_locals + 64);
    next = &vm->frames[vm->frame_count++];
    vm->call_depth++;
    next->function = callee;
    next->ip = 0;
    next->base = vm->stack_count - argc;
    next->writeback_slot = writeback_slot;
    next->writeback_value = writeback_value;
    if (closure_env != NULL) {
        for (i = 0; i < callee->capture_count; i++) {
            freya_vm_push(vm, freya_value_retain(closure_env->array->items[i + 1]));
        }
    }
    while (vm->stack_count < next->base + callee->max_locals) {
        freya_vm_push(vm, freya_value_void());
    }
    return 1;
}

FreyaValue freya_vm_call_sync(Vm *vm, size_t index, FreyaValue *args,
                              size_t argc, FreyaValue *closure_env,
                              FreyaValue *writeback_value, FreyaSpan span) {
    size_t saved_frames = vm->frame_count;
    size_t i;
    for (i = 0; i < argc; i++) {
        freya_vm_push(vm, args[i]);
    }
    if (!freya_vm_enter_function(vm, index, argc, closure_env, (size_t)-1,
                                 writeback_value, span)) {
        for (i = 0; i < argc; i++) {
            freya_value_release(freya_vm_pop(vm));
        }
        return freya_value_void();
    }
    if (vm->frame_count > saved_frames) {
        freya_vm_execute(vm, saved_frames);
    }
    if (vm->failed) {
        return freya_value_void();
    }
    return freya_vm_pop(vm);
}

FreyaValue freya_vm_call_closure_sync(Vm *vm, FreyaValue closure,
                                      FreyaValue *args, size_t argc,
                                      FreyaSpan span) {
    size_t index = (size_t)closure.array->items[0].int_value;
    return freya_vm_call_sync(vm, index, args, argc, &closure, NULL, span);
}

static inline void exec_call(Vm *vm, Frame *frame,
                             const FreyaChunk *chunk, FreyaSpan span,
                             int is_method) {
    uint16_t index = freya_vm_read_u16(chunk, &frame->ip);
    uint16_t argc = freya_vm_read_u16(chunk, &frame->ip);
    uint16_t writeback = is_method ? freya_vm_read_u16(chunk, &frame->ip)
                                   : 0xFFFFu;
    freya_vm_enter_function(vm, index, argc, NULL,
                            writeback == 0xFFFFu ? (size_t)-1 : writeback,
                            NULL, span);
}

static inline void exec_build_array(Vm *vm, Frame *frame,
                                    const FreyaChunk *chunk) {
            uint16_t count = freya_vm_read_u16(chunk, &frame->ip);
            FreyaValue array = freya_value_array(count);
            size_t i;
            for (i = 0; i < count; i++) {
                array.array->items[i] =
                    vm->stack[vm->stack_count - count + i];
            }
            vm->stack_count -= count;
            freya_vm_push(vm, array);
}

static inline void exec_build_struct(Vm *vm, Frame *frame,
                                     const FreyaChunk *chunk) {
            uint16_t index = freya_vm_read_u16(chunk, &frame->ip);
            uint16_t count = freya_vm_read_u16(chunk, &frame->ip);
            FreyaValue value =
                freya_value_struct(vm->program->structs[index]);
            size_t i;
            for (i = 0; i < count; i++) {
                uint16_t field = freya_vm_read_u16(chunk, &frame->ip);
                value.struct_fields[field] =
                    vm->stack[vm->stack_count - count + i];
            }
            vm->stack_count -= count;
            freya_vm_push(vm, value);
}

static inline void exec_build_tuple(Vm *vm, Frame *frame,
                                    const FreyaChunk *chunk) {
    uint16_t count = freya_vm_read_u16(chunk, &frame->ip);
    FreyaValue tuple = freya_value_tuple(count);
    size_t i;
    for (i = 0; i < count; i++) {
        tuple.tuple_fields[i] = vm->stack[vm->stack_count - count + i];
    }
    vm->stack_count -= count;
    freya_vm_push(vm, tuple);
}

static inline void exec_index_load(Vm *vm, FreyaSpan span) {
            FreyaValue index = freya_vm_pop(vm);
            FreyaValue base = freya_vm_pop(vm);
            if (base.kind == FREYA_TYPE_MAP) {
                freya_vm_push(vm, freya_vm_collection_index(
                                      vm, base, index, span));
                return;
            }
            if (base.kind == FREYA_TYPE_STRING) {
                /* Codepoint indexing: s[i] is the i-th char. This
                   scans from the start, so it is O(n); iteration
                   and chars() are the linear paths. */
                size_t offset = index.int_value < 0
                                    ? (size_t)-1
                                    : freya_utf8_offset(
                                          base.string->data,
                                          base.string->length,
                                          (size_t)index.int_value);
                if (offset == (size_t)-1 ||
                    offset >= base.string->length) {
                    char message[128];
                    snprintf(message, sizeof message,
                             "string index %lld is out of bounds for "
                             "length %zu",
                             (long long)index.int_value,
                             freya_utf8_count(base.string->data,
                                              base.string->length));
                    freya_vm_runtime_error(vm, span, message);
                    freya_value_release(base);
                    freya_vm_push(vm, freya_value_void());
                } else {
                    uint32_t codepoint = 0;
                    freya_utf8_decode(base.string->data + offset,
                                      base.string->length - offset,
                                      &codepoint);
                    freya_value_release(base);
                    freya_vm_push(vm, freya_value_char(codepoint));
                }
                return;
            }
            if (index.int_value < 0 ||
                (uint64_t)index.int_value >= base.array->length) {
                char message[128];
                snprintf(message, sizeof message,
                         "array index %lld is out of bounds for length %zu",
                         (long long)index.int_value, base.array->length);
                freya_vm_runtime_error(vm, span, message);
                freya_value_release(base);
                freya_vm_push(vm, freya_value_void());
            } else {
                FreyaValue element = freya_value_retain(
                    base.array->items[index.int_value]);
                freya_value_release(base);
                freya_vm_push(vm, element);
            }
}

static inline void exec_field_load(Vm *vm, Frame *frame,
                                   const FreyaChunk *chunk) {
            uint16_t field = freya_vm_read_u16(chunk, &frame->ip);
            FreyaValue base = freya_vm_pop(vm);
            FreyaValue value = freya_value_retain(
                base.kind == FREYA_TYPE_TUPLE ? base.tuple_fields[field]
                                              : base.struct_fields[field]);
            freya_value_release(base);
            freya_vm_push(vm, value);
}




static inline void exec_repeat_string(Vm *vm, FreyaSpan span) {
    FreyaValue right = freya_vm_pop(vm);
    FreyaValue left = freya_vm_pop(vm);
    const FreyaValue *string_value =
        left.kind == FREYA_TYPE_STRING ? &left : &right;
    int64_t count = left.kind == FREYA_TYPE_STRING ? right.int_value
                                                   : left.int_value;
    size_t length;
    size_t i;
    FreyaValue result;
    if (count < 0) {
        freya_vm_runtime_error(vm, span, "string repeat count is negative");
        freya_value_release(left);
        freya_value_release(right);
        freya_vm_push(vm, freya_value_void());
        return;
    }
    if (string_value->string->length > 0 &&
        (uint64_t)count >
            (uint64_t)(64u * 1024u * 1024u) /
                string_value->string->length) {
        freya_vm_runtime_error(vm, span, "string repeat result is too large");
        freya_value_release(left);
        freya_value_release(right);
        freya_vm_push(vm, freya_value_void());
        return;
    }
    length = string_value->string->length * (size_t)count;
    result = freya_value_string("", 0);
    /* Rebuild at the exact size through concat-free allocation:
       freya_value_string copies, so build in a scratch buffer. */
    freya_value_release(result);
    {
        char *buffer = (char *)freya_vm_xrealloc(NULL, length == 0 ? 1 : length);
        for (i = 0; i < (size_t)count; i++) {
            memcpy(buffer + i * string_value->string->length,
                   string_value->string->data,
                   string_value->string->length);
        }
        result = freya_value_string(buffer, length);
        free(buffer);
    }
    freya_value_release(left);
    freya_value_release(right);
    freya_vm_push(vm, result);
}

static inline void exec_contains(Vm *vm, FreyaOpcode opcode) {
    FreyaValue right = freya_vm_pop(vm);
    FreyaValue left = freya_vm_pop(vm);
    int found = 0;
    size_t i;
    if (opcode == FREYA_OPCODE_SUBSTRING) {
        size_t haystack = right.string->length;
        size_t needle = left.string->length;
        if (needle == 0) {
            found = 1;
        } else if (needle <= haystack) {
            for (i = 0; i + needle <= haystack && !found; i++) {
                found = memcmp(right.string->data + i, left.string->data,
                               needle) == 0;
            }
        }
    } else if (opcode == FREYA_OPCODE_IN_RANGE) {
        int64_t value = left.int_value;
        found = value >= right.range_start &&
                (right.range_inclusive ? value <= right.range_end
                                       : value < right.range_end);
    } else {
        for (i = 0; i < right.array->length && !found; i++) {
            found = freya_vm_scalar_equal(&left, &right.array->items[i]);
        }
    }
    freya_value_release(left);
    freya_value_release(right);
    freya_vm_push(vm, freya_value_bool(found));
}

static inline void exec_slice(Vm *vm, Frame *frame,
                              const FreyaChunk *chunk, FreyaSpan span,
                              int is_string) {
    uint8_t flags = chunk->code[frame->ip++];
    FreyaValue end_value = freya_vm_pop(vm);
    FreyaValue start_value = freya_vm_pop(vm);
    FreyaValue base = freya_vm_pop(vm);
    int64_t length = is_string
                         ? (int64_t)freya_utf8_count(base.string->data,
                                                     base.string->length)
                         : (int64_t)base.array->length;
    int64_t start = (flags & 1) ? start_value.int_value : 0;
    int64_t end = (flags & 2) ? end_value.int_value : length;
    if (start < 0 || end < start || end > length) {
        char message[160];
        snprintf(message, sizeof message,
                 "slice bounds %lld..%lld are out of range for "
                 "length %lld",
                 (long long)start, (long long)end, (long long)length);
        freya_vm_runtime_error(vm, span, message);
        freya_value_release(base);
        freya_vm_push(vm, freya_value_void());
        return;
    }
    if (is_string) {
        size_t start_byte = freya_utf8_offset(base.string->data,
                                              base.string->length,
                                              (size_t)start);
        size_t end_byte = freya_utf8_offset(base.string->data,
                                            base.string->length,
                                            (size_t)end);
        FreyaValue result = freya_value_string(
            base.string->data + start_byte, end_byte - start_byte);
        freya_value_release(base);
        freya_vm_push(vm, result);
    } else {
        FreyaValue result = freya_value_array((size_t)(end - start));
        int64_t i;
        for (i = start; i < end; i++) {
            result.array->items[i - start] =
                freya_value_retain(base.array->items[i]);
        }
        freya_value_release(base);
        freya_vm_push(vm, result);
    }
}

static inline void exec_build_enum(Vm *vm, Frame *frame,
                                   const FreyaChunk *chunk) {
    uint16_t index = freya_vm_read_u16(chunk, &frame->ip);
    uint16_t variant = freya_vm_read_u16(chunk, &frame->ip);
    FreyaValue payload = freya_vm_pop(vm);
    freya_vm_push(vm, freya_value_enum(vm->program->enums[index], variant,
                              payload));
}

void freya_vm_execute(Vm *vm, size_t stop_frame_count) {
    while (vm->frame_count > stop_frame_count && !vm->failed &&
           !vm->suspended) {
        Frame *frame = &vm->frames[vm->frame_count - 1];
        const FreyaChunk *chunk = &frame->function->chunk;
        size_t offset = frame->ip;
        FreyaSpan span = chunk->spans[offset];
        FreyaOpcode opcode = (FreyaOpcode)chunk->code[frame->ip++];
        switch (opcode) {
        case FREYA_OPCODE_CONST: {
            uint16_t index = freya_vm_read_u16(chunk, &frame->ip);
            freya_vm_push(vm, freya_value_retain(chunk->constants[index]));
            break;
        }
        case FREYA_OPCODE_VOID:
            freya_vm_push(vm, freya_value_void());
            break;
        case FREYA_OPCODE_TRUE:
            freya_vm_push(vm, freya_value_bool(1));
            break;
        case FREYA_OPCODE_FALSE:
            freya_vm_push(vm, freya_value_bool(0));
            break;
        case FREYA_OPCODE_LOAD_LOCAL: {
            uint16_t slot = freya_vm_read_u16(chunk, &frame->ip);
            FreyaValue value = vm->stack[frame->base + slot];
            if (value.kind == FREYA_TYPE_CELL) {
                value = value.array->items[0];
            }
            freya_vm_push(vm, freya_value_retain(value));
            break;
        }
        case FREYA_OPCODE_LOAD_RAW_LOCAL: {
            uint16_t slot = freya_vm_read_u16(chunk, &frame->ip);
            freya_vm_push(vm, freya_value_retain(vm->stack[frame->base + slot]));
            break;
        }
        case FREYA_OPCODE_MAKE_CELL: {
            FreyaValue value = freya_vm_pop(vm);
            FreyaValue cell = freya_value_heap(FREYA_TYPE_CELL, 1);
            cell.array->items[0] = value;
            freya_vm_push(vm, cell);
            break;
        }
        case FREYA_OPCODE_STORE_LOCAL: {
            uint16_t slot = freya_vm_read_u16(chunk, &frame->ip);
            FreyaValue value = freya_vm_pop(vm);
            FreyaValue *target = &vm->stack[frame->base + slot];
            if (target->kind == FREYA_TYPE_CELL &&
                value.kind != FREYA_TYPE_CELL) {
                freya_value_release(target->array->items[0]);
                target->array->items[0] = value;
            } else {
                freya_value_release(*target);
                *target = value;
            }
            break;
        }
        case FREYA_OPCODE_RELEASE_LOCAL: {
            uint16_t slot = freya_vm_read_u16(chunk, &frame->ip);
            freya_value_release(vm->stack[frame->base + slot]);
            vm->stack[frame->base + slot] = freya_value_void();
            break;
        }
        case FREYA_OPCODE_INC_LOCAL: {
            uint16_t slot = freya_vm_read_u16(chunk, &frame->ip);
            FreyaValue *target = &vm->stack[frame->base + slot];
            if (target->kind == FREYA_TYPE_CELL) {
                target = &target->array->items[0];
            }
            target->int_value++;
            break;
        }
        case FREYA_OPCODE_POP:
            freya_value_release(freya_vm_pop(vm));
            break;
        case FREYA_OPCODE_DUP:
            freya_vm_push(vm, freya_value_retain(vm->stack[vm->stack_count - 1]));
            break;
        case FREYA_OPCODE_ADD_INT:
        case FREYA_OPCODE_SUB_INT:
        case FREYA_OPCODE_MUL_INT:
        case FREYA_OPCODE_DIV_INT:
        case FREYA_OPCODE_MOD_INT:
        case FREYA_OPCODE_NEG_INT:
        case FREYA_OPCODE_BIT_AND_INT:
        case FREYA_OPCODE_BIT_OR_INT:
        case FREYA_OPCODE_BIT_XOR_INT:
        case FREYA_OPCODE_BIT_NOT_INT:
        case FREYA_OPCODE_SHL_INT:
        case FREYA_OPCODE_SHR_INT:
        case FREYA_OPCODE_POW_INT:
        case FREYA_OPCODE_FLOOR_DIV_INT:
            exec_int_arithmetic(vm, opcode, span);
            break;
        case FREYA_OPCODE_ADD_FLOAT:
        case FREYA_OPCODE_SUB_FLOAT:
        case FREYA_OPCODE_MUL_FLOAT:
        case FREYA_OPCODE_DIV_FLOAT:
        case FREYA_OPCODE_NEG_FLOAT:
        case FREYA_OPCODE_POW_FLOAT:
        case FREYA_OPCODE_FLOOR_DIV_FLOAT:
            exec_float_arithmetic(vm, opcode, span);
            break;
        case FREYA_OPCODE_REPEAT_STRING:
            exec_repeat_string(vm, span);
            break;
        case FREYA_OPCODE_CONTAINS_INT:
        case FREYA_OPCODE_CONTAINS_FLOAT:
        case FREYA_OPCODE_CONTAINS_BOOL:
        case FREYA_OPCODE_CONTAINS_STRING:
        case FREYA_OPCODE_CONTAINS_ENUM:
        case FREYA_OPCODE_CONTAINS_RANGE:
        case FREYA_OPCODE_CONTAINS_TUPLE:
        case FREYA_OPCODE_SUBSTRING:
        case FREYA_OPCODE_IN_RANGE:
            exec_contains(vm, opcode);
            break;
        case FREYA_OPCODE_SLICE_ARRAY:
            exec_slice(vm, frame, chunk, span, 0);
            break;
        case FREYA_OPCODE_SLICE_STRING:
            exec_slice(vm, frame, chunk, span, 1);
            break;
        case FREYA_OPCODE_BUILD_RANGE: {
            uint8_t inclusive = chunk->code[frame->ip++];
            FreyaValue end = freya_vm_pop(vm);
            FreyaValue start = freya_vm_pop(vm);
            freya_vm_push(vm, freya_value_range(start.int_value, end.int_value,
                                       inclusive));
            break;
        }
        case FREYA_OPCODE_RANGE_START:
        case FREYA_OPCODE_RANGE_END:
        case FREYA_OPCODE_RANGE_INCLUSIVE: {
            FreyaValue range = freya_vm_pop(vm);
            if (opcode == FREYA_OPCODE_RANGE_START) {
                freya_vm_push(vm, freya_value_int(range.range_start));
            } else if (opcode == FREYA_OPCODE_RANGE_END) {
                freya_vm_push(vm, freya_value_int(range.range_end));
            } else {
                freya_vm_push(vm, freya_value_bool(range.range_inclusive));
            }
            break;
        }
        case FREYA_OPCODE_BUILD_ENUM:
            exec_build_enum(vm, frame, chunk);
            break;
        case FREYA_OPCODE_ENUM_TAG: {
            FreyaValue value = freya_vm_pop(vm);
            int64_t tag = (int64_t)value.enum_variant;
            freya_value_release(value);
            freya_vm_push(vm, freya_value_int(tag));
            break;
        }
        case FREYA_OPCODE_ENUM_PAYLOAD: {
            FreyaValue value = freya_vm_pop(vm);
            FreyaValue payload =
                freya_value_retain(*value.enum_payload);
            freya_value_release(value);
            freya_vm_push(vm, payload);
            break;
        }
        case FREYA_OPCODE_CONCAT: {
            FreyaValue right = freya_vm_pop(vm);
            FreyaValue left = freya_vm_pop(vm);
            FreyaValue joined = freya_value_string_concat(&left, &right);
            freya_value_release(left);
            freya_value_release(right);
            freya_vm_push(vm, joined);
            break;
        }
        case FREYA_OPCODE_NOT: {
            FreyaValue operand = freya_vm_pop(vm);
            freya_vm_push(vm, freya_value_bool(!operand.bool_value));
            break;
        }
        case FREYA_OPCODE_EQ_INT:
        case FREYA_OPCODE_NE_INT:
        case FREYA_OPCODE_LT_INT:
        case FREYA_OPCODE_LE_INT:
        case FREYA_OPCODE_GT_INT:
        case FREYA_OPCODE_GE_INT:
        case FREYA_OPCODE_EQ_FLOAT:
        case FREYA_OPCODE_NE_FLOAT:
        case FREYA_OPCODE_LT_FLOAT:
        case FREYA_OPCODE_LE_FLOAT:
        case FREYA_OPCODE_GT_FLOAT:
        case FREYA_OPCODE_GE_FLOAT:
        case FREYA_OPCODE_EQ_BOOL:
        case FREYA_OPCODE_NE_BOOL:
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
            exec_comparison(vm, opcode);
            break;
        case FREYA_OPCODE_JUMP: {
            int32_t jump = read_i32(chunk, &frame->ip);
            frame->ip = (size_t)((int64_t)frame->ip + jump);
            break;
        }
        case FREYA_OPCODE_JUMP_IF_FALSE: {
            int32_t jump = read_i32(chunk, &frame->ip);
            FreyaValue condition = freya_vm_pop(vm);
            if (!condition.bool_value) {
                frame->ip = (size_t)((int64_t)frame->ip + jump);
            }
            break;
        }
        case FREYA_OPCODE_JUMP_IF_FALSE_KEEP: {
            int32_t jump = read_i32(chunk, &frame->ip);
            if (!vm->stack[vm->stack_count - 1].bool_value) {
                frame->ip = (size_t)((int64_t)frame->ip + jump);
            }
            break;
        }
        case FREYA_OPCODE_JUMP_IF_TRUE_KEEP: {
            int32_t jump = read_i32(chunk, &frame->ip);
            if (vm->stack[vm->stack_count - 1].bool_value) {
                frame->ip = (size_t)((int64_t)frame->ip + jump);
            }
            break;
        }
        case FREYA_OPCODE_CALL:
            exec_call(vm, frame, chunk, span, 0);
            break;
        case FREYA_OPCODE_CALL_METHOD:
            exec_call(vm, frame, chunk, span, 1);
            break;
        case FREYA_OPCODE_CALL_BUILTIN: {
            FreyaBuiltin builtin = (FreyaBuiltin)chunk->code[frame->ip++];
            size_t argc = chunk->code[frame->ip++];
            freya_vm_call_builtin(vm, builtin, argc, span);
            break;
        }
        case FREYA_OPCODE_MAKE_CLOSURE:
            freya_vm_make_closure(vm, frame, chunk);
            break;
        case FREYA_OPCODE_CALL_VALUE:
            freya_vm_call_value(vm, frame, chunk, span);
            break;
        case FREYA_OPCODE_MAKE_ITERATOR:
            freya_vm_make_iterator(vm, frame, chunk);
            break;
        case FREYA_OPCODE_ITER_NEXT:
            freya_vm_iter_next_op(vm, frame, chunk, span);
            break;
        case FREYA_OPCODE_CALL_CORE_METHOD:
            freya_vm_call_core_method(vm, frame, chunk, span);
            break;
        case FREYA_OPCODE_CALL_STD:
            freya_vm_call_std(vm, frame, chunk, span);
            break;
        case FREYA_OPCODE_TO_STRING_INT:
        case FREYA_OPCODE_TO_STRING_FLOAT:
        case FREYA_OPCODE_TO_STRING_BOOL:
        case FREYA_OPCODE_TO_STRING_CHAR:
            freya_vm_to_string(vm, opcode);
            break;
        case FREYA_OPCODE_BUILD_COLLECTION:
            freya_vm_build_collection(vm, frame, chunk);
            break;
        case FREYA_OPCODE_EQ_COLLECTION: {
            FreyaValue right = freya_vm_pop(vm);
            FreyaValue left = freya_vm_pop(vm);
            int equal = freya_vm_collection_equal(&left, &right);
            freya_value_release(left);
            freya_value_release(right);
            freya_vm_push(vm, freya_value_bool(equal));
            break;
        }
        case FREYA_OPCODE_CONTAINS_COLLECTION: {
            FreyaValue right = freya_vm_pop(vm);
            FreyaValue left = freya_vm_pop(vm);
            int found = freya_vm_collection_contains(&right, &left);
            freya_value_release(left);
            freya_value_release(right);
            freya_vm_push(vm, freya_value_bool(found));
            break;
        }
        case FREYA_OPCODE_FORMAT_VALUE: {
            uint16_t width = freya_vm_read_u16(chunk, &frame->ip);
            uint16_t precision = freya_vm_read_u16(chunk, &frame->ip);
            freya_vm_format_value(vm, width, precision);
            break;
        }
        case FREYA_OPCODE_RETURN: {
            FreyaValue value = freya_vm_pop(vm);
            size_t i;
            FreyaValue self_value = vm->stack[frame->base];
            if (self_value.kind == FREYA_TYPE_CELL) {
                self_value = self_value.array->items[0];
            }
            if (frame->writeback_value != NULL) {
                FreyaValue self_copy = freya_value_retain(self_value);
                freya_value_release(*frame->writeback_value);
                *frame->writeback_value = self_copy;
            } else if (frame->writeback_slot != (size_t)-1 &&
                       vm->frame_count > 1) {
                Frame *caller = &vm->frames[vm->frame_count - 2];
                FreyaValue self_copy = freya_value_retain(self_value);
                FreyaValue *target =
                    &vm->stack[caller->base + frame->writeback_slot];
                if (target->kind == FREYA_TYPE_CELL) {
                    freya_value_release(target->array->items[0]);
                    target->array->items[0] = self_copy;
                } else {
                    freya_value_release(*target);
                    *target = self_copy;
                }
            }
            /* Release locals and any operand-stack temporaries the
               frame still holds below the return value. The ? early
               return can fire mid-expression, with earlier operands
               still on the stack; they are owned by this frame. */
            for (i = frame->base; i < vm->stack_count; i++) {
                freya_value_release(vm->stack[i]);
                vm->stack[i] = freya_value_void();
            }
            vm->stack_count = frame->base;
            vm->frame_count--;
            vm->call_depth--;
            if (vm->frame_count == 0) {
                vm->result = value;
            } else {
                freya_vm_push(vm, value);
            }
            break;
        }
        case FREYA_OPCODE_BUILD_ARRAY:
            exec_build_array(vm, frame, chunk);
            break;
        case FREYA_OPCODE_BUILD_STRUCT:
            exec_build_struct(vm, frame, chunk);
            break;
        case FREYA_OPCODE_BUILD_TUPLE:
            exec_build_tuple(vm, frame, chunk);
            break;
        case FREYA_OPCODE_INDEX_LOAD:
            exec_index_load(vm, span);
            break;
        case FREYA_OPCODE_FIELD_LOAD:
            exec_field_load(vm, frame, chunk);
            break;
        case FREYA_OPCODE_STORE_PATH:
            store_path(vm, frame, chunk, &frame->ip, span);
            break;
        case FREYA_OPCODE_YIELD:
            if (vm->frame_count != 1 ||
                !frame->function->is_generator) {
                /* The checker only emits YIELD in a generator body,
                   where the generator frame is the sole frame at a
                   statement boundary. Anything else is corrupt
                   bytecode, never a user program. */
                freya_value_release(freya_vm_pop(vm));
                freya_vm_runtime_error(vm, span,
                                       "yield outside a generator");
            } else {
                vm->yield_value = freya_vm_pop(vm);
                vm->suspended = 1;
            }
            break;
        case FREYA_OPCODE_COUNT:
        default:
            freya_vm_runtime_error(vm, span, "invalid bytecode instruction");
            break;
        }
    }
}

int freya_vm_run_with_options(FreyaArena *arena,
                              const FreyaCompiledProgram *program,
                              FreyaDiagList *diags, FILE *out,
                              FreyaVmOptions options,
                              FreyaVmStats *stats) {
    Vm vm;
    const FreyaCompiledFunction *main_function;
    int status;
    size_t i;
    memset(&vm, 0, sizeof vm);
    vm.arena = arena;
    vm.program = program;
    vm.diags = diags;
    vm.out = out;
    vm.options = options;
    vm.stats = stats;
    vm.result = freya_value_void();
    vm.yield_value = freya_value_void();
    vm.rng_state = UINT64_C(0x9E3779B97F4A7C15);
    vm.jit_ctx.vm = &vm;
    if (stats != NULL) {
        memset(stats, 0, sizeof *stats);
    }
    if (program->main_index < 0) {
        freya_diag_add(arena, diags, freya_span_make(0, 0, 1, 1),
                       "program has no main function");
        freya_gc_collect();
        return 1;
    }
    vm.call_counts = (size_t *)freya_vm_xrealloc(
        NULL, program->function_count * sizeof *vm.call_counts);
    vm.jit_codes = (FreyaJitCode **)freya_vm_xrealloc(
        NULL, program->function_count * sizeof *vm.jit_codes);
    vm.jit_state = (uint8_t *)freya_vm_xrealloc(
        NULL, program->function_count * sizeof *vm.jit_state);
    memset(vm.call_counts, 0,
           program->function_count * sizeof *vm.call_counts);
    memset(vm.jit_codes, 0,
           program->function_count * sizeof *vm.jit_codes);
    memset(vm.jit_state, 0,
           program->function_count * sizeof *vm.jit_state);
    main_function = &program->functions[program->main_index];
    vm.call_counts[program->main_index] = 1;
    freya_vm_maybe_compile(&vm, (size_t)program->main_index);
    if (vm.jit_codes[program->main_index] != NULL) {
        int64_t bits = freya_vm_invoke_native(&vm, (size_t)program->main_index,
                                     NULL);
        if (!vm.failed) {
            vm.result =
                freya_jit_bits_value(main_function->return_kind, bits);
        }
    } else {
        freya_vm_ensure_stack(&vm, main_function->max_locals + 64);
        for (i = 0; i < main_function->max_locals; i++) {
            freya_vm_push(&vm, freya_value_void());
        }
        vm.frames[0].function = main_function;
        vm.frames[0].ip = 0;
        vm.frames[0].base = 0;
        vm.frames[0].writeback_slot = (size_t)-1;
        vm.frames[0].writeback_value = NULL;
        vm.frame_count = 1;
        vm.call_depth = 1;
        freya_vm_execute(&vm, 0);
    }
    if (vm.failed) {
        unwind(&vm);
        freya_value_release(vm.result);
        status = vm.exited ? vm.exit_code : 1;
    } else {
        status =
            vm.result.kind == FREYA_TYPE_INT ? (int)vm.result.int_value : 0;
        freya_value_release(vm.result);
    }
    for (i = 0; i < program->function_count; i++) {
        freya_jit_code_free(vm.jit_codes[i]);
    }
    free(vm.jit_codes);
    free(vm.jit_state);
    free(vm.call_counts);
    free(vm.stack);
    /* Final collection: unreachable cycles dropped by the program are
       reclaimed before exit, on success and error paths alike. */
    freya_gc_collect();
    return status;
}

int freya_vm_run(FreyaArena *arena, const FreyaCompiledProgram *program,
                 FreyaDiagList *diags, FILE *out) {
    FreyaVmOptions options;
    options.jit_enabled = 1;
    options.jit_threshold = FREYA_JIT_DEFAULT_THRESHOLD;
    options.program_args = NULL;
    options.program_arg_count = 0;
    return freya_vm_run_with_options(arena, program, diags, out, options,
                                     NULL);
}
