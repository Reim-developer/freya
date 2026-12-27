#include "compiler/internal.h"

#include "compiler/monomorphize.h"
#include "core/alloc.h"

#include <stdlib.h>
#include <string.h>

/* Controlled-reflection registry snapshot and descriptors. */
static const char *reflect_strdup(FreyaArena *arena, const char *text) {
    return freya_arena_strdup(arena, text == NULL ? "" : text);
}

static const char *reflect_type_name(FreyaArena *arena,
                                     const FreyaType *type) {
    char buffer[512];
    if (type == NULL) return reflect_strdup(arena, "void");
    freya_type_name(type, buffer, sizeof buffer);
    return reflect_strdup(arena, buffer);
}

static FreyaReflectType *reflect_add_type(FreyaArena *arena,
                                          ReflectRegistry *registry,
                                          const char *name,
                                          const char *kind, int is_pub) {
    FreyaReflectType *type;
    if (registry->count == registry->capacity) {
        size_t capacity = registry->capacity == 0 ? 16
                                                  : registry->capacity * 2;
        FreyaReflectType *grown = (FreyaReflectType *)freya_arena_alloc(
            arena, capacity * sizeof *grown);
        if (registry->types != NULL) {
            memcpy(grown, registry->types,
                   registry->count * sizeof *grown);
        }
        registry->types = grown;
        registry->capacity = capacity;
    }
    type = &registry->types[registry->count++];
    memset(type, 0, sizeof *type);
    type->name = reflect_strdup(arena, name);
    type->kind = kind;
    type->is_pub = is_pub;
    return type;
}

static const char **reflect_string_array(FreyaArena *arena, size_t count) {
    const char **items;
    if (count == 0) return NULL;
    items = (const char **)freya_arena_alloc(arena,
                                             count * sizeof *items);
    memset(items, 0, count * sizeof *items);
    return items;
}

static void reflect_type_params(FreyaArena *arena, FreyaReflectType *type,
                                const FreyaVec *params) {
    size_t i;
    type->type_param_count = params->count;
    type->type_params = reflect_string_array(arena, params->count);
    for (i = 0; i < params->count; i++) {
        const FreyaTypeParam *param =
            (const FreyaTypeParam *)freya_vec_get(params, i);
        type->type_params[i] = reflect_strdup(arena, param->name);
    }
}


/* Runtime-retention custom annotations of one declaration,
   with declared defaults materialized into the argument list.
   Source-retention and builtin annotations are compiler/LSP
   metadata only and never enter the registry. */
static void reflect_annotations(FreyaArena *arena,
                                const FreyaProgram *program,
                                const FreyaVec *annotations,
                                FreyaReflectAnnotation **out,
                                size_t *count_out) {
    size_t i;
    size_t count = 0;
    *out = NULL;
    *count_out = 0;
    if (annotations == NULL) {
        return;
    }
    for (i = 0; i < annotations->count; i++) {
        const FreyaAnnotation *annotation =
            (const FreyaAnnotation *)freya_vec_get(annotations, i);
        const FreyaAnnotationDecl *decl = NULL;
        size_t d;
        if (annotation->resolved_name == NULL) {
            continue;
        }
        for (d = 0; d < program->annotation_decls.count; d++) {
            const FreyaAnnotationDecl *candidate =
                (const FreyaAnnotationDecl *)freya_vec_get(
                    &program->annotation_decls, d);
            if (candidate->name != NULL &&
                strcmp(candidate->name,
                       annotation->resolved_name) == 0) {
                decl = candidate;
                break;
            }
        }
        if (decl == NULL || decl->retention_runtime != 1) {
            continue;
        }
        count++;
    }
    if (count == 0) {
        return;
    }
    *out = (FreyaReflectAnnotation *)freya_arena_alloc(
        arena, count * sizeof **out);
    memset(*out, 0, count * sizeof **out);
    *count_out = count;
    count = 0;
    for (i = 0; i < annotations->count; i++) {
        const FreyaAnnotation *annotation =
            (const FreyaAnnotation *)freya_vec_get(annotations, i);
        const FreyaAnnotationDecl *decl = NULL;
        FreyaReflectAnnotation *entry;
        size_t d;
        size_t p;
        size_t positional = 0;
        if (annotation->resolved_name == NULL) {
            continue;
        }
        for (d = 0; d < program->annotation_decls.count; d++) {
            const FreyaAnnotationDecl *candidate =
                (const FreyaAnnotationDecl *)freya_vec_get(
                    &program->annotation_decls, d);
            if (candidate->name != NULL &&
                strcmp(candidate->name,
                       annotation->resolved_name) == 0) {
                decl = candidate;
                break;
            }
        }
        if (decl == NULL || decl->retention_runtime != 1) {
            continue;
        }
        entry = &(*out)[count++];
        entry->name = reflect_strdup(arena, decl->name);
        entry->arg_count = decl->params.count;
        if (entry->arg_count > 0) {
            entry->args = (FreyaReflectAnnotationArg *)
                freya_arena_alloc(arena,
                                  entry->arg_count *
                                      sizeof *entry->args);
            memset(entry->args, 0,
                   entry->arg_count * sizeof *entry->args);
        }
        for (p = 0; p < decl->params.count; p++) {
            const FreyaAnnotationParam *param =
                (const FreyaAnnotationParam *)freya_vec_get(
                    &decl->params, p);
            const FreyaAnnotationArg *value =
                freya_annotation_arg(annotation, param->name);
            size_t a;
            size_t seen = 0;
            if (value == NULL) {
                for (a = 0; a < annotation->args.count; a++) {
                    const FreyaAnnotationArg *candidate =
                        (const FreyaAnnotationArg *)freya_vec_get(
                            &annotation->args, a);
                    if (candidate->name != NULL) {
                        continue;
                    }
                    if (seen == positional) {
                        value = candidate;
                        break;
                    }
                    seen++;
                }
                positional++;
            }
            if (value == NULL && param->has_default) {
                value = &param->default_value;
            }
            entry->args[p].name = reflect_strdup(arena, param->name);
            if (value != NULL) {
                entry->args[p].kind = (int)value->kind;
                entry->args[p].text =
                    value->text == NULL
                        ? NULL
                        : reflect_strdup(arena, value->text);
                entry->args[p].integer_value = value->integer_value;
                entry->args[p].float_value = value->float_value;
                entry->args[p].boolean_value = value->boolean_value;
            }
        }
    }
}

static FreyaReflectMethod reflect_method(FreyaArena *arena,
                                         const FreyaProgram *program,
                                         const FreyaFunction *function,
                                         const char *declaring_trait,
                                         int is_pub) {
    FreyaReflectMethod method;
    char signature[1024];
    size_t used;
    size_t i;
    size_t first = 0;
    memset(&method, 0, sizeof method);
    /* An overload member reflects under its source name;
       its parameter types distinguish it in the method
       list. The mangled internal name never surfaces. */
    method.name = reflect_strdup(
        arena, function->overload_name != NULL
                   ? function->overload_name
                   : function->name);
    method.declaring_trait =
        declaring_trait == NULL ? NULL
                                : reflect_strdup(arena, declaring_trait);
    method.is_pub = is_pub;
    method.is_static = function->is_static;
    method.is_property = function->is_property;
    method.is_property_setter = function->is_property_setter;
    method.is_constructor = function->is_constructor;
    method.has_default = function->has_body;
    reflect_annotations(arena, program, &function->annotations,
                        &method.annotations,
                        &method.annotation_count);
    if (function->params.count > 0) {
        const FreyaParam *param =
            (const FreyaParam *)freya_vec_get(&function->params, 0);
        if (param->name != NULL && strcmp(param->name, "self") == 0) {
            first = 1;
            method.mutable_self = param->is_mutable;
            method.reference_self = param->is_reference;
        }
    }
    method.param_count = function->params.count - first;
    method.param_type_names =
        reflect_string_array(arena, method.param_count);
    for (i = first; i < function->params.count; i++) {
        const FreyaParam *param =
            (const FreyaParam *)freya_vec_get(&function->params, i);
        method.param_type_names[i - first] =
            reflect_type_name(arena, param->type);
    }
    method.return_type_name =
        reflect_type_name(arena, function->return_type);
    method.return_is_reference = function->return_is_reference;
    snprintf(signature, sizeof signature, "%s%s(",
             method.reference_self
                 ? "reference self "
                 : method.mutable_self ? "mutable variable self "
                                       : "",
             method.name);
    for (i = first; i < function->params.count; i++) {
        const FreyaParam *param =
            (const FreyaParam *)freya_vec_get(&function->params, i);
        char inner[256];
        freya_type_name(param->type, inner, sizeof inner);
        used = strlen(signature);
        if (used + 1 < sizeof signature) {
            snprintf(signature + used, sizeof signature - used,
                     "%s%s%s: %s%s", i == first ? "" : ", ",
                     param->is_reference && param->is_mutable
                         ? "mutable reference "
                         : param->is_reference ? "reference "
                                               : param->is_mutable
                                                     ? "mutable variable "
                                                     : "",
                     param->name, inner,
                     param->is_variadic ? "..." : "");
        }
    }
    used = strlen(signature);
    if (used + 1 < sizeof signature) {
        snprintf(signature + used, sizeof signature - used,
                 ") returns %s%s",
                 method.return_is_reference ? "reference " : "",
                 method.return_type_name);
    }
    method.signature = reflect_strdup(arena, signature);
    return method;
}

static void reflect_push_method(FreyaArena *arena, FreyaReflectType *type,
                                FreyaReflectMethod method) {
    FreyaReflectMethod *grown = (FreyaReflectMethod *)freya_arena_alloc(
        arena, (type->method_count + 1) * sizeof *grown);
    if (type->methods != NULL) {
        memcpy(grown, type->methods,
               type->method_count * sizeof *grown);
    }
    grown[type->method_count++] = method;
    type->methods = grown;
}

static void reflect_push_string(FreyaArena *arena, const char ***items,
                                size_t *count, const char *text) {
    const char **grown = reflect_string_array(arena, *count + 1);
    size_t i;
    for (i = 0; i < *count; i++) grown[i] = (*items)[i];
    grown[*count] = reflect_strdup(arena, text);
    *items = grown;
    (*count)++;
}

static const char *reflect_bound_name(FreyaArena *arena,
                                      const FreyaBound *bound) {
    char buffer[512];
    size_t used;
    size_t i;
    snprintf(buffer, sizeof buffer, "%s", bound->trait_name);
    if (bound->type_args.count > 0) {
        used = strlen(buffer);
        snprintf(buffer + used, sizeof buffer - used, "<");
        for (i = 0; i < bound->type_args.count; i++) {
            char inner[128];
            freya_type_name(
                *(FreyaType *const *)freya_vec_get(&bound->type_args, i),
                inner, sizeof inner);
            used = strlen(buffer);
            if (used + 1 < sizeof buffer) {
                snprintf(buffer + used, sizeof buffer - used, "%s%s",
                         i == 0 ? "" : ", ", inner);
            }
        }
        used = strlen(buffer);
        if (used + 1 < sizeof buffer) {
            snprintf(buffer + used, sizeof buffer - used, ">");
        }
    }
    return reflect_strdup(arena, buffer);
}

static const char *reflect_implement_trait_name(FreyaArena *arena,
                                           const FreyaImplementDecl *implement) {
    char buffer[512];
    size_t used;
    size_t i;
    snprintf(buffer, sizeof buffer, "%s", implement->trait_name);
    if (implement->trait_args.count > 0) {
        used = strlen(buffer);
        snprintf(buffer + used, sizeof buffer - used, "<");
        for (i = 0; i < implement->trait_args.count; i++) {
            char inner[128];
            freya_type_name(
                *(FreyaType *const *)freya_vec_get(&implement->trait_args, i),
                inner, sizeof inner);
            used = strlen(buffer);
            if (used + 1 < sizeof buffer) {
                snprintf(buffer + used, sizeof buffer - used, "%s%s",
                         i == 0 ? "" : ", ", inner);
            }
        }
        used = strlen(buffer);
        if (used + 1 < sizeof buffer) {
            snprintf(buffer + used, sizeof buffer - used, ">");
        }
    }
    return reflect_strdup(arena, buffer);
}

static FreyaReflectType *reflect_find(ReflectRegistry *registry,
                                      const char *name) {
    size_t i;
    for (i = 0; i < registry->count; i++) {
        if (strcmp(registry->types[i].name, name) == 0) {
            return &registry->types[i];
        }
    }
    return NULL;
}

void freya_compiler_reflect_snapshot(FreyaArena *arena, FreyaProgram *program,
                             ReflectRegistry *registry) {
    size_t i;
    size_t j;
    size_t k;
    memset(registry, 0, sizeof *registry);
    for (i = 0; i < program->structs.count; i++) {
        const FreyaStructDecl *decl =
            (const FreyaStructDecl *)freya_vec_get(&program->structs, i);
        FreyaReflectType *type = reflect_add_type(
            arena, registry, decl->name,
            decl->is_class ? "class" : "structure", decl->is_pub);
        reflect_type_params(arena, type, &decl->type_params);
        reflect_annotations(arena, program, &decl->annotations,
                            &type->annotations,
                            &type->annotation_count);
        type->field_count = decl->fields.count;
        if (type->field_count > 0) {
            type->fields = (FreyaReflectField *)freya_arena_alloc(
                arena, type->field_count * sizeof *type->fields);
            for (j = 0; j < decl->fields.count; j++) {
                const FreyaStructField *field =
                    (const FreyaStructField *)freya_vec_get(
                        &decl->fields, j);
                type->fields[j].name = reflect_strdup(arena, field->name);
                type->fields[j].type_name =
                    reflect_type_name(arena, field->type);
                type->fields[j].is_pub = field->is_pub;
                type->fields[j].is_reference = field->is_reference;
                type->fields[j].is_mutable = field->is_mutable;
                reflect_annotations(
                    arena, program, &field->annotations,
                    &type->fields[j].annotations,
                    &type->fields[j].annotation_count);
            }
        }
    }
    for (i = 0; i < program->enums.count; i++) {
        const FreyaEnumDecl *decl =
            (const FreyaEnumDecl *)freya_vec_get(&program->enums, i);
        FreyaReflectType *type =
            reflect_add_type(arena, registry, decl->name, "enumeration",
                             decl->is_pub);
        reflect_type_params(arena, type, &decl->type_params);
        reflect_annotations(arena, program, &decl->annotations,
                            &type->annotations,
                            &type->annotation_count);
        type->variant_count = decl->variants.count;
        if (type->variant_count > 0) {
            type->variants = (FreyaReflectVariant *)freya_arena_alloc(
                arena, type->variant_count * sizeof *type->variants);
            for (j = 0; j < decl->variants.count; j++) {
                const FreyaEnumVariant *variant =
                    (const FreyaEnumVariant *)freya_vec_get(
                        &decl->variants, j);
                type->variants[j].name =
                    reflect_strdup(arena, variant->name);
                type->variants[j].payload_type_name =
                    variant->payload == NULL
                        ? NULL
                        : reflect_type_name(arena, variant->payload);
                reflect_annotations(
                    arena, program, &variant->annotations,
                    &type->variants[j].annotations,
                    &type->variants[j].annotation_count);
            }
        }
    }
    for (i = 0; i < program->traits.count; i++) {
        const FreyaTraitDecl *decl =
            (const FreyaTraitDecl *)freya_vec_get(&program->traits, i);
        FreyaReflectType *type =
            reflect_add_type(arena, registry, decl->name, "trait",
                             decl->is_pub);
        reflect_type_params(arena, type, &decl->type_params);
        reflect_annotations(arena, program, &decl->annotations,
                            &type->annotations,
                            &type->annotation_count);
        for (j = 0; j < decl->supertraits.count; j++) {
            const FreyaBound *bound =
                (const FreyaBound *)freya_vec_get(&decl->supertraits, j);
            reflect_push_string(arena, &type->supertraits,
                                &type->supertrait_count,
                                reflect_bound_name(arena, bound));
        }
        for (j = 0; j < decl->methods.count; j++) {
            const FreyaFunction *method =
                (const FreyaFunction *)freya_vec_get(&decl->methods, j);
            reflect_push_method(arena, type,
                                reflect_method(arena, program, method, decl->name,
                                               1));
        }
    }
    /* Methods and implemented traits from implement blocks, in implement
       declaration order. Default trait methods an implement does not
       override are included with the trait as declaring trait. */
    for (i = 0; i < program->implement_blocks.count; i++) {
        const FreyaImplementDecl *implement =
            (const FreyaImplementDecl *)freya_vec_get(&program->implement_blocks, i);
        const char *receiver = implement->receiver == NULL
                                   ? NULL
                                   : implement->receiver->struct_name;
        FreyaReflectType *type;
        if (receiver == NULL) continue;
        type = reflect_find(registry, receiver);
        if (type == NULL) continue;
        if (implement->trait_name != NULL) {
            reflect_push_string(arena, &type->implemented_traits,
                                &type->implemented_trait_count,
                                reflect_implement_trait_name(arena, implement));
        }
        for (j = 0; j < implement->methods.count; j++) {
            const FreyaFunction *method =
                (const FreyaFunction *)freya_vec_get(&implement->methods, j);
            int is_pub = method->is_pub;
            reflect_push_method(
                arena, type,
                reflect_method(arena, program, method, implement->trait_name, is_pub));
        }
        if (implement->trait_name != NULL) {
            const FreyaTraitDecl *trait = NULL;
            for (j = 0; j < program->traits.count; j++) {
                const FreyaTraitDecl *candidate =
                    (const FreyaTraitDecl *)freya_vec_get(
                        &program->traits, j);
                if (strcmp(candidate->name, implement->trait_name) == 0) {
                    trait = candidate;
                    break;
                }
            }
            if (trait != NULL) {
                for (j = 0; j < trait->methods.count; j++) {
                    const FreyaFunction *method =
                        (const FreyaFunction *)freya_vec_get(
                            &trait->methods, j);
                    int overridden = 0;
                    if (!method->has_body) continue;
                    for (k = 0; k < implement->methods.count; k++) {
                        const FreyaFunction *own =
                            (const FreyaFunction *)freya_vec_get(
                                &implement->methods, k);
                        if (strcmp(own->name, method->name) == 0) {
                            overridden = 1;
                            break;
                        }
                    }
                    if (!overridden) {
                        reflect_push_method(
                            arena, type,
                            reflect_method(arena, program, method, trait->name,
                                           1));
                    }
                }
            }
        }
    }
}

/* After monomorphization, append generic instantiations that the
   snapshot does not already name (Box<integer>, Option<string>, ...),
   with concrete field and variant payload types. Methods of an
   instantiation are the declaration's methods; type_info on the
   generic declaration carries them with parameter types. */
void freya_compiler_reflect_append_instantiations(FreyaArena *arena,
                                          FreyaProgram *program,
                                          ReflectRegistry *registry) {
    size_t i;
    size_t j;
    for (i = 0; i < program->structs.count; i++) {
        const FreyaStructDecl *decl =
            (const FreyaStructDecl *)freya_vec_get(&program->structs, i);
        FreyaReflectType *type;
        if (reflect_find(registry, decl->name) != NULL) continue;
        type = reflect_add_type(arena, registry, decl->name,
                                decl->is_class ? "class" : "structure",
                                decl->is_pub);
        type->field_count = decl->fields.count;
        if (type->field_count > 0) {
            type->fields = (FreyaReflectField *)freya_arena_alloc(
                arena, type->field_count * sizeof *type->fields);
            for (j = 0; j < decl->fields.count; j++) {
                const FreyaStructField *field =
                    (const FreyaStructField *)freya_vec_get(
                        &decl->fields, j);
                type->fields[j].name = reflect_strdup(arena, field->name);
                type->fields[j].type_name =
                    reflect_type_name(arena, field->type);
                type->fields[j].is_pub = field->is_pub;
                type->fields[j].is_reference = field->is_reference;
                type->fields[j].is_mutable = field->is_mutable;
                reflect_annotations(
                    arena, program, &field->annotations,
                    &type->fields[j].annotations,
                    &type->fields[j].annotation_count);
            }
        }
    }
    for (i = 0; i < program->enums.count; i++) {
        const FreyaEnumDecl *decl =
            (const FreyaEnumDecl *)freya_vec_get(&program->enums, i);
        FreyaReflectType *type;
        if (reflect_find(registry, decl->name) != NULL) continue;
        type = reflect_add_type(arena, registry, decl->name, "enumeration",
                                decl->is_pub);
        type->variant_count = decl->variants.count;
        if (type->variant_count > 0) {
            type->variants = (FreyaReflectVariant *)freya_arena_alloc(
                arena, type->variant_count * sizeof *type->variants);
            for (j = 0; j < decl->variants.count; j++) {
                const FreyaEnumVariant *variant =
                    (const FreyaEnumVariant *)freya_vec_get(
                        &decl->variants, j);
                type->variants[j].name =
                    reflect_strdup(arena, variant->name);
                type->variants[j].payload_type_name =
                    variant->payload == NULL
                        ? NULL
                        : reflect_type_name(arena, variant->payload);
                reflect_annotations(
                    arena, program, &variant->annotations,
                    &type->variants[j].annotations,
                    &type->variants[j].annotation_count);
            }
        }
    }
}

/* Descriptor for one reflect::from_json<T> call, built from the
   post-monomorphization T. The CALL_STD enum-index operand carries
   the descriptor index for this one primitive; the descriptor
   itself records the Result<T, string> enum index. */
static FreyaReflectDescriptor *reflect_descriptor(FreyaArena *arena,
                                                  const FreyaIrType *type,
                                                  int depth) {
    FreyaReflectDescriptor *descriptor =
        (FreyaReflectDescriptor *)freya_arena_alloc(
            arena, sizeof *descriptor);
    size_t i;
    memset(descriptor, 0, sizeof *descriptor);
    if (type == NULL || depth > 64) {
        descriptor->kind = FREYA_TYPE_ERROR;
        return descriptor;
    }
    descriptor->kind = type->kind;
    descriptor->name =
        type->struct_name == NULL
            ? NULL
            : reflect_strdup(arena, type->struct_name);
    if (type->elem != NULL) {
        descriptor->elem =
            reflect_descriptor(arena, type->elem, depth + 1);
    }
    if (type->type_args.count > 0) {
        descriptor->arg_count = type->type_args.count;
        descriptor->args = (FreyaReflectDescriptor **)freya_arena_alloc(
            arena, descriptor->arg_count * sizeof *descriptor->args);
        for (i = 0; i < type->type_args.count; i++) {
            descriptor->args[i] = reflect_descriptor(
                arena,
                *(FreyaIrType *const *)freya_vec_get(&type->type_args, i),
                depth + 1);
        }
    } else if (type->params.count > 0) {
        descriptor->arg_count = type->params.count;
        descriptor->args = (FreyaReflectDescriptor **)freya_arena_alloc(
            arena, descriptor->arg_count * sizeof *descriptor->args);
        for (i = 0; i < type->params.count; i++) {
            descriptor->args[i] = reflect_descriptor(
                arena,
                *(FreyaIrType *const *)freya_vec_get(&type->params, i),
                depth + 1);
        }
    }
    if (type->return_type != NULL) {
        descriptor->return_type =
            reflect_descriptor(arena, type->return_type, depth + 1);
    }
    return descriptor;
}

size_t freya_compiler_reflect_descriptor_index(Compiler *compiler,
                                       FreyaIrExpr *expr) {
    FreyaCompiledProgram *compiled = compiler->compiled;
    FreyaReflectDescriptor *descriptor =
        reflect_descriptor(compiler->arena, expr->reflect_type, 0);
    int found = -1;
    if (expr->type != NULL && expr->type->kind == FREYA_TYPE_ENUM) {
        found = freya_compiler_find_enum_index(compiler, expr->type->struct_name);
    }
    descriptor->result_enum_index =
        found >= 0 ? (size_t)found : 0xFFFFu;
    if (compiled->reflect_descriptor_count ==
        compiled->reflect_descriptor_capacity) {
        compiled->reflect_descriptor_capacity =
            compiled->reflect_descriptor_capacity == 0
                ? 8
                : compiled->reflect_descriptor_capacity * 2;
        compiled->reflect_descriptors =
            (FreyaReflectDescriptor **)freya_xrealloc(
                compiled->reflect_descriptors,
                compiled->reflect_descriptor_capacity *
                    sizeof *compiled->reflect_descriptors);
    }
    compiled->reflect_descriptors[compiled->reflect_descriptor_count] =
        descriptor;
    return compiled->reflect_descriptor_count++;
}

int freya_compiler_test_block_compiled(FreyaCompileOptions options,
                               const FreyaFunction *function) {
    if (!function->is_test && !function->is_setup &&
        !function->is_teardown) {
        return 1;
    }
    if (!options.include_tests) {
        return 0;
    }
    return !options.entry_tests_only || function->in_entry_module;
}

