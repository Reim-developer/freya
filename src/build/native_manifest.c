#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "build/declared_internal.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <direct.h>
#include <io.h>
#include <process.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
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

void freya_native_text_putn(FreyaNativeText *text, const char *value,
                      size_t length) {
    if (text->length + length + 1 > text->capacity) {
        size_t capacity =
            text->capacity == 0 ? 4096 : text->capacity;
        char *data;
        while (capacity < text->length + length + 1) {
            capacity *= 2;
        }
        data = (char *)realloc(text->data, capacity);
        if (data == NULL) freya_declared_oom();
        text->data = data;
        text->capacity = capacity;
    }
    memcpy(text->data + text->length, value, length);
    text->length += length;
    text->data[text->length] = '\0';
}

void freya_native_text_puts(FreyaNativeText *text, const char *value) {
    freya_native_text_putn(text, value, strlen(value));
}

char *freya_native_copy_string(const char *value) {
    char *copy = freya_declared_copy_string(value);
    if (copy == NULL) freya_declared_oom();
    return copy;
}

/* Join with the host OOM policy: allocation failure in
   manifest preparation is fatal, as elsewhere here. */
char *freya_native_join_path(const char *left, const char *right) {
    char *path = freya_build_join_path(left, right);
    if (path == NULL) freya_declared_oom();
    return path;
}

static int is_absolute_path(const char *path) {
    return path[0] == '/' || path[0] == '\\' ||
           (isalpha((unsigned char)path[0]) && path[1] == ':' &&
            (path[2] == '/' || path[2] == '\\'));
}

/* Lexically normalizes an absolute path: "." drops, ".."
   cancels a normal component and stops at the root. */
static char *normalize_absolute(const char *path) {
    FreyaBuildStringList parts;
    const char *cursor = path;
    char prefix[4] = "";
    FreyaNativeText result;
    size_t i;
    memset(&parts, 0, sizeof parts);
    memset(&result, 0, sizeof result);
    if (isalpha((unsigned char)path[0]) && path[1] == ':') {
        prefix[0] = path[0];
        prefix[1] = ':';
        prefix[2] = '/';
        cursor = path + 2;
    } else {
        prefix[0] = '/';
    }
    while (*cursor != '\0') {
        const char *slash = cursor;
        size_t length;
        while (*slash != '\0' && *slash != '/' &&
               *slash != '\\') {
            slash++;
        }
        length = (size_t)(slash - cursor);
        if (length == 0 ||
            (length == 1 && cursor[0] == '.')) {
            /* Drop. */
        } else if (length == 2 && cursor[0] == '.' &&
                   cursor[1] == '.') {
            if (parts.count > 0) {
                free(parts.items[--parts.count]);
            }
        } else {
            char *part =
                freya_declared_copy_range(cursor, length);
            if (part == NULL) freya_declared_oom();
            freya_declared_list_add_or_oom(&parts, part);
            free(part);
        }
        cursor = *slash == '\0' ? slash : slash + 1;
    }
    freya_native_text_puts(&result, prefix);
    for (i = 0; i < parts.count; i++) {
        if (i > 0) freya_native_text_puts(&result, "/");
        freya_native_text_puts(&result, parts.items[i]);
    }
    freya_declared_list_free(&parts);
    if (result.data == NULL) return freya_native_copy_string(prefix);
    return result.data;
}

static char *absolutize(const char *path) {
    char cwd[4096];
    char *joined;
    char *normalized;
    if (is_absolute_path(path)) {
        return normalize_absolute(path);
    }
#if defined(_WIN32)
    if (_getcwd(cwd, sizeof cwd) == NULL) {
        return freya_native_copy_string(path);
    }
#else
    if (getcwd(cwd, sizeof cwd) == NULL) {
        return freya_native_copy_string(path);
    }
#endif
    joined = freya_native_join_path(cwd, path);
    normalized = normalize_absolute(joined);
    free(joined);
    return normalized;
}

/* Manifest fields are tab-separated lines; %, tab, and
   newlines in a field are percent-escaped. The executor
   decodes the same spelling. */
void freya_native_manifest_field(FreyaNativeText *manifest, const char *value,
                           int first) {
    const char *at;
    if (!first) freya_native_text_puts(manifest, "\t");
    for (at = value; *at != '\0'; at++) {
        if (*at == '%') {
            freya_native_text_puts(manifest, "%25");
        } else if (*at == '\t') {
            freya_native_text_puts(manifest, "%09");
        } else if (*at == '\n') {
            freya_native_text_puts(manifest, "%0A");
        } else if (*at == '\r') {
            freya_native_text_puts(manifest, "%0D");
        } else {
            freya_native_text_putn(manifest, at, 1);
        }
    }
}

void freya_native_manifest_line_end(FreyaNativeText *manifest) {
    freya_native_text_puts(manifest, "\n");
}

static const char *kind_name(FreyaDeclaredKind kind) {
    switch (kind) {
    case FREYA_DECLARED_LIBRARY:
        return "library";
    case FREYA_DECLARED_CUSTOM:
        return "custom";
    case FREYA_DECLARED_TEST:
        return "test";
    case FREYA_DECLARED_BINARY:
    default:
        return "binary";
    }
}

/* The declared target an inner graph target belongs to:
   the declared name itself, or the longest declared name
   that prefixes it with "__". */
static const FreyaDeclaredTarget *owner_of(
    const FreyaDeclaredGraph *graph, const char *inner_name) {
    const FreyaDeclaredTarget *best = NULL;
    size_t best_length = 0;
    size_t i;
    for (i = 0; i < graph->target_count; i++) {
        const FreyaDeclaredTarget *declared =
            &graph->targets[i];
        size_t length = strlen(declared->name);
        if (declared->kind == FREYA_DECLARED_CUSTOM ||
            declared->kind == FREYA_DECLARED_TEST) {
            continue;
        }
        if (strcmp(inner_name, declared->name) == 0) {
            return declared;
        }
        if (strncmp(inner_name, declared->name, length) == 0 &&
            inner_name[length] == '_' &&
            inner_name[length + 1] == '_' &&
            length > best_length) {
            best = declared;
            best_length = length;
        }
    }
    return best;
}

static void add_unique(FreyaBuildStringList *list,
                       const char *value) {
    if (!freya_declared_list_contains(list, value)) {
        freya_declared_list_add_or_oom(list, value);
    }
}

/* SHA-256 of a file's bytes, or "-" when it cannot be
   read. The executor folds the compiler and archiver
   hashes into every action key, so a shared cache never
   restores an object a different toolchain produced. */
static char *hash_file_or_dash(const char *path) {
    FILE *file = fopen(path, "rb");
    unsigned char *data = NULL;
    size_t length = 0;
    size_t capacity = 0;
    char hex[65];
    if (file == NULL) return freya_native_copy_string("-");
    for (;;) {
        size_t read;
        if (length + 65536 > capacity) {
            capacity = capacity == 0 ? 131072 : capacity * 2;
            data = (unsigned char *)realloc(data, capacity);
            if (data == NULL) freya_declared_oom();
        }
        read = fread(data + length, 1, 65536, file);
        length += read;
        if (read < 65536) break;
    }
    if (ferror(file)) {
        fclose(file);
        free(data);
        return freya_native_copy_string("-");
    }
    fclose(file);
    freya_crypto_sha256_hex(data, length, hex);
    free(data);
    return freya_native_copy_string(hex);
}

/* Hashes a toolchain program: a path as written, or a bare
   name resolved through the host PATH (with the Windows
   executable suffix) the way the batch runner resolves it.
   "-" when no such program is found; the name itself is
   still in every action key through argv. */
static char *hash_tool_program(const char *program) {
    const char *path_env;
    const char *cursor;
    if (strchr(program, '/') != NULL ||
        strchr(program, '\\') != NULL) {
        return hash_file_or_dash(program);
    }
    path_env = getenv("PATH");
    if (path_env == NULL) return freya_native_copy_string("-");
    cursor = path_env;
    for (;;) {
#if defined(_WIN32)
        const char *sep = strchr(cursor, ';');
#else
        const char *sep = strchr(cursor, ':');
#endif
        size_t length =
            sep == NULL ? strlen(cursor)
                        : (size_t)(sep - cursor);
        char *dir = freya_declared_copy_range(cursor, length);
        char *candidate;
        char *hash;
        if (dir == NULL) freya_declared_oom();
        candidate = freya_native_join_path(
            dir[0] == '\0' ? "." : dir, program);
        free(dir);
        hash = hash_file_or_dash(candidate);
        free(candidate);
        if (strcmp(hash, "-") != 0) return hash;
        free(hash);
#if defined(_WIN32)
        {
            char *exe_name = (char *)malloc(strlen(program) + 5);
            char *dir2 =
                freya_declared_copy_range(cursor, length);
            char *candidate2;
            if (exe_name == NULL || dir2 == NULL) {
                freya_declared_oom();
            }
            sprintf(exe_name, "%s.exe", program);
            candidate2 = freya_native_join_path(
                dir2[0] == '\0' ? "." : dir2, exe_name);
            free(dir2);
            free(exe_name);
            hash = hash_file_or_dash(candidate2);
            free(candidate2);
            if (strcmp(hash, "-") != 0) return hash;
            free(hash);
        }
#endif
        if (sep == NULL) break;
        cursor = sep + 1;
    }
    return freya_native_copy_string("-");
}

char *freya_native_build_manifest(FreyaArena *arena,
                            const FreyaDeclaredGraph *graph,
                            const char *out_dir,
                            FreyaNativeBuildOptions options,
                            const char *toolchain,
                            FreyaDiagList *diags) {
    FreyaCppProject project;
    FreyaNativeText manifest;
    char *root_abs = absolutize(graph->root);
    char *out_abs = absolutize(out_dir);
    char *freya_exe;
    size_t i;
    memset(&manifest, 0, sizeof manifest);
    if (!freya_generate_declared_project(
            arena, graph, FREYA_BUILD_BACKEND_NATIVE, "", diags,
            &project)) {
        free(root_abs);
        free(out_abs);
        return NULL;
    }
    freya_exe = options.freya_executable == NULL
                    ? freya_native_copy_string("freya")
                    : (strchr(options.freya_executable, '/') !=
                               NULL ||
                           strchr(options.freya_executable,
                                  '\\') != NULL
                           ? absolutize(options.freya_executable)
                           : freya_native_copy_string(
                                 options.freya_executable));
    freya_native_manifest_field(&manifest, "meta", 1);
    freya_native_manifest_field(&manifest, root_abs, 0);
    freya_native_manifest_field(&manifest, out_abs, 0);
    freya_native_manifest_field(&manifest, freya_exe, 0);
#if defined(_WIN32)
    freya_native_manifest_field(&manifest, "windows", 0);
#elif defined(__APPLE__)
    freya_native_manifest_field(&manifest, "macos", 0);
#elif defined(__linux__)
    freya_native_manifest_field(&manifest, "linux", 0);
#else
    freya_native_manifest_field(&manifest, "posix", 0);
#endif
    {
        char number[32];
        snprintf(number, sizeof number, "%d", options.jobs);
        freya_native_manifest_field(&manifest, number, 0);
        freya_native_manifest_field(&manifest, options.explain ? "1" : "0",
                       0);
    }
    freya_native_manifest_field(&manifest, toolchain, 0);
    freya_native_manifest_field(&manifest,
                   options.cxx == NULL ? "-" : options.cxx, 0);
    freya_native_manifest_field(&manifest,
                   options.ar == NULL ? "-" : options.ar, 0);
    freya_native_manifest_field(&manifest,
                   options.target_triple == NULL
                       ? "-"
                       : options.target_triple,
                   0);
    freya_native_manifest_field(&manifest,
                   options.sysroot == NULL ? "-"
                                           : options.sysroot,
                   0);
    {
        /* The shared cache directory is root-relative when
           written relative (set_cache_dir), so two checkouts
           naming the same shared directory reach the same
           cache wherever the client was invoked from. */
        char *cache_abs = NULL;
        char *cxx_hash;
        char *ar_hash;
        if (options.cache_dir != NULL) {
            if (is_absolute_path(options.cache_dir)) {
                cache_abs =
                    normalize_absolute(options.cache_dir);
            } else {
                char *joined = freya_native_join_path(
                    root_abs, options.cache_dir);
                cache_abs = normalize_absolute(joined);
                free(joined);
            }
        }
        freya_native_manifest_field(
            &manifest, cache_abs == NULL ? "-" : cache_abs, 0);
        free(cache_abs);
        freya_native_manifest_field(
            &manifest, options.hermetic ? "hermetic" : "open",
            0);
        freya_native_manifest_field(
            &manifest,
            options.remote_cache_url == NULL
                ? "-"
                : options.remote_cache_url,
            0);
        freya_native_manifest_field(
            &manifest,
            options.remote_cache_auth_env == NULL
                ? "-"
                : options.remote_cache_auth_env,
            0);
        cxx_hash = hash_tool_program(
            options.cxx != NULL
                ? options.cxx
                : strcmp(toolchain, "msvc") == 0 ? "cl"
                                                 : "c++");
        ar_hash = hash_tool_program(
            options.ar != NULL
                ? options.ar
                : strcmp(toolchain, "msvc") == 0 ? "lib"
                                                 : "ar");
        freya_native_manifest_field(&manifest, cxx_hash, 0);
        freya_native_manifest_field(&manifest, ar_hash, 0);
        free(cxx_hash);
        free(ar_hash);
    }
    freya_native_manifest_line_end(&manifest);
    free(freya_exe);

    for (i = 0; i < graph->target_count; i++) {
        const FreyaDeclaredTarget *target =
            &graph->targets[i];
        /* Test targets build no artifact and take no part
           in the action graph; freya test runs them. */
        if (target->kind == FREYA_DECLARED_TEST) continue;
        freya_native_manifest_field(&manifest, "target", 1);
        freya_native_manifest_field(&manifest, target->name, 0);
        freya_native_manifest_field(&manifest, kind_name(target->kind), 0);
        freya_native_manifest_field(&manifest, freya_build_profile_name(target->profile),
                       0);
        if (target->entry == NULL) {
            freya_native_manifest_field(&manifest, "-", 0);
        } else {
            char *entry = freya_native_join_path(root_abs, target->entry);
            freya_native_manifest_field(&manifest, entry, 0);
            free(entry);
        }
        freya_native_manifest_line_end(&manifest);
    }
    /* Custom outputs first, so the executor can order any
       action whose input a custom action produces. */
    for (i = 0; i < graph->target_count; i++) {
        const FreyaDeclaredTarget *target =
            &graph->targets[i];
        size_t j;
        if (target->kind != FREYA_DECLARED_CUSTOM) continue;
        for (j = 0; j < target->outputs.count; j++) {
            freya_native_manifest_field(&manifest, "custom_output", 1);
            freya_native_manifest_field(&manifest, target->name, 0);
            freya_native_manifest_field(&manifest, target->outputs.items[j],
                           0);
            freya_native_manifest_line_end(&manifest);
        }
    }
    for (i = 0; i < graph->target_count; i++) {
        const FreyaDeclaredTarget *target =
            &graph->targets[i];
        size_t j;
        if (target->kind == FREYA_DECLARED_TEST) continue;
        for (j = 0; j < target->deps.count; j++) {
            freya_native_manifest_field(&manifest, "dep", 1);
            freya_native_manifest_field(&manifest, target->name, 0);
            freya_native_manifest_field(&manifest, target->deps.items[j], 0);
            freya_native_manifest_line_end(&manifest);
        }
        if (target->kind == FREYA_DECLARED_CUSTOM) {
            for (j = 0; j < target->argv.count; j++) {
                freya_native_manifest_field(&manifest, "custom_argv", 1);
                freya_native_manifest_field(&manifest, target->name, 0);
                freya_native_manifest_field(&manifest, target->argv.items[j],
                               0);
                freya_native_manifest_line_end(&manifest);
            }
            for (j = 0; j < target->env.count; j++) {
                freya_native_manifest_field(&manifest, "custom_env", 1);
                freya_native_manifest_field(&manifest, target->name, 0);
                freya_native_manifest_field(&manifest, target->env.items[j],
                               0);
                freya_native_manifest_line_end(&manifest);
            }
            for (j = 0; j < target->inputs.count; j++) {
                char *input =
                    freya_native_join_path(root_abs, target->inputs.items[j]);
                freya_native_manifest_field(&manifest, "custom_input", 1);
                freya_native_manifest_field(&manifest, target->name, 0);
                freya_native_manifest_field(&manifest, input, 0);
                freya_native_manifest_line_end(&manifest);
                free(input);
            }
            continue;
        }
        /* Code generation inputs: common inputs, transitive
           module files, and declared srcs. Module files
           outside the root (std modules) are absolute
           already; the rest are root-relative. */
        for (j = 0; j < graph->common_inputs.count; j++) {
            char *input = freya_native_join_path(
                root_abs, graph->common_inputs.items[j]);
            freya_native_manifest_field(&manifest, "input", 1);
            freya_native_manifest_field(&manifest, target->name, 0);
            freya_native_manifest_field(&manifest, input, 0);
            freya_native_manifest_line_end(&manifest);
            free(input);
        }
        for (j = 0; j < target->module_files.count; j++) {
            const char *file = target->module_files.items[j];
            char *input = is_absolute_path(file)
                              ? freya_native_copy_string(file)
                              : freya_native_join_path(root_abs, file);
            freya_native_manifest_field(&manifest, "input", 1);
            freya_native_manifest_field(&manifest, target->name, 0);
            freya_native_manifest_field(&manifest, input, 0);
            freya_native_manifest_line_end(&manifest);
            free(input);
        }
        for (j = 0; j < target->srcs.count; j++) {
            char *input =
                freya_native_join_path(root_abs, target->srcs.items[j]);
            freya_native_manifest_field(&manifest, "input", 1);
            freya_native_manifest_field(&manifest, target->name, 0);
            freya_native_manifest_field(&manifest, input, 0);
            freya_native_manifest_line_end(&manifest);
            free(input);
        }
        /* Code generation outputs: the generated files for
           this target, plus its support archive when the
           generated graph links one. */
        {
            char *prefix = freya_native_join_path("gen", target->name);
            size_t prefix_length = strlen(prefix);
            const FreyaBuildTarget *final_target =
                freya_build_graph_find(&project.graph,
                                       target->name);
            int uses_support =
                final_target != NULL &&
                freya_declared_list_contains(
                    &final_target->dependencies,
                    "freya_cpp_support");
            size_t f;
            for (f = 0; f < project.file_count; f++) {
                const char *path = project.files[f].path;
                if (strncmp(path, prefix, prefix_length) == 0 &&
                    path[prefix_length] == '/') {
                    freya_native_manifest_field(&manifest, "codegen_output",
                                   1);
                    freya_native_manifest_field(&manifest, target->name, 0);
                    freya_native_manifest_field(&manifest, path, 0);
                    freya_native_manifest_line_end(&manifest);
                }
            }
            if (uses_support) {
                char *support = freya_native_join_path(
                    prefix, freya_cpp_support_bundle_filename());
                freya_native_manifest_field(&manifest, "codegen_output", 1);
                freya_native_manifest_field(&manifest, target->name, 0);
                freya_native_manifest_field(&manifest, support, 0);
                freya_native_manifest_line_end(&manifest);
                free(support);
            }
            free(prefix);
        }
    }
    /* Compile units from the generated graph: one per
       source of every inner target, with the include
       directories of the target and its graph dependencies
       plus the generated source directory itself. */
    for (i = 0; i < project.graph.target_count; i++) {
        const FreyaBuildTarget *inner =
            &project.graph.targets[i];
        const FreyaDeclaredTarget *owner;
        FreyaBuildStringList includes;
        size_t j;
        if (inner->kind == FREYA_BUILD_TARGET_CUSTOM_ACTION ||
            inner->kind ==
                FREYA_BUILD_TARGET_IMPORTED_ARCHIVE) {
            continue;
        }
        owner = owner_of(graph, inner->name);
        if (owner == NULL) continue;
        memset(&includes, 0, sizeof includes);
        {
            char *gen_src = freya_native_join_path("gen", owner->name);
            char *with_src = freya_native_join_path(gen_src, "src");
            add_unique(&includes, with_src);
            free(gen_src);
            free(with_src);
        }
        for (j = 0; j < inner->include_directories.count;
             j++) {
            add_unique(&includes,
                       inner->include_directories.items[j]);
        }
        for (j = 0; j < inner->dependencies.count; j++) {
            const FreyaBuildTarget *dependency =
                freya_build_graph_find(
                    &project.graph,
                    inner->dependencies.items[j]);
            size_t m;
            if (dependency == NULL) continue;
            for (m = 0;
                 m < dependency->include_directories.count;
                 m++) {
                add_unique(
                    &includes,
                    dependency->include_directories.items[m]);
            }
        }
        for (j = 0; j < inner->sources.count; j++) {
            size_t m;
            char number[32];
            freya_native_manifest_field(&manifest, "compile", 1);
            freya_native_manifest_field(&manifest, owner->name, 0);
            freya_native_manifest_field(&manifest, inner->sources.items[j],
                           0);
            snprintf(number, sizeof number, "%zu",
                     includes.count);
            freya_native_manifest_field(&manifest, number, 0);
            for (m = 0; m < includes.count; m++) {
                freya_native_manifest_field(&manifest, includes.items[m], 0);
            }
            snprintf(number, sizeof number, "%zu",
                     inner->compile_definitions.count);
            freya_native_manifest_field(&manifest, number, 0);
            for (m = 0;
                 m < inner->compile_definitions.count; m++) {
                freya_native_manifest_field(
                    &manifest,
                    inner->compile_definitions.items[m], 0);
            }
            freya_native_manifest_line_end(&manifest);
        }
        freya_declared_list_free(&includes);
    }
    /* Final link/archive facts per Freya target. */
    for (i = 0; i < graph->target_count; i++) {
        const FreyaDeclaredTarget *target =
            &graph->targets[i];
        const FreyaBuildTarget *final_target;
        FreyaBuildStringList link_libraries;
        FreyaBuildStringList windows_libraries;
        int uses_support;
        size_t j;
        if (target->kind == FREYA_DECLARED_CUSTOM ||
            target->kind == FREYA_DECLARED_TEST) {
            continue;
        }
        final_target =
            freya_build_graph_find(&project.graph, target->name);
        uses_support =
            final_target != NULL &&
            freya_declared_list_contains(
                &final_target->dependencies, "freya_cpp_support");
        memset(&link_libraries, 0, sizeof link_libraries);
        memset(&windows_libraries, 0, sizeof windows_libraries);
        for (j = 0; j < project.graph.target_count; j++) {
            const FreyaBuildTarget *inner =
                &project.graph.targets[j];
            size_t m;
            if (owner_of(graph, inner->name) != target) {
                continue;
            }
            for (m = 0; m < inner->link_libraries.count; m++) {
                add_unique(&link_libraries,
                           inner->link_libraries.items[m]);
            }
            for (m = 0;
                 m < inner->windows_link_libraries.count; m++) {
                add_unique(
                    &windows_libraries,
                    inner->windows_link_libraries.items[m]);
            }
        }
        if (uses_support) {
            const FreyaBuildTarget *support =
                freya_build_graph_find(&project.graph,
                                       "freya_cpp_support");
            if (support != NULL) {
                for (j = 0;
                     j < support->windows_link_libraries.count;
                     j++) {
                    add_unique(
                        &windows_libraries,
                        support->windows_link_libraries
                            .items[j]);
                }
            }
        }
        freya_native_manifest_field(&manifest, "final", 1);
        freya_native_manifest_field(&manifest, target->name, 0);
        if (uses_support) {
            char *prefix = freya_native_join_path("gen", target->name);
            char *support = freya_native_join_path(
                prefix, freya_cpp_support_bundle_filename());
            freya_native_manifest_field(&manifest, support, 0);
            free(prefix);
            free(support);
        } else {
            freya_native_manifest_field(&manifest, "-", 0);
        }
        {
            char number[32];
            snprintf(number, sizeof number, "%zu",
                     link_libraries.count);
            freya_native_manifest_field(&manifest, number, 0);
            for (j = 0; j < link_libraries.count; j++) {
                freya_native_manifest_field(&manifest,
                               link_libraries.items[j], 0);
            }
            snprintf(number, sizeof number, "%zu",
                     windows_libraries.count);
            freya_native_manifest_field(&manifest, number, 0);
            for (j = 0; j < windows_libraries.count; j++) {
                freya_native_manifest_field(&manifest,
                               windows_libraries.items[j], 0);
            }
        }
        freya_native_manifest_line_end(&manifest);
        freya_declared_list_free(&link_libraries);
        freya_declared_list_free(&windows_libraries);
    }
    freya_cpp_project_free(&project);
    free(root_abs);
    free(out_abs);
    if (manifest.data == NULL) return freya_native_copy_string("");
    return manifest.data;
}
