#include "checker/internal.h"
#include "core/util.h"
#include "freya/c_layout.h"

#include <limits.h>
#include <stdlib.h>

FreyaType *freya_checker_make_type(FreyaChecker *checker, FreyaTypeKind kind,
                            FreyaSpan span) {
    FreyaType *type =
        (FreyaType *)freya_arena_alloc(checker->arena, sizeof *type);
    type->kind = kind;
    type->span = span;
    freya_vec_init(&type->type_args, sizeof(FreyaType *));
    freya_vec_init(&type->params, sizeof(FreyaType *));
    return type;
}

FreyaType *freya_checker_error_type(FreyaChecker *checker, FreyaSpan span) {
    return freya_checker_make_type(checker, FREYA_TYPE_ERROR, span);
}

/* Scans one declaration list for a closer suggestion. Every
   list scanned here (symbols, functions, structs, enums,
   traits, aliases) carries the name as its first field. */
static void suggest_over(const FreyaVec *decls, const char *name,
                         size_t name_length, const char **best,
                         size_t *best_distance) {
    size_t i;
    for (i = 0; i < decls->count && *best_distance > 0; i++) {
        const char *candidate =
            *(const char *const *)freya_vec_get(decls, i);
        size_t distance;
        if (candidate == NULL || strcmp(candidate, name) == 0) {
            /* A suggestion must differ from what was written:
               the exact name in scope is the binding that
               failed for another reason, never its own
               did-you-mean. */
            continue;
        }
        distance = freya_edit_distance_below(
            name, name_length, candidate, *best_distance);
        if (distance < *best_distance) {
            *best_distance = distance;
            *best = candidate;
        }
    }
}


/* Suggestion trie over one candidate list, in scan order.
   The search is a Levenshtein automaton walk: each trie
   depth carries the DP row between the candidate prefix
   and the query, capped at 3 and computed only inside
   the diagonal band a distance below 3 can occupy.
   A subtree is pruned when its row minimum cannot beat
   the best distance found, or can only tie it with a
   later candidate than the one already chosen, so the
   result is exactly the scan's: smallest distance, then
   earliest candidate. */
static int suggest_trie_new_node(FreyaSuggestTrie *trie,
                                 unsigned char ch) {
    FreyaSuggestNode *node;
    if (trie->count == trie->capacity) {
        trie->capacity =
            trie->capacity == 0 ? 256 : trie->capacity * 2;
        trie->nodes = (FreyaSuggestNode *)freya_xrealloc(
            trie->nodes, trie->capacity * sizeof *trie->nodes);
    }
    node = &trie->nodes[trie->count];
    node->child = -1;
    node->sibling = -1;
    node->seq = -1;
    node->min_seq = INT_MAX;
    node->live_count = 0;
    node->ch = ch;
    return (int)trie->count++;
}

static void suggest_trie_insert(FreyaSuggestTrie *trie,
                                const char *name, size_t seq) {
    size_t length;
    size_t i;
    int at;
    if (name == NULL) {
        return;
    }
    if (seq >= trie->name_capacity) {
        size_t capacity = trie->name_capacity == 0
                              ? 256
                              : trie->name_capacity;
        while (capacity <= seq) {
            capacity *= 2;
        }
        trie->names = (const char **)freya_xrealloc(
            trie->names, capacity * sizeof *trie->names);
        trie->name_capacity = capacity;
    }
    trie->names[seq] = name;
    if (seq >= trie->name_count) {
        trie->name_count = seq + 1;
    }
    length = strlen(name);
    if (length > 127) {
        return; /* never suggested, as in the scan */
    }
    if (trie->count == 0) {
        suggest_trie_new_node(trie, 0);
    }
    at = 0;
    if ((int)seq < trie->nodes[at].min_seq) {
        trie->nodes[at].min_seq = (int)seq;
    }
    for (i = 0; i < length; i++) {
        unsigned char ch = (unsigned char)name[i];
        int child = trie->nodes[at].child;
        int previous = -1;
        while (child >= 0 && trie->nodes[child].ch != ch) {
            previous = child;
            child = trie->nodes[child].sibling;
        }
        if (child < 0) {
            child = suggest_trie_new_node(trie, ch);
            if (previous < 0) {
                trie->nodes[at].child = child;
            } else {
                trie->nodes[previous].sibling = child;
            }
        }
        at = child;
        if ((int)seq < trie->nodes[at].min_seq) {
            trie->nodes[at].min_seq = (int)seq;
        }
    }
    if (trie->nodes[at].seq < 0 ||
        (int)seq < trie->nodes[at].seq) {
        trie->nodes[at].seq = (int)seq;
    }
    trie->nodes[at].live_count++;
}

/* One scoped declaration of name left: its terminal stops
   suggesting when the last live declaration goes. */
static void suggest_trie_remove(FreyaSuggestTrie *trie,
                                const char *name) {
    size_t length;
    size_t i;
    int at;
    if (name == NULL || trie->count == 0) {
        return;
    }
    length = strlen(name);
    if (length > 127) {
        return;
    }
    at = 0;
    for (i = 0; i < length; i++) {
        unsigned char ch = (unsigned char)name[i];
        int child = trie->nodes[at].child;
        while (child >= 0 && trie->nodes[child].ch != ch) {
            child = trie->nodes[child].sibling;
        }
        if (child < 0) {
            return;
        }
        at = child;
    }
    if (trie->nodes[at].live_count > 0) {
        trie->nodes[at].live_count--;
    }
}

static void suggest_trie_free(FreyaSuggestTrie *trie) {
    free(trie->nodes);
    free(trie->names);
    memset(trie, 0, sizeof *trie);
}

typedef struct {
    FreyaChecker *checker;
    const FreyaSuggestTrie *trie;
    const char *query;
    size_t query_length;
    const char **best;
    size_t *best_distance;
    size_t best_seq;
    int best_from_trie;
} SuggestSearch;

static void suggest_trie_visit(SuggestSearch *search, int at,
                               size_t depth) {
    const FreyaSuggestNode *node = &search->trie->nodes[at];
    size_t stride = search->query_length + 1;
    unsigned char *row =
        search->checker->suggest_rows + depth * stride;
    size_t j_first = depth > 2 ? depth - 2 : 0;
    size_t j_last = depth + 2 < search->query_length
                        ? depth + 2
                        : search->query_length;
    size_t row_min = 3;
    size_t j;
    int child;
    for (j = j_first; j <= j_last; j++) {
        if (row[j] < row_min) {
            row_min = row[j];
        }
    }
    if (row_min > *search->best_distance ||
        (row_min == *search->best_distance &&
         (!search->best_from_trie ||
          node->min_seq >= (int)search->best_seq))) {
        return;
    }
    if (node->seq >= 0 && node->live_count > 0 &&
        depth + 2 >= search->query_length &&
        search->query_length + 2 >= depth &&
        strcmp(search->trie->names[node->seq],
               search->query) != 0) {
        size_t distance = row[search->query_length];
        if (distance < *search->best_distance ||
            (distance == *search->best_distance &&
             search->best_from_trie &&
             (size_t)node->seq < search->best_seq)) {
            *search->best_distance = distance;
            *search->best = search->trie->names[node->seq];
            search->best_seq = (size_t)node->seq;
            search->best_from_trie = 1;
            if (distance == 0) {
                return;
            }
        }
    }
    for (child = node->child; child >= 0;
         child = search->trie->nodes[child].sibling) {
        unsigned char ch = search->trie->nodes[child].ch;
        unsigned char *next_row = row + stride;
        size_t child_depth = depth + 1;
        size_t c_first = child_depth > 2 ? child_depth - 2 : 0;
        size_t c_last = child_depth + 2 < search->query_length
                            ? child_depth + 2
                            : search->query_length;
        for (j = c_first; j <= c_last; j++) {
            size_t best = 3;
            size_t value;
            /* Delete the candidate character. */
            value = (j >= j_first && j <= j_last ? row[j] : 3) + 1;
            if (value < best) {
                best = value;
            }
            if (j > 0) {
                /* Insert a query character. */
                value = (j - 1 >= c_first ? next_row[j - 1] : 3) + 1;
                if (value < best) {
                    best = value;
                }
                /* Match or substitute. */
                value = (j - 1 >= j_first && j - 1 <= j_last
                             ? row[j - 1]
                             : 3) +
                        (ch != (unsigned char)search->query[j - 1]
                             ? 1
                             : 0);
                if (value < best) {
                    best = value;
                }
            }
            next_row[j] =
                (unsigned char)(best > 3 ? 3 : best);
        }
        suggest_trie_visit(search, child, child_depth);
        if (*search->best_distance == 0) {
            return;
        }
    }
}

static void suggest_over_trie(FreyaChecker *checker,
                              const FreyaSuggestTrie *trie,
                              const char *name,
                              size_t name_length,
                              const char **best,
                              size_t *best_distance) {
    SuggestSearch search;
    size_t needed;
    size_t j;
    if (trie->count == 0 || *best_distance == 0) {
        return;
    }
    needed = 129 * (name_length + 1);
    if (checker->suggest_rows_capacity < needed) {
        checker->suggest_rows = (unsigned char *)freya_xrealloc(
            checker->suggest_rows, needed);
        checker->suggest_rows_capacity = needed;
    }
    for (j = 0; j <= name_length && j <= 2; j++) {
        checker->suggest_rows[j] = (unsigned char)j;
    }
    search.checker = checker;
    search.trie = trie;
    search.query = name;
    search.query_length = name_length;
    search.best = best;
    search.best_distance = best_distance;
    search.best_seq = 0;
    search.best_from_trie = 0;
    suggest_trie_visit(&search, 0, 0);
}

const char *freya_checker_suggest_name(FreyaChecker *checker,
                                       const char *name) {
    const char *best = NULL;
    size_t name_length = strlen(name);
    /* A suggestion must be closer than the name is long, so a
       one-letter typo never "suggests" an unrelated letter. */
    size_t best_distance = name_length < 3 ? name_length : 3;
    if (name_length > 127) {
        return NULL; /* no candidate is ever within reach */
    }
    if (checker->symbols.count > 256 &&
        checker->symbol_trie.count > 0) {
        suggest_over_trie(checker, &checker->symbol_trie, name,
                          name_length, &best, &best_distance);
    } else {
        suggest_over(&checker->symbols, name, name_length, &best,
                     &best_distance);
    }
    if (checker->program->functions.count > 256) {
        if (!checker->function_trie.built) {
            size_t i;
            for (i = 0; i < checker->program->functions.count;
                 i++) {
                const FreyaFunction *function =
                    (const FreyaFunction *)freya_vec_get(
                        &checker->program->functions, i);
                suggest_trie_insert(&checker->function_trie,
                                    function->name, i);
            }
            checker->function_trie.built = 1;
        }
        suggest_over_trie(checker, &checker->function_trie, name,
                          name_length, &best, &best_distance);
    } else {
        suggest_over(&checker->program->functions, name,
                     name_length, &best, &best_distance);
    }
    return best;
}

const char *freya_checker_suggest_candidate(
    const char *name, const char *const *candidates, size_t count) {
    const char *best = NULL;
    size_t name_length;
    size_t best_distance;
    size_t i;
    if (name == NULL) {
        return NULL;
    }
    name_length = strlen(name);
    if (name_length > 127) {
        return NULL;
    }
    best_distance = name_length < 3 ? name_length : 3;
    for (i = 0; i < count && best_distance > 0; i++) {
        size_t distance;
        if (candidates[i] == NULL ||
            strcmp(candidates[i], name) == 0) {
            continue;
        }
        distance = freya_edit_distance_below(name, name_length,
                                       candidates[i], best_distance);
        if (distance < best_distance) {
            best_distance = distance;
            best = candidates[i];
        }
    }
    return best;
}

const char *freya_checker_suggest_type(FreyaChecker *checker,
                                       const char *name) {
    static const char *const BUILTINS[] = {
        "integer", "float", "i32", "u32", "u64", "f32", "character",
        "boolean", "string", "void", "Maybe", "Result", "Map",
        "Set", "Future", "Task", "Channel", "JoinHandle",
        "Callback", "Iterator", "Function",
    };
    const char *best = freya_checker_suggest_candidate(
        name, BUILTINS, sizeof BUILTINS / sizeof BUILTINS[0]);
    size_t name_length = strlen(name);
    size_t threshold = name_length < 3 ? name_length : 3;
    /* A builtin suggestion is already known to beat the
       threshold, so the bounded distance is exact. */
    size_t best_distance;
    size_t total;
    if (name_length > 127) {
        return NULL;
    }
    best_distance =
        best != NULL
            ? freya_edit_distance_below(name, name_length, best,
                                        threshold)
            : threshold;
    total = checker->program->structs.count +
            checker->program->enums.count +
            checker->program->traits.count +
            checker->program->aliases.count;
    if (total > 256) {
        if (!checker->type_trie.built) {
            const FreyaVec *lists[4];
            size_t seq = 0;
            size_t list;
            lists[0] = &checker->program->structs;
            lists[1] = &checker->program->enums;
            lists[2] = &checker->program->traits;
            lists[3] = &checker->program->aliases;
            for (list = 0; list < 4; list++) {
                size_t i;
                for (i = 0; i < lists[list]->count; i++) {
                    const char *candidate =
                        *(const char *const *)freya_vec_get(
                            lists[list], i);
                    suggest_trie_insert(&checker->type_trie,
                                        candidate, seq++);
                }
            }
            checker->type_trie.built = 1;
        }
        suggest_over_trie(checker, &checker->type_trie, name,
                          name_length, &best, &best_distance);
    } else {
        suggest_over(&checker->program->structs, name,
                     name_length, &best, &best_distance);
        suggest_over(&checker->program->enums, name, name_length,
                     &best, &best_distance);
        suggest_over(&checker->program->traits, name, name_length,
                     &best, &best_distance);
        suggest_over(&checker->program->aliases, name,
                     name_length, &best, &best_distance);
    }
    return best;
}

void freya_checker_diag(FreyaChecker *checker, FreyaSpan span,
                        FreyaDiagCode code, const char *format, ...) {
    char buffer[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof buffer, format, args);
    va_end(args);
    freya_diag_add(checker->arena, checker->diags, span, code, "%s",
                   buffer);
}

void freya_checker_diag_ex(FreyaChecker *checker, FreyaSpan span,
                           FreyaDiagCode code, const char *label,
                           const char *help, const char *format, ...) {
    char buffer[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof buffer, format, args);
    va_end(args);
    freya_diag_add_ex(checker->arena, checker->diags, span, code,
                      label, help, "%s", buffer);
}

void freya_checker_diag_expected(FreyaChecker *checker, FreyaSpan span,
                                 FreyaDiagCode code,
                                 const char *expected,
                                 const char *found,
                                 const char *help,
                                 const char *format, ...) {
    char buffer[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof buffer, format, args);
    va_end(args);
    freya_diag_add_expected(checker->arena, checker->diags, span, code,
                            expected, found, NULL, help, "%s", buffer);
}

void freya_checker_diag_immutable(FreyaChecker *checker,
                                  FreyaSpan span, const char *name,
                                  const char *format, ...) {
    char buffer[512];
    char help[256];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof buffer, format, args);
    va_end(args);
    snprintf(help, sizeof help,
             "declare '%s' with 'MUTABLE VALUE VARIABLE' to allow mutation, "
             "as in 'MUTABLE VALUE VARIABLE %s: TYPE = value'",
             name, name);
    freya_diag_add_ex(checker->arena, checker->diags, span,
                      FREYA_DIAG_MUTABILITY_IMMUTABLE,
                      "immutable binding", help, "%s", buffer);
}

void freya_checker_diag_missing_annotation(
    FreyaChecker *checker, FreyaSpan span, const char *what,
    const FreyaType *found, const char *example_prefix,
    const char *example_suffix) {
    char type_buffer[160];
    char help[384];
    const char *type_name = "TYPE";
    if (found != NULL && found->kind != FREYA_TYPE_ERROR) {
        type_name = freya_type_name(found, type_buffer,
                                    sizeof type_buffer);
    }
    snprintf(help, sizeof help,
             "write '%s: %s%s'; type annotations are required",
             example_prefix, type_name, example_suffix);
    if (found != NULL && found->kind != FREYA_TYPE_ERROR) {
        char found_text[192];
        snprintf(found_text, sizeof found_text,
                 "an unannotated value of type %s", type_name);
        freya_diag_add_expected(
            checker->arena, checker->diags, span,
            FREYA_DIAG_TYPE_MISSING_ANNOTATION,
            "an explicit type annotation", found_text,
            "missing type annotation", help,
            "missing type annotation for %s: expected an explicit "
            "type annotation, found an unannotated value of type %s",
            what, type_name);
    } else {
        freya_diag_add_expected(
            checker->arena, checker->diags, span,
            FREYA_DIAG_TYPE_MISSING_ANNOTATION,
            "an explicit type annotation", "none",
            "missing type annotation", help,
            "missing type annotation for %s: expected an explicit "
            "type annotation, found none",
            what);
    }
}

/* Unknown-type diagnostic with a did-you-mean help line when
   a declared or builtin type name is close. */
static void diag_unknown_type(FreyaChecker *checker, FreyaSpan span,
                              const char *name) {
    const char *suggestion =
        freya_checker_suggest_type(checker, name);
    char help[192];
    if (suggestion != NULL) {
        snprintf(help, sizeof help, "did you mean '%s'?",
                 suggestion);
        freya_checker_diag_ex(checker, span,
            FREYA_DIAG_NAME_UNKNOWN_TYPE, "unknown type", help,
                              "unknown type '%s'", name);
    } else {
        freya_checker_diag_ex(checker, span,
            FREYA_DIAG_NAME_UNKNOWN_TYPE, "unknown type", NULL,
                              "unknown type '%s'", name);
    }
}

/* The merged name of a module-level declaration: the module
   qualifier and the written name joined by a dot, or the
   written name alone in the entry module and in a
   single-module program. This is the name the loader stamps
   on constants and functions, and the key a resolved USE
   binding is indexed by. */
static const char *module_qualified_name(FreyaChecker *checker,
                                         const char *module_name,
                                         const char *name) {
    size_t module_length;
    size_t name_length;
    char *joined;
    if (module_name == NULL || module_name[0] == '\0') {
        return name;
    }
    module_length = strlen(module_name);
    name_length = strlen(name);
    joined = (char *)freya_arena_alloc(
        checker->arena, module_length + 1 + name_length + 1);
    memcpy(joined, module_name, module_length);
    joined[module_length] = '.';
    memcpy(joined + module_length + 1, name, name_length + 1);
    return joined;
}

/* Declaration name indexes: built once per check over lists
   that do not grow while checking. Every declaration struct
   indexed here carries its name as the first field. */
static void build_decl_index(FreyaNameIndex *index,
                             const FreyaVec *decls) {
    size_t i;
    freya_name_index_init(index, decls->count);
    for (i = 0; i < decls->count; i++) {
        const char *name =
            *(const char *const *)freya_vec_get(decls, i);
        if (name != NULL) {
            freya_name_index_put_first(index, name, i, NULL);
        }
    }
}

void freya_checker_build_indexes(FreyaChecker *checker) {
    build_decl_index(&checker->function_index,
                     &checker->program->functions);
    build_decl_index(&checker->struct_index,
                     &checker->program->structs);
    build_decl_index(&checker->enum_index, &checker->program->enums);
    build_decl_index(&checker->trait_index,
                     &checker->program->traits);
    build_decl_index(&checker->alias_index,
                     &checker->program->aliases);
    build_decl_index(&checker->constant_index,
                     &checker->program->constants);
    {
        size_t i;
        freya_name_index_init(&checker->module_binding_index,
                              checker->program->module_bindings
                                  .count);
        for (i = 0; i < checker->program->module_bindings.count;
             i++) {
            const FreyaModuleBinding *binding =
                (const FreyaModuleBinding *)freya_vec_get(
                    &checker->program->module_bindings, i);
            if (binding->name != NULL) {
                freya_name_index_put_first(
                    &checker->module_binding_index,
                    module_qualified_name(checker,
                                          binding->module_name,
                                          binding->name),
                    i, NULL);
            }
        }
    }
    {
        size_t i;
        size_t total = 0;
        for (i = 0; i < checker->program->enums.count; i++) {
            const FreyaEnumDecl *decl =
                (const FreyaEnumDecl *)freya_vec_get(
                    &checker->program->enums, i);
            total += decl->variants.count;
        }
        freya_name_index_init(&checker->variant_index, total);
        freya_vec_init(&checker->variant_shadows,
                       sizeof(FreyaCheckerVariantShadow));
        for (i = 0; i < checker->program->enums.count; i++) {
            const FreyaEnumDecl *decl =
                (const FreyaEnumDecl *)freya_vec_get(
                    &checker->program->enums, i);
            const char *dot =
                decl->name == NULL ? NULL : strrchr(decl->name, '.');
            size_t j;
            if (decl->name == NULL) {
                continue;
            }
            for (j = 0; j < decl->variants.count; j++) {
                const FreyaEnumVariant *variant =
                    (const FreyaEnumVariant *)freya_vec_get(
                        &decl->variants, j);
                FreyaCheckerVariantShadow entry;
                const char *key;
                if (variant->name == NULL) {
                    continue;
                }
                entry.enum_name = dot == NULL ? decl->name
                                              : dot + 1;
                entry.variant_name = variant->name;
                entry.file = decl->file;
                entry.span = variant->span;
                entry.is_builtin = decl->is_builtin;
                if (decl->is_builtin || dot == NULL) {
                    key = variant->name;
                } else {
                    /* The defining module qualifier is the
                       declaration name before its last dot;
                       the shadow key joins it to the variant
                       name exactly as a binding in that
                       module probes it. */
                    size_t prefix_length =
                        (size_t)(dot - decl->name);
                    size_t variant_length =
                        strlen(variant->name);
                    char *joined = (char *)freya_arena_alloc(
                        checker->arena,
                        prefix_length + 1 + variant_length + 1);
                    memcpy(joined, decl->name, prefix_length);
                    joined[prefix_length] = '.';
                    memcpy(joined + prefix_length + 1,
                           variant->name, variant_length + 1);
                    key = joined;
                }
                freya_name_index_put_first(
                    &checker->variant_index, key,
                    checker->variant_shadows.count, NULL);
                FREYA_VEC_PUSH(checker->arena,
                               &checker->variant_shadows,
                               FreyaCheckerVariantShadow, entry);
            }
        }
    }
    freya_name_index_init(&checker->symbol_index, 64);
    freya_vec_init(&checker->symbol_undo,
                   sizeof(FreyaCheckerSymbolUndo));
    memset(&checker->function_trie, 0,
           sizeof checker->function_trie);
    memset(&checker->type_trie, 0, sizeof checker->type_trie);
    memset(&checker->symbol_trie, 0,
           sizeof checker->symbol_trie);
    checker->suggest_rows = NULL;
    checker->suggest_rows_capacity = 0;
}

void freya_checker_free_indexes(FreyaChecker *checker) {
    freya_name_index_free(&checker->function_index);
    freya_name_index_free(&checker->struct_index);
    freya_name_index_free(&checker->enum_index);
    freya_name_index_free(&checker->trait_index);
    freya_name_index_free(&checker->alias_index);
    freya_name_index_free(&checker->constant_index);
    freya_name_index_free(&checker->module_binding_index);
    freya_name_index_free(&checker->variant_index);
    freya_name_index_free(&checker->symbol_index);
    suggest_trie_free(&checker->function_trie);
    suggest_trie_free(&checker->type_trie);
    suggest_trie_free(&checker->symbol_trie);
    free(checker->suggest_rows);
    checker->suggest_rows = NULL;
    checker->suggest_rows_capacity = 0;
}

/* First declaration of name in decls, through its index when
   built and by scan otherwise (a checker that never built
   indexes, as in a unit test driving one helper directly). */
const void *freya_checker_find_decl(const FreyaNameIndex *index,
                             const FreyaVec *decls,
                             const char *name) {
    size_t at;
    size_t i;
    if (name == NULL) {
        return NULL;
    }
    if (index->capacity != 0) {
        return freya_name_index_get(index, name, &at)
                   ? freya_vec_get(decls, at)
                   : NULL;
    }
    for (i = 0; i < decls->count; i++) {
        const void *decl = freya_vec_get(decls, i);
        const char *decl_name = *(const char *const *)decl;
        if (decl_name == name ||
            (decl_name != NULL && strcmp(decl_name, name) == 0)) {
            return decl;
        }
    }
    return NULL;
}

const FreyaFunction *freya_checker_find_function(const FreyaChecker *checker,
                                          const char *name) {
    const FreyaFunction *found =
        (const FreyaFunction *)freya_checker_find_decl(
            &checker->function_index, &checker->program->functions,
            name);
    size_t i;
    if (found != NULL || name == NULL) {
        return found;
    }
    /* An overload set name resolves to its first member for
       existence checks; call and value resolution select the
       member through the overload candidate list. */
    for (i = 0; i < checker->overload_functions.count; i++) {
        const FreyaFunction *function =
            *(FreyaFunction *const *)freya_vec_get(
                &checker->overload_functions, i);
        if (function->overload_name != NULL &&
            strcmp(function->overload_name, name) == 0) {
            return function;
        }
    }
    return NULL;
}

const FreyaStructDecl *freya_checker_find_struct(const FreyaChecker *checker,
                                          const char *name) {
    return (const FreyaStructDecl *)freya_checker_find_decl(
        &checker->struct_index, &checker->program->structs, name);
}

const FreyaEnumDecl *freya_checker_find_enum(const FreyaChecker *checker,
                                      const char *name) {
    return (const FreyaEnumDecl *)freya_checker_find_decl(
        &checker->enum_index, &checker->program->enums, name);
}

/* Visibility tiers: 0 PRIVATE (module or class body),
   1 PUBLIC (the project: the defining package), 2 EXPORT
   (outside the package). A member with no stamped package
   (single-module program, synthetic declaration) is in the
   current package by construction. */
static int same_package(const FreyaChecker *checker,
                        const char *package_root) {
    if (package_root == NULL || checker->current_package == NULL) {
        return 1;
    }
    return freya_path_equal(package_root,
                            checker->current_package);
}

int freya_checker_member_accessible(const FreyaChecker *checker,
                                    const char *decl_name, int is_pub) {
    if (is_pub >= 2) {
        return 1;
    }
    if (is_pub == 1 &&
        checker->current_class_name != NULL && decl_name != NULL &&
        strcmp(checker->current_class_name, decl_name) == 0) {
        return 1;
    }
    return checker->current_class_name != NULL && decl_name != NULL &&
           strcmp(checker->current_class_name, decl_name) == 0;
}

static int same_module(const char *a, const char *b) {
    if (a == NULL || b == NULL) {
        return a == b;
    }
    return freya_path_equal(a, b);
}

int freya_checker_field_accessible(const FreyaChecker *checker,
                                   const FreyaStructDecl *decl,
                                   int is_pub) {
    if (is_pub >= 2) {
        return 1;
    }
    if (is_pub == 1 && same_package(checker, decl->package_root)) {
        return 1;
    }
    if (decl->is_class) {
        return freya_checker_member_accessible(checker, decl->name,
                                               is_pub);
    }
    return same_module(decl->file, checker->current_file);
}

int freya_checker_method_accessible(const FreyaChecker *checker,
                                    const FreyaImplementDecl *implement,
                                    const FreyaFunction *method,
                                    const char *receiver_name) {
    if (method->is_pub >= 2) {
        return 1;
    }
    if (method->is_pub == 1 &&
        same_package(checker,
                     implement->package_root != NULL
                         ? implement->package_root
                         : method->package_root)) {
        return 1;
    }
    if (method->is_class_member) {
        return freya_checker_member_accessible(checker, receiver_name,
                                               method->is_pub);
    }
    return same_module(implement->file != NULL ? implement->file : method->file,
                       checker->current_file);
}

void freya_checker_diag_private_member(FreyaChecker *checker,
                                       FreyaSpan span, const char *kind,
                                       const char *decl_name,
                                       const char *member_name,
                                       int is_class) {
    const char *short_decl = decl_name == NULL ? "?" : decl_name;
    const char *dot = strrchr(short_decl, '.');
    if (dot != NULL) {
        short_decl = dot + 1;
    }
    if (is_class) {
        freya_checker_diag_ex(
            checker, span, FREYA_DIAG_PRIVACY_PRIVATE, "private member",
            "declare the member 'PUBLIC' for the project or "
            "'EXPORT' outside the package, or access it from "
            "inside the class body",
            "%s '%s' of class '%s' is private; declare it "
            "'PUBLIC' or 'EXPORT', or access it from inside "
            "the class body",
            kind, member_name, short_decl);
    } else {
        freya_checker_diag_ex(
            checker, span, FREYA_DIAG_PRIVACY_PRIVATE, "private member",
            "declare the member 'PUBLIC' for the project or "
            "'EXPORT' outside the package, or access it from "
            "inside the declaring module",
            "%s '%s' of structure '%s' is private; declare it "
            "'PUBLIC' or 'EXPORT', or access it from inside "
            "the declaring module",
            kind, member_name, short_decl);
    }
}

int freya_checker_is_builtin_name(const char *name) {
    return strcmp(name, "print") == 0 || strcmp(name, "len") == 0 ||
           strcmp(name, "integer") == 0 || strcmp(name, "float") == 0 ||
           strcmp(name, "assert") == 0 ||
           strcmp(name, "assert_eq") == 0 ||
           strcmp(name, "assert_ne") == 0 ||
           strcmp(name, "assert_true") == 0 ||
           strcmp(name, "assert_false") == 0 ||
           strcmp(name, "panic") == 0 ||
           strcmp(name, "abs") == 0 ||
           strcmp(name, "min") == 0 || strcmp(name, "max") == 0 ||
           strcmp(name, "sqrt") == 0 || strcmp(name, "floor") == 0 ||
           strcmp(name, "ceil") == 0 || strcmp(name, "pow") == 0 || strcmp(name, "i32") == 0 ||
           strcmp(name, "u32") == 0 || strcmp(name, "u64") == 0 ||
           strcmp(name, "f32") == 0 || strcmp(name, "character") == 0;
}

const FreyaConstantDecl *freya_checker_find_constant(const FreyaChecker *checker,
                                               const char *name) {
    return (const FreyaConstantDecl *)freya_checker_find_decl(
        &checker->constant_index, &checker->program->constants, name);
}

FreyaType *freya_checker_clone_type(FreyaChecker *checker, const FreyaType *type) {
    FreyaVec empty_params; FreyaVec empty_args;
    freya_vec_init(&empty_params, sizeof(FreyaTypeParam));
    freya_vec_init(&empty_args, sizeof(FreyaType *));
    return freya_checker_substitute_type(checker, type, &empty_params, &empty_args);
}

static int is_type_param_in(const FreyaVec *params, const char *name) {
    size_t i;
    if (params == NULL || name == NULL) {
        return 0;
    }
    for (i = 0; i < params->count; i++) {
        const FreyaTypeParam *param =
            (const FreyaTypeParam *)freya_vec_get(params, i);
        if (strcmp(param->name, name) == 0) {
            return 1;
        }
    }
    return 0;
}

int freya_checker_is_type_param(const FreyaChecker *checker, const char *name) {
    return is_type_param_in(checker->type_params, name) ||
           is_type_param_in(checker->extra_type_params, name);
}

/* Clones a type replacing type parameters with type arguments. */
FreyaType *freya_checker_substitute_type(FreyaChecker *checker, const FreyaType *type,
                                  const FreyaVec *params,
                                  const FreyaVec *args) {
    FreyaType *result;
    size_t i;
    if (type == NULL) {
        /* An omitted annotation that a diagnostic already
           named; substitution preserves the absence instead
           of dereferencing it. */
        return NULL;
    }
    if (type->kind == FREYA_TYPE_PARAM ||
        (type->kind == FREYA_TYPE_STRUCT && type->module_alias == NULL &&
         type->type_args.count == 0)) {
        for (i = 0; i < params->count && i < args->count; i++) {
            const FreyaTypeParam *param =
                (const FreyaTypeParam *)freya_vec_get(params, i);
            if (type->struct_name != NULL &&
                strcmp(param->name, type->struct_name) == 0) {
                FreyaType *arg =
                    *(FreyaType **)freya_vec_get(args, i);
                if (!type->binding_is_mutable &&
                    !type->binding_is_reference) {
                    return arg;
                }
                result = freya_checker_make_type(checker, arg->kind,
                                                 arg->span);
                *result = *arg;
                result->binding_is_mutable =
                    type->binding_is_mutable;
                result->binding_is_reference =
                    type->binding_is_reference;
                return result;
            }
        }
    if (type->kind == FREYA_TYPE_PARAM) {
            /* Arena-owned and never mutated after parsing; the
               clone shares the node instead of copying it. */
            return (FreyaType *)type;
        }
    }
    result = freya_checker_make_type(checker, type->kind, type->span);
    result->struct_name = type->struct_name;
    result->module_alias = type->module_alias;
    result->binding_is_mutable = type->binding_is_mutable;
    result->binding_is_reference = type->binding_is_reference;
    result->is_shared = type->is_shared;
    if (type->elem != NULL) {
        result->elem = freya_checker_substitute_type(checker, type->elem, params, args);
    }
    for (i = 0; i < type->type_args.count; i++) {
        FreyaType *arg = freya_checker_substitute_type(
            checker, *(FreyaType **)freya_vec_get(&type->type_args, i),
            params, args);
        FREYA_VEC_PUSH(checker->arena, &result->type_args, FreyaType *,
                       arg);
    }
    for (i = 0; i < type->params.count; i++) {
        FreyaType *arg = freya_checker_substitute_type(
            checker, *(FreyaType **)freya_vec_get(&type->params, i),
            params, args);
        FREYA_VEC_PUSH(checker->arena, &result->params, FreyaType *, arg);
    }
    if (type->return_type != NULL) {
        result->return_type = freya_checker_substitute_type(
            checker, type->return_type, params, args);
    }
    return result;
}

/* Validates that a type refers to declared structs and that void appears
   only where allow_void is set (function return types). */
static void validate_type_inner(FreyaChecker *checker, FreyaType *type,
                                int allow_void, const char *context) {
    size_t i;
    if (type == NULL) {
        return;
    }
    if ((type->kind == FREYA_TYPE_STRUCT ||
         type->kind == FREYA_TYPE_ENUM ||
         type->kind == FREYA_TYPE_DYNAMIC ||
         type->kind == FREYA_TYPE_PARAM) &&
        type->struct_name != NULL &&
        strcmp(type->struct_name, "Function") == 0) {
        /* The parser diagnoses this in type position; a type
           built by a declaration probe lands here. */
        freya_checker_diag(
            checker, type->span,
            FREYA_DIAG_PARSE_INVALID_DECLARATION,
            "'Function' is reserved for the function type "
            "Function(IMMUTABLE VALUE A) returns B and cannot name another type");
        type->kind = FREYA_TYPE_ERROR;
        return;
    }
    if (type->is_shared &&
        type->kind != FREYA_TYPE_ARRAY &&
        type->kind != FREYA_TYPE_MAP &&
        type->kind != FREYA_TYPE_SET &&
        type->kind != FREYA_TYPE_DYNAMIC) {
        freya_checker_diag(
            checker, type->span, FREYA_DIAG_TYPE_MISMATCH,
            "'SHARED' applies only to ARRAY, Map, Set, and "
            "DYNAMIC types");
        type->kind = FREYA_TYPE_ERROR;
        return;
    }
    if (type->kind == FREYA_TYPE_VOID && !allow_void) {
        freya_checker_diag(checker, type->span,
            FREYA_DIAG_TYPE_MISMATCH,
            "void is not a valid type for %s", context);
        return;
    }
    if (type->kind == FREYA_TYPE_FUNCTION) {
        for (i = 0; i < type->params.count; i++) {
            FreyaType *param =
                *(FreyaType **)freya_vec_get(&type->params, i);
            freya_checker_validate_type(checker, param, 0,
                "a function parameter type");
            if (param->binding_is_reference) {
                freya_checker_reference_kind_allowed(
                    checker, param, param->span,
                    "a reference parameter");
            }
        }
        freya_checker_validate_type(checker, type->return_type, 1,
                                    "a function return type");
        if (type->return_type != NULL &&
            type->return_type->binding_is_reference) {
            freya_checker_reference_kind_allowed(
                checker, type->return_type,
                type->return_type->span, "a reference return");
        }
        return;
    }
    if (type->kind == FREYA_TYPE_ITERATOR ||
        type->kind == FREYA_TYPE_FUTURE ||
        type->kind == FREYA_TYPE_TASK ||
        type->kind == FREYA_TYPE_CHANNEL ||
        type->kind == FREYA_TYPE_JOIN_HANDLE) {
        /* Future OF void and Task OF void are valid: the element may
           be void even where a bare void would not be. */
        freya_checker_validate_type(checker, type->elem, 1, context);
        return;
    }
    if (type->kind == FREYA_TYPE_PTR) {
        return;
    }
    if (type->kind == FREYA_TYPE_CALLBACK) {
        /* Callback OF F is a persistent C callback: F must be a
           function type whose parameters and result have C ABI
           mappings. A type parameter defers the check to the
           instantiation, which validates the substituted type. */
        freya_checker_validate_type(checker, type->elem, 0, context);
        if (type->elem->kind != FREYA_TYPE_FUNCTION &&
            type->elem->kind != FREYA_TYPE_PARAM &&
            type->elem->kind != FREYA_TYPE_ERROR) {
            char name_buffer[160];
            freya_checker_diag(
                checker, type->span, FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                "Callback requires a function type argument, "
                "found %s",
                freya_type_name(type->elem, name_buffer,
                                sizeof name_buffer));
        } else if (type->elem->kind == FREYA_TYPE_FUNCTION &&
                   !freya_checker_extern_type_ok(type->elem, 0)) {
            char name_buffer[160];
            freya_checker_diag(
                checker, type->span, FREYA_DIAG_FFI_SIGNATURE,
                "Callback signature %s has no C ABI mapping; "
                "parameters and result must be integer, i32, u32, "
                "u64, float, f32, boolean, character, string, pointer, or "
                "void (result only), at most 6 parameters",
                freya_type_name(type->elem, name_buffer,
                                sizeof name_buffer));
        }
        return;
    }
    if (type->kind == FREYA_TYPE_DYNAMIC) {
        freya_checker_validate_dynamic_type(checker, type);
        return;
    }
    if (type->kind == FREYA_TYPE_MAP ||
        type->kind == FREYA_TYPE_SET) {
        size_t expected = type->kind == FREYA_TYPE_MAP ? 2 : 1;
        if (type->type_args.count != expected) {
            freya_checker_diag(
                checker, type->span,
                    FREYA_DIAG_ARG_COUNT, "%s requires %zu type "
                "argument(s), found %zu",
                type->kind == FREYA_TYPE_MAP ? "Map" : "Set", expected,
                type->type_args.count);
            return;
        }
        for (i = 0; i < type->type_args.count; i++) {
            freya_checker_validate_type(
                checker,
                *(FreyaType **)freya_vec_get(&type->type_args, i), 0,
                "a type argument");
        }
        {
            FreyaType *key =
                *(FreyaType **)freya_vec_get(&type->type_args, 0);
            if (key->kind != FREYA_TYPE_ERROR &&
                !freya_checker_type_is_hashable(checker, key)) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, key->span, FREYA_DIAG_TYPE_BOUND,
                    "type %s is not hashable and cannot be a %s; "
                    "hashable types are integer, i32, u32, u64, boolean, "
                    "character, string, range, tuples of hashable types, "
                    "enums with hashable payloads, and type "
                    "parameters bounded by Hash",
                    freya_type_name(key, name_buffer,
                                    sizeof name_buffer),
                    type->kind == FREYA_TYPE_MAP ? "map key"
                                                 : "set element");
            }
        }
        return;
    }
    if (type->kind == FREYA_TYPE_TUPLE) {
        if (type->params.count == 0) {
            freya_checker_diag(checker, type->span, FREYA_DIAG_TYPE_MISMATCH,
                               "tuple type must have at least one element");
        }
        for (i = 0; i < type->params.count; i++) {
            freya_checker_validate_type(
                checker, *(FreyaType **)freya_vec_get(&type->params, i), 0,
                "a tuple element");
        }
        return;
    }
    if (type->kind == FREYA_TYPE_STRUCT && type->struct_name != NULL &&
        type->type_args.count == 0) {
        const FreyaAliasDecl *alias =
            (const FreyaAliasDecl *)freya_checker_find_decl(
                &checker->alias_index, &checker->program->aliases,
                type->struct_name);
        if (alias != NULL) {
            {
                size_t s;
                FreyaType *expanded;
                for (s = 0; s < checker->alias_stack.count; s++) {
                    if (strcmp(*(const char **)freya_vec_get(
                                   &checker->alias_stack, s), alias->name) == 0) {
                        freya_checker_diag(checker, type->span,
                            FREYA_DIAG_TYPE_RECURSIVE,
                            "type alias '%s' is recursive", alias->name);
                        type->kind = FREYA_TYPE_ERROR;
                        return;
                    }
                }
                FREYA_VEC_PUSH(checker->arena, &checker->alias_stack,
                               const char *, alias->name);
                expanded = freya_checker_clone_type(checker, alias->type);
                freya_checker_validate_type(checker, expanded, allow_void, context);
                checker->alias_stack.count--;
                *type = *expanded;
                return;
            }
        }
    }
    if (type->kind == FREYA_TYPE_PARAM) {
        if (!freya_checker_is_type_param(checker, type->struct_name)) {
            diag_unknown_type(checker, type->span,
                              type->struct_name == NULL
                                  ? "?"
                                  : type->struct_name);
            type->kind = FREYA_TYPE_ERROR;
        }
        return;
    }
    if (type->kind == FREYA_TYPE_STRUCT &&
        type->module_alias == NULL &&
        freya_checker_find_enum(checker, type->struct_name) != NULL) {
        type->kind = FREYA_TYPE_ENUM;
    }
    if (type->kind == FREYA_TYPE_ENUM) {
        const FreyaEnumDecl *decl;
        int poisoned = 0;
        if (type->module_alias != NULL) {
            freya_checker_diag(checker, type->span,
                FREYA_DIAG_MODULE_NOT_FOUND, "unknown module '%s'",
                 type->module_alias);
            type->kind = FREYA_TYPE_ERROR;
            return;
        }
        decl = freya_checker_find_enum(checker, type->struct_name);
        if (decl == NULL) {
            diag_unknown_type(checker, type->span,
                              type->struct_name == NULL
                                  ? "?"
                                  : type->struct_name);
            type->kind = FREYA_TYPE_ERROR;
            return;
        }
        if (decl->type_params.count == 0 && type->type_args.count > 0) {
            freya_checker_diag(checker, type->span,
                FREYA_DIAG_TYPE_ARGUMENT_COUNT, "enumeration '%s' is not generic",
                 decl->name);
            /* The type itself is known exactly; dropping the
               stray arguments recovers it, so downstream
               checks see the real type and only the root
               error reports. */
            type->type_args.count = 0;
        }
        if (decl->type_params.count > 0 &&
            type->type_args.count != decl->type_params.count) {
            freya_checker_diag(checker, type->span,
                FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                 "generic enumeration '%s' requires %zu explicit type argument(s), found %zu",
                 decl->name, decl->type_params.count,
                 type->type_args.count);
            poisoned = 1;
        }
        for (i = 0; i < type->type_args.count; i++) {
            /* Result OF void AND E is the one void type argument:
               the success payload carries nothing, as in
               Future OF void. The error type stays a real type. */
            freya_checker_validate_type(checker,
                          *(FreyaType **)freya_vec_get(&type->type_args, i),
                          decl->is_builtin && i == 0 &&
                              strcmp(decl->name, "Result") == 0,
                          "a type argument");
        }
        if (poisoned) {
            /* No guess at which arguments were meant: the
               type becomes the error type, so field access,
               printing, and assignment downstream suppress
               instead of leaking an unresolved parameter
               name as if it were a real type. */
            type->kind = FREYA_TYPE_ERROR;
            return;
        }
        freya_checker_check_bounds(checker, &decl->type_params,
                                   &type->type_args, type->span,
                                   decl->name);
        if (!decl->is_builtin) {
            freya_checker_annotation_use_site(
                checker, type->span, &decl->annotations, "TYPE",
                decl->name, decl->name);
        }
        return;
    }
    if (type->kind == FREYA_TYPE_STRUCT) {
        const FreyaStructDecl *decl;
        int poisoned = 0;
        if (type->module_alias != NULL) {
            freya_checker_diag(checker, type->span,
                FREYA_DIAG_MODULE_NOT_FOUND, "unknown module '%s'",
                 type->module_alias);
            type->kind = FREYA_TYPE_ERROR;
            return;
        }
        if (type->type_args.count == 0 &&
            freya_checker_is_type_param(checker, type->struct_name)) {
            type->kind = FREYA_TYPE_PARAM;
            return;
        }
        if (freya_checker_is_builtin_name(type->struct_name == NULL ? ""
                                                      : type->struct_name) ||
            (type->struct_name != NULL &&
             (strcmp(type->struct_name, "void") == 0 ||
              strcmp(type->struct_name, "boolean") == 0 ||
              strcmp(type->struct_name, "string") == 0 ||
              strcmp(type->struct_name, "character") == 0))) {
            freya_checker_diag(checker, type->span,
                FREYA_DIAG_TYPE_ARGUMENT_COUNT, "'%s' is not a generic type",
                 type->struct_name);
            type->kind = FREYA_TYPE_ERROR;
            return;
        }
        decl = freya_checker_find_struct(checker, type->struct_name);
        if (decl == NULL && type->struct_name != NULL) {
            /* Builtin generic types carry their arguments
               explicitly in every annotation; a bare name is
               an argument-count error naming the type and the
               expected count, never an unknown type. */
            static const struct {
                const char *name;
                size_t arity;
            } BUILTIN_GENERIC[] = {
                {"Map", 2}, {"Set", 1}, {"Channel", 1},
                {"Future", 1}, {"Task", 1}, {"JoinHandle", 1},
                {"Iterator", 1}, {"Callback", 1},
            };
            size_t b;
            for (b = 0; b < sizeof BUILTIN_GENERIC /
                                sizeof BUILTIN_GENERIC[0];
                 b++) {
                if (strcmp(type->struct_name,
                           BUILTIN_GENERIC[b].name) == 0) {
                    freya_checker_diag(
                        checker, type->span,
                        FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                        "generic type '%s' requires %zu explicit type argument(s), found %zu",
                        type->struct_name, BUILTIN_GENERIC[b].arity,
                        type->type_args.count);
                    type->kind = FREYA_TYPE_ERROR;
                    return;
                }
            }
        }
        if (decl == NULL) {
            if (freya_checker_find_trait(checker, type->struct_name) !=
                NULL) {
                freya_checker_diag(
                    checker, type->span, FREYA_DIAG_TYPE_BOUND,
                    "'%s' is a trait, not a type; use it as a bound, "
                    "as in WHERE T: %s, as a trait object, as in SHARED DYNAMIC %s, "
                    "or a concrete implementing type",
                    type->struct_name, type->struct_name,
                    type->struct_name);
                type->kind = FREYA_TYPE_ERROR;
            } else {
                diag_unknown_type(checker, type->span,
                                  type->struct_name == NULL
                                      ? "?"
                                      : type->struct_name);
                type->kind = FREYA_TYPE_ERROR;
            }
            return;
        }
        if (decl->type_params.count == 0 && type->type_args.count > 0) {
            freya_checker_diag(checker, type->span,
                FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                decl->is_class ? "class '%s' is not generic"
                               : "structure '%s' is not generic",
                 decl->name);
            type->type_args.count = 0;
        }
        if (decl->type_params.count > 0 &&
            type->type_args.count != decl->type_params.count) {
            freya_checker_diag(checker, type->span,
                FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                 decl->is_class
                     ? "generic class '%s' requires %zu explicit type argument(s), found %zu"
                     : "generic structure '%s' requires %zu explicit type argument(s), found %zu",
                 decl->name, decl->type_params.count,
                 type->type_args.count);
            poisoned = 1;
        }
        for (i = 0; i < type->type_args.count; i++) {
            freya_checker_validate_type(checker,
                          *(FreyaType **)freya_vec_get(&type->type_args, i),
                          0, "a type argument");
        }
        if (poisoned) {
            type->kind = FREYA_TYPE_ERROR;
            return;
        }
        freya_checker_check_bounds(checker, &decl->type_params,
                                   &type->type_args, type->span,
                                   decl->name);
        if (!decl->is_builtin) {
            freya_checker_annotation_use_site(
                checker, type->span, &decl->annotations, "TYPE",
                decl->name, decl->name);
        }
        return;
    }
    if (type->kind == FREYA_TYPE_ARRAY) {
        freya_checker_validate_type(checker, type->elem, 0, context);
    }
}

void freya_checker_validate_type(FreyaChecker *checker, FreyaType *type,
                                 int allow_void, const char *context) {
    if (type == NULL) {
        return;
    }
    if (checker->ast_depth >= FREYA_MAX_AST_DEPTH + 3) {
        if (!checker->ast_depth_reported) {
            checker->ast_depth_reported = 1;
            freya_checker_diag(checker, type->span,
                               FREYA_DIAG_PARSE_TOO_DEEP,
                               "type is nested too deeply");
        }
        type->kind = FREYA_TYPE_ERROR;
        return;
    }
    checker->ast_depth++;
    validate_type_inner(checker, type, allow_void, context);
    checker->ast_depth--;
}

static void expect_type(FreyaChecker *checker, FreyaSpan span,
                        const FreyaType *expected,
                        const FreyaType *actual,
                        const char *context,
                        int allow_callback) {
    char expected_name[160];
    char actual_name[160];
    if (expected->kind == FREYA_TYPE_ERROR ||
        actual->kind == FREYA_TYPE_ERROR) {
        return;
    }
    if (expected->kind == FREYA_TYPE_FUNCTION &&
        actual->kind == FREYA_TYPE_CALLBACK && actual->elem != NULL &&
        freya_type_equal(expected, actual->elem)) {
        if (allow_callback) {
            /* A persistent callback handle fills an extern
               callback parameter; the handle keeps its own
               lifetime and C receives its slot trampoline. */
            return;
        }
        freya_checker_diag_expected(
            checker, span, FREYA_DIAG_FFI_SIGNATURE,
            freya_type_name(expected, expected_name,
                            sizeof expected_name),
            freya_type_name(actual, actual_name,
                            sizeof actual_name),
            "pass a Callback handle only to a foreign "
            "callback parameter, or a Freya function value "
            "here",
            "%s: expected %s, found %s; a Callback handle is "
            "not a Freya function value and can only fill an "
            "foreign callback parameter directly",
            context,
            freya_type_name(expected, expected_name,
                            sizeof expected_name),
            freya_type_name(actual, actual_name,
                            sizeof actual_name));
        return;
    }
    if (!freya_type_equal(expected, actual)) {
        /* Help names the thing the user can actually change
           at this site: an argument has no annotation to
           change, and an initializer does. The catalog
           default cannot know which site fired. */
        const char *help =
            strstr(context, "argument") != NULL
                ? "change the argument to the expected type, "
                  "or change the parameter type"
            : strstr(context, "initializer") != NULL ||
                      strstr(context, "CONSTANT") != NULL
                ? "change the value to the expected type, or "
                  "change the annotation to match the value"
            : strstr(context, "RETURN") != NULL ||
                      strstr(context, "YIELD") != NULL
                ? "change the returned value to the expected "
                  "type, or change the declared return type"
                : "change the value to the expected type";
        freya_checker_diag_expected(
            checker, span, FREYA_DIAG_TYPE_MISMATCH,
            freya_type_name(expected, expected_name,
                            sizeof expected_name),
            freya_type_name(actual, actual_name,
                            sizeof actual_name),
            help, "%s: expected %s, found %s", context,
            expected_name, actual_name);
    }
}

void freya_checker_expect_type(FreyaChecker *checker, FreyaSpan span,
                        const FreyaType *expected, const FreyaType *actual,
                        const char *context) {
    expect_type(checker, span, expected, actual, context, 0);
}

void freya_checker_expect_extern_arg(FreyaChecker *checker,
                                     FreyaSpan span,
                                     const FreyaType *expected,
                                     const FreyaType *actual) {
    expect_type(checker, span, expected, actual,
                "argument type mismatch", 1);
}

const FreyaCheckerSymbol *freya_checker_find_symbol(const FreyaChecker *checker, const char *name) {
    size_t at;
    size_t i = checker->symbols.count;
    if (checker->symbol_index.capacity != 0) {
        /* The index holds the latest live declaration of the
           name, which is the binding the reverse scan found:
           shadowing declarations replace it and scope exit
           restores the one they replaced. */
        return freya_name_index_get(&checker->symbol_index, name, &at)
                   ? (const FreyaCheckerSymbol *)freya_vec_get(
                         &checker->symbols, at - 1)
                   : NULL;
    }
    while (i > 0) {
        const FreyaCheckerSymbol *symbol;
        i--;
        symbol = (const FreyaCheckerSymbol *)freya_vec_get(&checker->symbols, i);
        if (symbol->name == name || strcmp(symbol->name, name) == 0) {
            return symbol;
        }
    }
    return NULL;
}

void freya_checker_symbols_truncate(FreyaChecker *checker, size_t mark) {
    size_t i;
    /* Must-use: a Result variable that leaves scope unread was
       discarded by binding it. Reading it anywhere, including
       a later match, is the explicit deferred path. */
    for (i = mark; i < checker->symbols.count; i++) {
        const FreyaCheckerSymbol *symbol =
            (const FreyaCheckerSymbol *)freya_vec_get(
                &checker->symbols, i);
        if (symbol->result_used_flag != NULL &&
            !*symbol->result_used_flag &&
            freya_checker_type_is_result(symbol->type)) {
            char name_buffer[160];
            freya_checker_diag_ex(
                checker, symbol->span, FREYA_DIAG_TYPE_MUST_USE,
                "unused Result binding",
                "handle it with 'OTHERWISE ERROR', match, or "
                "value_or, or return or pass it on",
                "variable '%s' binds a %s that is never used; a Result value must be handled",
                symbol->name,
                freya_type_name(symbol->type, name_buffer,
                                sizeof name_buffer));
        }
    }
    while (checker->symbol_undo.count > mark) {
        const FreyaCheckerSymbolUndo *undo =
            (const FreyaCheckerSymbolUndo *)freya_vec_get(
                &checker->symbol_undo, checker->symbol_undo.count - 1);
        if (undo->had_previous) {
            freya_name_index_put(&checker->symbol_index, undo->name,
                                 undo->previous, NULL, NULL);
        } else {
            freya_name_index_remove(&checker->symbol_index,
                                    undo->name);
        }
        checker->symbol_undo.count--;
    }
    if (mark < checker->symbols.count &&
        checker->symbol_trie.count > 0) {
        for (i = mark; i < checker->symbols.count; i++) {
            const FreyaCheckerSymbol *symbol =
                (const FreyaCheckerSymbol *)freya_vec_get(
                    &checker->symbols, i);
            suggest_trie_remove(&checker->symbol_trie,
                                symbol->name);
        }
    }
    checker->symbols.count = mark;
}

/* A source anonymous function captures only what its
   CAPTURE list names. The capture is still recorded so
   checking continues with the intended meaning and the
   diagnostic fires once per binding and function. */
static void diag_undeclared_capture(FreyaChecker *checker,
                                    FreyaExpr *lambda,
                                    const FreyaCheckerSymbol *symbol,
                                    FreyaSpan span, int enclosing) {
    char help[384];
    snprintf(help, sizeof help,
             "add '%s %s %s' to the capture list%s",
             symbol->mutable ? "MUTABLE" : "IMMUTABLE",
             symbol->is_reference ? "REFERENCE" : "VALUE",
             symbol->name,
             symbol->is_reference
                 ? "; a reference capture shares the place, so "
                   "mutation inside is visible outside"
                 : symbol->mutable
                 ? "; a mutable value capture shares one cell, "
                   "so assignment inside is visible outside"
                 : "; an immutable value capture copies the "
                   "value at creation");
    freya_checker_diag_ex(
        checker, enclosing ? lambda->span : span, FREYA_DIAG_CAPTURE_UNDECLARED,
        "capture not declared", help,
        "%s captures '%s' without declaring it in the "
        "capture list",
        enclosing ? "an enclosing anonymous function"
                  : "the anonymous function",
        symbol->name);
}

const FreyaCheckerSymbol *freya_checker_lookup_symbol(FreyaChecker *checker,
                                                      const char *name,
                                                      FreyaSpan span) {
    const FreyaCheckerSymbol *symbol = freya_checker_find_symbol(checker, name);
    size_t depth;
    if (symbol == NULL) return NULL;
    if (symbol->mutable && symbol->is_reference &&
        symbol->captured_flag != NULL &&
        symbol->lambda_depth < checker->lambdas.count) {
        /* A mutable reference capture shares the binding itself:
           the declaration wraps the cell in a capture cell. A
           plain reference capture shares only the cell. */
        *symbol->captured_flag = 1;
    }
    if (symbol->mutable && !symbol->is_reference &&
        symbol->captured_flag != NULL &&
        symbol->lambda_depth < checker->lambdas.count) {
        *symbol->captured_flag = 1;
    }
    for (depth = symbol->lambda_depth; depth < checker->lambdas.count; depth++) {
        FreyaExpr *lambda = *(FreyaExpr **)freya_vec_get(&checker->lambdas, depth);
        size_t i; int found = 0;
        for (i = 0; i < lambda->captures.count; i++) {
            if (strcmp(((FreyaCapture *)freya_vec_get(&lambda->captures, i))->name,
                       name) == 0) found = 1;
        }
        if (!found) {
            FreyaCapture capture;
            capture.name = symbol->name;
            capture.type = symbol->type;
            capture.is_mutable = symbol->mutable;
            capture.is_reference = symbol->is_reference;
            FREYA_VEC_PUSH(checker->arena, &lambda->captures, FreyaCapture, capture);
            if (lambda->lambda != NULL &&
                lambda->lambda->capture_mode ==
                    FREYA_CAPTURE_EXPLICIT) {
                int declared = 0;
                for (i = 0;
                     i < lambda->lambda->declared_captures.count;
                     i++) {
                    if (strcmp(((FreyaCaptureDecl *)freya_vec_get(
                                    &lambda->lambda
                                         ->declared_captures,
                                    i))
                                   ->name,
                               name) == 0) {
                        declared = 1;
                    }
                }
                if (!declared) {
                    diag_undeclared_capture(
                        checker, lambda, symbol, span,
                        depth + 1 < checker->lambdas.count);
                }
            }
        }
    }
    return symbol;
}

/* The std::asynchronous TaskGroup class, by declaration
   identity: a user class named TaskGroup is an ordinary
   class with no ownership rules. */
int freya_checker_type_is_task_group(const FreyaChecker *checker,
                                     const FreyaType *type) {
    const FreyaStructDecl *decl;
    const char *file;
    size_t file_length;
    if (type == NULL || type->kind != FREYA_TYPE_STRUCT ||
        type->struct_name == NULL) {
        return 0;
    }
    decl = freya_checker_find_struct(checker, type->struct_name);
    if (decl == NULL || decl->name == NULL ||
        decl->file == NULL) {
        return 0;
    }
    {
        const char *member = strrchr(decl->name, '.');
        member = member == NULL ? decl->name : member + 1;
        if (strcmp(member, "TaskGroup") != 0) {
            return 0;
        }
    }
    file = decl->file;
    file_length = strlen(file);
    return file_length >= strlen("asynchronous.frey") &&
           strcmp(file + file_length - strlen("asynchronous.frey"),
                  "asynchronous.frey") == 0;
}

int freya_checker_type_is_result(const FreyaType *type) {
    return type != NULL &&
           (type->kind == FREYA_TYPE_ENUM ||
            type->kind == FREYA_TYPE_STRUCT) &&
           type->struct_name != NULL &&
           strcmp(type->struct_name, "Result") == 0 &&
           type->type_args.count == 2;
}

/* The module-level value name a scoped binding of name
   would shadow in the current module, as a kind word for
   the diagnostic, or NULL when the module binds no such
   name bare. The visible module-level value names are the
   module's own constants and functions (an overload set
   under its shared name) and its resolved FROM ... IMPORT
   bindings of functions and constants. Builtin functions
   are not declarations, and type, annotation, and
   import-alias names live outside the value namespace, so
   none of those is shadowed by a scoped binding. The probe
   is by merged name through the declaration indexes: a
   bare-name probe would match another module's private
   declaration, and a scan would make checking quadratic
   in the declaration count. */
static const char *module_level_shadow(FreyaChecker *checker,
                                       const char *name,
                                       FreyaSpan *span_out,
                                       const char **file_out) {
    const char *qualified = module_qualified_name(
        checker, checker->current_module, name);
    const FreyaConstantDecl *constant =
        freya_checker_find_constant(checker, qualified);
    const FreyaFunction *function;
    size_t at;
    size_t i;
    if (constant != NULL) {
        *span_out = constant->name_span.line != 0
                        ? constant->name_span
                        : constant->span;
        *file_out = constant->file;
        return "constant";
    }
    /* Through the index, not freya_checker_find_function:
       the index is built before overload validation mangles
       member names, so an overload set is present under its
       shared name, and a miss stays a miss instead of
       scanning every overload member per binding. */
    function = (const FreyaFunction *)freya_checker_find_decl(
        &checker->function_index, &checker->program->functions,
        qualified);
    if (function == NULL &&
        checker->function_index.capacity == 0) {
        for (i = 0; i < checker->overload_functions.count; i++) {
            const FreyaFunction *member =
                *(FreyaFunction *const *)freya_vec_get(
                    &checker->overload_functions, i);
            if (member->overload_name != NULL &&
                strcmp(member->overload_name, qualified) == 0) {
                function = member;
                break;
            }
        }
    }
    if (function != NULL) {
        *span_out = function->span;
        *file_out = function->file;
        return "function";
    }
    if (checker->module_binding_index.capacity != 0) {
        if (freya_name_index_get(&checker->module_binding_index,
                                 qualified, &at)) {
            const FreyaModuleBinding *binding =
                (const FreyaModuleBinding *)freya_vec_get(
                    &checker->program->module_bindings, at);
            *span_out = binding->span;
            *file_out = binding->file;
            return "import binding";
        }
        return NULL;
    }
    for (i = 0; i < checker->program->module_bindings.count;
         i++) {
        const FreyaModuleBinding *binding =
            (const FreyaModuleBinding *)freya_vec_get(
                &checker->program->module_bindings, i);
        const char *module_name = binding->module_name;
        const char *current = checker->current_module;
        if (binding->name != NULL &&
            strcmp(binding->name, name) == 0 &&
            ((module_name == NULL || module_name[0] == '\0') ==
                 (current == NULL || current[0] == '\0')) &&
            (module_name == NULL || module_name[0] == '\0' ||
             (current != NULL &&
              strcmp(module_name, current) == 0))) {
            *span_out = binding->span;
            *file_out = binding->file;
            return "import binding";
        }
    }
    return NULL;
}

/* The enumeration variant a scoped binding of name would
   shadow: a variant of an enumeration declared in the
   current module, or a builtin variant (Some, None, Success,
   Failure, and the JsonValue variants), which is visible in
   every module. Another module's variants are qualified by
   that module and are not shadowed, exactly as its private
   value names are not. The probe is by shadow key through
   the variant index built once per check. */
static int enum_variant_shadow(FreyaChecker *checker,
                               const char *name,
                               FreyaCheckerVariantShadow *out) {
    size_t at;
    size_t i;
    if (checker->variant_index.capacity != 0) {
        const char *qualified = module_qualified_name(
            checker, checker->current_module, name);
        if (freya_name_index_get(&checker->variant_index,
                                 qualified, &at)) {
            *out = *(const FreyaCheckerVariantShadow *)
                       freya_vec_get(&checker->variant_shadows,
                                     at);
            return 1;
        }
        if (strcmp(qualified, name) != 0 &&
            freya_name_index_get(&checker->variant_index, name,
                                 &at)) {
            const FreyaCheckerVariantShadow *entry =
                (const FreyaCheckerVariantShadow *)freya_vec_get(
                    &checker->variant_shadows, at);
            if (entry->is_builtin) {
                *out = *entry;
                return 1;
            }
        }
        return 0;
    }
    for (i = 0; i < checker->program->enums.count; i++) {
        const FreyaEnumDecl *decl =
            (const FreyaEnumDecl *)freya_vec_get(
                &checker->program->enums, i);
        const char *dot;
        size_t j;
        int own_module;
        if (decl->name == NULL) {
            continue;
        }
        dot = strrchr(decl->name, '.');
        if (decl->is_builtin) {
            own_module = 1;
        } else if (dot == NULL) {
            own_module = checker->current_module == NULL ||
                         checker->current_module[0] == '\0';
        } else {
            size_t prefix_length = (size_t)(dot - decl->name);
            own_module =
                checker->current_module != NULL &&
                strlen(checker->current_module) == prefix_length &&
                strncmp(checker->current_module, decl->name,
                        prefix_length) == 0;
        }
        if (!own_module) {
            continue;
        }
        for (j = 0; j < decl->variants.count; j++) {
            const FreyaEnumVariant *variant =
                (const FreyaEnumVariant *)freya_vec_get(
                    &decl->variants, j);
            if (variant->name != NULL &&
                strcmp(variant->name, name) == 0) {
                out->enum_name = dot == NULL ? decl->name
                                             : dot + 1;
                out->variant_name = variant->name;
                out->file = decl->file;
                out->span = variant->span;
                out->is_builtin = decl->is_builtin;
                return 1;
            }
        }
    }
    return 0;
}

/* Declares one scoped symbol. is_shadow is 1 for a binding
   written with 'SHADOW', 0 for a binding written without
   it, and -1 for a synthetic binding the shadow rule does
   not govern. A binding that shadows a visible outer name
   must be written with 'SHADOW', and 'SHADOW' on a binding
   that shadows nothing is an error. The visible outer
   names are the enclosing scoped
   bindings, the module-level value names of the current
   module, and the enumeration variants of the current
   module and the builtin enumerations. */
void freya_checker_declare_symbol_shadow(
    FreyaChecker *checker, const char *name, FreyaType *type,
    int mutable, int is_reference, int is_shadow, FreyaSpan span,
    int *captured_flag, int *result_used_flag) {
    FreyaCheckerSymbol symbol;
    const FreyaCheckerSymbol *existing =
        freya_checker_find_symbol(checker, name);
    /* The latest live declaration of the name is at this
       scope depth exactly when this scope already declared
       it: a deeper declaration would still be the current
       scope, and a shallower one is the binding this
       declaration shadows. */
    if (existing != NULL && existing->depth == checker->scope_depth) {
        freya_checker_diag(checker, span,
            FREYA_DIAG_NAME_DUPLICATE,
            "'%s' is already declared in this scope",
             name);
        return;
    }
    if (is_shadow >= 0) {
        int shadows_local = existing != NULL &&
                            existing->depth < checker->scope_depth;
        /* A binding shadowing an enclosing scoped binding
           shadows the module-level name behind it too, and
           one SHADOW declares both; the diagnostic names
           the nearer binding, so the module probe runs only
           when no scoped binding is shadowed. */
        const char *module_kind = NULL;
        FreyaSpan module_span = span;
        const char *module_file = NULL;
        FreyaCheckerVariantShadow variant;
        int shadows_variant = 0;
        int shadows;
        memset(&variant, 0, sizeof variant);
        if (!shadows_local) {
            module_kind = module_level_shadow(
                checker, name, &module_span, &module_file);
            if (module_kind == NULL) {
                shadows_variant =
                    enum_variant_shadow(checker, name, &variant);
            }
        }
        shadows = shadows_local || module_kind != NULL ||
                  shadows_variant;
        if (shadows && !is_shadow) {
            if (shadows_local) {
                freya_checker_diag_ex(checker, span,
                    FREYA_DIAG_NAME_SHADOW,
                    "shadowing must be declared with 'SHADOW'",
                    "write 'SHADOW' on the binding, or rename it",
                    "'%s' shadows the binding declared at line "
                    "%zu, column %zu",
                    name, existing->span.line,
                    existing->span.column);
            } else if (shadows_variant && variant.is_builtin) {
                freya_checker_diag_ex(checker, span,
                    FREYA_DIAG_NAME_SHADOW,
                    "shadowing must be declared with 'SHADOW'",
                    "write 'SHADOW' on the binding, or rename it",
                    "'%s' shadows the builtin enumeration "
                    "variant '%s::%s'",
                    name, variant.enum_name,
                    variant.variant_name);
            } else if (shadows_variant &&
                       variant.span.line == 0) {
                freya_checker_diag_ex(checker, span,
                    FREYA_DIAG_NAME_SHADOW,
                    "shadowing must be declared with 'SHADOW'",
                    "write 'SHADOW' on the binding, or rename it",
                    "'%s' shadows the enumeration variant "
                    "'%s::%s'",
                    name, variant.enum_name,
                    variant.variant_name);
            } else if (shadows_variant &&
                       variant.file != NULL &&
                       checker->current_file != NULL &&
                       !freya_path_equal(variant.file,
                                         checker->current_file)) {
                freya_checker_diag_ex(checker, span,
                    FREYA_DIAG_NAME_SHADOW,
                    "shadowing must be declared with 'SHADOW'",
                    "write 'SHADOW' on the binding, or rename it",
                    "'%s' shadows the enumeration variant "
                    "'%s::%s' declared at line %zu, column %zu "
                    "in '%s'",
                    name, variant.enum_name,
                    variant.variant_name, variant.span.line,
                    variant.span.column, variant.file);
            } else if (shadows_variant) {
                freya_checker_diag_ex(checker, span,
                    FREYA_DIAG_NAME_SHADOW,
                    "shadowing must be declared with 'SHADOW'",
                    "write 'SHADOW' on the binding, or rename it",
                    "'%s' shadows the enumeration variant "
                    "'%s::%s' declared at line %zu, column %zu",
                    name, variant.enum_name,
                    variant.variant_name, variant.span.line,
                    variant.span.column);
            } else if (module_file != NULL &&
                       checker->current_file != NULL &&
                       !freya_path_equal(module_file,
                                         checker->current_file)) {
                freya_checker_diag_ex(checker, span,
                    FREYA_DIAG_NAME_SHADOW,
                    "shadowing must be declared with 'SHADOW'",
                    "write 'SHADOW' on the binding, or rename it",
                    "'%s' shadows the module-level %s declared "
                    "at line %zu, column %zu in '%s'",
                    name, module_kind, module_span.line,
                    module_span.column, module_file);
            } else {
                freya_checker_diag_ex(checker, span,
                    FREYA_DIAG_NAME_SHADOW,
                    "shadowing must be declared with 'SHADOW'",
                    "write 'SHADOW' on the binding, or rename it",
                    "'%s' shadows the module-level %s declared "
                    "at line %zu, column %zu",
                    name, module_kind, module_span.line,
                    module_span.column);
            }
        } else if (!shadows && is_shadow) {
            freya_checker_diag_ex(checker, span,
                FREYA_DIAG_NAME_SHADOW,
                "'SHADOW' shadows nothing here",
                "remove 'SHADOW', or rename the binding",
                "'%s' does not shadow any visible binding",
                name);
        }
    }
    symbol.name = name;
    symbol.type = type;
    symbol.mutable = mutable;
    symbol.is_reference = is_reference;
    symbol.depth = checker->scope_depth;
    symbol.lambda_depth = checker->lambdas.count;
    symbol.captured_flag = captured_flag;
    symbol.span = span;
    symbol.result_used_flag = result_used_flag;
    FREYA_VEC_PUSH(checker->arena, &checker->symbols, FreyaCheckerSymbol, symbol);
    if (checker->symbol_index.capacity != 0) {
        FreyaCheckerSymbolUndo undo;
        undo.name = name;
        freya_name_index_put(&checker->symbol_index, name,
                             checker->symbols.count, &undo.previous,
                             &undo.had_previous);
        FREYA_VEC_PUSH(checker->arena, &checker->symbol_undo,
                       FreyaCheckerSymbolUndo, undo);
        suggest_trie_insert(&checker->symbol_trie, name,
                            checker->symbols.count - 1);
    }
}

void freya_checker_declare_symbol_reference(
    FreyaChecker *checker, const char *name, FreyaType *type,
    int mutable, int is_reference, FreyaSpan span,
    int *captured_flag, int *result_used_flag) {
    freya_checker_declare_symbol_shadow(
        checker, name, type, mutable, is_reference, -1, span,
        captured_flag, result_used_flag);
}

void freya_checker_declare_symbol_used(FreyaChecker *checker, const char *name,
                           FreyaType *type, int mutable, FreyaSpan span,
                           int *captured_flag, int *result_used_flag) {
    freya_checker_declare_symbol_reference(
        checker, name, type, mutable, 0, span, captured_flag,
        result_used_flag);
}

void freya_checker_declare_symbol_flag(FreyaChecker *checker, const char *name,
                           FreyaType *type, int mutable, FreyaSpan span,
                           int *captured_flag) {
    freya_checker_declare_symbol_used(checker, name, type, mutable, span,
                                      captured_flag, NULL);
}

void freya_checker_declare_symbol(FreyaChecker *checker, const char *name,
                                  FreyaType *type, int mutable,
                                  FreyaSpan span) {
    freya_checker_declare_symbol_flag(checker, name, type, mutable, span, NULL);
}

size_t freya_checker_scope_enter(FreyaChecker *checker) {
    checker->scope_depth++;
    return checker->symbols.count;
}

void freya_checker_scope_leave(FreyaChecker *checker, size_t mark) {
    freya_checker_symbols_truncate(checker, mark);
    checker->scope_depth--;
}

