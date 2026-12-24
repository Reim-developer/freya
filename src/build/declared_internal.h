#ifndef FREYA_BUILD_DECLARED_INTERNAL_H
#define FREYA_BUILD_DECLARED_INTERNAL_H

#include "freya/build_file.h"
#include "freya/bytecode.h"
#include "freya/deps_file.h"
#include "freya/value.h"

#include <stddef.h>

#include "core/name_index.h"

/* Shared declared-data helpers, split by responsibility:
     sandbox.c        sandboxed declaration analysis
     build_file.c     build.frey graph extraction
     deps_file.c      deps.frey manifest extraction
     build_validate.c path, label, target, and cycle
                      validation
     build_prepare.c  entry programs and strict deps */

char *freya_declared_copy_string(const char *text);
char *freya_declared_copy_range(const char *text, size_t length);
void freya_declared_oom(void);
void freya_declared_list_add_or_oom(FreyaBuildStringList *list,
                                    const char *value);
int freya_declared_list_contains(
    const FreyaBuildStringList *list, const char *value);
void freya_declared_list_free(FreyaBuildStringList *list);
void freya_declared_list_sort_unique(FreyaBuildStringList *list);
FreyaDeclaredTarget *freya_declared_graph_add_target(
    FreyaDeclaredGraph *graph);
void freya_declared_diag(FreyaArena *arena, FreyaDiagList *diags,
                         const char *file, FreyaDiagCode code,
                         const char *format, ...);
char *freya_declared_validate_path(FreyaArena *arena,
                                   FreyaDiagList *diags,
                                   const char *file,
                                   const char *what,
                                   const char *path);
int freya_declared_valid_name(const char *name);
int freya_declared_validate_target(
    FreyaArena *arena, FreyaDiagList *diags, const char *file,
    FreyaDeclaredTarget *target,
    FreyaBuildProfile graph_profile);
int freya_declared_validate_modules(
    FreyaArena *arena, FreyaDiagList *diags, const char *file,
    const FreyaDeclaredGraph *graph);
int freya_declared_check_cycles(FreyaArena *arena,
                                FreyaDiagList *diags,
                                const char *file,
                                const FreyaDeclaredGraph *graph);
int freya_declared_file_exists(const char *path);
char *freya_declared_join_root(const char *root,
                               const char *path);
/* Sandboxed declaration analysis (sandbox.c): loads the
   entry file under the import policy, refuses host and
   extern declarations, checks and compiles it, seeds the
   declarator value through seed, and calls the entry
   function with no capabilities. Returns 0 with the
   result value and compiled program owned by the caller
   (release both), 1 on a diagnostic, 2 when the file
   cannot be read. */
typedef FreyaValue (*FreyaDeclaredSeed)(
    const FreyaIrStructDecl *declarator_decl);
int freya_declared_run_sandbox(
    FreyaArena *arena, const char *path,
    const char *allowed_std_module, const char *file_kind,
    const char *entry_name, const char *entry_signature,
    const char *declarator_suffix, FreyaDeclaredSeed seed,
    FreyaDiagList *diags, FreyaValue *result_out,
    FreyaCompiledProgram **compiled_out);
int freya_declared_name_has_suffix(const char *name,
                                   const char *suffix);
const FreyaValue *freya_declared_struct_field(
    const FreyaValue *value, const char *field);
const char *freya_declared_value_string(
    const FreyaValue *value);

#endif
