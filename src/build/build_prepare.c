#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "build/declared_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#if defined(_WIN32)
#include <direct.h>
#else
#include <unistd.h>
#endif

#include "freya/checker.h"
#include "freya/package_store.h"
#include "freya/loader.h"

/* Declared-graph preparation: test entry programs and
   package locks. See include/freya/build_file.h. */

int freya_declared_graph_prepare(FreyaArena *arena,
                                 FreyaDeclaredGraph *graph,
                                 FreyaDiagList *diags) {
    size_t i;
    int ok = 1;
    /* Declared dependencies must be locked and installed:
       freya.lock covers every dependency deps.frey
       declares, every locked package with a hash is in the
       FreyaPackages store hashing to that hash, and a
       consumer path dependency (hash "-") exists in place.
       A lock written for other declarations is stale, not
       a substitute, so coverage is checked by name, and a
       tampered store entry is a hash mismatch, not a
       silently different build. */
    if (graph->package_dependencies.count > 0) {
        char *lock = freya_declared_join_root(graph->root, "freya.lock");
        FreyaPackageLockEntry *entries = NULL;
        size_t entry_count = 0;
        int lock_status =
            freya_package_lock_read(lock, &entries, &entry_count);
        if (lock_status == 0) {
            freya_declared_diag(arena, diags, graph->build_file,
                FREYA_DIAG_BUILD_CONFIG,
                 "deps.frey declares dependencies but "
                 "freya.lock is missing; run freya pkg "
                 "install so the build reads locked, "
                 "installed sources");
            ok = 0;
        } else if (lock_status < 0) {
            freya_declared_diag(arena, diags, graph->build_file,
                FREYA_DIAG_BUILD_CONFIG,
                 "freya.lock is malformed; delete it and run "
                 "freya pkg install again");
            ok = 0;
        } else {
            size_t e;
            for (i = 0;
                 i < graph->package_dependencies.count; i++) {
                const char *name =
                    graph->package_dependencies.items[i];
                if (freya_package_lock_find(entries, entry_count,
                                            name) == NULL) {
                    freya_declared_diag(
                        arena, diags, graph->build_file,
                            FREYA_DIAG_BUILD_CONFIG,
                        "dependency '%s' is declared in "
                        "deps.frey but not in freya.lock; "
                        "run freya pkg install",
                        name);
                    ok = 0;
                }
            }
            for (e = 0; e < entry_count; e++) {
                const FreyaPackageLockEntry *entry = &entries[e];
                struct stat info;
                if (strcmp(entry->hash, "-") == 0) {
                    char *full;
                    if (strncmp(entry->source, "path:", 5) != 0) {
                        freya_declared_diag(
                            arena, diags, graph->build_file,
                                FREYA_DIAG_BUILD_CONFIG,
                            "dependency '%s' is locked without "
                            "a hash but its source '%s' is not "
                            "a path dependency; run freya pkg "
                            "install",
                            entry->name, entry->source);
                        ok = 0;
                        continue;
                    }
                    full = freya_declared_join_root(
                        graph->root, entry->source + 5);
                    if (stat(full, &info) != 0 ||
#if defined(_WIN32)
                        (info.st_mode & _S_IFDIR) == 0) {
#else
                        !S_ISDIR(info.st_mode)) {
#endif
                        freya_declared_diag(
                            arena, diags, graph->build_file,
                                FREYA_DIAG_BUILD_CONFIG,
                            "path dependency '%s' at '%s' does "
                            "not exist",
                            entry->name, entry->source + 5);
                        ok = 0;
                    }
                    free(full);
                } else {
                    char store_entry[2600];
                    char hex[65];
                    char link_error[1024];
                    if (!freya_package_store_entry(
                            store_entry, sizeof store_entry,
                            entry->name, entry->version)) {
                        freya_declared_diag(
                            arena, diags, graph->build_file,
                                FREYA_DIAG_BUILD_CONFIG,
                            "cannot determine the FreyaPackages "
                            "store location for dependency "
                            "'%s'; set FREYA_PACKAGES to the "
                            "store directory",
                            entry->name);
                        ok = 0;
                    } else if (stat(store_entry, &info) != 0 ||
#if defined(_WIN32)
                               (info.st_mode & _S_IFDIR) == 0) {
#else
                               !S_ISDIR(info.st_mode)) {
#endif
                        freya_declared_diag(
                            arena, diags, graph->build_file,
                                FREYA_DIAG_BUILD_CONFIG,
                            "dependency '%s' %s is locked but "
                            "not installed in the FreyaPackages "
                            "store at '%s'; run freya pkg "
                            "install",
                            entry->name, entry->version,
                            store_entry);
                        ok = 0;
                    } else if (freya_package_dir_is_symlink(
                                   store_entry)) {
                        freya_declared_diag(
                            arena, diags, graph->build_file,
                                FREYA_DIAG_BUILD_CONFIG,
                            "dependency '%s' %s in the "
                            "FreyaPackages store at '%s' is "
                            "a symlink out of the store; "
                            "refusing to build from package "
                            "code outside the locked tree, "
                            "remove the entry and run freya "
                            "pkg install",
                            entry->name, entry->version,
                            store_entry);
                        ok = 0;
                    } else if (freya_package_check_symlinks(
                                   store_entry, 1, link_error,
                                   sizeof link_error) == 0) {
                        freya_declared_diag(
                            arena, diags, graph->build_file,
                                FREYA_DIAG_BUILD_CONFIG,
                            "dependency '%s' %s in the "
                            "FreyaPackages store at '%s' "
                            "is not a contained package "
                            "tree: %s; "
                            "refusing to build from package "
                            "code outside the locked tree",
                            entry->name, entry->version,
                            store_entry, link_error);
                        ok = 0;
                    } else if (!freya_package_tree_hash(
                                   store_entry, hex) ||
                               strncmp(entry->hash, "sha256:", 7) !=
                                       0 ||
                               strcmp(entry->hash + 7, hex) != 0) {
                        freya_declared_diag(
                            arena, diags, graph->build_file,
                                FREYA_DIAG_BUILD_CONFIG,
                            "hash mismatch for %s %s: "
                            "freya.lock pins %s but the "
                            "FreyaPackages store entry %s "
                            "hashes to sha256:%s",
                            entry->name, entry->version,
                            entry->hash, store_entry,
                            freya_package_tree_hash(store_entry,
                                                    hex)
                                ? hex
                                : "<unreadable>");
                        ok = 0;
                    }
                }
            }
            freya_package_lock_free(entries, entry_count);
        }
        free(lock);
    }
    for (i = 0; i < graph->target_count; i++) {
        FreyaDeclaredTarget *target = &graph->targets[i];
        {
            FreyaArena *entry_arena = freya_arena_new();
            FreyaProgram program;
            FreyaDiagList entry_diags;
            FreyaCheckOptions options;
            char *entry_path =
                freya_declared_join_root(graph->root, target->entry);
            int status;
            freya_diag_init(&entry_diags);
            memset(&program, 0, sizeof program);
            status = freya_load_program(entry_arena, entry_path,
                                        &program, &entry_diags);
            if (status == 2) {
                freya_declared_diag(arena, diags, graph->build_file,
                    FREYA_DIAG_BUILD_MISSING,
                     "target '%s' entry '%s' does not exist",
                     target->name, target->entry);
                ok = 0;
            } else if (status != 0 ||
                       freya_diag_has_errors(&entry_diags)) {
                /* Entry diagnostics carry their own files;
                   replay them into the caller's list. */
                size_t d;
                for (d = 0; d < entry_diags.items.count; d++) {
                    const FreyaDiag *item =
                        (const FreyaDiag *)freya_vec_get(
                            &entry_diags.items, d);
                    diags->current_file =
                        item->file == NULL ? entry_path
                                           : item->file;
                    freya_diag_add(arena, diags, item->span,
                        FREYA_DIAG_BUILD_CONFIG,
                                   "%s", item->message);
                    diags->current_file = NULL;
                }
                ok = 0;
            } else {
                memset(&options, 0, sizeof options);
                /* A test entry is checked as freya test
                   checks it, test blocks included, so a
                   broken test fails the build's check
                   instead of rotting until the suite runs. */
                options.include_tests = 1;
                options.entry_tests_only = options.include_tests;
                if (!freya_check_with_options(
                        entry_arena, &program, &entry_diags,
                        options) ||
                    freya_diag_has_errors(&entry_diags)) {
                    size_t d;
                    for (d = 0; d < entry_diags.items.count;
                         d++) {
                        const FreyaDiag *item =
                            (const FreyaDiag *)freya_vec_get(
                                &entry_diags.items, d);
                        diags->current_file =
                            item->file == NULL ? entry_path
                                               : item->file;
                        freya_diag_add(arena, diags, item->span,
                            FREYA_DIAG_BUILD_CONFIG,
                                       "%s", item->message);
                        diags->current_file = NULL;
                    }
                    ok = 0;
                }
            }
            free(entry_path);
            freya_arena_free(entry_arena);
        }
    }
    return ok ? 0 : 1;
}
