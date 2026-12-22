#define _POSIX_C_SOURCE 200809L
#if defined(_WIN32)
#define strtok_r strtok_s
#endif
#include "freya/tools.h"

#include "freya/deps_file.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(_WIN32)
#include <direct.h>
#include <windows.h>
#else
#include <dirent.h>
#include <unistd.h>
#endif

/* Package manager.
 *
 * Manifest deps.frey, analyzed in the sandbox like
 * build.frey (see include/freya/deps_file.h):
 *   import "std/deps" as deps
 *   pub function manifest(d: deps::Deps) -> deps::Manifest:
 *       d.package("app", version: "0.1.0")
 *       let greeter = d.path("greeter", "../greeter")
 *       let helper = d.git("helper",
 *           "https://example.com/helper.git", tag: "v1")
 *       let json = d.registry("json", "^1.2.0")
 *       return d.manifest([greeter, helper, json])
 *   end
 *
 * install resolves dependencies (transitively, highest
 * version satisfying every constraint), copies each package
 * into vendor/<name>/, and writes freya.lock with the exact
 * version and source of each, one tab-separated
 * name/version/source line per package. The lockfile is
 * generated data: a build requires it to cover every
 * dependency deps.frey declares. Registry dependencies
 * resolve against $FREYA_REGISTRY, a directory laid out as
 * <name>/<version>/ containing the package; the hosted
 * registry protocol is documented in the guide and mirrors
 * this layout over HTTPS.
 *
 * Directory copying and git cloning shell out to the system
 * tools (cp / xcopy, git): the ecosystem owns those wheels. */

typedef struct {
    char name[128];
    char constraint[128]; /* version constraint or empty */
    char path[1024];
    char git[1024];
    char rev[256];
    char version[64]; /* resolved */
    char source[1200];
} Dependency;

static char *read_file(const char *path) {
    FILE *file = fopen(path, "rb");
    char *buffer;
    size_t length = 0;
    size_t capacity = 8192;
    if (file == NULL) {
        return NULL;
    }
    buffer = (char *)malloc(capacity);
    if (buffer == NULL) {
        fclose(file);
        return NULL;
    }
    for (;;) {
        size_t got;
        if (length + 1 >= capacity) {
            capacity *= 2;
            buffer = (char *)realloc(buffer, capacity);
            if (buffer == NULL) {
                fclose(file);
                return NULL;
            }
        }
        got = fread(buffer + length, 1, capacity - length - 1, file);
        length += got;
        if (got == 0) {
            break;
        }
    }
    fclose(file);
    buffer[length] = '\0';
    return buffer;
}

static int write_file(const char *path, const char *text) {
    FILE *file = fopen(path, "wb");
    if (file == NULL) {
        return 0;
    }
    if (fputs(text, file) == EOF) {
        fclose(file);
        return 0;
    }
    return fclose(file) == 0;
}

/* Analyzes a deps.frey manifest in the sandbox. Returns
   the analysis status: 0 with the manifest filled, 1 on a
   diagnostic (printed to err), 2 when the file cannot be
   read. */
static int load_manifest(FILE *err, const char *path,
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

static int directory_exists(const char *path) {
    struct stat info;
#if defined(_WIN32)
    return stat(path, &info) == 0 &&
           (info.st_mode & _S_IFDIR) != 0;
#else
    return stat(path, &info) == 0 && S_ISDIR(info.st_mode);
#endif
}

static int make_dir(const char *path) {
#if defined(_WIN32)
    return _mkdir(path) == 0 || directory_exists(path);
#else
    return mkdir(path, 0777) == 0 || directory_exists(path);
#endif
}

static int file_exists(const char *path) {
    struct stat info;
#if defined(_WIN32)
    return stat(path, &info) == 0 &&
           (info.st_mode & _S_IFMT) == _S_IFREG;
#else
    return stat(path, &info) == 0 && S_ISREG(info.st_mode);
#endif
}

/* build.frey is a standard requirement: a package without
   one is not a complete Freya project, so package commands
   that resolve or record dependencies refuse it with the
   migration path instead of proceeding half-declared. */
static int require_build_file(FILE *err) {
    if (file_exists("build.frey")) {
        return 1;
    }
    fprintf(err, "freya pkg: build.frey is required; add one "
                 "declaring the project targets (freya pkg init "
                 "creates it in a new directory)\n");
    return 0;
}

/* deps.frey is the manifest; a freya.toml is the removed
   format and is diagnosed with the migration instead of
   being read. */
static int require_deps_file(FILE *err) {
    if (file_exists("deps.frey")) {
        return 1;
    }
    if (file_exists("freya.toml")) {
        fprintf(err, "freya pkg: freya.toml is no longer "
                     "read; declare the package and its "
                     "dependencies in deps.frey through "
                     "std/deps and remove freya.toml\n");
        return 0;
    }
    fprintf(err, "freya pkg: no deps.frey; run freya pkg "
                 "init first\n");
    return 0;
}

static int run_quiet(const char *command) {
    return system(command) == 0;
}

static int copy_tree(const char *from, const char *to) {
    char command[8192];
#if defined(_WIN32)
    snprintf(command, sizeof command,
             "xcopy /E /I /Y /Q \"%s\" \"%s\" >nul", from, to);
#else
    snprintf(command, sizeof command, "cp -R \"%s/.\" \"%s/\"",
             from, to);
#endif
    return run_quiet(command);
}

static void remove_tree(const char *path) {
    char command[8192];
#if defined(_WIN32)
    snprintf(command, sizeof command, "rmdir /S /Q \"%s\" >nul 2>&1",
             path);
#else
    snprintf(command, sizeof command, "rm -rf \"%s\"", path);
#endif
    (void)run_quiet(command);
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
        fprintf(err, "freya pkg: dependency graph too deep\n");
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
                        "freya pkg: %s %s does not satisfy %s\n",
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
            char command[8192];
            snprintf(entry.git, sizeof entry.git, "%s",
                     dep->git);
            if (dep->rev != NULL) {
                snprintf(entry.rev, sizeof entry.rev, "%s",
                         dep->rev);
            }
            snprintf(source_dir, sizeof source_dir,
                     "%s/.freya-git/%s", root, dep->name);
            remove_tree(source_dir);
            {
                char parent[2048];
                snprintf(parent, sizeof parent,
                         "%s/.freya-git", root);
                make_dir(parent);
            }
            snprintf(command, sizeof command,
                     "git clone --quiet \"%s\" \"%s\"",
                     dep->git, source_dir);
            if (!run_quiet(command)) {
                fprintf(err,
                        "freya pkg: git clone failed for %s\n",
                        dep->name);
                return 0;
            }
            if (dep->rev != NULL) {
                snprintf(command, sizeof command,
                         "git -C \"%s\" checkout --quiet "
                         "\"%s\"",
                         source_dir, dep->rev);
                if (!run_quiet(command)) {
                    fprintf(err,
                            "freya pkg: git checkout %s "
                            "failed for %s\n",
                            dep->rev, dep->name);
                    return 0;
                }
            }
            if (dep->rev != NULL) {
                snprintf(entry.source, sizeof entry.source,
                         "git:%s@%s", dep->git, dep->rev);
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
                        "freya pkg: cannot resolve %s %s "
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
            load_manifest(err, child_manifest, &child);
        if (child_status == 0) {
            if (entry.version[0] == '\0') {
                snprintf(entry.version,
                         sizeof entry.version, "%s",
                         child.version);
            }
        } else if (child_status == 2 &&
                   file_exists(child_toml)) {
            fprintf(err,
                    "freya pkg: dependency %s declares "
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
            fprintf(err, "freya pkg: too many dependencies\n");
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
            make_dir(vendor_dir);
            snprintf(target, sizeof target, "%s/%s",
                     vendor_dir, dep->name);
            remove_tree(target);
            make_dir(target);
            if (!copy_tree(source_dir, target)) {
                fprintf(err,
                        "freya pkg: cannot vendor %s from "
                        "%s\n",
                        dep->name, source_dir);
                freya_deps_manifest_free(&child);
                return 0;
            }
            {
                char git_dir[2800];
                snprintf(git_dir, sizeof git_dir, "%s/.git",
                         target);
                remove_tree(git_dir);
            }
            resolved = resolve_into(err, target, &child,
                                    resolution, depth + 1);
            freya_deps_manifest_free(&child);
            if (!resolved) return 0;
        }
    }
    return 1;
}

static int pkg_install(FILE *out, FILE *err) {
    FreyaDepsManifest manifest;
    Resolution resolution;
    char lock[16384];
    size_t used = 0;
    size_t i;
    int status;
    if (!require_deps_file(err)) {
        return 2;
    }
    status = load_manifest(err, "deps.frey", &manifest);
    if (status != 0) {
        freya_deps_manifest_free(&manifest);
        return status == 2 ? 2 : 1;
    }
    if (!require_build_file(err)) {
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
    if (!write_file("freya.lock", lock)) {
        fprintf(err, "freya pkg: cannot write freya.lock\n");
        return 1;
    }
    return 0;
}

/* The standard project shape, shared by freya pkg init
   (root ".") and freya new <name> (root "<name>"):
   deps.frey declaring the package with no dependencies,
   build.frey declaring one freya_binary target, and its
   src/main.frey entry module. */
static int scaffold_project(FILE *out, FILE *err,
                            const char *root,
                            const char *package) {
    char text[1024];
    char deps_file[1200];
    char build_file[1200];
    char src_dir[1200];
    char main_file[1200];
    size_t i;
    for (i = 0; package[i] != '\0'; i++) {
        char c = package[i];
        int ok = (c >= 'a' && c <= 'z') ||
                 (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') || c == '-' || c == '_';
        if (!ok) {
            fprintf(err, "freya: package name '%s' must use "
                         "letters, digits, '-' or '_'\n",
                    package);
            return 2;
        }
    }
    snprintf(deps_file, sizeof deps_file, "%s/deps.frey",
             root);
    snprintf(build_file, sizeof build_file, "%s/build.frey",
             root);
    snprintf(src_dir, sizeof src_dir, "%s/src", root);
    snprintf(main_file, sizeof main_file, "%s/src/main.frey",
             root);
    if (file_exists(deps_file) || file_exists(build_file) ||
        file_exists(main_file)) {
        fprintf(err, "freya: deps.frey, build.frey, or "
                     "src/main.frey already exists in '%s'\n",
                root);
        return 1;
    }
    if (strcmp(root, ".") != 0 && !make_dir(root)) {
        fprintf(err, "freya: cannot create directory '%s'\n",
                root);
        return 1;
    }
    snprintf(text, sizeof text,
             "import \"std/deps\" as deps\n\n"
             "pub function manifest(d: deps::Deps) -> "
             "deps::Manifest:\n"
             "\td.package(\"%s\", version: \"0.1.0\")\n"
             "\treturn d.manifest([])\nend\n",
             package);
    if (!write_file(deps_file, text)) {
        fprintf(err, "freya: cannot write %s\n", deps_file);
        return 1;
    }
    snprintf(text, sizeof text,
             "import \"std/build\" as build\n\n"
             "pub function targets(b: build::Builder) -> "
             "build::Graph:\n"
             "\tlet app: build::Target = b.freya_binary(\"%s\", "
             "entry: \"src/main.frey\")\n"
             "\treturn b.graph([app])\nend\n",
             package);
    if (!write_file(build_file, text)) {
        fprintf(err, "freya: cannot write %s\n", build_file);
        return 1;
    }
    if (!make_dir(src_dir) ||
        !write_file(main_file,
                    "function main() -> void:\n"
                    "\tprint(\"hello, freya\")\nend\n")) {
        fprintf(err, "freya: cannot write %s\n", main_file);
        return 1;
    }
    fprintf(out, "created %s/deps.frey, %s/build.frey, and "
                 "%s/src/main.frey\n",
            root, root, root);
    return 0;
}

static int pkg_init(FILE *out, FILE *err, const char *name) {
    return scaffold_project(out, err, ".",
                            name == NULL ? "app" : name);
}

/* freya new <name>: scaffold the standard project in a new
   directory named after the package. */
int freya_new_command(int argc, char **argv, FILE *out,
                      FILE *err) {
    struct stat info;
    if (argc != 3) {
        fprintf(err, "usage: freya new <name>\n");
        return 2;
    }
    if (stat(argv[2], &info) == 0) {
        fprintf(err, "freya new: '%s' already exists\n",
                argv[2]);
        return 1;
    }
    return scaffold_project(out, err, argv[2], argv[2]);
}

/* A value written into deps.frey as a string literal:
   quotes, backslashes, and newlines would change the
   declaration being written, so they are refused. */
static int writable_literal(const char *text) {
    return text[0] != '\0' && strchr(text, '"') == NULL &&
           strchr(text, '\\') == NULL &&
           strchr(text, '\n') == NULL &&
           strchr(text, '\r') == NULL;
}

static int pkg_add(FILE *out, FILE *err, int argc,
                   char **argv) {
    /* freya pkg add <name> [--path <dir> | --git <url> |
       <constraint>] */
    FreyaDepsManifest manifest;
    char *text;
    char *updated;
    char declaration[2400];
    char ident[160];
    const char *method;
    const char *value;
    char *manifest_call;
    char *list_close;
    size_t i;
    int status;
    if (argc < 4) {
        fprintf(err, "usage: freya pkg add <name> [--path "
                     "<dir> | --git <url> | <constraint>]\n");
        return 2;
    }
    if (!require_deps_file(err) ||
        !require_build_file(err)) {
        return 2;
    }
    status = load_manifest(err, "deps.frey", &manifest);
    if (status != 0) {
        freya_deps_manifest_free(&manifest);
        return status == 2 ? 2 : 1;
    }
    /* The binding the declaration is listed under: the
       package name with '-' spelled '_'. It must be a
       usable binding that collides with no declared
       dependency and shadows neither the declarator nor
       the std/deps alias. */
    snprintf(ident, sizeof ident, "%s", argv[3]);
    for (i = 0; ident[i] != '\0'; i++) {
        if (ident[i] == '-') ident[i] = '_';
    }
    if (!((ident[0] >= 'a' && ident[0] <= 'z') ||
          (ident[0] >= 'A' && ident[0] <= 'Z') ||
          ident[0] == '_') ||
        strcmp(ident, "d") == 0 ||
        strcmp(ident, "deps") == 0) {
        fprintf(err,
                "freya pkg: dependency name '%s' cannot be "
                "recorded as a deps.frey binding; declare "
                "it in deps.frey directly\n",
                argv[3]);
        freya_deps_manifest_free(&manifest);
        return 2;
    }
    for (i = 0; i < manifest.dependency_count; i++) {
        char other[160];
        size_t j;
        snprintf(other, sizeof other, "%s",
                 manifest.dependencies[i].name);
        for (j = 0; other[j] != '\0'; j++) {
            if (other[j] == '-') other[j] = '_';
        }
        if (strcmp(manifest.dependencies[i].name,
                   argv[3]) == 0 ||
            strcmp(other, ident) == 0) {
            fprintf(err,
                    "freya pkg: dependency '%s' is already "
                    "declared in deps.frey\n",
                    argv[3]);
            freya_deps_manifest_free(&manifest);
            return 1;
        }
    }
    freya_deps_manifest_free(&manifest);
    if (argc >= 6 && strcmp(argv[4], "--path") == 0) {
        method = "path";
        value = argv[5];
    } else if (argc >= 6 && strcmp(argv[4], "--git") == 0) {
        method = "git";
        value = argv[5];
    } else if (argc >= 5) {
        method = "registry";
        value = argv[4];
    } else {
        method = "registry";
        value = "*";
    }
    if (!writable_literal(argv[3]) ||
        !writable_literal(value)) {
        fprintf(err, "freya pkg: dependency name and source "
                     "must be non-empty and contain no "
                     "quotes, backslashes, or newlines\n");
        return 2;
    }
    snprintf(declaration, sizeof declaration,
             "let %s: deps::Dependency = d.%s(\"%s\", "
             "\"%s\")\n",
             ident, method, argv[3], value);
    text = read_file("deps.frey");
    if (text == NULL) {
        fprintf(err, "freya pkg: cannot read deps.frey\n");
        return 2;
    }
    /* Record the declaration in the standard shape: a let
       before the manifest return, listed in it. A deps
       file written another way is the developer's to
       edit; rewriting it would destroy the declaration
       logic the sandbox exists to allow. */
    manifest_call = strstr(text, "return d.manifest([");
    list_close = manifest_call == NULL
                     ? NULL
                     : strstr(manifest_call, "])");
    if (manifest_call == NULL || list_close == NULL) {
        fprintf(err, "freya pkg: deps.frey does not end in "
                     "the standard return d.manifest([...]) "
                     "shape; declare '%s' in deps.frey "
                     "directly, then run freya pkg "
                     "install\n",
                argv[3]);
        free(text);
        return 1;
    }
    {
        size_t head = (size_t)(manifest_call - text);
        size_t list = (size_t)(list_close - manifest_call);
        int empty_list =
            strncmp(manifest_call, "return d.manifest([])",
                    21) == 0;
        size_t capacity = strlen(text) +
                          strlen(declaration) +
                          strlen(ident) + 8;
        updated = (char *)malloc(capacity);
        if (updated == NULL) {
            free(text);
            fprintf(err, "freya pkg: out of memory\n");
            return 1;
        }
        snprintf(updated, capacity, "%.*s%s\t%.*s%s%s",
                 (int)head, text, declaration, (int)list,
                 manifest_call, empty_list ? "" : ", ",
                 ident);
        strcat(updated, list_close);
    }
    free(text);
    if (!write_file("deps.frey", updated)) {
        fprintf(err, "freya pkg: cannot write deps.frey\n");
        free(updated);
        return 1;
    }
    free(updated);
    fprintf(out, "added %s\n", argv[3]);
    return pkg_install(out, err);
}

typedef int (*PkgSubcommand)(int argc, char **argv, FILE *out,
                             FILE *err);

static int pkg_init_command(int argc, char **argv, FILE *out,
                            FILE *err) {
    return pkg_init(out, err, argc >= 4 ? argv[3] : NULL);
}

static int pkg_add_command(int argc, char **argv, FILE *out,
                           FILE *err) {
    return pkg_add(out, err, argc, argv);
}

static int pkg_install_command(int argc, char **argv, FILE *out,
                               FILE *err) {
    (void)argc;
    (void)argv;
    return pkg_install(out, err);
}

int freya_pkg_command(int argc, char **argv, FILE *out, FILE *err) {
    static const struct {
        const char *name;
        PkgSubcommand run;
    } subcommands[] = {
        {"init", pkg_init_command},
        {"add", pkg_add_command},
        {"install", pkg_install_command},
        {"vendor", pkg_install_command},
        {"update", pkg_install_command},
    };
    size_t i;
    if (argc < 3) {
        fprintf(err, "usage: freya pkg <init|add|install|vendor>\n");
        return 2;
    }
    for (i = 0; i < sizeof subcommands / sizeof subcommands[0];
         i++) {
        if (strcmp(argv[2], subcommands[i].name) == 0) {
            return subcommands[i].run(argc, argv, out, err);
        }
    }
    fprintf(err, "freya pkg: unknown subcommand '%s'\n", argv[2]);
    return 2;
}
