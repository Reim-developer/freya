#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#include <stdint.h>
#elif defined(__FreeBSD__)
#include <sys/sysctl.h>
#include <sys/types.h>
#else
#include <limits.h>
#include <unistd.h>
#endif

#include "unity.h"
#include "freya/checker.h"
#include "freya/core.h"
#include "freya/loader.h"

/* Regression: the Windows MSI installs freya.exe and
   libfreya.dll in the install folder itself, with the
   standard library at share/freya/std beside them -- but
   std discovery only probed <exe-dir>/../share/freya/std
   (the distribution archive layout, exe in bin/), so every
   std import failed on an MSI install, including
   build.frey's FROM std IMPORT build, unless FREYA_STD was
   set by hand. An empty FREYA_STD (exported by shells and
   CI matrices to mean "no override") must likewise be
   treated as unset, never as an empty root.

   The layouts are simulated through the source overlay:
   the overlay claims a marker module at the exact
   candidate path each layout probes, so resolution only
   succeeds when the loader really searches that path.
   The marker name exists in no shipped std module, so a
   fallback to the real std/ tree cannot pass by accident.
   Runfiles variables are cleared for the duration so the
   Bazel test tree cannot mask the executable layouts, and
   restored afterwards. */

static char msi_build_path[4096];
static char deep_probe_path[4096];
static char exe_share_root[4096];

static const char *overlay_read(void *context, const char *path,
                                size_t *length_out) {
    const char *text = NULL;
    (void)context;
    if (strcmp(path, msi_build_path) == 0 ||
        strcmp(path, deep_probe_path) == 0) {
        text = "EXPORT FUNCTION marker095() RETURNS IMMUTABLE VALUE integer:\n"
        	"\tRETURN 95\n"
        	"END FUNCTION marker095\n";
    }
    if (text == NULL) {
        return NULL;
    }
    *length_out = strlen(text);
    return text;
}

static void set_env(const char *name, const char *value) {
#if defined(_WIN32)
    /* _putenv_s with an empty value deletes the variable:
       the CRT cannot hold FREYA_STD= itself, so on Windows
       this exercises the unset path. A parent process can
       still hand the CRT an empty entry in its environment
       block, which the loader treats as unset; POSIX
       setenv below covers the true-empty case. */
    _putenv_s(name, value == NULL ? "" : value);
#else
    if (value == NULL) {
        unsetenv(name);
    } else {
        setenv(name, value, 1);
    }
#endif
}

typedef struct {
    const char *name;
    char value[4096];
    int present;
} SavedEnv;

static void save_env(SavedEnv *saved, const char *name) {
    const char *value = getenv(name);
    saved->name = name;
    saved->present = value != NULL;
    snprintf(saved->value, sizeof saved->value, "%s",
             value == NULL ? "" : value);
}

static void restore_env(const SavedEnv *saved) {
    set_env(saved->name, saved->present ? saved->value : NULL);
}

/* Directory of the running test binary, normalized to '/'
   separators with no trailing slash, or 0 when the platform
   cannot report it. */
static int executable_dir(char *buffer, size_t capacity) {
    char raw[1024];
    char *slash;
    size_t i;
#if defined(_WIN32)
    DWORD length = GetModuleFileNameA(NULL, raw, sizeof raw);
    if (length == 0 || length >= sizeof raw) {
        return 0;
    }
#elif defined(__APPLE__)
    uint32_t size = sizeof raw;
    if (_NSGetExecutablePath(raw, &size) != 0) {
        return 0;
    }
#elif defined(__FreeBSD__)
    size_t size = sizeof raw;
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME, -1};
    if (sysctl(mib, 4, raw, &size, NULL, 0) != 0 || size == 0 ||
        size > sizeof raw) {
        return 0;
    }
    raw[sizeof raw - 1] = '\0';
#else
    ssize_t length = readlink("/proc/self/exe", raw, sizeof raw - 1);
    if (length < 0 || (size_t)length >= sizeof raw - 1) {
        return 0;
    }
    raw[length] = '\0';
#endif
    for (i = 0; raw[i] != '\0'; i++) {
        if (raw[i] == '\\') {
            raw[i] = '/';
        }
    }
    slash = strrchr(raw, '/');
    if (slash == NULL || slash == raw) {
        return 0;
    }
    *slash = '\0';
    if (strlen(raw) + 1 > capacity) {
        return 0;
    }
    memcpy(buffer, raw, strlen(raw) + 1);
    return 1;
}

/* Strips one trailing component in place; 0 at the root. */
static int strip_component(char *path) {
    char *slash = strrchr(path, '/');
    if (slash == NULL || slash == path) {
        return 0;
    }
    *slash = '\0';
    return 1;
}

static int load_and_check(const char *entry_source,
                          char *diag_out, size_t diag_capacity) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaProgram program;
    FreyaSourceOverlay overlay;
    int status;
    overlay.read = overlay_read;
    overlay.context = NULL;
    freya_diag_init(&diags);
    status = freya_load_program_source_overlay(
        arena, "main.frey", entry_source, strlen(entry_source),
        &overlay, &program, &diags);
    if (status == 0) {
        FreyaCheckOptions options;
        options.include_tests = 0;
        options.entry_tests_only = 0;
        options.require_main = 0;
        freya_check_with_options(arena, &program, &diags, options);
        status = freya_diag_has_errors(&diags) ? 1 : 0;
    }
    if (diag_out != NULL && diag_capacity > 0) {
        /* The full rendered diagnostic: headline, label,
           help, and note block. The searched roots live in
           the note now, not in the headline. */
        FILE *capture = tmpfile();
        diag_out[0] = '\0';
        if (capture != NULL) {
            long size;
            freya_diag_print(&diags, "main.frey", capture);
            fflush(capture);
            size = ftell(capture);
            rewind(capture);
            if (size > 0) {
                size_t want = (size_t)size < diag_capacity - 1
                                  ? (size_t)size
                                  : diag_capacity - 1;
                size_t got = fread(diag_out, 1, want, capture);
                diag_out[got] = '\0';
            }
            fclose(capture);
        }
    }
    freya_arena_free(arena);
    return status;
}

void test_regression_095_windows_std_discovery(void) {
    static const char *const cleared[] = {
        "FREYA_STD", "RUNFILES_DIR", "TEST_SRCDIR",
        "RUNFILES_MANIFEST_FILE",
    };
    SavedEnv saved[4];
    char exe_dir[1024];
    char ancestor[1024];
    char diag[8192];
    size_t i;
    int have_deep;
    /* A module name no shipped std file carries: under
       `bazel test` the real std/ tree sits beside the test
       binary and would shadow a std/build probe before the
       share layout is reached. Resolution is identical for
       every std/<name>, build included. */
    const char *uses_build =
        "FROM std IMPORT msiprobe AS probe\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(probe::marker095())\n"
        "END FUNCTION main\n";
    const char *uses_deep =
        "FROM std IMPORT deepprobe AS deep\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(deep::marker095())\n"
        "END FUNCTION main\n";
    const char *uses_missing =
        "FROM std IMPORT nosuch095 AS missing\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(0)\n"
        "END FUNCTION main\n";

    TEST_ASSERT_TRUE(executable_dir(exe_dir, sizeof exe_dir));
    /* The MSI layout: share/freya/std beside the exe. */
    snprintf(msi_build_path, sizeof msi_build_path,
             "%s/share/freya/std/msiprobe.frey", exe_dir);
    snprintf(exe_share_root, sizeof exe_share_root,
             "%s/share/freya/std", exe_dir);
    /* A deeper nesting: exe two levels below the install
       root (bin/<arch>/freya), share/ at the root. */
    snprintf(ancestor, sizeof ancestor, "%s", exe_dir);
    have_deep = strip_component(ancestor) &&
                strip_component(ancestor) && ancestor[0] != '\0' &&
                strchr(ancestor, '/') != NULL;
    if (have_deep) {
        snprintf(deep_probe_path, sizeof deep_probe_path,
                 "%s/share/freya/std/deepprobe.frey", ancestor);
    } else {
        deep_probe_path[0] = '\0';
    }

    for (i = 0; i < sizeof cleared / sizeof cleared[0]; i++) {
        save_env(&saved[i], cleared[i]);
        set_env(cleared[i], NULL);
    }
    /* Empty FREYA_STD means "no override", not an empty
       root that shadows the installed layout. */
    set_env("FREYA_STD", "");

    TEST_ASSERT_EQUAL_INT(
        0, load_and_check(uses_build, diag, sizeof diag));
    if (have_deep) {
        TEST_ASSERT_EQUAL_INT(
            0, load_and_check(uses_deep, diag, sizeof diag));
    }

    /* A missing module splits by what the search saw. With
       no std tree anywhere searched (the Windows manifest
       layout), the note names every root searched,
       including the MSI layout root, and the FREYA_STD
       state. With a std tree present (a source checkout),
       it is an unknown module: short headline, the root in
       the note, and no searched-root dump. Either way the
       headline is one short line, never the old kilobyte
       one-liner, and no build-cache hash leaks. */
    TEST_ASSERT_EQUAL_INT(
        1, load_and_check(uses_missing, diag, sizeof diag));
    {
        const char *newline = strchr(diag, '\n');
        TEST_ASSERT_NOT_NULL(newline);
        TEST_ASSERT_TRUE(newline - diag < 160);
        TEST_ASSERT_NULL(strstr(diag, "_bazel_root/") != NULL &&
                         strstr(diag, "_bazel_root/<...>") == NULL
                             ? diag
                             : NULL);
    }
    if (strstr(diag, "standard library not found while "
                     "importing") != NULL) {
        TEST_ASSERT_NOT_NULL(strstr(diag, "= note: searched for"));
        TEST_ASSERT_NOT_NULL(strstr(diag, exe_share_root));
        TEST_ASSERT_NOT_NULL(strstr(diag, "nosuch095.frey"));
#if defined(_WIN32)
        TEST_ASSERT_NOT_NULL(strstr(diag, "FREYA_STD is not set"));
#else
        TEST_ASSERT_NOT_NULL(strstr(
            diag, "FREYA_STD is empty and was treated as unset"));
#endif
    } else {
        TEST_ASSERT_NOT_NULL(strstr(
            diag, "module 'std::nosuch095' not found in the "
                  "standard library"));
        TEST_ASSERT_NOT_NULL(strstr(diag, "no such module in std"));
        TEST_ASSERT_NOT_NULL(
            strstr(diag, "= note: standard library root:"));
        TEST_ASSERT_NULL(strstr(diag, "searched for"));
    }

    for (i = 0; i < sizeof cleared / sizeof cleared[0]; i++) {
        restore_env(&saved[i]);
    }
}
