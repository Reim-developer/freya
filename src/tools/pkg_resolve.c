#define _POSIX_C_SOURCE 200809L
#include "tools/pkg_internal.h"

#include "freya/deps_file.h"
#include "freya/package_store.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <process.h>
#include <windows.h>
#else
#include <dirent.h>
#include <unistd.h>
#endif

/* Dependency resolution: deps.frey manifests are analyzed in
   the sandbox, versions resolve transitively to the highest
   version satisfying every constraint, and each package is
   installed read-only into the FreyaPackages store at
   <store>/<name>@<version>/, outside the project tree, so
   versions coexist and no vendor copy is created. The one
   exception is a path dependency the consumer project
   itself declares: it stays in place for local development.
   freya.lock records the exact version, source, and tree
   hash of each resolved package; a git dependency with a
   subdir installs only that directory of the clone and
   locks it as git:<url>@<rev>#subdir=<dir>. Git
   dependencies clone with the system git into a staging
   directory inside the store, removed after install;
   directory copying and removal are the native walks in
   pkg_fs.c. */

typedef struct {
    char name[128];
    char constraint[128]; /* version constraint or empty */
    char path[1024];
    char git[1024];
    char rev[256];
    char subdir[512];
    char version[64]; /* resolved */
    char source[2048];
    char hash[80]; /* "sha256:<hex>", or "-" in place */
} Dependency;


/* Analyzes a deps.frey manifest in the sandbox. Returns
   the analysis status: 0 with the manifest filled, 1 on a
   diagnostic (printed to err), 2 when the file cannot be
   read. */
int freya_pkg_load_manifest(FILE *err, const char *path,
                         FreyaDepsManifest *manifest) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    int status;
    freya_diag_init(&diags);
    status = freya_analyze_deps_file(arena, path, manifest,
                                     &diags);
    if (status == 1) {
        freya_diag_print(&diags, path, err);
    }
    freya_arena_free(arena);
    return status;
}

static void parse_version(const char *text, long parts[3]) {
    parts[0] = parts[1] = parts[2] = 0;
    while (*text != '\0' && !isdigit((unsigned char)*text)) {
        text++;
    }
    sscanf(text, "%ld.%ld.%ld", &parts[0], &parts[1], &parts[2]);
}

static int version_compare(const char *a, const char *b) {
    long pa[3];
    long pb[3];
    int i;
    parse_version(a, pa);
    parse_version(b, pb);
    for (i = 0; i < 3; i++) {
        if (pa[i] != pb[i]) {
            return pa[i] < pb[i] ? -1 : 1;
        }
    }
    return 0;
}

static int version_satisfies(const char *version,
                             const char *constraint) {
    long want[3];
    long got[3];
    if (constraint[0] == '\0' || strcmp(constraint, "*") == 0) {
        return 1;
    }
    parse_version(constraint, want);
    parse_version(version, got);
    if (constraint[0] == '^') {
        return got[0] == want[0] &&
               version_compare(version, constraint) >= 0;
    }
    if (constraint[0] == '~') {
        return got[0] == want[0] && got[1] == want[1] &&
               version_compare(version, constraint) >= 0;
    }
    if (strncmp(constraint, ">=", 2) == 0) {
        return version_compare(version, constraint) >= 0;
    }
    return version_compare(version, constraint) == 0;
}

/* Highest registry version satisfying the constraint. */
static int registry_resolve(const char *name, const char *constraint,
                            char *version_out, size_t capacity,
                            char *dir_out, size_t dir_capacity) {
    const char *registry = getenv("FREYA_REGISTRY");
    char base[1024];
    char best[256] = "";
    if (registry == NULL || registry[0] == '\0') {
        return 0;
    }
    snprintf(base, sizeof base, "%s/%s", registry, name);
#if defined(_WIN32)
    {
        char pattern[2200];
        WIN32_FIND_DATAA found;
        HANDLE handle;
        snprintf(pattern, sizeof pattern, "%s/*", base);
        handle = FindFirstFileA(pattern, &found);
        if (handle == INVALID_HANDLE_VALUE) {
            return 0;
        }
        do {
            if ((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                found.cFileName[0] != '.' &&
                version_satisfies(found.cFileName, constraint) &&
                (best[0] == '\0' ||
                 version_compare(found.cFileName, best) > 0)) {
                snprintf(best, sizeof best, "%s", found.cFileName);
            }
        } while (FindNextFileA(handle, &found));
        FindClose(handle);
    }
#else
    {
        DIR *dir = opendir(base);
        struct dirent *entry;
        if (dir == NULL) {
            return 0;
        }
        while ((entry = readdir(dir)) != NULL) {
            if (entry->d_name[0] != '.' &&
                version_satisfies(entry->d_name, constraint) &&
                (best[0] == '\0' ||
                 version_compare(entry->d_name, best) > 0)) {
                snprintf(best, sizeof best, "%s", entry->d_name);
            }
        }
        closedir(dir);
    }
#endif
    if (best[0] == '\0') {
        return 0;
    }
    snprintf(version_out, capacity, "%.63s", best);
    snprintf(dir_out, dir_capacity, "%s/%s", base, best);
    return 1;
}

typedef struct {
    Dependency resolved[128];
    size_t count;
    /* The lockfile as it stood before this install: a
       fetched package whose version and source match a
       locked entry must hash to the locked hash. */
    FreyaPackageLockEntry *locked;
    size_t locked_count;
    char store_root[2048];
    size_t staging_counter;
} Resolution;

static long process_id(void) {
#if defined(_WIN32)
    return (long)_getpid();
#else
    return (long)getpid();
#endif
}

/* Installs one fetched package tree into the store,
   verifying its hash against the previous lockfile and
   against any entry already installed. An existing entry
   with the same hash is reused untouched; a different
   hash under the same name and version is an error, never
   an overwrite. The new entry is staged beside its final
   name and renamed into place, then made read-only, so
   the store never holds a partial package under a
   version name. Writes "sha256:<hex>" into hash_out. */
static int install_into_store(FILE *err, Resolution *resolution,
                              const char *name,
                              const char *version,
                              const char *source,
                              const char *source_dir,
                              char *hash_out,
                              size_t hash_capacity) {
    char hex[65];
    char entry[2600];
    const FreyaPackageLockEntry *locked =
        freya_package_lock_find(resolution->locked,
                                resolution->locked_count, name);
    {
        char link_error[1024];
        if (freya_package_check_symlinks(
                source_dir, 0, link_error,
                sizeof link_error) == 0) {
            fprintf(err,
                    "freya pkg: error[E1105]: cannot "
                    "install package %s %s: %s; a package "
                    "symlink must stay inside the package "
                    "directory, so replace it with the "
                    "file it names or a contained relative "
                    "link\n",
                    name, version, link_error);
            return 0;
        }
    }
    if (!freya_package_tree_hash(source_dir, hex)) {
        fprintf(err,
                "freya pkg: error[E1105]: cannot hash package "
                "%s at %s\n",
                name, source_dir);
        return 0;
    }
    snprintf(hash_out, hash_capacity, "sha256:%s", hex);
    if (locked != NULL &&
        strcmp(locked->version, version) == 0 &&
        strcmp(locked->source, source) == 0 &&
        strcmp(locked->hash, "-") != 0 &&
        strcmp(locked->hash, hash_out) != 0) {
        fprintf(err,
                "freya pkg: error[E1105]: hash mismatch for "
                "%s %s: freya.lock pins %s but the fetched "
                "package hashes to %s; refusing to install a "
                "package that does not match freya.lock\n",
                name, version, locked->hash, hash_out);
        return 0;
    }
    if (!freya_package_store_entry(entry, sizeof entry, name,
                                   version)) {
        fprintf(err,
                "freya pkg: error[E1105]: cannot determine the "
                "FreyaPackages store location for %s %s; set "
                "FREYA_PACKAGES to the store directory\n",
                name, version);
        return 0;
    }
    if (freya_pkg_directory_exists(entry)) {
        char existing_hex[65];
        char link_error[1024];
        if (freya_package_dir_is_symlink(entry) ||
            freya_package_check_symlinks(
                entry, 1, link_error,
                sizeof link_error) == 0) {
            fprintf(err,
                    "freya pkg: error[E1105]: the "
                    "FreyaPackages store entry %s for %s "
                    "%s is not a contained package tree: "
                    "%s; refusing to reuse it, remove it "
                    "and install again\n",
                    entry, name, version,
                    freya_package_dir_is_symlink(entry)
                        ? "the entry directory is a symlink "
                          "out of the store"
                        : link_error);
            return 0;
        }
        if (!freya_package_tree_hash(entry, existing_hex) ||
            strcmp(existing_hex, hex) != 0) {
            fprintf(err,
                    "freya pkg: error[E1105]: hash mismatch "
                    "for %s %s: the FreyaPackages store entry "
                    "%s hashes to sha256:%s but the fetched "
                    "package hashes to %s; refusing to "
                    "overwrite the store entry\n",
                    name, version, entry,
                    freya_package_tree_hash(entry, existing_hex)
                        ? existing_hex
                        : "<unreadable>",
                    hash_out);
            return 0;
        }
        /* Already installed and verified: keep it, and
           restore read-only in case it was loosened. */
        return freya_pkg_make_readonly_tree(entry);
    }
    {
        char staging[2800];
        char staged_hex[65];
        char extra[2900];
        int ok = 1;
        snprintf(staging, sizeof staging,
                 "%s/.staging-%s@%s-%ld-%zu",
                 resolution->store_root, name, version,
                 process_id(), resolution->staging_counter++);
        if (!freya_pkg_remove_tree(staging) ||
            !freya_pkg_copy_tree(source_dir, staging)) {
            fprintf(err,
                    "freya pkg: error[E1105]: cannot install "
                    "%s from %s into the FreyaPackages "
                    "store\n",
                    name, source_dir);
            freya_pkg_remove_tree(staging);
            return 0;
        }
        /* Clone metadata and a package's own lockfile are
           not package content (the tree hash excludes
           both); the store entry does not carry them. */
        snprintf(extra, sizeof extra, "%s/.git", staging);
        ok = freya_pkg_remove_tree(extra);
        snprintf(extra, sizeof extra, "%s/freya.lock", staging);
        ok = freya_pkg_remove_tree(extra) && ok;
        if (!ok ||
            !freya_package_tree_hash(staging, staged_hex) ||
            strcmp(staged_hex, hex) != 0) {
            fprintf(err,
                    "freya pkg: error[E1105]: hash mismatch "
                    "for %s %s: the staged store entry "
                    "hashes to sha256:%s but the fetched "
                    "package hashes to %s\n",
                    name, version,
                    freya_package_tree_hash(staging, staged_hex)
                        ? staged_hex
                        : "<unreadable>",
                    hash_out);
            freya_pkg_remove_tree(staging);
            return 0;
        }
        /* Rename first, read-only second: renaming a
           read-only directory fails on macOS, while the
           entry under its version name is complete the
           moment the rename lands either way. */
        if (!freya_pkg_rename_path(staging, entry)) {
            /* A concurrent install may have landed the same
               entry first; reuse it when it verifies. */
            char existing_hex[65];
            freya_pkg_remove_tree(staging);
            if (freya_pkg_directory_exists(entry) &&
                freya_package_tree_hash(entry, existing_hex) &&
                strcmp(existing_hex, hex) == 0) {
                return 1;
            }
            fprintf(err,
                    "freya pkg: error[E1105]: cannot install "
                    "%s %s into the FreyaPackages store at "
                    "%s\n",
                    name, version, entry);
            return 0;
        }
        if (!freya_pkg_make_readonly_tree(entry)) {
            fprintf(err,
                    "freya pkg: error[E1105]: cannot make "
                    "the store entry for %s %s read-only "
                    "at %s\n",
                    name, version, entry);
            freya_pkg_remove_tree(entry);
            return 0;
        }
    }
    return 1;
}

static Dependency *resolution_find(Resolution *resolution,
                                   const char *name) {
    size_t i;
    for (i = 0; i < resolution->count; i++) {
        if (strcmp(resolution->resolved[i].name, name) == 0) {
            return &resolution->resolved[i];
        }
    }
    return NULL;
}

static int resolve_into(FILE *err, const char *root,
                        const FreyaDepsManifest *manifest,
                        Resolution *resolution, int depth) {
    size_t i;
    if (depth > 16) {
        fprintf(err, "freya pkg: error[E1104]: dependency graph too deep\n");
        return 0;
    }
    for (i = 0; i < manifest->dependency_count; i++) {
        const FreyaDependency *dep =
            &manifest->dependencies[i];
        Dependency *existing =
            resolution_find(resolution, dep->name);
        Dependency entry;
        char source_dir[2800];
        char clone_dir[2800] = "";
        FreyaDepsManifest child;
        char child_manifest[2900];
        char child_toml[2900];
        int child_status;
        if (existing != NULL) {
            if (dep->constraint != NULL &&
                existing->version[0] != '\0' &&
                !version_satisfies(existing->version,
                                   dep->constraint)) {
                fprintf(err,
                        "freya pkg: error[E1105]: %s %s does not satisfy %s\n",
                        dep->name, existing->version,
                        dep->constraint);
                return 0;
            }
            continue;
        }
        memset(&entry, 0, sizeof entry);
        snprintf(entry.name, sizeof entry.name, "%s",
                 dep->name);
        if (dep->constraint != NULL) {
            snprintf(entry.constraint,
                     sizeof entry.constraint, "%s",
                     dep->constraint);
        }
        if (dep->kind == FREYA_DEPENDENCY_PATH) {
            snprintf(entry.path, sizeof entry.path, "%s",
                     dep->path);
            snprintf(source_dir, sizeof source_dir, "%s/%s",
                     root, dep->path);
            snprintf(entry.source, sizeof entry.source,
                     "path:%s", dep->path);
        } else if (dep->kind == FREYA_DEPENDENCY_GIT) {
            snprintf(entry.git, sizeof entry.git, "%s",
                     dep->git);
            if (dep->rev != NULL) {
                snprintf(entry.rev, sizeof entry.rev, "%s",
                         dep->rev);
            }
            if (dep->subdir != NULL) {
                snprintf(entry.subdir,
                         sizeof entry.subdir, "%s",
                         dep->subdir);
            }
            snprintf(clone_dir, sizeof clone_dir,
                     "%s/.clone-%s-%ld-%zu",
                     resolution->store_root, dep->name,
                     process_id(),
                     resolution->staging_counter++);
            snprintf(source_dir, sizeof source_dir, "%s",
                     clone_dir);
            if (!freya_pkg_remove_tree(source_dir)) {
                fprintf(err,
                        "freya pkg: error[E1105]: cannot remove stale %s\n",
                        source_dir);
                return 0;
            }
            {
                char *clone_argv[] = {"git", "clone", "--quiet",
                                      "--", (char *)dep->git,
                                      source_dir, NULL};
                if (!freya_pkg_run_quiet_argv(clone_argv)) {
                    fprintf(err,
                            "freya pkg: error[E1105]: git clone failed for %s\n",
                            dep->name);
                    freya_pkg_remove_tree(clone_dir);
                    return 0;
                }
            }
            if (dep->rev != NULL && dep->rev[0] != '\0') {
                char *checkout_argv[] = {
                    "git", "-C", source_dir, "checkout",
                    "--quiet", (char *)dep->rev, NULL};
                if (!freya_pkg_run_quiet_argv(checkout_argv)) {
                    fprintf(err,
                            "freya pkg: error[E1105]: git checkout %s "
                            "failed for %s; check that the tag or "
                            "rev '%s' exists on the remote %s\n",
                            dep->rev, dep->name, dep->rev,
                            dep->git);
                    freya_pkg_remove_tree(clone_dir);
                    return 0;
                }
            }
            if (dep->subdir != NULL) {
                /* Only the named subdirectory is the
                   package: it must exist in the clone and
                   no segment of it may be a link, or
                   installing would copy a tree outside the
                   repository the lockfile names. */
                char package_dir[2048];
                char probe[2048];
                const char *segment = dep->subdir;
                size_t clone_length = strlen(source_dir);
                size_t subdir_length = strlen(dep->subdir);
                int linked = 0;
                if (clone_length + 1 + subdir_length >=
                    sizeof package_dir) {
                    fprintf(err,
                            "freya pkg: error[E1105]: git "
                            "dependency '%s' subdir '%s' "
                            "path is too long\n",
                            dep->name, dep->subdir);
                    freya_pkg_remove_tree(clone_dir);
                    return 0;
                }
                memcpy(package_dir, source_dir,
                       clone_length);
                package_dir[clone_length] = '/';
                memcpy(package_dir + clone_length + 1,
                       dep->subdir, subdir_length + 1);
                for (;;) {
                    const char *slash = strchr(segment, '/');
                    size_t prefix = slash == NULL
                        ? subdir_length
                        : (size_t)(slash - dep->subdir);
                    memcpy(probe, package_dir,
                           clone_length + 1 + prefix);
                    probe[clone_length + 1 + prefix] =
                        '\0';
                    if (freya_pkg_path_is_link(probe)) {
                        linked = 1;
                        break;
                    }
                    if (slash == NULL) break;
                    segment = slash + 1;
                }
                if (linked) {
                    fprintf(err,
                            "freya pkg: error[E1105]: git "
                            "dependency '%s' subdir '%s' "
                            "crosses a symbolic link in "
                            "the clone; the package "
                            "directory must be a real "
                            "directory inside the "
                            "repository\n",
                            dep->name, dep->subdir);
                    freya_pkg_remove_tree(clone_dir);
                    return 0;
                }
                if (!freya_pkg_directory_exists(
                        package_dir)) {
                    fprintf(err,
                            "freya pkg: error[E1105]: git "
                            "dependency '%s' subdir '%s' "
                            "does not exist in %s at %s\n",
                            dep->name, dep->subdir,
                            dep->git,
                            dep->rev != NULL ? dep->rev
                                              : "HEAD");
                    freya_pkg_remove_tree(clone_dir);
                    return 0;
                }
                memcpy(source_dir, package_dir,
                       clone_length + 2 + subdir_length);
            }
            if (dep->rev != NULL && dep->subdir != NULL) {
                snprintf(entry.source, sizeof entry.source,
                         "git:%s@%s#subdir=%s", dep->git,
                         dep->rev, dep->subdir);
            } else if (dep->rev != NULL) {
                snprintf(entry.source, sizeof entry.source,
                         "git:%s@%s", dep->git, dep->rev);
            } else if (dep->subdir != NULL) {
                snprintf(entry.source, sizeof entry.source,
                         "git:%s#subdir=%s", dep->git,
                         dep->subdir);
            } else {
                snprintf(entry.source, sizeof entry.source,
                         "git:%s", dep->git);
            }
        } else {
            if (!registry_resolve(dep->name, dep->constraint,
                                  entry.version,
                                  sizeof entry.version,
                                  source_dir,
                                  sizeof source_dir)) {
                fprintf(err,
                        "freya pkg: error[E1105]: cannot resolve %s %s "
                        "(set FREYA_REGISTRY to a registry "
                        "directory)\n",
                        dep->name, dep->constraint);
                return 0;
            }
            snprintf(entry.source, sizeof entry.source,
                     "registry:%s", entry.version);
        }
        snprintf(child_manifest, sizeof child_manifest,
                 "%s/deps.frey", source_dir);
        snprintf(child_toml, sizeof child_toml,
                 "%s/freya.toml", source_dir);
        memset(&child, 0, sizeof child);
        child_status =
            freya_pkg_load_manifest(err, child_manifest, &child);
        if (child_status == 0) {
            if (entry.version[0] == '\0') {
                snprintf(entry.version,
                         sizeof entry.version, "%s",
                         child.version);
            }
        } else if (child_status == 2 &&
                   freya_pkg_file_exists(child_toml)) {
            fprintf(err,
                    "freya pkg: error[E1104]: dependency %s declares "
                    "freya.toml, which is not read\n",
                    dep->name);
            freya_deps_manifest_free(&child);
            return 0;
        } else if (child_status == 1) {
            freya_deps_manifest_free(&child);
            return 0;
        }
        if (entry.version[0] == '\0' &&
            dep->kind == FREYA_DEPENDENCY_GIT &&
            dep->rev != NULL) {
            /* A git package with no deps.frey version is
               versioned by its tag when the tag is a dotted
               version ("v1.2.3" or "1.2.3"). */
            const char *rev = dep->rev;
            const char *cursor;
            int dotted = 1;
            if (rev[0] == 'v') rev++;
            for (cursor = rev; *cursor != '\0'; cursor++) {
                if (!isdigit((unsigned char)*cursor) &&
                    *cursor != '.') {
                    dotted = 0;
                }
            }
            if (dotted && rev[0] != '\0') {
                snprintf(entry.version, sizeof entry.version,
                         "%s", rev);
            }
        }
        if (entry.version[0] == '\0') {
            fprintf(err,
                    "freya pkg: error[E1104]: dependency %s "
                    "declares no version; its deps.frey must "
                    "declare d.package(\"%s\", version: "
                    "\"<version>\") so it can be locked and "
                    "installed as %s@<version>\n",
                    dep->name, dep->name, dep->name);
            freya_deps_manifest_free(&child);
            if (clone_dir[0] != '\0') {
                freya_pkg_remove_tree(clone_dir);
            }
            return 0;
        }
        if (resolution->count >= 128) {
            fprintf(err, "freya pkg: error[E1105]: too many dependencies\n");
            freya_deps_manifest_free(&child);
            if (clone_dir[0] != '\0') {
                freya_pkg_remove_tree(clone_dir);
            }
            return 0;
        }
        if (dep->kind == FREYA_DEPENDENCY_PATH && depth == 0) {
            /* A path dependency the consumer project itself
               declares stays in place for local development;
               the lock records it with hash "-". */
            snprintf(entry.hash, sizeof entry.hash, "-");
        } else if (!install_into_store(
                       err, resolution, dep->name, entry.version,
                       entry.source, source_dir, entry.hash,
                       sizeof entry.hash)) {
            freya_deps_manifest_free(&child);
            if (clone_dir[0] != '\0') {
                freya_pkg_remove_tree(clone_dir);
            }
            return 0;
        }
        resolution->resolved[resolution->count++] = entry;
        {
            /* Transitive dependencies resolve relative to
               the fetched source tree: a transitive path
               dependency names a sibling of the package in
               its repository or registry directory, which
               the store entry alone no longer knows. Each
               transitive package is installed into the
               store in its turn, and the loader finds it
               through the declaring package's deps.frey and
               the consumer lockfile. */
            int resolved = resolve_into(err, source_dir, &child,
                                        resolution, depth + 1);
            freya_deps_manifest_free(&child);
            if (clone_dir[0] != '\0' &&
                !freya_pkg_remove_tree(clone_dir) && resolved) {
                fprintf(err,
                        "freya pkg: error[E1105]: cannot remove "
                        "clone staging %s\n",
                        clone_dir);
                return 0;
            }
            if (!resolved) return 0;
        }
    }
    return 1;
}

int freya_pkg_install(FILE *out, FILE *err) {
    FreyaDepsManifest manifest;
    Resolution resolution;
    char lock[16384];
    size_t used = 0;
    size_t i;
    int status;
    if (!freya_pkg_require_deps_file(err)) {
        return 2;
    }
    status = freya_pkg_load_manifest(err, "deps.frey", &manifest);
    if (status != 0) {
        freya_deps_manifest_free(&manifest);
        return status == 2 ? 2 : 1;
    }
    if (!freya_pkg_require_build_file(err)) {
        freya_deps_manifest_free(&manifest);
        return 2;
    }
    memset(&resolution, 0, sizeof resolution);
    if (!freya_package_store_root(resolution.store_root,
                                  sizeof resolution.store_root)) {
        fprintf(err,
                "freya pkg: error[E1105]: cannot determine the "
                "FreyaPackages store location; set "
                "FREYA_PACKAGES to the store directory\n");
        freya_deps_manifest_free(&manifest);
        return 1;
    }
    if (manifest.dependency_count > 0 &&
        !freya_pkg_make_dirs(resolution.store_root)) {
        fprintf(err,
                "freya pkg: error[E1105]: cannot create the "
                "FreyaPackages store at %s\n",
                resolution.store_root);
        freya_deps_manifest_free(&manifest);
        return 1;
    }
    {
        int lock_status = freya_package_lock_read(
            "freya.lock", &resolution.locked,
            &resolution.locked_count);
        if (lock_status < 0) {
            fprintf(err,
                    "freya pkg: error[E1105]: freya.lock is "
                    "malformed; delete it and run freya pkg "
                    "install again\n");
            freya_deps_manifest_free(&manifest);
            return 1;
        }
    }
    if (!resolve_into(err, ".", &manifest, &resolution, 0)) {
        freya_package_lock_free(resolution.locked,
                                resolution.locked_count);
        freya_deps_manifest_free(&manifest);
        return 1;
    }
    freya_package_lock_free(resolution.locked,
                            resolution.locked_count);
    freya_deps_manifest_free(&manifest);
    used += (size_t)snprintf(
        lock + used, sizeof lock - used,
        "# Generated by freya pkg install. Do not edit.\n"
        "# name\tversion\tsource\thash\n");
    for (i = 0; i < resolution.count; i++) {
        const Dependency *dep = &resolution.resolved[i];
        used += (size_t)snprintf(lock + used,
                                 sizeof lock - used,
                                 "%s\t%s\t%s\t%s\n", dep->name,
                                 dep->version, dep->source,
                                 dep->hash);
        if (strcmp(dep->hash, "-") == 0) {
            fprintf(out, "path %s %s -> %s\n", dep->name,
                    dep->version,
                    strncmp(dep->source, "path:", 5) == 0
                        ? dep->source + 5
                        : dep->source);
        } else {
            char entry[2600];
            if (freya_package_store_entry(entry, sizeof entry,
                                          dep->name,
                                          dep->version)) {
                fprintf(out, "installed %s %s -> %s\n",
                        dep->name, dep->version, entry);
            } else {
                fprintf(out, "installed %s %s\n", dep->name,
                        dep->version);
            }
        }
    }
    if (!freya_pkg_write_file("freya.lock", lock)) {
        fprintf(err, "freya pkg: error[E1105]: cannot write freya.lock\n");
        return 1;
    }
    return 0;
}
