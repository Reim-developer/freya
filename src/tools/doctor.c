#define _POSIX_C_SOURCE 200809L
#include "freya/loader.h"
#include "freya/package_store.h"
#include "freya/tools.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* MSVC sys/stat.h may lack the S_IS* pair; its
   _S_IFMT/_S_IF* form is the same test. */
#if !defined(S_ISDIR) && defined(_S_IFMT)
#define S_ISDIR(mode) (((mode) & _S_IFMT) == _S_IFDIR)
#endif
#if !defined(S_ISREG) && defined(_S_IFMT)
#define S_ISREG(mode) (((mode) & _S_IFMT) == _S_IFREG)
#endif

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <unistd.h>
#endif

/* freya doctor: report this install's resolved paths and
   check its standard library resolution. A std-less
   install fails doctor: reporting ready while every
   import of std::fs would fail is a false verdict. An
   explicit FREYA_STD that does not hold the library
   fails the same way, naming the value: no other
   location is searched behind an explicit override.
   The package store, the registry, and the freya-lsp
   binary beside this executable are printed as resolved,
   with their state, so a misconfigured path is visible
   in the report instead of surfacing at first use; only
   the standard library gates the exit status, because
   the store is created on first install, the registry
   is optional, and 'freya lsp' runs the same server in
   this binary when no standalone freya-lsp sits beside
   it. Freya programs run on the VM and JIT, so no
   external toolchain is probed. */

/* A path as the report may show it: control characters
   become '?', so a hostile environment value cannot
   forge extra report lines such as a fake ready line. */
static void print_path(FILE *out, const char *path) {
    const unsigned char *cursor =
        (const unsigned char *)path;
    while (*cursor != '\0') {
        unsigned char c = *cursor++;
        fputc(c < 0x20 || c == 0x7f ? '?' : c, out);
    }
}

/* 1 when path is a directory, 0 when it does not exist,
   -1 when it exists but is not a directory. */
static int directory_state(const char *path) {
#if defined(_WIN32)
    DWORD attrs = GetFileAttributesA(path);
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        return 0;
    }
    return (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 ? 1 : -1;
#else
    struct stat info;
    if (stat(path, &info) != 0) {
        return 0;
    }
    return S_ISDIR(info.st_mode) ? 1 : -1;
#endif
}

static const char *directory_state_note(int state,
                                        const char *missing) {
    if (state > 0) {
        return "exists";
    }
    return state < 0 ? "exists but is not a directory"
                     : missing;
}

static void print_package_store(FILE *out) {
    char root[4096];
    const char *override = getenv("FREYA_PACKAGES");
    const char *source =
        override != NULL && override[0] != '\0'
            ? "from FREYA_PACKAGES"
            : "default location";
    if (!freya_package_store_root(root, sizeof root)) {
        fprintf(out,
                "package store: not resolved (no per-user "
                "location can be determined; set "
                "FREYA_PACKAGES to the store directory)\n");
        return;
    }
    fprintf(out, "package store: ");
    print_path(out, root);
    fprintf(out, " (%s; %s)\n", source,
            directory_state_note(directory_state(root),
                                 "does not exist yet"));
}

static void print_registry(FILE *out) {
    const char *registry = getenv("FREYA_REGISTRY");
    if (registry == NULL || registry[0] == '\0') {
        fprintf(out,
                "registry: not set (FREYA_REGISTRY %s; "
                "registry dependencies cannot resolve)\n",
                registry == NULL
                    ? "is unset"
                    : "is empty and was treated as unset");
        return;
    }
    fprintf(out, "registry: ");
    print_path(out, registry);
    fprintf(out, " (from FREYA_REGISTRY; %s)\n",
            directory_state_note(directory_state(registry),
                                 "does not exist"));
}

/* Whether candidate is a spawnable regular file: the
   same test the editor extension applies before it
   launches a server binary. */
static int is_executable_file(const char *candidate) {
#if defined(_WIN32)
    DWORD attrs = GetFileAttributesA(candidate);
    return attrs != INVALID_FILE_ATTRIBUTES &&
           (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
#else
    struct stat info;
    return stat(candidate, &info) == 0 &&
           S_ISREG(info.st_mode) &&
           access(candidate, X_OK) == 0;
#endif
}

static void print_language_server(FILE *out) {
    char dir[4096];
    char candidate[4096];
    int wrote;
#if defined(_WIN32)
    const char *server_name = "freya-lsp.exe";
#else
    const char *server_name = "freya-lsp";
#endif
    if (!freya_executable_directory(dir, sizeof dir)) {
        fprintf(out,
                "language server: not resolved (the "
                "executable directory cannot be "
                "determined; 'freya lsp' runs the same "
                "server in this binary)\n");
        return;
    }
    wrote = snprintf(candidate, sizeof candidate, "%s/%s",
                     dir, server_name);
    if (wrote >= 0 && (size_t)wrote < sizeof candidate &&
        is_executable_file(candidate)) {
        fprintf(out, "language server: ");
        print_path(out, candidate);
        fprintf(out, " (beside this executable)\n");
        return;
    }
    fprintf(out,
            "language server: not found beside this "
            "executable (");
    print_path(out, dir);
    fprintf(out,
            "); 'freya lsp' runs the same server in "
            "this binary\n");
}

int freya_doctor_command(int argc, char **argv, FILE *out,
                         FILE *err) {
    FreyaStdProbe probe;
    int ready;
    if (argc != 2) {
        fprintf(err,
                "freya doctor: error[E1902]: unexpected "
                "argument '%s'; 'doctor' takes no "
                "arguments\n",
                argc > 2 ? argv[2] : "");
        fprintf(err, "usage: freya doctor\n");
        return 2;
    }
    ready = freya_std_library_probe_ex(&probe);
    if (ready) {
        fprintf(out, "standard library: ok (");
        print_path(out, probe.root);
        fprintf(out, "%s)\n",
                probe.explicit_env ? ", from FREYA_STD" : "");
    } else if (probe.explicit_env &&
               !probe.explicit_root_is_directory) {
        fprintf(out,
                "standard library: invalid FREYA_STD '");
        print_path(out, probe.root);
        fprintf(out,
                "' is not a standard library directory; "
                "no other location was searched. Set "
                "FREYA_STD to the directory containing "
                "the standard library modules, or unset "
                "it to use the installed library\n");
    } else if (probe.explicit_env) {
        fprintf(out,
                "standard library: not found in FREYA_STD "
                "'");
        print_path(out, probe.root);
        fprintf(out,
                "' (the sentinel module fs.frey is "
                "missing there); no other location was "
                "searched. Set FREYA_STD to the directory "
                "containing the standard library modules, "
                "or unset it to use the installed "
                "library\n");
    } else {
        fprintf(out,
                "standard library: not found (searched "
                "%zu roots); reinstall Freya or set "
                "FREYA_STD to the directory containing "
                "the standard library modules\n",
                probe.searched_count);
    }
    print_package_store(out);
    print_registry(out);
    print_language_server(out);
    if (ready) {
        fprintf(out, "doctor: ready\n");
        return 0;
    }
    fprintf(out, "doctor: 1 required check(s) failed\n");
    return 1;
}
