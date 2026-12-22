#ifndef FREYA_BUILD_GRAPH_H
#define FREYA_BUILD_GRAPH_H

#include <stddef.h>

/* The intermediate target graph for generated C++ projects.
 *
 * Code generation produces this graph, never a build file
 * directly. A backend renderer reads the graph and writes
 * the build description for one build system: CMake (the
 * default) and Bazel renderers ship today, selected
 * explicitly by the caller, and the native Freya executor
 * (build.frey, std/build_executor) consumes the same
 * declared graph as an action graph.
 * The graph therefore carries no CMake or Bazel semantics:
 * targets name their sources by module, their dependencies
 * on other graph targets, compile definitions, include
 * directories, abstract link libraries ("threads" and "dl"
 * are the platform runtimes every generated program needs;
 * each renderer maps them to its own spelling), Windows
 * link libraries, whether the bundled support archive is
 * required, and the archive file names per platform family.
 *
 * Ownership: every string in the graph is malloc-owned by
 * the graph. Build one with freya_build_graph_init and
 * freya_build_graph_add_target, fill targets through
 * freya_build_target_add, and release everything with
 * freya_build_graph_free. Renderers return malloc-owned
 * text the caller frees. */

typedef enum {
    FREYA_BUILD_PROFILE_DEBUG,
    FREYA_BUILD_PROFILE_RELEASE
} FreyaBuildProfile;

/* The build system a graph is built with. Selection is
   always explicit (a CLI flag or a build.frey field);
   nothing is inferred from the environment.
   FREYA_BUILD_BACKEND_NATIVE is the Freya executor: it
   has no build file to render, so rendering it returns
   NULL and the executor consumes the graph directly. */
typedef enum {
    FREYA_BUILD_BACKEND_CMAKE,
    FREYA_BUILD_BACKEND_BAZEL,
    FREYA_BUILD_BACKEND_NATIVE
} FreyaBuildBackend;

/* Target kinds. A runtime library is the generated C++
   runtime (reactor, scheduler wait, blocking pool) compiled
   once. A module library is one Freya module's translation
   unit, so touching one module recompiles one object. The
   executable owns the entry wrapper and generated helpers.
   An imported archive is the bundled support archive the
   caller writes beside the generated project. */
typedef enum {
    FREYA_BUILD_TARGET_RUNTIME_LIBRARY,
    FREYA_BUILD_TARGET_MODULE_LIBRARY,
    FREYA_BUILD_TARGET_EXECUTABLE,
    FREYA_BUILD_TARGET_IMPORTED_ARCHIVE,
    /* A declared freya_library: one static archive with
       every generated unit, no main. */
    FREYA_BUILD_TARGET_STATIC_LIBRARY,
    /* A declared custom action: explicit argv, declared
       inputs and outputs, declared environment. */
    FREYA_BUILD_TARGET_CUSTOM_ACTION
} FreyaBuildTargetKind;

/* The string-list fields of a target, for
   freya_build_target_add. */
typedef enum {
    FREYA_BUILD_FIELD_SOURCE,
    FREYA_BUILD_FIELD_HEADER,
    FREYA_BUILD_FIELD_DEPENDENCY,
    FREYA_BUILD_FIELD_COMPILE_DEFINITION,
    FREYA_BUILD_FIELD_INCLUDE_DIRECTORY,
    FREYA_BUILD_FIELD_LINK_LIBRARY,
    FREYA_BUILD_FIELD_WINDOWS_LINK_LIBRARY,
    /* Ordering without linking: declared dependencies
       between Freya targets, whose modules code
       generation already includes. */
    FREYA_BUILD_FIELD_ORDER_DEPENDENCY,
    FREYA_BUILD_FIELD_ARGV,
    FREYA_BUILD_FIELD_ENV,
    FREYA_BUILD_FIELD_INPUT,
    FREYA_BUILD_FIELD_OUTPUT
} FreyaBuildField;

typedef struct {
    char **items;
    size_t count;
    size_t capacity;
} FreyaBuildStringList;

typedef struct {
    char *name;
    FreyaBuildTargetKind kind;
    FreyaBuildStringList sources;
    FreyaBuildStringList headers;
    /* Names of other targets in the same graph. */
    FreyaBuildStringList dependencies;
    FreyaBuildStringList compile_definitions;
    FreyaBuildStringList include_directories;
    /* Abstract link libraries: "threads" and "dl" name the
       platform runtimes; any other name is passed through as
       a plain library name. */
    FreyaBuildStringList link_libraries;
    /* Libraries linked only on Windows (ws2_32 and friends
       for the support archive). */
    FreyaBuildStringList windows_link_libraries;
    /* Module libraries only: the .frey module this target
       was generated from, for diagnostics and for the
       future executor's action naming. NULL otherwise. */
    char *module_source;
    /* Imported archives only: the archive path relative to
       the project root, per platform family. NULL
       otherwise. */
    char *imported_location;
    char *imported_location_windows;
    /* A header this target precompiles for itself and its
       consumers where the backend supports sharing one
       precompiled header. NULL for none. */
    char *precompile_header;
    FreyaBuildStringList order_dependencies;
    /* Custom actions only. */
    FreyaBuildStringList argv;
    FreyaBuildStringList env;
    FreyaBuildStringList inputs;
    FreyaBuildStringList outputs;
    /* Custom actions only: relative path from the
       generated project directory back to the project
       root ("../" for the default build directory, ""
       when they coincide), so a renderer can name the
       declared root-relative inputs and outputs from
       where the generated project actually sits. */
    char *custom_root_prefix;
    /* Effective profile and whether it was declared on
       the target rather than inherited from the graph. */
    FreyaBuildProfile profile;
    int profile_explicit;
} FreyaBuildTarget;

typedef struct {
    char *project_name;
    /* The entry .frey module the project was generated
       from. */
    char *entry_module;
    FreyaBuildProfile profile;
    /* Set exactly when a reachable primitive needs the
       bundled support archive; the graph then contains an
       imported-archive target for it. */
    int uses_support_bundle;
    FreyaBuildTarget *targets;
    size_t target_count;
    size_t target_capacity;
} FreyaBuildGraph;

/* Initializes an empty graph. project_name and entry_module
   are copied. Returns 1 on success, 0 on allocation
   failure (the graph is left zeroed and safe to free). */
int freya_build_graph_init(FreyaBuildGraph *graph,
                           const char *project_name,
                           const char *entry_module,
                           FreyaBuildProfile profile);

/* Appends a target and returns it, or NULL on allocation
   failure. The returned pointer is invalidated by the next
   add_target call. */
FreyaBuildTarget *freya_build_graph_add_target(
    FreyaBuildGraph *graph, const char *name,
    FreyaBuildTargetKind kind);

/* Appends a copy of value to one string-list field of a
   target. Returns 1 on success, 0 on allocation failure. */
int freya_build_target_add(FreyaBuildTarget *target,
                           FreyaBuildField field,
                           const char *value);

/* Sets one owned string field of a target (module_source,
   imported_location, imported_location_windows, or
   precompile_header) by offset-free selector: pass the
   address of the field. Returns 1 on success. */
int freya_build_target_set(char **field, const char *value);

/* Looks a target up by name; NULL when absent. */
const FreyaBuildTarget *freya_build_graph_find(
    const FreyaBuildGraph *graph, const char *name);

/* Checks the graph invariants every backend relies on:
   unique target names, every dependency naming a target in
   the graph, at least one buildable target, imported
   archives carrying both locations, custom actions
   carrying argv and outputs, and the support-bundle flag
   agreeing with the imported-archive targets present.
   Returns 1 when valid; on failure returns 0 and, when
   error_out is not NULL, stores a malloc-owned message. */
int freya_build_graph_validate(const FreyaBuildGraph *graph,
                               char **error_out);

/* Renders the graph for one backend. Returns malloc-owned
   build-file text (CMakeLists.txt for CMake, BUILD.bazel
   for Bazel), or NULL when the graph is invalid or the
   backend has no renderer yet (native). */
char *freya_build_graph_render(const FreyaBuildGraph *graph,
                               FreyaBuildBackend backend);

/* The build file name a backend's rendering is written to,
   or NULL for a backend with no renderer. */
const char *freya_build_backend_filename(
    FreyaBuildBackend backend);

/* Releases every allocation the graph owns and zeroes it. */
void freya_build_graph_free(FreyaBuildGraph *graph);

#endif
