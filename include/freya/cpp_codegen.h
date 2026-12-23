#ifndef FREYA_CPP_CODEGEN_H
#define FREYA_CPP_CODEGEN_H

#include <stddef.h>

#include "freya/core.h"
#include "freya/ast.h"
#include "freya/build_graph.h"

/* Generates C++20 from a type-checked program, in two forms.
   The project form (freya_generate_cpp_project, the CLI
   default) writes a multi-file project described by the
   intermediate build graph (freya/build_graph.h): a runtime
   library target, one translation unit per Freya module, a
   helpers unit, and a main unit, rendered for an explicitly
   selected backend (CMake by default, Bazel on request).
   The single-file form below is the explicit embedding
   surface: one self-contained translation unit with the
   runtime template headers (runtime/cpp/ in the repository)
   the program needs embedded in dependency order, compiling
   with a system C++20 compiler and no Freya library.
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

/* One file of a generated project: a path relative to the
   project root and its full text. Both are malloc-owned by
   the project. */
typedef struct {
    char *path;
    char *content;
} FreyaCppProjectFile;

/* A generated project: every text file to write, the build
   graph describing it (the same graph the backend file was
   rendered from), and whether the caller must also write
   the bundled support archive at the graph's imported
   location. Release with freya_cpp_project_free. */
typedef struct {
    FreyaCppProjectFile *files;
    size_t file_count;
    FreyaBuildGraph graph;
    int uses_support_bundle;
} FreyaCppProject;

typedef enum {
    FREYA_CPP_PROJECT_BINARY,
    /* Static library: roots are the entry module's public
       functions, no main is required or generated. */
    FREYA_CPP_PROJECT_LIBRARY
} FreyaCppProjectKind;

typedef struct {
    /* Explicit backend selection; never inferred. The
       native backend writes no build file: the executor
       consumes the graph and the generated sources. */
    FreyaBuildBackend backend;
    FreyaBuildProfile profile;
    /* Executable and project name; NULL derives it from the
       entry file stem. */
    const char *project_name;
    FreyaCppProjectKind kind;
} FreyaCppProjectOptions;

/* Generates the project form. Returns 1 and fills *out on
   success; returns 0 and appends diagnostics on failure.
   Generation consumes the program, exactly like the
   single-file form. */
int freya_generate_cpp_project(FreyaArena *arena,
                               FreyaProgram *program,
                               const char *entry_path,
                               FreyaCppProjectOptions options,
                               FreyaDiagList *diags,
                               FreyaCppProject *out);

void freya_cpp_project_free(FreyaCppProject *project);

#endif
