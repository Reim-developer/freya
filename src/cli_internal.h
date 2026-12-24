#ifndef FREYA_CLI_INTERNAL_H
#define FREYA_CLI_INTERNAL_H

#include <stdio.h>

#include "freya/ast.h"
#include "freya/core.h"

/* Shared between the CLI driver (cli.c) and the build
   command (build_cli.c). */

void freya_cli_print_usage(FILE *out);

/* Loads the entry module and its imports, then type-checks.
   Returns 0 and fills program/arena on success, 1 on a
   diagnostic, 2 when the entry file cannot be read. */
int freya_cli_load_program(const char *path,
                           FreyaArena **arena_out,
                           FreyaProgram *program_out);

/* The same load with an explicit main requirement: a
   library entry declares public functions and no main. */
int freya_cli_load_program_with_main(const char *path,
                                     int require_main,
                                     FreyaArena **arena_out,
                                     FreyaProgram *program_out);

/* The same load, also handing back the diagnostic list so
   runtime diagnostics render with the registered sources. */
int freya_cli_load_program_diags(const char *path,
                                 FreyaArena **arena_out,
                                 FreyaProgram *program_out,
                                 FreyaDiagList *diags_out);

int freya_build_command(int argc, char **argv);

#endif
