#ifndef FREYA_C_LAYOUT_H
#define FREYA_C_LAYOUT_H

#include "freya/ast.h"
#include "freya/ir.h"

/* C layout of a repr(c) struct: field offsets follow C rules
   (each field aligned to its natural alignment, struct size
   rounded to the strictest field alignment). Only scalar,
   ptr, and nested repr(c) struct fields have a layout; the
   checker rejects the rest. The FFI passes repr(c) structs
   of at most 16 bytes by value.

   The checker computes layout over AST declarations and the
   VM over IR declarations; the field shapes are identical,
   so one macro generates both walks instead of copying the
   algorithm. */

static inline size_t freya_c_scalar_size(FreyaTypeKind kind) {
    switch (kind) {
    case FREYA_TYPE_INTEGER:
    case FREYA_TYPE_U64:
    case FREYA_TYPE_FLOAT:
    case FREYA_TYPE_PTR:
        return 8;
    case FREYA_TYPE_I32:
    case FREYA_TYPE_U32:
    case FREYA_TYPE_F32:
    case FREYA_TYPE_CHARACTER:
        return 4;
    case FREYA_TYPE_BOOLEAN:
        return 1;
    default:
        return 0;
    }
}

/* Size and alignment of a repr(c) struct, or 0 when a field
   has no C layout. offsets, when non-NULL, receives one
   offset per field (fields.count entries). Depth bounds
   recursive declarations, which the checker rejects first. */
#define FREYA_DEFINE_C_STRUCT_LAYOUT(name, Decl, Field, Lookup)      \
    static inline size_t name(const Decl *decl, Lookup lookup,       \
                              const void *context,                   \
                              size_t *alignment, size_t *offsets,    \
                              int depth) {                           \
        size_t offset = 0;                                           \
        size_t align = 1;                                            \
        size_t i;                                                    \
        if (decl == NULL || !decl->is_repr_c || depth > 16 ||        \
            decl->type_params.count > 0) {                           \
            return 0;                                                \
        }                                                            \
        for (i = 0; i < decl->fields.count; i++) {                   \
            const Field *field =                                     \
                (const Field *)freya_vec_get(&decl->fields, i);      \
            size_t field_size;                                       \
            size_t field_align;                                      \
            if (field->type->kind == FREYA_TYPE_STRUCT) {            \
                const Decl *nested =                                 \
                    lookup(context, field->type->struct_name);       \
                field_size = name(nested, lookup, context,           \
                                  &field_align, NULL, depth + 1);    \
                if (field_size == 0) {                               \
                    return 0;                                        \
                }                                                    \
            } else {                                                 \
                field_size = freya_c_scalar_size(field->type->kind); \
                if (field_size == 0) {                               \
                    return 0;                                        \
                }                                                    \
                field_align = field_size;                            \
            }                                                        \
            offset = (offset + field_align - 1) / field_align *      \
                     field_align;                                    \
            if (offsets != NULL) {                                   \
                offsets[i] = offset;                                 \
            }                                                        \
            offset += field_size;                                    \
            if (field_align > align) {                               \
                align = field_align;                                 \
            }                                                        \
        }                                                            \
        if (alignment != NULL) {                                     \
            *alignment = align;                                      \
        }                                                            \
        return (offset + align - 1) / align * align;                 \
    }

typedef const FreyaStructDecl *(*FreyaStructLookup)(
    const void *context, const char *name);
typedef const FreyaIrStructDecl *(*FreyaIrStructLookup)(
    const void *context, const char *name);

FREYA_DEFINE_C_STRUCT_LAYOUT(freya_c_struct_layout, FreyaStructDecl,
                             FreyaStructField, FreyaStructLookup)
FREYA_DEFINE_C_STRUCT_LAYOUT(freya_ir_c_struct_layout,
                             FreyaIrStructDecl, FreyaIrStructField,
                             FreyaIrStructLookup)

#endif
