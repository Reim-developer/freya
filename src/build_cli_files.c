#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <direct.h>
#include <io.h>
#include <process.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "cli_internal.h"
#include "freya/build_file.h"
#include "freya/build_graph.h"
#include "freya/cpp_codegen.h"

/* The freya build command, in two explicit forms.
 *
 * The build.frey form (freya build [target]) analyzes the
 * declared graph in the sandbox and builds it with the
 * selected backend: CMake and Bazel render the merged
 * intermediate graph and run only under --configure or
 * --build; the native backend executes the action graph
 * with the Freya executor. The C++ form
 * (freya build --target cpp <file.frey>) generates one
 * entry module's project, or executes it natively when
 * the native backend is selected without --generate-only.
 * Backend, profile, output, toolchain, and jobs are all
 * explicit options; nothing is inferred from the
 * environment. */

#include "build_cli_internal.h"

char *freya_build_cli_default_cpp_output(const char *path) {
    size_t length = strlen(path);
    char *output;
    if (length > 5 && strcmp(path + length - 5, ".frey") == 0) {
        /* ".frey" (5) becomes ".cpp" (4) plus the NUL: the
           allocation is the full path length. */
        output = (char *)malloc(length);
        if (output == NULL) return NULL;
        memcpy(output, path, length - 5);
        memcpy(output + length - 5, ".cpp", 5);
        return output;
    }
    output = (char *)malloc(length + 5);
    if (output == NULL) return NULL;
    memcpy(output, path, length);
    memcpy(output + length, ".cpp", 5);
    return output;
}

/* The support archive path beside a generated file: the
   output directory (when the output path names one) plus the
   platform archive file name. A generated program that
   reaches std/crypto hashes, std/tcp, or std/https links
   this sibling archive; no distribution path is involved. */
char *freya_build_cli_support_bundle_path(const char *output_path) {
    const char *filename = freya_cpp_support_bundle_filename();
    const char *slash = strrchr(output_path, '/');
    const char *backslash = strrchr(output_path, '\\');
    const char *separator = slash;
    char *path;
    size_t directory_length;
    if (backslash != NULL &&
        (separator == NULL || backslash > separator)) {
        separator = backslash;
    }
    directory_length =
        separator == NULL
            ? 0
            : (size_t)(separator - output_path) + 1;
    path = (char *)malloc(directory_length + strlen(filename) +
                          1);
    if (path == NULL) return NULL;
    memcpy(path, output_path, directory_length);
    memcpy(path + directory_length, filename,
           strlen(filename) + 1);
    return path;
}

/* Path equality for the output/archive collision check.
   Windows file names are case-insensitive, so the comparison
   is too; elsewhere it is exact. */
int freya_build_cli_same_path(const char *left, const char *right) {
#if defined(_WIN32)
    return _stricmp(left, right) == 0;
#else
    return strcmp(left, right) == 0;
#endif
}

int freya_build_cli_write_text_file(const char *path, const char *text) {
    FILE *out = fopen(path, "wb");
    size_t length = strlen(text);
    if (out == NULL) return 0;
    if (fwrite(text, 1, length, out) != length) {
        fclose(out);
        return 0;
    }
    return fclose(out) == 0;
}

FreyaBuildCliStamp freya_build_cli_capture_generated_stamp(
    const char *path) {
    FreyaBuildCliStamp stamp;
    stamp.present = 0;
    stamp.seconds = 0;
    stamp.nanoseconds = 0;
#if defined(_WIN32)
    {
        HANDLE handle = CreateFileA(
            path, FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE |
                FILE_SHARE_DELETE,
            NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        FILETIME written;
        ULARGE_INTEGER value;
        if (handle == INVALID_HANDLE_VALUE) return stamp;
        if (GetFileTime(handle, NULL, NULL, &written)) {
            value.LowPart = written.dwLowDateTime;
            value.HighPart = written.dwHighDateTime;
            /* FILETIME counts 100-nanosecond intervals
               since 1601; convert to Unix seconds. */
            stamp.seconds =
                (long long)(value.QuadPart / 10000000ULL) -
                11644473600LL;
            stamp.nanoseconds =
                (long)(value.QuadPart % 10000000ULL) * 100L;
            stamp.present = 1;
        }
        CloseHandle(handle);
    }
#else
    {
        struct stat info;
        if (stat(path, &info) == 0) {
            /* Whole seconds: generated stamps are whole
               seconds, and the sub-second stat fields are
               not portable across POSIX platforms. */
            stamp.seconds = (long long)info.st_mtime;
            stamp.present = 1;
        }
    }
#endif
    return stamp;
}

/* Stamps a just-written generated file at the next whole
   second, or at its previous stamp when that is later:
   a changed file's timestamp never moves backwards, so it
   cannot compare older than artifacts built from its
   previous content after an earlier future stamp or a
   clock step. Build tools that compare timestamps at
   second granularity (the macOS make) otherwise see a file
   regenerated in the same second as the object and
   executable built from its previous content as unchanged.
   The stamp is newer than every artifact built before this
   generation, so the recompile triggers; the relink
   triggers because the generated link and archive rules
   depend on the generated sources themselves (see the
   CMake renderer), not only on the recompiled object,
   which can finish in the previous executable's second.
   Unchanged files are never stamped: a no-op regeneration
   leaves every timestamp untouched. */
int freya_build_cli_stamp_generated_file(const char *path,
                                FreyaBuildCliStamp previous) {
    long long seconds;
    long nanoseconds = 0;
#if defined(_WIN32)
    FILETIME now;
    ULARGE_INTEGER value;
    HANDLE handle;
    BOOL ok;
    GetSystemTimeAsFileTime(&now);
    value.LowPart = now.dwLowDateTime;
    value.HighPart = now.dwHighDateTime;
    seconds = (long long)(value.QuadPart / 10000000ULL) -
              11644473600LL + 1;
    if (previous.present &&
        (previous.seconds > seconds ||
         (previous.seconds == seconds &&
          previous.nanoseconds > 0))) {
        seconds = previous.seconds;
        nanoseconds = previous.nanoseconds;
    }
    value.QuadPart =
        (unsigned long long)(seconds + 11644473600LL) *
            10000000ULL +
        (unsigned long long)(nanoseconds / 100);
    now.dwLowDateTime = value.LowPart;
    now.dwHighDateTime = value.HighPart;
    handle = CreateFileA(path, FILE_WRITE_ATTRIBUTES,
                         FILE_SHARE_READ | FILE_SHARE_WRITE |
                             FILE_SHARE_DELETE,
                         NULL, OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL, NULL);
    if (handle == INVALID_HANDLE_VALUE) return 0;
    ok = SetFileTime(handle, NULL, NULL, &now);
    CloseHandle(handle);
    return ok != 0;
#else
    struct timespec times[2];
    if (clock_gettime(CLOCK_REALTIME, &times[0]) != 0) {
        return 0;
    }
    seconds = (long long)times[0].tv_sec + 1;
    if (previous.present &&
        (previous.seconds > seconds ||
         (previous.seconds == seconds &&
          previous.nanoseconds > 0))) {
        seconds = previous.seconds;
        nanoseconds = previous.nanoseconds;
    }
    times[1].tv_sec = (time_t)seconds;
    times[1].tv_nsec = nanoseconds;
    return utimensat(AT_FDCWD, path, times, 0) == 0;
#endif
}

/* Writes text only when the file content differs, so
   regenerating a project after touching one module leaves
   every other file's timestamp untouched and the build
   system recompiles only that module's translation unit.
   Returns 1 on success (written or already identical). */
int freya_build_cli_write_text_file_if_changed(const char *path,
                                      const char *text) {
    size_t length = strlen(text);
    FreyaBuildCliStamp previous = freya_build_cli_capture_generated_stamp(path);
    FILE *in = fopen(path, "rb");
    if (in != NULL) {
        char *existing = (char *)malloc(length + 1);
        size_t read;
        int identical = 0;
        if (existing != NULL) {
            read = fread(existing, 1, length + 1, in);
            identical = read == length &&
                        memcmp(existing, text, length) == 0;
            free(existing);
        }
        fclose(in);
        if (identical) return 1;
    }
    return freya_build_cli_write_text_file(path, text) &&
           freya_build_cli_stamp_generated_file(path, previous);
}

/* The support archive, written only when its bytes differ,
   for the same incremental reason as the text files. */
int freya_build_cli_write_support_bundle_if_changed(const char *path) {
    FreyaBuildCliStamp previous = freya_build_cli_capture_generated_stamp(path);
    size_t length = freya_cpp_support_bundle_length();
    unsigned char *bytes =
        (unsigned char *)malloc(length == 0 ? 1 : length);
    FILE *in;
    int identical = 0;
    if (bytes == NULL) return 0;
    if (!freya_cpp_support_bundle_copy(bytes, length)) {
        free(bytes);
        return 0;
    }
    in = fopen(path, "rb");
    if (in != NULL) {
        unsigned char *existing =
            (unsigned char *)malloc(length + 1);
        if (existing != NULL) {
            size_t read = fread(existing, 1, length + 1, in);
            identical = read == length &&
                        memcmp(existing, bytes, length) == 0;
            free(existing);
        }
        fclose(in);
    }
    free(bytes);
    if (identical) return 1;
    return freya_cpp_support_bundle_write(path) &&
           freya_build_cli_stamp_generated_file(path, previous);
}

/* The default project directory: "<stem>-cpp" beside the
   entry file. */
char *freya_build_cli_default_project_dir(const char *path) {
    const char *slash = strrchr(path, '/');
    const char *backslash = strrchr(path, '\\');
    const char *separator = slash;
    const char *base;
    size_t stem_length;
    char *dir;
    if (backslash != NULL &&
        (separator == NULL || backslash > separator)) {
        separator = backslash;
    }
    base = separator == NULL ? path : separator + 1;
    stem_length = strlen(base);
    if (stem_length > 5 &&
        strcmp(base + stem_length - 5, ".frey") == 0) {
        stem_length -= 5;
    }
    dir = (char *)malloc((size_t)(base - path) + stem_length +
                         5);
    if (dir == NULL) return NULL;
    memcpy(dir, path, (size_t)(base - path));
    memcpy(dir + (base - path), base, stem_length);
    memcpy(dir + (base - path) + stem_length, "-cpp", 5);
    return dir;
}

/* Runs one external command with an explicit argv, no
   shell, inheriting the terminal. Returns its exit status,
   or 2 when it cannot start. Only ever called for the
   explicit --configure and --build flags: generating a
   project never runs a build system implicitly. */
int freya_build_cli_run_external(char *const argv[]) {
    fflush(stdout);
#if defined(_WIN32)
    intptr_t status = _spawnvp(_P_WAIT, argv[0],
                               (const char *const *)argv);
    if (status == -1) {
        fprintf(stderr, "freya: error[E1105]: cannot run '%s'\n", argv[0]);
        return 2;
    }
    return (int)status;
#else
    pid_t pid = fork();
    int status;
    if (pid < 0) {
        fprintf(stderr, "freya: error[E1105]: cannot run '%s'\n", argv[0]);
        return 2;
    }
    if (pid == 0) {
        execvp(argv[0], argv);
        _exit(127);
    }
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return 2;
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return 2;
#endif
}

/* freya_build_cli_run_external in one working directory (the generated
   Bazel workspace). Restores the caller's directory. */
int freya_build_cli_run_external_in(char *const argv[],
                           const char *directory) {
    char cwd[4096];
    int status;
#if defined(_WIN32)
    if (_getcwd(cwd, sizeof cwd) == NULL ||
        _chdir(directory) != 0) {
        fprintf(stderr, "freya: error[E1105]: cannot enter '%s'\n", directory);
        return 2;
    }
    status = freya_build_cli_run_external(argv);
    if (_chdir(cwd) != 0) return 2;
#else
    if (getcwd(cwd, sizeof cwd) == NULL ||
        chdir(directory) != 0) {
        fprintf(stderr, "freya: error[E1105]: cannot enter '%s'\n", directory);
        return 2;
    }
    status = freya_build_cli_run_external(argv);
    if (chdir(cwd) != 0) return 2;
#endif
    return status;
}

/* Lexical absolute path for relative-prefix computation:
   joins the working directory and cancels "." and ".."
   components without touching the filesystem. */
char *freya_build_cli_absolute_path(const char *path) {
    char cwd[4096];
    char *joined;
    char *copy;
    char *parts[512];
    size_t count = 0;
    char *cursor;
    char *result;
    size_t length = 2;
    size_t i;
    int windows_drive = 0;
    if (path[0] == '/' || path[0] == '\\' ||
        (path[0] != '\0' && path[1] == ':')) {
        joined = freya_build_cli_copy_cli_string(path);
    } else {
#if defined(_WIN32)
        if (_getcwd(cwd, sizeof cwd) == NULL) {
            return freya_build_cli_copy_cli_string(path);
        }
#else
        if (getcwd(cwd, sizeof cwd) == NULL) {
            return freya_build_cli_copy_cli_string(path);
        }
#endif
        joined = freya_build_join_path(cwd, path);
        if (joined == NULL) {
            fputs("freya: error[E1008]: out of memory\n", stderr);
            exit(2);
        }
    }
    copy = joined;
    if (copy[0] != '\0' && copy[1] == ':') {
        windows_drive = 1;
        cursor = copy + 2;
    } else {
        cursor = copy;
    }
    while (*cursor != '\0' && count < 512) {
        char *slash = cursor;
        while (*slash != '\0' && *slash != '/' &&
               *slash != '\\') {
            slash++;
        }
        if (slash > cursor) {
            size_t part_length = (size_t)(slash - cursor);
            if (part_length == 1 && cursor[0] == '.') {
                /* Drop. */
            } else if (part_length == 2 && cursor[0] == '.' &&
                       cursor[1] == '.') {
                if (count > 0) count--;
            } else {
                parts[count++] =
                    freya_build_cli_copy_cli_range(cursor, part_length);
            }
        }
        cursor = *slash == '\0' ? slash : slash + 1;
    }
    for (i = 0; i < count; i++) length += strlen(parts[i]) + 1;
    result = (char *)malloc(length + 3);
    if (result == NULL) {
        fputs("freya: error[E1008]: out of memory\n", stderr);
        exit(2);
    }
    result[0] = '\0';
    if (windows_drive) {
        result[0] = copy[0];
        result[1] = ':';
        result[2] = '\0';
    }
    for (i = 0; i < count; i++) {
        strcat(result, "/");
        strcat(result, parts[i]);
        free(parts[i]);
    }
    if (result[0] == '\0') strcpy(result, "/");
    free(joined);
    return result;
}

