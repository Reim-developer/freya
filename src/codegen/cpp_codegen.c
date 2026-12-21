#include "codegen/internal.h"
#include "runtime_embed.h"

/* Driver, reachability, type mapping, declarations and generated
   helpers for the C++20 backend. See internal.h for the split. */

void cpp_buf_init(CppBuf *buf) {
    /* data is never NULL: callers pass it to %s formatting. */
    buf->data = (char *)malloc(1);
    if (buf->data == NULL) {
        fputs("freya: out of memory\n", stderr);
        exit(2);
    }
    buf->data[0] = '\0';
    buf->length = 0;
    buf->capacity = 1;
}

void cpp_buf_free(CppBuf *buf) {
    free(buf->data);
    buf->data = NULL;
    buf->length = 0;
    buf->capacity = 0;
}

static void buf_reserve(CppBuf *buf, size_t extra) {
    if (buf->length + extra + 1 > buf->capacity) {
        size_t capacity = buf->capacity == 0 ? 4096 : buf->capacity;
        while (capacity < buf->length + extra + 1) capacity *= 2;
        buf->data = (char *)realloc(buf->data, capacity);
        if (buf->data == NULL) {
            fputs("freya: out of memory\n", stderr);
            exit(2);
        }
        buf->capacity = capacity;
    }
}

void cpp_buf_putn(CppBuf *buf, const char *text, size_t length) {
    buf_reserve(buf, length);
    memcpy(buf->data + buf->length, text, length);
    buf->length += length;
    buf->data[buf->length] = '\0';
}

void cpp_buf_puts(CppBuf *buf, const char *text) {
    cpp_buf_putn(buf, text, strlen(text));
}

void cpp_buf_printf(CppBuf *buf, const char *format, ...) {
    char stack[1024];
    va_list args;
    int needed;
    va_start(args, format);
    needed = vsnprintf(stack, sizeof stack, format, args);
    va_end(args);
    if (needed < 0) return;
    if ((size_t)needed < sizeof stack) {
        cpp_buf_putn(buf, stack, (size_t)needed);
        return;
    }
    buf_reserve(buf, (size_t)needed);
    va_start(args, format);
    vsnprintf(buf->data + buf->length, (size_t)needed + 1, format,
              args);
    va_end(args);
    buf->length += (size_t)needed;
}

CppBuf *cpp_out(Codegen *gen) {
    return &gen->buffers[gen->buffer_depth];
}

void cpp_emit(Codegen *gen, const char *format, ...) {
    char stack[2048];
    va_list args;
    int needed;
    va_start(args, format);
    needed = vsnprintf(stack, sizeof stack, format, args);
    va_end(args);
    if (needed < 0) return;
    if ((size_t)needed < sizeof stack) {
        cpp_buf_putn(cpp_out(gen), stack, (size_t)needed);
        return;
    }
    {
        char *heap = (char *)malloc((size_t)needed + 1);
        if (heap == NULL) {
            fputs("freya: out of memory\n", stderr);
            exit(2);
        }
        va_start(args, format);
        vsnprintf(heap, (size_t)needed + 1, format, args);
        va_end(args);
        cpp_buf_putn(cpp_out(gen), heap, (size_t)needed);
        free(heap);
    }
}

void cpp_line(Codegen *gen, const char *format, ...) {
    char stack[2048];
    va_list args;
    int needed;
    int i;
    for (i = 0; i < gen->indent; i++) cpp_buf_puts(cpp_out(gen), "    ");
    va_start(args, format);
    needed = vsnprintf(stack, sizeof stack, format, args);
    va_end(args);
    if (needed >= 0 && (size_t)needed < sizeof stack) {
        cpp_buf_putn(cpp_out(gen), stack, (size_t)needed);
    } else if (needed >= 0) {
        char *heap = (char *)malloc((size_t)needed + 1);
        if (heap == NULL) {
            fputs("freya: out of memory\n", stderr);
            exit(2);
        }
        va_start(args, format);
        vsnprintf(heap, (size_t)needed + 1, format, args);
        va_end(args);
        cpp_buf_putn(cpp_out(gen), heap, (size_t)needed);
        free(heap);
    }
    cpp_buf_puts(cpp_out(gen), "\n");
}

void cpp_push_buffer(Codegen *gen) {
    gen->buffer_depth++;
    cpp_buf_init(cpp_out(gen));
}

char *cpp_pop_buffer(Codegen *gen) {
    CppBuf *buf = cpp_out(gen);
    char *text = buf->data == NULL
                     ? freya_arena_strdup(gen->arena, "")
                     : freya_arena_strndup(gen->arena, buf->data,
                                           buf->length);
    cpp_buf_free(buf);
    gen->buffer_depth--;
    return text;
}

char *cpp_format(Codegen *gen, const char *format, ...) {
    char stack[2048];
    va_list args;
    int needed;
    va_start(args, format);
    needed = vsnprintf(stack, sizeof stack, format, args);
    va_end(args);
    if (needed < 0) return freya_arena_strdup(gen->arena, "");
    if ((size_t)needed < sizeof stack) {
        return freya_arena_strndup(gen->arena, stack, (size_t)needed);
    }
    {
        char *heap = (char *)malloc((size_t)needed + 1);
        char *copy;
        if (heap == NULL) {
            fputs("freya: out of memory\n", stderr);
            exit(2);
        }
        va_start(args, format);
        vsnprintf(heap, (size_t)needed + 1, format, args);
        va_end(args);
        copy = freya_arena_strndup(gen->arena, heap, (size_t)needed);
        free(heap);
        return copy;
    }
}

void cpp_error(Codegen *gen, FreyaSpan span, const char *format,
               ...) {
    char stack[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(stack, sizeof stack, format, args);
    va_end(args);
    gen->diags->current_file = gen->current_file;
    freya_diag_add(gen->arena, gen->diags, span, "%s", stack);
    gen->failed = 1;
}

/* A C++ string literal for arbitrary bytes. Non-ASCII bytes are
   hex-escaped so the generated file is plain ASCII and compiles
   identically under MSVC code pages. */
char *cpp_escape_string(Codegen *gen, const char *bytes,
                        size_t length) {
    CppBuf buf;
    size_t i;
    char *result;
    cpp_buf_init(&buf);
    cpp_buf_puts(&buf, "\"");
    for (i = 0; i < length; i++) {
        unsigned char c = (unsigned char)bytes[i];
        if (c == '"') {
            cpp_buf_puts(&buf, "\\\"");
        } else if (c == '\\') {
            cpp_buf_puts(&buf, "\\\\");
        } else if (c == '\n') {
            cpp_buf_puts(&buf, "\\n");
        } else if (c == '\r') {
            cpp_buf_puts(&buf, "\\r");
        } else if (c == '\t') {
            cpp_buf_puts(&buf, "\\t");
        } else if (c >= 0x20 && c < 0x7F) {
            cpp_buf_putn(&buf, bytes + i, 1);
        } else {
            cpp_buf_printf(&buf, "\\x%02x", c);
            /* A hex escape would swallow a following hex digit;
               close and reopen the literal instead. */
            if (i + 1 < length) {
                unsigned char next = (unsigned char)bytes[i + 1];
                if ((next >= '0' && next <= '9') ||
                    (next >= 'a' && next <= 'f') ||
                    (next >= 'A' && next <= 'F')) {
                    cpp_buf_puts(&buf, "\" \"");
                }
            }
        }
    }
    cpp_buf_puts(&buf, "\"");
    result = freya_arena_strndup(gen->arena, buf.data, buf.length);
    cpp_buf_free(&buf);
    return result;
}

char *cpp_span(Codegen *gen, FreyaSpan span) {
    const char *file = gen->current_file != NULL
                           ? gen->current_file
                           : gen->entry_path;
    if (file == NULL) file = "";
    return cpp_format(gen, "frt::Span{%s, %zu, %zu}",
                      cpp_escape_string(gen, file, strlen(file)),
                      span.line, span.column);
}

char *cpp_temp(Codegen *gen, const char *prefix) {
    return cpp_format(gen, "%s_%d", prefix, gen->temp_counter++);
}

int cpp_find_function(Codegen *gen, const char *name) {
    size_t i;
    if (name == NULL) return -1;
    for (i = 0; i < gen->program->functions.count; i++) {
        FreyaFunction *function = (FreyaFunction *)freya_vec_get(
            &gen->program->functions, i);
        if (strcmp(function->name, name) == 0) return (int)i;
    }
    return -1;
}

int cpp_find_struct(Codegen *gen, const char *name) {
    size_t i;
    if (name == NULL) return -1;
    for (i = 0; i < gen->program->structs.count; i++) {
        FreyaStructDecl *decl = (FreyaStructDecl *)freya_vec_get(
            &gen->program->structs, i);
        if (strcmp(decl->name, name) == 0) return (int)i;
    }
    return -1;
}

int cpp_find_enum(Codegen *gen, const char *name) {
    size_t i;
    if (name == NULL) return -1;
    for (i = 0; i < gen->program->enums.count; i++) {
        FreyaEnumDecl *decl = (FreyaEnumDecl *)freya_vec_get(
            &gen->program->enums, i);
        if (strcmp(decl->name, name) == 0) return (int)i;
    }
    return -1;
}

/* A substituted generic type may carry the bare declaration
   name with concrete type arguments (Option with [int]) where
   the monomorphized declaration is named Option<int>. */
int cpp_find_struct_type(Codegen *gen, FreyaType *type) {
    int index = cpp_find_struct(gen, type->struct_name);
    char mangled[512];
    if (index >= 0 || type->type_args.count == 0) return index;
    freya_type_mangled_name(type, mangled, sizeof mangled);
    return cpp_find_struct(gen, mangled);
}

int cpp_find_enum_type(Codegen *gen, FreyaType *type) {
    int index = cpp_find_enum(gen, type->struct_name);
    char mangled[512];
    if (index >= 0 || type->type_args.count == 0) return index;
    freya_type_mangled_name(type, mangled, sizeof mangled);
    return cpp_find_enum(gen, mangled);
}


const FreyaConstDecl *cpp_find_constant(Codegen *gen,
                                        const char *name) {
    size_t i;
    if (name == NULL) return NULL;
    for (i = 0; i < gen->program->constants.count; i++) {
        const FreyaConstDecl *decl =
            (const FreyaConstDecl *)freya_vec_get(
                &gen->program->constants, i);
        if (strcmp(decl->name, name) == 0) return decl;
    }
    return NULL;
}

FreyaFunction *cpp_function_at(Codegen *gen, int index) {
    return (FreyaFunction *)freya_vec_get(&gen->program->functions,
                                          (size_t)index);
}

FreyaStructDecl *cpp_struct_at(Codegen *gen, int index) {
    return (FreyaStructDecl *)freya_vec_get(&gen->program->structs,
                                            (size_t)index);
}

FreyaEnumDecl *cpp_enum_at(Codegen *gen, int index) {
    return (FreyaEnumDecl *)freya_vec_get(&gen->program->enums,
                                          (size_t)index);
}

void cpp_type_list_add(Codegen *gen, CppTypeList *list,
                       FreyaType *type) {
    size_t i;
    if (type == NULL) return;
    for (i = 0; i < list->count; i++) {
        if (freya_type_equal(list->items[i], type)) return;
    }
    if (list->count == list->capacity) {
        list->capacity = list->capacity == 0 ? 16 : list->capacity * 2;
        list->items = (FreyaType **)realloc(
            list->items, list->capacity * sizeof *list->items);
        if (list->items == NULL) {
            fputs("freya: out of memory\n", stderr);
            exit(2);
        }
    }
    list->items[list->count++] = type;
    (void)gen;
}

int cpp_type_list_index(CppTypeList *list, FreyaType *type) {
    size_t i;
    for (i = 0; i < list->count; i++) {
        if (freya_type_equal(list->items[i], type)) return (int)i;
    }
    return -1;
}

int cpp_dyn_index(Codegen *gen, FreyaType *type) {
    size_t i;
    for (i = 0; i < gen->dyn_count; i++) {
        if (freya_type_equal(gen->dyn_types[i], type)) return (int)i;
    }
    if (gen->dyn_count == gen->dyn_capacity) {
        gen->dyn_capacity =
            gen->dyn_capacity == 0 ? 8 : gen->dyn_capacity * 2;
        gen->dyn_types = (FreyaType **)realloc(
            gen->dyn_types, gen->dyn_capacity * sizeof *gen->dyn_types);
        if (gen->dyn_types == NULL) {
            fputs("freya: out of memory\n", stderr);
            exit(2);
        }
    }
    gen->dyn_types[gen->dyn_count] = type;
    return (int)gen->dyn_count++;
}

static int type_needs_generated_hash(FreyaType *type) {
    size_t i;
    switch (type->kind) {
    case FREYA_TYPE_ENUM:
    case FREYA_TYPE_RANGE:
        return 1;
    case FREYA_TYPE_TUPLE:
        for (i = 0; i < type->params.count; i++) {
            if (type_needs_generated_hash(
                    *(FreyaType **)freya_vec_get(&type->params, i))) {
                return 1;
            }
        }
        return type->params.count > 0;
    default:
        return 0;
    }
}

void cpp_demand_hash(Codegen *gen, FreyaType *type) {
    size_t i;
    if (!type_needs_generated_hash(type)) return;
    cpp_type_list_add(gen, &gen->hash_types, type);
    cpp_demand_eq(gen, type);
    if (type->kind == FREYA_TYPE_TUPLE) {
        for (i = 0; i < type->params.count; i++) {
            cpp_demand_hash(
                gen, *(FreyaType **)freya_vec_get(&type->params, i));
        }
    }
    if (type->kind == FREYA_TYPE_ENUM) {
        int index = cpp_find_enum_type(gen, type);
        if (index >= 0) {
            FreyaEnumDecl *decl = cpp_enum_at(gen, index);
            for (i = 0; i < decl->variants.count; i++) {
                FreyaEnumVariant *variant =
                    (FreyaEnumVariant *)freya_vec_get(&decl->variants,
                                                      i);
                if (variant->payload != NULL) {
                    cpp_demand_hash(gen, variant->payload);
                }
            }
        }
    }
}

static void demand_subtypes(Codegen *gen, FreyaType *type,
                            void (*demand)(Codegen *, FreyaType *));

void cpp_demand_eq(Codegen *gen, FreyaType *type) {
    cpp_type_list_add(gen, &gen->eq_types, type);
    demand_subtypes(gen, type, cpp_demand_eq);
}

void cpp_demand_display(Codegen *gen, FreyaType *type) {
    cpp_type_list_add(gen, &gen->display_types, type);
    demand_subtypes(gen, type, cpp_demand_display);
}

void cpp_demand_deepcopy(Codegen *gen, FreyaType *type) {
    cpp_type_list_add(gen, &gen->deepcopy_types, type);
    demand_subtypes(gen, type, cpp_demand_deepcopy);
}

void cpp_demand_tojson(Codegen *gen, FreyaType *type) {
    cpp_type_list_add(gen, &gen->tojson_types, type);
    demand_subtypes(gen, type, cpp_demand_tojson);
}

void cpp_demand_fromjson(Codegen *gen, FreyaType *type) {
    cpp_type_list_add(gen, &gen->fromjson_types, type);
    demand_subtypes(gen, type, cpp_demand_fromjson);
}

void cpp_demand_getfield(Codegen *gen, FreyaType *type) {
    cpp_type_list_add(gen, &gen->getfield_types, type);
    cpp_demand_tojson(gen, type);
}

void cpp_demand_calldyn(Codegen *gen, FreyaType *type) {
    cpp_type_list_add(gen, &gen->calldyn_types, type);
}

void cpp_demand_callback(Codegen *gen, FreyaType *fn_type) {
    cpp_type_list_add(gen, &gen->callback_types, fn_type);
}

/* Registers every nested type a helper for `type` will call.
   Struct and enum fields are walked through their declarations;
   a visited set in the type list itself bounds recursion through
   recursive types because registration happens before descent in
   each demand function... except the descent here re-enters for
   an already-registered type. The depth cap keeps cyclic type
   graphs finite; helpers for types past the cap are demanded
   again when their own definition is emitted. */
static void demand_subtypes(Codegen *gen, FreyaType *type,
                            void (*demand)(Codegen *, FreyaType *)) {
    static int depth;
    size_t i;
    if (type == NULL || depth > 64) return;
    depth++;
    switch (type->kind) {
    case FREYA_TYPE_ARRAY:
    case FREYA_TYPE_ITERATOR:
    case FREYA_TYPE_FUTURE:
    case FREYA_TYPE_TASK:
    case FREYA_TYPE_CHANNEL:
    case FREYA_TYPE_JOIN_HANDLE:
    case FREYA_TYPE_CALLBACK:
    case FREYA_TYPE_CELL:
        if (type->elem != NULL) demand(gen, type->elem);
        break;
    case FREYA_TYPE_MAP:
    case FREYA_TYPE_SET:
    case FREYA_TYPE_DYN:
        for (i = 0; i < type->type_args.count; i++) {
            demand(gen,
                   *(FreyaType **)freya_vec_get(&type->type_args, i));
        }
        break;
    case FREYA_TYPE_TUPLE:
    case FREYA_TYPE_FUNCTION:
        for (i = 0; i < type->params.count; i++) {
            demand(gen,
                   *(FreyaType **)freya_vec_get(&type->params, i));
        }
        if (type->return_type != NULL) {
            demand(gen, type->return_type);
        }
        break;
    case FREYA_TYPE_STRUCT: {
        int index = cpp_find_struct_type(gen, type);
        if (index >= 0) {
            FreyaStructDecl *decl = cpp_struct_at(gen, index);
            for (i = 0; i < decl->fields.count; i++) {
                FreyaStructField *field =
                    (FreyaStructField *)freya_vec_get(&decl->fields,
                                                      i);
                demand(gen, field->type);
            }
        }
        break;
    }
    case FREYA_TYPE_ENUM: {
        int index = cpp_find_enum_type(gen, type);
        if (index >= 0) {
            FreyaEnumDecl *decl = cpp_enum_at(gen, index);
            for (i = 0; i < decl->variants.count; i++) {
                FreyaEnumVariant *variant =
                    (FreyaEnumVariant *)freya_vec_get(&decl->variants,
                                                      i);
                if (variant->payload != NULL) {
                    demand(gen, variant->payload);
                }
            }
        }
        break;
    }
    default:
        break;
    }
    depth--;
}

int cpp_type_is_option(FreyaType *type) {
    return type != NULL && type->kind == FREYA_TYPE_ENUM &&
           type->struct_name != NULL &&
           (strcmp(type->struct_name, "Option") == 0 ||
            strncmp(type->struct_name, "Option<", 7) == 0);
}

int cpp_type_is_result(FreyaType *type) {
    return type != NULL && type->kind == FREYA_TYPE_ENUM &&
           type->struct_name != NULL &&
           (strcmp(type->struct_name, "Result") == 0 ||
            strncmp(type->struct_name, "Result<", 7) == 0);
}

char *cpp_type(Codegen *gen, FreyaType *type) {
    size_t i;
    CppBuf buf;
    char *result;
    if (type == NULL) return freya_arena_strdup(gen->arena, "void");
    switch (type->kind) {
    case FREYA_TYPE_VOID:
        return freya_arena_strdup(gen->arena, "void");
    case FREYA_TYPE_INT:
        return freya_arena_strdup(gen->arena, "std::int64_t");
    case FREYA_TYPE_I32:
        return freya_arena_strdup(gen->arena, "std::int32_t");
    case FREYA_TYPE_U32:
        return freya_arena_strdup(gen->arena, "std::uint32_t");
    case FREYA_TYPE_U64:
        return freya_arena_strdup(gen->arena, "std::uint64_t");
    case FREYA_TYPE_FLOAT:
        return freya_arena_strdup(gen->arena, "double");
    case FREYA_TYPE_F32:
        return freya_arena_strdup(gen->arena, "float");
    case FREYA_TYPE_BOOL:
        return freya_arena_strdup(gen->arena, "bool");
    case FREYA_TYPE_CHAR:
        return freya_arena_strdup(gen->arena, "char32_t");
    case FREYA_TYPE_STRING:
        return freya_arena_strdup(gen->arena, "std::string");
    case FREYA_TYPE_RANGE:
        return freya_arena_strdup(gen->arena, "frt::Range");
    case FREYA_TYPE_PTR:
        return freya_arena_strdup(gen->arena, "void*");
    case FREYA_TYPE_ARRAY:
        return cpp_format(gen, "frt::Array<%s>",
                          cpp_type(gen, type->elem));
    case FREYA_TYPE_ITERATOR:
        return cpp_format(gen, "frt::Iter<%s>",
                          cpp_type(gen, type->elem));
    case FREYA_TYPE_FUTURE:
        return cpp_format(gen, "frt::Future<%s>",
                          cpp_type(gen, type->elem));
    case FREYA_TYPE_TASK:
        return cpp_format(gen, "frt::Task<%s>",
                          cpp_type(gen, type->elem));
    case FREYA_TYPE_CHANNEL:
        return cpp_format(gen, "frt::Channel<%s>",
                          cpp_type(gen, type->elem));
    case FREYA_TYPE_JOIN_HANDLE:
        return cpp_format(gen, "frt::JoinHandle<%s>",
                          cpp_type(gen, type->elem));
    case FREYA_TYPE_CELL:
        return cpp_format(gen, "std::shared_ptr<%s>",
                          cpp_type(gen, type->elem));
    case FREYA_TYPE_CALLBACK:
        cpp_type_list_add(gen, &gen->callback_types, type->elem);
        return cpp_format(gen, "frt::Callback<%s>",
                          cpp_type(gen, type->elem));
    case FREYA_TYPE_MAP: {
        FreyaType *key =
            *(FreyaType **)freya_vec_get(&type->type_args, 0);
        FreyaType *value =
            *(FreyaType **)freya_vec_get(&type->type_args, 1);
        cpp_demand_hash(gen, key);
        if (type_needs_generated_hash(key)) {
            int index = cpp_type_list_index(&gen->hash_types, key);
            return cpp_format(gen, "frt::Map<%s, %s, hash_%d, eqh_%d>",
                              cpp_type(gen, key),
                              cpp_type(gen, value), index, index);
        }
        return cpp_format(gen, "frt::Map<%s, %s>", cpp_type(gen, key),
                          cpp_type(gen, value));
    }
    case FREYA_TYPE_SET: {
        FreyaType *elem =
            *(FreyaType **)freya_vec_get(&type->type_args, 0);
        cpp_demand_hash(gen, elem);
        if (type_needs_generated_hash(elem)) {
            int index = cpp_type_list_index(&gen->hash_types, elem);
            return cpp_format(gen, "frt::Set<%s, hash_%d, eqh_%d>",
                              cpp_type(gen, elem), index, index);
        }
        return cpp_format(gen, "frt::Set<%s>", cpp_type(gen, elem));
    }
    case FREYA_TYPE_TUPLE:
        cpp_buf_init(&buf);
        cpp_buf_puts(&buf, "std::tuple<");
        for (i = 0; i < type->params.count; i++) {
            if (i > 0) cpp_buf_puts(&buf, ", ");
            cpp_buf_puts(&buf, cpp_type(gen, *(FreyaType **)freya_vec_get(
                                                 &type->params, i)));
        }
        cpp_buf_puts(&buf, ">");
        result = freya_arena_strndup(gen->arena, buf.data, buf.length);
        cpp_buf_free(&buf);
        return result;
    case FREYA_TYPE_FUNCTION:
        cpp_buf_init(&buf);
        cpp_buf_printf(&buf, "std::function<%s(",
                       cpp_type(gen, type->return_type));
        for (i = 0; i < type->params.count; i++) {
            if (i > 0) cpp_buf_puts(&buf, ", ");
            cpp_buf_puts(&buf, cpp_type(gen, *(FreyaType **)freya_vec_get(
                                                 &type->params, i)));
        }
        cpp_buf_puts(&buf, ")>");
        result = freya_arena_strndup(gen->arena, buf.data, buf.length);
        cpp_buf_free(&buf);
        return result;
    case FREYA_TYPE_STRUCT: {
        int index = cpp_find_struct_type(gen, type);
        if (index < 0) {
            cpp_error(gen, type->span,
                      "C++ code generation does not support the "
                      "unresolved struct type '%s'",
                      type->struct_name);
            return freya_arena_strdup(gen->arena, "void");
        }
        return cpp_format(gen, "st_%d", index);
    }
    case FREYA_TYPE_ENUM: {
        int index = cpp_find_enum_type(gen, type);
        if (index < 0) {
            cpp_error(gen, type->span,
                      "C++ code generation does not support the "
                      "unresolved enum type '%s'",
                      type->struct_name);
            return freya_arena_strdup(gen->arena, "void");
        }
        return cpp_format(gen, "en_%d", index);
    }
    case FREYA_TYPE_DYN:
        return cpp_format(gen, "dyn_%d", cpp_dyn_index(gen, type));
    default: {
        char name[256];
        freya_type_name(type, name, sizeof name);
        cpp_error(gen, type->span,
                  "C++ code generation does not support values of "
                  "type '%s' here",
                  name);
        return freya_arena_strdup(gen->arena, "void");
    }
    }
}

char *cpp_storage_type(Codegen *gen, FreyaType *type) {
    if (type != NULL && type->kind == FREYA_TYPE_VOID) {
        return freya_arena_strdup(gen->arena, "frt::Unit");
    }
    return cpp_type(gen, type);
}

/* Enum construction: en_N{tag, variant} with the payload placed
   by index, so duplicate payload types stay unambiguous. */
char *cpp_enum_make(Codegen *gen, FreyaType *enum_type,
                    size_t variant, const char *payload) {
    int index = cpp_find_enum_type(gen, enum_type);
    FreyaEnumDecl *decl = cpp_enum_at(gen, index);
    FreyaEnumVariant *entry =
        (FreyaEnumVariant *)freya_vec_get(&decl->variants, variant);
    if (entry->payload == NULL) {
        return cpp_format(gen, "en_%d{%zu, std::monostate{}}", index,
                          variant);
    }
    return cpp_format(
        gen,
        "en_%d{%zu, typename en_%d::Payload(std::in_place_index<%zu>, "
        "%s)}",
        index, variant, index, variant, payload);
}

const FreyaTraitDecl *cpp_find_trait(Codegen *gen, const char *name) {
    size_t i;
    if (name == NULL) return NULL;
    for (i = 0; i < gen->program->traits.count; i++) {
        const FreyaTraitDecl *decl =
            (const FreyaTraitDecl *)freya_vec_get(
                &gen->program->traits, i);
        if (strcmp(decl->name, name) == 0) return decl;
    }
    return NULL;
}

FreyaType *cpp_substitute_type(Codegen *gen, FreyaType *type,
                               FreyaVec *params, FreyaVec *args) {
    FreyaType *copy;
    size_t i;
    if (type == NULL) return NULL;
    if (type->kind == FREYA_TYPE_PARAM && type->struct_name != NULL) {
        for (i = 0; i < params->count && i < args->count; i++) {
            FreyaTypeParam *param = (FreyaTypeParam *)freya_vec_get(
                params, i);
            if (strcmp(param->name, type->struct_name) == 0) {
                return *(FreyaType **)freya_vec_get(args, i);
            }
        }
        return type;
    }
    copy = (FreyaType *)freya_arena_alloc(gen->arena, sizeof *copy);
    *copy = *type;
    copy->elem = cpp_substitute_type(gen, type->elem, params, args);
    copy->return_type =
        cpp_substitute_type(gen, type->return_type, params, args);
    freya_vec_init(&copy->type_args, sizeof(FreyaType *));
    for (i = 0; i < type->type_args.count; i++) {
        FREYA_VEC_PUSH(gen->arena, &copy->type_args, FreyaType *,
                       cpp_substitute_type(
                           gen,
                           *(FreyaType **)freya_vec_get(
                               &type->type_args, i),
                           params, args));
    }
    freya_vec_init(&copy->params, sizeof(FreyaType *));
    for (i = 0; i < type->params.count; i++) {
        FREYA_VEC_PUSH(gen->arena, &copy->params, FreyaType *,
                       cpp_substitute_type(
                           gen,
                           *(FreyaType **)freya_vec_get(&type->params,
                                                        i),
                           params, args));
    }
    return copy;
}

typedef struct {
    CppDynMethod *items;
    size_t count;
    size_t capacity;
    const char *seen[64];
    size_t seen_count;
} DynFlatten;

static void dyn_flatten_trait(Codegen *gen, DynFlatten *flat,
                              const FreyaTraitDecl *trait,
                              FreyaVec *args, int depth) {
    size_t i;
    size_t j;
    if (trait == NULL || depth > 32) return;
    for (i = 0; i < flat->seen_count; i++) {
        if (strcmp(flat->seen[i], trait->name) == 0) return;
    }
    if (flat->seen_count < 64) {
        flat->seen[flat->seen_count++] = trait->name;
    }
    /* Supertrait methods first, with this trait's arguments
       substituted into the supertrait bound. */
    for (i = 0; i < trait->supertraits.count; i++) {
        FreyaBound *bound = (FreyaBound *)freya_vec_get(
            &trait->supertraits, i);
        const FreyaTraitDecl *super =
            cpp_find_trait(gen, bound->trait_name);
        FreyaVec super_args;
        freya_vec_init(&super_args, sizeof(FreyaType *));
        for (j = 0; j < bound->type_args.count; j++) {
            FREYA_VEC_PUSH(
                gen->arena, &super_args, FreyaType *,
                cpp_substitute_type(
                    gen,
                    *(FreyaType **)freya_vec_get(&bound->type_args, j),
                    (FreyaVec *)&trait->type_params, args));
        }
        dyn_flatten_trait(gen, flat, super, &super_args, depth + 1);
    }
    for (i = 0; i < trait->methods.count; i++) {
        FreyaFunction *method = (FreyaFunction *)freya_vec_get(
            &trait->methods, i);
        CppDynMethod entry;
        size_t p;
        memset(&entry, 0, sizeof entry);
        entry.method = method;
        entry.trait_name = trait->name;
        entry.return_type = cpp_substitute_type(
            gen, method->return_type,
            (FreyaVec *)&trait->type_params, args);
        if (method->params.count > 0) {
            FreyaParam *self =
                (FreyaParam *)freya_vec_get(&method->params, 0);
            entry.var_self = self->is_var;
            entry.param_count = method->params.count - 1;
            entry.param_types = (FreyaType **)freya_arena_alloc(
                gen->arena,
                (entry.param_count == 0 ? 1 : entry.param_count) *
                    sizeof(FreyaType *));
            for (p = 0; p < entry.param_count; p++) {
                FreyaParam *param = (FreyaParam *)freya_vec_get(
                    &method->params, p + 1);
                entry.param_types[p] = cpp_substitute_type(
                    gen, param->type,
                    (FreyaVec *)&trait->type_params, args);
            }
        }
        if (flat->count == flat->capacity) {
            flat->capacity =
                flat->capacity == 0 ? 8 : flat->capacity * 2;
            flat->items = (CppDynMethod *)realloc(
                flat->items, flat->capacity * sizeof *flat->items);
            if (flat->items == NULL) {
                fputs("freya: out of memory\n", stderr);
                exit(2);
            }
        }
        flat->items[flat->count++] = entry;
    }
}

size_t cpp_dyn_methods(Codegen *gen, FreyaType *dyn_type,
                       CppDynMethod **out) {
    DynFlatten flat;
    const FreyaTraitDecl *trait =
        cpp_find_trait(gen, dyn_type->struct_name);
    memset(&flat, 0, sizeof flat);
    dyn_flatten_trait(gen, &flat, trait, &dyn_type->type_args, 0);
    *out = flat.items;
    return flat.count;
}

/* ----------------------------------------------------------------
   Reachability. Only declarations reachable from main are
   generated, so an unsupported primitive in an unused std
   function never rejects a program that does not call it.
   ---------------------------------------------------------------- */

static void walk_type(Codegen *gen, FreyaType *type);
static void walk_expr(Codegen *gen, FreyaExpr *expr);
static void walk_stmt(Codegen *gen, FreyaStmt *stmt);
static void walk_block(Codegen *gen, FreyaVec *body);
static void mark_function(Codegen *gen, int index);

static const char *unsupported_std_name(FreyaStdFn id) {
    switch (id) {
    case FREYA_STD_CRYPTO_SHA256:
        return "crypto.sha256";
    case FREYA_STD_CRYPTO_HMAC_SHA256:
        return "crypto.hmac_sha256";
    case FREYA_STD_TCP_CONNECT:
    case FREYA_STD_TCP_LISTEN:
    case FREYA_STD_TCP_ACCEPT:
    case FREYA_STD_TCP_READ:
    case FREYA_STD_TCP_WRITE:
    case FREYA_STD_TCP_CLOSE:
        return "std/tcp sockets";
    case FREYA_STD_HTTP_GET:
    case FREYA_STD_HTTPS_GET:
    case FREYA_STD_HTTPS_GET_CA:
    case FREYA_STD_ASYNC_HTTPS_GET:
    case FREYA_STD_ASYNC_HTTPS_GET_CA:
    case FREYA_STD_HTTP_REQUEST:
    case FREYA_STD_ASYNC_HTTP_REQUEST:
    case FREYA_STD_HTTP_REQUEST_FULL:
    case FREYA_STD_ASYNC_HTTP_REQUEST_FULL:
        return "std/https HTTP requests";
    default:
        return NULL;
    }
}

static void walk_type(Codegen *gen, FreyaType *type) {
    size_t i;
    if (type == NULL) return;
    switch (type->kind) {
    case FREYA_TYPE_STRUCT: {
        int index = cpp_find_struct_type(gen, type);
        if (index >= 0 && !gen->struct_reachable[index]) {
            FreyaStructDecl *decl = cpp_struct_at(gen, index);
            gen->struct_reachable[index] = 1;
            for (i = 0; i < decl->fields.count; i++) {
                walk_type(gen, ((FreyaStructField *)freya_vec_get(
                                    &decl->fields, i))
                                   ->type);
            }
        }
        break;
    }
    case FREYA_TYPE_ENUM: {
        int index = cpp_find_enum_type(gen, type);
        if (index >= 0 && !gen->enum_reachable[index]) {
            FreyaEnumDecl *decl = cpp_enum_at(gen, index);
            gen->enum_reachable[index] = 1;
            for (i = 0; i < decl->variants.count; i++) {
                walk_type(gen, ((FreyaEnumVariant *)freya_vec_get(
                                    &decl->variants, i))
                                   ->payload);
            }
        }
        break;
    }
    case FREYA_TYPE_DYN: {
        CppDynMethod *methods = NULL;
        size_t count;
        cpp_dyn_index(gen, type);
        count = cpp_dyn_methods(gen, type, &methods);
        for (i = 0; i < count; i++) {
            size_t p;
            walk_type(gen, methods[i].return_type);
            for (p = 0; p < methods[i].param_count; p++) {
                walk_type(gen, methods[i].param_types[p]);
            }
        }
        free(methods);
        break;
    }
    default:
        break;
    }
    walk_type(gen, type->elem);
    walk_type(gen, type->return_type);
    for (i = 0; i < type->type_args.count; i++) {
        walk_type(gen,
                  *(FreyaType **)freya_vec_get(&type->type_args, i));
    }
    for (i = 0; i < type->params.count; i++) {
        walk_type(gen,
                  *(FreyaType **)freya_vec_get(&type->params, i));
    }
}

static void walk_pattern(Codegen *gen, FreyaPattern *pattern) {
    size_t i;
    if (pattern == NULL) return;
    walk_type(gen, pattern->type);
    walk_pattern(gen, pattern->sub);
    for (i = 0; i < pattern->fields.count; i++) {
        walk_pattern(gen, ((FreyaPatternField *)freya_vec_get(
                               &pattern->fields, i))
                              ->pattern);
    }
    for (i = 0; i < pattern->elems.count; i++) {
        walk_pattern(gen, *(FreyaPattern **)freya_vec_get(
                              &pattern->elems, i));
    }
}

static void walk_expr(Codegen *gen, FreyaExpr *expr) {
    size_t i;
    if (expr == NULL) return;
    walk_type(gen, expr->type);
    walk_type(gen, expr->try_return);
    walk_type(gen, expr->reflect_type);
    for (i = 0; i < expr->type_args.count; i++) {
        walk_type(gen,
                  *(FreyaType **)freya_vec_get(&expr->type_args, i));
    }
    switch (expr->kind) {
    case FREYA_EXPR_MACRO_CALL:
        cpp_error(gen, expr->span,
                  "C++ code generation does not support the "
                  "unexpanded macro call '%s'",
                  expr->text != NULL ? expr->text : "?");
        break;
    case FREYA_EXPR_CALL: {
        const char *unsupported = unsupported_std_name(expr->std_id);
        if (unsupported != NULL) {
            cpp_error(gen, expr->span,
                      "C++ code generation does not support %s: "
                      "generated programs are a single C++20 file "
                      "and link no TLS, HTTP or cryptography "
                      "library, and that code is never hand-rolled",
                      unsupported);
        }
        if (expr->std_id == FREYA_STD_REFLECT_TYPE_NAMES ||
            expr->std_id == FREYA_STD_REFLECT_TYPE_INFO) {
            gen->uses_reflect_registry = 1;
        }
        if (expr->std_id == FREYA_STD_JSON_PARSE ||
            expr->std_id == FREYA_STD_JSON_STRINGIFY ||
            expr->std_id == FREYA_STD_REFLECT_TYPE_NAMES ||
            expr->std_id == FREYA_STD_REFLECT_TYPE_INFO ||
            expr->std_id == FREYA_STD_REFLECT_GET_FIELD ||
            expr->std_id == FREYA_STD_REFLECT_CALL_DYN ||
            expr->std_id == FREYA_STD_REFLECT_TO_JSON ||
            expr->std_id == FREYA_STD_REFLECT_FROM_JSON) {
            gen->uses_json_converters = 1;
        }
        if (expr->left != NULL &&
            expr->left->kind == FREYA_EXPR_NAME &&
            expr->std_id == FREYA_STD_NONE) {
            int index = cpp_find_function(gen, expr->left->text);
            if (index >= 0) mark_function(gen, index);
        }
        break;
    }
    case FREYA_EXPR_METHOD_CALL:
    case FREYA_EXPR_BINARY:
    case FREYA_EXPR_UNARY:
        if (expr->resolved_name != NULL) {
            int index = cpp_find_function(gen, expr->resolved_name);
            if (index >= 0) mark_function(gen, index);
        }
        break;
    case FREYA_EXPR_LAMBDA:
    case FREYA_EXPR_FUNCTION_REF: {
        const char *name = expr->resolved_name != NULL
                               ? expr->resolved_name
                               : expr->text;
        int index = cpp_find_function(gen, name);
        if (index >= 0) mark_function(gen, index);
        break;
    }
    case FREYA_EXPR_DYN_COERCE:
        for (i = 0; i < expr->dyn_vtable.count; i++) {
            FreyaDynVtableEntry *entry =
                (FreyaDynVtableEntry *)freya_vec_get(
                    &expr->dyn_vtable, i);
            size_t a;
            if (expr->dyn_mode == FREYA_DYN_CONCRETE ||
                expr->dyn_mode == FREYA_DYN_ABSTRACT) {
                int index = cpp_find_function(gen, entry->name);
                if (index >= 0) mark_function(gen, index);
            }
            for (a = 0; a < entry->type_args.count; a++) {
                walk_type(gen, *(FreyaType **)freya_vec_get(
                                   &entry->type_args, a));
            }
        }
        break;
    case FREYA_EXPR_NAME: {
        const FreyaConstDecl *decl = cpp_find_constant(
            gen, expr->resolved_name != NULL ? expr->resolved_name
                                             : expr->text);
        if (decl != NULL) {
            walk_type(gen, decl->type);
            walk_expr(gen, decl->value);
        }
        break;
    }
    default:
        break;
    }
    walk_expr(gen, expr->left);
    walk_expr(gen, expr->right);
    for (i = 0; i < expr->args.count; i++) {
        walk_expr(gen, *(FreyaExpr **)freya_vec_get(&expr->args, i));
    }
    for (i = 0; i < expr->fields.count; i++) {
        walk_expr(gen, ((FreyaFieldInit *)freya_vec_get(&expr->fields,
                                                        i))
                           ->value);
    }
    for (i = 0; i < expr->arms.count; i++) {
        FreyaMatchArm *arm =
            (FreyaMatchArm *)freya_vec_get(&expr->arms, i);
        walk_pattern(gen, arm->pattern);
        walk_expr(gen, arm->guard);
        walk_expr(gen, arm->value);
        walk_block(gen, &arm->body);
    }
    for (i = 0; i < expr->captures.count; i++) {
        walk_type(gen, ((FreyaCapture *)freya_vec_get(&expr->captures,
                                                      i))
                           ->type);
    }
}

static void walk_stmt(Codegen *gen, FreyaStmt *stmt) {
    size_t i;
    walk_type(gen, stmt->declared);
    for (i = 0; i < stmt->type_args.count; i++) {
        walk_type(gen,
                  *(FreyaType **)freya_vec_get(&stmt->type_args, i));
    }
    for (i = 0; i < stmt->bindings.count; i++) {
        walk_type(gen, ((FreyaBinding *)freya_vec_get(
                            &stmt->bindings, i))
                           ->type);
    }
    if (stmt->resolved_name != NULL) {
        int index = cpp_find_function(gen, stmt->resolved_name);
        if (index >= 0) mark_function(gen, index);
    }
    walk_expr(gen, stmt->expr);
    walk_expr(gen, stmt->target);
    walk_expr(gen, stmt->range_end);
    for (i = 0; i < stmt->branches.count; i++) {
        FreyaBranch *branch =
            (FreyaBranch *)freya_vec_get(&stmt->branches, i);
        walk_expr(gen, branch->condition);
        walk_block(gen, &branch->body);
    }
    walk_block(gen, &stmt->body);
    for (i = 0; i < stmt->arms.count; i++) {
        FreyaMatchArm *arm =
            (FreyaMatchArm *)freya_vec_get(&stmt->arms, i);
        walk_pattern(gen, arm->pattern);
        walk_expr(gen, arm->guard);
        walk_expr(gen, arm->value);
        walk_block(gen, &arm->body);
    }
}

static void walk_block(Codegen *gen, FreyaVec *body) {
    size_t i;
    for (i = 0; i < body->count; i++) {
        walk_stmt(gen, *(FreyaStmt **)freya_vec_get(body, i));
    }
}

static void mark_function(Codegen *gen, int index) {
    FreyaFunction *function;
    const char *saved_file;
    size_t i;
    if (index < 0 || gen->function_reachable[index]) return;
    gen->function_reachable[index] = 1;
    function = cpp_function_at(gen, index);
    if (function->is_host) {
        gen->current_file = function->file;
        cpp_error(gen, function->span,
                  "C++ code generation does not support host "
                  "functions registered through the embedding API");
        return;
    }
    saved_file = gen->current_file;
    gen->current_file = function->file;
    walk_type(gen, function->return_type);
    for (i = 0; i < function->params.count; i++) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&function->params, i);
        walk_type(gen, param->type);
        walk_expr(gen, param->default_value);
    }
    for (i = 0; i < function->captures.count; i++) {
        walk_type(gen, ((FreyaCapture *)freya_vec_get(
                            &function->captures, i))
                           ->type);
    }
    walk_block(gen, &function->body);
    gen->current_file = saved_file;
}

/* ----------------------------------------------------------------
   Declarations: forward declarations, then struct/enum/dyn
   definitions in by-value dependency order.
   ---------------------------------------------------------------- */

static void emit_forward_declarations(Codegen *gen) {
    size_t i;
    for (i = 0; i < gen->program->structs.count; i++) {
        if (gen->struct_reachable[i]) {
            cpp_line(gen, "struct st_%zu; // %s", i,
                     cpp_struct_at(gen, (int)i)->name);
        }
    }
    for (i = 0; i < gen->program->enums.count; i++) {
        if (gen->enum_reachable[i]) {
            cpp_line(gen, "struct en_%zu; // %s", i,
                     cpp_enum_at(gen, (int)i)->name);
        }
    }
    for (i = 0; i < gen->dyn_count; i++) {
        cpp_line(gen, "struct dyn_%zu; // dyn %s", i,
                 gen->dyn_types[i]->struct_name);
    }
    /* Hash/eq functors are named in map/set types, so their
       declarations precede every definition that mentions them. */
    for (i = 0; i < gen->hash_types.count; i++) {
        cpp_line(gen, "struct hash_%zu {", i);
        gen->indent++;
        cpp_line(gen, "std::size_t operator()(const %s& value) const;",
                 cpp_type(gen, gen->hash_types.items[i]));
        gen->indent--;
        cpp_line(gen, "};");
        cpp_line(gen, "struct eqh_%zu {", i);
        gen->indent++;
        cpp_line(gen,
                 "bool operator()(const %s& a, const %s& b) const;",
                 cpp_type(gen, gen->hash_types.items[i]),
                 cpp_type(gen, gen->hash_types.items[i]));
        gen->indent--;
        cpp_line(gen, "};");
    }
}

static void collect_dependencies(Codegen *gen, FreyaType *type,
                                 int *structs, int *enums,
                                 size_t *struct_count,
                                 size_t *enum_count, int depth) {
    size_t i;
    if (type == NULL || depth > 32) return;
    switch (type->kind) {
    case FREYA_TYPE_STRUCT: {
        int index = cpp_find_struct_type(gen, type);
        if (index >= 0) structs[(*struct_count)++] = index;
        return;
    }
    case FREYA_TYPE_ENUM: {
        int index = cpp_find_enum_type(gen, type);
        if (index >= 0) enums[(*enum_count)++] = index;
        return;
    }
    case FREYA_TYPE_ARRAY:
    case FREYA_TYPE_MAP:
    case FREYA_TYPE_SET:
    case FREYA_TYPE_DYN:
    case FREYA_TYPE_FUNCTION:
    case FREYA_TYPE_CELL:
    case FREYA_TYPE_ITERATOR:
    case FREYA_TYPE_FUTURE:
    case FREYA_TYPE_TASK:
    case FREYA_TYPE_CHANNEL:
    case FREYA_TYPE_JOIN_HANDLE:
    case FREYA_TYPE_CALLBACK:
        return; /* indirection: incomplete types are fine */
    default:
        break;
    }
    collect_dependencies(gen, type->elem, structs, enums, struct_count,
                         enum_count, depth + 1);
    collect_dependencies(gen, type->return_type, structs, enums,
                         struct_count, enum_count, depth + 1);
    for (i = 0; i < type->type_args.count; i++) {
        collect_dependencies(
            gen, *(FreyaType **)freya_vec_get(&type->type_args, i),
            structs, enums, struct_count, enum_count, depth + 1);
    }
    for (i = 0; i < type->params.count; i++) {
        collect_dependencies(
            gen, *(FreyaType **)freya_vec_get(&type->params, i),
            structs, enums, struct_count, enum_count, depth + 1);
    }
}

static void emit_struct_definition(Codegen *gen, int index);
static void emit_enum_definition(Codegen *gen, int index);
static char *definition_state; /* 0 pending, 1 visiting, 2 done;
                                  structs then enums */
static size_t definition_struct_count;

static void visit_definition(Codegen *gen, int is_enum, int index) {
    size_t slot = is_enum
                      ? definition_struct_count + (size_t)index
                      : (size_t)index;
    int structs[256];
    int enums[256];
    size_t struct_count = 0;
    size_t enum_count = 0;
    size_t i;
    if (definition_state[slot] == 2) return;
    if (definition_state[slot] == 1) {
        cpp_error(gen,
                  is_enum ? cpp_enum_at(gen, index)->span
                          : cpp_struct_at(gen, index)->span,
                  "C++ code generation does not support the "
                  "infinitely recursive type '%s'",
                  is_enum ? cpp_enum_at(gen, index)->name
                          : cpp_struct_at(gen, index)->name);
        definition_state[slot] = 2;
        return;
    }
    definition_state[slot] = 1;
    if (is_enum) {
        FreyaEnumDecl *decl = cpp_enum_at(gen, index);
        for (i = 0; i < decl->variants.count; i++) {
            collect_dependencies(
                gen,
                ((FreyaEnumVariant *)freya_vec_get(&decl->variants, i))
                    ->payload,
                structs, enums, &struct_count, &enum_count, 0);
        }
    } else {
        FreyaStructDecl *decl = cpp_struct_at(gen, index);
        for (i = 0; i < decl->fields.count; i++) {
            collect_dependencies(
                gen,
                ((FreyaStructField *)freya_vec_get(&decl->fields, i))
                    ->type,
                structs, enums, &struct_count, &enum_count, 0);
        }
    }
    for (i = 0; i < struct_count; i++) {
        if (gen->struct_reachable[structs[i]]) {
            visit_definition(gen, 0, structs[i]);
        }
    }
    for (i = 0; i < enum_count; i++) {
        if (gen->enum_reachable[enums[i]]) {
            visit_definition(gen, 1, enums[i]);
        }
    }
    definition_state[slot] = 2;
    if (is_enum) {
        emit_enum_definition(gen, index);
    } else {
        emit_struct_definition(gen, index);
    }
}

static void emit_struct_definition(Codegen *gen, int index) {
    FreyaStructDecl *decl = cpp_struct_at(gen, index);
    size_t i;
    cpp_line(gen, "struct st_%d { // %s", index, decl->name);
    gen->indent++;
    for (i = 0; i < decl->fields.count; i++) {
        FreyaStructField *field =
            (FreyaStructField *)freya_vec_get(&decl->fields, i);
        cpp_line(gen, "%s f_%s{};", cpp_type(gen, field->type),
                 field->name);
    }
    gen->indent--;
    cpp_line(gen, "};");
    if (decl->is_repr_c) {
        cpp_line(gen,
                 "static_assert(std::is_trivially_copyable_v<st_%d>);",
                 index);
    }
}

static void emit_enum_definition(Codegen *gen, int index) {
    FreyaEnumDecl *decl = cpp_enum_at(gen, index);
    size_t i;
    CppBuf payload;
    cpp_buf_init(&payload);
    cpp_buf_puts(&payload, "std::variant<");
    for (i = 0; i < decl->variants.count; i++) {
        FreyaEnumVariant *variant =
            (FreyaEnumVariant *)freya_vec_get(&decl->variants, i);
        if (i > 0) cpp_buf_puts(&payload, ", ");
        if (variant->payload == NULL ||
            variant->payload->kind == FREYA_TYPE_VOID) {
            cpp_buf_puts(&payload, "std::monostate");
        } else {
            cpp_buf_puts(&payload, cpp_type(gen, variant->payload));
        }
    }
    cpp_buf_puts(&payload, ">");
    cpp_line(gen, "struct en_%d { // %s", index, decl->name);
    gen->indent++;
    cpp_line(gen, "using Payload = %s;", payload.data);
    cpp_line(gen, "int tag = 0;");
    cpp_line(gen, "Payload payload;");
    gen->indent--;
    cpp_line(gen, "};");
    cpp_buf_free(&payload);
}

static void emit_dyn_definition(Codegen *gen, int index) {
    FreyaType *type = gen->dyn_types[index];
    CppDynMethod *methods = NULL;
    size_t count = cpp_dyn_methods(gen, type, &methods);
    size_t i;
    cpp_line(gen, "struct dyn_%d { // dyn %s", index,
             type->struct_name);
    gen->indent++;
    cpp_line(gen, "std::shared_ptr<void> obj;");
    cpp_line(gen, "const void* aux = nullptr;");
    cpp_line(gen, "std::shared_ptr<void> aux_owner;");
    cpp_line(gen, "const char* concrete_name = \"\";");
    cpp_line(gen, "struct VTable {");
    gen->indent++;
    for (i = 0; i < count; i++) {
        CppBuf params;
        size_t p;
        cpp_buf_init(&params);
        cpp_buf_puts(&params, "void*, const void*");
        for (p = 0; p < methods[i].param_count; p++) {
            cpp_buf_printf(&params, ", %s",
                           cpp_type(gen, methods[i].param_types[p]));
        }
        cpp_line(gen, "%s (*m_%zu)(%s); // %s.%s",
                 cpp_type(gen, methods[i].return_type), i,
                 params.data, methods[i].trait_name,
                 methods[i].method->name);
        cpp_buf_free(&params);
    }
    cpp_line(gen, "dyn_%d (*clone)(const dyn_%d&, frt::DeepCopy&, "
                  "frt::Span);",
             index, index);
    cpp_line(gen, "frt::JsonOutcome (*to_json)(void*, const void*, "
                  "int);");
    gen->indent--;
    cpp_line(gen, "};");
    cpp_line(gen, "const VTable* vt = nullptr;");
    gen->indent--;
    cpp_line(gen, "};");
    free(methods);
}

static void emit_definitions(Codegen *gen) {
    size_t i;
    size_t total = gen->program->structs.count +
                   gen->program->enums.count;
    definition_state = (char *)calloc(total == 0 ? 1 : total, 1);
    definition_struct_count = gen->program->structs.count;
    for (i = 0; i < gen->program->structs.count; i++) {
        if (gen->struct_reachable[i]) {
            visit_definition(gen, 0, (int)i);
        }
    }
    for (i = 0; i < gen->program->enums.count; i++) {
        if (gen->enum_reachable[i]) {
            visit_definition(gen, 1, (int)i);
        }
    }
    free(definition_state);
    definition_state = NULL;
    for (i = 0; i < gen->dyn_count; i++) {
        emit_dyn_definition(gen, (int)i);
    }
}

/* A synchronous method receives self by reference: the caller
   passes its self temporary and writes it back to the receiver
   variable on success, matching the VM copy-and-writeback. Async
   and generator methods capture self by value into the frame. */
static int function_self_by_ref(FreyaFunction *function) {
    FreyaParam *first;
    if (!function->is_method || function->is_async ||
        function->is_generator || function->params.count == 0) {
        return 0;
    }
    first = (FreyaParam *)freya_vec_get(&function->params, 0);
    return first->name != NULL && strcmp(first->name, "self") == 0;
}

/* Function signature types, parameters then captures. A variadic
   parameter arrives as one array argument. */
static char *function_param_types(Codegen *gen,
                                  FreyaFunction *function) {
    CppBuf buf;
    size_t i;
    int first = 1;
    char *result;
    cpp_buf_init(&buf);
    for (i = 0; i < function->params.count; i++) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&function->params, i);
        if (!first) cpp_buf_puts(&buf, ", ");
        first = 0;
        if (param->is_variadic) {
            cpp_buf_printf(&buf, "frt::Array<%s>",
                           cpp_type(gen, param->type));
        } else if (i == 0 && function_self_by_ref(function)) {
            cpp_buf_printf(&buf, "%s&", cpp_type(gen, param->type));
        } else {
            cpp_buf_puts(&buf, cpp_type(gen, param->type));
        }
    }
    for (i = 0; i < function->captures.count; i++) {
        FreyaCapture *capture =
            (FreyaCapture *)freya_vec_get(&function->captures, i);
        if (!first) cpp_buf_puts(&buf, ", ");
        first = 0;
        if (capture->mutable) {
            cpp_buf_printf(&buf, "std::shared_ptr<%s>",
                           cpp_type(gen, capture->type));
        } else {
            cpp_buf_puts(&buf, cpp_type(gen, capture->type));
        }
    }
    result = freya_arena_strndup(gen->arena, buf.data == NULL ? "" : buf.data,
                                 buf.length);
    cpp_buf_free(&buf);
    return result;
}

static void emit_function_prototypes(Codegen *gen) {
    size_t i;
    for (i = 0; i < gen->program->functions.count; i++) {
        FreyaFunction *function;
        if (!gen->function_reachable[i]) continue;
        function = cpp_function_at(gen, (int)i);
        if (function->is_extern) continue;
        cpp_line(gen, "%s fn_%zu(%s); // %s",
                 cpp_type(gen, function->return_type), i,
                 function_param_types(gen, function), function->name);
    }
}

/* ----------------------------------------------------------------
   FFI: extern wrappers with lazy symbol loading, and callback
   bridges. A closure passed to C runs through a trampoline that
   captures a Freya runtime error and rethrows it after the extern
   call. Persistent callbacks use a pool of 32 trampoline slots
   per signature, matching the VM in-flight limit.
   ---------------------------------------------------------------- */

static char *c_type(Codegen *gen, FreyaType *type) {
    switch (type->kind) {
    case FREYA_TYPE_VOID:
        return freya_arena_strdup(gen->arena, "void");
    case FREYA_TYPE_INT:
        return freya_arena_strdup(gen->arena, "std::int64_t");
    case FREYA_TYPE_I32:
        return freya_arena_strdup(gen->arena, "std::int32_t");
    case FREYA_TYPE_U32:
        return freya_arena_strdup(gen->arena, "std::uint32_t");
    case FREYA_TYPE_U64:
        return freya_arena_strdup(gen->arena, "std::uint64_t");
    case FREYA_TYPE_FLOAT:
        return freya_arena_strdup(gen->arena, "double");
    case FREYA_TYPE_F32:
        return freya_arena_strdup(gen->arena, "float");
    case FREYA_TYPE_BOOL:
        return freya_arena_strdup(gen->arena, "bool");
    case FREYA_TYPE_CHAR:
        return freya_arena_strdup(gen->arena, "std::uint32_t");
    case FREYA_TYPE_STRING:
        return freya_arena_strdup(gen->arena, "const char*");
    case FREYA_TYPE_PTR:
        return freya_arena_strdup(gen->arena, "void*");
    case FREYA_TYPE_STRUCT:
        return cpp_type(gen, type);
    case FREYA_TYPE_FUNCTION: {
        CppBuf buf;
        size_t i;
        char *result;
        cpp_buf_init(&buf);
        cpp_buf_printf(&buf, "%s (*)(", c_type(gen, type->return_type));
        for (i = 0; i < type->params.count; i++) {
            if (i > 0) cpp_buf_puts(&buf, ", ");
            cpp_buf_puts(&buf, c_type(gen, *(FreyaType **)freya_vec_get(
                                               &type->params, i)));
        }
        cpp_buf_puts(&buf, ")");
        result = freya_arena_strndup(gen->arena, buf.data, buf.length);
        cpp_buf_free(&buf);
        return result;
    }
    default: {
        char name[256];
        freya_type_name(type, name, sizeof name);
        cpp_error(gen, type->span,
                  "C++ code generation does not support the FFI "
                  "type '%s'",
                  name);
        return freya_arena_strdup(gen->arena, "void*");
    }
    }
}

/* Converts a C value expression to the Freya type. */
static char *c_to_freya(Codegen *gen, FreyaType *type,
                        const char *value, FreyaSpan span) {
    switch (type->kind) {
    case FREYA_TYPE_STRING:
        return cpp_format(gen, "frt::ffi_string(%s, %s)", value,
                          cpp_span(gen, span));
    case FREYA_TYPE_CHAR:
        return cpp_format(gen, "char32_t(%s)", value);
    case FREYA_TYPE_VOID:
        return freya_arena_strdup(gen->arena, value);
    default:
        return cpp_format(gen, "%s(%s)", cpp_type(gen, type), value);
    }
}

static char *c_default(Codegen *gen, FreyaType *type) {
    switch (type->kind) {
    case FREYA_TYPE_STRING:
    case FREYA_TYPE_PTR:
        return freya_arena_strdup(gen->arena, "nullptr");
    case FREYA_TYPE_BOOL:
        return freya_arena_strdup(gen->arena, "false");
    case FREYA_TYPE_FLOAT:
    case FREYA_TYPE_F32:
        return freya_arena_strdup(gen->arena, "0.0");
    case FREYA_TYPE_STRUCT:
        return cpp_format(gen, "%s{}", cpp_type(gen, type));
    default:
        return freya_arena_strdup(gen->arena, "0");
    }
}

static void emit_callback_bridges(Codegen *gen) {
    size_t n;
    for (n = 0; n < gen->callback_types.count; n++) {
        FreyaType *fn_type = gen->callback_types.items[n];
        size_t i;
        CppBuf c_params;
        CppBuf call_args;
        cpp_buf_init(&c_params);
        cpp_buf_init(&call_args);
        for (i = 0; i < fn_type->params.count; i++) {
            FreyaType *param =
                *(FreyaType **)freya_vec_get(&fn_type->params, i);
            if (i > 0) {
                cpp_buf_puts(&c_params, ", ");
                cpp_buf_puts(&call_args, ", ");
            }
            cpp_buf_printf(&c_params, "%s a%zu", c_type(gen, param),
                           i);
            cpp_buf_puts(&call_args,
                         c_to_freya(gen, param,
                                    cpp_format(gen, "a%zu", i),
                                    fn_type->span));
        }
        cpp_line(gen, "struct CallbackBridge_%zu {", n);
        gen->indent++;
        cpp_line(gen, "using Fn = %s;", cpp_type(gen, fn_type));
        cpp_line(gen, "static inline thread_local Fn* current = "
                      "nullptr;");
        cpp_line(gen, "static inline thread_local "
                      "std::exception_ptr* error = nullptr;");
        cpp_line(gen, "static inline thread_local std::string "
                      "string_result;");
        cpp_line(gen, "static %s trampoline(%s) {",
                 c_type(gen, fn_type->return_type), c_params.data);
        gen->indent++;
        cpp_line(gen, "try {");
        gen->indent++;
        if (fn_type->return_type->kind == FREYA_TYPE_VOID) {
            cpp_line(gen, "(*current)(%s);", call_args.data);
            cpp_line(gen, "return;");
        } else if (fn_type->return_type->kind == FREYA_TYPE_STRING) {
            cpp_line(gen, "string_result = (*current)(%s);",
                     call_args.data);
            cpp_line(gen, "return string_result.c_str();");
        } else {
            cpp_line(gen, "return %s((*current)(%s));",
                     c_type(gen, fn_type->return_type),
                     call_args.data);
        }
        gen->indent--;
        cpp_line(gen, "} catch (...) {");
        gen->indent++;
        cpp_line(gen, "if (error != nullptr && !*error) {");
        gen->indent++;
        cpp_line(gen, "*error = std::current_exception();");
        gen->indent--;
        cpp_line(gen, "}");
        if (fn_type->return_type->kind != FREYA_TYPE_VOID) {
            cpp_line(gen, "return %s;",
                     c_default(gen, fn_type->return_type));
        }
        gen->indent--;
        cpp_line(gen, "}");
        gen->indent--;
        cpp_line(gen, "}");
        cpp_line(gen, "static inline std::array<std::shared_ptr<"
                      "frt::Callback<Fn>::State>, 32> slots;");
        cpp_line(gen, "static inline std::mutex mutex;");
        cpp_line(gen, "template <int Slot>");
        cpp_line(gen, "static %s slot_trampoline(%s) {",
                 c_type(gen, fn_type->return_type), c_params.data);
        gen->indent++;
        cpp_line(gen, "auto state = slots[Slot];");
        cpp_line(gen, "if (state == nullptr || state->released) {");
        gen->indent++;
        if (fn_type->return_type->kind == FREYA_TYPE_VOID) {
            cpp_line(gen, "return;");
        } else {
            cpp_line(gen, "return %s;",
                     c_default(gen, fn_type->return_type));
        }
        gen->indent--;
        cpp_line(gen, "}");
        cpp_line(gen, "try {");
        gen->indent++;
        if (fn_type->return_type->kind == FREYA_TYPE_VOID) {
            cpp_line(gen, "state->fn(%s);", call_args.data);
            cpp_line(gen, "return;");
        } else if (fn_type->return_type->kind == FREYA_TYPE_STRING) {
            cpp_line(gen, "string_result = state->fn(%s);",
                     call_args.data);
            cpp_line(gen, "return string_result.c_str();");
        } else {
            cpp_line(gen, "return %s(state->fn(%s));",
                     c_type(gen, fn_type->return_type),
                     call_args.data);
        }
        gen->indent--;
        cpp_line(gen, "} catch (...) {");
        gen->indent++;
        if (fn_type->return_type->kind != FREYA_TYPE_VOID) {
            cpp_line(gen, "return %s;",
                     c_default(gen, fn_type->return_type));
        }
        gen->indent--;
        cpp_line(gen, "}");
        gen->indent--;
        cpp_line(gen, "}");
        cpp_line(gen, "static frt::Callback<Fn> make(Fn fn, "
                      "frt::Span span) {");
        gen->indent++;
        cpp_line(gen, "static void* table[32] = {");
        gen->indent++;
        for (i = 0; i < 32; i++) {
            cpp_line(gen,
                     "reinterpret_cast<void*>(&slot_trampoline<%zu>),",
                     i);
        }
        gen->indent--;
        cpp_line(gen, "};");
        cpp_line(gen, "std::lock_guard<std::mutex> lock(mutex);");
        cpp_line(gen, "for (int slot = 0; slot < 32; slot++) {");
        gen->indent++;
        cpp_line(gen, "if (slots[slot] == nullptr) {");
        gen->indent++;
        cpp_line(gen, "auto state = std::make_shared<"
                      "frt::Callback<Fn>::State>();");
        cpp_line(gen, "state->fn = std::move(fn);");
        cpp_line(gen, "state->pointer = table[slot];");
        cpp_line(gen, "state->slot = slot;");
        cpp_line(gen, "state->on_release = [slot]() {");
        gen->indent++;
        cpp_line(gen, "std::lock_guard<std::mutex> inner(mutex);");
        cpp_line(gen, "slots[slot].reset();");
        gen->indent--;
        cpp_line(gen, "};");
        cpp_line(gen, "slots[slot] = state;");
        cpp_line(gen, "return frt::Callback<Fn>(state);");
        gen->indent--;
        cpp_line(gen, "}");
        gen->indent--;
        cpp_line(gen, "}");
        cpp_line(gen, "frt::fail(span, \"FFI: too many callbacks "
                      "in flight\");");
        gen->indent--;
        cpp_line(gen, "}");
        gen->indent--;
        cpp_line(gen, "};");
        cpp_buf_free(&c_params);
        cpp_buf_free(&call_args);
    }
}

static void emit_extern_wrapper(Codegen *gen, int index) {
    FreyaFunction *function = cpp_function_at(gen, index);
    size_t i;
    CppBuf params;
    CppBuf c_params;
    CppBuf call_args;
    const char *saved_file = gen->current_file;
    gen->current_file = function->file;
    cpp_buf_init(&params);
    cpp_buf_init(&c_params);
    cpp_buf_init(&call_args);
    for (i = 0; i < function->params.count; i++) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&function->params, i);
        if (i > 0) {
            cpp_buf_puts(&params, ", ");
            cpp_buf_puts(&c_params, ", ");
            cpp_buf_puts(&call_args, ", ");
        }
        cpp_buf_printf(&params, "%s a%zu", cpp_type(gen, param->type),
                       i);
        cpp_buf_puts(&c_params, c_type(gen, param->type));
        if (param->type->kind == FREYA_TYPE_STRING) {
            cpp_buf_printf(&call_args, "c_a%zu", i);
        } else if (param->type->kind == FREYA_TYPE_FUNCTION) {
            int bridge = cpp_type_list_index(&gen->callback_types,
                                             param->type);
            cpp_buf_printf(&call_args,
                           "&CallbackBridge_%d::trampoline", bridge);
        } else if (param->type->kind == FREYA_TYPE_CHAR) {
            cpp_buf_printf(&call_args, "std::uint32_t(a%zu)", i);
        } else {
            cpp_buf_printf(&call_args, "%s(a%zu)",
                           c_type(gen, param->type), i);
        }
    }
    if (function->is_extern_variadic) {
        cpp_line(gen, "template <typename... Rest>");
        cpp_line(gen, "%s fn_%d(%s%sRest... rest) { // %s",
                 cpp_type(gen, function->return_type), index,
                 params.data,
                 function->params.count > 0 ? ", " : "",
                 function->name);
    } else {
        cpp_line(gen, "%s fn_%d(%s) { // %s",
                 cpp_type(gen, function->return_type), index,
                 params.data, function->name);
    }
    gen->indent++;
    cpp_line(gen, "frt::DepthGuard depth_guard(%s);",
             cpp_span(gen, function->span));
    cpp_line(gen,
             "static void* symbol = frt::ffi_symbol(%s, %s, %s);",
             cpp_escape_string(gen, function->extern_library,
                               strlen(function->extern_library)),
             cpp_escape_string(gen, function->extern_symbol,
                               strlen(function->extern_symbol)),
             cpp_span(gen, function->span));
    cpp_line(gen, "using FnPtr = %s (*)(%s%s);",
             c_type(gen, function->return_type), c_params.data,
             function->is_extern_variadic
                 ? (function->params.count > 0 ? ", ..." : "...")
                 : "");
    cpp_line(gen, "auto* fn = reinterpret_cast<FnPtr>(symbol);");
    for (i = 0; i < function->params.count; i++) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&function->params, i);
        if (param->type->kind == FREYA_TYPE_STRING) {
            cpp_line(gen, "const char* c_a%zu = frt::ffi_cstring("
                          "a%zu, %s);",
                     i, i, cpp_span(gen, function->span));
        }
        if (param->type->kind == FREYA_TYPE_FUNCTION) {
            int bridge = cpp_type_list_index(&gen->callback_types,
                                             param->type);
            cpp_line(gen, "std::exception_ptr callback_error_%zu;", i);
            cpp_line(gen,
                     "auto* saved_current_%zu = "
                     "CallbackBridge_%d::current;",
                     i, bridge);
            cpp_line(gen,
                     "auto* saved_error_%zu = "
                     "CallbackBridge_%d::error;",
                     i, bridge);
            cpp_line(gen, "CallbackBridge_%d::current = &a%zu;",
                     bridge, i);
            cpp_line(gen,
                     "CallbackBridge_%d::error = "
                     "&callback_error_%zu;",
                     bridge, i);
        }
    }
    if (function->return_type->kind == FREYA_TYPE_VOID) {
        cpp_line(gen, "fn(%s%s%s);", call_args.data,
                 function->is_extern_variadic
                     ? (function->params.count > 0 ? ", rest..."
                                                   : "rest...")
                     : "",
                 "");
    } else {
        cpp_line(gen, "auto result = fn(%s%s);", call_args.data,
                 function->is_extern_variadic
                     ? (function->params.count > 0 ? ", rest..."
                                                   : "rest...")
                     : "");
    }
    for (i = 0; i < function->params.count; i++) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&function->params, i);
        if (param->type->kind == FREYA_TYPE_FUNCTION) {
            int bridge = cpp_type_list_index(&gen->callback_types,
                                             param->type);
            cpp_line(gen, "CallbackBridge_%d::current = "
                          "saved_current_%zu;",
                     bridge, i);
            cpp_line(gen, "CallbackBridge_%d::error = "
                          "saved_error_%zu;",
                     bridge, i);
            cpp_line(gen, "if (callback_error_%zu) {", i);
            gen->indent++;
            cpp_line(gen,
                     "std::rethrow_exception(callback_error_%zu);",
                     i);
            gen->indent--;
            cpp_line(gen, "}");
        }
    }
    if (function->return_type->kind != FREYA_TYPE_VOID) {
        cpp_line(gen, "return %s;",
                 c_to_freya(gen, function->return_type, "result",
                            function->span));
    }
    gen->indent--;
    cpp_line(gen, "}");
    cpp_buf_free(&params);
    cpp_buf_free(&c_params);
    cpp_buf_free(&call_args);
    gen->current_file = saved_file;
}

/* ----------------------------------------------------------------
   Generated helpers, demanded per concrete type: structural
   equality and display for assertions, hash/eq for map and set
   keys, deep copy for thread boundaries, and JSON reflection
   conversion. Declared before function bodies, defined after.
   ---------------------------------------------------------------- */

static int json_value_enum_index(Codegen *gen) {
    return cpp_find_enum(gen, "JsonValue");
}

static void emit_helper_declarations(Codegen *gen) {
    size_t i;
    for (i = 0; i < gen->eq_types.count; i++) {
        cpp_line(gen, "bool eq_%zu(const %s& a, const %s& b, "
                      "int depth);",
                 i, cpp_type(gen, gen->eq_types.items[i]),
                 cpp_type(gen, gen->eq_types.items[i]));
    }
    for (i = 0; i < gen->display_types.count; i++) {
        cpp_line(gen, "void display_%zu(frt::Display& out, "
                      "const %s& value, int depth);",
                 i, cpp_type(gen, gen->display_types.items[i]));
    }
    for (i = 0; i < gen->deepcopy_types.count; i++) {
        cpp_line(gen, "%s copy_%zu(const %s& value, "
                      "frt::DeepCopy& ctx, frt::Span span);",
                 cpp_type(gen, gen->deepcopy_types.items[i]), i,
                 cpp_type(gen, gen->deepcopy_types.items[i]));
    }
    for (i = 0; i < gen->tojson_types.count; i++) {
        cpp_line(gen, "frt::JsonOutcome tojson_%zu(const %s& value, "
                      "int depth);",
                 i, cpp_type(gen, gen->tojson_types.items[i]));
    }
    for (i = 0; i < gen->fromjson_types.count; i++) {
        cpp_line(gen, "bool fromjson_%zu(const frt::Json& json, "
                      "%s& out, int depth, std::string& error);",
                 i, cpp_storage_type(gen, gen->fromjson_types.items[i]));
    }
    for (i = 0; i < gen->getfield_types.count; i++) {
        cpp_line(gen, "frt::JsonOutcome getfield_%zu(const %s& "
                      "value, const std::string& name);",
                 i, cpp_type(gen, gen->getfield_types.items[i]));
    }
    for (i = 0; i < gen->calldyn_types.count; i++) {
        int json_index = json_value_enum_index(gen);
        cpp_line(gen, "frt::JsonOutcome calldyn_%zu(%s& value, "
                      "const std::string& name, "
                      "const frt::Array<en_%d>& args, "
                      "frt::Span span);",
                 i, cpp_type(gen, gen->calldyn_types.items[i]),
                 json_index);
    }
    if (gen->uses_json_converters) {
        int json_index = json_value_enum_index(gen);
        cpp_line(gen, "en_%d json_to_value(const frt::Json& json);",
                 json_index);
        cpp_line(gen, "frt::Json value_to_json(const en_%d& value, "
                      "int depth, frt::Span span);",
                 json_index);
    }
    if (gen->uses_reflect_registry) {
        cpp_line(gen, "frt::Array<std::string> "
                      "reflect_type_names();");
        cpp_line(gen, "frt::Json reflect_type_info(const "
                      "std::string& name);");
    }
}

static char *eq_call(Codegen *gen, FreyaType *type, const char *a,
                     const char *b) {
    int index = cpp_type_list_index(&gen->eq_types, type);
    if (index < 0) {
        return cpp_format(gen, "(%s == %s)", a, b);
    }
    return cpp_format(gen, "eq_%d(%s, %s, depth + 1)", index, a, b);
}

static void emit_eq_definitions(Codegen *gen) {
    size_t n;
    for (n = 0; n < gen->eq_types.count; n++) {
        FreyaType *type = gen->eq_types.items[n];
        size_t i;
        cpp_line(gen, "bool eq_%zu(const %s& a, const %s& b, "
                      "int depth) {",
                 n, cpp_type(gen, type), cpp_type(gen, type));
        gen->indent++;
        cpp_line(gen, "if (depth > 64) return false;");
        switch (type->kind) {
        case FREYA_TYPE_ARRAY:
            cpp_line(gen, "if (a.size() != b.size()) return false;");
            cpp_line(gen, "for (std::size_t i = 0; i < "
                          "a.items->size(); i++) {");
            gen->indent++;
            cpp_line(gen, "if (!%s) return false;",
                     eq_call(gen, type->elem, "(*a.items)[i]",
                             "(*b.items)[i]"));
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "return true;");
            break;
        case FREYA_TYPE_TUPLE: {
            CppBuf cond;
            cpp_buf_init(&cond);
            cpp_buf_puts(&cond, "return ");
            if (type->params.count == 0) cpp_buf_puts(&cond, "true");
            for (i = 0; i < type->params.count; i++) {
                if (i > 0) cpp_buf_puts(&cond, " && ");
                cpp_buf_puts(
                    &cond,
                    eq_call(gen,
                            *(FreyaType **)freya_vec_get(
                                &type->params, i),
                            cpp_format(gen, "std::get<%zu>(a)", i),
                            cpp_format(gen, "std::get<%zu>(b)", i)));
            }
            cpp_buf_puts(&cond, ";");
            cpp_line(gen, "%s", cond.data);
            cpp_buf_free(&cond);
            break;
        }
        case FREYA_TYPE_STRUCT: {
            int index = cpp_find_struct_type(gen, type);
            FreyaStructDecl *decl = cpp_struct_at(gen, index);
            CppBuf cond;
            cpp_buf_init(&cond);
            cpp_buf_puts(&cond, "return ");
            if (decl->fields.count == 0) cpp_buf_puts(&cond, "true");
            for (i = 0; i < decl->fields.count; i++) {
                FreyaStructField *field =
                    (FreyaStructField *)freya_vec_get(&decl->fields,
                                                      i);
                if (i > 0) cpp_buf_puts(&cond, " && ");
                cpp_buf_puts(&cond,
                             eq_call(gen, field->type,
                                     cpp_format(gen, "a.f_%s",
                                                field->name),
                                     cpp_format(gen, "b.f_%s",
                                                field->name)));
            }
            cpp_buf_puts(&cond, ";");
            cpp_line(gen, "%s", cond.data);
            cpp_buf_free(&cond);
            break;
        }
        case FREYA_TYPE_ENUM: {
            int index = cpp_find_enum_type(gen, type);
            FreyaEnumDecl *decl = cpp_enum_at(gen, index);
            cpp_line(gen, "if (a.tag != b.tag) return false;");
            cpp_line(gen, "switch (a.tag) {");
            for (i = 0; i < decl->variants.count; i++) {
                FreyaEnumVariant *variant =
                    (FreyaEnumVariant *)freya_vec_get(&decl->variants,
                                                      i);
                if (variant->payload == NULL ||
                    variant->payload->kind == FREYA_TYPE_VOID) {
                    cpp_line(gen, "case %zu: return true;", i);
                } else {
                    cpp_line(gen, "case %zu: return %s;", i,
                             eq_call(gen, variant->payload,
                                     cpp_format(gen,
                                                "std::get<%zu>("
                                                "a.payload)",
                                                i),
                                     cpp_format(gen,
                                                "std::get<%zu>("
                                                "b.payload)",
                                                i)));
                }
            }
            cpp_line(gen, "default: return false;");
            cpp_line(gen, "}");
            break;
        }
        case FREYA_TYPE_MAP: {
            FreyaType *value =
                *(FreyaType **)freya_vec_get(&type->type_args, 1);
            cpp_line(gen, "if (a.size() != b.size()) return false;");
            cpp_line(gen, "for (const auto& entry : "
                          "a.impl->entries) {");
            gen->indent++;
            cpp_line(gen, "auto found = b.get(entry.first);");
            cpp_line(gen, "if (!found.has_value() || !%s) {",
                     eq_call(gen, value, "entry.second", "*found"));
            gen->indent++;
            cpp_line(gen, "return false;");
            gen->indent--;
            cpp_line(gen, "}");
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "return true;");
            break;
        }
        case FREYA_TYPE_SET:
            cpp_line(gen, "if (a.size() != b.size()) return false;");
            cpp_line(gen, "for (const auto& entry : "
                          "a.impl->entries) {");
            gen->indent++;
            cpp_line(gen, "if (!b.contains(entry)) return false;");
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "return true;");
            break;
        case FREYA_TYPE_VOID:
            cpp_line(gen, "return true;");
            break;
        default:
            cpp_line(gen, "return a == b;");
            break;
        }
        gen->indent--;
        cpp_line(gen, "}");
    }
}

static char *display_call(Codegen *gen, FreyaType *type,
                          const char *value) {
    int index = cpp_type_list_index(&gen->display_types, type);
    if (index < 0) {
        return cpp_format(gen, "out.append(frt::format_scalar(%s))",
                          value);
    }
    return cpp_format(gen, "display_%d(out, %s, depth + 1)", index,
                      value);
}

static void emit_display_definitions(Codegen *gen) {
    size_t n;
    for (n = 0; n < gen->display_types.count; n++) {
        FreyaType *type = gen->display_types.items[n];
        size_t i;
        cpp_line(gen, "void display_%zu(frt::Display& out, "
                      "const %s& value, int depth) {",
                 n, cpp_type(gen, type));
        gen->indent++;
        cpp_line(gen, "if (out.truncated) return;");
        cpp_line(gen, "if (depth > 16) {");
        gen->indent++;
        cpp_line(gen, "out.append(\"...\");");
        cpp_line(gen, "return;");
        gen->indent--;
        cpp_line(gen, "}");
        switch (type->kind) {
        case FREYA_TYPE_STRING:
            cpp_line(gen, "out.quoted(value);");
            break;
        case FREYA_TYPE_CHAR:
            cpp_line(gen, "out.append(\"'\");");
            cpp_line(gen, "out.append(frt::char_string(value));");
            cpp_line(gen, "out.append(\"'\");");
            break;
        case FREYA_TYPE_RANGE:
            cpp_line(gen, "out.append(std::to_string(value.start) + "
                          "(value.inclusive ? \"..=\" : \"..\") + "
                          "std::to_string(value.end));");
            break;
        case FREYA_TYPE_ARRAY:
            cpp_line(gen, "out.append(\"[\");");
            cpp_line(gen, "for (std::size_t i = 0; i < "
                          "value.items->size(); i++) {");
            gen->indent++;
            cpp_line(gen, "if (i > 0) out.append(\", \");");
            cpp_line(gen, "%s;",
                     display_call(gen, type->elem,
                                  "(*value.items)[i]"));
            cpp_line(gen, "if (out.truncated) return;");
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "out.append(\"]\");");
            break;
        case FREYA_TYPE_TUPLE:
            cpp_line(gen, "out.append(\"(\");");
            for (i = 0; i < type->params.count; i++) {
                if (i > 0) cpp_line(gen, "out.append(\", \");");
                cpp_line(gen, "%s;",
                         display_call(
                             gen,
                             *(FreyaType **)freya_vec_get(
                                 &type->params, i),
                             cpp_format(gen, "std::get<%zu>(value)",
                                        i)));
            }
            if (type->params.count == 1) {
                cpp_line(gen, "out.append(\",\");");
            }
            cpp_line(gen, "out.append(\")\");");
            break;
        case FREYA_TYPE_STRUCT: {
            int index = cpp_find_struct_type(gen, type);
            FreyaStructDecl *decl = cpp_struct_at(gen, index);
            const char *name = decl->name;
            const char *dot = strrchr(name, '.');
            cpp_line(gen, "out.append(%s);",
                     cpp_escape_string(gen,
                                       dot != NULL ? dot + 1 : name,
                                       strlen(dot != NULL ? dot + 1
                                                          : name)));
            cpp_line(gen, "out.append(\" { \");");
            for (i = 0; i < decl->fields.count; i++) {
                FreyaStructField *field =
                    (FreyaStructField *)freya_vec_get(&decl->fields,
                                                      i);
                if (i > 0) cpp_line(gen, "out.append(\", \");");
                cpp_line(gen, "out.append(\"%s: \");", field->name);
                cpp_line(gen, "%s;",
                         display_call(gen, field->type,
                                      cpp_format(gen, "value.f_%s",
                                                 field->name)));
            }
            cpp_line(gen, "out.append(\" }\");");
            break;
        }
        case FREYA_TYPE_ENUM: {
            int index = cpp_find_enum_type(gen, type);
            FreyaEnumDecl *decl = cpp_enum_at(gen, index);
            cpp_line(gen, "switch (value.tag) {");
            for (i = 0; i < decl->variants.count; i++) {
                FreyaEnumVariant *variant =
                    (FreyaEnumVariant *)freya_vec_get(&decl->variants,
                                                      i);
                cpp_line(gen, "case %zu:", i);
                gen->indent++;
                cpp_line(gen, "out.append(\"%s\");", variant->name);
                if (variant->payload != NULL &&
                    variant->payload->kind != FREYA_TYPE_VOID) {
                    cpp_line(gen, "out.append(\"(\");");
                    cpp_line(gen, "%s;",
                             display_call(
                                 gen, variant->payload,
                                 cpp_format(gen,
                                            "std::get<%zu>("
                                            "value.payload)",
                                            i)));
                    cpp_line(gen, "out.append(\")\");");
                }
                cpp_line(gen, "break;");
                gen->indent--;
            }
            cpp_line(gen, "default: break;");
            cpp_line(gen, "}");
            break;
        }
        case FREYA_TYPE_MAP: {
            FreyaType *key =
                *(FreyaType **)freya_vec_get(&type->type_args, 0);
            FreyaType *value_type =
                *(FreyaType **)freya_vec_get(&type->type_args, 1);
            cpp_line(gen, "out.append(\"{\");");
            cpp_line(gen, "for (std::size_t i = 0; i < "
                          "value.impl->entries.size(); i++) {");
            gen->indent++;
            cpp_line(gen, "if (i > 0) out.append(\", \");");
            cpp_line(gen, "%s;",
                     display_call(gen, key,
                                  "value.impl->entries[i].first"));
            cpp_line(gen, "out.append(\": \");");
            cpp_line(gen, "%s;",
                     display_call(gen, value_type,
                                  "value.impl->entries[i].second"));
            cpp_line(gen, "if (out.truncated) return;");
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "out.append(\"}\");");
            break;
        }
        case FREYA_TYPE_SET: {
            FreyaType *elem =
                *(FreyaType **)freya_vec_get(&type->type_args, 0);
            cpp_line(gen, "out.append(\"{\");");
            cpp_line(gen, "for (std::size_t i = 0; i < "
                          "value.impl->entries.size(); i++) {");
            gen->indent++;
            cpp_line(gen, "if (i > 0) out.append(\", \");");
            cpp_line(gen, "%s;",
                     display_call(gen, elem,
                                  "value.impl->entries[i]"));
            cpp_line(gen, "if (out.truncated) return;");
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "out.append(\"}\");");
            break;
        }
        case FREYA_TYPE_VOID:
            cpp_line(gen, "out.append(\"void\");");
            break;
        default:
            cpp_line(gen, "out.append(frt::format_scalar(value));");
            break;
        }
        gen->indent--;
        cpp_line(gen, "}");
    }
}

static char *hash_call(Codegen *gen, FreyaType *type,
                       const char *value) {
    int index = cpp_type_list_index(&gen->hash_types, type);
    if (index < 0) {
        return cpp_format(gen, "frt::hash_scalar(%s)", value);
    }
    return cpp_format(gen, "hash_%d{}(%s)", index, value);
}

static void emit_hash_definitions(Codegen *gen) {
    size_t n;
    for (n = 0; n < gen->hash_types.count; n++) {
        FreyaType *type = gen->hash_types.items[n];
        size_t i;
        cpp_line(gen, "std::size_t hash_%zu::operator()(const %s& "
                      "value) const {",
                 n, cpp_type(gen, type));
        gen->indent++;
        switch (type->kind) {
        case FREYA_TYPE_RANGE:
            cpp_line(gen, "return frt::hash_scalar(value);");
            break;
        case FREYA_TYPE_TUPLE: {
            cpp_line(gen, "std::size_t seed = 0;");
            for (i = 0; i < type->params.count; i++) {
                cpp_line(gen, "seed = frt::hash_combine(seed, %s);",
                         hash_call(
                             gen,
                             *(FreyaType **)freya_vec_get(
                                 &type->params, i),
                             cpp_format(gen, "std::get<%zu>(value)",
                                        i)));
            }
            cpp_line(gen, "return seed;");
            break;
        }
        case FREYA_TYPE_ENUM: {
            int index = cpp_find_enum_type(gen, type);
            FreyaEnumDecl *decl = cpp_enum_at(gen, index);
            cpp_line(gen, "std::size_t seed = frt::hash_scalar("
                          "value.tag);");
            cpp_line(gen, "switch (value.tag) {");
            for (i = 0; i < decl->variants.count; i++) {
                FreyaEnumVariant *variant =
                    (FreyaEnumVariant *)freya_vec_get(&decl->variants,
                                                      i);
                if (variant->payload == NULL ||
                    variant->payload->kind == FREYA_TYPE_VOID) {
                    cpp_line(gen, "case %zu: break;", i);
                } else {
                    cpp_line(gen,
                             "case %zu: seed = frt::hash_combine("
                             "seed, %s); break;",
                             i,
                             hash_call(gen, variant->payload,
                                       cpp_format(
                                           gen,
                                           "std::get<%zu>("
                                           "value.payload)",
                                           i)));
                }
            }
            cpp_line(gen, "default: break;");
            cpp_line(gen, "}");
            cpp_line(gen, "return seed;");
            break;
        }
        default:
            cpp_line(gen, "return frt::hash_scalar(value);");
            break;
        }
        gen->indent--;
        cpp_line(gen, "}");
        cpp_line(gen, "bool eqh_%zu::operator()(const %s& a, "
                      "const %s& b) const {",
                 n, cpp_type(gen, type), cpp_type(gen, type));
        gen->indent++;
        {
            int eq_index = cpp_type_list_index(&gen->eq_types, type);
            if (eq_index >= 0) {
                cpp_line(gen, "return eq_%d(a, b, 0);", eq_index);
            } else {
                cpp_line(gen, "return a == b;");
            }
        }
        gen->indent--;
        cpp_line(gen, "}");
    }
}

static char *copy_call(Codegen *gen, FreyaType *type,
                       const char *value) {
    int index = cpp_type_list_index(&gen->deepcopy_types, type);
    if (index < 0) return freya_arena_strdup(gen->arena, value);
    return cpp_format(gen, "copy_%d(%s, ctx, span)", index, value);
}

static void emit_deepcopy_definitions(Codegen *gen) {
    size_t n;
    for (n = 0; n < gen->deepcopy_types.count; n++) {
        FreyaType *type = gen->deepcopy_types.items[n];
        size_t i;
        cpp_line(gen, "%s copy_%zu(const %s& value, "
                      "frt::DeepCopy& ctx, frt::Span span) {",
                 cpp_type(gen, type), n, cpp_type(gen, type));
        gen->indent++;
        switch (type->kind) {
        case FREYA_TYPE_ARRAY:
            cpp_line(gen, "if (auto found = ctx.lookup(value.items)) "
                          "{");
            gen->indent++;
            cpp_line(gen, "%s out;", cpp_type(gen, type));
            cpp_line(gen, "out.items = found;");
            cpp_line(gen, "return out;");
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "%s out;", cpp_type(gen, type));
            cpp_line(gen, "ctx.remember(value.items, out.items);");
            cpp_line(gen, "out.items->reserve(value.items->size());");
            cpp_line(gen, "for (const auto& item : *value.items) {");
            gen->indent++;
            cpp_line(gen, "out.items->push_back(%s);",
                     copy_call(gen, type->elem, "item"));
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "return out;");
            break;
        case FREYA_TYPE_MAP: {
            FreyaType *key =
                *(FreyaType **)freya_vec_get(&type->type_args, 0);
            FreyaType *value_type =
                *(FreyaType **)freya_vec_get(&type->type_args, 1);
            cpp_line(gen, "if (auto found = ctx.lookup(value.impl)) "
                          "{");
            gen->indent++;
            cpp_line(gen, "%s out;", cpp_type(gen, type));
            cpp_line(gen, "out.impl = found;");
            cpp_line(gen, "return out;");
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "%s out;", cpp_type(gen, type));
            cpp_line(gen, "ctx.remember(value.impl, out.impl);");
            cpp_line(gen, "for (const auto& entry : "
                          "value.impl->entries) {");
            gen->indent++;
            cpp_line(gen, "out.insert(%s, %s);",
                     copy_call(gen, key, "entry.first"),
                     copy_call(gen, value_type, "entry.second"));
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "return out;");
            break;
        }
        case FREYA_TYPE_SET: {
            FreyaType *elem =
                *(FreyaType **)freya_vec_get(&type->type_args, 0);
            cpp_line(gen, "if (auto found = ctx.lookup(value.impl)) "
                          "{");
            gen->indent++;
            cpp_line(gen, "%s out;", cpp_type(gen, type));
            cpp_line(gen, "out.impl = found;");
            cpp_line(gen, "return out;");
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "%s out;", cpp_type(gen, type));
            cpp_line(gen, "ctx.remember(value.impl, out.impl);");
            cpp_line(gen, "for (const auto& entry : "
                          "value.impl->entries) {");
            gen->indent++;
            cpp_line(gen, "out.add(%s);",
                     copy_call(gen, elem, "entry"));
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "return out;");
            break;
        }
        case FREYA_TYPE_TUPLE: {
            CppBuf args;
            cpp_buf_init(&args);
            for (i = 0; i < type->params.count; i++) {
                if (i > 0) cpp_buf_puts(&args, ", ");
                cpp_buf_puts(
                    &args,
                    copy_call(gen,
                              *(FreyaType **)freya_vec_get(
                                  &type->params, i),
                              cpp_format(gen, "std::get<%zu>(value)",
                                         i)));
            }
            cpp_line(gen, "return %s{%s};", cpp_type(gen, type),
                     args.data);
            cpp_buf_free(&args);
            break;
        }
        case FREYA_TYPE_STRUCT: {
            int index = cpp_find_struct_type(gen, type);
            FreyaStructDecl *decl = cpp_struct_at(gen, index);
            cpp_line(gen, "%s out;", cpp_type(gen, type));
            for (i = 0; i < decl->fields.count; i++) {
                FreyaStructField *field =
                    (FreyaStructField *)freya_vec_get(&decl->fields,
                                                      i);
                cpp_line(gen, "out.f_%s = %s;", field->name,
                         copy_call(gen, field->type,
                                   cpp_format(gen, "value.f_%s",
                                              field->name)));
            }
            cpp_line(gen, "return out;");
            break;
        }
        case FREYA_TYPE_ENUM: {
            int index = cpp_find_enum_type(gen, type);
            FreyaEnumDecl *decl = cpp_enum_at(gen, index);
            cpp_line(gen, "switch (value.tag) {");
            for (i = 0; i < decl->variants.count; i++) {
                FreyaEnumVariant *variant =
                    (FreyaEnumVariant *)freya_vec_get(&decl->variants,
                                                      i);
                if (variant->payload == NULL ||
                    variant->payload->kind == FREYA_TYPE_VOID) {
                    cpp_line(gen, "case %zu: return %s;", i,
                             cpp_enum_make(gen, type, i, ""));
                } else {
                    cpp_line(
                        gen, "case %zu: return %s;", i,
                        cpp_enum_make(
                            gen, type, i,
                            copy_call(gen, variant->payload,
                                      cpp_format(gen,
                                                 "std::get<%zu>("
                                                 "value.payload)",
                                                 i))));
                }
            }
            cpp_line(gen, "default: return value;");
            cpp_line(gen, "}");
            break;
        }
        case FREYA_TYPE_DYN:
            cpp_line(gen, "if (value.vt == nullptr) return value;");
            cpp_line(gen, "return value.vt->clone(value, ctx, span);");
            break;
        case FREYA_TYPE_ITERATOR:
        case FREYA_TYPE_FUTURE:
        case FREYA_TYPE_TASK:
        case FREYA_TYPE_CALLBACK: {
            const char *kind_name =
                type->kind == FREYA_TYPE_FUTURE   ? "Future"
                : type->kind == FREYA_TYPE_TASK   ? "Task"
                : type->kind == FREYA_TYPE_CALLBACK
                    ? "Callback"
                    : "iterator";
            cpp_line(gen,
                     "frt::fail(span, \"a %s value cannot be sent "
                     "between threads; send data, strings, "
                     "closures, or channels instead\");",
                     kind_name);
            break;
        }
        case FREYA_TYPE_CELL:
            cpp_line(gen, "if (value == nullptr) return value;");
            cpp_line(gen, "if (auto found = ctx.lookup(value)) {");
            gen->indent++;
            cpp_line(gen, "return found;");
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "auto out = std::make_shared<%s>();",
                     cpp_type(gen, type->elem));
            cpp_line(gen, "ctx.remember(value, out);");
            cpp_line(gen, "*out = %s;",
                     copy_call(gen, type->elem, "*value"));
            cpp_line(gen, "return out;");
            break;
        default:
            cpp_line(gen, "return value;");
            break;
        }
        gen->indent--;
        cpp_line(gen, "}");
    }
}

static char *tojson_call(Codegen *gen, FreyaType *type,
                         const char *value) {
    int index = cpp_type_list_index(&gen->tojson_types, type);
    if (index < 0) {
        return cpp_format(gen,
                          "frt::JsonOutcome{false, frt::Json{}, "
                          "\"function, iterator, and cell values "
                          "cannot be reflected to JSON\"}");
    }
    (void)value;
    return cpp_format(gen, "tojson_%d(%s, depth + 1)", index, value);
}

static void emit_tojson_definitions(Codegen *gen) {
    size_t n;
    for (n = 0; n < gen->tojson_types.count; n++) {
        FreyaType *type = gen->tojson_types.items[n];
        size_t i;
        cpp_line(gen, "frt::JsonOutcome tojson_%zu(const %s& value, "
                      "int depth) {",
                 n, cpp_type(gen, type));
        gen->indent++;
        cpp_line(gen, "frt::JsonOutcome out;");
        cpp_line(gen, "if (depth > 128) {");
        gen->indent++;
        cpp_line(gen, "out.error = \"value is nested deeper than "
                      "128 (or cyclic) and cannot be reflected to "
                      "JSON\";");
        cpp_line(gen, "return out;");
        gen->indent--;
        cpp_line(gen, "}");
        switch (type->kind) {
        case FREYA_TYPE_VOID:
            cpp_line(gen, "out.ok = true;");
            cpp_line(gen, "return out;");
            break;
        case FREYA_TYPE_BOOL:
            cpp_line(gen, "out.ok = true;");
            cpp_line(gen, "out.value = frt::Json::make_bool(value);");
            cpp_line(gen, "return out;");
            break;
        case FREYA_TYPE_INT:
        case FREYA_TYPE_I32:
        case FREYA_TYPE_U32:
        case FREYA_TYPE_U64:
            cpp_line(gen, "out.ok = true;");
            cpp_line(gen, "out.value = frt::Json::make_number("
                          "static_cast<double>(value));");
            cpp_line(gen, "return out;");
            break;
        case FREYA_TYPE_FLOAT:
        case FREYA_TYPE_F32:
            cpp_line(gen, "if (!std::isfinite(static_cast<double>("
                          "value))) {");
            gen->indent++;
            cpp_line(gen, "out.error = \"non-finite float cannot be "
                          "reflected to JSON\";");
            cpp_line(gen, "return out;");
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "out.ok = true;");
            cpp_line(gen, "out.value = frt::Json::make_number("
                          "static_cast<double>(value));");
            cpp_line(gen, "return out;");
            break;
        case FREYA_TYPE_CHAR:
            cpp_line(gen, "out.ok = true;");
            cpp_line(gen, "out.value = frt::Json::make_string("
                          "frt::char_string(value));");
            cpp_line(gen, "return out;");
            break;
        case FREYA_TYPE_STRING:
            cpp_line(gen, "out.ok = true;");
            cpp_line(gen, "out.value = "
                          "frt::Json::make_string(value);");
            cpp_line(gen, "return out;");
            break;
        case FREYA_TYPE_RANGE:
            cpp_line(gen, "out.ok = true;");
            cpp_line(gen, "out.value.kind = frt::Json::Kind::Object;");
            cpp_line(gen, "out.value.put(\"start\", "
                          "frt::Json::make_number(static_cast<double>("
                          "value.start)));");
            cpp_line(gen, "out.value.put(\"end\", "
                          "frt::Json::make_number(static_cast<double>("
                          "value.end)));");
            cpp_line(gen, "out.value.put(\"inclusive\", "
                          "frt::Json::make_bool(value.inclusive));");
            cpp_line(gen, "return out;");
            break;
        case FREYA_TYPE_ARRAY:
            cpp_line(gen, "out.value.kind = frt::Json::Kind::Array;");
            cpp_line(gen, "for (const auto& item : *value.items) {");
            gen->indent++;
            cpp_line(gen, "auto converted = %s;",
                     tojson_call(gen, type->elem, "item"));
            cpp_line(gen, "if (!converted.ok) return converted;");
            cpp_line(gen, "out.value.items.push_back("
                          "std::move(converted.value));");
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "out.ok = true;");
            cpp_line(gen, "return out;");
            break;
        case FREYA_TYPE_TUPLE:
            cpp_line(gen, "out.value.kind = frt::Json::Kind::Array;");
            for (i = 0; i < type->params.count; i++) {
                cpp_line(gen, "{");
                gen->indent++;
                cpp_line(gen, "auto converted = %s;",
                         tojson_call(
                             gen,
                             *(FreyaType **)freya_vec_get(
                                 &type->params, i),
                             cpp_format(gen, "std::get<%zu>(value)",
                                        i)));
                cpp_line(gen, "if (!converted.ok) return converted;");
                cpp_line(gen, "out.value.items.push_back("
                              "std::move(converted.value));");
                gen->indent--;
                cpp_line(gen, "}");
            }
            cpp_line(gen, "out.ok = true;");
            cpp_line(gen, "return out;");
            break;
        case FREYA_TYPE_STRUCT: {
            int index = cpp_find_struct_type(gen, type);
            FreyaStructDecl *decl = cpp_struct_at(gen, index);
            cpp_line(gen, "out.value.kind = frt::Json::Kind::Object;");
            for (i = 0; i < decl->fields.count; i++) {
                FreyaStructField *field =
                    (FreyaStructField *)freya_vec_get(&decl->fields,
                                                      i);
                if (!field->is_pub) continue;
                cpp_line(gen, "{");
                gen->indent++;
                cpp_line(gen, "auto converted = %s;",
                         tojson_call(gen, field->type,
                                     cpp_format(gen, "value.f_%s",
                                                field->name)));
                cpp_line(gen, "if (!converted.ok) return converted;");
                cpp_line(gen, "out.value.put(\"%s\", "
                              "std::move(converted.value));",
                         field->name);
                gen->indent--;
                cpp_line(gen, "}");
            }
            cpp_line(gen, "out.ok = true;");
            cpp_line(gen, "return out;");
            break;
        }
        case FREYA_TYPE_ENUM: {
            int index = cpp_find_enum_type(gen, type);
            FreyaEnumDecl *decl = cpp_enum_at(gen, index);
            if (cpp_type_is_option(type)) {
                cpp_line(gen, "if (value.tag == 1) {");
                gen->indent++;
                cpp_line(gen, "out.ok = true;");
                cpp_line(gen, "return out;");
                gen->indent--;
                cpp_line(gen, "}");
                FreyaEnumVariant *some =
                    (FreyaEnumVariant *)freya_vec_get(&decl->variants,
                                                      0);
                if (some->payload == NULL ||
                    some->payload->kind == FREYA_TYPE_VOID) {
                    cpp_line(gen, "out.ok = true;");
                    cpp_line(gen, "return out;");
                } else {
                    cpp_line(gen, "return %s;",
                             tojson_call(gen, some->payload,
                                         "std::get<0>(value.payload)"));
                }
                break;
            }
            cpp_line(gen, "out.value.kind = frt::Json::Kind::Object;");
            cpp_line(gen, "switch (value.tag) {");
            for (i = 0; i < decl->variants.count; i++) {
                FreyaEnumVariant *variant =
                    (FreyaEnumVariant *)freya_vec_get(&decl->variants,
                                                      i);
                cpp_line(gen, "case %zu:", i);
                gen->indent++;
                cpp_line(gen, "out.value.put(\"variant\", "
                              "frt::Json::make_string(\"%s\"));",
                         variant->name);
                if (variant->payload != NULL &&
                    variant->payload->kind != FREYA_TYPE_VOID) {
                    cpp_line(gen, "{");
                    gen->indent++;
                    cpp_line(gen, "auto converted = %s;",
                             tojson_call(
                                 gen, variant->payload,
                                 cpp_format(gen,
                                            "std::get<%zu>("
                                            "value.payload)",
                                            i)));
                    cpp_line(gen,
                             "if (!converted.ok) return converted;");
                    cpp_line(gen, "out.value.put(\"payload\", "
                                  "std::move(converted.value));");
                    gen->indent--;
                    cpp_line(gen, "}");
                }
                cpp_line(gen, "break;");
                gen->indent--;
            }
            cpp_line(gen, "default: break;");
            cpp_line(gen, "}");
            cpp_line(gen, "out.ok = true;");
            cpp_line(gen, "return out;");
            break;
        }
        case FREYA_TYPE_MAP: {
            FreyaType *key =
                *(FreyaType **)freya_vec_get(&type->type_args, 0);
            FreyaType *value_type =
                *(FreyaType **)freya_vec_get(&type->type_args, 1);
            if (key->kind != FREYA_TYPE_STRING) {
                cpp_line(gen, "out.error = \"only Map<string, V> "
                              "reflects to a JSON object\";");
                cpp_line(gen, "return out;");
                break;
            }
            cpp_line(gen, "out.value.kind = frt::Json::Kind::Object;");
            cpp_line(gen, "for (const auto& entry : "
                          "value.impl->entries) {");
            gen->indent++;
            cpp_line(gen, "auto converted = %s;",
                     tojson_call(gen, value_type, "entry.second"));
            cpp_line(gen, "if (!converted.ok) return converted;");
            cpp_line(gen, "out.value.put(entry.first, "
                          "std::move(converted.value));");
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "out.ok = true;");
            cpp_line(gen, "return out;");
            break;
        }
        case FREYA_TYPE_SET: {
            FreyaType *elem =
                *(FreyaType **)freya_vec_get(&type->type_args, 0);
            cpp_line(gen, "out.value.kind = frt::Json::Kind::Array;");
            cpp_line(gen, "for (const auto& entry : "
                          "value.impl->entries) {");
            gen->indent++;
            cpp_line(gen, "auto converted = %s;",
                     tojson_call(gen, elem, "entry"));
            cpp_line(gen, "if (!converted.ok) return converted;");
            cpp_line(gen, "out.value.items.push_back("
                          "std::move(converted.value));");
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "out.ok = true;");
            cpp_line(gen, "return out;");
            break;
        }
        case FREYA_TYPE_DYN:
            cpp_line(gen, "if (value.vt == nullptr) {");
            gen->indent++;
            cpp_line(gen, "out.ok = true;");
            cpp_line(gen, "return out;");
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "return value.vt->to_json(value.obj.get(), "
                          "value.aux, depth + 1);");
            break;
        default:
            cpp_line(gen, "out.error = \"function, iterator, and "
                          "cell values cannot be reflected to "
                          "JSON\";");
            cpp_line(gen, "return out;");
            break;
        }
        gen->indent--;
        cpp_line(gen, "}");
    }
}

static char *fromjson_call(Codegen *gen, FreyaType *type,
                           const char *json, const char *out) {
    int index = cpp_type_list_index(&gen->fromjson_types, type);
    if (index < 0) {
        return cpp_format(gen, "false");
    }
    return cpp_format(gen, "fromjson_%d(%s, %s, depth + 1, error)",
                      index, json, out);
}

static void emit_shape_fail(Codegen *gen, const char *expected) {
    cpp_line(gen, "error = \"JSON value does not match the "
                  "reflected type: expected %s\";",
             expected);
    cpp_line(gen, "return false;");
}

static void emit_fromjson_definitions(Codegen *gen) {
    size_t n;
    for (n = 0; n < gen->fromjson_types.count; n++) {
        FreyaType *type = gen->fromjson_types.items[n];
        size_t i;
        cpp_line(gen, "bool fromjson_%zu(const frt::Json& json, "
                      "%s& out, int depth, std::string& error) {",
                 n, cpp_storage_type(gen, type));
        gen->indent++;
        cpp_line(gen, "if (depth > 128) {");
        gen->indent++;
        cpp_line(gen, "error = \"JSON value is nested deeper than "
                      "128\";");
        cpp_line(gen, "return false;");
        gen->indent--;
        cpp_line(gen, "}");
        switch (type->kind) {
        case FREYA_TYPE_VOID:
            cpp_line(gen, "if (json.kind != frt::Json::Kind::Null) {");
            gen->indent++;
            emit_shape_fail(gen, "null");
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "out = frt::Unit{};");
            cpp_line(gen, "return true;");
            break;
        case FREYA_TYPE_BOOL:
            cpp_line(gen, "if (json.kind != frt::Json::Kind::Bool) {");
            gen->indent++;
            emit_shape_fail(gen, "bool");
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "out = json.boolean;");
            cpp_line(gen, "return true;");
            break;
        case FREYA_TYPE_INT:
        case FREYA_TYPE_I32:
        case FREYA_TYPE_U32:
        case FREYA_TYPE_U64: {
            const char *range_name =
                type->kind == FREYA_TYPE_INT   ? "int in range"
                : type->kind == FREYA_TYPE_I32 ? "i32 in range"
                : type->kind == FREYA_TYPE_U32 ? "u32 in range"
                                               : "u64 in range";
            const char *lo = type->kind == FREYA_TYPE_INT
                                 ? "-9223372036854775808.0"
                             : type->kind == FREYA_TYPE_I32
                                 ? "-2147483648.0"
                                 : "0.0";
            const char *hi = type->kind == FREYA_TYPE_INT
                                 ? "9223372036854775808.0"
                             : type->kind == FREYA_TYPE_I32
                                 ? "2147483648.0"
                             : type->kind == FREYA_TYPE_U32
                                 ? "4294967296.0"
                                 : "18446744073709551616.0";
            cpp_line(gen, "if (json.kind != "
                          "frt::Json::Kind::Number) {");
            gen->indent++;
            emit_shape_fail(gen, "number");
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "if (!std::isfinite(json.number) || "
                          "std::floor(json.number) != json.number) {");
            gen->indent++;
            emit_shape_fail(gen, "integral number");
            gen->indent--;
            cpp_line(gen, "}");
            if (type->kind == FREYA_TYPE_I32 ||
                type->kind == FREYA_TYPE_U32) {
                /* The VM admits the exact maximum for 32-bit
                   targets. */
                cpp_line(gen, "if (json.number < %s || json.number > "
                              "%s) {",
                         lo,
                         type->kind == FREYA_TYPE_I32
                             ? "2147483647.0"
                             : "4294967295.0");
            } else {
                cpp_line(gen, "if (json.number < %s || json.number >= "
                              "%s) {",
                         lo, hi);
            }
            gen->indent++;
            emit_shape_fail(gen, range_name);
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "out = %s(json.number);",
                     cpp_type(gen, type));
            cpp_line(gen, "return true;");
            break;
        }
        case FREYA_TYPE_FLOAT:
        case FREYA_TYPE_F32:
            cpp_line(gen, "if (json.kind != "
                          "frt::Json::Kind::Number) {");
            gen->indent++;
            emit_shape_fail(gen, "number");
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "out = %s(json.number);",
                     cpp_type(gen, type));
            cpp_line(gen, "return true;");
            break;
        case FREYA_TYPE_CHAR:
            cpp_line(gen, "if (json.kind != "
                          "frt::Json::Kind::String) {");
            gen->indent++;
            emit_shape_fail(gen, "one-character string");
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "{");
            gen->indent++;
            cpp_line(gen, "char32_t cp = 0;");
            cpp_line(gen, "std::size_t step = frt::utf8_decode("
                          "json.text, 0, cp);");
            cpp_line(gen, "if (step == 0 || step != "
                          "json.text.size()) {");
            gen->indent++;
            emit_shape_fail(gen, "one-character string");
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "out = cp;");
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "return true;");
            break;
        case FREYA_TYPE_STRING:
            cpp_line(gen, "if (json.kind != "
                          "frt::Json::Kind::String) {");
            gen->indent++;
            emit_shape_fail(gen, "string");
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "out = json.text;");
            cpp_line(gen, "return true;");
            break;
        case FREYA_TYPE_RANGE:
            cpp_line(gen, "{");
            gen->indent++;
            cpp_line(gen, "const frt::Json* start = "
                          "json.find(\"start\");");
            cpp_line(gen, "const frt::Json* end = json.find(\"end\");");
            cpp_line(gen, "const frt::Json* inclusive = "
                          "json.find(\"inclusive\");");
            cpp_line(gen, "if (start == nullptr || end == nullptr || "
                          "inclusive == nullptr || start->kind != "
                          "frt::Json::Kind::Number || end->kind != "
                          "frt::Json::Kind::Number || "
                          "inclusive->kind != "
                          "frt::Json::Kind::Bool) {");
            gen->indent++;
            emit_shape_fail(gen, "range object {start, end, "
                                 "inclusive}");
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "out = frt::Range{"
                          "static_cast<std::int64_t>(start->number), "
                          "static_cast<std::int64_t>(end->number), "
                          "inclusive->boolean};");
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "return true;");
            break;
        case FREYA_TYPE_ARRAY:
            cpp_line(gen, "if (json.kind != "
                          "frt::Json::Kind::Array) {");
            gen->indent++;
            emit_shape_fail(gen, "array");
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "out = %s{};", cpp_type(gen, type));
            cpp_line(gen, "for (const auto& item : json.items) {");
            gen->indent++;
            cpp_line(gen, "%s element{};",
                     cpp_storage_type(gen, type->elem));
            cpp_line(gen, "if (!%s) return false;",
                     fromjson_call(gen, type->elem, "item",
                                   "element"));
            cpp_line(gen, "out.items->push_back(std::move(element));");
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "return true;");
            break;
        case FREYA_TYPE_TUPLE:
            cpp_line(gen, "if (json.kind != frt::Json::Kind::Array "
                          "|| json.items.size() != %zu) {",
                     type->params.count);
            gen->indent++;
            emit_shape_fail(gen, "tuple array of exact length");
            gen->indent--;
            cpp_line(gen, "}");
            for (i = 0; i < type->params.count; i++) {
                cpp_line(gen, "if (!%s) return false;",
                         fromjson_call(
                             gen,
                             *(FreyaType **)freya_vec_get(
                                 &type->params, i),
                             cpp_format(gen, "json.items[%zu]", i),
                             cpp_format(gen, "std::get<%zu>(out)",
                                        i)));
            }
            cpp_line(gen, "return true;");
            break;
        case FREYA_TYPE_STRUCT: {
            int index = cpp_find_struct_type(gen, type);
            FreyaStructDecl *decl = cpp_struct_at(gen, index);
            int has_private = 0;
            for (i = 0; i < decl->fields.count; i++) {
                FreyaStructField *field =
                    (FreyaStructField *)freya_vec_get(&decl->fields,
                                                      i);
                if (!field->is_pub) has_private = 1;
            }
            cpp_line(gen, "if (json.kind != "
                          "frt::Json::Kind::Object) {");
            gen->indent++;
            emit_shape_fail(gen, "object");
            gen->indent--;
            cpp_line(gen, "}");
            if (has_private) {
                for (i = 0; i < decl->fields.count; i++) {
                    FreyaStructField *field =
                        (FreyaStructField *)freya_vec_get(
                            &decl->fields, i);
                    if (!field->is_pub) {
                        cpp_line(gen,
                                 "error = \"class %s has private "
                                 "field '%s' and cannot be "
                                 "deserialized by reflection\";",
                                 decl->name, field->name);
                        cpp_line(gen, "return false;");
                        break;
                    }
                }
                break;
            }
            cpp_line(gen, "for (const auto& entry : json.entries) {");
            gen->indent++;
            {
                CppBuf cond;
                cpp_buf_init(&cond);
                cpp_buf_puts(&cond, "if (!(");
                if (decl->fields.count == 0) {
                    cpp_buf_puts(&cond, "false");
                }
                for (i = 0; i < decl->fields.count; i++) {
                    FreyaStructField *field =
                        (FreyaStructField *)freya_vec_get(
                            &decl->fields, i);
                    if (i > 0) cpp_buf_puts(&cond, " || ");
                    cpp_buf_printf(&cond, "entry.first == \"%s\"",
                                   field->name);
                }
                cpp_buf_puts(&cond, ")) {");
                cpp_line(gen, "%s", cond.data);
                cpp_buf_free(&cond);
            }
            gen->indent++;
            emit_shape_fail(gen, "object with only declared fields");
            gen->indent--;
            cpp_line(gen, "}");
            gen->indent--;
            cpp_line(gen, "}");
            for (i = 0; i < decl->fields.count; i++) {
                FreyaStructField *field =
                    (FreyaStructField *)freya_vec_get(&decl->fields,
                                                      i);
                cpp_line(gen, "{");
                gen->indent++;
                cpp_line(gen, "const frt::Json* found = "
                              "json.find(\"%s\");",
                         field->name);
                cpp_line(gen, "if (found == nullptr) {");
                gen->indent++;
                emit_shape_fail(gen,
                                "object with every declared field");
                gen->indent--;
                cpp_line(gen, "}");
                cpp_line(gen, "if (!%s) return false;",
                         fromjson_call(
                             gen, field->type, "*found",
                             cpp_format(gen, "out.f_%s",
                                        field->name)));
                gen->indent--;
                cpp_line(gen, "}");
            }
            cpp_line(gen, "return true;");
            break;
        }
        case FREYA_TYPE_ENUM: {
            int index = cpp_find_enum_type(gen, type);
            FreyaEnumDecl *decl = cpp_enum_at(gen, index);
            if (cpp_type_is_option(type)) {
                FreyaEnumVariant *some =
                    (FreyaEnumVariant *)freya_vec_get(&decl->variants,
                                                      0);
                cpp_line(gen, "if (json.kind == "
                              "frt::Json::Kind::Null) {");
                gen->indent++;
                cpp_line(gen, "out = %s;",
                         cpp_enum_make(gen, type, 1, ""));
                cpp_line(gen, "return true;");
                gen->indent--;
                cpp_line(gen, "}");
                if (some->payload == NULL ||
                    some->payload->kind == FREYA_TYPE_VOID) {
                    emit_shape_fail(gen, "Option payload");
                    break;
                }
                cpp_line(gen, "{");
                gen->indent++;
                cpp_line(gen, "%s payload{};",
                         cpp_storage_type(gen, some->payload));
                cpp_line(gen, "if (!%s) return false;",
                         fromjson_call(gen, some->payload, "json",
                                       "payload"));
                cpp_line(gen, "out = %s;",
                         cpp_enum_make(gen, type, 0, "payload"));
                gen->indent--;
                cpp_line(gen, "}");
                cpp_line(gen, "return true;");
                break;
            }
            cpp_line(gen, "{");
            gen->indent++;
            cpp_line(gen, "const frt::Json* variant = "
                          "json.find(\"variant\");");
            cpp_line(gen, "if (variant == nullptr || variant->kind "
                          "!= frt::Json::Kind::String) {");
            gen->indent++;
            emit_shape_fail(gen, "enum object {variant, payload}");
            gen->indent--;
            cpp_line(gen, "}");
            for (i = 0; i < decl->variants.count; i++) {
                FreyaEnumVariant *variant =
                    (FreyaEnumVariant *)freya_vec_get(&decl->variants,
                                                      i);
                cpp_line(gen, "if (variant->text == \"%s\") {",
                         variant->name);
                gen->indent++;
                if (variant->payload == NULL ||
                    variant->payload->kind == FREYA_TYPE_VOID) {
                    cpp_line(gen, "if (json.find(\"payload\") != "
                                  "nullptr) {");
                    gen->indent++;
                    emit_shape_fail(gen,
                                    "unit variant without payload");
                    gen->indent--;
                    cpp_line(gen, "}");
                    cpp_line(gen, "out = %s;",
                             cpp_enum_make(gen, type, i, ""));
                    cpp_line(gen, "return true;");
                } else {
                    cpp_line(gen, "const frt::Json* payload = "
                                  "json.find(\"payload\");");
                    cpp_line(gen, "if (payload == nullptr) {");
                    gen->indent++;
                    emit_shape_fail(gen, "enum payload");
                    gen->indent--;
                    cpp_line(gen, "}");
                    cpp_line(gen, "%s converted{};",
                             cpp_storage_type(gen, variant->payload));
                    cpp_line(gen, "if (!%s) return false;",
                             fromjson_call(gen, variant->payload,
                                           "*payload", "converted"));
                    cpp_line(gen, "out = %s;",
                             cpp_enum_make(gen, type, i,
                                           "converted"));
                    cpp_line(gen, "return true;");
                }
                gen->indent--;
                cpp_line(gen, "}");
            }
            emit_shape_fail(gen, "declared enum variant");
            gen->indent--;
            cpp_line(gen, "}");
            break;
        }
        case FREYA_TYPE_MAP: {
            FreyaType *key =
                *(FreyaType **)freya_vec_get(&type->type_args, 0);
            FreyaType *value_type =
                *(FreyaType **)freya_vec_get(&type->type_args, 1);
            if (key->kind != FREYA_TYPE_STRING) {
                cpp_line(gen, "error = \"only Map<string, V> "
                              "deserializes from a JSON object\";");
                cpp_line(gen, "return false;");
                break;
            }
            cpp_line(gen, "if (json.kind != "
                          "frt::Json::Kind::Object) {");
            gen->indent++;
            emit_shape_fail(gen, "object");
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "out = %s{};", cpp_type(gen, type));
            cpp_line(gen, "for (const auto& entry : json.entries) {");
            gen->indent++;
            cpp_line(gen, "%s converted{};",
                     cpp_storage_type(gen, value_type));
            cpp_line(gen, "if (!%s) return false;",
                     fromjson_call(gen, value_type, "entry.second",
                                   "converted"));
            cpp_line(gen, "out.insert(entry.first, "
                          "std::move(converted));");
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "return true;");
            break;
        }
        case FREYA_TYPE_SET: {
            FreyaType *elem =
                *(FreyaType **)freya_vec_get(&type->type_args, 0);
            cpp_line(gen, "if (json.kind != "
                          "frt::Json::Kind::Array) {");
            gen->indent++;
            emit_shape_fail(gen, "array");
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "out = %s{};", cpp_type(gen, type));
            cpp_line(gen, "for (const auto& item : json.items) {");
            gen->indent++;
            cpp_line(gen, "%s converted{};",
                     cpp_storage_type(gen, elem));
            cpp_line(gen, "if (!%s) return false;",
                     fromjson_call(gen, elem, "item", "converted"));
            cpp_line(gen, "out.add(std::move(converted));");
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "return true;");
            break;
        }
        default:
            cpp_line(gen, "error = \"dyn, function, iterator, and "
                          "type parameter values cannot be "
                          "deserialized by reflection\";");
            cpp_line(gen, "return false;");
            break;
        }
        gen->indent--;
        cpp_line(gen, "}");
    }
}

static const char *value_type_name(Codegen *gen, FreyaType *type) {
    switch (type->kind) {
    case FREYA_TYPE_VOID: return "void";
    case FREYA_TYPE_INT: return "int";
    case FREYA_TYPE_FLOAT: return "float";
    case FREYA_TYPE_I32: return "i32";
    case FREYA_TYPE_U32: return "u32";
    case FREYA_TYPE_U64: return "u64";
    case FREYA_TYPE_F32: return "f32";
    case FREYA_TYPE_CHAR: return "char";
    case FREYA_TYPE_BOOL: return "bool";
    case FREYA_TYPE_STRING: return "string";
    case FREYA_TYPE_ARRAY: return "array";
    case FREYA_TYPE_STRUCT:
    case FREYA_TYPE_ENUM:
        return type->struct_name;
    case FREYA_TYPE_RANGE: return "range";
    case FREYA_TYPE_FUNCTION: return "function";
    case FREYA_TYPE_TUPLE: return "tuple";
    case FREYA_TYPE_ITERATOR: return "Iterator";
    case FREYA_TYPE_MAP: return "Map";
    case FREYA_TYPE_SET: return "Set";
    case FREYA_TYPE_DYN:
        return cpp_format(gen, "dyn %s", type->struct_name);
    default: return "unknown";
    }
}

static void emit_getfield_definitions(Codegen *gen) {
    size_t n;
    for (n = 0; n < gen->getfield_types.count; n++) {
        FreyaType *type = gen->getfield_types.items[n];
        size_t i;
        cpp_line(gen, "frt::JsonOutcome getfield_%zu(const %s& "
                      "value, const std::string& name) {",
                 n, cpp_type(gen, type));
        gen->indent++;
        cpp_line(gen, "frt::JsonOutcome out;");
        cpp_line(gen, "int depth = -1;");
        if (type->kind == FREYA_TYPE_DYN) {
            cpp_line(gen, "out.error = \"dyn values expose trait "
                          "methods only; fields are not "
                          "reflected\";");
            cpp_line(gen, "return out;");
        } else if (type->kind != FREYA_TYPE_STRUCT) {
            cpp_line(gen, "out.error = \"value of type %s has no "
                          "reflected fields\";",
                     value_type_name(gen, type));
            cpp_line(gen, "return out;");
        } else {
            int index = cpp_find_struct_type(gen, type);
            FreyaStructDecl *decl = cpp_struct_at(gen, index);
            for (i = 0; i < decl->fields.count; i++) {
                FreyaStructField *field =
                    (FreyaStructField *)freya_vec_get(&decl->fields,
                                                      i);
                cpp_line(gen, "if (name == \"%s\") {", field->name);
                gen->indent++;
                if (!field->is_pub) {
                    cpp_line(gen,
                             "out.error = \"field '%s' of class %s "
                             "is private; reflection does not "
                             "bypass visibility\";",
                             field->name, decl->name);
                    cpp_line(gen, "return out;");
                } else {
                    cpp_demand_tojson(gen, field->type);
                    cpp_line(gen, "return %s;",
                             tojson_call(
                                 gen, field->type,
                                 cpp_format(gen, "value.f_%s",
                                            field->name)));
                }
                gen->indent--;
                cpp_line(gen, "}");
            }
            cpp_line(gen, "out.error = \"type %s has no field '\" + "
                          "name + \"'\";",
                     decl->name);
            cpp_line(gen, "return out;");
        }
        gen->indent--;
        cpp_line(gen, "}");
    }
}

static void emit_calldyn_definitions(Codegen *gen) {
    size_t n;
    int json_index = json_value_enum_index(gen);
    for (n = 0; n < gen->calldyn_types.count; n++) {
        FreyaType *type = gen->calldyn_types.items[n];
        CppDynMethod *methods = NULL;
        size_t count = 0;
        size_t i;
        if (type->kind == FREYA_TYPE_DYN) {
            count = cpp_dyn_methods(gen, type, &methods);
        }
        cpp_line(gen, "frt::JsonOutcome calldyn_%zu(%s& value, "
                      "const std::string& name, "
                      "const frt::Array<en_%d>& args, "
                      "frt::Span span) {",
                 n, cpp_type(gen, type), json_index);
        gen->indent++;
        cpp_line(gen, "frt::JsonOutcome out;");
        cpp_line(gen, "(void)span;");
        if (type->kind != FREYA_TYPE_DYN) {
            cpp_line(gen, "out.error = \"reflect_call_dyn expects "
                          "a dyn trait object as its first "
                          "argument\";");
            cpp_line(gen, "return out;");
        } else {
            for (i = 0; i < count; i++) {
                size_t p;
                cpp_line(gen, "if (name == \"%s\") {",
                         methods[i].method->name);
                gen->indent++;
                cpp_line(gen, "if (args.size() != %zu) {",
                         methods[i].param_count);
                gen->indent++;
                cpp_line(gen,
                         "out.error = \"method '%s' expects %zu "
                         "argument(s), found \" + "
                         "std::to_string(args.size());",
                         methods[i].method->name,
                         methods[i].param_count);
                cpp_line(gen, "return out;");
                gen->indent--;
                cpp_line(gen, "}");
                for (p = 0; p < methods[i].param_count; p++) {
                    cpp_demand_fromjson(gen,
                                        methods[i].param_types[p]);
                    cpp_line(gen, "%s arg_%zu{};",
                             cpp_storage_type(
                                 gen, methods[i].param_types[p]),
                             p);
                    cpp_line(gen, "{");
                    gen->indent++;
                    cpp_line(gen, "std::string error;");
                    cpp_line(gen, "int depth = -1;");
                    cpp_line(gen,
                             "if (!%s) {",
                             fromjson_call(
                                 gen, methods[i].param_types[p],
                                 cpp_format(
                                     gen,
                                     "value_to_json((*args.items)"
                                     "[%zu], 0, span)",
                                     p),
                                 cpp_format(gen, "arg_%zu", p)));
                    gen->indent++;
                    cpp_line(gen, "out.error = error;");
                    cpp_line(gen, "return out;");
                    gen->indent--;
                    cpp_line(gen, "}");
                    gen->indent--;
                    cpp_line(gen, "}");
                }
                cpp_line(gen, "try {");
                gen->indent++;
                {
                    CppBuf call;
                    cpp_buf_init(&call);
                    cpp_buf_printf(&call,
                                   "value.vt->m_%zu(value.obj.get()"
                                   ", value.aux",
                                   i);
                    for (p = 0; p < methods[i].param_count; p++) {
                        cpp_buf_printf(&call, ", arg_%zu", p);
                    }
                    cpp_buf_puts(&call, ")");
                    if (methods[i].return_type->kind ==
                        FREYA_TYPE_VOID) {
                        cpp_line(gen, "%s;", call.data);
                        cpp_line(gen, "out.ok = true;");
                        cpp_line(gen, "return out;");
                    } else {
                        cpp_demand_tojson(gen,
                                          methods[i].return_type);
                        cpp_line(gen, "auto result = %s;",
                                 call.data);
                        cpp_line(gen, "int depth = -1;");
                        cpp_line(gen, "return %s;",
                                 tojson_call(
                                     gen, methods[i].return_type,
                                     "result"));
                    }
                    cpp_buf_free(&call);
                }
                gen->indent--;
                cpp_line(gen, "} catch (const frt::Exit&) {");
                gen->indent++;
                cpp_line(gen, "throw;");
                gen->indent--;
                cpp_line(gen, "} catch (const frt::Error&) {");
                gen->indent++;
                cpp_line(gen, "out.error = \"dyn method call "
                              "failed\";");
                cpp_line(gen, "return out;");
                gen->indent--;
                cpp_line(gen, "}");
                gen->indent--;
                cpp_line(gen, "}");
            }
            cpp_line(gen, "out.error = \"trait %s has no method '\" "
                          "+ name + \"' to call by name\";",
                     type->struct_name);
            cpp_line(gen, "return out;");
        }
        gen->indent--;
        cpp_line(gen, "}");
        free(methods);
    }
}

static void emit_json_converters(Codegen *gen) {
    int index = json_value_enum_index(gen);
    if (!gen->uses_json_converters || index < 0) return;
    cpp_line(gen, "en_%d json_to_value(const frt::Json& json) {",
             index);
    gen->indent++;
    cpp_line(gen, "switch (json.kind) {");
    cpp_line(gen, "case frt::Json::Kind::Null:");
    gen->indent++;
    cpp_line(gen, "return en_%d{0, std::monostate{}};", index);
    gen->indent--;
    cpp_line(gen, "case frt::Json::Kind::Bool:");
    gen->indent++;
    cpp_line(gen, "return en_%d{1, typename en_%d::Payload("
                  "std::in_place_index<1>, json.boolean)};",
             index, index);
    gen->indent--;
    cpp_line(gen, "case frt::Json::Kind::Number:");
    gen->indent++;
    cpp_line(gen, "return en_%d{2, typename en_%d::Payload("
                  "std::in_place_index<2>, json.number)};",
             index, index);
    gen->indent--;
    cpp_line(gen, "case frt::Json::Kind::String:");
    gen->indent++;
    cpp_line(gen, "return en_%d{3, typename en_%d::Payload("
                  "std::in_place_index<3>, json.text)};",
             index, index);
    gen->indent--;
    cpp_line(gen, "case frt::Json::Kind::Array: {");
    gen->indent++;
    cpp_line(gen, "frt::Array<en_%d> items;", index);
    cpp_line(gen, "items.items->reserve(json.items.size());");
    cpp_line(gen, "for (const auto& item : json.items) {");
    gen->indent++;
    cpp_line(gen, "items.items->push_back(json_to_value(item));");
    gen->indent--;
    cpp_line(gen, "}");
    cpp_line(gen, "return en_%d{4, typename en_%d::Payload("
                  "std::in_place_index<4>, std::move(items))};",
             index, index);
    gen->indent--;
    cpp_line(gen, "}");
    cpp_line(gen, "case frt::Json::Kind::Object: {");
    gen->indent++;
    cpp_line(gen, "frt::Map<std::string, en_%d> object;", index);
    cpp_line(gen, "for (const auto& entry : json.entries) {");
    gen->indent++;
    cpp_line(gen, "object.insert(entry.first, "
                  "json_to_value(entry.second));");
    gen->indent--;
    cpp_line(gen, "}");
    cpp_line(gen, "return en_%d{5, typename en_%d::Payload("
                  "std::in_place_index<5>, std::move(object))};",
             index, index);
    gen->indent--;
    cpp_line(gen, "}");
    cpp_line(gen, "}");
    cpp_line(gen, "return en_%d{0, std::monostate{}};", index);
    gen->indent--;
    cpp_line(gen, "}");
    cpp_line(gen, "frt::Json value_to_json(const en_%d& value, "
                  "int depth, frt::Span span) {",
             index);
    gen->indent++;
    cpp_line(gen, "if (depth > 128) {");
    gen->indent++;
    cpp_line(gen, "frt::fail(span, \"JSON value is nested deeper "
                  "than 128 (or cyclic) and cannot be "
                  "stringified\");");
    gen->indent--;
    cpp_line(gen, "}");
    cpp_line(gen, "switch (value.tag) {");
    cpp_line(gen, "case 0: return frt::Json{};");
    cpp_line(gen, "case 1: return frt::Json::make_bool("
                  "std::get<1>(value.payload));");
    cpp_line(gen, "case 2: return frt::Json::make_number("
                  "std::get<2>(value.payload));");
    cpp_line(gen, "case 3: return frt::Json::make_string("
                  "std::get<3>(value.payload));");
    cpp_line(gen, "case 4: {");
    gen->indent++;
    cpp_line(gen, "frt::Json out;");
    cpp_line(gen, "out.kind = frt::Json::Kind::Array;");
    cpp_line(gen, "for (const auto& item : "
                  "*std::get<4>(value.payload).items) {");
    gen->indent++;
    cpp_line(gen, "out.items.push_back(value_to_json(item, "
                  "depth + 1, span));");
    gen->indent--;
    cpp_line(gen, "}");
    cpp_line(gen, "return out;");
    gen->indent--;
    cpp_line(gen, "}");
    cpp_line(gen, "case 5: {");
    gen->indent++;
    cpp_line(gen, "frt::Json out;");
    cpp_line(gen, "out.kind = frt::Json::Kind::Object;");
    cpp_line(gen, "for (const auto& entry : "
                  "std::get<5>(value.payload).impl->entries) {");
    gen->indent++;
    cpp_line(gen, "out.put(entry.first, value_to_json("
                  "entry.second, depth + 1, span));");
    gen->indent--;
    cpp_line(gen, "}");
    cpp_line(gen, "return out;");
    gen->indent--;
    cpp_line(gen, "}");
    cpp_line(gen, "default: return frt::Json{};");
    cpp_line(gen, "}");
    gen->indent--;
    cpp_line(gen, "}");
}

static char *json_string_literal(Codegen *gen, const char *text) {
    if (text == NULL) return freya_arena_strdup(gen->arena, "frt::Json{}");
    return cpp_format(gen, "frt::Json::make_string(%s)",
                      cpp_escape_string(gen, text, strlen(text)));
}

static void emit_reflect_registry(Codegen *gen) {
    size_t i;
    if (!gen->uses_reflect_registry) return;
    cpp_line(gen, "frt::Array<std::string> reflect_type_names() {");
    gen->indent++;
    cpp_line(gen, "frt::Array<std::string> names;");
    for (i = 0; i < gen->registry.count; i++) {
        cpp_line(gen, "names.items->push_back(%s);",
                 cpp_escape_string(gen, gen->registry.types[i].name,
                                   strlen(gen->registry.types[i]
                                              .name)));
    }
    cpp_line(gen, "return names;");
    gen->indent--;
    cpp_line(gen, "}");
    cpp_line(gen, "frt::Json reflect_type_info(const std::string& "
                  "name) {");
    gen->indent++;
    /* Exact name first, then a unique unqualified name, matching
       the VM registry lookup. */
    cpp_line(gen, "int found = -1;");
    cpp_line(gen, "int unqualified = -1;");
    cpp_line(gen, "int unqualified_count = 0;");
    cpp_line(gen, "static const char* names[] = {");
    gen->indent++;
    for (i = 0; i < gen->registry.count; i++) {
        cpp_line(gen, "%s,",
                 cpp_escape_string(gen, gen->registry.types[i].name,
                                   strlen(gen->registry.types[i]
                                              .name)));
    }
    if (gen->registry.count == 0) cpp_line(gen, "\"\",");
    gen->indent--;
    cpp_line(gen, "};");
    cpp_line(gen, "for (int i = 0; i < %zu; i++) {",
             gen->registry.count);
    gen->indent++;
    cpp_line(gen, "if (name == names[i]) found = i;");
    cpp_line(gen, "std::string full = names[i];");
    cpp_line(gen, "std::size_t dot = full.rfind('.');");
    cpp_line(gen, "std::string bare = dot == std::string::npos "
                  "? full : full.substr(dot + 1);");
    cpp_line(gen, "if (name == bare) {");
    gen->indent++;
    cpp_line(gen, "unqualified = i;");
    cpp_line(gen, "unqualified_count++;");
    gen->indent--;
    cpp_line(gen, "}");
    gen->indent--;
    cpp_line(gen, "}");
    cpp_line(gen, "if (found < 0 && unqualified_count == 1) {");
    gen->indent++;
    cpp_line(gen, "found = unqualified;");
    gen->indent--;
    cpp_line(gen, "}");
    cpp_line(gen, "frt::Json out;");
    cpp_line(gen, "switch (found) {");
    for (i = 0; i < gen->registry.count; i++) {
        FreyaReflectType *type = &gen->registry.types[i];
        size_t j;
        cpp_line(gen, "case %zu: {", i);
        gen->indent++;
        cpp_line(gen, "out.kind = frt::Json::Kind::Object;");
        cpp_line(gen, "out.put(\"name\", %s);",
                 json_string_literal(gen, type->name));
        cpp_line(gen, "out.put(\"kind\", %s);",
                 json_string_literal(gen, type->kind));
        cpp_line(gen, "out.put(\"is_pub\", frt::Json::make_bool(%s));",
                 type->is_pub ? "true" : "false");
        cpp_line(gen, "{");
        gen->indent++;
        cpp_line(gen, "frt::Json list;");
        cpp_line(gen, "list.kind = frt::Json::Kind::Array;");
        for (j = 0; j < type->type_param_count; j++) {
            cpp_line(gen, "list.items.push_back(%s);",
                     json_string_literal(gen,
                                         type->type_params[j]));
        }
        cpp_line(gen, "out.put(\"type_params\", std::move(list));");
        gen->indent--;
        cpp_line(gen, "}");
        cpp_line(gen, "{");
        gen->indent++;
        cpp_line(gen, "frt::Json list;");
        cpp_line(gen, "list.kind = frt::Json::Kind::Array;");
        for (j = 0; j < type->field_count; j++) {
            cpp_line(gen, "{");
            gen->indent++;
            cpp_line(gen, "frt::Json entry;");
            cpp_line(gen, "entry.kind = frt::Json::Kind::Object;");
            cpp_line(gen, "entry.put(\"name\", %s);",
                     json_string_literal(gen, type->fields[j].name));
            cpp_line(gen, "entry.put(\"type_name\", %s);",
                     json_string_literal(
                         gen, type->fields[j].type_name));
            cpp_line(gen, "entry.put(\"is_pub\", "
                          "frt::Json::make_bool(%s));",
                     type->fields[j].is_pub ? "true" : "false");
            cpp_line(gen, "list.items.push_back(std::move(entry));");
            gen->indent--;
            cpp_line(gen, "}");
        }
        cpp_line(gen, "out.put(\"fields\", std::move(list));");
        gen->indent--;
        cpp_line(gen, "}");
        cpp_line(gen, "{");
        gen->indent++;
        cpp_line(gen, "frt::Json list;");
        cpp_line(gen, "list.kind = frt::Json::Kind::Array;");
        for (j = 0; j < type->method_count; j++) {
            FreyaReflectMethod *method = &type->methods[j];
            size_t p;
            cpp_line(gen, "{");
            gen->indent++;
            cpp_line(gen, "frt::Json entry;");
            cpp_line(gen, "entry.kind = frt::Json::Kind::Object;");
            cpp_line(gen, "entry.put(\"name\", %s);",
                     json_string_literal(gen, method->name));
            cpp_line(gen, "entry.put(\"signature\", %s);",
                     json_string_literal(gen, method->signature));
            cpp_line(gen, "entry.put(\"declaring_trait\", %s);",
                     json_string_literal(gen,
                                         method->declaring_trait));
            cpp_line(gen, "{");
            gen->indent++;
            cpp_line(gen, "frt::Json params;");
            cpp_line(gen, "params.kind = frt::Json::Kind::Array;");
            for (p = 0; p < method->param_count; p++) {
                cpp_line(gen, "params.items.push_back(%s);",
                         json_string_literal(
                             gen, method->param_type_names[p]));
            }
            cpp_line(gen, "entry.put(\"param_type_names\", "
                          "std::move(params));");
            gen->indent--;
            cpp_line(gen, "}");
            cpp_line(gen, "entry.put(\"return_type_name\", %s);",
                     json_string_literal(
                         gen, method->return_type_name));
            cpp_line(gen, "entry.put(\"is_pub\", "
                          "frt::Json::make_bool(%s));",
                     method->is_pub ? "true" : "false");
            cpp_line(gen, "entry.put(\"is_static\", "
                          "frt::Json::make_bool(%s));",
                     method->is_static ? "true" : "false");
            cpp_line(gen, "entry.put(\"is_property\", "
                          "frt::Json::make_bool(%s));",
                     method->is_property ? "true" : "false");
            cpp_line(gen, "entry.put(\"is_property_setter\", "
                          "frt::Json::make_bool(%s));",
                     method->is_property_setter ? "true" : "false");
            cpp_line(gen, "entry.put(\"is_constructor\", "
                          "frt::Json::make_bool(%s));",
                     method->is_constructor ? "true" : "false");
            cpp_line(gen, "entry.put(\"var_self\", "
                          "frt::Json::make_bool(%s));",
                     method->var_self ? "true" : "false");
            cpp_line(gen, "entry.put(\"has_default\", "
                          "frt::Json::make_bool(%s));",
                     method->has_default ? "true" : "false");
            cpp_line(gen, "list.items.push_back(std::move(entry));");
            gen->indent--;
            cpp_line(gen, "}");
        }
        cpp_line(gen, "out.put(\"methods\", std::move(list));");
        gen->indent--;
        cpp_line(gen, "}");
        cpp_line(gen, "{");
        gen->indent++;
        cpp_line(gen, "frt::Json list;");
        cpp_line(gen, "list.kind = frt::Json::Kind::Array;");
        for (j = 0; j < type->variant_count; j++) {
            cpp_line(gen, "{");
            gen->indent++;
            cpp_line(gen, "frt::Json entry;");
            cpp_line(gen, "entry.kind = frt::Json::Kind::Object;");
            cpp_line(gen, "entry.put(\"name\", %s);",
                     json_string_literal(gen,
                                         type->variants[j].name));
            cpp_line(gen, "entry.put(\"payload_type_name\", %s);",
                     json_string_literal(
                         gen, type->variants[j].payload_type_name));
            cpp_line(gen, "list.items.push_back(std::move(entry));");
            gen->indent--;
            cpp_line(gen, "}");
        }
        cpp_line(gen, "out.put(\"variants\", std::move(list));");
        gen->indent--;
        cpp_line(gen, "}");
        cpp_line(gen, "{");
        gen->indent++;
        cpp_line(gen, "frt::Json list;");
        cpp_line(gen, "list.kind = frt::Json::Kind::Array;");
        for (j = 0; j < type->supertrait_count; j++) {
            cpp_line(gen, "list.items.push_back(%s);",
                     json_string_literal(gen,
                                         type->supertraits[j]));
        }
        cpp_line(gen, "out.put(\"supertraits\", std::move(list));");
        gen->indent--;
        cpp_line(gen, "}");
        cpp_line(gen, "{");
        gen->indent++;
        cpp_line(gen, "frt::Json list;");
        cpp_line(gen, "list.kind = frt::Json::Kind::Array;");
        for (j = 0; j < type->implemented_trait_count; j++) {
            cpp_line(gen, "list.items.push_back(%s);",
                     json_string_literal(
                         gen, type->implemented_traits[j]));
        }
        cpp_line(gen, "out.put(\"implemented_traits\", "
                      "std::move(list));");
        gen->indent--;
        cpp_line(gen, "}");
        cpp_line(gen, "break;");
        gen->indent--;
        cpp_line(gen, "}");
    }
    cpp_line(gen, "default: break;");
    cpp_line(gen, "}");
    cpp_line(gen, "return out;");
    gen->indent--;
    cpp_line(gen, "}");
}

/* ----------------------------------------------------------------
   Function bodies and program assembly. Bodies are generated
   first into their own buffers so helper demand discovered while
   lowering is known before declarations are emitted.
   ---------------------------------------------------------------- */

static void gen_function_body(Codegen *gen, int index) {
    FreyaFunction *function = cpp_function_at(gen, index);
    size_t i;
    size_t mark;
    const char *saved_file = gen->current_file;
    FreyaFunction *saved_function = gen->current_function;
    gen->current_file = function->file;
    gen->current_function = function;
    gen->indent = 0;
    cpp_line(gen, "%s fn_%d(", cpp_type(gen, function->return_type),
             index);
    /* Parameters and captures, named. */
    {
        CppBuf params;
        int first = 1;
        cpp_buf_init(&params);
        mark = cpp_scope_mark(gen);
        for (i = 0; i < function->params.count; i++) {
            FreyaParam *param =
                (FreyaParam *)freya_vec_get(&function->params, i);
            char *cpp_name = cpp_declare_local(
                gen, param->name, param->type, param->is_captured);
            if (!first) cpp_buf_puts(&params, ", ");
            first = 0;
            if (param->is_variadic) {
                cpp_buf_printf(&params, "frt::Array<%s> %s",
                               cpp_type(gen, param->type), cpp_name);
            } else if (i == 0 && function_self_by_ref(function)) {
                cpp_buf_printf(&params, "%s& %s",
                               cpp_type(gen, param->type), cpp_name);
            } else {
                cpp_buf_printf(&params, "%s %s",
                               cpp_type(gen, param->type), cpp_name);
            }
        }
        for (i = 0; i < function->captures.count; i++) {
            FreyaCapture *capture = (FreyaCapture *)freya_vec_get(
                &function->captures, i);
            char *cpp_name = cpp_declare_local(
                gen, capture->name, capture->type, capture->mutable);
            if (!first) cpp_buf_puts(&params, ", ");
            first = 0;
            if (capture->mutable) {
                cpp_buf_printf(&params, "std::shared_ptr<%s> %s",
                               cpp_type(gen, capture->type),
                               cpp_name);
            } else {
                cpp_buf_printf(&params, "%s %s",
                               cpp_type(gen, capture->type),
                               cpp_name);
            }
        }
        cpp_buf_puts(cpp_out(gen), params.data == NULL ? "" : params.data);
        cpp_buf_free(&params);
    }
    cpp_emit(gen, ") { // %s\n", function->name);
    gen->indent = 1;
    if (!function->is_async && !function->is_generator) {
        cpp_line(gen, "frt::DepthGuard depth_guard(%s);",
                 cpp_span(gen, function->span));
    }
    /* Captured parameters move into shared cells. */
    for (i = 0; i < function->params.count; i++) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&function->params, i);
        if (param->is_captured) {
            CppLocal *local = cpp_lookup_local(gen, param->name);
            cpp_line(gen, "auto %s_cell = std::make_shared<%s>(%s);",
                     local->cpp, cpp_type(gen, param->type),
                     local->cpp);
            /* The local now names the cell. */
            if (i == 0 && function_self_by_ref(function)) {
                /* Body reads and writes go through the cell; sync
                   it back into the referenced self on every exit
                   so the caller writeback observes them. */
                cpp_line(gen,
                         "frt::Defer self_sync{[&] { %s = *%s_cell; "
                         "}};",
                         local->cpp, local->cpp);
            }
            local->cpp = cpp_format(gen, "%s_cell", local->cpp);
        }
    }
    cpp_gen_block(gen, &function->body);
    if (function->is_generator) {
        cpp_line(gen, "co_return;");
    } else if (function->is_async) {
        if (function->return_type->elem != NULL &&
            function->return_type->elem->kind == FREYA_TYPE_VOID) {
            cpp_line(gen, "co_return frt::Unit{};");
        } else {
            cpp_line(gen, "co_return %s{};",
                     cpp_storage_type(gen,
                                      function->return_type->elem));
        }
    } else if (function->return_type->kind == FREYA_TYPE_VOID) {
        cpp_line(gen, "return;");
    } else if (function->return_type->kind == FREYA_TYPE_PTR) {
        cpp_line(gen, "return nullptr;");
    } else {
        cpp_line(gen, "return %s{};",
                 cpp_type(gen, function->return_type));
    }
    gen->indent = 0;
    cpp_line(gen, "}");
    cpp_scope_leave(gen, mark);
    gen->current_file = saved_file;
    gen->current_function = saved_function;
}


/* Releases every heap allocation the generator owns. Arena
   allocations belong to the caller and are not freed here. */
static void codegen_cleanup(Codegen *gen) {
    /* buffers[0] is the output; deeper slots are owned by the
       body buffers or released by cpp_pop_buffer. */
    if (gen->buffers[0].data != NULL) {
        cpp_buf_free(&gen->buffers[0]);
    }
    free(gen->function_reachable);
    free(gen->struct_reachable);
    free(gen->enum_reachable);
    free(gen->dyn_types);
    free(gen->eq_types.items);
    free(gen->display_types.items);
    free(gen->hash_types.items);
    free(gen->deepcopy_types.items);
    free(gen->tojson_types.items);
    free(gen->fromjson_types.items);
    free(gen->getfield_types.items);
    free(gen->calldyn_types.items);
    free(gen->callback_types.items);
    free(gen->locals);
}

char *freya_generate_cpp(FreyaArena *arena, FreyaProgram *program,
                         const char *entry_path, FreyaDiagList *diags) {
    Codegen gen;
    size_t i;
    int main_index = -1;
    CppBuf *bodies;
    char *result;
    memset(&gen, 0, sizeof gen);
    gen.arena = arena;
    gen.program = program;
    gen.diags = diags;
    gen.entry_path = entry_path;
    gen.current_file = entry_path;
    cpp_buf_init(&gen.buffers[0]);

    /* Remove test blocks, exactly like ordinary compilation. */
    {
        size_t write = 0;
        for (i = 0; i < program->functions.count; i++) {
            FreyaFunction *function = (FreyaFunction *)freya_vec_get(
                &program->functions, i);
            FreyaCompileOptions options;
            memset(&options, 0, sizeof options);
            if (freya_compiler_test_block_compiled(options,
                                                   function)) {
                if (write != i) {
                    *(FreyaFunction *)freya_vec_get(
                        &program->functions, write) = *function;
                }
                write++;
            }
        }
        program->functions.count = write;
    }
    freya_compiler_reflect_snapshot(arena, program, &gen.registry);
    if (!freya_monomorphize(arena, program, diags)) {
        codegen_cleanup(&gen);
        return NULL;
    }
    freya_compiler_reflect_append_instantiations(arena, program,
                                                 &gen.registry);

    gen.function_reachable =
        (char *)calloc(program->functions.count == 0
                           ? 1
                           : program->functions.count,
                       1);
    gen.struct_reachable = (char *)calloc(
        program->structs.count == 0 ? 1 : program->structs.count, 1);
    gen.enum_reachable = (char *)calloc(
        program->enums.count == 0 ? 1 : program->enums.count, 1);
    for (i = 0; i < program->functions.count; i++) {
        FreyaFunction *function = (FreyaFunction *)freya_vec_get(
            &program->functions, i);
        if (strcmp(function->name, "main") == 0) {
            main_index = (int)i;
        }
    }
    if (main_index < 0) {
        cpp_error(&gen, freya_span_make(0, 0, 1, 1),
                  "C++ code generation requires a main function");
        codegen_cleanup(&gen);
        return NULL;
    }
    mark_function(&gen, main_index);
    if (gen.failed) {
        codegen_cleanup(&gen);
        return NULL;
    }

    /* Bodies first: lowering discovers helper demand. */
    bodies = (CppBuf *)calloc(program->functions.count,
                               sizeof(CppBuf));
    for (i = 0; i < program->functions.count; i++) {
        FreyaFunction *function;
        if (!gen.function_reachable[i]) continue;
        function = cpp_function_at(&gen, (int)i);
        if (function->is_extern || function->is_host) continue;
        cpp_push_buffer(&gen);
        gen_function_body(&gen, (int)i);
        bodies[i] = *cpp_out(&gen);
        gen.buffers[gen.buffer_depth].data = NULL;
        gen.buffer_depth--;
    }
    if (gen.failed) {
        for (i = 0; i < program->functions.count; i++) {
            if (bodies[i].data != NULL) cpp_buf_free(&bodies[i]);
        }
        free(bodies);
        codegen_cleanup(&gen);
        return NULL;
    }

    gen.indent = 0;
    cpp_line(&gen, "// Generated by freya build --target cpp from "
                   "%s. Do not edit.",
             entry_path);
    cpp_line(&gen, "// Compile as C++20, for example:");
    cpp_line(&gen, "//   c++ -std=c++20 -O2 %s -o program",
             "program.cpp");
    {
        unsigned long chunk;
        for (chunk = 0; chunk < FREYA_CPP_RUNTIME_CHUNK_COUNT;
             chunk++) {
            cpp_buf_puts(cpp_out(&gen),
                         FREYA_CPP_RUNTIME_CHUNKS[chunk]);
        }
    }
    cpp_line(&gen, "namespace frt_gen {");
    emit_forward_declarations(&gen);
    emit_definitions(&gen);
    emit_helper_declarations(&gen);
    emit_function_prototypes(&gen);
    emit_callback_bridges(&gen);
    for (i = 0; i < program->functions.count; i++) {
        FreyaFunction *function;
        if (!gen.function_reachable[i]) continue;
        function = cpp_function_at(&gen, (int)i);
        if (function->is_extern) {
            emit_extern_wrapper(&gen, (int)i);
        }
    }
    for (i = 0; i < program->functions.count; i++) {
        if (bodies[i].data != NULL) {
            cpp_buf_putn(cpp_out(&gen), bodies[i].data,
                         bodies[i].length);
            cpp_buf_free(&bodies[i]);
        }
    }
    free(bodies);
    emit_eq_definitions(&gen);
    emit_display_definitions(&gen);
    emit_hash_definitions(&gen);
    emit_deepcopy_definitions(&gen);
    emit_tojson_definitions(&gen);
    emit_fromjson_definitions(&gen);
    emit_getfield_definitions(&gen);
    emit_calldyn_definitions(&gen);
    emit_json_converters(&gen);
    emit_reflect_registry(&gen);
    cpp_line(&gen, "} // namespace frt_gen");
    cpp_line(&gen, "int main(int argc, char** argv) {");
    gen.indent = 1;
    cpp_line(&gen, "frt::init_streams();");
    cpp_line(&gen, "for (int i = 1; i < argc; i++) {");
    gen.indent++;
    cpp_line(&gen, "frt::program_args().push_back(argv[i]);");
    gen.indent--;
    cpp_line(&gen, "}");
    cpp_line(&gen, "try {");
    gen.indent++;
    {
        FreyaFunction *main_fn = cpp_function_at(&gen, main_index);
        if (main_fn->return_type->kind == FREYA_TYPE_VOID) {
            cpp_line(&gen, "frt_gen::fn_%d();", main_index);
            cpp_line(&gen, "return 0;");
        } else {
            cpp_line(&gen, "return static_cast<int>(frt_gen::fn_%d());",
                     main_index);
        }
    }
    gen.indent--;
    cpp_line(&gen, "} catch (const frt::Exit& exit) {");
    gen.indent++;
    cpp_line(&gen, "return exit.code;");
    gen.indent--;
    cpp_line(&gen, "} catch (const frt::Error& error) {");
    gen.indent++;
    cpp_line(&gen, "if (error.has_span) {");
    gen.indent++;
    cpp_line(&gen, "std::fprintf(stderr, \"%%s:%%d:%%d: "
                   "error[%%s]: %%s\\n\", error.span.file, "
                   "error.span.line, error.span.column, "
                   "frt::error_code_for(error.message), "
                   "error.message.c_str());");
    gen.indent--;
    cpp_line(&gen, "} else {");
    gen.indent++;
    cpp_line(&gen, "std::fprintf(stderr, \"error[%%s]: %%s\\n\", "
                   "frt::error_code_for(error.message), "
                   "error.message.c_str());");
    gen.indent--;
    cpp_line(&gen, "}");
    cpp_line(&gen, "return 1;");
    gen.indent--;
    cpp_line(&gen, "}");
    gen.indent = 0;
    cpp_line(&gen, "}");
    if (gen.failed) {
        codegen_cleanup(&gen);
        return NULL;
    }
    result = (char *)malloc(gen.buffers[0].length + 1);
    if (result == NULL) {
        fputs("freya: out of memory\n", stderr);
        exit(2);
    }
    memcpy(result, gen.buffers[0].data, gen.buffers[0].length + 1);
    codegen_cleanup(&gen);
    return result;
}
