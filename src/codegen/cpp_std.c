#include "codegen/internal.h"

/* Standard library primitive lowering, dispatched by std function id. */

/* Converts an frt::HttpOutcome temporary to the full-result
   Result<(int, string[], string, string[], string), string>. */
static char *cpp_result_from_http_outcome(Codegen *gen,
                                          FreyaIrType *result_type,
                                          const char *temp) {
    return cpp_format(
        gen, "(%s.ok ? %s : %s)", temp,
        cpp_enum_make(
            gen, result_type, 0,
            cpp_format(gen,
                       "std::tuple{%s.status, %s.headers, "
                       "%s.body, %s.cookies, %s.version}",
                       temp, temp, temp, temp, temp)),
        cpp_enum_make(gen, result_type, 1,
                      cpp_format(gen, "%s.error", temp)));
}

char *cpp_gen_std_call(Codegen *gen, FreyaIrExpr *expr) {
    char *span = cpp_span(gen, expr->span);
    char *args;
    char *temp;
    switch (expr->std_id) {
    case FREYA_STD_READ_FILE:
    case FREYA_STD_READ_TEXT_FILE:
    case FREYA_STD_WRITE_FILE:
    case FREYA_STD_WRITE_TEXT_FILE: {
        /* The runtime has one read and one write, each
           taking the text-mode flag the exact and text
           primitives differ by. */
        const char *fn =
            expr->std_id == FREYA_STD_READ_FILE ||
                    expr->std_id == FREYA_STD_READ_TEXT_FILE
                ? "frt::read_file"
                : "frt::write_file";
        const char *text_mode =
            expr->std_id == FREYA_STD_READ_TEXT_FILE ||
                    expr->std_id == FREYA_STD_WRITE_TEXT_FILE
                ? "true"
                : "false";
        args = cpp_gen_args(gen, &expr->args, 0, expr->args.count);
        temp = cpp_temp(gen, "io");
        cpp_expr_stmtf(gen, "auto %s = %s(%s, %s)", temp, fn, args,
                       text_mode);
        return cpp_result_from_io(gen, expr->type, temp);
    }
    case FREYA_STD_READ_LINE:
        temp = cpp_temp(gen, "line");
        cpp_expr_stmtf(gen, "auto %s = frt::read_line(%s)", temp, span);
        return cpp_option_from_optional(gen, expr->type, temp);
    case FREYA_STD_ARGS:
        return cpp_format(gen, "frt::std_args(%s)", span);
    case FREYA_STD_ENV:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        temp = cpp_temp(gen, "env_value");
        cpp_expr_stmtf(gen, "auto %s = frt::std_env(%s, %s)", temp, args, span);
        return cpp_option_from_optional(gen, expr->type, temp);
    case FREYA_STD_ENV_SET:
        args = cpp_gen_args(gen, &expr->args, 0, 2);
        return cpp_format(gen, "frt::std_env_set(%s)", args);
    case FREYA_STD_ENV_OS:
        return freya_arena_strdup(gen->arena, "frt::std_env_os()");
    case FREYA_STD_ENV_ARCH:
        return freya_arena_strdup(gen->arena,
                                  "frt::std_env_arch()");
    case FREYA_STD_TIME_NOW:
        return freya_arena_strdup(gen->arena, "frt::time_now()");
    case FREYA_STD_SLEEP_MS:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::sleep_ms(%s, %s)", args, span);
    case FREYA_STD_RANDOM_SEED:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::random_seed(%s)", args);
    case FREYA_STD_RANDOM_INT:
        args = cpp_gen_args(gen, &expr->args, 0, 2);
        return cpp_format(gen, "frt::random_int(%s, %s)", args,
                          span);
    case FREYA_STD_EXIT:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::exit_program(%s)", args);
    case FREYA_STD_STRING_FROM_BYTES:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        temp = cpp_temp(gen, "decoded");
        cpp_expr_stmtf(gen, "auto %s = frt::string_from_bytes(%s)", temp, args);
        return cpp_result_from_io(gen, expr->type, temp);
    case FREYA_STD_STRING_REVERSE:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::string_reverse(%s)", args);
    case FREYA_STD_STRING_COUNT:
        args = cpp_gen_args(gen, &expr->args, 0, 2);
        return cpp_format(gen, "frt::string_count(%s)", args);
    case FREYA_STD_FS_GLOB_MATCH:
        args = cpp_gen_args(gen, &expr->args, 0, 2);
        return cpp_format(gen, "frt::fs_glob_match(%s)", args);
    case FREYA_STD_JSON_PARSE:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        temp = cpp_temp(gen, "parsed_json");
        cpp_expr_stmtf(gen, "auto %s = frt::json_parse(%s)", temp, args);
        return cpp_format(
            gen, "(%s.ok ? %s : %s)", temp,
            cpp_enum_make(gen, expr->type, 0,
                          cpp_format(gen, "json_to_value(%s.value)",
                                     temp)),
            cpp_enum_make(gen, expr->type, 1,
                          cpp_format(gen, "%s.error", temp)));
    case FREYA_STD_JSON_STRINGIFY:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(
            gen, "frt::json_stringify(value_to_json(%s, 0, %s), %s)",
            args, span, span);
    case FREYA_STD_REFLECT_TYPE_NAMES:
        return freya_arena_strdup(gen->arena,
                                  "reflect_type_names()");
    case FREYA_STD_REFLECT_TYPE_INFO:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "json_to_value(reflect_type_info(%s))",
                          args);
    case FREYA_STD_REFLECT_TYPE_NAME: {
        FreyaIrExpr *value =
            *(FreyaIrExpr **)freya_vec_get(&expr->args, 0);
        char *operand = cpp_gen_operand(gen, value);
        if (value->type->kind == FREYA_TYPE_DYN) {
            return cpp_format(gen,
                              "std::string(%s.concrete_name)",
                              operand);
        }
        {
            char buffer[512];
            freya_ir_type_name(value->type, buffer,
                                    sizeof buffer);
            return cpp_format(gen, "(%s, std::string(%s))", operand,
                              cpp_escape_string(gen, buffer,
                                                strlen(buffer)));
        }
    }
    case FREYA_STD_REFLECT_GET_FIELD: {
        FreyaIrExpr *value =
            *(FreyaIrExpr **)freya_vec_get(&expr->args, 0);
        char *operand = cpp_gen_operand(gen, value);
        char *field = cpp_gen_operand(
            gen, *(FreyaIrExpr **)freya_vec_get(&expr->args, 1));
        int index;
        cpp_demand_getfield(gen, value->type);
        index = cpp_type_list_index(&gen->getfield_types,
                                    value->type);
        temp = cpp_temp(gen, "field_outcome");
        cpp_expr_stmtf(gen, "auto %s = getfield_%d(%s, %s)", temp, index, operand, field);
        return cpp_format(
            gen, "(%s.ok ? %s : %s)", temp,
            cpp_enum_make(gen, expr->type, 0,
                          cpp_format(gen, "json_to_value(%s.value)",
                                     temp)),
            cpp_enum_make(gen, expr->type, 1,
                          cpp_format(gen, "%s.error", temp)));
    }
    case FREYA_STD_REFLECT_CALL_DYN: {
        FreyaIrExpr *value =
            *(FreyaIrExpr **)freya_vec_get(&expr->args, 0);
        char *operand = cpp_gen_operand(gen, value);
        char *method = cpp_gen_operand(
            gen, *(FreyaIrExpr **)freya_vec_get(&expr->args, 1));
        char *call_args = cpp_gen_operand(
            gen, *(FreyaIrExpr **)freya_vec_get(&expr->args, 2));
        int index;
        cpp_demand_calldyn(gen, value->type);
        index = cpp_type_list_index(&gen->calldyn_types,
                                    value->type);
        temp = cpp_temp(gen, "call_outcome");
        cpp_expr_stmtf(gen, "auto %s = calldyn_%d(%s, %s, %s, %s)", temp, index, operand, method, call_args, span);
        return cpp_format(
            gen, "(%s.ok ? %s : %s)", temp,
            cpp_enum_make(gen, expr->type, 0,
                          cpp_format(gen, "json_to_value(%s.value)",
                                     temp)),
            cpp_enum_make(gen, expr->type, 1,
                          cpp_format(gen, "%s.error", temp)));
    }
    case FREYA_STD_REFLECT_TO_JSON: {
        FreyaIrExpr *value =
            *(FreyaIrExpr **)freya_vec_get(&expr->args, 0);
        char *operand = cpp_gen_operand(gen, value);
        int index;
        cpp_demand_tojson(gen, value->type);
        index = cpp_type_list_index(&gen->tojson_types, value->type);
        temp = cpp_temp(gen, "json_outcome");
        cpp_expr_stmtf(gen, "auto %s = tojson_%d(%s, 0)", temp, index, operand);
        return cpp_format(
            gen, "(%s.ok ? %s : %s)", temp,
            cpp_enum_make(gen, expr->type, 0,
                          cpp_format(gen, "json_to_value(%s.value)",
                                     temp)),
            cpp_enum_make(gen, expr->type, 1,
                          cpp_format(gen, "%s.error", temp)));
    }
    case FREYA_STD_REFLECT_FROM_JSON: {
        FreyaIrExpr *value =
            *(FreyaIrExpr **)freya_vec_get(&expr->args, 0);
        char *operand = cpp_gen_operand(gen, value);
        int index;
        char *out_temp = cpp_temp(gen, "from_value");
        char *error_temp = cpp_temp(gen, "from_error");
        char *ok_temp = cpp_temp(gen, "from_ok");
        cpp_demand_fromjson(gen, expr->reflect_type);
        index = cpp_type_list_index(&gen->fromjson_types,
                                    expr->reflect_type);
        cpp_decl_value(gen, cpp_storage_type(gen, expr->reflect_type), out_temp);
        cpp_expr_stmtf(gen, "std::string %s", error_temp);
        cpp_expr_stmtf(gen, "bool %s = fromjson_%d(value_to_json(%s, 0, %s), %s, 0, %s)", ok_temp, index, operand, span, out_temp, error_temp);
        return cpp_format(
            gen, "(%s ? %s : %s)", ok_temp,
            cpp_enum_make(gen, expr->type, 0, out_temp),
            cpp_enum_make(gen, expr->type, 1, error_temp));
    }
    case FREYA_STD_ASYNC_SLEEP:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::async_sleep(%s, %s)", args,
                          span);
    case FREYA_STD_ASYNC_YIELD:
        return cpp_format(gen, "frt::YieldAwaiter{%s}", span);
    case FREYA_STD_SPAWN:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::spawn_task(%s)", args);
    case FREYA_STD_BLOCK_ON:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::block_on(%s, %s)", args, span);
    case FREYA_STD_CHANNEL:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::make_channel<%s>(%s, %s)",
                          cpp_type(gen, expr->type->elem), args,
                          span);
    case FREYA_STD_CHANNEL_UNBOUNDED:
        return cpp_format(gen, "frt::make_channel_unbounded<%s>()",
                          cpp_type(gen, expr->type->elem));
    case FREYA_STD_THREAD_SPAWN: {
        /* The closure deep-copies into the worker in one
           DeepCopy context, whether it was created at the
           spawn site or stored in a variable first: captures,
           mutable cells, and sharing between captures copy
           as one graph, matching the VM serializer. */
        FreyaIrExpr *closure =
            *(FreyaIrExpr **)freya_vec_get(&expr->args, 0);
        char *operand = cpp_gen_operand(gen, closure);
        char *ctx = cpp_temp(gen, "copy_ctx");
        int index;
        cpp_demand_deepcopy(gen, closure->type);
        index = cpp_type_list_index(&gen->deepcopy_types,
                                    closure->type);
        cpp_expr_stmtf(gen, "frt::DeepCopy %s", ctx);
        return cpp_format(
            gen, "frt::thread_spawn<%s>(copy_%d(%s, %s, %s))",
            cpp_type(gen, expr->type->elem), index, operand, ctx,
            span);
    }
    case FREYA_STD_ASYNC_RECV:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(
            gen,
            "frt::map_future(%s.async_recv(), [](auto received) "
            "{ return %s; }, %s)",
            args,
            cpp_option_from_optional(gen, expr->type->elem, "received"),
            span);
    case FREYA_STD_ASYNC_SEND: {
        FreyaIrExpr *channel =
            *(FreyaIrExpr **)freya_vec_get(&expr->args, 0);
        FreyaIrExpr *message =
            *(FreyaIrExpr **)freya_vec_get(&expr->args, 1);
        char *channel_value = cpp_gen_operand(gen, channel);
        char *message_value = cpp_gen_operand(gen, message);
        char *ctx = cpp_temp(gen, "copy_ctx");
        int index;
        cpp_demand_deepcopy(gen, message->type);
        index = cpp_type_list_index(&gen->deepcopy_types,
                                    message->type);
        cpp_expr_stmtf(gen, "frt::DeepCopy %s", ctx);
        return cpp_format(gen, "%s.async_send(copy_%d(%s, %s, %s))",
                          channel_value, index, message_value, ctx,
                          span);
    }
    case FREYA_STD_ASYNC_READ_FILE:
    case FREYA_STD_ASYNC_WRITE_FILE: {
        const char *fn = expr->std_id == FREYA_STD_ASYNC_READ_FILE
                             ? "frt::async_read_file"
                             : "frt::async_write_file";
        args = cpp_gen_args(gen, &expr->args, 0, expr->args.count);
        temp = cpp_temp(gen, "async_io");
        /* The async file primitives are the exact-byte
           forms; text translation is sync-only in std/fs. */
        cpp_expr_stmtf(gen, "auto %s = %s(%s, false)", temp, fn,
                       args);
        return cpp_format(
            gen,
            "frt::map_future(%s, [](auto io) { return %s; }, %s)",
            temp, cpp_result_from_io(gen, expr->type->elem, "io"),
            span);
    }
    case FREYA_STD_FFI_NULL:
        return freya_arena_strdup(gen->arena, "nullptr");
    case FREYA_STD_FFI_ALLOC:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::ffi_alloc(%s, %s)", args,
                          span);
    case FREYA_STD_FFI_FREE:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::ffi_free(%s)", args);
    case FREYA_STD_FFI_PTR_ADD:
        args = cpp_gen_args(gen, &expr->args, 0, 2);
        return cpp_format(gen, "frt::ffi_ptr_add(%s, %s)", args,
                          span);
    case FREYA_STD_FFI_READ_INT:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::ffi_read_int(%s, %s)", args,
                          span);
    case FREYA_STD_FFI_WRITE_INT:
        args = cpp_gen_args(gen, &expr->args, 0, 2);
        return cpp_format(gen, "frt::ffi_write_int(%s, %s)", args,
                          span);
    case FREYA_STD_FFI_READ_FLOAT:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::ffi_read_float(%s, %s)", args,
                          span);
    case FREYA_STD_FFI_WRITE_FLOAT:
        args = cpp_gen_args(gen, &expr->args, 0, 2);
        return cpp_format(gen, "frt::ffi_write_float(%s, %s)",
                          args, span);
    case FREYA_STD_FFI_READ_BYTE:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::ffi_read_byte(%s, %s)", args,
                          span);
    case FREYA_STD_FFI_WRITE_BYTE:
        args = cpp_gen_args(gen, &expr->args, 0, 2);
        return cpp_format(gen, "frt::ffi_write_byte(%s, %s)",
                          args, span);
    case FREYA_STD_FFI_IS_NULL:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "(%s == nullptr)", args);
    case FREYA_STD_FFI_CALLBACK: {
        FreyaIrExpr *closure =
            *(FreyaIrExpr **)freya_vec_get(&expr->args, 0);
        char *operand = cpp_gen_operand(gen, closure);
        int index;
        cpp_demand_callback(gen, closure->type);
        index = cpp_type_list_index(&gen->callback_types,
                                    closure->type);
        return cpp_format(gen, "CallbackBridge_%d::make(%s, %s)",
                          index, operand, span);
    }
    case FREYA_STD_FS_READ_BYTES:
    case FREYA_STD_FS_WRITE_BYTES:
    case FREYA_STD_FS_REMOVE_ALL:
    case FREYA_STD_FS_RENAME:
    case FREYA_STD_FS_MKDIR_ALL:
    case FREYA_STD_FS_MODIFIED_MS:
    case FREYA_STD_FS_SET_MODIFIED_MS: {
        const char *fn =
            expr->std_id == FREYA_STD_FS_READ_BYTES
                ? "frt::fs_read_bytes"
            : expr->std_id == FREYA_STD_FS_WRITE_BYTES
                ? "frt::fs_write_bytes"
            : expr->std_id == FREYA_STD_FS_REMOVE_ALL
                ? "frt::fs_remove_all"
            : expr->std_id == FREYA_STD_FS_RENAME
                ? "frt::fs_rename"
            : expr->std_id == FREYA_STD_FS_MKDIR_ALL
                ? "frt::fs_mkdir_all"
            : expr->std_id == FREYA_STD_FS_MODIFIED_MS
                ? "frt::fs_modified_ms"
                : "frt::fs_set_modified_ms";
        args = cpp_gen_args(gen, &expr->args, 0, expr->args.count);
        temp = cpp_temp(gen, "fs_outcome");
        cpp_expr_stmtf(gen, "auto %s = %s(%s)", temp, fn, args);
        return cpp_result_from_io(gen, expr->type, temp);
    }
    case FREYA_STD_FS_IS_DIR:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::fs_is_dir(%s)", args);
    case FREYA_STD_FS_EXISTS:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::fs_exists(%s)", args);
    case FREYA_STD_FS_REMOVE:
    case FREYA_STD_FS_MKDIR: {
        const char *fn = expr->std_id == FREYA_STD_FS_REMOVE
                             ? "frt::fs_remove"
                             : "frt::fs_mkdir";
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        temp = cpp_temp(gen, "fs_outcome");
        cpp_expr_stmtf(gen, "auto %s = %s(%s)", temp, fn, args);
        return cpp_result_from_io(gen, expr->type, temp);
    }
    case FREYA_STD_FS_READ_DIR:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        temp = cpp_temp(gen, "dir_outcome");
        cpp_expr_stmtf(gen, "auto %s = frt::fs_read_dir(%s)", temp, args);
        return cpp_result_from_io(gen, expr->type, temp);
    case FREYA_STD_PROCESS_COMMAND:
    case FREYA_STD_PROCESS_SPAWN:
    case FREYA_STD_PROCESS_SPAWN_PIPED:
    case FREYA_STD_PROCESS_WRITE_STDIN:
    case FREYA_STD_PROCESS_READ_PIPE:
    case FREYA_STD_PROCESS_CLOSE_STDIN:
    case FREYA_STD_PROCESS_WAIT:
    case FREYA_STD_PROCESS_KILL: {
        const char *fn =
            expr->std_id == FREYA_STD_PROCESS_COMMAND
                ? "frt::process_command"
            : expr->std_id == FREYA_STD_PROCESS_SPAWN
                ? "frt::process_spawn"
            : expr->std_id == FREYA_STD_PROCESS_SPAWN_PIPED
                ? "frt::process_spawn_piped"
            : expr->std_id == FREYA_STD_PROCESS_WRITE_STDIN
                ? "frt::process_write_stdin"
            : expr->std_id == FREYA_STD_PROCESS_READ_PIPE
                ? "frt::process_read_pipe"
            : expr->std_id == FREYA_STD_PROCESS_CLOSE_STDIN
                ? "frt::process_close_stdin"
            : expr->std_id == FREYA_STD_PROCESS_WAIT
                ? "frt::process_wait"
                : "frt::process_kill";
        args = cpp_gen_args(gen, &expr->args, 0, expr->args.count);
        temp = cpp_temp(gen, "process_outcome");
        cpp_expr_stmtf(gen, "auto %s = %s(%s)", temp, fn, args);
        return cpp_result_from_io(gen, expr->type, temp);
    }
    case FREYA_STD_PROCESS_ID:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::process_id(%s)", args);
    case FREYA_STD_PROCESS_RUN:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        temp = cpp_temp(gen, "process_outcome");
        cpp_expr_stmtf(gen, "auto %s = frt::process_run(%s)", temp, args);
        return cpp_result_from_io(gen, expr->type, temp);
    case FREYA_STD_RANDOM_BYTES:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::random_bytes_hex(%s, %s)",
                          args, span);
    case FREYA_STD_CRYPTO_SHA256:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::crypto_sha256(%s)", args);
    case FREYA_STD_CRYPTO_SHA256_FILE:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        temp = cpp_temp(gen, "sha256_file_outcome");
        cpp_expr_stmtf(gen, "auto %s = frt::crypto_sha256_file(%s)",
                       temp, args);
        return cpp_result_from_io(gen, expr->type, temp);
    case FREYA_STD_CRYPTO_HMAC_SHA256:
        args = cpp_gen_args(gen, &expr->args, 0, 2);
        return cpp_format(gen, "frt::crypto_hmac_sha256(%s, %s)",
                          args, span);
    case FREYA_STD_TCP_CONNECT:
    case FREYA_STD_TCP_LISTEN:
    case FREYA_STD_TCP_ACCEPT:
    case FREYA_STD_TCP_READ:
    case FREYA_STD_TCP_WRITE:
    case FREYA_STD_TCP_READ_BYTES:
    case FREYA_STD_TCP_WRITE_BYTES:
    case FREYA_STD_TLS_LISTEN:
    case FREYA_STD_TLS_ACCEPT:
    case FREYA_STD_TLS_READ:
    case FREYA_STD_TLS_WRITE:
    case FREYA_STD_TLS_READ_BYTES:
    case FREYA_STD_TLS_WRITE_BYTES:
    case FREYA_STD_TCP_LOCAL_PORT:
    case FREYA_STD_TLS_LOCAL_PORT: {
        const char *fn =
            expr->std_id == FREYA_STD_TCP_CONNECT
                ? "frt::tcp_connect"
            : expr->std_id == FREYA_STD_TCP_LISTEN
                ? "frt::tcp_listen"
            : expr->std_id == FREYA_STD_TCP_ACCEPT
                ? "frt::tcp_accept"
            : expr->std_id == FREYA_STD_TCP_READ ? "frt::tcp_read"
            : expr->std_id == FREYA_STD_TCP_WRITE
                ? "frt::tcp_write"
            : expr->std_id == FREYA_STD_TCP_READ_BYTES
                ? "frt::tcp_read_bytes"
            : expr->std_id == FREYA_STD_TCP_WRITE_BYTES
                ? "frt::tcp_write_bytes"
            : expr->std_id == FREYA_STD_TLS_LISTEN
                ? "frt::tls_listen"
            : expr->std_id == FREYA_STD_TLS_ACCEPT
                ? "frt::tls_accept"
            : expr->std_id == FREYA_STD_TLS_READ ? "frt::tls_read"
            : expr->std_id == FREYA_STD_TLS_WRITE
                ? "frt::tls_write"
            : expr->std_id == FREYA_STD_TLS_READ_BYTES
                ? "frt::tls_read_bytes"
            : expr->std_id == FREYA_STD_TLS_WRITE_BYTES
                ? "frt::tls_write_bytes"
            : expr->std_id == FREYA_STD_TCP_LOCAL_PORT
                ? "frt::tcp_local_port"
                : "frt::tls_local_port";
        args = cpp_gen_args(gen, &expr->args, 0, expr->args.count);
        temp = cpp_temp(gen, "tcp_outcome");
        cpp_expr_stmtf(gen, "auto %s = %s(%s)", temp, fn, args);
        return cpp_result_from_io(gen, expr->type, temp);
    }
    case FREYA_STD_TCP_CLOSE:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::tcp_close(%s)", args);
    case FREYA_STD_TLS_CLOSE:
        args = cpp_gen_args(gen, &expr->args, 0, 1);
        return cpp_format(gen, "frt::tls_close(%s)", args);
    case FREYA_STD_HTTP_GET:
    case FREYA_STD_HTTPS_GET:
    case FREYA_STD_HTTPS_GET_CA: {
        const char *fn =
            expr->std_id == FREYA_STD_HTTP_GET ? "frt::http_get"
            : expr->std_id == FREYA_STD_HTTPS_GET
                ? "frt::https_get"
                : "frt::https_get_ca";
        args = cpp_gen_args(gen, &expr->args, 0, expr->args.count);
        temp = cpp_temp(gen, "http_outcome");
        cpp_expr_stmtf(gen, "auto %s = %s(%s)", temp, fn, args);
        return cpp_result_from_io(gen, expr->type, temp);
    }
    case FREYA_STD_HTTP_REQUEST:
    case FREYA_STD_HTTP_REQUEST_FULL: {
        int full = expr->std_id == FREYA_STD_HTTP_REQUEST_FULL;
        args = cpp_gen_args(gen, &expr->args, 0, expr->args.count);
        temp = cpp_temp(gen, "http_outcome");
        cpp_expr_stmtf(gen, "auto %s = %s(%s)", temp, full ? "frt::http_request_full"
                      : "frt::http_request", args);
        return full ? cpp_result_from_http_outcome(gen, expr->type,
                                                    temp)
                    : cpp_result_from_io(gen, expr->type, temp);
    }
    case FREYA_STD_ASYNC_HTTPS_GET:
    case FREYA_STD_ASYNC_HTTPS_GET_CA: {
        const char *fn =
            expr->std_id == FREYA_STD_ASYNC_HTTPS_GET
                ? "frt::async_https_get"
                : "frt::async_https_get_ca";
        args = cpp_gen_args(gen, &expr->args, 0, expr->args.count);
        temp = cpp_temp(gen, "async_http");
        cpp_expr_stmtf(gen, "auto %s = %s(%s)", temp, fn, args);
        return cpp_format(
            gen,
            "frt::map_future(%s, [](auto io) { return %s; }, %s)",
            temp, cpp_result_from_io(gen, expr->type->elem, "io"),
            span);
    }
    case FREYA_STD_ASYNC_HTTP_REQUEST:
    case FREYA_STD_ASYNC_HTTP_REQUEST_FULL: {
        int full =
            expr->std_id == FREYA_STD_ASYNC_HTTP_REQUEST_FULL;
        args = cpp_gen_args(gen, &expr->args, 0, expr->args.count);
        temp = cpp_temp(gen, "async_http");
        cpp_expr_stmtf(gen, "auto %s = %s(%s)", temp, full ? "frt::async_http_request_full"
                      : "frt::async_http_request", args);
        return cpp_format(
            gen,
            "frt::map_future(%s, [](auto outcome) { return %s; }, "
            "%s)",
            temp,
            full ? cpp_result_from_http_outcome(
                       gen, expr->type->elem, "outcome")
                 : cpp_result_from_io(gen, expr->type->elem,
                                      "outcome"),
            span);
    }
    default:
        cpp_error(gen, expr->span, FREYA_DIAG_CODEGEN_UNSUPPORTED,
                  "C++ code generation does not support this "
                  "standard library primitive");
        return freya_arena_strdup(gen->arena, "frt::Unit{}");
    }
}

