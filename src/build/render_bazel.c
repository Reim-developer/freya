#include "build/internal.h"

#include <stdlib.h>
#include <string.h>

/* Bazel backend renderer: reads the same intermediate graph
   as the CMake renderer and writes BUILD.bazel. The graph
   profile becomes explicit copts (Bazel's compilation mode
   remains the caller's choice for everything else), the
   abstract link libraries become platform linkopts, and the
   support archive is a cc_import whose location selects per
   platform family. */

static void emit_string_list(BuildBuf *buf, const char *field,
                             const FreyaBuildStringList *list,
                             int colon_prefix) {
    size_t i;
    if (list->count == 0) return;
    build_buf_printf(buf, "    %s = [", field);
    for (i = 0; i < list->count; i++) {
        if (i > 0) build_buf_puts(buf, ", ");
        if (colon_prefix) {
            build_buf_printf(buf, "\":%s\"", list->items[i]);
        } else {
            build_buf_quoted(buf, list->items[i]);
        }
    }
    build_buf_line(buf, "],");
}

/* copts for one target: C++20 plus the graph profile, in
   each compiler family's spelling. */
static void emit_copts(BuildBuf *buf,
                       const FreyaBuildTarget *target) {
    int debug = target->profile == FREYA_BUILD_PROFILE_DEBUG;
    build_buf_line(buf, "    copts = select({");
    build_buf_line(buf,
                   "        \"@platforms//os:windows\": "
                   "[\"/std:c++20\", \"%s\"],",
                   debug ? "/Od" : "/O2");
    build_buf_line(buf,
                   "        \"//conditions:default\": "
                   "[\"-std=c++20\", \"%s\"],",
                   debug ? "-O0" : "-O2");
    build_buf_line(buf, "    }),");
}

/* Abstract link libraries as platform linkopts. "threads"
   and "dl" are POSIX spellings; Windows folds both into its
   runtimes and takes the target's windows_link_libraries
   instead. */
static void emit_linkopts(BuildBuf *buf,
                          const FreyaBuildTarget *target) {
    size_t i;
    int any = target->link_libraries.count > 0 ||
              target->windows_link_libraries.count > 0;
    if (!any) return;
    build_buf_line(buf, "    linkopts = select({");
    build_buf_printf(buf, "        \"@platforms//os:windows\": [");
    for (i = 0; i < target->windows_link_libraries.count;
         i++) {
        if (i > 0) build_buf_puts(buf, ", ");
        build_buf_quoted(
            buf, target->windows_link_libraries.items[i]);
    }
    build_buf_line(buf, "],");
    build_buf_printf(buf,
                     "        \"//conditions:default\": [");
    {
        int first = 1;
        for (i = 0; i < target->link_libraries.count; i++) {
            const char *library =
                target->link_libraries.items[i];
            const char *spelling = NULL;
            if (strcmp(library, "threads") == 0) {
                spelling = "-pthread";
            } else if (strcmp(library, "dl") == 0) {
                spelling = "-ldl";
            }
            if (!first) build_buf_puts(buf, ", ");
            first = 0;
            if (spelling != NULL) {
                build_buf_quoted(buf, spelling);
            } else {
                build_buf_printf(buf, "\"-l%s\"", library);
            }
        }
    }
    build_buf_line(buf, "],");
    build_buf_line(buf, "    }),");
}


/* Shell quoting for one genrule argv token: single quotes,
   with embedded single quotes escaped the POSIX way. The
   declared argv is explicit; the genrule cmd is its one
   shell spelling, assembled here and nowhere else. */
static void emit_shell_quoted(BuildBuf *buf, const char *token) {
    const char *at;
    build_buf_puts(buf, "'");
    for (at = token; *at != '\0'; at++) {
        if (*at == '\'') {
            build_buf_puts(buf, "'\\''");
        } else {
            char one[2];
            one[0] = *at;
            one[1] = '\0';
            build_buf_puts(buf, one);
        }
    }
    build_buf_puts(buf, "'");
}

/* A custom action as a genrule: declared inputs are srcs,
   declared outputs are outs, and the cmd is the declared
   argv with placeholders in Bazel spelling. A declared
   environment has no genrule spelling in V1; rendering
   fails rather than dropping it. */
static int emit_custom_target(BuildBuf *buf,
                              const FreyaBuildGraph *graph,
                              const FreyaBuildTarget *target) {
    size_t i;
    if (target->env.count > 0) return 0;
    build_buf_line(buf, "");
    build_buf_line(buf, "genrule(");
    build_buf_line(buf, "    name = \"%s\",", target->name);
    if (target->inputs.count > 0) {
        build_buf_printf(buf, "    srcs = [");
        for (i = 0; i < target->inputs.count; i++) {
            size_t m;
            const char *producer = NULL;
            if (i > 0) build_buf_puts(buf, ", ");
            for (m = 0; m < graph->target_count; m++) {
                size_t k;
                for (k = 0;
                     k < graph->targets[m].outputs.count;
                     k++) {
                    if (strcmp(graph->targets[m]
                                   .outputs.items[k],
                               target->inputs.items[i]) == 0) {
                        producer = graph->targets[m].name;
                    }
                }
            }
            if (producer != NULL) {
                build_buf_printf(buf, "\":%s\"", producer);
            } else {
                build_buf_quoted(buf, target->inputs.items[i]);
            }
        }
        build_buf_line(buf, "],");
    }
    emit_string_list(buf, "outs", &target->outputs, 0);
    build_buf_printf(buf, "    cmd = ");
    {
        BuildBuf cmd;
        const char **input_prefixes = (const char **)calloc(
            target->inputs.count == 0 ? 1
                                      : target->inputs.count,
            sizeof *input_prefixes);
        size_t m;
        if (input_prefixes == NULL) return 0;
        for (m = 0; m < target->inputs.count; m++) {
            size_t k;
            input_prefixes[m] = "";
            for (k = 0; k < graph->target_count; k++) {
                size_t o;
                for (o = 0;
                     o < graph->targets[k].outputs.count; o++) {
                    if (strcmp(graph->targets[k]
                                   .outputs.items[o],
                               target->inputs.items[m]) == 0) {
                        /* A produced input lives under
                           the Bazel output tree; a source
                           input is copied into the
                           generated workspace. */
                        input_prefixes[m] = "$(BINDIR)/";
                    }
                }
            }
        }
        build_buf_init(&cmd);
        for (i = 0; i < target->argv.count; i++) {
            char *token = build_substitute_placeholders(
                target, target->argv.items[i], ".", "$(BINDIR)",
                "", "", "$(BINDIR)/", "", input_prefixes);
            if (i > 0) build_buf_puts(&cmd, " ");
            emit_shell_quoted(&cmd, token == NULL ? "" : token);
            free(token);
        }
        build_buf_quoted(buf, cmd.data == NULL ? "" : cmd.data);
        build_buf_free(&cmd);
        free(input_prefixes);
    }
    build_buf_line(buf, ",");
    build_buf_line(buf, ")");
    return 1;
}

static int emit_target(BuildBuf *buf,
                        const FreyaBuildGraph *graph,
                        const FreyaBuildTarget *target) {
    if (target->kind == FREYA_BUILD_TARGET_CUSTOM_ACTION) {
        return emit_custom_target(buf, graph, target);
    }
    build_buf_line(buf, "");
    if (target->kind == FREYA_BUILD_TARGET_IMPORTED_ARCHIVE) {
        build_buf_line(buf, "cc_import(");
        build_buf_line(buf, "    name = \"%s\",", target->name);
        build_buf_line(buf, "    static_library = select({");
        build_buf_line(buf,
                       "        \"@platforms//os:windows\": "
                       "\"%s\",",
                       target->imported_location_windows);
        build_buf_line(buf,
                       "        \"//conditions:default\": "
                       "\"%s\",",
                       target->imported_location);
        build_buf_line(buf, "    }),");
        emit_linkopts(buf, target);
        build_buf_line(buf, ")");
        return 1;
    }
    if (target->kind == FREYA_BUILD_TARGET_EXECUTABLE) {
        build_buf_line(buf, "cc_binary(");
    } else {
        build_buf_line(buf, "cc_library(");
    }
    build_buf_line(buf, "    name = \"%s\",", target->name);
    emit_string_list(buf, "srcs", &target->sources, 0);
    emit_string_list(buf, "hdrs", &target->headers, 0);
    emit_string_list(buf, "includes",
                     &target->include_directories, 0);
    emit_string_list(buf, "defines",
                     &target->compile_definitions, 0);
    emit_copts(buf, target);
    emit_linkopts(buf, target);
    emit_string_list(buf, "deps", &target->dependencies, 1);
    build_buf_line(buf, ")");
    if (target->order_dependencies.count > 0) {
        /* Declared Freya dependencies order the native and
           CMake builds without linking; Bazel builds the
           library target when it is requested or built
           with //..., and code generation already includes
           its modules in this target. */
        size_t d;
        build_buf_printf(
            buf, "# Declared dependencies (ordering only):");
        for (d = 0; d < target->order_dependencies.count;
             d++) {
            build_buf_printf(
                buf, " :%s",
                target->order_dependencies.items[d]);
        }
        build_buf_line(buf, "");
    }
    return 1;
}

char *freya_build_render_bazel(const FreyaBuildGraph *graph) {
    BuildBuf buf;
    size_t i;
    build_buf_init(&buf);
    build_buf_line(&buf,
                   "# Generated by freya build --target cpp "
                   "from %s. Do not edit.",
                   graph->entry_module);
    build_buf_line(&buf, "# Backend: bazel (explicitly "
                         "selected). The target graph is the "
                         "source of truth;");
    build_buf_line(&buf, "# this file is one rendering of "
                         "it.");
    build_buf_line(&buf, "");
    build_buf_line(&buf,
                   "load(\"@rules_cc//cc:defs.bzl\", "
                   "\"cc_binary\", \"cc_import\", "
                   "\"cc_library\")");
    for (i = 0; i < graph->target_count; i++) {
        if (!emit_target(&buf, graph, &graph->targets[i])) {
            build_buf_free(&buf);
            return NULL;
        }
    }
    return build_buf_take(&buf);
}
