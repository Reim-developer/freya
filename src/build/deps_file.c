#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "build/declared_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freya/vm.h"

/* Sandboxed deps.frey analysis: runs the declaration in
   the shared sandbox (sandbox.c) and extracts the
   manifest it returns, validating the explicit source
   contract host-side. See include/freya/deps_file.h. */

/* The host-seeded declarator: no package identity and no
   dependencies. The fields are the state the std/deps
   methods write; see std/deps.frey. */
static FreyaValue seed_deps(
    const FreyaIrStructDecl *deps_decl) {
    FreyaValue deps = freya_value_struct(deps_decl);
    size_t f;
    for (f = 0; f < deps_decl->fields.count; f++) {
        const FreyaIrStructField *field =
            (const FreyaIrStructField *)freya_vec_get(
                &deps_decl->fields, f);
        if (strcmp(field->name, "identity") == 0) {
            FreyaValue identity = freya_value_array(2);
            identity.array->items[0] =
                freya_value_string("", 0);
            identity.array->items[1] =
                freya_value_string("", 0);
            {
                FreyaValue shell = freya_value_array(1);
                shell.value_aux = FREYA_VALUE_SHARED;
                shell.array->items[0] = identity;
                deps.struct_fields[f] = shell;
            }
        } else if (strcmp(field->name, "declared") == 0) {
            deps.struct_fields[f] = freya_vm_map_new();
            deps.struct_fields[f].value_aux =
                FREYA_VALUE_SHARED;
        }
    }
    return deps;
}

static char *copy_field(const FreyaValue *value,
                        const char *field) {
    const char *text = freya_declared_value_string(
        freya_declared_struct_field(value, field));
    if (text == NULL || text[0] == '\0') return NULL;
    return freya_declared_copy_string(text);
}

/* A version is dotted numeric components ("0.1.0"); a
   constraint is "*", or an operator prefix ("^", "~",
   ">=") over a version, or an exact version. Anything
   else is not a constraint the resolver can honor, so it
   is an analysis error, not a resolution surprise. */
static int valid_version(const char *text) {
    int component = 0;
    if (text == NULL || text[0] == '\0') return 0;
    for (; *text != '\0'; text++) {
        if (isdigit((unsigned char)*text)) {
            component = 1;
        } else if (*text == '.' && component) {
            component = 0;
        } else {
            return 0;
        }
    }
    return component;
}

static int valid_constraint(const char *text) {
    if (text == NULL) return 0;
    if (strcmp(text, "*") == 0) return 1;
    if (text[0] == '^' || text[0] == '~') text++;
    if (text[0] == '>' && text[1] == '=') text += 2;
    return valid_version(text);
}

static FreyaDependency *manifest_add_dependency(
    FreyaDepsManifest *manifest) {
    FreyaDependency *dependency;
    if (manifest->dependency_count ==
        manifest->dependency_capacity) {
        size_t capacity = manifest->dependency_capacity == 0
                              ? 8
                              : manifest->dependency_capacity * 2;
        manifest->dependencies =
            (FreyaDependency *)realloc(
                manifest->dependencies,
                capacity * sizeof *manifest->dependencies);
        if (manifest->dependencies == NULL) {
            freya_declared_oom();
        }
        manifest->dependency_capacity = capacity;
    }
    dependency =
        &manifest->dependencies[manifest->dependency_count++];
    memset(dependency, 0, sizeof *dependency);
    return dependency;
}


/* A git URL or rev is passed to git as one argv element,
   never through a shell, but it is still validated here:
   a leading '-' would be parsed by git as an option
   (--upload-pack=... is command execution), and whitespace
   or control characters have no place in a URL or a ref
   name. A manifest cloned from a stranger must not spell
   an option, however the resolver later invokes git. */
static int valid_git_argument(const char *text) {
    const unsigned char *p = (const unsigned char *)text;
    if (text == NULL || text[0] == '\0' || text[0] == '-') {
        return 0;
    }
    for (; *p != '\0'; p++) {
        if (*p <= ' ' || *p == 0x7f) return 0;
    }
    return 1;
}


/* A git subdir names the package directory inside the
   cloned repository. It is joined onto the clone path and
   installed, so it must be a plain relative path: segments
   of letters, digits, '.', '-', and '_' separated by '/',
   with no absolute prefix, no empty, ".", "..", or ".git"
   segment, no backslash or drive spelling, and no
   whitespace or control characters. Anything else could
   name a directory outside the clone, so it is an
   analysis error naming the spelling to write instead. */
static int valid_subdir(const char *text) {
    const char *segment = text;
    size_t length;
    if (text == NULL || text[0] == '\0') return 0;
    length = strlen(text);
    if (length >= 512 || text[0] == '/' ||
        text[length - 1] == '/') {
        return 0;
    }
    for (;;) {
        const char *slash = strchr(segment, '/');
        size_t segment_length = slash == NULL
            ? strlen(segment)
            : (size_t)(slash - segment);
        size_t i;
        if (segment_length == 0 ||
            (segment_length == 1 && segment[0] == '.') ||
            (segment_length == 2 && segment[0] == '.' &&
             segment[1] == '.') ||
            (segment_length == 4 &&
             strncmp(segment, ".git", 4) == 0)) {
            return 0;
        }
        for (i = 0; i < segment_length; i++) {
            unsigned char c = (unsigned char)segment[i];
            if (!isalnum(c) && c != '.' && c != '-' &&
                c != '_') {
                return 0;
            }
        }
        if (slash == NULL) return 1;
        segment = slash + 1;
    }
}

/* Validates one extracted dependency: a valid name, a
   known kind, and exactly the fields that kind uses --
   a field the kind does not use is an implicit second
   source, and the declaration has no implicit parts. */
static int validate_dependency(FreyaArena *arena,
                               FreyaDiagList *diags,
                               const char *path,
                               const FreyaDependency *dep,
                               const char *kind) {
    int ok = 1;
    if (dep->name == NULL ||
        !freya_declared_valid_name(dep->name)) {
        freya_declared_diag(
            arena, diags, path,
            FREYA_DIAG_BUILD_PACKAGE, "dependency name '%s' is not a valid package "
            "name",
            dep->name == NULL ? "" : dep->name);
        return 0;
    }
    if (kind == NULL) {
        freya_declared_diag(
            arena, diags, path, FREYA_DIAG_BUILD_PACKAGE,
            "dependency '%s' declares no source kind; "
            "declare it with d.path, d.git, or d.registry",
            dep->name);
        return 0;
    }
    switch (dep->kind) {
    case FREYA_DEPENDENCY_PATH:
        if (dep->path == NULL) {
            freya_declared_diag(
                arena, diags, path,
                FREYA_DIAG_BUILD_PACKAGE, "path dependency '%s' declares no path",
                dep->name);
            ok = 0;
        }
        if (dep->constraint != NULL || dep->git != NULL ||
            dep->rev != NULL || dep->subdir != NULL) {
            freya_declared_diag(
                arena, diags, path, FREYA_DIAG_BUILD_PACKAGE,
                "path dependency '%s' also declares "
                "constraint, git, rev, or subdir fields; a "
                "dependency has exactly one source",
                dep->name);
            ok = 0;
        }
        break;
    case FREYA_DEPENDENCY_GIT:
        if (dep->git == NULL) {
            freya_declared_diag(
                arena, diags, path,
                FREYA_DIAG_BUILD_PACKAGE, "git dependency '%s' declares no url",
                dep->name);
            ok = 0;
        } else if (!valid_git_argument(dep->git)) {
            freya_declared_diag(
                arena, diags, path, FREYA_DIAG_BUILD_PACKAGE,
                "git dependency '%s' url is not a valid git "
                "url; it must not start with '-' or contain "
                "whitespace or control characters",
                dep->name);
            ok = 0;
        }
        if (dep->rev == NULL) {
            freya_declared_diag(
                arena, diags, path, FREYA_DIAG_BUILD_PACKAGE,
                "git dependency '%s' declares no tag, rev, "
                "or branch; name exactly one of tag:, rev:, "
                "or branch:",
                dep->name);
            ok = 0;
        } else if (!valid_git_argument(dep->rev)) {
            freya_declared_diag(
                arena, diags, path, FREYA_DIAG_BUILD_PACKAGE,
                "git dependency '%s' tag, rev, or branch is "
                "not a valid git revision; it must not start "
                "with '-' or contain whitespace or control "
                "characters",
                dep->name);
            ok = 0;
        }
        if (dep->subdir != NULL &&
            !valid_subdir(dep->subdir)) {
            freya_declared_diag(
                arena, diags, path, FREYA_DIAG_BUILD_PACKAGE,
                "git dependency '%s' subdir '%s' is not a "
                "valid package subdirectory; write a "
                "relative path inside the repository such "
                "as \"libs/hippo\", with no absolute "
                "prefix, '..', '.', or '.git' segment, "
                "backslash, or empty segment",
                dep->name, dep->subdir);
            ok = 0;
        }
        if (dep->constraint != NULL || dep->path != NULL) {
            freya_declared_diag(
                arena, diags, path, FREYA_DIAG_BUILD_PACKAGE,
                "git dependency '%s' also declares "
                "constraint or path fields; a dependency "
                "has exactly one source",
                dep->name);
            ok = 0;
        }
        break;
    case FREYA_DEPENDENCY_REGISTRY:
        if (!valid_constraint(dep->constraint)) {
            freya_declared_diag(
                arena, diags, path, FREYA_DIAG_BUILD_PACKAGE,
                "registry dependency '%s' constraint '%s' "
                "is not a version constraint; write an "
                "exact version, ^, ~, >=, or \"*\"",
                dep->name,
                dep->constraint == NULL ? ""
                                        : dep->constraint);
            ok = 0;
        }
        if (dep->path != NULL || dep->git != NULL ||
            dep->rev != NULL || dep->subdir != NULL) {
            freya_declared_diag(
                arena, diags, path, FREYA_DIAG_BUILD_PACKAGE,
                "registry dependency '%s' also declares "
                "path, git, rev, or subdir fields; a dependency "
                "has exactly one source",
                dep->name);
            ok = 0;
        }
        break;
    }
    return ok;
}

int freya_analyze_deps_file(FreyaArena *arena, const char *path,
                            FreyaDepsManifest *manifest_out,
                            FreyaDiagList *diags) {
    FreyaCompiledProgram *compiled = NULL;
    FreyaValue result = freya_value_void();
    int status;
    int ok = 1;
    size_t i;

    memset(manifest_out, 0, sizeof *manifest_out);
    status = freya_declared_run_sandbox(
        arena, path, "std::deps", "deps", "manifest",
        "PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest",
        ".Deps", seed_deps, diags, &result, &compiled);
    if (status != 0) return status;

    if (result.kind != FREYA_TYPE_STRUCT ||
        !freya_declared_name_has_suffix(
            result.struct_decl->name, ".Manifest")) {
        freya_declared_diag(arena, diags, path, FREYA_DIAG_BUILD_PACKAGE,
                            "manifest must return a "
                            "deps::Manifest");
        ok = 0;
    } else {
        const FreyaValue *dependencies =
            freya_declared_struct_field(&result,
                                        "dependencies");
        manifest_out->name = copy_field(&result, "name");
        manifest_out->version =
            copy_field(&result, "version");
        if (manifest_out->name == NULL ||
            !freya_declared_valid_name(manifest_out->name)) {
            freya_declared_diag(
                arena, diags, path, FREYA_DIAG_BUILD_PACKAGE,
                "package name '%s' is not a valid package "
                "name; declare it with d.package(name, "
                "version: ...)",
                manifest_out->name == NULL
                    ? ""
                    : manifest_out->name);
            ok = 0;
        }
        if (!valid_version(manifest_out->version)) {
            freya_declared_diag(
                arena, diags, path, FREYA_DIAG_BUILD_PACKAGE,
                "package '%s' version '%s' is not a "
                "dotted numeric version",
                manifest_out->name == NULL
                    ? ""
                    : manifest_out->name,
                manifest_out->version == NULL
                    ? ""
                    : manifest_out->version);
            ok = 0;
        }
        if (dependencies == NULL ||
            dependencies->kind != FREYA_TYPE_ARRAY) {
            freya_declared_diag(arena, diags, path, FREYA_DIAG_BUILD_PACKAGE,
                                "manifest dependencies "
                                "are not a dependency "
                                "list");
            ok = 0;
        } else {
            /* Dependency name counts replace the scan of
               every earlier dependency per dependency,
               quadratic in a generated manifest. A
               dependency is recorded when it is added, so
               one rejected for its kind still counts
               against later duplicates, as the scan saw
               it. */
            FreyaNameIndex dep_seen;
            freya_name_index_init(
                &dep_seen, dependencies->array->length);
            for (i = 0; i < dependencies->array->length;
                 i++) {
                const FreyaValue *item =
                    &dependencies->array->items[i];
                FreyaDependency *dep;
                const char *kind;
                if (item->kind != FREYA_TYPE_STRUCT ||
                    !freya_declared_name_has_suffix(
                        item->struct_decl->name,
                        ".Dependency")) {
                    freya_declared_diag(
                        arena, diags, path, FREYA_DIAG_BUILD_PACKAGE,
                        "manifest dependency %zu is not a "
                        "deps::Dependency",
                        i);
                    ok = 0;
                    continue;
                }
                dep = manifest_add_dependency(manifest_out);
                dep->name = copy_field(item, "name");
                if (dep->name != NULL) {
                    size_t count = 0;
                    (void)freya_name_index_get(&dep_seen,
                                               dep->name,
                                               &count);
                    freya_name_index_put(&dep_seen, dep->name,
                                         count + 1, NULL, NULL);
                }
                dep->constraint =
                    copy_field(item, "constraint");
                dep->path = copy_field(item, "path");
                dep->git = copy_field(item, "git");
                dep->rev = copy_field(item, "rev");
                dep->subdir = copy_field(item, "subdir");
                kind = freya_declared_value_string(
                    freya_declared_struct_field(item,
                                                "kind"));
                if (kind != NULL &&
                    strcmp(kind, "path") == 0) {
                    dep->kind = FREYA_DEPENDENCY_PATH;
                } else if (kind != NULL &&
                           strcmp(kind, "git") == 0) {
                    dep->kind = FREYA_DEPENDENCY_GIT;
                } else if (kind != NULL &&
                           strcmp(kind, "registry") == 0) {
                    dep->kind = FREYA_DEPENDENCY_REGISTRY;
                } else {
                    freya_declared_diag(
                        arena, diags, path, FREYA_DIAG_BUILD_PACKAGE,
                        "dependency '%s' kind '%s' is "
                        "unknown; declare it with d.path, "
                        "d.git, or d.registry",
                        dep->name == NULL ? "" : dep->name,
                        kind == NULL ? "" : kind);
                    ok = 0;
                    continue;
                }
                if (!validate_dependency(arena, diags, path,
                                         dep, kind)) {
                    ok = 0;
                }
                {
                    size_t count = 0;
                    if (dep->name != NULL) {
                        (void)freya_name_index_get(
                            &dep_seen, dep->name, &count);
                        count--; /* this dependency itself */
                    }
                    while (count > 0) {
                        count--;
                        freya_declared_diag(
                            arena, diags, path,
                            FREYA_DIAG_BUILD_PACKAGE,
                            "duplicate dependency '%s'",
                            dep->name);
                        ok = 0;
                    }
                }
                if (dep->name != NULL &&
                    manifest_out->name != NULL &&
                    strcmp(dep->name, manifest_out->name) ==
                        0) {
                    freya_declared_diag(
                        arena, diags, path, FREYA_DIAG_BUILD_PACKAGE,
                        "package '%s' depends on itself",
                        dep->name);
                    ok = 0;
                }
            }
            freya_name_index_free(&dep_seen);
        }
    }
    freya_value_release(result);
    freya_compiled_program_free(compiled);
    return ok ? 0 : 1;
}

void freya_deps_manifest_free(FreyaDepsManifest *manifest) {
    size_t i;
    if (manifest == NULL) return;
    free(manifest->name);
    free(manifest->version);
    for (i = 0; i < manifest->dependency_count; i++) {
        FreyaDependency *dep = &manifest->dependencies[i];
        free(dep->name);
        free(dep->constraint);
        free(dep->path);
        free(dep->git);
        free(dep->rev);
        free(dep->subdir);
    }
    free(manifest->dependencies);
    memset(manifest, 0, sizeof *manifest);
}
