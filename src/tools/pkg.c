#define _POSIX_C_SOURCE 200809L
#if defined(_WIN32)
#define strtok_r strtok_s
#endif
#include "freya/tools.h"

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
 * Manifest freya.toml:
 *   [package]
 *   name = "app"
 *   version = "0.1.0"
 *   [dependencies]
 *   greeter = { path = "../greeter" }
 *   helper = { git = "https://example.com/helper.git", tag = "v1" }
 *   json = "^1.2.0"
 *
 * install resolves dependencies (transitively, highest
 * version satisfying every constraint), copies each package
 * into vendor/<name>/, and writes freya.lock with the exact
 * version and source of each. Registry dependencies resolve
 * against $FREYA_REGISTRY, a directory laid out as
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

typedef struct {
    char name[128];
    char version[64];
    Dependency deps[64];
    size_t dep_count;
} Manifest;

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
    fputs(text, file);
    fclose(file);
    return 1;
}

static void trim(char *text) {
    char *start = text;
    size_t length;
    while (*start != '\0' && isspace((unsigned char)*start)) {
        start++;
    }
    memmove(text, start, strlen(start) + 1);
    length = strlen(text);
    while (length > 0 && isspace((unsigned char)text[length - 1])) {
        text[--length] = '\0';
    }
}

static int quoted_value(const char *text, char *out, size_t capacity) {
    const char *open = strchr(text, '"');
    const char *close;
    size_t length;
    if (open == NULL) {
        return 0;
    }
    close = strchr(open + 1, '"');
    if (close == NULL) {
        return 0;
    }
    length = (size_t)(close - open - 1);
    if (length >= capacity) {
        length = capacity - 1;
    }
    memcpy(out, open + 1, length);
    out[length] = '\0';
    return 1;
}

static int key_value(const char *text, const char *key, char *out,
                     size_t capacity) {
    const char *at = strstr(text, key);
    if (at == NULL) {
        return 0;
    }
    at += strlen(key);
    while (*at == ' ' || *at == '\t' || *at == '=') {
        at++;
    }
    return quoted_value(at, out, capacity);
}

static int parse_manifest(const char *path, Manifest *manifest) {
    char *text = read_file(path);
    char *line;
    char *save = NULL;
    int section = 0; /* 1 package, 2 dependencies */
    if (text == NULL) {
        return 0;
    }
    memset(manifest, 0, sizeof *manifest);
    for (line = strtok_r(text, "\n", &save); line != NULL;
         line = strtok_r(NULL, "\n", &save)) {
        char *hash = strchr(line, '#');
        char *equals;
        if (hash != NULL) {
            *hash = '\0';
        }
        trim(line);
        if (line[0] == '\0') {
            continue;
        }
        if (strcmp(line, "[package]") == 0) {
            section = 1;
            continue;
        }
        if (strcmp(line, "[dependencies]") == 0) {
            section = 2;
            continue;
        }
        if (line[0] == '[') {
            section = 0;
            continue;
        }
        equals = strchr(line, '=');
        if (equals == NULL) {
            continue;
        }
        *equals = '\0';
        trim(line);
        if (section == 1 && strcmp(line, "name") == 0) {
            quoted_value(equals + 1, manifest->name,
                         sizeof manifest->name);
        } else if (section == 1 && strcmp(line, "version") == 0) {
            quoted_value(equals + 1, manifest->version,
                         sizeof manifest->version);
        } else if (section == 2 &&
                   manifest->dep_count < 64) {
            Dependency *dep = &manifest->deps[manifest->dep_count];
            memset(dep, 0, sizeof *dep);
            snprintf(dep->name, sizeof dep->name, "%s", line);
            if (strchr(equals + 1, '{') != NULL) {
                key_value(equals + 1, "path", dep->path,
                          sizeof dep->path);
                key_value(equals + 1, "git", dep->git,
                          sizeof dep->git);
                if (!key_value(equals + 1, "rev", dep->rev,
                               sizeof dep->rev)) {
                    key_value(equals + 1, "tag", dep->rev,
                              sizeof dep->rev);
                }
                key_value(equals + 1, "version", dep->constraint,
                          sizeof dep->constraint);
            } else {
                quoted_value(equals + 1, dep->constraint,
                             sizeof dep->constraint);
            }
            manifest->dep_count++;
        }
    }
    free(text);
    return manifest->name[0] != '\0';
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
                        const Manifest *manifest,
                        Resolution *resolution, int depth) {
    size_t i;
    if (depth > 16) {
        fprintf(err, "freya pkg: dependency graph too deep\n");
        return 0;
    }
    for (i = 0; i < manifest->dep_count; i++) {
        const Dependency *dep = &manifest->deps[i];
        Dependency *existing = resolution_find(resolution, dep->name);
        Dependency entry;
        char source_dir[2048];
        Manifest child;
        char child_manifest[2400];
        if (existing != NULL) {
            if (dep->constraint[0] != '\0' &&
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
        entry = *dep;
        if (dep->path[0] != '\0') {
            snprintf(source_dir, sizeof source_dir, "%s/%s", root,
                     dep->path);
            snprintf(entry.source, sizeof entry.source, "path:%s",
                     dep->path);
        } else if (dep->git[0] != '\0') {
            char command[8192];
            snprintf(source_dir, sizeof source_dir,
                     "%s/.freya-git/%s", root, dep->name);
            remove_tree(source_dir);
            {
                char parent[2048];
                snprintf(parent, sizeof parent, "%s/.freya-git",
                         root);
                make_dir(parent);
            }
            snprintf(command, sizeof command,
                     "git clone --quiet \"%s\" \"%s\"", dep->git,
                     source_dir);
            if (!run_quiet(command)) {
                fprintf(err, "freya pkg: git clone failed for %s\n",
                        dep->name);
                return 0;
            }
            if (dep->rev[0] != '\0') {
                snprintf(command, sizeof command,
                         "git -C \"%s\" checkout --quiet \"%s\"",
                         source_dir, dep->rev);
                if (!run_quiet(command)) {
                    fprintf(err,
                            "freya pkg: git checkout %s failed "
                            "for %s\n",
                            dep->rev, dep->name);
                    return 0;
                }
            }
            snprintf(entry.source, sizeof entry.source, "git:%s",
                     dep->git);
        } else {
            if (!registry_resolve(dep->name, dep->constraint,
                                  entry.version,
                                  sizeof entry.version, source_dir,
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
                 "%s/freya.toml", source_dir);
        if (parse_manifest(child_manifest, &child)) {
            if (entry.version[0] == '\0') {
                snprintf(entry.version, sizeof entry.version, "%s",
                         child.version);
            }
        } else {
            memset(&child, 0, sizeof child);
        }
        if (resolution->count >= 128) {
            fprintf(err, "freya pkg: too many dependencies\n");
            return 0;
        }
        resolution->resolved[resolution->count++] = entry;
        {
            /* Vendor now so transitive path dependencies
               resolve relative to the vendored copy. */
            char vendor_dir[2400];
            char target[2600];
            snprintf(vendor_dir, sizeof vendor_dir, "%s/vendor",
                     root);
            make_dir(vendor_dir);
            snprintf(target, sizeof target, "%s/%s", vendor_dir,
                     dep->name);
            remove_tree(target);
            make_dir(target);
            if (!copy_tree(source_dir, target)) {
                fprintf(err, "freya pkg: cannot vendor %s from %s\n",
                        dep->name, source_dir);
                return 0;
            }
            {
                char git_dir[2800];
                snprintf(git_dir, sizeof git_dir, "%s/.git",
                         target);
                remove_tree(git_dir);
            }
            if (!resolve_into(err, target, &child, resolution,
                              depth + 1)) {
                return 0;
            }
        }
    }
    return 1;
}

static int pkg_install(FILE *out, FILE *err) {
    Manifest manifest;
    Resolution resolution;
    char lock[16384];
    size_t used = 0;
    size_t i;
    if (!parse_manifest("freya.toml", &manifest)) {
        fprintf(err, "freya pkg: no readable freya.toml with a "
                     "[package] name\n");
        return 2;
    }
    if (!require_build_file(err)) {
        return 2;
    }
    memset(&resolution, 0, sizeof resolution);
    if (!resolve_into(err, ".", &manifest, &resolution, 0)) {
        return 1;
    }
    used += (size_t)snprintf(lock + used, sizeof lock - used,
                             "# Generated by freya pkg install. "
                             "Do not edit.\n");
    for (i = 0; i < resolution.count; i++) {
        const Dependency *dep = &resolution.resolved[i];
        used += (size_t)snprintf(
            lock + used, sizeof lock - used,
            "[[package]]\nname = \"%s\"\nversion = \"%s\"\n"
            "source = \"%s\"\n\n",
            dep->name, dep->version, dep->source);
        fprintf(out, "vendored %s %s\n", dep->name, dep->version);
    }
    if (!write_file("freya.lock", lock)) {
        fprintf(err, "freya pkg: cannot write freya.lock\n");
        return 1;
    }
    return 0;
}

/* The standard project shape, shared by freya pkg init
   (root ".") and freya new <name> (root "<name>"):
   freya.toml, build.frey declaring one freya_binary
   target, and its src/main.frey entry module. */
static int scaffold_project(FILE *out, FILE *err,
                            const char *root,
                            const char *package) {
    char text[1024];
    char toml[1200];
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
    snprintf(toml, sizeof toml, "%s/freya.toml", root);
    snprintf(build_file, sizeof build_file, "%s/build.frey",
             root);
    snprintf(src_dir, sizeof src_dir, "%s/src", root);
    snprintf(main_file, sizeof main_file, "%s/src/main.frey",
             root);
    if (file_exists(toml) || file_exists(build_file) ||
        file_exists(main_file)) {
        fprintf(err, "freya: freya.toml, build.frey, or "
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
             "[package]\nname = \"%s\"\nversion = \"0.1.0\"\n\n"
             "[dependencies]\n",
             package);
    if (!write_file(toml, text)) {
        fprintf(err, "freya: cannot write %s\n", toml);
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
    fprintf(out, "created %s/freya.toml, %s/build.frey, and "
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

static int pkg_add(FILE *out, FILE *err, int argc, char **argv) {
    /* freya pkg add <name> [--path <dir> | --git <url> |
       <constraint>] */
    char *text;
    char line[2400];
    FILE *file;
    if (argc < 4) {
        fprintf(err, "usage: freya pkg add <name> [--path <dir> | "
                     "--git <url> | <constraint>]\n");
        return 2;
    }
    text = read_file("freya.toml");
    if (text == NULL) {
        fprintf(err, "freya pkg: no freya.toml; run freya pkg "
                     "init first\n");
        return 2;
    }
    free(text);
    if (!require_build_file(err)) {
        return 2;
    }
    if (argc >= 6 && strcmp(argv[4], "--path") == 0) {
        snprintf(line, sizeof line, "%s = { path = \"%s\" }\n",
                 argv[3], argv[5]);
    } else if (argc >= 6 && strcmp(argv[4], "--git") == 0) {
        snprintf(line, sizeof line, "%s = { git = \"%s\" }\n",
                 argv[3], argv[5]);
    } else if (argc >= 5) {
        snprintf(line, sizeof line, "%s = \"%s\"\n", argv[3],
                 argv[4]);
    } else {
        snprintf(line, sizeof line, "%s = \"*\"\n", argv[3]);
    }
    file = fopen("freya.toml", "ab");
    if (file == NULL) {
        fprintf(err, "freya pkg: cannot append to freya.toml\n");
        return 1;
    }
    fputs(line, file);
    fclose(file);
    fprintf(out, "added %s\n", argv[3]);
    return pkg_install(out, err);
}

int freya_pkg_command(int argc, char **argv, FILE *out, FILE *err) {
    if (argc < 3) {
        fprintf(err, "usage: freya pkg <init|add|install|vendor>\n");
        return 2;
    }
    if (strcmp(argv[2], "init") == 0) {
        return pkg_init(out, err, argc >= 4 ? argv[3] : NULL);
    }
    if (strcmp(argv[2], "add") == 0) {
        return pkg_add(out, err, argc, argv);
    }
    if (strcmp(argv[2], "install") == 0 ||
        strcmp(argv[2], "vendor") == 0 ||
        strcmp(argv[2], "update") == 0) {
        return pkg_install(out, err);
    }
    fprintf(err, "freya pkg: unknown subcommand '%s'\n", argv[2]);
    return 2;
}
