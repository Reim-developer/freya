#ifndef FREYA_REGRESSION_CPP_PROGRAM_H
#define FREYA_REGRESSION_CPP_PROGRAM_H

/* Shared harness for regressions that must observe the
   generated C++ program itself: generate from source, compile
   with the system C++ compiler (CXX honored, MSVC located
   through vswhere on Windows, as regression 061 and the
   differential suite do), run it, and capture stdout and
   stderr. A POSIX run is bounded by timeout when available,
   so a safepoint deadlock fails instead of hanging the
   suite. Include after unity.h. */

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <direct.h>
#include <windows.h>
#else
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "freya/cpp_codegen.h"
#include "../test_util.h"

static inline char *cpp_regression_generate(const char *source) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaProgram program;
    char *generated = NULL;
    freya_diag_init(&diags);
    freya_comptime_register();
    memset(&program, 0, sizeof program);
    if (freya_load_program_source(arena, "test.frey", source,
                                  strlen(source), &program,
                                  &diags) != 0) {
        /* Diagnostics recorded; checks below report them. */
    }
    if (!freya_diag_has_errors(&diags)) {
        freya_check(arena, &program, &diags);
    }
    TEST_ASSERT_FALSE_MESSAGE(freya_diag_has_errors(&diags),
                              "test program must type-check");
    generated = freya_generate_cpp(arena, &program, "test.frey",
                                   &diags);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        generated, "test program must generate C++");
    freya_arena_free(arena);
    return generated;
}

static inline void cpp_regression_write(const char *dir,
                                 const char *name,
                                 const char *text) {
    char path[512];
    FILE *file;
    snprintf(path, sizeof path, "%s/%s", dir, name);
    file = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(file);
    fputs(text, file);
    fclose(file);
}

static inline char *cpp_regression_read(const char *dir,
                                 const char *name) {
    char path[512];
    FILE *file;
    long size;
    char *text;
    snprintf(path, sizeof path, "%s/%s", dir, name);
    file = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL(file);
    fseek(file, 0, SEEK_END);
    size = ftell(file);
    rewind(file);
    text = (char *)malloc((size_t)size + 1);
    TEST_ASSERT_NOT_NULL(text);
    TEST_ASSERT_EQUAL_INT(
        (int)size, (int)fread(text, 1, (size_t)size, file));
    text[size] = '\0';
    fclose(file);
    return text;
}

/* Compiles generated (plus an optional second translation
   unit) and runs it. With link_support, the bundled support
   archive is written beside generated.cpp through the
   codegen API and named in the compile command exactly as
   the generated header documents - sibling archive and
   platform libraries only, no distribution path. Returns 0
   on a clean exit, nonzero otherwise; *out and *err own the
   captured streams. */
static inline int cpp_regression_build_run_impl(
    const char *tag, const char *generated,
    const char *extra_cpp, int link_support, char **out,
    char **err) {
    char dir[256];
    char command[4096];
    const char *compiler = getenv("CXX");
    long pid;
    int status;
#if defined(_WIN32)
    pid = (long)GetCurrentProcessId();
#else
    pid = (long)getpid();
#endif
    snprintf(dir, sizeof dir, "freya-regression-%s-%ld-%ld",
             tag, pid, (long)time(NULL));
#if defined(_WIN32)
    TEST_ASSERT_EQUAL_INT(0, _mkdir(dir));
#else
    TEST_ASSERT_EQUAL_INT(0, mkdir(dir, 0700));
#endif
    cpp_regression_write(dir, "generated.cpp", generated);
    if (link_support) {
        char bundle_path[512];
        snprintf(bundle_path, sizeof bundle_path, "%s/%s", dir,
                 freya_cpp_support_bundle_filename());
        TEST_ASSERT_TRUE(
            freya_cpp_support_bundle_write(bundle_path));
    }
    if (extra_cpp != NULL) {
        cpp_regression_write(dir, "extra.cpp", extra_cpp);
    }
#if defined(_WIN32)
    if (compiler != NULL) {
        snprintf(command, sizeof command,
                 "%s /nologo /std:c++20 /EHsc /O2 %s"
                 "/Fe:%s/program.exe %s/generated.cpp %s%s "
                 "%s%s > %s/build.log 2>&1",
                 compiler, link_support ? "/MT " : "", dir, dir,
                 extra_cpp != NULL ? dir : "",
                 extra_cpp != NULL ? "/extra.cpp " : "",
                 link_support ? dir : "",
                 link_support
                     ? "/freya_cpp_support_bundle.lib "
                       "ws2_32.lib crypt32.lib bcrypt.lib"
                     : "",
                 dir);
    } else {
        const char *roots[2] = {getenv("ProgramFiles(x86)"),
                                getenv("ProgramFiles")};
        char install[1024] = "";
        int r;
        for (r = 0; r < 2 && install[0] == '\0'; r++) {
            char vswhere[1024];
            char probe[2048];
            FILE *file;
            if (roots[r] == NULL) continue;
            snprintf(vswhere, sizeof vswhere,
                     "%s\\Microsoft Visual Studio\\Installer\\"
                     "vswhere.exe",
                     roots[r]);
            file = fopen(vswhere, "rb");
            if (file == NULL) continue;
            fclose(file);
            snprintf(probe, sizeof probe,
                     "\"%s\" -latest -products * -requires "
                     "Microsoft.VisualStudio.Component.VC.Tools."
                     "x86.x64 -property installationPath "
                     "> %s/vswhere.txt 2>&1",
                     vswhere, dir);
            if (system(probe) != 0) continue;
            {
                char *text = cpp_regression_read(dir,
                                                 "vswhere.txt");
                size_t length = strlen(text);
                while (length > 0 &&
                       (text[length - 1] == '\n' ||
                        text[length - 1] == '\r')) {
                    text[--length] = '\0';
                }
                snprintf(install, sizeof install, "%s", text);
                free(text);
            }
        }
        TEST_ASSERT_NOT_EQUAL(0, install[0]);
        snprintf(command, sizeof command,
                 "cmd /c \"\"%s\\VC\\Auxiliary\\Build\\"
                 "vcvarsall.bat\" %s && cl /nologo /std:c++20 "
                 "/EHsc /O2 %s/Fe:%s/program.exe "
                 "%s/generated.cpp %s%s %s%s "
                 "> %s/build.log 2>&1\"",
                 install,
#if defined(_M_ARM64)
                 "arm64",
#else
                 "x64",
#endif
                 link_support ? "/MT " : "", dir, dir,
                 extra_cpp != NULL ? dir : "",
                 extra_cpp != NULL ? "/extra.cpp " : "",
                 link_support ? dir : "",
                 link_support
                     ? "/freya_cpp_support_bundle.lib "
                       "ws2_32.lib crypt32.lib bcrypt.lib"
                     : "",
                 dir);
    }
    status = system(command);
    if (status != 0) {
        *out = cpp_regression_read(dir, "build.log");
        *err = cpp_regression_read(dir, "build.log");
        return -1;
    }
    snprintf(command, sizeof command,
             "%s\\program.exe > %s/out.txt 2> %s/err.txt", dir,
             dir, dir);
    status = system(command);
#else
    if (compiler == NULL) compiler = "c++";
    snprintf(command, sizeof command,
             "%s -std=c++20 -O2 %s/generated.cpp %s%s %s%s "
             "-o %s/program -pthread -ldl > %s/build.log 2>&1",
             compiler, dir, extra_cpp != NULL ? dir : "",
             extra_cpp != NULL ? "/extra.cpp " : "",
             link_support ? dir : "",
             link_support
                 ? "/libfreya_cpp_support_bundle.a "
                 : "",
             dir, dir);
    status = system(command);
    if (status != 0) {
        *out = cpp_regression_read(dir, "build.log");
        *err = cpp_regression_read(dir, "build.log");
        return -1;
    }
    if (system("command -v timeout > /dev/null 2>&1") == 0) {
        snprintf(command, sizeof command,
                 "timeout 60 %s/program > %s/out.txt "
                 "2> %s/err.txt",
                 dir, dir, dir);
    } else {
        snprintf(command, sizeof command,
                 "%s/program > %s/out.txt 2> %s/err.txt", dir,
                 dir, dir);
    }
    status = system(command);
    if (WIFEXITED(status)) {
        status = WEXITSTATUS(status);
    }
#endif
    *out = cpp_regression_read(dir, "out.txt");
    *err = cpp_regression_read(dir, "err.txt");
    return status;
}

static inline int cpp_regression_build_run(const char *tag,
                                           const char *generated,
                                           const char *extra_cpp,
                                           char **out,
                                           char **err) {
    return cpp_regression_build_run_impl(tag, generated,
                                         extra_cpp, 0, out,
                                         err);
}

static inline int cpp_regression_build_run_support(
    const char *tag, const char *generated, char **out,
    char **err) {
    return cpp_regression_build_run_impl(tag, generated, NULL,
                                         1, out, err);
}

#endif
