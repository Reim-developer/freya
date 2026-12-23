#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <direct.h>
#include <io.h>
#include <process.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "cli_internal.h"
#include "freya/build_file.h"
#include "freya/build_graph.h"
#include "freya/cpp_codegen.h"

/* The freya build command, in two explicit forms.
 *
 * The build.frey form (freya build [target]) analyzes the
 * declared graph in the sandbox and builds it with the
 * selected backend: CMake and Bazel render the merged
 * intermediate graph and run only under --configure or
 * --build; the native backend executes the action graph
 * with the Freya executor. The C++ form
 * (freya build --target cpp <file.frey>) generates one
 * entry module's project, or executes it natively when
 * the native backend is selected without --generate-only.
 * Backend, profile, output, toolchain, and jobs are all
 * explicit options; nothing is inferred from the
 * environment. */

#include "build_cli_internal.h"
#include "build_daemon_internal.h"

char *freya_build_cli_copy_cli_string(const char *text) {
    char *copy = (char *)malloc(strlen(text) + 1);
    if (copy == NULL) {
        fputs("freya: error[E1008]: out of memory\n", stderr);
        exit(2);
    }
    strcpy(copy, text);
    return copy;
}

char *freya_build_cli_copy_cli_range(const char *text, size_t length) {
    char *copy = (char *)malloc(length + 1);
    if (copy == NULL) {
        fputs("freya: error[E1008]: out of memory\n", stderr);
        exit(2);
    }
    memcpy(copy, text, length);
    copy[length] = '\0';
    return copy;
}

/* Relative path from one directory to another, with a
   trailing slash, or "" when they coincide. NULL when no
   relative path exists (different Windows drives). */
static char *relative_prefix(const char *from_dir,
                             const char *to_dir) {
    char *from_abs = freya_build_cli_absolute_path(from_dir);
    char *to_abs = freya_build_cli_absolute_path(to_dir);
    char *from_parts[512];
    char *to_parts[512];
    size_t from_count = 0;
    size_t to_count = 0;
    size_t common = 0;
    size_t i;
    char *result;
    size_t length = 1;
    char *cursor;
    if ((from_abs[1] == ':') != (to_abs[1] == ':') ||
        (from_abs[1] == ':' &&
         from_abs[0] != to_abs[0])) {
        free(from_abs);
        free(to_abs);
        return NULL;
    }
    cursor = from_abs[1] == ':' ? from_abs + 2 : from_abs;
    while (*cursor != '\0' && from_count < 512) {
        char *slash = cursor;
        while (*slash != '\0' && *slash != '/') slash++;
        if (slash > cursor) {
            from_parts[from_count++] = freya_build_cli_copy_cli_range(
                cursor, (size_t)(slash - cursor));
        }
        cursor = *slash == '\0' ? slash : slash + 1;
    }
    cursor = to_abs[1] == ':' ? to_abs + 2 : to_abs;
    while (*cursor != '\0' && to_count < 512) {
        char *slash = cursor;
        while (*slash != '\0' && *slash != '/') slash++;
        if (slash > cursor) {
            to_parts[to_count++] = freya_build_cli_copy_cli_range(
                cursor, (size_t)(slash - cursor));
        }
        cursor = *slash == '\0' ? slash : slash + 1;
    }
    while (common < from_count && common < to_count &&
           strcmp(from_parts[common], to_parts[common]) == 0) {
        common++;
    }
    for (i = common; i < from_count; i++) length += 3;
    for (i = common; i < to_count; i++) {
        length += strlen(to_parts[i]) + 1;
    }
    result = (char *)malloc(length + 1);
    if (result == NULL) {
        fputs("freya: error[E1008]: out of memory\n", stderr);
        exit(2);
    }
    result[0] = '\0';
    for (i = common; i < from_count; i++) {
        strcat(result, "../");
    }
    for (i = common; i < to_count; i++) {
        strcat(result, to_parts[i]);
        strcat(result, "/");
    }
    for (i = 0; i < from_count; i++) free(from_parts[i]);
    for (i = 0; i < to_count; i++) free(to_parts[i]);
    free(from_abs);
    free(to_abs);
    return result;
}

/* Copies one file byte for byte, writing only when the
   destination differs. Used to place declared custom
   inputs inside a generated Bazel workspace, which cannot
   reference files outside itself. */
static int copy_file_if_changed(const char *source,
                                const char *destination) {
    FILE *in = fopen(source, "rb");
    unsigned char *data = NULL;
    size_t length = 0;
    size_t capacity = 0;
    int ok;
    FreyaBuildCliStamp previous =
        freya_build_cli_capture_generated_stamp(destination);
    if (in == NULL) return 0;
    for (;;) {
        size_t read;
        if (length + 65536 > capacity) {
            capacity = capacity == 0 ? 131072 : capacity * 2;
            data = (unsigned char *)realloc(data, capacity);
            if (data == NULL) {
                fclose(in);
                return 0;
            }
        }
        read = fread(data + length, 1, 65536, in);
        length += read;
        if (read < 65536) break;
    }
    fclose(in);
    {
        FILE *existing = fopen(destination, "rb");
        int identical = 0;
        if (existing != NULL) {
            unsigned char *old =
                (unsigned char *)malloc(length + 1);
            if (old != NULL) {
                size_t read = fread(old, 1, length + 1, existing);
                identical = read == length &&
                            memcmp(old, data, length) == 0;
                free(old);
            }
            fclose(existing);
        }
        if (identical) {
            free(data);
            return 1;
        }
    }
    if (!freya_build_make_parent_directories(destination)) {
        free(data);
        return 0;
    }
    {
        FILE *out = fopen(destination, "wb");
        if (out == NULL) {
            free(data);
            return 0;
        }
        ok = length == 0 ||
             fwrite(data, 1, length, out) == length;
        ok = fclose(out) == 0 && ok;
    }
    free(data);
    return ok && freya_build_cli_stamp_generated_file(destination, previous);
}

static const char *backend_name(FreyaBuildBackend backend) {
    switch (backend) {
    case FREYA_BUILD_BACKEND_BAZEL:
        return "bazel";
    case FREYA_BUILD_BACKEND_NATIVE:
        return "native";
    case FREYA_BUILD_BACKEND_CMAKE:
    default:
        return "cmake";
    }
}

static const char *declared_kind_name(FreyaDeclaredKind kind) {
    switch (kind) {
    case FREYA_DECLARED_LIBRARY:
        return "freya_library";
    case FREYA_DECLARED_CUSTOM:
        return "custom_action";
    case FREYA_DECLARED_TEST:
        return "freya_test";
    case FREYA_DECLARED_BINARY:
    default:
        return "freya_binary";
    }
}

/* Analyzes the build file, printing the diagnostic the
   command has always printed. Returns 0 with the graph
   owned by the caller, or the process status to return. */
static int analyze_declared(const FreyaBuildCliOptions *options,
                            FreyaArena *arena,
                            FreyaDeclaredGraph *graph) {
    const char *build_file =
        options->file == NULL ? "build.frey" : options->file;
    FreyaDiagList diags;
    int status;
    freya_diag_init(&diags);
    status = freya_analyze_build_file(arena, build_file, graph,
                                      &diags);
    if (status == 2) {
        if (options->file == NULL) {
            fprintf(stderr,
                    "freya build: error[E1102]: build.frey is required; add "
                    "one declaring the project targets (freya "
                    "new scaffolds the standard project), "
                    "or name another build file with --file\n");
        } else {
            fprintf(stderr,
                    "freya build: error[E1102]: cannot read '%s'\n",
                    build_file);
        }
        freya_declared_graph_free(graph);
        return 2;
    }
    if (status != 0) {
        freya_diag_print(&diags, build_file, stderr);
        freya_declared_graph_free(graph);
        return 1;
    }
    return 0;
}

static int build_declared_with_graph(
    const FreyaBuildCliOptions *options, FreyaArena *arena,
    FreyaDeclaredGraph graph, int prepared);

/* The local build: analyze, then build from the graph. */
static int build_declared_local(
    const FreyaBuildCliOptions *options) {
    FreyaArena *arena = freya_arena_new();
    FreyaDeclaredGraph graph;
    int status = analyze_declared(options, arena, &graph);
    if (status != 0) {
        freya_arena_free(arena);
        return status;
    }
    return build_declared_with_graph(options, arena, graph, 0);
}

/* The daemon-served build: reuse the cached prepared graph
   while every input it was prepared from still hashes the
   same, otherwise analyze and prepare again and cache the
   result. A graph that no longer declares daemon mode (and
   was not forced with --daemon) is answered with the
   disabled status: the client builds locally and this
   daemon shuts down. */
static int build_declared_serving(
    const FreyaBuildCliOptions *options) {
    const char *build_file =
        options->file == NULL ? "build.frey" : options->file;
    FreyaDaemonPaths paths;
    FreyaArena *arena = freya_arena_new();
    FreyaDeclaredGraph graph;
    FreyaDiagList diags;
    int prepared = 0;
    int status;
    if (!freya_daemon_paths_for_build_file(build_file,
                                           &paths)) {
        freya_arena_free(arena);
        fputs("freya: error[E1008]: out of memory\n", stderr);
        return 2;
    }
    if (freya_daemon_cache_lookup(paths.build_file, &graph)) {
        prepared = 1;
    } else {
        status = analyze_declared(options, arena, &graph);
        if (status != 0) {
            freya_daemon_paths_free(&paths);
            freya_arena_free(arena);
            return status;
        }
        /* Normalize to absolute paths: the cached graph must
           mean the same project whatever directory a later
           client invokes from. */
        free(graph.root);
        free(graph.build_file);
        graph.root =
            freya_build_cli_copy_cli_string(paths.root);
        graph.build_file = freya_build_cli_copy_cli_string(
            paths.build_file);
    }
    if (!graph.daemon && options->daemon_mode != 1) {
        freya_declared_graph_free(&graph);
        freya_daemon_paths_free(&paths);
        freya_arena_free(arena);
        return FREYA_DAEMON_DISABLED_STATUS;
    }
    if (!prepared) {
        freya_diag_init(&diags);
        if (freya_declared_graph_prepare(arena, &graph,
                                         &diags) != 0) {
            freya_diag_print(&diags, build_file, stderr);
            freya_declared_graph_free(&graph);
            freya_daemon_paths_free(&paths);
            freya_arena_free(arena);
            return 1;
        }
        freya_daemon_cache_store(paths.build_file, &graph);
        prepared = 1;
    }
    freya_daemon_paths_free(&paths);
    return build_declared_with_graph(options, arena, graph,
                                     prepared);
}

/* The build.frey form entry point: route through the
   daemon when it is forced, when one is already running
   for the project, or when build.frey declares it;
   otherwise build locally from the one analysis that
   decided. */
int freya_build_cli_build_declared(
    const FreyaBuildCliOptions *options) {
    const char *build_file =
        options->file == NULL ? "build.frey" : options->file;
    FreyaDaemonPaths paths;
    FreyaArena *arena;
    FreyaDeclaredGraph graph;
    int status;
    FILE *state_file;
    int daemon_present;
    if (freya_daemon_serving()) {
        return build_declared_serving(options);
    }
    if (options->daemon_mode == -1) {
        return build_declared_local(options);
    }
    if (options->daemon_mode == 1) {
        status = freya_daemon_route_build(options);
        return status == FREYA_DAEMON_DISABLED_STATUS
                   ? build_declared_local(options)
                   : status;
    }
    if (!freya_daemon_paths_for_build_file(build_file,
                                           &paths)) {
        fputs("freya: error[E1008]: out of memory\n", stderr);
        return 2;
    }
    state_file = fopen(paths.state_path, "rb");
    daemon_present = state_file != NULL ||
                     freya_daemon_lock_is_held(&paths);
    if (state_file != NULL) fclose(state_file);
    freya_daemon_paths_free(&paths);
    if (daemon_present) {
        status = freya_daemon_route_build(options);
        return status == FREYA_DAEMON_DISABLED_STATUS
                   ? build_declared_local(options)
                   : status;
    }
    arena = freya_arena_new();
    status = analyze_declared(options, arena, &graph);
    if (status != 0) {
        freya_arena_free(arena);
        return status;
    }
    if (graph.daemon) {
        freya_declared_graph_free(&graph);
        freya_arena_free(arena);
        status = freya_daemon_route_build(options);
        return status == FREYA_DAEMON_DISABLED_STATUS
                   ? build_declared_local(options)
                   : status;
    }
    return build_declared_with_graph(options, arena, graph, 0);
}

/* Builds from an analyzed graph, preparing it first when
   the caller has not: apply explicit CLI overrides, then
   build with the selected backend. CMake and Bazel render
   the merged graph and run only under --configure/--build;
   native executes the action graph. Takes ownership of the
   graph and the arena. */
static int build_declared_with_graph(
    const FreyaBuildCliOptions *options, FreyaArena *arena,
    FreyaDeclaredGraph graph, int prepared) {
    const char *build_file =
        options->file == NULL ? "build.frey" : options->file;
    FreyaDiagList diags;
    FreyaCppProject project;
    char *owned_out_dir = NULL;
    const char *out_dir = options->out_dir;
    int status;
    size_t i;
    freya_diag_init(&diags);
    if (options->backend_set) graph.backend = options->backend;
    if (options->profile_set) {
        graph.profile = options->profile;
        for (i = 0; i < graph.target_count; i++) {
            graph.targets[i].profile = options->profile;
            graph.targets[i].profile_explicit = 1;
        }
    }
    if (!prepared &&
        freya_declared_graph_prepare(arena, &graph, &diags) !=
            0) {
        freya_diag_print(&diags, build_file, stderr);
        freya_declared_graph_free(&graph);
        freya_arena_free(arena);
        return 1;
    }
    if (options->selected != NULL) {
        /* Selecting a test target to build is a category
           error with a named remedy, never an empty build
           that looks like success. */
        const FreyaDeclaredTarget *selected_target = NULL;
        for (i = 0; i < graph.target_count; i++) {
            if (strcmp(graph.targets[i].name,
                       options->selected) == 0) {
                selected_target = &graph.targets[i];
            }
        }
        if (selected_target != NULL &&
            selected_target->kind == FREYA_DECLARED_TEST) {
            fprintf(stderr,
                    "freya build: '%s' is a test target; "
                    "it builds no artifact, run it with "
                    "freya test\n",
                    options->selected);
            freya_declared_graph_free(&graph);
            freya_arena_free(arena);
            return 2;
        }
    } else {
        /* A graph declaring only test targets builds
           nothing; preparation already checked every test
           entry, so say so and succeed instead of
           rendering an empty project. */
        int buildable = 0;
        for (i = 0; i < graph.target_count; i++) {
            if (graph.targets[i].kind !=
                FREYA_DECLARED_TEST) {
                buildable = 1;
            }
        }
        if (!buildable) {
            printf("freya build: only test targets are "
                   "declared; nothing to build, run them "
                   "with freya test\n");
            freya_declared_graph_free(&graph);
            freya_arena_free(arena);
            return 0;
        }
    }
    if (options->selected != NULL &&
        freya_declared_graph_retain(arena, &graph,
                                    options->selected,
                                    &diags) != 0) {
        freya_diag_print(&diags, build_file, stderr);
        freya_declared_graph_free(&graph);
        freya_arena_free(arena);
        return 1;
    }
    if (out_dir == NULL) {
        owned_out_dir = freya_build_join_path(
            strcmp(graph.root, ".") == 0 ? "." : graph.root,
            "build");
        if (owned_out_dir == NULL) {
            fputs("freya: error[E1008]: out of memory\n", stderr);
            freya_declared_graph_free(&graph);
            freya_arena_free(arena);
            return 2;
        }
        out_dir = owned_out_dir;
    }
    if (graph.backend != FREYA_BUILD_BACKEND_NATIVE &&
        (options->toolchain != NULL || options->cxx != NULL ||
         options->ar != NULL ||
         options->target_triple != NULL ||
         options->sysroot != NULL)) {
        fprintf(stderr,
                "freya build: error[E1101]: toolchain options need the "
                "native backend; the %s backend selects its "
                "toolchain itself\n",
                backend_name(graph.backend));
        free(owned_out_dir);
        freya_declared_graph_free(&graph);
        freya_arena_free(arena);
        return 2;
    }
    if (graph.backend == FREYA_BUILD_BACKEND_NATIVE &&
        (options->configure || options->build ||
         options->generator != NULL)) {
        fputs("freya build: error[E1105]: the native backend builds "
              "directly; --configure, --build, and "
              "--generator belong to the cmake and bazel "
              "backends\n",
              stderr);
        free(owned_out_dir);
        freya_declared_graph_free(&graph);
        freya_arena_free(arena);
        return 2;
    }
    if (graph.backend != FREYA_BUILD_BACKEND_NATIVE &&
        (options->remote_cache_url != NULL ||
         options->remote_cache_auth_env != NULL ||
         options->remote_worker_address != NULL ||
         options->remote_worker_auth_env != NULL ||
         options->remote_worker_off ||
         options->hermetic != 0 ||
         graph.remote_cache_url != NULL ||
         graph.remote_worker_address != NULL)) {
        fprintf(stderr,
                "freya build: error[E1101]: hermetic execution, the "
                "remote cache, and the remote worker "
                "belong to the native backend; the %s "
                "backend does not execute the action "
                "graph\n",
                backend_name(graph.backend));
        free(owned_out_dir);
        freya_declared_graph_free(&graph);
        freya_arena_free(arena);
        return 2;
    }
    if (graph.backend == FREYA_BUILD_BACKEND_BAZEL &&
        options->configure) {
        fputs("freya build: error[E1105]: bazel has no configure step; "
              "use --build to build the generated "
              "workspace\n",
              stderr);
        free(owned_out_dir);
        freya_declared_graph_free(&graph);
        freya_arena_free(arena);
        return 2;
    }
    if (options->generator != NULL &&
        graph.backend != FREYA_BUILD_BACKEND_CMAKE) {
        fputs("freya build: error[E1105]: --generator names a CMake "
              "generator and needs the cmake backend\n",
              stderr);
        free(owned_out_dir);
        freya_declared_graph_free(&graph);
        freya_arena_free(arena);
        return 2;
    }
    if (graph.backend != FREYA_BUILD_BACKEND_NATIVE &&
        options->cache_dir != NULL) {
        fprintf(stderr,
                "freya build: error[E1105]: --cache-dir needs the "
                "native backend; the %s backend manages "
                "its own cache\n",
                backend_name(graph.backend));
        free(owned_out_dir);
        freya_declared_graph_free(&graph);
        freya_arena_free(arena);
        return 2;
    }
    if (options->explain &&
        graph.backend != FREYA_BUILD_BACKEND_NATIVE) {
        printf("backend %s, profile %s, out-dir %s\n",
               backend_name(graph.backend),
               freya_build_profile_name(graph.profile), out_dir);
        for (i = 0; i < graph.target_count; i++) {
            const FreyaDeclaredTarget *target =
                &graph.targets[i];
            size_t j;
            printf("%s %s (%s profile)", target->name,
                   declared_kind_name(target->kind),
                   freya_build_profile_name(target->profile));
            if (target->entry != NULL) {
                printf(" entry %s", target->entry);
            }
            if (target->deps.count > 0) {
                printf(" deps");
                for (j = 0; j < target->deps.count; j++) {
                    printf(" :%s", target->deps.items[j]);
                }
            }
            printf("\n");
        }
        printf("would write %s/%s and generated sources "
               "under %s/gen/\n",
               out_dir,
               freya_build_backend_filename(graph.backend),
               out_dir);
        free(owned_out_dir);
        freya_declared_graph_free(&graph);
        freya_arena_free(arena);
        return 0;
    }
    if (graph.backend == FREYA_BUILD_BACKEND_NATIVE) {
        {
            FreyaNativeBuildOptions native_options;
            /* A --cache-dir on the command line is relative
               to the working directory; set_cache_dir in
               build.frey is relative to the project root.
               Absolutize the CLI spelling here so the
               manifest resolution cannot confuse the two. */
            char *cli_cache_dir =
                options->cache_dir == NULL
                    ? NULL
                    : freya_build_cli_absolute_path(
                          options->cache_dir);
            memset(&native_options, 0, sizeof native_options);
            /* build.frey config is the project default;
               CLI options override it for one invocation. */
            native_options.jobs =
                options->jobs != 4 || graph.jobs == 0
                    ? options->jobs
                    : graph.jobs;
            native_options.explain = options->explain;
            native_options.toolchain =
                options->toolchain != NULL
                    ? options->toolchain
                    : graph.toolchain;
            native_options.cxx = options->cxx != NULL
                                     ? options->cxx
                                     : graph.cxx;
            native_options.ar = options->ar != NULL
                                    ? options->ar
                                    : graph.ar;
            native_options.target_triple =
                options->target_triple != NULL
                    ? options->target_triple
                    : graph.target_triple;
            native_options.sysroot =
                options->sysroot != NULL ? options->sysroot
                                         : graph.sysroot;
            native_options.cache_dir =
                cli_cache_dir != NULL ? cli_cache_dir
                                      : graph.cache_dir;
            native_options.hermetic =
                options->hermetic != 0
                    ? options->hermetic > 0
                    : graph.hermetic;
            /* A CLI remote cache replaces the declared
               pair whole, credential included: an auth
               variable declared for one cache is never
               sent to another. */
            native_options.remote_cache_url =
                options->remote_cache_url != NULL
                    ? options->remote_cache_url
                    : graph.remote_cache_url;
            native_options.remote_cache_auth_env =
                options->remote_cache_url != NULL
                    ? options->remote_cache_auth_env
                    : (options->remote_cache_auth_env != NULL
                           ? options->remote_cache_auth_env
                           : graph.remote_cache_auth_env);
            /* A CLI remote worker replaces the declared
               pair whole, token included, for the same
               reason as the remote cache; --no-remote-
               worker disables the declaration. */
            native_options.remote_worker_address =
                options->remote_worker_off
                    ? NULL
                    : (options->remote_worker_address != NULL
                           ? options->remote_worker_address
                           : graph.remote_worker_address);
            native_options.remote_worker_auth_env =
                options->remote_worker_off
                    ? NULL
                    : (options->remote_worker_address != NULL
                           ? options->remote_worker_auth_env
                           : (options->remote_worker_auth_env !=
                                      NULL
                                  ? options
                                        ->remote_worker_auth_env
                                  : graph
                                        .remote_worker_auth_env));
            native_options.freya_executable =
                options->freya_executable;
            status = freya_build_native(arena, &graph, out_dir,
                                        native_options, &diags);
            if (freya_diag_has_errors(&diags)) {
                freya_diag_print(&diags, build_file, stderr);
            }
            free(cli_cache_dir);
        }
        free(owned_out_dir);
        freya_declared_graph_free(&graph);
        freya_arena_free(arena);
        return status;
    }
    {
        char *custom_prefix =
            graph.backend == FREYA_BUILD_BACKEND_CMAKE
                ? relative_prefix(out_dir, graph.root)
                : freya_build_cli_copy_cli_string("");
        int generated;
        if (custom_prefix == NULL) {
            fprintf(stderr,
                    "freya build: error[E1101]: output directory '%s' "
                    "and project root '%s' are on "
                    "different drives; custom actions "
                    "cannot name their inputs from the "
                    "generated project\n",
                    out_dir, graph.root);
            free(owned_out_dir);
            freya_declared_graph_free(&graph);
            freya_arena_free(arena);
            return 2;
        }
        generated = freya_generate_declared_project(
            arena, &graph, graph.backend, custom_prefix, &diags,
            &project);
        free(custom_prefix);
        if (!generated) {
            freya_diag_print(&diags, build_file, stderr);
            free(owned_out_dir);
            freya_declared_graph_free(&graph);
            freya_arena_free(arena);
            return 1;
        }
    }
    for (i = 0; i < project.file_count; i++) {
        char *file_path =
            freya_build_join_path(out_dir, project.files[i].path);
        if (file_path == NULL) {
            fputs("freya: error[E1008]: out of memory\n", stderr);
            freya_cpp_project_free(&project);
            free(owned_out_dir);
            freya_declared_graph_free(&graph);
            freya_arena_free(arena);
            return 2;
        }
        if (!freya_build_make_parent_directories(file_path) ||
            !freya_build_cli_write_text_file_if_changed(
                file_path, project.files[i].content)) {
            fprintf(stderr, "freya: error[E1105]: cannot write '%s'\n",
                    file_path);
            free(file_path);
            freya_cpp_project_free(&project);
            free(owned_out_dir);
            freya_declared_graph_free(&graph);
            freya_arena_free(arena);
            return 2;
        }
        free(file_path);
    }
    if (graph.backend == FREYA_BUILD_BACKEND_BAZEL) {
        /* A Bazel workspace cannot reference files outside
           itself: declared custom inputs that no action
           produces are copied into the generated workspace
           at their declared paths. */
        for (i = 0; i < graph.target_count; i++) {
            const FreyaDeclaredTarget *target =
                &graph.targets[i];
            size_t j;
            if (target->kind != FREYA_DECLARED_CUSTOM) {
                continue;
            }
            for (j = 0; j < target->inputs.count; j++) {
                const char *input = target->inputs.items[j];
                int produced = 0;
                size_t m;
                char *source;
                char *destination;
                for (m = 0; m < graph.target_count; m++) {
                    if (freya_declared_list_contains(
                            &graph.targets[m].outputs, input)) {
                        produced = 1;
                    }
                }
                if (produced) continue;
                source = freya_build_join_path(graph.root, input);
                destination = freya_build_join_path(out_dir, input);
                if (source == NULL || destination == NULL ||
                    !copy_file_if_changed(source, destination)) {
                    fprintf(stderr,
                            "freya: error[E1105]: cannot copy custom "
                            "input '%s' into '%s'\n",
                            input, out_dir);
                    free(source);
                    free(destination);
                    freya_cpp_project_free(&project);
                    free(owned_out_dir);
                    freya_declared_graph_free(&graph);
                    freya_arena_free(arena);
                    return 2;
                }
                free(source);
                free(destination);
            }
        }
    }
    if (project.uses_support_bundle) {
        const FreyaBuildTarget *support = freya_build_graph_find(
            &project.graph, "freya_cpp_support");
        const char *location = NULL;
        char *archive_path;
        if (support != NULL) {
#if defined(_WIN32)
            location = support->imported_location_windows;
#else
            location = support->imported_location;
#endif
        }
        archive_path =
            location == NULL ? NULL
                             : freya_build_join_path(out_dir, location);
        if (archive_path == NULL ||
            !freya_build_make_parent_directories(archive_path) ||
            !freya_build_cli_write_support_bundle_if_changed(archive_path)) {
            fprintf(stderr, "freya: error[E1105]: cannot write '%s'\n",
                    archive_path == NULL ? out_dir
                                         : archive_path);
            free(archive_path);
            freya_cpp_project_free(&project);
            free(owned_out_dir);
            freya_declared_graph_free(&graph);
            freya_arena_free(arena);
            return 2;
        }
        free(archive_path);
    }
    printf("wrote %s (%s backend, %s profile)\n", out_dir,
           backend_name(graph.backend),
           freya_build_profile_name(graph.profile));
    freya_cpp_project_free(&project);
    status = 0;
    if ((options->configure || options->build) &&
        graph.backend == FREYA_BUILD_BACKEND_CMAKE) {
        char *build_dir = freya_build_join_path(out_dir, "build");
        char *build_type = (char *)(graph.profile ==
                                            FREYA_BUILD_PROFILE_DEBUG
                                        ? "-DCMAKE_BUILD_TYPE=Debug"
                                        : "-DCMAKE_BUILD_TYPE=Release");
        char *config = (char *)(graph.profile ==
                                        FREYA_BUILD_PROFILE_DEBUG
                                    ? "Debug"
                                    : "Release");
        char *configure_argv[9];
        int at = 0;
        if (build_dir == NULL) {
            fputs("freya: error[E1008]: out of memory\n", stderr);
            free(owned_out_dir);
            freya_declared_graph_free(&graph);
            freya_arena_free(arena);
            return 2;
        }
        configure_argv[at++] = (char *)"cmake";
        configure_argv[at++] = (char *)"-S";
        configure_argv[at++] = (char *)out_dir;
        configure_argv[at++] = (char *)"-B";
        configure_argv[at++] = build_dir;
        if (options->generator != NULL) {
            configure_argv[at++] = (char *)"-G";
            configure_argv[at++] = (char *)options->generator;
        }
        configure_argv[at++] = build_type;
        configure_argv[at] = NULL;
        status = freya_build_cli_run_external(configure_argv);
        if (status == 0 && options->build) {
            char *build_argv[8];
            int bat = 0;
            build_argv[bat++] = (char *)"cmake";
            build_argv[bat++] = (char *)"--build";
            build_argv[bat++] = build_dir;
            build_argv[bat++] = (char *)"--config";
            build_argv[bat++] = config;
            if (options->selected != NULL) {
                build_argv[bat++] = (char *)"--target";
                build_argv[bat++] = (char *)options->selected;
            }
            build_argv[bat] = NULL;
            status = freya_build_cli_run_external(build_argv);
        }
        free(build_dir);
    } else if (options->build &&
               graph.backend == FREYA_BUILD_BACKEND_BAZEL) {
        char *label = NULL;
        char *build_argv[4];
        if (options->selected != NULL) {
            size_t length = strlen(options->selected) + 3;
            label = (char *)malloc(length);
            if (label == NULL) {
                fputs("freya: error[E1008]: out of memory\n", stderr);
                free(owned_out_dir);
                freya_declared_graph_free(&graph);
                freya_arena_free(arena);
                return 2;
            }
            snprintf(label, length, "//:%s", options->selected);
        }
        build_argv[0] = (char *)"bazel";
        build_argv[1] = (char *)"build";
        build_argv[2] = label == NULL ? (char *)"//..." : label;
        build_argv[3] = NULL;
        status = freya_build_cli_run_external_in(build_argv, out_dir);
        free(label);
    }
    free(owned_out_dir);
    freya_declared_graph_free(&graph);
    freya_arena_free(arena);
    return status == 0 ? 0 : 2;
}

/* The single-entry native form: one declared target
   synthesized from the entry module, executed by the same
   native executor as a build.frey graph. The artifact
   lands in --out-dir, defaulting to "<stem>-native" beside
   the entry. */
