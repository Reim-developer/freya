#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "build/declared_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "freya/bytecode.h"
#include "freya/checker.h"
#include "freya/compiler.h"
#include "freya/cpp_support.h"
#include "freya/loader.h"
#include "freya/value.h"
#include "freya/vm.h"

/* Native executor host.
 *
 * The executor itself is Freya code (std/build_executor):
 * action graph construction, content-hash freshness, early
 * cutoff, the action cache, depfile handling, scheduling,
 * explain, and compile_commands.json all live there. This
 * file is the explicit host boundary and nothing more:
 *
 *   - it serializes the prepared declared graph and the
 *     generated C++ graph into one manifest string (data
 *     preparation; no freshness or scheduling decision is
 *     made here),
 *   - it registers dumb primitives the executor declares
 *     as host functions: hash a file or text, read/write/
 *     copy/remove a file, make directories, print an error,
 *     and run one batch of explicit argv processes in
 *     parallel, capturing each log and terminating the
 *     rest of the batch on the first failure.
 *
 * Bootstrap: the executor runs on the VM inside the freya
 * binary, loaded from the same std distribution as
 * std/build. It is not built by itself in V1, and
 * generated C++ programs do not depend on it. Code
 * generation actions invoke the running freya executable
 * with the explicit generate-only form, so the generated
 * sources are produced by the same compiler the user ran.
*/

#include "build/native_internal.h"
#include "build/remote_internal.h"

/* ---- Host primitives ---- */

static unsigned char *read_whole_file(const char *path,
                                      size_t *length_out) {
    FILE *file = fopen(path, "rb");
    unsigned char *data = NULL;
    size_t length = 0;
    size_t capacity = 0;
    if (file == NULL) return NULL;
    for (;;) {
        size_t read;
        if (length + 65536 + 1 > capacity) {
            capacity = capacity == 0 ? 131072 : capacity * 2;
            data = (unsigned char *)realloc(data, capacity);
            if (data == NULL) freya_declared_oom();
        }
        read = fread(data + length, 1, 65536, file);
        length += read;
        if (read < 65536) {
            if (ferror(file)) {
                fclose(file);
                free(data);
                return NULL;
            }
            break;
        }
    }
    fclose(file);
    data[length] = '\0';
    *length_out = length;
    return data;
}

static int write_whole_file(const char *path,
                            const unsigned char *data,
                            size_t length) {
    FILE *file;
    if (!freya_build_make_parent_directories(path)) return 0;
    file = fopen(path, "wb");
    if (file == NULL) return 0;
    if (length > 0 && fwrite(data, 1, length, file) != length) {
        fclose(file);
        return 0;
    }
    return fclose(file) == 0;
}

/* Publishes data at path by writing a uniquely named
   temporary beside it and renaming over the destination,
   so a concurrent reader (a shared action cache is written
   by many builds at once) sees the old bytes or the new
   bytes, never a partial file. mode, when not -1, is the
   permission bits the published file carries (a restored
   executable keeps its mode). */
static int write_whole_file_atomic(const char *path,
                                   const unsigned char *data,
                                   size_t length, long mode) {
    static unsigned long counter = 0;
    char *temporary;
    FILE *file;
    int ok;
    long pid;
#if defined(_WIN32)
    pid = (long)GetCurrentProcessId();
#else
    pid = (long)getpid();
#endif
    temporary = (char *)malloc(strlen(path) + 64);
    if (temporary == NULL) freya_declared_oom();
    snprintf(temporary, strlen(path) + 64, "%s.tmp-%ld-%lu",
             path, pid, ++counter);
    if (!freya_build_make_parent_directories(path)) {
        free(temporary);
        return 0;
    }
    file = fopen(temporary, "wb");
    if (file == NULL) {
        free(temporary);
        return 0;
    }
    ok = length == 0 ||
         fwrite(data, 1, length, file) == length;
    if (ok && fflush(file) != 0) ok = 0;
#if defined(_WIN32)
    if (ok && _commit(_fileno(file)) != 0) ok = 0;
#else
    if (ok && fsync(fileno(file)) != 0) ok = 0;
#endif
    if (fclose(file) != 0) ok = 0;
#if !defined(_WIN32)
    if (ok && mode >= 0) {
        chmod(temporary, (mode_t)mode);
    }
#else
    (void)mode;
#endif
    if (ok) {
#if defined(_WIN32)
        ok = MoveFileExA(temporary, path,
                         MOVEFILE_REPLACE_EXISTING |
                             MOVEFILE_WRITE_THROUGH) != 0;
#else
        ok = rename(temporary, path) == 0;
#endif
    }
    if (!ok) remove(temporary);
    free(temporary);
    return ok;
}

const char *freya_native_arg_string(const FreyaValue *args, size_t at) {
    if (args[at].kind != FREYA_TYPE_STRING) return "";
    return args[at].string->data;
}

static int host_hash_file(void *userdata, const FreyaValue *args,
                          size_t argc, FreyaValue *result,
                          char *error, size_t error_capacity) {
    size_t length = 0;
    unsigned char *data;
    char hex[65];
    (void)userdata;
    (void)argc;
    (void)error;
    (void)error_capacity;
    data = read_whole_file(freya_native_arg_string(args, 0), &length);
    if (data == NULL) {
        *result = freya_value_string("", 0);
        return 0;
    }
    freya_crypto_sha256_hex(data, length, hex);
    free(data);
    *result = freya_value_string(hex, 64);
    return 0;
}

static int host_hash_text(void *userdata, const FreyaValue *args,
                          size_t argc, FreyaValue *result,
                          char *error, size_t error_capacity) {
    char hex[65];
    (void)userdata;
    (void)argc;
    (void)error;
    (void)error_capacity;
    freya_crypto_sha256_hex(
        (const unsigned char *)freya_native_arg_string(args, 0),
        args[0].kind == FREYA_TYPE_STRING
            ? args[0].string->length
            : 0,
        hex);
    *result = freya_value_string(hex, 64);
    return 0;
}

static int host_read_text(void *userdata, const FreyaValue *args,
                          size_t argc, FreyaValue *result,
                          char *error, size_t error_capacity) {
    size_t length = 0;
    unsigned char *data;
    (void)userdata;
    (void)argc;
    (void)error;
    (void)error_capacity;
    data = read_whole_file(freya_native_arg_string(args, 0), &length);
    if (data == NULL) {
        *result = freya_value_string("", 0);
        return 0;
    }
    *result = freya_value_string((const char *)data, length);
    free(data);
    return 0;
}

static int host_write_text(void *userdata, const FreyaValue *args,
                           size_t argc, FreyaValue *result,
                           char *error, size_t error_capacity) {
    int ok;
    (void)userdata;
    (void)argc;
    (void)error;
    (void)error_capacity;
    ok = write_whole_file(
        freya_native_arg_string(args, 0),
        (const unsigned char *)freya_native_arg_string(args, 1),
        args[1].kind == FREYA_TYPE_STRING
            ? args[1].string->length
            : 0);
    *result = freya_value_bool(ok);
    return 0;
}

static int host_write_text_atomic(void *userdata,
                                  const FreyaValue *args,
                                  size_t argc,
                                  FreyaValue *result, char *error,
                                  size_t error_capacity) {
    int ok;
    (void)userdata;
    (void)argc;
    (void)error;
    (void)error_capacity;
    ok = write_whole_file_atomic(
        freya_native_arg_string(args, 0),
        (const unsigned char *)freya_native_arg_string(args, 1),
        args[1].kind == FREYA_TYPE_STRING
            ? args[1].string->length
            : 0,
        -1);
    *result = freya_value_bool(ok);
    return 0;
}

static int host_exists(void *userdata, const FreyaValue *args,
                       size_t argc, FreyaValue *result,
                       char *error, size_t error_capacity) {
    struct stat info;
    (void)userdata;
    (void)argc;
    (void)error;
    (void)error_capacity;
    *result = freya_value_bool(
        stat(freya_native_arg_string(args, 0), &info) == 0);
    return 0;
}

static int host_remove(void *userdata, const FreyaValue *args,
                       size_t argc, FreyaValue *result,
                       char *error, size_t error_capacity) {
    const char *path = freya_native_arg_string(args, 0);
    struct stat info;
    int ok;
    (void)userdata;
    (void)argc;
    (void)error;
    (void)error_capacity;
    if (stat(path, &info) != 0) {
        *result = freya_value_bool(1);
        return 0;
    }
    ok = remove(path) == 0;
    *result = freya_value_bool(ok);
    return 0;
}

/* Copies one file atomically (see write_whole_file_atomic):
   cache blobs and restored outputs are published whole or
   not at all, and the destination carries the source
   permission bits. */
static int host_copy_file(void *userdata, const FreyaValue *args,
                          size_t argc, FreyaValue *result,
                          char *error, size_t error_capacity) {
    size_t length = 0;
    unsigned char *data;
    int ok = 0;
    long mode = -1;
    (void)userdata;
    (void)argc;
    (void)error;
    (void)error_capacity;
    data = read_whole_file(freya_native_arg_string(args, 0), &length);
    if (data != NULL) {
        struct stat info;
        if (stat(freya_native_arg_string(args, 0), &info) == 0) {
            mode = (long)(info.st_mode & 0777);
        }
        ok = write_whole_file_atomic(
            freya_native_arg_string(args, 1), data,
                                     length, mode);
        free(data);
    }
    *result = freya_value_bool(ok);
    return 0;
}

static int host_mkdir(void *userdata, const FreyaValue *args,
                      size_t argc, FreyaValue *result,
                      char *error, size_t error_capacity) {
    (void)userdata;
    (void)argc;
    (void)error;
    (void)error_capacity;
    *result = freya_value_bool(
        freya_build_make_directories(freya_native_arg_string(args, 0)));
    return 0;
}

static int host_error(void *userdata, const FreyaValue *args,
                      size_t argc, FreyaValue *result,
                      char *error, size_t error_capacity) {
    (void)userdata;
    (void)argc;
    (void)error;
    (void)error_capacity;
    fprintf(stderr, "%s\n", freya_native_arg_string(args, 0));
    *result = freya_value_void();
    return 0;
}

/* The hermetic environment base: deterministic entries
   plus a named toolchain allowlist copied from the host.
   Everything else the host carries is scrubbed. The
   allowlist values enter the action key through the
   executor, so a different toolchain environment is a
   different action, never a silent input. */
static int host_hermetic_env(void *userdata,
                             const FreyaValue *args,
                             size_t argc,
                             FreyaValue *result, char *error,
                             size_t error_capacity) {
    static const char *const deterministic[] = {
        "LC_ALL=C", "TZ=UTC", "SOURCE_DATE_EPOCH=0",
        "ZERO_AR_DATE=1", NULL};
    static const char *const allowlist[] = {
        "PATH", "FREYA_STD", "FREYA_PACKAGES", "SDKROOT",
        "DEVELOPER_DIR",
        "INCLUDE", "LIB", "LIBPATH", "SystemRoot",
        "windir", "ComSpec", "PATHEXT", NULL};
    FreyaNativeText text;
    size_t i;
    (void)userdata;
    (void)args;
    (void)argc;
    (void)error;
    (void)error_capacity;
    memset(&text, 0, sizeof text);
    for (i = 0; deterministic[i] != NULL; i++) {
        freya_native_text_puts(&text, deterministic[i]);
        freya_native_text_puts(&text, "\n");
    }
    for (i = 0; allowlist[i] != NULL; i++) {
        const char *value = getenv(allowlist[i]);
        if (value == NULL || value[0] == '\0' ||
            strchr(value, '\n') != NULL) {
            continue;
        }
        freya_native_text_puts(&text, allowlist[i]);
        freya_native_text_puts(&text, "=");
        freya_native_text_puts(&text, value);
        freya_native_text_puts(&text, "\n");
    }
    *result = freya_value_string(
        text.data == NULL ? "" : text.data, text.length);
    free(text.data);
    return 0;
}

static int host_remote_get(void *userdata,
                           const FreyaValue *args,
                           size_t argc, FreyaValue *result,
                           char *error,
                           size_t error_capacity) {
    char *answer;
    (void)userdata;
    (void)argc;
    (void)error;
    (void)error_capacity;
    answer = freya_remote_cache_get(freya_native_arg_string(args, 0),
                                    freya_native_arg_string(args, 1),
                                    freya_native_arg_string(args, 2));
    *result = freya_value_string(answer, strlen(answer));
    free(answer);
    return 0;
}

static int host_remote_put(void *userdata,
                           const FreyaValue *args,
                           size_t argc, FreyaValue *result,
                           char *error,
                           size_t error_capacity) {
    char *answer;
    (void)userdata;
    (void)argc;
    (void)error;
    (void)error_capacity;
    answer = freya_remote_cache_put(
        freya_native_arg_string(args, 0), freya_native_arg_string(args, 1),
        freya_native_arg_string(args, 2), freya_native_arg_string(args, 3),
        args[3].kind == FREYA_TYPE_STRING
            ? args[3].string->length
            : 0);
    *result = freya_value_string(answer, strlen(answer));
    free(answer);
    return 0;
}

static int host_read_base64(void *userdata,
                            const FreyaValue *args,
                            size_t argc, FreyaValue *result,
                            char *error,
                            size_t error_capacity) {
    char *encoded;
    (void)userdata;
    (void)argc;
    (void)error;
    (void)error_capacity;
    encoded =
        freya_remote_cache_read_base64(freya_native_arg_string(args, 0));
    if (encoded == NULL) {
        *result = freya_value_string("", 0);
        return 0;
    }
    *result = freya_value_string(encoded, strlen(encoded));
    free(encoded);
    return 0;
}

static int host_write_base64(void *userdata,
                             const FreyaValue *args,
                             size_t argc, FreyaValue *result,
                             char *error,
                             size_t error_capacity) {
    int ok;
    (void)userdata;
    (void)argc;
    (void)error;
    (void)error_capacity;
    ok = freya_remote_cache_write_base64(
        freya_native_arg_string(args, 0), freya_native_arg_string(args, 1),
        args[1].kind == FREYA_TYPE_STRING
            ? args[1].string->length
            : 0);
    *result = freya_value_bool(ok);
    return 0;
}


static int host_file_mode(void *userdata,
                          const FreyaValue *args,
                          size_t argc, FreyaValue *result,
                          char *error,
                          size_t error_capacity) {
    struct stat info;
    (void)userdata;
    (void)argc;
    (void)error;
    (void)error_capacity;
    if (stat(freya_native_arg_string(args, 0), &info) != 0) {
        *result = freya_value_int(0);
        return 0;
    }
#if defined(_WIN32)
    *result = freya_value_int(0);
#else
    *result = freya_value_int((long long)(info.st_mode & 0777));
#endif
    return 0;
}

static int host_set_file_mode(void *userdata,
                              const FreyaValue *args,
                              size_t argc,
                              FreyaValue *result,
                              char *error,
                              size_t error_capacity) {
    (void)userdata;
    (void)argc;
    (void)error;
    (void)error_capacity;
#if defined(_WIN32)
    (void)args;
    *result = freya_value_bool(1);
#else
    *result = freya_value_bool(
        chmod(freya_native_arg_string(args, 0),
              (mode_t)(args[1].kind == FREYA_TYPE_INT
                           ? args[1].int_value
                           : 0)) == 0);
#endif
    return 0;
}


int freya_build_native(FreyaArena *arena,
                       const FreyaDeclaredGraph *graph,
                       const char *out_dir,
                       FreyaNativeBuildOptions options,
                       FreyaDiagList *diags) {
    const char *toolchain = options.toolchain;
    char *manifest;
    FreyaProgram program;
    FreyaCheckOptions check_options;
    FreyaCompiledProgram *compiled = NULL;
    FreyaValue args[1];
    FreyaValue result = freya_value_void();
    FreyaVmOptions vm_options;
    size_t function_index;
    size_t i;
    int status;
    static const char *const entry_source =
        "import std::build_executor from std as executor\n"
        "public function run_build(manifest: string) -> int:\n"
        "\treturn executor::execute(manifest)\n"
        "end\n";
    static const FreyaHostFunction host_functions[] = {
        {"build_host_hash_file", host_hash_file, NULL},
        {"build_host_hash_text", host_hash_text, NULL},
        {"build_host_read_text", host_read_text, NULL},
        {"build_host_write_text", host_write_text, NULL},
        {"build_host_write_text_atomic",
         host_write_text_atomic, NULL},
        {"build_host_exists", host_exists, NULL},
        {"build_host_remove", host_remove, NULL},
        {"build_host_copy_file", host_copy_file, NULL},
        {"build_host_mkdir", host_mkdir, NULL},
        {"build_host_error", host_error, NULL},
        {"build_host_run_batch", freya_native_host_run_batch,
         NULL},
        {"build_host_hermetic_env", host_hermetic_env, NULL},
        {"build_host_remote_get", host_remote_get, NULL},
        {"build_host_remote_put", host_remote_put, NULL},
        {"build_host_read_base64", host_read_base64, NULL},
        {"build_host_write_base64", host_write_base64, NULL},
        {"build_host_file_mode", host_file_mode, NULL},
        {"build_host_set_file_mode", host_set_file_mode,
         NULL},
    };
    {
        char remote_error[256];
        if (!freya_remote_cache_validate(
                options.remote_cache_url,
                options.remote_cache_auth_env, remote_error,
                sizeof remote_error) ||
            !freya_remote_worker_validate(
                options.remote_worker_address,
                options.remote_worker_auth_env, remote_error,
                sizeof remote_error)) {
            freya_declared_diag(arena, diags,
                                graph->build_file,
                                    FREYA_DIAG_BUILD_CONFIG, "%s",
                                remote_error);
            return 2;
        }
    }
    if (options.jobs < 1) {
        freya_declared_diag(arena, diags, graph->build_file,
            FREYA_DIAG_BUILD_CONFIG,
                            "native executor jobs must be at "
                            "least 1");
        return 2;
    }
    if (toolchain == NULL) {
#if defined(_WIN32)
        toolchain = "msvc";
#else
        toolchain = "gnu";
#endif
    }
    if (strcmp(toolchain, "gnu") != 0 &&
        strcmp(toolchain, "msvc") != 0) {
        freya_declared_diag(arena, diags, graph->build_file,
            FREYA_DIAG_BUILD_CONFIG,
                            "unknown toolchain '%s'; "
                            "supported toolchains are 'gnu' "
                            "and 'msvc'",
                            toolchain);
        return 2;
    }
    if (strcmp(toolchain, "msvc") == 0 &&
        (options.target_triple != NULL ||
         options.sysroot != NULL)) {
        freya_declared_diag(arena, diags, graph->build_file,
            FREYA_DIAG_BUILD_CONFIG,
                            "--target-triple and --sysroot "
                            "need the gnu toolchain; the "
                            "msvc toolchain selects its "
                            "target through the compiler "
                            "program");
        return 2;
    }
    manifest = freya_native_build_manifest(arena, graph, out_dir, options,
                              toolchain, diags);
    if (manifest == NULL) return 1;
    memset(&program, 0, sizeof program);
    status = freya_load_program_source(
        arena, "build_executor_entry.frey", entry_source,
        strlen(entry_source), &program, diags);
    if (status != 0 || freya_diag_has_errors(diags)) {
        free(manifest);
        return 2;
    }
    memset(&check_options, 0, sizeof check_options);
    check_options.require_main = 0;
    if (!freya_check_with_options(arena, &program, diags,
                                  check_options) ||
        freya_diag_has_errors(diags)) {
        free(manifest);
        return 2;
    }
    compiled = freya_compile(arena, &program, diags);
    if (compiled == NULL || freya_diag_has_errors(diags)) {
        if (compiled != NULL) {
            freya_compiled_program_free(compiled);
        }
        free(manifest);
        return 2;
    }
    function_index = compiled->function_count;
    for (i = 0; i < compiled->function_count; i++) {
        if (strcmp(compiled->functions[i].name, "run_build") ==
            0) {
            function_index = i;
        }
    }
    if (function_index == compiled->function_count) {
        freya_declared_diag(arena, diags, graph->build_file,
            FREYA_DIAG_BUILD_CONFIG,
                            "native executor entry was not "
                            "compiled");
        freya_compiled_program_free(compiled);
        free(manifest);
        return 2;
    }
    args[0] = freya_value_string(manifest, strlen(manifest));
    free(manifest);
    memset(&vm_options, 0, sizeof vm_options);
    /* The executor reaches the host only through its
       declared host functions; no ambient capability. */
    vm_options.capabilities = (1u << 31);
    vm_options.host_functions = host_functions;
    vm_options.host_function_count =
        sizeof host_functions / sizeof host_functions[0];
    freya_remote_exec_configure(
        options.remote_worker_address,
        options.remote_worker_auth_env);
    status = freya_vm_call_function(
        arena, compiled, diags, stdout, vm_options,
        function_index, args, 1, &result);
    freya_remote_exec_configure(NULL, NULL);
    freya_compiled_program_free(compiled);
    if (status != 0) {
        freya_value_release(result);
        return 1;
    }
    status = result.kind == FREYA_TYPE_INT
                 ? (int)result.int_value
                 : 1;
    freya_value_release(result);
    return status;
}
