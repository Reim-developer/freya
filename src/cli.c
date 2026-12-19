#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "checker/checker.h"
#include "core/core.h"
#include "compiler/compiler.h"
#include "vm/vm.h"
#include "lexer/lexer.h"
#include "parser/parser.h"

static char *read_file(const char *path, size_t *length) {
    FILE *file = fopen(path, "rb");
    long size;
    char *buffer;
    if (file == NULL) {
        return NULL;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return NULL;
    }
    size = ftell(file);
    if (size < 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return NULL;
    }
    buffer = (char *)malloc((size_t)size + 1);
    if (buffer == NULL) {
        fclose(file);
        return NULL;
    }
    if (size > 0 && fread(buffer, 1, (size_t)size, file) != (size_t)size) {
        free(buffer);
        fclose(file);
        return NULL;
    }
    fclose(file);
    buffer[size] = '\0';
    *length = (size_t)size;
    return buffer;
}

static void print_usage(FILE *out) {
    fputs("usage: freya run <file.frey>\n"
          "       freya check <file.frey>\n"
          "       freya disasm <file.frey>\n"
          "       freya --help\n"
          "       freya --version\n",
          out);
}

typedef int (*CommandFn)(const char *path);

static int run_command(const char *path);
static int check_command(const char *path);
static int disasm_command(const char *path);

typedef struct {
    const char *name;
    CommandFn run;
} Command;

static const Command COMMANDS[] = {
    {"run", run_command},
    {"check", check_command},
    {"disasm", disasm_command},
};

/* Parses and type-checks; returns 0 and fills program/arena on success. */
static int load_program(const char *path, FreyaArena **arena_out,
                        FreyaProgram *program_out) {
    size_t length = 0;
    char *source = read_file(path, &length);
    FreyaArena *arena;
    FreyaDiagList diags;
    FreyaLexResult lexed;
    FreyaParseResult parsed;
    if (source == NULL) {
        fprintf(stderr, "freya: cannot read '%s'\n", path);
        return 2;
    }
    arena = freya_arena_new();
    freya_diag_init(&diags);
    lexed = freya_lex(arena, source, length, &diags);
    parsed = freya_parse(arena, &lexed, &diags);
    if (!freya_diag_has_errors(&diags)) {
        freya_check(arena, &parsed.program, &diags);
    }
    free(source);
    if (freya_diag_has_errors(&diags)) {
        freya_diag_print(&diags, path, stderr);
        freya_arena_free(arena);
        return 1;
    }
    *arena_out = arena;
    *program_out = parsed.program;
    return 0;
}

static int run_command(const char *path) {
    FreyaArena *arena = NULL;
    FreyaProgram program;
    FreyaDiagList diags;
    int status = load_program(path, &arena, &program);
    if (status != 0) {
        return status;
    }
    freya_diag_init(&diags);
    {
        FreyaCompiledProgram *compiled =
            freya_compile(arena, &program, &diags);
        if (compiled == NULL) {
            freya_diag_print(&diags, path, stderr);
            freya_arena_free(arena);
            return 1;
        }
        status = freya_vm_run(arena, compiled, &diags, stdout);
        freya_compiled_program_free(compiled);
    }
    if (freya_diag_has_errors(&diags)) {
        freya_diag_print(&diags, path, stderr);
        status = 1;
    }
    freya_arena_free(arena);
    return status;
}

static int disasm_command(const char *path) {
    FreyaArena *arena = NULL;
    FreyaProgram program;
    FreyaDiagList diags;
    FreyaCompiledProgram *compiled;
    int status = load_program(path, &arena, &program);
    if (status != 0) {
        return status;
    }
    freya_diag_init(&diags);
    compiled = freya_compile(arena, &program, &diags);
    if (compiled == NULL) {
        freya_diag_print(&diags, path, stderr);
        freya_arena_free(arena);
        return 1;
    }
    freya_disasm(compiled, stdout);
    freya_compiled_program_free(compiled);
    freya_arena_free(arena);
    return 0;
}

static int check_command(const char *path) {
    FreyaArena *arena = NULL;
    FreyaProgram program;
    int status = load_program(path, &arena, &program);
    if (status == 0) {
        freya_arena_free(arena);
    }
    return status;
}

int main(int argc, char **argv) {
    size_t i;
    if (argc == 2 &&
        (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0)) {
        print_usage(stdout);
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "--version") == 0) {
        puts("freya 0.1.0");
        return 0;
    }
    if (argc != 3) {
        print_usage(stderr);
        return 2;
    }
    for (i = 0; i < sizeof COMMANDS / sizeof COMMANDS[0]; i++) {
        if (strcmp(argv[1], COMMANDS[i].name) == 0) {
            return COMMANDS[i].run(argv[2]);
        }
    }
    fprintf(stderr, "freya: unknown command '%s'\n", argv[1]);
    print_usage(stderr);
    return 2;
}
