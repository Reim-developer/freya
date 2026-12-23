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

static int build_single_file(const FreyaBuildCliOptions *options) {
    const char *path = options->path;
    const char *output_path = options->output_path;
    char *owned_output = NULL;
    FreyaArena *arena = NULL;
    FreyaProgram program;
    FreyaDiagList diags;
    FreyaCppOutput generated;
    FreyaBuildCliStamp previous_output;
    int status;
    if (output_path == NULL) {
        owned_output = freya_build_cli_default_cpp_output(path);
        if (owned_output == NULL) {
            fputs("freya: error[E1008]: out of memory\n", stderr);
            return 2;
        }
        output_path = owned_output;
    }
    status = freya_cli_load_program(path, &arena, &program);
    if (status != 0) {
        free(owned_output);
        return status;
    }
    freya_diag_init(&diags);
    if (!freya_generate_cpp_output(arena, &program, path,
                                   &diags, &generated)) {
        freya_diag_print(&diags, path, stderr);
        freya_arena_free(arena);
        free(owned_output);
        return 1;
    }
    /* A program reaching the support primitives gets the
       bundled archive beside the generated file, written
       first so a failed archive write leaves no generated
       file claiming a sibling that is not there. The output
       path itself must not be the archive path: the two
       writes would destroy each other. */
    previous_output = freya_build_cli_capture_generated_stamp(output_path);
    if (generated.uses_support_bundle) {
        char *bundle_path = freya_build_cli_support_bundle_path(output_path);
        FreyaBuildCliStamp previous_bundle;
        if (bundle_path == NULL) {
            fputs("freya: error[E1008]: out of memory\n", stderr);
            free(generated.source);
            freya_arena_free(arena);
            free(owned_output);
            return 2;
        }
        if (freya_build_cli_same_path(bundle_path, output_path)) {
            fprintf(stderr,
                    "freya: error[E1101]: output '%s' is the support "
                    "archive path; choose another -o path\n",
                    output_path);
            free(bundle_path);
            free(generated.source);
            freya_arena_free(arena);
            free(owned_output);
            return 2;
        }
        previous_bundle =
            freya_build_cli_capture_generated_stamp(bundle_path);
        if (!freya_cpp_support_bundle_write(bundle_path) ||
            !freya_build_cli_stamp_generated_file(bundle_path,
                                  previous_bundle)) {
            fprintf(stderr, "freya: error[E1105]: cannot write '%s'\n",
                    bundle_path);
            free(bundle_path);
            free(generated.source);
            freya_arena_free(arena);
            free(owned_output);
            return 2;
        }
        free(bundle_path);
    }
    if (!freya_build_cli_write_text_file(output_path, generated.source) ||
        !freya_build_cli_stamp_generated_file(output_path, previous_output)) {
        fprintf(stderr, "freya: error[E1105]: cannot write '%s'\n",
                output_path);
        free(generated.source);
        freya_arena_free(arena);
        free(owned_output);
        return 2;
    }
    free(generated.source);
    freya_arena_free(arena);
    free(owned_output);
    return 0;
}

static int build_project(const FreyaBuildCliOptions *options) {
    const char *path = options->path;
    char *owned_dir = NULL;
    const char *out_dir = options->out_dir;
    FreyaArena *arena = NULL;
    FreyaProgram program;
    FreyaDiagList diags;
    FreyaCppProject project;
    FreyaCppProjectOptions project_options;
    int status;
    size_t i;
    if (out_dir == NULL) {
        owned_dir = freya_build_cli_default_project_dir(path);
        if (owned_dir == NULL) {
            fputs("freya: error[E1008]: out of memory\n", stderr);
            return 2;
        }
        out_dir = owned_dir;
    }
    status = freya_cli_load_program_with_main(
        path,
        !(options->kind != NULL &&
          strcmp(options->kind, "library") == 0),
        &arena, &program);
    if (status != 0) {
        free(owned_dir);
        return status;
    }
    project_options.backend = options->backend;
    project_options.profile = options->profile;
    project_options.project_name = options->project_name;
    project_options.kind =
        options->kind != NULL &&
                strcmp(options->kind, "library") == 0
            ? FREYA_CPP_PROJECT_LIBRARY
            : FREYA_CPP_PROJECT_BINARY;
    freya_diag_init(&diags);
    if (!freya_generate_cpp_project(arena, &program, path,
                                    project_options, &diags,
                                    &project)) {
        freya_diag_print(&diags, path, stderr);
        freya_arena_free(arena);
        free(owned_dir);
        return 1;
    }
    for (i = 0; i < project.file_count; i++) {
        char *file_path =
            freya_build_join_path(out_dir, project.files[i].path);
        if (file_path == NULL) {
            fputs("freya: error[E1008]: out of memory\n", stderr);
            freya_cpp_project_free(&project);
            freya_arena_free(arena);
            free(owned_dir);
            return 2;
        }
        if (!freya_build_make_parent_directories(file_path) ||
            !freya_build_cli_write_text_file_if_changed(
                file_path, project.files[i].content)) {
            fprintf(stderr, "freya: error[E1105]: cannot write '%s'\n",
                    file_path);
            free(file_path);
            freya_cpp_project_free(&project);
            freya_arena_free(arena);
            free(owned_dir);
            return 2;
        }
        free(file_path);
    }
    if (project.uses_support_bundle) {
        /* The archive location comes from the graph's
           imported target, per platform family. */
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
            !freya_build_cli_write_support_bundle_if_changed(archive_path)) {
            fprintf(stderr, "freya: error[E1105]: cannot write '%s'\n",
                    archive_path == NULL ? out_dir
                                         : archive_path);
            free(archive_path);
            freya_cpp_project_free(&project);
            freya_arena_free(arena);
            free(owned_dir);
            return 2;
        }
        free(archive_path);
    }
    printf("wrote %s (%s backend, %s profile)\n", out_dir,
           options->backend == FREYA_BUILD_BACKEND_BAZEL
               ? "bazel"
               : options->backend == FREYA_BUILD_BACKEND_NATIVE
                     ? "native"
                     : "cmake",
           options->profile == FREYA_BUILD_PROFILE_DEBUG
               ? "debug"
               : "release");
    freya_cpp_project_free(&project);
    freya_arena_free(arena);
    if (options->build &&
        options->backend == FREYA_BUILD_BACKEND_BAZEL) {
        char *build_argv[] = {(char *)"bazel", (char *)"build",
                              (char *)"//...", NULL};
        status = freya_build_cli_run_external_in(build_argv, out_dir);
        free(owned_dir);
        return status == 0 ? 0 : 2;
    }
    if (options->configure || options->build) {
        char *build_dir = freya_build_join_path(out_dir, "build");
        char *build_type = (char *)(options->profile ==
                                            FREYA_BUILD_PROFILE_DEBUG
                                        ? "-DCMAKE_BUILD_TYPE=Debug"
                                        : "-DCMAKE_BUILD_TYPE=Release");
        char *config = (char *)(options->profile ==
                                        FREYA_BUILD_PROFILE_DEBUG
                                    ? "Debug"
                                    : "Release");
        char *configure_argv[9];
        int at = 0;
        if (build_dir == NULL) {
            fputs("freya: error[E1008]: out of memory\n", stderr);
            free(owned_dir);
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
            char *build_argv[] = {(char *)"cmake",
                                  (char *)"--build", build_dir,
                                  (char *)"--config", config,
                                  NULL};
            status = freya_build_cli_run_external(build_argv);
        }
        free(build_dir);
        free(owned_dir);
        return status == 0 ? 0 : 2;
    }
    free(owned_dir);
    return 0;
}

static int build_native_entry(const FreyaBuildCliOptions *options) {
    const char *path = options->path;
    const char *slash = strrchr(path, '/');
    const char *backslash = strrchr(path, '\\');
    const char *separator = slash;
    const char *base;
    char *root;
    char *name = NULL;
    char *owned_dir = NULL;
    const char *out_dir = options->out_dir;
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaDeclaredGraph graph;
    FreyaDeclaredTarget *target;
    FreyaNativeBuildOptions native_options;
    int status;
    if (backslash != NULL &&
        (separator == NULL || backslash > separator)) {
        separator = backslash;
    }
    base = separator == NULL ? path : separator + 1;
    root = separator == NULL
               ? freya_build_cli_copy_cli_string(".")
               : freya_build_cli_copy_cli_range(path,
                                (size_t)(separator - path));
    if (root[0] == '\0') {
        free(root);
        root = freya_build_cli_copy_cli_string("/");
    }
    if (options->project_name != NULL) {
        name = freya_build_cli_copy_cli_string(options->project_name);
    } else {
        size_t length = strlen(base);
        if (length > 5 &&
            strcmp(base + length - 5, ".frey") == 0) {
            length -= 5;
        }
        name = freya_build_cli_copy_cli_range(base, length);
    }
    memset(&graph, 0, sizeof graph);
    graph.root = root;
    graph.build_file = freya_build_cli_copy_cli_string(path);
    graph.project_name = freya_build_cli_copy_cli_string(name);
    graph.backend = FREYA_BUILD_BACKEND_NATIVE;
    graph.profile = options->profile;
    graph.hermetic = 1;
    target = freya_declared_graph_add_target(&graph);
    target->name = freya_build_cli_copy_cli_string(name);
    target->kind = options->kind != NULL &&
                           strcmp(options->kind,
                                  "library") == 0
                       ? FREYA_DECLARED_LIBRARY
                       : FREYA_DECLARED_BINARY;
    target->entry = freya_build_cli_copy_cli_string(base);
    target->profile = options->profile;
    target->profile_explicit = 1;
    freya_declared_list_add(&graph.common_inputs, base);
    freya_diag_init(&diags);
    if (freya_declared_graph_prepare(arena, &graph, &diags) !=
        0) {
        freya_diag_print(&diags, path, stderr);
        freya_declared_graph_free(&graph);
        freya_arena_free(arena);
        free(name);
        return 1;
    }
    if (out_dir == NULL) {
        char *stem_dir = freya_build_cli_default_project_dir(path);
        size_t length = strlen(stem_dir);
        owned_dir = (char *)malloc(length + 4);
        if (owned_dir == NULL) {
            fputs("freya: error[E1008]: out of memory\n", stderr);
            free(stem_dir);
            freya_declared_graph_free(&graph);
            freya_arena_free(arena);
            free(name);
            return 2;
        }
        memcpy(owned_dir, stem_dir, length - 4);
        memcpy(owned_dir + length - 4, "-native", 8);
        free(stem_dir);
        out_dir = owned_dir;
    }
    {
        /* --cache-dir is relative to the working
           directory; absolutize it before the manifest
           resolves a relative cache against the root. */
        char *cli_cache_dir =
            options->cache_dir == NULL
                ? NULL
                : freya_build_cli_absolute_path(
                      options->cache_dir);
        memset(&native_options, 0, sizeof native_options);
        native_options.jobs = options->jobs;
        native_options.explain = options->explain;
        native_options.toolchain = options->toolchain;
        native_options.cxx = options->cxx;
        native_options.ar = options->ar;
        native_options.target_triple = options->target_triple;
        native_options.sysroot = options->sysroot;
        native_options.cache_dir = cli_cache_dir;
        native_options.hermetic =
            options->hermetic != 0 ? options->hermetic > 0 : 1;
        native_options.remote_cache_url =
            options->remote_cache_url;
        native_options.remote_cache_auth_env =
            options->remote_cache_auth_env;
        native_options.remote_worker_address =
            options->remote_worker_off
                ? NULL
                : options->remote_worker_address;
        native_options.remote_worker_auth_env =
            options->remote_worker_off
                ? NULL
                : options->remote_worker_auth_env;
        native_options.freya_executable =
            options->freya_executable;
        status = freya_build_native(arena, &graph, out_dir,
                                    native_options, &diags);
        if (freya_diag_has_errors(&diags)) {
            freya_diag_print(&diags, path, stderr);
        }
        free(cli_cache_dir);
    }
    free(owned_dir);
    free(name);
    freya_declared_graph_free(&graph);
    freya_arena_free(arena);
    return status;
}

int freya_build_command(int argc, char **argv) {
    FreyaBuildCliOptions options;
    int i;
    memset(&options, 0, sizeof options);
    options.backend = FREYA_BUILD_BACKEND_CMAKE;
    options.profile = FREYA_BUILD_PROFILE_RELEASE;
    options.jobs = 4;
    options.freya_executable = argc > 0 ? argv[0] : "freya";
    options.argc = argc;
    options.argv = argv;
    for (i = 2; i < argc; i++) {
        const char *arg = argv[i];
        const char *value = NULL;
        /* Options taking a value, as "--name value" or
           "--name=value". */
        static const char *const value_options[] = {
            "--target",    "--backend", "--out-dir",
            "--profile",   "--name",    "--generator",
            "--file",      "--kind",    "--toolchain",
            "--cxx",       "--ar",      "--target-triple",
            "--sysroot",   "--jobs",    "--remote-cache",
            "--remote-cache-auth-env",  "--cache-dir",
            "--daemon-idle-seconds", "--remote-worker",
            "--remote-worker-auth-env",
        };
        size_t v;
        int matched = 0;
        for (v = 0; v < sizeof value_options /
                            sizeof value_options[0];
             v++) {
            size_t length = strlen(value_options[v]);
            if (strcmp(arg, value_options[v]) == 0) {
                if (i + 1 >= argc) {
                    fprintf(stderr,
                            "freya build: error[E1902]: %s expects a "
                            "value\n",
                            arg);
                    freya_cli_print_usage(stderr);
                    return 2;
                }
                value = argv[++i];
                matched = 1;
            } else if (strncmp(arg, value_options[v],
                               length) == 0 &&
                       arg[length] == '=') {
                value = arg + length + 1;
                matched = 1;
            }
            if (matched) {
                if (v == 0) {
                    options.target = value;
                } else if (v == 1) {
                    options.backend_set = 1;
                    if (strcmp(value, "cmake") == 0) {
                        options.backend =
                            FREYA_BUILD_BACKEND_CMAKE;
                    } else if (strcmp(value, "bazel") == 0) {
                        options.backend =
                            FREYA_BUILD_BACKEND_BAZEL;
                    } else if (strcmp(value, "native") == 0) {
                        options.backend =
                            FREYA_BUILD_BACKEND_NATIVE;
                    } else {
                        fprintf(stderr,
                                "freya build: error[E1902]: unsupported "
                                "backend '%s'; supported "
                                "backends are 'cmake', "
                                "'bazel', and 'native'\n",
                                value);
                        return 2;
                    }
                } else if (v == 2) {
                    options.out_dir = value;
                } else if (v == 3) {
                    options.profile_set = 1;
                    if (strcmp(value, "debug") == 0) {
                        options.profile =
                            FREYA_BUILD_PROFILE_DEBUG;
                    } else if (strcmp(value, "release") == 0) {
                        options.profile =
                            FREYA_BUILD_PROFILE_RELEASE;
                    } else {
                        fprintf(stderr,
                                "freya build: error[E1902]: unsupported "
                                "profile '%s'; supported "
                                "profiles are 'debug' and "
                                "'release'\n",
                                value);
                        return 2;
                    }
                } else if (v == 4) {
                    options.project_name = value;
                } else if (v == 5) {
                    options.generator = value;
                } else if (v == 6) {
                    options.file = value;
                } else if (v == 7) {
                    if (strcmp(value, "binary") != 0 &&
                        strcmp(value, "library") != 0) {
                        fprintf(stderr,
                                "freya build: error[E1902]: unsupported "
                                "kind '%s'; supported kinds "
                                "are 'binary' and "
                                "'library'\n",
                                value);
                        return 2;
                    }
                    options.kind = value;
                } else if (v == 8) {
                    if (strcmp(value, "gnu") != 0 &&
                        strcmp(value, "msvc") != 0) {
                        fprintf(stderr,
                                "freya build: error[E1902]: unsupported "
                                "toolchain '%s'; supported "
                                "toolchains are 'gnu' and "
                                "'msvc'\n",
                                value);
                        return 2;
                    }
                    options.toolchain = value;
                } else if (v == 9) {
                    options.cxx = value;
                } else if (v == 10) {
                    options.ar = value;
                } else if (v == 11) {
                    options.target_triple = value;
                } else if (v == 12) {
                    options.sysroot = value;
                } else if (v == 14) {
                    options.remote_cache_url = value;
                } else if (v == 15) {
                    options.remote_cache_auth_env = value;
                } else if (v == 16) {
                    options.cache_dir = value;
                } else if (v == 18) {
                    options.remote_worker_address = value;
                } else if (v == 19) {
                    options.remote_worker_auth_env = value;
                } else if (v == 17) {
                    char *end = NULL;
                    long idle = strtol(value, &end, 10);
                    if (end == value || *end != '\0' ||
                        idle < 1 || idle > 86400) {
                        fprintf(stderr,
                                "freya build: error[E1902]: "
                                "--daemon-idle-seconds "
                                "expects an integer in "
                                "1..86400, found '%s'\n",
                                value);
                        return 2;
                    }
                    options.daemon_idle_seconds = (int)idle;
                } else {
                    char *end = NULL;
                    long jobs = strtol(value, &end, 10);
                    if (end == value || *end != '\0' ||
                        jobs < 1 || jobs > 1024) {
                        fprintf(stderr,
                                "freya build: error[E1101]: --jobs "
                                "expects a positive "
                                "integer, found '%s'\n",
                                value);
                        return 2;
                    }
                    options.jobs = (int)jobs;
                }
                break;
            }
        }
        if (matched) continue;
        if (strcmp(arg, "-o") == 0) {
            if (i + 1 >= argc) {
                fputs("freya build: error[E1902]: -o expects a value\n",
                      stderr);
                freya_cli_print_usage(stderr);
                return 2;
            }
            options.output_path = argv[++i];
        } else if (strcmp(arg, "-j") == 0 ||
                   (arg[0] == '-' && arg[1] == 'j' &&
                    arg[2] != '\0')) {
            const char *jobs_text;
            char *end = NULL;
            long jobs;
            if (strcmp(arg, "-j") == 0) {
                if (i + 1 >= argc) {
                    fputs("freya build: error[E1902]: -j expects a value\n",
                          stderr);
                    freya_cli_print_usage(stderr);
                    return 2;
                }
                jobs_text = argv[++i];
            } else {
                jobs_text = arg + 2;
            }
            jobs = strtol(jobs_text, &end, 10);
            if (end == jobs_text || *end != '\0' || jobs < 1 ||
                jobs > 1024) {
                fprintf(stderr,
                        "freya build: error[E1902]: -j expects a positive "
                        "integer, found '%s'\n",
                        jobs_text);
                return 2;
            }
            options.jobs = (int)jobs;
        } else if (strcmp(arg, "--single-file") == 0) {
            options.single_file = 1;
        } else if (strcmp(arg, "--configure") == 0) {
            options.configure = 1;
        } else if (strcmp(arg, "--build") == 0) {
            options.build = 1;
        } else if (strcmp(arg, "--explain") == 0) {
            options.explain = 1;
        } else if (strcmp(arg, "--daemon") == 0 ||
                   strcmp(arg, "--no-daemon") == 0) {
            int mode = strcmp(arg, "--daemon") == 0 ? 1 : -1;
            if (options.daemon_mode != 0 &&
                options.daemon_mode != mode) {
                fputs("freya build: error[E1902]: --daemon and "
                      "--no-daemon conflict; select one\n",
                      stderr);
                return 2;
            }
            options.daemon_mode = mode;
        } else if (strcmp(arg, "--no-remote-worker") == 0) {
            options.remote_worker_off = 1;
        } else if (strcmp(arg, "--generate-only") == 0) {
            options.generate_only = 1;
        } else if (strcmp(arg, "--hermetic") == 0) {
            options.hermetic = 1;
        } else if (strcmp(arg, "--no-hermetic") == 0) {
            options.hermetic = -1;
        } else if (arg[0] == '-' && arg[1] != '\0') {
            fprintf(stderr, "freya build: error[E1902]: unknown option '%s'\n",
                    arg);
            freya_cli_print_usage(stderr);
            return 2;
        } else if (options.path != NULL) {
            fputs("freya build: error[E1105]: exactly one input file or "
                  "target is expected\n",
                  stderr);
            freya_cli_print_usage(stderr);
            return 2;
        } else {
            options.path = arg;
        }
    }
    if (options.remote_worker_off &&
        (options.remote_worker_address != NULL ||
         options.remote_worker_auth_env != NULL)) {
        fputs("freya build: error[E1902]: --no-remote-worker "
              "conflicts with --remote-worker and "
              "--remote-worker-auth-env; select one\n",
              stderr);
        return 2;
    }
    if (options.target == NULL) {
        /* The build.frey form. The positional argument, when
           present, names one declared target; a .frey path
           here is almost certainly the C++ form missing
           --target cpp, so say so. */
        if (options.single_file || options.output_path != NULL ||
            options.project_name != NULL ||
            options.kind != NULL || options.generate_only) {
            fputs("freya build: error[E1105]: --single-file, -o, --name, "
                  "--kind, and --generate-only belong to "
                  "the --target cpp form; a build.frey "
                  "graph declares its targets\n",
                  stderr);
            return 2;
        }
        if (options.path != NULL) {
            size_t length = strlen(options.path);
            if (length > 5 &&
                strcmp(options.path + length - 5, ".frey") ==
                    0) {
                fprintf(stderr,
                        "freya build: error[E1105]: '%s' is a Freya "
                        "module; build it with --target "
                        "cpp, or name it with --file when "
                        "it is a build file\n",
                        options.path);
                return 2;
            }
            options.selected = options.path;
            options.path = NULL;
        }
        if (options.generator != NULL && !options.configure &&
            !options.build) {
            fputs("freya build: error[E1105]: --generator only applies "
                  "with --configure or --build\n",
                  stderr);
            return 2;
        }
        return freya_build_cli_build_declared(&options);
    }
    if (strcmp(options.target, "cpp") != 0) {
        fprintf(stderr,
                "freya build: error[E1902]: unsupported target '%s'; the "
                "supported target is 'cpp'\n",
                options.target);
        return 2;
    }
    if (options.path == NULL) {
        fputs("freya build: error[E1902]: --target cpp expects an input "
              "file\n",
              stderr);
        freya_cli_print_usage(stderr);
        return 2;
    }
    if (options.file != NULL) {
        fputs("freya build: error[E1101]: --file names a build.frey graph "
              "and does not combine with --target cpp\n",
              stderr);
        return 2;
    }
    if (options.daemon_mode != 0 ||
        options.daemon_idle_seconds != 0) {
        fputs("freya build: error[E1902]: --daemon, --no-daemon, and "
              "--daemon-idle-seconds belong to the "
              "build.frey form; a single entry module has "
              "no project daemon\n",
              stderr);
        return 2;
    }
    if (options.single_file) {
        if (options.out_dir != NULL ||
            options.project_name != NULL || options.kind != NULL ||
            options.configure || options.build ||
            options.generator != NULL || options.explain ||
            options.generate_only ||
            options.toolchain != NULL || options.cxx != NULL ||
            options.ar != NULL ||
            options.target_triple != NULL ||
            options.sysroot != NULL ||
            options.remote_cache_url != NULL ||
            options.remote_cache_auth_env != NULL ||
            options.remote_worker_address != NULL ||
            options.remote_worker_auth_env != NULL ||
            options.remote_worker_off ||
            options.hermetic != 0 ||
            options.cache_dir != NULL ||
            options.backend != FREYA_BUILD_BACKEND_CMAKE) {
            fputs("freya build: error[E1105]: --single-file takes only -o; "
                  "project options (--backend, --out-dir, "
                  "--name, --kind, --configure, --build, "
                  "--generator, --explain, toolchain "
                  "options) need the project form\n",
                  stderr);
            return 2;
        }
        return build_single_file(&options);
    }
    if (options.output_path != NULL) {
        fputs("freya build: error[E1101]: -o names the single-file output "
              "and needs --single-file; the project form "
              "takes --out-dir\n",
              stderr);
        return 2;
    }
    if (options.generate_only &&
        options.backend != FREYA_BUILD_BACKEND_NATIVE) {
        fputs("freya build: error[E1105]: --generate-only writes the "
              "native backend's generated sources without "
              "executing them and needs --backend native\n",
              stderr);
        return 2;
    }
    if (options.generate_only &&
        (options.remote_cache_url != NULL ||
         options.remote_cache_auth_env != NULL ||
         options.remote_worker_address != NULL ||
         options.remote_worker_auth_env != NULL ||
         options.remote_worker_off ||
         options.hermetic != 0)) {
        fputs("freya build: error[E1105]: --generate-only executes no "
              "actions, so hermetic, remote cache, and "
              "remote worker options do not apply; drop "
              "them or drop --generate-only\n",
              stderr);
        return 2;
    }
    if (options.backend == FREYA_BUILD_BACKEND_NATIVE &&
        !options.generate_only) {
        if (options.configure || options.build ||
            options.generator != NULL) {
            fputs("freya build: error[E1105]: the native backend builds "
                  "directly; --configure, --build, and "
                  "--generator belong to the cmake and "
                  "bazel backends\n",
                  stderr);
            return 2;
        }
        return build_native_entry(&options);
    }
    if (options.explain || options.toolchain != NULL ||
        options.cxx != NULL || options.ar != NULL ||
        options.target_triple != NULL ||
        options.sysroot != NULL ||
        options.remote_cache_url != NULL ||
        options.remote_cache_auth_env != NULL ||
        options.remote_worker_address != NULL ||
        options.remote_worker_auth_env != NULL ||
        options.remote_worker_off ||
        options.hermetic != 0 ||
        options.cache_dir != NULL) {
        fputs("freya build: error[E1101]: --explain, --cache-dir, and "
              "toolchain options need the native backend; "
              "the cmake and bazel backends select their "
              "toolchain and cache themselves\n",
              stderr);
        return 2;
    }
    if (options.generator != NULL && !options.configure &&
        !options.build) {
        fputs("freya build: error[E1105]: --generator only applies with "
              "--configure or --build\n",
              stderr);
        return 2;
    }
    if (options.configure &&
        options.backend != FREYA_BUILD_BACKEND_CMAKE) {
        fputs("freya build: error[E1105]: --configure runs the CMake "
              "configure step and needs --backend cmake; "
              "bazel has no configure step\n",
              stderr);
        return 2;
    }
    if (options.build &&
        options.backend == FREYA_BUILD_BACKEND_NATIVE) {
        fputs("freya build: error[E1105]: --build with --generate-only "
              "would both generate and build; drop "
              "--generate-only to build natively\n",
              stderr);
        return 2;
    }
    return build_project(&options);
}
