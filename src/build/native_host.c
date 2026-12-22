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

/* ---- Small dynamic string ---- */

typedef struct {
    char *data;
    size_t length;
    size_t capacity;
} Text;

static void text_putn(Text *text, const char *value,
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

static void text_puts(Text *text, const char *value) {
    text_putn(text, value, strlen(value));
}

static char *copy_string(const char *value) {
    char *copy = freya_declared_copy_string(value);
    if (copy == NULL) freya_declared_oom();
    return copy;
}

static char *join_path(const char *left, const char *right) {
    size_t left_length = strlen(left);
    size_t right_length = strlen(right);
    int separator = left_length > 0 &&
                    left[left_length - 1] != '/' &&
                    left[left_length - 1] != '\\';
    char *path = (char *)malloc(left_length + right_length +
                                (separator ? 2 : 1));
    if (path == NULL) freya_declared_oom();
    memcpy(path, left, left_length);
    if (separator) path[left_length++] = '/';
    memcpy(path + left_length, right, right_length + 1);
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
    Text result;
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
    text_puts(&result, prefix);
    for (i = 0; i < parts.count; i++) {
        if (i > 0) text_puts(&result, "/");
        text_puts(&result, parts.items[i]);
    }
    freya_declared_list_free(&parts);
    if (result.data == NULL) return copy_string(prefix);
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
        return copy_string(path);
    }
#else
    if (getcwd(cwd, sizeof cwd) == NULL) {
        return copy_string(path);
    }
#endif
    joined = join_path(cwd, path);
    normalized = normalize_absolute(joined);
    free(joined);
    return normalized;
}

/* Manifest fields are tab-separated lines; %, tab, and
   newlines in a field are percent-escaped. The executor
   decodes the same spelling. */
static void manifest_field(Text *manifest, const char *value,
                           int first) {
    const char *at;
    if (!first) text_puts(manifest, "\t");
    for (at = value; *at != '\0'; at++) {
        if (*at == '%') {
            text_puts(manifest, "%25");
        } else if (*at == '\t') {
            text_puts(manifest, "%09");
        } else if (*at == '\n') {
            text_puts(manifest, "%0A");
        } else if (*at == '\r') {
            text_puts(manifest, "%0D");
        } else {
            text_putn(manifest, at, 1);
        }
    }
}

static void manifest_line_end(Text *manifest) {
    text_puts(manifest, "\n");
}

static const char *kind_name(FreyaDeclaredKind kind) {
    switch (kind) {
    case FREYA_DECLARED_LIBRARY:
        return "library";
    case FREYA_DECLARED_CUSTOM:
        return "custom";
    case FREYA_DECLARED_BINARY:
    default:
        return "binary";
    }
}

static const char *profile_name(FreyaBuildProfile profile) {
    return profile == FREYA_BUILD_PROFILE_DEBUG ? "debug"
                                                : "release";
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
        if (declared->kind == FREYA_DECLARED_CUSTOM) continue;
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

static char *build_manifest(FreyaArena *arena,
                            const FreyaDeclaredGraph *graph,
                            const char *out_dir,
                            FreyaNativeBuildOptions options,
                            const char *toolchain,
                            FreyaDiagList *diags) {
    FreyaCppProject project;
    Text manifest;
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
                    ? copy_string("freya")
                    : (strchr(options.freya_executable, '/') !=
                               NULL ||
                           strchr(options.freya_executable,
                                  '\\') != NULL
                           ? absolutize(options.freya_executable)
                           : copy_string(
                                 options.freya_executable));
    manifest_field(&manifest, "meta", 1);
    manifest_field(&manifest, root_abs, 0);
    manifest_field(&manifest, out_abs, 0);
    manifest_field(&manifest, freya_exe, 0);
#if defined(_WIN32)
    manifest_field(&manifest, "windows", 0);
#else
    manifest_field(&manifest, "posix", 0);
#endif
    {
        char number[32];
        snprintf(number, sizeof number, "%d", options.jobs);
        manifest_field(&manifest, number, 0);
        manifest_field(&manifest, options.explain ? "1" : "0",
                       0);
    }
    manifest_field(&manifest, toolchain, 0);
    manifest_field(&manifest,
                   options.cxx == NULL ? "-" : options.cxx, 0);
    manifest_field(&manifest,
                   options.ar == NULL ? "-" : options.ar, 0);
    manifest_field(&manifest,
                   options.target_triple == NULL
                       ? "-"
                       : options.target_triple,
                   0);
    manifest_field(&manifest,
                   options.sysroot == NULL ? "-"
                                           : options.sysroot,
                   0);
    manifest_field(&manifest,
                   options.cache_dir == NULL
                       ? "-"
                       : options.cache_dir,
                   0);
    manifest_line_end(&manifest);
    free(freya_exe);

    for (i = 0; i < graph->target_count; i++) {
        const FreyaDeclaredTarget *target =
            &graph->targets[i];
        manifest_field(&manifest, "target", 1);
        manifest_field(&manifest, target->name, 0);
        manifest_field(&manifest, kind_name(target->kind), 0);
        manifest_field(&manifest, profile_name(target->profile),
                       0);
        if (target->entry == NULL) {
            manifest_field(&manifest, "-", 0);
        } else {
            char *entry = join_path(root_abs, target->entry);
            manifest_field(&manifest, entry, 0);
            free(entry);
        }
        manifest_line_end(&manifest);
    }
    /* Custom outputs first, so the executor can order any
       action whose input a custom action produces. */
    for (i = 0; i < graph->target_count; i++) {
        const FreyaDeclaredTarget *target =
            &graph->targets[i];
        size_t j;
        if (target->kind != FREYA_DECLARED_CUSTOM) continue;
        for (j = 0; j < target->outputs.count; j++) {
            manifest_field(&manifest, "custom_output", 1);
            manifest_field(&manifest, target->name, 0);
            manifest_field(&manifest, target->outputs.items[j],
                           0);
            manifest_line_end(&manifest);
        }
    }
    for (i = 0; i < graph->target_count; i++) {
        const FreyaDeclaredTarget *target =
            &graph->targets[i];
        size_t j;
        for (j = 0; j < target->deps.count; j++) {
            manifest_field(&manifest, "dep", 1);
            manifest_field(&manifest, target->name, 0);
            manifest_field(&manifest, target->deps.items[j], 0);
            manifest_line_end(&manifest);
        }
        if (target->kind == FREYA_DECLARED_CUSTOM) {
            for (j = 0; j < target->argv.count; j++) {
                manifest_field(&manifest, "custom_argv", 1);
                manifest_field(&manifest, target->name, 0);
                manifest_field(&manifest, target->argv.items[j],
                               0);
                manifest_line_end(&manifest);
            }
            for (j = 0; j < target->env.count; j++) {
                manifest_field(&manifest, "custom_env", 1);
                manifest_field(&manifest, target->name, 0);
                manifest_field(&manifest, target->env.items[j],
                               0);
                manifest_line_end(&manifest);
            }
            for (j = 0; j < target->inputs.count; j++) {
                char *input =
                    join_path(root_abs, target->inputs.items[j]);
                manifest_field(&manifest, "custom_input", 1);
                manifest_field(&manifest, target->name, 0);
                manifest_field(&manifest, input, 0);
                manifest_line_end(&manifest);
                free(input);
            }
            continue;
        }
        /* Code generation inputs: common inputs, transitive
           module files, and declared srcs. Module files
           outside the root (std modules) are absolute
           already; the rest are root-relative. */
        for (j = 0; j < graph->common_inputs.count; j++) {
            char *input = join_path(
                root_abs, graph->common_inputs.items[j]);
            manifest_field(&manifest, "input", 1);
            manifest_field(&manifest, target->name, 0);
            manifest_field(&manifest, input, 0);
            manifest_line_end(&manifest);
            free(input);
        }
        for (j = 0; j < target->module_files.count; j++) {
            const char *file = target->module_files.items[j];
            char *input = is_absolute_path(file)
                              ? copy_string(file)
                              : join_path(root_abs, file);
            manifest_field(&manifest, "input", 1);
            manifest_field(&manifest, target->name, 0);
            manifest_field(&manifest, input, 0);
            manifest_line_end(&manifest);
            free(input);
        }
        for (j = 0; j < target->srcs.count; j++) {
            char *input =
                join_path(root_abs, target->srcs.items[j]);
            manifest_field(&manifest, "input", 1);
            manifest_field(&manifest, target->name, 0);
            manifest_field(&manifest, input, 0);
            manifest_line_end(&manifest);
            free(input);
        }
        /* Code generation outputs: the generated files for
           this target, plus its support archive when the
           generated graph links one. */
        {
            char *prefix = join_path("gen", target->name);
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
                    manifest_field(&manifest, "codegen_output",
                                   1);
                    manifest_field(&manifest, target->name, 0);
                    manifest_field(&manifest, path, 0);
                    manifest_line_end(&manifest);
                }
            }
            if (uses_support) {
                char *support = join_path(
                    prefix, freya_cpp_support_bundle_filename());
                manifest_field(&manifest, "codegen_output", 1);
                manifest_field(&manifest, target->name, 0);
                manifest_field(&manifest, support, 0);
                manifest_line_end(&manifest);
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
            char *gen_src = join_path("gen", owner->name);
            char *with_src = join_path(gen_src, "src");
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
            manifest_field(&manifest, "compile", 1);
            manifest_field(&manifest, owner->name, 0);
            manifest_field(&manifest, inner->sources.items[j],
                           0);
            snprintf(number, sizeof number, "%zu",
                     includes.count);
            manifest_field(&manifest, number, 0);
            for (m = 0; m < includes.count; m++) {
                manifest_field(&manifest, includes.items[m], 0);
            }
            snprintf(number, sizeof number, "%zu",
                     inner->compile_definitions.count);
            manifest_field(&manifest, number, 0);
            for (m = 0;
                 m < inner->compile_definitions.count; m++) {
                manifest_field(
                    &manifest,
                    inner->compile_definitions.items[m], 0);
            }
            manifest_line_end(&manifest);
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
        if (target->kind == FREYA_DECLARED_CUSTOM) continue;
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
        manifest_field(&manifest, "final", 1);
        manifest_field(&manifest, target->name, 0);
        if (uses_support) {
            char *prefix = join_path("gen", target->name);
            char *support = join_path(
                prefix, freya_cpp_support_bundle_filename());
            manifest_field(&manifest, support, 0);
            free(prefix);
            free(support);
        } else {
            manifest_field(&manifest, "-", 0);
        }
        {
            char number[32];
            snprintf(number, sizeof number, "%zu",
                     link_libraries.count);
            manifest_field(&manifest, number, 0);
            for (j = 0; j < link_libraries.count; j++) {
                manifest_field(&manifest,
                               link_libraries.items[j], 0);
            }
            snprintf(number, sizeof number, "%zu",
                     windows_libraries.count);
            manifest_field(&manifest, number, 0);
            for (j = 0; j < windows_libraries.count; j++) {
                manifest_field(&manifest,
                               windows_libraries.items[j], 0);
            }
        }
        manifest_line_end(&manifest);
        freya_declared_list_free(&link_libraries);
        freya_declared_list_free(&windows_libraries);
    }
    freya_cpp_project_free(&project);
    free(root_abs);
    free(out_abs);
    if (manifest.data == NULL) return copy_string("");
    return manifest.data;
}

/* ---- Host primitives ---- */

static int make_directories(const char *path) {
    char *copy;
    char *at;
    int ok = 1;
    if (path == NULL || path[0] == '\0') return 0;
    copy = copy_string(path);
    for (at = copy + 1; *at != '\0'; at++) {
        if (*at == '/' || *at == '\\') {
            *at = '\0';
            if (copy[0] != '\0' &&
                !(isalpha((unsigned char)copy[0]) &&
                  copy[1] == ':' && copy[2] == '\0')) {
#if defined(_WIN32)
                if (_mkdir(copy) != 0 && errno != EEXIST) {
                    ok = 0;
                }
#else
                if (mkdir(copy, 0777) != 0 && errno != EEXIST) {
                    ok = 0;
                }
#endif
            }
            *at = '/';
        }
    }
#if defined(_WIN32)
    if (_mkdir(copy) != 0 && errno != EEXIST) ok = 0;
#else
    if (mkdir(copy, 0777) != 0 && errno != EEXIST) ok = 0;
#endif
    free(copy);
    return ok;
}

static int make_parent_directories(const char *path) {
    const char *slash = strrchr(path, '/');
    const char *backslash = strrchr(path, '\\');
    char *parent;
    int ok;
    if (backslash != NULL &&
        (slash == NULL || backslash > slash)) {
        slash = backslash;
    }
    if (slash == NULL) return 1;
    if (slash == path) return 1;
    parent = freya_declared_copy_range(
        path, (size_t)(slash - path));
    if (parent == NULL) freya_declared_oom();
    ok = make_directories(parent);
    free(parent);
    return ok;
}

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
    if (!make_parent_directories(path)) return 0;
    file = fopen(path, "wb");
    if (file == NULL) return 0;
    if (length > 0 && fwrite(data, 1, length, file) != length) {
        fclose(file);
        return 0;
    }
    return fclose(file) == 0;
}

static const char *arg_string(const FreyaValue *args, size_t at) {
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
    data = read_whole_file(arg_string(args, 0), &length);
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
        (const unsigned char *)arg_string(args, 0),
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
    data = read_whole_file(arg_string(args, 0), &length);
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
        arg_string(args, 0),
        (const unsigned char *)arg_string(args, 1),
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
    const char *path = arg_string(args, 0);
    char *temporary = join_path(path, ".tmp");
    int ok;
    (void)userdata;
    (void)argc;
    (void)error;
    (void)error_capacity;
    /* join_path inserts a separator; the temporary name is
       the path with a suffix, so rebuild it directly. */
    free(temporary);
    temporary = (char *)malloc(strlen(path) + 5);
    if (temporary == NULL) freya_declared_oom();
    sprintf(temporary, "%s.tmp", path);
    ok = write_whole_file(
        temporary,
        (const unsigned char *)arg_string(args, 1),
        args[1].kind == FREYA_TYPE_STRING
            ? args[1].string->length
            : 0);
    if (ok) {
#if defined(_WIN32)
        ok = MoveFileExA(temporary, path,
                         MOVEFILE_REPLACE_EXISTING) != 0;
#else
        ok = rename(temporary, path) == 0;
#endif
    }
    if (!ok) remove(temporary);
    free(temporary);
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
        stat(arg_string(args, 0), &info) == 0);
    return 0;
}

static int host_remove(void *userdata, const FreyaValue *args,
                       size_t argc, FreyaValue *result,
                       char *error, size_t error_capacity) {
    const char *path = arg_string(args, 0);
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

static int host_copy_file(void *userdata, const FreyaValue *args,
                          size_t argc, FreyaValue *result,
                          char *error, size_t error_capacity) {
    size_t length = 0;
    unsigned char *data;
    int ok = 0;
    (void)userdata;
    (void)argc;
    (void)error;
    (void)error_capacity;
    data = read_whole_file(arg_string(args, 0), &length);
    if (data != NULL) {
        ok = write_whole_file(arg_string(args, 1), data, length);
#if !defined(_WIN32)
        if (ok) {
            /* A restored executable keeps its mode: the
               cache stores bytes, and the copy carries the
               source permissions with them. */
            struct stat info;
            if (stat(arg_string(args, 0), &info) == 0) {
                chmod(arg_string(args, 1), info.st_mode & 0777);
            }
        }
#endif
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
        make_directories(arg_string(args, 0)));
    return 0;
}

static int host_error(void *userdata, const FreyaValue *args,
                      size_t argc, FreyaValue *result,
                      char *error, size_t error_capacity) {
    (void)userdata;
    (void)argc;
    (void)error;
    (void)error_capacity;
    fprintf(stderr, "%s\n", arg_string(args, 0));
    *result = freya_value_void();
    return 0;
}

/* ---- Batch process primitive ---- */

typedef struct {
    char *id;
    char *cwd;
    char *log_path;
    int declared_env;
    FreyaBuildStringList env;
    FreyaBuildStringList argv;
    int status;
} BatchItem;

static char *unescape_field(const char *field) {
    Text result;
    const char *at;
    memset(&result, 0, sizeof result);
    for (at = field; *at != '\0'; at++) {
        if (at[0] == '%' && at[1] != '\0' && at[2] != '\0') {
            char hex[3] = {at[1], at[2], '\0'};
            long value = strtol(hex, NULL, 16);
            char one = (char)value;
            text_putn(&result, &one, 1);
            at += 2;
        } else {
            text_putn(&result, at, 1);
        }
    }
    if (result.data == NULL) return copy_string("");
    return result.data;
}

/* Spec lines, tab-separated with the manifest escaping:
   id, cwd, log path, env mode ("inherit" or "declared"),
   env count, env entries, argv tokens. */
static BatchItem *parse_batch(const char *spec, size_t *count_out) {
    BatchItem *items = NULL;
    size_t count = 0;
    size_t capacity = 0;
    const char *cursor = spec;
    while (*cursor != '\0') {
        const char *line_end = strchr(cursor, '\n');
        size_t line_length =
            line_end == NULL ? strlen(cursor)
                             : (size_t)(line_end - cursor);
        char *line =
            freya_declared_copy_range(cursor, line_length);
        FreyaBuildStringList fields;
        char *at;
        BatchItem *item;
        size_t env_count;
        size_t f;
        if (line == NULL) freya_declared_oom();
        memset(&fields, 0, sizeof fields);
        at = line;
        for (;;) {
            char *tab = strchr(at, '\t');
            char *field;
            if (tab != NULL) *tab = '\0';
            field = unescape_field(at);
            freya_declared_list_add_or_oom(&fields, field);
            free(field);
            if (tab == NULL) break;
            at = tab + 1;
        }
        free(line);
        if (fields.count >= 5) {
            if (count == capacity) {
                capacity = capacity == 0 ? 8 : capacity * 2;
                items = (BatchItem *)realloc(
                    items, capacity * sizeof *items);
                if (items == NULL) freya_declared_oom();
            }
            item = &items[count++];
            memset(item, 0, sizeof *item);
            item->id = copy_string(fields.items[0]);
            item->cwd = copy_string(fields.items[1]);
            item->log_path = copy_string(fields.items[2]);
            item->declared_env =
                strcmp(fields.items[3], "declared") == 0;
            env_count =
                (size_t)strtol(fields.items[4], NULL, 10);
            item->status = 125;
            for (f = 0; f < env_count &&
                        5 + f < fields.count;
                 f++) {
                freya_declared_list_add_or_oom(
                    &item->env, fields.items[5 + f]);
            }
            for (f = 5 + env_count; f < fields.count; f++) {
                freya_declared_list_add_or_oom(
                    &item->argv, fields.items[f]);
            }
        }
        freya_declared_list_free(&fields);
        cursor = line_end == NULL ? cursor + line_length
                                  : line_end + 1;
    }
    *count_out = count;
    return items;
}

static void free_batch(BatchItem *items, size_t count) {
    size_t i;
    for (i = 0; i < count; i++) {
        free(items[i].id);
        free(items[i].cwd);
        free(items[i].log_path);
        freya_declared_list_free(&items[i].env);
        freya_declared_list_free(&items[i].argv);
    }
    free(items);
}

#if !defined(_WIN32)
static void run_batch_posix(BatchItem *items, size_t count) {
    pid_t *pids = (pid_t *)calloc(count == 0 ? 1 : count,
                                  sizeof *pids);
    size_t remaining = 0;
    size_t i;
    int failed = 0;
    if (pids == NULL) freya_declared_oom();
    for (i = 0; i < count; i++) {
        int log_fd;
        pid_t pid;
        make_parent_directories(items[i].log_path);
        log_fd = open(items[i].log_path,
                      O_WRONLY | O_CREAT | O_TRUNC, 0666);
        if (log_fd < 0) {
            items[i].status = 126;
            continue;
        }
        pid = fork();
        if (pid < 0) {
            close(log_fd);
            items[i].status = 126;
            continue;
        }
        if (pid == 0) {
            int null_fd = open("/dev/null", O_RDONLY);
            char **argv = (char **)calloc(
                items[i].argv.count + 1, sizeof *argv);
            size_t m;
            if (chdir(items[i].cwd) != 0) _exit(126);
            if (null_fd >= 0) {
                dup2(null_fd, STDIN_FILENO);
            }
            dup2(log_fd, STDOUT_FILENO);
            dup2(log_fd, STDERR_FILENO);
            for (m = 0; m < items[i].argv.count; m++) {
                argv[m] = items[i].argv.items[m];
            }
            argv[items[i].argv.count] = NULL;
            if (items[i].declared_env) {
                /* Exactly the declared environment, plus
                   nothing the host happens to carry. */
                char **envp = (char **)calloc(
                    items[i].env.count + 1, sizeof *envp);
                for (m = 0; m < items[i].env.count; m++) {
                    envp[m] = items[i].env.items[m];
                }
                envp[items[i].env.count] = NULL;
                execve(argv[0], argv, envp);
                /* A bare program name still resolves
                   through the host PATH for the search;
                   the child environment stays declared. */
                if (strchr(argv[0], '/') == NULL) {
                    const char *path = getenv("PATH");
                    if (path != NULL) {
                        char *copy = copy_string(path);
                        char *save = NULL;
                        char *dir =
                            strtok_r(copy, ":", &save);
                        while (dir != NULL) {
                            char *candidate =
                                join_path(dir[0] == '\0' ? "."
                                                         : dir,
                                          argv[0]);
                            execve(candidate, argv, envp);
                            free(candidate);
                            dir = strtok_r(NULL, ":", &save);
                        }
                        free(copy);
                    }
                }
            } else {
                size_t m;
                for (m = 0; m < items[i].env.count; m++) {
                    char *entry = items[i].env.items[m];
                    char *equals = strchr(entry, '=');
                    if (equals != NULL) {
                        *equals = '\0';
                        setenv(entry, equals + 1, 1);
                        *equals = '=';
                    }
                }
                execvp(argv[0], argv);
            }
            _exit(127);
        }
        close(log_fd);
        pids[i] = pid;
        remaining++;
    }
    while (remaining > 0) {
        int status;
        pid_t pid = waitpid(-1, &status, 0);
        if (pid < 0) {
            if (errno == EINTR) continue;
            break;
        }
        for (i = 0; i < count; i++) {
            if (pids[i] == pid) {
                items[i].status =
                    WIFEXITED(status) ? WEXITSTATUS(status)
                                      : 128;
                pids[i] = 0;
                remaining--;
                if (items[i].status != 0 && !failed) {
                    size_t m;
                    failed = 1;
                    /* Fail fast: terminate the rest of the
                       batch rather than building on a
                       failure. */
                    for (m = 0; m < count; m++) {
                        if (pids[m] > 0) {
                            kill(pids[m], SIGTERM);
                        }
                    }
                }
                break;
            }
        }
    }
    free(pids);
}
#else
static char *quote_windows_arg(const char *arg) {
    Text result;
    const char *at;
    int needs_quotes = arg[0] == '\0';
    memset(&result, 0, sizeof result);
    for (at = arg; *at != '\0'; at++) {
        if (*at == ' ' || *at == '\t' || *at == '"') {
            needs_quotes = 1;
        }
    }
    if (!needs_quotes) return copy_string(arg);
    text_puts(&result, "\"");
    for (at = arg; *at != '\0'; at++) {
        if (*at == '"') {
            text_puts(&result, "\\\"");
        } else if (*at == '\\') {
            const char *run = at;
            size_t backslashes = 0;
            size_t m;
            while (*run == '\\') {
                backslashes++;
                run++;
            }
            if (*run == '"' || *run == '\0') {
                for (m = 0; m < backslashes * 2; m++) {
                    text_puts(&result, "\\");
                }
            } else {
                for (m = 0; m < backslashes; m++) {
                    text_puts(&result, "\\");
                }
            }
            at = run - 1;
        } else {
            text_putn(&result, at, 1);
        }
    }
    text_puts(&result, "\"");
    return result.data == NULL ? copy_string("\"\"")
                               : result.data;
}

static void run_batch_windows(BatchItem *items, size_t count) {
    HANDLE *processes = (HANDLE *)calloc(
        count == 0 ? 1 : count, sizeof *processes);
    size_t remaining = 0;
    size_t i;
    int failed = 0;
    if (processes == NULL) freya_declared_oom();
    for (i = 0; i < count; i++) {
        SECURITY_ATTRIBUTES security;
        HANDLE log_handle;
        STARTUPINFOA startup;
        PROCESS_INFORMATION process;
        Text command;
        char *environment = NULL;
        size_t m;
        make_parent_directories(items[i].log_path);
        memset(&security, 0, sizeof security);
        security.nLength = sizeof security;
        security.bInheritHandle = TRUE;
        log_handle = CreateFileA(
            items[i].log_path, GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE, &security,
            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (log_handle == INVALID_HANDLE_VALUE) {
            items[i].status = 126;
            continue;
        }
        memset(&command, 0, sizeof command);
        for (m = 0; m < items[i].argv.count; m++) {
            char *quoted =
                quote_windows_arg(items[i].argv.items[m]);
            if (m > 0) text_puts(&command, " ");
            text_puts(&command, quoted);
            free(quoted);
        }
        if (items[i].declared_env) {
            Text block;
            memset(&block, 0, sizeof block);
            for (m = 0; m < items[i].env.count; m++) {
                text_putn(&block, items[i].env.items[m],
                          strlen(items[i].env.items[m]) + 1);
            }
            text_putn(&block, "", 1);
            environment = block.data;
        } else if (items[i].env.count > 0) {
            /* Inherit plus overrides: rebuild the block. */
            char *parent = GetEnvironmentStringsA();
            Text block;
            memset(&block, 0, sizeof block);
            if (parent != NULL) {
                const char *at = parent;
                while (*at != '\0') {
                    size_t length = strlen(at);
                    const char *equals = strchr(at, '=');
                    int overridden = 0;
                    if (equals != NULL && equals != at) {
                        for (m = 0; m < items[i].env.count;
                             m++) {
                            const char *entry =
                                items[i].env.items[m];
                            const char *entry_equals =
                                strchr(entry, '=');
                            if (entry_equals != NULL &&
                                (size_t)(entry_equals - entry) ==
                                    (size_t)(equals - at) &&
                                _strnicmp(entry, at,
                                          (size_t)(equals -
                                                   at)) == 0) {
                                overridden = 1;
                            }
                        }
                    }
                    if (!overridden) {
                        text_putn(&block, at, length + 1);
                    }
                    at += length + 1;
                }
                FreeEnvironmentStringsA(parent);
            }
            for (m = 0; m < items[i].env.count; m++) {
                text_putn(&block, items[i].env.items[m],
                          strlen(items[i].env.items[m]) + 1);
            }
            text_putn(&block, "", 1);
            environment = block.data;
        }
        memset(&startup, 0, sizeof startup);
        startup.cb = sizeof startup;
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        startup.hStdOutput = log_handle;
        startup.hStdError = log_handle;
        memset(&process, 0, sizeof process);
        if (!CreateProcessA(
                NULL, command.data, NULL, NULL, TRUE, 0,
                environment, items[i].cwd, &startup,
                &process)) {
            items[i].status = 127;
            CloseHandle(log_handle);
            free(command.data);
            free(environment);
            continue;
        }
        CloseHandle(process.hThread);
        CloseHandle(log_handle);
        free(command.data);
        free(environment);
        processes[i] = process.hProcess;
        remaining++;
    }
    while (remaining > 0) {
        HANDLE handles[MAXIMUM_WAIT_OBJECTS];
        size_t indexes[MAXIMUM_WAIT_OBJECTS];
        size_t handle_count = 0;
        DWORD waited;
        for (i = 0; i < count &&
                    handle_count < MAXIMUM_WAIT_OBJECTS;
             i++) {
            if (processes[i] != NULL) {
                handles[handle_count] = processes[i];
                indexes[handle_count] = i;
                handle_count++;
            }
        }
        if (handle_count == 0) break;
        waited = WaitForMultipleObjects(
            (DWORD)handle_count, handles, FALSE, INFINITE);
        if (waited >= WAIT_OBJECT_0 &&
            waited < WAIT_OBJECT_0 + handle_count) {
            size_t at = indexes[waited - WAIT_OBJECT_0];
            DWORD code = 128;
            GetExitCodeProcess(processes[at], &code);
            items[at].status = (int)code;
            CloseHandle(processes[at]);
            processes[at] = NULL;
            remaining--;
            if (items[at].status != 0 && !failed) {
                failed = 1;
                for (i = 0; i < count; i++) {
                    if (processes[i] != NULL) {
                        TerminateProcess(processes[i], 125);
                    }
                }
            }
        } else {
            break;
        }
    }
    free(processes);
}
#endif

static int host_run_batch(void *userdata, const FreyaValue *args,
                          size_t argc, FreyaValue *result,
                          char *error, size_t error_capacity) {
    size_t count = 0;
    BatchItem *items;
    Text output;
    size_t i;
    (void)userdata;
    (void)argc;
    (void)error;
    (void)error_capacity;
    items = parse_batch(arg_string(args, 0), &count);
#if defined(_WIN32)
    run_batch_windows(items, count);
#else
    run_batch_posix(items, count);
#endif
    memset(&output, 0, sizeof output);
    for (i = 0; i < count; i++) {
        char number[32];
        manifest_field(&output, items[i].id, 1);
        snprintf(number, sizeof number, "%d", items[i].status);
        manifest_field(&output, number, 0);
        manifest_line_end(&output);
    }
    free_batch(items, count);
    *result = freya_value_string(
        output.data == NULL ? "" : output.data, output.length);
    free(output.data);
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
        "import \"std/build_executor\" as executor\n"
        "pub function run_build(manifest: string) -> int:\n"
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
        {"build_host_run_batch", host_run_batch, NULL},
    };
    if (options.jobs < 1) {
        freya_declared_diag(arena, diags, graph->build_file,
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
                            "--target-triple and --sysroot "
                            "need the gnu toolchain; the "
                            "msvc toolchain selects its "
                            "target through the compiler "
                            "program");
        return 2;
    }
    manifest = build_manifest(arena, graph, out_dir, options,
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
    status = freya_vm_call_function(
        arena, compiled, diags, stdout, vm_options,
        function_index, args, 1, &result);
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
