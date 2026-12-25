#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE 1
#endif

#include "../test_util.h"
#include "core/fs_tree.h"
#include "unity.h"

#include <stdio.h>
#include <sys/stat.h>

#if defined(_WIN32)
#include <direct.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

/* Regression: deleting a build tree on Windows failed
   intermittently in e2e_build_cache ("harness: cannot remove
   .../remote-project/build") because the remove-tree copies
   in vm_std.c and native_sandbox.c called remove() once and
   reported failure: a read-only entry refuses DeleteFile,
   and a just-exited or antivirus-scanned executable holds a
   sharing lock briefly. The shared freya_remove_tree clears
   the read-only attribute and retries sharing/lock
   violations for a bounded two seconds. Before the fix the
   read-only tree below survived on Windows. */

static void make_readonly(const char *path) {
#if defined(_WIN32)
    DWORD attributes = GetFileAttributesA(path);
    TEST_ASSERT_TRUE(attributes != INVALID_FILE_ATTRIBUTES);
    TEST_ASSERT_TRUE(
        SetFileAttributesA(path,
                           attributes | FILE_ATTRIBUTE_READONLY));
#else
    TEST_ASSERT_EQUAL_INT(0, chmod(path, 0444));
#endif
}

static int exists(const char *path) {
    struct stat info;
    return stat(path, &info) == 0;
}

void test_regression_115_remove_tree_readonly(void) {
    const char *root = "regression-115-tree";
    char nested[256];
    char leaf[512];

    freya_remove_tree(root);
    TEST_ASSERT_TRUE(test_make_dir(root));
    snprintf(nested, sizeof nested, "%s/nested", root);
    TEST_ASSERT_TRUE(test_make_dir(nested));
    snprintf(leaf, sizeof leaf, "%s/app.exe", nested);
    test_write_file(leaf, "x\n");
    make_readonly(leaf);
#if !defined(_WIN32)
    /* A read-only directory refuses child removal on POSIX;
       the tree is being deleted, so it is made writable. */
    TEST_ASSERT_EQUAL_INT(0, chmod(nested, 0555));
#endif

    TEST_ASSERT_TRUE(freya_remove_tree(root));
    TEST_ASSERT_FALSE(exists(root));

    /* A missing path is already removed. */
    TEST_ASSERT_TRUE(freya_remove_tree(root));
    TEST_ASSERT_FALSE(freya_remove_tree(""));
    TEST_ASSERT_FALSE(freya_remove_tree(NULL));

#if !defined(_WIN32)
    /* A symlink to a directory is removed, never followed:
       the target tree survives. */
    {
        char sibling[512];
        TEST_ASSERT_TRUE(test_make_dir(root));
        snprintf(sibling, sizeof sibling, "%s/keep.txt", root);
        test_write_file(sibling, "x\n");
        TEST_ASSERT_EQUAL_INT(0,
                              symlink(root, "regression-115-link"));
        TEST_ASSERT_TRUE(freya_remove_tree("regression-115-link"));
        TEST_ASSERT_TRUE(exists(sibling));
        TEST_ASSERT_TRUE(freya_remove_tree(root));
        TEST_ASSERT_FALSE(exists(root));
    }
#endif
}
