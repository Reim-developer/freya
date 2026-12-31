#include "checker/internal.h"

#include <stdlib.h>

/* Pattern validation, exhaustiveness, and unreachable-arm checking.
   Exhaustiveness uses the standard pattern-matrix usefulness
   algorithm: an arm is unreachable when it is not useful with
   respect to the unguarded arms before it, and a match is
   exhaustive when a wildcard is not useful with respect to all
   unguarded arms. Guarded arms never contribute coverage. */

static const char *short_name(const char *name) {
    const char *dot = strrchr(name, '.');
    return dot == NULL ? name : dot + 1;
}

static int qualifier_matches(const char *qualifier, const char *decl_name) {
    size_t decl_len;
    size_t qualifier_len;
    if (strcmp(qualifier, decl_name) == 0) {
        return 1;
    }
    /* The internal name may carry a module prefix; also accept the
       unqualified suffix as written. */
    decl_len = strlen(decl_name);
    qualifier_len = strlen(qualifier);
    return decl_len > qualifier_len &&
           decl_name[decl_len - qualifier_len - 1] == '.' &&
           strcmp(decl_name + decl_len - qualifier_len, qualifier) == 0;
}

static FreyaType *substituted(FreyaChecker *checker, FreyaType *type,
                              const FreyaVec *params, const FreyaVec *args) {
    if (params->count > 0 && args->count == params->count) {
        return freya_checker_substitute_type(checker, type, params, args);
    }
    return type;
}

static void declare_pattern_binding(FreyaChecker *checker,
                                    FreyaPattern *pattern,
                                    FreyaType *type) {
    if (pattern->is_reference) {
        freya_checker_reference_kind_allowed(
            checker, type, pattern->span,
            "a reference pattern binding");
    }
    freya_checker_declare_symbol_shadow(
        checker, pattern->name, type,
        pattern->is_mutable,
        pattern->is_reference, pattern->is_shadow, pattern->span,
        &pattern->is_captured, NULL);
}

static void validate_pattern(FreyaChecker *checker, FreyaPattern *pattern,
                             FreyaType *type);

static void validate_variant_pattern(FreyaChecker *checker,
                                     FreyaPattern *pattern,
                                     FreyaType *type) {
    const FreyaEnumDecl *decl;
    const FreyaEnumVariant *variant = NULL;
    size_t i;
    if (type->kind != FREYA_TYPE_ENUM) {
        char name_buffer[160];
        freya_checker_diag(checker, pattern->span, FREYA_DIAG_PATTERN_INVALID,
                           "variant pattern '%s' requires an enumeration value, "
                           "found %s",
                           pattern->name,
                           freya_type_name(type, name_buffer,
                                           sizeof name_buffer));
        return;
    }
    decl = freya_checker_find_enum(checker, type->struct_name);
    if (decl == NULL) {
        freya_checker_diag(checker, pattern->span,
            FREYA_DIAG_NAME_UNKNOWN_TYPE, "unknown enumeration '%s'",
                           type->struct_name);
        return;
    }
    if (pattern->module_alias != NULL) {
        freya_checker_diag(checker, pattern->span,
            FREYA_DIAG_MODULE_NOT_FOUND, "unknown module '%s'",
                           pattern->module_alias);
    }
    if (pattern->qualifier != NULL &&
        !qualifier_matches(pattern->qualifier, decl->name)) {
        freya_checker_diag(checker, pattern->span, FREYA_DIAG_PATTERN_INVALID,
                           "pattern enumeration '%s' does not match the "
                           "scrutinee enumeration '%s'",
                           pattern->qualifier, short_name(decl->name));
    }
    for (i = 0; i < decl->variants.count; i++) {
        const FreyaEnumVariant *candidate =
            (const FreyaEnumVariant *)freya_vec_get(&decl->variants, i);
        if (strcmp(candidate->name, pattern->name) == 0) {
            variant = candidate;
            pattern->variant_index = i;
            break;
        }
    }
    if (variant == NULL) {
        freya_checker_diag(checker, pattern->span,
            FREYA_DIAG_NAME_UNKNOWN_MEMBER,
                           "enumeration '%s' has no variant '%s'",
                           short_name(decl->name), pattern->name);
        return;
    }
    if (variant->payload == NULL) {
        if (pattern->sub != NULL) {
            freya_checker_diag(checker, pattern->span,
                FREYA_DIAG_PATTERN_INVALID,
                               "variant '%s' has no payload to match",
                               pattern->name);
        }
        return;
    }
    if (pattern->sub != NULL) {
        FreyaType *payload = substituted(checker, variant->payload,
                                         &decl->type_params,
                                         &type->type_args);
        validate_pattern(checker, pattern->sub, payload);
    }
}

static void validate_struct_pattern(FreyaChecker *checker,
                                    FreyaPattern *pattern,
                                    FreyaType *type) {
    const FreyaStructDecl *decl;
    size_t i;
    size_t j;
    if (type->kind != FREYA_TYPE_STRUCT) {
        char name_buffer[160];
        freya_checker_diag(checker, pattern->span, FREYA_DIAG_PATTERN_INVALID,
                           "structure pattern '%s' requires a structure value, found %s",
                           pattern->name,
                           freya_type_name(type, name_buffer,
                                           sizeof name_buffer));
        return;
    }
    decl = freya_checker_find_struct(checker, type->struct_name);
    if (decl == NULL) {
        freya_checker_diag(checker, pattern->span,
            FREYA_DIAG_NAME_UNKNOWN_TYPE, "unknown structure '%s'",
                           type->struct_name);
        return;
    }
    if (pattern->module_alias != NULL) {
        freya_checker_diag(checker, pattern->span,
            FREYA_DIAG_MODULE_NOT_FOUND, "unknown module '%s'",
                           pattern->module_alias);
    }
    if (pattern->qualifier != NULL &&
        !qualifier_matches(pattern->qualifier, decl->name)) {
        freya_checker_diag(checker, pattern->span, FREYA_DIAG_PATTERN_INVALID,
                           "pattern structure '%s' does not match the "
                           "scrutinee structure '%s'",
                           pattern->qualifier, short_name(decl->name));
    }
    for (i = 0; i < pattern->fields.count; i++) {
        FreyaPatternField *field =
            (FreyaPatternField *)freya_vec_get(&pattern->fields, i);
        const FreyaStructField *decl_field = NULL;
        field->field_index = (size_t)-1;
        for (j = 0; j < decl->fields.count; j++) {
            const FreyaStructField *candidate =
                (const FreyaStructField *)freya_vec_get(&decl->fields, j);
            if (strcmp(candidate->name, field->name) == 0) {
                decl_field = candidate;
                field->field_index = j;
                break;
            }
        }
        if (decl_field == NULL) {
            freya_checker_diag(checker, field->span,
                FREYA_DIAG_NAME_UNKNOWN_MEMBER,
                               "structure '%s' has no field '%s'",
                               short_name(decl->name), field->name);
            continue;
        }
        if (!freya_checker_field_accessible(checker, decl,
                                            decl_field->is_pub)) {
            freya_checker_diag_private_member(checker, field->span,
                                              "field", decl->name,
                                              decl_field->name,
                                              decl->is_class);
        }
        for (j = 0; j < i; j++) {
            const FreyaPatternField *earlier =
                (const FreyaPatternField *)freya_vec_get(&pattern->fields,
                                                         j);
            if (earlier->field_index == field->field_index) {
                freya_checker_diag(checker, field->span,
                    FREYA_DIAG_NAME_DUPLICATE,
                                   "field '%s' is matched twice in the "
                                   "structure pattern",
                                   field->name);
            }
        }
        validate_pattern(
            checker, field->pattern,
            substituted(checker, decl_field->type, &decl->type_params,
                        &type->type_args));
    }
    if (!pattern->has_rest) {
        for (j = 0; j < decl->fields.count; j++) {
            const FreyaStructField *decl_field =
                (const FreyaStructField *)freya_vec_get(&decl->fields, j);
            int listed = 0;
            for (i = 0; i < pattern->fields.count; i++) {
                const FreyaPatternField *field =
                    (const FreyaPatternField *)freya_vec_get(
                        &pattern->fields, i);
                if (field->field_index == j) {
                    listed = 1;
                }
            }
            if (!listed) {
                freya_checker_diag(
                    checker, pattern->span, FREYA_DIAG_PATTERN_INVALID,
                    "structure pattern does not match field '%s' of '%s'; add the field or '..' to ignore the rest",
                    decl_field->name, short_name(decl->name));
            }
        }
    }
}

static void validate_pattern(FreyaChecker *checker, FreyaPattern *pattern,
                             FreyaType *type) {
    size_t i;
    pattern->type = type;
    if (type->kind == FREYA_TYPE_ERROR) {
        return;
    }
    switch (pattern->kind) {
    case FREYA_PATTERN_WILDCARD:
        break;
    case FREYA_PATTERN_BINDING:
        declare_pattern_binding(checker, pattern, type);
        break;
    case FREYA_PATTERN_NAME: {
        /* A bare name is a variant pattern when the scrutinee enum
           has a variant of that name; otherwise it binds. */
        const FreyaEnumDecl *decl =
            type->kind == FREYA_TYPE_ENUM
                ? freya_checker_find_enum(checker, type->struct_name)
                : NULL;
        int is_variant = 0;
        if (decl != NULL) {
            for (i = 0; i < decl->variants.count; i++) {
                const FreyaEnumVariant *candidate =
                    (const FreyaEnumVariant *)freya_vec_get(
                        &decl->variants, i);
                if (strcmp(candidate->name, pattern->name) == 0) {
                    is_variant = 1;
                    pattern->variant_index = i;
                    break;
                }
            }
        }
        if (is_variant) {
            pattern->kind = FREYA_PATTERN_VARIANT;
        } else {
            freya_checker_diag(
                checker, pattern->span, FREYA_DIAG_PARSE_UNEXPECTED,
                "every binding declares MUTABLE or IMMUTABLE, "
                "then VALUE or REFERENCE");
            pattern->kind = FREYA_PATTERN_BINDING;
            declare_pattern_binding(checker, pattern, type);
        }
        break;
    }
    case FREYA_PATTERN_AT:
        declare_pattern_binding(checker, pattern, type);
        validate_pattern(checker, pattern->sub, type);
        break;
    case FREYA_PATTERN_LITERAL:
        if (type->kind != pattern->literal_kind) {
            char name_buffer[160];
            freya_checker_diag(
                checker, pattern->span, FREYA_DIAG_PATTERN_INVALID,
                "literal pattern does not match the scrutinee type %s",
                freya_type_name(type, name_buffer, sizeof name_buffer));
        }
        break;
    case FREYA_PATTERN_RANGE: {
        int64_t lo;
        int64_t hi;
        int64_t domain_lo = type->kind == FREYA_TYPE_I32 ? INT32_MIN
                            : type->kind == FREYA_TYPE_U32 ? 0
                                                           : INT64_MIN;
        int64_t domain_hi = type->kind == FREYA_TYPE_I32 ? INT32_MAX
                            : type->kind == FREYA_TYPE_U32
                                ? (int64_t)UINT32_MAX
                                : INT64_MAX;
        if ((type->kind != FREYA_TYPE_INTEGER &&
             type->kind != FREYA_TYPE_I32 &&
             type->kind != FREYA_TYPE_U32) ||
            pattern->literal_kind != type->kind) {
            char name_buffer[160];
            freya_checker_diag(
                checker, pattern->span, FREYA_DIAG_PATTERN_INVALID,
                "range pattern requires an integer, i32, or u32 value "
                "with bounds of the same type, found %s",
                freya_type_name(type, name_buffer, sizeof name_buffer));
            break;
        }
        lo = pattern->has_lo ? pattern->lo : domain_lo;
        hi = !pattern->has_hi ? domain_hi
             : pattern->inclusive ? pattern->hi
                                  : pattern->hi - 1;
        if (pattern->has_hi && !pattern->inclusive &&
            pattern->hi == INT64_MIN) {
            hi = INT64_MIN;
            lo = INT64_MAX;
        }
        if (lo > hi) {
            freya_checker_diag(checker, pattern->span,
                FREYA_DIAG_PATTERN_INVALID,
                               "range pattern is empty");
        }
        break;
    }
    case FREYA_PATTERN_VARIANT:
        validate_variant_pattern(checker, pattern, type);
        break;
    case FREYA_PATTERN_STRUCT:
        validate_struct_pattern(checker, pattern, type);
        break;
    case FREYA_PATTERN_TUPLE:
        if (type->kind != FREYA_TYPE_TUPLE) {
            char name_buffer[160];
            freya_checker_diag(
                checker, pattern->span, FREYA_DIAG_PATTERN_INVALID,
                "tuple pattern requires a tuple value, found %s",
                freya_type_name(type, name_buffer, sizeof name_buffer));
            break;
        }
        if (pattern->elems.count != type->params.count) {
            freya_checker_diag(
                checker, pattern->span, FREYA_DIAG_PATTERN_INVALID,
                "tuple pattern has %zu element(s) but the scrutinee "
                "tuple has %zu",
                pattern->elems.count, type->params.count);
            break;
        }
        for (i = 0; i < pattern->elems.count; i++) {
            validate_pattern(
                checker,
                *(FreyaPattern **)freya_vec_get(&pattern->elems, i),
                *(FreyaType **)freya_vec_get(&type->params, i));
        }
        break;
    }
}

/* Usefulness over pattern matrices. Rows and the query are arrays
   of pattern columns with a parallel array of column types. */

typedef struct {
    FreyaChecker *checker;
    size_t steps;
    int too_complex;
} Usefulness;

#define FREYA_MAX_USEFULNESS_STEPS 200000

static FreyaPattern *wildcard_pattern(Usefulness *ctx, FreyaType *type) {
    FreyaPattern *pattern =
        (FreyaPattern *)freya_arena_alloc(ctx->checker->arena,
                                         sizeof *pattern);
    memset(pattern, 0, sizeof *pattern);
    pattern->kind = FREYA_PATTERN_WILDCARD;
    pattern->type = type;
    pattern->variant_index = (size_t)-1;
    freya_vec_init(&pattern->fields, sizeof(FreyaPatternField));
    freya_vec_init(&pattern->elems, sizeof(FreyaPattern *));
    return pattern;
}

static const FreyaPattern *unwrap_pattern(const FreyaPattern *pattern) {
    while (pattern->kind == FREYA_PATTERN_AT) {
        pattern = pattern->sub;
    }
    return pattern;
}

static int is_wildcard(const FreyaPattern *pattern) {
    const FreyaPattern *inner = unwrap_pattern(pattern);
    return inner->kind == FREYA_PATTERN_WILDCARD ||
           inner->kind == FREYA_PATTERN_BINDING;
}

/* Constructor arity and argument types for one constructor of a
   column type. For enums ctor is the variant index; for boolean it is
   0 or 1; tuple and struct have the single constructor 0. */
static size_t ctor_arity(Usefulness *ctx, FreyaType *type, size_t ctor,
                         FreyaType **arg_types) {
    FreyaChecker *checker = ctx->checker;
    size_t i;
    switch (type->kind) {
    case FREYA_TYPE_ENUM: {
        const FreyaEnumDecl *decl =
            freya_checker_find_enum(checker, type->struct_name);
        const FreyaEnumVariant *variant;
        if (decl == NULL || ctor >= decl->variants.count) {
            return 0;
        }
        variant = (const FreyaEnumVariant *)freya_vec_get(&decl->variants,
                                                          ctor);
        if (variant->payload == NULL) {
            return 0;
        }
        arg_types[0] = substituted(checker, variant->payload,
                                   &decl->type_params, &type->type_args);
        return 1;
    }
    case FREYA_TYPE_TUPLE:
        for (i = 0; i < type->params.count; i++) {
            arg_types[i] =
                *(FreyaType **)freya_vec_get(&type->params, i);
        }
        return type->params.count;
    case FREYA_TYPE_STRUCT: {
        const FreyaStructDecl *decl =
            freya_checker_find_struct(checker, type->struct_name);
        if (decl == NULL) {
            return 0;
        }
        for (i = 0; i < decl->fields.count; i++) {
            const FreyaStructField *field =
                (const FreyaStructField *)freya_vec_get(&decl->fields, i);
            arg_types[i] = substituted(checker, field->type,
                                       &decl->type_params,
                                       &type->type_args);
        }
        return decl->fields.count;
    }
    default:
        return 0;
    }
}

static size_t ctor_count(Usefulness *ctx, FreyaType *type) {
    switch (type->kind) {
    case FREYA_TYPE_ENUM: {
        const FreyaEnumDecl *decl =
            freya_checker_find_enum(ctx->checker, type->struct_name);
        return decl == NULL ? 0 : decl->variants.count;
    }
    case FREYA_TYPE_BOOLEAN:
        return 2;
    default:
        return 1;
    }
}

/* The constructor index of a non-wildcard pattern, or SIZE_MAX for
   literal patterns handled by value. */
static size_t pattern_ctor(const FreyaPattern *pattern) {
    const FreyaPattern *inner = unwrap_pattern(pattern);
    switch (inner->kind) {
    case FREYA_PATTERN_VARIANT:
        return inner->variant_index;
    case FREYA_PATTERN_LITERAL:
        return inner->boolean_value ? 1 : 0;
    case FREYA_PATTERN_STRUCT:
    case FREYA_PATTERN_TUPLE:
        return 0;
    default:
        return (size_t)-1;
    }
}

/* Subpatterns of a constructor pattern, in constructor argument
   order; missing struct fields become wildcards. */
static void pattern_subpatterns(Usefulness *ctx,
                                const FreyaPattern *pattern,
                                FreyaType *type, size_t arity,
                                FreyaType **arg_types,
                                FreyaPattern **out) {
    const FreyaPattern *inner = unwrap_pattern(pattern);
    size_t i;
    for (i = 0; i < arity; i++) {
        out[i] = wildcard_pattern(ctx, arg_types[i]);
    }
    switch (inner->kind) {
    case FREYA_PATTERN_VARIANT:
        if (arity == 1 && inner->sub != NULL) {
            out[0] = inner->sub;
        }
        break;
    case FREYA_PATTERN_TUPLE:
        for (i = 0; i < arity && i < inner->elems.count; i++) {
            out[i] = *(FreyaPattern **)freya_vec_get(&inner->elems, i);
        }
        break;
    case FREYA_PATTERN_STRUCT:
        for (i = 0; i < inner->fields.count; i++) {
            const FreyaPatternField *field =
                (const FreyaPatternField *)freya_vec_get(&inner->fields,
                                                         i);
            if (field->field_index < arity) {
                out[field->field_index] = field->pattern;
            }
        }
        break;
    default:
        (void)type;
        break;
    }
}

typedef struct {
    FreyaPattern **rows; /* nrows * ncols */
    size_t nrows;
} Matrix;

static FreyaPattern **alloc_row(Usefulness *ctx, size_t ncols) {
    return (FreyaPattern **)freya_arena_alloc(
        ctx->checker->arena,
        (ncols == 0 ? 1 : ncols) * sizeof(FreyaPattern *));
}

/* Specializes the matrix to one constructor of the first column. */
static Matrix specialize_ctor(Usefulness *ctx, FreyaPattern **rows,
                              size_t nrows, size_t ncols, FreyaType *type,
                              size_t ctor, size_t arity,
                              FreyaType **arg_types) {
    Matrix out;
    size_t new_cols = arity + ncols - 1;
    size_t r;
    out.rows = alloc_row(ctx, (nrows == 0 ? 1 : nrows) * new_cols);
    out.nrows = 0;
    for (r = 0; r < nrows; r++) {
        FreyaPattern *first = rows[r * ncols];
        FreyaPattern **dest = out.rows + out.nrows * new_cols;
        size_t i;
        if (is_wildcard(first)) {
            for (i = 0; i < arity; i++) {
                dest[i] = wildcard_pattern(ctx, arg_types[i]);
            }
        } else if (pattern_ctor(first) == ctor) {
            pattern_subpatterns(ctx, first, type, arity, arg_types, dest);
        } else {
            continue;
        }
        if (ncols > 1) {
            memcpy(dest + arity, rows + r * ncols + 1,
                   (ncols - 1) * sizeof *dest);
        }
        out.nrows++;
    }
    return out;
}

/* The default matrix: wildcard first columns with the column
   dropped. */
static Matrix default_matrix(Usefulness *ctx, FreyaPattern **rows,
                             size_t nrows, size_t ncols) {
    Matrix out;
    size_t r;
    out.rows = alloc_row(ctx, (nrows == 0 ? 1 : nrows) * (ncols - 1));
    out.nrows = 0;
    for (r = 0; r < nrows; r++) {
        if (!is_wildcard(rows[r * ncols])) {
            continue;
        }
        if (ncols > 1) {
            memcpy(out.rows + out.nrows * (ncols - 1),
                   rows + r * ncols + 1,
                   (ncols - 1) * sizeof *out.rows);
        }
        out.nrows++;
    }
    return out;
}

static int integer_pattern_contains(const FreyaPattern *pattern, int64_t value) {
    const FreyaPattern *inner = unwrap_pattern(pattern);
    if (inner->kind == FREYA_PATTERN_LITERAL) {
        return inner->integer_value == value;
    }
    if (inner->kind == FREYA_PATTERN_RANGE) {
        if (inner->has_lo && value < inner->lo) {
            return 0;
        }
        if (inner->has_hi &&
            (inner->inclusive ? value > inner->hi : value >= inner->hi)) {
            return 0;
        }
        return 1;
    }
    return is_wildcard(pattern);
}

/* Specializes an integer column to one representative value, or a
   string/float column to one literal (case_pattern NULL means any
   other value). The column is dropped. */
static Matrix specialize_value(Usefulness *ctx, FreyaPattern **rows,
                               size_t nrows, size_t ncols, int is_integer,
                               int64_t integer_value,
                               const FreyaPattern *case_pattern) {
    Matrix out;
    size_t r;
    out.rows = alloc_row(ctx, (nrows == 0 ? 1 : nrows) * (ncols - 1));
    out.nrows = 0;
    for (r = 0; r < nrows; r++) {
        FreyaPattern *first = rows[r * ncols];
        const FreyaPattern *inner = unwrap_pattern(first);
        int keep;
        if (is_wildcard(first)) {
            keep = 1;
        } else if (is_integer) {
            keep = integer_pattern_contains(first, integer_value);
        } else if (case_pattern == NULL ||
                   inner->kind != FREYA_PATTERN_LITERAL) {
            keep = 0;
        } else if (inner->literal_kind == FREYA_TYPE_STRING) {
            keep = inner->text_length == case_pattern->text_length &&
                   memcmp(inner->text, case_pattern->text,
                          inner->text_length) == 0;
        } else if (inner->literal_kind == FREYA_TYPE_U64) {
            keep = inner->uint_value == case_pattern->uint_value;
        } else if (inner->literal_kind == FREYA_TYPE_CHARACTER) {
            keep = inner->integer_value == case_pattern->integer_value;
        } else {
            keep = inner->float_value == case_pattern->float_value;
        }
        if (!keep) {
            continue;
        }
        if (ncols > 1) {
            memcpy(out.rows + out.nrows * (ncols - 1),
                   rows + r * ncols + 1,
                   (ncols - 1) * sizeof *out.rows);
        }
        out.nrows++;
    }
    return out;
}

/* Representative integer values partitioning the domain by every
   interval endpoint in the column. */
static size_t integer_representatives(Usefulness *ctx, FreyaPattern **rows,
                                  size_t nrows, size_t ncols,
                                  const FreyaPattern *query,
                                  FreyaTypeKind domain, int64_t **out) {
    int64_t *reps = (int64_t *)freya_arena_alloc(
        ctx->checker->arena, (2 * nrows + 4) * sizeof(int64_t));
    size_t count = 0;
    size_t r;
    size_t i;
    size_t j;
    reps[count++] = domain == FREYA_TYPE_I32 ? INT32_MIN
                    : domain == FREYA_TYPE_U32 ? 0
                                               : INT64_MIN;
    for (r = 0; r <= nrows; r++) {
        const FreyaPattern *pattern =
            r < nrows ? unwrap_pattern(rows[r * ncols])
                      : (query == NULL ? NULL : unwrap_pattern(query));
        int64_t lo;
        int64_t hi;
        if (pattern == NULL) {
            continue;
        }
        if (pattern->kind == FREYA_PATTERN_LITERAL) {
            lo = hi = pattern->integer_value;
        } else if (pattern->kind == FREYA_PATTERN_RANGE) {
            lo = pattern->has_lo ? pattern->lo
                 : domain == FREYA_TYPE_I32 ? INT32_MIN
                 : domain == FREYA_TYPE_U32 ? 0
                                            : INT64_MIN;
            hi = !pattern->has_hi
                     ? (domain == FREYA_TYPE_I32 ? INT32_MAX
                        : domain == FREYA_TYPE_U32
                            ? (int64_t)UINT32_MAX
                            : INT64_MAX)
                     : pattern->inclusive ? pattern->hi
                                          : pattern->hi - 1;
            if (pattern->has_hi && !pattern->inclusive &&
                pattern->hi == INT64_MIN) {
                continue;
            }
        } else {
            continue;
        }
        if (lo > hi) {
            continue;
        }
        reps[count++] = lo;
        if (hi < INT64_MAX) {
            reps[count++] = hi + 1;
        }
    }
    for (i = 0; i < count; i++) {
        for (j = i + 1; j < count;) {
            if (reps[j] == reps[i]) {
                reps[j] = reps[--count];
            } else {
                j++;
            }
        }
    }
    *out = reps;
    return count;
}

/* Appends formatted text to a fixed buffer, clamping used to the
   buffer size. snprintf returns the would-be length, so adding
   it unchecked lets used pass the end and the next call write
   out of bounds; a truncated witness is fine, it only feeds a
   diagnostic. */
static void append_format(char *buffer, size_t size, size_t *used,
                          const char *format, ...) {
    va_list args;
    int written;
    if (*used >= size) {
        return;
    }
    va_start(args, format);
    written = vsnprintf(buffer + *used, size - *used, format, args);
    va_end(args);
    if (written < 0) {
        return;
    }
    *used += (size_t)written < size - *used
                 ? (size_t)written
                 : size - *used - 1;
}

static char *witness_string(Usefulness *ctx, const char *text) {
    return freya_arena_strdup(ctx->checker->arena, text);
}

static char *ctor_witness(Usefulness *ctx, FreyaType *type, size_t ctor,
                          size_t arity, char **sub_witnesses) {
    char buffer[1024];
    size_t used = 0;
    size_t i;
    buffer[0] = '\0';
    switch (type->kind) {
    case FREYA_TYPE_ENUM: {
        const FreyaEnumDecl *decl =
            freya_checker_find_enum(ctx->checker, type->struct_name);
        const FreyaEnumVariant *variant =
            decl == NULL ? NULL
                         : (const FreyaEnumVariant *)freya_vec_get(
                               &decl->variants, ctor);
        append_format(buffer, sizeof buffer, &used, "%s",
                      variant == NULL ? "_" : variant->name);
        if (arity == 1) {
            append_format(buffer, sizeof buffer, &used, "(%s)",
                          sub_witnesses[0]);
        }
        break;
    }
    case FREYA_TYPE_BOOLEAN:
        snprintf(buffer, sizeof buffer, "%s", ctor ? "TRUE" : "FALSE");
        break;
    case FREYA_TYPE_TUPLE:
        append_format(buffer, sizeof buffer, &used, "(");
        for (i = 0; i < arity; i++) {
            append_format(buffer, sizeof buffer, &used, "%s%s",
                          i == 0 ? "" : ", ", sub_witnesses[i]);
        }
        append_format(buffer, sizeof buffer, &used, "%s)",
                      arity == 1 ? "," : "");
        break;
    case FREYA_TYPE_STRUCT: {
        const FreyaStructDecl *decl =
            freya_checker_find_struct(ctx->checker, type->struct_name);
        append_format(buffer, sizeof buffer, &used, "%s { ",
                      decl == NULL ? "_" : short_name(decl->name));
        for (i = 0; i < arity && decl != NULL; i++) {
            const FreyaStructField *field =
                (const FreyaStructField *)freya_vec_get(&decl->fields, i);
            append_format(buffer, sizeof buffer, &used, "%s%s: %s",
                          i == 0 ? "" : ", ", field->name,
                          sub_witnesses[i]);
        }
        append_format(buffer, sizeof buffer, &used, " }");
        break;
    }
    default:
        snprintf(buffer, sizeof buffer, "_");
        break;
    }
    return witness_string(ctx, buffer);
}

static char *literal_witness(Usefulness *ctx,
                             const FreyaPattern *pattern) {
    char buffer[512];
    if (pattern->literal_kind == FREYA_TYPE_STRING) {
        size_t used = 0;
        size_t i;
        append_format(buffer, sizeof buffer, &used, "\"");
        for (i = 0; i < pattern->text_length && used + 4 < sizeof buffer;
             i++) {
            char c = pattern->text[i];
            if (c == '"' || c == '\\' || c == '\n') {
                append_format(buffer, sizeof buffer, &used, "\\%c",
                              c == '\n' ? 'n' : c);
            } else {
                buffer[used++] = c;
                buffer[used] = '\0';
            }
        }
        append_format(buffer, sizeof buffer, &used, "\"");
    } else if (pattern->literal_kind == FREYA_TYPE_FLOAT ||
               pattern->literal_kind == FREYA_TYPE_F32) {
        snprintf(buffer, sizeof buffer, "%g", pattern->float_value);
    } else if (pattern->literal_kind == FREYA_TYPE_CHARACTER) {
        snprintf(buffer, sizeof buffer, "'%c'",
                 pattern->integer_value >= 32 && pattern->integer_value < 127
                     ? (char)pattern->integer_value
                     : '?');
    } else if (pattern->literal_kind == FREYA_TYPE_U64) {
        snprintf(buffer, sizeof buffer, "%llu",
                 (unsigned long long)pattern->uint_value);
    } else if (pattern->literal_kind == FREYA_TYPE_BOOLEAN) {
        snprintf(buffer, sizeof buffer, "%s",
                 pattern->boolean_value ? "TRUE" : "FALSE");
    } else {
        snprintf(buffer, sizeof buffer, "%lld",
                 (long long)pattern->integer_value);
    }
    return witness_string(ctx, buffer);
}

/* Returns 1 when the query row matches some value no matrix row
   matches, filling witness columns; 0 when not useful; -1 when the
   step cap is exceeded. */
static int useful(Usefulness *ctx, FreyaPattern **rows, size_t nrows,
                  FreyaPattern **query, FreyaType **types, size_t ncols,
                  char **witness) {
    FreyaPattern *first;
    FreyaType *type;
    size_t i;
    if (++ctx->steps > FREYA_MAX_USEFULNESS_STEPS) {
        ctx->too_complex = 1;
        return -1;
    }
    if (ncols == 0) {
        return nrows == 0;
    }
    first = query[0];
    type = types[0];
    if (!is_wildcard(first)) {
        if (type->kind == FREYA_TYPE_INTEGER ||
            type->kind == FREYA_TYPE_I32 ||
            type->kind == FREYA_TYPE_U32) {
            int64_t *reps;
            size_t rep_count =
                integer_representatives(ctx, rows, nrows, ncols, first,
                                    type->kind, &reps);
            for (i = 0; i < rep_count; i++) {
                Matrix spec;
                int result;
                if (!integer_pattern_contains(first, reps[i])) {
                    continue;
                }
                spec = specialize_value(ctx, rows, nrows, ncols, 1,
                                        reps[i], NULL);
                result = useful(ctx, spec.rows, spec.nrows, query + 1,
                                types + 1, ncols - 1, witness + 1);
                if (result != 0) {
                    char buffer[64];
                    snprintf(buffer, sizeof buffer, "%lld",
                             (long long)reps[i]);
                    witness[0] = witness_string(ctx, buffer);
                    return result;
                }
            }
            return 0;
        }
        if (type->kind == FREYA_TYPE_STRING ||
            type->kind == FREYA_TYPE_FLOAT ||
            type->kind == FREYA_TYPE_F32 ||
            type->kind == FREYA_TYPE_U64 ||
            type->kind == FREYA_TYPE_CHARACTER) {
            const FreyaPattern *inner = unwrap_pattern(first);
            Matrix spec = specialize_value(ctx, rows, nrows, ncols, 0, 0,
                                           inner);
            int result = useful(ctx, spec.rows, spec.nrows, query + 1,
                                types + 1, ncols - 1, witness + 1);
            if (result != 0) {
                witness[0] = literal_witness(ctx, inner);
            }
            return result;
        }
        {
            size_t ctor = pattern_ctor(first);
            FreyaType *arg_types[256];
            size_t arity = ctor_arity(ctx, type, ctor, arg_types);
            Matrix spec = specialize_ctor(ctx, rows, nrows, ncols, type,
                                          ctor, arity, arg_types);
            FreyaPattern **spec_query =
                alloc_row(ctx, arity + ncols - 1);
            FreyaType **spec_types = (FreyaType **)freya_arena_alloc(
                ctx->checker->arena,
                (arity + ncols == 0 ? 1 : arity + ncols - 1) *
                    sizeof(FreyaType *));
            char **spec_witness = (char **)freya_arena_alloc(
                ctx->checker->arena,
                (arity + ncols == 0 ? 1 : arity + ncols - 1) *
                    sizeof(char *));
            int result;
            pattern_subpatterns(ctx, first, type, arity, arg_types,
                                spec_query);
            memcpy(spec_types, arg_types,
                   arity * sizeof *spec_types);
            if (ncols > 1) {
                memcpy(spec_query + arity, query + 1,
                       (ncols - 1) * sizeof *spec_query);
                memcpy(spec_types + arity, types + 1,
                       (ncols - 1) * sizeof *spec_types);
            }
            result = useful(ctx, spec.rows, spec.nrows, spec_query,
                            spec_types, arity + ncols - 1, spec_witness);
            if (result != 0) {
                witness[0] =
                    ctor_witness(ctx, type, ctor, arity, spec_witness);
                if (ncols > 1) {
                    memcpy(witness + 1, spec_witness + arity,
                           (ncols - 1) * sizeof *witness);
                }
            }
            return result;
        }
    }
    /* Wildcard query: split by the constructors present. */
    if (type->kind == FREYA_TYPE_INTEGER ||
            type->kind == FREYA_TYPE_I32 ||
            type->kind == FREYA_TYPE_U32) {
        int64_t *reps;
        size_t rep_count =
            integer_representatives(ctx, rows, nrows, ncols, NULL,
                                    type->kind, &reps);
        for (i = 0; i < rep_count; i++) {
            Matrix spec = specialize_value(ctx, rows, nrows, ncols, 1,
                                           reps[i], NULL);
            int result = useful(ctx, spec.rows, spec.nrows, query + 1,
                                types + 1, ncols - 1, witness + 1);
            if (result != 0) {
                char buffer[64];
                snprintf(buffer, sizeof buffer, "%lld",
                         (long long)reps[i]);
                witness[0] = witness_string(ctx, buffer);
                return result;
            }
        }
        return 0;
    }
    if (type->kind == FREYA_TYPE_STRING ||
        type->kind == FREYA_TYPE_FLOAT ||
        type->kind == FREYA_TYPE_F32 ||
        type->kind == FREYA_TYPE_U64 ||
            type->kind == FREYA_TYPE_CHARACTER) {
        size_t r;
        for (r = 0; r <= nrows; r++) {
            const FreyaPattern *case_pattern = NULL;
            Matrix spec;
            int result;
            if (r < nrows) {
                const FreyaPattern *inner =
                    unwrap_pattern(rows[r * ncols]);
                size_t earlier;
                int duplicate = 0;
                if (inner->kind != FREYA_PATTERN_LITERAL) {
                    continue;
                }
                for (earlier = 0; earlier < r; earlier++) {
                    const FreyaPattern *other =
                        unwrap_pattern(rows[earlier * ncols]);
                    if (other->kind == FREYA_PATTERN_LITERAL &&
                        ((type->kind == FREYA_TYPE_STRING &&
                          other->text_length == inner->text_length &&
                          memcmp(other->text, inner->text,
                                 inner->text_length) == 0) ||
                         ((type->kind == FREYA_TYPE_FLOAT ||
                           type->kind == FREYA_TYPE_F32) &&
                          other->float_value == inner->float_value) ||
                         (type->kind == FREYA_TYPE_U64 &&
                          other->uint_value == inner->uint_value) ||
                         (type->kind == FREYA_TYPE_CHARACTER &&
                          other->integer_value == inner->integer_value))) {
                        duplicate = 1;
                    }
                }
                if (duplicate) {
                    continue;
                }
                case_pattern = inner;
            }
            spec = specialize_value(ctx, rows, nrows, ncols, 0, 0,
                                    case_pattern);
            result = useful(ctx, spec.rows, spec.nrows, query + 1,
                            types + 1, ncols - 1, witness + 1);
            if (result != 0) {
                witness[0] = case_pattern == NULL
                                 ? witness_string(ctx, "_")
                                 : literal_witness(ctx, case_pattern);
                return result;
            }
        }
        return 0;
    }
    {
        size_t total = ctor_count(ctx, type);
        size_t present_count = 0;
        size_t ctor;
        int *present = (int *)freya_arena_alloc(
            ctx->checker->arena, (total == 0 ? 1 : total) * sizeof(int));
        size_t r;
        memset(present, 0, (total == 0 ? 1 : total) * sizeof(int));
        for (r = 0; r < nrows; r++) {
            FreyaPattern *row_first = rows[r * ncols];
            if (!is_wildcard(row_first)) {
                size_t row_ctor = pattern_ctor(row_first);
                if (row_ctor < total && !present[row_ctor]) {
                    present[row_ctor] = 1;
                    present_count++;
                }
            }
        }
        if (present_count < total) {
            Matrix spec = default_matrix(ctx, rows, nrows, ncols);
            int result = useful(ctx, spec.rows, spec.nrows, query + 1,
                                types + 1, ncols - 1, witness + 1);
            if (result != 0) {
                for (ctor = 0; ctor < total; ctor++) {
                    if (!present[ctor]) {
                        FreyaType *arg_types[256];
                        size_t arity =
                            ctor_arity(ctx, type, ctor, arg_types);
                        char *subs[256];
                        for (i = 0; i < arity; i++) {
                            subs[i] = witness_string(ctx, "_");
                        }
                        witness[0] =
                            ctor_witness(ctx, type, ctor, arity, subs);
                        break;
                    }
                }
            }
            return result;
        }
        for (ctor = 0; ctor < total; ctor++) {
            FreyaType *arg_types[256];
            size_t arity = ctor_arity(ctx, type, ctor, arg_types);
            Matrix spec = specialize_ctor(ctx, rows, nrows, ncols, type,
                                          ctor, arity, arg_types);
            FreyaPattern **spec_query =
                alloc_row(ctx, arity + ncols - 1);
            FreyaType **spec_types = (FreyaType **)freya_arena_alloc(
                ctx->checker->arena,
                (arity + ncols == 0 ? 1 : arity + ncols - 1) *
                    sizeof(FreyaType *));
            char **spec_witness = (char **)freya_arena_alloc(
                ctx->checker->arena,
                (arity + ncols == 0 ? 1 : arity + ncols - 1) *
                    sizeof(char *));
            int result;
            memcpy(spec_types, arg_types,
                   arity * sizeof *spec_types);
            for (i = 0; i < arity; i++) {
                spec_query[i] = wildcard_pattern(ctx, arg_types[i]);
            }
            if (ncols > 1) {
                memcpy(spec_query + arity, query + 1,
                       (ncols - 1) * sizeof *spec_query);
                memcpy(spec_types + arity, types + 1,
                       (ncols - 1) * sizeof *spec_types);
            }
            result = useful(ctx, spec.rows, spec.nrows, spec_query,
                            spec_types, arity + ncols - 1, spec_witness);
            if (result != 0) {
                witness[0] =
                    ctor_witness(ctx, type, ctor, arity, spec_witness);
                if (ncols > 1) {
                    memcpy(witness + 1, spec_witness + arity,
                           (ncols - 1) * sizeof *witness);
                }
                return result;
            }
        }
        return 0;
    }
}

FreyaType *freya_checker_check_match_arms(FreyaChecker *checker,
                                          FreyaExpr *scrutinee_expr,
                                          FreyaType *scrutinee,
                                          FreyaVec *arms,
                                          FreyaType *expected,
                                          int is_expr, FreyaSpan span,
                                          int *all_return_out) {
    FreyaType *result = expected;
    int all_return = arms->count > 0;
    unsigned char *match_entry =
        freya_checker_constructor_snapshot(checker);
    unsigned char **match_exits = (unsigned char **)
        freya_arena_alloc(
            checker->arena,
            (arms->count == 0 ? 1 : arms->count) *
                sizeof(unsigned char *));
    int *match_returns = (int *)freya_arena_alloc(
        checker->arena,
        (arms->count == 0 ? 1 : arms->count) * sizeof(int));
    if (scrutinee_expr != NULL) {
        size_t arm_index;
        for (arm_index = 0; arm_index < arms->count; arm_index++) {
            FreyaMatchArm *arm =
                (FreyaMatchArm *)freya_vec_get(arms, arm_index);
            if (freya_checker_pattern_has_reference(arm->pattern)) {
                freya_checker_mark_reference_place(
                    checker, scrutinee_expr, scrutinee, 0,
                    "a match with a reference pattern binding");
                break;
            }
        }
    }
    int *pattern_valid = (int *)freya_arena_alloc(
        checker->arena, (arms->count == 0 ? 1 : arms->count) * sizeof(int));
    size_t i;
    if (all_return_out != NULL) {
        *all_return_out = 0;
    }
    if (arms->count == 0) {
        freya_checker_diag(checker, span,
            FREYA_DIAG_PATTERN_INVALID, "match has no arms");
    }
    for (i = 0; i < arms->count; i++) {
        FreyaMatchArm *arm = (FreyaMatchArm *)freya_vec_get(arms, i);
        size_t mark;
        freya_checker_constructor_restore(checker, match_entry);
        mark = freya_checker_scope_enter(checker);
        size_t diags_before = checker->diags->items.count;
        validate_pattern(checker, arm->pattern, scrutinee);
        pattern_valid[i] =
            checker->diags->items.count == diags_before &&
            scrutinee->kind != FREYA_TYPE_ERROR;
        if (arm->guard != NULL) {
            FreyaType *guard_type =
                freya_checker_check_expr(checker, arm->guard, NULL);
            if (guard_type->kind != FREYA_TYPE_BOOLEAN &&
                guard_type->kind != FREYA_TYPE_ERROR) {
                char name_buffer[160];
                freya_checker_diag(checker, arm->guard->span,
                    FREYA_DIAG_PATTERN_INVALID,
                                   "match guard must be boolean, found %s",
                                   freya_type_name(guard_type, name_buffer,
                                                   sizeof name_buffer));
            }
        }
        if (is_expr) {
            FreyaType *arm_type =
                freya_checker_check_expr(checker, arm->value, result);
            if (result == NULL) {
                result = arm_type;
            } else {
                freya_checker_expect_type(checker, arm->value->span, result,
                                          arm_type,
                                          "match arm type mismatch");
            }
        } else {
            int arm_returns =
                freya_checker_check_block(checker, &arm->body);
            match_returns[i] = arm_returns;
            if (!arm_returns) {
                all_return = 0;
            }
        }
        match_exits[i] =
            freya_checker_constructor_snapshot(checker);
        freya_checker_scope_leave(checker, mark);
    }
    /* A non-exhaustive match is diagnosed below, so the
       fallthrough paths are exactly the arm exits. */
    freya_checker_constructor_merge(checker, match_entry,
                                    match_exits, match_returns,
                                    arms->count, 0);
    /* Unreachable arms and exhaustiveness, when every pattern
       validated. */
    {
        int all_valid = scrutinee->kind != FREYA_TYPE_ERROR;
        Usefulness ctx;
        FreyaPattern **rows;
        size_t nrows = 0;
        FreyaType *types[1];
        for (i = 0; i < arms->count; i++) {
            if (!pattern_valid[i]) {
                all_valid = 0;
            }
        }
        if (all_valid && arms->count > 0) {
            ctx.checker = checker;
            ctx.steps = 0;
            ctx.too_complex = 0;
            rows = alloc_row(&ctx, arms->count);
            types[0] = scrutinee;
            for (i = 0; i < arms->count && !ctx.too_complex; i++) {
                FreyaMatchArm *arm =
                    (FreyaMatchArm *)freya_vec_get(arms, i);
                FreyaPattern *query[1];
                char *witness[1];
                int result_useful;
                query[0] = arm->pattern;
                witness[0] = NULL;
                result_useful =
                    useful(&ctx, rows, nrows, query, types, 1, witness);
                if (result_useful == 0) {
                    freya_checker_diag(checker, arm->span,
                        FREYA_DIAG_PATTERN_UNREACHABLE,
                                       "match arm is unreachable");
                }
                if (arm->guard == NULL) {
                    rows[nrows++] = arm->pattern;
                }
            }
            if (!ctx.too_complex) {
                FreyaPattern *query[1];
                char *witness[1];
                int result_useful;
                query[0] = wildcard_pattern(&ctx, scrutinee);
                witness[0] = NULL;
                result_useful =
                    useful(&ctx, rows, nrows, query, types, 1, witness);
                if (result_useful == 1) {
                    freya_checker_diag(
                        checker, span, FREYA_DIAG_PATTERN_NON_EXHAUSTIVE,
                        "match is not exhaustive: pattern `%s` is not "
                        "covered",
                        witness[0] == NULL ? "_" : witness[0]);
                }
            }
            if (ctx.too_complex) {
                freya_checker_diag(
                    checker, span, FREYA_DIAG_PATTERN_INVALID,
                    "match is too complex to check for exhaustiveness");
            }
        }
    }
    if (all_return_out != NULL) {
        *all_return_out = all_return;
    }
    if (is_expr) {
        if (result == NULL) {
            return freya_checker_error_type(checker, span);
        }
        return result;
    }
    return freya_checker_make_type(checker, FREYA_TYPE_VOID, span);
}
