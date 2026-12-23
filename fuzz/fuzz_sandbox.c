#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE 1
#endif

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <direct.h>
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "freya/build_file.h"
#include "freya/core.h"
#include "freya/deps_file.h"

/* Build and package sandbox fuzzing: hostile bytes as a
   build.frey and as a deps.frey, analyzed exactly as the
   CLI analyzes them -- declarative extraction inside the
   capability-free sandbox. A manifest is data a user may
   clone from a stranger, so escape attempts (imports of
   std/fs, loops, allocation bombs, malformed declarations)
   must refuse or terminate, never execute. Std discovery
   resolves through runfiles or ./std as in the CLI. */

static int write_file(const char *path, const uint8_t *data,
                      size_t size) {
    FILE *file = fopen(path, "wb");
    if (file == NULL) return 0;
    if (size > 0 && fwrite(data, 1, size, file) != size) {
        fclose(file);
        return 0;
    }
    return fclose(file) == 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    char directory[256];
    char build_path[512];
    char deps_path[512];
    FreyaArena *arena;
    FreyaDiagList diags;
#if defined(_WIN32)
    static unsigned counter = 0;
    snprintf(directory, sizeof directory,
             "freya-fuzz-sandbox-%lu-%u",
             (unsigned long)GetCurrentProcessId(), counter++);
    if (_mkdir(directory) != 0) return 0;
#else
    snprintf(directory, sizeof directory,
             "freya-fuzz-sandbox-XXXXXX");
    if (mkdtemp(directory) == NULL) return 0;
#endif
    snprintf(build_path, sizeof build_path, "%s/build.frey",
             directory);
    snprintf(deps_path, sizeof deps_path, "%s/deps.frey",
             directory);
    if (write_file(build_path, data, size)) {
        FreyaDeclaredGraph graph;
        arena = freya_arena_new();
        freya_diag_init(&diags);
        memset(&graph, 0, sizeof graph);
        freya_analyze_build_file(arena, build_path, &graph,
                                 &diags);
        freya_declared_graph_free(&graph);
        freya_arena_free(arena);
    }
    if (write_file(deps_path, data, size)) {
        FreyaDepsManifest manifest;
        arena = freya_arena_new();
        freya_diag_init(&diags);
        memset(&manifest, 0, sizeof manifest);
        freya_analyze_deps_file(arena, deps_path, &manifest,
                                &diags);
        freya_deps_manifest_free(&manifest);
        freya_arena_free(arena);
    }
    remove(build_path);
    remove(deps_path);
#if defined(_WIN32)
    _rmdir(directory);
#else
    rmdir(directory);
#endif
    return 0;
}
