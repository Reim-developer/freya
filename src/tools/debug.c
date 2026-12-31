#define _POSIX_C_SOURCE 200809L

#include <stdlib.h>
#include <string.h>

#include "freya/checker.h"
#include "freya/compiler.h"
#include "freya/loader.h"
#include "freya/tools.h"
#include "freya/value.h"
#include "freya/vm.h"

/* freya debug: a pdb-style command loop over the VM debugger hook.
   The program runs on the bytecode VM with the JIT disabled, so
   every source line is observable. Execution pauses at the first
   line; commands are break <line>, step, next, continue, locals
   (or local), print <name>, print <slot> (or print $<slot>), and
   quit.
   Compiled functions retain a named-local range table, so locals
   lists the names in scope at the paused instruction, innermost
   binding winning under shadowing; hidden compiler slots have no
   name and are reachable only by slot number. A borrowed
   alias binding shows the place it aliases, walked from
   its root slot, never the void slot it leaves. */

typedef struct {
    FILE *in;
    FILE *out;
    size_t *breakpoints;
    size_t breakpoint_count;
    size_t breakpoint_capacity;
    int mode; /* 0 continue, 1 step, 2 next */
    size_t next_depth;
    int started;
} Debugger;

static void describe_value(FILE *out, const FreyaValue *value,
                           int depth) {
    size_t i;
    if (depth > 3) {
        fputs("...", out);
        return;
    }
    switch (value->kind) {
    case FREYA_TYPE_VOID:
        fputs("void", out);
        break;
    case FREYA_TYPE_INTEGER:
    case FREYA_TYPE_I32:
        fprintf(out, "%lld", (long long)value->integer_value);
        break;
    case FREYA_TYPE_U32:
    case FREYA_TYPE_U64:
        fprintf(out, "%llu", (unsigned long long)value->uint_value);
        break;
    case FREYA_TYPE_FLOAT:
    case FREYA_TYPE_F32:
        fprintf(out, "%g", value->float_value);
        break;
    case FREYA_TYPE_BOOLEAN:
        fputs(value->boolean_value ? "true" : "false", out);
        break;
    case FREYA_TYPE_CHARACTER:
        fprintf(out, "'%c'", (int)value->integer_value);
        break;
    case FREYA_TYPE_STRING:
        fprintf(out, "\"%.*s\"", (int)value->string->length,
                value->string->data);
        break;
    case FREYA_TYPE_ARRAY:
    case FREYA_TYPE_MAP:
    case FREYA_TYPE_SET:
    case FREYA_TYPE_ITERATOR:
    case FREYA_TYPE_DYNAMIC:
    case FREYA_TYPE_CELL:
    case FREYA_TYPE_REFERENCE:
        if ((value->kind == FREYA_TYPE_CELL ||
             value->kind == FREYA_TYPE_REFERENCE) &&
            value->array->length > 0) {
            describe_value(out, &value->array->items[0], depth);
            break;
        }
        {
            const FreyaValue *shown =
                value->kind == FREYA_TYPE_ARRAY
                    ? freya_array_backing(value)
                    : value;
            fputc('[', out);
            for (i = 0; i < shown->array->length && i < 8; i++) {
                if (i > 0) {
                    fputs(", ", out);
                }
                describe_value(out, &shown->array->items[i],
                               depth + 1);
            }
            if (shown->array->length > 8) {
                fputs(", ...", out);
            }
            fputc(']', out);
        }
        break;
    case FREYA_TYPE_STRUCT:
        fputs("structure { ... }", out);
        break;
    case FREYA_TYPE_TUPLE:
        fputc('(', out);
        for (i = 0; i < value->tuple_length; i++) {
            if (i > 0) {
                fputs(", ", out);
            }
            describe_value(out, &value->tuple_fields[i], depth + 1);
        }
        fputc(')', out);
        break;
    case FREYA_TYPE_ENUM: {
        FreyaValue payload =
            freya_value_enum_payload_borrowed(value);
        fprintf(out, "variant %zu", value->enum_variant);
        if (payload.kind != FREYA_TYPE_VOID) {
            fputc('(', out);
            describe_value(out, &payload, depth + 1);
            fputc(')', out);
        }
        break;
    }
    case FREYA_TYPE_RANGE:
        fprintf(out, "%lld..%s%lld", (long long)value->range_start,
                value->range_inclusive ? "=" : "",
                (long long)value->range_end);
        break;
    default:
        fputs("<value>", out);
        break;
    }
}

static int at_breakpoint(const Debugger *debugger, size_t line) {
    size_t i;
    for (i = 0; i < debugger->breakpoint_count; i++) {
        if (debugger->breakpoints[i] == line) {
            return 1;
        }
    }
    return 0;
}

static void add_breakpoint(Debugger *debugger, size_t line) {
    if (at_breakpoint(debugger, line)) {
        return;
    }
    if (debugger->breakpoint_count == debugger->breakpoint_capacity) {
        size_t capacity = debugger->breakpoint_capacity == 0
                              ? 8
                              : debugger->breakpoint_capacity * 2;
        size_t *grown = (size_t *)realloc(
            debugger->breakpoints, capacity * sizeof *grown);
        if (grown == NULL) {
            return;
        }
        debugger->breakpoints = grown;
        debugger->breakpoint_capacity = capacity;
    }
    debugger->breakpoints[debugger->breakpoint_count++] = line;
}

static char *read_command_line(FILE *in) {
    size_t count = 0;
    size_t capacity = 128;
    char *line = (char *)malloc(capacity);
    int c;
    if (line == NULL) {
        return NULL;
    }
    while ((c = fgetc(in)) != EOF && c != '\n') {
        if (count + 2 > capacity) {
            char *grown;
            capacity *= 2;
            grown = (char *)realloc(line, capacity);
            if (grown == NULL) {
                free(line);
                return NULL;
            }
            line = grown;
        }
        line[count++] = (char)c;
    }
    if (c == EOF && count == 0) {
        free(line);
        return NULL;
    }
    /* Drop trailing spaces, tabs, and carriage returns: a CRLF
       line ending (the Windows console default) must not stick
       to the command or its argument, or a bare quit or locals
       would never match its name. */
    while (count > 0 && (line[count - 1] == ' ' ||
                         line[count - 1] == '\t' ||
                         line[count - 1] == '\r')) {
        count--;
    }
    line[count] = '\0';
    return line;
}

/* A named local is in scope at the paused instruction when its
   [start_ip, end_ip) range covers the event's ip. */
static int debug_local_in_scope(const FreyaDebugEvent *event,
                                const FreyaDebugLocal *local) {
    return local->start_ip <= event->ip && event->ip < local->end_ip;
}

/* Whether covering entry `other` shadows covering entry `local`:
   the innermost binding starts latest (a shadowing declaration is
   compiled after the one it shadows), with declaration order
   breaking ties. Shadowing is by name; a shared slot also counts,
   so a reused slot is never listed under two names at once. */
static int debug_local_shadows(const FreyaDebugLocal *other,
                               size_t other_index,
                               const FreyaDebugLocal *local,
                               size_t local_index) {
    if (strcmp(other->name, local->name) != 0 &&
        other->slot != local->slot) {
        return 0;
    }
    if (other->start_ip != local->start_ip) {
        return other->start_ip > local->start_ip;
    }
    return other_index > local_index;
}

static int debug_local_is_innermost(const FreyaDebugEvent *event,
                                    size_t index) {
    const FreyaDebugLocal *local = &event->debug_locals[index];
    size_t i;
    for (i = 0; i < event->debug_local_count; i++) {
        const FreyaDebugLocal *other = &event->debug_locals[i];
        if (i != index && debug_local_in_scope(event, other) &&
            debug_local_shadows(other, i, local, index)) {
            return 0;
        }
    }
    return 1;
}

/* Resolves a name to the innermost in-scope binding, or NULL when
   no such local is in scope at the paused instruction. */
static const FreyaDebugLocal *
find_named_local(const FreyaDebugEvent *event, const char *name) {
    const FreyaDebugLocal *best = NULL;
    size_t best_index = 0;
    size_t i;
    for (i = 0; i < event->debug_local_count; i++) {
        const FreyaDebugLocal *local = &event->debug_locals[i];
        if (!debug_local_in_scope(event, local) ||
            strcmp(local->name, name) != 0) {
            continue;
        }
        if (best == NULL ||
            debug_local_shadows(local, i, best, best_index)) {
            best = local;
            best_index = i;
        }
    }
    return best;
}

/* The value a named local shows: its slot, or for a
   borrowed alias binding the place its debug entry
   names, walked field by field from the root slot. The
   aliased slot itself stays void, so reading it would
   report void for a binding the program reads through
   its fields. A step that does not fit the value it
   walks - a place mutated out from under the binding
   after its last read - shows void rather than reading
   past the value. The result borrows the frame's
   values; an enumeration payload step materializes the
   payload into the caller's copy. */
static FreyaValue debug_local_value(
    const FreyaDebugEvent *event,
    const FreyaDebugLocal *local) {
    FreyaValue value;
    size_t i;
    if (local->alias_slot == (size_t)-1) {
        return event->locals[local->slot];
    }
    if (local->alias_slot >= event->local_count) {
        return freya_value_void();
    }
    value = event->locals[local->alias_slot];
    for (i = 0; i < local->alias_step_count; i++) {
        size_t field = local->alias_step_fields[i];
        while ((value.kind == FREYA_TYPE_CELL ||
                value.kind == FREYA_TYPE_REFERENCE) &&
               value.array != NULL && value.array->length > 0) {
            value = value.array->items[0];
        }
        if (local->alias_step_kinds[i] == 2) {
            if (value.kind != FREYA_TYPE_ENUM) {
                return freya_value_void();
            }
            value = freya_value_enum_payload_borrowed(&value);
        } else if (value.kind == FREYA_TYPE_STRUCT) {
            if (value.struct_decl == NULL ||
                field >= value.struct_decl->fields.count ||
                value.struct_fields == NULL) {
                return freya_value_void();
            }
            value = value.struct_fields[field];
        } else if (value.kind == FREYA_TYPE_TUPLE) {
            if (field >= value.tuple_length ||
                value.tuple_fields == NULL) {
                return freya_value_void();
            }
            value = value.tuple_fields[field];
        } else {
            return freya_value_void();
        }
    }
    return value;
}

static void print_named_locals(FILE *out,
                               const FreyaDebugEvent *event) {
    size_t i;
    for (i = 0; i < event->debug_local_count; i++) {
        const FreyaDebugLocal *local = &event->debug_locals[i];
        if (!debug_local_in_scope(event, local) ||
            !debug_local_is_innermost(event, i) ||
            local->slot >= event->local_count) {
            continue;
        }
        FreyaValue value = debug_local_value(event, local);
        fprintf(out, "  %s = ", local->name);
        describe_value(out, &value, 0);
        fputc('\n', out);
    }
}

/* The VM hook: decides whether this line change pauses, and if so
   runs the command loop. Returns 1 to stop the program. */
static int debug_hook(void *userdata, const FreyaDebugEvent *event) {
    Debugger *debugger = (Debugger *)userdata;
    int pause = 0;
    if (!debugger->started) {
        debugger->started = 1;
        pause = 1;
    } else if (at_breakpoint(debugger, event->line)) {
        pause = 1;
    } else if (debugger->mode == 1) {
        pause = 1;
    } else if (debugger->mode == 2 &&
               event->depth <= debugger->next_depth) {
        pause = 1;
    }
    if (!pause) {
        return 0;
    }
    fprintf(debugger->out, "%s:%zu in %s\n",
            event->file == NULL ? "<main>" : event->file, event->line,
            event->function_name);
    for (;;) {
        char *line;
        char *command;
        char *arg;
        fputs("(freya-db) ", debugger->out);
        fflush(debugger->out);
        line = read_command_line(debugger->in);
        if (line == NULL) {
            return 1; /* EOF quits, as in pdb */
        }
        command = line;
        while (*command == ' ' || *command == '\t') {
            command++;
        }
        arg = command;
        while (*arg != '\0' && *arg != ' ' && *arg != '\t') {
            arg++;
        }
        if (*arg != '\0') {
            *arg++ = '\0';
            while (*arg == ' ' || *arg == '\t') {
                arg++;
            }
        }
        if (strcmp(command, "continue") == 0 ||
            strcmp(command, "c") == 0) {
            debugger->mode = 0;
            free(line);
            return 0;
        }
        if (strcmp(command, "step") == 0 ||
            strcmp(command, "s") == 0) {
            debugger->mode = 1;
            free(line);
            return 0;
        }
        if (strcmp(command, "next") == 0 ||
            strcmp(command, "n") == 0) {
            debugger->mode = 2;
            debugger->next_depth = event->depth;
            free(line);
            return 0;
        }
        if (strcmp(command, "quit") == 0 ||
            strcmp(command, "q") == 0) {
            free(line);
            return 1;
        }
        if (strcmp(command, "break") == 0 ||
            strcmp(command, "b") == 0) {
            char *end = NULL;
            long at = strtol(arg, &end, 10);
            if (end == arg || at <= 0) {
                fputs("usage: break <line>\n", debugger->out);
            } else {
                add_breakpoint(debugger, (size_t)at);
                fprintf(debugger->out, "breakpoint at line %ld\n",
                        at);
            }
        } else if (strcmp(command, "locals") == 0 ||
                   strcmp(command, "local") == 0 ||
                   strcmp(command, "l") == 0) {
            print_named_locals(debugger->out, event);
        } else if (strcmp(command, "print") == 0 ||
                   strcmp(command, "p") == 0) {
            /* print <name> resolves the innermost in-scope
               binding; print <slot> and print $<slot> keep the
               raw slot form, which also reaches hidden slots. */
            char *end = NULL;
            const char *slot_text = arg;
            long slot;
            size_t length = strlen(arg);
            while (length > 0 &&
                   (arg[length - 1] == ' ' ||
                    arg[length - 1] == '\t' ||
                    arg[length - 1] == '\r')) {
                arg[--length] = '\0';
            }
            if (slot_text[0] == '$') {
                slot_text++;
            }
            if (arg[0] == '\0') {
                fputs("usage: print <name> or print $<slot>\n",
                      debugger->out);
                free(line);
                continue;
            }
            slot = strtol(slot_text, &end, 10);
            if (end != slot_text && *end == '\0') {
                if (slot < 0 || (size_t)slot >= event->local_count) {
                    fprintf(debugger->out, "no local slot %s\n", arg);
                } else {
                    fprintf(debugger->out, "$%ld = ", slot);
                    describe_value(debugger->out,
                                   &event->locals[slot], 0);
                    fputc('\n', debugger->out);
                }
            } else {
                const FreyaDebugLocal *local =
                    find_named_local(event, arg);
                if (local == NULL ||
                    local->slot >= event->local_count) {
                    fprintf(debugger->out, "no local named '%s'\n",
                            arg);
                } else {
                    FreyaValue value =
                        debug_local_value(event, local);
                    fprintf(debugger->out, "%s = ", local->name);
                    describe_value(debugger->out, &value, 0);
                    fputc('\n', debugger->out);
                }
            }
        } else if (command[0] == '\0') {
            /* Empty line repeats nothing; prompt again. */
        } else {
            fprintf(debugger->out,
                    "unknown command '%s' (break, step, next, "
                    "continue, local, locals, print, quit)\n",
                    command);
        }
        free(line);
    }
}

int freya_debug_command(const char *path, FILE *in, FILE *out,
                        FILE *err) {
    FreyaArena *arena = freya_arena_new();
    FreyaProgram program;
    FreyaDiagList diags;
    FreyaCompiledProgram *compiled;
    Debugger debugger;
    int status;
    freya_diag_init(&diags);
    status = freya_load_program(arena, path, &program, &diags);
    if (status == 2) {
        freya_diag_cannot_read(err, "freya debug", path);
        freya_arena_free(arena);
        return 2;
    }
    if (status == 0) {
        freya_check(arena, &program, &diags);
    }
    if (freya_diag_has_errors(&diags)) {
        freya_diag_print(&diags, path, err);
        freya_arena_free(arena);
        return 1;
    }
    compiled = freya_compile(arena, &program, &diags);
    if (compiled == NULL) {
        freya_diag_print(&diags, path, err);
        freya_arena_free(arena);
        return 1;
    }
    memset(&debugger, 0, sizeof debugger);
    debugger.in = in;
    debugger.out = out;
    {
        FreyaVmOptions options;
        memset(&options, 0, sizeof options);
        options.jit_enabled = 0;
        options.jit = NULL;
        /* The debugger runs the user's own program
           unrestricted, like the CLI. */
        options.capabilities = FREYA_CAP_ALL;
        options.debug_hook = debug_hook;
        options.debug_userdata = &debugger;
        status = freya_vm_run_with_options(arena, compiled, &diags,
                                           out, options, NULL);
    }
    free(debugger.breakpoints);
    freya_compiled_program_free(compiled);
    if (freya_diag_has_errors(&diags)) {
        freya_diag_print(&diags, path, err);
        status = 1;
    }
    freya_arena_free(arena);
    return status;
}
