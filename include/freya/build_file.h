#ifndef FREYA_BUILD_FILE_H
#define FREYA_BUILD_FILE_H

#include <stddef.h>

#include "freya/build_graph.h"
#include "freya/core.h"
#include "freya/cpp_codegen.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The declared graph a build.frey file returns, and its
   sandboxed analysis.
 *
 * A build file imports only std::build and declares targets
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
    /* A native test target: an entry module whose test
       blocks freya test runs. freya build checks the entry
       in test mode and builds no artifact for it, like
       cargo build skipping test targets. */
    FREYA_DECLARED_TEST,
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
    /* Extra declared input files (binary/library/test). */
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
    /* Package name from deps.frey when present, else the
       first binary target name. */
    char *project_name;
    FreyaBuildBackend backend;
    FreyaBuildProfile profile;
    /* Comprehensive build.frey configuration. Empty or
       NULL selects the documented default; CLI options
       override for one invocation. */
    char *toolchain;
    char *cxx;
    char *ar;
    char *target_triple;
    char *sysroot;
    int jobs;
    char *cache_dir;
    int hermetic;
    /* Remote action cache, explicit opt-in only: the base
       URL of an HTTP content-addressed cache (NULL when
       no remote cache is declared) and the name of the
       environment variable holding the bearer token to
       send (NULL when the cache needs no credential). The
       token value itself is never declared in the graph,
       never enters an action key, and is read from the
       named variable at fetch/store time only. */
    char *remote_cache_url;
    char *remote_cache_auth_env;
    /* Remote execution worker, explicit opt-in only:
       the host:port address of a worker started with
       "freya build-worker --listen <address>" (NULL when
       no worker is declared) and the name of the
       environment variable holding the shared token to
       present (NULL when the worker needs none). There
       is no discovery: an address that is not declared
       here or on the command line is never contacted.
       The token value itself is never declared in the
       graph, never enters an action key, and is read
       from the named variable at dispatch time only. */
    char *remote_worker_address;
    char *remote_worker_auth_env;
    int daemon;
    char *async_runtime;
    FreyaDeclaredTarget *targets;
    size_t target_count;
    /* The declared module tree: one entry per crate or
       module, "public\t<path>\t<file>..." or
       "mod\t<path>\t<file>...", paths crate-qualified,
       files root-relative, one tab-separated file per
       file of the module. Empty when the build file
       declares no tree. */
    FreyaBuildStringList modules;
    size_t target_capacity;
    /* Files every code generation action reads besides the
       module files: the build file itself and, when
       present, deps.frey and freya.lock. */
    FreyaBuildStringList common_inputs;
    /* Dependency names deps.frey declares, in declaration
       order; empty without a deps file. Preparation
       requires freya.lock to cover each and the
       FreyaPackages store to hold each installed one. */
    FreyaBuildStringList package_dependencies;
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
   binary/library/test entry program (a binary must declare
   main, a library must not need one, a test entry is
   checked with its test blocks), records its
   transitive module files, checks declared inputs exist,
   enforces strict dependencies (importing another
   target's entry or declared srcs without naming it in
   deps is an error), and checks deps.frey dependencies
   are locked and installed. Returns 0 on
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
   backend. custom_root_prefix is the relative path from
   the generated project directory back to the project
   root, used to name custom inputs and outputs. The native backend writes no build file; the
   executor consumes the same graph. Release the result
   with freya_cpp_project_free. Returns 1 on success. */
int freya_generate_declared_project(
    FreyaArena *arena, const FreyaDeclaredGraph *graph,
    FreyaBuildBackend backend, const char *custom_root_prefix,
    FreyaDiagList *diags, FreyaCppProject *out);

/* Keeps one selected target and its transitive
   dependencies (including custom actions producing its
   declared inputs), removing the rest. Returns 0 on
   success and 1 with a diagnostic for an unknown target. */
int freya_declared_graph_retain(FreyaArena *arena,
                                FreyaDeclaredGraph *graph,
                                const char *selected,
                                FreyaDiagList *diags);

/* Native executor options. Every field is explicit: the
   toolchain programs and cross settings come from the CLI,
   never from the environment. NULL cxx/ar select the
   documented platform defaults for the toolchain kind
   ("gnu" or "msvc"; NULL toolchain selects msvc on
   Windows and gnu elsewhere). freya_executable names the
   running freya binary for code generation actions. */
typedef struct {
    int jobs;
    int explain;
    const char *toolchain;
    const char *cxx;
    const char *ar;
    const char *target_triple;
    const char *sysroot;
    const char *cache_dir;
    /* Hermetic execution: every action runs in a staging
       sandbox holding only its declared inputs, with a
       scrubbed deterministic environment; see the build
       system guide. The declared graph default is on. */
    int hermetic;
    /* Remote action cache base URL and bearer-token
       environment variable name; NULL disables each. */
    const char *remote_cache_url;
    const char *remote_cache_auth_env;
    /* Remote execution worker address (host:port) and
       shared-token environment variable name; NULL
       disables each. Hermetic actions dispatch to the
       worker; any worker failure is a diagnostic naming
       the worker and a local execution. */
    const char *remote_worker_address;
    const char *remote_worker_auth_env;
    const char *freya_executable;
} FreyaNativeBuildOptions;

/* Validates a remote cache declaration: an https base
   URL, or http only to a loopback host, with a host, no
   userinfo, no whitespace or control bytes, and, when
   an auth environment variable is named, a valid
   variable name and a URL to send it to. Plaintext
   http beyond loopback is refused with or without a
   token, so entries and the bearer token never cross
   a network unencrypted. Returns 1 when valid; on
   failure returns 0 and
   writes a diagnostic naming the defect into error.
   Shared by build.frey analysis and the CLI so both
   surfaces reject the same declarations. */
int freya_remote_cache_validate(const char *url,
                                const char *auth_env,
                                char *error,
                                size_t error_capacity);

/* Validates a remote execution worker declaration: a
   host:port address (an IPv6 literal in brackets), a
   port in 1..65535, no scheme, userinfo, path, query,
   whitespace, or control bytes, and, when an auth
   environment variable is named, a valid variable name
   and an address to present it to. Returns 1 when
   valid; on failure returns 0 and writes a diagnostic
   naming the defect into error. Shared by build.frey
   analysis and the CLI so both surfaces reject the
   same declarations. */
int freya_remote_worker_validate(const char *address,
                                 const char *auth_env,
                                 char *error,
                                 size_t error_capacity);

/* Runs the remote execution worker command:
   "freya build-worker --listen <address>
   [--auth-env <name>]". The worker serves one hermetic
   action at a time in a staging sandbox and returns
   only the declared outputs. Returns a process status. */
int freya_build_worker_command(int argc, char **argv);

/* Executes a prepared declared graph with the native
   executor. The executor logic is written in Freya
   (std/build_executor) and invoked here; this host only
   serializes the declared and generated graphs into a
   manifest and supplies sandbox/process/hash/filesystem
   primitives through declared host functions. Returns a
   process status: 0 on success, 1 on a build failure,
   2 on a host or toolchain error. */
int freya_build_native(FreyaArena *arena,
                       const FreyaDeclaredGraph *graph,
                       const char *out_dir,
                       FreyaNativeBuildOptions options,
                       FreyaDiagList *diags);

/* Appends a zeroed target and returns it. Shared with
   the CLI, which synthesizes a one-target graph for the
   single-entry native form. */
FreyaDeclaredTarget *freya_declared_graph_add_target(
    FreyaDeclaredGraph *graph);

const FreyaDeclaredTarget *freya_declared_graph_find(
    const FreyaDeclaredGraph *graph, const char *name);

/* Appends a copy of value to a string list. Returns 1 on
   success, 0 on allocation failure. Shared with the CLI
   and the native executor host. */
int freya_declared_list_add(FreyaBuildStringList *list,
                            const char *value);

int freya_declared_list_contains(
    const FreyaBuildStringList *list, const char *value);

void freya_declared_graph_free(FreyaDeclaredGraph *graph);

/* Deep-copies a declared graph: every string and list is
   duplicated, so the copy can be overridden, retained, and
   freed independently of the source. The build daemon
   caches one prepared graph and builds each request from a
   clone. Allocation failure is fatal, as elsewhere in
   graph construction. */
void freya_declared_graph_clone(const FreyaDeclaredGraph *source,
                                FreyaDeclaredGraph *target);

/* Content fingerprint of every file analysis and
   preparation read for this graph: the build file,
   deps.frey, freya.lock, and freya.toml (present or not),
   common inputs, declared module files, entry modules,
   declared sources and custom inputs, transitive module
   files, and installed dependency directories. Each input
   contributes its path, kind, and SHA-256; the result is
   one SHA-256 hex string, malloc-owned. The daemon serves
   a cached graph only while its fingerprint is unchanged,
   so editing any input re-analyzes. */
char *freya_declared_graph_fingerprint(
    const FreyaDeclaredGraph *graph);

/* Path helpers shared by the build CLI and the native
   executor host (build_path.c). Join inserts one '/'
   separator unless the left side already ends with a
   separator; malloc-owned, NULL on allocation failure.
   Make-directories creates every component of a directory
   path; make-parent-directories creates the parent chain
   of a file path. Both return 1 on success (an existing
   directory counts), 0 on failure. */
char *freya_build_join_path(const char *left,
                            const char *right);
int freya_build_make_directories(const char *path);
int freya_build_make_parent_directories(const char *path);
const char *freya_build_profile_name(FreyaBuildProfile profile);

#ifdef __cplusplus
}
#endif

#endif
