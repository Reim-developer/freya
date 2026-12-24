#ifndef FREYA_PACKAGE_STORE_H
#define FREYA_PACKAGE_STORE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* FreyaPackages: the per-user package store.
 *
 * Installed packages live outside every project tree at
 * <store>/<name>@<version>/, read-only, so several versions
 * of one package coexist and no project carries a vendor
 * copy. The store root is $FREYA_PACKAGES when that variable
 * is set and non-empty; otherwise it is the per-user data
 * location for the platform:
 *
 *   Linux    $XDG_DATA_HOME/FreyaPackages, or
 *            $HOME/.local/share/FreyaPackages
 *   macOS    $HOME/Library/Application Support/FreyaPackages
 *   Windows  %LOCALAPPDATA%\FreyaPackages
 *
 * A dependency is reachable only when the importing
 * package's deps.frey declares it and the consumer
 * project's freya.lock pins its version, source, and hash.
 * Loading a store entry verifies its tree hash against
 * the lock before any file in it is read (the loader and
 * the declared-graph build both check), so a tampered
 * store entry is a hash-mismatch error, never code that
 * loads or runs.
 * The store is never scanned by name: an undeclared import
 * is an error even when the store already holds the
 * package. Path dependencies declared by the consumer
 * project itself stay in place for local development and
 * carry "-" as their lock hash; every other dependency
 * (git, registry, and transitive path dependencies) is
 * installed into the store and hash-pinned.
 *
 * freya.lock is generated, tab-separated, one line per
 * resolved package:
 *
 *   name <TAB> version <TAB> source <TAB> sha256:<hex>
 *
 * The hash is the canonical tree hash of the installed
 * package directory (see freya_package_tree_hash). */

typedef struct {
    char *name;
    char *version;
    char *source;
    /* "sha256:<64 lowercase hex>", or "-" for a consumer
       path dependency that stays in place. */
    char *hash;
} FreyaPackageLockEntry;

/* Writes the store root into out. Returns 1 on success, 0
   when no per-user location can be determined or the path
   does not fit. */
int freya_package_store_root(char *out, size_t capacity);

/* Writes <store>/<name>@<version> into out. Name and
   version must be single path components; anything else
   (separators, "." or "..", control characters) is
   refused, so a hostile lockfile cannot name a directory
   outside the store. Returns 1 on success. */
int freya_package_store_entry(char *out, size_t capacity,
                              const char *name,
                              const char *version);

/* Reads a freya.lock file. Returns 1 with a malloc-owned
   entry array, 0 when the file does not exist, and -1
   when it exists but is malformed. Release with
   freya_package_lock_free. */
int freya_package_lock_read(const char *path,
                            FreyaPackageLockEntry **entries_out,
                            size_t *count_out);
void freya_package_lock_free(FreyaPackageLockEntry *entries,
                             size_t count);
const FreyaPackageLockEntry *freya_package_lock_find(
    const FreyaPackageLockEntry *entries, size_t count,
    const char *name);

/* Canonical SHA-256 of a package directory tree, as 64
   lowercase hex characters plus NUL. The digest covers,
   in sorted relative-path order, every regular file's
   relative path, length, executable bit, and bytes, and
   every symlink's relative path and target. A top-level
   .git directory and a top-level freya.lock are excluded:
   the first is clone metadata, the second is generated
   consumer state, neither is package content. Returns 1
   on success, 0 when the tree cannot be read whole. */
int freya_package_tree_hash(const char *dir, char out[65]);

#ifdef __cplusplus
}
#endif

#endif
