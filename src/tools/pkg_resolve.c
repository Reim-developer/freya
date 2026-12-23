#define _POSIX_C_SOURCE 200809L
#include "tools/pkg_internal.h"

#include "freya/deps_file.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dirent.h>
#endif

/* Dependency resolution: deps.frey manifests are analyzed in
   the sandbox, versions resolve transitively to the highest
   version satisfying every constraint, each package is
   vendored into vendor/<name>/, and freya.lock records the
   exact version and source of each; a git dependency with
   a subdir vendors only that directory of the clone and
   locks it as git:<url>@<rev>#subdir=<dir>. Git
   dependencies clone
   with the system git; directory copying and removal are
   the native walks in pkg_fs.c. */

typedef struct {
    char name[128];
    char constraint[128]; /* version constraint or empty */
    char path[1024];
    char git[1024];
    char rev[256];
    char subdir[512];
    char version[64]; /* resolved */
    char source[2048];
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
} Resolution;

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
        char source_dir[2048];
        FreyaDepsManifest child;
        char child_manifest[2400];
        char child_toml[2400];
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
            snprintf(source_dir, sizeof source_dir,
                     "%s/.freya-git/%s", root, dep->name);
            if (!freya_pkg_remove_tree(source_dir)) {
                fprintf(err,
                        "freya pkg: error[E1105]: cannot remove stale %s\n",
                        source_dir);
                return 0;
            }
            {
                char parent[2048];
                snprintf(parent, sizeof parent,
                         "%s/.freya-git", root);
                freya_pkg_make_dir(parent);
            }
            {
                char *clone_argv[] = {"git", "clone", "--quiet",
                                      "--", (char *)dep->git,
                                      source_dir, NULL};
                if (!freya_pkg_run_quiet_argv(clone_argv)) {
                    fprintf(err,
                            "freya pkg: error[E1105]: git clone failed for %s\n",
                            dep->name);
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
                    return 0;
                }
            }
            if (dep->subdir != NULL) {
                /* Only the named subdirectory is the
                   package: it must exist in the clone and
                   no segment of it may be a link, or
                   vendoring would copy a tree outside the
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
                    "freya.toml, which is no longer read; "
                    "it must declare deps.frey through "
                    "std/deps\n",
                    dep->name);
            freya_deps_manifest_free(&child);
            return 0;
        } else if (child_status == 1) {
            freya_deps_manifest_free(&child);
            return 0;
        }
        if (resolution->count >= 128) {
            fprintf(err, "freya pkg: error[E1105]: too many dependencies\n");
            freya_deps_manifest_free(&child);
            return 0;
        }
        resolution->resolved[resolution->count++] = entry;
        {
            /* Vendor now so transitive path dependencies
               resolve relative to the vendored copy. */
            char vendor_dir[2400];
            char target[2600];
            int resolved;
            snprintf(vendor_dir, sizeof vendor_dir,
                     "%s/vendor", root);
            freya_pkg_make_dir(vendor_dir);
            snprintf(target, sizeof target, "%s/%s",
                     vendor_dir, dep->name);
            if (!freya_pkg_remove_tree(target)) {
                fprintf(err,
                        "freya pkg: error[E1105]: cannot remove stale "
                        "vendor tree %s\n",
                        target);
                freya_deps_manifest_free(&child);
                return 0;
            }
            freya_pkg_make_dir(target);
            if (!freya_pkg_copy_tree(source_dir, target)) {
                fprintf(err,
                        "freya pkg: error[E1105]: cannot vendor %s from "
                        "%s\n",
                        dep->name, source_dir);
                freya_deps_manifest_free(&child);
                return 0;
            }
            {
                char git_dir[2800];
                snprintf(git_dir, sizeof git_dir, "%s/.git",
                         target);
                if (!freya_pkg_remove_tree(git_dir)) {
                    fprintf(err,
                            "freya pkg: error[E1105]: cannot remove %s "
                            "from the vendored tree\n",
                            git_dir);
                    freya_deps_manifest_free(&child);
                    return 0;
                }
            }
            resolved = resolve_into(err, target, &child,
                                    resolution, depth + 1);
            freya_deps_manifest_free(&child);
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
    if (!resolve_into(err, ".", &manifest, &resolution, 0)) {
        freya_deps_manifest_free(&manifest);
        return 1;
    }
    freya_deps_manifest_free(&manifest);
    used += (size_t)snprintf(
        lock + used, sizeof lock - used,
        "# Generated by freya pkg install. Do not edit.\n"
        "# name\tversion\tsource\n");
    for (i = 0; i < resolution.count; i++) {
        const Dependency *dep = &resolution.resolved[i];
        used += (size_t)snprintf(lock + used,
                                 sizeof lock - used,
                                 "%s\t%s\t%s\n", dep->name,
                                 dep->version, dep->source);
        fprintf(out, "vendored %s %s\n", dep->name,
                dep->version);
    }
    if (!freya_pkg_write_file("freya.lock", lock)) {
        fprintf(err, "freya pkg: error[E1105]: cannot write freya.lock\n");
        return 1;
    }
    return 0;
}
