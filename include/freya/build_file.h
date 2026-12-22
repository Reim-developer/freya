#ifndef FREYA_BUILD_FILE_H
#define FREYA_BUILD_FILE_H

#include <stddef.h>

#include "freya/build_graph.h"
#include "freya/core.h"
#include "freya/cpp_codegen.h"

/* The declared graph a build.frey file returns, and its
   sandboxed analysis.
 *
 * A build file imports only std/build and declares targets
 * through the builder it is handed; analysis runs that
 * declaration in the embedding sandbox (capability mask
 * granting nothing, an instruction budget, and a memory
 * cap), so the returned graph is a pure function of the
 * build file text. Execution is a separate phase: the
 * CMake and Bazel renderers read the same declared graph
 * through the intermediate FreyaBuildGraph, and the
 * native executor (written in Freya, std/build_executor)
 * executes its action graph with explicit argv and no
 * shell.
 *
 * Every path in the graph is relative to the directory
 * holding the build file (the project root), normalized,
 * and may not escape it. Nothing is globbed and no
 * environment variable is read during analysis: an input
 * that is not declared, or discovered from a declared
 * entry module's imports, is not an input.
 *
 * Ownership: every string is malloc-owned by the graph;
 * release with freya_declared_graph_free. */

typedef enum {
    FREYA_DECLARED_BINARY,
    FREYA_DECLARED_LIBRARY,
    FREYA_DECLARED_CUSTOM
} FreyaDeclaredKind;

typedef struct {
    char *name;
    FreyaDeclaredKind kind;
    /* Entry .frey module, root-relative. NULL for custom. */
    char *entry;
    /* Names of other declared targets (labels normalized
       to the target name during analysis). */
    FreyaBuildStringList deps;
    /* Extra declared input files (binary/library). */
    FreyaBuildStringList srcs;
    /* Custom actions only: explicit argv (never a shell),
       "NAME=value" environment entries, declared inputs,
       and declared outputs, all root-relative except argv
       and env. */
    FreyaBuildStringList argv;
    FreyaBuildStringList env;
    FreyaBuildStringList inputs;
    FreyaBuildStringList outputs;
    /* Effective profile: the target override when set,
       else the graph profile. */
    FreyaBuildProfile profile;
    int profile_explicit;
    /* Transitive .frey module files the entry imports,
       discovered by loading the entry program: root-
       relative for project files, absolute for std
       modules. Filled by freya_declared_graph_prepare. */
    FreyaBuildStringList module_files;
} FreyaDeclaredTarget;

typedef struct {
    /* Directory holding the build file, as written on the
       command line ("." when the build file is in the
       working directory). */
    char *root;
    /* The build file path as given. */
    char *build_file;
    /* Package name from freya.toml when present, else the
       first binary target name, else "app". */
    char *project_name;
    FreyaBuildBackend backend;
    FreyaBuildProfile profile;
    FreyaDeclaredTarget *targets;
    size_t target_count;
    size_t target_capacity;
    /* Files every code generation action reads besides the
       module files: the build file itself and, when
       present, freya.toml and freya.lock. */
    FreyaBuildStringList common_inputs;
} FreyaDeclaredGraph;

/* Analyzes a build file in the sandbox and validates the
   declared graph: unique target names, dependencies that
   exist and do not cycle, root-relative declared paths
   with no glob characters, custom actions with argv and
   outputs, and a known backend and profile. Returns 0 on
   success, 1 on a diagnostic (appended to diags), and 2
   when the build file cannot be read. The graph is safe
   to free on every return. */
int freya_analyze_build_file(FreyaArena *arena, const char *path,
                             FreyaDeclaredGraph *graph_out,
                             FreyaDiagList *diags);

/* Prepares a validated graph for execution: loads every
   binary/library entry program (a binary must declare
   main, a library must not need one), records its
   transitive module files, checks declared inputs exist,
   enforces strict dependencies (importing another
   target's entry or declared srcs without naming it in
   deps is an error), and checks freya.toml dependencies
   are vendored (freya.lock present). Returns 0 on
   success and 1 on a diagnostic. */
int freya_declared_graph_prepare(FreyaArena *arena,
                                 FreyaDeclaredGraph *graph,
                                 FreyaDiagList *diags);

/* Generates the merged C++ project for a prepared graph:
   one generated project per Freya target under
   gen/<target>/, described by one intermediate
   FreyaBuildGraph (runtime and module targets prefixed
   per declared target, one shared support archive,
   declared dependencies as ordering edges, custom
   actions as custom targets), rendered for the selected
   backend. The native backend writes no build file; the
   executor consumes the same graph. Release the result
   with freya_cpp_project_free. Returns 1 on success. */
int freya_generate_declared_project(
    FreyaArena *arena, const FreyaDeclaredGraph *graph,
    FreyaBuildBackend backend, FreyaDiagList *diags,
    FreyaCppProject *out);

const FreyaDeclaredTarget *freya_declared_graph_find(
    const FreyaDeclaredGraph *graph, const char *name);

/* Appends a copy of value to a string list. Returns 1 on
   success, 0 on allocation failure. Shared with the CLI
   and the native executor host. */
int freya_declared_list_add(FreyaBuildStringList *list,
                            const char *value);

void freya_declared_graph_free(FreyaDeclaredGraph *graph);

#endif
