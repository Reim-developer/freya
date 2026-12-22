#ifndef FREYA_BUILD_NATIVE_INTERNAL_H
#define FREYA_BUILD_NATIVE_INTERNAL_H

#include <stddef.h>

#include "freya/build_file.h"
#include "freya/value.h"

/* Native executor host, split by responsibility:
     native_manifest.c  manifest serialization: the
                        prepared declared graph and the
                        generated C++ graph as one
                        tab-separated, percent-escaped
                        string for std/build_executor
     native_host.c      dumb host primitives (hash, file
                        IO, directories) and the entry
                        point
     native_batch.c     the parallel argv batch primitive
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

/* native_host.c: the string argument of a host primitive,
   or "" when the argument is not a string. */
const char *freya_native_arg_string(const FreyaValue *args,
                                    size_t at);

/* native_batch.c: the build_host_run_batch host function. */
int freya_native_host_run_batch(void *userdata,
                               const FreyaValue *args,
                               size_t argc, FreyaValue *result,
                               char *error,
                               size_t error_capacity);

#endif
