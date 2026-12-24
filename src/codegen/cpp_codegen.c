#include "codegen/internal.h"

#include "runtime_embed.h"

/* Code generation driver: function bodies, runtime template emission,
   and the generated main wrapper. */

/* Runtime templates in dependency order. The driver emits the
   templates the program needs; a program that reaches the
   networking and cryptography primitives additionally emits
   freya_cpp_net.hpp and links the bundled support archive
   the caller writes beside the generated file (see
   docs/advanced/cpp-codegen.md). */
static const char *const runtime_templates[] = {
    "freya_cpp_core.hpp",       "freya_cpp_cycle.hpp",
    "freya_cpp_collections.hpp", "freya_cpp_simd.hpp",
    "freya_cpp_function.hpp",
    "freya_cpp_iter_json.hpp",  "freya_cpp_std_ffi.hpp",
    "freya_cpp_task.hpp",       "freya_cpp_generator.hpp",
    "freya_cpp_channel.hpp",    "freya_cpp_select.hpp",
    "freya_cpp_thread.hpp",     "freya_cpp_program.hpp",
};

void cpp_emit_runtime_template(Codegen *gen, const char *name) {
    unsigned long i;
    for (i = 0; i < FREYA_CPP_TEMPLATE_COUNT; i++) {
        const FreyaCppTemplate *entry = &FREYA_CPP_TEMPLATES[i];
        unsigned long chunk;
        if (strcmp(entry->name, name) != 0) continue;
        cpp_comment(gen,
                    "---- runtime template: %s ----", name);
        for (chunk = 0; chunk < entry->chunk_count; chunk++) {
            cpp_buf_puts(cpp_out(gen), entry->chunks[chunk]);
        }
        return;
    }
    cpp_error(gen, freya_span_make(0, 0, 1, 1), FREYA_DIAG_CODEGEN_UNSUPPORTED,
              "C++ code generation is missing the runtime "
              "template '%s'",
              name);
}

static void gen_function_body(Codegen *gen, int index) {
    FreyaIrFunction *function = cpp_function_at(gen, index);
    size_t i;
    size_t mark;
    const char *saved_file = gen->current_file;
    FreyaIrFunction *saved_function = gen->current_function;
    gen->current_file = function->file;
    gen->current_function = function;
    gen->indent = 0;
    /* Temporary and local names restart per function: they
       are function-scoped, and a counter running across
       functions would renumber every later function when an
       edit adds one temporary, rewriting module units the
       edit never touched and defeating incremental project
       rebuilds. */
    gen->temp_counter = 0;
    gen->local_counter = 0;
    cpp_line(gen, "%s%s fn_%d(",
             function->inline_hint > 0 ? "inline "
             : function->inline_hint < 0 ? "FRT_NOINLINE "
                                          : "",
             cpp_type(gen, function->return_type), index);
    /* Parameters and captures, named. */
    {
        CppBuf params;
        int first = 1;
        cpp_buf_init(&params);
        mark = cpp_scope_mark(gen);
        for (i = 0; i < function->params.count; i++) {
            FreyaIrParam *param =
                (FreyaIrParam *)freya_vec_get(&function->params, i);
            char *cpp_name = cpp_declare_local(
                gen, param->name, param->type, param->is_captured);
            if (!first) cpp_buf_puts(&params, ", ");
            first = 0;
            cpp_buf_printf(&params, "%s %s",
                           cpp_param_type(gen, function, i, param),
                           cpp_name);
        }
        for (i = 0; i < function->captures.count; i++) {
            FreyaIrCapture *capture = (FreyaIrCapture *)freya_vec_get(
                &function->captures, i);
            char *cpp_name = cpp_declare_local(
                gen, capture->name, capture->type, capture->is_mutable);
            if (!first) cpp_buf_puts(&params, ", ");
            first = 0;
            if (capture->is_mutable) {
                cpp_buf_printf(&params, "frt::Shared<%s> %s",
                               cpp_type(gen, capture->type),
                               cpp_name);
            } else {
                cpp_buf_printf(&params, "%s %s",
                               cpp_type(gen, capture->type),
                               cpp_name);
            }
        }
        cpp_buf_puts(cpp_out(gen), params.data == NULL ? "" : params.data);
        cpp_buf_free(&params);
    }
    cpp_emit(gen, ") { // %s\n", function->name);
    gen->indent = 1;
    if (!function->is_async && !function->is_generator) {
        cpp_expr_stmtf(gen, "frt::DepthGuard depth_guard(%s)", cpp_span(gen, function->span));
    }
    /* Captured parameters move into shared cells. */
    for (i = 0; i < function->params.count; i++) {
        FreyaIrParam *param =
            (FreyaIrParam *)freya_vec_get(&function->params, i);
        if (param->is_captured) {
            CppLocal *local = cpp_lookup_local(gen, param->name);
            cpp_expr_stmtf(gen, "auto %s_cell = frt::make_shared_node<%s>(%s)", local->cpp, cpp_type(gen, param->type), local->cpp);
            /* The local now names the cell. */
            if (i == 0 && cpp_function_self_by_ref(function)) {
                /* Body reads and writes go through the cell; sync
                   it back into the referenced self on every exit
                   so the caller writeback observes them. */
                cpp_line(gen,
                         "frt::Defer self_sync{[&] { %s = *%s_cell; "
                         "}};",
                         local->cpp, local->cpp);
            }
            local->cpp = cpp_format(gen, "%s_cell", local->cpp);
        }
    }
    /* Suspended frame locals: parameters and captures are
       frame state across every suspension point, so register
       them with the frame trace before the body runs. */
    if (function->is_async || function->is_generator) {
        for (i = 0; i < function->params.count; i++) {
            FreyaIrParam *param =
                (FreyaIrParam *)freya_vec_get(&function->params, i);
            CppLocal *local = cpp_lookup_local(gen, param->name);
            if (local != NULL) {
                cpp_emit_frame_slot(
                    gen, local->cpp,
                    param->is_captured || param->is_variadic
                        ? NULL
                        : param->type);
            }
        }
        for (i = 0; i < function->captures.count; i++) {
            FreyaIrCapture *capture = (FreyaIrCapture *)freya_vec_get(
                &function->captures, i);
            CppLocal *local = cpp_lookup_local(gen, capture->name);
            if (local != NULL) {
                cpp_emit_frame_slot(
                    gen, local->cpp,
                    capture->is_mutable ? NULL : capture->type);
            }
        }
    }
    cpp_gen_block(gen, &function->body);
    if (function->is_generator) {
        cpp_expr_stmt(gen, "co_return");
    } else if (function->is_async) {
        if (function->return_type->elem != NULL &&
            function->return_type->elem->kind == FREYA_TYPE_VOID) {
            cpp_expr_stmtf(gen, "co_return frt::Unit{}");
        } else {
            cpp_expr_stmtf(gen, "co_return %s{}", cpp_storage_type(gen,
                                      function->return_type->elem));
        }
    } else if (function->return_type->kind == FREYA_TYPE_VOID) {
        cpp_return(gen, NULL);
    } else if (function->return_type->kind == FREYA_TYPE_PTR) {
        cpp_return(gen, "nullptr");
    } else {
        cpp_returnf(gen, "%s{}", cpp_type(gen, function->return_type));
    }
    gen->indent = 0;
    cpp_line(gen, "}");
    cpp_scope_leave(gen, mark);
    gen->current_file = saved_file;
    gen->current_function = saved_function;
}


/* Releases every heap allocation the generator owns. Arena
   allocations belong to the caller and are not freed here. */
static void codegen_cleanup(Codegen *gen) {
    /* buffers[0] is the output; deeper slots are owned by the
       body buffers or released by cpp_pop_buffer. */
    if (gen->buffers[0].data != NULL) {
        cpp_buf_free(&gen->buffers[0]);
    }
    free(gen->function_reachable);
    free(gen->struct_reachable);
    free(gen->enum_reachable);
    free(gen->dyn_types);
    free(gen->eq_types.items);
    free(gen->display_types.items);
    free(gen->hash_types.items);
    free(gen->deepcopy_types.items);
    free(gen->tojson_types.items);
    free(gen->fromjson_types.items);
    free(gen->getfield_types.items);
    free(gen->calldyn_types.items);
    free(gen->callback_types.items);
    free(gen->host_types.items);
    free(gen->locals);
}

int cpp_generate_all(FreyaArena *arena, FreyaProgram *ast,
                     const char *entry_path, int library_mode,
                     FreyaDiagList *diags, CppGenerated *out) {
    Codegen gen;
    FreyaIrProgram ir;
    FreyaIrProgram *program;
    size_t i;
    int main_index = -1;
    CppBuf *bodies;
    char **wrappers;
    memset(out, 0, sizeof *out);
    memset(&gen, 0, sizeof gen);
    gen.arena = arena;
    gen.diags = diags;
    gen.entry_path = entry_path;
    gen.current_file = entry_path;
    cpp_buf_init(&gen.buffers[0]);

    /* Remove test blocks, exactly like ordinary compilation. */
    {
        size_t write = 0;
        for (i = 0; i < ast->functions.count; i++) {
            FreyaFunction *function = (FreyaFunction *)freya_vec_get(
                &ast->functions, i);
            FreyaCompileOptions options;
            memset(&options, 0, sizeof options);
            if (freya_compiler_test_block_compiled(options,
                                                   function)) {
                if (write != i) {
                    *(FreyaFunction *)freya_vec_get(
                        &ast->functions, write) = *function;
                }
                write++;
            }
        }
        ast->functions.count = write;
    }
    freya_compiler_reflect_snapshot(arena, ast, &gen.registry);
    if (!freya_monomorphize(arena, ast, diags)) {
        codegen_cleanup(&gen);
        return 0;
    }
    freya_compiler_reflect_append_instantiations(arena, ast,
                                                 &gen.registry);
    /* The backend consumes IR only: lower the checked,
       monomorphized AST once and verify the invariants before
       any C++ is emitted. */
    freya_ir_lower_program(arena, ast, &ir);
    if (!freya_ir_verify(arena, &ir, diags)) {
        codegen_cleanup(&gen);
        return 0;
    }
    program = &ir;
    gen.program = program;

    gen.function_reachable =
        (char *)calloc(program->functions.count == 0
                           ? 1
                           : program->functions.count,
                       1);
    gen.struct_reachable = (char *)calloc(
        program->structs.count == 0 ? 1 : program->structs.count, 1);
    gen.enum_reachable = (char *)calloc(
        program->enums.count == 0 ? 1 : program->enums.count, 1);
    for (i = 0; i < program->functions.count; i++) {
        FreyaIrFunction *function = (FreyaIrFunction *)freya_vec_get(
            &program->functions, i);
        if (strcmp(function->name, "main") == 0) {
            main_index = (int)i;
        }
    }
    if (library_mode) {
        /* Library roots are the entry module's public
           functions. A main in the entry module is an
           ordinary function here, reachable only when a
           public function calls it; no wrapper is emitted. */
        size_t roots = 0;
        for (i = 0; i < program->functions.count; i++) {
            FreyaIrFunction *function =
                (FreyaIrFunction *)freya_vec_get(
                    &program->functions, i);
            if (function->in_entry_module && function->is_pub &&
                !function->is_test) {
                cpp_mark_function(&gen, (int)i);
                roots++;
            }
        }
        if (roots == 0) {
            cpp_error(&gen, freya_span_make(0, 0, 1, 1),
                FREYA_DIAG_CODEGEN_UNSUPPORTED,
                      "C++ library generation requires at "
                      "least one public function in the entry "
                      "module");
            codegen_cleanup(&gen);
            return 0;
        }
        main_index = -1;
    } else {
        if (main_index < 0) {
            cpp_error(&gen, freya_span_make(0, 0, 1, 1),
                FREYA_DIAG_CODEGEN_UNSUPPORTED,
                      "C++ code generation requires a main "
                      "function");
            codegen_cleanup(&gen);
            return 0;
        }
        cpp_mark_function(&gen, main_index);
    }
    if (gen.failed) {
        codegen_cleanup(&gen);
        return 0;
    }

    /* Bodies first: lowering discovers helper demand. */
    bodies = (CppBuf *)calloc(program->functions.count,
                               sizeof(CppBuf));
    for (i = 0; i < program->functions.count; i++) {
        FreyaIrFunction *function;
        if (!gen.function_reachable[i]) continue;
        function = cpp_function_at(&gen, (int)i);
        if (function->is_extern || function->is_host) continue;
        cpp_push_buffer(&gen);
        gen_function_body(&gen, (int)i);
        bodies[i] = *cpp_out(&gen);
        gen.buffers[gen.buffer_depth].data = NULL;
        gen.buffer_depth--;
    }
    if (gen.failed) {
        for (i = 0; i < program->functions.count; i++) {
            if (bodies[i].data != NULL) cpp_buf_free(&bodies[i]);
        }
        free(bodies);
        codegen_cleanup(&gen);
        return 0;
    }

    /* The single-file header comment; the project form
       writes its own per-file comments around the same
       pieces. */
    gen.indent = 0;
    cpp_comment(&gen, "Generated by freya build --target cpp from "
                   "%s. Do not edit.",
             entry_path);
    if (gen.uses_net_support) {
        cpp_comment(&gen, "This program uses std/crypto, std/tcp, "
                       "std/https, or std/process Command.");
        cpp_comment(&gen, "The support archive "
                       "libfreya_cpp_support_bundle.a");
        cpp_comment(&gen, "belongs beside this file: freya build "
                       "writes it");
        cpp_comment(&gen, "there, and the embedding API returns "
                       "its bytes.");
        cpp_comment(&gen, "Link it in the same command, for "
                       "example:");
        cpp_comment(&gen, "  c++ -std=c++20 -O2 program.cpp");
        cpp_comment(&gen, "      libfreya_cpp_support_bundle.a");
        cpp_comment(&gen, "      -pthread -ldl -o program");
        cpp_comment(&gen, "With MSVC the archive is "
                       "freya_cpp_support_bundle.lib");
        cpp_comment(&gen, "and the command is:");
        cpp_comment(&gen, "  cl /std:c++20 /EHsc /O2 /MT "
                       "program.cpp");
        cpp_comment(&gen, "      freya_cpp_support_bundle.lib "
                       "ws2_32.lib");
        cpp_comment(&gen, "      crypt32.lib bcrypt.lib");
        cpp_comment(&gen, "The archive carries mbedTLS, nghttp2, "
                       "zlib, brotli,");
        cpp_comment(&gen, "and LibTomCrypt at the exact versions "
                       "the support");
        cpp_comment(&gen, "engine was built against; do not "
                       "substitute");
        cpp_comment(&gen, "system copies. Certificate "
                       "verification is always");
        cpp_comment(&gen, "required; there is no insecure TLS "
                       "mode.");
    } else {
        cpp_comment(&gen, "Compile as C++20, for example:");
        cpp_comment(&gen, "  c++ -std=c++20 -O2 %s -o program",
                 "program.cpp");
        cpp_comment(&gen, "On Linux with GCC or Clang, adding");
        cpp_comment(&gen, "-static-libstdc++ -static-libgcc");
        cpp_comment(&gen, "trades a larger binary for faster");
        cpp_comment(&gen, "process startup, because the C++");
        cpp_comment(&gen, "runtime is not loaded dynamically.");
    }
    if (gen.uses_host) {
        cpp_comment(&gen, "This program calls host functions.");
        cpp_comment(&gen, "Link a host translation unit");
        cpp_comment(&gen, "beside this file that registers");
        cpp_comment(&gen, "each reachable host function by");
        cpp_comment(&gen, "its declared name with");
        cpp_comment(&gen, "freya_cpp_register_host");
        cpp_comment(&gen, "before main runs; the declarations");
        cpp_comment(&gen, "are in the host runtime template");
        cpp_comment(&gen, "below.");
    }
    /* Pieces. Each piece is captured in its own buffer so
       the project form can write it as its own file; the
       single-file form concatenates them below in the same
       order. */
    {
        size_t t;
        cpp_push_buffer(&gen);
        for (t = 0; t < sizeof runtime_templates /
                            sizeof runtime_templates[0];
             t++) {
            cpp_emit_runtime_template(&gen,
                                      runtime_templates[t]);
        }
        if (gen.uses_host) {
            cpp_emit_runtime_template(&gen,
                                      "freya_cpp_host.hpp");
        }
        if (gen.uses_net_support) {
            cpp_emit_runtime_template(&gen,
                                      "freya_cpp_net.hpp");
        }
        out->runtime_templates = cpp_pop_buffer(&gen);
    }
    cpp_push_buffer(&gen);
    cpp_emit_runtime_template(&gen, "freya_cpp_reactor.hpp");
    out->reactor_impl = cpp_pop_buffer(&gen);
    cpp_push_buffer(&gen);
    cpp_emit_host_slots(&gen);
    out->host_slots = cpp_pop_buffer(&gen);
    cpp_push_buffer(&gen);
    cpp_emit_forward_declarations(&gen);
    cpp_emit_trace_declarations(&gen);
    cpp_emit_definitions(&gen);
    cpp_emit_trace_definitions(&gen);
    cpp_emit_helper_declarations(&gen);
    cpp_emit_host_converter_declarations(&gen);
    cpp_emit_function_prototypes(&gen);
    cpp_emit_callback_bridges(&gen);
    out->program_decls = cpp_pop_buffer(&gen);
    /* Extern and host wrappers, captured per function so
       each module unit carries its own. */
    wrappers = (char **)calloc(
        program->functions.count == 0
            ? 1
            : program->functions.count,
        sizeof(char *));
    for (i = 0; i < program->functions.count; i++) {
        FreyaIrFunction *function;
        if (!gen.function_reachable[i]) continue;
        function = cpp_function_at(&gen, (int)i);
        if (!function->is_extern && !function->is_host) {
            continue;
        }
        cpp_push_buffer(&gen);
        if (function->is_extern) {
            cpp_emit_extern_wrapper(&gen, (int)i);
        }
        if (function->is_host) {
            cpp_emit_host_wrapper(&gen, (int)i);
        }
        wrappers[i] = cpp_pop_buffer(&gen);
    }
    /* Group wrappers and bodies by defining module, in
       first-appearance order of the module among reachable
       functions. */
    {
        CppBuf *module_bufs = NULL;
        char **module_sources = NULL;
        size_t module_capacity = 0;
        size_t module_count = 0;
        for (i = 0; i < program->functions.count; i++) {
            FreyaIrFunction *function;
            const char *module;
            size_t m;
            if (!gen.function_reachable[i]) continue;
            if (wrappers[i] == NULL && bodies[i].data == NULL) {
                continue;
            }
            function = cpp_function_at(&gen, (int)i);
            module = function->file != NULL ? function->file
                                            : entry_path;
            for (m = 0; m < module_count; m++) {
                if (strcmp(module_sources[m], module) == 0) {
                    break;
                }
            }
            if (m == module_count) {
                if (module_count == module_capacity) {
                    module_capacity = module_capacity == 0
                                          ? 4
                                          : module_capacity * 2;
                    module_bufs = (CppBuf *)realloc(
                        module_bufs,
                        module_capacity * sizeof(CppBuf));
                    module_sources = (char **)realloc(
                        module_sources,
                        module_capacity * sizeof(char *));
                }
                module_sources[m] =
                    freya_arena_strdup(arena, module);
                cpp_buf_init(&module_bufs[m]);
                module_count++;
            }
            if (wrappers[i] != NULL) {
                cpp_buf_puts(&module_bufs[m], wrappers[i]);
            }
            if (bodies[i].data != NULL) {
                cpp_buf_putn(&module_bufs[m], bodies[i].data,
                             bodies[i].length);
            }
        }
        out->module_count = module_count;
        out->module_sources = (char **)freya_arena_alloc(
            arena, (module_count == 0 ? 1 : module_count) *
                       sizeof(char *));
        out->module_texts = (char **)freya_arena_alloc(
            arena, (module_count == 0 ? 1 : module_count) *
                       sizeof(char *));
        for (i = 0; i < module_count; i++) {
            out->module_sources[i] = module_sources[i];
            out->module_texts[i] = freya_arena_strndup(
                arena, module_bufs[i].data,
                module_bufs[i].length);
            cpp_buf_free(&module_bufs[i]);
        }
        free(module_bufs);
        free(module_sources);
    }
    free(wrappers);
    for (i = 0; i < program->functions.count; i++) {
        if (bodies[i].data != NULL) cpp_buf_free(&bodies[i]);
    }
    free(bodies);
    cpp_push_buffer(&gen);
    cpp_emit_eq_definitions(&gen);
    cpp_emit_display_definitions(&gen);
    cpp_emit_hash_definitions(&gen);
    cpp_emit_deepcopy_definitions(&gen);
    cpp_emit_tojson_definitions(&gen);
    cpp_emit_fromjson_definitions(&gen);
    cpp_emit_getfield_definitions(&gen);
    cpp_emit_calldyn_definitions(&gen);
    cpp_emit_json_converters(&gen);
    cpp_emit_host_converter_definitions(&gen);
    cpp_emit_reflect_registry(&gen);
    out->helper_definitions = cpp_pop_buffer(&gen);
    cpp_push_buffer(&gen);
    if (main_index >= 0) {
    cpp_block_begin(&gen, "int main(int argc, char** argv) {");
    cpp_expr_stmt(&gen, "frt::register_mutator()");
    cpp_expr_stmt(&gen, "frt::init_streams()");
    cpp_expr_stmt(&gen, "frt::set_program_args(argc, argv)");
    cpp_decl(&gen, "int", "exit_code", "0");
    cpp_decl(&gen, "bool", "main_failed", "false");
    cpp_block_begin(&gen, "try {");
    {
        FreyaIrFunction *main_fn = cpp_function_at(&gen, main_index);
        if (main_fn->return_type->kind == FREYA_TYPE_VOID) {
            cpp_line(&gen, "frt_gen::fn_%d();", main_index);
        } else {
            cpp_line(&gen,
                     "exit_code = static_cast<int>("
                     "frt_gen::fn_%d());",
                     main_index);
        }
    }
    cpp_expr_stmt(&gen, "frt::shutdown_generated_runtime()");
    cpp_expr_stmt(&gen, "frt::check_pending_cleanup()");
    cpp_block_reopen(&gen, "} catch (const frt::Exit& exit) {");
    cpp_assign(&gen, "exit_code", "exit.code");
    cpp_assign(&gen, "main_failed", "true");
    cpp_block_reopen(&gen,
                     "} catch (const frt::Error& error) {");
    cpp_block_begin(&gen, "if (error.has_span) {");
    cpp_line(&gen, "std::fprintf(stderr, \"%%s:%%d:%%d: "
                   "error[%%s]: %%s\\n\", error.span.file, "
                   "error.span.line, error.span.column, "
                   "error.code, "
                   "error.message.c_str());");
    cpp_block_reopen(&gen, "} else {");
    cpp_line(&gen, "std::fprintf(stderr, \"error[%%s]: %%s\\n\", "
                   "error.code, "
                   "error.message.c_str());");
    cpp_block_end(&gen);
    cpp_block_begin(&gen, "if (error.has_span) {");
    cpp_expr_stmt(&gen, "frt::print_error_source(error.span, error.label)");
    cpp_block_end(&gen);
    cpp_line(&gen,
             "{ int gutter = 1; for (int n = error.span.line; "
             "n >= 10; n /= 10) gutter++; "
             "std::fprintf(stderr, \"%%*s = help: %%s\\n\", "
             "gutter, \"\", "
             "error.help); }");
    cpp_assign(&gen, "exit_code", "1");
    cpp_assign(&gen, "main_failed", "true");
    cpp_block_end(&gen);
    cpp_block_begin(&gen, "if (main_failed) {");
    cpp_expr_stmt(&gen, "frt::shutdown_generated_runtime()");
    cpp_expr_stmt(&gen, "frt::pending_cleanup() = nullptr");
    cpp_block_end(&gen);
    cpp_return(&gen, "exit_code");
    cpp_block_end(&gen);
    }
    out->main_wrapper = cpp_pop_buffer(&gen);
    if (gen.failed) {
        codegen_cleanup(&gen);
        return 0;
    }
    out->uses_support_bundle = gen.uses_net_support;
    out->uses_host = gen.uses_host;
    /* Single-file assembly: header comment (already in the
       base buffer), runtime templates, reactor definitions,
       host table, then the generated namespace and main. */
    cpp_buf_puts(cpp_out(&gen), out->runtime_templates);
    cpp_buf_puts(cpp_out(&gen), out->reactor_impl);
    cpp_buf_puts(cpp_out(&gen), out->host_slots);
    cpp_line(&gen, "namespace frt_gen {");
    cpp_buf_puts(cpp_out(&gen), out->program_decls);
    for (i = 0; i < out->module_count; i++) {
        cpp_buf_puts(cpp_out(&gen), out->module_texts[i]);
    }
    cpp_buf_puts(cpp_out(&gen), out->helper_definitions);
    cpp_line(&gen, "} // namespace frt_gen");
    cpp_buf_puts(cpp_out(&gen), out->main_wrapper);
    out->single_source = freya_arena_strndup(
        arena, gen.buffers[0].data, gen.buffers[0].length);
    codegen_cleanup(&gen);
    return 1;
}

int freya_generate_cpp_output(FreyaArena *arena,
                              FreyaProgram *program,
                              const char *entry_path,
                              FreyaDiagList *diags,
                              FreyaCppOutput *out) {
    CppGenerated generated;
    out->source = NULL;
    out->uses_support_bundle = 0;
    if (!cpp_generate_all(arena, program, entry_path, 0, diags,
                          &generated)) {
        return 0;
    }
    out->source = (char *)malloc(
        strlen(generated.single_source) + 1);
    if (out->source == NULL) {
        fputs("freya: error[E1008]: out of memory\n", stderr);
        exit(2);
    }
    strcpy(out->source, generated.single_source);
    out->uses_support_bundle = generated.uses_support_bundle;
    return 1;
}

char *freya_generate_cpp(FreyaArena *arena, FreyaProgram *program,
                         const char *entry_path,
                         FreyaDiagList *diags) {
    FreyaCppOutput out;
    if (!freya_generate_cpp_output(arena, program, entry_path,
                                   diags, &out)) {
        return NULL;
    }
    return out.source;
}
