#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "build/declared_internal.h"

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freya/bytecode.h"
#include "freya/checker.h"
#include "freya/compiler.h"
#include "freya/loader.h"
#include "freya/value.h"
#include "freya/vm.h"

/* Sandboxed build.frey analysis: the only phase that runs
   build-file code, and it runs with no capabilities, so
   the graph it returns is a pure function of the build
   file text. See include/freya/build_file.h. */

/* ---- Graph extraction from the analysis result ---- */

static int name_has_suffix(const char *name, const char *suffix) {
    size_t name_length = strlen(name);
    size_t suffix_length = strlen(suffix);
    return name_length > suffix_length &&
           strcmp(name + name_length - suffix_length, suffix) ==
               0;
}

static const FreyaValue *struct_field(const FreyaValue *value,
                                      const char *field) {
    size_t i;
    if (value->kind != FREYA_TYPE_STRUCT) return NULL;
    for (i = 0; i < value->struct_decl->fields.count; i++) {
        const FreyaIrStructField *declared =
            (const FreyaIrStructField *)freya_vec_get(
                &value->struct_decl->fields, i);
        if (strcmp(declared->name, field) == 0) {
            return &value->struct_fields[i];
        }
    }
    return NULL;
}

static const char *value_string(const FreyaValue *value) {
    if (value == NULL || value->kind != FREYA_TYPE_STRING) {
        return NULL;
    }
    return value->string->data;
}

static int extract_string_list(const FreyaValue *value,
                               FreyaBuildStringList *list) {
    size_t i;
    if (value == NULL || value->kind != FREYA_TYPE_ARRAY) {
        return 0;
    }
    for (i = 0; i < value->array->length; i++) {
        const char *text =
            value_string(&value->array->items[i]);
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
#define FREYA_BUILD_ANALYSIS_BUDGET 50000000u
#define FREYA_BUILD_ANALYSIS_MEMORY_CAP (256u * 1024u * 1024u)

int freya_analyze_build_file(FreyaArena *arena, const char *path,
                             FreyaDeclaredGraph *graph_out,
                             FreyaDiagList *diags) {
    FreyaProgram program;
    FreyaLoadPolicy policy;
    FreyaCheckOptions check_options;
    FreyaCompiledProgram *compiled = NULL;
    FreyaValue result = freya_value_void();
    FreyaValue *args = NULL;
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

    policy.allowed_std_module = "std/build";
    memset(&program, 0, sizeof program);
    status = freya_load_program_with_policy(
        arena, path, &policy, &program, diags);
    if (status == 2) return 2;
    if (status != 0 || freya_diag_has_errors(diags)) return 1;

    /* Host and extern declarations are an escape hatch a
       build file does not get: analysis has no host to
       register them and no FFI capability. */
    for (i = 0; i < program.functions.count; i++) {
        const FreyaFunction *function =
            (const FreyaFunction *)freya_vec_get(
                &program.functions, i);
        if (!function->in_entry_module) continue;
        if (function->is_host || function->is_extern) {
            diags->current_file = path;
            freya_diag_add(
                arena, diags, function->span,
                "%s function '%s' is not allowed in a build "
                "file: analysis declares a graph in the "
                "sandbox and calls no host code",
                function->is_host ? "host" : "extern",
                function->name);
            diags->current_file = NULL;
            ok = 0;
        }
    }
    if (!ok) return 1;

    memset(&check_options, 0, sizeof check_options);
    check_options.require_main = 0;
    if (!freya_check_with_options(arena, &program, diags,
                                  check_options) ||
        freya_diag_has_errors(diags)) {
        return 1;
    }

    {
        const FreyaFunction *targets_fn = NULL;
        size_t targets_index = 0;
        const FreyaIrStructDecl *builder_decl = NULL;
        FreyaVmOptions options;
        jmp_buf jump;
        int cap_exceeded = 0;
        FILE *sink;
        for (i = 0; i < program.functions.count; i++) {
            const FreyaFunction *function =
                (const FreyaFunction *)freya_vec_get(
                    &program.functions, i);
            if (function->in_entry_module &&
                strcmp(function->name, "targets") == 0) {
                targets_fn = function;
                targets_index = i;
            }
        }
        if (targets_fn == NULL || !targets_fn->is_pub ||
            targets_fn->params.count != 1 ||
            targets_fn->is_async || targets_fn->is_generator) {
            freya_declared_diag(arena, diags, path,
                 "build file must declare pub function "
                 "targets(b: build::Builder) -> "
                 "build::Graph");
            return 1;
        }
        (void)targets_index;
        compiled = freya_compile(arena, &program, diags);
        if (compiled == NULL || freya_diag_has_errors(diags)) {
            if (compiled != NULL) {
                freya_compiled_program_free(compiled);
            }
            return 1;
        }
        targets_index = compiled->function_count;
        for (i = 0; i < compiled->function_count; i++) {
            if (strcmp(compiled->functions[i].name,
                       "targets") == 0 &&
                compiled->functions[i].file != NULL &&
                strcmp(compiled->functions[i].file, path) ==
                    0) {
                targets_index = i;
            }
        }
        if (targets_index == compiled->function_count) {
            freya_declared_diag(arena, diags, path,
                 "build file targets function was not "
                 "compiled");
            freya_compiled_program_free(compiled);
            return 1;
        }
        for (i = 0; i < compiled->struct_count; i++) {
            if (name_has_suffix(compiled->structs[i]->name,
                                ".Builder")) {
                builder_decl = compiled->structs[i];
            }
        }
        if (builder_decl == NULL) {
            freya_declared_diag(arena, diags, path,
                 "build file does not import \"std/build\"; "
                 "targets receives a build::Builder");
            freya_compiled_program_free(compiled);
            return 1;
        }
        /* The host-seeded builder: no declared targets,
           CMake backend, Release profile. The settings
           array is shared state the builder methods write
           through; see std/build.frey. */
        {
            FreyaValue builder =
                freya_value_struct(builder_decl);
            size_t f;
            for (f = 0; f < builder_decl->fields.count; f++) {
                const FreyaIrStructField *field =
                    (const FreyaIrStructField *)freya_vec_get(
                        &builder_decl->fields, f);
                if (strcmp(field->name, "declared") == 0 ||
                    strcmp(field->name, "module_names") == 0) {
                    builder.struct_fields[f] =
                        freya_vm_map_new();
                } else if (strcmp(field->name, "modules") == 0) {
                    builder.struct_fields[f] =
                        freya_value_array(0);
                } else if (strcmp(field->name, "settings") ==
                           0) {
                    static const char *const defaults[12] = {
                        "cmake", "release", "", "", "", "",
                        "", "4", "", "hermetic", "no-daemon",
                        "reactor"};
                    FreyaValue settings =
                        freya_value_array(12);
                    size_t k;
                    for (k = 0; k < 12; k++) {
                        settings.array->items[k] =
                            freya_value_string(
                                defaults[k],
                                strlen(defaults[k]));
                    }
                    builder.struct_fields[f] = settings;
                }
            }
            args = (FreyaValue *)malloc(sizeof *args);
            if (args == NULL) freya_declared_oom();
            args[0] = builder;
        }
        memset(&options, 0, sizeof options);
        options.instruction_budget =
            FREYA_BUILD_ANALYSIS_BUDGET;
        options.memory_cap = FREYA_BUILD_ANALYSIS_MEMORY_CAP;
        /* A nonzero mask with no capability bits: file,
           environment, exit, FFI, threads, stdin, and
           network are all denied during analysis. */
        options.capabilities = (1u << 31);
        options.memory_cap_jump = &jump;
        options.memory_cap_exceeded = &cap_exceeded;
        /* Analysis print is not a build output; discard
           it so a build file cannot write to the build
           log by declaring a graph. */
        sink = tmpfile();
        status = freya_vm_call_function(
            arena, compiled, diags,
            sink == NULL ? stderr : sink, options,
            targets_index, args, 1, &result);
        free(args);
        args = NULL;
        if (sink != NULL) fclose(sink);
        if (status != 0) {
            if (!freya_diag_has_errors(diags)) {
                freya_declared_diag(arena, diags, path,
                     cap_exceeded
                         ? "build file analysis exceeded "
                           "the memory cap"
                         : "build file analysis failed");
            }
            freya_value_release(result);
            freya_compiled_program_free(compiled);
            return 1;
        }
    }

    /* Extract the returned Graph value into owned data. */
    {
        const FreyaValue *backend_value;
        const FreyaValue *profile_value;
        const FreyaValue *targets_value;
        const char *backend_text;
        const char *profile_text;
        if (result.kind != FREYA_TYPE_STRUCT ||
            !name_has_suffix(result.struct_decl->name,
                             ".Graph")) {
            freya_declared_diag(arena, diags, path,
                 "targets must return a build::Graph");
            freya_value_release(result);
            freya_compiled_program_free(compiled);
            return 1;
        }
        if (!extract_string_list(struct_field(&result, "modules"),
                                 &graph_out->modules)) {
            freya_declared_diag(arena, diags, path,
                 "build graph modules field is not a string "
                 "list");
            ok = 0;
        }
        backend_value = struct_field(&result, "backend");
        profile_value = struct_field(&result, "profile");
        targets_value = struct_field(&result, "targets");
        backend_text = value_string(backend_value);
        profile_text = value_string(profile_value);
        if (backend_text == NULL ||
            !parse_backend(backend_text, &graph_out->backend)) {
            freya_declared_diag(arena, diags, path,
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
            freya_declared_diag(arena, diags, path,
                 "build graph profile '%s' is unknown; "
                 "select build::Profile::Debug or "
                 "build::Profile::Release",
                 profile_text == NULL ? "" : profile_text);
            ok = 0;
        }
        {
            const FreyaValue *config_value =
                struct_field(&result, "config");
            if (config_value != NULL &&
                config_value->kind == FREYA_TYPE_ARRAY &&
                config_value->array->length >= 12) {
                char **slots[6] = {
                    &graph_out->toolchain, &graph_out->cxx,
                    &graph_out->ar, &graph_out->target_triple,
                    &graph_out->sysroot, &graph_out->cache_dir};
                static const size_t indices[6] = {2, 3, 4, 5, 6, 8};
                size_t k;
                for (k = 0; k < 6; k++) {
                    const char *text = value_string(
                        &config_value->array->items[indices[k]]);
                    if (text != NULL && text[0] != '\0') {
                        *slots[k] =
                            freya_declared_copy_string(text);
                    }
                }
                {
                    const char *jobs = value_string(
                        &config_value->array->items[7]);
                    graph_out->jobs =
                        jobs == NULL ? 4 : atoi(jobs);
                    if (graph_out->jobs < 1 ||
                        graph_out->jobs > 1024) {
                        freya_declared_diag(
                            arena, diags, path,
                            "build config jobs '%s' is out of "
                            "range 1..1024",
                            jobs == NULL ? "" : jobs);
                        ok = 0;
                    }
                }
                graph_out->hermetic =
                    strcmp(value_string(
                               &config_value->array->items[9]),
                           "hermetic") == 0;
                graph_out->daemon =
                    strcmp(value_string(
                               &config_value->array->items[10]),
                           "daemon") == 0;
                {
                    const char *async_runtime = value_string(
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
                            arena, diags, path,
                            "build config async runtime '%s' "
                            "is unknown; select reactor or "
                            "thread-pool",
                            graph_out->async_runtime);
                        ok = 0;
                    }
                }
                if (graph_out->daemon) {
                    freya_declared_diag(
                        arena, diags, path,
                        "build config requests daemon mode, "
                        "which is not available in this "
                        "version; set_daemon(false) or remove "
                        "the declaration");
                    ok = 0;
                }
            }
        }
        if (targets_value == NULL ||
            targets_value->kind != FREYA_TYPE_ARRAY ||
            targets_value->array->length == 0) {
            freya_declared_diag(arena, diags, path,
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
                    !name_has_suffix(item->struct_decl->name,
                                     ".Target")) {
                    freya_declared_diag(arena, diags, path,
                         "build graph target %zu is not a "
                         "build::Target",
                         i);
                    ok = 0;
                    continue;
                }
                target = freya_declared_graph_add_target(graph_out);
                target->name = freya_declared_copy_string(
                    value_string(struct_field(item, "name")) ==
                            NULL
                        ? ""
                        : value_string(
                              struct_field(item, "name")));
                kind = value_string(struct_field(item, "kind"));
                if (kind != NULL &&
                    strcmp(kind, "binary") == 0) {
                    target->kind = FREYA_DECLARED_BINARY;
                } else if (kind != NULL &&
                           strcmp(kind, "library") == 0) {
                    target->kind = FREYA_DECLARED_LIBRARY;
                } else if (kind != NULL &&
                           strcmp(kind, "custom") == 0) {
                    target->kind = FREYA_DECLARED_CUSTOM;
                } else {
                    freya_declared_diag(arena, diags, path,
                         "target '%s' kind '%s' is unknown; "
                         "declare it with freya_binary, "
                         "freya_library, or custom_action",
                         target->name,
                         kind == NULL ? "" : kind);
                    ok = 0;
                }
                {
                    const char *entry = value_string(
                        struct_field(item, "entry"));
                    target->entry =
                        entry == NULL || entry[0] == '\0'
                            ? NULL
                            : freya_declared_copy_string(entry);
                }
                if (!extract_string_list(
                        struct_field(item, "deps"),
                        &target->deps) ||
                    !extract_string_list(
                        struct_field(item, "srcs"),
                        &target->srcs) ||
                    !extract_string_list(
                        struct_field(item, "argv"),
                        &target->argv) ||
                    !extract_string_list(
                        struct_field(item, "env"),
                        &target->env) ||
                    !extract_string_list(
                        struct_field(item, "inputs"),
                        &target->inputs) ||
                    !extract_string_list(
                        struct_field(item, "outputs"),
                        &target->outputs)) {
                    freya_declared_diag(arena, diags, path,
                         "target '%s' has a field that is "
                         "not a string list",
                         target->name);
                    ok = 0;
                }
                profile =
                    value_string(struct_field(item, "profile"));
                if (profile != NULL && profile[0] != '\0') {
                    target->profile_explicit = 1;
                    if (!parse_profile(profile,
                                       &target->profile)) {
                        freya_declared_diag(arena, diags, path,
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

    for (i = 0; i < graph_out->target_count; i++) {
        size_t j;
        if (!freya_declared_validate_target(arena, diags, path,
                             &graph_out->targets[i],
                             graph_out->profile)) {
            ok = 0;
        }
        for (j = i + 1; j < graph_out->target_count; j++) {
            if (strcmp(graph_out->targets[i].name,
                       graph_out->targets[j].name) == 0) {
                freya_declared_diag(arena, diags, path,
                     "duplicate build target '%s'",
                     graph_out->targets[i].name);
                ok = 0;
            }
        }
        for (j = 0; j < graph_out->targets[i].deps.count;
             j++) {
            const char *dep =
                graph_out->targets[i].deps.items[j];
            if (strcmp(dep, graph_out->targets[i].name) ==
                0) {
                freya_declared_diag(arena, diags, path,
                     "build target '%s' depends on itself",
                     dep);
                ok = 0;
            } else if (freya_declared_graph_find(graph_out,
                                                 dep) ==
                       NULL) {
                freya_declared_diag(arena, diags, path,
                     "build target '%s' depends on unknown "
                     "target '%s'; declare it in the same "
                     "build file",
                     graph_out->targets[i].name, dep);
                ok = 0;
            }
        }
    }
    /* A custom output may be declared once across the
       graph: two actions writing one file is a race the
       graph must not describe. */
    for (i = 0; i < graph_out->target_count; i++) {
        size_t j;
        size_t k;
        for (j = 0;
             j < graph_out->targets[i].outputs.count; j++) {
            size_t m;
            for (m = i; m < graph_out->target_count; m++) {
                size_t start = m == i ? j + 1 : 0;
                for (k = start;
                     k < graph_out->targets[m].outputs.count;
                     k++) {
                    if (strcmp(graph_out->targets[i]
                                   .outputs.items[j],
                               graph_out->targets[m]
                                   .outputs.items[k]) == 0) {
                        freya_declared_diag(arena, diags, path,
                             "custom output '%s' is "
                             "declared by both '%s' and "
                             "'%s'",
                             graph_out->targets[i]
                                 .outputs.items[j],
                             graph_out->targets[i].name,
                             graph_out->targets[m].name);
                        ok = 0;
                    }
                }
            }
        }
    }
    if (ok && !freya_declared_validate_modules(arena, diags, path,
                                               graph_out)) {
        ok = 0;
    }
    if (ok && !freya_declared_check_cycles(arena, diags, path, graph_out)) {
        ok = 0;
    }
    if (!ok) return 1;

    /* Common inputs and the project name. */
    {
        const char *base = slash == NULL ? path : slash + 1;
        char *toml;
        char *lock;
        freya_declared_list_add_or_oom(&graph_out->common_inputs, base);
        toml = freya_declared_join_root(graph_out->root, "freya.toml");
        lock = freya_declared_join_root(graph_out->root, "freya.lock");
        if (freya_declared_file_exists(toml)) {
            freya_declared_list_add_or_oom(&graph_out->common_inputs,
                            "freya.toml");
        }
        if (freya_declared_file_exists(lock)) {
            freya_declared_list_add_or_oom(&graph_out->common_inputs,
                            "freya.lock");
        }
        free(toml);
        free(lock);
        graph_out->project_name =
            freya_declared_manifest_name(graph_out->root);
        if (graph_out->project_name == NULL ||
            !freya_declared_valid_name(graph_out->project_name)) {
            free(graph_out->project_name);
            graph_out->project_name = NULL;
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
    return 0;
}

