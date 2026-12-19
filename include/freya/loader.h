#ifndef FREYA_LOADER_H
#define FREYA_LOADER_H

#include "freya/core.h"
#include "freya/ast.h"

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

#endif
