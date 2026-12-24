#ifndef FREYA_BUILD_INTERNAL_H
#define FREYA_BUILD_INTERNAL_H

#include "freya/build_graph.h"

#include <stdarg.h>
#include <stddef.h>

#include "core/name_index.h"

/* Build graph implementation, split by responsibility:
     build_graph.c   graph construction and validation
     render_cmake.c  CMake backend renderer
     render_bazel.c  Bazel backend renderer
   Renderers read the graph only; they share the structured
   text builder below and never emit through ad-hoc string
   concatenation, so quoting and layout stay in one place. */

typedef struct {
    char *data;
    size_t length;
    size_t capacity;
    int failed;
} BuildBuf;

void build_buf_init(BuildBuf *buf);
void build_buf_free(BuildBuf *buf);
void build_buf_puts(BuildBuf *buf, const char *text);
void build_buf_printf(BuildBuf *buf, const char *format, ...);
/* Emits one line: the formatted text plus a newline. */
void build_buf_line(BuildBuf *buf, const char *format, ...);
/* Emits a double-quoted, escaped string literal (the quoting
   CMake and Bazel share: backslash and quote escaped). */
void build_buf_quoted(BuildBuf *buf, const char *text);
/* Takes the buffer contents as a malloc-owned string, or
   NULL when any emission failed. Frees the buffer. */
char *build_buf_take(BuildBuf *buf);

/* Substitutes custom-action argv placeholders (@root@,
   @out@, @target@, @inputN@, @outputN@) with one
   backend's spellings. Input and output replacements are
   prefix + declared path + suffix. Malloc-owned. */
char *build_substitute_placeholders(
    const FreyaBuildTarget *target, const char *token,
    const char *root, const char *out,
    const char *input_prefix, const char *input_suffix,
    const char *output_prefix, const char *output_suffix,
    const char *const *input_prefixes);

char *freya_build_render_cmake(const FreyaBuildGraph *graph);
char *freya_build_render_bazel(const FreyaBuildGraph *graph);

#endif
