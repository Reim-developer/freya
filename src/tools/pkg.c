#define _POSIX_C_SOURCE 200809L
#include "freya/tools.h"

#include "tools/pkg_internal.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* Package manager.
 *
 * Manifest deps.frey, analyzed in the sandbox like
 * build.frey (see include/freya/deps_file.h):
 *   FROM std IMPORT deps
 *   PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest:
 *       d.package("app", version: "0.1.0")
 *       IMMUTABLE VALUE VARIABLE greeter: deps::Dependency = d.path("greeter", "../greeter")
 *       IMMUTABLE VALUE VARIABLE helper: deps::Dependency = d.git("helper",
 *           "https://example.com/helper.git", tag: "v1")
 *       IMMUTABLE VALUE VARIABLE json: deps::Dependency = d.registry("json", "^1.2.0")
 *
 *       RETURN d.manifest(ARRAY greeter, helper, json END)
 *   END FUNCTION manifest
 *
 * install resolves dependencies (transitively, highest
 * version satisfying every constraint), copies each package
 * into the FreyaPackages store at <store>/<name>@<version>/
 * (a consumer path dependency stays in place), and writes
 * freya.lock with the exact version, source, and tree hash
 * of each, one tab-separated name/version/source/hash line
 * per package. The lockfile is
 * generated data: a build requires it to cover every
 * dependency deps.frey declares. Registry dependencies
 * resolve against $FREYA_REGISTRY, a directory laid out as
 * <name>/<version>/ containing the package; the hosted
 * registry protocol is documented in the guide and mirrors
 * this layout over HTTPS.
 *
 * Directory copying and removal are native filesystem
 * walks (pkg_fs.c): a package path is never interpreted by
 * a shell. Git cloning shells out to the system git: the
 * ecosystem owns that wheel. */

/* Split by responsibility:
     pkg.c         project scaffolding, pkg add, dispatch
     pkg_resolve.c manifest loading, version resolution,
                   transitive store installation, the lockfile
     pkg_fs.c      the filesystem primitives both use */

/* The standard project shape freya new scaffolds, in the
   current directory (root ".") or in ./<name>:
   deps.frey declaring the package with no dependencies,
   build.frey declaring one freya_test target, its
   src/main.frey entry module (run with freya run), and
   the declared tests/<package>_test.frey test module (so
   freya test in the project runs from the first minute).
   Installed
   packages live in the FreyaPackages store outside the
   project, so no package directory is generated here. */
/* Generated Freya is written through the formatter, so a
   scaffold or a pkg add declaration is canonical at any
   package or dependency name length instead of wrapping
   by a template guess. Text the formatter rejects is
   written as generated: the install or build that follows
   reports the parse error in place. */
static int write_formatted(const char *path, const char *text) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    char *formatted;
    int ok;
    freya_diag_init(&diags);
    formatted = freya_format_source(arena, text, strlen(text),
                                    &diags);
    ok = freya_pkg_write_file(path,
                              formatted == NULL ? text
                                                : formatted);
    free(formatted);
    freya_arena_free(arena);
    return ok;
}

static int scaffold_project(FILE *out, FILE *err,
                            const char *root,
                            const char *package) {
    char text[4096];
    char deps_file[1200];
    char build_file[1200];
    char src_dir[1200];
    char main_file[1200];
    char tests_dir[1200];
    char test_file[1200];
    size_t i;
    if (package[0] == '\0') {
        fprintf(err, "freya: error[E1104]: package name must not be "
                     "empty\n");
        return 2;
    }
    for (i = 0; package[i] != '\0'; i++) {
        char c = package[i];
        int ok = (c >= 'a' && c <= 'z') ||
                 (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') || c == '-' || c == '_';
        if (!ok) {
            fprintf(err, "freya: error[E1104]: package name '%s' must use "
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
    snprintf(tests_dir, sizeof tests_dir, "%s/tests", root);
    snprintf(test_file, sizeof test_file, "%s/tests/%s_test.frey",
             root, package);
    if (freya_pkg_file_exists(deps_file) || freya_pkg_file_exists(build_file) ||
        freya_pkg_file_exists(main_file) ||
        freya_pkg_file_exists(test_file)) {
        fprintf(err, "freya: error[E1104]: deps.frey, build.frey, "
                     "src/main.frey, or tests/%s_test.frey "
                     "already exists in '%s'\n",
                package, root);
        return 1;
    }
    if (strcmp(root, ".") != 0 && !freya_pkg_make_dir(root)) {
        fprintf(err, "freya: error[E1105]: cannot create directory '%s'\n",
                root);
        return 1;
    }
    snprintf(text, sizeof text,
             "FROM std IMPORT deps\n"
             "\n"
             "PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest:\n"
             "\td.package(\"%s\", version: \"0.1.0\")\n"
             "\tRETURN d.manifest(ARRAY END)\n"
             "END FUNCTION manifest\n",
             package);
    if (!write_formatted(deps_file, text)) {
        fprintf(err, "freya: error[E1105]: cannot write %s\n", deps_file);
        return 1;
    }
    snprintf(text, sizeof text,
             "FROM std IMPORT build\n"
             "\n"
             "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
             "\tIMMUTABLE VALUE VARIABLE tests: build::Target =\n"
             "\t\tb.freya_test(\"%s-tests\", entry: \"tests/%s_test.frey\")\n"
             "\tRETURN b.graph(ARRAY tests END)\n"
             "END FUNCTION targets\n",
             package, package);
    if (!write_formatted(build_file, text)) {
        fprintf(err, "freya: error[E1105]: cannot write %s\n", build_file);
        return 1;
    }
    if (!freya_pkg_make_dir(src_dir) ||
        !write_formatted(main_file,
                    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                    "\tprint(\"hello, freya\")\n"
                    "END FUNCTION main\n")) {
        fprintf(err, "freya: error[E1105]: cannot write %s\n", main_file);
        return 1;
    }
    if (!freya_pkg_make_dir(tests_dir) ||
        !write_formatted(test_file,
                    "COMMENT\n"
                    "\tDESCRIPTION\n"
                    "\tNative tests for this project, declared in build.frey\n"
                    "\tas a freya_test target. Run them with: freya test\n"
                    "\tEND DESCRIPTION\n"
                    "END COMMENT\n"
                    "TEST \"arithmetic\":\n"
                    "\tassert_eq(1 + 1, 2)\n"
                    "END\n")) {
        fprintf(err, "freya: error[E1105]: cannot write %s\n",
                test_file);
        return 1;
    }
    fprintf(out,
            "created %s/deps.frey, %s/build.frey, "
            "%s/src/main.frey, and %s/tests/%s_test.frey\n",
            root, root, root, root, package);
    return 0;
}

/* freya new [name]: scaffold the standard project in the
   current directory as package "app", or in a new
   directory ./<name> named after the package. */
int freya_new_command(int argc, char **argv, FILE *out,
                      FILE *err) {
    struct stat info;
    if (argc == 2) {
        return scaffold_project(out, err, ".", "app");
    }
    if (argc != 3 || argv[2][0] == '\0' ||
        argv[2][0] == '-') {
        if (argc > 3) {
            fprintf(err,
                    "freya new: error[E1902]: unexpected "
                    "argument '%s'\n", argv[3]);
        } else if (argc == 3 && argv[2][0] == '-') {
            fprintf(err,
                    "freya new: error[E1902]: unknown "
                    "option '%s'\n", argv[2]);
        } else {
            fputs("freya new: error[E1902]: expected a "
                  "package name\n", err);
        }
        fprintf(err, "usage: freya new [name]\n");
        return 2;
    }
    if (stat(argv[2], &info) == 0) {
        fprintf(err, "freya new: error[E1102]: '%s' already exists\n",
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
    /* freya pkg add <name> [--path <dir> |
       --git <url> (--tag <tag> | --rev <rev> |
       --branch <branch>) [--subdir <dir>] |
       <constraint>] */
    FreyaDepsManifest manifest;
    char *text;
    char *updated;
    char declaration[2400];
    char ident[160];
    const char *method;
    const char *value;
    const char *tag = NULL;
    const char *rev = NULL;
    const char *branch = NULL;
    const char *subdir = NULL;
    char *manifest_call;
    char *list_close;
    size_t i;
    int status;
    if (argc < 4) {
        fputs("freya pkg add: error[E1902]: expected a "
              "package name\n", err);
        fprintf(err, "usage: freya pkg add <name> [--path "
                     "<dir> | --git <url> (--tag <tag> | "
                     "--rev <rev> | --branch <branch>) "
                     "[--subdir <dir>] | "
                     "<constraint>]\n");
        return 2;
    }
    if (!freya_pkg_require_deps_file(err) ||
        !freya_pkg_require_build_file(err)) {
        return 2;
    }
    status = freya_pkg_load_manifest(err, "deps.frey", &manifest);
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
                "freya pkg: error[E1104]: dependency name '%s' cannot be "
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
                    "freya pkg: error[E1104]: dependency '%s' is already "
                    "declared in deps.frey\n",
                    argv[3]);
            freya_deps_manifest_free(&manifest);
            return 1;
        }
    }
    freya_deps_manifest_free(&manifest);
    if (argc >= 5 && argv[4][0] == '-') {
        if ((strcmp(argv[4], "--path") == 0 ||
             strcmp(argv[4], "--git") == 0) && argc < 6) {
            fprintf(err,
                    "freya pkg add: error[E1902]: %s "
                    "expects a value\n", argv[4]);
            fprintf(err, "usage: freya pkg add <name> "
                         "[--path <dir> | --git <url> "
                         "(--tag <tag> | --rev <rev> | "
                         "--branch <branch>) "
                         "[--subdir <dir>] | "
                         "<constraint>]\n");
            return 2;
        }
        if (strcmp(argv[4], "--path") != 0 &&
            strcmp(argv[4], "--git") != 0) {
            fprintf(err,
                    "freya pkg add: error[E1902]: unknown "
                    "option '%s'\n", argv[4]);
            fprintf(err, "usage: freya pkg add <name> "
                         "[--path <dir> | --git <url> "
                         "(--tag <tag> | --rev <rev> | "
                         "--branch <branch>) "
                         "[--subdir <dir>] | "
                         "<constraint>]\n");
            return 2;
        }
    }
    if (argc >= 6 && strcmp(argv[4], "--path") == 0) {
        method = "path";
        value = argv[5];
        if (argc != 6) {
            fprintf(err,
                    "freya pkg add: error[E1902]: "
                    "unexpected argument '%s'\n", argv[6]);
            fprintf(err, "usage: freya pkg add <name> "
                         "--path <dir>\n");
            return 2;
        }
    } else if (argc >= 6 && strcmp(argv[4], "--git") == 0) {
        int at;
        method = "git";
        value = argv[5];
        for (at = 6; at < argc; at += 2) {
            if (at + 1 >= argc) {
                fprintf(err, "freya pkg: error[E1902]: "
                             "option '%s' declares no "
                             "value\n", argv[at]);
                return 2;
            }
            if (strcmp(argv[at], "--tag") == 0 &&
                tag == NULL && rev == NULL &&
                branch == NULL) {
                tag = argv[at + 1];
            } else if (strcmp(argv[at], "--rev") == 0 &&
                       rev == NULL && tag == NULL &&
                       branch == NULL) {
                rev = argv[at + 1];
            } else if (strcmp(argv[at], "--branch") == 0 &&
                       branch == NULL && tag == NULL &&
                       rev == NULL) {
                branch = argv[at + 1];
            } else if (strcmp(argv[at], "--subdir") == 0 &&
                       subdir == NULL) {
                subdir = argv[at + 1];
            } else {
                fprintf(err, "freya pkg: error[E1902]: "
                             "unknown or repeated git "
                             "option '%s'; write exactly "
                             "one of --tag, --rev, or "
                             "--branch, and --subdir "
                             "once\n",
                        argv[at]);
                return 2;
            }
        }
        if (tag == NULL && rev == NULL && branch == NULL) {
            fprintf(err, "freya pkg add: error[E1902]: "
                         "--git declares no revision; "
                         "name exactly one of --tag, "
                         "--rev, or --branch\n");
            fprintf(err, "usage: freya pkg add <name> "
                         "--git <url> (--tag <tag> | "
                         "--rev <rev> | --branch "
                         "<branch>) [--subdir <dir>]\n");
            return 2;
        }
    } else if (argc >= 5) {
        if (argc > 5) {
            fprintf(err,
                    "freya pkg add: error[E1902]: "
                    "unexpected argument '%s'\n", argv[5]);
            fprintf(err, "usage: freya pkg add <name> "
                         "[<constraint>]\n");
            return 2;
        }
        method = "registry";
        value = argv[4];
    } else {
        method = "registry";
        value = "*";
    }
    if (!writable_literal(argv[3]) ||
        !writable_literal(value) ||
        (tag != NULL && !writable_literal(tag)) ||
        (rev != NULL && !writable_literal(rev)) ||
        (branch != NULL && !writable_literal(branch)) ||
        (subdir != NULL && !writable_literal(subdir))) {
        fprintf(err, "freya pkg: error[E1104]: dependency name and source "
                     "must be non-empty and contain no "
                     "quotes, backslashes, or newlines\n");
        return 2;
    }
    {
        char options[1200] = "";
        if (tag != NULL) {
            snprintf(options + strlen(options),
                     sizeof options - strlen(options),
                     ", tag: \"%s\"", tag);
        }
        if (rev != NULL) {
            snprintf(options + strlen(options),
                     sizeof options - strlen(options),
                     ", rev: \"%s\"", rev);
        }
        if (branch != NULL) {
            snprintf(options + strlen(options),
                     sizeof options - strlen(options),
                     ", branch: \"%s\"", branch);
        }
        if (subdir != NULL) {
            snprintf(options + strlen(options),
                     sizeof options - strlen(options),
                     ", subdir: \"%s\"", subdir);
        }
        snprintf(declaration, sizeof declaration,
                 "IMMUTABLE VALUE VARIABLE %s: deps::Dependency = d.%s(\"%s\", \"%s\"%s)\n",
                 ident, method, argv[3], value, options);
    }
    text = freya_pkg_read_file("deps.frey");
    if (text == NULL) {
        freya_diag_cannot_read(err, "freya pkg", "deps.frey");
        return 2;
    }
    /* Record the declaration in the standard shape: a variable
       before the manifest return, listed in it. A deps
       file written another way is the developer's to
       edit; rewriting it would destroy the declaration
       logic the sandbox exists to allow. */
    manifest_call = strstr(text, "RETURN d.manifest(ARRAY");
    list_close = manifest_call == NULL
                     ? NULL
                     : strstr(manifest_call, " END)");
    if (manifest_call == NULL || list_close == NULL) {
        fprintf(err, "freya pkg: error[E1104]: deps.frey does not end in "
                     "the standard RETURN d.manifest(ARRAY ... END) "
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
            strncmp(manifest_call, "RETURN d.manifest(ARRAY END)",
                    28) == 0;
        size_t capacity = strlen(text) +
                          strlen(declaration) +
                          strlen(ident) + 8;
        updated = (char *)malloc(capacity);
        if (updated == NULL) {
            free(text);
            fprintf(err, "freya pkg: error[%s]: out of memory\n",
                    freya_diag_code_name(
                        FREYA_DIAG_RUNTIME_RESOURCE));
            return 1;
        }
        snprintf(updated, capacity, "%.*s%s\t%.*s%s%s",
                 (int)head, text, declaration, (int)list,
                 manifest_call, empty_list ? " " : ", ",
                 ident);
        strcat(updated, list_close);
    }
    if (!write_formatted("deps.frey", updated)) {
        fprintf(err, "freya pkg: error[E1104]: cannot write deps.frey\n");
        free(updated);
        free(text);
        return 1;
    }
    free(updated);
    /* The add is atomic from the project's side: the
       declaration is recorded so install can resolve it,
       but a failed install (a tag, rev, or branch that
       does not exist, an unreachable remote) restores deps.frey byte for byte
       instead of leaving a dependency the project cannot
       build against, and "added" is printed only once the
       dependency is actually installed and locked. */
    status = freya_pkg_install(out, err);
    if (status != 0) {
        if (!freya_pkg_write_file("deps.frey", text)) {
            fprintf(err,
                    "freya pkg: error[E1105]: install failed and "
                    "deps.frey could not be restored; remove the "
                    "'%s' declaration by hand\n",
                    argv[3]);
        }
        free(text);
        return status;
    }
    free(text);
    fprintf(out, "added %s\n", argv[3]);
    return 0;
}

typedef int (*PkgSubcommand)(int argc, char **argv, FILE *out,
                             FILE *err);

static int pkg_add_command(int argc, char **argv, FILE *out,
                           FILE *err) {
    return pkg_add(out, err, argc, argv);
}

static int pkg_install_command(int argc, char **argv, FILE *out,
                               FILE *err) {
    if (argc > 3) {
        fprintf(err,
                "freya pkg install: error[E1902]: "
                "unexpected argument '%s'\n", argv[3]);
        fprintf(err, "usage: freya pkg install\n");
        return 2;
    }
    return freya_pkg_install(out, err);
}

int freya_pkg_command(int argc, char **argv, FILE *out, FILE *err) {
    static const struct {
        const char *name;
        PkgSubcommand run;
    } subcommands[] = {
        {"add", pkg_add_command},
        {"install", pkg_install_command},
    };
    size_t i;
    if (argc < 3) {
        fputs("freya pkg: error[E1902]: expected a "
              "subcommand\n", err);
        fprintf(err, "usage: freya pkg "
                     "<add|install>\n");
        return 2;
    }
    if (strcmp(argv[2], "init") == 0) {
        fprintf(err, "freya pkg: error[E1902]: 'init' is removed; use "
                     "'freya new' to scaffold in the "
                     "current directory, or 'freya new "
                     "<name>' to scaffold in ./<name>\n");
        return 2;
    }
    for (i = 0; i < sizeof subcommands / sizeof subcommands[0];
         i++) {
        if (strcmp(argv[2], subcommands[i].name) == 0) {
            return subcommands[i].run(argc, argv, out, err);
        }
    }
    fprintf(err,
            "freya pkg: error[E1902]: unknown subcommand "
            "'%s'; supported subcommands are 'add' and "
            "'install'\n", argv[2]);
    fprintf(err, "usage: freya pkg <add|install>\n");
    return 2;
}
