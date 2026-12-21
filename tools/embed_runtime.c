/* Embeds build inputs into C headers.
 *
 * Default mode embeds the C++ runtime template headers:
 * each template under runtime/cpp/ becomes one entry in the
 * FREYA_CPP_TEMPLATES table, keyed by file name, so the
 * codegen driver emits exactly the templates a program
 * needs, in dependency order, into the generated translation
 * unit. The template headers remain the source of truth and
 * ship in the distribution archive. "#pragma once" and
 * includes of sibling templates are stripped: the generated
 * unit is one file, and the driver orders the templates
 * itself.
 *
 * With --binary, the single input is the bundled support
 * archive for generated C++ programs, embedded as chunked
 * string literals so `freya build --target cpp` can write
 * it beside the generated file and the user never locates a
 * distribution library path. The archive bytes are stored
 * zlib-compressed (the pinned zlib, never hand-rolled) and
 * inflated byte for byte when written, so carrying the
 * archive does not double the freya binary. The archive
 * itself is built by Bazel from the pinned ecosystem
 * dependencies; no dependency source is copied into this
 * repository.
 *
 * This is a C program, not a Python script, so building
 * Freya never requires a Python toolchain: rules_python
 * publishes no host runtime for every tier-2 platform (the
 * FreeBSD CI job failed toolchain resolution for the
 * previous py_binary), while a C compiler is already
 * required to build Freya itself. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zlib.h>

static void *xmalloc(size_t size) {
    void *memory = malloc(size == 0 ? 1 : size);
    if (memory == NULL) {
        fprintf(stderr, "embed_runtime: out of memory\n");
        exit(1);
    }
    return memory;
}

static void *xrealloc(void *memory, size_t size) {
    void *grown = realloc(memory, size == 0 ? 1 : size);
    if (grown == NULL) {
        fprintf(stderr, "embed_runtime: out of memory\n");
        exit(1);
    }
    return grown;
}

static char *read_file(const char *path, size_t *length_out) {
    FILE *file = fopen(path, "rb");
    char *text;
    size_t length = 0;
    size_t capacity = 65536;
    if (file == NULL) {
        fprintf(stderr, "embed_runtime: cannot open %s\n", path);
        exit(1);
    }
    text = (char *)xmalloc(capacity);
    for (;;) {
        size_t read;
        if (length + 1 >= capacity) {
            capacity *= 2;
            text = (char *)xrealloc(text, capacity);
        }
        read = fread(text + length, 1, capacity - length - 1,
                     file);
        length += read;
        if (read == 0) break;
    }
    fclose(file);
    text[length] = '\0';
    *length_out = length;
    return text;
}

static const char *base_name(const char *path) {
    const char *slash = strrchr(path, '/');
    const char *backslash = strrchr(path, '\\');
    const char *base = path;
    if (slash != NULL && slash + 1 > base) base = slash + 1;
    if (backslash != NULL && backslash + 1 > base) {
        base = backslash + 1;
    }
    return base;
}

/* One escaped template line, without its newline. */
typedef struct {
    char *text;
    size_t length;
} Line;

typedef struct {
    Line *lines;
    size_t count;
    size_t capacity;
} LineList;

static void line_list_push(LineList *list, char *text,
                           size_t length) {
    if (list->count == list->capacity) {
        list->capacity =
            list->capacity == 0 ? 256 : list->capacity * 2;
        list->lines = (Line *)xrealloc(
            list->lines, list->capacity * sizeof *list->lines);
    }
    list->lines[list->count].text = text;
    list->lines[list->count].length = length;
    list->count++;
}

static int line_is_stripped(const char *line, size_t length) {
    static const char pragma[] = "#pragma once";
    static const char include[] = "#include \"freya_cpp_";
    size_t start = 0;
    size_t end = length;
    while (start < end &&
           (line[start] == ' ' || line[start] == '\t')) {
        start++;
    }
    while (end > start &&
           (line[end - 1] == ' ' || line[end - 1] == '\t' ||
            line[end - 1] == '\r')) {
        end--;
    }
    if (end - start == sizeof pragma - 1 &&
        memcmp(line + start, pragma, sizeof pragma - 1) == 0) {
        return 1;
    }
    if (end - start >= sizeof include - 1 &&
        memcmp(line + start, include, sizeof include - 1) ==
            0) {
        return 1;
    }
    return 0;
}

static char *escape_line(const char *line, size_t length,
                         size_t *escaped_length) {
    char *escaped = (char *)xmalloc(length * 2 + 1);
    size_t i;
    size_t at = 0;
    for (i = 0; i < length; i++) {
        char c = line[i];
        if (c == '\\' || c == '"' || c == '\t') {
            escaped[at++] = '\\';
            escaped[at++] =
                c == '\\' ? '\\' : c == '"' ? '"' : 't';
        } else {
            escaped[at++] = c;
        }
    }
    escaped[at] = '\0';
    *escaped_length = at;
    return escaped;
}

/* Splits one template into its kept, escaped lines. A
   trailing carriage return is dropped, matching text-mode
   reading; the templates are LF files. */
static LineList template_lines(const char *path) {
    size_t length;
    char *text = read_file(path, &length);
    LineList list;
    size_t start = 0;
    memset(&list, 0, sizeof list);
    while (start < length) {
        size_t end = start;
        size_t line_length;
        while (end < length && text[end] != '\n') end++;
        line_length = end - start;
        if (line_length > 0 &&
            text[start + line_length - 1] == '\r') {
            line_length--;
        }
        if (!line_is_stripped(text + start, line_length)) {
            size_t escaped_length;
            char *escaped = escape_line(text + start,
                                        line_length,
                                        &escaped_length);
            line_list_push(&list, escaped, escaped_length);
        }
        start = end + 1;
    }
    free(text);
    return list;
}

/* Writes one archive byte as a C string-literal fragment.
   Printable ASCII stays literal except the quote, the
   backslash, "?", whose trigraph sequences some compilers
   still diagnose, and digits: a literal digit after an
   octal escape is MSVC warning C4125, fatal under /WX, so
   digits are escaped too and no literal digit ever follows
   an escape. Every other byte is a three-digit octal
   escape. */
static void write_binary_byte(FILE *out, unsigned char byte) {
    if (byte >= 32 && byte < 127 && byte != '"' &&
        byte != '\\' && byte != '?' &&
        !(byte >= '0' && byte <= '9')) {
        fputc(byte, out);
    } else {
        fprintf(out, "\\%03o", (unsigned int)byte);
    }
}

/* Embeds the bundled support archive, zlib-compressed, as
   chunked string literals with explicit lengths (the
   compressed bytes contain NULs, so strlen cannot measure a
   chunk). Chunks of 1024 bytes keep every literal far below
   compiler limits. FREYA_SUPPORT_BUNDLE_LENGTH is the
   archive length after inflation, which the writer checks
   exactly. */
static int embed_binary(const char *out_path,
                        const char *archive_path) {
    size_t length;
    size_t offset;
    char *bytes = read_file(archive_path, &length);
    uLongf compressed_length = compressBound((uLong)length);
    unsigned char *compressed =
        (unsigned char *)xmalloc((size_t)compressed_length);
    FILE *out;
    if (compress2(compressed, &compressed_length,
                  (const Bytef *)bytes, (uLong)length,
                  Z_BEST_COMPRESSION) != Z_OK) {
        fprintf(stderr,
                "embed_runtime: cannot compress %s\n",
                archive_path);
        free(compressed);
        free(bytes);
        return 1;
    }
    free(bytes);
    out = fopen(out_path, "wb");
    if (out == NULL) {
        fprintf(stderr, "embed_runtime: cannot write %s\n",
                out_path);
        free(compressed);
        return 1;
    }
    fprintf(out,
            "/* Generated by tools/embed_runtime.c from the\n"
            "   bundled support archive, zlib-compressed. */\n"
            "#ifndef FREYA_SUPPORT_BUNDLE_EMBED_H\n"
            "#define FREYA_SUPPORT_BUNDLE_EMBED_H\n\n"
            "static const char *const\n"
            "    FREYA_SUPPORT_BUNDLE_CHUNKS[] = {\n");
    for (offset = 0; offset < (size_t)compressed_length;
         offset += 1024) {
        size_t end = offset + 1024;
        size_t i;
        if (end > (size_t)compressed_length) {
            end = (size_t)compressed_length;
        }
        fputs("    \"", out);
        for (i = offset; i < end; i++) {
            write_binary_byte(out, compressed[i]);
        }
        fputs("\",\n", out);
    }
    if (compressed_length == 0) {
        fputs("    \"\",\n", out);
    }
    fprintf(out,
            "};\n\n"
            "static const unsigned long\n"
            "    FREYA_SUPPORT_BUNDLE_CHUNK_LENGTHS[] = {\n");
    for (offset = 0; offset < (size_t)compressed_length;
         offset += 1024) {
        size_t chunk = (size_t)compressed_length - offset;
        if (chunk > 1024) chunk = 1024;
        fprintf(out, "    %lu,\n", (unsigned long)chunk);
    }
    if (compressed_length == 0) {
        fputs("    0,\n", out);
    }
    fprintf(out,
            "};\n\n"
            "static const unsigned long\n"
            "    FREYA_SUPPORT_BUNDLE_CHUNK_COUNT =\n"
            "    sizeof FREYA_SUPPORT_BUNDLE_CHUNKS /\n"
            "        sizeof FREYA_SUPPORT_BUNDLE_CHUNKS[0];\n\n"
            "static const unsigned long\n"
            "    FREYA_SUPPORT_BUNDLE_LENGTH = %lu;\n\n"
            "#endif\n",
            (unsigned long)length);
    free(compressed);
    if (fclose(out) != 0) {
        fprintf(stderr, "embed_runtime: cannot write %s\n",
                out_path);
        return 1;
    }
    return 0;
}

int main(int argc, char **argv) {
    FILE *out;
    int index;
    if (argc >= 2 && strcmp(argv[1], "--binary") == 0) {
        if (argc != 4) {
            fprintf(stderr,
                    "usage: embed_runtime --binary <out.h> "
                    "<archive>\n");
            return 2;
        }
        return embed_binary(argv[2], argv[3]);
    }
    if (argc < 3) {
        fprintf(stderr,
                "usage: embed_runtime <out.h> "
                "<template.hpp>...\n");
        return 2;
    }
    out = fopen(argv[1], "wb");
    if (out == NULL) {
        fprintf(stderr, "embed_runtime: cannot write %s\n",
                argv[1]);
        return 1;
    }
    fprintf(out, "/* Generated by tools/embed_runtime.c from\n"
                 "   the runtime template headers in\n"
                 "   runtime/cpp/. */\n"
                 "#ifndef FREYA_RUNTIME_EMBED_H\n"
                 "#define FREYA_RUNTIME_EMBED_H\n\n");
    for (index = 0; index + 2 < argc; index++) {
        LineList lines = template_lines(argv[index + 2]);
        size_t i;
        size_t chunk_size = 0;
        int chunk_open = 0;
        fprintf(out,
                "static const char *const "
                "FREYA_CPP_TEMPLATE_%d_CHUNKS[] = {\n",
                index);
        /* Chunked so no single string literal approaches
           the 4095-character limit ISO C requires compilers
           to support; MSVC also caps literals well below a
           template header size. */
        for (i = 0; i < lines.count; i++) {
            if (chunk_open &&
                chunk_size + lines.lines[i].length > 3000) {
                fprintf(out, "    ,\n");
                chunk_open = 0;
                chunk_size = 0;
            }
            chunk_open = 1;
            fprintf(out, "    \"%s\\n\"\n",
                    lines.lines[i].text);
            chunk_size += lines.lines[i].length + 2;
            free(lines.lines[i].text);
        }
        if (chunk_open) {
            fprintf(out, "    ,\n");
        }
        fprintf(out, "};\n\n");
        free(lines.lines);
    }
    fprintf(out,
            "typedef struct {\n"
            "    const char *name;\n"
            "    const char *const *chunks;\n"
            "    unsigned long chunk_count;\n"
            "} FreyaCppTemplate;\n\n"
            "static const FreyaCppTemplate "
            "FREYA_CPP_TEMPLATES[] = {\n");
    for (index = 0; index + 2 < argc; index++) {
        fprintf(out,
                "    {\"%s\", FREYA_CPP_TEMPLATE_%d_CHUNKS,\n"
                "     sizeof FREYA_CPP_TEMPLATE_%d_CHUNKS /\n"
                "         sizeof "
                "FREYA_CPP_TEMPLATE_%d_CHUNKS[0]},\n",
                base_name(argv[index + 2]), index, index, index);
    }
    fprintf(out,
            "};\n\n"
            "static const unsigned long "
            "FREYA_CPP_TEMPLATE_COUNT =\n"
            "    sizeof FREYA_CPP_TEMPLATES / "
            "sizeof FREYA_CPP_TEMPLATES[0];\n\n"
            "#endif\n");
    if (fclose(out) != 0) {
        fprintf(stderr, "embed_runtime: cannot write %s\n",
                argv[1]);
        return 1;
    }
    return 0;
}
