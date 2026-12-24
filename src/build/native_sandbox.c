#if defined(__linux__)
#define _GNU_SOURCE
#elif !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "build/declared_internal.h"
#include "build/native_internal.h"
#include "build/remote_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <direct.h>
#include <io.h>
#include <windows.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#endif

#if defined(__linux__)
#include <errno.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#endif

#include "freya/cpp_support.h"

/* Hermetic staging sandbox for native actions.
 *
 * A hermetic action does not run in the project root. It
 * runs in <out>/.freya-sandbox/<action>/, a staging tree
 * holding copies of exactly its declared inputs: inputs
 * under the project root mirror under root/ (or under
 * mirror/ at the root's depth below the common ancestor
 * of the root and any path dependency inputs, which
 * stage beside it at their relative places), inputs
 * under the output directory mirror under out/, and the
 * working directory is the staged root. Argv and
 * environment paths naming the real root or output
 * directory are rewritten into the staging tree, the
 * environment is the declared entries plus sandbox
 * HOME and TMPDIR, and only the declared outputs are
 * copied back; anything else the action writes is
 * discarded with the sandbox. Reading an undeclared
 * project file by relative path therefore fails because
 * the file is not there, and the executor additionally
 * rejects argv naming an undeclared project path and
 * depfiles recording one.
 *
 * Declared inputs outside the root and output directory
 * (standard library modules, a sysroot, the toolchain)
 * stay at their real paths: they are declared, and the
 * toolchain is explicit configuration. On Linux the
 * child is additionally confined with Landlock where
 * the kernel offers it: the sandbox is writable, the
 * system and toolchain trees and declared external
 * input directories are readable, the project root
 * itself is not reachable, and TCP bind/connect are
 * denied where the ABI supports network rules. Where
 * Landlock is unavailable (other platforms, old
 * kernels) the staging sandbox and the executor's
 * strict-deps verification still apply, but an action
 * naming an absolute undeclared path outside the
 * project is not stopped by the operating system; the
 * build guide states this limit plainly.
 */

static int is_separator(char c) {
    return c == '/' || c == '\\';
}

static int path_equal_ci(const char *left, const char *right,
                         size_t length) {
    size_t i;
    for (i = 0; i < length; i++) {
        char a = left[i];
        char b = right[i];
        if (is_separator(a) && is_separator(b)) continue;
#if defined(_WIN32)
        if (tolower((unsigned char)a) !=
            tolower((unsigned char)b)) {
            return 0;
        }
#else
        if (a != b) return 0;
#endif
    }
    return 1;
}

/* The part of path below prefix, or NULL when path is
   neither prefix itself nor under it. The returned
   pointer borrows path; an empty string means path is
   the prefix directory itself. */
static const char *path_below(const char *path,
                              const char *prefix) {
    size_t length = strlen(prefix);
    while (length > 1 && is_separator(prefix[length - 1])) {
        length--;
    }
    if (strlen(path) < length ||
        !path_equal_ci(path, prefix, length)) {
        return NULL;
    }
    if (path[length] == '\0') return path + length;
    if (is_separator(path[length])) return path + length + 1;
    return NULL;
}

static char *join2(const char *left, const char *right) {
    char *path = freya_build_join_path(left, right);
    if (path == NULL) freya_declared_oom();
    return path;
}

static void log_message(const FreyaBatchItem *item,
                        const char *message,
                        const char *detail) {
    FILE *log;
    freya_build_make_parent_directories(item->log_path);
    log = fopen(item->log_path, "ab");
    if (log == NULL) return;
    fprintf(log, "freya build: error[E1101]: hermetic action %s %s %s\n",
            item->id, message, detail == NULL ? "" : detail);
    fclose(log);
}

static int copy_file(const char *source,
                     const char *destination) {
    FILE *in = fopen(source, "rb");
    FILE *out;
    unsigned char buffer[65536];
    size_t read;
    int ok = 1;
    if (in == NULL) return 0;
    if (!freya_build_make_parent_directories(destination)) {
        fclose(in);
        return 0;
    }
    out = fopen(destination, "wb");
    if (out == NULL) {
        fclose(in);
        return 0;
    }
    while ((read = fread(buffer, 1, sizeof buffer, in)) > 0) {
        if (fwrite(buffer, 1, read, out) != read) {
            ok = 0;
            break;
        }
    }
    if (ferror(in)) ok = 0;
    fclose(in);
    if (fclose(out) != 0) ok = 0;
#if !defined(_WIN32)
    if (ok) {
        struct stat info;
        if (stat(source, &info) == 0) {
            chmod(destination, info.st_mode & 0777);
        }
    }
#endif
    return ok;
}

int freya_build_remove_tree(const char *path) {
    struct stat info;
    int is_directory;
    if (stat(path, &info) != 0) return 1;
#if defined(_WIN32)
    is_directory = (info.st_mode & _S_IFMT) == _S_IFDIR;
#else
    is_directory = S_ISDIR(info.st_mode);
#endif
    if (!is_directory) return remove(path) == 0;
#if defined(_WIN32)
    {
        char *pattern = join2(path, "*");
        WIN32_FIND_DATAA found;
        HANDLE handle = FindFirstFileA(pattern, &found);
        int ok = 1;
        free(pattern);
        if (handle != INVALID_HANDLE_VALUE) {
            do {
                char *child;
                if (strcmp(found.cFileName, ".") == 0 ||
                    strcmp(found.cFileName, "..") == 0) {
                    continue;
                }
                child = join2(path, found.cFileName);
                if (!freya_build_remove_tree(child)) ok = 0;
                free(child);
            } while (FindNextFileA(handle, &found));
            FindClose(handle);
        }
        return _rmdir(path) == 0 && ok;
    }
#else
    {
        DIR *dir = opendir(path);
        struct dirent *entry;
        int ok = 1;
        if (dir == NULL) return 0;
        while ((entry = readdir(dir)) != NULL) {
            char *child;
            if (strcmp(entry->d_name, ".") == 0 ||
                strcmp(entry->d_name, "..") == 0) {
                continue;
            }
            child = join2(path, entry->d_name);
            if (!freya_build_remove_tree(child)) ok = 0;
            free(child);
        }
        closedir(dir);
        return rmdir(path) == 0 && ok;
    }
#endif
}

static int has_frey_suffix(const char *path) {
    size_t length = strlen(path);
    return length > 5 &&
           strcmp(path + length - 5, ".frey") == 0;
}

static const char *env_value(const FreyaBatchItem *item,
                             const char *name) {
    size_t name_length = strlen(name);
    size_t i;
    for (i = 0; i < item->env.count; i++) {
        const char *entry = item->env.items[i];
        if (strncmp(entry, name, name_length) == 0 &&
            entry[name_length] == '=') {
            return entry + name_length + 1;
        }
    }
    return NULL;
}

/* A declared .frey input outside the root and output
   directory that is not a standard library or store file:
   a path dependency's module or manifest file. Those stage
   beside the root mirror at their relative depth, so the
   loader's relative path resolution finds them inside the
   sandbox exactly as it does in the real tree. Store and
   std files stay at their real absolute paths, which the
   loader reaches through FREYA_PACKAGES and FREYA_STD. */
static int external_package_input(const FreyaBatchItem *item,
                                  const char *path) {
    const char *std_dir;
    const char *store_dir;
    if (!has_frey_suffix(path) ||
        path_below(path, item->root) != NULL ||
        path_below(path, item->out_dir) != NULL) {
        return 0;
    }
    std_dir = env_value(item, "FREYA_STD");
    if (std_dir != NULL && std_dir[0] != '\0' &&
        path_below(path, std_dir) != NULL) {
        return 0;
    }
    store_dir = env_value(item, "FREYA_PACKAGES");
    if (store_dir != NULL && store_dir[0] != '\0' &&
        path_below(path, store_dir) != NULL) {
        return 0;
    }
    return 1;
}

/* The longest common ancestor directory of two paths, as
   a malloc-owned string, or NULL when they share none
   (different drives). */
static char *common_ancestor(const char *left,
                             const char *right) {
    size_t length = 0;
    size_t at = 0;
    while (left[at] != '\0' && right[at] != '\0' &&
           path_equal_ci(left + at, right + at, 1)) {
        at++;
        if (is_separator(left[at - 1])) {
            length = at - 1;
        }
    }
    if (left[at] == '\0' &&
        (right[at] == '\0' || is_separator(right[at]))) {
        length = at;
    } else if (right[at] == '\0' && is_separator(left[at])) {
        length = at;
    }
    if (length == 0) {
        /* The filesystem root itself is a common ancestor
           on POSIX; on Windows a bare drive is not a
           directory the mirror can sit under. */
        if (left[0] == '/' && right[0] == '/') {
            return freya_declared_copy_range("/", 1);
        }
        return NULL;
    }
    return freya_declared_copy_range(left, length);
}

static char *parent_directory(const char *path) {
    const char *slash = strrchr(path, '/');
    const char *backslash = strrchr(path, '\\');
    if (backslash != NULL &&
        (slash == NULL || backslash > slash)) {
        slash = backslash;
    }
    if (slash == NULL) return NULL;
    if (slash == path) return freya_native_copy_string("/");
    return freya_declared_copy_range(
        path, (size_t)(slash - path));
}

/* Fills root_mirror and mirror_ancestor. Without external
   package inputs the root mirrors at sandbox/root as
   before. With them, the root mirrors under
   sandbox/mirror at its depth below the common ancestor
   of the root and those inputs, and each such input
   stages at the same relative place, preserving every
   relative path between the project and its path
   dependencies. */
static void compute_mirror(FreyaBatchItem *item) {
    char *ancestor = NULL;
    size_t i;
    for (i = 0; i < item->inputs.count; i++) {
        const char *input = item->inputs.items[i];
        char *dir;
        char *next;
        if (!external_package_input(item, input)) {
            continue;
        }
        dir = parent_directory(input);
        if (dir == NULL) {
            free(ancestor);
            ancestor = NULL;
            break;
        }
        next = common_ancestor(
            ancestor == NULL ? item->root : ancestor, dir);
        free(dir);
        free(ancestor);
        ancestor = next;
        if (ancestor == NULL) {
            break;
        }
    }
    item->mirror_ancestor = ancestor;
    if (ancestor == NULL) {
        item->root_mirror = join2(item->sandbox_dir, "root");
    } else {
        const char *below = path_below(item->root, ancestor);
        char *mirror = join2(item->sandbox_dir, "mirror");
        if (below == NULL || below[0] == '\0') {
            item->root_mirror = mirror;
        } else {
            item->root_mirror = join2(mirror, below);
            free(mirror);
        }
    }
}

static char *root_mirror_of(const FreyaBatchItem *item) {
    if (item->root_mirror != NULL) {
        return freya_native_copy_string(item->root_mirror);
    }
    return join2(item->sandbox_dir, "root");
}

/* Maps a real path into the sandbox. Returns a
   malloc-owned staged path, or NULL when the path is
   external (declared toolchain/system territory) and
   stays where it is. */
static char *stage_path(const FreyaBatchItem *item,
                        const char *path) {
    const char *below = path_below(path, item->out_dir);
    char *mirror;
    char *staged;
    if (below != NULL) {
        mirror = join2(item->sandbox_dir, "out");
    } else if ((below = path_below(path, item->root)) !=
               NULL) {
        mirror = root_mirror_of(item);
    } else if (item->mirror_ancestor != NULL &&
               external_package_input(item, path) &&
               (below = path_below(path,
                                   item->mirror_ancestor)) !=
                   NULL) {
        mirror = join2(item->sandbox_dir, "mirror");
    } else {
        return NULL;
    }
    staged = below[0] == '\0' ? mirror : join2(mirror, below);
    if (staged != mirror) free(mirror);
    return staged;
}

/* Single-pass prefix replacement: occurrences of the
   output directory and the root (in that order, since
   the output directory may sit inside the root) become
   their staged mirrors. Replacements are never
   rescanned, so the sandbox path itself, which contains
   the real prefixes, is not rewritten again. An
   occurrence only counts at a path boundary: the byte
   after the prefix is a separator or the end. */
static char *rewrite_token(const FreyaBatchItem *item,
                           const char *token, int reverse) {
    char *root_mirror = root_mirror_of(item);
    char *out_mirror = join2(item->sandbox_dir, "out");
    const char *from[2];
    const char *to[2];
    FreyaNativeText result;
    size_t at = 0;
    size_t length = strlen(token);
    from[0] = reverse ? out_mirror : item->out_dir;
    to[0] = reverse ? item->out_dir : out_mirror;
    from[1] = reverse ? root_mirror : item->root;
    to[1] = reverse ? item->root : root_mirror;
    memset(&result, 0, sizeof result);
    while (at < length) {
        int replaced = 0;
        int m;
        for (m = 0; m < 2; m++) {
            size_t prefix_length = strlen(from[m]);
            while (prefix_length > 1 &&
                   is_separator(from[m][prefix_length - 1])) {
                prefix_length--;
            }
            if (at + prefix_length <= length &&
                path_equal_ci(token + at, from[m],
                              prefix_length) &&
                (at + prefix_length == length ||
                 is_separator(token[at + prefix_length]))) {
                freya_native_text_puts(&result, to[m]);
                at += prefix_length;
                replaced = 1;
                break;
            }
        }
        if (!replaced) {
            freya_native_text_putn(&result, token + at, 1);
            at++;
        }
    }
    free(root_mirror);
    free(out_mirror);
    if (result.data == NULL) return freya_native_copy_string("");
    return result.data;
}

static char *sandbox_directory(const FreyaBatchItem *item) {
    char hex[65];
    FreyaNativeText name;
    const char *at;
    char *base;
    char *dir;
    freya_crypto_sha256_hex((const unsigned char *)item->id,
                            strlen(item->id), hex);
    memset(&name, 0, sizeof name);
    for (at = item->id; *at != '\0'; at++) {
        char c = *at;
        if (!isalnum((unsigned char)c) && c != '-' &&
            c != '_' && c != '.') {
            c = '_';
        }
        freya_native_text_putn(&name, &c, 1);
    }
    freya_native_text_puts(&name, "-");
    freya_native_text_putn(&name, hex, 8);
    base = join2(item->out_dir, ".freya-sandbox");
    dir = join2(base, name.data == NULL ? "action" : name.data);
    free(base);
    free(name.data);
    return dir;
}

static void set_env_entry(FreyaBuildStringList *env,
                          const char *name,
                          const char *value) {
    size_t i;
    size_t name_length = strlen(name);
    FreyaNativeText entry;
    for (i = 0; i < env->count; i++) {
        if (strncmp(env->items[i], name, name_length) == 0 &&
            env->items[i][name_length] == '=') {
            free(env->items[i]);
            memmove(&env->items[i], &env->items[i + 1],
                    (env->count - i - 1) * sizeof *env->items);
            env->count--;
            i--;
        }
    }
    memset(&entry, 0, sizeof entry);
    freya_native_text_puts(&entry, name);
    freya_native_text_puts(&entry, "=");
    freya_native_text_puts(&entry, value);
    freya_declared_list_add_or_oom(env, entry.data);
    free(entry.data);
}

int freya_sandbox_prepare(FreyaBatchItem *item) {
    size_t i;
    char *tmp_dir;
    char *home_dir;
    item->sandbox_dir = sandbox_directory(item);
    compute_mirror(item);
    /* A leftover sandbox from a killed build is ours by
       construction (under <out>/.freya-sandbox); remove
       it so no stale file can leak into this action. */
    freya_build_remove_tree(item->sandbox_dir);
    item->effective_cwd = root_mirror_of(item);
    tmp_dir = join2(item->sandbox_dir, "tmp");
    home_dir = join2(item->sandbox_dir, "home");
    if (!freya_build_make_directories(item->effective_cwd) ||
        !freya_build_make_directories(tmp_dir) ||
        !freya_build_make_directories(home_dir)) {
        log_message(item, "cannot create its sandbox",
                    item->sandbox_dir);
        free(tmp_dir);
        free(home_dir);
        return 0;
    }
    for (i = 0; i < item->inputs.count; i++) {
        char *staged = stage_path(item, item->inputs.items[i]);
        if (staged == NULL) continue;
        if (!copy_file(item->inputs.items[i], staged)) {
            log_message(item,
                        "cannot stage declared input",
                        item->inputs.items[i]);
            free(staged);
            free(tmp_dir);
            free(home_dir);
            return 0;
        }
        free(staged);
    }
    for (i = 0; i < item->outputs.count; i++) {
        char *staged =
            stage_path(item, item->outputs.items[i]);
        if (staged != NULL) {
            freya_build_make_parent_directories(staged);
            free(staged);
        }
    }
    for (i = 0; i < item->argv.count; i++) {
        char *token =
            rewrite_token(item, item->argv.items[i], 0);
        freya_declared_list_add_or_oom(&item->effective_argv,
                                       token);
        free(token);
    }
    for (i = 0; i < item->env.count; i++) {
        char *entry = rewrite_token(item, item->env.items[i], 0);
        freya_declared_list_add_or_oom(&item->effective_env,
                                       entry);
        free(entry);
    }
    set_env_entry(&item->effective_env, "TMPDIR", tmp_dir);
    set_env_entry(&item->effective_env, "TEMP", tmp_dir);
    set_env_entry(&item->effective_env, "TMP", tmp_dir);
#if defined(_WIN32)
    set_env_entry(&item->effective_env, "USERPROFILE",
                  home_dir);
#else
    set_env_entry(&item->effective_env, "HOME", home_dir);
#endif
    free(tmp_dir);
    free(home_dir);
    return 1;
}

static int ends_with(const char *text, const char *suffix) {
    size_t text_length = strlen(text);
    size_t suffix_length = strlen(suffix);
    return text_length >= suffix_length &&
           strcmp(text + text_length - suffix_length,
                  suffix) == 0;
}

/* A depfile records staged paths; rewrite them back to
   the real tree so freshness, strict-deps verification,
   and the cache all speak about real inputs. */
static int collect_depfile(FreyaBatchItem *item,
                           const char *staged,
                           const char *real) {
    FILE *in = fopen(staged, "rb");
    FreyaNativeText text;
    char *rewritten;
    FILE *out;
    int ok;
    if (in == NULL) return 0;
    memset(&text, 0, sizeof text);
    for (;;) {
        char buffer[65536];
        size_t read = fread(buffer, 1, sizeof buffer, in);
        if (read > 0) {
            freya_native_text_putn(&text, buffer, read);
        }
        if (read < sizeof buffer) break;
    }
    fclose(in);
    rewritten = rewrite_token(
        item, text.data == NULL ? "" : text.data, 1);
    free(text.data);
    if (!freya_build_make_parent_directories(real)) {
        free(rewritten);
        return 0;
    }
    out = fopen(real, "wb");
    if (out == NULL) {
        free(rewritten);
        return 0;
    }
    ok = fwrite(rewritten, 1, strlen(rewritten), out) ==
         strlen(rewritten);
    ok = fclose(out) == 0 && ok;
    free(rewritten);
    return ok;
}

int freya_sandbox_collect(FreyaBatchItem *item) {
    size_t i;
    int ok = 1;
    for (i = 0; i < item->outputs.count; i++) {
        const char *real = item->outputs.items[i];
        char *staged = stage_path(item, real);
        if (staged == NULL) continue;
        if (ends_with(real, ".d")) {
            if (!collect_depfile(item, staged, real)) {
                log_message(item,
                            "did not produce declared "
                            "output",
                            real);
                ok = 0;
            }
        } else if (!copy_file(staged, real)) {
            log_message(item,
                        "did not produce declared output",
                        real);
            ok = 0;
        }
        free(staged);
    }
    freya_build_remove_tree(item->sandbox_dir);
    return ok;
}

void freya_sandbox_discard(FreyaBatchItem *item) {
    if (item->sandbox_dir != NULL) {
        freya_build_remove_tree(item->sandbox_dir);
    }
}

void freya_sandbox_item_clear(FreyaBatchItem *item) {
    free(item->sandbox_dir);
    free(item->root_mirror);
    free(item->mirror_ancestor);
    free(item->effective_cwd);
    freya_declared_list_free(&item->effective_env);
    freya_declared_list_free(&item->effective_argv);
    item->sandbox_dir = NULL;
    item->root_mirror = NULL;
    item->mirror_ancestor = NULL;
    item->effective_cwd = NULL;
}

/* ---- Linux Landlock confinement ---- */

#if defined(__linux__) && defined(SYS_landlock_create_ruleset) && \
    defined(SYS_landlock_add_rule) && \
    defined(SYS_landlock_restrict_self)

/* Landlock ABI constants, spelled here so the build does
   not depend on the host kernel headers carrying them. */
#define FREYA_LL_CREATE_VERSION (1U << 0)
#define FREYA_LL_RULE_PATH_BENEATH 1
#define FREYA_LL_FS_EXECUTE (1ULL << 0)
#define FREYA_LL_FS_WRITE_FILE (1ULL << 1)
#define FREYA_LL_FS_READ_FILE (1ULL << 2)
#define FREYA_LL_FS_READ_DIR (1ULL << 3)
#define FREYA_LL_FS_REMOVE_DIR (1ULL << 4)
#define FREYA_LL_FS_REMOVE_FILE (1ULL << 5)
#define FREYA_LL_FS_MAKE_CHAR (1ULL << 6)
#define FREYA_LL_FS_MAKE_DIR (1ULL << 7)
#define FREYA_LL_FS_MAKE_REG (1ULL << 8)
#define FREYA_LL_FS_MAKE_SOCK (1ULL << 9)
#define FREYA_LL_FS_MAKE_FIFO (1ULL << 10)
#define FREYA_LL_FS_MAKE_BLOCK (1ULL << 11)
#define FREYA_LL_FS_MAKE_SYM (1ULL << 12)
#define FREYA_LL_FS_REFER (1ULL << 13)
#define FREYA_LL_FS_TRUNCATE (1ULL << 14)
#define FREYA_LL_NET_BIND_TCP (1ULL << 0)
#define FREYA_LL_NET_CONNECT_TCP (1ULL << 1)

struct freya_ll_ruleset_attr {
    unsigned long long handled_access_fs;
    unsigned long long handled_access_net;
};

struct freya_ll_path_beneath_attr {
    unsigned long long allowed_access;
    int parent_fd;
};

static unsigned long long ll_fs_mask(int abi) {
    unsigned long long mask =
        FREYA_LL_FS_EXECUTE | FREYA_LL_FS_WRITE_FILE |
        FREYA_LL_FS_READ_FILE | FREYA_LL_FS_READ_DIR |
        FREYA_LL_FS_REMOVE_DIR | FREYA_LL_FS_REMOVE_FILE |
        FREYA_LL_FS_MAKE_CHAR | FREYA_LL_FS_MAKE_DIR |
        FREYA_LL_FS_MAKE_REG | FREYA_LL_FS_MAKE_SOCK |
        FREYA_LL_FS_MAKE_FIFO | FREYA_LL_FS_MAKE_BLOCK |
        FREYA_LL_FS_MAKE_SYM;
    if (abi >= 2) mask |= FREYA_LL_FS_REFER;
    if (abi >= 3) mask |= FREYA_LL_FS_TRUNCATE;
    return mask;
}

static void ll_allow(int ruleset, const char *path,
                     unsigned long long access) {
    int fd = open(path, O_PATH | O_CLOEXEC);
    struct freya_ll_path_beneath_attr attr;
    if (fd < 0) return;
    attr.allowed_access = access;
    attr.parent_fd = fd;
    syscall(SYS_landlock_add_rule, ruleset,
            FREYA_LL_RULE_PATH_BENEATH, &attr, 0);
    close(fd);
}

void freya_sandbox_confine(const FreyaBatchItem *item) {
    long abi = syscall(SYS_landlock_create_ruleset, NULL, 0,
                       FREYA_LL_CREATE_VERSION);
    struct freya_ll_ruleset_attr attr;
    int ruleset;
    unsigned long long read_exec =
        FREYA_LL_FS_EXECUTE | FREYA_LL_FS_READ_FILE |
        FREYA_LL_FS_READ_DIR;
    unsigned long long read_only =
        FREYA_LL_FS_READ_FILE | FREYA_LL_FS_READ_DIR;
    static const char *const system_read_exec[] = {
        "/usr", "/lib", "/lib64", "/bin", "/sbin", NULL};
    static const char *const system_read[] = {
        "/etc", "/proc", "/sys", NULL};
    size_t i;
    if (abi < 1) return;
    memset(&attr, 0, sizeof attr);
    attr.handled_access_fs = ll_fs_mask((int)abi);
    if (abi >= 4) {
        attr.handled_access_net =
            FREYA_LL_NET_BIND_TCP | FREYA_LL_NET_CONNECT_TCP;
    }
    ruleset = (int)syscall(SYS_landlock_create_ruleset, &attr,
                           sizeof attr, 0);
    if (ruleset < 0) return;
    ll_allow(ruleset, item->sandbox_dir,
             attr.handled_access_fs);
    for (i = 0; system_read_exec[i] != NULL; i++) {
        ll_allow(ruleset, system_read_exec[i], read_exec);
    }
    for (i = 0; system_read[i] != NULL; i++) {
        ll_allow(ruleset, system_read[i], read_only);
    }
    ll_allow(ruleset, "/dev",
             read_only | FREYA_LL_FS_WRITE_FILE);
    /* Declared external inputs and the program itself:
       their directories are readable, nothing else under
       the project root is. */
    for (i = 0; i < item->inputs.count; i++) {
        char *staged = stage_path(item, item->inputs.items[i]);
        if (staged == NULL) {
            char *parent =
                parent_directory(item->inputs.items[i]);
            if (parent != NULL) {
                ll_allow(ruleset, parent, read_exec);
                free(parent);
            }
        }
        free(staged);
    }
    if (item->effective_argv.count > 0 &&
        item->effective_argv.items[0][0] == '/') {
        char *parent =
            parent_directory(item->effective_argv.items[0]);
        if (parent != NULL) {
            ll_allow(ruleset, parent, read_exec);
            free(parent);
        }
    }
    /* Toolchain search and explicit sysroot/FREYA_STD/FREYA_PACKAGES
       directories named by the declared environment or
       argv are readable; they are configuration, and
       their values are part of the action key. */
    for (i = 0; i < item->effective_env.count; i++) {
        const char *entry = item->effective_env.items[i];
        if (strncmp(entry, "PATH=", 5) == 0) {
            char *copy = freya_native_copy_string(entry + 5);
            char *save = NULL;
            char *dir = strtok_r(copy, ":", &save);
            while (dir != NULL) {
                if (dir[0] == '/') {
                    ll_allow(ruleset, dir, read_exec);
                }
                dir = strtok_r(NULL, ":", &save);
            }
            free(copy);
        } else if (strncmp(entry, "FREYA_STD=", 10) == 0 &&
                   entry[10] == '/') {
            ll_allow(ruleset, entry + 10, read_exec);
        } else if (strncmp(entry, "FREYA_PACKAGES=", 15) == 0 &&
                   entry[15] == '/') {
            /* The FreyaPackages store: code generation reads
               installed dependency modules from it. */
            ll_allow(ruleset, entry + 15, read_exec);
        }
    }
    for (i = 0; i < item->effective_argv.count; i++) {
        const char *token = item->effective_argv.items[i];
        if (strncmp(token, "--sysroot=", 10) == 0 &&
            token[10] == '/') {
            ll_allow(ruleset, token + 10, read_exec);
        }
    }
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0) {
        syscall(SYS_landlock_restrict_self, ruleset, 0);
    }
    close(ruleset);
}

#else

void freya_sandbox_confine(const FreyaBatchItem *item) {
    (void)item;
}

#endif
