#define _POSIX_C_SOURCE 200809L
#include "freya/loader.h"
#include "freya/tools.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define popen _popen
#define pclose _pclose
#endif

/* freya doctor: check this install's standard library
   resolution and the C++ build toolchains on this
   machine before a build needs them. A std-less install
   fails doctor: reporting toolchains ready while every
   import of std::fs would fail is a false verdict. Each tool the
   backends can select is probed with its version command;
   the report names the tool, the first version line it
   printed, and a verdict. A missing C++ compiler or a
   CMake older than the generated projects require is a
   failure with the fix named; Bazel is optional because
   only the Bazel backend needs it. Nothing is selected
   from the environment here either: the probed names are
   the same explicit defaults the build commands use. */

typedef struct {
    const char *role;
    const char *program;
    const char *args;
    int required;
    int min_major; /* 0: no minimum */
    int min_minor;
    const char *fix;
} Probe;

#if defined(_WIN32)
static const Probe PROBES[] = {
    {"C++ compiler (native backend, MSVC)", "cl", "",
     1, 0, 0,
     "install Visual Studio Build Tools and run from a "
     "Developer Command Prompt, or pass --cxx/--toolchain"},
    {"archiver (native backend, MSVC)", "lib", "",
     1, 0, 0, "install Visual Studio Build Tools"},
    {"CMake (cmake backend)", "cmake", "--version",
     1, 3, 20, "install CMake 3.20 or newer"},
    {"Bazel (bazel backend, optional)", "bazel", "--version",
     0, 0, 0, "install Bazel or use the cmake/native backend"},
};
#else
static const Probe PROBES[] = {
    {"C++ compiler (native backend)", "c++", "--version",
     1, 0, 0,
     "install a C++20 compiler (GCC or Clang) or pass --cxx"},
    {"archiver (native backend)", "ar", "--version",
     1, 0, 0, "install binutils or pass --ar"},
    {"CMake (cmake backend)", "cmake", "--version",
     1, 3, 20, "install CMake 3.20 or newer"},
    {"Bazel (bazel backend, optional)", "bazel", "--version",
     0, 0, 0, "install Bazel or use the cmake/native backend"},
};
#endif

/* First "major.minor" version number in text, or -1. */
static int parse_version(const char *text, int *major,
                         int *minor) {
    const char *p = text;
    while (*p != '\0') {
        if (isdigit((unsigned char)*p)) {
            char *end = NULL;
            long a = strtol(p, &end, 10);
            if (end != NULL && *end == '.' &&
                isdigit((unsigned char)end[1])) {
                *major = (int)a;
                *minor = (int)strtol(end + 1, NULL, 10);
                return 0;
            }
            p = end != NULL && end > p ? end : p + 1;
        } else {
            p++;
        }
    }
    return -1;
}

static int probe_one(const Probe *probe, FILE *out) {
    char command[256];
    char line[512];
    FILE *pipe;
    int major = 0;
    int minor = 0;
    snprintf(command, sizeof command, "%s %s 2>&1",
             probe->program, probe->args);
    pipe = popen(command, "r");
    line[0] = '\0';
    if (pipe != NULL) {
        if (fgets(line, sizeof line, pipe) == NULL) {
            line[0] = '\0';
        }
        pclose(pipe);
    }
    line[strcspn(line, "\r\n")] = '\0';
    if (line[0] == '\0' ||
        strstr(line, "not found") != NULL ||
        strstr(line, "not recognized") != NULL) {
        fprintf(out, "%s: %s not found%s; %s\n", probe->role,
                probe->program,
                probe->required ? " (required)" : " (optional)",
                probe->fix);
        return probe->required ? 1 : 0;
    }
    if (probe->min_major > 0 &&
        parse_version(line, &major, &minor) == 0 &&
        (major < probe->min_major ||
         (major == probe->min_major &&
          minor < probe->min_minor))) {
        fprintf(out, "%s: %s is %d.%d, need %d.%d or newer; "
                     "%s\n",
                probe->role, probe->program, major, minor,
                probe->min_major, probe->min_minor,
                probe->fix);
        return 1;
    }
    fprintf(out, "%s: ok (%s)\n", probe->role, line);
    return 0;
}

int freya_doctor_command(int argc, char **argv, FILE *out,
                         FILE *err) {
    size_t i;
    int failures = 0;
    if (argc != 2) {
        fprintf(err,
                "freya doctor: error[E1902]: unexpected "
                "argument '%s'; 'doctor' takes no "
                "arguments\n",
                argc > 2 ? argv[2] : "");
        fprintf(err, "usage: freya doctor\n");
        return 2;
    }
    {
        char root[4096];
        size_t searched = 0;
        if (freya_std_library_probe(root, sizeof root,
                                    &searched)) {
            fprintf(out, "standard library: ok (%s)\n", root);
        } else {
            fprintf(out,
                    "standard library: not found (searched "
                    "%zu roots); reinstall Freya or set "
                    "FREYA_STD to the directory containing "
                    "the standard library modules\n",
                    searched);
            failures++;
        }
    }
    for (i = 0; i < sizeof PROBES / sizeof PROBES[0]; i++) {
        failures += probe_one(&PROBES[i], out);
    }
    if (failures > 0) {
        fprintf(out, "doctor: %d required check(s) failed\n",
                failures);
        return 1;
    }
    fprintf(out, "doctor: toolchains ready\n");
    return 0;
}
