#include "vm/internal.h"

#include "core/utf8.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Builtins and assertion failure reporting. */
/* The one scalar formatting rule, shared by print and string
   interpolation: integer decimal, float %.15g, boolean true/false. */
static void format_scalar(const FreyaValue *value, char *buffer,
                          size_t size) {
    switch (value->kind) {
    case FREYA_TYPE_INTEGER:
    case FREYA_TYPE_I32:
    case FREYA_TYPE_U32:
        (void)size; /* every caller passes at least 64 bytes */
        freya_vm_format_i64(buffer, value->integer_value);
        break;
    case FREYA_TYPE_U64:
        freya_vm_format_u64(buffer, value->uint_value);
        break;
    case FREYA_TYPE_FLOAT:
        snprintf(buffer, size, "%.15g", value->float_value);
        break;
    case FREYA_TYPE_F32:
        snprintf(buffer, size, "%.9g", value->float_value);
        break;
    case FREYA_TYPE_BOOLEAN:
        memcpy(buffer, value->boolean_value ? "true" : "false",
               value->boolean_value ? 5 : 6);
        break;
    case FREYA_TYPE_CHARACTER: {
        size_t length = freya_utf8_encode((uint32_t)value->integer_value,
                                          buffer);
        if (length < size) buffer[length] = '\0';
        break;
    }
    default:
        if (size > 0) buffer[0] = '\0';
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
   for string and character. The checker rejects other combinations. */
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
        if (precision >= 0 && value.kind == FREYA_TYPE_CHARACTER &&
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

/* One interpolated piece, sized before the single result
   allocation. direct borrows bytes that outlive the build (a
   string operand still on the stack, a boolean literal); temp
   holds a formatted float or character, on the heap only when a
   float precision outgrows the inline buffer; integers carry no
   bytes here and format straight into the result. */
typedef struct {
    FreyaValue value;
    const char *direct;
    char *heap_temp;
    char temp[64];
    size_t length;
    size_t pad;
} BuildPiece;

static void build_piece_size(BuildPiece *piece, const FreyaValue *value,
                            unsigned width, int precision) {
    size_t codepoints;
    piece->direct = NULL;
    piece->heap_temp = NULL;
    piece->length = 0;
    piece->pad = 0;
    switch (value->kind) {
    case FREYA_TYPE_INTEGER:
    case FREYA_TYPE_I32:
    case FREYA_TYPE_U32: {
        uint64_t magnitude = value->integer_value < 0
                                 ? (uint64_t)(-(value->integer_value + 1)) + 1u
                                 : (uint64_t)value->integer_value;
        piece->length = freya_vm_u64_digits(magnitude) +
                        (value->integer_value < 0 ? 1u : 0u);
        codepoints = piece->length;
        break;
    }
    case FREYA_TYPE_U64:
        piece->length = freya_vm_u64_digits(value->uint_value);
        codepoints = piece->length;
        break;
    case FREYA_TYPE_FLOAT:
    case FREYA_TYPE_F32:
        if (precision >= 0) {
            size_t capacity = (size_t)precision + 64;
            char *buffer = piece->temp;
            if (capacity > sizeof piece->temp) {
                buffer = (char *)freya_vm_xrealloc(NULL, capacity);
                piece->heap_temp = buffer;
            }
            snprintf(buffer, capacity, "%.*f", precision,
                     value->float_value);
            piece->direct = buffer;
        } else {
            snprintf(piece->temp, sizeof piece->temp,
                     value->kind == FREYA_TYPE_F32 ? "%.9g" : "%.15g",
                     value->float_value);
            piece->direct = piece->temp;
        }
        piece->length = strlen(piece->direct);
        codepoints = piece->length;
        break;
    case FREYA_TYPE_BOOLEAN:
        piece->direct = value->boolean_value ? "true" : "false";
        piece->length = value->boolean_value ? 4 : 5;
        codepoints = piece->length;
        break;
    case FREYA_TYPE_CHARACTER:
        /* A NUL character formats empty, matching the strlen
           length the unfused path measured. */
        if (precision != 0 && value->integer_value != 0) {
            piece->length = freya_utf8_encode(
                (uint32_t)value->integer_value, piece->temp);
            piece->direct = piece->temp;
            codepoints = 1;
        } else {
            codepoints = 0;
        }
        break;
    case FREYA_TYPE_STRING:
        piece->direct = value->string->data;
        piece->length = value->string->length;
        if (precision >= 0) {
            size_t keep = freya_utf8_offset(value->string->data,
                                            piece->length,
                                            (size_t)precision);
            if (keep != (size_t)-1) piece->length = keep;
        }
        codepoints = width == 0
                         ? width
                         : freya_utf8_count(piece->direct,
                                            piece->length);
        break;
    default:
        codepoints = 0;
        break;
    }
    if (width > codepoints) {
        piece->pad = width - codepoints;
    }
}

/* Fused string interpolation. The compiler evaluated every
   interpolated expression left to right before this instruction,
   so evaluation order, side effects, and the first runtime error
   are the unfused sequence's; only the formatting and joining
   fuse. Operands: u16 count, count + 1 u16 literal constant
   indexes, then count (u16 width, u16 precision + 1) pairs.
   The count values sit on the stack in source order. One
   allocation holds literals, padding, and formatted pieces;
   integers write straight into it. Width and precision keep the
   FORMAT_VALUE rules exactly, including precision applying only
   to float, f32, string, and character pieces. */
void freya_vm_build_string(FreyaVm *vm, const FreyaChunk *chunk,
                           size_t operands_offset, FreyaSpan span) {
    uint16_t count = freya_bytecode_read_u16(chunk, operands_offset);
    size_t literals = operands_offset + 2;
    size_t specs = literals + ((size_t)count + 1) * 2;
    FreyaValue *values = vm->stack + (vm->stack_count - count);
    BuildPiece stack_pieces[64];
    BuildPiece *pieces = stack_pieces;
    size_t total = 0;
    size_t sized = 0;
    size_t i;
    int too_large = 0;
    FreyaValue result;
    char *out;
    char *at;
    if (count > 64) {
        pieces = (BuildPiece *)freya_vm_xrealloc(
            NULL, (size_t)count * sizeof *pieces);
    }
    for (i = 0; i <= (size_t)count && !too_large; i++) {
        const FreyaValue *literal = &chunk->constants[
            freya_bytecode_read_u16(chunk, literals + i * 2)];
        size_t length = literal->string->length;
        if (total > SIZE_MAX - length) {
            too_large = 1;
        } else {
            total += length;
        }
        if (i < (size_t)count) {
            unsigned width =
                freya_bytecode_read_u16(chunk, specs + i * 4);
            unsigned precision_plus_one =
                freya_bytecode_read_u16(chunk, specs + i * 4 + 2);
            int precision = precision_plus_one == 0
                                ? -1
                                : (int)precision_plus_one - 1;
            pieces[i].value = values[i];
            build_piece_size(&pieces[i], &values[i], width, precision);
            sized = i + 1;
            if (total > SIZE_MAX - pieces[i].pad ||
                total + pieces[i].pad > SIZE_MAX - pieces[i].length) {
                too_large = 1;
            } else {
                total += pieces[i].pad + pieces[i].length;
            }
        }
    }
    if (too_large) {
        for (i = 0; i < sized; i++) {
            free(pieces[i].heap_temp);
        }
        if (pieces != stack_pieces) free(pieces);
        vm->stack_count -= count;
        for (i = 0; i < (size_t)count; i++) {
            freya_value_release(values[i]);
        }
        freya_vm_runtime_error(vm, span, FREYA_DIAG_RUNTIME_RESOURCE,
                               "interpolated string is too large");
        freya_vm_push(vm, freya_value_void());
        return;
    }
    result = freya_value_string_buffer(total, &out);
    at = out;
    for (i = 0; i <= (size_t)count; i++) {
        const FreyaValue *literal = &chunk->constants[
            freya_bytecode_read_u16(chunk, literals + i * 2)];
        memcpy(at, literal->string->data, literal->string->length);
        at += literal->string->length;
        if (i < (size_t)count) {
            const FreyaValue *value = &pieces[i].value;
            if (pieces[i].pad > 0) {
                memset(at, ' ', pieces[i].pad);
                at += pieces[i].pad;
            }
            if (pieces[i].direct != NULL) {
                memcpy(at, pieces[i].direct, pieces[i].length);
            } else if (value->kind == FREYA_TYPE_U64) {
                freya_vm_write_u64(at, pieces[i].length,
                                   value->uint_value);
            } else if (value->kind == FREYA_TYPE_INTEGER ||
                       value->kind == FREYA_TYPE_I32 ||
                       value->kind == FREYA_TYPE_U32) {
                uint64_t magnitude =
                    value->integer_value < 0
                        ? (uint64_t)(-(value->integer_value + 1)) + 1u
                        : (uint64_t)value->integer_value;
                size_t digits = pieces[i].length;
                if (value->integer_value < 0) {
                    *at = '-';
                    digits--;
                    freya_vm_write_u64(at + 1, digits, magnitude);
                } else {
                    freya_vm_write_u64(at, digits, magnitude);
                }
            }
            at += pieces[i].length;
            free(pieces[i].heap_temp);
        }
    }
    if (pieces != stack_pieces) free(pieces);
    /* Operands release after the copy: a string piece borrows
       its operand bytes, and the result is a fresh allocation no
       operand release can reclaim. */
    vm->stack_count -= count;
    for (i = 0; i < (size_t)count; i++) {
        freya_value_release(values[i]);
    }
    freya_vm_push(vm, result);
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
    while (left->kind == FREYA_TYPE_REFERENCE) {
        left = &left->array->items[0];
    }
    while (right->kind == FREYA_TYPE_REFERENCE) {
        right = &right->array->items[0];
    }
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
    case FREYA_TYPE_ENUM: {
        FreyaValue left_payload =
            freya_value_enum_payload_borrowed(left);
        FreyaValue right_payload =
            freya_value_enum_payload_borrowed(right);
        return left->enum_decl == right->enum_decl &&
               left->enum_variant == right->enum_variant &&
               assert_values_equal(&left_payload, &right_payload,
                                   depth + 1);
    }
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
            (size_t)left->array->items[2].integer_value;
        const FreyaValue *left_entries =
            left->array->items[0].array->items;
        const FreyaValue *right_entries =
            right->array->items[0].array->items;
        if (count != (size_t)right->array->items[2].integer_value) {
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
    while (value->kind == FREYA_TYPE_REFERENCE) {
        value = &value->array->items[0];
    }
    if (display->truncated) return;
    if (depth > 16) {
        display_text(display, "...");
        return;
    }
    switch (value->kind) {
    case FREYA_TYPE_STRING: {
        display_text(display, "\"");
        for (i = 0; i < value->string->length; i++) {
            char escaped[5];
            size_t count = freya_escape_byte(
                (unsigned char)value->string->data[i], 0, escaped);
            display_append(display, escaped, count);
            if (display->truncated) return;
        }
        display_text(display, "\"");
        return;
    }
    case FREYA_TYPE_CHARACTER:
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
        display_text(display, "new ");
        display_text(display, dot != NULL ? dot + 1 : name);
        display_text(display, "(");
        for (i = 0; i < value->struct_decl->fields.count; i++) {
            const FreyaIrStructField *field =
                (const FreyaIrStructField *)freya_vec_get(
                    &value->struct_decl->fields, i);
            if (i > 0) display_text(display, ", ");
            display_text(display, field->name);
            display_text(display, ": ");
            display_value(display, &value->struct_fields[i],
                          depth + 1);
            if (display->truncated) return;
        }
        display_text(display, ")");
        return;
    }
    case FREYA_TYPE_ENUM: {
        const FreyaIrEnumVariant *variant =
            (const FreyaIrEnumVariant *)freya_vec_get(
                &value->enum_decl->variants, value->enum_variant);
        display_text(display, variant->name);
        if (variant->payload != NULL) {
            FreyaValue payload =
                freya_value_enum_payload_borrowed(value);
            display_text(display, "(");
            display_value(display, &payload, depth + 1);
            display_text(display, ")");
        }
        return;
    }
    case FREYA_TYPE_MAP:
    case FREYA_TYPE_SET: {
        size_t stride = value->kind == FREYA_TYPE_MAP ? 2 : 1;
        size_t count = (size_t)value->array->items[2].integer_value;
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
    freya_vm_runtime_error(vm, span, FREYA_DIAG_RUNTIME_ASSERTION, buffer);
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
        /* Flush per print: a parent
           reading this process through a pipe (std/process
           spawn_piped) must see each line before the program
           blocks on stdin again, not at buffer-full or exit. */
        fflush(vm->out);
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
                               ? value.array->items[2].integer_value
                               : (int64_t)value.array->length;
        }
        freya_value_release(value);
        freya_vm_push(vm, freya_value_integer(length));
        break;
    }
    case FREYA_BUILTIN_CHARACTER: {
        int64_t codepoint = args[0].integer_value;
        if (codepoint < 0 ||
            !freya_utf8_is_scalar((uint32_t)codepoint) ||
            codepoint > 0x10FFFF) {
            freya_vm_runtime_error(
                vm, span, FREYA_DIAG_RUNTIME_CONVERSION,
                "character codepoint must be a Unicode scalar value");
            freya_vm_push(vm, freya_value_void());
        } else {
            freya_vm_push(vm, freya_value_character((uint32_t)codepoint));
        }
        break;
    }
    case FREYA_BUILTIN_INTEGER:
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
            builtin == FREYA_BUILTIN_INTEGER     ? FREYA_TYPE_INTEGER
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
                                      : (double)value.integer_value;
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
                result = freya_value_sized_integer(target,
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
                             : freya_value_sized_integer(target, 0);
            }
        } else if (value.kind == FREYA_TYPE_U64) {
            uint64_t number = value.uint_value;
            if (target == FREYA_TYPE_U64) {
                result = value;
            } else if (target == FREYA_TYPE_U32 &&
                       number <= UINT32_MAX) {
                result = freya_value_sized_integer(target, (int64_t)number);
            } else if (target == FREYA_TYPE_I32 &&
                       number <= (uint64_t)INT32_MAX) {
                result = freya_value_sized_integer(target, (int64_t)number);
            } else if (target == FREYA_TYPE_INTEGER &&
                       number <= (uint64_t)INT64_MAX) {
                result = freya_value_integer((int64_t)number);
            } else {
                ok = 0;
            }
        } else {
            int64_t number = value.integer_value;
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
                result = freya_value_sized_integer(target, number);
            }
        }
        if (!ok) {
            char message[96];
            snprintf(message, sizeof message,
                     "value is out of %s range",
                     target == FREYA_TYPE_INTEGER   ? "integer"
                     : target == FREYA_TYPE_I32 ? "i32"
                     : target == FREYA_TYPE_U32 ? "u32"
                                               : "u64");
            freya_vm_runtime_error(vm, span,
                FREYA_DIAG_RUNTIME_CONVERSION, message);
            freya_vm_push(vm, freya_value_void());
        } else {
            freya_vm_push(vm, result);
        }
        break;
    }
    case FREYA_BUILTIN_ASSERT:
        if (!args[0].boolean_value) {
            if (argc == 2) {
                char message[512];
                size_t length = args[1].string->length;
                if (length >= sizeof message) length = sizeof message - 1;
                memcpy(message, args[1].string->data, length);
                message[length] = '\0';
                freya_vm_runtime_error(vm, span, FREYA_DIAG_RUNTIME_ASSERTION,
                                       message);
            } else {
                freya_vm_runtime_error(vm, span,
                    FREYA_DIAG_RUNTIME_ASSERTION, "assertion failed");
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
                         ? !args[0].boolean_value
                         : args[0].boolean_value;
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
    case FREYA_BUILTIN_PANIC: {
        /* panic(value) is the manual failure path; the
           two-argument form is the compiler's void-boundary
           'otherwise', carrying its headline as a string
           constant before the error value. A void value means
           the absent case, which carries nothing. */
        AssertDisplay display;
        char headline[320];
        const FreyaValue *value = argc == 2 ? &args[1] : &args[0];
        memset(&display, 0, sizeof display);
        if (value->kind != FREYA_TYPE_VOID) {
            display_value(&display, value, 0);
        }
        if (argc == 2) {
            char prefix[96];
            size_t length = args[0].string->length;
            if (length >= sizeof prefix) length = sizeof prefix - 1;
            memcpy(prefix, args[0].string->data, length);
            prefix[length] = '\0';
            if (display.length > 0) {
                snprintf(headline, sizeof headline, "%s: %s",
                         prefix, display.buffer);
            } else {
                snprintf(headline, sizeof headline, "%s", prefix);
            }
        } else if (display.length > 0) {
            snprintf(headline, sizeof headline, "panic: %s",
                     display.buffer);
        } else {
            snprintf(headline, sizeof headline, "panic");
        }
        freya_vm_runtime_error(vm, span, FREYA_DIAG_RUNTIME_FAILURE,
                               headline);
        for (i = 0; i < argc; i++) freya_value_release(args[i]);
        freya_vm_push(vm, freya_value_void());
        break;
    }
    case FREYA_BUILTIN_ABS_INTEGER:
        if (args[0].kind == FREYA_TYPE_U64) {
            freya_vm_push(vm, args[0]);
        } else if (args[0].integer_value ==
                   (args[0].kind == FREYA_TYPE_I32 ? INT32_MIN
                                                   : INT64_MIN)) {
            freya_vm_runtime_error(vm, span,
                FREYA_DIAG_RUNTIME_ARITHMETIC, "integer overflow");
            freya_vm_push(vm, freya_value_void());
        } else {
            freya_vm_push(vm, freya_value_sized_integer(
                                  args[0].kind,
                                  args[0].integer_value < 0
                                      ? -args[0].integer_value
                                      : args[0].integer_value));
        }
        break;
    case FREYA_BUILTIN_ABS_FLOAT:
        freya_vm_push(vm, args[0].kind == FREYA_TYPE_F32
                              ? freya_value_f32(
                                    fabsf((float)args[0].float_value))
                              : freya_value_float(
                                    fabs(args[0].float_value)));
        break;
    case FREYA_BUILTIN_MIN_INTEGER:
    case FREYA_BUILTIN_MAX_INTEGER: {
        int take_first =
            args[0].kind == FREYA_TYPE_U64
                ? (builtin == FREYA_BUILTIN_MIN_INTEGER
                       ? args[0].uint_value < args[1].uint_value
                       : args[0].uint_value > args[1].uint_value)
                : (builtin == FREYA_BUILTIN_MIN_INTEGER
                       ? args[0].integer_value < args[1].integer_value
                       : args[0].integer_value > args[1].integer_value);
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
            freya_vm_runtime_error(vm, span,
                FREYA_DIAG_RUNTIME_ARITHMETIC, "sqrt of a negative float");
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

