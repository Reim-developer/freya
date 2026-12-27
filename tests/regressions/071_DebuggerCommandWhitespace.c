#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freya/tools.h"
#include "unity.h"

/* Regression: on Windows the debugger read command lines ending
   in CRLF and kept the carriage return, so a bare quit or
   locals never matched its command name and only worked with a
   dummy argument pushing the carriage return into the argument.
   Command lines now ignore leading and trailing spaces, tabs,
   and carriage returns, local aliases locals, and the short
   aliases and argument commands parse the same way. */

static void run_debugger(const char *commands, char *buffer,
                         size_t capacity) {
    const char *path = "test_debug_whitespace_fixture.frey";
    FILE *fixture = fopen(path, "wb");
    FILE *in = tmpfile();
    FILE *out = tmpfile();
    FILE *err = tmpfile();
    size_t got;
    TEST_ASSERT_NOT_NULL(fixture);
    fputs("private function main() returns void:\n"
          "\tmutable variable total: integer = 40\n"
          "\tmutable variable answer: integer = total + 2\n"
          "\tprint(answer)\n"
          "end\n",
          fixture);
    fclose(fixture);
    TEST_ASSERT_NOT_NULL(in);
    TEST_ASSERT_NOT_NULL(out);
    TEST_ASSERT_NOT_NULL(err);
    fputs(commands, in);
    rewind(in);
    TEST_ASSERT_EQUAL_INT(0, freya_debug_command(path, in, out, err));
    fflush(out);
    rewind(out);
    got = fread(buffer, 1, capacity - 1, out);
    buffer[got] = '\0';
    fclose(in);
    fclose(out);
    fclose(err);
    remove(path);
}

static size_t count_occurrences(const char *text, const char *needle) {
    size_t count = 0;
    const char *at = text;
    while ((at = strstr(at, needle)) != NULL) {
        count++;
        at += strlen(needle);
    }
    return count;
}

void test_regression_071_debugger_command_whitespace(void) {
    char buffer[8192];
    run_debugger("  break 4 \t\r\n"
                 "c \r\n"
                 "locals\r\n"
                 "local\r\n"
                 "l \t\r\n"
                 "print answer\r\n"
                 "p total \r\n"
                 "bogus\r\n"
                 "quit\r\n",
                 buffer, sizeof buffer);
    TEST_ASSERT_NOT_NULL(strstr(buffer, "breakpoint at line 4"));
    /* locals, its local alias, and l each list both locals. */
    TEST_ASSERT_EQUAL_UINT(
        3, count_occurrences(buffer, "  total = 40\n  answer = 42\n"));
    /* The print commands resolve their arguments past the CR. */
    TEST_ASSERT_EQUAL_UINT(4, count_occurrences(buffer, "answer = 42"));
    TEST_ASSERT_EQUAL_UINT(4, count_occurrences(buffer, "total = 40"));
    /* Only the bogus command is unknown, and the list it prints
       names both local and locals. */
    TEST_ASSERT_EQUAL_UINT(1, count_occurrences(buffer, "unknown command"));
    TEST_ASSERT_NOT_NULL(strstr(
        buffer,
        "unknown command 'bogus' (break, step, next, continue, "
        "local, locals, print, quit)"));
    /* quit with no dummy argument ends the session before the
       print statement runs: no bare 42 line is printed. */
    TEST_ASSERT_NULL(strstr(buffer, "(freya-db) 42\n"));

    /* The step and next aliases accept CRLF and trailing spaces,
       and q quits without a dummy argument. */
    run_debugger("\ts\r\n"
                 "n \r\n"
                 "q\r\n",
                 buffer, sizeof buffer);
    TEST_ASSERT_NULL(strstr(buffer, "unknown command"));
    TEST_ASSERT_NULL(strstr(buffer, "42"));
}
