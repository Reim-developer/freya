#include "build/internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Graph construction, validation, the shared structured
   text builder, and backend dispatch. See
   include/freya/build_graph.h for the contract. */

static char *copy_string(const char *text) {
    size_t length = strlen(text) + 1;
    char *copy = (char *)malloc(length);
    if (copy != NULL) memcpy(copy, text, length);
    return copy;
}

static void list_free(FreyaBuildStringList *list) {
    size_t i;
    for (i = 0; i < list->count; i++) free(list->items[i]);
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->capacity = 0;
}

static int list_add(FreyaBuildStringList *list,
                    const char *value) {
    char *copy;
    if (list->count == list->capacity) {
        size_t capacity =
            list->capacity == 0 ? 4 : list->capacity * 2;
        char **items = (char **)realloc(
            list->items, capacity * sizeof *items);
        if (items == NULL) return 0;
        list->items = items;
        list->capacity = capacity;
    }
    copy = copy_string(value);
    if (copy == NULL) return 0;
    list->items[list->count++] = copy;
    return 1;
}

int freya_build_graph_init(FreyaBuildGraph *graph,
                           const char *project_name,
                           const char *entry_module,
                           FreyaBuildProfile profile) {
    memset(graph, 0, sizeof *graph);
    graph->profile = profile;
    graph->project_name = copy_string(project_name);
    graph->entry_module = copy_string(entry_module);
    if (graph->project_name == NULL ||
        graph->entry_module == NULL) {
        freya_build_graph_free(graph);
        return 0;
    }
    return 1;
}

FreyaBuildTarget *freya_build_graph_add_target(
    FreyaBuildGraph *graph, const char *name,
    FreyaBuildTargetKind kind) {
    FreyaBuildTarget *target;
    if (graph->target_count == graph->target_capacity) {
        size_t capacity = graph->target_capacity == 0
                              ? 4
                              : graph->target_capacity * 2;
        FreyaBuildTarget *targets = (FreyaBuildTarget *)realloc(
            graph->targets, capacity * sizeof *targets);
        if (targets == NULL) return NULL;
        graph->targets = targets;
        graph->target_capacity = capacity;
    }
    target = &graph->targets[graph->target_count];
    memset(target, 0, sizeof *target);
    target->kind = kind;
    target->profile = graph->profile;
    target->name = copy_string(name);
    if (target->name == NULL) return NULL;
    graph->target_count++;
    return target;
}

int freya_build_target_add(FreyaBuildTarget *target,
                           FreyaBuildField field,
                           const char *value) {
    FreyaBuildStringList *list;
    switch (field) {
    case FREYA_BUILD_FIELD_SOURCE:
        list = &target->sources;
        break;
    case FREYA_BUILD_FIELD_HEADER:
        list = &target->headers;
        break;
    case FREYA_BUILD_FIELD_DEPENDENCY:
        list = &target->dependencies;
        break;
    case FREYA_BUILD_FIELD_COMPILE_DEFINITION:
        list = &target->compile_definitions;
        break;
    case FREYA_BUILD_FIELD_INCLUDE_DIRECTORY:
        list = &target->include_directories;
        break;
    case FREYA_BUILD_FIELD_LINK_LIBRARY:
        list = &target->link_libraries;
        break;
    case FREYA_BUILD_FIELD_WINDOWS_LINK_LIBRARY:
        list = &target->windows_link_libraries;
        break;
    case FREYA_BUILD_FIELD_ORDER_DEPENDENCY:
        list = &target->order_dependencies;
        break;
    case FREYA_BUILD_FIELD_ARGV:
        list = &target->argv;
        break;
    case FREYA_BUILD_FIELD_ENV:
        list = &target->env;
        break;
    case FREYA_BUILD_FIELD_INPUT:
        list = &target->inputs;
        break;
    case FREYA_BUILD_FIELD_OUTPUT:
        list = &target->outputs;
        break;
    default:
        return 0;
    }
    return list_add(list, value);
}

int freya_build_target_set(char **field, const char *value) {
    char *copy = copy_string(value);
    if (copy == NULL) return 0;
    free(*field);
    *field = copy;
    return 1;
}

const FreyaBuildTarget *freya_build_graph_find(
    const FreyaBuildGraph *graph, const char *name) {
    size_t i;
    for (i = 0; i < graph->target_count; i++) {
        if (strcmp(graph->targets[i].name, name) == 0) {
            return &graph->targets[i];
        }
    }
    return NULL;
}

static int validate_fail(char **error_out, const char *format,
                         ...) {
    if (error_out != NULL) {
        char buffer[512];
        va_list args;
        va_start(args, format);
        size_t prefix = (size_t)snprintf(buffer, sizeof buffer,
                                         "error[E1106]: ");
        vsnprintf(buffer + prefix, sizeof buffer - prefix, format,
                  args);
        va_end(args);
        *error_out = copy_string(buffer);
    }
    return 0;
}

int freya_build_graph_validate(const FreyaBuildGraph *graph,
                               char **error_out) {
    size_t i;
    size_t j;
    size_t buildable = 0;
    size_t imported = 0;
    /* Name indexes over the targets: duplicate detection
       and dependency existence were a pairwise scan and a
       linear search per dependency, quadratic in the target
       count of a generated graph. Totals answer existence;
       the seen count, advanced as the loop passes each
       target, tells whether a later duplicate remains, so
       the first error reported is the one the pairwise
       scan reported. */
    FreyaNameIndex totals;
    FreyaNameIndex seen;
    int result = 1;
    memset(&totals, 0, sizeof totals);
    memset(&seen, 0, sizeof seen);
    if (error_out != NULL) *error_out = NULL;
    if (graph->project_name == NULL ||
        graph->project_name[0] == '\0') {
        result = validate_fail(error_out,
                               "build graph has no project name");
        goto done;
    }
    freya_name_index_init(&totals, graph->target_count);
    freya_name_index_init(&seen, graph->target_count);
    for (i = 0; i < graph->target_count; i++) {
        const char *name = graph->targets[i].name;
        size_t count = 0;
        if (name == NULL) {
            continue;
        }
        (void)freya_name_index_get(&totals, name, &count);
        freya_name_index_put(&totals, name, count + 1, NULL,
                             NULL);
    }
    for (i = 0; i < graph->target_count; i++) {
        const FreyaBuildTarget *target = &graph->targets[i];
        size_t total = 0;
        size_t passed = 0;
        if (target->name == NULL || target->name[0] == '\0') {
            result = validate_fail(error_out,
                                   "build target %zu has no name",
                                   i);
            goto done;
        }
        (void)freya_name_index_get(&totals, target->name, &total);
        (void)freya_name_index_get(&seen, target->name, &passed);
        freya_name_index_put(&seen, target->name, passed + 1,
                             NULL, NULL);
        if (total - passed > 1) {
            result = validate_fail(
                error_out, "duplicate build target '%s'",
                target->name);
            goto done;
        }
        for (j = 0; j < target->dependencies.count; j++) {
            const char *dependency =
                target->dependencies.items[j];
            if (strcmp(dependency, target->name) == 0) {
                result = validate_fail(
                    error_out,
                    "build target '%s' depends on itself",
                    target->name);
                goto done;
            }
            if (!freya_name_index_get(&totals, dependency,
                                      NULL)) {
                result = validate_fail(
                    error_out,
                    "build target '%s' depends on unknown "
                    "target '%s'",
                    target->name, dependency);
                goto done;
            }
        }
        for (j = 0; j < target->order_dependencies.count; j++) {
            const char *dependency =
                target->order_dependencies.items[j];
            if (!freya_name_index_get(&totals, dependency,
                                      NULL)) {
                result = validate_fail(
                    error_out,
                    "build target '%s' is ordered after "
                    "unknown target '%s'",
                    target->name, dependency);
                goto done;
            }
        }
        if (target->kind != FREYA_BUILD_TARGET_IMPORTED_ARCHIVE) {
            buildable++;
        }
        if (target->kind == FREYA_BUILD_TARGET_IMPORTED_ARCHIVE) {
            imported++;
            if (target->imported_location == NULL ||
                target->imported_location_windows == NULL) {
                result = validate_fail(
                    error_out,
                    "imported archive '%s' needs both "
                    "platform locations",
                    target->name);
                goto done;
            }
        } else if (target->kind ==
                   FREYA_BUILD_TARGET_CUSTOM_ACTION) {
            if (target->argv.count == 0 ||
                target->outputs.count == 0) {
                result = validate_fail(
                    error_out,
                    "custom action '%s' needs declared "
                    "argv and outputs",
                    target->name);
                goto done;
            }
        } else if (target->sources.count == 0) {
            result = validate_fail(error_out,
                                   "build target '%s' has no "
                                   "sources",
                                   target->name);
            goto done;
        }
    }
    if (buildable == 0) {
        result = validate_fail(
            error_out, "build graph has no buildable target");
        goto done;
    }
    if ((imported != 0) != (graph->uses_support_bundle != 0)) {
        result = validate_fail(
            error_out,
            "support-bundle flag disagrees with the "
            "imported-archive targets in the graph");
        goto done;
    }
done:
    freya_name_index_free(&totals);
    freya_name_index_free(&seen);
    return result;
}

char *freya_build_graph_render(const FreyaBuildGraph *graph,
                               FreyaBuildBackend backend) {
    if (!freya_build_graph_validate(graph, NULL)) return NULL;
    switch (backend) {
    case FREYA_BUILD_BACKEND_CMAKE:
        return freya_build_render_cmake(graph);
    case FREYA_BUILD_BACKEND_BAZEL:
        return freya_build_render_bazel(graph);
    case FREYA_BUILD_BACKEND_NATIVE:
    default:
        return NULL;
    }
}

const char *freya_build_backend_filename(
    FreyaBuildBackend backend) {
    switch (backend) {
    case FREYA_BUILD_BACKEND_CMAKE:
        return "CMakeLists.txt";
    case FREYA_BUILD_BACKEND_BAZEL:
        return "BUILD.bazel";
    case FREYA_BUILD_BACKEND_NATIVE:
    default:
        return NULL;
    }
}

void freya_build_graph_free(FreyaBuildGraph *graph) {
    size_t i;
    if (graph == NULL) return;
    for (i = 0; i < graph->target_count; i++) {
        FreyaBuildTarget *target = &graph->targets[i];
        free(target->name);
        list_free(&target->sources);
        list_free(&target->headers);
        list_free(&target->dependencies);
        list_free(&target->compile_definitions);
        list_free(&target->include_directories);
        list_free(&target->link_libraries);
        list_free(&target->windows_link_libraries);
        list_free(&target->order_dependencies);
        list_free(&target->argv);
        list_free(&target->env);
        list_free(&target->inputs);
        list_free(&target->outputs);
        free(target->module_source);
        free(target->imported_location);
        free(target->imported_location_windows);
        free(target->precompile_header);
        free(target->custom_root_prefix);
    }
    free(graph->targets);
    free(graph->project_name);
    free(graph->entry_module);
    memset(graph, 0, sizeof *graph);
}

/* Structured text builder shared by the renderers. */

void build_buf_init(BuildBuf *buf) {
    memset(buf, 0, sizeof *buf);
}

void build_buf_free(BuildBuf *buf) {
    free(buf->data);
    memset(buf, 0, sizeof *buf);
}

static void build_buf_reserve(BuildBuf *buf, size_t extra) {
    if (buf->failed) return;
    if (buf->length + extra + 1 > buf->capacity) {
        size_t capacity = buf->capacity == 0 ? 1024 : buf->capacity;
        char *data;
        while (capacity < buf->length + extra + 1) {
            capacity *= 2;
        }
        data = (char *)realloc(buf->data, capacity);
        if (data == NULL) {
            buf->failed = 1;
            return;
        }
        buf->data = data;
        buf->capacity = capacity;
    }
}

void build_buf_puts(BuildBuf *buf, const char *text) {
    size_t length = strlen(text);
    build_buf_reserve(buf, length);
    if (buf->failed) return;
    memcpy(buf->data + buf->length, text, length + 1);
    buf->length += length;
}

static void build_buf_vprintf(BuildBuf *buf, const char *format,
                              va_list args) {
    va_list measure;
    int needed;
    va_copy(measure, args);
    needed = vsnprintf(NULL, 0, format, measure);
    va_end(measure);
    if (needed < 0) {
        buf->failed = 1;
        return;
    }
    build_buf_reserve(buf, (size_t)needed);
    if (buf->failed) return;
    vsnprintf(buf->data + buf->length,
              buf->capacity - buf->length, format, args);
    buf->length += (size_t)needed;
}

void build_buf_printf(BuildBuf *buf, const char *format, ...) {
    va_list args;
    va_start(args, format);
    build_buf_vprintf(buf, format, args);
    va_end(args);
}

void build_buf_line(BuildBuf *buf, const char *format, ...) {
    va_list args;
    va_start(args, format);
    build_buf_vprintf(buf, format, args);
    va_end(args);
    build_buf_puts(buf, "\n");
}

void build_buf_quoted(BuildBuf *buf, const char *text) {
    const char *at;
    build_buf_puts(buf, "\"");
    for (at = text; *at != '\0'; at++) {
        if (*at == '"' || *at == '\\') {
            build_buf_puts(buf, "\\");
        }
        build_buf_reserve(buf, 1);
        if (buf->failed) return;
        buf->data[buf->length++] = *at;
        buf->data[buf->length] = '\0';
    }
    build_buf_puts(buf, "\"");
}

char *build_buf_take(BuildBuf *buf) {
    char *result;
    if (buf->failed) {
        build_buf_free(buf);
        return NULL;
    }
    if (buf->data == NULL) {
        buf->data = copy_string("");
        if (buf->data == NULL) return NULL;
    }
    result = buf->data;
    buf->data = NULL;
    build_buf_free(buf);
    return result;
}

/* Custom-action argv placeholder substitution, shared by
   the renderers so @input0@ means the same declared file
   in every backend spelling. */
char *build_substitute_placeholders(
    const FreyaBuildTarget *target, const char *token,
    const char *root, const char *out,
    const char *input_prefix, const char *input_suffix,
    const char *output_prefix, const char *output_suffix,
    const char *const *input_prefixes) {
    BuildBuf buf;
    const char *cursor = token;
    build_buf_init(&buf);
    while (*cursor != '\0') {
        const char *at = strchr(cursor, '@');
        const char *close;
        char name[64];
        size_t length;
        if (at == NULL) {
            build_buf_puts(&buf, cursor);
            break;
        }
        close = strchr(at + 1, '@');
        if (close == NULL || close == at + 1 ||
            (size_t)(close - at - 1) >= sizeof name) {
            build_buf_puts(&buf, cursor);
            break;
        }
        length = (size_t)(at - cursor);
        {
            char *head = (char *)malloc(length + 1);
            if (head == NULL) {
                build_buf_free(&buf);
                return NULL;
            }
            memcpy(head, cursor, length);
            head[length] = '\0';
            build_buf_puts(&buf, head);
            free(head);
        }
        memcpy(name, at + 1, (size_t)(close - at - 1));
        name[close - at - 1] = '\0';
        if (strcmp(name, "root") == 0) {
            build_buf_puts(&buf, root);
        } else if (strcmp(name, "out") == 0) {
            build_buf_puts(&buf, out);
        } else if (strcmp(name, "target") == 0) {
            build_buf_puts(&buf, target->name);
        } else if (strncmp(name, "input", 5) == 0 &&
                   name[5] >= '0' && name[5] <= '9') {
            size_t index = (size_t)strtoul(name + 5, NULL, 10);
            if (index < target->inputs.count) {
                build_buf_puts(
                    &buf, input_prefixes == NULL
                              ? input_prefix
                              : input_prefixes[index]);
                build_buf_puts(&buf,
                               target->inputs.items[index]);
                build_buf_puts(&buf, input_suffix);
            } else {
                build_buf_printf(&buf, "@%s@", name);
            }
        } else if (strncmp(name, "output", 6) == 0 &&
                   name[6] >= '0' && name[6] <= '9') {
            size_t index = (size_t)strtoul(name + 6, NULL, 10);
            if (index < target->outputs.count) {
                build_buf_puts(&buf, output_prefix);
                build_buf_puts(&buf,
                               target->outputs.items[index]);
                build_buf_puts(&buf, output_suffix);
            } else {
                build_buf_printf(&buf, "@%s@", name);
            }
        } else {
            build_buf_printf(&buf, "@%s@", name);
        }
        cursor = close + 1;
    }
    return build_buf_take(&buf);
}
