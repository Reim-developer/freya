#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "build/declared_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freya/checker.h"
#include "freya/loader.h"

/* Merged project generation for a declared graph: every
   Freya target generates its C++ project under
   gen/<target>/, and the per-target graphs merge into one
   intermediate graph the CMake and Bazel renderers read.
   The native executor consumes the declared graph
   directly and generates per target through the same code
   generation entry point, so all three backends build
   the same translation units. */

static char *join2(const char *left, const char *right) {
    size_t length = strlen(left) + strlen(right) + 1;
    char *joined = (char *)malloc(length);
    if (joined == NULL) freya_declared_oom();
    snprintf(joined, length, "%s%s", left, right);
    return joined;
}

static void graph_add_or_oom(FreyaBuildTarget *target,
                             FreyaBuildField field,
                             const char *value) {
    if (!freya_build_target_add(target, field, value)) {
        freya_declared_oom();
    }
}

static void project_add_file(FreyaCppProject *project,
                             const char *path, char *content) {
    project->files = (FreyaCppProjectFile *)realloc(
        project->files,
        (project->file_count + 1) * sizeof *project->files);
    if (project->files == NULL) freya_declared_oom();
    project->files[project->file_count].path =
        freya_declared_copy_string(path);
    project->files[project->file_count].content = content;
    project->file_count++;
}

/* The merged name of a per-target graph target: the
   declared target keeps its name, internal targets are
   prefixed so two Freya targets never collide, and the
   support archive is shared under its one name. */
static char *merged_name(const char *declared,
                         const char *inner) {
    char *prefix;
    char *name;
    if (strcmp(inner, declared) == 0 ||
        strcmp(inner, "freya_cpp_support") == 0) {
        return freya_declared_copy_string(inner);
    }
    prefix = join2(declared, "__");
    name = join2(prefix, inner);
    free(prefix);
    return name;
}

static void merge_list(FreyaBuildTarget *into,
                       FreyaBuildField field,
                       const FreyaBuildStringList *list,
                       const char *prefix) {
    size_t i;
    for (i = 0; i < list->count; i++) {
        if (prefix == NULL) {
            graph_add_or_oom(into, field, list->items[i]);
        } else {
            char *path = join2(prefix, list->items[i]);
            graph_add_or_oom(into, field, path);
            free(path);
        }
    }
}

static void merge_target(FreyaBuildGraph *merged,
                         const FreyaDeclaredTarget *declared,
                         const FreyaBuildTarget *inner,
                         const char *prefix) {
    char *name = merged_name(declared->name, inner->name);
    FreyaBuildTarget *target =
        freya_build_graph_add_target(merged, name, inner->kind);
    size_t i;
    free(name);
    if (target == NULL) freya_declared_oom();
    target->profile = inner->profile;
    merge_list(target, FREYA_BUILD_FIELD_SOURCE,
               &inner->sources, prefix);
    merge_list(target, FREYA_BUILD_FIELD_HEADER,
               &inner->headers, prefix);
    merge_list(target, FREYA_BUILD_FIELD_INCLUDE_DIRECTORY,
               &inner->include_directories, prefix);
    merge_list(target, FREYA_BUILD_FIELD_COMPILE_DEFINITION,
               &inner->compile_definitions, NULL);
    merge_list(target, FREYA_BUILD_FIELD_LINK_LIBRARY,
               &inner->link_libraries, NULL);
    merge_list(target, FREYA_BUILD_FIELD_WINDOWS_LINK_LIBRARY,
               &inner->windows_link_libraries, NULL);
    for (i = 0; i < inner->dependencies.count; i++) {
        char *dep = merged_name(
            declared->name, inner->dependencies.items[i]);
        graph_add_or_oom(target, FREYA_BUILD_FIELD_DEPENDENCY,
                         dep);
        free(dep);
    }
    if (inner->module_source != NULL) {
        if (!freya_build_target_set(&target->module_source,
                                    inner->module_source)) {
            freya_declared_oom();
        }
    }
    if (inner->precompile_header != NULL) {
        char *header = join2(prefix, inner->precompile_header);
        if (!freya_build_target_set(&target->precompile_header,
                                    header)) {
            freya_declared_oom();
        }
        free(header);
    }
    if (strcmp(inner->name, declared->name) == 0) {
        /* The declared target itself carries its profile
           and its ordering dependencies. */
        target->profile = declared->profile;
        target->profile_explicit = declared->profile_explicit;
        merge_list(target, FREYA_BUILD_FIELD_ORDER_DEPENDENCY,
                   &declared->deps, NULL);
    }
}

int freya_generate_declared_project(
    FreyaArena *arena, const FreyaDeclaredGraph *graph,
    FreyaBuildBackend backend, const char *custom_root_prefix,
    FreyaDiagList *diags, FreyaCppProject *out) {
    size_t i;
    int uses_support = 0;
    memset(out, 0, sizeof *out);
    if (!freya_build_graph_init(&out->graph, graph->project_name,
                                graph->build_file,
                                graph->profile)) {
        freya_declared_oom();
    }
    for (i = 0; i < graph->target_count; i++) {
        const FreyaDeclaredTarget *declared =
            &graph->targets[i];
        if (declared->kind == FREYA_DECLARED_TEST) {
            /* Test targets produce no artifact: freya build
               checked the entry during preparation, and
               freya test runs its test blocks. Rendering
               one as a binary would invent a main the
               entry does not declare. */
            continue;
        }
        if (declared->kind == FREYA_DECLARED_CUSTOM) {
            FreyaBuildTarget *target =
                freya_build_graph_add_target(
                    &out->graph, declared->name,
                    FREYA_BUILD_TARGET_CUSTOM_ACTION);
            size_t m;
            if (target == NULL) freya_declared_oom();
            target->profile = declared->profile;
            merge_list(target, FREYA_BUILD_FIELD_ARGV,
                       &declared->argv, NULL);
            merge_list(target, FREYA_BUILD_FIELD_ENV,
                       &declared->env, NULL);
            merge_list(target, FREYA_BUILD_FIELD_INPUT,
                       &declared->inputs,
                       custom_root_prefix == NULL ||
                               custom_root_prefix[0] == '\0'
                           ? NULL
                           : custom_root_prefix);
            merge_list(target, FREYA_BUILD_FIELD_OUTPUT,
                       &declared->outputs,
                       custom_root_prefix == NULL ||
                               custom_root_prefix[0] == '\0'
                           ? NULL
                           : custom_root_prefix);
            if (custom_root_prefix != NULL &&
                custom_root_prefix[0] != '\0' &&
                !freya_build_target_set(
                    &target->custom_root_prefix,
                    custom_root_prefix)) {
                freya_declared_oom();
            }
            merge_list(target,
                       FREYA_BUILD_FIELD_ORDER_DEPENDENCY,
                       &declared->deps, NULL);
            /* An input another custom action produces
               orders this action after its producer. */
            for (m = 0; m < declared->inputs.count; m++) {
                size_t k;
                for (k = 0; k < graph->target_count; k++) {
                    if (freya_declared_list_contains(
                            &graph->targets[k].outputs,
                            declared->inputs.items[m]) &&
                        !freya_declared_list_contains(
                            &target->order_dependencies,
                            graph->targets[k].name)) {
                        graph_add_or_oom(
                            target,
                            FREYA_BUILD_FIELD_ORDER_DEPENDENCY,
                            graph->targets[k].name);
                    }
                }
            }
            continue;
        }
        {
            FreyaArena *entry_arena = freya_arena_new();
            FreyaProgram program;
            FreyaDiagList entry_diags;
            FreyaCheckOptions check_options;
            FreyaCppProject project;
            FreyaCppProjectOptions options;
            char *entry_path = freya_declared_join_root(
                graph->root, declared->entry);
            char *prefix;
            size_t f;
            int status;
            freya_diag_init(&entry_diags);
            memset(&program, 0, sizeof program);
            status = freya_load_program(entry_arena, entry_path,
                                        &program, &entry_diags);
            if (status == 0) {
                memset(&check_options, 0, sizeof check_options);
                check_options.require_main =
                    declared->kind == FREYA_DECLARED_BINARY;
                check_options.include_tests = 0;
                check_options.entry_tests_only = 0;
                freya_check_with_options(entry_arena, &program,
                                         &entry_diags,
                                         check_options);
            }
            if (status != 0 ||
                freya_diag_has_errors(&entry_diags)) {
                size_t d;
                for (d = 0; d < entry_diags.items.count; d++) {
                    const FreyaDiag *item =
                        (const FreyaDiag *)freya_vec_get(
                            &entry_diags.items, d);
                    diags->current_file =
                        item->file == NULL ? entry_path
                                           : item->file;
                    freya_diag_add(arena, diags, item->span,
                        FREYA_DIAG_BUILD_CONFIG,
                                   "%s", item->message);
                    diags->current_file = NULL;
                }
                if (status == 2) {
                    freya_declared_diag(
                        arena, diags, graph->build_file,
                            FREYA_DIAG_BUILD_CONFIG,
                        "target '%s' entry '%s' does not "
                        "exist",
                        declared->name, declared->entry);
                }
                free(entry_path);
                freya_arena_free(entry_arena);
                freya_cpp_project_free(out);
                return 0;
            }
            options.backend = FREYA_BUILD_BACKEND_NATIVE;
            options.profile = declared->profile;
            options.project_name = declared->name;
            options.kind =
                declared->kind == FREYA_DECLARED_LIBRARY
                    ? FREYA_CPP_PROJECT_LIBRARY
                    : FREYA_CPP_PROJECT_BINARY;
            if (!freya_generate_cpp_project(
                    entry_arena, &program, entry_path, options,
                    &entry_diags, &project)) {
                size_t d;
                for (d = 0; d < entry_diags.items.count; d++) {
                    const FreyaDiag *item =
                        (const FreyaDiag *)freya_vec_get(
                            &entry_diags.items, d);
                    diags->current_file =
                        item->file == NULL ? entry_path
                                           : item->file;
                    freya_diag_add(arena, diags, item->span,
                        FREYA_DIAG_BUILD_CONFIG,
                                   "%s", item->message);
                    diags->current_file = NULL;
                }
                free(entry_path);
                freya_arena_free(entry_arena);
                freya_cpp_project_free(out);
                return 0;
            }
            if (project.uses_support_bundle) uses_support = 1;
            prefix = join2("gen/", declared->name);
            {
                char *with_slash = join2(prefix, "/");
                free(prefix);
                prefix = with_slash;
            }
            for (f = 0; f < project.file_count; f++) {
                char *path =
                    join2(prefix, project.files[f].path);
                project_add_file(out, path,
                                 project.files[f].content);
                project.files[f].content = NULL;
                free(path);
            }
            for (f = 0; f < project.graph.target_count; f++) {
                const FreyaBuildTarget *inner =
                    &project.graph.targets[f];
                if (inner->kind ==
                    FREYA_BUILD_TARGET_IMPORTED_ARCHIVE) {
                    continue; /* shared, added below */
                }
                merge_target(&out->graph, declared, inner,
                             prefix);
            }
            free(prefix);
            freya_cpp_project_free(&project);
            free(entry_path);
            freya_arena_free(entry_arena);
        }
    }
    if (uses_support) {
        FreyaBuildTarget *support =
            freya_build_graph_add_target(
                &out->graph, "freya_cpp_support",
                FREYA_BUILD_TARGET_IMPORTED_ARCHIVE);
        if (support == NULL) freya_declared_oom();
        if (!freya_build_target_set(
                &support->imported_location,
                "libfreya_cpp_support_bundle.a") ||
            !freya_build_target_set(
                &support->imported_location_windows,
                "freya_cpp_support_bundle.lib")) {
            freya_declared_oom();
        }
        graph_add_or_oom(support,
                         FREYA_BUILD_FIELD_WINDOWS_LINK_LIBRARY,
                         "ws2_32");
        graph_add_or_oom(support,
                         FREYA_BUILD_FIELD_WINDOWS_LINK_LIBRARY,
                         "crypt32");
        graph_add_or_oom(support,
                         FREYA_BUILD_FIELD_WINDOWS_LINK_LIBRARY,
                         "bcrypt");
    }
    out->graph.uses_support_bundle = uses_support;
    out->uses_support_bundle = uses_support;
    if (backend != FREYA_BUILD_BACKEND_NATIVE) {
        char *rendered =
            freya_build_graph_render(&out->graph, backend);
        const char *filename =
            freya_build_backend_filename(backend);
        if (rendered == NULL || filename == NULL) {
            freya_declared_diag(
                arena, diags, graph->build_file, FREYA_DIAG_BUILD_CONFIG,
                backend == FREYA_BUILD_BACKEND_BAZEL
                    ? "the bazel backend cannot render a "
                      "custom action with a declared "
                      "environment in V1; use the native "
                      "or cmake backend for that graph"
                    : "declared graph produced an invalid "
                      "build graph");
            freya_cpp_project_free(out);
            return 0;
        }
        project_add_file(out, filename, rendered);
    }
    if (backend == FREYA_BUILD_BACKEND_BAZEL) {
        char *module_name =
            freya_declared_copy_string(graph->project_name);
        char *content;
        size_t at;
        for (at = 0; module_name[at] != '\0'; at++) {
            unsigned char c = (unsigned char)module_name[at];
            module_name[at] =
                (islower(c) || isdigit(c) || c == '_')
                    ? (char)c
                    : '_';
            if (isupper(c)) {
                module_name[at] = (char)tolower(c);
            }
        }
        {
            char *head = join2(
                "# Generated by freya build from build.frey. "
                "Do not edit.\nmodule(name = \"",
                module_name);
            char *tail = join2(
                head,
                "\")\n\nbazel_dep(name = \"platforms\", "
                "version = \"1.1.0\")\n"
                "bazel_dep(name = \"rules_cc\", "
                "version = \"0.2.31\")\n");
            free(head);
            content = tail;
        }
        free(module_name);
        project_add_file(out, "MODULE.bazel", content);
    }
    return 1;
}
