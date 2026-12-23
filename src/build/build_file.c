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

/* ---- Graph extraction from the analysis result ---- */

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

static int parse_backend(const char *text,
                         FreyaBuildBackend *backend) {
    if (strcmp(text, "cmake") == 0) {
        *backend = FREYA_BUILD_BACKEND_CMAKE;
    } else if (strcmp(text, "bazel") == 0) {
        *backend = FREYA_BUILD_BACKEND_BAZEL;
    } else if (strcmp(text, "native") == 0) {
        *backend = FREYA_BUILD_BACKEND_NATIVE;
    } else {
        return 0;
    }
    return 1;
}

static int parse_profile(const char *text,
                         FreyaBuildProfile *profile) {
    if (strcmp(text, "debug") == 0) {
        *profile = FREYA_BUILD_PROFILE_DEBUG;
    } else if (strcmp(text, "release") == 0) {
        *profile = FREYA_BUILD_PROFILE_RELEASE;
    } else {
        return 0;
    }
    return 1;
}

/* Validates one extracted target in place: name, kind,
   declared paths, dependency labels, environment entries,
   and the custom-action contract. Returns 1 when valid. */
/* The host-seeded builder: no declared targets, CMake
   backend, Release profile. The settings array is shared
   state the builder methods write through; see
   std/build.frey. */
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
        } else if (strcmp(field->name, "settings") == 0) {
            static const char *const defaults[16] = {
                "cmake", "release", "", "", "", "", "",
                "4", "", "hermetic", "no-daemon", "reactor",
                "", "", "", ""};
            FreyaValue settings = freya_value_array(16);
            size_t k;
            for (k = 0; k < 16; k++) {
                settings.array->items[k] =
                    freya_value_string(defaults[k],
                                       strlen(defaults[k]));
            }
            builder.struct_fields[f] = settings;
        }
    }
    return builder;
}

/* One duplicate custom-output pair, by occurrence order
   across the graph. */
typedef struct {
    size_t first;
    size_t second;
    const char *output;
    const char *first_target;
    const char *second_target;
} OutputDup;

static int output_dup_order(const void *left, const void *right) {
    const OutputDup *a = (const OutputDup *)left;
    const OutputDup *b = (const OutputDup *)right;
    if (a->first != b->first) {
        return a->first < b->first ? -1 : 1;
    }
    if (a->second != b->second) {
        return a->second < b->second ? -1 : 1;
    }
    return 0;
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
                      : freya_declared_copy_range(path, (size_t)(slash - path));
    if (graph_out->build_file == NULL ||
        graph_out->root == NULL) {
        freya_declared_oom();
    }
    if (graph_out->root[0] == '\0') {
        free(graph_out->root);
        graph_out->root = freya_declared_copy_string("/");
    }
    graph_out->backend = FREYA_BUILD_BACKEND_CMAKE;
    graph_out->profile = FREYA_BUILD_PROFILE_RELEASE;

    status = freya_declared_run_sandbox(
        arena, path, "std::build", "build", "targets",
        "public function targets(b: build::Builder) -> "
        "build::Graph",
        ".Builder", seed_builder, diags, &result, &compiled);
    if (status != 0) return status;

    /* Extract the returned Graph value into owned data. */
    {
        const FreyaValue *backend_value;
        const FreyaValue *profile_value;
        const FreyaValue *targets_value;
        const char *backend_text;
        const char *profile_text;
        if (result.kind != FREYA_TYPE_STRUCT ||
            !freya_declared_name_has_suffix(result.struct_decl->name,
                             ".Graph")) {
            freya_declared_diag(arena, diags, path, FREYA_DIAG_BUILD_CONFIG,
                 "targets must return a build::Graph");
            freya_value_release(result);
            freya_compiled_program_free(compiled);
            return 1;
        }
        if (!extract_string_list(
                freya_declared_struct_field(&result, "modules"),
                &graph_out->modules)) {
            freya_declared_diag(arena, diags, path, FREYA_DIAG_BUILD_CONFIG,
                 "build graph modules field is not a string "
                 "list");
            ok = 0;
        }
        backend_value = freya_declared_struct_field(&result, "backend");
        profile_value = freya_declared_struct_field(&result, "profile");
        targets_value = freya_declared_struct_field(&result, "targets");
        backend_text = freya_declared_value_string(backend_value);
        profile_text = freya_declared_value_string(profile_value);
        if (backend_text == NULL ||
            !parse_backend(backend_text, &graph_out->backend)) {
            freya_declared_diag(arena, diags, path, FREYA_DIAG_BUILD_CONFIG,
                 "build graph backend '%s' is not available "
                 "in this version; select "
                 "build::Backend::CMake, "
                 "build::Backend::Bazel, or "
                 "build::Backend::Native",
                 backend_text == NULL ? "" : backend_text);
            ok = 0;
        }
        if (profile_text == NULL ||
            !parse_profile(profile_text, &graph_out->profile)) {
            freya_declared_diag(arena, diags, path, FREYA_DIAG_BUILD_CONFIG,
                 "build graph profile '%s' is unknown; "
                 "select build::Profile::Debug or "
                 "build::Profile::Release",
                 profile_text == NULL ? "" : profile_text);
            ok = 0;
        }
        {
            const FreyaValue *config_value =
                freya_declared_struct_field(&result, "config");
            if (config_value != NULL &&
                config_value->kind == FREYA_TYPE_ARRAY &&
                config_value->array->length >= 14) {
                char **slots[6] = {
                    &graph_out->toolchain, &graph_out->cxx,
                    &graph_out->ar, &graph_out->target_triple,
                    &graph_out->sysroot, &graph_out->cache_dir};
                static const size_t indices[6] = {2, 3, 4, 5, 6, 8};
                size_t k;
                for (k = 0; k < 6; k++) {
                    const char *text = freya_declared_value_string(
                        &config_value->array->items[indices[k]]);
                    if (text != NULL && text[0] != '\0') {
                        *slots[k] =
                            freya_declared_copy_string(text);
                    }
                }
                {
                    const char *jobs = freya_declared_value_string(
                        &config_value->array->items[7]);
                    graph_out->jobs =
                        jobs == NULL ? 4 : atoi(jobs);
                    if (graph_out->jobs < 1 ||
                        graph_out->jobs > 1024) {
                        freya_declared_diag(
                            arena, diags, path, FREYA_DIAG_BUILD_CONFIG,
                            "build config jobs '%s' is out of "
                            "range 1..1024",
                            jobs == NULL ? "" : jobs);
                        ok = 0;
                    }
                }
                graph_out->hermetic =
                    strcmp(freya_declared_value_string(
                               &config_value->array->items[9]),
                           "hermetic") == 0;
                graph_out->daemon =
                    strcmp(freya_declared_value_string(
                               &config_value->array->items[10]),
                           "daemon") == 0;
                {
                    const char *async_runtime = freya_declared_value_string(
                        &config_value->array->items[11]);
                    graph_out->async_runtime =
                        freya_declared_copy_string(
                            async_runtime == NULL
                                ? "reactor"
                                : async_runtime);
                    if (strcmp(graph_out->async_runtime,
                               "reactor") != 0 &&
                        strcmp(graph_out->async_runtime,
                               "thread-pool") != 0) {
                        freya_declared_diag(
                            arena, diags, path, FREYA_DIAG_BUILD_CONFIG,
                            "build config async runtime '%s' "
                            "is unknown; select reactor or "
                            "thread-pool",
                            graph_out->async_runtime);
                        ok = 0;
                    }
                }
                {
                    const char *remote_url =
                        freya_declared_value_string(
                            &config_value->array->items[12]);
                    const char *remote_auth =
                        freya_declared_value_string(
                            &config_value->array->items[13]);
                    char remote_error[256];
                    if (remote_url != NULL &&
                        remote_url[0] != '\0') {
                        graph_out->remote_cache_url =
                            freya_declared_copy_string(
                                remote_url);
                    }
                    if (remote_auth != NULL &&
                        remote_auth[0] != '\0') {
                        graph_out->remote_cache_auth_env =
                            freya_declared_copy_string(
                                remote_auth);
                    }
                    if (!freya_remote_cache_validate(
                            graph_out->remote_cache_url,
                            graph_out->remote_cache_auth_env,
                            remote_error,
                            sizeof remote_error)) {
                        freya_declared_diag(arena, diags,
                                           path, FREYA_DIAG_BUILD_CONFIG, "%s",
                                           remote_error);
                        ok = 0;
                    }
                }
                if (config_value->array->length >= 16) {
                    const char *worker_address =
                        freya_declared_value_string(
                            &config_value->array->items[14]);
                    const char *worker_auth =
                        freya_declared_value_string(
                            &config_value->array->items[15]);
                    char worker_error[256];
                    if (worker_address != NULL &&
                        worker_address[0] != '\0') {
                        graph_out->remote_worker_address =
                            freya_declared_copy_string(
                                worker_address);
                    }
                    if (worker_auth != NULL &&
                        worker_auth[0] != '\0') {
                        graph_out->remote_worker_auth_env =
                            freya_declared_copy_string(
                                worker_auth);
                    }
                    if (!freya_remote_worker_validate(
                            graph_out->remote_worker_address,
                            graph_out->remote_worker_auth_env,
                            worker_error,
                            sizeof worker_error)) {
                        freya_declared_diag(arena, diags,
                                           path, FREYA_DIAG_BUILD_CONFIG, "%s",
                                           worker_error);
                        ok = 0;
                    }
                }
            }
        }
        if (targets_value == NULL ||
            targets_value->kind != FREYA_TYPE_ARRAY ||
            targets_value->array->length == 0) {
            freya_declared_diag(arena, diags, path, FREYA_DIAG_BUILD_CONFIG,
                 "build graph declares no targets");
            ok = 0;
        } else {
            for (i = 0; i < targets_value->array->length; i++) {
                const FreyaValue *item =
                    &targets_value->array->items[i];
                FreyaDeclaredTarget *target;
                const char *kind;
                const char *profile;
                if (item->kind != FREYA_TYPE_STRUCT ||
                    !freya_declared_name_has_suffix(item->struct_decl->name,
                                     ".Target")) {
                    freya_declared_diag(arena, diags, path,
                        FREYA_DIAG_BUILD_CONFIG,
                         "build graph target %zu is not a "
                         "build::Target",
                         i);
                    ok = 0;
                    continue;
                }
                target = freya_declared_graph_add_target(graph_out);
                target->name = freya_declared_copy_string(
                    freya_declared_value_string(freya_declared_struct_field(item, "name")) ==
                            NULL
                        ? ""
                        : freya_declared_value_string(
                              freya_declared_struct_field(item, "name")));
                kind = freya_declared_value_string(freya_declared_struct_field(item, "kind"));
                if (kind != NULL &&
                    strcmp(kind, "binary") == 0) {
                    target->kind = FREYA_DECLARED_BINARY;
                } else if (kind != NULL &&
                           strcmp(kind, "library") == 0) {
                    target->kind = FREYA_DECLARED_LIBRARY;
                } else if (kind != NULL &&
                           strcmp(kind, "test") == 0) {
                    target->kind = FREYA_DECLARED_TEST;
                } else if (kind != NULL &&
                           strcmp(kind, "custom") == 0) {
                    target->kind = FREYA_DECLARED_CUSTOM;
                } else {
                    freya_declared_diag(arena, diags, path,
                        FREYA_DIAG_BUILD_CONFIG,
                         "target '%s' kind '%s' is unknown; "
                         "declare it with freya_binary, "
                         "freya_library, freya_test, or "
                         "custom_action",
                         target->name,
                         kind == NULL ? "" : kind);
                    ok = 0;
                }
                {
                    const char *entry = freya_declared_value_string(
                        freya_declared_struct_field(item, "entry"));
                    target->entry =
                        entry == NULL || entry[0] == '\0'
                            ? NULL
                            : freya_declared_copy_string(entry);
                }
                if (!extract_string_list(
                        freya_declared_struct_field(item, "deps"),
                        &target->deps) ||
                    !extract_string_list(
                        freya_declared_struct_field(item, "srcs"),
                        &target->srcs) ||
                    !extract_string_list(
                        freya_declared_struct_field(item, "argv"),
                        &target->argv) ||
                    !extract_string_list(
                        freya_declared_struct_field(item, "env"),
                        &target->env) ||
                    !extract_string_list(
                        freya_declared_struct_field(item, "inputs"),
                        &target->inputs) ||
                    !extract_string_list(
                        freya_declared_struct_field(item, "outputs"),
                        &target->outputs)) {
                    freya_declared_diag(arena, diags, path,
                        FREYA_DIAG_BUILD_CONFIG,
                         "target '%s' has a field that is "
                         "not a string list",
                         target->name);
                    ok = 0;
                }
                profile =
                    freya_declared_value_string(freya_declared_struct_field(item, "profile"));
                if (profile != NULL && profile[0] != '\0') {
                    target->profile_explicit = 1;
                    if (!parse_profile(profile,
                                       &target->profile)) {
                        freya_declared_diag(arena, diags, path,
                            FREYA_DIAG_BUILD_CONFIG,
                             "target '%s' profile '%s' is "
                             "unknown",
                             target->name, profile);
                        ok = 0;
                    }
                }
            }
        }
    }
    freya_value_release(result);
    freya_compiled_program_free(compiled);
    if (!ok) return 1;

    /* Target name totals and seen counts replace the
       pairwise duplicate scan and the linear dependency
       lookup, both quadratic in a generated graph's target
       count. Diagnostics keep their order and multiplicity:
       one duplicate diagnostic per later declaration of the
       same name, at the earlier declaration. */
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
            freya_name_index_put(&totals, name, count + 1, NULL,
                                 NULL);
        }
        for (i = 0; i < graph_out->target_count; i++) {
            size_t j;
            size_t total = 0;
            size_t passed = 0;
            if (!freya_declared_validate_target(
                    arena, diags, path, &graph_out->targets[i],
                    graph_out->profile)) {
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
                    arena, diags, path, FREYA_DIAG_BUILD_CONFIG,
                    "duplicate build target '%s'",
                    graph_out->targets[i].name);
                ok = 0;
            }
            for (j = 0; j < graph_out->targets[i].deps.count;
                 j++) {
                const char *dep =
                    graph_out->targets[i].deps.items[j];
                if (strcmp(dep, graph_out->targets[i].name) ==
                    0) {
                    freya_declared_diag(
                        arena, diags, path, FREYA_DIAG_BUILD_GRAPH,
                        "build target '%s' depends on itself",
                        dep);
                    ok = 0;
                } else if (!freya_name_index_get(&totals, dep,
                                                 NULL)) {
                    freya_declared_diag(
                        arena, diags, path,
                        FREYA_DIAG_BUILD_CONFIG,
                        "build target '%s' depends on unknown "
                        "target '%s'; declare it in the same "
                        "build file",
                        graph_out->targets[i].name, dep);
                    ok = 0;
                } else if (graph_out->targets[i].kind !=
                               FREYA_DECLARED_TEST &&
                           freya_declared_graph_find(
                               graph_out, dep)
                                   ->kind ==
                               FREYA_DECLARED_TEST) {
                    freya_declared_diag(
                        arena, diags, path,
                        FREYA_DIAG_BUILD_GRAPH,
                        "build target '%s' depends on test "
                        "target '%s'; a test target builds "
                        "no artifact to depend on, so only "
                        "another test target may name it "
                        "in deps",
                        graph_out->targets[i].name, dep);
                    ok = 0;
                }
            }
        }
        freya_name_index_free(&totals);
        freya_name_index_free(&seen);
    }
    /* A custom output may be declared once across the
       graph: two actions writing one file is a race the
       graph must not describe. Previous occurrences are
       indexed by output name instead of rescanning every
       output pair; duplicate events are then sorted by
       first and second occurrence, the order the pairwise
       scan diagnosed them in. */
    {
        FreyaNameIndex previous;
        size_t *occurrence_previous;
        size_t occurrence_count = 0;
        size_t occurrence_at = 0;
        OutputDup *events = NULL;
        size_t event_count = 0;
        size_t event_capacity = 0;
        for (i = 0; i < graph_out->target_count; i++) {
            occurrence_count +=
                graph_out->targets[i].outputs.count;
        }
        occurrence_previous = (size_t *)freya_arena_alloc(
            arena, sizeof(size_t) *
                       (occurrence_count == 0
                            ? 1
                            : occurrence_count));
        /* Parallel occurrence records, indexed by the same
           sequence number occurrence_previous chains. */
        {
            const char **occurrence_targets =
                (const char **)freya_arena_alloc(
                    arena, sizeof(const char *) *
                               (occurrence_count == 0
                                    ? 1
                                    : occurrence_count));
            freya_name_index_init(&previous, occurrence_count);
            for (i = 0; i < graph_out->target_count; i++) {
                size_t j;
                for (j = 0;
                     j < graph_out->targets[i].outputs.count;
                     j++) {
                    const char *output =
                        graph_out->targets[i].outputs.items[j];
                    size_t head = 0;
                    size_t at;
                    occurrence_targets[occurrence_at] =
                        graph_out->targets[i].name;
                    (void)freya_name_index_get(&previous, output,
                                               &head);
                    occurrence_previous[occurrence_at] = head;
                    at = head;
                    while (at != 0) {
                        if (event_count == event_capacity) {
                            event_capacity =
                                event_capacity == 0
                                    ? 16
                                    : event_capacity * 2;
                            events = (OutputDup *)
                                freya_xrealloc(
                                    events,
                                    event_capacity *
                                        sizeof *events);
                        }
                        events[event_count].first = at - 1;
                        events[event_count].second =
                            occurrence_at;
                        events[event_count].output = output;
                        events[event_count].first_target =
                            occurrence_targets[at - 1];
                        events[event_count].second_target =
                            graph_out->targets[i].name;
                        event_count++;
                        at = occurrence_previous[at - 1];
                    }
                    freya_name_index_put(&previous, output,
                                         occurrence_at + 1,
                                         NULL, NULL);
                    occurrence_at++;
                }
            }
            freya_name_index_free(&previous);
        }
        if (event_count > 1) {
            qsort(events, event_count, sizeof *events,
                  output_dup_order);
        }
        for (i = 0; i < event_count; i++) {
            freya_declared_diag(
                arena, diags, path, FREYA_DIAG_BUILD_CONFIG,
                "custom output '%s' is declared by both '%s' "
                "and '%s'",
                events[i].output, events[i].first_target,
                events[i].second_target);
            ok = 0;
        }
        free(events);
    }
    if (ok && !freya_declared_validate_modules(arena, diags, path,
                                               graph_out)) {
        ok = 0;
    }
    if (ok && !freya_declared_check_cycles(arena, diags, path, graph_out)) {
        ok = 0;
    }
    if (!ok) return 1;

    /* Common inputs, the project name, and the declared
       package dependencies. deps.frey is analyzed in its
       sandbox when present; a freya.toml is not read. */
    {
        const char *base = slash == NULL ? path : slash + 1;
        char *deps_path =
            freya_declared_join_root(graph_out->root, "deps.frey");
        char *toml_path =
            freya_declared_join_root(graph_out->root, "freya.toml");
        char *lock =
            freya_declared_join_root(graph_out->root, "freya.lock");
        freya_declared_list_add_or_oom(&graph_out->common_inputs, base);
        if (freya_declared_file_exists(toml_path)) {
            freya_declared_diag(
                arena, diags, path, FREYA_DIAG_BUILD_CONFIG,
                "freya.toml is not read");
            ok = 0;
        }
        if (freya_declared_file_exists(deps_path)) {
            FreyaDepsManifest manifest;
            freya_declared_list_add_or_oom(
                &graph_out->common_inputs, "deps.frey");
            if (freya_analyze_deps_file(arena, deps_path,
                                        &manifest,
                                        diags) != 0) {
                ok = 0;
            } else {
                size_t d;
                graph_out->project_name =
                    freya_declared_copy_string(manifest.name);
                for (d = 0; d < manifest.dependency_count;
                     d++) {
                    freya_declared_list_add_or_oom(
                        &graph_out->package_dependencies,
                        manifest.dependencies[d].name);
                }
            }
            freya_deps_manifest_free(&manifest);
        }
        if (freya_declared_file_exists(lock)) {
            freya_declared_list_add_or_oom(&graph_out->common_inputs,
                            "freya.lock");
        }
        free(deps_path);
        free(toml_path);
        free(lock);
        if (graph_out->project_name == NULL) {
            for (i = 0; i < graph_out->target_count; i++) {
                if (graph_out->targets[i].kind ==
                    FREYA_DECLARED_BINARY) {
                    graph_out->project_name = freya_declared_copy_string(
                        graph_out->targets[i].name);
                    break;
                }
            }
            if (graph_out->project_name == NULL) {
                graph_out->project_name = freya_declared_copy_string(
                    graph_out->targets[0].name);
            }
        }
    }
    if (!ok) return 1;
    return 0;
}

