#ifndef FREYA_CPP_CODEGEN_H
#define FREYA_CPP_CODEGEN_H

#include <stddef.h>

#include "freya/core.h"
#include "freya/ast.h"

/* Generates a self-contained C++20 translation unit from a
   type-checked program. The runtime template headers (runtime/
   cpp/ in the repository) the program needs are embedded into
   the output in dependency order, so the generated file
   compiles with a system C++20 compiler and no Freya library.
   A program that reaches the std/crypto hash functions,
   std/tcp sockets, or std/https requests additionally links
   the bundled support archive: the same mbedTLS, nghttp2,
   zlib, brotli, and LibTomCrypt engine the VM runs, embedded
   in this library at build time so the caller writes it
   beside the generated file and the user never locates a
   distribution library path. Generation consumes the program
   (monomorphization rewrites it), exactly like bytecode
   compilation. entry_path names the entry module in the
   generated file header. */

/* One generated program. source is malloc-owned; the caller
   frees it. uses_support_bundle is set exactly when the
   program reaches a primitive the support archive provides,
   so the caller knows to write the archive beside the
   generated file; a program that reaches none of them needs
   no archive and must not be given one implicitly. */
typedef struct {
    char *source;
    int uses_support_bundle;
} FreyaCppOutput;

/* Returns 1 and fills *out on success; returns 0 and appends
   diagnostics naming each unsupported construct on failure. */
int freya_generate_cpp_output(FreyaArena *arena,
                              FreyaProgram *program,
                              const char *entry_path,
                              FreyaDiagList *diags,
                              FreyaCppOutput *out);

/* Source-only form of freya_generate_cpp_output. Returns a
   malloc-owned source string on success, NULL on failure. */
char *freya_generate_cpp(FreyaArena *arena, FreyaProgram *program,
                         const char *entry_path, FreyaDiagList *diags);

/* The support archive file name for this platform:
   "libfreya_cpp_support_bundle.a", or
   "freya_cpp_support_bundle.lib" on Windows. The generated
   file header names both spellings with their compile
   commands. */
const char *freya_cpp_support_bundle_filename(void);

/* The embedded support archive length in bytes. */
size_t freya_cpp_support_bundle_length(void);

/* Copies the embedded support archive into destination,
   which must hold freya_cpp_support_bundle_length() bytes.
   Returns 1 on success, 0 when destination is NULL or
   capacity is too small. */
int freya_cpp_support_bundle_copy(unsigned char *destination,
                                  size_t capacity);

/* Writes the embedded support archive to path, replacing any
   existing file. Returns 1 on success, 0 on a write error;
   a partial file may remain after an error. */
int freya_cpp_support_bundle_write(const char *path);

#endif
