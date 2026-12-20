#include "vm/internal.h"

#include "core/utf8.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Builtins, closures, lazy iterator adapters, and core methods.
   Iterator state is a heap array whose first item is the adapter
   kind; see docs/advanced/bytecode.md for the layout contract. Because state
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
    case FREYA_TYPE_I32:
    case FREYA_TYPE_U32:
        snprintf(buffer, size, "%lld", (long long)value->int_value);
        break;
    case FREYA_TYPE_U64:
        snprintf(buffer, size, "%llu",
                 (unsigned long long)value->uint_value);
        break;
    case FREYA_TYPE_FLOAT:
        snprintf(buffer, size, "%.15g", value->float_value);
        break;
    case FREYA_TYPE_F32:
        snprintf(buffer, size, "%.9g", value->float_value);
        break;
    case FREYA_TYPE_BOOL:
        snprintf(buffer, size, "%s", value->bool_value ? "true" : "false");
        break;
    case FREYA_TYPE_CHAR: {
        size_t length = freya_utf8_encode((uint32_t)value->int_value,
                                          buffer);
        if (length < size) buffer[length] = '\0';
        break;
    }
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

/* Interpolation format spec {expr:width.precision}: width pads
   with spaces on the left to that many codepoints; precision is
   decimal places for float and f32, and a maximum codepoint count
   for string and char. The checker rejects other combinations. */
void freya_vm_format_value(FreyaVm *vm, unsigned width,
                           unsigned precision_plus_one) {
    FreyaValue value = freya_vm_pop(vm);
    int precision = precision_plus_one == 0
                        ? -1
                        : (int)precision_plus_one - 1;
    char *buffer;
    size_t length;
    size_t codepoints;
    if (freya_kind_is_float(value.kind) && precision >= 0) {
        buffer = (char *)freya_vm_xrealloc(NULL, (size_t)precision + 64);
        snprintf(buffer, (size_t)precision + 64, "%.*f", precision,
                 value.float_value);
        length = strlen(buffer);
    } else if (value.kind == FREYA_TYPE_STRING) {
        length = value.string->length;
        if (precision >= 0) {
            size_t keep = freya_utf8_offset(value.string->data, length,
                                            (size_t)precision);
            if (keep != (size_t)-1) length = keep;
        }
        buffer = (char *)freya_vm_xrealloc(NULL, length + 1);
        memcpy(buffer, value.string->data, length);
        buffer[length] = '\0';
    } else {
        buffer = (char *)freya_vm_xrealloc(NULL, 64);
        format_scalar(&value, buffer, 64);
        length = strlen(buffer);
        if (precision >= 0 && value.kind == FREYA_TYPE_CHAR &&
            precision == 0) {
            length = 0;
            buffer[0] = '\0';
        }
    }
    codepoints = freya_utf8_count(buffer, length);
    if (width > codepoints) {
        size_t pad = width - codepoints;
        char *padded = (char *)freya_vm_xrealloc(NULL, pad + length + 1);
        memset(padded, ' ', pad);
        memcpy(padded + pad, buffer, length + 1);
        free(buffer);
        buffer = padded;
        length += pad;
    }
    freya_value_release(value);
    freya_vm_push(vm, freya_value_string(buffer, length));
    free(buffer);
}

/* Structural equality and display for assert_eq/assert_ne. The
   checker restricts operands to comparable data types; depth is
   capped so cyclic values (an array reaching itself through a
   struct field) terminate instead of recursing forever. Values
   deeper than the cap compare unequal and display as "...". */
#define FREYA_ASSERT_MAX_DEPTH 64

static int assert_values_equal(const FreyaValue *left,
                               const FreyaValue *right, size_t depth) {
    size_t i;
    if (depth > FREYA_ASSERT_MAX_DEPTH || left->kind != right->kind) {
        return 0;
    }
    switch (left->kind) {
    case FREYA_TYPE_ARRAY:
        if (left->array->length != right->array->length) return 0;
        for (i = 0; i < left->array->length; i++) {
            if (!assert_values_equal(&left->array->items[i],
                                     &right->array->items[i],
                                     depth + 1)) {
                return 0;
            }
        }
        return 1;
    case FREYA_TYPE_STRUCT: {
        size_t fields = left->struct_decl->fields.count;
        if (left->struct_decl != right->struct_decl) return 0;
        for (i = 0; i < fields; i++) {
            if (!assert_values_equal(&left->struct_fields[i],
                                     &right->struct_fields[i],
                                     depth + 1)) {
                return 0;
            }
        }
        return 1;
    }
    case FREYA_TYPE_ENUM:
        return left->enum_decl == right->enum_decl &&
               left->enum_variant == right->enum_variant &&
               assert_values_equal(left->enum_payload,
                                   right->enum_payload, depth + 1);
    case FREYA_TYPE_TUPLE:
        if (left->tuple_length != right->tuple_length) return 0;
        for (i = 0; i < left->tuple_length; i++) {
            if (!assert_values_equal(&left->tuple_fields[i],
                                     &right->tuple_fields[i],
                                     depth + 1)) {
                return 0;
            }
        }
        return 1;
    case FREYA_TYPE_MAP:
    case FREYA_TYPE_SET: {
        /* Order-insensitive, like collection ==. Layout is the
           collection contract in vm_collection.c: entries array,
           buckets, live count. */
        size_t stride = left->kind == FREYA_TYPE_MAP ? 2 : 1;
        size_t count =
            (size_t)left->array->items[2].int_value;
        const FreyaValue *left_entries =
            left->array->items[0].array->items;
        const FreyaValue *right_entries =
            right->array->items[0].array->items;
        if (count != (size_t)right->array->items[2].int_value) {
            return 0;
        }
        for (i = 0; i < count; i++) {
            size_t j;
            int found = 0;
            for (j = 0; j < count; j++) {
                if (assert_values_equal(
                        &left_entries[i * stride],
                        &right_entries[j * stride], depth + 1) &&
                    (stride == 1 ||
                     assert_values_equal(
                         &left_entries[i * stride + 1],
                         &right_entries[j * stride + 1],
                         depth + 1))) {
                    found = 1;
                    break;
                }
            }
            if (!found) return 0;
        }
        return 1;
    }
    default:
        return freya_vm_scalar_equal(left, right);
    }
}

typedef struct {
    char buffer[192];
    size_t length;
    int truncated;
} AssertDisplay;

static void display_append(AssertDisplay *display, const char *text,
                           size_t length) {
    /* Reserve the last three bytes for the ellipsis marker, so a
       truncated display always ends in "..." inside the buffer. */
    size_t limit = sizeof display->buffer - 4;
    if (display->truncated) return;
    if (display->length + length > limit) {
        size_t keep = limit - display->length;
        memcpy(display->buffer + display->length, text, keep);
        display->length += keep;
        memcpy(display->buffer + display->length, "...", 3);
        display->length += 3;
        display->buffer[display->length] = '\0';
        display->truncated = 1;
        return;
    }
    memcpy(display->buffer + display->length, text, length);
    display->length += length;
    display->buffer[display->length] = '\0';
}

static void display_text(AssertDisplay *display, const char *text) {
    display_append(display, text, strlen(text));
}

static void display_value(AssertDisplay *display,
                          const FreyaValue *value, size_t depth) {
    size_t i;
    char scalar[64];
    if (display->truncated) return;
    if (depth > 16) {
        display_text(display, "...");
        return;
    }
    switch (value->kind) {
    case FREYA_TYPE_STRING: {
        display_text(display, "\"");
        for (i = 0; i < value->string->length; i++) {
            unsigned char c =
                (unsigned char)value->string->data[i];
            if (c == '"' || c == '\\') {
                char escaped[2] = {'\\', (char)c};
                display_append(display, escaped, 2);
            } else if (c == '\n') {
                display_text(display, "\\n");
            } else if (c == '\t') {
                display_text(display, "\\t");
            } else if (c == '\r') {
                display_text(display, "\\r");
            } else if (c < 0x20 || c == 0x7F) {
                snprintf(scalar, sizeof scalar, "\\x%02x", c);
                display_text(display, scalar);
            } else {
                display_append(display, value->string->data + i, 1);
            }
            if (display->truncated) return;
        }
        display_text(display, "\"");
        return;
    }
    case FREYA_TYPE_CHAR:
        display_text(display, "'");
        format_scalar(value, scalar, sizeof scalar);
        display_text(display, scalar);
        display_text(display, "'");
        return;
    case FREYA_TYPE_RANGE:
        snprintf(scalar, sizeof scalar, "%lld..%s%lld",
                 (long long)value->range_start,
                 value->range_inclusive ? "=" : "",
                 (long long)value->range_end);
        display_text(display, scalar);
        return;
    case FREYA_TYPE_ARRAY:
        display_text(display, "[");
        for (i = 0; i < value->array->length; i++) {
            if (i > 0) display_text(display, ", ");
            display_value(display, &value->array->items[i],
                          depth + 1);
            if (display->truncated) return;
        }
        display_text(display, "]");
        return;
    case FREYA_TYPE_TUPLE:
        display_text(display, "(");
        for (i = 0; i < value->tuple_length; i++) {
            if (i > 0) display_text(display, ", ");
            display_value(display, &value->tuple_fields[i],
                          depth + 1);
            if (display->truncated) return;
        }
        if (value->tuple_length == 1) display_text(display, ",");
        display_text(display, ")");
        return;
    case FREYA_TYPE_STRUCT: {
        const char *name = value->struct_decl->name;
        const char *dot = strrchr(name, '.');
        display_text(display, dot != NULL ? dot + 1 : name);
        display_text(display, " { ");
        for (i = 0; i < value->struct_decl->fields.count; i++) {
            const FreyaStructField *field =
                (const FreyaStructField *)freya_vec_get(
                    &value->struct_decl->fields, i);
            if (i > 0) display_text(display, ", ");
            display_text(display, field->name);
            display_text(display, ": ");
            display_value(display, &value->struct_fields[i],
                          depth + 1);
            if (display->truncated) return;
        }
        display_text(display, " }");
        return;
    }
    case FREYA_TYPE_ENUM: {
        const FreyaEnumVariant *variant =
            (const FreyaEnumVariant *)freya_vec_get(
                &value->enum_decl->variants, value->enum_variant);
        display_text(display, variant->name);
        if (variant->payload != NULL) {
            display_text(display, "(");
            display_value(display, value->enum_payload, depth + 1);
            display_text(display, ")");
        }
        return;
    }
    case FREYA_TYPE_MAP:
    case FREYA_TYPE_SET: {
        size_t stride = value->kind == FREYA_TYPE_MAP ? 2 : 1;
        size_t count = (size_t)value->array->items[2].int_value;
        const FreyaValue *entries =
            value->array->items[0].array->items;
        display_text(display, "{");
        for (i = 0; i < count; i++) {
            if (i > 0) display_text(display, ", ");
            display_value(display, &entries[i * stride], depth + 1);
            if (stride == 2) {
                display_text(display, ": ");
                display_value(display, &entries[i * stride + 1],
                              depth + 1);
            }
            if (display->truncated) return;
        }
        display_text(display, "}");
        return;
    }
    default:
        format_scalar(value, scalar, sizeof scalar);
        display_text(display, scalar);
        return;
    }
}

static void assert_failure(FreyaVm *vm, FreyaSpan span,
                           const char *headline,
                           const FreyaValue *message) {
    char buffer[512];
    if (message != NULL) {
        char text[96];
        size_t length = message->string->length;
        size_t i;
        if (length >= sizeof text) length = sizeof text - 1;
        memcpy(text, message->string->data, length);
        text[length] = '\0';
        for (i = 0; i < length; i++) {
            if (text[i] == '\n' || text[i] == '\r' ||
                text[i] == '\0') {
                text[i] = ' ';
            }
        }
        snprintf(buffer, sizeof buffer, "%s: %s", headline, text);
    } else {
        snprintf(buffer, sizeof buffer, "%s", headline);
    }
    freya_vm_runtime_error(vm, span, buffer);
}

void freya_vm_call_builtin(FreyaVm *vm, FreyaBuiltin builtin, size_t argc,
                           FreyaSpan span) {
    FreyaValue args[3];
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
                         ? (int64_t)freya_utf8_count(value.string->data,
                                                     value.string->length)
                         : value.kind == FREYA_TYPE_MAP ||
                                   value.kind == FREYA_TYPE_SET
                               ? value.array->items[2].int_value
                               : (int64_t)value.array->length;
        }
        freya_value_release(value);
        freya_vm_push(vm, freya_value_int(length));
        break;
    }
    case FREYA_BUILTIN_CHAR: {
        int64_t codepoint = args[0].int_value;
        if (codepoint < 0 ||
            !freya_utf8_is_scalar((uint32_t)codepoint) ||
            codepoint > 0x10FFFF) {
            freya_vm_runtime_error(
                vm, span,
                "char codepoint must be a Unicode scalar value");
            freya_vm_push(vm, freya_value_void());
        } else {
            freya_vm_push(vm, freya_value_char((uint32_t)codepoint));
        }
        break;
    }
    case FREYA_BUILTIN_INT:
    case FREYA_BUILTIN_I32:
    case FREYA_BUILTIN_U32:
    case FREYA_BUILTIN_U64:
    case FREYA_BUILTIN_F32:
    case FREYA_BUILTIN_FLOAT: {
        /* Explicit numeric conversion, checked: a value outside
           the target range is a runtime error, never a wrap or a
           saturation. Float to integer truncates toward zero;
           NaN and infinities are out of range for integer targets.
           f32 conversion rounds to nearest float. */
        FreyaValue value = args[0];
        FreyaTypeKind target =
            builtin == FREYA_BUILTIN_INT     ? FREYA_TYPE_INT
            : builtin == FREYA_BUILTIN_I32   ? FREYA_TYPE_I32
            : builtin == FREYA_BUILTIN_U32   ? FREYA_TYPE_U32
            : builtin == FREYA_BUILTIN_U64   ? FREYA_TYPE_U64
            : builtin == FREYA_BUILTIN_F32   ? FREYA_TYPE_F32
                                            : FREYA_TYPE_FLOAT;
        int ok = 1;
        FreyaValue result = freya_value_void();
        if (target == FREYA_TYPE_FLOAT || target == FREYA_TYPE_F32) {
            double number = freya_kind_is_float(value.kind)
                                ? value.float_value
                                : value.kind == FREYA_TYPE_U64
                                      ? (double)value.uint_value
                                      : (double)value.int_value;
            result = target == FREYA_TYPE_F32
                         ? freya_value_f32((float)number)
                         : freya_value_float(number);
        } else if (freya_kind_is_float(value.kind)) {
            double number = value.float_value;
            double lo = target == FREYA_TYPE_I32
                            ? -2147483648.0
                            : target == FREYA_TYPE_U32 ||
                                      target == FREYA_TYPE_U64
                                  ? 0.0
                                  : -9223372036854775808.0;
            double hi_exclusive =
                target == FREYA_TYPE_I32   ? 2147483648.0
                : target == FREYA_TYPE_U32 ? 4294967296.0
                : target == FREYA_TYPE_U64
                    ? 18446744073709551616.0
                    : 9223372036854775808.0;
            if (isnan(number) || isinf(number) || number < lo ||
                number >= hi_exclusive ||
                (target == FREYA_TYPE_U32 && number < 0.0) ||
                (target == FREYA_TYPE_U64 && number < 0.0)) {
                ok = 0;
            } else if (target == FREYA_TYPE_U64) {
                result = freya_value_u64((uint64_t)number);
            } else {
                result = freya_value_sized_int(target,
                                               (int64_t)number);
            }
            /* Truncation: -0.5 converts to 0, which the range check
               above would reject for unsigned targets; allow a
               negative fraction greater than -1. */
            if (!ok && (target == FREYA_TYPE_U32 ||
                        target == FREYA_TYPE_U64) &&
                number > -1.0 && number < 0.0) {
                ok = 1;
                result = target == FREYA_TYPE_U64
                             ? freya_value_u64(0)
                             : freya_value_sized_int(target, 0);
            }
        } else if (value.kind == FREYA_TYPE_U64) {
            uint64_t number = value.uint_value;
            if (target == FREYA_TYPE_U64) {
                result = value;
            } else if (target == FREYA_TYPE_U32 &&
                       number <= UINT32_MAX) {
                result = freya_value_sized_int(target, (int64_t)number);
            } else if (target == FREYA_TYPE_I32 &&
                       number <= (uint64_t)INT32_MAX) {
                result = freya_value_sized_int(target, (int64_t)number);
            } else if (target == FREYA_TYPE_INT &&
                       number <= (uint64_t)INT64_MAX) {
                result = freya_value_int((int64_t)number);
            } else {
                ok = 0;
            }
        } else {
            int64_t number = value.int_value;
            if (target == FREYA_TYPE_U64) {
                if (number < 0) {
                    ok = 0;
                } else {
                    result = freya_value_u64((uint64_t)number);
                }
            } else if (target == FREYA_TYPE_U32 &&
                       (number < 0 || number > (int64_t)UINT32_MAX)) {
                ok = 0;
            } else if (target == FREYA_TYPE_I32 &&
                       (number < INT32_MIN || number > INT32_MAX)) {
                ok = 0;
            } else {
                result = freya_value_sized_int(target, number);
            }
        }
        if (!ok) {
            char message[96];
            snprintf(message, sizeof message,
                     "value is out of %s range",
                     target == FREYA_TYPE_INT   ? "int"
                     : target == FREYA_TYPE_I32 ? "i32"
                     : target == FREYA_TYPE_U32 ? "u32"
                                               : "u64");
            freya_vm_runtime_error(vm, span, message);
            freya_vm_push(vm, freya_value_void());
        } else {
            freya_vm_push(vm, result);
        }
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
    case FREYA_BUILTIN_ASSERT_EQ:
    case FREYA_BUILTIN_ASSERT_NE: {
        int equal = assert_values_equal(&args[0], &args[1], 0);
        int failed = builtin == FREYA_BUILTIN_ASSERT_EQ ? !equal
                                                        : equal;
        if (failed) {
            AssertDisplay actual;
            AssertDisplay expected;
            char headline[448];
            memset(&actual, 0, sizeof actual);
            memset(&expected, 0, sizeof expected);
            display_value(&actual, &args[0], 0);
            display_value(&expected, &args[1], 0);
            if (builtin == FREYA_BUILTIN_ASSERT_EQ) {
                snprintf(headline, sizeof headline,
                         "assert_eq failed: expected %s, got %s",
                         expected.buffer, actual.buffer);
            } else {
                snprintf(headline, sizeof headline,
                         "assert_ne failed: both values are %s",
                         actual.buffer);
            }
            assert_failure(vm, span, headline,
                           argc == 3 ? &args[2] : NULL);
        }
        for (i = 0; i < argc; i++) freya_value_release(args[i]);
        freya_vm_push(vm, freya_value_void());
        break;
    }
    case FREYA_BUILTIN_ASSERT_TRUE:
    case FREYA_BUILTIN_ASSERT_FALSE: {
        int failed = builtin == FREYA_BUILTIN_ASSERT_TRUE
                         ? !args[0].bool_value
                         : args[0].bool_value;
        if (failed) {
            assert_failure(
                vm, span,
                builtin == FREYA_BUILTIN_ASSERT_TRUE
                    ? "assert_true failed"
                    : "assert_false failed",
                argc == 2 ? &args[1] : NULL);
        }
        for (i = 0; i < argc; i++) freya_value_release(args[i]);
        freya_vm_push(vm, freya_value_void());
        break;
    }
    case FREYA_BUILTIN_ABS_INT:
        if (args[0].kind == FREYA_TYPE_U64) {
            freya_vm_push(vm, args[0]);
        } else if (args[0].int_value ==
                   (args[0].kind == FREYA_TYPE_I32 ? INT32_MIN
                                                   : INT64_MIN)) {
            freya_vm_runtime_error(vm, span, "integer overflow");
            freya_vm_push(vm, freya_value_void());
        } else {
            freya_vm_push(vm, freya_value_sized_int(
                                  args[0].kind,
                                  args[0].int_value < 0
                                      ? -args[0].int_value
                                      : args[0].int_value));
        }
        break;
    case FREYA_BUILTIN_ABS_FLOAT:
        freya_vm_push(vm, args[0].kind == FREYA_TYPE_F32
                              ? freya_value_f32(
                                    fabsf((float)args[0].float_value))
                              : freya_value_float(
                                    fabs(args[0].float_value)));
        break;
    case FREYA_BUILTIN_MIN_INT:
    case FREYA_BUILTIN_MAX_INT: {
        int take_first =
            args[0].kind == FREYA_TYPE_U64
                ? (builtin == FREYA_BUILTIN_MIN_INT
                       ? args[0].uint_value < args[1].uint_value
                       : args[0].uint_value > args[1].uint_value)
                : (builtin == FREYA_BUILTIN_MIN_INT
                       ? args[0].int_value < args[1].int_value
                       : args[0].int_value > args[1].int_value);
        freya_vm_push(vm, take_first ? args[0] : args[1]);
        break;
    }
    case FREYA_BUILTIN_MIN_FLOAT:
    case FREYA_BUILTIN_MAX_FLOAT: {
        int take_first = builtin == FREYA_BUILTIN_MIN_FLOAT
                             ? args[0].float_value < args[1].float_value
                             : args[0].float_value > args[1].float_value;
        freya_vm_push(vm, take_first ? args[0] : args[1]);
        break;
    }
    case FREYA_BUILTIN_SQRT:
        if (args[0].float_value < 0.0) {
            freya_vm_runtime_error(vm, span, "sqrt of a negative float");
            freya_vm_push(vm, freya_value_void());
        } else if (args[0].kind == FREYA_TYPE_F32) {
            freya_vm_push(
                vm, freya_value_f32(sqrtf((float)args[0].float_value)));
        } else {
            freya_vm_push(vm, freya_value_float(sqrt(args[0].float_value)));
        }
        break;
    case FREYA_BUILTIN_FLOOR:
        freya_vm_push(vm, args[0].kind == FREYA_TYPE_F32
                              ? freya_value_f32(
                                    floorf((float)args[0].float_value))
                              : freya_value_float(
                                    floor(args[0].float_value)));
        break;
    case FREYA_BUILTIN_CEIL:
        freya_vm_push(vm, args[0].kind == FREYA_TYPE_F32
                              ? freya_value_f32(
                                    ceilf((float)args[0].float_value))
                              : freya_value_float(
                                    ceil(args[0].float_value)));
        break;
    case FREYA_BUILTIN_POW_FLOAT:
        freya_vm_push(vm, args[0].kind == FREYA_TYPE_F32
                              ? freya_value_f32(powf(
                                    (float)args[0].float_value,
                                    (float)args[1].float_value))
                              : freya_value_float(pow(
                                    args[0].float_value,
                                    args[1].float_value)));
        break;
    }
}

void freya_vm_make_closure(FreyaVm *vm, uint16_t index,
                           uint16_t captures) {
    FreyaValue closure = freya_value_heap(FREYA_TYPE_FUNCTION, captures + 1);
    closure.array->items[0] = freya_value_int(index);
    memcpy(closure.array->items + 1,
           vm->stack + vm->stack_count - captures,
           captures * sizeof *closure.array->items);
    vm->stack_count -= captures;
    freya_vm_push(vm, closure);
}

void freya_vm_call_value(FreyaVm *vm, uint16_t argc, FreyaSpan span) {
    FreyaValue closure = vm->stack[vm->stack_count - argc - 1];
    size_t index = (size_t)closure.array->items[0].int_value;
    size_t i;
    /* Move args down over the callee slot, then enter the frame.
       The closure value is released after its captures are retained
       by enter_function. */
    memmove(vm->stack + vm->stack_count - argc - 1,
            vm->stack + vm->stack_count - argc,
            argc * sizeof *vm->stack);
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

void freya_vm_make_iterator(FreyaVm *vm, uint8_t kind, uint16_t aux) {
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
        {
            uint32_t codepoint = 0;
            size_t step = freya_utf8_decode(
                source.string->data + index,
                source.string->length - (size_t)index, &codepoint);
            *out = freya_value_char(codepoint);
            state->items[2].int_value = index + (int64_t)step;
        }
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
    case FREYA_ITER_SOURCE_DYN: {
        /* Pull next through the dyn vtable; the dyn value in the
           state is mutated in place for var self. */
        size_t slot = (size_t)state->items[3].int_value;
        FreyaValue dyn = freya_value_retain(state->items[1]);
        FreyaValue result = freya_vm_dyn_call_value(
            vm, dyn, slot, NULL, 0, 1, span);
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
    case FREYA_ITER_GENERATOR:
        return freya_vm_generator_next(vm, iterator, span, out);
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

void freya_vm_iter_next_op(FreyaVm *vm, uint16_t enum_index,
                           FreyaSpan span) {
    FreyaValue iterator = freya_vm_pop(vm);
    FreyaValue element;
    if (iter_next_raw(vm, iterator, span, &element)) {
        freya_vm_push(vm, option_value(vm, enum_index, 1, element));
    } else {
        freya_vm_push(vm, option_value(vm, enum_index, 0, freya_value_void()));
    }
    freya_value_release(iterator);
}

void freya_vm_make_dyn(FreyaVm *vm, uint8_t mode,
                       const FreyaChunk *chunk, size_t entries_offset,
                       uint16_t count) {
    FreyaValue dyn = freya_value_heap(FREYA_TYPE_DYN, 3 + count);
    size_t i;
    if (mode == FREYA_DYN_UPCAST) {
        FreyaValue source = freya_vm_pop(vm);
        FreyaValue trait_name = freya_vm_pop(vm);
        dyn.array->items[0] =
            freya_value_retain(source.array->items[0]);
        dyn.array->items[1] = trait_name;
        dyn.array->items[2] =
            freya_value_retain(source.array->items[2]);
        for (i = 0; i < count; i++) {
            uint16_t slot = freya_bytecode_read_u16(
                chunk, entries_offset + i * 2);
            dyn.array->items[3 + i] = source.array->items[3 + slot];
        }
        freya_value_release(source);
    } else {
        FreyaValue value = freya_vm_pop(vm);
        FreyaValue concrete_name = freya_vm_pop(vm);
        FreyaValue trait_name = freya_vm_pop(vm);
        dyn.array->items[0] = value;
        dyn.array->items[1] = trait_name;
        dyn.array->items[2] = concrete_name;
        for (i = 0; i < count; i++) {
            dyn.array->items[3 + i] = freya_value_int(
                freya_bytecode_read_u16(chunk,
                                        entries_offset + i * 2));
        }
    }
    freya_vm_push(vm, dyn);
}

FreyaValue freya_vm_dyn_call_value(FreyaVm *vm, FreyaValue dyn,
                                   size_t slot, FreyaValue *args,
                                   size_t argc, int var_self,
                                   FreyaSpan span) {
    FreyaValue concrete = dyn.array->items[0];
    FreyaValue result;
    size_t i;
    if (concrete.kind == FREYA_TYPE_ITERATOR) {
        /* dyn Iterator<T> built from an iterable value: next pulls
           the iterator state directly. */
        size_t enum_index =
            (size_t)dyn.array->items[3 + slot].int_value;
        FreyaValue element;
        for (i = 0; i < argc; i++) {
            freya_value_release(args[i]);
        }
        if (iter_next_raw(vm, concrete, span, &element)) {
            result = option_value(vm, enum_index, 1, element);
        } else {
            result = option_value(vm, enum_index, 0,
                                  freya_value_void());
        }
        freya_value_release(dyn);
        return result;
    }
    {
        size_t index = (size_t)dyn.array->items[3 + slot].int_value;
        FreyaValue *call_args = (FreyaValue *)freya_vm_xrealloc(
            NULL, (argc + 1) * sizeof *call_args);
        call_args[0] = freya_value_retain(concrete);
        for (i = 0; i < argc; i++) {
            call_args[i + 1] = args[i];
        }
        /* The owned dyn reference keeps the heap object alive for
           the var self write-back into items[0] across the call,
           including reentrant mutation through an alias. */
        result = freya_vm_call_sync(
            vm, index, call_args, argc + 1, NULL,
            var_self ? &dyn.array->items[0] : NULL, span);
        free(call_args);
    }
    freya_value_release(dyn);
    return result;
}

void freya_vm_call_dyn(FreyaVm *vm, uint16_t slot, uint16_t argc,
                       uint8_t var_self, FreyaSpan span) {
    FreyaValue *args = NULL;
    FreyaValue dyn;
    size_t i;
    if (argc > 0) {
        args = (FreyaValue *)freya_vm_xrealloc(
            NULL, argc * sizeof *args);
        for (i = 0; i < argc; i++) {
            args[argc - 1 - i] = freya_vm_pop(vm);
        }
    }
    dyn = freya_vm_pop(vm);
    freya_vm_push(vm, freya_vm_dyn_call_value(vm, dyn, slot, args,
                                              argc, var_self, span));
    free(args);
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

/* Copy-on-write uniqueness for array mutating methods. The
   documented semantics write back a new array so aliases never
   observe push/pop/insert/remove/sort/reverse; mutating in place
   is indistinguishable exactly when no alias can observe it:
   either the receiver temporary is the sole owner (refcount 1),
   or the only other owner is the writeback local itself (or its
   captured-var cell slot) holding this same array (refcount 2).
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
    if (target->kind == FREYA_TYPE_CELL) {
        return &target->array->items[0];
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
    return slot != NULL && slot->kind == FREYA_TYPE_ARRAY &&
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
    if (slot != NULL && slot->kind == FREYA_TYPE_ARRAY) {
        *slot = receiver;
    }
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
    return left->int_value < right->int_value ? -1
           : left->int_value > right->int_value ? 1 : 0;
}

/* Stable merge sort; comparator closures run synchronously.
   qsort cannot express this: it is not stable and its comparator
   receives no context for the VM or the closure. */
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
    if (i < mid) {
        memcpy(scratch + k, items + i,
               (mid - i) * sizeof *scratch);
        k += mid - i;
    }
    if (j < hi) {
        memcpy(scratch + k, items + j, (hi - j) * sizeof *scratch);
    }
    memcpy(items + lo, scratch + lo, (hi - lo) * sizeof *items);
}

static FreyaValue string_slice_value(const char *data, size_t length) {
    return freya_value_string(data, length);
}

void freya_vm_call_core_method(FreyaVm *vm, FreyaVmFrame *frame,
                               FreyaCoreMethod method, size_t argc,
                               uint16_t writeback, uint16_t aux,
                               FreyaSpan span) {
    FreyaValue args[3] = {freya_value_void(), freya_value_void(),
                          freya_value_void()};
    FreyaValue receiver;
    FreyaValue result = freya_value_void();
    size_t i;
    for (i = argc; i > 0; i--) {
        args[i - 1] = freya_vm_pop(vm);
    }
    freya_vm_cap_roots_push(vm, args, argc);
    receiver = args[0];
    if (method >= FREYA_CORE_MAP_GET &&
        method <= FREYA_CORE_COLLECTION_CLEAR) {
        FreyaValue collection_args[3];
        collection_args[0] = freya_value_void();
        collection_args[1] = argc > 1 ? args[1] : freya_value_void();
        collection_args[2] = argc > 2 ? args[2] : freya_value_void();
        freya_vm_collection_method(vm, method, receiver,
                                   collection_args, aux, span,
                                   &result);
        freya_vm_cap_roots_pop(vm, argc);
        freya_vm_push(vm, result);
        return;
    }

    switch (method) {
    case FREYA_CORE_ITER_MAP:
    case FREYA_CORE_ITER_FILTER: {
        FreyaValue state = make_iterator_state(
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
        FreyaValue state = make_iterator_state(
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
        FreyaValue state = make_iterator_state(FREYA_ITER_ENUMERATE, 4);
        state.array->items[1] = receiver;
        state.array->items[2] = freya_value_int(0);
        state.array->items[3] = freya_value_int(aux);
        freya_vm_cap_roots_pop(vm, argc);
        freya_vm_push(vm, state);
        return;
    }
    case FREYA_CORE_ITER_ZIP: {
        FreyaValue state = make_iterator_state(FREYA_ITER_ZIP, 4);
        state.array->items[1] = receiver;
        state.array->items[2] = args[1];
        state.array->items[3] = freya_value_int(aux);
        freya_vm_cap_roots_pop(vm, argc);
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
        while (iter_next_raw(vm, receiver, span, &element)) {
            freya_value_release(element);
            count++;
        }
        result = freya_value_int(count);
        break;
    }
    case FREYA_CORE_ITER_SUM_INT: {
        FreyaValue element;
        FreyaTypeKind kind = (FreyaTypeKind)aux;
        int64_t sum = 0;
        uint64_t usum = 0;
        while (iter_next_raw(vm, receiver, span, &element)) {
            if (kind == FREYA_TYPE_U64) {
                uint64_t next = usum + element.uint_value;
                if (next < usum) {
                    freya_vm_runtime_error(vm, span,
                                           "integer overflow");
                    break;
                }
                usum = next;
            } else {
                int64_t next;
                if (freya_add_overflows(sum, element.int_value,
                                        &next) ||
                    (kind == FREYA_TYPE_I32 &&
                     (next < INT32_MIN || next > INT32_MAX)) ||
                    (kind == FREYA_TYPE_U32 &&
                     next > (int64_t)UINT32_MAX)) {
                    freya_vm_runtime_error(vm, span,
                                           "integer overflow");
                    break;
                }
                sum = next;
            }
        }
        result = kind == FREYA_TYPE_U64
                     ? freya_value_u64(usum)
                     : freya_value_sized_int(kind, sum);
        break;
    }
    case FREYA_CORE_ITER_SUM_FLOAT: {
        FreyaValue element;
        FreyaTypeKind kind = (FreyaTypeKind)aux;
        double sum = 0.0;
        float fsum = 0.0f;
        while (iter_next_raw(vm, receiver, span, &element)) {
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
        if (array_receiver_unique(vm, frame, writeback, receiver)) {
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
    case FREYA_CORE_ARRAY_POP:
        if (array_receiver_unique(vm, frame, writeback, receiver)) {
            if (receiver.array->length == 0) {
                result = option_value(vm, aux, 0, freya_value_void());
            } else {
                FreyaValue last = receiver.array
                                      ->items[receiver.array->length - 1];
                receiver.array->length--;
                receiver.array->items[receiver.array->length] =
                    freya_value_void();
                result = option_value(vm, aux, 1, last);
            }
            /* Receiver stays in args[0] for the writeback below. */
        } else if (receiver.array->length == 0) {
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
        if (array_receiver_unique(vm, frame, writeback, receiver)) {
            freya_value_array_reserve(&receiver,
                                      receiver.array->length + 1);
            array_refresh_writeback(vm, frame, writeback, receiver);
            memmove(receiver.array->items + at + 1,
                    receiver.array->items + at,
                    (receiver.array->length - at) *
                        sizeof *receiver.array->items);
            receiver.array->items[at] = freya_value_retain(args[2]);
            receiver.array->length++;
            result = receiver;
            args[0] = freya_value_void();
            break;
        }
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
            if (!array_receiver_unique(vm, frame, writeback,
                                       receiver)) {
                args[0] = array_copy(receiver, receiver.array->length);
                freya_value_release(receiver);
                receiver = args[0];
            }
            break;
        }
        at = (size_t)index;
        if (array_receiver_unique(vm, frame, writeback, receiver)) {
            FreyaValue removed = receiver.array->items[at];
            memmove(receiver.array->items + at,
                    receiver.array->items + at + 1,
                    (receiver.array->length - at - 1) *
                        sizeof *receiver.array->items);
            receiver.array->length--;
            receiver.array->items[receiver.array->length] =
                freya_value_void();
            result = option_value(vm, aux, 1, removed);
            break;
        }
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
        FreyaValue sorted;
        if (argc == 1 &&
            array_receiver_unique(vm, frame, writeback, receiver)) {
            /* No comparator, so no user code runs during the sort
               and nobody can observe the intermediate order. With
               a comparator the copy is kept: it could capture and
               mutate the receiver while sorting. */
            sorted = freya_value_retain(receiver);
        } else {
            sorted = array_copy(receiver, receiver.array->length);
        }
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
        if (array_receiver_unique(vm, frame, writeback, receiver)) {
            size_t length = receiver.array->length;
            for (i = 0; i < length / 2; i++) {
                FreyaValue swap = receiver.array->items[i];
                receiver.array->items[i] =
                    receiver.array->items[length - 1 - i];
                receiver.array->items[length - 1 - i] = swap;
            }
            result = freya_value_retain(receiver);
        } else {
            FreyaValue reversed =
                freya_value_array(receiver.array->length);
            for (i = 0; i < receiver.array->length; i++) {
                reversed.array->items[i] = freya_value_retain(
                    receiver.array->items[receiver.array->length - 1 - i]);
            }
            result = reversed;
        }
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
            size_t at = 0;
            while (at < length) {
                uint32_t codepoint = 0;
                size_t step =
                    freya_utf8_decode(data + at, length - at, &codepoint);
                if (count == capacity) {
                    capacity = capacity == 0 ? 8 : capacity * 2;
                    parts = (FreyaValue *)freya_vm_xrealloc(
                        parts, capacity * sizeof *parts);
                }
                parts[count++] = string_slice_value(data + at, step);
                at += step;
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
                if (!freya_vm_find_substring(data, length, sep, sep_length, from, &at)) {
                    parts[count++] =
                        string_slice_value(data + from, length - from);
                    break;
                }
                parts[count++] = string_slice_value(data + from, at - from);
                from = at + sep_length;
            }
        }
        result = freya_value_array(count);
        if (count > 0) {
            memcpy(result.array->items, parts,
                   count * sizeof *result.array->items);
        }
        free(parts);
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
        while (end > start) {
            size_t at = start;
            size_t last = start;
            uint32_t codepoint = 0;
            while (at < end) {
                last = at;
                at += freya_utf8_decode(data + at, end - at, &codepoint);
            }
            if (!freya_utf8_is_space(codepoint)) break;
            end = last;
        }
        result = string_slice_value(data + start, end - start);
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
        result = freya_value_bool(freya_vm_find_substring(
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
        buffer = (char *)freya_vm_xrealloc(NULL, total == 0 ? 1 : total);
        from = 0;
        while (freya_vm_find_substring(data, length, needle, needle_length, from, &at)) {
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
        const char *data = receiver.string->data;
        size_t length = receiver.string->length;
        size_t at = 0;
        size_t write = 0;
        char *buffer =
            (char *)freya_vm_xrealloc(NULL, length * 2 + 1);
        while (at < length) {
            uint32_t codepoint = 0;
            size_t step =
                freya_utf8_decode(data + at, length - at, &codepoint);
            uint32_t mapped = method == FREYA_CORE_STRING_UPPER
                                  ? freya_utf8_to_upper(codepoint)
                                  : freya_utf8_to_lower(codepoint);
            write += freya_utf8_encode(mapped, buffer + write);
            at += step;
        }
        result = freya_value_string(buffer, write);
        free(buffer);
        break;
    }
    case FREYA_CORE_STRING_BYTE_LEN:
        result = freya_value_int((int64_t)receiver.string->length);
        break;
    case FREYA_CORE_STRING_BYTES: {
        size_t length = receiver.string->length;
        result = freya_value_array(length);
        for (i = 0; i < length; i++) {
            result.array->items[i] = freya_value_int(
                (unsigned char)receiver.string->data[i]);
        }
        break;
    }
    case FREYA_CORE_STRING_BYTE_AT: {
        int64_t index = args[1].int_value;
        if (index < 0 || (uint64_t)index >= receiver.string->length) {
            char message[128];
            snprintf(message, sizeof message,
                     "byte index %lld is out of bounds for byte "
                     "length %zu",
                     (long long)index, receiver.string->length);
            freya_vm_runtime_error(vm, span, message);
            result = freya_value_void();
        } else {
            result = freya_value_int(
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
            result.array->items[index++] = freya_value_char(codepoint);
        }
        break;
    }
    case FREYA_CORE_STRING_PARSE_INT:
    case FREYA_CORE_STRING_PARSE_I32:
    case FREYA_CORE_STRING_PARSE_U32:
    case FREYA_CORE_STRING_PARSE_U64: {
        const char *data = receiver.string->data;
        size_t length = receiver.string->length;
        size_t at = 0;
        int negative = 0;
        uint64_t value = 0;
        int ok = length > 0;
        FreyaTypeKind target =
            method == FREYA_CORE_STRING_PARSE_INT   ? FREYA_TYPE_INT
            : method == FREYA_CORE_STRING_PARSE_I32 ? FREYA_TYPE_I32
            : method == FREYA_CORE_STRING_PARSE_U32 ? FREYA_TYPE_U32
                                                    : FREYA_TYPE_U64;
        /* Hand-rolled on purpose: the string is length-bounded
           and may contain NUL bytes, the sign rules differ per
           target kind (-0 is accepted for unsigned, other
           negatives are not), and each kind has its own range.
           No single strto* call expresses that. */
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
        if (ok) {
            if (target == FREYA_TYPE_U64) {
                ok = !negative || value == 0;
            } else if (target == FREYA_TYPE_U32) {
                ok = (!negative || value == 0) && value <= UINT32_MAX;
            } else if (target == FREYA_TYPE_I32) {
                ok = negative ? value <= (uint64_t)INT32_MAX + 1
                              : value <= (uint64_t)INT32_MAX;
            } else {
                ok = negative ? value <= (uint64_t)INT64_MAX + 1
                              : value <= (uint64_t)INT64_MAX;
            }
        }
        if (!ok) {
            result = freya_value_enum(vm->program->enums[aux], 1,
                                      freya_value_string("invalid int", 11));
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
                freya_value_sized_int(target, number));
        }
        break;
    }
    case FREYA_CORE_STRING_PARSE_FLOAT:
    case FREYA_CORE_STRING_PARSE_F32: {
        const char *data = receiver.string->data;
        char *end = NULL;
        double value;
        int ok = receiver.string->length > 0 &&
                 (isdigit((unsigned char)data[0]) || data[0] == '+' ||
                  data[0] == '-' || data[0] == '.');
        value = ok ? strtod(data, &end) : 0.0;
        ok = ok && end == data + receiver.string->length && isfinite(value);
        if (ok && method == FREYA_CORE_STRING_PARSE_F32 &&
            isinf((float)value)) {
            ok = 0;
        }
        if (!ok) {
            result = freya_value_enum(
                vm->program->enums[aux], 1,
                freya_value_string("invalid float", 13));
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
            uint64_t a = (uint64_t)receiver.int_value & mask;
            uint64_t b = (uint64_t)args[1].int_value & mask;
            uint64_t bits = (method == FREYA_CORE_WRAPPING_ADD
                                 ? a + b
                                 : method == FREYA_CORE_WRAPPING_SUB
                                       ? a - b
                                       : a * b) &
                            mask;
            result = freya_value_sized_int(
                receiver.kind,
                receiver.kind == FREYA_TYPE_I32
                    ? (int64_t)(int32_t)(uint32_t)bits
                    : (int64_t)bits);
        }
        break;
    }
    case FREYA_CORE_TASK_CANCEL:
        result = freya_value_bool(freya_vm_task_cancel(vm, receiver));
        break;
    case FREYA_CORE_TASK_IS_DONE:
    case FREYA_CORE_FUTURE_IS_DONE:
        result = freya_value_bool(freya_vm_future_is_done(receiver));
        break;
    case FREYA_CORE_CHANNEL_SEND:
        result = freya_value_bool(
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
        result = freya_value_bool(freya_vm_channel_is_closed(receiver));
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
        /* Store before releasing the old value: a cell target is a
           heap slot, and release can collect synchronously. */
        if (target->kind == FREYA_TYPE_CELL) {
            FreyaValue old = target->array->items[0];
            target->array->items[0] = updated;
            freya_value_release(old);
        } else {
            FreyaValue old = *target;
            *target = updated;
            freya_value_release(old);
        }
    }
    freya_vm_cap_roots_clear(vm, argc);
    for (i = 0; i < argc; i++) {
        freya_value_release(args[i]);
    }
    freya_vm_cap_roots_pop(vm, argc);
    freya_vm_push(vm, result);
}
