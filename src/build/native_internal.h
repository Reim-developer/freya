#ifndef FREYA_BUILD_NATIVE_INTERNAL_H
#define FREYA_BUILD_NATIVE_INTERNAL_H

#include <stddef.h>

#include "freya/build_file.h"

/* Native executor host, split by responsibility:
     native_manifest.c  manifest serialization: the
                        prepared declared graph and the
                        generated C++ graph as one
                        tab-separated, percent-escaped
                        string for std/build_executor
     native_host.c      dumb host primitives (hash, file
                        IO, directories, parallel argv
                        batches) and the entry point
   No freshness or scheduling decision lives here; the
   executor is Freya code. */

/* ---- Small dynamic string ---- */

typedef struct {
    char *data;
    size_t length;
    size_t capacity;
} FreyaNativeText;

void freya_native_text_putn(FreyaNativeText *text, const char *value,
                      size_t length);
void freya_native_text_puts(FreyaNativeText *text, const char *value);
char *freya_native_copy_string(const char *value);
char *freya_native_join_path(const char *left, const char *right);
void freya_native_manifest_field(FreyaNativeText *manifest, const char *value,
                           int first);
void freya_native_manifest_line_end(FreyaNativeText *manifest);
char *freya_native_build_manifest(FreyaArena *arena,
                            const FreyaDeclaredGraph *graph,
                            const char *out_dir,
                            FreyaNativeBuildOptions options,
                            const char *toolchain,
                            FreyaDiagList *diags);

#endif
