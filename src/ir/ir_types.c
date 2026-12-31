#include "freya/ir.h"

#include <string.h>

/* IR type identity and spelling. The spellings match the AST
   helpers byte for byte: monomorphized names, diagnostics, and
   reflection descriptors must not change when the compiler moves
   from the AST to the IR. */

int freya_ir_type_equal(const FreyaIrType *a, const FreyaIrType *b) {
    size_t i;
    if (a->kind != b->kind || a->is_shared != b->is_shared) {
        return 0;
    }
    if (a->kind == FREYA_TYPE_ARRAY || a->kind == FREYA_TYPE_ITERATOR ||
        a->kind == FREYA_TYPE_CELL || a->kind == FREYA_TYPE_FUTURE ||
        a->kind == FREYA_TYPE_TASK || a->kind == FREYA_TYPE_CHANNEL ||
        a->kind == FREYA_TYPE_JOIN_HANDLE ||
        a->kind == FREYA_TYPE_CALLBACK) {
        return freya_ir_type_equal(a->elem, b->elem);
    }
    if (a->kind == FREYA_TYPE_TUPLE) {
        if (a->params.count != b->params.count) return 0;
        for (i = 0; i < a->params.count; i++) {
            if (!freya_ir_type_equal(*(FreyaIrType *const *)freya_vec_get(&a->params,i),
                                  *(FreyaIrType *const *)freya_vec_get(&b->params,i))) return 0;
        }
        return 1;
    }
    if (a->kind == FREYA_TYPE_FUNCTION) {
        if (a->params.count != b->params.count ||
            !freya_ir_type_equal(a->return_type, b->return_type)) return 0;
        for (i = 0; i < a->params.count; i++) {
            if (!freya_ir_type_equal(*(FreyaIrType *const *)freya_vec_get(&a->params,i),
                                  *(FreyaIrType *const *)freya_vec_get(&b->params,i))) return 0;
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
            if (!freya_ir_type_equal(
                    *(FreyaIrType *const *)freya_vec_get(&a->type_args, i),
                    *(FreyaIrType *const *)freya_vec_get(&b->type_args, i))) {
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
            if (!freya_ir_type_equal(
                    *(FreyaIrType *const *)freya_vec_get(&a->type_args, i),
                    *(FreyaIrType *const *)freya_vec_get(&b->type_args, i))) {
                return 0;
            }
        }
        return 1;
    }
    return 1;
}

char *freya_ir_type_name(const FreyaIrType *type, char *buffer, size_t size) {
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
        freya_ir_type_name(type->elem, inner, sizeof inner);
        snprintf(buffer, size, "%s OF %s", name, inner); break;
    }
    case FREYA_TYPE_PTR: snprintf(buffer, size, "pointer"); break;
    case FREYA_TYPE_TUPLE: {
        size_t used; size_t i; char inner[128];
        snprintf(buffer, size, "(");
        for (i = 0; i < type->params.count; i++) {
            freya_ir_type_name(*(FreyaIrType *const *)freya_vec_get(&type->params,i), inner, sizeof inner);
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
            freya_ir_type_name(*(FreyaIrType *const *)freya_vec_get(&type->params,i), inner, sizeof inner);
            used = strlen(buffer);
            if (used + 1 < size) snprintf(buffer+used, size-used, "%s%s", i==0?"":", ", inner);
        }
        freya_ir_type_name(type->return_type, inner, sizeof inner);
        used = strlen(buffer);
        if (used + 1 < size) snprintf(buffer+used, size-used, ") RETURNS IMMUTABLE VALUE %s", inner);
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
        if (type->kind == FREYA_TYPE_DYNAMIC) {
            snprintf(buffer, size, "SHARED DYNAMIC %s%s%s",
                     type->module_alias == NULL ? ""
                                                : type->module_alias,
                     type->module_alias == NULL ? "" : ".",
                     type->struct_name == NULL ? "?"
                                                : type->struct_name);
        } else if (type->module_alias != NULL) {
            snprintf(buffer, size, "%s%s.%s",
                     type->is_shared ? "SHARED " : "",
                     type->module_alias,
                     type->struct_name == NULL ? "?" : type->struct_name);
        } else {
            snprintf(buffer, size, "%s%s",
                     type->is_shared ? "SHARED " : "",
                     type->struct_name == NULL ? "?" : type->struct_name);
        }
        if (type->type_args.count > 0 &&
            (type->struct_name == NULL ||
             strstr(type->struct_name, " OF ") == NULL)) {
            used = strlen(buffer);
            if (used + 1 < size) {
                snprintf(buffer + used, size - used, " OF ");
            }
            for (i = 0; i < type->type_args.count; i++) {
                char inner[128];
                freya_ir_type_name(
                    *(FreyaIrType *const *)freya_vec_get(&type->type_args, i),
                    inner, sizeof inner);
                used = strlen(buffer);
                if (used + 1 < size) {
                    snprintf(buffer + used, size - used, "%s%s",
                             i == 0 ? "" : (i == 1 && type->kind == FREYA_TYPE_MAP ? " TO " : " AND "), inner);
                }
            }
            used = strlen(buffer);
            if (used + 1 < size) {
                (void)used;
            }
        }
        break;
    }
    case FREYA_TYPE_ARRAY: {
        char inner[128];
        freya_ir_type_name(type->elem, inner, sizeof inner);
        if (type->elem->kind == FREYA_TYPE_FUNCTION ||
            type->elem->kind == FREYA_TYPE_TUPLE) {
            snprintf(buffer, size, "%sARRAY OF (%s)",
                     type->is_shared ? "SHARED " : "", inner);
        } else {
            snprintf(buffer, size, "%sARRAY OF %s",
                     type->is_shared ? "SHARED " : "", inner);
        }
        break;
    }
    case FREYA_TYPE_REFERENCE:
    case FREYA_TYPE_ERROR:
    default: snprintf(buffer, size, "<error>"); break;
    }
    return buffer;
}

char *freya_ir_type_mangled_name(const FreyaIrType *type, char *buffer,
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
        freya_ir_type_mangled_name(type->elem, inner, sizeof inner);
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
        freya_ir_type_mangled_name(type->elem, inner, sizeof inner);
        snprintf(buffer, size, "%s OF %s", name, inner);
        break;
    }
    case FREYA_TYPE_PTR: snprintf(buffer, size, "pointer"); break;
    case FREYA_TYPE_TUPLE: {
        char inner[256]; size_t j;
        snprintf(buffer, size, "(");
        for (j = 0; j < type->params.count; j++) {
            freya_ir_type_mangled_name(*(FreyaIrType *const *)freya_vec_get(&type->params,j), inner, sizeof inner);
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
            freya_ir_type_mangled_name(*(FreyaIrType *const *)freya_vec_get(&type->params,j), inner, sizeof inner);
            used = strlen(buffer);
            if (used + 1 < size) snprintf(buffer+used, size-used, "%s%s", j==0?"":",", inner);
        }
        freya_ir_type_mangled_name(type->return_type, inner, sizeof inner);
        used = strlen(buffer);
        if (used + 1 < size) snprintf(buffer+used, size-used, ") RETURNS IMMUTABLE VALUE %s", inner);
        break;
    }
    case FREYA_TYPE_DYNAMIC: {
        char inner[256];
        size_t j;
        snprintf(buffer, size, "SHARED DYNAMIC %s%s%s",
                 type->module_alias == NULL ? "" : type->module_alias,
                 type->module_alias == NULL ? "" : ".",
                 type->struct_name == NULL ? "?" : type->struct_name);
        if (type->type_args.count > 0 &&
            (type->struct_name == NULL ||
             strstr(type->struct_name, " OF ") == NULL)) {
            used = strlen(buffer);
            if (used + 1 < size) {
                snprintf(buffer + used, size - used, " OF ");
            }
            for (j = 0; j < type->type_args.count; j++) {
                freya_ir_type_mangled_name(
                    *(FreyaIrType *const *)freya_vec_get(&type->type_args,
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
        if (type->type_args.count > 0 &&
            (type->struct_name == NULL ||
             strstr(type->struct_name, " OF ") == NULL)) {
            used = strlen(buffer);
            if (used + 1 < size) {
                snprintf(buffer + used, size - used, " OF ");
            }
            for (i = 0; i < type->type_args.count; i++) {
                char inner[256];
                freya_ir_type_mangled_name(
                    *(FreyaIrType *const *)freya_vec_get(&type->type_args, i),
                    inner, sizeof inner);
                used = strlen(buffer);
                if (used + 1 < size) {
                    snprintf(buffer + used, size - used, "%s%s",
                             i == 0 ? "" : (i == 1 && type->kind == FREYA_TYPE_MAP ? " TO " : " AND "), inner);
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
