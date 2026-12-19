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

add_library(freya_core STATIC
  src/core/core.c
  src/lexer/lexer.c
  src/parser/parser.c
  src/checker/checker.c
  src/checker/checker_expr.c
  src/checker/checker_core.c
  src/checker/checker_args.c
  src/checker/checker_traits.c
  src/checker/checker_patterns.c
  src/runtime/value.c
  src/runtime/gc.c
  src/compiler/compiler.c
  src/compiler/monomorphize.c
  src/module/loader.c
  src/vm/vm.c
  src/vm/vm_ops.c
  src/vm/bytecode.c
  src/vm/vm_core.c
  src/vm/vm_std.c
  src/vm/vm_collection.c
  src/vm/vm_generator.c
  src/vm/vm_json.c
  src/jit/emit.c
  src/jit/eligibility.c
  src/jit/jit.c
  src/jit/general.c
  src/jit/helpers.c
  src/jit/platform.c
  src/jit/scalar_arm64.c
  src/jit/general_arm64.c
  src/vm/disasm.c
)
target_include_directories(freya_core PUBLIC src)
if(NOT MSVC)
  target_link_libraries(freya_core PUBLIC m)
endif()

if(MSVC)
  # /utf-8: sources and tests contain UTF-8 literals; without it
  # MSVC reads them in the system code page and string contents
  # change. _CRT_SECURE_NO_WARNINGS silences the fopen/snprintf
  # deprecation warnings that /WX would otherwise make fatal.
  target_compile_options(freya_core PRIVATE /W4 /WX /utf-8)
  target_compile_definitions(freya_core PRIVATE
    _CRT_SECURE_NO_WARNINGS)
else()
  target_compile_options(freya_core PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

if(FREYA_SANITIZE)
  target_compile_options(freya_core PUBLIC
    -fsanitize=address,undefined -fno-sanitize-recover=all)
  target_link_options(freya_core PUBLIC -fsanitize=address,undefined)
endif()

add_executable(freya src/cli.c src/testing/runner.c)
target_link_libraries(freya PRIVATE freya_core)
if(MSVC)
  # Recursive descent, checking, and compilation recurse over the
  # AST; reserve the same 8 MiB main-thread stack Linux gives by
  # default instead of the 1 MiB Windows default.
  target_link_options(freya PRIVATE /STACK:8388608)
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
install(DIRECTORY std/ DESTINATION share/freya/std
  FILES_MATCHING PATTERN "*.frey")
if(NOT MSVC)
  target_compile_options(freya PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

enable_testing()

include(FetchContent)
FetchContent_Declare(unity
  GIT_REPOSITORY https://github.com/ThrowTheSwitch/Unity.git
  GIT_TAG v2.6.0
)
FetchContent_MakeAvailable(unity)

foreach(test_name test_lexer test_parser test_checker test_generics test_modules test_vm test_jit test_gc test_hostile test_operators test_iterators test_closures test_core test_tuples test_propagation test_arguments test_interpolation test_stdlib test_traits test_patterns test_numeric test_unicode test_collections test_generators test_json test_testing)
  add_executable(${test_name} tests/${test_name}.c)
  target_link_libraries(${test_name} PRIVATE freya_core unity)
  if(MSVC)
    target_link_options(${test_name} PRIVATE /STACK:8388608)
    target_compile_options(${test_name} PRIVATE /W4 /WX /utf-8)
    target_compile_definitions(${test_name} PRIVATE
      _CRT_SECURE_NO_WARNINGS)
  else()
    target_compile_options(${test_name} PRIVATE
      -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(NAME ${test_name} COMMAND ${test_name})
endforeach()

file(GLOB regression_sources tests/regressions/*.c)
if(regression_sources)
  add_executable(test_regressions
    tests/regressions_main.c
    ${regression_sources}
  )
  target_link_libraries(test_regressions PRIVATE freya_core unity)
  if(MSVC)
    target_link_options(test_regressions PRIVATE /STACK:8388608)
    target_compile_options(test_regressions PRIVATE /W4 /WX /utf-8)
    target_compile_definitions(test_regressions PRIVATE
      _CRT_SECURE_NO_WARNINGS)
  else()
    target_compile_options(test_regressions PRIVATE
      -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(NAME test_regressions COMMAND test_regressions)
endif()

add_executable(test_jit_examples tests/test_jit_examples.c)
target_link_libraries(test_jit_examples PRIVATE freya_core)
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
  target_compile_options(freya_core PRIVATE
    -fsanitize=fuzzer-no-link,address,undefined
    -fno-sanitize-recover=all -g)
  target_link_options(freya_core PUBLIC -fsanitize=address,undefined)
  add_executable(fuzz_frontend fuzz/fuzz_frontend.c)
  target_link_libraries(fuzz_frontend PRIVATE freya_core)
  target_compile_options(fuzz_frontend PRIVATE
    -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all -g)
  target_link_options(fuzz_frontend PRIVATE
    -fsanitize=fuzzer,address,undefined)
endif()
