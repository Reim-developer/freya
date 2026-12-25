#include "../test_util.h"
#include "unity.h"

#include <stdio.h>
#include <string.h>

/* Regression: cannot-read was identical for a missing
   file and a directory, with no operating-system reason,
   so the user could not tell a typo from a wrong path
   kind. The shared helper now appends the reason:
   strerror for a missing or unreadable path, and the
   literal directory reason on every platform. */
static void capture_cannot_read(const char *path, char *buffer,
                                size_t capacity) {
    FILE *file = tmpfile();
    size_t got;
    TEST_ASSERT_NOT_NULL(file);
    freya_diag_cannot_read(file, "freya check", path);
    fflush(file);
    rewind(file);
    got = fread(buffer, 1, capacity - 1, file);
    buffer[got] = '\0';
    fclose(file);
}

void test_regression_133_cannot_read_reason(void) {
    char missing[512];
    char directory[512];
    remove("regression_133_absent.frey");
    capture_cannot_read("regression_133_absent.frey", missing,
                        sizeof missing);
    capture_cannot_read(".", directory, sizeof directory);
    TEST_ASSERT_NOT_NULL(strstr(
        missing,
        "freya check: error[E1102]: cannot read "
        "'regression_133_absent.frey': No such file"));
    TEST_ASSERT_NOT_NULL(strstr(
        directory,
        "freya check: error[E1102]: cannot read '.': "
        "Is a directory"));
    TEST_ASSERT_TRUE(strcmp(missing, directory) != 0);
    TEST_ASSERT_NULL(strstr(missing, "Is a directory"));
    TEST_ASSERT_NULL(strstr(directory, "No such file"));
}
