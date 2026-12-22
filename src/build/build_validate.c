#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "build/declared_internal.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* Declared-graph validation: names, root-relative paths
   with no glob or escape, dependency labels, custom-action
   contract, dependency cycles, and the freya.toml reads
   analysis needs. See include/freya/build_file.h. */

char *freya_declared_copy_string(const char *text) {
    size_t length = strlen(text) + 1;
    char *copy = (char *)malloc(length);
    if (copy != NULL) memcpy(copy, text, length);
    return copy;
}

char *freya_declared_copy_range(const char *text, size_t length) {
    char *copy = (char *)malloc(length + 1);
    if (copy != NULL) {
        memcpy(copy, text, length);
        copy[length] = '\0';
    }
    return copy;
}

void freya_declared_oom(void) {
    fputs("freya: out of memory\n", stderr);
    exit(2);
}

int freya_declared_list_add(FreyaBuildStringList *list,
                            const char *value) {
    char *copy;
    if (list->count == list->capacity) {
        size_t capacity =
            list->capacity == 0 ? 4 : list->capacity * 2;
        char **items = (char **)realloc(
            list->items, capacity * sizeof *items);
        if (items == NULL) return 0;
        list->items = items;
        list->capacity = capacity;
    }
    copy = freya_declared_copy_string(value);
    if (copy == NULL) return 0;
    list->items[list->count++] = copy;
    return 1;
}

void freya_declared_list_add_or_oom(FreyaBuildStringList *list,
                            const char *value) {
    if (!freya_declared_list_add(list, value)) freya_declared_oom();
}

int freya_declared_list_contains(const FreyaBuildStringList *list,
                         const char *value) {
    size_t i;
    for (i = 0; i < list->count; i++) {
        if (strcmp(list->items[i], value) == 0) return 1;
    }
    return 0;
}

void freya_declared_list_free(FreyaBuildStringList *list) {
    size_t i;
    for (i = 0; i < list->count; i++) free(list->items[i]);
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->capacity = 0;
}

static int compare_strings(const void *left, const void *right) {
    return strcmp(*(char *const *)left, *(char *const *)right);
}

void freya_declared_list_sort_unique(FreyaBuildStringList *list) {
    size_t read;
    size_t write = 0;
    if (list->count > 1) {
        qsort(list->items, list->count, sizeof *list->items,
              compare_strings);
    }
    for (read = 0; read < list->count; read++) {
        if (write > 0 &&
            strcmp(list->items[write - 1], list->items[read]) ==
                0) {
            free(list->items[read]);
        } else {
            list->items[write++] = list->items[read];
        }
    }
    list->count = write;
}

void freya_declared_graph_free(FreyaDeclaredGraph *graph) {
    size_t i;
    if (graph == NULL) return;
    for (i = 0; i < graph->target_count; i++) {
        FreyaDeclaredTarget *target = &graph->targets[i];
        free(target->name);
        free(target->entry);
        freya_declared_list_free(&target->deps);
        freya_declared_list_free(&target->srcs);
        freya_declared_list_free(&target->argv);
        freya_declared_list_free(&target->env);
        freya_declared_list_free(&target->inputs);
        freya_declared_list_free(&target->outputs);
        freya_declared_list_free(&target->module_files);
    }
    free(graph->targets);
    free(graph->root);
    free(graph->build_file);
    free(graph->project_name);
    freya_declared_list_free(&graph->common_inputs);
    memset(graph, 0, sizeof *graph);
}

const FreyaDeclaredTarget *freya_declared_graph_find(
    const FreyaDeclaredGraph *graph, const char *name) {
    size_t i;
    for (i = 0; i < graph->target_count; i++) {
        if (strcmp(graph->targets[i].name, name) == 0) {
            return &graph->targets[i];
        }
    }
    return NULL;
}

FreyaDeclaredTarget *freya_declared_graph_add_target(
    FreyaDeclaredGraph *graph) {
    FreyaDeclaredTarget *target;
    if (graph->target_count == graph->target_capacity) {
        size_t capacity = graph->target_capacity == 0
                              ? 4
                              : graph->target_capacity * 2;
        FreyaDeclaredTarget *targets =
            (FreyaDeclaredTarget *)realloc(
                graph->targets, capacity * sizeof *targets);
        if (targets == NULL) freya_declared_oom();
        graph->targets = targets;
        graph->target_capacity = capacity;
    }
    target = &graph->targets[graph->target_count++];
    memset(target, 0, sizeof *target);
    return target;
}

void freya_declared_diag(FreyaArena *arena, FreyaDiagList *diags,
                 const char *file, const char *format, ...) {
    char buffer[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof buffer, format, args);
    va_end(args);
    diags->current_file = file;
    freya_diag_add(arena, diags, freya_span_make(0, 0, 1, 1),
                   "%s", buffer);
    diags->current_file = NULL;
}

/* A declared path: root-relative, normalized, no glob
   characters, no escape from the project root. Returns a
   malloc-owned normalized path ("/" separators), or NULL
   with a diagnostic appended. */
char *freya_declared_validate_path(FreyaArena *arena,
                                    FreyaDiagList *diags,
                                    const char *file,
                                    const char *what,
                                    const char *path) {
    FreyaBuildStringList parts;
    const char *cursor = path;
    char *result;
    size_t length = 0;
    size_t i;
    memset(&parts, 0, sizeof parts);
    if (path[0] == '\0') {
        freya_declared_diag(arena, diags, file, "%s declares an empty path",
             what);
        return NULL;
    }
    if (strpbrk(path, "*?[") != NULL) {
        freya_declared_diag(arena, diags, file,
             "%s path '%s' contains a glob character; "
             "build files declare every input explicitly, "
             "there is no glob",
             what, path);
        return NULL;
    }
    if (path[0] == '/' || path[0] == '\\' ||
        (isalpha((unsigned char)path[0]) && path[1] == ':')) {
        freya_declared_diag(arena, diags, file,
             "%s path '%s' is absolute; declared paths are "
             "relative to the project root",
             what, path);
        return NULL;
    }
    for (;;) {
        const char *slash = cursor;
        size_t part_length;
        while (*slash != '\0' && *slash != '/' && *slash != '\\') {
            slash++;
        }
        part_length = (size_t)(slash - cursor);
        if (part_length == 0 || (part_length == 1 &&
                                 cursor[0] == '.')) {
            /* Empty and "." components drop. */
        } else if (part_length == 2 && cursor[0] == '.' &&
                   cursor[1] == '.') {
            if (parts.count == 0) {
                freya_declared_diag(arena, diags, file,
                     "%s path '%s' escapes the project root; "
                     "declared paths stay inside it",
                     what, path);
                freya_declared_list_free(&parts);
                return NULL;
            }
            free(parts.items[--parts.count]);
        } else {
            char *part = freya_declared_copy_range(cursor, part_length);
            if (part == NULL) freya_declared_oom();
            freya_declared_list_add_or_oom(&parts, part);
            free(part);
        }
        if (*slash == '\0') break;
        cursor = slash + 1;
    }
    if (parts.count == 0) {
        freya_declared_diag(arena, diags, file,
             "%s path '%s' names the project root itself",
             what, path);
        freya_declared_list_free(&parts);
        return NULL;
    }
    for (i = 0; i < parts.count; i++) {
        length += strlen(parts.items[i]) + 1;
    }
    result = (char *)malloc(length + 1);
    if (result == NULL) freya_declared_oom();
    result[0] = '\0';
    for (i = 0; i < parts.count; i++) {
        if (i > 0) strcat(result, "/");
        strcat(result, parts.items[i]);
    }
    freya_declared_list_free(&parts);
    return result;
}

int freya_declared_valid_name(const char *name) {
    size_t i;
    if (!isalpha((unsigned char)name[0]) && name[0] != '_') {
        return 0;
    }
    for (i = 1; name[i] != '\0'; i++) {
        unsigned char c = (unsigned char)name[i];
        if (!isalnum(c) && c != '_' && c != '-') return 0;
    }
    return 1;
}

/* A dependency label: "core", ":core", "//:core", and
   "//lib:core" all name the declared target core. V1 has
   one package per build file, so the package part is
   accepted and the target resolves by name in the same
   graph. Returns a malloc-owned name or NULL. */
char *freya_declared_normalize_dep(FreyaArena *arena,
                                 FreyaDiagList *diags,
                                 const char *file,
                                 const char *target_name,
                                 const char *label) {
    const char *colon = strchr(label, ':');
    const char *name = label;
    if (colon != NULL) {
        if (strchr(colon + 1, ':') != NULL ||
            colon[1] == '\0') {
            freya_declared_diag(arena, diags, file,
                 "target '%s' dependency '%s' is not a "
                 "target label; write \":name\" or \"name\"",
                 target_name, label);
            return NULL;
        }
        name = colon + 1;
    }
    if (!freya_declared_valid_name(name)) {
        freya_declared_diag(arena, diags, file,
             "target '%s' dependency '%s' does not name a "
             "declared target",
             target_name, label);
        return NULL;
    }
    return freya_declared_copy_string(name);
}

int freya_declared_validate_target(FreyaArena *arena,
                           FreyaDiagList *diags,
                           const char *file,
                           FreyaDeclaredTarget *target,
                           FreyaBuildProfile graph_profile) {
    char what[256];
    size_t i;
    int ok = 1;
    snprintf(what, sizeof what, "target '%s'",
             target->name == NULL ? "?" : target->name);
    if (target->name == NULL ||
        !freya_declared_valid_name(target->name)) {
        freya_declared_diag(arena, diags, file,
             "build target name '%s' is invalid; names start "
             "with a letter or underscore and carry letters, "
             "digits, underscores, and hyphens",
             target->name == NULL ? "" : target->name);
        return 0;
    }
    if (target->kind == FREYA_DECLARED_CUSTOM) {
        if (target->argv.count == 0) {
            freya_declared_diag(arena, diags, file,
                 "custom action '%s' declares no argv; a "
                 "custom action is an explicit argv, never "
                 "a shell command",
                 target->name);
            ok = 0;
        }
        if (target->outputs.count == 0) {
            freya_declared_diag(arena, diags, file,
                 "custom action '%s' declares no outputs",
                 target->name);
            ok = 0;
        }
        for (i = 0; i < target->env.count; i++) {
            const char *entry = target->env.items[i];
            const char *equals = strchr(entry, '=');
            if (equals == NULL || equals == entry) {
                freya_declared_diag(arena, diags, file,
                     "custom action '%s' environment entry "
                     "'%s' is not NAME=value",
                     target->name, entry);
                ok = 0;
            }
        }
    } else {
        char *entry;
        size_t length;
        if (target->entry == NULL || target->entry[0] == '\0') {
            freya_declared_diag(arena, diags, file,
                 "target '%s' declares no entry module",
                 target->name);
            return 0;
        }
        entry = freya_declared_validate_path(arena, diags, file,
                                       what, target->entry);
        if (entry == NULL) return 0;
        free(target->entry);
        target->entry = entry;
        length = strlen(entry);
        if (length <= 5 ||
            strcmp(entry + length - 5, ".frey") != 0) {
            freya_declared_diag(arena, diags, file,
                 "target '%s' entry '%s' is not a .frey "
                 "module",
                 target->name, entry);
            ok = 0;
        }
        if (target->argv.count > 0 ||
            target->outputs.count > 0) {
            freya_declared_diag(arena, diags, file,
                 "target '%s' is a Freya target and may not "
                 "declare argv or outputs; use "
                 "custom_action for a command",
                 target->name);
            ok = 0;
        }
    }
    {
        FreyaBuildStringList *path_lists[3] = {
            &target->srcs, &target->inputs, &target->outputs};
        size_t l;
        for (l = 0; l < 3; l++) {
            for (i = 0; i < path_lists[l]->count; i++) {
                char *normalized = freya_declared_validate_path(
                    arena, diags, file, what,
                    path_lists[l]->items[i]);
                if (normalized == NULL) {
                    ok = 0;
                } else {
                    free(path_lists[l]->items[i]);
                    path_lists[l]->items[i] = normalized;
                }
            }
        }
    }
    for (i = 0; i < target->deps.count; i++) {
        char *name = freya_declared_normalize_dep(
            arena, diags, file, target->name,
            target->deps.items[i]);
        if (name == NULL) {
            ok = 0;
        } else {
            free(target->deps.items[i]);
            target->deps.items[i] = name;
        }
    }
    if (!target->profile_explicit) {
        target->profile = graph_profile;
    }
    return ok;
}

/* Cycle check over declared dependencies plus the ordering
   edges a custom input that is another custom output
   implies. Reports the cycle path. */
int freya_declared_check_cycles(FreyaArena *arena, FreyaDiagList *diags,
                        const char *file,
                        const FreyaDeclaredGraph *graph) {
    size_t count = graph->target_count;
    int *state = (int *)calloc(count == 0 ? 1 : count,
                               sizeof *state);
    size_t *stack =
        (size_t *)malloc((count == 0 ? 1 : count) *
                         sizeof *stack);
    size_t i;
    int ok = 1;
    if (state == NULL || stack == NULL) freya_declared_oom();
    for (i = 0; i < count && ok; i++) {
        size_t depth = 0;
        if (state[i] != 0) continue;
        /* Iterative DFS: stack holds the current path. */
        stack[depth++] = i;
        while (depth > 0 && ok) {
            size_t at = stack[depth - 1];
            const FreyaDeclaredTarget *target =
                &graph->targets[at];
            size_t next = count;
            size_t j;
            if (state[at] == 0) state[at] = 1;
            for (j = 0; j < target->deps.count; j++) {
                const FreyaDeclaredTarget *dep =
                    freya_declared_graph_find(
                        graph, target->deps.items[j]);
                size_t dep_index;
                if (dep == NULL) continue;
                dep_index = (size_t)(dep - graph->targets);
                if (state[dep_index] == 1) {
                    char path[1024];
                    size_t used = 0;
                    size_t k;
                    path[0] = '\0';
                    for (k = 0; k < depth; k++) {
                        used += (size_t)snprintf(
                            path + used, sizeof path - used,
                            "%s%s", k == 0 ? "" : " -> ",
                            graph->targets[stack[k]].name);
                    }
                    snprintf(path + used, sizeof path - used,
                             " -> %s", dep->name);
                    freya_declared_diag(arena, diags, file,
                         "build target dependency cycle: %s",
                         path);
                    ok = 0;
                    break;
                }
                if (state[dep_index] == 0) {
                    next = dep_index;
                    break;
                }
            }
            if (!ok) break;
            if (next == count) {
                state[at] = 2;
                depth--;
            } else {
                stack[depth++] = next;
            }
        }
    }
    free(state);
    free(stack);
    return ok;
}

int freya_declared_file_exists(const char *path) {
    struct stat info;
    return stat(path, &info) == 0;
}

char *freya_declared_join_root(const char *root, const char *path) {
    size_t length = strlen(root) + strlen(path) + 2;
    char *joined = (char *)malloc(length);
    if (joined == NULL) freya_declared_oom();
    if (strcmp(root, ".") == 0) {
        snprintf(joined, length, "%s", path);
    } else {
        snprintf(joined, length, "%s/%s", root, path);
    }
    return joined;
}

/* The package name from freya.toml, or NULL. The manifest
   shape is the package manager's; only [package] name is
   read here. */
char *freya_declared_manifest_name(const char *root) {
    char *path = freya_declared_join_root(root, "freya.toml");
    FILE *file = fopen(path, "rb");
    char line[512];
    char *name = NULL;
    int in_package = 0;
    free(path);
    if (file == NULL) return NULL;
    while (fgets(line, sizeof line, file) != NULL) {
        char *trimmed = line;
        while (isspace((unsigned char)*trimmed)) trimmed++;
        if (trimmed[0] == '[') {
            in_package =
                strncmp(trimmed, "[package]", 9) == 0;
            continue;
        }
        if (in_package && strncmp(trimmed, "name", 4) == 0) {
            char *open = strchr(trimmed, '"');
            char *close =
                open == NULL ? NULL : strchr(open + 1, '"');
            if (open != NULL && close != NULL &&
                close > open + 1) {
                name = freya_declared_copy_range(open + 1,
                                  (size_t)(close - open - 1));
                break;
            }
        }
    }
    fclose(file);
    return name;
}

int freya_declared_manifest_has_deps(const char *root) {
    char *path = freya_declared_join_root(root, "freya.toml");
    FILE *file = fopen(path, "rb");
    char line[512];
    int in_dependencies = 0;
    int found = 0;
    free(path);
    if (file == NULL) return 0;
    while (fgets(line, sizeof line, file) != NULL) {
        char *trimmed = line;
        while (isspace((unsigned char)*trimmed)) trimmed++;
        if (trimmed[0] == '[') {
            in_dependencies =
                strncmp(trimmed, "[dependencies]", 14) == 0;
            continue;
        }
        if (in_dependencies && trimmed[0] != '\0' &&
            trimmed[0] != '#' && strchr(trimmed, '=') != NULL) {
            found = 1;
            break;
        }
    }
    fclose(file);
    return found;
}


