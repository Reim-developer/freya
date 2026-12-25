#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "build/declared_internal.h"
#include "build/native_internal.h"
#include "build/remote_internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <process.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

/* The batch process primitive of the native executor host:
   one batch of explicit argv processes run in parallel,
   each log captured to its declared path, the rest of the
   batch terminated on the first failure. The executor
   decides what runs and in what order; this file only runs
   the batch it is handed, with exactly the environment the
   batch declares or the inherited environment plus its
   declared overrides. A hermetic item additionally runs
   inside its staging sandbox (native_sandbox.c): declared
   inputs staged, argv and environment rewritten, declared
   outputs collected, everything else discarded. */

/* ---- Batch process primitive ---- */

typedef FreyaBatchItem BatchItem;

static int hex_digit_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Decodes one manifest-escaped field with the same
   validation as the daemon state codec: a valid nonzero
   hex escape decodes, anything else stays literal. The old
   strtol decode turned "%zz" into a NUL byte inserted into
   the field, truncating it for every later C consumer, and
   "%2g" into byte 0x02. Preserving an invalid escape
   literally is the safe fallback for the only caller,
   parse_batch below, whose fields become paths, argv, and
   environment entries with no error channel of their own;
   a corrupt spec then names a wrong path visibly instead
   of silently truncating one. "%00" stays literal for the
   same reason: a decoded NUL would truncate. */
static char *unescape_field(const char *field) {
    FreyaNativeText result;
    const char *at;
    memset(&result, 0, sizeof result);
    for (at = field; *at != '\0'; at++) {
        if (at[0] == '%' && at[1] != '\0' && at[2] != '\0') {
            int high = hex_digit_value(at[1]);
            int low = hex_digit_value(at[2]);
            if (high >= 0 && low >= 0 && high * 16 + low != 0) {
                char one = (char)(high * 16 + low);
                freya_native_text_putn(&result, &one, 1);
                at += 2;
                continue;
            }
        }
        freya_native_text_putn(&result, at, 1);
    }
    if (result.data == NULL) return freya_native_copy_string("");
    return result.data;
}

/* Spec lines, tab-separated with the manifest escaping:
   id, cwd, log path, env mode ("inherit" or "declared"),
   env count, env entries, sandbox mode ("hermetic" or
   "open"), project root, output directory, input count,
   declared inputs, output count, declared outputs, argv
   count, argv tokens. */
static BatchItem *parse_batch(const char *spec, size_t *count_out) {
    BatchItem *items = NULL;
    size_t count = 0;
    size_t capacity = 0;
    const char *cursor = spec;
    while (*cursor != '\0') {
        const char *line_end = strchr(cursor, '\n');
        size_t line_length =
            line_end == NULL ? strlen(cursor)
                             : (size_t)(line_end - cursor);
        char *line =
            freya_declared_copy_range(cursor, line_length);
        FreyaBuildStringList fields;
        char *at;
        BatchItem *item;
        size_t env_count;
        size_t f;
        if (line == NULL) freya_declared_oom();
        memset(&fields, 0, sizeof fields);
        at = line;
        for (;;) {
            char *tab = strchr(at, '\t');
            char *field;
            if (tab != NULL) *tab = '\0';
            field = unescape_field(at);
            freya_declared_list_add_or_oom(&fields, field);
            free(field);
            if (tab == NULL) break;
            at = tab + 1;
        }
        free(line);
        if (fields.count >= 5) {
            if (count == capacity) {
                capacity = capacity == 0 ? 8 : capacity * 2;
                items = (BatchItem *)realloc(
                    items, capacity * sizeof *items);
                if (items == NULL) freya_declared_oom();
            }
            item = &items[count++];
            memset(item, 0, sizeof *item);
            item->id = freya_native_copy_string(fields.items[0]);
            item->cwd = freya_native_copy_string(fields.items[1]);
            item->log_path = freya_native_copy_string(fields.items[2]);
            item->declared_env =
                strcmp(fields.items[3], "declared") == 0;
            env_count =
                (size_t)strtol(fields.items[4], NULL, 10);
            item->status = 125;
            for (f = 0; f < env_count &&
                        5 + f < fields.count;
                 f++) {
                freya_declared_list_add_or_oom(
                    &item->env, fields.items[5 + f]);
            }
            f = 5 + env_count;
            if (f + 3 < fields.count) {
                size_t input_count;
                size_t output_count;
                size_t argv_count;
                size_t m;
                item->hermetic =
                    strcmp(fields.items[f], "hermetic") == 0;
                item->root =
                    freya_native_copy_string(fields.items[f + 1]);
                item->out_dir =
                    freya_native_copy_string(fields.items[f + 2]);
                input_count = (size_t)strtol(
                    fields.items[f + 3], NULL, 10);
                f += 4;
                for (m = 0; m < input_count &&
                            f < fields.count;
                     m++, f++) {
                    freya_declared_list_add_or_oom(
                        &item->inputs, fields.items[f]);
                }
                output_count = f < fields.count
                                   ? (size_t)strtol(
                                         fields.items[f],
                                         NULL, 10)
                                   : 0;
                f++;
                for (m = 0; m < output_count &&
                            f < fields.count;
                     m++, f++) {
                    freya_declared_list_add_or_oom(
                        &item->outputs, fields.items[f]);
                }
                argv_count = f < fields.count
                                 ? (size_t)strtol(
                                       fields.items[f],
                                       NULL, 10)
                                 : 0;
                f++;
                for (m = 0; m < argv_count &&
                            f < fields.count;
                     m++, f++) {
                    freya_declared_list_add_or_oom(
                        &item->argv, fields.items[f]);
                }
            }
        }
        freya_declared_list_free(&fields);
        cursor = line_end == NULL ? cursor + line_length
                                  : line_end + 1;
    }
    *count_out = count;
    return items;
}

static void free_batch(BatchItem *items, size_t count) {
    size_t i;
    for (i = 0; i < count; i++) {
        free(items[i].id);
        free(items[i].cwd);
        free(items[i].log_path);
        free(items[i].root);
        free(items[i].out_dir);
        freya_declared_list_free(&items[i].env);
        freya_declared_list_free(&items[i].argv);
        freya_declared_list_free(&items[i].inputs);
        freya_declared_list_free(&items[i].outputs);
        freya_sandbox_item_clear(&items[i]);
    }
    free(items);
}

#if !defined(_WIN32)
static void run_batch_posix(BatchItem *items, size_t count) {
    pid_t *pids = (pid_t *)calloc(count == 0 ? 1 : count,
                                  sizeof *pids);
    size_t remaining = 0;
    size_t i;
    int failed = 0;
    if (pids == NULL) freya_declared_oom();
    for (i = 0; i < count; i++) {
        int log_fd;
        pid_t pid;
        const char *cwd = items[i].cwd;
        FreyaBuildStringList *argv_list = &items[i].argv;
        FreyaBuildStringList *env_list = &items[i].env;
        if (items[i].remote_done) continue;
        if (items[i].hermetic && !items[i].external_sandbox &&
            !freya_sandbox_prepare(&items[i])) {
            items[i].status = 126;
            continue;
        }
        if (items[i].hermetic) {
            cwd = items[i].effective_cwd;
            argv_list = &items[i].effective_argv;
            env_list = &items[i].effective_env;
        }
        freya_build_make_parent_directories(items[i].log_path);
        log_fd = open(items[i].log_path,
                      O_WRONLY | O_CREAT | O_TRUNC, 0666);
        if (log_fd < 0) {
            items[i].status = 126;
            continue;
        }
        pid = fork();
        if (pid < 0) {
            close(log_fd);
            items[i].status = 126;
            continue;
        }
        if (pid == 0) {
            int null_fd = open("/dev/null", O_RDONLY);
            char **argv = (char **)calloc(
                argv_list->count + 1, sizeof *argv);
            size_t m;
            if (chdir(cwd) != 0) _exit(126);
            if (items[i].hermetic) {
                freya_sandbox_confine(&items[i]);
            }
            if (null_fd >= 0) {
                dup2(null_fd, STDIN_FILENO);
            }
            dup2(log_fd, STDOUT_FILENO);
            dup2(log_fd, STDERR_FILENO);
            for (m = 0; m < argv_list->count; m++) {
                argv[m] = argv_list->items[m];
            }
            argv[argv_list->count] = NULL;
            if (items[i].declared_env) {
                /* Exactly the declared environment, plus
                   nothing the host happens to carry. */
                char **envp = (char **)calloc(
                    env_list->count + 1, sizeof *envp);
                for (m = 0; m < env_list->count; m++) {
                    envp[m] = env_list->items[m];
                }
                envp[env_list->count] = NULL;
                execve(argv[0], argv, envp);
                /* A bare program name still resolves
                   through the host PATH for the search;
                   the child environment stays declared. */
                if (strchr(argv[0], '/') == NULL) {
                    const char *path = getenv("PATH");
                    if (path != NULL) {
                        char *copy = freya_native_copy_string(path);
                        char *save = NULL;
                        char *dir =
                            strtok_r(copy, ":", &save);
                        while (dir != NULL) {
                            char *candidate =
                                freya_native_join_path(dir[0] == '\0' ? "."
                                                         : dir,
                                          argv[0]);
                            execve(candidate, argv, envp);
                            free(candidate);
                            dir = strtok_r(NULL, ":", &save);
                        }
                        free(copy);
                    }
                }
            } else {
                size_t m;
                for (m = 0; m < env_list->count; m++) {
                    char *entry = env_list->items[m];
                    char *equals = strchr(entry, '=');
                    if (equals != NULL) {
                        *equals = '\0';
                        setenv(entry, equals + 1, 1);
                        *equals = '=';
                    }
                }
                execvp(argv[0], argv);
            }
            _exit(127);
        }
        close(log_fd);
        pids[i] = pid;
        remaining++;
    }
    while (remaining > 0) {
        int status;
        pid_t pid = waitpid(-1, &status, 0);
        if (pid < 0) {
            if (errno == EINTR) continue;
            break;
        }
        for (i = 0; i < count; i++) {
            if (pids[i] == pid) {
                items[i].status =
                    WIFEXITED(status) ? WEXITSTATUS(status)
                                      : 128;
                pids[i] = 0;
                remaining--;
                if (items[i].status != 0 && !failed) {
                    size_t m;
                    failed = 1;
                    /* Fail fast: terminate the rest of the
                       batch rather than building on a
                       failure. */
                    for (m = 0; m < count; m++) {
                        if (pids[m] > 0) {
                            kill(pids[m], SIGTERM);
                        }
                    }
                }
                break;
            }
        }
    }
    for (i = 0; i < count; i++) {
        if (!items[i].hermetic || items[i].remote_done ||
            items[i].external_sandbox) {
            continue;
        }
        if (items[i].status == 0) {
            if (!freya_sandbox_collect(&items[i])) {
                items[i].status = 1;
            }
        } else {
            freya_sandbox_discard(&items[i]);
        }
    }
    free(pids);
}
#else
static char *quote_windows_arg(const char *arg) {
    FreyaNativeText result;
    const char *at;
    int needs_quotes = arg[0] == '\0';
    memset(&result, 0, sizeof result);
    for (at = arg; *at != '\0'; at++) {
        if (*at == ' ' || *at == '\t' || *at == '"') {
            needs_quotes = 1;
        }
    }
    if (!needs_quotes) return freya_native_copy_string(arg);
    freya_native_text_puts(&result, "\"");
    for (at = arg; *at != '\0'; at++) {
        if (*at == '"') {
            freya_native_text_puts(&result, "\\\"");
        } else if (*at == '\\') {
            const char *run = at;
            size_t backslashes = 0;
            size_t m;
            while (*run == '\\') {
                backslashes++;
                run++;
            }
            if (*run == '"' || *run == '\0') {
                for (m = 0; m < backslashes * 2; m++) {
                    freya_native_text_puts(&result, "\\");
                }
            } else {
                for (m = 0; m < backslashes; m++) {
                    freya_native_text_puts(&result, "\\");
                }
            }
            at = run - 1;
        } else {
            freya_native_text_putn(&result, at, 1);
        }
    }
    freya_native_text_puts(&result, "\"");
    return result.data == NULL ? freya_native_copy_string("\"\"")
                               : result.data;
}

static void run_batch_windows(BatchItem *items, size_t count) {
    HANDLE *processes = (HANDLE *)calloc(
        count == 0 ? 1 : count, sizeof *processes);
    size_t remaining = 0;
    size_t i;
    int failed = 0;
    if (processes == NULL) freya_declared_oom();
    for (i = 0; i < count; i++) {
        SECURITY_ATTRIBUTES security;
        HANDLE log_handle;
        STARTUPINFOA startup;
        PROCESS_INFORMATION process;
        FreyaNativeText command;
        char *environment = NULL;
        size_t m;
        const char *cwd = items[i].cwd;
        FreyaBuildStringList *argv_list = &items[i].argv;
        FreyaBuildStringList *env_list = &items[i].env;
        if (items[i].remote_done) continue;
        if (items[i].hermetic && !items[i].external_sandbox &&
            !freya_sandbox_prepare(&items[i])) {
            items[i].status = 126;
            continue;
        }
        if (items[i].hermetic) {
            cwd = items[i].effective_cwd;
            argv_list = &items[i].effective_argv;
            env_list = &items[i].effective_env;
        }
        freya_build_make_parent_directories(items[i].log_path);
        memset(&security, 0, sizeof security);
        security.nLength = sizeof security;
        security.bInheritHandle = TRUE;
        log_handle = CreateFileA(
            items[i].log_path, GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE, &security,
            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (log_handle == INVALID_HANDLE_VALUE) {
            items[i].status = 126;
            continue;
        }
        memset(&command, 0, sizeof command);
        for (m = 0; m < argv_list->count; m++) {
            char *quoted =
                quote_windows_arg(argv_list->items[m]);
            if (m > 0) freya_native_text_puts(&command, " ");
            freya_native_text_puts(&command, quoted);
            free(quoted);
        }
        if (items[i].declared_env) {
            FreyaNativeText block;
            memset(&block, 0, sizeof block);
            for (m = 0; m < env_list->count; m++) {
                freya_native_text_putn(&block, env_list->items[m],
                          strlen(env_list->items[m]) + 1);
            }
            freya_native_text_putn(&block, "", 1);
            environment = block.data;
        } else if (env_list->count > 0) {
            /* Inherit plus overrides: rebuild the block. */
            char *parent = GetEnvironmentStringsA();
            FreyaNativeText block;
            memset(&block, 0, sizeof block);
            if (parent != NULL) {
                const char *at = parent;
                while (*at != '\0') {
                    size_t length = strlen(at);
                    const char *equals = strchr(at, '=');
                    int overridden = 0;
                    if (equals != NULL && equals != at) {
                        for (m = 0; m < env_list->count;
                             m++) {
                            const char *entry =
                                env_list->items[m];
                            const char *entry_equals =
                                strchr(entry, '=');
                            if (entry_equals != NULL &&
                                (size_t)(entry_equals - entry) ==
                                    (size_t)(equals - at) &&
                                _strnicmp(entry, at,
                                          (size_t)(equals -
                                                   at)) == 0) {
                                overridden = 1;
                            }
                        }
                    }
                    if (!overridden) {
                        freya_native_text_putn(&block, at, length + 1);
                    }
                    at += length + 1;
                }
                FreeEnvironmentStringsA(parent);
            }
            for (m = 0; m < env_list->count; m++) {
                freya_native_text_putn(&block, env_list->items[m],
                          strlen(env_list->items[m]) + 1);
            }
            freya_native_text_putn(&block, "", 1);
            environment = block.data;
        }
        memset(&startup, 0, sizeof startup);
        startup.cb = sizeof startup;
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        startup.hStdOutput = log_handle;
        startup.hStdError = log_handle;
        memset(&process, 0, sizeof process);
        if (!CreateProcessA(
                NULL, command.data, NULL, NULL, TRUE, 0,
                environment, cwd, &startup,
                &process)) {
            items[i].status = 127;
            CloseHandle(log_handle);
            free(command.data);
            free(environment);
            continue;
        }
        CloseHandle(process.hThread);
        CloseHandle(log_handle);
        free(command.data);
        free(environment);
        processes[i] = process.hProcess;
        remaining++;
    }
    while (remaining > 0) {
        HANDLE handles[MAXIMUM_WAIT_OBJECTS];
        size_t indexes[MAXIMUM_WAIT_OBJECTS];
        size_t handle_count = 0;
        DWORD waited;
        for (i = 0; i < count &&
                    handle_count < MAXIMUM_WAIT_OBJECTS;
             i++) {
            if (processes[i] != NULL) {
                handles[handle_count] = processes[i];
                indexes[handle_count] = i;
                handle_count++;
            }
        }
        if (handle_count == 0) break;
        waited = WaitForMultipleObjects(
            (DWORD)handle_count, handles, FALSE, INFINITE);
        if (waited >= WAIT_OBJECT_0 &&
            waited < WAIT_OBJECT_0 + handle_count) {
            size_t at = indexes[waited - WAIT_OBJECT_0];
            DWORD code = 128;
            GetExitCodeProcess(processes[at], &code);
            items[at].status = (int)code;
            CloseHandle(processes[at]);
            processes[at] = NULL;
            remaining--;
            if (items[at].status != 0 && !failed) {
                failed = 1;
                for (i = 0; i < count; i++) {
                    if (processes[i] != NULL) {
                        TerminateProcess(processes[i], 125);
                    }
                }
            }
        } else {
            break;
        }
    }
    for (i = 0; i < count; i++) {
        if (!items[i].hermetic || items[i].remote_done ||
            items[i].external_sandbox) {
            continue;
        }
        if (items[i].status == 0) {
            if (!freya_sandbox_collect(&items[i])) {
                items[i].status = 1;
            }
        } else {
            freya_sandbox_discard(&items[i]);
        }
    }
    free(processes);
}
#endif

int freya_native_run_one(FreyaBatchItem *item) {
#if defined(_WIN32)
    run_batch_windows(item, 1);
#else
    run_batch_posix(item, 1);
#endif
    return item->status;
}

int freya_native_host_run_batch(void *userdata, const FreyaValue *args,
                          size_t argc, FreyaValue *result,
                          char *error, size_t error_capacity) {
    size_t count = 0;
    BatchItem *items;
    FreyaNativeText output;
    size_t i;
    (void)userdata;
    (void)argc;
    (void)error;
    (void)error_capacity;
    items = parse_batch(freya_native_arg_string(args, 0), &count);
    if (freya_remote_exec_configured()) {
        /* Dispatch to the declared worker first, one
           action at a time; whatever it does not run
           (ineligible, refused, unreachable) runs in
           the local batch below. A remote failure
           cancels the rest of the batch, as a local
           failure terminates it. */
        for (i = 0; i < count; i++) {
            if (!freya_remote_exec_try(&items[i])) continue;
            items[i].remote_done = 1;
            if (items[i].status != 0) {
                size_t m;
                for (m = i + 1; m < count; m++) {
                    items[m].status = 125;
                    items[m].remote_done = 1;
                }
                break;
            }
        }
    }
#if defined(_WIN32)
    run_batch_windows(items, count);
#else
    run_batch_posix(items, count);
#endif
    memset(&output, 0, sizeof output);
    for (i = 0; i < count; i++) {
        char number[32];
        freya_native_manifest_field(&output, items[i].id, 1);
        snprintf(number, sizeof number, "%d", items[i].status);
        freya_native_manifest_field(&output, number, 0);
        freya_native_manifest_line_end(&output);
    }
    free_batch(items, count);
    *result = freya_value_string(
        output.data == NULL ? "" : output.data, output.length);
    free(output.data);
    return 0;
}

