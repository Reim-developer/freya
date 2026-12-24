#ifndef FREYA_BUILD_CLI_INTERNAL_H
#define FREYA_BUILD_CLI_INTERNAL_H

#include "freya/build_file.h"
#include "freya/build_graph.h"

/* The freya build command, split by responsibility:
     build_cli_files.c    generated-file stamps,
                          write-if-changed, and running
                          external tools
     build_cli_declared.c the build.frey form: declared
                          graph, backend rendering, and
                          native execution
     build_cli.c          the C++ single-file and project
                          forms, the native entry form,
                          and option parsing
   Backend, profile, output, toolchain, and jobs are all
   explicit options; nothing is inferred from the
   environment. */

/* A generated file's modification time, captured before a
   rewrite so the new stamp never moves backwards. */
typedef struct {
    int present;
    long long seconds;
    long nanoseconds;
} FreyaBuildCliStamp;


typedef struct {
    const char *target;
    const char *path;
    const char *output_path; /* -o, single-file only */
    const char *out_dir;
    const char *project_name;
    const char *generator;
    const char *file;     /* --file, build.frey form */
    const char *selected; /* positional target, build.frey form */
    const char *kind;     /* --kind, C++ form */
    const char *toolchain;
    const char *cxx;
    const char *ar;
    const char *target_triple;
    const char *sysroot;
    const char *remote_cache_url;
    const char *remote_cache_auth_env;
    const char *remote_worker_address;
    const char *remote_worker_auth_env;
    /* --no-remote-worker: disable a declared worker
       for one invocation. */
    int remote_worker_off;
    const char *cache_dir; /* --cache-dir, native form */
    const char *freya_executable;
    FreyaBuildBackend backend;
    FreyaBuildProfile profile;
    int backend_set;
    int profile_set;
    int jobs;
    int single_file;
    int configure;
    int build;
    int explain;
    int generate_only;
    /* Hermetic override: 0 unset (graph or default
       decides), 1 --hermetic, -1 --no-hermetic. */
    int hermetic;
    /* The original command line, for routing the build
       through the daemon exactly as invoked. */
    int argc;
    char **argv;
    /* Daemon selection: 0 follows build.frey (and an
       already running daemon), 1 forces the daemon
       (--daemon), -1 bypasses it (--no-daemon). */
    int daemon_mode;
    int daemon_idle_seconds;
} FreyaBuildCliOptions;


char *freya_build_cli_default_cpp_output(const char *path);
char *freya_build_cli_support_bundle_path(const char *output_path);
int freya_build_cli_same_path(const char *left, const char *right);
int freya_build_cli_write_text_file(const char *path, const char *text);
FreyaBuildCliStamp freya_build_cli_capture_generated_stamp(
    const char *path);
int freya_build_cli_stamp_generated_file(const char *path,
                                FreyaBuildCliStamp previous);
int freya_build_cli_write_text_file_if_changed(const char *path,
                                      const char *text);
int freya_build_cli_write_support_bundle_if_changed(const char *path);
char *freya_build_cli_default_project_dir(const char *path);
int freya_build_cli_run_external(char *const argv[]);
int freya_build_cli_run_external_in(char *const argv[],
                           const char *directory);
char *freya_build_cli_copy_cli_string(const char *text);
/* Lexical absolute path: joins the working directory and
   cancels "." and ".." components without touching the
   filesystem. Malloc-owned. */
char *freya_build_cli_absolute_path(const char *path);
char *freya_build_cli_copy_cli_range(const char *text, size_t length);
int freya_build_cli_build_declared(const FreyaBuildCliOptions *options);

#endif
