#include "codegen/internal.h"

#include <ctype.h>

static char *cpp_vformat(Codegen *gen, const char *format,
                         va_list args);

/* Structured C++ emission builder: output buffers, indentation,
   blocks, escaping, spans, and temporaries. Every lowering family
   emits through this builder, so indent and escape rules live in
   exactly one place. */

void cpp_buf_init(CppBuf *buf) {
    /* data is never NULL: callers pass it to %s formatting. */
    buf->data = (char *)malloc(1);
    if (buf->data == NULL) {
        fputs("freya: error[E1008]: out of memory\n", stderr);
        exit(2);
    }
    buf->data[0] = '\0';
    buf->length = 0;
    buf->capacity = 1;
}

void cpp_buf_free(CppBuf *buf) {
    free(buf->data);
    buf->data = NULL;
    buf->length = 0;
    buf->capacity = 0;
}

static void buf_reserve(CppBuf *buf, size_t extra) {
    if (buf->length + extra + 1 > buf->capacity) {
        size_t capacity = buf->capacity == 0 ? 4096 : buf->capacity;
        while (capacity < buf->length + extra + 1) capacity *= 2;
        buf->data = (char *)realloc(buf->data, capacity);
        if (buf->data == NULL) {
            fputs("freya: error[E1008]: out of memory\n", stderr);
            exit(2);
        }
        buf->capacity = capacity;
    }
}

void cpp_buf_putn(CppBuf *buf, const char *text, size_t length) {
    buf_reserve(buf, length);
    memcpy(buf->data + buf->length, text, length);
    buf->length += length;
    buf->data[buf->length] = '\0';
}

void cpp_buf_puts(CppBuf *buf, const char *text) {
    cpp_buf_putn(buf, text, strlen(text));
}

void cpp_buf_printf(CppBuf *buf, const char *format, ...) {
    char stack[1024];
    va_list args;
    int needed;
    va_start(args, format);
    needed = vsnprintf(stack, sizeof stack, format, args);
    va_end(args);
    if (needed < 0) return;
    if ((size_t)needed < sizeof stack) {
        cpp_buf_putn(buf, stack, (size_t)needed);
        return;
    }
    buf_reserve(buf, (size_t)needed);
    va_start(args, format);
    vsnprintf(buf->data + buf->length, (size_t)needed + 1, format,
              args);
    va_end(args);
    buf->length += (size_t)needed;
}

CppBuf *cpp_out(Codegen *gen) {
    return &gen->buffers[gen->buffer_depth];
}

void cpp_emit(Codegen *gen, const char *format, ...) {
    char stack[2048];
    va_list args;
    int needed;
    va_start(args, format);
    needed = vsnprintf(stack, sizeof stack, format, args);
    va_end(args);
    if (needed < 0) return;
    if ((size_t)needed < sizeof stack) {
        cpp_buf_putn(cpp_out(gen), stack, (size_t)needed);
        return;
    }
    {
        char *heap = (char *)malloc((size_t)needed + 1);
        if (heap == NULL) {
            fputs("freya: error[E1008]: out of memory\n", stderr);
            exit(2);
        }
        va_start(args, format);
        vsnprintf(heap, (size_t)needed + 1, format, args);
        va_end(args);
        cpp_buf_putn(cpp_out(gen), heap, (size_t)needed);
        free(heap);
    }
}

/* One indented line. The builder owns indentation: lowering
   code states what the line is, never how deep it sits. */
static void cpp_vline(Codegen *gen, const char *format,
                      va_list args) {
    char stack[2048];
    va_list measure;
    int needed;
    int i;
    for (i = 0; i < gen->indent; i++) {
        cpp_buf_puts(cpp_out(gen), "    ");
    }
    va_copy(measure, args);
    needed = vsnprintf(stack, sizeof stack, format, measure);
    va_end(measure);
    if (needed >= 0 && (size_t)needed < sizeof stack) {
        vsnprintf(stack, sizeof stack, format, args);
        cpp_buf_putn(cpp_out(gen), stack, (size_t)needed);
    } else if (needed >= 0) {
        char *heap = (char *)malloc((size_t)needed + 1);
        if (heap == NULL) {
            fputs("freya: error[E1008]: out of memory\n", stderr);
            exit(2);
        }
        vsnprintf(heap, (size_t)needed + 1, format, args);
        cpp_buf_putn(cpp_out(gen), heap, (size_t)needed);
        free(heap);
    }
    cpp_buf_puts(cpp_out(gen), "\n");
}

void cpp_line(Codegen *gen, const char *format, ...) {
    va_list args;
    va_start(args, format);
    cpp_vline(gen, format, args);
    va_end(args);
}

void cpp_blank_line(Codegen *gen) {
    cpp_buf_puts(cpp_out(gen), "\n");
}

void cpp_comment(Codegen *gen, const char *format, ...) {
    va_list args;
    int i;
    int saved = gen->indent;
    for (i = 0; i < gen->indent; i++) {
        cpp_buf_puts(cpp_out(gen), "    ");
    }
    cpp_buf_puts(cpp_out(gen), "// ");
    gen->indent = 0;
    va_start(args, format);
    cpp_vline(gen, format, args);
    va_end(args);
    gen->indent = saved;
}

/* Block emission: the builder pairs every opening header with
   its closing brace and owns the indent change, so a lowering
   family cannot drift the indentation of what follows. */
void cpp_block_begin(Codegen *gen, const char *format, ...) {
    va_list args;
    va_start(args, format);
    cpp_vline(gen, format, args);
    va_end(args);
    gen->indent++;
}

void cpp_block_end(Codegen *gen) {
    gen->indent--;
    cpp_line(gen, "}");
}

void cpp_block_end_with(Codegen *gen, const char *format, ...) {
    va_list args;
    gen->indent--;
    va_start(args, format);
    cpp_vline(gen, format, args);
    va_end(args);
}

void cpp_block_reopen(Codegen *gen, const char *format, ...) {
    va_list args;
    gen->indent--;
    va_start(args, format);
    cpp_vline(gen, format, args);
    va_end(args);
    gen->indent++;
}

/* Typed statement nodes. Lowering families state the node
   they mean; the builder owns the punctuation, so a return,
   a declaration, or an assignment cannot drift in spelling
   between families. cpp_line remains for genuinely
   unstructured lines (declarations with attributes, switch
   labels, multi-part headers). */
void cpp_return(Codegen *gen, const char *expr) {
    if (expr == NULL) {
        cpp_line(gen, "return;");
    } else {
        cpp_line(gen, "return %s;", expr);
    }
}

void cpp_expr_stmt(Codegen *gen, const char *expr) {
    cpp_line(gen, "%s;", expr);
}

void cpp_decl(Codegen *gen, const char *type, const char *name,
              const char *init) {
    if (init == NULL) {
        cpp_line(gen, "%s %s;", type, name);
    } else {
        cpp_line(gen, "%s %s = %s;", type, name, init);
    }
}

void cpp_assign(Codegen *gen, const char *lhs, const char *rhs) {
    cpp_line(gen, "%s = %s;", lhs, rhs);
}

void cpp_break_stmt(Codegen *gen) {
    cpp_line(gen, "break;");
}

void cpp_continue_stmt(Codegen *gen) {
    cpp_line(gen, "continue;");
}

void cpp_if_return(Codegen *gen, const char *cond,
                   const char *expr) {
    if (expr == NULL) {
        cpp_line(gen, "if (%s) return;", cond);
    } else {
        cpp_line(gen, "if (%s) return %s;", cond, expr);
    }
}

void cpp_returnf(Codegen *gen, const char *format, ...) {
    va_list args;
    va_start(args, format);
    cpp_return(gen, cpp_vformat(gen, format, args));
    va_end(args);
}

void cpp_expr_stmtf(Codegen *gen, const char *format, ...) {
    va_list args;
    va_start(args, format);
    cpp_expr_stmt(gen, cpp_vformat(gen, format, args));
    va_end(args);
}

void cpp_assignf(Codegen *gen, const char *lhs,
                 const char *format, ...) {
    va_list args;
    va_start(args, format);
    cpp_assign(gen, lhs, cpp_vformat(gen, format, args));
    va_end(args);
}

void cpp_decl_value(Codegen *gen, const char *type,
                    const char *name) {
    cpp_line(gen, "%s %s{};", type, name);
}

void cpp_case_return(Codegen *gen, const char *label,
                     const char *expr) {
    cpp_line(gen, "case %s: return %s;", label, expr);
}

void cpp_default_return(Codegen *gen, const char *expr) {
    cpp_line(gen, "default: return %s;", expr);
}

void cpp_default_break(Codegen *gen) {
    cpp_line(gen, "default: break;");
}

void cpp_push_buffer(Codegen *gen) {
    gen->buffer_depth++;
    cpp_buf_init(cpp_out(gen));
}

char *cpp_pop_buffer(Codegen *gen) {
    CppBuf *buf = cpp_out(gen);
    char *text = buf->data == NULL
                     ? freya_arena_strdup(gen->arena, "")
                     : freya_arena_strndup(gen->arena, buf->data,
                                           buf->length);
    cpp_buf_free(buf);
    gen->buffer_depth--;
    return text;
}

static char *cpp_vformat(Codegen *gen, const char *format,
                         va_list args) {
    char stack[2048];
    va_list measure;
    int needed;
    va_copy(measure, args);
    needed = vsnprintf(stack, sizeof stack, format, measure);
    va_end(measure);
    if (needed < 0) return freya_arena_strdup(gen->arena, "");
    if ((size_t)needed < sizeof stack) {
        vsnprintf(stack, sizeof stack, format, args);
        return freya_arena_strndup(gen->arena, stack, (size_t)needed);
    }
    {
        char *heap = (char *)malloc((size_t)needed + 1);
        char *copy;
        if (heap == NULL) {
            fputs("freya: error[E1008]: out of memory\n", stderr);
            exit(2);
        }
        vsnprintf(heap, (size_t)needed + 1, format, args);
        copy = freya_arena_strndup(gen->arena, heap, (size_t)needed);
        free(heap);
        return copy;
    }
}

char *cpp_format(Codegen *gen, const char *format, ...) {
    va_list args;
    char *result;
    va_start(args, format);
    result = cpp_vformat(gen, format, args);
    va_end(args);
    return result;
}

void cpp_error(Codegen *gen, FreyaSpan span, FreyaDiagCode code,
               const char *format, ...) {
    char stack[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(stack, sizeof stack, format, args);
    va_end(args);
    gen->diags->current_file = gen->current_file;
    freya_diag_add(gen->arena, gen->diags, span, code, "%s", stack);
    gen->failed = 1;
}

/* A C++ string literal for arbitrary bytes. Non-ASCII bytes are
   hex-escaped so the generated file is plain ASCII and compiles
   identically under MSVC code pages. */
char *cpp_escape_string(Codegen *gen, const char *bytes,
                        size_t length) {
    CppBuf buf;
    size_t i;
    char *result;
    cpp_buf_init(&buf);
    cpp_buf_puts(&buf, "\"");
    for (i = 0; i < length; i++) {
        char escaped[5];
        size_t count = freya_escape_byte(
            (unsigned char)bytes[i], 1, escaped);
        cpp_buf_putn(&buf, escaped, count);
        /* A hex escape would swallow a following hex digit;
           close and reopen the literal instead. */
        if (count == 4 && i + 1 < length &&
            isxdigit((unsigned char)bytes[i + 1])) {
            cpp_buf_puts(&buf, "\" \"");
        }
    }
    cpp_buf_puts(&buf, "\"");
    result = freya_arena_strndup(gen->arena, buf.data, buf.length);
    cpp_buf_free(&buf);
    return result;
}

char *cpp_span(Codegen *gen, FreyaSpan span) {
    const char *file = gen->current_file != NULL
                           ? gen->current_file
                           : gen->entry_path;
    if (file == NULL) file = "";
    return cpp_format(gen, "frt::Span{%s, %zu, %zu, %zu}",
                      cpp_escape_string(gen, file, strlen(file)),
                      span.line, span.column, span.length);
}

char *cpp_temp(Codegen *gen, const char *prefix) {
    return cpp_format(gen, "%s_%d", prefix, gen->temp_counter++);
}

