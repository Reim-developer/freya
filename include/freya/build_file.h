#ifndef FREYA_BUILD_FILE_H
#define FREYA_BUILD_FILE_H

#include <stddef.h>

#include "freya/core.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The declared graph a build.frey file returns, and its sandboxed
   analysis. A build file imports only std::build and declares the
   module tree (crates and modules) and test targets through the
   builder it is handed. Analysis runs in the embedding sandbox (no
   capabilities, an instruction budget, a memory cap), so the graph is
   a pure function of the build file text. Every path is relative to
   the build file directory, normalized, and may not escape it. Nothing
   is globbed and no environment variable is read. Ownership: every
   string is malloc-owned by the graph; release with
   freya_declared_graph_free. */

typedef struct {
    char **items;
    size_t count;
    size_t capacity;
} FreyaBuildStringList;

/* One declared test target: an entry module whose test
   blocks freya test runs. freya build checks the entry
   in test mode and builds no artifact for it. */
typedef struct {
    char *name;
    /* Entry .frey module, root-relative. */
    char *entry;
} FreyaDeclaredTarget;

typedef struct {
    /* Directory holding the build file, as written on the
       command line ("." when the build file is in the
       working directory). */
    char *root;
    /* The build file path as given. */
    char *build_file;
    FreyaDeclaredTarget *targets;
    size_t target_count;
    size_t target_capacity;
    /* The declared module tree: one entry per crate or
       module, "public\t<path>\t<file>..." or
       "mod\t<path>\t<file>...", paths crate-qualified,
       files root-relative, one tab-separated file per
       file of the module. Empty when the build file
       declares no tree. */
    FreyaBuildStringList modules;
    /* Dependency names deps.frey declares, in declaration
       order; empty without a deps file. Preparation
       requires freya.lock to cover each and the
       FreyaPackages store to hold each installed one. */
    FreyaBuildStringList package_dependencies;
} FreyaDeclaredGraph;

/* Analyzes a build file in the sandbox and validates the
   declared graph: unique target names, root-relative
   declared paths with no glob characters, and a valid
   module tree. Returns 0 on success, 1 on a diagnostic
   (appended to diags), and 2 when the build file cannot
   be read. The graph is safe to free on every return. */
int freya_analyze_build_file(FreyaArena *arena, const char *path,
                             FreyaDeclaredGraph *graph_out,
                             FreyaDiagList *diags);

/* Prepares a validated graph: loads every test entry
   program and checks it with its test blocks, and checks
   deps.frey dependencies are locked and installed.
   Returns 0 on success and 1 on a diagnostic. */
int freya_declared_graph_prepare(FreyaArena *arena,
                                 FreyaDeclaredGraph *graph,
                                 FreyaDiagList *diags);

/* Keeps one selected target, removing the rest. Returns
   0 on success and 1 with a diagnostic for an unknown
   target. */
int freya_declared_graph_retain(FreyaArena *arena,
                                FreyaDeclaredGraph *graph,
                                const char *selected,
                                FreyaDiagList *diags);

/* Appends a zeroed target and returns it. */
FreyaDeclaredTarget *freya_declared_graph_add_target(
    FreyaDeclaredGraph *graph);

const FreyaDeclaredTarget *freya_declared_graph_find(
    const FreyaDeclaredGraph *graph, const char *name);

/* Appends a copy of value to a string list. Returns 1 on
   success, 0 on allocation failure. */
int freya_declared_list_add(FreyaBuildStringList *list,
                            const char *value);

int freya_declared_list_contains(
    const FreyaBuildStringList *list, const char *value);

void freya_declared_graph_free(FreyaDeclaredGraph *graph);

#ifdef __cplusplus
}
#endif

#endif
