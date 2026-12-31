#include "checker/internal.h"

/* Call argument resolution: named arguments, literal defaults, and
   variadic packing for named functions and implement methods.
 *
 * Normalization rewrites a checked call into positional form:
 * expr->args becomes the fixed arguments in parameter order (named
 * arguments moved to their parameter, omitted defaults inserted as
 * literal clones) followed by the variadic elements, with
 * pack_variadic/variadic_count telling the compiler to pack the
 * trailing elements into one array argument. Evaluation order is
 * therefore parameter order, regardless of the order named
 * arguments were written in. */

static FreyaType *expected_param_type(FreyaChecker *checker,
                                      const FreyaParam *param,
                                      const FreyaVec *type_params,
                                      const FreyaVec *type_args) {
    if (type_params != NULL && type_args != NULL &&
        type_params->count > 0) {
        if (type_args->count == type_params->count) {
            return freya_checker_substitute_type(
                checker, param->type, type_params, type_args);
        }
        /* The call site already reported the wrong number
           of type arguments; expecting the unsubstituted
           parameter type would leak its parameter names
           into a second, false mismatch. */
        return freya_checker_error_type(checker,
                                        param->type->span);
    }
    return param->type;
}

static void check_one_arg(FreyaChecker *checker, FreyaExpr *arg,
                          FreyaType *expected, int allow_callback,
                          const FreyaParam *param) {
    FreyaType *actual;
    if (param != NULL && param->is_reference) {
        freya_checker_reference_kind_allowed(
            checker, expected, arg->span, "a reference parameter");
        freya_checker_check_reference_expr(
            checker, arg, expected, 0,
            "an argument to a reference parameter");
        return;
    }
    actual = freya_checker_check_expr(checker, arg, expected);
    if (allow_callback) {
        freya_checker_expect_extern_arg(checker, arg->span, expected,
                                        actual);
    } else {
        freya_checker_expect_type(checker, arg->span, expected, actual,
                                  "argument type mismatch");
    }
}

/* Diags once when any argument is named. For callees without
   parameter names: builtins, function values, core methods, and
   enum variants. */
void freya_checker_reject_named_args(FreyaChecker *checker,
                                     FreyaExpr *expr, const char *what) {
    size_t i;
    for (i = 0; i < expr->arg_names.count; i++) {
        const char *name =
            *(const char **)freya_vec_get(&expr->arg_names, i);
        if (name != NULL) {
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_ARG_NAMED,
                "named argument '%s' is not supported for %s; pass "
                "arguments positionally",
                name, what);
            return;
        }
    }
}

void freya_checker_normalize_args(FreyaChecker *checker, FreyaExpr *expr,
                                  const FreyaVec *params, size_t offset,
                                  const FreyaVec *type_params,
                                  const FreyaVec *type_args,
                                  const char *callee_kind,
                                  const char *callee_name,
                                  int allow_callback) {
    size_t total = params->count - offset;
    const FreyaParam *last = total == 0
                                 ? NULL
                                 : (const FreyaParam *)freya_vec_get(
                                       params, params->count - 1);
    int variadic = last != NULL && last->is_variadic;
    size_t fixed = variadic ? total - 1 : total;
    FreyaExpr **slots = (FreyaExpr **)freya_arena_alloc(
        checker->arena, (fixed == 0 ? 1 : fixed) * sizeof *slots);
    FreyaVec variadic_args;
    size_t positional = 0;
    int seen_named = 0;
    int too_many_reported = 0;
    size_t i;
    freya_vec_init(&variadic_args, sizeof(FreyaExpr *));
    /* slots is arena memory, which is zero-initialized: every
       slot starts NULL. */
    for (i = 0; i < expr->args.count; i++) {
        FreyaExpr *arg = *(FreyaExpr **)freya_vec_get(&expr->args, i);
        const char *name = i < expr->arg_names.count
                               ? *(const char **)freya_vec_get(
                                     &expr->arg_names, i)
                               : NULL;
        if (name != NULL) {
            size_t j;
            int placed = 0;
            seen_named = 1;
            if (variadic && strcmp(name, last->name) == 0) {
                freya_checker_diag(
                    checker, arg->span, FREYA_DIAG_ARG_NAMED,
                    "variadic parameter '%s' of %s '%s' cannot be "
                    "passed by name; pass its elements positionally",
                    name, callee_kind, callee_name);
                freya_checker_check_expr(checker, arg, NULL);
                continue;
            }
            for (j = 0; j < fixed; j++) {
                const FreyaParam *param = (const FreyaParam *)freya_vec_get(
                    params, offset + j);
                if (strcmp(param->name, name) != 0) {
                    continue;
                }
                if (slots[j] != NULL) {
                    freya_checker_diag(
                        checker, arg->span, FREYA_DIAG_NAME_DUPLICATE,
                        "argument '%s' of %s '%s' is passed twice",
                        name, callee_kind, callee_name);
                    freya_checker_check_expr(checker, arg, NULL);
                } else {
                    slots[j] = arg;
                }
                placed = 1;
                break;
            }
            if (!placed) {
                freya_checker_diag(
                    checker, arg->span, FREYA_DIAG_ARG_NAMED,
                    "unknown argument name '%s' for %s '%s'", name,
                    callee_kind, callee_name);
                freya_checker_check_expr(checker, arg, NULL);
            }
            continue;
        }
        if (seen_named) {
            freya_checker_diag(
                checker, arg->span, FREYA_DIAG_ARG_NAMED,
                "positional argument follows a named argument in "
                "call to %s '%s'; named arguments must come last",
                callee_kind, callee_name);
        }
        if (positional < fixed) {
            if (slots[positional] != NULL) {
                const FreyaParam *param = (const FreyaParam *)freya_vec_get(
                    params, offset + positional);
                freya_checker_diag(
                    checker, arg->span, FREYA_DIAG_NAME_DUPLICATE,
                    "argument '%s' of %s '%s' is passed twice",
                    param->name, callee_kind, callee_name);
                freya_checker_check_expr(checker, arg, NULL);
            } else {
                slots[positional] = arg;
            }
            positional++;
        } else if (variadic) {
            FREYA_VEC_PUSH(checker->arena, &variadic_args, FreyaExpr *,
                           arg);
        } else {
            if (!too_many_reported) {
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_ARG_COUNT,
                    "%s '%s' expects %zu argument(s), found %zu",
                    callee_kind, callee_name, fixed, expr->args.count);
                too_many_reported = 1;
            }
            freya_checker_check_expr(checker, arg, NULL);
        }
    }
    for (i = 0; i < fixed; i++) {
        const FreyaParam *param =
            (const FreyaParam *)freya_vec_get(params, offset + i);
        if (slots[i] == NULL) {
            if (param->default_value != NULL) {
                /* Insert a clone of the literal default; the
                   declaration node itself is never compiled. */
                FreyaExpr *clone = (FreyaExpr *)freya_arena_alloc(
                    checker->arena, sizeof *clone);
                *clone = *param->default_value;
                clone->type = NULL;
                slots[i] = clone;
            } else {
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_ARG_COUNT,
                    "missing argument for parameter '%s' of %s '%s'",
                    param->name, callee_kind, callee_name);
                continue;
            }
        }
        check_one_arg(checker, slots[i],
                      expected_param_type(checker, param, type_params,
                                          type_args),
                      allow_callback, param);
    }
    if (variadic) {
        FreyaType *elem = expected_param_type(checker, last, type_params,
                                              type_args);
        for (i = 0; i < variadic_args.count; i++) {
            check_one_arg(
                checker,
                *(FreyaExpr **)freya_vec_get(&variadic_args, i), elem,
                0, NULL);
        }
    }
    expr->args.count = 0;
    expr->arg_names.count = 0;
    for (i = 0; i < fixed; i++) {
        if (slots[i] != NULL) {
            FREYA_VEC_PUSH(checker->arena, &expr->args, FreyaExpr *,
                           slots[i]);
        }
    }
    for (i = 0; i < variadic_args.count; i++) {
        FREYA_VEC_PUSH(checker->arena, &expr->args, FreyaExpr *,
                       *(FreyaExpr **)freya_vec_get(&variadic_args, i));
    }
    expr->pack_variadic = variadic;
    expr->variadic_count = variadic_args.count;
}

/* Native primitives: builtin::name(args) inside standard
   library modules, resolved by the loader into a call with
   module_alias "builtin". Only the language builtins in
   the table with no public replacement are callable from user
   programs; the rest are hidden behind std::<module> wrappers and
   callable only from standard library modules. Signatures are
   fixed; file errors are Result values, never runtime errors.
   exit diverges: its type is the expected type when one is
   known, void otherwise. */
/* Widest std signature: https::request carries its whole
   explicit policy (method, URL, headers, body, redirect and
   downgrade policy, CA bundle, proxy and credentials, env
   opt-in, timeouts, HTTP version, content encoding, client
   certificate, cookie jar, NTLM opt-in) as positional
   arguments; the
   typed surface in std/https.typed.frey gives them names
   and defaults. */
#define FREYA_STD_MAX_PARAMS 21

typedef struct {
    const char *name;
    FreyaStdFn id;
    size_t argc;
    FreyaTypeKind params[FREYA_STD_MAX_PARAMS];
    unsigned any_mask; /* bit i: parameter i accepts any type */
    /* Public replacement for a hidden primitive: the std::<module>
       to import and the call to write, with the conventional
       alias. Both NULL for the closed list of language builtins
       that stay plain builtins (exit, args, env, thread_spawn)
       and for the channel primitive behind
       NEW Channel OF T(capacity: value). */
    const char *public_module;
    const char *public_call;
} StdSignature;

static const StdSignature STD_SIGNATURES[] = {
    {"read_file", FREYA_STD_READ_FILE, 1, {FREYA_TYPE_STRING, 0, 0}, 0, "fs", "fs::read"},
    {"write_file", FREYA_STD_WRITE_FILE, 2,
     {FREYA_TYPE_STRING, FREYA_TYPE_STRING, 0}, 0, "fs", "fs::write"},
    {"read_line", FREYA_STD_READ_LINE, 0, {0, 0, 0}, 0, "io", "io::read_line"},
    {"args", FREYA_STD_ARGS, 0, {0, 0, 0}, 0, NULL, NULL},
    {"env", FREYA_STD_ENV, 1, {FREYA_TYPE_STRING, 0, 0}, 0, NULL, NULL},
    {"time_now", FREYA_STD_TIME_NOW, 0, {0, 0, 0}, 0, "time", "time::now"},
    {"sleep_ms", FREYA_STD_SLEEP_MS, 1, {FREYA_TYPE_INTEGER, 0, 0}, 0, "time", "time::sleep_ms"},
    {"random_seed", FREYA_STD_RANDOM_SEED, 1, {FREYA_TYPE_INTEGER, 0, 0}, 0, "random", "random::seed"},
    {"random_integer", FREYA_STD_RANDOM_INTEGER, 2,
     {FREYA_TYPE_INTEGER, FREYA_TYPE_INTEGER, 0}, 0, "random", "random::integer"},
    {"exit", FREYA_STD_EXIT, 1, {FREYA_TYPE_INTEGER, 0, 0}, 0, NULL, NULL},
    {"string_from_bytes", FREYA_STD_STRING_FROM_BYTES, 1,
     {FREYA_TYPE_ARRAY, 0, 0}, 0, "strings", "strings::from_bytes"},
    {"json_parse", FREYA_STD_JSON_PARSE, 1, {FREYA_TYPE_STRING, 0, 0}, 0, "json", "json::parse"},
    {"json_stringify", FREYA_STD_JSON_STRINGIFY, 1,
     {FREYA_TYPE_ENUM, 0, 0}, 0, "json", "json::stringify"},
    {"read_text_file", FREYA_STD_READ_TEXT_FILE, 1,
     {FREYA_TYPE_STRING, 0, 0}, 0, "fs", "fs::read_text"},
    {"write_text_file", FREYA_STD_WRITE_TEXT_FILE, 2,
     {FREYA_TYPE_STRING, FREYA_TYPE_STRING, 0}, 0, "fs", "fs::write_text"},
    {"reflect_type_names", FREYA_STD_REFLECT_TYPE_NAMES, 0,
     {0, 0, 0}, 0, "reflect", "reflect::type_names"},
    {"reflect_type_info", FREYA_STD_REFLECT_TYPE_INFO, 1,
     {FREYA_TYPE_STRING, 0, 0}, 0, "reflect", "reflect::type_info"},
    {"reflect_type_name", FREYA_STD_REFLECT_TYPE_NAME, 1,
     {0, 0, 0}, 1, "reflect", "reflect::type_name OF T"},
    {"reflect_get_field", FREYA_STD_REFLECT_GET_FIELD, 2,
     {0, FREYA_TYPE_STRING, 0}, 1, "reflect", "reflect::get_field OF T"},
    {"reflect_call_dynamic", FREYA_STD_REFLECT_CALL_DYNAMIC, 3,
     {0, FREYA_TYPE_STRING, FREYA_TYPE_ARRAY}, 1, "reflect", "reflect::call_dynamic OF T"},
    {"reflect_to_json", FREYA_STD_REFLECT_TO_JSON, 1, {0, 0, 0}, 1, "reflect", "reflect::to_json OF T"},
    {"reflect_from_json", FREYA_STD_REFLECT_FROM_JSON, 1,
     {FREYA_TYPE_ENUM, 0, 0}, 0, "reflect", "reflect::from_json OF T"},
    {"asynchronous_sleep", FREYA_STD_ASYNC_SLEEP, 1, {FREYA_TYPE_INTEGER, 0, 0}, 0, "asynchronous", "asynchronous::sleep"},
    {"asynchronous_yield", FREYA_STD_ASYNC_YIELD, 0, {0, 0, 0}, 0, "asynchronous", "asynchronous::yield_now"},
    {"asynchronous_spawn_task", FREYA_STD_ASYNC_SPAWN_TASK, 1, {0, 0, 0}, 1, "asynchronous", "asynchronous::spawn_task"},
    {"asynchronous_block_on_task", FREYA_STD_ASYNC_BLOCK_ON_TASK, 1, {0, 0, 0}, 1, "asynchronous", "asynchronous::block_on_task"},
    {"asynchronous_detach_task", FREYA_STD_ASYNC_DETACH_TASK, 1, {0, 0, 0}, 1, "asynchronous", "asynchronous::detach_task"},
    {"asynchronous_detach_group", FREYA_STD_ASYNC_DETACH_GROUP, 1, {0, 0, 0}, 1, "asynchronous", "asynchronous::detach_group"},
    {"asynchronous_task_group_new", FREYA_STD_ASYNC_TASK_GROUP_NEW, 0, {0, 0, 0}, 0, "asynchronous", "asynchronous::TaskGroup"},
    {"asynchronous_task_group_spawn", FREYA_STD_ASYNC_TASK_GROUP_SPAWN, 2,
     {FREYA_TYPE_INTEGER, 0, 0}, 2, "asynchronous", "asynchronous::TaskGroup::spawn"},
    {"asynchronous_task_group_join", FREYA_STD_ASYNC_TASK_GROUP_JOIN, 1,
     {FREYA_TYPE_INTEGER, 0, 0}, 0, "asynchronous", "asynchronous::TaskGroup::join"},
    {"channel", FREYA_STD_CHANNEL, 1, {FREYA_TYPE_INTEGER, 0, 0}, 0, NULL, NULL},
    {"channel_unbounded", FREYA_STD_CHANNEL_UNBOUNDED, 0, {0, 0, 0}, 0, NULL, NULL},
    {"thread_spawn", FREYA_STD_THREAD_SPAWN, 1, {0, 0, 0}, 1, NULL, NULL},
    {"asynchronous_recv", FREYA_STD_ASYNC_RECV, 1, {0, 0, 0}, 1, "asynchronous", "asynchronous::recv OF T"},
    {"asynchronous_read_file", FREYA_STD_ASYNC_READ_FILE, 1,
     {FREYA_TYPE_STRING, 0, 0}, 0, "fs", "fs::read_asynchronous"},
    {"asynchronous_send", FREYA_STD_ASYNC_SEND, 2, {0, 0, 0}, 3, "asynchronous", "asynchronous::send OF T"},
    {"asynchronous_write_file", FREYA_STD_ASYNC_WRITE_FILE, 2,
     {FREYA_TYPE_STRING, FREYA_TYPE_STRING, 0}, 0, "fs", "fs::write_asynchronous"},
    {"ffi_null", FREYA_STD_FFI_NULL, 0, {0, 0, 0}, 0, "ffi", "ffi::null"},
    {"ffi_alloc", FREYA_STD_FFI_ALLOC, 1, {FREYA_TYPE_INTEGER, 0, 0}, 0, "ffi", "ffi::alloc"},
    {"ffi_free", FREYA_STD_FFI_FREE, 1, {FREYA_TYPE_PTR, 0, 0}, 0, "ffi", "ffi::free"},
    {"ffi_pointer_add", FREYA_STD_FFI_PTR_ADD, 2,
     {FREYA_TYPE_PTR, FREYA_TYPE_INTEGER, 0}, 0, "ffi", "ffi::pointer_add"},
    {"ffi_read_integer", FREYA_STD_FFI_READ_INTEGER, 1, {FREYA_TYPE_PTR, 0, 0}, 0, "ffi", "ffi::read_integer"},
    {"ffi_write_integer", FREYA_STD_FFI_WRITE_INTEGER, 2,
     {FREYA_TYPE_PTR, FREYA_TYPE_INTEGER, 0}, 0, "ffi", "ffi::write_integer"},
    {"ffi_read_float", FREYA_STD_FFI_READ_FLOAT, 1,
     {FREYA_TYPE_PTR, 0, 0}, 0, "ffi", "ffi::read_float"},
    {"ffi_write_float", FREYA_STD_FFI_WRITE_FLOAT, 2,
     {FREYA_TYPE_PTR, FREYA_TYPE_FLOAT, 0}, 0, "ffi", "ffi::write_float"},
    {"ffi_read_byte", FREYA_STD_FFI_READ_BYTE, 1,
     {FREYA_TYPE_PTR, 0, 0}, 0, "ffi", "ffi::read_byte"},
    {"ffi_write_byte", FREYA_STD_FFI_WRITE_BYTE, 2,
     {FREYA_TYPE_PTR, FREYA_TYPE_INTEGER, 0}, 0, "ffi", "ffi::write_byte"},
    {"ffi_is_null", FREYA_STD_FFI_IS_NULL, 1, {FREYA_TYPE_PTR, 0, 0}, 0, "ffi", "ffi::is_null"},
    {"ffi_callback", FREYA_STD_FFI_CALLBACK, 1, {0, 0, 0}, 1, "ffi", "ffi::callback OF F"},
    {"fs_exists", FREYA_STD_FS_EXISTS, 1, {FREYA_TYPE_STRING, 0, 0}, 0, "fs", "fs::exists"},
    {"fs_remove", FREYA_STD_FS_REMOVE, 1, {FREYA_TYPE_STRING, 0, 0}, 0, "fs", "fs::remove"},
    {"fs_mkdir", FREYA_STD_FS_MKDIR, 1, {FREYA_TYPE_STRING, 0, 0}, 0, "fs", "fs::mkdir"},
    {"fs_read_dir", FREYA_STD_FS_READ_DIR, 1, {FREYA_TYPE_STRING, 0, 0}, 0, "fs", "fs::read_dir"},
    {"env_set", FREYA_STD_ENV_SET, 2,
     {FREYA_TYPE_STRING, FREYA_TYPE_STRING, 0}, 0, "env", "env::set"},
    {"process_run", FREYA_STD_PROCESS_RUN, 1, {FREYA_TYPE_STRING, 0, 0}, 0, "process", "process::run_shell"},
    {"crypto_sha256", FREYA_STD_CRYPTO_SHA256, 1,
     {FREYA_TYPE_STRING, 0, 0}, 0, "crypto", "crypto::sha256"},
    {"crypto_hmac_sha256", FREYA_STD_CRYPTO_HMAC_SHA256, 2,
     {FREYA_TYPE_STRING, FREYA_TYPE_STRING, 0}, 0, "crypto", "crypto::hmac_sha256"},
    {"crypto_sha256_file", FREYA_STD_CRYPTO_SHA256_FILE, 1,
     {FREYA_TYPE_STRING, 0, 0}, 0, "crypto", "crypto::sha256_file"},
    {"random_bytes", FREYA_STD_RANDOM_BYTES, 1, {FREYA_TYPE_INTEGER, 0, 0}, 0, "crypto", "crypto::random_bytes"},
    {"tcp_connect", FREYA_STD_TCP_CONNECT, 2,
     {FREYA_TYPE_STRING, FREYA_TYPE_INTEGER, 0}, 0, "tcp", "tcp::TcpStream::connect"},
    {"tcp_listen", FREYA_STD_TCP_LISTEN, 1, {FREYA_TYPE_INTEGER, 0, 0}, 0, "tcp", "tcp::TcpListener::bind"},
    {"tcp_accept", FREYA_STD_TCP_ACCEPT, 1, {FREYA_TYPE_INTEGER, 0, 0}, 0, "tcp", "listener::accept"},
    {"tcp_read", FREYA_STD_TCP_READ, 2,
     {FREYA_TYPE_INTEGER, FREYA_TYPE_INTEGER, 0}, 0, "tcp", "stream::read"},
    {"tcp_write", FREYA_STD_TCP_WRITE, 2,
     {FREYA_TYPE_INTEGER, FREYA_TYPE_STRING, 0}, 0, "tcp", "stream::write"},
    {"tcp_close", FREYA_STD_TCP_CLOSE, 1, {FREYA_TYPE_INTEGER, 0, 0}, 0, "tcp", "stream::close"},
    {"tls_listen", FREYA_STD_TLS_LISTEN, 3,
     {FREYA_TYPE_INTEGER, FREYA_TYPE_STRING, FREYA_TYPE_STRING}, 0, "tls",
     "tls::TlsListener::bind"},
    {"tls_accept", FREYA_STD_TLS_ACCEPT, 1, {FREYA_TYPE_INTEGER, 0, 0}, 0, "tls",
     "listener::accept"},
    {"tls_read", FREYA_STD_TLS_READ, 2,
     {FREYA_TYPE_INTEGER, FREYA_TYPE_INTEGER, 0}, 0, "tls", "stream::read"},
    {"tls_write", FREYA_STD_TLS_WRITE, 2,
     {FREYA_TYPE_INTEGER, FREYA_TYPE_STRING, 0}, 0, "tls", "stream::write"},
    {"tls_close", FREYA_STD_TLS_CLOSE, 1, {FREYA_TYPE_INTEGER, 0, 0}, 0, "tls",
     "stream::close"},
    {"tcp_local_port", FREYA_STD_TCP_LOCAL_PORT, 1,
     {FREYA_TYPE_INTEGER, 0, 0}, 0, "tcp", "listener::local_port"},
    {"tls_local_port", FREYA_STD_TLS_LOCAL_PORT, 1,
     {FREYA_TYPE_INTEGER, 0, 0}, 0, "tls", "listener::local_port"},
    {"http_get", FREYA_STD_HTTP_GET, 1, {FREYA_TYPE_STRING, 0, 0}, 0, "https", "https::get_any_scheme"},
    {"string_reverse", FREYA_STD_STRING_REVERSE, 1,
     {FREYA_TYPE_STRING, 0, 0}, 0, "strings", "strings::reverse"},
    {"string_count", FREYA_STD_STRING_COUNT, 2,
     {FREYA_TYPE_STRING, FREYA_TYPE_STRING, 0}, 0, "strings", "strings::count_occurrences"},
    {"https_get", FREYA_STD_HTTPS_GET, 1,
     {FREYA_TYPE_STRING, 0, 0}, 0, "https", "https::get"},
    {"https_get_ca", FREYA_STD_HTTPS_GET_CA, 2,
     {FREYA_TYPE_STRING, FREYA_TYPE_STRING, 0}, 0, "https", "https::get_ca"},
    {"asynchronous_https_get", FREYA_STD_ASYNC_HTTPS_GET, 1,
     {FREYA_TYPE_STRING, 0, 0}, 0, "https", "https::get_asynchronous"},
    {"asynchronous_https_get_ca", FREYA_STD_ASYNC_HTTPS_GET_CA, 2,
     {FREYA_TYPE_STRING, FREYA_TYPE_STRING, 0}, 0, "https", "https::get_ca_asynchronous"},
    {"http_request", FREYA_STD_HTTP_REQUEST, 21,
     {FREYA_TYPE_STRING, FREYA_TYPE_STRING, FREYA_TYPE_ARRAY,
      FREYA_TYPE_STRING, FREYA_TYPE_INTEGER, FREYA_TYPE_BOOLEAN,
      FREYA_TYPE_STRING, FREYA_TYPE_STRING, FREYA_TYPE_STRING,
      FREYA_TYPE_STRING, FREYA_TYPE_BOOLEAN, FREYA_TYPE_INTEGER,
      FREYA_TYPE_INTEGER, FREYA_TYPE_INTEGER, FREYA_TYPE_STRING,
      FREYA_TYPE_STRING, FREYA_TYPE_STRING, FREYA_TYPE_STRING,
      FREYA_TYPE_BOOLEAN, FREYA_TYPE_ARRAY, FREYA_TYPE_BOOLEAN},
     0, "https", "https::request"},
    {"asynchronous_http_request", FREYA_STD_ASYNC_HTTP_REQUEST, 21,
     {FREYA_TYPE_STRING, FREYA_TYPE_STRING, FREYA_TYPE_ARRAY,
      FREYA_TYPE_STRING, FREYA_TYPE_INTEGER, FREYA_TYPE_BOOLEAN,
      FREYA_TYPE_STRING, FREYA_TYPE_STRING, FREYA_TYPE_STRING,
      FREYA_TYPE_STRING, FREYA_TYPE_BOOLEAN, FREYA_TYPE_INTEGER,
      FREYA_TYPE_INTEGER, FREYA_TYPE_INTEGER, FREYA_TYPE_STRING,
      FREYA_TYPE_STRING, FREYA_TYPE_STRING, FREYA_TYPE_STRING,
      FREYA_TYPE_BOOLEAN, FREYA_TYPE_ARRAY, FREYA_TYPE_BOOLEAN},
     0, "https", "https::request_asynchronous"},
    {"http_request_full", FREYA_STD_HTTP_REQUEST_FULL, 21,
     {FREYA_TYPE_STRING, FREYA_TYPE_STRING, FREYA_TYPE_ARRAY,
      FREYA_TYPE_STRING, FREYA_TYPE_INTEGER, FREYA_TYPE_BOOLEAN,
      FREYA_TYPE_STRING, FREYA_TYPE_STRING, FREYA_TYPE_STRING,
      FREYA_TYPE_STRING, FREYA_TYPE_BOOLEAN, FREYA_TYPE_INTEGER,
      FREYA_TYPE_INTEGER, FREYA_TYPE_INTEGER, FREYA_TYPE_STRING,
      FREYA_TYPE_STRING, FREYA_TYPE_STRING, FREYA_TYPE_STRING,
      FREYA_TYPE_BOOLEAN, FREYA_TYPE_ARRAY, FREYA_TYPE_BOOLEAN},
     0, "https", "https::request_full"},
    {"asynchronous_http_request_full", FREYA_STD_ASYNC_HTTP_REQUEST_FULL, 21,
     {FREYA_TYPE_STRING, FREYA_TYPE_STRING, FREYA_TYPE_ARRAY,
      FREYA_TYPE_STRING, FREYA_TYPE_INTEGER, FREYA_TYPE_BOOLEAN,
      FREYA_TYPE_STRING, FREYA_TYPE_STRING, FREYA_TYPE_STRING,
      FREYA_TYPE_STRING, FREYA_TYPE_BOOLEAN, FREYA_TYPE_INTEGER,
      FREYA_TYPE_INTEGER, FREYA_TYPE_INTEGER, FREYA_TYPE_STRING,
      FREYA_TYPE_STRING, FREYA_TYPE_STRING, FREYA_TYPE_STRING,
      FREYA_TYPE_BOOLEAN, FREYA_TYPE_ARRAY, FREYA_TYPE_BOOLEAN},
     0, "https", "https::request_full_asynchronous"},
    /* Child-process Command: argv, stdin data and its piped
       flag, env overrides, env removals, env_clear, cwd, then
       timeout_ms and capture for the synchronous form. The
       typed surface is std/process. */
    {"process_command", FREYA_STD_PROCESS_COMMAND, 9,
     {FREYA_TYPE_ARRAY, FREYA_TYPE_STRING, FREYA_TYPE_BOOLEAN,
      FREYA_TYPE_ARRAY, FREYA_TYPE_ARRAY, FREYA_TYPE_BOOLEAN,
      FREYA_TYPE_STRING, FREYA_TYPE_INTEGER, FREYA_TYPE_BOOLEAN},
     0, "process", "process::command"},
    {"process_spawn", FREYA_STD_PROCESS_SPAWN, 7,
     {FREYA_TYPE_ARRAY, FREYA_TYPE_STRING, FREYA_TYPE_BOOLEAN,
      FREYA_TYPE_ARRAY, FREYA_TYPE_ARRAY, FREYA_TYPE_BOOLEAN,
      FREYA_TYPE_STRING},
     0, "process", "process::command"},
    {"process_wait", FREYA_STD_PROCESS_WAIT, 2,
     {FREYA_TYPE_INTEGER, FREYA_TYPE_INTEGER, 0}, 0, "process",
     "process::Child::wait"},
    {"process_kill", FREYA_STD_PROCESS_KILL, 1,
     {FREYA_TYPE_INTEGER, 0, 0}, 0, "process", "process::Child::kill"},
    {"process_id", FREYA_STD_PROCESS_ID, 1,
     {FREYA_TYPE_INTEGER, 0, 0}, 0, "process", "process::Child::id"},
    {"process_spawn_piped", FREYA_STD_PROCESS_SPAWN_PIPED, 7,
     {FREYA_TYPE_ARRAY, FREYA_TYPE_STRING, FREYA_TYPE_BOOLEAN,
      FREYA_TYPE_ARRAY, FREYA_TYPE_ARRAY, FREYA_TYPE_BOOLEAN,
      FREYA_TYPE_STRING},
     0, "process", "process::command"},
    {"process_write_stdin", FREYA_STD_PROCESS_WRITE_STDIN, 3,
     {FREYA_TYPE_INTEGER, FREYA_TYPE_STRING, FREYA_TYPE_INTEGER, 0}, 0,
     "process", "process::Child::write_stdin"},
    {"process_read_pipe", FREYA_STD_PROCESS_READ_PIPE, 4,
     {FREYA_TYPE_INTEGER, FREYA_TYPE_INTEGER, FREYA_TYPE_INTEGER,
      FREYA_TYPE_INTEGER},
     0, "process", "process::Child::read_stdout"},
    {"process_close_stdin", FREYA_STD_PROCESS_CLOSE_STDIN, 1,
     {FREYA_TYPE_INTEGER, 0, 0}, 0, "process",
     "process::Child::close_stdin"},
    {"fs_read_bytes", FREYA_STD_FS_READ_BYTES, 1,
     {FREYA_TYPE_STRING, 0, 0}, 0, "fs", "fs::read_bytes"},
    {"fs_write_bytes", FREYA_STD_FS_WRITE_BYTES, 2,
     {FREYA_TYPE_STRING, FREYA_TYPE_ARRAY, 0}, 0, "fs",
     "fs::write_bytes"},
    {"fs_remove_all", FREYA_STD_FS_REMOVE_ALL, 1,
     {FREYA_TYPE_STRING, 0, 0}, 0, "fs", "fs::remove_all"},
    {"fs_rename", FREYA_STD_FS_RENAME, 2,
     {FREYA_TYPE_STRING, FREYA_TYPE_STRING, 0}, 0, "fs",
     "fs::rename"},
    {"fs_is_dir", FREYA_STD_FS_IS_DIR, 1,
     {FREYA_TYPE_STRING, 0, 0}, 0, "fs", "fs::is_dir"},
    {"fs_mkdir_all", FREYA_STD_FS_MKDIR_ALL, 1,
     {FREYA_TYPE_STRING, 0, 0}, 0, "fs", "fs::mkdir_all"},
    {"fs_modified_ms", FREYA_STD_FS_MODIFIED_MS, 1,
     {FREYA_TYPE_STRING, 0, 0}, 0, "fs", "fs::modified_ms"},
    {"fs_set_modified_ms", FREYA_STD_FS_SET_MODIFIED_MS, 2,
     {FREYA_TYPE_STRING, FREYA_TYPE_INTEGER, 0}, 0, "fs",
     "fs::set_modified_ms"},
    {"env_os", FREYA_STD_ENV_OS, 0, {0, 0, 0}, 0, "env", "env::os"},
    {"env_arch", FREYA_STD_ENV_ARCH, 0, {0, 0, 0}, 0, "env",
     "env::arch"},
    {"tcp_read_bytes", FREYA_STD_TCP_READ_BYTES, 2,
     {FREYA_TYPE_INTEGER, FREYA_TYPE_INTEGER, 0}, 0, "tcp",
     "stream::read_bytes"},
    {"tcp_write_bytes", FREYA_STD_TCP_WRITE_BYTES, 2,
     {FREYA_TYPE_INTEGER, FREYA_TYPE_ARRAY, 0}, 0, "tcp",
     "stream::write_bytes"},
    {"asynchronous_tcp_connect", FREYA_STD_ASYNC_TCP_CONNECT, 2,
     {FREYA_TYPE_STRING, FREYA_TYPE_INTEGER, 0}, 0, "tcp",
     "tcp::TcpStream::connect_asynchronous"},
    {"asynchronous_tcp_read", FREYA_STD_ASYNC_TCP_READ, 2,
     {FREYA_TYPE_INTEGER, FREYA_TYPE_INTEGER, 0}, 0, "tcp",
     "stream::read_asynchronous"},
    {"asynchronous_tcp_write", FREYA_STD_ASYNC_TCP_WRITE, 2,
     {FREYA_TYPE_INTEGER, FREYA_TYPE_STRING, 0}, 0, "tcp",
     "stream::write_asynchronous"},
    {"asynchronous_tcp_read_bytes", FREYA_STD_ASYNC_TCP_READ_BYTES, 2,
     {FREYA_TYPE_INTEGER, FREYA_TYPE_INTEGER, 0}, 0, "tcp",
     "stream::read_bytes_asynchronous"},
    {"asynchronous_tcp_write_bytes", FREYA_STD_ASYNC_TCP_WRITE_BYTES, 2,
     {FREYA_TYPE_INTEGER, FREYA_TYPE_ARRAY, 0}, 0, "tcp",
     "stream::write_bytes_asynchronous"},
    {"asynchronous_tcp_accept", FREYA_STD_ASYNC_TCP_ACCEPT, 1,
     {FREYA_TYPE_INTEGER, 0, 0}, 0, "tcp",
     "listener::accept_asynchronous"},
    {"tls_read_bytes", FREYA_STD_TLS_READ_BYTES, 2,
     {FREYA_TYPE_INTEGER, FREYA_TYPE_INTEGER, 0}, 0, "tls",
     "stream::read_bytes"},
    {"tls_write_bytes", FREYA_STD_TLS_WRITE_BYTES, 2,
     {FREYA_TYPE_INTEGER, FREYA_TYPE_ARRAY, 0}, 0, "tls",
     "stream::write_bytes"},
    {"asynchronous_process_command", FREYA_STD_ASYNC_PROCESS_COMMAND, 9,
     {FREYA_TYPE_ARRAY, FREYA_TYPE_STRING, FREYA_TYPE_BOOLEAN,
      FREYA_TYPE_ARRAY, FREYA_TYPE_ARRAY, FREYA_TYPE_BOOLEAN,
      FREYA_TYPE_STRING, FREYA_TYPE_INTEGER, FREYA_TYPE_BOOLEAN},
     0, "process", "process::command"},
    {"asynchronous_process_spawn", FREYA_STD_ASYNC_PROCESS_SPAWN, 7,
     {FREYA_TYPE_ARRAY, FREYA_TYPE_STRING, FREYA_TYPE_BOOLEAN,
      FREYA_TYPE_ARRAY, FREYA_TYPE_ARRAY, FREYA_TYPE_BOOLEAN,
      FREYA_TYPE_STRING},
     0, "process", "process::command"},
    {"asynchronous_process_spawn_piped",
     FREYA_STD_ASYNC_PROCESS_SPAWN_PIPED, 7,
     {FREYA_TYPE_ARRAY, FREYA_TYPE_STRING, FREYA_TYPE_BOOLEAN,
      FREYA_TYPE_ARRAY, FREYA_TYPE_ARRAY, FREYA_TYPE_BOOLEAN,
      FREYA_TYPE_STRING},
     0, "process", "process::command"},
    {"asynchronous_process_wait", FREYA_STD_ASYNC_PROCESS_WAIT, 2,
     {FREYA_TYPE_INTEGER, FREYA_TYPE_INTEGER, 0}, 0, "process",
     "process::Child::wait_asynchronous"},
    {"asynchronous_process_write_stdin",
     FREYA_STD_ASYNC_PROCESS_WRITE_STDIN, 3,
     {FREYA_TYPE_INTEGER, FREYA_TYPE_STRING, FREYA_TYPE_INTEGER, 0},
     0, "process", "process::Child::write_stdin_asynchronous"},
    {"asynchronous_process_read_pipe",
     FREYA_STD_ASYNC_PROCESS_READ_PIPE, 4,
     {FREYA_TYPE_INTEGER, FREYA_TYPE_INTEGER, FREYA_TYPE_INTEGER,
      FREYA_TYPE_INTEGER},
     0, "process", "process::Child::read_stdout_asynchronous"},
    {"fs_glob_match", FREYA_STD_FS_GLOB_MATCH, 2,
     {FREYA_TYPE_STRING, FREYA_TYPE_STRING, 0}, 0, "fs",
     "fs::glob"},
};

static FreyaType *std_enum_type(FreyaChecker *checker, const char *name,
                                FreyaTypeKind first,
                                FreyaTypeKind second, FreyaSpan span) {
    FreyaType *type =
        freya_checker_make_type(checker, FREYA_TYPE_ENUM, span);
    type->struct_name = name;
    FREYA_VEC_PUSH(checker->arena, &type->type_args, FreyaType *,
                   freya_checker_make_type(checker, first, span));
    if (second != FREYA_TYPE_ERROR) {
        FREYA_VEC_PUSH(checker->arena, &type->type_args, FreyaType *,
                       freya_checker_make_type(checker, second, span));
    }
    return type;
}

/* Result<(integer, string[], string), string>: the full HTTP
   response as typed values (status, header lines, body). */
static FreyaType *std_http_full_type(FreyaChecker *checker,
                                     FreyaSpan span) {
    FreyaType *type =
        freya_checker_make_type(checker, FREYA_TYPE_ENUM, span);
    FreyaType *tuple =
        freya_checker_make_type(checker, FREYA_TYPE_TUPLE, span);
    FreyaType *headers =
        freya_checker_make_type(checker, FREYA_TYPE_ARRAY, span);
    type->struct_name = "Result";
    headers->elem =
        freya_checker_make_type(checker, FREYA_TYPE_STRING, span);
    FREYA_VEC_PUSH(checker->arena, &tuple->params, FreyaType *,
                   freya_checker_make_type(checker, FREYA_TYPE_INTEGER,
                                           span));
    FREYA_VEC_PUSH(checker->arena, &tuple->params, FreyaType *,
                   headers);
    FREYA_VEC_PUSH(checker->arena, &tuple->params, FreyaType *,
                   freya_checker_make_type(checker,
                                           FREYA_TYPE_STRING, span));
    {
        FreyaType *cookies =
            freya_checker_make_type(checker, FREYA_TYPE_ARRAY, span);
        cookies->elem =
            freya_checker_make_type(checker, FREYA_TYPE_STRING, span);
        FREYA_VEC_PUSH(checker->arena, &tuple->params, FreyaType *,
                       cookies);
    }
    FREYA_VEC_PUSH(checker->arena, &tuple->params, FreyaType *,
                   freya_checker_make_type(checker,
                                           FREYA_TYPE_STRING, span));
    FREYA_VEC_PUSH(checker->arena, &type->type_args, FreyaType *,
                   tuple);
    FREYA_VEC_PUSH(checker->arena, &type->type_args, FreyaType *,
                   freya_checker_make_type(checker,
                                           FREYA_TYPE_STRING, span));
    return type;
}

/* Result<(integer, integer, string, string, boolean), string>: one
   finished child as typed values (status, signal, stdout,
   stderr, timed_out). */
static FreyaType *std_process_tuple_type(FreyaChecker *checker,
                                         FreyaSpan span,
                                         const FreyaTypeKind *fields,
                                         size_t field_count) {
    FreyaType *type =
        freya_checker_make_type(checker, FREYA_TYPE_ENUM, span);
    FreyaType *tuple =
        freya_checker_make_type(checker, FREYA_TYPE_TUPLE, span);
    size_t i;
    type->struct_name = "Result";
    for (i = 0; i < field_count; i++) {
        FREYA_VEC_PUSH(checker->arena, &tuple->params, FreyaType *,
                       freya_checker_make_type(checker, fields[i],
                                               span));
    }
    FREYA_VEC_PUSH(checker->arena, &type->type_args, FreyaType *,
                   tuple);
    FREYA_VEC_PUSH(checker->arena, &type->type_args, FreyaType *,
                   freya_checker_make_type(checker,
                                           FREYA_TYPE_STRING, span));
    return type;
}

static FreyaType *std_process_output_type(FreyaChecker *checker,
                                          FreyaSpan span) {
    static const FreyaTypeKind fields[5] = {
        FREYA_TYPE_INTEGER, FREYA_TYPE_INTEGER, FREYA_TYPE_STRING,
        FREYA_TYPE_STRING, FREYA_TYPE_BOOLEAN};
    return std_process_tuple_type(checker, span, fields, 5);
}

static FreyaType *std_process_pipe_read_type(FreyaChecker *checker,
                                             FreyaSpan span) {
    static const FreyaTypeKind fields[3] = {
        FREYA_TYPE_STRING, FREYA_TYPE_BOOLEAN, FREYA_TYPE_BOOLEAN};
    return std_process_tuple_type(checker, span, fields, 3);
}

FreyaType *freya_checker_check_std_call(FreyaChecker *checker,
                                        FreyaExpr *expr,
                                        FreyaType *expected) {
    const char *name = expr->left->text;
    const StdSignature *signature = NULL;
    size_t i;
    for (i = 0; i < sizeof STD_SIGNATURES / sizeof STD_SIGNATURES[0];
         i++) {
        if (strcmp(STD_SIGNATURES[i].name, name) == 0) {
            signature = &STD_SIGNATURES[i];
            break;
        }
    }
    freya_checker_reject_named_args(checker, expr, "a builtin function");
    if (expr->type_args.count > 0 &&
        !(signature != NULL &&
          (signature->id == FREYA_STD_REFLECT_FROM_JSON ||
           signature->id == FREYA_STD_CHANNEL ||
           signature->id == FREYA_STD_CHANNEL_UNBOUNDED))) {
        freya_checker_diag(checker, expr->span,
                           FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                           "builtin function '%s' is not generic", name);
    }
    if (signature == NULL) {
        const char *names[128];
        size_t name_count =
            sizeof STD_SIGNATURES / sizeof STD_SIGNATURES[0];
        const char *suggestion;
        size_t k;
        if (name_count > 128) {
            name_count = 128;
        }
        for (k = 0; k < name_count; k++) {
            names[k] = STD_SIGNATURES[k].name;
        }
        suggestion =
            freya_checker_suggest_candidate(name, names, name_count);
        {
            int reported = 0;
        if (suggestion != NULL && !checker->in_stdlib_module) {
            /* A near miss of a hidden primitive points at its
               public module, never back at the primitive. */
            const StdSignature *near = NULL;
            for (k = 0; k < name_count; k++) {
                if (strcmp(STD_SIGNATURES[k].name, suggestion) == 0) {
                    near = &STD_SIGNATURES[k];
                    break;
                }
            }
            if (near != NULL && near->public_module != NULL) {
                char help[256];
                snprintf(help, sizeof help,
                         "FROM std IMPORT %s and call %s(...)",
                         near->public_module,
                         near->public_call);
                freya_checker_diag_ex(
                    checker, expr->span,
                        FREYA_DIAG_NAME_UNKNOWN_FUNCTION,
                        "no such builtin function", help,
                    "unknown builtin function 'builtin::%s'",
                    name);
                reported = 1;
            }
        }
        if (!reported && suggestion != NULL) {
            char help[192];
            snprintf(help, sizeof help, "did you mean 'builtin::%s'?",
                     suggestion);
            freya_checker_diag_ex(
                checker, expr->span,
                    FREYA_DIAG_NAME_UNKNOWN_FUNCTION,
                    "no such builtin function", help,
                "unknown builtin function 'builtin::%s'", name);
        } else if (!reported) {
            freya_checker_diag_ex(checker, expr->span,
                FREYA_DIAG_NAME_UNKNOWN_FUNCTION,
                                  "no such builtin function", NULL,
                                  "unknown builtin function 'builtin::%s'",
                                  name);
        }
        }
        for (i = 0; i < expr->args.count; i++) {
            freya_checker_check_expr(
                checker, *(FreyaExpr **)freya_vec_get(&expr->args, i),
                NULL);
        }
        return freya_checker_make_type(checker, FREYA_TYPE_ERROR,
                                       expr->span);
    }
    expr->std_id = signature->id;
    if ((signature->id == FREYA_STD_CHANNEL ||
         signature->id == FREYA_STD_CHANNEL_UNBOUNDED) &&
        expr->text == NULL) {
        freya_checker_diag_ex(
            checker, expr->span, FREYA_DIAG_PARSE_REMOVED_SPELLING,
            "channel is not a function",
            "construct a channel with 'NEW Channel OF T(capacity: "
            "unbounded)' or a written capacity",
            "'channel' is not a callable function");
    }
    if (signature->public_module != NULL &&
        !checker->in_stdlib_module &&
        !checker->in_task_primitive_call) {
        char help[256];
        snprintf(help, sizeof help,
                 "FROM std IMPORT %s and call %s(...)",
                 signature->public_module,
                 signature->public_call);
        freya_checker_diag_ex(
            checker, expr->span,
                FREYA_DIAG_NAME_UNKNOWN_FUNCTION, "not a public function", help,
            "'builtin::%s' is not part of the public surface; "
            "use '%s' "
            "from 'std::%s'",
            name, signature->public_call, signature->public_module);
        /* Poisoned: checking the arguments against the
           hidden signature and returning its real type
           would cascade (print of the Result, argument
           mismatches) behind the one root error. Inner
           argument errors still report. */
        for (i = 0; i < expr->args.count; i++) {
            freya_checker_check_expr(
                checker,
                *(FreyaExpr **)freya_vec_get(&expr->args, i),
                NULL);
        }
        return freya_checker_error_type(checker, expr->span);
    }
    if (expr->args.count != signature->argc) {
        /* A resolved spawn_task or block_on_task call reports
           its public name, never the hidden primitive. */
        char shown_buffer[128];
        const char *shown = shown_buffer;
        if (signature->id == FREYA_STD_ASYNC_SPAWN_TASK) {
            shown = "spawn_task";
        } else if (signature->id == FREYA_STD_ASYNC_BLOCK_ON_TASK) {
            shown = "block_on_task";
        } else if (signature->id == FREYA_STD_ASYNC_DETACH_TASK) {
            shown = "detach_task";
        } else {
            snprintf(shown_buffer, sizeof shown_buffer,
                     "builtin::%s", name);
        }
        freya_checker_diag(checker, expr->span, FREYA_DIAG_ARG_COUNT,
                           "%s expects %zu argument(s), found %zu",
                           shown, signature->argc, expr->args.count);
    }
    {
        FreyaType *arg_types[FREYA_STD_MAX_PARAMS] = {NULL};
    for (i = 0; i < expr->args.count; i++) {
        FreyaType *param = NULL;
        FreyaType *actual;
        if (i < signature->argc &&
            (signature->any_mask & (1u << i)) == 0) {
            param = freya_checker_make_type(
                checker, signature->params[i], expr->span);
            if (signature->id == FREYA_STD_STRING_FROM_BYTES ||
                ((signature->id == FREYA_STD_FS_WRITE_BYTES ||
                  signature->id == FREYA_STD_TCP_WRITE_BYTES ||
                  signature->id ==
                      FREYA_STD_ASYNC_TCP_WRITE_BYTES ||
                  signature->id == FREYA_STD_TLS_WRITE_BYTES) &&
                 i == 1)) {
                param->elem = freya_checker_make_type(
                    checker, FREYA_TYPE_INTEGER, expr->span);
            }
            if ((signature->id == FREYA_STD_PROCESS_COMMAND ||
                 signature->id == FREYA_STD_PROCESS_SPAWN ||
                 signature->id == FREYA_STD_PROCESS_SPAWN_PIPED ||
                 signature->id ==
                     FREYA_STD_ASYNC_PROCESS_COMMAND ||
                 signature->id == FREYA_STD_ASYNC_PROCESS_SPAWN ||
                 signature->id ==
                     FREYA_STD_ASYNC_PROCESS_SPAWN_PIPED) &&
                (i == 0 || i == 3 || i == 4)) {
                param->elem = freya_checker_make_type(
                    checker, FREYA_TYPE_STRING, expr->span);
            }
            if ((signature->id == FREYA_STD_HTTP_REQUEST ||
                 signature->id == FREYA_STD_ASYNC_HTTP_REQUEST ||
                 signature->id == FREYA_STD_HTTP_REQUEST_FULL ||
                 signature->id ==
                     FREYA_STD_ASYNC_HTTP_REQUEST_FULL) &&
                (i == 2 || i == 19)) {
                param->elem = freya_checker_make_type(
                    checker, FREYA_TYPE_STRING, expr->span);
            }
            if (signature->id == FREYA_STD_JSON_STRINGIFY ||
                signature->id == FREYA_STD_REFLECT_FROM_JSON) {
                param->struct_name = "JsonValue";
            }
            if (signature->id == FREYA_STD_REFLECT_CALL_DYNAMIC && i == 2) {
                param->elem = freya_checker_make_type(
                    checker, FREYA_TYPE_ENUM, expr->span);
                param->elem->struct_name = "JsonValue";
            }
        }
        actual = freya_checker_check_expr(
            checker, *(FreyaExpr **)freya_vec_get(&expr->args, i), param);
        if (i < FREYA_STD_MAX_PARAMS) {
            arg_types[i] = actual;
        }
        if (param != NULL) {
            freya_checker_expect_type(
                checker,
                (*(FreyaExpr **)freya_vec_get(&expr->args, i))->span,
                param, actual, "argument type mismatch");
        }
    }
    switch (signature->id) {
    case FREYA_STD_READ_FILE:
    case FREYA_STD_READ_TEXT_FILE:
    case FREYA_STD_STRING_FROM_BYTES:
        return std_enum_type(checker, "Result", FREYA_TYPE_STRING,
                             FREYA_TYPE_STRING, expr->span);
    case FREYA_STD_WRITE_FILE:
    case FREYA_STD_WRITE_TEXT_FILE:
    case FREYA_STD_FS_REMOVE:
    case FREYA_STD_FS_MKDIR:
    case FREYA_STD_PROCESS_RUN:
    case FREYA_STD_TCP_CONNECT:
    case FREYA_STD_TCP_LISTEN:
    case FREYA_STD_TCP_ACCEPT:
    case FREYA_STD_TCP_WRITE:
    case FREYA_STD_TCP_WRITE_BYTES:
    case FREYA_STD_TLS_WRITE_BYTES:
    case FREYA_STD_TLS_LISTEN:
    case FREYA_STD_TLS_ACCEPT:
    case FREYA_STD_TLS_WRITE:
    case FREYA_STD_TCP_LOCAL_PORT:
    case FREYA_STD_TLS_LOCAL_PORT:
        return std_enum_type(checker, "Result", FREYA_TYPE_INTEGER,
                             FREYA_TYPE_STRING, expr->span);
    case FREYA_STD_STRING_COUNT:
        return freya_checker_make_type(checker, FREYA_TYPE_INTEGER,
                                       expr->span);
    case FREYA_STD_FS_EXISTS:
        return freya_checker_make_type(checker, FREYA_TYPE_BOOLEAN,
                                       expr->span);
    case FREYA_STD_FS_READ_DIR: {
        FreyaType *type =
            freya_checker_make_type(checker, FREYA_TYPE_ENUM,
                                    expr->span);
        FreyaType *array =
            freya_checker_make_type(checker, FREYA_TYPE_ARRAY,
                                    expr->span);
        type->struct_name = "Result";
        array->elem = freya_checker_make_type(
            checker, FREYA_TYPE_STRING, expr->span);
        FREYA_VEC_PUSH(checker->arena, &type->type_args, FreyaType *,
                       array);
        FREYA_VEC_PUSH(checker->arena, &type->type_args, FreyaType *,
                       freya_checker_make_type(
                           checker, FREYA_TYPE_STRING, expr->span));
        return type;
    }
    case FREYA_STD_ENV_OS:
    case FREYA_STD_ENV_ARCH:
    case FREYA_STD_STRING_REVERSE:
    case FREYA_STD_CRYPTO_SHA256:
    case FREYA_STD_CRYPTO_HMAC_SHA256:
    case FREYA_STD_RANDOM_BYTES:
        return freya_checker_make_type(checker, FREYA_TYPE_STRING,
                                       expr->span);
    case FREYA_STD_CRYPTO_SHA256_FILE:
    case FREYA_STD_TCP_READ:
    case FREYA_STD_TLS_READ:
    case FREYA_STD_HTTP_GET:
    case FREYA_STD_HTTPS_GET:
    case FREYA_STD_HTTPS_GET_CA:
    case FREYA_STD_HTTP_REQUEST:
        return std_enum_type(checker, "Result", FREYA_TYPE_STRING,
                             FREYA_TYPE_STRING, expr->span);
    case FREYA_STD_HTTP_REQUEST_FULL:
        return std_http_full_type(checker, expr->span);
    case FREYA_STD_PROCESS_COMMAND:
    case FREYA_STD_PROCESS_WAIT:
        return std_process_output_type(checker, expr->span);
    case FREYA_STD_PROCESS_SPAWN:
    case FREYA_STD_PROCESS_SPAWN_PIPED:
    case FREYA_STD_PROCESS_WRITE_STDIN:
    case FREYA_STD_PROCESS_CLOSE_STDIN:
    case FREYA_STD_PROCESS_KILL:
        return std_enum_type(checker, "Result", FREYA_TYPE_INTEGER,
                             FREYA_TYPE_STRING, expr->span);
    case FREYA_STD_PROCESS_READ_PIPE:
        return std_process_pipe_read_type(checker, expr->span);
    case FREYA_STD_PROCESS_ID:
        return freya_checker_make_type(checker, FREYA_TYPE_INTEGER,
                                       expr->span);
    case FREYA_STD_TCP_READ_BYTES:
    case FREYA_STD_TLS_READ_BYTES:
    case FREYA_STD_FS_READ_BYTES: {
        FreyaType *type =
            freya_checker_make_type(checker, FREYA_TYPE_ENUM,
                                    expr->span);
        FreyaType *array =
            freya_checker_make_type(checker, FREYA_TYPE_ARRAY,
                                    expr->span);
        type->struct_name = "Result";
        array->elem = freya_checker_make_type(
            checker, FREYA_TYPE_INTEGER, expr->span);
        FREYA_VEC_PUSH(checker->arena, &type->type_args, FreyaType *,
                       array);
        FREYA_VEC_PUSH(checker->arena, &type->type_args, FreyaType *,
                       freya_checker_make_type(
                           checker, FREYA_TYPE_STRING, expr->span));
        return type;
    }
    case FREYA_STD_FS_WRITE_BYTES:
    case FREYA_STD_FS_REMOVE_ALL:
    case FREYA_STD_FS_RENAME:
    case FREYA_STD_FS_MKDIR_ALL:
    case FREYA_STD_FS_MODIFIED_MS:
    case FREYA_STD_FS_SET_MODIFIED_MS:
        return std_enum_type(checker, "Result", FREYA_TYPE_INTEGER,
                             FREYA_TYPE_STRING, expr->span);
    case FREYA_STD_FS_IS_DIR:
    case FREYA_STD_FS_GLOB_MATCH:
        return freya_checker_make_type(checker, FREYA_TYPE_BOOLEAN,
                                       expr->span);
    case FREYA_STD_ENV_SET:
    case FREYA_STD_TCP_CLOSE:
    case FREYA_STD_TLS_CLOSE:
        return freya_checker_make_type(checker, FREYA_TYPE_VOID,
                                       expr->span);
    case FREYA_STD_READ_LINE:
    case FREYA_STD_ENV:
        return std_enum_type(checker, "Maybe", FREYA_TYPE_STRING,
                             FREYA_TYPE_ERROR, expr->span);
    case FREYA_STD_ARGS: {
        FreyaType *type =
            freya_checker_make_type(checker, FREYA_TYPE_ARRAY, expr->span);
        type->elem =
            freya_checker_make_type(checker, FREYA_TYPE_STRING, expr->span);
        return type;
    }
    case FREYA_STD_JSON_PARSE: {
        FreyaType *type =
            freya_checker_make_type(checker, FREYA_TYPE_ENUM, expr->span);
        FreyaType *json =
            freya_checker_make_type(checker, FREYA_TYPE_ENUM, expr->span);
        type->struct_name = "Result";
        json->struct_name = "JsonValue";
        FREYA_VEC_PUSH(checker->arena, &type->type_args, FreyaType *,
                       json);
        FREYA_VEC_PUSH(checker->arena, &type->type_args, FreyaType *,
                       freya_checker_make_type(checker,
                                               FREYA_TYPE_STRING,
                                               expr->span));
        return type;
    }
    case FREYA_STD_JSON_STRINGIFY:
        return freya_checker_make_type(checker, FREYA_TYPE_STRING,
                                       expr->span);
    case FREYA_STD_REFLECT_TYPE_NAMES: {
        FreyaType *type =
            freya_checker_make_type(checker, FREYA_TYPE_ARRAY, expr->span);
        type->elem =
            freya_checker_make_type(checker, FREYA_TYPE_STRING, expr->span);
        return type;
    }
    case FREYA_STD_REFLECT_TYPE_INFO: {
        FreyaType *type =
            freya_checker_make_type(checker, FREYA_TYPE_ENUM, expr->span);
        type->struct_name = "JsonValue";
        return type;
    }
    case FREYA_STD_REFLECT_TYPE_NAME:
        return freya_checker_make_type(checker, FREYA_TYPE_STRING,
                                       expr->span);
    case FREYA_STD_REFLECT_GET_FIELD:
    case FREYA_STD_REFLECT_CALL_DYNAMIC:
    case FREYA_STD_REFLECT_TO_JSON: {
        FreyaType *type =
            freya_checker_make_type(checker, FREYA_TYPE_ENUM, expr->span);
        FreyaType *json =
            freya_checker_make_type(checker, FREYA_TYPE_ENUM, expr->span);
        type->struct_name = "Result";
        json->struct_name = "JsonValue";
        FREYA_VEC_PUSH(checker->arena, &type->type_args, FreyaType *,
                       json);
        FREYA_VEC_PUSH(checker->arena, &type->type_args, FreyaType *,
                       freya_checker_make_type(checker,
                                               FREYA_TYPE_STRING,
                                               expr->span));
        return type;
    }
    case FREYA_STD_REFLECT_FROM_JSON: {
        FreyaType *type =
            freya_checker_make_type(checker, FREYA_TYPE_ENUM, expr->span);
        FreyaType *target;
        type->struct_name = "Result";
        if (expr->type_args.count != 1) {
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_ARG_COUNT,
                "reflect::from_json expects exactly one type "
                "argument, as in reflect::from_json<Point>(value)");
            target = freya_checker_make_type(checker, FREYA_TYPE_ERROR,
                                             expr->span);
        } else {
            target = freya_checker_clone_type(
                checker,
                *(FreyaType **)freya_vec_get(&expr->type_args, 0));
            freya_checker_validate_type(checker, target, 0,
                                        "a reflection target type");
        }
        expr->reflect_type = freya_checker_clone_type(checker, target);
        FREYA_VEC_PUSH(checker->arena, &type->type_args, FreyaType *,
                       target);
        FREYA_VEC_PUSH(checker->arena, &type->type_args, FreyaType *,
                       freya_checker_make_type(checker,
                                               FREYA_TYPE_STRING,
                                               expr->span));
        return type;
    }
    case FREYA_STD_TIME_NOW:
        return freya_checker_make_type(checker, FREYA_TYPE_FLOAT,
                                       expr->span);
    case FREYA_STD_RANDOM_INTEGER:
        return freya_checker_make_type(checker, FREYA_TYPE_INTEGER, expr->span);
    case FREYA_STD_EXIT:
        return expected != NULL
                   ? freya_checker_clone_type(checker, expected)
                   : freya_checker_make_type(checker, FREYA_TYPE_VOID,
                                             expr->span);
    case FREYA_STD_ASYNC_SLEEP:
    case FREYA_STD_ASYNC_YIELD: {
        FreyaType *type =
            freya_checker_make_type(checker, FREYA_TYPE_FUTURE, expr->span);
        type->elem =
            freya_checker_make_type(checker, FREYA_TYPE_VOID, expr->span);
        return type;
    }
    case FREYA_STD_ASYNC_SPAWN_TASK: {
        FreyaType *arg = arg_types[0];
        FreyaType *type;
        if (arg == NULL || arg->kind != FREYA_TYPE_FUTURE) {
            if (arg != NULL && arg->kind != FREYA_TYPE_ERROR) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_CONCURRENCY_ASYNC,
                    "spawn_task expects a Future OF T, found %s",
                    freya_type_name(arg, name_buffer,
                                    sizeof name_buffer));
            }
            return freya_checker_error_type(checker, expr->span);
        }
        type = freya_checker_make_type(checker, FREYA_TYPE_TASK,
                                      expr->span);
        type->elem = arg->elem;
        return type;
    }
    case FREYA_STD_ASYNC_BLOCK_ON_TASK: {
        FreyaType *arg = arg_types[0];
        if (checker->in_async) {
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_CONCURRENCY_ASYNC,
                "block_on_task inside an asynchronous function would "
                "deadlock the event loop; await the future instead");
        }
        if (arg == NULL ||
            (arg->kind != FREYA_TYPE_FUTURE &&
             arg->kind != FREYA_TYPE_TASK)) {
            if (arg != NULL && arg->kind != FREYA_TYPE_ERROR) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_CONCURRENCY_ASYNC,
                    "block_on_task expects a Future OF T or Task OF T, "
                    "found %s",
                    freya_type_name(arg, name_buffer,
                                    sizeof name_buffer));
            }
            return freya_checker_error_type(checker, expr->span);
        }
        return arg->elem;
    }
    case FREYA_STD_ASYNC_DETACH_TASK: {
        FreyaType *arg = arg_types[0];
        if (arg == NULL || arg->kind != FREYA_TYPE_TASK) {
            if (arg != NULL && arg->kind != FREYA_TYPE_ERROR) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_CONCURRENCY_ASYNC,
                    "detach_task expects a Task OF T, found %s",
                    freya_type_name(arg, name_buffer,
                                    sizeof name_buffer));
            }
            return freya_checker_error_type(checker, expr->span);
        }
        return freya_checker_make_type(checker, FREYA_TYPE_VOID,
                                       expr->span);
    }
    case FREYA_STD_ASYNC_DETACH_GROUP:
        /* The std wrapper declares the TaskGroup parameter;
           the primitive trusts its handle field. */
        return freya_checker_make_type(checker, FREYA_TYPE_VOID,
                                       expr->span);
    case FREYA_STD_ASYNC_TASK_GROUP_NEW:
        return freya_checker_make_type(checker, FREYA_TYPE_INTEGER,
                                       expr->span);
    case FREYA_STD_ASYNC_TASK_GROUP_SPAWN: {
        FreyaType *arg = arg_types[1];
        FreyaType *type;
        if (arg == NULL || arg->kind != FREYA_TYPE_FUTURE) {
            if (arg != NULL && arg->kind != FREYA_TYPE_ERROR) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_CONCURRENCY_ASYNC,
                    "TaskGroup spawn expects a Future OF T, found %s",
                    freya_type_name(arg, name_buffer,
                                    sizeof name_buffer));
            }
            return freya_checker_error_type(checker, expr->span);
        }
        type = freya_checker_make_type(checker, FREYA_TYPE_TASK,
                                      expr->span);
        type->elem = arg->elem;
        return type;
    }
    case FREYA_STD_ASYNC_TASK_GROUP_JOIN: {
        FreyaType *type = freya_checker_make_type(
            checker, FREYA_TYPE_FUTURE, expr->span);
        type->elem = freya_checker_make_type(
            checker, FREYA_TYPE_VOID, expr->span);
        return type;
    }
    case FREYA_STD_CHANNEL:
    case FREYA_STD_CHANNEL_UNBOUNDED: {
        FreyaType *type = freya_checker_make_type(
            checker, FREYA_TYPE_CHANNEL, expr->span);
        if (expr->type_args.count != 1) {
            freya_checker_diag(
                checker, expr->span,
                FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                "channel construction expects exactly one "
                "element type argument, as in "
                "NEW Channel OF integer(capacity: 16)");
            type->elem =
                freya_checker_error_type(checker, expr->span);
        } else {
            type->elem = freya_checker_clone_type(
                checker,
                *(FreyaType **)freya_vec_get(&expr->type_args, 0));
            freya_checker_validate_type(checker, type->elem, 0,
                                        "a channel element type");
            {
                const char *blocked =
                    freya_checker_nontransferable_kind(checker, type->elem);
                if (blocked != NULL) {
                    freya_checker_diag(
                        checker, expr->span, FREYA_DIAG_CONCURRENCY_SEND,
                        "a channel cannot carry %s values between "
                        "threads; they name suspended execution "
                        "in one heap",
                        blocked);
                }
            }
        }
        return type;
    }
    case FREYA_STD_THREAD_SPAWN: {
        FreyaType *arg = arg_types[0];
        FreyaType *type;
        if (arg == NULL || arg->kind != FREYA_TYPE_FUNCTION ||
            arg->params.count != 0) {
            if (arg != NULL && arg->kind != FREYA_TYPE_ERROR) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_CAPTURE_INVALID,
                    "thread_spawn expects Function() returns T, found %s; "
                    "capture channels and values in the closure",
                    freya_type_name(arg, name_buffer,
                                    sizeof name_buffer));
            }
            return freya_checker_error_type(checker, expr->span);
        }
        if (arg->return_type->binding_is_reference) {
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_CONCURRENCY_SEND,
                "a thread cannot return a reference; the place "
                "names the worker heap - return a value or "
                "send it over a channel");
        }
        {
            const char *blocked =
                freya_checker_nontransferable_kind(checker, arg->return_type);
            if (blocked != NULL) {
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_CONCURRENCY_SEND,
                    "a thread cannot return a %s value; it names "
                    "suspended execution in the worker heap - "
                    "return data or send it over a channel",
                    blocked);
            }
        }
        if (expr->args.count == 1) {
            /* A literal closure capturing a mutable variable holds
               a shared cell, and a shared cell cannot cross
               to the worker heap: deep-copying it would
               silently detach the sharing. Indirect closures
               are deep-copied as documented; the literal is
               diagnosed where the capture is visible. */
            FreyaExpr *closure =
                *(FreyaExpr **)freya_vec_get(&expr->args, 0);
            if (closure->kind == FREYA_EXPR_LAMBDA) {
                size_t capture_index;
                for (capture_index = 0;
                     capture_index < closure->captures.count;
                     capture_index++) {
                    FreyaCapture *capture =
                        (FreyaCapture *)freya_vec_get(
                            &closure->captures, capture_index);
                    const char *blocked =
                        freya_checker_nontransferable_kind(
                            checker, capture->type);
                    if (blocked != NULL) {
                        freya_checker_diag(
                            checker, closure->span,
                            FREYA_DIAG_CONCURRENCY_SEND,
                            "thread_spawn capture of '%s' is a %s "
                            "value, which names suspended "
                            "execution in one heap and cannot "
                            "cross to the worker heap",
                            capture->name, blocked);
                    }
                    if (capture->is_mutable || capture->is_reference) {
                        char type_buffer[160];
                        char help[384];
                        snprintf(
                            help, sizeof help,
                            "capture a snapshot instead: 'VARIABLE "
                            "%s_snapshot: %s = %s' before the "
                            "spawn, then 'CAPTURE "
                            "%s_snapshot', or send updates "
                            "over a channel",
                            capture->name,
                            freya_type_name(capture->type,
                                            type_buffer,
                                            sizeof type_buffer),
                            capture->name, capture->name);
                        freya_checker_diag_ex(
                            checker, closure->span, FREYA_DIAG_CAPTURE_INVALID,
                            "shared capture across threads", help,
                            "thread_spawn capture of '%s' shares "
                            "a place, which cannot cross to the "
                            "worker heap",
                            capture->name);
                    }
                }
            }
        }
        type = freya_checker_make_type(checker, FREYA_TYPE_JOIN_HANDLE,
                                      expr->span);
        type->elem = arg->return_type;
        return type;
    }
    case FREYA_STD_ASYNC_RECV: {
        FreyaType *arg = arg_types[0];
        FreyaType *type;
        FreyaType *option;
        if (arg == NULL || arg->kind != FREYA_TYPE_CHANNEL) {
            if (arg != NULL && arg->kind != FREYA_TYPE_ERROR) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_CONCURRENCY_ASYNC,
                    "asynchronous::recv expects a Channel OF T, found %s",
                    freya_type_name(arg, name_buffer,
                                    sizeof name_buffer));
            }
            return freya_checker_error_type(checker, expr->span);
        }
        option = freya_checker_make_type(checker, FREYA_TYPE_ENUM,
                                         expr->span);
        option->struct_name = "Maybe";
        FREYA_VEC_PUSH(checker->arena, &option->type_args, FreyaType *,
                       arg->elem);
        type = freya_checker_make_type(checker, FREYA_TYPE_FUTURE,
                                      expr->span);
        type->elem = option;
        return type;
    }
    case FREYA_STD_ASYNC_READ_FILE: {
        FreyaType *type = freya_checker_make_type(
            checker, FREYA_TYPE_FUTURE, expr->span);
        type->elem = std_enum_type(checker, "Result", FREYA_TYPE_STRING,
                                   FREYA_TYPE_STRING, expr->span);
        return type;
    }
    case FREYA_STD_ASYNC_SEND: {
        FreyaType *arg = arg_types[0];
        FreyaType *type;
        if (arg == NULL || arg->kind != FREYA_TYPE_CHANNEL) {
            if (arg != NULL && arg->kind != FREYA_TYPE_ERROR) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_CONCURRENCY_ASYNC,
                    "asynchronous::send expects a Channel OF T, found %s",
                    freya_type_name(arg, name_buffer,
                                    sizeof name_buffer));
            }
            return freya_checker_error_type(checker, expr->span);
        }
        if (arg_types[1] != NULL &&
            !freya_type_equal(arg->elem, arg_types[1])) {
            char held[160];
            char found[160];
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_CONCURRENCY_ASYNC,
                "asynchronous::send value type mismatch: channel "
                "holds %s, found %s",
                freya_type_name(arg->elem, held, sizeof held),
                freya_type_name(arg_types[1], found,
                                sizeof found));
            return freya_checker_error_type(checker, expr->span);
        }
        type = freya_checker_make_type(checker, FREYA_TYPE_FUTURE,
                                       expr->span);
        type->elem =
            freya_checker_make_type(checker, FREYA_TYPE_BOOLEAN,
                                    expr->span);
        return type;
    }
    case FREYA_STD_ASYNC_WRITE_FILE: {
        FreyaType *type = freya_checker_make_type(
            checker, FREYA_TYPE_FUTURE, expr->span);
        type->elem = std_enum_type(checker, "Result", FREYA_TYPE_INTEGER,
                                   FREYA_TYPE_STRING, expr->span);
        return type;
    }
    case FREYA_STD_ASYNC_HTTPS_GET:
    case FREYA_STD_ASYNC_HTTPS_GET_CA:
    case FREYA_STD_ASYNC_HTTP_REQUEST: {
        FreyaType *type = freya_checker_make_type(
            checker, FREYA_TYPE_FUTURE, expr->span);
        type->elem = std_enum_type(checker, "Result",
                                   FREYA_TYPE_STRING,
                                   FREYA_TYPE_STRING, expr->span);
        return type;
    }
    case FREYA_STD_ASYNC_HTTP_REQUEST_FULL: {
        FreyaType *type = freya_checker_make_type(
            checker, FREYA_TYPE_FUTURE, expr->span);
        type->elem = std_http_full_type(checker, expr->span);
        return type;
    }
    case FREYA_STD_ASYNC_TCP_CONNECT:
    case FREYA_STD_ASYNC_TCP_ACCEPT:
    case FREYA_STD_ASYNC_TCP_WRITE:
    case FREYA_STD_ASYNC_TCP_WRITE_BYTES: {
        /* Future<Result OF integer AND string>: the integer is the
           stream handle (connect, accept) or the byte count
           (write, write_bytes), exactly as the synchronous
           builtin returns it to the std/tcp wrapper. */
        FreyaType *type = freya_checker_make_type(
            checker, FREYA_TYPE_FUTURE, expr->span);
        type->elem = std_enum_type(checker, "Result",
                                   FREYA_TYPE_INTEGER,
                                   FREYA_TYPE_STRING, expr->span);
        return type;
    }
    case FREYA_STD_ASYNC_TCP_READ: {
        FreyaType *type = freya_checker_make_type(
            checker, FREYA_TYPE_FUTURE, expr->span);
        type->elem = std_enum_type(checker, "Result",
                                   FREYA_TYPE_STRING,
                                   FREYA_TYPE_STRING, expr->span);
        return type;
    }
    case FREYA_STD_ASYNC_TCP_READ_BYTES: {
        FreyaType *type = freya_checker_make_type(
            checker, FREYA_TYPE_FUTURE, expr->span);
        FreyaType *result = freya_checker_make_type(
            checker, FREYA_TYPE_ENUM, expr->span);
        FreyaType *bytes = freya_checker_make_type(
            checker, FREYA_TYPE_ARRAY, expr->span);
        result->struct_name = "Result";
        bytes->elem = freya_checker_make_type(
            checker, FREYA_TYPE_INTEGER, expr->span);
        FREYA_VEC_PUSH(checker->arena, &result->type_args,
                       FreyaType *, bytes);
        FREYA_VEC_PUSH(checker->arena, &result->type_args,
                       FreyaType *,
                       freya_checker_make_type(
                           checker, FREYA_TYPE_STRING,
                           expr->span));
        type->elem = result;
        return type;
    }
    case FREYA_STD_ASYNC_PROCESS_COMMAND:
    case FREYA_STD_ASYNC_PROCESS_WAIT: {
        /* Future<Result<(status, signal, stdout, stderr,
           timed_out), string>>, as the synchronous builtin
           returns it to the std/process wrapper. */
        FreyaType *type = freya_checker_make_type(
            checker, FREYA_TYPE_FUTURE, expr->span);
        type->elem = std_process_output_type(checker, expr->span);
        return type;
    }
    case FREYA_STD_ASYNC_PROCESS_SPAWN:
    case FREYA_STD_ASYNC_PROCESS_SPAWN_PIPED:
    case FREYA_STD_ASYNC_PROCESS_WRITE_STDIN: {
        /* Future<Result OF integer AND string>: the child handle
           (spawn) or the bytes written (write_stdin). */
        FreyaType *type = freya_checker_make_type(
            checker, FREYA_TYPE_FUTURE, expr->span);
        type->elem = std_enum_type(checker, "Result",
                                   FREYA_TYPE_INTEGER,
                                   FREYA_TYPE_STRING, expr->span);
        return type;
    }
    case FREYA_STD_ASYNC_PROCESS_READ_PIPE: {
        FreyaType *type = freya_checker_make_type(
            checker, FREYA_TYPE_FUTURE, expr->span);
        type->elem =
            std_process_pipe_read_type(checker, expr->span);
        return type;
    }
    case FREYA_STD_FFI_NULL:
    case FREYA_STD_FFI_ALLOC:
    case FREYA_STD_FFI_PTR_ADD:
        if (signature->id != FREYA_STD_FFI_NULL &&
            !checker->in_unsafe) {
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_FFI_UNSAFE_REQUIRED,
                "%s is an FFI pointer operation and must be "
                "inside an unsafe expression",
                signature->public_call);
        }
        return freya_checker_make_type(checker, FREYA_TYPE_PTR,
                                       expr->span);
    case FREYA_STD_FFI_READ_INTEGER:
    case FREYA_STD_FFI_READ_BYTE:
        if (!checker->in_unsafe) {
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_FFI_UNSAFE_REQUIRED,
                "%s dereferences a raw pointer and must be "
                "inside an unsafe expression",
                signature->public_call);
        }
        return freya_checker_make_type(checker, FREYA_TYPE_INTEGER,
                                       expr->span);
    case FREYA_STD_FFI_READ_FLOAT:
        if (!checker->in_unsafe) {
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_FFI_UNSAFE_REQUIRED,
                "%s dereferences a raw pointer and must be "
                "inside an unsafe expression",
                signature->public_call);
        }
        return freya_checker_make_type(checker, FREYA_TYPE_FLOAT,
                                       expr->span);
    case FREYA_STD_FFI_IS_NULL:
        return freya_checker_make_type(checker, FREYA_TYPE_BOOLEAN,
                                       expr->span);
    case FREYA_STD_FFI_CALLBACK: {
        FreyaType *type;
        if (!checker->in_unsafe) {
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_FFI_UNSAFE_REQUIRED,
                "ffi::callback creates a persistent C callback "
                "and must be inside an unsafe expression");
        }
        if (arg_types[0] == NULL ||
            (arg_types[0]->kind != FREYA_TYPE_FUNCTION &&
             arg_types[0]->kind != FREYA_TYPE_PARAM) ||
            (arg_types[0]->kind == FREYA_TYPE_FUNCTION &&
             !freya_checker_extern_type_ok(arg_types[0], 0))) {
            char name_buffer[160];
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_FFI_SIGNATURE,
                "ffi::callback expects a closure whose "
                "parameters and result have C ABI mappings, "
                "found %s",
                arg_types[0] == NULL
                    ? "nothing"
                    : freya_type_name(arg_types[0], name_buffer,
                                      sizeof name_buffer));
            return freya_checker_error_type(checker, expr->span);
        }
        type = freya_checker_make_type(checker, FREYA_TYPE_CALLBACK,
                                       expr->span);
        type->elem = arg_types[0];
        return type;
    }
    case FREYA_STD_FFI_FREE:
    case FREYA_STD_FFI_WRITE_INTEGER:
    case FREYA_STD_FFI_WRITE_FLOAT:
    case FREYA_STD_FFI_WRITE_BYTE:
        if (!checker->in_unsafe) {
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_FFI_UNSAFE_REQUIRED,
                "%s is an FFI pointer operation and must be "
                "inside an unsafe expression",
                signature->public_call);
        }
        return freya_checker_make_type(checker, FREYA_TYPE_VOID,
                                       expr->span);
    default:
        return freya_checker_make_type(checker, FREYA_TYPE_VOID,
                                       expr->span);
    }
    }
}

/* The closed list of plain language builtins: callable with no
   qualifier and no import, like print and len. Every other
   native primitive is builtin::name inside a standard library
   module and reaches user programs through its public wrapper. */
int freya_checker_is_plain_builtin(const char *name) {
    if (name == NULL) {
        return 0;
    }
    static const char *const PLAIN_BUILTINS[] = {
        "exit", "args", "env", "thread_spawn",
    };
    size_t i;
    for (i = 0; i < sizeof PLAIN_BUILTINS / sizeof PLAIN_BUILTINS[0];
         i++) {
        if (strcmp(name, PLAIN_BUILTINS[i]) == 0) {
            return 1;
        }
    }
    return 0;
}

/* The removed std.name access: name the form that replaces it.
   Plain builtins keep their name with no qualifier; a hidden
   primitive points at its public module wrapper. */
void freya_checker_diag_removed_std(FreyaChecker *checker,
                                    FreyaSpan span,
                                    const char *name) {
    char help[256];
    size_t i;
    if (freya_checker_is_plain_builtin(name)) {
        snprintf(help, sizeof help, "write '%s(...)'", name);
        freya_checker_diag_ex(
            checker, span,
                FREYA_DIAG_PARSE_MODULE_ACCESS, "module access uses '::'", help,
            "'std.%s' is not valid: '%s' is a plain builtin, "
            "called with no qualifier",
            name, name);
        return;
    }
    for (i = 0; i < sizeof STD_SIGNATURES / sizeof STD_SIGNATURES[0];
         i++) {
        if (strcmp(STD_SIGNATURES[i].name, name) == 0 &&
            STD_SIGNATURES[i].public_module != NULL) {
            snprintf(help, sizeof help,
                     "FROM std IMPORT %s and call %s(...)",
                     STD_SIGNATURES[i].public_module,
                     STD_SIGNATURES[i].public_call);
            freya_checker_diag_ex(
                checker, span,
                    FREYA_DIAG_PARSE_MODULE_ACCESS,
                    "module access uses '::'", help,
                "'std.%s' is not valid: module access uses '::' "
                "through an imported alias",
                name);
            return;
        }
    }
    freya_checker_diag_ex(
        checker, span,
            FREYA_DIAG_PARSE_MODULE_ACCESS, "module access uses '::'",
        "FROM std IMPORT a module and call 'alias::name(...)'",
        "'std.%s' is not valid: module access uses '::' through "
        "an imported alias",
        name);
}
