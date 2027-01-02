#include <stdio.h>
#include <string.h>

#include "freya/value.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: the fused payload tail stopped at
   sixteen slots although the bare array value_aux
   records the tail count in five bits, so a
   thirty-one-element enumeration array literal, its
   clone, a thirty-one-field structure, and an
   enumeration over that structure each paid a
   private payload slot behind every wider-payload
   enumeration past the sixteenth, at construction
   and again at every retained copy, spine copy, and
   snapshot. The tail bound is now the thirty-one
   the five-bit count names exactly, swept through
   the compiler fused cap, the JIT eligibility and
   provenance descriptor bounds, the hostile-bytecode
   clamps, and the retained-copy tail scans, so
   construction and copy fuse every slot the encoding
   can name and the thirty-second element keeps the
   private slot. Ownership is unchanged: the tail
   sits past the usable capacity, capacity counts it,
   growth moves it and repoints every fused element,
   a retained copy shares or carries it, and an
   element or field moved out or promoted to a
   reference place materializes a private slot before
   it escapes, so no tail slot is pooled or moved
   under a live enumeration outside its owner.
 *
 * The teeth are the allocation bound over a loop
 * building a thirty-one-element enumeration array,
 * cloning it, building a thirty-one-field structure,
 * and copying it: each value is its one allocation
 * with the whole tail fused, where the sixteen cap
 * paid fifteen private slots behind the array, its
 * clone, the structure, and its copy on top. Around
 * them, exact behavior on the VM and the JIT: clone
 * and copy writes apart from the source at the
 * seventeenth and thirty-first slots, growth past
 * the tail, pop, insert, and remove escapes, a
 * reference alias, shared conversion, map values
 * and entries snapshots of twenty-four enumerations,
 * an enumeration over the wide structure copied
 * whole, and a thirty-two-element array past the
 * bound, all with no heap leak. */

static const char *behavior_source_head =
    "PRIVATE ENUMERATION Wrap:\n"
    "\tSpan(range)\n"
    "\tNested(Wrap)\n"
    "\tWideHeld(Wide)\n"
    "\tEmpty\n"
    "END ENUMERATION Wrap\n"
    "\n"
    "PRIVATE STRUCTURE Wide:\n"
    "\tPUBLIC MUTABLE VALUE FIELD f0: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f1: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f2: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f3: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f4: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f5: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f6: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f7: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f8: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f9: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f10: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f11: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f12: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f13: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f14: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f15: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f16: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f17: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f18: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f19: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f20: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f21: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f22: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f23: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f24: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f25: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f26: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f27: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f28: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f29: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f30: Wrap\n"
    "END STRUCTURE Wide\n"
    "\n"
    "PRIVATE FUNCTION show(IMMUTABLE VALUE w: Wrap) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN MATCH w { CASE Wrap::Span(IMMUTABLE VALUE r) THEN len(r), CASE Wrap::Nested(IMMUTABLE VALUE n) THEN show(n) + 1000, CASE Wrap::WideHeld(IMMUTABLE VALUE wide) THEN show(wide.f30) + 2000, CASE Wrap::Empty THEN -1 }\n"
    "END FUNCTION show\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE xs: ARRAY OF Wrap = ARRAY Wrap::Span(0..2), Wrap::Span(0..3), Wrap::Span(0..4), Wrap::Span(0..5), Wrap::Span(0..6), Wrap::Span(0..7), Wrap::Span(0..8), Wrap::Span(0..9), Wrap::Span(0..10), Wrap::Span(0..11), Wrap::Span(0..12), Wrap::Span(0..13), Wrap::Span(0..14), Wrap::Span(0..15), Wrap::Span(0..16), Wrap::Span(0..17), Wrap::Span(0..18), Wrap::Span(0..19), Wrap::Span(0..20), Wrap::Span(0..21), Wrap::Span(0..22), Wrap::Span(0..23), Wrap::Span(0..24), Wrap::Span(0..25), Wrap::Span(0..26), Wrap::Span(0..27), Wrap::Span(0..28), Wrap::Span(0..29), Wrap::Span(0..30), Wrap::Span(0..31), Wrap::Span(0..32) END\n"
    "\tMUTABLE VALUE VARIABLE ys: ARRAY OF Wrap = xs.clone()\n"
    "\tBIND Wrap::Span(0..9) TO ys AT 30\n"
    "\tprint(show(xs AT 30) + show(ys AT 30) + show(ys AT 16) + len(ys))\n"
    "\tMUTABLE VALUE VARIABLE grown: ARRAY OF Wrap = xs\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..40:\n"
    "\t\tgrown.push(Wrap::Span(0..3))\n"
    "\tEND\n"
    "\tBIND Wrap::Nested(Wrap::Span(0..5)) TO grown AT 17\n"
    "\tprint(len(grown) + show(grown AT 17) + show(xs AT 17) + show(grown AT 70))\n"
    "\tMUTABLE VALUE VARIABLE popped_copy: ARRAY OF Wrap = xs.clone()\n"
    "\tMUTABLE VALUE VARIABLE popped: Wrap = popped_copy.pop().value_or(Wrap::Empty)\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..40:\n"
    "\t\tpopped_copy.push(Wrap::Span(0..4))\n"
    "\tEND\n"
    "\tprint(show(popped) + len(popped_copy) + show(popped_copy AT 29))\n"
    "\tMUTABLE VALUE VARIABLE inserted: ARRAY OF Wrap = xs.clone()\n"
    "\tinserted.insert(1, Wrap::Span(0..8))\n"
    "\tMUTABLE VALUE VARIABLE removed: Wrap = inserted.remove(31).value_or(Wrap::Empty)\n"
    "\tprint(len(inserted) + show(inserted AT 1) + show(removed) + show(xs AT 30))\n"
    "\tMUTABLE REFERENCE VARIABLE alias: Wrap = ys AT 20\n"
    "\tBIND Wrap::Span(0..6) TO alias\n"
    "\tprint(show(ys AT 20) + show(xs AT 20))\n"
    "\n";

static const char *behavior_source_tail =
    "\tMUTABLE VALUE VARIABLE shared: SHARED ARRAY OF Wrap = xs AS SHARED ARRAY OF Wrap\n"
    "\tMUTABLE VALUE VARIABLE shared_alias: SHARED ARRAY OF Wrap = shared\n"
    "\tshared_alias.push(Wrap::Span(0..7))\n"
    "\tBIND Wrap::Span(0..11) TO shared_alias AT 25\n"
    "\tprint(len(shared) + show(shared AT 25) + show(xs AT 25))\n"
    "\tMUTABLE VALUE VARIABLE table: Map OF integer TO Wrap = Map OF integer TO Wrap {}\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..24:\n"
    "\t\ttable.insert(i, Wrap::Span(0..i + 2))\n"
    "\tEND\n"
    "\tMUTABLE VALUE VARIABLE values: ARRAY OF Wrap = table.values()\n"
    "\tMUTABLE VALUE VARIABLE entries: ARRAY OF (integer, Wrap) = table.entries()\n"
    "\tBIND Wrap::Span(0..13) TO values AT 23\n"
    "\tprint(len(values) + show(values AT 23) + show((entries AT 23).1) + show(table.get(23).value_or(Wrap::Empty)))\n"
    "\tMUTABLE VALUE VARIABLE wide: Wide = NEW Wide(f0: Wrap::Span(0..2), f1: Wrap::Span(0..3), f2: Wrap::Span(0..4), f3: Wrap::Span(0..5), f4: Wrap::Span(0..6), f5: Wrap::Span(0..7), f6: Wrap::Span(0..8), f7: Wrap::Span(0..9), f8: Wrap::Span(0..10), f9: Wrap::Span(0..11), f10: Wrap::Span(0..12), f11: Wrap::Span(0..13), f12: Wrap::Span(0..14), f13: Wrap::Span(0..15), f14: Wrap::Span(0..16), f15: Wrap::Span(0..17), f16: Wrap::Span(0..18), f17: Wrap::Span(0..19), f18: Wrap::Span(0..20), f19: Wrap::Span(0..21), f20: Wrap::Span(0..22), f21: Wrap::Span(0..23), f22: Wrap::Span(0..24), f23: Wrap::Span(0..25), f24: Wrap::Span(0..26), f25: Wrap::Span(0..27), f26: Wrap::Span(0..28), f27: Wrap::Span(0..29), f28: Wrap::Span(0..30), f29: Wrap::Span(0..31), f30: Wrap::Span(0..32))\n"
    "\tMUTABLE VALUE VARIABLE wide_copy: Wide = wide\n"
    "\tBIND Wrap::Span(0..14) TO wide_copy.f30\n"
    "\tBIND Wrap::Span(0..15) TO wide_copy.f16\n"
    "\tprint(show(wide.f30) + show(wide_copy.f30) + show(wide.f16) + show(wide_copy.f16))\n"
    "\tMUTABLE VALUE VARIABLE held: Wrap = Wrap::WideHeld(NEW Wide(f0: Wrap::Span(0..2), f1: Wrap::Span(0..3), f2: Wrap::Span(0..4), f3: Wrap::Span(0..5), f4: Wrap::Span(0..6), f5: Wrap::Span(0..7), f6: Wrap::Span(0..8), f7: Wrap::Span(0..9), f8: Wrap::Span(0..10), f9: Wrap::Span(0..11), f10: Wrap::Span(0..12), f11: Wrap::Span(0..13), f12: Wrap::Span(0..14), f13: Wrap::Span(0..15), f14: Wrap::Span(0..16), f15: Wrap::Span(0..17), f16: Wrap::Span(0..18), f17: Wrap::Span(0..19), f18: Wrap::Span(0..20), f19: Wrap::Span(0..21), f20: Wrap::Span(0..22), f21: Wrap::Span(0..23), f22: Wrap::Span(0..24), f23: Wrap::Span(0..25), f24: Wrap::Span(0..26), f25: Wrap::Span(0..27), f26: Wrap::Span(0..28), f27: Wrap::Span(0..29), f28: Wrap::Span(0..30), f29: Wrap::Span(0..31), f30: Wrap::Span(0..32)))\n"
    "\tMUTABLE VALUE VARIABLE held_copy: Wrap = held\n"
    "\tprint(show(held) + show(held_copy))\n"
    "\tMUTABLE VALUE VARIABLE past: ARRAY OF Wrap = ARRAY Wrap::Span(0..2), Wrap::Span(0..3), Wrap::Span(0..4), Wrap::Span(0..5), Wrap::Span(0..6), Wrap::Span(0..7), Wrap::Span(0..8), Wrap::Span(0..9), Wrap::Span(0..10), Wrap::Span(0..11), Wrap::Span(0..12), Wrap::Span(0..13), Wrap::Span(0..14), Wrap::Span(0..15), Wrap::Span(0..16), Wrap::Span(0..17), Wrap::Span(0..18), Wrap::Span(0..19), Wrap::Span(0..20), Wrap::Span(0..21), Wrap::Span(0..22), Wrap::Span(0..23), Wrap::Span(0..24), Wrap::Span(0..25), Wrap::Span(0..26), Wrap::Span(0..27), Wrap::Span(0..28), Wrap::Span(0..29), Wrap::Span(0..30), Wrap::Span(0..31), Wrap::Span(0..32), Wrap::Span(0..33) END\n"
    "\tMUTABLE VALUE VARIABLE past_copy: ARRAY OF Wrap = past.clone()\n"
    "\tBIND Wrap::Span(0..17) TO past_copy AT 31\n"
    "\tprint(len(past_copy) + show(past AT 31) + show(past_copy AT 31) + show(past_copy AT 30))\n"
    "END FUNCTION main\n"
    "\n";

static const char *behavior_source_joined(void) {
    static char buffer[16384];
    snprintf(buffer, sizeof buffer, "%s%s",
             behavior_source_head, behavior_source_tail);
    return buffer;
}

static const char *behavior_expected =
    "90\n1098\n133\n103\n28\n70\n87\n79\n4064\n114\n";

static const char *loop_source =
    "PRIVATE ENUMERATION Wrap:\n"
    "\tSpan(range)\n"
    "\tNested(Wrap)\n"
    "\tWideHeld(Wide)\n"
    "\tEmpty\n"
    "END ENUMERATION Wrap\n"
    "\n"
    "PRIVATE STRUCTURE Wide:\n"
    "\tPUBLIC MUTABLE VALUE FIELD f0: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f1: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f2: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f3: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f4: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f5: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f6: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f7: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f8: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f9: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f10: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f11: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f12: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f13: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f14: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f15: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f16: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f17: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f18: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f19: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f20: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f21: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f22: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f23: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f24: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f25: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f26: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f27: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f28: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f29: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f30: Wrap\n"
    "END STRUCTURE Wide\n"
    "\n"
    "PRIVATE FUNCTION show(IMMUTABLE VALUE w: Wrap) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN MATCH w { CASE Wrap::Span(IMMUTABLE VALUE r) THEN len(r), CASE Wrap::Nested(IMMUTABLE VALUE n) THEN show(n) + 1000, CASE Wrap::WideHeld(IMMUTABLE VALUE wide) THEN show(wide.f30) + 2000, CASE Wrap::Empty THEN -1 }\n"
    "END FUNCTION show\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tFOR IMMUTABLE VALUE round: integer IN 0..20000:\n"
    "\t\tMUTABLE VALUE VARIABLE xs: ARRAY OF Wrap = ARRAY Wrap::Span(0..2), Wrap::Span(0..3), Wrap::Span(0..4), Wrap::Span(0..5), Wrap::Span(0..6), Wrap::Span(0..7), Wrap::Span(0..8), Wrap::Span(0..9), Wrap::Span(0..10), Wrap::Span(0..11), Wrap::Span(0..12), Wrap::Span(0..13), Wrap::Span(0..14), Wrap::Span(0..15), Wrap::Span(0..16), Wrap::Span(0..17), Wrap::Span(0..18), Wrap::Span(0..19), Wrap::Span(0..20), Wrap::Span(0..21), Wrap::Span(0..22), Wrap::Span(0..23), Wrap::Span(0..24), Wrap::Span(0..25), Wrap::Span(0..26), Wrap::Span(0..27), Wrap::Span(0..28), Wrap::Span(0..29), Wrap::Span(0..30), Wrap::Span(0..31), Wrap::Span(0..32) END\n"
    "\t\tMUTABLE VALUE VARIABLE ys: ARRAY OF Wrap = xs.clone()\n"
    "\t\tMUTABLE VALUE VARIABLE wide: Wide = NEW Wide(f0: Wrap::Span(0..2), f1: Wrap::Span(0..3), f2: Wrap::Span(0..4), f3: Wrap::Span(0..5), f4: Wrap::Span(0..6), f5: Wrap::Span(0..7), f6: Wrap::Span(0..8), f7: Wrap::Span(0..9), f8: Wrap::Span(0..10), f9: Wrap::Span(0..11), f10: Wrap::Span(0..12), f11: Wrap::Span(0..13), f12: Wrap::Span(0..14), f13: Wrap::Span(0..15), f14: Wrap::Span(0..16), f15: Wrap::Span(0..17), f16: Wrap::Span(0..18), f17: Wrap::Span(0..19), f18: Wrap::Span(0..20), f19: Wrap::Span(0..21), f20: Wrap::Span(0..22), f21: Wrap::Span(0..23), f22: Wrap::Span(0..24), f23: Wrap::Span(0..25), f24: Wrap::Span(0..26), f25: Wrap::Span(0..27), f26: Wrap::Span(0..28), f27: Wrap::Span(0..29), f28: Wrap::Span(0..30), f29: Wrap::Span(0..31), f30: Wrap::Span(0..32))\n"
    "\t\tMUTABLE VALUE VARIABLE wide_copy: Wide = wide\n"
    "\t\tBIND total + show(ys AT 30) + show(wide_copy.f30) TO total\n"
    "\tEND\n"
    "\tprint(total)\n"
    "END FUNCTION main\n"
    "\n";

void test_regression_308_tail_cap_expansion(void) {
    size_t baseline = freya_runtime_live_objects();
    int jit_enabled;
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        RunResult behavior = run_source_options(
            behavior_source_joined(), jit_enabled, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, behavior.status,
                                      behavior.diagnostics);
        TEST_ASSERT_EQUAL_STRING(behavior_expected,
                                 behavior.output);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }

    /* 20000 rounds of a thirty-one-element
       enumeration array literal and clone and a
       thirty-one-field structure and copy: four
       allocations a round with every payload slot
       fused into a tail, where the sixteen cap paid
       fifteen private slots behind each of the four
       values on top of it. */
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        char message[160];
        size_t before = freya_runtime_total_allocations();
        RunResult loop = run_source_options(
            loop_source, jit_enabled, 1);
        size_t allocations =
            freya_runtime_total_allocations() - before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, loop.status,
                                      loop.diagnostics);
        TEST_ASSERT_EQUAL_STRING("1280000\n", loop.output);
        snprintf(message, sizeof message,
                 "wide tail values allocated %zu objects",
                 allocations);
        TEST_ASSERT_TRUE_MESSAGE(allocations <= (size_t)200000,
                                 message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }
}
