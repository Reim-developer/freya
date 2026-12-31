#ifndef FREYA_DEPS_FILE_H
#define FREYA_DEPS_FILE_H

#include <stddef.h>

#include "freya/core.h"

/* The declared manifest a deps.frey file returns, and its
   sandboxed analysis.
 *
 * A deps file imports only std::deps and declares the
 * package identity and its dependencies through the
 * declarator it is handed; analysis runs that declaration
 * in the embedding sandbox (capability mask granting
 * nothing, an instruction budget, and a memory cap),
 * exactly like build.frey, so the returned manifest is a
 * pure function of the deps file text. Every dependency
 * names its source kind explicitly -- path, git, or
 * registry -- and carries only the fields that kind
 * uses; the host validates that contract, so a manifest
 * assembled from literals is held to the same rules as
 * one declared through std/deps.
 *
 * Resolution is a separate phase: the package manager
 * resolves the declared dependencies transitively,
 * installs them into the FreyaPackages store (a consumer
 * path dependency stays in place), and writes freya.lock
 * with the exact resolved version, source, and tree hash
 * of each. The
 * lockfile is generated data, never edited: a build that
 * reads declared dependencies requires the lock to cover
 * every one of them.
 *
 * Ownership: every string is malloc-owned by the
 * manifest; release with freya_deps_manifest_free. */

typedef enum {
    FREYA_DEPENDENCY_PATH,
    FREYA_DEPENDENCY_GIT,
    FREYA_DEPENDENCY_REGISTRY
} FreyaDependencyKind;

typedef struct {
    char *name;
    FreyaDependencyKind kind;
    /* Registry only: the explicit version constraint. */
    char *constraint;
    /* Path only: package directory, relative to the
       declaring package root. */
    char *path;
    /* Git only: clone URL, the one tag, revision, or
       branch to check out (never NULL: an unpinned git
       dependency is an analysis error), and the package
       subdirectory inside the repository (NULL is the
       repository root). The subdir is validated as a
       relative path that cannot escape the clone. */
    char *git;
    char *rev;
    char *subdir;
} FreyaDependency;

typedef struct {
    char *name;
    char *version;
    FreyaDependency *dependencies;
    size_t dependency_count;
    size_t dependency_capacity;
} FreyaDepsManifest;

/* Analyzes a deps file in the sandbox and validates the
   declared manifest: a package name and version,
   dependency names that are valid and unique, a known
   source kind per dependency, and exactly the fields
   that kind uses. Returns 0 on success, 1 on a
   diagnostic (appended to diags), and 2 when the deps
   file cannot be read. The manifest is safe to free on
   every return. */
int freya_analyze_deps_file(FreyaArena *arena, const char *path,
                            FreyaDepsManifest *manifest_out,
                            FreyaDiagList *diags);

void freya_deps_manifest_free(FreyaDepsManifest *manifest);

#endif
