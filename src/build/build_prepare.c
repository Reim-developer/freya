#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "build/declared_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "freya/checker.h"
#include "freya/package_store.h"
#include "freya/loader.h"

/* Declared-graph preparation: entry programs, transitive
   module files, declared-input existence, and strict
   dependencies. See include/freya/build_file.h. */

/* ---- Preparation: entry programs and strict deps ---- */

static void collect_module_file(FreyaDeclaredTarget *target,
                                const char *root,
                                const char *file) {
    const char *relative = file;
    size_t root_length = strlen(root);
    if (file == NULL) return;
    if (strcmp(root, ".") != 0 &&
        strncmp(file, root, root_length) == 0 &&
        file[root_length] == '/') {
        relative = file + root_length + 1;
    }
    if (!freya_declared_list_contains(&target->module_files, relative)) {
        freya_declared_list_add_or_oom(&target->module_files, relative);
    }
}

static int target_depends_transitively(
    const FreyaDeclaredGraph *graph,
    const FreyaDeclaredTarget *target, const char *name,
    int depth) {
    size_t i;
    if (depth > 64) return 0;
    for (i = 0; i < target->deps.count; i++) {
        const FreyaDeclaredTarget *dep;
        if (strcmp(target->deps.items[i], name) == 0) {
            return 1;
        }
        dep = freya_declared_graph_find(graph,
                                        target->deps.items[i]);
        if (dep != NULL &&
            target_depends_transitively(graph, dep, name,
                                        depth + 1)) {
            return 1;
        }
    }
    return 0;
}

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
        size_t j;
        if (target->kind == FREYA_DECLARED_CUSTOM) {
            for (j = 0; j < target->inputs.count; j++) {
                const char *input = target->inputs.items[j];
                int produced = 0;
                size_t m;
                char *full;
                for (m = 0; m < graph->target_count; m++) {
                    if (freya_declared_list_contains(
                            &graph->targets[m].outputs,
                            input)) {
                        produced = 1;
                    }
                }
                full = freya_declared_join_root(graph->root, input);
                if (!produced && !freya_declared_file_exists(full)) {
                    freya_declared_diag(arena, diags, graph->build_file,
                        FREYA_DIAG_BUILD_MISSING,
                         "custom action '%s' input '%s' "
                         "does not exist and no declared "
                         "action produces it; declare the "
                         "file or the action that makes it",
                         target->name, input);
                    ok = 0;
                }
                free(full);
            }
            continue;
        }
        for (j = 0; j < target->srcs.count; j++) {
            char *full =
                freya_declared_join_root(graph->root, target->srcs.items[j]);
            int produced = 0;
            size_t m;
            for (m = 0; m < graph->target_count; m++) {
                if (freya_declared_list_contains(
                        &graph->targets[m].outputs,
                        target->srcs.items[j])) {
                    produced = 1;
                }
            }
            if (!produced &&
                !freya_declared_file_exists(full)) {
                freya_declared_diag(arena, diags, graph->build_file,
                    FREYA_DIAG_BUILD_CONFIG,
                     "target '%s' declared src '%s' does "
                     "not exist",
                     target->name, target->srcs.items[j]);
                ok = 0;
            }
            free(full);
        }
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
                options.require_main =
                    target->kind == FREYA_DECLARED_BINARY;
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
                } else {
                    size_t f;
                    for (f = 0; f < program.functions.count;
                         f++) {
                        const FreyaFunction *function =
                            (const FreyaFunction *)
                                freya_vec_get(
                                    &program.functions, f);
                        collect_module_file(target, graph->root,
                                            function->file);
                    }
                    for (f = 0; f < program.structs.count;
                         f++) {
                        const FreyaStructDecl *decl =
                            (const FreyaStructDecl *)
                                freya_vec_get(&program.structs,
                                              f);
                        if (!decl->is_builtin) {
                            collect_module_file(
                                target, graph->root, decl->file);
                        }
                    }
                    for (f = 0; f < program.enums.count; f++) {
                        const FreyaEnumDecl *decl =
                            (const FreyaEnumDecl *)freya_vec_get(
                                &program.enums, f);
                        if (!decl->is_builtin) {
                            collect_module_file(
                                target, graph->root, decl->file);
                        }
                    }
                    for (f = 0; f < program.impls.count; f++) {
                        const FreyaImplDecl *decl =
                            (const FreyaImplDecl *)freya_vec_get(
                                &program.impls, f);
                        collect_module_file(target, graph->root,
                                            decl->file);
                    }
                    for (f = 0; f < program.traits.count; f++) {
                        const FreyaTraitDecl *decl =
                            (const FreyaTraitDecl *)freya_vec_get(
                                &program.traits, f);
                        collect_module_file(target, graph->root,
                                            decl->file);
                    }
                    for (f = 0; f < program.aliases.count; f++) {
                        const FreyaAliasDecl *decl =
                            (const FreyaAliasDecl *)freya_vec_get(
                                &program.aliases, f);
                        collect_module_file(target, graph->root,
                                            decl->file);
                    }
                    for (f = 0; f < program.constants.count;
                         f++) {
                        const FreyaConstDecl *decl =
                            (const FreyaConstDecl *)freya_vec_get(
                                &program.constants, f);
                        collect_module_file(target, graph->root,
                                            decl->file);
                    }
                    for (f = 0; f < program.macros.count; f++) {
                        const FreyaMacroDecl *decl =
                            (const FreyaMacroDecl *)freya_vec_get(
                                &program.macros, f);
                        collect_module_file(target, graph->root,
                                            decl->file);
                    }
                    for (f = 0;
                         f < program.comptime_functions.count;
                         f++) {
                        const FreyaComptimeDecl *decl =
                            (const FreyaComptimeDecl *)
                                freya_vec_get(
                                    &program.comptime_functions,
                                    f);
                        collect_module_file(target, graph->root,
                                            decl->file);
                    }
                    if (!freya_declared_list_contains(&target->module_files,
                                       target->entry)) {
                        freya_declared_list_add_or_oom(&target->module_files,
                                        target->entry);
                    }
                    freya_declared_list_sort_unique(&target->module_files);
                }
            }
            free(entry_path);
            freya_arena_free(entry_arena);
        }
    }
    /* Strict dependencies: importing another target's
       entry module or a file it declares in srcs requires
       naming that target in deps. An undeclared edge is
       exactly how stale builds happen, so it is an
       analysis error, not a warning. */
    for (i = 0; i < graph->target_count; i++) {
        FreyaDeclaredTarget *target = &graph->targets[i];
        size_t m;
        if (target->kind == FREYA_DECLARED_CUSTOM) continue;
        for (m = 0; m < graph->target_count; m++) {
            const FreyaDeclaredTarget *other =
                &graph->targets[m];
            size_t f;
            if (m == i ||
                other->kind == FREYA_DECLARED_CUSTOM) {
                continue;
            }
            for (f = 0; f < target->module_files.count; f++) {
                const char *file =
                    target->module_files.items[f];
                int owned =
                    other->entry != NULL &&
                    strcmp(file, other->entry) == 0;
                if (!owned) {
                    owned = freya_declared_list_contains(&other->srcs, file);
                }
                /* Two targets may declare one entry or
                   src file; importing a file the target
                   itself or a depended target declares is
                   already a declared edge. */
                if (owned &&
                    (target->entry == NULL ||
                     strcmp(file, target->entry) != 0) &&
                    !freya_declared_list_contains(
                        &target->srcs, file) &&
                    !target_depends_transitively(
                        graph, target, other->name, 0)) {
                    size_t d;
                    int covered = 0;
                    for (d = 0; d < graph->target_count; d++) {
                        const FreyaDeclaredTarget *dep =
                            &graph->targets[d];
                        if (target_depends_transitively(
                                graph, target, dep->name, 0) &&
                            ((dep->entry != NULL &&
                              strcmp(file, dep->entry) == 0) ||
                             freya_declared_list_contains(
                                 &dep->srcs, file))) {
                            covered = 1;
                        }
                    }
                    if (!covered) {
                    freya_declared_diag(arena, diags, graph->build_file,
                        FREYA_DIAG_BUILD_CONFIG,
                         "target '%s' imports '%s', which "
                         "target '%s' declares, without "
                         "depending on it; add \":%s\" to "
                         "deps of '%s'",
                         target->name, file, other->name,
                         other->name, target->name);
                        ok = 0;
                    }
                }
            }
        }
    }
    return ok ? 0 : 1;
}
