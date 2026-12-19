cmake_minimum_required(VERSION 3.20)
project(freya C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(FREYA_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(FREYA_BUILD_FUZZER "Build the libFuzzer target (requires clang)" OFF)

# Library targets, in dependency order. The graph is acyclic and
# each target maps to one future Bazel cc_library of the same name:
#
#   freya_core      arena, diagnostics, type kinds
#   freya_lexer     -> freya_core
#   freya_parser    -> freya_lexer        (AST and parser)
#   freya_checker   -> freya_parser
#   freya_runtime   -> freya_core         (values and cycle GC)
#   freya_bytecode  -> freya_parser, freya_runtime
#   freya_compiler  -> freya_bytecode
#   freya_loader    -> freya_parser       (module loading)
#   freya_vm        -> freya_bytecode
#   freya_jit       -> freya_vm
#   freya_testing   -> freya_checker, freya_compiler, freya_loader,
#                      freya_vm, freya_jit (private; test runner)
#
# Public headers live in include/freya/ and are included as
# "freya/<name>.h". Internal headers stay private under src/.
# The VM/JIT edge runs one way: JIT runtime helpers call VM opcode
# handlers, and the VM reaches native compilation only through the
# FreyaJitInterface table the embedder supplies, so freya_vm does
# not link freya_jit.
function(freya_add_library name)
  add_library(${name} STATIC ${ARGN})
  target_include_directories(${name}
    PUBLIC
      $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
      $<INSTALL_INTERFACE:include>
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  if(MSVC)
    # /utf-8: sources and tests contain UTF-8 literals; without it
    # MSVC reads them in the system code page and string contents
    # change. _CRT_SECURE_NO_WARNINGS silences the fopen/snprintf
    # deprecation warnings that /WX would otherwise make fatal.
    target_compile_options(${name} PRIVATE /W4 /WX /utf-8)
    target_compile_definitions(${name} PRIVATE
      _CRT_SECURE_NO_WARNINGS)
  else()
    target_compile_options(${name} PRIVATE
      -Wall -Wextra -Wpedantic -Werror)
  endif()
  if(FREYA_SANITIZE)
    target_compile_options(${name} PUBLIC
      -fsanitize=address,undefined -fno-sanitize-recover=all)
    target_link_options(${name} PUBLIC -fsanitize=address,undefined)
  endif()
  if(FREYA_BUILD_FUZZER)
    target_compile_options(${name} PRIVATE
      -fsanitize=fuzzer-no-link,address,undefined
      -fno-sanitize-recover=all -g)
    target_link_options(${name} PUBLIC -fsanitize=address,undefined)
  endif()
endfunction()

freya_add_library(freya_core src/core/core.c)
if(NOT MSVC)
  target_link_libraries(freya_core PUBLIC m)
endif()

freya_add_library(freya_lexer src/lexer/lexer.c)
target_link_libraries(freya_lexer PUBLIC freya_core)

freya_add_library(freya_parser src/parser/parser.c)
target_link_libraries(freya_parser PUBLIC freya_lexer)

freya_add_library(freya_checker
  src/checker/checker.c
  src/checker/checker_expr.c
  src/checker/checker_core.c
  src/checker/checker_args.c
  src/checker/checker_traits.c
  src/checker/checker_patterns.c)
target_link_libraries(freya_checker PUBLIC freya_parser)

freya_add_library(freya_runtime
  src/runtime/value.c
  src/runtime/gc.c)
target_link_libraries(freya_runtime PUBLIC freya_core)

freya_add_library(freya_bytecode src/vm/bytecode.c)
target_link_libraries(freya_bytecode PUBLIC freya_parser freya_runtime)

freya_add_library(freya_compiler
  src/compiler/compiler.c
  src/compiler/monomorphize.c)
target_link_libraries(freya_compiler PUBLIC freya_bytecode)

freya_add_library(freya_loader src/module/loader.c)
target_link_libraries(freya_loader PUBLIC freya_parser)

freya_add_library(freya_vm
  src/vm/vm.c
  src/vm/vm_ops.c
  src/vm/vm_core.c
  src/vm/vm_std.c
  src/vm/vm_collection.c
  src/vm/vm_generator.c
  src/vm/vm_json.c
  src/vm/disasm.c)
target_link_libraries(freya_vm PUBLIC freya_bytecode)

freya_add_library(freya_jit
  src/jit/emit.c
  src/jit/eligibility.c
  src/jit/jit.c
  src/jit/general.c
  src/jit/helpers.c
  src/jit/platform.c
  src/jit/scalar_arm64.c
  src/jit/general_arm64.c)
target_link_libraries(freya_jit PUBLIC freya_vm)

freya_add_library(freya_testing src/testing/runner.c)
target_link_libraries(freya_testing PRIVATE
  freya_checker freya_compiler freya_loader freya_vm freya_jit)

set(FREYA_LIBRARIES
  freya_core freya_lexer freya_parser freya_checker freya_runtime
  freya_bytecode freya_compiler freya_loader freya_vm freya_jit
  freya_testing)

add_executable(freya src/cli.c)
target_include_directories(freya PRIVATE src)
target_link_libraries(freya PRIVATE
  freya_checker freya_compiler freya_loader freya_vm freya_jit
  freya_testing)
if(MSVC)
  # Recursive descent, checking, and compilation recurse over the
  # AST; reserve the same 8 MiB main-thread stack Linux gives by
  # default instead of the 1 MiB Windows default.
  target_link_options(freya PRIVATE /STACK:8388608)
  target_compile_definitions(freya PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
  target_compile_options(freya PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

# The Freya-written standard library ships as std/*.frey sources.
# Copy them next to the binary in the build tree so
# import "std/..." resolves from any working directory and any
# build directory location; the install rules below place them in
# share/freya/std for an installed bin/freya.
add_custom_command(TARGET freya POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_directory
    ${CMAKE_CURRENT_SOURCE_DIR}/std
    $<TARGET_FILE_DIR:freya>/std)
install(TARGETS freya RUNTIME DESTINATION bin)
install(TARGETS ${FREYA_LIBRARIES} ARCHIVE DESTINATION lib)
install(DIRECTORY include/freya DESTINATION include)
install(DIRECTORY std/ DESTINATION share/freya/std
  FILES_MATCHING PATTERN "*.frey")

enable_testing()

include(FetchContent)
FetchContent_Declare(unity
  GIT_REPOSITORY https://github.com/ThrowTheSwitch/Unity.git
  GIT_TAG v2.6.0
)
FetchContent_MakeAvailable(unity)

function(freya_add_test name)
  add_executable(${name} ${ARGN})
  target_link_libraries(${name} PRIVATE ${FREYA_LIBRARIES} unity)
  if(MSVC)
    target_link_options(${name} PRIVATE /STACK:8388608)
    target_compile_options(${name} PRIVATE /W4 /WX /utf-8)
    target_compile_definitions(${name} PRIVATE
      _CRT_SECURE_NO_WARNINGS)
  else()
    target_compile_options(${name} PRIVATE
      -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(NAME ${name} COMMAND ${name})
endfunction()

foreach(test_name test_lexer test_parser test_checker test_generics test_modules test_vm test_jit test_gc test_hostile test_operators test_iterators test_closures test_core test_tuples test_propagation test_arguments test_interpolation test_stdlib test_traits test_patterns test_numeric test_unicode test_collections test_generators test_json test_testing)
  freya_add_test(${test_name} tests/${test_name}.c)
endforeach()

file(GLOB regression_sources tests/regressions/*.c)
if(regression_sources)
  freya_add_test(test_regressions
    tests/regressions_main.c
    ${regression_sources})
endif()

add_executable(test_jit_examples tests/test_jit_examples.c)
target_link_libraries(test_jit_examples PRIVATE ${FREYA_LIBRARIES})
if(MSVC)
  target_link_options(test_jit_examples PRIVATE /STACK:8388608)
  target_compile_options(test_jit_examples PRIVATE /W4 /WX /utf-8)
  target_compile_definitions(test_jit_examples PRIVATE
    _CRT_SECURE_NO_WARNINGS)
else()
  target_compile_options(test_jit_examples PRIVATE
    -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME test_jit_examples
  COMMAND test_jit_examples ${CMAKE_CURRENT_SOURCE_DIR}/examples)

find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
  add_test(NAME e2e_freya
    COMMAND Python3::Interpreter
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/e2e_freya.py
      $<TARGET_FILE:freya>
      ${CMAKE_CURRENT_SOURCE_DIR}/examples)
  add_test(NAME docs_examples
    COMMAND Python3::Interpreter
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/docs_check.py
      $<TARGET_FILE:freya>
      ${CMAKE_CURRENT_SOURCE_DIR})
endif()

if(FREYA_BUILD_FUZZER)
  add_executable(fuzz_frontend fuzz/fuzz_frontend.c)
  target_link_libraries(fuzz_frontend PRIVATE
    freya_lexer freya_parser freya_checker freya_compiler)
  target_compile_options(fuzz_frontend PRIVATE
    -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all -g)
  target_link_options(fuzz_frontend PRIVATE
    -fsanitize=fuzzer,address,undefined)
endif()
