#include "vm/vm.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "runtime/gc.h"
#include "runtime/value.h"

#define FREYA_MAX_CALL_DEPTH 256

/* Stack VM. Operand-stack values and frame locals are owned
   references: loading a local retains, storing transfers, and every
   instruction consumes its operands exactly once. Because owned
   references contribute to reference counts, the cycle collector
   sees VM stack and frame values as external references and never
   collects reachable cycles or mid-expression temporaries.
   Call frames live in a fixed array and locals live on the value
   stack, so recursion is bounded by the frame limit, never by the
   C call stack. */

typedef struct {
    const FreyaCompiledFunction *function;
    size_t ip;
    size_t base; /* stack index of local slot 0 */
} Frame;

typedef struct {
    FreyaArena *arena;
    const FreyaCompiledProgram *program;
    FreyaDiagList *diags;
    FILE *out;
    FreyaValue *stack;
    size_t stack_count;
    size_t stack_capacity;
    Frame frames[FREYA_MAX_CALL_DEPTH];
    size_t frame_count;
    int failed;
} Vm;

static void *xrealloc(void *ptr, size_t size) {
    void *grown = realloc(ptr, size == 0 ? 1 : size);
    if (grown == NULL) {
        fputs("freya: out of memory\n", stderr);
        exit(2);
    }
    return grown;
}

static void ensure_stack(Vm *vm, size_t extra) {
    if (vm->stack_count + extra > vm->stack_capacity) {
        size_t capacity = vm->stack_capacity == 0 ? 256 : vm->stack_capacity;
        while (capacity < vm->stack_count + extra) {
            capacity *= 2;
        }
        vm->stack = (FreyaValue *)xrealloc(vm->stack,
                                           capacity * sizeof *vm->stack);
        vm->stack_capacity = capacity;
    }
}

static void push(Vm *vm, FreyaValue value) {
    ensure_stack(vm, 1);
    vm->stack[vm->stack_count++] = value;
}

static FreyaValue pop(Vm *vm) {
    return vm->stack[--vm->stack_count];
}

static void runtime_error(Vm *vm, FreyaSpan span, const char *message) {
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

static uint16_t read_u16(const FreyaChunk *chunk, size_t *ip) {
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

static int string_compare(const FreyaValue *left, const FreyaValue *right) {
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

static void call_builtin(Vm *vm, FreyaBuiltin builtin, FreyaSpan span) {
    FreyaValue value = pop(vm);
    switch (builtin) {
    case FREYA_BUILTIN_PRINT:
        switch (value.kind) {
        case FREYA_TYPE_INT:
            fprintf(vm->out, "%lld\n", (long long)value.int_value);
            break;
        case FREYA_TYPE_FLOAT:
            fprintf(vm->out, "%.15g\n", value.float_value);
            break;
        case FREYA_TYPE_BOOL:
            fprintf(vm->out, "%s\n", value.bool_value ? "true" : "false");
            break;
        case FREYA_TYPE_STRING:
            fwrite(value.string->data, 1, value.string->length, vm->out);
            fputc('\n', vm->out);
            break;
        default:
            break;
        }
        freya_value_release(value);
        push(vm, freya_value_void());
        break;
    case FREYA_BUILTIN_LEN: {
        int64_t length = value.kind == FREYA_TYPE_STRING
                             ? (int64_t)value.string->length
                             : (int64_t)value.array->length;
        freya_value_release(value);
        push(vm, freya_value_int(length));
        break;
    }
    case FREYA_BUILTIN_INT:
        if (value.kind == FREYA_TYPE_INT) {
            push(vm, value);
        } else if (isnan(value.float_value) || isinf(value.float_value) ||
                   value.float_value >= 9223372036854775808.0 ||
                   value.float_value < -9223372036854775808.0) {
            runtime_error(vm, span, "float value is out of int range");
            freya_value_release(value);
            push(vm, freya_value_void());
        } else {
            int64_t converted = (int64_t)value.float_value;
            freya_value_release(value);
            push(vm, freya_value_int(converted));
        }
        break;
    case FREYA_BUILTIN_FLOAT: {
        double converted = value.kind == FREYA_TYPE_FLOAT
                               ? value.float_value
                               : (double)value.int_value;
        freya_value_release(value);
        push(vm, freya_value_float(converted));
        break;
    }
    }
}

/* STORE_PATH: stack holds [value, index0, index1, ...] for the index
   steps in path order. Traverses from the root local through field
   and index steps to the destination slot, then stores value,
   releasing the old contents. The root local keeps the container
   alive throughout, and value is an owned reference distinct from
   the slot, so self-assignment and aliasing overwrites are safe. */
static void store_path(Vm *vm, Frame *frame, const FreyaChunk *chunk,
                       size_t *ip, FreyaSpan span) {
    uint16_t root_slot = read_u16(chunk, ip);
    uint16_t step_count = read_u16(chunk, ip);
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
                    runtime_error(vm, span, message);
                    ok = 0;
                } else {
                    slot = &slot->array->items[index.int_value];
                }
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
        freya_value_release(pop(vm));
    }
}

static void unwind(Vm *vm) {
    while (vm->stack_count > 0) {
        freya_value_release(pop(vm));
    }
    vm->frame_count = 0;
}

int freya_vm_run(FreyaArena *arena, const FreyaCompiledProgram *program,
                 FreyaDiagList *diags, FILE *out) {
    Vm vm;
    const FreyaCompiledFunction *main_function;
    FreyaValue result;
    int status;
    memset(&vm, 0, sizeof vm);
    vm.arena = arena;
    vm.program = program;
    vm.diags = diags;
    vm.out = out;
    if (program->main_index < 0) {
        freya_diag_add(arena, diags, freya_span_make(0, 0, 1, 1),
                       "program has no main function");
        freya_gc_collect();
        return 1;
    }
    main_function = &program->functions[program->main_index];
    ensure_stack(&vm, main_function->max_locals + 64);
    {
        size_t i;
        for (i = 0; i < main_function->max_locals; i++) {
            push(&vm, freya_value_void());
        }
    }
    vm.frames[0].function = main_function;
    vm.frames[0].ip = 0;
    vm.frames[0].base = 0;
    vm.frame_count = 1;
    result = freya_value_void();

    while (vm.frame_count > 0 && !vm.failed) {
        Frame *frame = &vm.frames[vm.frame_count - 1];
        const FreyaChunk *chunk = &frame->function->chunk;
        size_t offset = frame->ip;
        FreyaSpan span = chunk->spans[offset];
        FreyaOpcode opcode = (FreyaOpcode)chunk->code[frame->ip++];
        switch (opcode) {
        case FREYA_OPCODE_CONST: {
            uint16_t index = read_u16(chunk, &frame->ip);
            push(&vm, freya_value_retain(chunk->constants[index]));
            break;
        }
        case FREYA_OPCODE_VOID:
            push(&vm, freya_value_void());
            break;
        case FREYA_OPCODE_TRUE:
            push(&vm, freya_value_bool(1));
            break;
        case FREYA_OPCODE_FALSE:
            push(&vm, freya_value_bool(0));
            break;
        case FREYA_OPCODE_LOAD_LOCAL: {
            uint16_t slot = read_u16(chunk, &frame->ip);
            push(&vm, freya_value_retain(vm.stack[frame->base + slot]));
            break;
        }
        case FREYA_OPCODE_STORE_LOCAL: {
            uint16_t slot = read_u16(chunk, &frame->ip);
            FreyaValue value = pop(&vm);
            freya_value_release(vm.stack[frame->base + slot]);
            vm.stack[frame->base + slot] = value;
            break;
        }
        case FREYA_OPCODE_RELEASE_LOCAL: {
            uint16_t slot = read_u16(chunk, &frame->ip);
            freya_value_release(vm.stack[frame->base + slot]);
            vm.stack[frame->base + slot] = freya_value_void();
            break;
        }
        case FREYA_OPCODE_INC_LOCAL: {
            uint16_t slot = read_u16(chunk, &frame->ip);
            vm.stack[frame->base + slot].int_value++;
            break;
        }
        case FREYA_OPCODE_POP:
            freya_value_release(pop(&vm));
            break;
        case FREYA_OPCODE_DUP:
            push(&vm, freya_value_retain(vm.stack[vm.stack_count - 1]));
            break;
        case FREYA_OPCODE_ADD_INT:
        case FREYA_OPCODE_SUB_INT:
        case FREYA_OPCODE_MUL_INT: {
            FreyaValue right = pop(&vm);
            FreyaValue left = pop(&vm);
            int64_t computed = 0;
            int overflow;
            if (opcode == FREYA_OPCODE_ADD_INT) {
                overflow = add_overflows(left.int_value, right.int_value,
                                         &computed);
            } else if (opcode == FREYA_OPCODE_SUB_INT) {
                overflow = sub_overflows(left.int_value, right.int_value,
                                         &computed);
            } else {
                overflow = mul_overflows(left.int_value, right.int_value,
                                         &computed);
            }
            if (overflow) {
                runtime_error(&vm, span, "integer overflow");
                push(&vm, freya_value_void());
            } else {
                push(&vm, freya_value_int(computed));
            }
            break;
        }
        case FREYA_OPCODE_ADD_FLOAT:
        case FREYA_OPCODE_SUB_FLOAT:
        case FREYA_OPCODE_MUL_FLOAT:
        case FREYA_OPCODE_DIV_FLOAT: {
            FreyaValue right = pop(&vm);
            FreyaValue left = pop(&vm);
            double computed = 0.0;
            if (opcode == FREYA_OPCODE_DIV_FLOAT && right.float_value == 0.0) {
                runtime_error(&vm, span, "division by zero");
                push(&vm, freya_value_void());
                break;
            }
            if (opcode == FREYA_OPCODE_ADD_FLOAT) {
                computed = left.float_value + right.float_value;
            } else if (opcode == FREYA_OPCODE_SUB_FLOAT) {
                computed = left.float_value - right.float_value;
            } else if (opcode == FREYA_OPCODE_MUL_FLOAT) {
                computed = left.float_value * right.float_value;
            } else {
                computed = left.float_value / right.float_value;
            }
            push(&vm, freya_value_float(computed));
            break;
        }
        case FREYA_OPCODE_CONCAT: {
            FreyaValue right = pop(&vm);
            FreyaValue left = pop(&vm);
            FreyaValue joined = freya_value_string_concat(&left, &right);
            freya_value_release(left);
            freya_value_release(right);
            push(&vm, joined);
            break;
        }
        case FREYA_OPCODE_DIV_INT:
        case FREYA_OPCODE_MOD_INT: {
            FreyaValue right = pop(&vm);
            FreyaValue left = pop(&vm);
            if (right.int_value == 0) {
                runtime_error(&vm, span,
                              opcode == FREYA_OPCODE_DIV_INT
                                  ? "division by zero"
                                  : "modulo by zero");
                push(&vm, freya_value_void());
            } else if (left.int_value == INT64_MIN &&
                       right.int_value == -1) {
                if (opcode == FREYA_OPCODE_DIV_INT) {
                    runtime_error(&vm, span, "integer overflow");
                    push(&vm, freya_value_void());
                } else {
                    push(&vm, freya_value_int(0));
                }
            } else if (opcode == FREYA_OPCODE_DIV_INT) {
                push(&vm,
                     freya_value_int(left.int_value / right.int_value));
            } else {
                push(&vm,
                     freya_value_int(left.int_value % right.int_value));
            }
            break;
        }
        case FREYA_OPCODE_NEG_INT: {
            FreyaValue operand = pop(&vm);
            if (operand.int_value == INT64_MIN) {
                runtime_error(&vm, span, "integer overflow");
                push(&vm, freya_value_void());
            } else {
                push(&vm, freya_value_int(-operand.int_value));
            }
            break;
        }
        case FREYA_OPCODE_NEG_FLOAT: {
            FreyaValue operand = pop(&vm);
            push(&vm, freya_value_float(-operand.float_value));
            break;
        }
        case FREYA_OPCODE_NOT: {
            FreyaValue operand = pop(&vm);
            push(&vm, freya_value_bool(!operand.bool_value));
            break;
        }
        case FREYA_OPCODE_EQ_INT:
        case FREYA_OPCODE_NE_INT:
        case FREYA_OPCODE_LT_INT:
        case FREYA_OPCODE_LE_INT:
        case FREYA_OPCODE_GT_INT:
        case FREYA_OPCODE_GE_INT: {
            FreyaValue right = pop(&vm);
            FreyaValue left = pop(&vm);
            int comparison = left.int_value < right.int_value   ? -1
                             : left.int_value > right.int_value ? 1
                                                                : 0;
            int outcome;
            switch (opcode) {
            case FREYA_OPCODE_EQ_INT: outcome = comparison == 0; break;
            case FREYA_OPCODE_NE_INT: outcome = comparison != 0; break;
            case FREYA_OPCODE_LT_INT: outcome = comparison < 0; break;
            case FREYA_OPCODE_LE_INT: outcome = comparison <= 0; break;
            case FREYA_OPCODE_GT_INT: outcome = comparison > 0; break;
            default: outcome = comparison >= 0; break;
            }
            push(&vm, freya_value_bool(outcome));
            break;
        }
        case FREYA_OPCODE_EQ_FLOAT:
        case FREYA_OPCODE_NE_FLOAT:
        case FREYA_OPCODE_LT_FLOAT:
        case FREYA_OPCODE_LE_FLOAT:
        case FREYA_OPCODE_GT_FLOAT:
        case FREYA_OPCODE_GE_FLOAT: {
            FreyaValue right = pop(&vm);
            FreyaValue left = pop(&vm);
            int outcome;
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
            push(&vm, freya_value_bool(outcome));
            break;
        }
        case FREYA_OPCODE_EQ_BOOL:
        case FREYA_OPCODE_NE_BOOL: {
            FreyaValue right = pop(&vm);
            FreyaValue left = pop(&vm);
            int equal = left.bool_value == right.bool_value;
            push(&vm, freya_value_bool(opcode == FREYA_OPCODE_EQ_BOOL ? equal
                                                                   : !equal));
            break;
        }
        case FREYA_OPCODE_EQ_STRING:
        case FREYA_OPCODE_NE_STRING:
        case FREYA_OPCODE_LT_STRING:
        case FREYA_OPCODE_LE_STRING:
        case FREYA_OPCODE_GT_STRING:
        case FREYA_OPCODE_GE_STRING: {
            FreyaValue right = pop(&vm);
            FreyaValue left = pop(&vm);
            int comparison = string_compare(&left, &right);
            int outcome;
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
            push(&vm, freya_value_bool(outcome));
            break;
        }
        case FREYA_OPCODE_JUMP: {
            int32_t jump = read_i32(chunk, &frame->ip);
            frame->ip = (size_t)((int64_t)frame->ip + jump);
            break;
        }
        case FREYA_OPCODE_JUMP_IF_FALSE: {
            int32_t jump = read_i32(chunk, &frame->ip);
            FreyaValue condition = pop(&vm);
            if (!condition.bool_value) {
                frame->ip = (size_t)((int64_t)frame->ip + jump);
            }
            break;
        }
        case FREYA_OPCODE_JUMP_IF_FALSE_KEEP: {
            int32_t jump = read_i32(chunk, &frame->ip);
            if (!vm.stack[vm.stack_count - 1].bool_value) {
                frame->ip = (size_t)((int64_t)frame->ip + jump);
            }
            break;
        }
        case FREYA_OPCODE_JUMP_IF_TRUE_KEEP: {
            int32_t jump = read_i32(chunk, &frame->ip);
            if (vm.stack[vm.stack_count - 1].bool_value) {
                frame->ip = (size_t)((int64_t)frame->ip + jump);
            }
            break;
        }
        case FREYA_OPCODE_CALL: {
            uint16_t index = read_u16(chunk, &frame->ip);
            uint16_t argc = read_u16(chunk, &frame->ip);
            const FreyaCompiledFunction *callee =
                &program->functions[index];
            Frame *next;
            size_t i;
            if (vm.frame_count >= FREYA_MAX_CALL_DEPTH) {
                runtime_error(&vm, span,
                              "recursion limit exceeded "
                              "(256 nested calls)");
                break;
            }
            ensure_stack(&vm, callee->max_locals - argc + 64);
            next = &vm.frames[vm.frame_count++];
            next->function = callee;
            next->ip = 0;
            next->base = vm.stack_count - argc;
            for (i = argc; i < callee->max_locals; i++) {
                push(&vm, freya_value_void());
            }
            break;
        }
        case FREYA_OPCODE_CALL_BUILTIN: {
            FreyaBuiltin builtin = (FreyaBuiltin)chunk->code[frame->ip++];
            call_builtin(&vm, builtin, span);
            break;
        }
        case FREYA_OPCODE_RETURN: {
            FreyaValue value = pop(&vm);
            size_t i;
            for (i = 0; i < frame->function->max_locals; i++) {
                freya_value_release(vm.stack[frame->base + i]);
                vm.stack[frame->base + i] = freya_value_void();
            }
            vm.stack_count = frame->base;
            vm.frame_count--;
            if (vm.frame_count == 0) {
                result = value;
            } else {
                push(&vm, value);
            }
            break;
        }
        case FREYA_OPCODE_BUILD_ARRAY: {
            uint16_t count = read_u16(chunk, &frame->ip);
            FreyaValue array = freya_value_array(count);
            size_t i;
            for (i = 0; i < count; i++) {
                array.array->items[i] =
                    vm.stack[vm.stack_count - count + i];
            }
            vm.stack_count -= count;
            push(&vm, array);
            break;
        }
        case FREYA_OPCODE_BUILD_STRUCT: {
            uint16_t index = read_u16(chunk, &frame->ip);
            uint16_t count = read_u16(chunk, &frame->ip);
            FreyaValue value =
                freya_value_struct(program->structs[index]);
            size_t i;
            for (i = 0; i < count; i++) {
                uint16_t field = read_u16(chunk, &frame->ip);
                value.struct_fields[field] =
                    vm.stack[vm.stack_count - count + i];
            }
            vm.stack_count -= count;
            push(&vm, value);
            break;
        }
        case FREYA_OPCODE_INDEX_LOAD: {
            FreyaValue index = pop(&vm);
            FreyaValue base = pop(&vm);
            if (index.int_value < 0 ||
                (uint64_t)index.int_value >= base.array->length) {
                char message[128];
                snprintf(message, sizeof message,
                         "array index %lld is out of bounds for length %zu",
                         (long long)index.int_value, base.array->length);
                runtime_error(&vm, span, message);
                freya_value_release(base);
                push(&vm, freya_value_void());
            } else {
                FreyaValue element = freya_value_retain(
                    base.array->items[index.int_value]);
                freya_value_release(base);
                push(&vm, element);
            }
            break;
        }
        case FREYA_OPCODE_FIELD_LOAD: {
            uint16_t field = read_u16(chunk, &frame->ip);
            FreyaValue base = pop(&vm);
            FreyaValue value =
                freya_value_retain(base.struct_fields[field]);
            freya_value_release(base);
            push(&vm, value);
            break;
        }
        case FREYA_OPCODE_STORE_PATH:
            store_path(&vm, frame, chunk, &frame->ip, span);
            break;
        case FREYA_OPCODE_COUNT:
        default:
            runtime_error(&vm, span, "invalid bytecode instruction");
            break;
        }
    }
    if (vm.failed) {
        unwind(&vm);
        freya_value_release(result);
        free(vm.stack);
        freya_gc_collect();
        return 1;
    }
    status = result.kind == FREYA_TYPE_INT ? (int)result.int_value : 0;
    freya_value_release(result);
    free(vm.stack);
    /* Final collection: unreachable cycles dropped by the program are
       reclaimed before exit, on success and error paths alike. */
    freya_gc_collect();
    return status;
}
