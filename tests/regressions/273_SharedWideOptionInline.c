#include <stdio.h>
#include <string.h>

#include "freya/value.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: an option carrying a SHARED array, map,
   set, or dynamic payload paid an owned payload slot
   for every construction, and a map get or get_or whose
   stored value is wider than one word - a structure,
   tuple, or nested enumeration - fell back from the JIT
   probe to the general helper, which re-dispatched and
   re-probed. The inline enumeration marker now carries
   the SHARED form in the bit above the payload kind, so
   a SHARED single-word payload rides the inline word
   with the same ownership the slot had: retaining or
   releasing the enumeration adjusts only the payload
   object, and decoding restores the SHARED form. The
   JIT probe branches a wide get or get_or to a
   specialized helper with the stored value already
   located; it retains the value, wraps it for get,
   lands the result before releasing the receiver and
   key in VM order, and the generated code drains any
   queued finalizer. Wide insert and remove keep the
   general helper, where the previous value transfer
   and the mutation ordering stay in one place.
 *
 * The teeth are the allocation bound over a SHARED
 * option loop on the VM and the JIT, which the payload
 * slot breaks twice per round, and the JIT helper bound
 * over a hot wide and SHARED get loop, which the
 * general helper breaks three times per round. Around
 * them, exact behavior on the VM and the JIT: SHARED
 * array, map, set, and dynamic payloads through
 * construction, copy, pattern match, is_some, is_none,
 * value_or both ways, an array element, a structure
 * field, and map get, get_or, insert, and remove, with
 * mutation through an extracted alias visible through
 * every other alias; a bare container payload keeping
 * value semantics; structural equality of SHARED
 * payloads; wide structure, tuple, and nested
 * enumeration payloads through get and get_or, present
 * and missing, with the extracted value isolated from
 * the stored one; a tombstoned map and a SHARED
 * receiver map; a cycle closing through a SHARED
 * array inside an enumeration field, collected with no
 * leak; and the sort guard route search descending
 * through inline SHARED payloads, preserving and
 * changing the sorted shell at a chain leaf. */

static const char *behavior_source_a_head =
    "PRIVATE STRUCTURE Point:\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
    "END STRUCTURE Point\n"
    "\n"
    "PRIVATE STRUCTURE Holder:\n"
    "\tPUBLIC MUTABLE VALUE FIELD maybe: Maybe OF (SHARED ARRAY OF integer)\n"
    "\tPUBLIC MUTABLE VALUE FIELD wide: Maybe OF Point\n"
    "END STRUCTURE Holder\n"
    "\n"
    "PRIVATE TRAIT Show:\n"
    "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string\n"
    "END TRAIT Show\n"
    "\n"
    "IMPLEMENT Show FOR Point:\n"
    "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: Point) RETURNS IMMUTABLE VALUE string:\n"
    "\t\tRETURN \"point{SELF.x}\"\n"
    "\tEND FUNCTION show\n"
    "END IMPLEMENT Point\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE shared: SHARED ARRAY OF integer = ARRAY 1, 2 END AS SHARED ARRAY OF integer\n"
    "\tMUTABLE VALUE VARIABLE maybe: Maybe OF (SHARED ARRAY OF integer) = Some(shared)\n"
    "\tIMMUTABLE VALUE VARIABLE copy: Maybe OF (SHARED ARRAY OF integer) = maybe\n"
    "\tshared.push(3)\n"
    "\tprint(len(copy.value_or(ARRAY END AS SHARED ARRAY OF integer)))\n"
    "\tprint(copy.value_or(ARRAY END AS SHARED ARRAY OF integer) AT 2)\n"
    "\tprint(MATCH maybe { CASE Some(IMMUTABLE VALUE items) THEN len(items), CASE None THEN -1 })\n"
    "\tprint(maybe.is_some())\n"
    "\tprint(maybe.is_none())\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE items: ARRAY OF (Maybe OF (SHARED ARRAY OF integer)) = ARRAY Some(shared), None END\n"
    "\tprint(len((items AT 0).value_or(ARRAY END AS SHARED ARRAY OF integer)))\n"
    "\tprint((items AT 1).is_none())\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE holder: Holder = NEW Holder(maybe: Some(shared), wide: Some(NEW Point(x: 7, y: 8)))\n"
    "\tprint(len(holder.maybe.value_or(ARRAY END AS SHARED ARRAY OF integer)))\n"
    "\tprint(holder.wide.value_or(NEW Point(x: -1, y: -1)).x)\n"
    "\tMUTABLE VALUE VARIABLE holder_copy: Holder = holder\n"
    "\tshared.push(4)\n"
    "\tprint(len(holder_copy.maybe.value_or(ARRAY END AS SHARED ARRAY OF integer)))\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE by_name: Map OF string TO (SHARED ARRAY OF integer) = Map OF string TO (SHARED ARRAY OF integer) {}\n"
    ;

static const char *behavior_source_a_tail =
    "\tby_name.insert(\"a\", shared)\n"
    "\tIMMUTABLE VALUE VARIABLE got: SHARED ARRAY OF integer = by_name.get(\"a\").value_or(ARRAY END AS SHARED ARRAY OF integer)\n"
    "\tgot.push(5)\n"
    "\tprint(len(shared))\n"
    "\tprint(shared AT 4)\n"
    "\tprint(len(by_name.get_or(\"a\", ARRAY END AS SHARED ARRAY OF integer)))\n"
    "\tprint(by_name.get(\"missing\").is_none())\n"
    "\tprint(len(by_name.insert(\"a\", ARRAY 9 END AS SHARED ARRAY OF integer).value_or(ARRAY END AS SHARED ARRAY OF integer)))\n"
    "\tprint(len(by_name.remove(\"a\").value_or(ARRAY END AS SHARED ARRAY OF integer)))\n"
    "\tprint(len(shared))\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE points: Map OF string TO Point = Map OF string TO Point {}\n"
    "\tpoints.insert(\"p\", NEW Point(x: 11, y: 12))\n"
    "\tprint(points.get(\"p\").value_or(NEW Point(x: -1, y: -1)).x)\n"
    "\tprint(points.get_or(\"p\", NEW Point(x: -1, y: -1)).y)\n"
    "\tprint(points.get(\"missing\").value_or(NEW Point(x: -3, y: -4)).x)\n"
    "\tprint(points.get_or(\"missing\", NEW Point(x: -5, y: -6)).y)\n"
    "\tMUTABLE VALUE VARIABLE taken: Point = points.get(\"p\").value_or(NEW Point(x: -1, y: -1))\n"
    "\tBIND 99 TO taken.x\n"
    "\tprint(points.get_or(\"p\", NEW Point(x: -1, y: -1)).x)\n"
    "\tprint(points.insert(\"p\", NEW Point(x: 21, y: 22)).value_or(NEW Point(x: -1, y: -1)).x)\n"
    "\tprint(points.remove(\"p\").value_or(NEW Point(x: -1, y: -1)).x)\n"
    "\tprint(points.get(\"p\").is_none())\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE shown: SHARED DYNAMIC Show = NEW Point(x: 31, y: 32) AS SHARED DYNAMIC Show\n"
    "\tMUTABLE VALUE VARIABLE dyn_maybe: Maybe OF (SHARED DYNAMIC Show) = Some(shown)\n"
    "\tprint(dyn_maybe.value_or(shown).show())\n"
    "\tMUTABLE VALUE VARIABLE dyn_map: Map OF string TO (SHARED DYNAMIC Show) = Map OF string TO (SHARED DYNAMIC Show) {}\n"
    "\tdyn_map.insert(\"s\", shown)\n"
    "\tprint(dyn_map.get(\"s\").value_or(shown).show())\n"
    "\tprint(dyn_map.get_or(\"s\", shown).show())\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE shared_map: SHARED Map OF string TO integer = Map OF string TO integer { \"k\": 41 } AS SHARED Map OF string TO integer\n"
    "\tMUTABLE VALUE VARIABLE map_maybe: Maybe OF (SHARED Map OF string TO integer) = Some(shared_map)\n"
    "\tshared_map.insert(\"k2\", 42)\n"
    "\tprint(len(map_maybe.value_or(shared_map)))\n"
    "\tprint(map_maybe.value_or(shared_map).get_or(\"k2\", -1))\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE shared_set: SHARED Set OF integer = Set OF integer { 1, 2 } AS SHARED Set OF integer\n"
    "\tMUTABLE VALUE VARIABLE set_maybe: Maybe OF (SHARED Set OF integer) = Some(shared_set)\n"
    "\tshared_set.add(3)\n"
    "\tprint(len(set_maybe.value_or(shared_set)))\n"
    "\tprint(set_maybe.value_or(shared_set).contains(3))\n"
    "END FUNCTION main\n"
    ;

static const char *behavior_expected_a =
    "3\n"
    "3\n"
    "3\n"
    "true\n"
    "false\n"
    "3\n"
    "true\n"
    "3\n"
    "7\n"
    "4\n"
    "5\n"
    "5\n"
    "5\n"
    "true\n"
    "5\n"
    "1\n"
    "5\n"
    "11\n"
    "12\n"
    "-3\n"
    "-6\n"
    "11\n"
    "11\n"
    "21\n"
    "true\n"
    "point31\n"
    "point31\n"
    "point31\n"
    "2\n"
    "42\n"
    "3\n"
    "true\n"
    ;

static const char *behavior_source_b =
    "PRIVATE STRUCTURE Point:\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
    "END STRUCTURE Point\n"
    "\n"
    "PRIVATE STRUCTURE Holder:\n"
    "\tPUBLIC MUTABLE VALUE FIELD maybe: Maybe OF (SHARED ARRAY OF Holder)\n"
    "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
    "END STRUCTURE Holder\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE pairs: Map OF string TO (integer, string) = Map OF string TO (integer, string) {}\n"
    "\tpairs.insert(\"p\", (7, \"seven\"))\n"
    "\tprint(pairs.get(\"p\").value_or((0, \"none\")).0)\n"
    "\tprint(pairs.get_or(\"p\", (0, \"none\")).1)\n"
    "\tprint(pairs.get(\"missing\").value_or((-1, \"missing\")).1)\n"
    "\tprint(pairs.get_or(\"missing\", (-2, \"fallback\")).0)\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE nested: Map OF string TO (Maybe OF Point) = Map OF string TO (Maybe OF Point) {}\n"
    "\tnested.insert(\"n\", Some(NEW Point(x: 13, y: 14)))\n"
    "\tprint(nested.get(\"n\").value_or(None).value_or(NEW Point(x: -1, y: -1)).x)\n"
    "\tprint(nested.get_or(\"n\", None).value_or(NEW Point(x: -1, y: -1)).y)\n"
    "\tnested.insert(\"e\", None)\n"
    "\tprint(nested.get(\"e\").value_or(Some(NEW Point(x: -7, y: -7))).is_none())\n"
    "\tprint(nested.get(\"missing\").is_none())\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE bare: ARRAY OF integer = ARRAY 1, 2 END\n"
    "\tMUTABLE VALUE VARIABLE bare_maybe: Maybe OF (ARRAY OF integer) = Some(bare)\n"
    "\tbare.push(3)\n"
    "\tprint(len(bare_maybe.value_or(ARRAY END)))\n"
    "\tMUTABLE VALUE VARIABLE extracted: ARRAY OF integer = bare_maybe.value_or(ARRAY END)\n"
    "\textracted.push(9)\n"
    "\tprint(len(bare))\n"
    "\tprint(len(bare_maybe.value_or(ARRAY END)))\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE shared: SHARED ARRAY OF integer = ARRAY 1, 2 END AS SHARED ARRAY OF integer\n"
    "\tMUTABLE VALUE VARIABLE maybe: Maybe OF (SHARED ARRAY OF integer) = Some(shared)\n"
    "\tprint(maybe EQUAL Some(shared))\n"
    "\tIMMUTABLE VALUE VARIABLE none_maybe: Maybe OF (SHARED ARRAY OF integer) = None\n"
    "\tprint(maybe EQUAL none_maybe)\n"
    "\tMUTABLE VALUE VARIABLE other: SHARED ARRAY OF integer = ARRAY 1, 2 END AS SHARED ARRAY OF integer\n"
    "\tprint(maybe EQUAL Some(other))\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE cycle_xs: SHARED ARRAY OF Holder = ARRAY END AS SHARED ARRAY OF Holder\n"
    "\tMUTABLE VALUE VARIABLE holder: Holder = NEW Holder(maybe: Some(cycle_xs), value: 42)\n"
    "\tcycle_xs.push(holder)\n"
    "\tprint((cycle_xs AT 0).value)\n"
    "\tprint(len(holder.maybe.value_or(ARRAY END AS SHARED ARRAY OF Holder)))\n"
    "\tprint((holder.maybe.value_or(ARRAY END AS SHARED ARRAY OF Holder) AT 0).value)\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE tomb: Map OF string TO Point = Map OF string TO Point {}\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 64:\n"
    "\t\ttomb.insert(\"key{i}\", NEW Point(x: i, y: i * 2))\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tBIND 0 TO i\n"
    "\tWHILE i LESS THAN 64:\n"
    "\t\tIF i % 2 EQUAL 0:\n"
    "\t\t\ttomb.remove(\"key{i}\")\n"
    "\t\tEND\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(tomb.get(\"key63\").value_or(NEW Point(x: -1, y: -1)).y)\n"
    "\tprint(tomb.get_or(\"key61\", NEW Point(x: -1, y: -1)).x)\n"
    "\tprint(tomb.get(\"key62\").is_none())\n"
    "\tprint(len(tomb))\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE shared_points: SHARED Map OF string TO Point = Map OF string TO Point { \"p\": NEW Point(x: 17, y: 18) } AS SHARED Map OF string TO Point\n"
    "\tprint(shared_points.get(\"p\").value_or(NEW Point(x: -1, y: -1)).x)\n"
    "\tprint(shared_points.get_or(\"p\", NEW Point(x: -1, y: -1)).y)\n"
    "END FUNCTION main\n"
    ;

static const char *behavior_expected_b =
    "7\n"
    "seven\n"
    "missing\n"
    "-2\n"
    "13\n"
    "14\n"
    "true\n"
    "true\n"
    "2\n"
    "3\n"
    "2\n"
    "true\n"
    "false\n"
    "true\n"
    "42\n"
    "1\n"
    "42\n"
    "126\n"
    "61\n"
    "true\n"
    "32\n"
    "17\n"
    "18\n"
    ;

static const char *sort_preserving_source =
    "PRIVATE ENUMERATION Chain:\n"
    "\tLeaf(SHARED ARRAY OF integer)\n"
    "\tLink(SHARED Map OF string TO Chain)\n"
    "END ENUMERATION Chain\n"
    "PRIVATE FUNCTION build(IMMUTABLE VALUE depth: integer, IMMUTABLE VALUE leaf: SHARED ARRAY OF integer, IMMUTABLE VALUE mark: integer) RETURNS IMMUTABLE VALUE Chain:\n"
    "\tMUTABLE VALUE VARIABLE chain: Chain = Chain::Leaf(leaf)\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..depth:\n"
    "\t\tMUTABLE VALUE VARIABLE table: SHARED Map OF string TO Chain = Map OF string TO Chain { \"next\": chain } AS SHARED Map OF string TO Chain\n"
    "\t\tBIND Chain::Link(table) TO chain\n"
    "\tEND\n"
    "\tMUTABLE VALUE VARIABLE marked: SHARED ARRAY OF integer = ARRAY mark END AS SHARED ARRAY OF integer\n"
    "\tMUTABLE VALUE VARIABLE outer: SHARED Map OF string TO Chain = Map OF string TO Chain { \"next\": chain, \"mark\": Chain::Leaf(marked) } AS SHARED Map OF string TO Chain\n"
    "\tRETURN Chain::Link(outer)\n"
    "END FUNCTION build\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE xs: SHARED ARRAY OF integer = ARRAY 3, 1, 2 END AS SHARED ARRAY OF integer\n"
    "\tMUTABLE VALUE VARIABLE root: Chain = build(2, xs, 7)\n"
    "\tMUTABLE VALUE VARIABLE replacement: Chain = build(2, xs, 8)\n"
    "\tMUTABLE VALUE VARIABLE done: boolean = FALSE\n"
    "\tDEFER print(len(xs))\n"
    "\tDEFER print(xs AT 0)\n"
    "\txs.sort(ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE root, MUTABLE VALUE replacement, MUTABLE VALUE done (IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE integer:\n"
    "\t\tIF NOT done:\n"
    "\t\t\tBIND TRUE TO done\n"
    "\t\t\tBIND replacement TO root\n"
    "\t\tEND\n"
    "\t\tRETURN a - b\n"
    "\tEND)\n"
    "\tprint(xs AT 0)\n"
    "\tMATCH root:\n"
    "\t\tCASE Link(IMMUTABLE VALUE table):\n"
    "\t\t\tMATCH table.get(\"mark\").value_or(Chain::Leaf(xs)):\n"
    "\t\t\t\tCASE Leaf(IMMUTABLE VALUE marked):\n"
    "\t\t\t\t\tprint(marked AT 0)\n"
    "\t\t\t\tEND\n"
    "\t\t\t\tCASE Link(IMMUTABLE VALUE ignored):\n"
    "\t\t\t\t\tprint(0)\n"
    "\t\t\t\tEND\n"
    "\t\t\tEND\n"
    "\t\tEND\n"
    "\t\tCASE Leaf(IMMUTABLE VALUE ignored):\n"
    "\t\t\tprint(0)\n"
    "\t\tEND\n"
    "\tEND\n"
    "END FUNCTION main\n"
    ;

static const char *sort_changing_source =
    "PRIVATE ENUMERATION Chain:\n"
    "\tLeaf(SHARED ARRAY OF integer)\n"
    "\tLink(SHARED Map OF string TO Chain)\n"
    "END ENUMERATION Chain\n"
    "PRIVATE FUNCTION build(IMMUTABLE VALUE depth: integer, IMMUTABLE VALUE leaf: SHARED ARRAY OF integer, IMMUTABLE VALUE mark: integer) RETURNS IMMUTABLE VALUE Chain:\n"
    "\tMUTABLE VALUE VARIABLE chain: Chain = Chain::Leaf(leaf)\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..depth:\n"
    "\t\tMUTABLE VALUE VARIABLE table: SHARED Map OF string TO Chain = Map OF string TO Chain { \"next\": chain } AS SHARED Map OF string TO Chain\n"
    "\t\tBIND Chain::Link(table) TO chain\n"
    "\tEND\n"
    "\tMUTABLE VALUE VARIABLE marked: SHARED ARRAY OF integer = ARRAY mark END AS SHARED ARRAY OF integer\n"
    "\tMUTABLE VALUE VARIABLE outer: SHARED Map OF string TO Chain = Map OF string TO Chain { \"next\": chain, \"mark\": Chain::Leaf(marked) } AS SHARED Map OF string TO Chain\n"
    "\tRETURN Chain::Link(outer)\n"
    "END FUNCTION build\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE xs: SHARED ARRAY OF integer = ARRAY 3, 1, 2 END AS SHARED ARRAY OF integer\n"
    "\tMUTABLE VALUE VARIABLE ys: SHARED ARRAY OF integer = ARRAY 9 END AS SHARED ARRAY OF integer\n"
    "\tMUTABLE VALUE VARIABLE root: Chain = build(2, xs, 7)\n"
    "\tMUTABLE VALUE VARIABLE replacement: Chain = build(2, ys, 8)\n"
    "\tMUTABLE VALUE VARIABLE done: boolean = FALSE\n"
    "\tDEFER print(len(xs))\n"
    "\tDEFER print(xs AT 0)\n"
    "\txs.sort(ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE root, MUTABLE VALUE replacement, MUTABLE VALUE done (IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE integer:\n"
    "\t\tIF NOT done:\n"
    "\t\t\tBIND TRUE TO done\n"
    "\t\t\tBIND replacement TO root\n"
    "\t\tEND\n"
    "\t\tRETURN a - b\n"
    "\tEND)\n"
    "\tprint(xs AT 0)\n"
    "\tMATCH root:\n"
    "\t\tCASE Link(IMMUTABLE VALUE table):\n"
    "\t\t\tMATCH table.get(\"mark\").value_or(Chain::Leaf(xs)):\n"
    "\t\t\t\tCASE Leaf(IMMUTABLE VALUE marked):\n"
    "\t\t\t\t\tprint(marked AT 0)\n"
    "\t\t\t\tEND\n"
    "\t\t\t\tCASE Link(IMMUTABLE VALUE ignored):\n"
    "\t\t\t\t\tprint(0)\n"
    "\t\t\t\tEND\n"
    "\t\t\tEND\n"
    "\t\tEND\n"
    "\t\tCASE Leaf(IMMUTABLE VALUE ignored):\n"
    "\t\t\tprint(0)\n"
    "\t\tEND\n"
    "\tEND\n"
    "END FUNCTION main\n"
    ;

void test_regression_273_shared_wide_option_inline(void) {
    size_t baseline = freya_runtime_live_objects();
    static char behavior_source_a[8192];
    int jit_enabled;
    strcpy(behavior_source_a, behavior_source_a_head);
    strcat(behavior_source_a, behavior_source_a_tail);
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        const char *sources[2] = {behavior_source_a,
                                  behavior_source_b};
        const char *expected[2] = {behavior_expected_a,
                                   behavior_expected_b};
        size_t part;
        for (part = 0; part < 2; part++) {
            RunResult behavior = run_source_options(
                sources[part], jit_enabled, 1);
            TEST_ASSERT_EQUAL_INT_MESSAGE(
                0, behavior.status, behavior.diagnostics);
            TEST_ASSERT_EQUAL_STRING(expected[part],
                                     behavior.output);
            TEST_ASSERT_EQUAL_UINT_MESSAGE(
                baseline, freya_runtime_live_objects(),
                "heap objects leaked");
        }
    }


    /* The sort guard route search descends through the
       inline SHARED payloads of a chain of enumerations
       and shared maps: replacing the root with a chain
       keeping the same shell at the leaf stands, and a
       chain putting a different shell there is the
       E1010 mutation error. */
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        RunResult preserving = run_source_options(
            sort_preserving_source, jit_enabled, 1);
        RunResult changing = run_source_options(
            sort_changing_source, jit_enabled, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(
            0, preserving.status, preserving.diagnostics);
        TEST_ASSERT_EQUAL_STRING("1\n8\n1\n3\n",
                                 preserving.output);
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, changing.status,
                                      changing.diagnostics);
        TEST_ASSERT_EQUAL_STRING("3\n3\n", changing.output);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(changing.diagnostics, "error[E1010]"),
            changing.diagnostics);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }

    /* The allocation bound: 20000 rounds of a SHARED map
       get with value_or plus a Some construction with
       value_or allocate nothing per round once the map
       and the shared array exist, where the owned
       payload slot allocated twice per round. */
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        char message[160];
        size_t allocations_before =
            freya_runtime_total_allocations();
        RunResult loop = run_source_options(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tMUTABLE VALUE VARIABLE shared: SHARED ARRAY OF "
            "integer = ARRAY 5, 6 END AS SHARED ARRAY OF "
            "integer\n"
            "\tMUTABLE VALUE VARIABLE fallback: SHARED ARRAY "
            "OF integer = ARRAY 0 END AS SHARED ARRAY OF "
            "integer\n"
            "\tMUTABLE VALUE VARIABLE m: Map OF string TO "
            "(SHARED ARRAY OF integer) = Map OF string TO "
            "(SHARED ARRAY OF integer) {}\n"
            "\tIMMUTABLE VALUE VARIABLE key: string = \"a\" + "
            "\"b\"\n"
            "\tm.insert(key, shared)\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 20000:\n"
            "\t\tBIND total + m.get(key).value_or(fallback) "
            "AT 0 TO total\n"
            "\t\tIMMUTABLE VALUE VARIABLE maybe: Maybe OF "
            "(SHARED ARRAY OF integer) = Some(shared)\n"
            "\t\tBIND total + maybe.value_or(fallback) AT 1 "
            "TO total\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tprint(total)\n"
            "END FUNCTION main\n",
            jit_enabled, 1);
        size_t allocations =
            freya_runtime_total_allocations() -
            allocations_before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, loop.status,
                                      loop.diagnostics);
        TEST_ASSERT_EQUAL_STRING("220000\n", loop.output);
        snprintf(message, sizeof message,
                 "SHARED option loop allocated %zu heap "
                 "objects",
                 allocations);
        TEST_ASSERT_TRUE_MESSAGE(allocations <= (size_t)2000,
                                 message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }

    /* The helper bound: 20000 rounds of wide get,
       SHARED get, and SHARED insert through a cached key
       finish
       in the probe and the specialized wide helper, so
       the general helpers stay near the baseline loop
       where the fallback alone added three calls per
       round. */
    {
        char message[160];
        RunResult baseline_loop = run_source_options(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 20000:\n"
            "\t\tBIND total + 7 TO total\n"
            "\t\tBIND total + 7 TO total\n"
            "\t\tBIND total + 7 TO total\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tprint(total)\n"
            "END FUNCTION main\n",
            1, 1);
        RunResult hot = run_source_options(
            "PRIVATE STRUCTURE Point:\n"
            "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
            "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
            "END STRUCTURE Point\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE points: Map OF string TO Point = Map OF string TO Point {}\n"
            "\tMUTABLE VALUE VARIABLE m: Map OF string TO (SHARED ARRAY OF integer) = Map OF string TO (SHARED ARRAY OF integer) {}\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 64:\n"
            "\t\tpoints.insert(\"key{i}\", NEW Point(x: i, y: i + 1))\n"
            "\t\tm.insert(\"key{i}\", ARRAY i, i + 1 END AS SHARED ARRAY OF integer)\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tIMMUTABLE VALUE VARIABLE key: string = \"key{17}\"\n"
            "\tIMMUTABLE VALUE VARIABLE point_fallback: Point = NEW Point(x: -1, y: -1)\n"
            "\tIMMUTABLE VALUE VARIABLE shared_value: SHARED ARRAY OF integer = ARRAY 17, 18 END AS SHARED ARRAY OF integer\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tBIND 0 TO i\n"
            "\tWHILE i LESS THAN 20000:\n"
            "\t\tBIND total + MATCH points.get(key) { CASE Some(IMMUTABLE VALUE p) THEN p.x, CASE None THEN -1 } TO total\n"
            "\t\tBIND total + MATCH m.insert(key, shared_value) { CASE Some(IMMUTABLE VALUE prev) THEN 2, CASE None THEN -1 } TO total\n"
            "\t\tBIND total + MATCH m.get(key) { CASE Some(IMMUTABLE VALUE xs) THEN 2, CASE None THEN -1 } TO total\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tprint(total)\n"
            "END FUNCTION main\n",
            1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(
            0, baseline_loop.status,
            baseline_loop.diagnostics);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                      hot.diagnostics);
        TEST_ASSERT_EQUAL_STRING("420000\n", hot.output);
        snprintf(message, sizeof message,
                 "hot wide and SHARED get loop added %zu JIT "
                 "helpers over the baseline loop",
                 hot.stats.jit_helper_calls -
                     baseline_loop.stats.jit_helper_calls);
        TEST_ASSERT_TRUE_MESSAGE(
            hot.stats.jit_helper_calls <=
                baseline_loop.stats.jit_helper_calls +
                    (size_t)2000,
            message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }
}
