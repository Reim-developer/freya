#include <string.h>

#include "freya/gc.h"
#include "freya/value.h"
#include "unity.h"
#include "vm/internal.h"
#include "../test_util.h"

/* Regression: hashing a map key or set element recursed once
   per nesting level, so a key nested 200,000 levels deep (a
   recursive enumeration wrapped in a loop, say) overflowed
   the C stack and segfaulted on insert and on lookup. The
   checker half of the same defect: the hashable check
   recursed through a recursive enumeration payload with no
   seen set, so any recursive enumeration key type at all,
   however shallow the value, segfaulted the checker before
   the program ran. Hashing now runs on an explicit heap
   worklist and the hashable check is coinductive over the
   enumeration types on its path, exactly as scalar equality
   already was.

   The teeth are the depth and the recursive key type:
   without the worklist the deep programs and the C-level
   chains below segfault hashing, and without the seen set
   the recursive key programs segfault checking. Exact hash
   values for shallow keys are pinned first, computed from
   the recursive definition the worklist replaces, so the
   iterative walk cannot drift the hash of any existing key:
   field order, variant mixing, string bytes, and the
   reference dereference all hash as they did. */

#define CHAIN_DEPTH 200000

static void expect_both(const char *source, const char *expected) {
    size_t baseline = freya_runtime_live_objects();
    RunResult jit = run_source_options(source, 1, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline,
                                   freya_runtime_live_objects(),
                                   "jit run leaked");
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, vm.status, vm.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, vm.output);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline,
                                   freya_runtime_live_objects(),
                                   "vm run leaked");
}

static void expect_hash(FreyaValue value, uint64_t expected) {
    /* TEST_ASSERT_TRUE, not the UINT64 form: Unity compiles
       the 64-bit assertions out on 32-bit targets, which
       would silently drop every pin below there. */
    TEST_ASSERT_TRUE(expected == freya_vm_hash_value(&value));
    freya_value_release(value);
}

static FreyaValue tuple_of(FreyaValue first, FreyaValue second,
                           FreyaValue third, size_t length) {
    FreyaValue tuple = freya_value_tuple(length);
    if (length > 0) tuple.tuple_fields[0] = first;
    if (length > 1) tuple.tuple_fields[1] = second;
    if (length > 2) tuple.tuple_fields[2] = third;
    return tuple;
}

void test_regression_254_iterative_hash(void) {
    static FreyaIrEnumDecl enum_decl;
    size_t baseline = freya_runtime_live_objects();
    size_t i;
    memset(&enum_decl, 0, sizeof enum_decl);

    /* Exact shallow hashes, from the recursive definition:
       every scalar kind, string lengths across the word-at-a-
       time branches, ranges, tuples in field order, and enum
       variants over scalar, tuple, and void payloads. */
    expect_hash(freya_value_integer(7),
                UINT64_C(0x615C1BC3FD347BCF));
    expect_hash(freya_value_integer(-1),
                UINT64_C(0x0940F43E1F0FD635));
    expect_hash(freya_value_sized_integer(FREYA_TYPE_I32, -3),
                UINT64_C(0x47E3DDEE246E8A88));
    expect_hash(freya_value_sized_integer(FREYA_TYPE_U32,
                                          INT64_C(4000000000)),
                UINT64_C(0xB3E0D36D003767E8));
    expect_hash(freya_value_u64(UINT64_MAX),
                UINT64_C(0xA1BCA6052A711446));
    expect_hash(freya_value_character('x'),
                UINT64_C(0x32E64302D7B0DC5E));
    expect_hash(freya_value_boolean(1),
                UINT64_C(0x1284461E95E34635));
    expect_hash(freya_value_boolean(0),
                UINT64_C(0x906F96ECD34C4524));
    expect_hash(freya_value_string("", 0),
                UINT64_C(0xD64E53BA08EB4206));
    expect_hash(freya_value_string("a", 1),
                UINT64_C(0x14FF48277475A73B));
    expect_hash(freya_value_string("bottom", 6),
                UINT64_C(0x961B09E1FF0D3BB6));
    expect_hash(freya_value_string("12345678", 8),
                UINT64_C(0x2D107CA1F9603B9D));
    expect_hash(freya_value_string(
                    "abcdefghijklmnopqrstuvwxyz0123456789", 36),
                UINT64_C(0x6E2F0C1DDC8D4212));
    expect_hash(freya_value_range(1, 10, 1),
                UINT64_C(0x0B62A16784513E7F));
    expect_hash(freya_value_range(1, 10, 0),
                UINT64_C(0x59F0C5CC56D14E8A));
    expect_hash(freya_value_void(),
                UINT64_C(0x8932C885A3FE960E));
    expect_hash(freya_value_tuple(0),
                UINT64_C(0xF6A6A3B4BAA14F40));
    expect_hash(tuple_of(freya_value_integer(1),
                         freya_value_string("a", 1),
                         freya_value_boolean(1), 3),
                UINT64_C(0x7C5AB06820081B42));
    expect_hash(tuple_of(tuple_of(freya_value_integer(1),
                                  freya_value_integer(2),
                                  freya_value_void(), 2),
                         tuple_of(freya_value_integer(3),
                                  freya_value_void(),
                                  freya_value_void(), 1),
                         freya_value_void(), 2),
                UINT64_C(0x4939A5F20D3F3D34));
    expect_hash(tuple_of(tuple_of(freya_value_integer(3),
                                  freya_value_void(),
                                  freya_value_void(), 1),
                         tuple_of(freya_value_integer(1),
                                  freya_value_integer(2),
                                  freya_value_void(), 2),
                         freya_value_void(), 2),
                UINT64_C(0x4C0C97902CB57D93));
    expect_hash(tuple_of(freya_value_string("a", 1),
                         freya_value_string("b", 1),
                         freya_value_void(), 2),
                UINT64_C(0xD54151EC89FB5738));
    expect_hash(tuple_of(freya_value_string("b", 1),
                         freya_value_string("a", 1),
                         freya_value_void(), 2),
                UINT64_C(0x66E72229C6BB679B));
    expect_hash(freya_value_enum(&enum_decl, 1,
                                 freya_value_integer(7)),
                UINT64_C(0xA139059BBB776CDC));
    expect_hash(freya_value_enum(
                    &enum_decl, 0,
                    tuple_of(freya_value_integer(1),
                             freya_value_string("a", 1),
                             freya_value_void(), 2)),
                UINT64_C(0x4F1A545FFBA3FCF1));
    expect_hash(freya_value_enum(&enum_decl, 2, freya_value_void()),
                UINT64_C(0x706A3AEAEE3908E2));
    expect_hash(freya_value_enum(
                    &enum_decl, 1,
                    freya_value_enum(
                        &enum_decl, 1,
                        freya_value_enum(&enum_decl, 0,
                                         freya_value_integer(7)))),
                UINT64_C(0x7B515646AFDDFC45));

    /* Sharing and identity: a string object shared between
       two tuple fields hashes by contents at each occurrence,
       exactly as two equal strings do, and the string-hash
       counter counts one byte hash for the shared object:
       the first occurrence computes and caches in the string
       header, the second reads the cache. A reference
       wrapper hashes as the place it names, through a chain
       of wrappers. */
    {
        FreyaValue shared = freya_value_string("kept", 4);
        FreyaValue pair = tuple_of(freya_value_retain(shared),
                                   freya_value_retain(shared),
                                   freya_value_void(), 2);
        FreyaValue equal_pair =
            tuple_of(freya_value_string("kept", 4),
                     freya_value_string("kept", 4),
                     freya_value_void(), 2);
        size_t hashes_before = freya_vm_string_key_hashes();
        uint64_t hash = freya_vm_hash_value(&pair);
        TEST_ASSERT_EQUAL_UINT(
            1, freya_vm_string_key_hashes() - hashes_before);
        TEST_ASSERT_TRUE(hash == freya_vm_hash_value(&equal_pair));
        freya_value_release(pair);
        freya_value_release(equal_pair);
        freya_value_release(shared);
    }
    {
        FreyaValue cell =
            freya_value_heap(FREYA_TYPE_REFERENCE, 1);
        FreyaValue outer =
            freya_value_heap(FREYA_TYPE_REFERENCE, 1);
        FreyaValue plain = freya_value_integer(7);
        cell.array->items[0] = plain;
        outer.array->items[0] = cell;
        TEST_ASSERT_TRUE(freya_vm_hash_value(&plain) ==
                         freya_vm_hash_value(&outer));
        freya_value_release(outer);
    }

    /* Deep tuple and enum chains at C level, where each level
       moves into the next: insert hashes the whole chain,
       lookup hashes an independently built equal chain and
       equality walks to the bottom, and a differing bottom
       misses. A set keeps one copy of the deep element. */
    {
        FreyaValue chain = freya_value_string("bottom", 6);
        FreyaValue other = freya_value_string("bottom", 6);
        FreyaValue differing = freya_value_string("other", 5);
        FreyaValue set = freya_vm_set_new();
        for (i = 0; i < CHAIN_DEPTH; i++) {
            FreyaValue tuple = freya_value_tuple(1);
            FreyaValue other_tuple = freya_value_tuple(1);
            FreyaValue differing_tuple = freya_value_tuple(1);
            tuple.tuple_fields[0] = chain;
            chain = tuple;
            other_tuple.tuple_fields[0] = other;
            other = other_tuple;
            differing_tuple.tuple_fields[0] = differing;
            differing = differing_tuple;
        }
        TEST_ASSERT_TRUE(freya_vm_hash_value(&chain) ==
                         freya_vm_hash_value(&other));
        freya_vm_set_insert_owned(&set, chain);
        TEST_ASSERT_TRUE(freya_vm_collection_contains(&set, &other));
        TEST_ASSERT_FALSE(
            freya_vm_collection_contains(&set, &differing));
        freya_vm_set_insert_owned(&set, other);
        TEST_ASSERT_EQUAL_UINT(1, freya_vm_map_count(&set));
        freya_value_release(differing);
        freya_value_release(set);
    }
    {
        FreyaValue chain =
            freya_value_enum(&enum_decl, 0, freya_value_integer(7));
        FreyaValue other =
            freya_value_enum(&enum_decl, 0, freya_value_integer(7));
        FreyaValue differing =
            freya_value_enum(&enum_decl, 0, freya_value_integer(8));
        FreyaValue set = freya_vm_set_new();
        for (i = 0; i < CHAIN_DEPTH; i++) {
            chain = freya_value_enum(&enum_decl, 1, chain);
            other = freya_value_enum(&enum_decl, 1, other);
            differing = freya_value_enum(&enum_decl, 1, differing);
        }
        TEST_ASSERT_TRUE(freya_vm_hash_value(&chain) ==
                         freya_vm_hash_value(&other));
        freya_vm_set_insert_owned(&set, chain);
        TEST_ASSERT_TRUE(freya_vm_collection_contains(&set, &other));
        TEST_ASSERT_FALSE(
            freya_vm_collection_contains(&set, &differing));
        freya_vm_set_insert_owned(&set, other);
        TEST_ASSERT_EQUAL_UINT(1, freya_vm_map_count(&set));
        freya_value_release(differing);
        freya_value_release(set);
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline,
                                   freya_runtime_live_objects(),
                                   "deep hash leaked");

    /* The same depth through Freya programs on both engines.
       The chains build top-down through a reference place:
       wrapping a value copies it, so bottom-up construction
       is quadratic in the depth and would hide the hashing
       cost this regression measures. A recursive enumeration
       key inserts, looks up, misses
       on a differing bottom, replaces on a duplicate insert,
       survives growth past the deep entry (rehashing it),
       and removes, in a map and in a set. */
    expect_both(
        "PRIVATE ENUMERATION Chain:\n"
        "\tLeaf(integer)\n"
        "\tWrap(Chain)\n"
        "END ENUMERATION Chain\n"
        "PRIVATE STRUCTURE Holder:\n"
        "\tPUBLIC MUTABLE REFERENCE FIELD place: Chain\n"
        "END STRUCTURE Holder\n"
        "PRIVATE FUNCTION build(IMMUTABLE VALUE depth: integer, IMMUTABLE VALUE bottom: integer) RETURNS IMMUTABLE VALUE Chain:\n"
        "\tMUTABLE VALUE VARIABLE head: Chain = Chain::Wrap(Chain::Leaf(bottom))\n"
        "\tMUTABLE VALUE VARIABLE holder: Holder = NEW Holder(place: head)\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 1\n"
        "\tWHILE i LESS THAN depth:\n"
        "\t\tMATCH holder.place:\n"
        "\t\t\tCASE Wrap(MUTABLE REFERENCE inner):\n"
        "\t\t\t\tBIND Chain::Wrap(Chain::Leaf(bottom)) TO inner\n"
        "\t\t\t\tBIND inner TO holder.place\n"
        "\t\t\tEND\n"
        "\t\t\tCASE Leaf(_):\n"
        "\t\t\t\tprint(\"bad\")\n"
        "\t\t\tEND\n"
        "\t\tEND\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tRETURN head\n"
        "END FUNCTION build\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE m: Map OF Chain TO integer = Map OF Chain TO integer {}\n"
        "\tprint(m.insert(build(200000, 7), 42).is_none())\n"
        "\tprint(m.get(build(200000, 7)).value_or(0))\n"
        "\tprint(m.contains(build(200000, 8)))\n"
        "\tprint(m.insert(build(200000, 7), 43).value_or(0))\n"
        "\tprint(len(m))\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 64:\n"
        "\t\tm.insert(Chain::Leaf(i), i)\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(len(m))\n"
        "\tprint(m.get(build(200000, 7)).value_or(0))\n"
        "\tprint(m.remove(build(200000, 7)).value_or(0))\n"
        "\tprint(m.contains(build(200000, 7)))\n"
        "\tMUTABLE VALUE VARIABLE s: Set OF Chain = Set OF Chain {}\n"
        "\tprint(s.add(build(200000, 7)))\n"
        "\tprint(s.contains(build(200000, 7)))\n"
        "\tprint(s.contains(build(200000, 8)))\n"
        "\tprint(s.add(build(200000, 7)))\n"
        "\tprint(len(s))\n"
        "\tprint(s.remove(build(200000, 7)))\n"
        "\tprint(len(s))\n"
        "END FUNCTION main\n",
        "true\n42\nfalse\n42\n1\n65\n43\n43\nfalse\n"
        "true\ntrue\nfalse\nfalse\n1\ntrue\n0\n");

    /* A tuple payload at every level: the walk alternates
       enumeration and tuple frames to the same depth. */
    expect_both(
        "PRIVATE ENUMERATION TChain:\n"
        "\tLeaf(integer)\n"
        "\tWrap((TChain, string))\n"
        "END ENUMERATION TChain\n"
        "PRIVATE STRUCTURE THolder:\n"
        "\tPUBLIC MUTABLE REFERENCE FIELD place: TChain\n"
        "END STRUCTURE THolder\n"
        "PRIVATE FUNCTION build(IMMUTABLE VALUE depth: integer, IMMUTABLE VALUE bottom: integer) RETURNS IMMUTABLE VALUE TChain:\n"
        "\tMUTABLE VALUE VARIABLE head: TChain = TChain::Wrap((TChain::Leaf(bottom), \"x\"))\n"
        "\tMUTABLE VALUE VARIABLE holder: THolder = NEW THolder(place: head)\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 1\n"
        "\tWHILE i LESS THAN depth:\n"
        "\t\tMATCH holder.place:\n"
        "\t\t\tCASE Wrap((MUTABLE REFERENCE inner, _)):\n"
        "\t\t\t\tBIND TChain::Wrap((TChain::Leaf(bottom), \"x\")) TO inner\n"
        "\t\t\t\tBIND inner TO holder.place\n"
        "\t\t\tEND\n"
        "\t\t\tCASE Leaf(_):\n"
        "\t\t\t\tprint(\"bad\")\n"
        "\t\t\tEND\n"
        "\t\tEND\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tRETURN head\n"
        "END FUNCTION build\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE s: Set OF TChain = Set OF TChain {}\n"
        "\tprint(s.add(build(200000, 7)))\n"
        "\tprint(s.contains(build(200000, 7)))\n"
        "\tprint(s.contains(build(200000, 8)))\n"
        "\tprint(s.add(build(200000, 7)))\n"
        "\tprint(len(s))\n"
        "END FUNCTION main\n",
        "true\ntrue\nfalse\nfalse\n1\n");

    /* A generic recursive enumeration key, and the Hash bound
       over a recursive key type: the coinductive check
       accepts both. A recursive enumeration whose reachable
       payload is a float stays non-hashable, including when
       the float hides behind a different instantiation of
       the same declaration than the key type names. */
    expect_both(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC ENUMERATION Tree WHERE T: typing::AnyType:\n"
        "\tLeaf(T)\n"
        "\tWrap(Tree OF T)\n"
        "END ENUMERATION Tree\n"
        "PRIVATE GENERIC FUNCTION count_keys(IMMUTABLE VALUE m: Map OF T TO integer) WHERE T: Hash RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN len(m)\n"
        "END FUNCTION count_keys\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE s: Set OF (Tree OF integer) = Set OF (Tree OF integer) {}\n"
        "\tprint(s.add(Tree::Wrap OF integer(Tree::Leaf OF integer(7))))\n"
        "\tprint(s.contains(Tree::Wrap OF integer(Tree::Leaf OF integer(7))))\n"
        "\tprint(count_keys OF (Tree OF integer)(Map OF (Tree OF integer) TO integer { Tree::Leaf OF integer(1): 1 }))\n"
        "END FUNCTION main\n",
        "true\ntrue\n1\n");
    /* A parameter no payload hashes through does not
       constrain the instantiation: no value of Ignored OF
       float contains a float, so it is a set element. */
    expect_both(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC ENUMERATION Ignored WHERE T: typing::AnyType:\n"
        "\tLeaf(integer)\n"
        "\tWrap(Ignored OF T)\n"
        "END ENUMERATION Ignored\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE s: Set OF (Ignored OF float) = Set OF (Ignored OF float) {}\n"
        "\tprint(s.add(Ignored::Wrap OF float(Ignored::Leaf OF float(7))))\n"
        "\tprint(s.contains(Ignored::Wrap OF float(Ignored::Leaf OF float(7))))\n"
        "END FUNCTION main\n",
        "true\ntrue\n");
    {
        RunResult result = run_source_options(
            "FROM std IMPORT typing\n"
            "PRIVATE GENERIC ENUMERATION Bad WHERE T: typing::AnyType:\n"
            "\tWrap(Bad OF float)\n"
            "\tLeaf(T)\n"
            "END ENUMERATION Bad\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tIMMUTABLE VALUE VARIABLE s: Set OF (Bad OF integer) = Set OF (Bad OF integer) {}\n"
            "\tprint(len(s))\n"
            "END FUNCTION main\n",
            0, 1);
        TEST_ASSERT_NOT_EQUAL_INT(0, result.status);
        TEST_ASSERT_NOT_NULL(
            strstr(result.diagnostics, "not hashable"));
    }
}
