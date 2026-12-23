#include "unity.h"
#include "cpp_program.h"

/* Regression: regenerating a C++ project after editing one
   module recompiled unrelated units, and on second-
   granularity build tools (the macOS make) the edited unit
   could compile without relinking, leaving a stale binary.
   Two causes: the code generator's temporary and local name
   counters ran across every function, so adding one
   temporary in an edited function renumbered the temporaries
   of every later function and rewrote their module units;
   and a changed generated file written in the same second
   as the object and executable built from its previous
   content compared equal to them. Name counters now restart
   per function, so an unchanged function emits byte-
   identical text wherever it sits, and the CLI stamps a
   changed generated file at the next whole second (the
   timestamp half is pinned end to end in the e2e build shard,
   where the real binary writes the project). */

static const char *module_text(const FreyaCppProject *project) {
    size_t i;
    for (i = 0; i < project->file_count; i++) {
        if (strstr(project->files[i].path, "module_") != NULL) {
            return project->files[i].content;
        }
    }
    return NULL;
}

static FreyaCppProject generate_project(const char *source) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaProgram program;
    FreyaCppProject project;
    FreyaCppProjectOptions options;
    freya_diag_init(&diags);
    freya_comptime_register();
    memset(&program, 0, sizeof program);
    if (freya_load_program_source(arena, "test.frey", source,
                                  strlen(source), &program,
                                  &diags) != 0) {
        /* Diagnostics recorded; checks below report them. */
    }
    if (!freya_diag_has_errors(&diags)) {
        freya_check(arena, &program, &diags);
    }
    TEST_ASSERT_FALSE_MESSAGE(freya_diag_has_errors(&diags),
                              "test program must type-check");
    options.backend = FREYA_BUILD_BACKEND_CMAKE;
    options.profile = FREYA_BUILD_PROFILE_RELEASE;
    options.project_name = NULL;
    options.kind = FREYA_CPP_PROJECT_BINARY;
    TEST_ASSERT_TRUE_MESSAGE(
        freya_generate_cpp_project(arena, &program, "test.frey",
                                   options, &diags, &project),
        "test program must generate a project");
    freya_arena_free(arena);
    return project;
}

/* Copies the emitted body of the string-returning function
   (label) out of a module unit. */
static void label_body(const char *module, char *out,
                       size_t capacity) {
    const char *start = strstr(module, "std::string fn_");
    const char *end;
    size_t length;
    TEST_ASSERT_NOT_NULL(start);
    end = strstr(start, "\n}\n");
    TEST_ASSERT_NOT_NULL(end);
    length = (size_t)(end - start) + 3;
    TEST_ASSERT_TRUE(length < capacity);
    memcpy(out, start, length);
    out[length] = '\0';
}

void test_regression_075_incremental_project_regeneration(
    void) {
    const char *before =
        "private function square(x: int) -> int:\n"
        "\treturn x * x\n"
        "end\n"
        "private function label(value: int) -> string:\n"
        "\treturn \"value={value}\"\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(label(square(9)))\n"
        "end\n";
    /* The edit adds one temporary to square; label is
       untouched, so its emitted body must not change. */
    const char *after =
        "private function square(x: int) -> int:\n"
        "\treturn x * x + 1\n"
        "end\n"
        "private function label(value: int) -> string:\n"
        "\treturn \"value={value}\"\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(label(square(9)))\n"
        "end\n";
    FreyaCppProject first = generate_project(before);
    FreyaCppProject second = generate_project(after);
    char first_label[4096];
    char second_label[4096];

    TEST_ASSERT_NOT_NULL(module_text(&first));
    TEST_ASSERT_NOT_NULL(module_text(&second));
    /* Sanity: the edit really changed the module unit. */
    TEST_ASSERT_TRUE(strcmp(module_text(&first),
                            module_text(&second)) != 0);
    label_body(module_text(&first), first_label,
               sizeof first_label);
    label_body(module_text(&second), second_label,
               sizeof second_label);
    TEST_ASSERT_EQUAL_STRING(first_label, second_label);

    freya_cpp_project_free(&first);
    freya_cpp_project_free(&second);
}
