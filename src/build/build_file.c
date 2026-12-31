#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "build/declared_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freya/bytecode.h"
#include "freya/value.h"
#include "freya/vm.h"

/* Sandboxed build.frey analysis: the only phase that runs
   build-file code, and it runs with no capabilities, so
   the graph it returns is a pure function of the build
   file text. See include/freya/build_file.h. */

static int extract_string_list(const FreyaValue *value,
                               FreyaBuildStringList *list) {
    size_t i;
    if (value == NULL || value->kind != FREYA_TYPE_ARRAY) {
        return 0;
    }
    for (i = 0; i < value->array->length; i++) {
        const char *text =
            freya_declared_value_string(&value->array->items[i]);
        if (text == NULL) return 0;
        freya_declared_list_add_or_oom(list, text);
    }
    return 1;
}

/* The host-seeded builder: no declared targets and an
   empty module tree. The maps are shared state the
   builder methods write through; see std/build.frey. The
   seeded maps carry the SHARED form their field types
   declare. */
static FreyaValue seed_builder(
    const FreyaIrStructDecl *builder_decl) {
    FreyaValue builder = freya_value_struct(builder_decl);
    size_t f;
    for (f = 0; f < builder_decl->fields.count; f++) {
        const FreyaIrStructField *field =
            (const FreyaIrStructField *)freya_vec_get(
                &builder_decl->fields, f);
        if (strcmp(field->name, "declared") == 0 ||
            strcmp(field->name, "module_entries") == 0) {
            builder.struct_fields[f] = freya_vm_map_new();
            builder.struct_fields[f].value_aux =
                FREYA_VALUE_SHARED;
        }
    }
    return builder;
}

int freya_analyze_build_file(FreyaArena *arena, const char *path,
                             FreyaDeclaredGraph *graph_out,
                             FreyaDiagList *diags) {
    FreyaCompiledProgram *compiled = NULL;
    FreyaValue result = freya_value_void();
    const char *slash;
    const char *backslash;
    size_t i;
    int status;
    int ok = 1;

    memset(graph_out, 0, sizeof *graph_out);
    graph_out->build_file = freya_declared_copy_string(path);
    slash = strrchr(path, '/');
    backslash = strrchr(path, '\\');
    if (backslash != NULL &&
        (slash == NULL || backslash > slash)) {
        slash = backslash;
    }
    graph_out->root =
        slash == NULL ? freya_declared_copy_string(".")
                      : freya_declared_copy_range(
                            path, (size_t)(slash - path));
    if (graph_out->build_file == NULL ||
        graph_out->root == NULL) {
        freya_declared_oom();
    }
    if (graph_out->root[0] == '\0') {
        free(graph_out->root);
        graph_out->root = freya_declared_copy_string("/");
    }

    status = freya_declared_run_sandbox(
        arena, path, "std::build", "build", "targets",
        "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph",
        ".Builder", seed_builder, diags, &result, &compiled);
    if (status != 0) return status;

    /* Extract the returned Graph value into owned data. */
    {
        const FreyaValue *targets_value;
        if (result.kind != FREYA_TYPE_STRUCT ||
            !freya_declared_name_has_suffix(
                result.struct_decl->name, ".Graph")) {
            freya_declared_diag(arena, diags, path,
                                FREYA_DIAG_BUILD_CONFIG,
                                "targets must return a "
                                "build::Graph");
            freya_value_release(result);
            freya_compiled_program_free(compiled);
            return 1;
        }
        if (!extract_string_list(
                freya_declared_struct_field(&result, "modules"),
                &graph_out->modules)) {
            freya_declared_diag(arena, diags, path,
                                FREYA_DIAG_BUILD_CONFIG,
                                "build graph modules field is "
                                "not a string list");
            ok = 0;
        }
        targets_value =
            freya_declared_struct_field(&result, "targets");
        if (targets_value == NULL ||
            targets_value->kind != FREYA_TYPE_ARRAY) {
            freya_declared_diag(arena, diags, path,
                                FREYA_DIAG_BUILD_CONFIG,
                                "build graph targets field is "
                                "not a target list");
            ok = 0;
        } else {
            for (i = 0; i < targets_value->array->length; i++) {
                const FreyaValue *item =
                    &targets_value->array->items[i];
                FreyaDeclaredTarget *target;
                const char *name;
                const char *entry;
                if (item->kind != FREYA_TYPE_STRUCT ||
                    !freya_declared_name_has_suffix(
                        item->struct_decl->name, ".Target")) {
                    freya_declared_diag(
                        arena, diags, path,
                        FREYA_DIAG_BUILD_CONFIG,
                        "build graph target %zu is not a "
                        "build::Target",
                        i);
                    ok = 0;
                    continue;
                }
                target =
                    freya_declared_graph_add_target(graph_out);
                name = freya_declared_value_string(
                    freya_declared_struct_field(item, "name"));
                target->name = freya_declared_copy_string(
                    name == NULL ? "" : name);
                entry = freya_declared_value_string(
                    freya_declared_struct_field(item, "entry"));
                target->entry =
                    entry == NULL || entry[0] == '\0'
                        ? NULL
                        : freya_declared_copy_string(entry);
            }
        }
    }
    freya_value_release(result);
    freya_compiled_program_free(compiled);
    if (!ok) return 1;

    /* Target name totals and seen counts replace the
       pairwise duplicate scan, quadratic in a generated
       graph's target count. Diagnostics keep their order
       and multiplicity: one duplicate diagnostic per later
       declaration of the same name, at the earlier
       declaration. */
    {
        FreyaNameIndex totals;
        FreyaNameIndex seen;
        freya_name_index_init(&totals, graph_out->target_count);
        freya_name_index_init(&seen, graph_out->target_count);
        for (i = 0; i < graph_out->target_count; i++) {
            const char *name = graph_out->targets[i].name;
            size_t count = 0;
            if (name == NULL) {
                continue;
            }
            (void)freya_name_index_get(&totals, name, &count);
            freya_name_index_put(&totals, name, count + 1,
                                 NULL, NULL);
        }
        for (i = 0; i < graph_out->target_count; i++) {
            size_t total = 0;
            size_t passed = 0;
            if (!freya_declared_validate_target(
                    arena, diags, path,
                    &graph_out->targets[i])) {
                ok = 0;
            }
            (void)freya_name_index_get(
                &totals, graph_out->targets[i].name, &total);
            (void)freya_name_index_get(
                &seen, graph_out->targets[i].name, &passed);
            if (graph_out->targets[i].name != NULL) {
                freya_name_index_put(
                    &seen, graph_out->targets[i].name,
                    passed + 1, NULL, NULL);
            }
            while (total > passed + 1) {
                passed++;
                freya_declared_diag(
                    arena, diags, path,
                    FREYA_DIAG_BUILD_CONFIG,
                    "duplicate build target '%s'",
                    graph_out->targets[i].name);
                ok = 0;
            }
        }
        freya_name_index_free(&totals);
        freya_name_index_free(&seen);
    }
    if (ok && !freya_declared_validate_modules(
                  arena, diags, path, graph_out)) {
        ok = 0;
    }
    if (!ok) return 1;

    /* The declared package dependencies. deps.frey is
       analyzed in its sandbox when present; a freya.toml
       is not read. */
    {
        char *deps_path = freya_declared_join_root(
            graph_out->root, "deps.frey");
        char *toml_path = freya_declared_join_root(
            graph_out->root, "freya.toml");
        if (freya_declared_file_exists(toml_path)) {
            freya_declared_diag(arena, diags, path,
                                FREYA_DIAG_BUILD_CONFIG,
                                "freya.toml is not read");
            ok = 0;
        }
        if (freya_declared_file_exists(deps_path)) {
            FreyaDepsManifest manifest;
            if (freya_analyze_deps_file(arena, deps_path,
                                        &manifest,
                                        diags) != 0) {
                ok = 0;
            } else {
                size_t d;
                for (d = 0; d < manifest.dependency_count;
                     d++) {
                    freya_declared_list_add_or_oom(
                        &graph_out->package_dependencies,
                        manifest.dependencies[d].name);
                }
            }
            freya_deps_manifest_free(&manifest);
        }
        free(deps_path);
        free(toml_path);
    }
    if (!ok) return 1;
    return 0;
}
