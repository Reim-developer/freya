#ifndef FREYA_C_LAYOUT_H
#define FREYA_C_LAYOUT_H

#include "freya/ast.h"
#include "freya/ir.h"

/* Declared layout of a structure carrying a REPRESENTATION
   annotation. C follows C rules: each field aligned to its
   natural alignment, fields in declaration order, size
   rounded to the strictest field alignment. PACKED places
   fields sequentially with alignment 1 and no padding.
   TRANSPARENT has exactly one field and shares that field's
   size and alignment. A nested structure field uses its own
   declared layout, so a PACKED structure inside a C structure
   keeps its packed bytes at an offset aligned to 1, and a C
   structure inside a PACKED structure keeps its internal
   padding at a sequential offset. Only scalar, pointer, and
   nested represented structure fields have a layout; the
   checker rejects the rest at a FOREIGN boundary.
 *
 * The checker computes layout over AST declarations and the
   VM over monomorphized IR declarations; the field shapes
   are identical, so one macro generates both walks instead
   of copying the algorithm. */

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

/* Largest represented structure that may cross a FOREIGN
   boundary, in bytes. The bound keeps every marshaling
   buffer and stack copy fixed-size; a larger structure is a
   plain checker error at the boundary. */
#define FREYA_FOREIGN_STRUCT_MAX_BYTES 64

/* Size and alignment of a represented structure, or 0 when a
   field has no declared layout. offsets, when non-NULL,
   receives one offset per field (fields.count entries).
   Depth bounds recursive declarations, which the checker
   rejects first. A generic declaration has no layout until
   monomorphized, so type_params must be empty. */
#define FREYA_DEFINE_STRUCT_LAYOUT(name, Decl, Field, Lookup)        \
    static inline size_t name(const Decl *decl, Lookup lookup,       \
                              const void *context,                   \
                              size_t *alignment, size_t *offsets,    \
                              int depth) {                           \
        size_t offset = 0;                                           \
        size_t align = 1;                                            \
        size_t i;                                                    \
        if (decl == NULL ||                                          \
            decl->representation == FREYA_REPR_NONE ||               \
            decl->is_class || depth > 32 ||                          \
            decl->type_params.count > 0) {                           \
            return 0;                                                \
        }                                                            \
        if (decl->representation == FREYA_REPR_TRANSPARENT &&        \
            decl->fields.count != 1) {                               \
            return 0;                                                \
        }                                                            \
        for (i = 0; i < decl->fields.count; i++) {                   \
            const Field *field =                                     \
                (const Field *)freya_vec_get(&decl->fields, i);      \
            size_t field_size;                                       \
            size_t field_align;                                      \
            if (field->is_reference) {                               \
                return 0;                                            \
            }                                                        \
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
            if (decl->representation == FREYA_REPR_C) {              \
                offset = (offset + field_align - 1) / field_align *  \
                         field_align;                                \
                if (field_align > align) {                           \
                    align = field_align;                             \
                }                                                    \
            } else if (decl->representation ==                       \
                       FREYA_REPR_TRANSPARENT) {                     \
                align = field_align;                                 \
            }                                                        \
            if (offsets != NULL) {                                   \
                offsets[i] = offset;                                 \
            }                                                        \
            offset += field_size;                                    \
        }                                                            \
        if (alignment != NULL) {                                     \
            *alignment = align;                                      \
        }                                                            \
        if (decl->representation == FREYA_REPR_C) {                  \
            return (offset + align - 1) / align * align;             \
        }                                                            \
        return offset;                                               \
    }

typedef const FreyaStructDecl *(*FreyaStructLookup)(
    const void *context, const char *name);
typedef const FreyaIrStructDecl *(*FreyaIrStructLookup)(
    const void *context, const char *name);

FREYA_DEFINE_STRUCT_LAYOUT(freya_struct_layout, FreyaStructDecl,
                           FreyaStructField, FreyaStructLookup)
FREYA_DEFINE_STRUCT_LAYOUT(freya_ir_struct_layout,
                           FreyaIrStructDecl, FreyaIrStructField,
                           FreyaIrStructLookup)

#endif
