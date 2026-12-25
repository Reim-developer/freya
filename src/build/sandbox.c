#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "build/declared_internal.h"

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freya/checker.h"
#include "freya/compiler.h"
#include "freya/loader.h"
#include "freya/vm.h"

/* Sandboxed declaration analysis, shared by build.frey
   and deps.frey: the only phase that runs declaration
   code, and it runs with no capabilities, so the value
   it returns is a pure function of the file text. The
   entry module may import the one allowed std module and
   nothing else, host and extern declarations are
   refused, and the entry function receives one
   host-seeded declarator value. See
   include/freya/build_file.h and
   include/freya/deps_file.h. */

#define FREYA_DECLARED_ANALYSIS_BUDGET 50000000u
#define FREYA_DECLARED_ANALYSIS_MEMORY_CAP \
    (256u * 1024u * 1024u)

int freya_declared_name_has_suffix(const char *name,
                                   const char *suffix) {
    size_t name_length = strlen(name);
    size_t suffix_length = strlen(suffix);
    return name_length > suffix_length &&
           strcmp(name + name_length - suffix_length, suffix) ==
               0;
}

const FreyaValue *freya_declared_struct_field(
    const FreyaValue *value, const char *field) {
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

const char *freya_declared_value_string(
    const FreyaValue *value) {
    if (value == NULL || value->kind != FREYA_TYPE_STRING) {
        return NULL;
    }
    return value->string->data;
}

int freya_declared_run_sandbox(
    FreyaArena *arena, const char *path,
    const char *allowed_std_module, const char *file_kind,
    const char *entry_name, const char *entry_signature,
    const char *declarator_suffix,
    FreyaDeclaredSeed seed, FreyaDiagList *diags,
    FreyaValue *result_out,
    FreyaCompiledProgram **compiled_out) {
    FreyaProgram program;
    FreyaLoadPolicy policy;
    FreyaCheckOptions check_options;
    FreyaCompiledProgram *compiled = NULL;
    FreyaValue *args = NULL;
    size_t i;
    int status;
    int ok = 1;

    *result_out = freya_value_void();
    *compiled_out = NULL;
    policy.allowed_std_module = allowed_std_module;
    policy.file_kind = file_kind;
    policy.allow_internal_std_modules = 0;
    memset(&program, 0, sizeof program);
    status = freya_load_program_with_policy(
        arena, path, &policy, &program, diags);
    if (status == 2) return 2;
    if (status != 0 || freya_diag_has_errors(diags)) return 1;

    /* Host and extern declarations are an escape hatch a
       declaration file does not get: analysis has no host
       to register them and no FFI capability. */
    for (i = 0; i < program.functions.count; i++) {
        const FreyaFunction *function =
            (const FreyaFunction *)freya_vec_get(
                &program.functions, i);
        if (!function->in_entry_module) continue;
        if (function->is_host || function->is_extern) {
            diags->current_file = path;
            freya_diag_add(
                arena, diags, function->span, FREYA_DIAG_BUILD_SANDBOX,
                "%s function '%s' is not allowed in a %s "
                "file: analysis declares data in the "
                "sandbox and calls no host code",
                function->is_host ? "host" : "extern",
                function->name, file_kind);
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
        const FreyaFunction *entry_fn = NULL;
        size_t entry_index;
        const FreyaIrStructDecl *declarator_decl = NULL;
        FreyaVmOptions options;
        jmp_buf jump;
        int cap_exceeded = 0;
        FILE *sink;
        for (i = 0; i < program.functions.count; i++) {
            const FreyaFunction *function =
                (const FreyaFunction *)freya_vec_get(
                    &program.functions, i);
            if (function->in_entry_module &&
                strcmp(function->name, entry_name) == 0) {
                entry_fn = function;
            }
        }
        if (entry_fn == NULL || !entry_fn->is_pub ||
            entry_fn->params.count != 1 ||
            entry_fn->is_async || entry_fn->is_generator) {
            freya_declared_diag(arena, diags, path, FREYA_DIAG_BUILD_CONFIG,
                                "%s file must declare %s",
                                file_kind, entry_signature);
            return 1;
        }
        compiled = freya_compile(arena, &program, diags);
        if (compiled == NULL || freya_diag_has_errors(diags)) {
            if (compiled != NULL) {
                freya_compiled_program_free(compiled);
            }
            return 1;
        }
        entry_index = compiled->function_count;
        {
            /* The loader records the entry file as it
               resolved it, which may differ from the path
               as given ("./../greeter/deps.frey"); the
               entry function is the one with the entry
               name in a file of the same base name. The
               one allowed std module declares no such
               function. */
            const char *base = strrchr(path, '/');
            const char *backslash = strrchr(path, '\\');
            size_t base_length;
            if (backslash != NULL &&
                (base == NULL || backslash > base)) {
                base = backslash;
            }
            base = base == NULL ? path : base + 1;
            base_length = strlen(base);
            for (i = 0; i < compiled->function_count; i++) {
                const char *file =
                    compiled->functions[i].file;
                size_t file_length =
                    file == NULL ? 0 : strlen(file);
                if (strcmp(compiled->functions[i].name,
                           entry_name) == 0 &&
                    file != NULL &&
                    file_length >= base_length &&
                    strcmp(file + file_length - base_length,
                           base) == 0 &&
                    (file_length == base_length ||
                     file[file_length - base_length - 1] ==
                         '/' ||
                     file[file_length - base_length - 1] ==
                         '\\')) {
                    entry_index = i;
                }
            }
        }
        if (entry_index == compiled->function_count) {
            freya_declared_diag(arena, diags, path, FREYA_DIAG_BUILD_CONFIG,
                                "%s file %s function was not "
                                "compiled",
                                file_kind, entry_name);
            freya_compiled_program_free(compiled);
            return 1;
        }
        for (i = 0; i < compiled->struct_count; i++) {
            if (freya_declared_name_has_suffix(
                    compiled->structs[i]->name,
                    declarator_suffix)) {
                declarator_decl = compiled->structs[i];
            }
        }
        if (declarator_decl == NULL) {
            freya_declared_diag(
                arena, diags, path, FREYA_DIAG_BUILD_CONFIG,
                "%s file does not import '%s'; %s",
                file_kind, allowed_std_module,
                entry_signature);
            freya_compiled_program_free(compiled);
            return 1;
        }
        args = (FreyaValue *)malloc(sizeof *args);
        if (args == NULL) freya_declared_oom();
        args[0] = seed(declarator_decl);
        memset(&options, 0, sizeof options);
        options.instruction_budget =
            FREYA_DECLARED_ANALYSIS_BUDGET;
        options.memory_cap =
            FREYA_DECLARED_ANALYSIS_MEMORY_CAP;
        /* A nonzero mask with no capability bits: file,
           environment, exit, FFI, threads, stdin, and
           network are all denied during analysis. */
        options.capabilities = (1u << 31);
        options.memory_cap_jump = &jump;
        options.memory_cap_exceeded = &cap_exceeded;
        /* Analysis print is not a build output; discard
           it so a declaration file cannot write to the
           log by declaring data. */
        sink = tmpfile();
        status = freya_vm_call_function(
            arena, compiled, diags,
            sink == NULL ? stderr : sink, options,
            entry_index, args, 1, result_out);
        free(args);
        if (sink != NULL) fclose(sink);
        if (status != 0) {
            if (!freya_diag_has_errors(diags)) {
                freya_declared_diag(
                    arena, diags, path, FREYA_DIAG_BUILD_CONFIG,
                    cap_exceeded
                        ? "%s file analysis exceeded the "
                          "memory cap"
                        : "%s file analysis failed",
                    file_kind);
            }
            freya_value_release(*result_out);
            *result_out = freya_value_void();
            freya_compiled_program_free(compiled);
            return 1;
        }
    }
    *compiled_out = compiled;
    return 0;
}
