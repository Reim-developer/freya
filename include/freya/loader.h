#ifndef FREYA_LOADER_H
#define FREYA_LOADER_H

#include "freya/core.h"
#include "freya/ast.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Loads an entry .frey file and its transitive imports into one
   merged program. Import paths are relative to the importing file
   and must carry the .frey extension, except "std/<name>.frey"
   paths, which resolve through the standard library directory
   ($FREYA_STD, the executable directory layouts, then ./std; see
   docs/stdlib/index.md). Declarations are private by
   default; only pub declarations are visible through a module
   qualifier. Each file is loaded once, however many import paths
   reach it. Import cycles are an error.
   Returns 0 on success, 1 on a program error (diagnostics appended),
   and 2 when the entry file cannot be read. */
int freya_load_program(FreyaArena *arena, const char *entry_path,
                       FreyaProgram *program_out, FreyaDiagList *diags);

/* The same load with the entry module's source supplied in memory
   under a display name (the REPL session). Imports resolve from
   disk exactly as for a file entry, relative to the name's
   directory. Returns 0 or 1; there is no unreadable entry file. */
int freya_load_program_source(FreyaArena *arena, const char *name,
                              const char *source, size_t length,
                              FreyaProgram *program_out,
                              FreyaDiagList *diags);

/* Source overlay: a virtual filesystem layer over the disk,
   after rust-analyzer's VFS. The callback is consulted for
   every module file the loader probes or reads, by its
   normalized path; returning non-NULL supplies that file's
   current text (an editor's unsaved buffer) and returning
   NULL falls through to disk. The returned text is copied
   before the callback returns control, so it may point into
   caller-owned storage. A language server passes its open
   buffers here so checking an importer sees the same text
   the editor shows, never a stale file on disk. */
typedef const char *(*FreyaSourceOverlayFn)(void *context,
                                            const char *path,
                                            size_t *length_out);

typedef struct {
    FreyaSourceOverlayFn read;
    void *context;
} FreyaSourceOverlay;

/* freya_load_program_source with an overlay for imports.
   A NULL overlay, or one with a NULL read, is the ordinary
   disk load. */
int freya_load_program_source_overlay(
    FreyaArena *arena, const char *name, const char *source,
    size_t length, const FreyaSourceOverlay *overlay,
    FreyaProgram *program_out, FreyaDiagList *diags);

/* Import restriction for sandboxed analysis (build.frey,
   deps.frey): the entry module may import only
   allowed_std_module (a module base such as "std/build"
   or "std/deps"), and every other module
   may import nothing. The check runs at import resolution,
   before the imported file is read, so a denied import
   never touches the filesystem beyond the entry file and
   the one allowed module. A NULL policy is the ordinary
   unrestricted load. */
typedef struct {
    const char *allowed_std_module;
    /* Declaration file kind for diagnostics ("build" or
       "deps"); NULL reads as "build". */
    const char *file_kind;
} FreyaLoadPolicy;

int freya_load_program_with_policy(FreyaArena *arena,
                                   const char *entry_path,
                                   const FreyaLoadPolicy *policy,
                                   FreyaProgram *program_out,
                                   FreyaDiagList *diags);

#ifdef __cplusplus
}
#endif

#endif
