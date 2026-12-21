#include "checker/internal.h"

/* Call argument resolution: named arguments, literal defaults, and
   variadic packing for named functions and impl methods.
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
        type_params->count > 0 &&
        type_args->count == type_params->count) {
        return freya_checker_substitute_type(checker, param->type,
                                             type_params, type_args);
    }
    return param->type;
}

static void check_one_arg(FreyaChecker *checker, FreyaExpr *arg,
                          FreyaType *expected, int allow_callback) {
    FreyaType *actual = freya_checker_check_expr(checker, arg, expected);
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
                checker, expr->span,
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
                    checker, arg->span,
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
                        checker, arg->span,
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
                    checker, arg->span,
                    "unknown argument name '%s' for %s '%s'", name,
                    callee_kind, callee_name);
                freya_checker_check_expr(checker, arg, NULL);
            }
            continue;
        }
        if (seen_named) {
            freya_checker_diag(
                checker, arg->span,
                "positional argument follows a named argument in "
                "call to %s '%s'; named arguments must come last",
                callee_kind, callee_name);
        }
        if (positional < fixed) {
            if (slots[positional] != NULL) {
                const FreyaParam *param = (const FreyaParam *)freya_vec_get(
                    params, offset + positional);
                freya_checker_diag(
                    checker, arg->span,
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
                    checker, expr->span,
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
                    checker, expr->span,
                    "missing argument for parameter '%s' of %s '%s'",
                    param->name, callee_kind, callee_name);
                continue;
            }
        }
        check_one_arg(checker, slots[i],
                      expected_param_type(checker, param, type_params,
                                          type_args),
                      allow_callback);
    }
    if (variadic) {
        FreyaType *elem = expected_param_type(checker, last, type_params,
                                              type_args);
        for (i = 0; i < variadic_args.count; i++) {
            check_one_arg(
                checker,
                *(FreyaExpr **)freya_vec_get(&variadic_args, i), elem,
                0);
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

/* Native primitives, called from standard library modules
   under the namespace of the module that owns them:
   crypto::sha256, fs::read_file, tcp::connect, and so on, with
   no redundant prefix in the primitive name. The loader
   resolves a qualified call whose qualifier is neither an
   import alias nor a local type into a call carrying the
   qualifier in module_alias; this table is the single source
   of truth that maps (owner, primitive) to the native id and
   to the public wrapper a user program calls instead. An
   import alias or a local type of the same spelling takes
   precedence in the loader, so a primitive call inside its
   owning module never recurses into the public wrapper of
   the same name, and the same spelling in a user program
   without the import reaches the guidance diagnostics below
   instead of the primitive.

   Primitive access is a standard-library-wide capability,
   not a per-module one: the owner namespace names which
   module owns the signature, and the checker restricts
   primitive calls to standard library modules. A standard
   library module may therefore call another owner's
   primitive directly (std/https stringifies and parses JSON
   through json::stringify and json::parse) without importing
   the public wrapper solely for internal use; the wrapper
   adds no policy the primitive lacks. A wrong owner is still
   diagnosed, naming the owning namespace.

   The closed list of language builtins with no owner (args,
   env, exit, spawn, block_on, channel, thread_spawn) stays
   plain names callable from user programs, like print and
   len. Every owned primitive is hidden behind its public
   std/<owner> wrapper. Signatures are fixed; file errors are
   Result values, never runtime errors. exit diverges: its
   type is the expected type when one is known, void
   otherwise. */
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
    /* Owning module namespace, or NULL for a plain language
       builtin. The public wrapper lives in std/<owner> under
       the conventional alias. */
    const char *owner;
    /* Primitive name inside the owner namespace, with no
       redundant prefix: sha256 in crypto, read_file in fs. */
    const char *primitive;
    /* Removed redundant spelling (crypto_sha256), kept only
       so diagnostics for old spellings can name the owner. */
    const char *legacy;
    FreyaStdFn id;
    size_t argc;
    FreyaTypeKind params[FREYA_STD_MAX_PARAMS];
    unsigned any_mask; /* bit i: parameter i accepts any type */
    /* Public replacement for a hidden primitive: the call a
       user program writes after importing std/<owner> as
       <owner>. NULL for a plain language builtin. */
    const char *public_call;
} StdSignature;

static const StdSignature STD_SIGNATURES[] = {
    {"fs", "read_file", "read_file", FREYA_STD_READ_FILE, 1,
     {FREYA_TYPE_STRING, 0, 0}, 0, "fs::read"},
    {"fs", "write_file", "write_file", FREYA_STD_WRITE_FILE, 2,
     {FREYA_TYPE_STRING, FREYA_TYPE_STRING, 0}, 0, "fs::write"},
    {"io", "read_line", "read_line", FREYA_STD_READ_LINE, 0,
     {0, 0, 0}, 0, "io::read_line"},
    {NULL, "args", "args", FREYA_STD_ARGS, 0, {0, 0, 0}, 0, NULL},
    {NULL, "env", "env", FREYA_STD_ENV, 1,
     {FREYA_TYPE_STRING, 0, 0}, 0, NULL},
    {"time", "now", "time_now", FREYA_STD_TIME_NOW, 0,
     {0, 0, 0}, 0, "time::now"},
    {"time", "sleep_ms", "sleep_ms", FREYA_STD_SLEEP_MS, 1,
     {FREYA_TYPE_INT, 0, 0}, 0, "time::sleep_ms"},
    {"random", "seed", "random_seed", FREYA_STD_RANDOM_SEED, 1,
     {FREYA_TYPE_INT, 0, 0}, 0, "random::seed"},
    {"random", "int", "random_int", FREYA_STD_RANDOM_INT, 2,
     {FREYA_TYPE_INT, FREYA_TYPE_INT, 0}, 0, "random::int"},
    {NULL, "exit", "exit", FREYA_STD_EXIT, 1,
     {FREYA_TYPE_INT, 0, 0}, 0, NULL},
    {"strings", "from_bytes", "string_from_bytes",
     FREYA_STD_STRING_FROM_BYTES, 1, {FREYA_TYPE_ARRAY, 0, 0}, 0,
     "strings::from_bytes"},
    {"json", "parse", "json_parse", FREYA_STD_JSON_PARSE, 1,
     {FREYA_TYPE_STRING, 0, 0}, 0, "json::parse"},
    {"json", "stringify", "json_stringify", FREYA_STD_JSON_STRINGIFY, 1,
     {FREYA_TYPE_ENUM, 0, 0}, 0, "json::stringify"},
    {"fs", "read_text_file", "read_text_file", FREYA_STD_READ_TEXT_FILE, 1,
     {FREYA_TYPE_STRING, 0, 0}, 0, "fs::read_text"},
    {"fs", "write_text_file", "write_text_file",
     FREYA_STD_WRITE_TEXT_FILE, 2, {FREYA_TYPE_STRING, FREYA_TYPE_STRING, 0}, 0,
     "fs::write_text"},
    {"reflect", "type_names", "reflect_type_names",
     FREYA_STD_REFLECT_TYPE_NAMES, 0, {0, 0, 0}, 0,
     "reflect::type_names"},
    {"reflect", "type_info", "reflect_type_info",
     FREYA_STD_REFLECT_TYPE_INFO, 1, {FREYA_TYPE_STRING, 0, 0}, 0,
     "reflect::type_info"},
    {"reflect", "type_name", "reflect_type_name",
     FREYA_STD_REFLECT_TYPE_NAME, 1, {0, 0, 0}, 1,
     "reflect::type_name<T>"},
    {"reflect", "get_field", "reflect_get_field",
     FREYA_STD_REFLECT_GET_FIELD, 2, {0, FREYA_TYPE_STRING, 0}, 1,
     "reflect::get_field<T>"},
    {"reflect", "call_dyn", "reflect_call_dyn",
     FREYA_STD_REFLECT_CALL_DYN, 3, {0, FREYA_TYPE_STRING, FREYA_TYPE_ARRAY}, 1,
     "reflect::call_dyn<T>"},
    {"reflect", "to_json", "reflect_to_json", FREYA_STD_REFLECT_TO_JSON, 1,
     {0, 0, 0}, 1, "reflect::to_json<T>"},
    {"reflect", "from_json", "reflect_from_json",
     FREYA_STD_REFLECT_FROM_JSON, 1, {FREYA_TYPE_ENUM, 0, 0}, 0,
     "reflect::from_json<T>"},
    {"async", "sleep", "async_sleep", FREYA_STD_ASYNC_SLEEP, 1,
     {FREYA_TYPE_INT, 0, 0}, 0, "async::sleep"},
    {"async", "yield_now", "async_yield", FREYA_STD_ASYNC_YIELD, 0,
     {0, 0, 0}, 0, "async::yield_now"},
    {NULL, "spawn", "spawn", FREYA_STD_SPAWN, 1, {0, 0, 0}, 1, NULL},
    {NULL, "block_on", "block_on", FREYA_STD_BLOCK_ON, 1,
     {0, 0, 0}, 1, NULL},
    {NULL, "channel", "channel", FREYA_STD_CHANNEL, 1,
     {FREYA_TYPE_INT, 0, 0}, 0, NULL},
    {NULL, "thread_spawn", "thread_spawn", FREYA_STD_THREAD_SPAWN, 1,
     {0, 0, 0}, 1, NULL},
    {"async", "recv", "async_recv", FREYA_STD_ASYNC_RECV, 1,
     {0, 0, 0}, 1, "async::recv<T>"},
    {"fs", "read_async", "async_read_file", FREYA_STD_ASYNC_READ_FILE, 1,
     {FREYA_TYPE_STRING, 0, 0}, 0, "fs::read_async"},
    {"async", "send", "async_send", FREYA_STD_ASYNC_SEND, 2,
     {0, 0, 0}, 3, "async::send<T>"},
    {"fs", "write_async", "async_write_file", FREYA_STD_ASYNC_WRITE_FILE, 2,
     {FREYA_TYPE_STRING, FREYA_TYPE_STRING, 0}, 0, "fs::write_async"},
    {"ffi", "null", "ffi_null", FREYA_STD_FFI_NULL, 0,
     {0, 0, 0}, 0, "ffi::null"},
    {"ffi", "alloc", "ffi_alloc", FREYA_STD_FFI_ALLOC, 1,
     {FREYA_TYPE_INT, 0, 0}, 0, "ffi::alloc"},
    {"ffi", "free", "ffi_free", FREYA_STD_FFI_FREE, 1,
     {FREYA_TYPE_PTR, 0, 0}, 0, "ffi::free"},
    {"ffi", "ptr_add", "ffi_ptr_add", FREYA_STD_FFI_PTR_ADD, 2,
     {FREYA_TYPE_PTR, FREYA_TYPE_INT, 0}, 0, "ffi::ptr_add"},
    {"ffi", "read_int", "ffi_read_int", FREYA_STD_FFI_READ_INT, 1,
     {FREYA_TYPE_PTR, 0, 0}, 0, "ffi::read_int"},
    {"ffi", "write_int", "ffi_write_int", FREYA_STD_FFI_WRITE_INT, 2,
     {FREYA_TYPE_PTR, FREYA_TYPE_INT, 0}, 0, "ffi::write_int"},
    {"ffi", "read_float", "ffi_read_float", FREYA_STD_FFI_READ_FLOAT, 1,
     {FREYA_TYPE_PTR, 0, 0}, 0, "ffi::read_float"},
    {"ffi", "write_float", "ffi_write_float", FREYA_STD_FFI_WRITE_FLOAT, 2,
     {FREYA_TYPE_PTR, FREYA_TYPE_FLOAT, 0}, 0, "ffi::write_float"},
    {"ffi", "read_byte", "ffi_read_byte", FREYA_STD_FFI_READ_BYTE, 1,
     {FREYA_TYPE_PTR, 0, 0}, 0, "ffi::read_byte"},
    {"ffi", "write_byte", "ffi_write_byte", FREYA_STD_FFI_WRITE_BYTE, 2,
     {FREYA_TYPE_PTR, FREYA_TYPE_INT, 0}, 0, "ffi::write_byte"},
    {"ffi", "is_null", "ffi_is_null", FREYA_STD_FFI_IS_NULL, 1,
     {FREYA_TYPE_PTR, 0, 0}, 0, "ffi::is_null"},
    {"ffi", "callback", "ffi_callback", FREYA_STD_FFI_CALLBACK, 1,
     {0, 0, 0}, 1, "ffi::callback<F>"},
    {"fs", "exists", "fs_exists", FREYA_STD_FS_EXISTS, 1,
     {FREYA_TYPE_STRING, 0, 0}, 0, "fs::exists"},
    {"fs", "remove", "fs_remove", FREYA_STD_FS_REMOVE, 1,
     {FREYA_TYPE_STRING, 0, 0}, 0, "fs::remove"},
    {"fs", "mkdir", "fs_mkdir", FREYA_STD_FS_MKDIR, 1,
     {FREYA_TYPE_STRING, 0, 0}, 0, "fs::mkdir"},
    {"fs", "read_dir", "fs_read_dir", FREYA_STD_FS_READ_DIR, 1,
     {FREYA_TYPE_STRING, 0, 0}, 0, "fs::read_dir"},
    {"env", "set", "env_set", FREYA_STD_ENV_SET, 2,
     {FREYA_TYPE_STRING, FREYA_TYPE_STRING, 0}, 0, "env::set"},
    {"process", "run", "process_run", FREYA_STD_PROCESS_RUN, 1,
     {FREYA_TYPE_STRING, 0, 0}, 0, "process::run_shell"},
    {"crypto", "sha256", "crypto_sha256", FREYA_STD_CRYPTO_SHA256, 1,
     {FREYA_TYPE_STRING, 0, 0}, 0, "crypto::sha256"},
    {"crypto", "hmac_sha256", "crypto_hmac_sha256",
     FREYA_STD_CRYPTO_HMAC_SHA256, 2,
     {FREYA_TYPE_STRING, FREYA_TYPE_STRING, 0}, 0,
     "crypto::hmac_sha256"},
    {"crypto", "random_bytes", "random_bytes", FREYA_STD_RANDOM_BYTES, 1,
     {FREYA_TYPE_INT, 0, 0}, 0, "crypto::random_bytes"},
    {"tcp", "connect", "tcp_connect", FREYA_STD_TCP_CONNECT, 2,
     {FREYA_TYPE_STRING, FREYA_TYPE_INT, 0}, 0, "tcp::TcpStream::connect"},
    {"tcp", "listen", "tcp_listen", FREYA_STD_TCP_LISTEN, 1,
     {FREYA_TYPE_INT, 0, 0}, 0, "tcp::TcpListener::bind"},
    {"tcp", "accept", "tcp_accept", FREYA_STD_TCP_ACCEPT, 1,
     {FREYA_TYPE_INT, 0, 0}, 0, "listener::accept"},
    {"tcp", "read", "tcp_read", FREYA_STD_TCP_READ, 2,
     {FREYA_TYPE_INT, FREYA_TYPE_INT, 0}, 0, "stream::read"},
    {"tcp", "write", "tcp_write", FREYA_STD_TCP_WRITE, 2,
     {FREYA_TYPE_INT, FREYA_TYPE_STRING, 0}, 0, "stream::write"},
    {"tcp", "close", "tcp_close", FREYA_STD_TCP_CLOSE, 1,
     {FREYA_TYPE_INT, 0, 0}, 0, "stream::close"},
    {"https", "get_any_scheme", "http_get", FREYA_STD_HTTP_GET, 1,
     {FREYA_TYPE_STRING, 0, 0}, 0, "https::get_any_scheme"},
    {"strings", "reverse", "string_reverse", FREYA_STD_STRING_REVERSE, 1,
     {FREYA_TYPE_STRING, 0, 0}, 0, "strings::reverse"},
    {"strings", "count", "string_count",
     FREYA_STD_STRING_COUNT, 2,
     {FREYA_TYPE_STRING, FREYA_TYPE_STRING, 0}, 0,
     "strings::count_occurrences"},
    {"https", "get", "https_get", FREYA_STD_HTTPS_GET, 1,
     {FREYA_TYPE_STRING, 0, 0}, 0, "https::get"},
    {"https", "get_ca", "https_get_ca", FREYA_STD_HTTPS_GET_CA, 2,
     {FREYA_TYPE_STRING, FREYA_TYPE_STRING, 0}, 0, "https::get_ca"},
    {"https", "get_async", "async_https_get", FREYA_STD_ASYNC_HTTPS_GET, 1,
     {FREYA_TYPE_STRING, 0, 0}, 0, "https::get_async"},
    {"https", "get_ca_async", "async_https_get_ca",
     FREYA_STD_ASYNC_HTTPS_GET_CA, 2,
     {FREYA_TYPE_STRING, FREYA_TYPE_STRING, 0}, 0,
     "https::get_ca_async"},
    {"https", "request", "http_request", FREYA_STD_HTTP_REQUEST, 21,
     {FREYA_TYPE_STRING, FREYA_TYPE_STRING, FREYA_TYPE_ARRAY,
      FREYA_TYPE_STRING, FREYA_TYPE_INT, FREYA_TYPE_BOOL,
      FREYA_TYPE_STRING, FREYA_TYPE_STRING, FREYA_TYPE_STRING,
      FREYA_TYPE_STRING, FREYA_TYPE_BOOL, FREYA_TYPE_INT, FREYA_TYPE_INT,
      FREYA_TYPE_INT, FREYA_TYPE_STRING, FREYA_TYPE_STRING,
      FREYA_TYPE_STRING, FREYA_TYPE_STRING, FREYA_TYPE_BOOL,
      FREYA_TYPE_ARRAY, FREYA_TYPE_BOOL},
     0, "https::request"},
    {"https", "request_async", "async_http_request",
     FREYA_STD_ASYNC_HTTP_REQUEST, 21,
     {FREYA_TYPE_STRING, FREYA_TYPE_STRING, FREYA_TYPE_ARRAY,
      FREYA_TYPE_STRING, FREYA_TYPE_INT, FREYA_TYPE_BOOL,
      FREYA_TYPE_STRING, FREYA_TYPE_STRING, FREYA_TYPE_STRING,
      FREYA_TYPE_STRING, FREYA_TYPE_BOOL, FREYA_TYPE_INT, FREYA_TYPE_INT,
      FREYA_TYPE_INT, FREYA_TYPE_STRING, FREYA_TYPE_STRING,
      FREYA_TYPE_STRING, FREYA_TYPE_STRING, FREYA_TYPE_BOOL,
      FREYA_TYPE_ARRAY, FREYA_TYPE_BOOL},
     0, "https::request_async"},
    {"https", "request_full", "http_request_full",
     FREYA_STD_HTTP_REQUEST_FULL, 21,
     {FREYA_TYPE_STRING, FREYA_TYPE_STRING, FREYA_TYPE_ARRAY,
      FREYA_TYPE_STRING, FREYA_TYPE_INT, FREYA_TYPE_BOOL,
      FREYA_TYPE_STRING, FREYA_TYPE_STRING, FREYA_TYPE_STRING,
      FREYA_TYPE_STRING, FREYA_TYPE_BOOL, FREYA_TYPE_INT, FREYA_TYPE_INT,
      FREYA_TYPE_INT, FREYA_TYPE_STRING, FREYA_TYPE_STRING,
      FREYA_TYPE_STRING, FREYA_TYPE_STRING, FREYA_TYPE_BOOL,
      FREYA_TYPE_ARRAY, FREYA_TYPE_BOOL},
     0, "https::request_full"},
    {"https", "request_full_async", "async_http_request_full",
     FREYA_STD_ASYNC_HTTP_REQUEST_FULL, 21,
     {FREYA_TYPE_STRING, FREYA_TYPE_STRING, FREYA_TYPE_ARRAY,
      FREYA_TYPE_STRING, FREYA_TYPE_INT, FREYA_TYPE_BOOL,
      FREYA_TYPE_STRING, FREYA_TYPE_STRING, FREYA_TYPE_STRING,
      FREYA_TYPE_STRING, FREYA_TYPE_BOOL, FREYA_TYPE_INT, FREYA_TYPE_INT,
      FREYA_TYPE_INT, FREYA_TYPE_STRING, FREYA_TYPE_STRING,
      FREYA_TYPE_STRING, FREYA_TYPE_STRING, FREYA_TYPE_BOOL,
      FREYA_TYPE_ARRAY, FREYA_TYPE_BOOL},
     0, "https::request_full_async"},
};

static const StdSignature *find_primitive(const char *owner,
                                          const char *primitive) {
    size_t i;
    for (i = 0; i < sizeof STD_SIGNATURES / sizeof STD_SIGNATURES[0];
         i++) {
        const StdSignature *candidate = &STD_SIGNATURES[i];
        if ((candidate->owner == NULL) == (owner == NULL) &&
            (owner == NULL ||
             strcmp(candidate->owner, owner) == 0) &&
            strcmp(candidate->primitive, primitive) == 0) {
            return candidate;
        }
    }
    return NULL;
}

/* The signature a removed spelling named: the redundant
   prefixed name (crypto_sha256), or a primitive name that
   belongs to exactly one owner. Used only to point old or
   misqualified spellings at the owning module; it never
   makes the spelling callable. */
static const StdSignature *find_removed_spelling(const char *name) {
    const StdSignature *unique = NULL;
    size_t i;
    for (i = 0; i < sizeof STD_SIGNATURES / sizeof STD_SIGNATURES[0];
         i++) {
        if (strcmp(STD_SIGNATURES[i].legacy, name) == 0) {
            return &STD_SIGNATURES[i];
        }
    }
    for (i = 0; i < sizeof STD_SIGNATURES / sizeof STD_SIGNATURES[0];
         i++) {
        if (strcmp(STD_SIGNATURES[i].primitive, name) == 0) {
            if (unique != NULL) {
                return NULL;
            }
            unique = &STD_SIGNATURES[i];
        }
    }
    return unique;
}

static int is_primitive_owner(const char *alias) {
    size_t i;
    for (i = 0; i < sizeof STD_SIGNATURES / sizeof STD_SIGNATURES[0];
         i++) {
        if (STD_SIGNATURES[i].owner != NULL &&
            strcmp(STD_SIGNATURES[i].owner, alias) == 0) {
            return 1;
        }
    }
    return 0;
}

static void import_help(const StdSignature *signature, char *help,
                        size_t size) {
    snprintf(help, size,
             "import \"std/%s\" as %s and call %s(...)",
             signature->owner, signature->owner,
             signature->public_call);
}

static FreyaType *check_args_unresolved(FreyaChecker *checker,
                                        FreyaExpr *expr) {
    size_t i;
    for (i = 0; i < expr->args.count; i++) {
        freya_checker_check_expr(
            checker, *(FreyaExpr **)freya_vec_get(&expr->args, i),
            NULL);
    }
    return freya_checker_make_type(checker, FREYA_TYPE_ERROR,
                                   expr->span);
}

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

/* Result<(int, string[], string), string>: the full HTTP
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
                   freya_checker_make_type(checker, FREYA_TYPE_INT,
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

FreyaType *freya_checker_check_std_call(FreyaChecker *checker,
                                        FreyaExpr *expr,
                                        FreyaType *expected) {
    const char *alias = expr->module_alias;
    const char *name = expr->left->text;
    const StdSignature *signature = NULL;
    char display[128];
    size_t i;
    freya_checker_reject_named_args(
        checker, expr,
        alias == NULL ? "a builtin function" : "a native primitive");
    if (alias == NULL) {
        /* A plain language builtin, called with no qualifier. */
        signature = find_primitive(NULL, name);
    } else if (strcmp(alias, "builtin") == 0) {
        /* The removed catch-all namespace: name the owning
           module and its public wrapper, never the removed
           spelling as a callable form. */
        signature = find_removed_spelling(name);
        if (signature != NULL && signature->owner != NULL) {
            char help[256];
            import_help(signature, help, sizeof help);
            freya_checker_diag_ex(
                checker, expr->span, "no such namespace", help,
                "there is no 'builtin' namespace; use '%s' from "
                "\"std/%s\"",
                signature->public_call, signature->owner);
        } else if (signature != NULL) {
            char help[128];
            snprintf(help, sizeof help, "write '%s(...)'",
                     signature->primitive);
            freya_checker_diag_ex(
                checker, expr->span, "no such namespace", help,
                "there is no 'builtin' namespace; '%s' is a plain "
                "builtin, called with no qualifier",
                signature->primitive);
        } else {
            const char *names[128];
            size_t name_count =
                sizeof STD_SIGNATURES / sizeof STD_SIGNATURES[0];
            const char *suggestion;
            size_t k;
            if (name_count > 128) {
                name_count = 128;
            }
            for (k = 0; k < name_count; k++) {
                names[k] = STD_SIGNATURES[k].legacy;
            }
            suggestion =
                freya_checker_suggest_candidate(name, names,
                                                name_count);
            if (suggestion != NULL) {
                signature = find_removed_spelling(suggestion);
            }
            if (signature != NULL && signature->owner != NULL) {
                char help[256];
                import_help(signature, help, sizeof help);
                freya_checker_diag_ex(
                    checker, expr->span, "no such function", help,
                    "unknown function '%s'; did you mean '%s' from "
                    "\"std/%s\"?",
                    name, signature->public_call, signature->owner);
                /* The suggestion is guidance only; the written
                   call stays unresolved. */
                return check_args_unresolved(checker, expr);
            }
            if (signature != NULL) {
                char help[128];
                snprintf(help, sizeof help, "did you mean '%s'?",
                         signature->primitive);
                freya_checker_diag_ex(
                    checker, expr->span, "no such function", help,
                    "unknown function '%s'; did you mean '%s'?",
                    name, signature->primitive);
                return check_args_unresolved(checker, expr);
            }
            freya_checker_diag_ex(
                checker, expr->span, "no such namespace",
                "import a std module and call 'alias::name(...)'",
                "unknown function '%s'; there is no 'builtin' "
                "namespace",
                name);
            return check_args_unresolved(checker, expr);
        }
    } else if (is_primitive_owner(alias)) {
        signature = find_primitive(alias, name);
        if (signature != NULL && !checker->in_stdlib_module) {
            char help[256];
            import_help(signature, help, sizeof help);
            freya_checker_diag_ex(
                checker, expr->span, "module not imported", help,
                "cannot call '%s::%s' without importing "
                "\"std/%s\" as %s",
                alias, name, signature->owner, signature->owner);
        } else if (signature == NULL) {
            const StdSignature *other = find_removed_spelling(name);
            if (other != NULL && other->owner == NULL) {
                char help[128];
                snprintf(help, sizeof help, "write '%s(...)'",
                         other->primitive);
                freya_checker_diag_ex(
                    checker, expr->span, "plain builtin", help,
                    "'%s' is a plain builtin, called with no "
                    "qualifier",
                    other->primitive);
                signature = other;
            } else if (other != NULL &&
                       strcmp(other->owner, alias) == 0) {
                if (checker->in_stdlib_module) {
                    char help[160];
                    snprintf(help, sizeof help,
                             "write '%s::%s(...)'", other->owner,
                             other->primitive);
                    freya_checker_diag_ex(
                        checker, expr->span, "redundant prefix",
                        help,
                        "the primitive is '%s::%s', without the "
                        "redundant prefix",
                        other->owner, other->primitive);
                } else {
                    char help[256];
                    import_help(other, help, sizeof help);
                    freya_checker_diag_ex(
                        checker, expr->span, "module not imported",
                        help,
                        "cannot call '%s::%s' without importing "
                        "\"std/%s\" as %s",
                        alias, name, other->owner, other->owner);
                }
                signature = other;
            } else if (other != NULL) {
                if (checker->in_stdlib_module) {
                    char help[160];
                    snprintf(help, sizeof help,
                             "write '%s::%s(...)'", other->owner,
                             other->primitive);
                    freya_checker_diag_ex(
                        checker, expr->span, "wrong namespace",
                        help,
                        "'%s' belongs to the '%s' namespace, not "
                        "'%s'",
                        other->primitive, other->owner, alias);
                } else {
                    char help[256];
                    import_help(other, help, sizeof help);
                    freya_checker_diag_ex(
                        checker, expr->span, "wrong namespace",
                        help,
                        "'%s::%s' is not part of the public "
                        "surface; use '%s' from \"std/%s\"",
                        alias, name, other->public_call,
                        other->owner);
                }
                signature = other;
            } else {
                const char *names[128];
                const StdSignature *near = NULL;
                size_t name_count = 0;
                const char *suggestion;
                size_t k;
                for (k = 0;
                     k < sizeof STD_SIGNATURES /
                             sizeof STD_SIGNATURES[0];
                     k++) {
                    if (STD_SIGNATURES[k].owner != NULL &&
                        strcmp(STD_SIGNATURES[k].owner, alias) ==
                            0 &&
                        name_count < 128) {
                        names[name_count++] =
                            STD_SIGNATURES[k].primitive;
                    }
                }
                suggestion = freya_checker_suggest_candidate(
                    name, names, name_count);
                if (suggestion != NULL) {
                    near = find_primitive(alias, suggestion);
                }
                if (near != NULL && checker->in_stdlib_module) {
                    char help[160];
                    snprintf(help, sizeof help,
                             "did you mean '%s::%s'?", alias,
                             near->primitive);
                    freya_checker_diag_ex(
                        checker, expr->span, "no such primitive",
                        help,
                        "unknown primitive '%s::%s'; did you mean "
                        "'%s::%s'?",
                        alias, name, alias, near->primitive);
                } else if (near != NULL) {
                    char help[256];
                    import_help(near, help, sizeof help);
                    freya_checker_diag_ex(
                        checker, expr->span, "no such function",
                        help,
                        "unknown function '%s::%s'; did you mean "
                        "'%s' from \"std/%s\"?",
                        alias, name, near->public_call, alias);
                } else if (checker->in_stdlib_module) {
                    freya_checker_diag_ex(
                        checker, expr->span, "no such primitive",
                        NULL, "unknown primitive '%s::%s'", alias,
                        name);
                } else {
                    char help[192];
                    snprintf(help, sizeof help,
                             "import \"std/%s\" as %s", alias,
                             alias);
                    freya_checker_diag_ex(
                        checker, expr->span, "module not imported",
                        help,
                        "cannot call '%s::%s' without importing "
                        "\"std/%s\" as %s",
                        alias, name, alias, alias);
                }
                return check_args_unresolved(checker, expr);
            }
        }
    } else {
        const StdSignature *other = find_removed_spelling(name);
        if (other != NULL && other->owner != NULL) {
            if (checker->in_stdlib_module) {
                char help[160];
                snprintf(help, sizeof help, "write '%s::%s(...)'",
                         other->owner, other->primitive);
                freya_checker_diag_ex(
                    checker, expr->span, "unknown namespace", help,
                    "unknown namespace '%s'; '%s' belongs to the "
                    "'%s' namespace",
                    alias, other->primitive, other->owner);
            } else {
                char help[256];
                import_help(other, help, sizeof help);
                freya_checker_diag_ex(
                    checker, expr->span, "unknown module", help,
                    "unknown module '%s'; use '%s' from "
                    "\"std/%s\"",
                    alias, other->public_call, other->owner);
            }
            signature = other;
        } else {
            freya_checker_diag(checker, expr->span,
                               "unknown module '%s'", alias);
            return check_args_unresolved(checker, expr);
        }
    }
    if (signature == NULL) {
        return check_args_unresolved(checker, expr);
    }
    if (signature->owner != NULL) {
        snprintf(display, sizeof display, "%s::%s",
                 signature->owner, signature->primitive);
        /* The marker that travels through the AST and IR is
           the owning namespace, whatever qualifier was
           written; a diagnosed call never reaches a backend. */
        expr->module_alias = signature->owner;
    } else {
        snprintf(display, sizeof display, "%s",
                 signature->primitive);
        expr->module_alias = NULL;
    }
    if (expr->type_args.count > 0 &&
        signature->id != FREYA_STD_REFLECT_FROM_JSON &&
        signature->id != FREYA_STD_CHANNEL) {
        freya_checker_diag(checker, expr->span,
                           "'%s' is not generic", display);
    }
    expr->std_id = signature->id;
    if (expr->args.count != signature->argc) {
        freya_checker_diag(checker, expr->span,
                           "%s expects %zu argument(s), found %zu",
                           display, signature->argc,
                           expr->args.count);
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
            if (signature->id == FREYA_STD_STRING_FROM_BYTES) {
                param->elem = freya_checker_make_type(
                    checker, FREYA_TYPE_INT, expr->span);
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
            if (signature->id == FREYA_STD_REFLECT_CALL_DYN && i == 2) {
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
        return std_enum_type(checker, "Result", FREYA_TYPE_INT,
                             FREYA_TYPE_STRING, expr->span);
    case FREYA_STD_STRING_COUNT:
        return freya_checker_make_type(checker, FREYA_TYPE_INT,
                                       expr->span);
    case FREYA_STD_FS_EXISTS:
        return freya_checker_make_type(checker, FREYA_TYPE_BOOL,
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
    case FREYA_STD_STRING_REVERSE:
    case FREYA_STD_CRYPTO_SHA256:
    case FREYA_STD_CRYPTO_HMAC_SHA256:
    case FREYA_STD_RANDOM_BYTES:
        return freya_checker_make_type(checker, FREYA_TYPE_STRING,
                                       expr->span);
    case FREYA_STD_TCP_READ:
    case FREYA_STD_HTTP_GET:
    case FREYA_STD_HTTPS_GET:
    case FREYA_STD_HTTPS_GET_CA:
    case FREYA_STD_HTTP_REQUEST:
        return std_enum_type(checker, "Result", FREYA_TYPE_STRING,
                             FREYA_TYPE_STRING, expr->span);
    case FREYA_STD_HTTP_REQUEST_FULL:
        return std_http_full_type(checker, expr->span);
    case FREYA_STD_ENV_SET:
    case FREYA_STD_TCP_CLOSE:
        return freya_checker_make_type(checker, FREYA_TYPE_VOID,
                                       expr->span);
    case FREYA_STD_READ_LINE:
    case FREYA_STD_ENV:
        return std_enum_type(checker, "Option", FREYA_TYPE_STRING,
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
    case FREYA_STD_REFLECT_CALL_DYN:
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
                checker, expr->span,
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
    case FREYA_STD_RANDOM_INT:
        return freya_checker_make_type(checker, FREYA_TYPE_INT, expr->span);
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
    case FREYA_STD_SPAWN: {
        FreyaType *arg = arg_types[0];
        FreyaType *type;
        if (arg == NULL || arg->kind != FREYA_TYPE_FUTURE) {
            if (arg != NULL && arg->kind != FREYA_TYPE_ERROR) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, expr->span,
                    "spawn expects a Future<T>, found %s",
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
    case FREYA_STD_BLOCK_ON: {
        FreyaType *arg = arg_types[0];
        if (checker->in_async) {
            freya_checker_diag(
                checker, expr->span,
                "block_on inside an async function would "
                "deadlock the event loop; await the future instead");
        }
        if (arg == NULL ||
            (arg->kind != FREYA_TYPE_FUTURE &&
             arg->kind != FREYA_TYPE_TASK)) {
            if (arg != NULL && arg->kind != FREYA_TYPE_ERROR) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, expr->span,
                    "block_on expects a Future<T> or Task<T>, "
                    "found %s",
                    freya_type_name(arg, name_buffer,
                                    sizeof name_buffer));
            }
            return freya_checker_error_type(checker, expr->span);
        }
        return arg->elem;
    }
    case FREYA_STD_CHANNEL: {
        FreyaType *type = freya_checker_make_type(
            checker, FREYA_TYPE_CHANNEL, expr->span);
        if (expr->type_args.count != 1) {
            freya_checker_diag(
                checker, expr->span,
                "channel expects exactly one type argument, "
                "as in channel<int>(16); capacity 0 is "
                "unbounded");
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
                    freya_checker_nontransferable_kind(type->elem);
                if (blocked != NULL) {
                    freya_checker_diag(
                        checker, expr->span,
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
                    checker, expr->span,
                    "thread_spawn expects fn() -> T, found %s; "
                    "capture channels and values in the closure",
                    freya_type_name(arg, name_buffer,
                                    sizeof name_buffer));
            }
            return freya_checker_error_type(checker, expr->span);
        }
        {
            const char *blocked =
                freya_checker_nontransferable_kind(arg->return_type);
            if (blocked != NULL) {
                freya_checker_diag(
                    checker, expr->span,
                    "a thread cannot return a %s value; it names "
                    "suspended execution in the worker heap - "
                    "return data or send it over a channel",
                    blocked);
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
                    checker, expr->span,
                    "async::recv expects a Channel<T>, found %s",
                    freya_type_name(arg, name_buffer,
                                    sizeof name_buffer));
            }
            return freya_checker_error_type(checker, expr->span);
        }
        option = freya_checker_make_type(checker, FREYA_TYPE_ENUM,
                                         expr->span);
        option->struct_name = "Option";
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
                    checker, expr->span,
                    "async::send expects a Channel<T>, found %s",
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
                checker, expr->span,
                "async::send value type mismatch: channel "
                "holds %s, found %s",
                freya_type_name(arg->elem, held, sizeof held),
                freya_type_name(arg_types[1], found,
                                sizeof found));
            return freya_checker_error_type(checker, expr->span);
        }
        type = freya_checker_make_type(checker, FREYA_TYPE_FUTURE,
                                       expr->span);
        type->elem =
            freya_checker_make_type(checker, FREYA_TYPE_BOOL,
                                    expr->span);
        return type;
    }
    case FREYA_STD_ASYNC_WRITE_FILE: {
        FreyaType *type = freya_checker_make_type(
            checker, FREYA_TYPE_FUTURE, expr->span);
        type->elem = std_enum_type(checker, "Result", FREYA_TYPE_INT,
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
    case FREYA_STD_FFI_NULL:
    case FREYA_STD_FFI_ALLOC:
    case FREYA_STD_FFI_PTR_ADD:
        if (signature->id != FREYA_STD_FFI_NULL &&
            !checker->in_unsafe) {
            freya_checker_diag(
                checker, expr->span,
                "%s is an FFI pointer operation and must be "
                "inside an unsafe expression",
                signature->public_call);
        }
        return freya_checker_make_type(checker, FREYA_TYPE_PTR,
                                       expr->span);
    case FREYA_STD_FFI_READ_INT:
    case FREYA_STD_FFI_READ_BYTE:
        if (!checker->in_unsafe) {
            freya_checker_diag(
                checker, expr->span,
                "%s dereferences a raw pointer and must be "
                "inside an unsafe expression",
                signature->public_call);
        }
        return freya_checker_make_type(checker, FREYA_TYPE_INT,
                                       expr->span);
    case FREYA_STD_FFI_READ_FLOAT:
        if (!checker->in_unsafe) {
            freya_checker_diag(
                checker, expr->span,
                "%s dereferences a raw pointer and must be "
                "inside an unsafe expression",
                signature->public_call);
        }
        return freya_checker_make_type(checker, FREYA_TYPE_FLOAT,
                                       expr->span);
    case FREYA_STD_FFI_IS_NULL:
        return freya_checker_make_type(checker, FREYA_TYPE_BOOL,
                                       expr->span);
    case FREYA_STD_FFI_CALLBACK: {
        FreyaType *type;
        if (!checker->in_unsafe) {
            freya_checker_diag(
                checker, expr->span,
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
                checker, expr->span,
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
    case FREYA_STD_FFI_WRITE_INT:
    case FREYA_STD_FFI_WRITE_FLOAT:
    case FREYA_STD_FFI_WRITE_BYTE:
        if (!checker->in_unsafe) {
            freya_checker_diag(
                checker, expr->span,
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

/* The closed list of plain language builtins: the table
   entries with no owner, callable with no qualifier and no
   import, like print and len. Every owned primitive is
   called as owner::primitive inside a standard library
   module and reaches user programs through its public
   wrapper. */
int freya_checker_is_plain_builtin(const char *name) {
    return name != NULL && find_primitive(NULL, name) != NULL;
}

/* The removed std.name access: name the form that replaces
   it. Plain builtins keep their name with no qualifier; a
   hidden primitive points at its public module wrapper. */
void freya_checker_diag_removed_std(FreyaChecker *checker,
                                    FreyaSpan span,
                                    const char *name) {
    char help[256];
    const StdSignature *signature = find_removed_spelling(name);
    if (signature != NULL && signature->owner == NULL) {
        snprintf(help, sizeof help, "write '%s(...)'",
                 signature->primitive);
        freya_checker_diag_ex(
            checker, span, "module access uses '::'", help,
            "'std.%s' is not valid: '%s' is a plain builtin, "
            "called with no qualifier",
            name, signature->primitive);
        return;
    }
    if (signature != NULL) {
        import_help(signature, help, sizeof help);
        freya_checker_diag_ex(
            checker, span, "module access uses '::'", help,
            "'std.%s' is not valid: module access uses '::' "
            "through an imported alias",
            name);
        return;
    }
    freya_checker_diag_ex(
        checker, span, "module access uses '::'",
        "import a std module and call 'alias::name(...)'",
        "'std.%s' is not valid: module access uses '::' through "
        "an imported alias",
        name);
}
