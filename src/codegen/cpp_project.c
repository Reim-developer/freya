#include "codegen/internal.h"

#include <ctype.h>
#include <stdio.h>

/* Project generation: writes the generated pieces as a
   multi-file project and describes it with the intermediate
   build graph. The graph is the single source of truth -
   sources by module, dependencies, link libraries, defines,
   support-archive need, platform libraries - and the
   selected backend renderer turns it into CMakeLists.txt
   or BUILD.bazel. The future build.frey executor reads the
   same graph; nothing here knows CMake or Bazel semantics
   beyond asking the renderer for its file. */

static char *copy_string(const char *text) {
    size_t length = strlen(text) + 1;
    char *copy = (char *)malloc(length);
    if (copy == NULL) {
        fputs("freya: error[E1008]: out of memory\n", stderr);
        exit(2);
    }
    memcpy(copy, text, length);
    return copy;
}

static char *join_strings(const char *const *parts,
                          size_t count) {
    size_t length = 0;
    size_t i;
    char *result;
    char *at;
    for (i = 0; i < count; i++) length += strlen(parts[i]);
    result = (char *)malloc(length + 1);
    if (result == NULL) {
        fputs("freya: error[E1008]: out of memory\n", stderr);
        exit(2);
    }
    at = result;
    for (i = 0; i < count; i++) {
        size_t part = strlen(parts[i]);
        memcpy(at, parts[i], part);
        at += part;
    }
    *at = '\0';
    return result;
}

/* A target-safe name: letters, digits, underscore, and
   hyphen, never empty and never starting with a digit. */
static char *sanitize_name(const char *text) {
    size_t length = strlen(text);
    size_t i;
    char *name = (char *)malloc(length + 5);
    if (name == NULL) {
        fputs("freya: error[E1008]: out of memory\n", stderr);
        exit(2);
    }
    for (i = 0; i < length; i++) {
        unsigned char c = (unsigned char)text[i];
        name[i] = (isalnum(c) || c == '_' || c == '-')
                      ? (char)c
                      : '_';
    }
    name[length] = '\0';
    if (length == 0) {
        strcpy(name, "app");
    } else if (isdigit((unsigned char)name[0])) {
        memmove(name + 4, name, length + 1);
        memcpy(name, "app_", 4);
    }
    return name;
}

/* The stem of a path: basename without a .frey extension. */
static char *path_stem(const char *path) {
    const char *base = path;
    const char *slash = strrchr(path, '/');
    const char *backslash = strrchr(path, '\\');
    size_t length;
    char *stem;
    if (slash != NULL && slash >= base) base = slash + 1;
    if (backslash != NULL && backslash >= base) {
        base = backslash + 1;
    }
    length = strlen(base);
    if (length > 5 && strcmp(base + length - 5, ".frey") == 0) {
        length -= 5;
    }
    stem = (char *)malloc(length + 1);
    if (stem == NULL) {
        fputs("freya: error[E1008]: out of memory\n", stderr);
        exit(2);
    }
    memcpy(stem, base, length);
    stem[length] = '\0';
    return stem;
}

static void project_add_file(FreyaCppProject *project,
                             const char *path, char *content) {
    project->files = (FreyaCppProjectFile *)realloc(
        project->files,
        (project->file_count + 1) * sizeof *project->files);
    if (project->files == NULL) {
        fputs("freya: error[E1008]: out of memory\n", stderr);
        exit(2);
    }
    project->files[project->file_count].path =
        copy_string(path);
    project->files[project->file_count].content = content;
    project->file_count++;
}

static void graph_add(FreyaBuildTarget *target,
                      FreyaBuildField field,
                      const char *value) {
    if (!freya_build_target_add(target, field, value)) {
        fputs("freya: error[E1008]: out of memory\n", stderr);
        exit(2);
    }
}

void freya_cpp_project_free(FreyaCppProject *project) {
    size_t i;
    if (project == NULL) return;
    for (i = 0; i < project->file_count; i++) {
        free(project->files[i].path);
        free(project->files[i].content);
    }
    free(project->files);
    freya_build_graph_free(&project->graph);
    memset(project, 0, sizeof *project);
}

int freya_generate_cpp_project(FreyaArena *arena,
                               FreyaProgram *program,
                               const char *entry_path,
                               FreyaCppProjectOptions options,
                               FreyaDiagList *diags,
                               FreyaCppProject *out) {
    CppGenerated generated;
    char *project_name;
    char **module_targets;
    char **module_files;
    size_t i;
    memset(out, 0, sizeof *out);
    if (!cpp_generate_all(
            arena, program, entry_path,
            options.kind == FREYA_CPP_PROJECT_LIBRARY, diags,
            &generated)) {
        return 0;
    }
    if (options.project_name != NULL) {
        project_name = sanitize_name(options.project_name);
    } else {
        char *stem = path_stem(entry_path);
        project_name = sanitize_name(stem);
        free(stem);
    }
    if (strcmp(project_name, "freya_runtime") == 0 ||
        strcmp(project_name, "freya_cpp_support") == 0) {
        char *renamed = join_strings(
            (const char *const[]){project_name, "_app"}, 2);
        free(project_name);
        project_name = renamed;
    }
    module_targets = (char **)calloc(
        generated.module_count == 0 ? 1
                                    : generated.module_count,
        sizeof(char *));
    module_files = (char **)calloc(
        generated.module_count == 0 ? 1
                                    : generated.module_count,
        sizeof(char *));
    for (i = 0; i < generated.module_count; i++) {
        char *stem = path_stem(generated.module_sources[i]);
        char *clean = sanitize_name(stem);
        char index[32];
        free(stem);
        snprintf(index, sizeof index, "%zu", i);
        module_targets[i] = join_strings(
            (const char *const[]){"module_", index, "_", clean},
            4);
        module_files[i] = join_strings(
            (const char *const[]){"src/", module_targets[i],
                                  ".cpp"},
            3);
        free(clean);
        if (strcmp(module_targets[i], project_name) == 0) {
            char *renamed = join_strings(
                (const char *const[]){project_name, "_app"},
                2);
            free(project_name);
            project_name = renamed;
        }
    }

    /* The graph: runtime library, support archive when
       needed, one module library per module, executable. */
    if (!freya_build_graph_init(&out->graph, project_name,
                                entry_path, options.profile)) {
        fputs("freya: error[E1008]: out of memory\n", stderr);
        exit(2);
    }
    out->graph.uses_support_bundle =
        generated.uses_support_bundle;
    out->uses_support_bundle = generated.uses_support_bundle;
    if (options.kind != FREYA_CPP_PROJECT_LIBRARY) {
        FreyaBuildTarget *runtime =
            freya_build_graph_add_target(
                &out->graph, "freya_runtime",
                FREYA_BUILD_TARGET_RUNTIME_LIBRARY);
        graph_add(runtime, FREYA_BUILD_FIELD_SOURCE,
                  "src/freya_runtime.cpp");
        graph_add(runtime, FREYA_BUILD_FIELD_HEADER,
                  "src/freya_runtime.hpp");
        /* The program header is a header of the runtime
           target so every module unit and the executable
           see it through their dependency, including under
           Bazel's strict header sandbox. */
        graph_add(runtime, FREYA_BUILD_FIELD_HEADER,
                  "src/freya_program.hpp");
        graph_add(runtime,
                  FREYA_BUILD_FIELD_INCLUDE_DIRECTORY, "src");
        graph_add(runtime, FREYA_BUILD_FIELD_LINK_LIBRARY,
                  "threads");
        graph_add(runtime, FREYA_BUILD_FIELD_LINK_LIBRARY,
                  "dl");
        if (!freya_build_target_set(
                &runtime->precompile_header,
                "src/freya_runtime.hpp")) {
            fputs("freya: error[E1008]: out of memory\n", stderr);
            exit(2);
        }
    }
    if (generated.uses_support_bundle) {
        FreyaBuildTarget *support =
            freya_build_graph_add_target(
                &out->graph, "freya_cpp_support",
                FREYA_BUILD_TARGET_IMPORTED_ARCHIVE);
        if (!freya_build_target_set(
                &support->imported_location,
                "libfreya_cpp_support_bundle.a") ||
            !freya_build_target_set(
                &support->imported_location_windows,
                "freya_cpp_support_bundle.lib")) {
            fputs("freya: error[E1008]: out of memory\n", stderr);
            exit(2);
        }
        graph_add(support,
                  FREYA_BUILD_FIELD_WINDOWS_LINK_LIBRARY,
                  "ws2_32");
        graph_add(support,
                  FREYA_BUILD_FIELD_WINDOWS_LINK_LIBRARY,
                  "crypt32");
        graph_add(support,
                  FREYA_BUILD_FIELD_WINDOWS_LINK_LIBRARY,
                  "bcrypt");
    }
    if (options.kind == FREYA_CPP_PROJECT_LIBRARY) {
        /* One static archive carrying every generated
           unit, so the artifact is complete for a C++
           consumer; there is no main unit. */
        FreyaBuildTarget *library =
            freya_build_graph_add_target(
                &out->graph, project_name,
                FREYA_BUILD_TARGET_STATIC_LIBRARY);
        graph_add(library, FREYA_BUILD_FIELD_SOURCE,
                  "src/freya_runtime.cpp");
        for (i = 0; i < generated.module_count; i++) {
            graph_add(library, FREYA_BUILD_FIELD_SOURCE,
                      module_files[i]);
        }
        graph_add(library, FREYA_BUILD_FIELD_SOURCE,
                  "src/freya_helpers.cpp");
        graph_add(library, FREYA_BUILD_FIELD_HEADER,
                  "src/freya_runtime.hpp");
        graph_add(library, FREYA_BUILD_FIELD_HEADER,
                  "src/freya_program.hpp");
        graph_add(library,
                  FREYA_BUILD_FIELD_INCLUDE_DIRECTORY, "src");
        graph_add(library, FREYA_BUILD_FIELD_LINK_LIBRARY,
                  "threads");
        graph_add(library, FREYA_BUILD_FIELD_LINK_LIBRARY,
                  "dl");
        if (generated.uses_support_bundle) {
            graph_add(library,
                      FREYA_BUILD_FIELD_DEPENDENCY,
                      "freya_cpp_support");
        }
        if (!freya_build_target_set(
                &library->precompile_header,
                "src/freya_runtime.hpp")) {
            fputs("freya: error[E1008]: out of memory\n", stderr);
            exit(2);
        }
    }
    for (i = 0;
         options.kind != FREYA_CPP_PROJECT_LIBRARY &&
         i < generated.module_count;
         i++) {
        FreyaBuildTarget *module =
            freya_build_graph_add_target(
                &out->graph, module_targets[i],
                FREYA_BUILD_TARGET_MODULE_LIBRARY);
        graph_add(module, FREYA_BUILD_FIELD_SOURCE,
                  module_files[i]);
        graph_add(module, FREYA_BUILD_FIELD_DEPENDENCY,
                  "freya_runtime");
        if (!freya_build_target_set(
                &module->module_source,
                generated.module_sources[i])) {
            fputs("freya: error[E1008]: out of memory\n", stderr);
            exit(2);
        }
    }
    if (options.kind != FREYA_CPP_PROJECT_LIBRARY) {
        FreyaBuildTarget *executable =
            freya_build_graph_add_target(
                &out->graph, project_name,
                FREYA_BUILD_TARGET_EXECUTABLE);
        graph_add(executable, FREYA_BUILD_FIELD_SOURCE,
                  "src/main.cpp");
        graph_add(executable, FREYA_BUILD_FIELD_SOURCE,
                  "src/freya_helpers.cpp");
        for (i = 0; i < generated.module_count; i++) {
            graph_add(executable,
                      FREYA_BUILD_FIELD_DEPENDENCY,
                      module_targets[i]);
        }
        graph_add(executable, FREYA_BUILD_FIELD_DEPENDENCY,
                  "freya_runtime");
        if (generated.uses_support_bundle) {
            graph_add(executable,
                      FREYA_BUILD_FIELD_DEPENDENCY,
                      "freya_cpp_support");
        }
    }

    /* Files. The backend file is the renderer's output for
       the graph above; the native backend writes none, the
       executor consumes the graph. The rest are the
       generated pieces. */
    if (options.backend != FREYA_BUILD_BACKEND_NATIVE) {
        char *rendered = freya_build_graph_render(
            &out->graph, options.backend);
        const char *filename =
            freya_build_backend_filename(options.backend);
        if (rendered == NULL || filename == NULL) {
            freya_diag_add(arena, diags,
                           freya_span_make(0, 0, 1, 1),
                               FREYA_DIAG_CODEGEN_UNSUPPORTED,
                           "C++ project generation produced "
                           "an invalid build graph");
            freya_cpp_project_free(out);
            free(project_name);
            return 0;
        }
        project_add_file(out, filename, rendered);
    }
    if (options.backend == FREYA_BUILD_BACKEND_BAZEL) {
        /* A generated project is its own Bazel workspace.
           When vendoring the project into an existing
           workspace, remove MODULE.bazel and keep
           BUILD.bazel as a package. */
        char *module_name = copy_string(project_name);
        char *content;
        for (i = 0; module_name[i] != '\0'; i++) {
            unsigned char c = (unsigned char)module_name[i];
            module_name[i] =
                (islower(c) || isdigit(c) || c == '_')
                    ? (char)c
                    : '_';
            if (isupper(c)) {
                module_name[i] = (char)tolower(c);
            }
        }
        content = join_strings(
            (const char *const[]){
                "# Generated by freya build --target cpp "
                "--backend bazel. Do not edit.\n"
                "module(name = \"",
                module_name,
                "\")\n\n"
                "bazel_dep(name = \"platforms\", "
                "version = \"1.1.0\")\n"
                "bazel_dep(name = \"rules_cc\", "
                "version = \"0.2.31\")\n"},
            3);
        free(module_name);
        project_add_file(out, "MODULE.bazel", content);
    }
    {
        char *comment = join_strings(
            (const char *const[]){
                "// Generated by freya build --target cpp "
                "from ",
                entry_path, ". Do not edit.\n"},
            3);
        project_add_file(
            out, "src/freya_runtime.hpp",
            join_strings(
                (const char *const[]){
                    comment,
                    "// The generated C++ runtime: "
                    "template headers in\n"
                    "// dependency order, exactly the "
                    "templates this program\n"
                    "// needs. The reactor and blocking "
                    "pool definitions live\n"
                    "// in freya_runtime.cpp, the runtime "
                    "library target.\n"
                    "#pragma once\n\n",
                    generated.runtime_templates},
                3));
        project_add_file(
            out, "src/freya_runtime.cpp",
            join_strings(
                (const char *const[]){
                    comment,
                    "// The runtime library translation "
                    "unit: reactor and\n"
                    "// blocking-pool definitions, "
                    "compiled once.\n"
                    "#include \"freya_runtime.hpp\"\n\n",
                    generated.reactor_impl},
                3));
        project_add_file(
            out, "src/freya_program.hpp",
            join_strings(
                (const char *const[]){
                    comment,
                    "// Generated type definitions, "
                    "helper declarations, and\n"
                    "// function prototypes shared by "
                    "every module unit.\n"
                    "#pragma once\n\n"
                    "#include \"freya_runtime.hpp\"\n\n"
                    "namespace frt_gen {\n",
                    generated.program_decls,
                    "} // namespace frt_gen\n"},
                4));
        for (i = 0; i < generated.module_count; i++) {
            char *module_comment = join_strings(
                (const char *const[]){
                    "// Generated by freya build --target "
                    "cpp from module ",
                    generated.module_sources[i],
                    ". Do not edit.\n"
                    "#include \"freya_program.hpp\"\n\n"
                    "namespace frt_gen {\n"},
                3);
            project_add_file(
                out, module_files[i],
                join_strings(
                    (const char *const[]){
                        module_comment,
                        generated.module_texts[i],
                        "} // namespace frt_gen\n"},
                    3));
            free(module_comment);
        }
        project_add_file(
            out, "src/freya_helpers.cpp",
            join_strings(
                (const char *const[]){
                    comment,
                    "// Generated helper definitions, "
                    "the reflection registry,\n"
                    "// and the host registration table "
                    "when present.\n"
                    "#include \"freya_program.hpp\"\n\n",
                    generated.host_slots,
                    "namespace frt_gen {\n",
                    generated.helper_definitions,
                    "} // namespace frt_gen\n"},
                6));
        if (options.kind != FREYA_CPP_PROJECT_LIBRARY) {
        project_add_file(
            out, "src/main.cpp",
            join_strings(
                (const char *const[]){
                    comment,
                    "#include \"freya_program.hpp\"\n\n",
                    generated.main_wrapper},
                3));
        }
        free(comment);
    }
    for (i = 0; i < generated.module_count; i++) {
        free(module_targets[i]);
        free(module_files[i]);
    }
    free(module_targets);
    free(module_files);
    free(project_name);
    return 1;
}
