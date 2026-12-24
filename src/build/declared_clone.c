#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "build/declared_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "freya/cpp_support.h"
#include "freya/package_store.h"

/* Deep copies of a prepared declared graph and the content
   fingerprint the build daemon caches it under. The daemon
   keeps one prepared graph in memory across invocations;
   each request builds from a clone (backend and profile
   overrides and target retention mutate the graph), and the
   clone is only served while every file the analysis and
   preparation read still hashes to the fingerprint taken
   when the graph was prepared. */

static char *copy_or_null(const char *text) {
    char *copy;
    if (text == NULL) return NULL;
    copy = freya_declared_copy_string(text);
    if (copy == NULL) freya_declared_oom();
    return copy;
}

static void clone_list(const FreyaBuildStringList *source,
                       FreyaBuildStringList *target) {
    size_t i;
    memset(target, 0, sizeof *target);
    for (i = 0; i < source->count; i++) {
        freya_declared_list_add_or_oom(target,
                                       source->items[i]);
    }
}

void freya_declared_graph_clone(const FreyaDeclaredGraph *source,
                                FreyaDeclaredGraph *target) {
    size_t i;
    memset(target, 0, sizeof *target);
    target->root = copy_or_null(source->root);
    target->build_file = copy_or_null(source->build_file);
    target->project_name = copy_or_null(source->project_name);
    target->backend = source->backend;
    target->profile = source->profile;
    target->toolchain = copy_or_null(source->toolchain);
    target->cxx = copy_or_null(source->cxx);
    target->ar = copy_or_null(source->ar);
    target->target_triple = copy_or_null(source->target_triple);
    target->sysroot = copy_or_null(source->sysroot);
    target->jobs = source->jobs;
    target->cache_dir = copy_or_null(source->cache_dir);
    target->hermetic = source->hermetic;
    target->daemon = source->daemon;
    target->remote_cache_url =
        copy_or_null(source->remote_cache_url);
    target->remote_cache_auth_env =
        copy_or_null(source->remote_cache_auth_env);
    target->remote_worker_address =
        copy_or_null(source->remote_worker_address);
    target->remote_worker_auth_env =
        copy_or_null(source->remote_worker_auth_env);
    target->async_runtime = copy_or_null(source->async_runtime);
    clone_list(&source->modules, &target->modules);
    clone_list(&source->common_inputs, &target->common_inputs);
    clone_list(&source->package_dependencies,
               &target->package_dependencies);
    for (i = 0; i < source->target_count; i++) {
        const FreyaDeclaredTarget *from = &source->targets[i];
        FreyaDeclaredTarget *to =
            freya_declared_graph_add_target(target);
        to->name = copy_or_null(from->name);
        to->kind = from->kind;
        to->entry = copy_or_null(from->entry);
        clone_list(&from->deps, &to->deps);
        clone_list(&from->srcs, &to->srcs);
        clone_list(&from->argv, &to->argv);
        clone_list(&from->env, &to->env);
        clone_list(&from->inputs, &to->inputs);
        clone_list(&from->outputs, &to->outputs);
        to->profile = from->profile;
        to->profile_explicit = from->profile_explicit;
        clone_list(&from->module_files, &to->module_files);
    }
}

/* One fingerprint input: a path analysis or preparation
   read, or whose existence they checked. Root-relative
   paths resolve against the graph root; absolute paths
   (std modules) stand as written. */
static void add_fingerprint_path(FreyaBuildStringList *paths,
                                 const char *root,
                                 const char *path) {
    char *joined;
    if (path == NULL || path[0] == '\0') return;
    if (path[0] == '/' || path[0] == '\\' ||
        (path[1] == ':' &&
         (path[2] == '/' || path[2] == '\\'))) {
        freya_declared_list_add_or_oom(paths, path);
        return;
    }
    joined = freya_declared_join_root(root, path);
    if (joined == NULL) freya_declared_oom();
    freya_declared_list_add_or_oom(paths, joined);
    free(joined);
}

static void add_fingerprint_list(FreyaBuildStringList *paths,
                                 const char *root,
                                 const FreyaBuildStringList *list) {
    size_t i;
    for (i = 0; i < list->count; i++) {
        add_fingerprint_path(paths, root, list->items[i]);
    }
}

static char *hash_file_hex(const char *path) {
    FILE *file = fopen(path, "rb");
    unsigned char *data = NULL;
    size_t length = 0;
    size_t capacity = 0;
    char hex[65];
    char *result;
    if (file == NULL) return NULL;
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
        return NULL;
    }
    fclose(file);
    freya_crypto_sha256_hex(data, length, hex);
    free(data);
    result = freya_declared_copy_string(hex);
    if (result == NULL) freya_declared_oom();
    return result;
}

char *freya_declared_graph_fingerprint(
    const FreyaDeclaredGraph *graph) {
    FreyaBuildStringList paths;
    char *text = NULL;
    size_t length = 0;
    size_t capacity = 0;
    char hex[65];
    char *package_text = NULL;
    size_t package_length = 0;
    size_t package_capacity = 0;
    char *result;
    size_t i;
    memset(&paths, 0, sizeof paths);
    /* The files whose presence changes analysis itself,
       whether or not this graph used them: a deps.frey or
       freya.toml appearing, or the lock changing, must
       invalidate a cached graph. */
    add_fingerprint_path(&paths, graph->root, graph->build_file);
    add_fingerprint_path(&paths, graph->root, "deps.frey");
    add_fingerprint_path(&paths, graph->root, "freya.lock");
    add_fingerprint_path(&paths, graph->root, "freya.toml");
    add_fingerprint_list(&paths, graph->root,
                         &graph->common_inputs);
    for (i = 0; i < graph->modules.count; i++) {
        /* "public\t<path>\t<file>..." or
           "mod\t<path>\t<file>...": every file of a
           multi-file module fingerprints the graph. */
        const char *entry = graph->modules.items[i];
        const char *first_tab = strchr(entry, '\t');
        const char *cursor =
            first_tab == NULL ? NULL : strchr(first_tab + 1, '\t');
        if (cursor != NULL) {
            cursor++;
            while (*cursor != '\0') {
                const char *tab = strchr(cursor, '\t');
                size_t file_length = tab == NULL
                                         ? strlen(cursor)
                                         : (size_t)(tab - cursor);
                char *file = (char *)malloc(file_length + 1);
                if (file == NULL) freya_declared_oom();
                memcpy(file, cursor, file_length);
                file[file_length] = '\0';
                add_fingerprint_path(&paths, graph->root, file);
                free(file);
                if (tab == NULL) break;
                cursor = tab + 1;
            }
        }
    }
    {
        /* Installed dependency directories: the store entry
           each locked dependency resolves to, or the
           in-place directory of a consumer path dependency.
           The lockfile itself is fingerprinted above, so a
           version change invalidates through it as well. */
        char *lock_path =
            freya_declared_join_root(graph->root, "freya.lock");
        FreyaPackageLockEntry *entries = NULL;
        size_t entry_count = 0;
        int lock_status = freya_package_lock_read(
            lock_path, &entries, &entry_count);
        for (i = 0; i < graph->package_dependencies.count; i++) {
            const char *name =
                graph->package_dependencies.items[i];
            const FreyaPackageLockEntry *entry =
                lock_status == 1
                    ? freya_package_lock_find(entries, entry_count,
                                              name)
                    : NULL;
            char store_entry[2600];
            if (entry != NULL &&
                strcmp(entry->hash, "-") == 0 &&
                strncmp(entry->source, "path:", 5) == 0) {
                add_fingerprint_path(&paths, graph->root,
                                     entry->source + 5);
            } else if (entry != NULL &&
                       freya_package_store_entry(
                           store_entry, sizeof store_entry,
                           entry->name, entry->version)) {
                add_fingerprint_path(&paths, graph->root,
                                     store_entry);
            } else {
                add_fingerprint_path(&paths, graph->root, name);
            }
        }
        /* Every locked store entry contributes its tree hash,
           so tampering with a file no target imports still
           invalidates a cached graph instead of being served
           past the build-time hash verification. */
        if (lock_status == 1) {
            size_t e;
            for (e = 0; e < entry_count; e++) {
                char store_entry[2600];
                char tree_hex[65];
                const char *state = "missing";
                size_t line_length;
                if (strcmp(entries[e].hash, "-") == 0) continue;
                if (freya_package_store_entry(
                        store_entry, sizeof store_entry,
                        entries[e].name, entries[e].version) &&
                    freya_package_tree_hash(store_entry,
                                            tree_hex)) {
                    state = tree_hex;
                }
                line_length = strlen(entries[e].name) +
                              strlen(entries[e].version) +
                              strlen(state) + 16;
                if (package_length + line_length + 1 >
                    package_capacity) {
                    package_capacity =
                        package_capacity == 0 ? 1024
                                              : package_capacity;
                    while (package_length + line_length + 1 >
                           package_capacity) {
                        package_capacity *= 2;
                    }
                    package_text = (char *)realloc(
                        package_text, package_capacity);
                    if (package_text == NULL)
                        freya_declared_oom();
                }
                package_length += (size_t)snprintf(
                    package_text + package_length,
                    package_capacity - package_length,
                    "package\t%s@%s\t%s\n", entries[e].name,
                    entries[e].version, state);
            }
        }
        freya_package_lock_free(entries, entry_count);
        free(lock_path);
    }
    for (i = 0; i < graph->target_count; i++) {
        const FreyaDeclaredTarget *target = &graph->targets[i];
        add_fingerprint_path(&paths, graph->root, target->entry);
        add_fingerprint_list(&paths, graph->root, &target->srcs);
        add_fingerprint_list(&paths, graph->root,
                             &target->inputs);
        add_fingerprint_list(&paths, graph->root,
                             &target->module_files);
    }
    freya_declared_list_sort_unique(&paths);
    for (i = 0; i < paths.count; i++) {
        struct stat info;
        const char *kind = "missing";
        char *hash = NULL;
        size_t line_length;
        if (stat(paths.items[i], &info) == 0) {
#if defined(_WIN32)
            int is_dir = (info.st_mode & _S_IFDIR) != 0;
            int is_file = (info.st_mode & _S_IFMT) == _S_IFREG;
#else
            int is_dir = S_ISDIR(info.st_mode);
            int is_file = S_ISREG(info.st_mode);
#endif
            if (is_dir) {
                kind = "directory";
            } else if (is_file) {
                kind = "file";
                hash = hash_file_hex(paths.items[i]);
                if (hash == NULL) kind = "unreadable";
            } else {
                kind = "other";
            }
        }
        line_length = strlen(paths.items[i]) + strlen(kind) +
                      (hash == NULL ? 1 : strlen(hash)) + 4;
        if (length + line_length + 1 > capacity) {
            capacity = capacity == 0 ? 4096 : capacity;
            while (capacity < length + line_length + 1) {
                capacity *= 2;
            }
            text = (char *)realloc(text, capacity);
            if (text == NULL) freya_declared_oom();
        }
        length += (size_t)snprintf(
            text + length, capacity - length, "%s\t%s\t%s\n",
            paths.items[i], kind, hash == NULL ? "-" : hash);
        free(hash);
    }
    freya_declared_list_free(&paths);
    if (package_text != NULL) {
        if (length + package_length + 1 > capacity) {
            capacity = capacity == 0 ? 4096 : capacity;
            while (length + package_length + 1 > capacity) {
                capacity *= 2;
            }
            text = (char *)realloc(text, capacity);
            if (text == NULL) freya_declared_oom();
        }
        memcpy(text + length, package_text, package_length);
        length += package_length;
        free(package_text);
    }
    freya_crypto_sha256_hex((const unsigned char *)text, length,
                            hex);
    free(text);
    result = freya_declared_copy_string(hex);
    if (result == NULL) freya_declared_oom();
    return result;
}
