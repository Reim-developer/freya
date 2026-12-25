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
#define make_dir(path) _mkdir(path)
#else
#include <unistd.h>
#define make_dir(path) mkdir(path, 0777)
#endif

/* Regression: e2e_build_cache failed intermittently on
   Windows with "harness: cannot remove
   .../checkout-b/build" right after the restored artifact
   ran, even with the shared freya_remove_tree from
   regression 115. Deleting a just-executed executable can
   succeed as a pending delete: the entry stays in its
   directory until the last handle (scanner, dying process)
   closes, so the parent RemoveDirectory reports
   ERROR_DIR_NOT_EMPTY although every child removal
   reported success. The directory removal retried only
   access/sharing/lock errors on the directory itself and
   never rescanned, so the first not-empty report failed
   the whole tree. The fix rescans and retries the
   directory on transient errors for a bounded five
   seconds. This test holds a subdirectory open with
   FILE_SHARE_DELETE so its removal is pending, closes the
   handle from a thread after 300 ms, and requires the
   parent tree removal to wait it out. Before the fix the
   parent removal failed immediately with
   ERROR_DIR_NOT_EMPTY. */

static int exists(const char *path) {
    struct stat info;
    return stat(path, &info) == 0;
}

#if defined(_WIN32)
static DWORD WINAPI close_after_delay(LPVOID handle) {
    Sleep(300);
    CloseHandle((HANDLE)handle);
    return 0;
}
#endif

void test_regression_116_remove_tree_pending_delete(void) {
    const char *root = "regression-116-tree";
    char nested[256];

    freya_remove_tree(root);
    TEST_ASSERT_EQUAL_INT(0, make_dir(root));
    snprintf(nested, sizeof nested, "%s/nested", root);
    TEST_ASSERT_EQUAL_INT(0, make_dir(nested));

#if defined(_WIN32)
    {
        HANDLE held = CreateFileA(
            nested, GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE |
                FILE_SHARE_DELETE,
            NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS,
            NULL);
        HANDLE thread;
        TEST_ASSERT_TRUE(held != INVALID_HANDLE_VALUE);
        thread = CreateThread(NULL, 0, close_after_delay,
                              held, 0, NULL);
        TEST_ASSERT_NOT_NULL(thread);
        /* Removing nested now succeeds as a pending delete;
           root is not empty until the held handle closes. */
        TEST_ASSERT_TRUE(freya_remove_tree(root));
        TEST_ASSERT_FALSE(exists(root));
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
    }
#else
    TEST_ASSERT_TRUE(freya_remove_tree(root));
    TEST_ASSERT_FALSE(exists(root));
#endif
}
