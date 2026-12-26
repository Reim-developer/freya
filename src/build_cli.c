#include "cli_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freya/build_file.h"
#include "freya/core.h"

/* The freya build command: analyze the declared
   build.frey graph and check its test targets (the
   selected one, or every declared target). Freya
   programs run on the VM and JIT with freya run; build
   produces no artifact, it proves the declared project
   structure, module tree, package locks, and test
   entries are sound. Options are explicit; an unknown
   option or target is a plain error, never silently
   ignored. */

static void build_usage(FILE *out) {
    fprintf(out,
            "usage: freya build [target] "
            "[--file <build.frey>]\n");
}

int freya_build_command(int argc, char **argv) {
    const char *file = "build.frey";
    int file_explicit = 0;
    const char *selected = NULL;
    FreyaArena *arena;
    FreyaDeclaredGraph graph;
    FreyaDiagList diags;
    int status;
    int i;

    for (i = 2; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "--file") == 0) {
            if (file_explicit) {
                fprintf(stderr,
                        "freya build: error[E1902]: "
                        "--file is given more than once\n");
                build_usage(stderr);
                return 2;
            }
            if (i + 1 >= argc) {
                fprintf(stderr,
                        "freya build: error[E1902]: "
                        "--file expects a value\n");
                build_usage(stderr);
                return 2;
            }
            file = argv[++i];
            file_explicit = 1;
        } else if (strncmp(arg, "--file=", 7) == 0) {
            if (file_explicit) {
                fprintf(stderr,
                        "freya build: error[E1902]: "
                        "--file is given more than once\n");
                build_usage(stderr);
                return 2;
            }
            file = arg + 7;
            file_explicit = 1;
            if (file[0] == '\0') {
                fprintf(stderr,
                        "freya build: error[E1902]: "
                        "--file expects a value\n");
                build_usage(stderr);
                return 2;
            }
        } else if (strcmp(arg, "--target") == 0 ||
                   strncmp(arg, "--target=", 9) == 0) {
            const char *target = NULL;
            if (arg[8] == '=') {
                target = arg + 9;
            } else if (i + 1 < argc) {
                target = argv[i + 1];
            }
            if (target == NULL || target[0] == '\0') {
                fprintf(stderr,
                        "freya build: error[E1902]: "
                        "--target expects a value\n");
            } else {
                fprintf(stderr,
                        "freya build: error[E1902]: "
                        "unknown target '%s'\n",
                        target);
            }
            build_usage(stderr);
            return 2;
        } else if (arg[0] == '-') {
            fprintf(stderr,
                    "freya build: error[E1902]: unknown "
                    "option '%s'\n",
                    arg);
            build_usage(stderr);
            return 2;
        } else if (selected != NULL) {
            fprintf(stderr,
                    "freya build: error[E1902]: "
                    "unexpected argument '%s'\n",
                    arg);
            build_usage(stderr);
            return 2;
        } else {
            selected = arg;
        }
    }

    arena = freya_arena_new();
    freya_diag_init(&diags);
    status = freya_analyze_build_file(arena, file, &graph,
                                      &diags);
    if (status != 0) {
        if (status == 2 && !file_explicit) {
            fprintf(stderr,
                    "freya build: error[E1102]: build.frey "
                    "is required; add one declaring the "
                    "project module tree and test targets "
                    "(freya new scaffolds the standard "
                    "project), or name another build file "
                    "with --file\n");
            freya_declared_graph_free(&graph);
            freya_arena_free(arena);
            return 2;
        } else if (status == 2) {
            fprintf(stderr,
                    "freya build: error[E1102]: cannot "
                    "read '%s'\n",
                    file);
            freya_declared_graph_free(&graph);
            freya_arena_free(arena);
            return 2;
        } else {
            freya_diag_print(&diags, file, stderr);
        }
        freya_declared_graph_free(&graph);
        freya_arena_free(arena);
        return 1;
    }
    if (selected != NULL &&
        freya_declared_graph_retain(arena, &graph, selected,
                                    &diags) != 0) {
        freya_diag_print(&diags, file, stderr);
        freya_declared_graph_free(&graph);
        freya_arena_free(arena);
        return 1;
    }
    if (freya_declared_graph_prepare(arena, &graph,
                                     &diags) != 0) {
        freya_diag_print(&diags, file, stderr);
        freya_declared_graph_free(&graph);
        freya_arena_free(arena);
        return 1;
    }
    if (graph.target_count == 0) {
        printf("freya build: %s declares no test targets; "
               "module tree checked\n",
               file);
    } else {
        size_t t;
        for (t = 0; t < graph.target_count; t++) {
            printf("checked %s (%s)\n",
                   graph.targets[t].name,
                   graph.targets[t].entry);
        }
    }
    freya_declared_graph_free(&graph);
    freya_arena_free(arena);
    return 0;
}
