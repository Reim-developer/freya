#include "freya/ast.h"

#include <stdio.h>
#include <string.h>

int freya_type_equal(const FreyaType *a, const FreyaType *b) {
    size_t i;
    if (a == NULL || b == NULL) {
        /* A missing annotation is NULL until the checker
           diagnoses it and substitutes a placeholder;
           equality with a written type is false. */
        return a == b;
    }
    if (a->kind != b->kind) {
        return 0;
    }
    if (a->is_shared != b->is_shared) {
        /* The bare and SHARED forms of one container or
           dynamic type are distinct types: assignment,
           argument, return, and payload positions never
           convert between them implicitly. */
        return 0;
    }
    if (a->kind == FREYA_TYPE_ARRAY || a->kind == FREYA_TYPE_ITERATOR ||
        a->kind == FREYA_TYPE_CELL || a->kind == FREYA_TYPE_FUTURE ||
        a->kind == FREYA_TYPE_TASK || a->kind == FREYA_TYPE_CHANNEL ||
        a->kind == FREYA_TYPE_JOIN_HANDLE ||
        a->kind == FREYA_TYPE_CALLBACK) {
        return freya_type_equal(a->elem, b->elem);
    }
    if (a->kind == FREYA_TYPE_TUPLE) {
        if (a->params.count != b->params.count) return 0;
        for (i = 0; i < a->params.count; i++) {
            if (!freya_type_equal(*(FreyaType *const *)freya_vec_get(&a->params,i),
                                  *(FreyaType *const *)freya_vec_get(&b->params,i))) return 0;
        }
        return 1;
    }
    if (a->kind == FREYA_TYPE_FUNCTION) {
        if (a->params.count != b->params.count ||
            a->return_type == NULL || b->return_type == NULL ||
            a->return_type->binding_is_mutable !=
                b->return_type->binding_is_mutable ||
            a->return_type->binding_is_reference !=
                b->return_type->binding_is_reference ||
            !freya_type_equal(a->return_type, b->return_type)) return 0;
        for (i = 0; i < a->params.count; i++) {
            const FreyaType *ap =
                *(FreyaType *const *)freya_vec_get(&a->params, i);
            const FreyaType *bp =
                *(FreyaType *const *)freya_vec_get(&b->params, i);
            if (ap->binding_is_mutable != bp->binding_is_mutable ||
                ap->binding_is_reference !=
                    bp->binding_is_reference ||
                !freya_type_equal(ap, bp)) return 0;
        }
        return 1;
    }
    if (a->kind == FREYA_TYPE_PARAM) {
        return a->struct_name != NULL && b->struct_name != NULL &&
               strcmp(a->struct_name, b->struct_name) == 0;
    }
    if (a->kind == FREYA_TYPE_MAP || a->kind == FREYA_TYPE_SET) {
        if (a->type_args.count != b->type_args.count) return 0;
        for (i = 0; i < a->type_args.count; i++) {
            if (!freya_type_equal(
                    *(FreyaType *const *)freya_vec_get(&a->type_args, i),
                    *(FreyaType *const *)freya_vec_get(&b->type_args, i))) {
                return 0;
            }
        }
        return 1;
    }
    if (a->kind == FREYA_TYPE_STRUCT || a->kind == FREYA_TYPE_ENUM ||
        a->kind == FREYA_TYPE_DYNAMIC) {
        if (a->struct_name == NULL || b->struct_name == NULL ||
            strcmp(a->struct_name, b->struct_name) != 0 ||
            a->type_args.count != b->type_args.count) {
            return 0;
        }
        if ((a->module_alias == NULL) != (b->module_alias == NULL)) {
            return 0;
        }
        if (a->module_alias != NULL &&
            strcmp(a->module_alias, b->module_alias) != 0) {
            return 0;
        }
        for (i = 0; i < a->type_args.count; i++) {
            if (!freya_type_equal(
                    *(FreyaType *const *)freya_vec_get(&a->type_args, i),
                    *(FreyaType *const *)freya_vec_get(&b->type_args, i))) {
                return 0;
            }
        }
        return 1;
    }
    return 1;
}

char *freya_display_qualified_name(const char *name, char *buffer,
                                   size_t size) {
    const char *dot;
    if (name == NULL) {
        snprintf(buffer, size, "?");
        return buffer;
    }
    dot = strrchr(name, '.');
    if (dot == NULL || dot == name || dot[1] == '\0') {
        snprintf(buffer, size, "%s", name);
    } else {
        snprintf(buffer, size, "%.*s::%s", (int)(dot - name),
                 name, dot + 1);
    }
    return buffer;
}

/* Whether a type written as an OF argument or ARRAY OF
   element needs parentheses: any nested OF form. */
static int type_needs_of_parens(const FreyaType *type) {
    if (type == NULL) return 0;
    if (type->is_shared) return 1;
    switch (type->kind) {
    case FREYA_TYPE_ARRAY:
    case FREYA_TYPE_ITERATOR:
    case FREYA_TYPE_FUTURE:
    case FREYA_TYPE_TASK:
    case FREYA_TYPE_CHANNEL:
    case FREYA_TYPE_CALLBACK:
    case FREYA_TYPE_JOIN_HANDLE:
    case FREYA_TYPE_MAP:
    case FREYA_TYPE_SET:
        return 1;
    case FREYA_TYPE_DYNAMIC:
    case FREYA_TYPE_STRUCT:
    case FREYA_TYPE_ENUM:
        return type->type_args.count > 0;
    default:
        return 0;
    }
}

static void type_arg_name(const FreyaType *type, char *buffer,
                          size_t size) {
    char inner[120];
    freya_type_name(type, inner, sizeof inner);
    if (type_needs_of_parens(type)) {
        /* inner is bounded so the parentheses always fit a
           128-byte caller buffer without truncation. */
        snprintf(buffer, size, "(%s)", inner);
    } else {
        snprintf(buffer, size, "%s", inner);
    }
}

char *freya_type_name(const FreyaType *type, char *buffer, size_t size) {
    if (type == NULL) {
        snprintf(buffer, size, "unknown");
        return buffer;
    }
    switch (type->kind) {
    case FREYA_TYPE_VOID: snprintf(buffer, size, "void"); break;
    case FREYA_TYPE_INTEGER: snprintf(buffer, size, "integer"); break;
    case FREYA_TYPE_FLOAT: snprintf(buffer, size, "float"); break;
    case FREYA_TYPE_I32: snprintf(buffer, size, "i32"); break;
    case FREYA_TYPE_U32: snprintf(buffer, size, "u32"); break;
    case FREYA_TYPE_U64: snprintf(buffer, size, "u64"); break;
    case FREYA_TYPE_F32: snprintf(buffer, size, "f32"); break;
    case FREYA_TYPE_CHARACTER: snprintf(buffer, size, "character"); break;
    case FREYA_TYPE_BOOLEAN: snprintf(buffer, size, "boolean"); break;
    case FREYA_TYPE_STRING: snprintf(buffer, size, "string"); break;
    case FREYA_TYPE_RANGE: snprintf(buffer, size, "range"); break;
    case FREYA_TYPE_ITERATOR:
    case FREYA_TYPE_FUTURE:
    case FREYA_TYPE_TASK:
    case FREYA_TYPE_CHANNEL:
    case FREYA_TYPE_CALLBACK:
    case FREYA_TYPE_JOIN_HANDLE: {
        char inner[128];
        const char *name = type->kind == FREYA_TYPE_ITERATOR ? "Iterator"
                           : type->kind == FREYA_TYPE_FUTURE ? "Future"
                           : type->kind == FREYA_TYPE_TASK ? "Task"
                           : type->kind == FREYA_TYPE_CHANNEL ? "Channel"
                           : type->kind == FREYA_TYPE_CALLBACK
                               ? "Callback"
                               : "JoinHandle";
        type_arg_name(type->elem, inner, sizeof inner);
        snprintf(buffer, size, "%s OF %s", name, inner); break;
    }
    case FREYA_TYPE_PTR: snprintf(buffer, size, "pointer"); break;
    case FREYA_TYPE_TUPLE: {
        size_t used; size_t i; char inner[128];
        snprintf(buffer, size, "(");
        for (i = 0; i < type->params.count; i++) {
            freya_type_name(*(FreyaType *const *)freya_vec_get(&type->params,i), inner, sizeof inner);
            used = strlen(buffer);
            if (used + 1 < size) snprintf(buffer+used, size-used, "%s%s", i==0?"":", ", inner);
        }
        used = strlen(buffer);
        if (used + 1 < size) snprintf(buffer+used, size-used, "%s)",
                                      type->params.count == 1 ? "," : "");
        break;
    }
    case FREYA_TYPE_FUNCTION: {
        size_t used; size_t i; char inner[128];
        snprintf(buffer, size, "Function(");
        for (i = 0; i < type->params.count; i++) {
            const FreyaType *param =
                *(FreyaType *const *)freya_vec_get(&type->params, i);
            freya_type_name(param, inner, sizeof inner);
            used = strlen(buffer);
            if (used + 1 < size) snprintf(buffer+used, size-used,
                "%s%s %s %s", i==0?"":", ",
                param->binding_is_mutable ? "MUTABLE" : "IMMUTABLE",
                param->binding_is_reference ? "REFERENCE" : "VALUE",
                inner);
        }
        freya_type_name(type->return_type, inner, sizeof inner);
        used = strlen(buffer);
        if (used + 1 < size) snprintf(buffer+used, size-used,
            ") RETURNS %s %s %s",
            type->return_type != NULL &&
                    type->return_type->binding_is_mutable
                ? "MUTABLE" : "IMMUTABLE",
            type->return_type != NULL &&
                    type->return_type->binding_is_reference
                ? "REFERENCE" : "VALUE",
            inner);
        break;
    }
    case FREYA_TYPE_PARAM:
        snprintf(buffer, size, "%s",
                 type->struct_name == NULL ? "?" : type->struct_name);
        break;
    case FREYA_TYPE_MAP:
    case FREYA_TYPE_SET:
    case FREYA_TYPE_STRUCT:
    case FREYA_TYPE_ENUM:
    case FREYA_TYPE_DYNAMIC: {
        size_t used;
        size_t i;
        {
            char display[160];
            freya_display_qualified_name(type->struct_name,
                                         display,
                                         sizeof display);
            if (type->kind == FREYA_TYPE_DYNAMIC) {
                snprintf(buffer, size, "SHARED DYNAMIC %s%s%s",
                         type->module_alias == NULL
                             ? ""
                             : type->module_alias,
                         type->module_alias == NULL ? "" : "::",
                         display);
            } else if (type->module_alias != NULL) {
                snprintf(buffer, size, "%s%s::%s",
                         type->is_shared ? "SHARED " : "",
                         type->module_alias, display);
            } else {
                snprintf(buffer, size, "%s%s",
                         type->is_shared ? "SHARED " : "", display);
            }
        }
        if (type->type_args.count > 0) {
            used = strlen(buffer);
            if (used + 1 < size) {
                snprintf(buffer + used, size - used, " OF ");
            }
            for (i = 0; i < type->type_args.count; i++) {
                char inner[128];
                type_arg_name(
                    *(FreyaType *const *)freya_vec_get(&type->type_args, i),
                    inner, sizeof inner);
                used = strlen(buffer);
                if (used + 1 < size) {
                    snprintf(buffer + used, size - used, "%s%s",
                             i == 0 ? ""
                             : (i == 1 && type->kind == FREYA_TYPE_MAP
                                    ? " TO "
                                    : " AND "),
                             inner);
                }
            }
        }
        break;
    }
    case FREYA_TYPE_ARRAY: {
        char inner[128];
        type_arg_name(type->elem, inner, sizeof inner);
        snprintf(buffer, size, "%sARRAY OF %s",
                 type->is_shared ? "SHARED " : "", inner);
        break;
    }
    case FREYA_TYPE_REFERENCE:
    case FREYA_TYPE_ERROR:
    default: snprintf(buffer, size, "<error>"); break;
    }
    return buffer;
}

char *freya_type_mangled_name(const FreyaType *type, char *buffer,
                              size_t size) {
    size_t used;
    size_t i;
    switch (type->kind) {
    case FREYA_TYPE_VOID: snprintf(buffer, size, "void"); break;
    case FREYA_TYPE_INTEGER: snprintf(buffer, size, "integer"); break;
    case FREYA_TYPE_FLOAT: snprintf(buffer, size, "float"); break;
    case FREYA_TYPE_I32: snprintf(buffer, size, "i32"); break;
    case FREYA_TYPE_U32: snprintf(buffer, size, "u32"); break;
    case FREYA_TYPE_U64: snprintf(buffer, size, "u64"); break;
    case FREYA_TYPE_F32: snprintf(buffer, size, "f32"); break;
    case FREYA_TYPE_CHARACTER: snprintf(buffer, size, "character"); break;
    case FREYA_TYPE_BOOLEAN: snprintf(buffer, size, "boolean"); break;
    case FREYA_TYPE_STRING: snprintf(buffer, size, "string"); break;
    case FREYA_TYPE_RANGE: snprintf(buffer, size, "range"); break;
    case FREYA_TYPE_ARRAY: {
        char inner[256];
        freya_type_mangled_name(type->elem, inner, sizeof inner);
        snprintf(buffer, size, "%sARRAY OF %s",
                 type->is_shared ? "SHARED " : "", inner);
        break;
    }
    case FREYA_TYPE_ITERATOR:
    case FREYA_TYPE_FUTURE:
    case FREYA_TYPE_TASK:
    case FREYA_TYPE_CHANNEL:
    case FREYA_TYPE_CALLBACK:
    case FREYA_TYPE_JOIN_HANDLE: {
        char inner[256];
        const char *name = type->kind == FREYA_TYPE_ITERATOR ? "Iterator"
                           : type->kind == FREYA_TYPE_FUTURE ? "Future"
                           : type->kind == FREYA_TYPE_TASK ? "Task"
                           : type->kind == FREYA_TYPE_CHANNEL ? "Channel"
                           : type->kind == FREYA_TYPE_CALLBACK
                               ? "Callback"
                               : "JoinHandle";
        freya_type_mangled_name(type->elem, inner, sizeof inner);
        snprintf(buffer, size, "%s of %s", name, inner);
        break;
    }
    case FREYA_TYPE_PTR: snprintf(buffer, size, "pointer"); break;
    case FREYA_TYPE_TUPLE: {
        char inner[256]; size_t j;
        snprintf(buffer, size, "(");
        for (j = 0; j < type->params.count; j++) {
            freya_type_mangled_name(*(FreyaType *const *)freya_vec_get(&type->params,j), inner, sizeof inner);
            used = strlen(buffer);
            if (used + 1 < size) snprintf(buffer+used, size-used, "%s%s", j==0?"":",", inner);
        }
        used = strlen(buffer);
        if (used + 1 < size) snprintf(buffer+used, size-used, "%s)",
                                      type->params.count == 1 ? "," : "");
        break;
    }
    case FREYA_TYPE_FUNCTION: {
        char inner[256]; size_t j;
        snprintf(buffer, size, "Function(");
        for (j = 0; j < type->params.count; j++) {
            const FreyaType *param =
                *(FreyaType *const *)freya_vec_get(&type->params, j);
            freya_type_mangled_name(param, inner, sizeof inner);
            used = strlen(buffer);
            if (used + 1 < size) snprintf(buffer+used, size-used,
                "%s%s %s %s", j==0?"":",",
                param->binding_is_mutable ? "MUTABLE" : "IMMUTABLE",
                param->binding_is_reference ? "REFERENCE" : "VALUE",
                inner);
        }
        freya_type_mangled_name(type->return_type, inner, sizeof inner);
        used = strlen(buffer);
        if (used + 1 < size) snprintf(buffer+used, size-used,
            ") RETURNS %s %s %s",
            type->return_type != NULL &&
                    type->return_type->binding_is_mutable
                ? "MUTABLE" : "IMMUTABLE",
            type->return_type != NULL &&
                    type->return_type->binding_is_reference
                ? "REFERENCE" : "VALUE",
            inner);
        break;
    }
    case FREYA_TYPE_DYNAMIC: {
        char inner[256];
        size_t j;
        snprintf(buffer, size, "SHARED DYNAMIC %s%s%s",
                 type->module_alias == NULL ? "" : type->module_alias,
                 type->module_alias == NULL ? "" : ".",
                 type->struct_name == NULL ? "?" : type->struct_name);
        if (type->type_args.count > 0) {
            used = strlen(buffer);
            if (used + 1 < size) {
                snprintf(buffer + used, size - used, " OF ");
            }
            for (j = 0; j < type->type_args.count; j++) {
                freya_type_mangled_name(
                    *(FreyaType *const *)freya_vec_get(&type->type_args,
                                                       j),
                    inner, sizeof inner);
                used = strlen(buffer);
                if (used + 1 < size) {
                    snprintf(buffer + used, size - used, "%s%s",
                             j == 0 ? "" : " AND ", inner);
                }
            }
            used = strlen(buffer);
            if (used + 1 < size) {
                (void)used;
            }
        }
        used = strlen(buffer);
        if (used + 1 < size) {
            (void)used;
        }
        break;
    }
    default:
        if (type->module_alias != NULL) {
            snprintf(buffer, size, "%s%s.%s",
                     type->is_shared ? "SHARED " : "",
                     type->module_alias,
                     type->struct_name == NULL ? "?" : type->struct_name);
        } else {
            snprintf(buffer, size, "%s%s",
                     type->is_shared ? "SHARED " : "",
                     type->struct_name == NULL ? "?" : type->struct_name);
        }
        if (type->type_args.count > 0) {
            used = strlen(buffer);
            if (used + 1 < size) {
                snprintf(buffer + used, size - used, " OF ");
            }
            for (i = 0; i < type->type_args.count; i++) {
                char inner[256];
                freya_type_mangled_name(
                    *(FreyaType *const *)freya_vec_get(&type->type_args, i),
                    inner, sizeof inner);
                used = strlen(buffer);
                if (used + 1 < size) {
                    snprintf(buffer + used, size - used, "%s%s",
                             i == 0 ? "" : " AND ", inner);
                }
            }
            used = strlen(buffer);
            if (used + 1 < size) {
                (void)used;
            }
        }
        break;
    }
    return buffer;
}
