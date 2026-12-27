#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "build/declared_internal.h"
#include "core/alloc.h"
#include "core/util.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* Declared-graph validation: names, root-relative paths
   with no glob or escape, and the module tree. See
   include/freya/build_file.h. */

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
    freya_oom();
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

static void declared_target_free(FreyaDeclaredTarget *target) {
    free(target->name);
    free(target->entry);
    memset(target, 0, sizeof *target);
}

void freya_declared_graph_free(FreyaDeclaredGraph *graph) {
    size_t i;
    if (graph == NULL) return;
    for (i = 0; i < graph->target_count; i++) {
        declared_target_free(&graph->targets[i]);
    }
    free(graph->targets);
    free(graph->root);
    free(graph->build_file);
    freya_declared_list_free(&graph->modules);
    freya_declared_list_free(&graph->package_dependencies);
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
                         const char *file, FreyaDiagCode code,
                         const char *format, ...) {
    char buffer[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof buffer, format, args);
    va_end(args);
    diags->current_file = file;
    freya_diag_add(arena, diags, freya_span_make(0, 0, 1, 1), code,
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
        freya_declared_diag(arena, diags, file, FREYA_DIAG_BUILD_CONFIG,
                            "%s declares an empty path",
             what);
        return NULL;
    }
    if (strpbrk(path, "*?[") != NULL) {
        freya_declared_diag(arena, diags, file, FREYA_DIAG_BUILD_CONFIG,
             "%s path '%s' contains a glob character; "
             "build files declare every input explicitly, "
             "there is no glob",
             what, path);
        return NULL;
    }
    if (path[0] == '/' || path[0] == '\\' ||
        (isalpha((unsigned char)path[0]) && path[1] == ':')) {
        freya_declared_diag(arena, diags, file, FREYA_DIAG_BUILD_CONFIG,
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
                freya_declared_diag(arena, diags, file, FREYA_DIAG_BUILD_CONFIG,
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
        freya_declared_diag(arena, diags, file, FREYA_DIAG_BUILD_CONFIG,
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

int freya_declared_validate_target(FreyaArena *arena,
                           FreyaDiagList *diags,
                           const char *file,
                           FreyaDeclaredTarget *target) {
    char what[256];
    char *entry;
    size_t length;
    int ok = 1;
    snprintf(what, sizeof what, "target '%s'",
             target->name == NULL ? "?" : target->name);
    if (target->name == NULL ||
        !freya_declared_valid_name(target->name)) {
        freya_declared_diag(arena, diags, file, FREYA_DIAG_BUILD_CONFIG,
             "build target name '%s' is invalid; names start "
             "with a letter or underscore and carry letters, "
             "digits, underscores, and hyphens",
             target->name == NULL ? "" : target->name);
        return 0;
    }
    if (target->entry == NULL || target->entry[0] == '\0') {
        freya_declared_diag(arena, diags, file, FREYA_DIAG_BUILD_CONFIG,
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
             FREYA_DIAG_BUILD_GRAPH, "target '%s' entry '%s' is not a .frey "
             "module",
             target->name, entry);
        ok = 0;
    }
    return ok;
}

/* Validates the declared module tree: entries parse as
   visibility, crate-qualified path, and one or more
   root-relative files (several files form one module);
   paths are unique, every parent is declared, the crate
   segment is a valid name and not the reserved std, files
   stay inside the project, and one file belongs to one
   module. The loader applies the same rules when an
   import resolves through the tree. */
int freya_declared_validate_modules(FreyaArena *arena,
                                    FreyaDiagList *diags,
                                    const char *file,
                                    const FreyaDeclaredGraph *graph) {
    size_t i;
    int ok = 1;
    size_t count = graph->modules.count;
    /* Entry paths are extracted once and indexed: duplicate
       paths, parent lookup, and file ownership were scans
       over every earlier entry and file, quadratic in the
       module tree size. Malformed entries still contribute
       their path and files as previous occurrences, exactly
       as the scans saw them; they are diagnosed and skipped
       for their own checks. */
    const char **entry_paths = (const char **)freya_arena_alloc(
        arena, sizeof(const char *) * (count == 0 ? 1 : count));
    const char **entry_files = (const char **)freya_arena_alloc(
        arena, sizeof(const char *) * (count == 0 ? 1 : count));
    FreyaNameIndex path_totals;
    FreyaNameIndex path_seen;
    FreyaNameIndex file_previous;
    /* One record per file occurrence, chained newest-first
       per module base through previous. */
    typedef struct {
        const char *module_path;
        size_t previous;
    } FileOccurrence;
    FileOccurrence *occurrences = NULL;
    size_t occurrence_count = 0;
    size_t occurrence_capacity = 0;
    freya_name_index_init(&path_totals, count);
    freya_name_index_init(&path_seen, count);
    freya_name_index_init(&file_previous, count);
    for (i = 0; i < count; i++) {
        const char *entry = graph->modules.items[i];
        const char *tab1 = strchr(entry, '\t');
        const char *tab2 =
            tab1 == NULL ? NULL : strchr(tab1 + 1, '\t');
        entry_paths[i] =
            tab2 == NULL
                ? NULL
                : freya_arena_strndup(
                      arena, tab1 + 1,
                      (size_t)(tab2 - tab1 - 1));
        entry_files[i] = tab2 == NULL ? "" : tab2 + 1;
        if (entry_paths[i] != NULL) {
            size_t seen_count = 0;
            (void)freya_name_index_get(&path_totals,
                                       entry_paths[i],
                                       &seen_count);
            freya_name_index_put(&path_totals, entry_paths[i],
                                 seen_count + 1, NULL, NULL);
        }
    }
    for (i = 0; i < count; i++) {
        const char *entry = graph->modules.items[i];
        const char *tab1 = strchr(entry, '\t');
        const char *tab2 =
            tab1 == NULL ? NULL : strchr(tab1 + 1, '\t');
        const char *path = entry_paths[i];
        const char *module_files = entry_files[i];
        int malformed =
            tab1 == NULL || tab2 == NULL ||
            (strncmp(entry, "EXPORT\t", 7) != 0 &&
             strncmp(entry, "PUBLIC\t", 7) != 0 &&
             strncmp(entry, "mod\t", 4) != 0);
        if (malformed) {
            freya_declared_diag(
                arena, diags, file, FREYA_DIAG_BUILD_CONFIG,
                "module tree entry '%s' is malformed; declare "
                "modules with b.crate, b.export_module, "
                "b.public_module, and b.module",
                entry);
            ok = 0;
        } else {
            size_t duplicates = 0;
            (void)freya_name_index_get(&path_seen, path,
                                       &duplicates);
            while (duplicates > 0) {
                duplicates--;
                freya_declared_diag(
                    arena, diags, file, FREYA_DIAG_BUILD_CONFIG,
                    "module '%s' is declared twice in the "
                    "tree",
                    path);
                ok = 0;
            }
            {
                const char *parent_end = NULL;
                const char *cursor = path;
                const char *found;
                while ((found = strstr(cursor, "::")) != NULL) {
                    parent_end = found;
                    cursor = found + 2;
                }
                if (parent_end == NULL) {
                    if (!freya_declared_valid_name(path) ||
                        strchr(path, '-') != NULL) {
                        freya_declared_diag(
                            arena, diags, file,
                            FREYA_DIAG_BUILD_CONFIG,
                            "crate name '%s' is invalid; a crate "
                            "name is an identifier",
                            path);
                        ok = 0;
                    }
                    if (strcmp(path, "std") == 0) {
                        freya_declared_diag(
                            arena, diags, file,
                            FREYA_DIAG_BUILD_CONFIG,
                            "crate name 'std' is reserved for the "
                            "standard library");
                        ok = 0;
                    }
                } else {
                    const char *parent = freya_arena_strndup(
                        arena, path,
                        (size_t)(parent_end - path));
                    if (!freya_name_index_get(&path_totals,
                                              parent, NULL)) {
                        freya_declared_diag(
                            arena, diags, file,
                            FREYA_DIAG_BUILD_CONFIG,
                            "module '%s' declares no parent; "
                            "declare '%s' in the tree first",
                            path, parent);
                        ok = 0;
                    }
                }
            }
            if (*module_files == '\0') {
                freya_declared_diag(
                    arena, diags, file, FREYA_DIAG_BUILD_CONFIG,
                    "module '%s' declares no files; name at "
                    "least one file in its files list",
                    path);
                ok = 0;
            }
        }
        if (path != NULL) {
            size_t seen_count = 0;
            (void)freya_name_index_get(&path_seen, path,
                                       &seen_count);
            freya_name_index_put(&path_seen, path,
                                 seen_count + 1, NULL, NULL);
        }
        /* Every tab-separated file of the entry: for a
           well-formed entry each stays inside the project,
           none is empty, and no file is named twice in this
           entry or an earlier one. Malformed entries only
           record their files as previous occurrences. The
           .frey extension may be written or omitted, so
           ownership compares module bases, not spellings. */
        {
            const char *cursor = module_files;
            while (*cursor != '\0') {
                const char *tab = strchr(cursor, '\t');
                size_t length = tab == NULL
                                    ? strlen(cursor)
                                    : (size_t)(tab - cursor);
                size_t base_length = length;
                const char *base;
                size_t head = 0;
                if (base_length > 5 &&
                    strncmp(cursor + base_length - 5, ".frey",
                            5) == 0) {
                    base_length -= 5;
                }
                base = freya_arena_strndup(arena, cursor,
                                           base_length);
                if (!malformed) {
                    const char *module_file =
                        freya_arena_strndup(arena, cursor,
                                            length);
                    char what[256];
                    char *normalized;
                    size_t chain_count = 0;
                    size_t at;
                    size_t *chain;
                    size_t c;
                    snprintf(what, sizeof what, "module '%s'",
                             path);
                    normalized = freya_declared_validate_path(
                        arena, diags, file, what, module_file);
                    if (normalized == NULL) {
                        ok = 0;
                    }
                    free(normalized);
                    (void)freya_name_index_get(&file_previous,
                                               base, &head);
                    at = head;
                    while (at != 0) {
                        chain_count++;
                        at = occurrences[at - 1].previous;
                    }
                    chain = (size_t *)freya_arena_alloc(
                        arena,
                        sizeof(size_t) *
                            (chain_count == 0 ? 1
                                              : chain_count));
                    at = head;
                    c = chain_count;
                    while (at != 0) {
                        chain[--c] = at - 1;
                        at = occurrences[at - 1].previous;
                    }
                    for (c = 0; c < chain_count; c++) {
                        freya_declared_diag(
                            arena, diags, file,
                            FREYA_DIAG_BUILD_CONFIG,
                            "file '%s' is declared in both "
                            "module '%s' and module '%s'; one "
                            "file belongs to one module",
                            module_file,
                            occurrences[chain[c]].module_path,
                            path);
                        ok = 0;
                    }
                }
                if (occurrence_count == occurrence_capacity) {
                    occurrence_capacity =
                        occurrence_capacity == 0
                            ? 16
                            : occurrence_capacity * 2;
                    occurrences = (FileOccurrence *)
                        freya_xrealloc(
                            occurrences,
                            occurrence_capacity *
                                sizeof *occurrences);
                }
                (void)freya_name_index_get(&file_previous, base,
                                           &head);
                occurrences[occurrence_count].module_path =
                    path == NULL ? "" : path;
                occurrences[occurrence_count].previous = head;
                occurrence_count++;
                freya_name_index_put(&file_previous, base,
                                     occurrence_count, NULL,
                                     NULL);
                if (tab == NULL) break;
                cursor = tab + 1;
                if (*cursor == '\0') {
                    if (!malformed) {
                        freya_declared_diag(
                            arena, diags, file,
                            FREYA_DIAG_BUILD_CONFIG,
                            "module '%s' declares an empty file "
                            "name in its files list",
                            path);
                        ok = 0;
                    }
                    break;
                }
            }
        }
    }
    freya_name_index_free(&path_totals);
    freya_name_index_free(&path_seen);
    freya_name_index_free(&file_previous);
    free(occurrences);
    return ok;
}

int freya_declared_file_exists(const char *path) {
    /* Any stat success counts as present. */
    return freya_path_exists(path);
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

int freya_declared_graph_retain(FreyaArena *arena,
                                FreyaDeclaredGraph *graph,
                                const char *selected,
                                FreyaDiagList *diags) {
    size_t write = 0;
    size_t i;
    int found = 0;
    for (i = 0; i < graph->target_count; i++) {
        if (strcmp(graph->targets[i].name, selected) == 0) {
            found = 1;
            graph->targets[write++] = graph->targets[i];
        } else {
            declared_target_free(&graph->targets[i]);
        }
    }
    graph->target_count = write;
    if (!found) {
        freya_declared_diag(
            arena, diags, graph->build_file,
            FREYA_DIAG_BUILD_CONFIG,
            "build target '%s' is not declared in %s", selected,
            graph->build_file);
        return 1;
    }
    return 0;
}
