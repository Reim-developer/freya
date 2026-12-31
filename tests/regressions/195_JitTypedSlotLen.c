#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freya/checker.h"
#include "freya/compiler.h"
#include "freya/jit.h"
#include "freya/lexer.h"
#include "freya/parser.h"
#include "freya/value.h"
#include "jit/internal.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: len(values) in a loop condition on the general
   JIT path was a CALL_BUILTIN through the shared helper on
   every iteration, with a retain and release of the operand
   around it, and every arithmetic, comparison, and local
   load paid runtime kind classification even where the slot
   kind was fixed by construction. Slot kind inference now
   proves the exact kind of local and operand-stack slots by
   dataflow over the general chunk, inlined callees included,
   and the general emitters drop the check only where the
   kind is proven plain: a capture, a cell or reference
   pointee, a generic parameter, and a dynamic value stay
   unproven and keep the classification and helper paths.
   len of a proven array, map, set, string, or range is
   emitted inline with the handler's exact semantics (array
   length, map and set count, string codepoint count, range
   empty and saturating cases) and falls back to the handler
   with the operand intact where release, the collector
   hook, or a queued finalizer needs it.
   The teeth are the helper-call bound on the hot program
   (disabling the inline len or the proof puts a helper
   entry back on every loop iteration) and the inference
   assertions below (disabling the proof leaves every len
   operand unproven; proving a capture or reference pointee
   would name a kind the slot does not hold). */

static const char *HOT_SOURCE =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
    "ARRAY 10, 20, 30, 40 END\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 2000:\n"
    "\t\tBIND total + len(xs) + xs AT (i % 4) TO total\n"
    "\t\tIF i EQUAL 1000:\n"
    "\t\t\txs.push(50)\n"
    "\t\tEND\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(total)\n"
    "\tprint(len(xs))\n"
    "\tMUTABLE VALUE VARIABLE m: Map OF string TO integer = "
    "Map OF string TO integer { \"a\": 1, \"b\": 2 }\n"
    "\tMUTABLE VALUE VARIABLE mtotal: integer = 0\n"
    "\tBIND 0 TO i\n"
    "\tWHILE i LESS THAN 2000:\n"
    "\t\tBIND mtotal + len(m) TO mtotal\n"
    "\t\tIF i EQUAL 1000:\n"
    "\t\t\tm.insert(\"c\", 3)\n"
    "\t\tEND\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(mtotal)\n"
    "\tprint(len(m))\n"
    "\tMUTABLE VALUE VARIABLE s: Set OF integer = Set OF integer { 1, 2, 2 }\n"
    "\tMUTABLE VALUE VARIABLE stotal: integer = 0\n"
    "\tBIND 0 TO i\n"
    "\tWHILE i LESS THAN 2000:\n"
    "\t\tBIND stotal + len(s) TO stotal\n"
    "\t\tIF i EQUAL 1000:\n"
    "\t\t\ts.add(3)\n"
    "\t\tEND\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(stotal)\n"
    "\tprint(len(s))\n"
    "\tMUTABLE VALUE VARIABLE text: string = \"h\xc3\xa9llo\xf0\x9f\x98\x80\"\n"
    "\tMUTABLE VALUE VARIABLE ttotal: integer = 0\n"
    "\tBIND 0 TO i\n"
    "\tWHILE i LESS THAN 2000:\n"
    "\t\tBIND ttotal + len(text) TO ttotal\n"
    "\t\tIF i EQUAL 1000:\n"
    "\t\t\tBIND text + \"\xc3\xa9\" TO text\n"
    "\t\tEND\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(ttotal)\n"
    "\tprint(len(text))\n"
    "\tMUTABLE VALUE VARIABLE rtotal: integer = 0\n"
    "\tBIND 0 TO i\n"
    "\tWHILE i LESS THAN 2000:\n"
    "\t\tBIND rtotal + len(0..i) + len(0..=i) TO rtotal\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(rtotal)\n"
    "\tprint(len(5..2))\n"
    "\tprint(len(5..5))\n"
    "\tprint(len(5..=5))\n"
    "END FUNCTION main\n";

static void assert_same_as_vm(const char *source, int status) {
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(status, jit.status,
                                  jit.diagnostics);
    TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
}

#if FREYA_JIT_SUPPORTED
/* The proven operand kinds at every len builtin in the named
   function, in bytecode order. Returns how many len builtins
   were found; kinds receives their operand kinds. */
static size_t len_operand_kinds(const char *source,
                                const char *name,
                                uint8_t *kinds, size_t capacity) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaLexResult lexed;
    FreyaParseResult parsed;
    FreyaCompiledProgram *compiled;
    size_t found = 0;
    size_t i;
    freya_diag_init(&diags);
    lexed = freya_lex(arena, source, strlen(source), &diags);
    parsed = freya_parse(arena, &lexed, &diags);
    TEST_ASSERT_TRUE(freya_check(arena, &parsed.program, &diags));
    compiled = freya_compile(arena, &parsed.program, &diags);
    TEST_ASSERT_NOT_NULL(compiled);
    for (i = 0; i < compiled->function_count; i++) {
        const FreyaCompiledFunction *function =
            &compiled->functions[i];
        const FreyaChunk *chunk = &function->chunk;
        int32_t *depths;
        size_t max_stack = 0;
        FreyaJitKind jit_kind = FREYA_JIT_NONE;
        uint8_t *states;
        size_t width;
        size_t ip = 0;
        if (strcmp(function->name, name) != 0) {
            continue;
        }
        depths = (int32_t *)malloc(
            (chunk->count == 0 ? 1 : chunk->count) *
            sizeof *depths);
        TEST_ASSERT_NOT_NULL(depths);
        TEST_ASSERT_TRUE(freya_jit_analyze(
            compiled, i, &jit_kind, &max_stack, depths));
        TEST_ASSERT_EQUAL_INT(FREYA_JIT_GENERAL, jit_kind);
        states = freya_jit_general_kind_states(
            compiled, function, NULL, depths, max_stack);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            states, "slot kind inference proved nothing");
        width = function->max_locals + max_stack;
        while (ip < chunk->count) {
            size_t length =
                freya_bytecode_instruction_length(chunk, ip);
            if ((FreyaOpcode)chunk->code[ip] ==
                    FREYA_OPCODE_CALL_BUILTIN &&
                chunk->code[ip + 1] == FREYA_BUILTIN_LEN &&
                depths[ip] >= 1) {
                if (found < capacity) {
                    kinds[found] = freya_jit_slot_kind(
                        states, width, ip,
                        function->max_locals +
                            (size_t)depths[ip] - 1);
                }
                found++;
            }
            ip += length;
        }
        free(states);
        free(depths);
    }
    freya_compiled_program_free(compiled);
    freya_arena_free(arena);
    return found;
}
#endif

void test_regression_195_jit_typed_slot_len(void) {
    size_t baseline = freya_runtime_live_objects();
    RunResult jit = run_source_options(HOT_SOURCE, 1, 1);
    RunResult vm = run_source_options(HOT_SOURCE, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status,
                                  jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(
        "58999\n5\n4999\n3\n4999\n3\n12999\n7\n4000000\n"
        "0\n0\n1\n",
        jit.output);
    TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_compiled >= 1,
                             "hot len function did not compile");
    /* Five 2000-iteration len loops: the only helper entries
       left are the prints, the four mutations, the string
       concatenation, and the return. A helper len would add
       at least 10000 entries. */
    {
        char message[96];
        snprintf(message, sizeof message,
                 "inline len regressed to the helper: %zu "
                 "helper calls",
                 jit.stats.jit_helper_calls);
        TEST_ASSERT_TRUE_MESSAGE(
            jit.stats.jit_helper_calls < 100, message);
    }
#else
    TEST_ASSERT_EQUAL_UINT(0, jit.stats.jit_compiled);
#endif

    /* Inference proves each len operand kind in a typed
       signature, and proves nothing for a reference pointee
       or a captured cell. */
#if FREYA_JIT_SUPPORTED
    {
        uint8_t kinds[16];
        size_t found = len_operand_kinds(HOT_SOURCE, "main",
                                         kinds, 16);
        TEST_ASSERT_TRUE(found >= 5);
        TEST_ASSERT_EQUAL_UINT(FREYA_TYPE_ARRAY, kinds[0]);
    }
    {
        uint8_t kinds[8];
        size_t found = len_operand_kinds(
            "PRIVATE FUNCTION sizes(IMMUTABLE VALUE xs: ARRAY OF integer, "
            "IMMUTABLE VALUE m: Map OF string TO integer, IMMUTABLE VALUE s: Set OF integer, "
            "IMMUTABLE VALUE text: string, IMMUTABLE VALUE r: range) RETURNS IMMUTABLE VALUE integer:\n"
            "\tRETURN len(xs) + len(m) + len(s) + len(text) + "
            "len(r)\n"
            "END FUNCTION sizes\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(sizes(ARRAY 1 END, "
            "Map OF string TO integer {}, "
            "Set OF integer { 1 }, \"ab\", 0..3))\n"
            "END FUNCTION main\n",
            "sizes", kinds, 8);
        TEST_ASSERT_EQUAL_UINT(5, found);
        TEST_ASSERT_EQUAL_UINT(FREYA_TYPE_ARRAY, kinds[0]);
        TEST_ASSERT_EQUAL_UINT(FREYA_TYPE_MAP, kinds[1]);
        TEST_ASSERT_EQUAL_UINT(FREYA_TYPE_SET, kinds[2]);
        TEST_ASSERT_EQUAL_UINT(FREYA_TYPE_STRING, kinds[3]);
        TEST_ASSERT_EQUAL_UINT(FREYA_TYPE_RANGE, kinds[4]);
    }
    {
        uint8_t kinds[4];
        size_t found = len_operand_kinds(
            "PRIVATE FUNCTION via_ref(IMMUTABLE REFERENCE xs: "
            "ARRAY OF integer) RETURNS IMMUTABLE VALUE integer:\n"
            "\tRETURN len(xs)\n"
            "END FUNCTION via_ref\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
            "ARRAY 1, 2 END\n"
            "\tprint(via_ref(xs))\n"
            "END FUNCTION main\n",
            "via_ref", kinds, 4);
        TEST_ASSERT_EQUAL_UINT(1, found);
        TEST_ASSERT_FALSE(freya_jit_kind_is_proven(kinds[0]));
    }
#endif

    /* Mutation between len calls is observed exactly:
       push and pop, insert and remove, add and remove,
       string rebind, and an alias mutating the same array. */
    assert_same_as_vm(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: SHARED ARRAY OF integer = "
        "ARRAY 1, 2 END AS SHARED ARRAY OF integer\n"
        "\tMUTABLE VALUE VARIABLE alias: SHARED ARRAY OF integer = xs\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 100:\n"
        "\t\tprint(len(xs))\n"
        "\t\talias.push(i)\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(len(xs))\n"
        "\tprint(xs.pop().value_or(-1))\n"
        "\tprint(len(xs))\n"
        "\tMUTABLE VALUE VARIABLE m: Map OF string TO integer = "
        "Map OF string TO integer {}\n"
        "\tBIND 0 TO i\n"
        "\tWHILE i LESS THAN 10:\n"
        "\t\tm.insert(\"k{i}\", i)\n"
        "\t\tprint(len(m))\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(m.remove(\"k3\").value_or(-1))\n"
        "\tprint(len(m))\n"
        "\tMUTABLE VALUE VARIABLE s: Set OF integer = Set OF integer {}\n"
        "\ts.add(1)\n"
        "\ts.add(2)\n"
        "\tprint(len(s))\n"
        "\tprint(s.remove(1))\n"
        "\tprint(len(s))\n"
        "\tMUTABLE VALUE VARIABLE text: string = \"a\"\n"
        "\tBIND 0 TO i\n"
        "\tWHILE i LESS THAN 10:\n"
        "\t\tBIND text + \"\xc3\xa9\" TO text\n"
        "\t\tprint(len(text))\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "END FUNCTION main\n",
        0);

    /* Reference, capture, generic, and dynamic operands keep
       the shared path and observe every mutation. */
    assert_same_as_vm(
        "FROM std IMPORT typing\n"
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Show\n"
        "PRIVATE STRUCTURE Vec:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE Vec\n"
        "IMPLEMENT Show FOR Vec:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: Vec) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"vec\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT Vec\n"
        "PRIVATE FUNCTION via_ref(IMMUTABLE REFERENCE xs: "
        "ARRAY OF integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 100:\n"
        "\t\tBIND total + len(xs) TO total\n"
        "\t\tIF i EQUAL 50:\n"
        "\t\t\txs.push(9)\n"
        "\t\tEND\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION via_ref\n"
        "PRIVATE GENERIC FUNCTION size_of(IMMUTABLE VALUE xs: ARRAY OF T) "
        "WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN len(xs)\n"
        "END FUNCTION size_of\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 1, 2, 3 END\n"
        "\tprint(via_ref(xs))\n"
        "\tprint(len(xs))\n"
        "\tIMMUTABLE REFERENCE VARIABLE alias: ARRAY OF integer = xs\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tWHILE i LESS THAN 100:\n"
        "\t\tBIND total + len(alias) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tIMMUTABLE VALUE VARIABLE read_len: Function() RETURNS IMMUTABLE VALUE integer = "
        "ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE xs () RETURNS IMMUTABLE VALUE integer "
        "THEN len(xs)\n"
        "\tprint(read_len())\n"
        "\txs.push(4)\n"
        "\tprint(read_len())\n"
        "\tprint(size_of OF integer(xs))\n"
        "\tprint(size_of OF string(ARRAY \"a\", \"b\" END))\n"
        "\tIMMUTABLE VALUE VARIABLE shown: SHARED DYNAMIC Show = NEW Vec(x: 7) AS SHARED DYNAMIC Show\n"
        "\tprint(shown.show())\n"
        "\tprint(len(shown.show()))\n"
        "END FUNCTION main\n",
        0);

    /* A generator and an async body run the same inline len
       across suspension, and an inlined leaf len keeps the
       callee span attribution for its errors. */
    assert_same_as_vm(
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT block_on_task\n"
        "PRIVATE GENERATOR FUNCTION lengths(MUTABLE VALUE "
        "xs: ARRAY OF integer) RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 5:\n"
        "\t\tYIELD len(xs) + i\n"
        "\t\txs.push(i)\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "END FUNCTION lengths\n"
        "PRIVATE ASYNCHRONOUS FUNCTION total_len(IMMUTABLE VALUE xs: "
        "ARRAY OF integer) RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 100:\n"
        "\t\tBIND total + len(xs) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION total_len\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 1, 2 END\n"
        "\tFOR IMMUTABLE VALUE value: integer IN lengths(xs):\n"
        "\t\tprint(value)\n"
        "\tEND\n"
        "\tprint(len(xs))\n"
        "\tprint(block_on_task(total_len(xs)))\n"
        "END FUNCTION main\n",
        0);

    /* Proven arithmetic keeps the exact overflow, division,
       and shift diagnostics, and sized numerics keep their
       own kind through the general path. */
    assert_same_as_vm(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 1 END\n"
        "\tMUTABLE VALUE VARIABLE total: integer = "
        "9223372036854775807\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 100:\n"
        "\t\tBIND total + len(xs) - 1 TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total + 1)\n"
        "END FUNCTION main\n",
        1);
    assert_same_as_vm(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 1 END\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tWHILE i LESS THAN 100:\n"
        "\t\tBIND total + len(xs) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total / (len(xs) - 1))\n"
        "END FUNCTION main\n",
        1);
    assert_same_as_vm(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 1 END\n"
        "\tIMMUTABLE VALUE VARIABLE small: i32 = 40i32\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE total: i32 = 0i32\n"
        "\tWHILE i LESS THAN 100:\n"
        "\t\tBIND total + small TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(len(xs))\n"
        "END FUNCTION main\n",
        0);

    /* On-stack replacement enters the len loop mid-call. */
    {
        RunResult osr_jit =
            run_source_options(HOT_SOURCE, 1, 32);
        RunResult osr_vm =
            run_source_options(HOT_SOURCE, 0, 32);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, osr_jit.status,
                                      osr_jit.diagnostics);
        TEST_ASSERT_EQUAL_STRING(osr_vm.output, osr_jit.output);
        TEST_ASSERT_EQUAL_STRING(osr_vm.diagnostics,
                                 osr_jit.diagnostics);
#if FREYA_JIT_SUPPORTED
        TEST_ASSERT_TRUE_MESSAGE(
            osr_jit.stats.jit_compiled >= 1,
            "len loop never tiered up");
#endif
    }
}
