#ifndef FREYA_BUILD_DECLARED_INTERNAL_H
#define FREYA_BUILD_DECLARED_INTERNAL_H

#include "freya/build_file.h"

#include <stddef.h>

/* Shared declared-graph helpers, split by responsibility:
     build_file.c     sandboxed analysis and extraction
     build_validate.c path, label, target, and cycle
                      validation plus manifest reads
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
                         const char *file, const char *format,
                         ...);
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
char *freya_declared_manifest_name(const char *root);
int freya_declared_manifest_has_deps(const char *root);

#endif
