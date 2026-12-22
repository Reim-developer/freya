#include "build/internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* CMake backend renderer: reads the intermediate graph and
   writes CMakeLists.txt. CMake is one backend, not the
   product: every fact emitted here (targets, sources by
   module, dependencies, definitions, link libraries,
   support archive, profile) comes from the graph, so the
   Bazel renderer and the future native executor describe
   the same build. */

static void emit_list(BuildBuf *buf,
                      const FreyaBuildStringList *list) {
    size_t i;
    for (i = 0; i < list->count; i++) {
        build_buf_puts(buf, " ");
        build_buf_quoted(buf, list->items[i]);
    }
}

static int list_contains(const FreyaBuildStringList *list,
                         const char *value) {
    size_t i;
    for (i = 0; i < list->count; i++) {
        if (strcmp(list->items[i], value) == 0) return 1;
    }
    return 0;
}

static int graph_links_threads(const FreyaBuildGraph *graph) {
    size_t i;
    for (i = 0; i < graph->target_count; i++) {
        if (list_contains(&graph->targets[i].link_libraries,
                          "threads")) {
            return 1;
        }
    }
    return 0;
}

/* Abstract link libraries in CMake spelling: "threads" is
   Threads::Threads, "dl" is ${CMAKE_DL_LIBS} (empty where
   libc folds it in), anything else passes through. */
static void emit_link_libraries(BuildBuf *buf,
                                const FreyaBuildTarget *target) {
    size_t i;
    for (i = 0; i < target->link_libraries.count; i++) {
        const char *library = target->link_libraries.items[i];
        if (strcmp(library, "threads") == 0) {
            build_buf_puts(buf, " Threads::Threads");
        } else if (strcmp(library, "dl") == 0) {
            build_buf_puts(buf, " ${CMAKE_DL_LIBS}");
        } else {
            build_buf_puts(buf, " ");
            build_buf_quoted(buf, library);
        }
    }
}

static void emit_link_depends_file(BuildBuf *buf,
                                   const FreyaBuildTarget *target,
                                   const char *path) {
    build_buf_line(buf,
                   "set_property(TARGET %s APPEND PROPERTY "
                   "LINK_DEPENDS "
                   "\"${CMAKE_CURRENT_SOURCE_DIR}/%s\")",
                   target->name, path);
}

static void emit_link_depends_list(
    BuildBuf *buf, const FreyaBuildTarget *target,
    const FreyaBuildStringList *list) {
    size_t i;
    for (i = 0; i < list->count; i++) {
        emit_link_depends_file(buf, target, list->items[i]);
    }
}

/* Link and archive rules depend on the generated sources
   themselves, not only on the objects built from them. A
   changed generated file is stamped at the next whole
   second (see the CLI writer), so it is newer than every
   artifact built from its previous content; the object
   recompiled from it is not: a fast compile finishes in
   the same wall-clock second the previous executable was
   linked in, and a build tool comparing timestamps at
   second granularity (the macOS make) then sees the new
   object as no newer than the executable and skips the
   relink, leaving a stale binary. Depending on the source
   makes the link rule compare against the stamp instead.
   The executable depends on every generated source and
   header in the graph; a static library on its own, so
   its archive rule re-archives on the same terms. Object
   libraries have no link or archive rule and need none.
   Unchanged files keep their timestamps, so a no-op
   regeneration still relinks nothing. */
static void emit_link_depends(BuildBuf *buf,
                              const FreyaBuildGraph *graph,
                              const FreyaBuildTarget *target) {
    size_t i;
    if (target->kind == FREYA_BUILD_TARGET_MODULE_LIBRARY ||
        target->kind == FREYA_BUILD_TARGET_CUSTOM_ACTION ||
        target->kind ==
            FREYA_BUILD_TARGET_IMPORTED_ARCHIVE) {
        return;
    }
    build_buf_line(buf, "# The link/archive rule depends on "
                        "the generated sources, not only");
    build_buf_line(buf, "# the objects: a recompiled object "
                        "can share the previous");
    build_buf_line(buf, "# executable's second, and a "
                        "second-granularity build tool");
    build_buf_line(buf, "# would skip the relink. The "
                        "changed source's stamp cannot.");
    if (target->kind != FREYA_BUILD_TARGET_EXECUTABLE) {
        emit_link_depends_list(buf, target, &target->sources);
        emit_link_depends_list(buf, target, &target->headers);
        return;
    }
    for (i = 0; i < graph->target_count; i++) {
        const FreyaBuildTarget *other = &graph->targets[i];
        if (other->kind ==
            FREYA_BUILD_TARGET_IMPORTED_ARCHIVE) {
            continue;
        }
        emit_link_depends_list(buf, target, &other->sources);
        emit_link_depends_list(buf, target, &other->headers);
    }
}

/* A custom action: add_custom_command with the declared
   argv (environment through cmake -E env, never a shell),
   declared inputs as DEPENDS, and a custom target other
   targets order after. Outputs are declared root-relative
   and written under the source tree, where the declared
   graph names them. */
static void emit_custom_target(BuildBuf *buf,
                               const FreyaBuildTarget *target) {
    size_t i;
    build_buf_line(buf, "");
    build_buf_printf(buf, "add_custom_command(OUTPUT");
    for (i = 0; i < target->outputs.count; i++) {
        build_buf_printf(
            buf, " \"${CMAKE_CURRENT_SOURCE_DIR}/%s\"",
            target->outputs.items[i]);
    }
    build_buf_line(buf, "");
    /* Declared outputs may name a directory that does not
       exist yet; creating it is part of the action. */
    for (i = 0; i < target->outputs.count; i++) {
        const char *slash =
            strrchr(target->outputs.items[i], '/');
        if (slash != NULL) {
            build_buf_printf(
                buf,
                "  COMMAND ${CMAKE_COMMAND} -E "
                "make_directory "
                "\"${CMAKE_CURRENT_SOURCE_DIR}/%.*s\"\n",
                (int)(slash - target->outputs.items[i]),
                target->outputs.items[i]);
        }
    }
    build_buf_printf(buf, "  COMMAND");
    if (target->env.count > 0) {
        build_buf_printf(
            buf, " ${CMAKE_COMMAND} -E env");
        for (i = 0; i < target->env.count; i++) {
            build_buf_puts(buf, " ");
            build_buf_quoted(buf, target->env.items[i]);
        }
    }
    for (i = 0; i < target->argv.count; i++) {
        char root_spelling[1024];
        char *token;
        if (target->custom_root_prefix != NULL) {
            size_t prefix_length =
                strlen(target->custom_root_prefix);
            snprintf(root_spelling, sizeof root_spelling,
                     "${CMAKE_CURRENT_SOURCE_DIR}/%.*s",
                     (int)(prefix_length > 0 &&
                                   target->custom_root_prefix
                                           [prefix_length - 1] ==
                                       '/'
                               ? prefix_length - 1
                               : prefix_length),
                     target->custom_root_prefix);
        } else {
            snprintf(root_spelling, sizeof root_spelling,
                     "${CMAKE_CURRENT_SOURCE_DIR}");
        }
        token = build_substitute_placeholders(
            target, target->argv.items[i], root_spelling,
            "${CMAKE_CURRENT_BINARY_DIR}",
            "${CMAKE_CURRENT_SOURCE_DIR}/", "",
            "${CMAKE_CURRENT_SOURCE_DIR}/", "", NULL);
        build_buf_puts(buf, " ");
        build_buf_quoted(buf, token == NULL ? "" : token);
        free(token);
    }
    build_buf_line(buf, "");
    if (target->inputs.count > 0) {
        build_buf_printf(buf, "  DEPENDS");
        for (i = 0; i < target->inputs.count; i++) {
            build_buf_printf(
                buf, " \"${CMAKE_CURRENT_SOURCE_DIR}/%s\"",
                target->inputs.items[i]);
        }
        build_buf_line(buf, "");
    }
    build_buf_line(buf, "  COMMENT \"custom action %s\"",
                   target->name);
    build_buf_line(buf, "  VERBATIM)");
    build_buf_printf(buf, "add_custom_target(%s ALL DEPENDS",
                     target->name);
    for (i = 0; i < target->outputs.count; i++) {
        build_buf_printf(
            buf, " \"${CMAKE_CURRENT_SOURCE_DIR}/%s\"",
            target->outputs.items[i]);
    }
    build_buf_line(buf, ")");
}

static void emit_target(BuildBuf *buf,
                        const FreyaBuildGraph *graph,
                        const FreyaBuildTarget *target) {
    if (target->kind == FREYA_BUILD_TARGET_CUSTOM_ACTION) {
        emit_custom_target(buf, target);
        return;
    }
    build_buf_line(buf, "");
    if (target->kind == FREYA_BUILD_TARGET_IMPORTED_ARCHIVE) {
        build_buf_printf(buf, "add_library(%s STATIC IMPORTED",
                         target->name);
        build_buf_line(buf, " GLOBAL)");
        build_buf_line(buf, "if(WIN32)");
        build_buf_line(
            buf,
            "  set_target_properties(%s PROPERTIES "
            "IMPORTED_LOCATION "
            "\"${CMAKE_CURRENT_SOURCE_DIR}/%s\")",
            target->name, target->imported_location_windows);
        build_buf_line(buf, "else()");
        build_buf_line(
            buf,
            "  set_target_properties(%s PROPERTIES "
            "IMPORTED_LOCATION "
            "\"${CMAKE_CURRENT_SOURCE_DIR}/%s\")",
            target->name, target->imported_location);
        build_buf_line(buf, "endif()");
        if (target->windows_link_libraries.count > 0) {
            build_buf_line(buf, "if(WIN32)");
            build_buf_printf(
                buf, "  target_link_libraries(%s INTERFACE",
                target->name);
            emit_list(buf, &target->windows_link_libraries);
            build_buf_line(buf, ")");
            build_buf_line(buf, "endif()");
        }
        return;
    }
    if (target->kind == FREYA_BUILD_TARGET_EXECUTABLE) {
        build_buf_printf(buf, "add_executable(%s",
                         target->name);
    } else if (target->kind ==
               FREYA_BUILD_TARGET_MODULE_LIBRARY) {
        build_buf_printf(buf, "add_library(%s OBJECT",
                         target->name);
    } else {
        build_buf_printf(buf, "add_library(%s STATIC",
                         target->name);
    }
    emit_list(buf, &target->sources);
    emit_list(buf, &target->headers);
    build_buf_line(buf, ")");
    build_buf_line(buf,
                   "target_compile_features(%s PRIVATE "
                   "cxx_std_20)",
                   target->name);
    if (target->profile_explicit) {
        /* A declared per-target profile overrides the
           graph build type for this target only. */
        int debug =
            target->profile == FREYA_BUILD_PROFILE_DEBUG;
        build_buf_line(buf, "if(MSVC)");
        build_buf_line(
            buf, "  target_compile_options(%s PRIVATE %s)",
            target->name, debug ? "/Od" : "/O2");
        build_buf_line(buf, "else()");
        build_buf_line(
            buf, "  target_compile_options(%s PRIVATE %s)",
            target->name, debug ? "-O0" : "-O2");
        build_buf_line(buf, "endif()");
        if (!debug) {
            build_buf_line(
                buf,
                "target_compile_definitions(%s PRIVATE "
                "NDEBUG)",
                target->name);
        }
    }
    /* Whole-program optimization off per target, not only
       at directory scope: the Visual Studio generator
       otherwise leaves the property to the MSBuild Release
       defaults, which enable it, and the relink re-codegens
       this target. */
    build_buf_line(buf, "if(MSVC)");
    build_buf_line(buf,
                   "  target_compile_options(%s PRIVATE "
                   "/GL-)",
                   target->name);
    build_buf_line(buf,
                   "  set_target_properties(%s PROPERTIES "
                   "VS_GLOBAL_WholeProgramOptimization "
                   "false)",
                   target->name);
    build_buf_line(buf, "endif()");
    if (target->include_directories.count > 0) {
        const char *scope =
            target->kind == FREYA_BUILD_TARGET_RUNTIME_LIBRARY
                ? "PUBLIC"
                : "PRIVATE";
        build_buf_printf(buf,
                         "target_include_directories(%s %s",
                         target->name, scope);
        emit_list(buf, &target->include_directories);
        build_buf_line(buf, ")");
    }
    if (target->compile_definitions.count > 0) {
        build_buf_printf(buf,
                         "target_compile_definitions(%s "
                         "PRIVATE",
                         target->name);
        emit_list(buf, &target->compile_definitions);
        build_buf_line(buf, ")");
    }
    if (target->dependencies.count > 0 ||
        target->link_libraries.count > 0) {
        const char *scope =
            target->kind == FREYA_BUILD_TARGET_RUNTIME_LIBRARY
                ? "PUBLIC"
                : "PRIVATE";
        build_buf_printf(buf, "target_link_libraries(%s %s",
                         target->name, scope);
        emit_list(buf, &target->dependencies);
        emit_link_libraries(buf, target);
        build_buf_line(buf, ")");
    }
    if (target->precompile_header != NULL) {
        /* One precompiled runtime header shared by every
           translation unit. MSVC precompiled headers are
           not shared across object libraries, so the
           sharing is for the other compilers; MSVC builds
           the same graph without it. */
        build_buf_line(buf, "if(NOT MSVC)");
        build_buf_line(buf,
                       "  target_precompile_headers(%s "
                       "PUBLIC \"%s\")",
                       target->name, target->precompile_header);
        build_buf_line(buf, "endif()");
    } else {
        /* Reuse the runtime library's precompiled header
           where the graph declares one. */
        size_t i;
        for (i = 0; i < target->dependencies.count; i++) {
            const FreyaBuildTarget *dependency =
                freya_build_graph_find(
                    graph, target->dependencies.items[i]);
            if (dependency != NULL &&
                dependency->precompile_header != NULL) {
                build_buf_line(buf, "if(NOT MSVC)");
                build_buf_line(
                    buf,
                    "  target_precompile_headers(%s "
                    "REUSE_FROM %s)",
                    target->name, dependency->name);
                build_buf_line(buf, "endif()");
                break;
            }
        }
    }
    emit_link_depends(buf, graph, target);
    if (target->order_dependencies.count > 0) {
        /* Declared Freya dependencies order the build
           without linking: code generation already
           includes the dependency modules. */
        build_buf_printf(buf, "add_dependencies(%s",
                         target->name);
        emit_list(buf, &target->order_dependencies);
        build_buf_line(buf, ")");
    }
}

char *freya_build_render_cmake(const FreyaBuildGraph *graph) {
    BuildBuf buf;
    size_t i;
    build_buf_init(&buf);
    build_buf_line(&buf,
                   "# Generated by freya build --target cpp "
                   "from %s. Do not edit.",
                   graph->entry_module);
    build_buf_line(&buf, "# Backend: cmake (explicitly "
                         "selected). The target graph is the "
                         "source of truth;");
    build_buf_line(&buf, "# this file is one rendering of "
                         "it.");
    build_buf_line(&buf, "cmake_minimum_required(VERSION "
                         "3.20)");
    build_buf_line(&buf, "project(%s CXX)",
                   graph->project_name);
    build_buf_line(&buf, "");
    build_buf_line(&buf, "# The graph profile is the default "
                         "build type; an explicit");
    build_buf_line(&buf, "# -DCMAKE_BUILD_TYPE=... at "
                         "configure time overrides it.");
    build_buf_line(&buf,
                   "if(NOT CMAKE_BUILD_TYPE AND NOT "
                   "CMAKE_CONFIGURATION_TYPES)");
    build_buf_line(&buf, "  set(CMAKE_BUILD_TYPE %s CACHE "
                         "STRING \"\" FORCE)",
                   graph->profile == FREYA_BUILD_PROFILE_DEBUG
                       ? "Debug"
                       : "Release");
    build_buf_line(&buf, "endif()");
    build_buf_line(&buf, "set(CMAKE_CXX_STANDARD 20)");
    build_buf_line(&buf,
                   "set(CMAKE_CXX_STANDARD_REQUIRED ON)");
    build_buf_line(&buf, "set(CMAKE_CXX_EXTENSIONS OFF)");
    /* Link-time code generation stays off in every profile:
       it re-codegens the executable target's units on each
       relink, defeating the one-module incremental rebuild
       the graph exists for, and some Visual Studio versions
       enable it by default in Release when the project does
       not say otherwise. The profile selects the build
       type; it never selects LTCG implicitly. */
    build_buf_line(&buf, "");
    build_buf_line(&buf, "# No link-time code generation: it "
                         "would re-codegen the");
    build_buf_line(&buf, "# executable target on every "
                         "relink, defeating the");
    build_buf_line(&buf, "# one-module incremental rebuild.");
    build_buf_line(&buf,
                   "set(CMAKE_INTERPROCEDURAL_OPTIMIZATION "
                   "OFF)");
    build_buf_line(&buf, "if(MSVC)");
    build_buf_line(&buf, "  add_compile_options(/GL-)");
    build_buf_line(&buf, "  add_link_options(/LTCG:OFF)");
    build_buf_line(&buf, "endif()");
    if (graph->uses_support_bundle) {
        build_buf_line(&buf, "");
        build_buf_line(&buf,
                       "# The bundled support archive is "
                       "built against the static");
        build_buf_line(&buf,
                       "# MSVC runtime; match it so the "
                       "link is one runtime.");
        build_buf_line(&buf, "if(MSVC)");
        build_buf_line(&buf,
                       "  set(CMAKE_MSVC_RUNTIME_LIBRARY "
                       "\"MultiThreaded$<$<CONFIG:Debug>:"
                       "Debug>\")");
        build_buf_line(&buf, "endif()");
    }
    if (graph_links_threads(graph)) {
        build_buf_line(&buf, "");
        build_buf_line(&buf,
                       "find_package(Threads REQUIRED)");
    }
    for (i = 0; i < graph->target_count; i++) {
        emit_target(&buf, graph, &graph->targets[i]);
    }
    return build_buf_take(&buf);
}
