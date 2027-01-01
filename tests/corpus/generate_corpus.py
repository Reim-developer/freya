#!/usr/bin/env python3
"""Generate Freya corpus cases combinatorially, on demand.

The previous corpus committed 28000 programs that reduced
to about 70 distinct structures under constant
normalization: number-only variants of fourteen templates.
This generator replaces committed programs with a case
space. Each family is a full cross product of feature axes
(source, transform, sink, control, and a boundary value
set), so every pair and triple of axis values interacts in
some case of the space, and the value axis draws from
boundary pools instead of enumerating constants. A case is
addressed by one integer id; the id is permuted inside its
family before mixed-radix decomposition, so a contiguous
shard of ids samples the whole axis space instead of
varying only the fastest axis.

Cases are generated, never committed. The expected outcome
is computed beside the template in Python, never copied
from a run. Print the space, one case, or the interaction
coverage of a shard:

    python3 tests/corpus/generate_corpus.py --space
    python3 tests/corpus/generate_corpus.py --case 12345
    python3 tests/corpus/generate_corpus.py --coverage 61440

Run cases with tests/corpus/run_corpus.py, which drives
the in-process corpus runner differentially (VM and JIT)
over a shard and the shipped binary over the special
families (asynchronous, FFI, multi-package) defined at the
bottom of this file.
"""

import argparse
import math
import sys
from collections import Counter

SEED = 20261228

# Boundary pools: sign changes, width edges, powers of two,
# and small magnitudes, not a constant sweep.
A_POOL = [-1000, -257, -256, -255, -129, -128, -127, -100,
          -17, -16, -15, -2, -1, 0, 1, 2, 3, 5, 7, 10, 15,
          16, 17, 31, 32, 63, 64, 100, 127, 128, 255, 256,
          1000]
WORDS = ["freya", "explicit", "readable", "consistent",
         "channel", "maybe", "export", "convert", "a", "ab",
         "abc", "abcd", "hello", "world", "x", "yy", "zzz",
         "integer", "string", "boolean", "float", "array",
         "map", "set", "structure", "class", "generic",
         "function", "return", "value", "shadow", "reference"]


def trunc_mod(a, b):
    return a - int(a / b) * b if b else 0


def bool_text(value):
    return "true" if value else "false"


def main_wrap(statements, prelude=""):
    indented = "\n".join(
        "\t" + line if line else line
        for line in statements.strip("\n").split("\n"))
    return (f"{prelude}PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            f"{indented}\nEND FUNCTION main\n")


def case_wrap(body, prelude, control):
    """Wrap one pipeline body in a case function and apply
    the control axis in main. Returns (source, repeats)."""
    indented = "\n".join(
        "\t" + line if line else line
        for line in body.strip("\n").split("\n"))
    program = (f"{prelude}PRIVATE FUNCTION run_case() "
               f"RETURNS IMMUTABLE VALUE void:\n{indented}\n"
               f"END FUNCTION run_case\n\n")
    controls = [
        ("run_case()", 1),
        ("FOR IMMUTABLE VALUE i: integer IN 0..2:\n\trun_case()\nEND", 2),
        ("MUTABLE VALUE VARIABLE n: integer = 0\n"
         "WHILE n LESS THAN 2:\n\trun_case()\n"
         "\tBIND n + 1 TO n\nEND", 2),
        ("IF TRUE:\n\trun_case()\nELSE:\n"
         "\tprint(\"unreachable\")\nEND", 1),
        ("MATCH TRUE:\n\tCASE TRUE THEN run_case()\n"
         "\tCASE FALSE THEN print(\"unreachable\")\nEND", 1),
        ("FOR IMMUTABLE VALUE i: integer IN 0..3:\n"
         "\tIF i EQUAL 1:\n\t\tCONTINUE\n\tEND\n"
         "\trun_case()\nEND", 2),
        ("FOR IMMUTABLE VALUE i: integer IN 0..5:\n"
         "\tIF i EQUAL 2:\n\t\tBREAK\n\tEND\n"
         "\trun_case()\nEND", 2),
        ("FOR IMMUTABLE VALUE i: integer IN 0..2:\n"
         "\tFOR IMMUTABLE VALUE j: integer IN 0..1:\n\t\trun_case()\n"
         "\tEND\nEND", 2),
    ]
    statements, repeats = controls[control]
    return main_wrap(statements, program), repeats


# ----------------------------------------------------------------
# Integer pipeline: source x transform x sink x control x values
# ----------------------------------------------------------------

def int_source(index, a, b):
    """Return (prelude, statements, value). Statements bind
    the mutable integer variable `value`."""
    sources = [
        ("", f"MUTABLE VALUE VARIABLE value: integer = {a}", a),
        ("", f"MUTABLE VALUE VARIABLE value: integer = {a} + {b} * 3",
         a + b * 3),
        ("", f"IMMUTABLE VALUE VARIABLE items: ARRAY OF integer = ARRAY {a}, "
             f"{b}, {a} + {b} END\n"
             f"MUTABLE VALUE VARIABLE value: integer = items AT 2",
         a + b),
        ("", f"IMMUTABLE VALUE VARIABLE items: ARRAY OF integer = ARRAY {a}, "
             f"{b}, {a}, {b} END\n"
             f"MUTABLE VALUE VARIABLE value: integer = "
             f"len(items AT 1..3) + {a}", 2 + a),
        ("", f"IMMUTABLE VALUE VARIABLE table: Map OF string TO integer = "
             f"Map OF string TO integer {{ \"k\": {a} }}\n"
             f"MUTABLE VALUE VARIABLE value: integer = "
             f"table.get(\"k\").value_or({b}) + {b}", a + b),
        ("", f"IMMUTABLE VALUE VARIABLE seen: Set OF integer = Set OF integer "
             f"{{ {a}, {b}, {a} }}\n"
             f"MUTABLE VALUE VARIABLE value: integer = len(seen) + {a}",
         (1 if a == b else 2) + a),
        ("", f"IMMUTABLE VALUE VARIABLE word: string = \"freya-explicit\"\n"
             f"MUTABLE VALUE VARIABLE value: integer = len(word) + {a}",
         14 + a),
        ("EXPORT STRUCTURE Point:\n\tEXPORT MUTABLE VALUE FIELD x: integer\n"
         "\tPUBLIC MUTABLE VALUE FIELD y: integer\nEND STRUCTURE Point\n\n"
         "IMPLEMENT Point:\n\tPUBLIC FUNCTION sum(IMMUTABLE VALUE SELF: Point) "
         "RETURNS IMMUTABLE VALUE integer:\n\t\tRETURN SELF.x + SELF.y\n"
         "\tEND FUNCTION sum\nEND IMPLEMENT Point\n\n",
         f"IMMUTABLE VALUE VARIABLE point: Point = NEW Point(x: {a}, y: {b})\n"
         f"MUTABLE VALUE VARIABLE value: integer = point.sum()",
         a + b),
        ("EXPORT CLASS Counter:\n\tPRIVATE MUTABLE VALUE FIELD "
         "count: integer\n\n\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE start: "
         "integer):\n\t\tBIND start TO SELF.count\n"
         "\tEND CONSTRUCTOR\n\n\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF, IMMUTABLE VALUE amount: integer) RETURNS IMMUTABLE VALUE void:\n"
         "\t\tBIND SELF.count + amount TO SELF.count\n"
         "\tEND FUNCTION bump\n\n\tPUBLIC FUNCTION value(IMMUTABLE VALUE SELF: "
         "SELF) RETURNS IMMUTABLE VALUE integer:\n\t\tRETURN SELF.count\n"
         "\tEND FUNCTION value\nEND CLASS Counter\n\n",
         f"MUTABLE VALUE VARIABLE counter: Counter = NEW Counter("
         f"start: {a})\ncounter.bump({b})\n"
         f"MUTABLE VALUE VARIABLE value: integer = counter.value()",
         a + b),
        ("FROM std IMPORT typing\n\n"
         "PRIVATE GENERIC STRUCTURE Box WHERE T: "
         "typing::AnyType:\n\tPUBLIC MUTABLE VALUE FIELD value: T\n"
         "END STRUCTURE Box\n\n",
         f"IMMUTABLE VALUE VARIABLE boxed: Box OF (Box OF integer) = NEW Box "
         f"OF (Box OF integer)(value: NEW Box OF integer("
         f"value: {a}))\nMUTABLE VALUE VARIABLE value: integer = "
         f"boxed.value.value + {b}", a + b),
        ("FROM std IMPORT typing\n\n"
         "PRIVATE GENERIC FUNCTION identity(IMMUTABLE VALUE value: T) WHERE T: "
         "typing::AnyType RETURNS IMMUTABLE VALUE T:\n\tRETURN value\n"
         "END FUNCTION identity\n\n",
         f"MUTABLE VALUE VARIABLE value: integer = identity OF "
         f"integer({a}) + {b}", a + b),
        ("", f"IMMUTABLE VALUE VARIABLE maybe: Maybe OF (Result OF integer AND "
             f"string) = Some(Success({a}))\n"
             f"MUTABLE VALUE VARIABLE value: integer = MATCH maybe "
             f"{{ CASE Some(Success(IMMUTABLE VALUE inner)) THEN inner + {b}, "
             f"CASE Some(Failure(IMMUTABLE VALUE message)) THEN len(message), "
             f"CASE None THEN {b} }}", a + b),
        ("", f"IMMUTABLE VALUE VARIABLE channel: Channel OF integer = NEW "
             f"Channel OF integer(capacity: 2)\n"
             f"channel.send({a})\nchannel.send({b})\n"
             f"IMMUTABLE VALUE VARIABLE first: integer = channel.recv() "
             f"OTHERWISE ABSENT\nIMMUTABLE VALUE VARIABLE second: integer = "
             f"channel.recv() OTHERWISE ABSENT\n"
             f"MUTABLE VALUE VARIABLE value: integer = first + second",
             a + b),
        ("PRIVATE STRUCTURE Celsius:\n\tPUBLIC MUTABLE VALUE FIELD degrees: "
         "integer\nEND STRUCTURE Celsius\n\n"
         "PRIVATE STRUCTURE Fahrenheit:\n\tPUBLIC MUTABLE VALUE FIELD "
         "degrees: integer\nEND STRUCTURE Fahrenheit\n\n"
         "FROM std IMPORT typing\n\n"
         "IMPLEMENT typing::Convert OF Fahrenheit FOR "
         "Celsius:\n\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: Celsius) "
         "RETURNS IMMUTABLE VALUE Fahrenheit:\n\t\tRETURN NEW Fahrenheit("
         "degrees: SELF.degrees * 9 / 5 + 32)\n"
         "\tEND FUNCTION convert\nEND IMPLEMENT Celsius\n\n",
         f"IMMUTABLE VALUE VARIABLE warm: Fahrenheit = NEW Celsius(degrees: "
         f"{a}) AS Fahrenheit\nMUTABLE VALUE VARIABLE value: "
         f"integer = warm.degrees + {b}",
         int(a * 9 / 5) + 32 + b),
        ("PRIVATE ENUMERATION Sign:\n\tPositive(integer)\n"
         "\tZero\nEND ENUMERATION Sign\n\n",
         f"IMMUTABLE VALUE VARIABLE sign: Sign = Sign::Positive({a})\n"
         f"MUTABLE VALUE VARIABLE value: integer = MATCH sign "
         f"{{ CASE Positive(IMMUTABLE VALUE inner) THEN inner + {b}, "
         f"CASE Zero THEN {b} }}", a + b),
        ("", f"MUTABLE VALUE VARIABLE value: integer = {a}\n"
             f"IF TRUE:\n\tIMMUTABLE VALUE SHADOW VARIABLE value: integer = "
             f"value + {b}\n\tDO NOTHING\nEND",
         a),
        ("PRIVATE CLASS Node:\n\tPUBLIC MUTABLE VALUE FIELD value: "
         "integer\n\n\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE value: integer):\n"
         "\t\tBIND value TO SELF.value\n\tEND CONSTRUCTOR\n"
         "END CLASS Node\n\n",
         f"MUTABLE VALUE VARIABLE node: Node = NEW Node(value: {a})\n"
         f"IMMUTABLE REFERENCE VARIABLE alias: Node = node\n"
         f"IMMUTABLE VALUE VARIABLE bonus: integer = CHOOSE 1 WHEN alias "
         f"IDENTICAL TO node OTHERWISE 0\n"
         f"MUTABLE VALUE VARIABLE value: integer = alias.value + {b}"
         f" + bonus", a + b + 1),
        ("PRIVATE FUNCTION apply(IMMUTABLE VALUE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE "
         "integer, IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer:\n"
         "\tRETURN f(x)\nEND FUNCTION apply\n\n",
         f"IMMUTABLE VALUE VARIABLE offset: integer = {b}\n"
         f"MUTABLE VALUE VARIABLE value: integer = apply(ANONYMOUS "
         f"FUNCTION CAPTURE IMMUTABLE VALUE offset (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE "
         f"integer THEN x + offset, {a})", a + b),
        ("PRIVATE FUNCTION sum_to(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE "
         "integer:\n\tRETURN CHOOSE 0 WHEN n LESS THAN OR "
         "EQUAL 0 OTHERWISE n + sum_to(n - 1)\n"
         "END FUNCTION sum_to\n\n",
         f"MUTABLE VALUE VARIABLE value: integer = sum_to("
         f"{abs(a) % 10}) + {b}",
         (abs(a) % 10) * (abs(a) % 10 + 1) // 2 + b),
        ("ANNOTATIONS\n\tmust_use()\n\tAND inline()\nEND\n"
         "PRIVATE FUNCTION answer() RETURNS IMMUTABLE VALUE integer:\n"
         f"\tRETURN {a}\nEND FUNCTION answer\n\n",
         f"MUTABLE VALUE VARIABLE value: integer = answer() + {b}",
         a + b),
        # A closure capturing a REFERENCE binding shares the
        # place: both bumps land in s_n, visible outside.
        ("", f"MUTABLE VALUE VARIABLE s_n: integer = {a}\n"
             "IMMUTABLE REFERENCE VARIABLE s_alias: integer = s_n\n"
             "IMMUTABLE VALUE VARIABLE s_bump: Function() RETURNS IMMUTABLE VALUE integer = "
             "ANONYMOUS FUNCTION CAPTURE IMMUTABLE REFERENCE s_alias () "
             "RETURNS IMMUTABLE VALUE integer:\n"
             "\tBIND s_alias + 1 TO s_alias\n"
             "\tRETURN s_alias\nEND\n"
             f"MUTABLE VALUE VARIABLE value: integer = s_bump() + "
             f"s_bump() + {b}",
         2 * a + 3 + b),
        # A mutable reference capture shares the binding:
        # rebinding inside the closure retargets s_r to s_m
        # and leaves s_n untouched.
        ("", f"MUTABLE VALUE VARIABLE s_n: integer = {a}\n"
             f"MUTABLE VALUE VARIABLE s_m: integer = {b}\n"
             "MUTABLE REFERENCE VARIABLE s_r: integer = s_n\n"
             "IMMUTABLE VALUE VARIABLE s_retarget: Function() RETURNS IMMUTABLE VALUE integer = "
             "ANONYMOUS FUNCTION CAPTURE MUTABLE REFERENCE s_r, MUTABLE VALUE s_m () "
             "RETURNS IMMUTABLE VALUE integer:\n"
             "\tBIND s_m TO s_r\n"
             "\tRETURN s_r\nEND\n"
             "MUTABLE VALUE VARIABLE value: integer = s_retarget() "
             "+ s_n",
         a + b),
        # An element reference capture aliases the array
        # element in both directions.
        ("", f"MUTABLE VALUE VARIABLE s_xs: ARRAY OF integer = "
             f"ARRAY {a}, {b} END\n"
             "IMMUTABLE REFERENCE VARIABLE s_first: integer = s_xs AT 0\n"
             "IMMUTABLE VALUE VARIABLE s_bump: Function() RETURNS IMMUTABLE VALUE integer = "
             "ANONYMOUS FUNCTION CAPTURE IMMUTABLE REFERENCE s_first () "
             "RETURNS IMMUTABLE VALUE integer:\n"
             "\tBIND s_first + 1 TO s_first\n"
             "\tRETURN s_first\nEND\n"
             "MUTABLE VALUE VARIABLE value: integer = s_bump() + "
             "s_xs AT 1",
         a + 1 + b),
        # A generator closure capturing a reference suspends
        # between yields and resumes on the same place.
        ("", f"MUTABLE VALUE VARIABLE s_n: integer = {a}\n"
             "IMMUTABLE REFERENCE VARIABLE s_alias: integer = s_n\n"
             "IMMUTABLE VALUE VARIABLE s_gen: Function() RETURNS IMMUTABLE VALUE Iterator OF "
             "integer = GENERATOR ANONYMOUS FUNCTION CAPTURE IMMUTABLE REFERENCE s_alias () RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
             "\tYIELD s_alias\n"
             f"\tBIND s_alias + {b} TO s_alias\n"
             "\tYIELD s_alias\nEND\n"
             "MUTABLE VALUE VARIABLE s_total: integer = 0\n"
             "FOR IMMUTABLE VALUE s_v: integer IN s_gen():\n"
             "\tBIND s_total + s_v TO s_total\nEND\n"
             "MUTABLE VALUE VARIABLE value: integer = s_total",
         2 * a + b),
        # A known leaf closure over a captured mutable cell,
        # called in a loop: the body splices into the caller
        # behind the closure guard, and the cell mutation is
        # visible on every trip.
        ("", f"MUTABLE VALUE VARIABLE s_n: integer = {a}\n"
             "IMMUTABLE VALUE VARIABLE s_bump: Function() RETURNS IMMUTABLE VALUE integer = "
             "ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE s_n () "
             "RETURNS IMMUTABLE VALUE integer:\n"
             "\tBIND s_n + 1 TO s_n\n"
             "\tRETURN s_n\nEND\n"
             "MUTABLE VALUE VARIABLE s_total: integer = 0\n"
             "MUTABLE VALUE VARIABLE s_i: integer = 0\n"
             "WHILE s_i LESS THAN 3:\n"
             "\tBIND s_total + s_bump() TO s_total\n"
             "\tBIND s_i + 1 TO s_i\nEND\n"
             f"MUTABLE VALUE VARIABLE value: integer = s_total + {b}",
         3 * a + 6 + b),
        # The closure variable is rebound to a different body
        # between calls: the guard misses and the shared path
        # runs the new body over the same captured cell.
        ("", f"MUTABLE VALUE VARIABLE s_n: integer = {a}\n"
             "MUTABLE VALUE VARIABLE s_step: Function() RETURNS IMMUTABLE VALUE "
             "integer = ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE s_n () "
             "RETURNS IMMUTABLE VALUE integer:\n"
             "\tBIND s_n + 1 TO s_n\n"
             "\tRETURN s_n\nEND\n"
             "MUTABLE VALUE VARIABLE value: integer = s_step()\n"
             "BIND ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE s_n () "
             "RETURNS IMMUTABLE VALUE integer:\n"
             "\tBIND s_n + 100 TO s_n\n"
             "\tRETURN s_n\nEND TO s_step\n"
             f"BIND value + s_step() + {b} TO value",
         2 * a + 102 + b),
        # A nested closure: the outer body creates the inner
        # one over the same cell, and the inner leaf body
        # splices at its own call site.
        ("", f"MUTABLE VALUE VARIABLE s_n: integer = {a}\n"
             "IMMUTABLE VALUE VARIABLE s_outer: Function() RETURNS IMMUTABLE VALUE Function() "
             "RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE s_n "
             "() RETURNS IMMUTABLE VALUE Function() RETURNS IMMUTABLE VALUE integer:\n"
             "\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE s_n () "
             "RETURNS IMMUTABLE VALUE integer:\n"
             "\t\tBIND s_n + 1 TO s_n\n"
             "\t\tRETURN s_n\n\tEND\nEND\n"
             "IMMUTABLE VALUE VARIABLE s_inner: Function() RETURNS IMMUTABLE VALUE integer = "
             "s_outer()\n"
             f"MUTABLE VALUE VARIABLE value: integer = s_inner() + "
             f"s_inner() + {b}",
         2 * a + 3 + b),
        # An argument-taking leaf closure mutating its
        # captured cell by the argument on each call.
        ("", f"MUTABLE VALUE VARIABLE s_n: integer = {a}\n"
             "IMMUTABLE VALUE VARIABLE s_bump_by: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE "
             "integer = ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE s_n "
             "(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer:\n"
             "\tBIND s_n + x TO s_n\n"
             "\tRETURN s_n\nEND\n"
             f"MUTABLE VALUE VARIABLE value: integer = "
             f"s_bump_by({b}) + s_bump_by(1)",
         2 * a + 2 * b + 1),
        # A string and an array payload built, matched, and
        # value_or-ed in a loop: the single-word heap
        # payload rides in the enumeration value on both
        # tiers, with no slot per trip.
        ("", "IMMUTABLE VALUE VARIABLE s_word: string = \"freya\"\n"
             f"IMMUTABLE VALUE VARIABLE s_xs: ARRAY OF integer = ARRAY {a}, "
             f"{b} END\n"
             "MUTABLE VALUE VARIABLE s_total: integer = 0\n"
             "MUTABLE VALUE VARIABLE s_i: integer = 0\n"
             "WHILE s_i LESS THAN 3:\n"
             "\tBIND s_total + len(Some(s_word)"
             ".value_or(\"x\")) + len(MATCH Some(s_xs) "
             "{ CASE Some(IMMUTABLE VALUE ys) THEN ys, CASE None THEN s_xs }) "
             "TO s_total\n"
             "\tBIND s_i + 1 TO s_i\nEND\n"
             f"MUTABLE VALUE VARIABLE value: integer = s_total + {b}",
         21 + b),
        # Wider payloads - a tuple, a nested enumeration,
        # and a range - value_or-ed and tested in a loop:
        # the payload keeps its owned slot and the winner
        # transfers out of the receiver on both tiers.
        ("", f"IMMUTABLE VALUE VARIABLE s_pair: (integer, integer) = "
             f"({a}, {b})\n"
             f"IMMUTABLE VALUE VARIABLE s_inner: Maybe OF integer = "
             f"Some({a})\n"
             "MUTABLE VALUE VARIABLE s_total: integer = 0\n"
             "MUTABLE VALUE VARIABLE s_i: integer = 0\n"
             "WHILE s_i LESS THAN 3:\n"
             "\tBIND s_total + Some(s_pair).value_or((0, 0)).0"
             " + Some(s_inner).value_or(None OF integer())"
             ".value_or(0)"
             " + MATCH Some(2..=9).is_some() "
             "{ CASE TRUE THEN 11, CASE FALSE THEN 0 }"
             " TO s_total\n"
             "\tBIND s_i + 1 TO s_i\nEND\n"
             f"MUTABLE VALUE VARIABLE value: integer = s_total + {b}",
         3 * (2 * a + 11) + b),
        # A reference pattern binding rewrites a string
        # payload in place; the copy taken before the
        # promotion keeps the old payload.
        ("", "MUTABLE VALUE VARIABLE s_m: Maybe OF string = "
             "Some(\"first\")\n"
             "IMMUTABLE VALUE VARIABLE s_before: Maybe OF string = s_m\n"
             "MATCH s_m:\n"
             "\tCASE Some(IMMUTABLE REFERENCE t):\n"
             "\t\tBIND \"changed\" TO t\n"
             "\tEND\n"
             "\tCASE None:\n"
             "\t\tDO NOTHING\n"
             "\tEND\n"
             "END\n"
             "MUTABLE VALUE VARIABLE value: integer = "
             "len(s_m.value_or(\"x\")) + "
             f"len(s_before.value_or(\"x\")) + {a}",
         12 + a),
        # An enumeration element indexed out of an array and
        # a Failure payload replaced by value_or: the heap
        # payloads copy and release exactly once.
        ("", "IMMUTABLE VALUE VARIABLE s_arr: ARRAY OF (Maybe OF string) = "
             "ARRAY Some(\"one\"), None OF string() END\n"
             "MUTABLE VALUE VARIABLE value: integer = "
             "len(MATCH s_arr AT 0 { CASE Some(IMMUTABLE VALUE t) THEN t, "
             "CASE None THEN \"x\" }) + "
             "len(Failure OF string AND string(\"bad\")"
             f".value_or(\"fallback\")) + {b}",
         11 + b),
        # A named function and an anonymous function with
        # REFERENCE parameter and return, called through
        # function values: the bump lands in the caller
        # place and the returned place is that same place.
        ("PRIVATE FUNCTION s_bump(IMMUTABLE REFERENCE n: integer) "
         "RETURNS IMMUTABLE VALUE void:\n"
         "\tBIND n + 1 TO n\nEND FUNCTION s_bump\n\n",
         f"MUTABLE VALUE VARIABLE s_n: integer = {a}\n"
         "IMMUTABLE VALUE VARIABLE s_f: Function(IMMUTABLE "
         "REFERENCE integer) RETURNS IMMUTABLE VALUE void = "
         "s_bump\n"
         "s_f(s_n)\n"
         "IMMUTABLE VALUE VARIABLE s_pick: Function(IMMUTABLE "
         "REFERENCE integer) RETURNS IMMUTABLE REFERENCE "
         "integer = ANONYMOUS FUNCTION (IMMUTABLE REFERENCE "
         "n: integer) RETURNS IMMUTABLE REFERENCE integer:\n"
         "\tBIND n + 1 TO n\n\tRETURN n\nEND\n"
         "IMMUTABLE REFERENCE VARIABLE s_alias: integer = "
         "s_pick(s_n)\n"
         f"MUTABLE VALUE VARIABLE value: integer = s_alias + {b}",
         a + 2 + b),
    ]
    return sources[index]


def int_transform(index, b):
    """Return (prelude, statements, function). Statements
    rebind `value`; function is the Python oracle."""
    transforms = [
        ("", "IF TRUE:\n\tDO NOTHING\nEND", lambda v: v),
        ("", f"BIND value + {b} TO value", lambda v: v + b),
        ("", f"BIND value * 3 - {b} TO value",
         lambda v: v * 3 - b),
        ("", "BIND value % 97 TO value",
         lambda v: trunc_mod(v, 97)),
        ("", "BIND CHOOSE value WHEN value GREATER THAN OR "
             "EQUAL 0 OTHERWISE -value TO value",
         lambda v: abs(v)),
        ("", f"BIND MATCH value {{ CASE 0 THEN {b}, "
             f"CASE _ THEN value + 1 }} TO value",
         lambda v: b if v == 0 else v + 1),
        ("", f"IF value GREATER THAN {b}:\n"
             f"\tBIND value - {b} TO value\n"
             f"ELSE IF value LESS THAN {b}:\n"
             f"\tBIND value + {b} TO value\nELSE:\n"
             f"\tBIND value * 2 TO value\nEND",
         lambda v: v - b if v > b else
         (v + b if v < b else v * 2)),
        ("", "FOR IMMUTABLE VALUE i: integer IN 0..3:\n"
             "\tBIND value + i TO value\nEND",
         lambda v: v + 3),
        ("", f"MUTABLE VALUE VARIABLE rounds: integer = 3\n"
             f"WHILE rounds GREATER THAN 0:\n"
             f"\tBIND value + {b} TO value\n"
             f"\tBIND rounds - 1 TO rounds\nEND",
         lambda v: v + 3 * b),
        ("", f"IMMUTABLE VALUE VARIABLE step: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE "
             f"integer = ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) "
             f"RETURNS IMMUTABLE VALUE integer THEN x * 2 + {b}\n"
             f"BIND step(value) TO value",
         lambda v: v * 2 + b),
        ("", "MUTABLE VALUE VARIABLE t_items: ARRAY OF integer = ARRAY value "
             "END\nt_items.push(value)\n"
             "BIND (t_items AT 0) + len(t_items) TO value",
         lambda v: v + 2),
        ("", f"IMMUTABLE VALUE VARIABLE t_table: Map OF string TO integer = "
             f"Map OF string TO integer {{ \"v\": value }}\n"
             f"BIND t_table.get(\"v\").value_or({b}) + "
             f"len(t_table) TO value",
         lambda v: v + 1),
        ("", "BIND len(\"value={value}\") + value TO value",
         lambda v: len(f"value={v}") + v),
        ("", "BIND (value AS float / 2.0) AS integer * 2 "
             "TO value",
         lambda v: int(v / 2) * 2),
        ("", f"IMMUTABLE VALUE VARIABLE t_maybe: Maybe OF integer = Some(value)\n"
             f"BIND t_maybe.value_or({b}) + 1 TO value",
         lambda v: v + 1),
        ("", f"IMMUTABLE VALUE VARIABLE t_channel: Channel OF integer = NEW "
             f"Channel OF integer(capacity: unbounded)\n"
             f"t_channel.send(value + {b})\n"
             f"IMMUTABLE VALUE VARIABLE t_received: integer = t_channel.recv() "
             f"OTHERWISE ABSENT\nBIND t_received TO value",
         lambda v: v + b),
    ]
    return transforms[index]


def int_sink(index, b):
    """Return (prelude, statements, lines function)."""
    sinks = [
        ("", "print(value)", lambda v: [str(v)]),
        ("", f"print(value GREATER THAN {b})\n"
             f"print(value EQUAL {b})\n"
             f"print(value LESS THAN OR EQUAL {b})",
         lambda v: [bool_text(v > b), bool_text(v == b),
                    bool_text(v <= b)]),
        ("", f"print(value + {b})\nprint(value - {b})",
         lambda v: [str(v + b), str(v - b)]),
        ("PRIVATE STRUCTURE KHolder:\n\tPUBLIC MUTABLE VALUE FIELD held: "
         "integer\nEND STRUCTURE KHolder\n\n",
         "IMMUTABLE VALUE VARIABLE k_holders: ARRAY OF KHolder = ARRAY NEW "
         "KHolder(held: value), NEW KHolder(held: value + 1) "
         "END\nprint((k_holders AT 1).held - 1)\n"
         "print((k_holders AT 0).held)",
         lambda v: [str(v), str(v)]),
        ("", "IMMUTABLE VALUE VARIABLE k_items: ARRAY OF integer = ARRAY value, "
             "value + 1 END\nprint(k_items AT 1)\n"
             "print(len(k_items))",
         lambda v: [str(v + 1), "2"]),
        ("", "IMMUTABLE VALUE VARIABLE k_table: Map OF string TO integer = "
             "Map OF string TO integer { \"v\": value }\n"
             "print(k_table.get(\"v\").value_or(0))\n"
             "print(k_table.get(\"missing\").value_or(-1))",
         lambda v: [str(v), "-1"]),
        ("", "IMMUTABLE VALUE VARIABLE k_channel: Channel OF integer = NEW "
             "Channel OF integer(capacity: 1)\n"
             "k_channel.send(value)\n"
             "IMMUTABLE VALUE VARIABLE k_received: integer = k_channel.recv() "
             "OTHERWISE ABSENT\nprint(k_received)",
         lambda v: [str(v)]),
        ("PRIVATE STRUCTURE KHolder:\n\tPUBLIC MUTABLE VALUE FIELD held: "
         "integer\nEND STRUCTURE KHolder\n\n",
         "IMMUTABLE VALUE VARIABLE k_maybe: Maybe OF KHolder = Some(NEW "
         "KHolder(held: value))\n"
         "MATCH k_maybe:\n\tCASE Some(IMMUTABLE VALUE inner) THEN "
         "print(inner.held)\n\tCASE None THEN "
         "print(\"none\")\n"
             "END",
         lambda v: [str(v)]),
        ("", "IMMUTABLE VALUE VARIABLE k_result: Result OF integer AND string = "
             "Success(value)\nMATCH k_result:\n"
             "\tCASE Success(IMMUTABLE VALUE inner) THEN print(inner)\n"
             "\tCASE Failure(IMMUTABLE VALUE message) THEN print(message)\nEND",
         lambda v: [str(v)]),
        ("", f"IF TRUE:\n\tIMMUTABLE VALUE SHADOW VARIABLE value: integer = "
             f"value + {b}\n\tprint(value)\nEND\nprint(value)",
         lambda v: [str(v + b), str(v)]),
        ("PRIVATE CLASS KCell:\n\tPUBLIC MUTABLE VALUE FIELD held: "
         "integer\n\n\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE held: integer):\n"
         "\t\tBIND held TO SELF.held\n\tEND CONSTRUCTOR\n"
         "END CLASS KCell\n\n",
         "MUTABLE VALUE VARIABLE k_cell: KCell = NEW KCell(held: value)\n"
         "IMMUTABLE REFERENCE VARIABLE k_alias: KCell = k_cell\n"
         "print(k_alias IDENTICAL TO k_cell)\nprint(k_alias.held)",
         lambda v: ["true", str(v)]),
        ("", "print(\"value={value}\")\n"
             "print(CHOOSE \"positive\" WHEN value GREATER "
             "THAN 0 OTHERWISE \"not positive\")",
         lambda v: [f"value={v}",
                    "positive" if v > 0 else "not positive"]),
    ]
    return sinks[index]


def integer_case(axes):
    source_i, transform_i, sink_i, control, value_i = axes
    a = A_POOL[value_i % len(A_POOL)]
    b = A_POOL[(value_i // len(A_POOL)) % len(A_POOL)]
    prelude_s, body_s, value = int_source(source_i, a, b)
    prelude_t, body_t, transform = int_transform(transform_i, b)
    prelude_k, body_k, lines = int_sink(sink_i, b)
    value = transform(value)
    body = f"{body_s}\n{body_t}\n{body_k}"
    source, repeats = case_wrap(
        body, prelude_s + prelude_t + prelude_k, control)
    expected = "".join(line + "\n" for line in lines(value))
    return source, "output", expected * repeats


# ----------------------------------------------------------------
# String pipeline
# ----------------------------------------------------------------

def string_case(axes):
    source_i, transform_i, sink_i, control, value_i = axes
    word = WORDS[value_i % len(WORDS)]
    other = WORDS[(value_i // len(WORDS)) % len(WORDS)]
    sources = [
        (f"IMMUTABLE VALUE VARIABLE word: string = \"{word}\"", word),
        (f"IMMUTABLE VALUE VARIABLE word: string = \"{word}\" + \"-\" + "
         f"\"{other}\"", f"{word}-{other}"),
        (f"IMMUTABLE VALUE VARIABLE word: string = \"{word}\" + EMPTY STRING",
         word),
        (f"IMMUTABLE VALUE VARIABLE items: ARRAY OF string = ARRAY \"{word}\", "
         f"\"{other}\" END\nIMMUTABLE VALUE VARIABLE word: string = items AT 1",
         other),
        (f"IMMUTABLE VALUE VARIABLE table: Map OF string TO string = Map OF "
         f"string TO string {{ \"k\": \"{word}\" }}\n"
         f"IMMUTABLE VALUE VARIABLE word: string = table.get(\"k\")"
         f".value_or(\"{other}\")", word),
        (f"IMMUTABLE VALUE VARIABLE maybe: Maybe OF string = Some(\"{word}\")\n"
         f"IMMUTABLE VALUE VARIABLE word: string = maybe.value_or(\"{other}\")",
         word),
        (f"IMMUTABLE VALUE VARIABLE channel: Channel OF string = NEW Channel "
         f"OF string(capacity: 1)\nchannel.send(\"{word}\")\n"
         f"IMMUTABLE VALUE VARIABLE word: string = channel.recv() OTHERWISE "
         f"ABSENT", word),
        (f"IMMUTABLE VALUE VARIABLE word: string = MATCH \"{word}\" "
         f"{{ CASE \"{word}\" THEN \"{other}\", "
         f"CASE IMMUTABLE VALUE text THEN text }}", other),
        (f"IMMUTABLE VALUE VARIABLE word: string = CHOOSE \"{word}\" WHEN "
         f"len(\"{word}\") GREATER THAN len(\"{other}\") "
         f"OTHERWISE \"{other}\"",
         word if len(word) > len(other) else other),
        (f"IMMUTABLE VALUE VARIABLE word: string = \"{word}{word}\"",
         word + word),
        (f"IMMUTABLE VALUE VARIABLE word: string = \" {word} \".trim()", word),
        (f"IMMUTABLE VALUE VARIABLE word: string = \"{word} {other}\""
         f".split(\" \") AT 0", word),
    ]
    body_s, value = sources[source_i]
    transforms = [
        ("MUTABLE VALUE VARIABLE text: string = word", value),
        (f"MUTABLE VALUE VARIABLE text: string = word + \"!\"",
         value + "!"),
        (f"MUTABLE VALUE VARIABLE text: string = \"{other}:\" + word",
         f"{other}:{value}"),
        ("MUTABLE VALUE VARIABLE text: string = word.upper()",
         value.upper()),
        ("MUTABLE VALUE VARIABLE text: string = word + word",
         value + value),
        (f"MUTABLE VALUE VARIABLE text: string = MATCH word "
         f"{{ CASE \"{value}\" THEN \"matched\", "
         f"CASE IMMUTABLE VALUE text THEN text }}", "matched"),
        ("MUTABLE VALUE VARIABLE text: string = EMPTY STRING\n"
         "FOR IMMUTABLE VALUE c: character IN word:\n"
         "\tBIND text + \"{c}\" TO text\nEND", value),
        (f"IMMUTABLE VALUE VARIABLE t_maybe: Maybe OF string = Some(word)\n"
         f"MUTABLE VALUE VARIABLE text: string = "
         f"t_maybe.value_or(\"{other}\") + \"?\"", value + "?"),
        (f"IMMUTABLE VALUE VARIABLE t_channel: Channel OF string = NEW Channel "
         f"OF string(capacity: unbounded)\n"
         f"t_channel.send(word)\nMUTABLE VALUE VARIABLE text: string "
         f"= t_channel.recv() OTHERWISE ABSENT", value),
        ("MUTABLE VALUE VARIABLE text: string = word\n"
         "IF len(text) GREATER THAN 3:\n"
         "\tBIND text + \"-long\" TO text\nELSE:\n"
         "\tBIND text + \"-short\" TO text\nEND",
         value + ("-long" if len(value) > 3 else "-short")),
        (f"IMMUTABLE VALUE VARIABLE t_items: ARRAY OF string = ARRAY word, "
         f"\"{other}\" END\nMUTABLE VALUE VARIABLE text: string = "
         f"(t_items AT 0) + (t_items AT 1)", value + other),
        ("MUTABLE VALUE VARIABLE text: string = \"[{word}]\"",
         f"[{value}]"),
    ]
    body_t, value = transforms[transform_i]
    sinks = [
        ("print(text)", [value]),
        ("print(len(text))\nprint(text)", [str(len(value)),
                                            value]),
        (f"print(text EQUAL \"{value}\")\n"
         f"print(text.contains(\"{value[:2]}\"))",
         ["true", bool_text(value[:2] in value)]),
        ("print(text AT 0)", [value[0]]),
        ("IMMUTABLE VALUE VARIABLE k_maybe: Maybe OF string = Some(text)\n"
         "MATCH k_maybe:\n\tCASE Some(IMMUTABLE VALUE inner) THEN print(inner)\n"
         "\tCASE None THEN print(\"none\")\nEND", [value]),
        ("IMMUTABLE VALUE VARIABLE k_channel: Channel OF string = NEW Channel "
         "OF string(capacity: 1)\nk_channel.send(text)\n"
         "IMMUTABLE VALUE VARIABLE received: string = k_channel.recv() "
         "OTHERWISE ABSENT\nprint(received)", [value]),
        ("print(text.upper())\nprint(len(text))",
         [value.upper(), str(len(value))]),
        (f"IF TRUE:\n\tIMMUTABLE VALUE SHADOW VARIABLE text: string = "
         f"text + \"-shadow\"\n\tprint(text)\nEND\nprint(text)",
         [value + "-shadow", value]),
    ]
    body_k, lines = sinks[sink_i]
    source, repeats = case_wrap(
        f"{body_s}\n{body_t}\n{body_k}", "", control)
    expected = "".join(line + "\n" for line in lines)
    return source, "output", expected * repeats


# ----------------------------------------------------------------
# Boolean and float pipelines
# ----------------------------------------------------------------

def boolean_case(axes):
    source_i, transform_i, sink_i, value_i = axes
    a = A_POOL[value_i % len(A_POOL)]
    b = A_POOL[(value_i // len(A_POOL)) % len(A_POOL)]
    sources = [
        (f"IMMUTABLE VALUE VARIABLE flag: boolean = {a} GREATER THAN {b}",
         a > b),
        (f"IMMUTABLE VALUE VARIABLE flag: boolean = {a} EQUAL {b}", a == b),
        (f"IMMUTABLE VALUE VARIABLE flag: boolean = {a} LESS THAN OR EQUAL {b} "
         f"AND {b} NOT EQUAL 0", a <= b and b != 0),
        (f"IMMUTABLE VALUE VARIABLE flag: boolean = NOT ({a} EQUAL {b})",
         a != b),
        (f"IMMUTABLE VALUE VARIABLE items: ARRAY OF integer = ARRAY {a}, {b} "
         f"END\nIMMUTABLE VALUE VARIABLE flag: boolean = {a} IN items", True),
        (f"IMMUTABLE VALUE VARIABLE seen: Set OF integer = Set OF integer "
         f"{{ {a}, {b} }}\nIMMUTABLE VALUE VARIABLE flag: boolean = "
         f"{b} IN seen", True),
        (f"IMMUTABLE VALUE VARIABLE flag: boolean = \"freya\".contains(\"rey\")",
         True),
        (f"IMMUTABLE VALUE VARIABLE maybe: Maybe OF integer = Some({a})\n"
         f"IMMUTABLE VALUE VARIABLE flag: boolean = MATCH maybe "
         f"{{ CASE Some(IMMUTABLE VALUE inner) THEN inner GREATER THAN {b}, "
         f"CASE None THEN FALSE }}", a > b),
        (f"IMMUTABLE VALUE VARIABLE flag: boolean = CHOOSE TRUE WHEN {a} "
         f"GREATER THAN OR EQUAL {b} OTHERWISE FALSE", a >= b),
        (f"IMMUTABLE VALUE VARIABLE flag: boolean = len(\"explicit\") EQUAL 8",
         True),
        (f"IMMUTABLE VALUE VARIABLE channel: Channel OF boolean = NEW Channel "
         f"OF boolean(capacity: 1)\nchannel.send({a} GREATER "
         f"THAN {b})\nIMMUTABLE VALUE VARIABLE flag: boolean = channel.recv() "
         f"OTHERWISE ABSENT", a > b),
        (f"IMMUTABLE VALUE VARIABLE flag: boolean = {a} + {b} GREATER THAN "
         f"{a}", a + b > a),
    ]
    body_s, value = sources[source_i]
    transforms = [
        ("MUTABLE VALUE VARIABLE result: boolean = flag", value),
        ("MUTABLE VALUE VARIABLE result: boolean = NOT flag",
         not value),
        (f"MUTABLE VALUE VARIABLE result: boolean = flag AND {a} "
         f"NOT EQUAL {b}", value and a != b),
        (f"MUTABLE VALUE VARIABLE result: boolean = flag OR {a} "
         f"EQUAL {b}", value or a == b),
        ("MUTABLE VALUE VARIABLE result: boolean = MATCH flag "
         "{ CASE TRUE THEN FALSE, CASE FALSE THEN TRUE }",
         not value),
        ("MUTABLE VALUE VARIABLE result: boolean = CHOOSE FALSE "
         "WHEN flag OTHERWISE TRUE", not value),
        ("MUTABLE VALUE VARIABLE result: boolean = flag\n"
         "IF flag:\n\tBIND FALSE TO result\nELSE:\n"
         "\tBIND TRUE TO result\nEND", not value),
        ("IMMUTABLE VALUE VARIABLE t_maybe: Maybe OF boolean = Some(flag)\n"
         "MUTABLE VALUE VARIABLE result: boolean = "
         "t_maybe.value_or(FALSE)", value),
        ("IMMUTABLE VALUE VARIABLE t_items: ARRAY OF boolean = ARRAY flag, "
         "TRUE END\nMUTABLE VALUE VARIABLE result: boolean = "
         "(t_items AT 0) AND (t_items AT 1)", value),
        ("MUTABLE VALUE VARIABLE result: boolean = flag EQUAL TRUE",
         value),
    ]
    body_t, value = transforms[transform_i]
    sinks = [
        ("print(result)", [bool_text(value)]),
        ("IMMUTABLE VALUE VARIABLE picked: integer = CHOOSE 1 WHEN result "
         "OTHERWISE 0\nprint(picked)",
         ["1" if value else "0"]),
        ("MATCH result:\n\tCASE TRUE THEN print(\"yes\")\n"
         "\tCASE FALSE THEN print(\"no\")\nEND",
         ["yes" if value else "no"]),
        ("print(result)\nprint(NOT result)",
         [bool_text(value), bool_text(not value)]),
        ("IMMUTABLE VALUE VARIABLE k_channel: Channel OF boolean = NEW Channel "
         "OF boolean(capacity: 1)\nk_channel.send(result)\n"
         "IMMUTABLE VALUE VARIABLE received: boolean = k_channel.recv() "
         "OTHERWISE ABSENT\nprint(received)",
         [bool_text(value)]),
        ("IMMUTABLE VALUE VARIABLE k_maybe: Maybe OF boolean = Some(result)\n"
         "print(k_maybe.value_or(FALSE))", [bool_text(value)]),
        ("print(\"flag={result}\")", [f"flag={bool_text(value)}"]),
        ("IF result:\n\tprint(\"taken\")\nELSE:\n"
         "\tprint(\"skipped\")\nEND",
         ["taken" if value else "skipped"]),
    ]
    body_k, lines = sinks[sink_i]
    source = main_wrap(f"{body_s}\n{body_t}\n{body_k}")
    return source, "output", "".join(
        line + "\n" for line in lines)


def float_case(axes):
    source_i, transform_i, sink_i, value_i = axes
    a = A_POOL[value_i % len(A_POOL)] % 64
    b = A_POOL[(value_i // len(A_POOL)) % len(A_POOL)] % 16
    sources = [
        (f"IMMUTABLE VALUE VARIABLE value: float = {a}.5", a + 0.5),
        (f"IMMUTABLE VALUE VARIABLE value: float = {a} AS float + 0.5",
         a + 0.5),
        (f"IMMUTABLE VALUE VARIABLE value: float = {a}.0 + {b}.5", a + b + 0.5),
        (f"IMMUTABLE VALUE VARIABLE items: ARRAY OF float = ARRAY {a}.5, "
         f"{b}.5 END\nIMMUTABLE VALUE VARIABLE value: float = items AT 0",
         a + 0.5),
        (f"IMMUTABLE VALUE VARIABLE maybe: Maybe OF float = Some({a}.5)\n"
         f"IMMUTABLE VALUE VARIABLE value: float = maybe.value_or(0.5)",
         a + 0.5),
        (f"IMMUTABLE VALUE VARIABLE channel: Channel OF float = NEW Channel "
         f"OF float(capacity: 1)\nchannel.send({a}.5)\n"
         f"IMMUTABLE VALUE VARIABLE value: float = channel.recv() OTHERWISE "
         f"ABSENT", a + 0.5),
        (f"IMMUTABLE VALUE VARIABLE value: float = CHOOSE {a}.5 WHEN {a} "
         f"GREATER THAN {b} OTHERWISE {b}.5",
         (a if a > b else b) + 0.5),
        (f"IMMUTABLE VALUE VARIABLE value: float = ({a} + {b}) AS float / 2.0",
         (a + b) / 2),
        (f"IMMUTABLE VALUE VARIABLE table: Map OF string TO float = Map OF "
         f"string TO float {{ \"v\": {a}.5 }}\n"
         f"IMMUTABLE VALUE VARIABLE value: float = table.get(\"v\")"
         f".value_or(0.5)", a + 0.5),
        (f"IMMUTABLE VALUE VARIABLE value: float = {a}.5 * 2.0", (a + 0.5) * 2),
    ]
    body_s, value = sources[source_i]
    transforms = [
        ("MUTABLE VALUE VARIABLE result: float = value", value),
        (f"MUTABLE VALUE VARIABLE result: float = value + {b}.5",
         value + b + 0.5),
        ("MUTABLE VALUE VARIABLE result: float = value * 2.0",
         value * 2),
        ("MUTABLE VALUE VARIABLE result: float = value / 2.0",
         value / 2),
        (f"MUTABLE VALUE VARIABLE result: float = value - {b}.0",
         value - b),
        ("MUTABLE VALUE VARIABLE result: float = CHOOSE value WHEN "
         "value GREATER THAN OR EQUAL 0.0 OTHERWISE -value",
         abs(value)),
        ("MUTABLE VALUE VARIABLE result: float = value\n"
         "FOR IMMUTABLE VALUE i: integer IN 0..2:\n"
         "\tBIND result + 0.5 TO result\nEND", value + 1),
        ("IMMUTABLE VALUE VARIABLE t_maybe: Maybe OF float = Some(value)\n"
         "MUTABLE VALUE VARIABLE result: float = "
         "t_maybe.value_or(0.5) + 0.5", value + 0.5),
        ("IMMUTABLE VALUE VARIABLE t_channel: Channel OF float = NEW Channel "
         "OF float(capacity: 1)\nt_channel.send(value)\n"
         "MUTABLE VALUE VARIABLE result: float = t_channel.recv() "
         "OTHERWISE ABSENT", value),
        (f"MUTABLE VALUE VARIABLE result: float = MATCH value "
         f"{{ CASE 0.5 THEN {b}.5, CASE IMMUTABLE VALUE other THEN other }}",
         b + 0.5 if value == 0.5 else value),
    ]
    body_t, value = transforms[transform_i]
    sinks = [
        ("print(result AS integer)", [str(int(value))]),
        (f"print(result GREATER THAN {b}.0)",
         [bool_text(value > b)]),
        ("print(result EQUAL result)\n"
         "print(result AS integer)", ["true", str(int(value))]),
        ("IMMUTABLE VALUE VARIABLE picked: string = CHOOSE \"big\" WHEN result "
         "GREATER THAN 10.0 OTHERWISE \"small\"\nprint(picked)",
         ["big" if value > 10 else "small"]),
        ("IMMUTABLE VALUE VARIABLE k_maybe: Maybe OF float = Some(result)\n"
         "MATCH k_maybe:\n\tCASE Some(IMMUTABLE VALUE inner) THEN "
         "print(inner AS integer)\n\tCASE None THEN "
         "print(\"none\")\nEND", [str(int(value))]),
        ("IMMUTABLE VALUE VARIABLE k_items: ARRAY OF float = ARRAY result END\n"
         "print((k_items AT 0) AS integer)\nprint(len(k_items))",
         [str(int(value)), "1"]),
        ("print(result LESS THAN 0.0)\n"
         "print(result GREATER THAN OR EQUAL 0.0)",
         [bool_text(value < 0), bool_text(value >= 0)]),
        ("IF result GREATER THAN 0.0:\n"
         "\tprint(result AS integer)\nELSE:\n"
         "\tprint(\"not positive\")\nEND",
         [str(int(value)) if value > 0 else "not positive"]),
    ]
    body_k, lines = sinks[sink_i]
    source = main_wrap(f"{body_s}\n{body_t}\n{body_k}")
    return source, "output", "".join(
        line + "\n" for line in lines)


# ----------------------------------------------------------------
# Container operations
# ----------------------------------------------------------------

def container_case(axes):
    container_i, op_i, sink_i, value_i = axes
    a = A_POOL[value_i % len(A_POOL)]
    b = A_POOL[(value_i // len(A_POOL)) % len(A_POOL)]
    # Each container exposes twelve operations producing an
    # integer `value`.
    array_ops = [
        (f"IMMUTABLE VALUE VARIABLE items: ARRAY OF integer = ARRAY {a}, {b} "
         f"END\nMUTABLE VALUE VARIABLE value: integer = items AT 0",
         a),
        (f"IMMUTABLE VALUE VARIABLE items: ARRAY OF integer = ARRAY {a}, {b} "
         f"END\nMUTABLE VALUE VARIABLE value: integer = len(items) "
         f"+ {a}", 2 + a),
        (f"MUTABLE VALUE VARIABLE items: ARRAY OF integer = ARRAY "
         f"{a} END\nitems.push({b})\nMUTABLE VALUE VARIABLE value: "
         f"integer = (items AT 1) + len(items)", b + 2),
        (f"IMMUTABLE VALUE VARIABLE items: ARRAY OF integer = ARRAY {a}, {b}, "
         f"{a} END\nMUTABLE VALUE VARIABLE value: integer = "
         f"len(items AT 1..3) + (items AT 2)", 2 + a),
        (f"IMMUTABLE VALUE VARIABLE items: ARRAY OF integer = ARRAY {a}, {b} "
         f"END\nMUTABLE VALUE VARIABLE value: integer = 0\n"
         f"FOR IMMUTABLE VALUE item: integer IN items:\n"
         f"\tBIND value + item TO value\nEND", a + b),
        (f"IMMUTABLE VALUE VARIABLE items: ARRAY OF integer = EMPTY ARRAY OF "
         f"integer\nMUTABLE VALUE VARIABLE value: integer = "
         f"len(items) + {a}", a),
        (f"MUTABLE VALUE VARIABLE items: ARRAY OF integer = ARRAY "
         f"{a}, {b} END\nBIND items AT 0 + {b} TO items AT 0\n"
         f"MUTABLE VALUE VARIABLE value: integer = items AT 0",
         a + b),
        (f"IMMUTABLE VALUE VARIABLE grid: ARRAY OF (ARRAY OF integer) = ARRAY "
         f"ARRAY {a} END, ARRAY {b} END END\n"
         f"MUTABLE VALUE VARIABLE value: integer = "
         f"(grid AT 0) AT 0 + (grid AT 1) AT 0", a + b),
        (f"IMMUTABLE VALUE VARIABLE items: ARRAY OF integer = ARRAY {a}, {b} "
         f"END\nMUTABLE VALUE VARIABLE value: integer = CHOOSE 1 "
         f"WHEN {a} IN items OTHERWISE 0", 1),
        (f"IMMUTABLE VALUE VARIABLE items: ARRAY OF integer = ARRAY {a}, {b}, "
         f"{a} + {b} END\nMUTABLE VALUE VARIABLE value: integer = "
         f"items AT 2", a + b),
        (f"MUTABLE VALUE VARIABLE items: ARRAY OF integer = ARRAY "
         f"END\nFOR IMMUTABLE VALUE i: integer IN 0..3:\n"
         f"\titems.push(i + {a})\nEND\n"
         f"MUTABLE VALUE VARIABLE value: integer = items AT 2",
         a + 2),
        (f"IMMUTABLE VALUE VARIABLE items: ARRAY OF integer = ARRAY {a} END\n"
         f"IMMUTABLE VALUE VARIABLE maybe: Maybe OF (ARRAY OF integer) = "
         f"Some(items)\nMUTABLE VALUE VARIABLE value: integer = "
         f"MATCH maybe {{ CASE Some(IMMUTABLE VALUE inner) THEN inner AT 0, "
         f"CASE None THEN {b} }}", a),
    ]
    map_ops = [
        (f"IMMUTABLE VALUE VARIABLE table: Map OF string TO integer = Map OF "
         f"string TO integer {{ \"a\": {a}, \"b\": {b} }}\n"
         f"MUTABLE VALUE VARIABLE value: integer = "
         f"table.get(\"a\").value_or(0)", a),
        (f"MUTABLE VALUE VARIABLE table: Map OF string TO (integer, "
         f"integer) = Map OF string TO (integer, integer) "
         f"{{ \"a\": ({a}, {b}), \"b\": ({b}, {a}) }}\n"
         f"MUTABLE VALUE VARIABLE value: integer = MATCH "
         f"table.insert(\"a\", ({b}, {a})) {{ CASE Some(IMMUTABLE "
         f"VALUE prev) THEN prev.0 + len(table), CASE None THEN {b} }}\n"
         f"BIND value + MATCH table.get(\"a\") {{ CASE Some(IMMUTABLE "
         f"VALUE cur) THEN cur.1, CASE None THEN 0 }} TO value",
         2 * a + 2),
        (f"IMMUTABLE VALUE VARIABLE table: Map OF string TO integer = EMPTY "
         f"MAP OF string TO integer\nMUTABLE VALUE VARIABLE value: "
         f"integer = len(table) + {a}", a),
        (f"IMMUTABLE VALUE VARIABLE table: Map OF string TO integer = Map OF "
         f"string TO integer {{ \"a\": {a}, \"b\": {b} }}\n"
         f"MUTABLE VALUE VARIABLE value: integer = "
         f"table.get(\"missing\").value_or({b})", b),
        (f"IMMUTABLE VALUE VARIABLE table: Map OF integer TO integer = Map OF "
         f"integer TO integer {{ {a}: {b} }}\n"
         f"MUTABLE VALUE VARIABLE value: integer = "
         f"table.get({a}).value_or(0)", b),
        (f"IMMUTABLE VALUE VARIABLE table: Map OF string TO integer = Map OF "
         f"string TO integer {{ \"a\": {a}, \"b\": {b} }}\n"
         f"MUTABLE VALUE VARIABLE value: integer = 0\n"
         f"FOR IMMUTABLE VALUE entry: (string, integer) IN table:\n"
         f"\tBIND value + entry.1 TO value\nEND", a + b),
        (f"IMMUTABLE VALUE VARIABLE table: Map OF string TO (ARRAY OF "
         f"integer) = Map OF string TO (ARRAY OF integer) "
         f"{{ \"a\": ARRAY {a}, {b} END }}\n"
         f"MUTABLE VALUE VARIABLE value: integer = MATCH "
         f"table.get(\"a\") {{ CASE Some(IMMUTABLE VALUE inner) THEN "
         f"inner AT 1, CASE None THEN 0 }}", b),
        (f"IMMUTABLE VALUE VARIABLE table: Map OF string TO integer = Map OF "
         f"string TO integer {{ \"a\": {a} }}\n"
         f"MUTABLE VALUE VARIABLE value: integer = MATCH "
         f"table.get(\"a\") {{ CASE Some(IMMUTABLE VALUE inner) THEN inner, "
         f"CASE None THEN {b} }}", a),
        (f"IMMUTABLE VALUE VARIABLE table: Map OF string TO string = Map OF "
         f"string TO string {{ \"a\": \"freya\" }}\n"
         f"MUTABLE VALUE VARIABLE value: integer = MATCH "
         f"table.get(\"a\") {{ CASE Some(IMMUTABLE VALUE inner) THEN "
         f"len(inner) + {a}, CASE None THEN {b} }}", 5 + a),
        (f"IMMUTABLE VALUE VARIABLE table: Map OF string TO integer = Map OF "
         f"string TO integer {{ \"a\": {a}, \"b\": {b}, "
         f"\"c\": {a} }}\nMUTABLE VALUE VARIABLE value: integer = "
         f"len(table) + table.get(\"c\").value_or(0)", 3 + a),
        (f"IMMUTABLE VALUE VARIABLE maybe: Maybe OF (Map OF string TO "
         f"integer) = Some(Map OF string TO integer "
         f"{{ \"a\": {a} }})\nMUTABLE VALUE VARIABLE value: integer "
         f"= MATCH maybe {{ CASE Some(IMMUTABLE VALUE inner) THEN "
         f"inner.get(\"a\").value_or(0), CASE None THEN {b} }}",
         a),
        (f"MUTABLE VALUE VARIABLE table: Map OF string TO (integer, "
         f"integer) = Map OF string TO (integer, integer) "
         f"{{ \"a\": ({a}, {b}), \"b\": ({b}, {a}) }}\n"
         f"MUTABLE VALUE VARIABLE value: integer = MATCH "
         f"table.remove(\"a\") {{ CASE Some(IMMUTABLE VALUE prev) "
         f"THEN prev.1 + len(table), CASE None THEN {b} }}\n"
         f"BIND value + MATCH table.remove(\"a\") {{ CASE "
         f"Some(IMMUTABLE VALUE prev) THEN prev.0, CASE None THEN "
         f"{a} }} TO value",
         a + b + 1),
    ]
    set_ops = [
        (f"IMMUTABLE VALUE VARIABLE seen: Set OF integer = Set OF integer "
         f"{{ {a}, {b} }}\nMUTABLE VALUE VARIABLE value: integer = "
         f"len(seen) + {a}", (1 if a == b else 2) + a),
        (f"IMMUTABLE VALUE VARIABLE seen: Set OF integer = EMPTY SET OF "
         f"integer\nMUTABLE VALUE VARIABLE value: integer = "
         f"len(seen) + {a}", a),
        (f"IMMUTABLE VALUE VARIABLE seen: Set OF integer = Set OF integer "
         f"{{ {a}, {b}, {a} }}\nMUTABLE VALUE VARIABLE value: "
         f"integer = CHOOSE 1 WHEN {a} IN seen OTHERWISE 0", 1),
        (f"IMMUTABLE VALUE VARIABLE seen: Set OF string = Set OF string "
         f"{{ \"freya\", \"explicit\" }}\nMUTABLE VALUE VARIABLE "
         f"value: integer = len(seen) + {a}", 2 + a),
        (f"IMMUTABLE VALUE VARIABLE seen: Set OF integer = Set OF integer "
         f"{{ {a} }}\nMUTABLE VALUE VARIABLE value: integer = 0\n"
         f"FOR IMMUTABLE VALUE item: integer IN seen:\n"
         f"\tBIND value + item TO value\nEND", a),
        (f"IMMUTABLE VALUE VARIABLE seen: Set OF integer = Set OF integer "
         f"{{ {a}, {b} }}\nMUTABLE VALUE VARIABLE value: integer = "
         f"CHOOSE {a} WHEN {b} IN seen OTHERWISE {b}", a),
        (f"IMMUTABLE VALUE VARIABLE maybe: Maybe OF (Set OF integer) = "
         f"Some(Set OF integer {{ {a}, {b} }})\n"
         f"MUTABLE VALUE VARIABLE value: integer = MATCH maybe "
         f"{{ CASE Some(IMMUTABLE VALUE inner) THEN len(inner) + {a}, "
         f"CASE None THEN {b} }}",
         (1 if a == b else 2) + a),
        (f"IMMUTABLE VALUE VARIABLE seen: Set OF integer = Set OF integer "
         f"{{ {a}, {a} + 1, {a} + 2 }}\nMUTABLE VALUE VARIABLE "
         f"value: integer = len(seen) + {b}", 3 + b),
        (f"IMMUTABLE VALUE VARIABLE seen: Set OF boolean = Set OF boolean "
         f"{{ TRUE, FALSE }}\nMUTABLE VALUE VARIABLE value: "
         f"integer = len(seen) + {a}", 2 + a),
        (f"IMMUTABLE VALUE VARIABLE items: ARRAY OF integer = ARRAY {a}, {b} "
         f"END\nIMMUTABLE VALUE VARIABLE seen: Set OF integer = Set OF "
         f"integer {{ items AT 0, items AT 1 }}\n"
         f"MUTABLE VALUE VARIABLE value: integer = len(seen)",
         1 if a == b else 2),
        (f"IMMUTABLE VALUE VARIABLE seen: Set OF integer = Set OF integer "
         f"{{ {a} }}\nIMMUTABLE VALUE VARIABLE channel: Channel OF integer = "
         f"NEW Channel OF integer(capacity: 1)\n"
         f"channel.send(len(seen) + {a})\nMUTABLE VALUE VARIABLE "
         f"value: integer = channel.recv() OTHERWISE ABSENT",
         1 + a),
        (f"IMMUTABLE VALUE VARIABLE seen: Set OF integer = Set OF integer "
         f"{{ {b} }}\nMUTABLE VALUE VARIABLE value: integer = "
         f"CHOOSE 1 WHEN {a} IN seen OTHERWISE 2",
         1 if a == b else 2),
    ]
    string_ops = [
        (f"IMMUTABLE VALUE VARIABLE word: string = \"freya\"\nMUTABLE VALUE VARIABLE "
         f"value: integer = len(word) + {a}", 5 + a),
        (f"IMMUTABLE VALUE VARIABLE word: string = \"explicit\"\nMUTABLE VALUE VARIABLE "
         f" value: integer = len(word.upper()) + {a}",
         8 + a),
        (f"IMMUTABLE VALUE VARIABLE word: string = \"  freya  \"\nMUTABLE VALUE VARIABLE "
         f" value: integer = len(word.trim()) + {a}",
         5 + a),
        (f"IMMUTABLE VALUE VARIABLE word: string = \"a b c\"\nMUTABLE VALUE VARIABLE "
         f"value: integer = len(word.split(\" \")) + {a}",
         3 + a),
        (f"IMMUTABLE VALUE VARIABLE word: string = \"freya\"\nMUTABLE VALUE VARIABLE "
         f"value: integer = CHOOSE 1 WHEN word.contains(\"rey\")"
         f" OTHERWISE 0", 1),
        (f"IMMUTABLE VALUE VARIABLE word: string = EMPTY STRING\nMUTABLE VALUE VARIABLE "
         f" value: integer = len(word) + {a}", a),
        (f"MUTABLE VALUE VARIABLE value: integer = 0\n"
         f"FOR IMMUTABLE VALUE c: character IN \"abc\":\n"
         f"\tBIND value + 1 TO value\nEND\n"
         f"BIND value + {a} TO value", 3 + a),
        (f"IMMUTABLE VALUE VARIABLE word: string = \"value={a}\"\nMUTABLE VALUE VARIABLE "
         f" value: integer = len(word)",
         len(f"value={a}")),
        (f"IMMUTABLE VALUE VARIABLE word: string = \"freya\" + \"explicit\"\n"
         f"MUTABLE VALUE VARIABLE value: integer = len(word) + {b}",
         13 + b),
        (f"IMMUTABLE VALUE VARIABLE items: ARRAY OF string = ARRAY \"a\", "
         f"\"bb\" END\nMUTABLE VALUE VARIABLE value: integer = "
         f"len(items AT 1) + {a}", 2 + a),
        (f"IMMUTABLE VALUE VARIABLE word: string = MATCH \"freya\" "
         f"{{ CASE \"freya\" THEN \"explicit\", "
         f"CASE IMMUTABLE VALUE text THEN text }}\nMUTABLE VALUE VARIABLE value: "
         f"integer = len(word) + {a}", 8 + a),
        (f"IMMUTABLE VALUE VARIABLE maybe: Maybe OF string = Some(\"freya\")\n"
         f"MUTABLE VALUE VARIABLE value: integer = MATCH maybe "
         f"{{ CASE Some(IMMUTABLE VALUE inner) THEN len(inner) + {a}, "
         f"CASE None THEN {b} }}", 5 + a),
    ]
    body, value = [array_ops, map_ops, set_ops,
                   string_ops][container_i][op_i]
    prelude_k, body_k, lines = int_sink(sink_i % 12, b)
    source = main_wrap(f"{body}\n{body_k}", prelude_k)
    return source, "output", "".join(
        line + "\n" for line in lines(value))


# ----------------------------------------------------------------
# Declarations: structure/class/enum/generic/convert/overload shapes
# ----------------------------------------------------------------

def declaration_case(axes):
    kind_i, shape_i, use_i, value_i = axes
    a = A_POOL[value_i % len(A_POOL)]
    b = A_POOL[(value_i // len(A_POOL)) % len(A_POOL)]
    kinds = []
    # Each kind: (prelude, use statements producing value)
    kinds.append((
        "PRIVATE STRUCTURE IntPair:\n\tPUBLIC MUTABLE VALUE FIELD first: "
        "integer\n\tPUBLIC MUTABLE VALUE FIELD second: integer\n"
        "END STRUCTURE IntPair\n\n",
        [f"IMMUTABLE VALUE VARIABLE pair: IntPair = NEW IntPair(first: {a}, second: "
         f"{b})\nMUTABLE VALUE VARIABLE value: integer = pair.first "
         f"+ pair.second",
         f"IMMUTABLE VALUE VARIABLE pair: IntPair = NEW IntPair(first: {a}, second: "
         f"{b})\nMUTABLE VALUE VARIABLE value: integer = MATCH pair "
         f"{{ CASE IntPair {{ first: 0, second: IMMUTABLE VALUE second }} THEN second, "
         f"CASE IntPair {{ first: IMMUTABLE VALUE first, .. }} THEN first }}",
         f"MUTABLE VALUE VARIABLE pair: IntPair = NEW IntPair(first: {a}, "
         f"second: {b})\nBIND pair.first + {b} TO pair.first\n"
         f"MUTABLE VALUE VARIABLE value: integer = pair.first"]))
    kinds.append((
        "PRIVATE CLASS Accumulator:\n\tPRIVATE MUTABLE VALUE FIELD "
        "total: integer\n\n\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE start: "
        "integer):\n\t\tBIND start TO SELF.total\n"
        "\tEND CONSTRUCTOR\n\n\tPUBLIC FUNCTION add(MUTABLE VALUE SELF: SELF, IMMUTABLE VALUE amount: integer) RETURNS IMMUTABLE VALUE void:\n"
        "\t\tBIND SELF.total + amount TO SELF.total\n"
        "\tEND FUNCTION add\n\n\tPUBLIC FUNCTION total(IMMUTABLE VALUE SELF: "
        "SELF) RETURNS IMMUTABLE VALUE integer:\n\t\tRETURN SELF.total\n"
        "\tEND FUNCTION total\nEND CLASS Accumulator\n\n",
        [f"MUTABLE VALUE VARIABLE acc: Accumulator = NEW "
         f"Accumulator(start: {a})\nacc.add({b})\n"
         f"MUTABLE VALUE VARIABLE value: integer = acc.total()",
         f"MUTABLE VALUE VARIABLE acc: Accumulator = NEW "
         f"Accumulator(start: {a})\nFOR IMMUTABLE VALUE i: integer IN 0..3:\n"
         f"\tacc.add({b})\nEND\nMUTABLE VALUE VARIABLE value: "
         f"integer = acc.total()",
         f"MUTABLE VALUE VARIABLE acc: Accumulator = NEW "
         f"Accumulator(start: {a})\nIMMUTABLE REFERENCE VARIABLE alias: "
         f"Accumulator = acc\nalias.add({b})\n"
         f"MUTABLE VALUE VARIABLE value: integer = acc.total()"]))
    kinds.append((
        "PRIVATE ENUMERATION Outcome:\n\tValue(integer)\n"
        "\tEmpty\nEND ENUMERATION Outcome\n\n",
        [f"IMMUTABLE VALUE VARIABLE outcome: Outcome = Outcome::Value({a})\n"
         f"MUTABLE VALUE VARIABLE value: integer = MATCH outcome "
         f"{{ CASE Value(IMMUTABLE VALUE inner) THEN inner + {b}, "
         f"CASE Empty THEN {b} }}",
         f"IMMUTABLE VALUE VARIABLE outcome: Outcome = Outcome::Empty\n"
         f"MUTABLE VALUE VARIABLE value: integer = MATCH outcome "
         f"{{ CASE Value(IMMUTABLE VALUE inner) THEN inner, "
         f"CASE Empty THEN {a} + {b} }}",
         f"IMMUTABLE VALUE VARIABLE outcomes: ARRAY OF Outcome = ARRAY "
         f"Outcome::Value({a}), Outcome::Empty END\n"
         f"MUTABLE VALUE VARIABLE value: integer = MATCH outcomes "
         f"AT 0 {{ CASE Value(IMMUTABLE VALUE inner) THEN inner, "
         f"CASE Empty THEN 0 }}"]))
    kinds.append((
        "FROM std IMPORT typing\n\n"
        "PRIVATE GENERIC STRUCTURE Duo WHERE T: "
        "typing::AnyType, U: typing::AnyType:\n"
        "\tPUBLIC MUTABLE VALUE FIELD first: T\n\tPUBLIC MUTABLE VALUE FIELD second: U\n"
        "END STRUCTURE Duo\n\n",
        [f"IMMUTABLE VALUE VARIABLE duo: Duo OF integer AND integer = NEW Duo "
         f"OF integer AND integer(first: {a}, second: {b})\n"
         f"MUTABLE VALUE VARIABLE value: integer = duo.first + "
         f"duo.second",
         f"IMMUTABLE VALUE VARIABLE duo: Duo OF string AND integer = NEW Duo "
         f"OF string AND integer(first: \"freya\", second: "
         f"{a})\nMUTABLE VALUE VARIABLE value: integer = "
         f"len(duo.first) + duo.second",
         f"IMMUTABLE VALUE VARIABLE duo: Duo OF (ARRAY OF integer) AND "
         f"integer = NEW Duo OF (ARRAY OF integer) AND "
         f"integer(first: ARRAY {a}, {b} END, second: {b})\n"
         f"MUTABLE VALUE VARIABLE value: integer = "
         f"(duo.first AT 0) + duo.second"]))
    kinds.append((
        "FROM std IMPORT typing\n\n"
        "PRIVATE GENERIC FUNCTION pick(IMMUTABLE VALUE value: T, IMMUTABLE VALUE fallback: T) "
        "WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE T:\n"
        "\tRETURN value\nEND FUNCTION pick\n\n",
        [f"MUTABLE VALUE VARIABLE value: integer = pick OF integer"
         f"({a}, {b}) + {b}",
         f"MUTABLE VALUE VARIABLE value: integer = len(pick OF "
         f"string(\"explicit\", \"freya\")) + {a}",
         f"MUTABLE VALUE VARIABLE value: integer = (pick OF (ARRAY "
         f"OF integer)(ARRAY {a} END, ARRAY {b} END) AT 0) "
         f"+ {b}"]))
    kinds.append((
        "FROM std IMPORT typing\n\n"
        "PRIVATE STRUCTURE Meters:\n\tPUBLIC MUTABLE VALUE FIELD amount: "
        "integer\nEND STRUCTURE Meters\n\n"
        "PRIVATE STRUCTURE Centimeters:\n\tPUBLIC MUTABLE VALUE FIELD "
        "amount: integer\nEND STRUCTURE Centimeters\n\n"
        "IMPLEMENT typing::Convert OF Centimeters FOR "
        "Meters:\n\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: Meters) "
        "RETURNS IMMUTABLE VALUE Centimeters:\n\t\tRETURN NEW Centimeters("
        "amount: SELF.amount * 100)\n\tEND FUNCTION convert\n"
        "END IMPLEMENT Meters\n\n",
        [f"IMMUTABLE VALUE VARIABLE converted: Centimeters = NEW Meters("
         f"amount: {a}) AS Centimeters\nMUTABLE VALUE VARIABLE "
         f"value: integer = converted.amount + {b}",
         f"MUTABLE VALUE VARIABLE value: integer = (NEW Meters("
         f"amount: {a}) AS Centimeters).amount",
         f"IMMUTABLE VALUE VARIABLE items: ARRAY OF Meters = ARRAY NEW "
         f"Meters(amount: {a}) END\nMUTABLE VALUE VARIABLE value: "
         f"integer = ((items AT 0) AS Centimeters).amount "
         f"+ {b}"]))
    kinds.append((
        "PRIVATE OVERLOAD FUNCTION render(IMMUTABLE VALUE value: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n\tRETURN value * 2\n"
        "END FUNCTION render\n\n"
        "PRIVATE OVERLOAD FUNCTION render(IMMUTABLE VALUE value: string) "
        "RETURNS IMMUTABLE VALUE integer:\n\tRETURN len(value)\n"
        "END FUNCTION render\n\n",
        [f"MUTABLE VALUE VARIABLE value: integer = render({a}) + {b}",
         f"MUTABLE VALUE VARIABLE value: integer = render"
         f"(\"explicit\") + {a}",
         f"MUTABLE VALUE VARIABLE value: integer = render({a}) + "
         f"render(\"freya\")"]))
    kinds.append((
        "PRIVATE TRAIT Measure:\n\tPUBLIC FUNCTION measure"
        "(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE integer\nEND TRAIT Measure\n\n"
        "PRIVATE STRUCTURE Span:\n\tPUBLIC MUTABLE VALUE FIELD length: "
        "integer\nEND STRUCTURE Span\n\n"
        "IMPLEMENT Measure FOR Span:\n\tPUBLIC FUNCTION "
        "measure(IMMUTABLE VALUE SELF: Span) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.length * 2\n\tEND FUNCTION measure\n"
        "END IMPLEMENT Span\n\n",
        [f"IMMUTABLE VALUE VARIABLE span: Span = NEW Span(length: {a})\n"
         f"MUTABLE VALUE VARIABLE value: integer = span.measure() "
         f"+ {b}",
         f"IMMUTABLE VALUE VARIABLE spans: ARRAY OF Span = ARRAY NEW Span("
         f"length: {a}), NEW Span(length: {b}) END\n"
         f"MUTABLE VALUE VARIABLE value: integer = "
         f"(spans AT 0).measure() + (spans AT 1).measure()",
         f"IMMUTABLE VALUE VARIABLE maybe: Maybe OF Span = Some(NEW Span("
         f"length: {a}))\nMUTABLE VALUE VARIABLE value: integer = "
         f"MATCH maybe {{ CASE Some(IMMUTABLE VALUE inner) THEN "
         f"inner.measure(), CASE None THEN {b} }}"]))
    kinds.append((
        "PRIVATE CLASS Seeded:\n\tPUBLIC MUTABLE VALUE FIELD "
        f"count: integer = {a}\n\tPUBLIC IMMUTABLE VALUE FIELD "
        "parity: integer\n\n\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE "
        "flag: boolean):\n\t\tIF flag:\n\t\t\tBIND 1 TO "
        "SELF.parity\n\t\tELSE:\n\t\t\tBIND 2 TO SELF.parity\n"
        "\t\tEND\n"
        f"\t\tBIND SELF.count + {b} TO SELF.count\n"
        "\tEND CONSTRUCTOR\nEND CLASS Seeded\n\n",
        [f"IMMUTABLE VALUE VARIABLE seeded: Seeded = NEW "
         f"Seeded(TRUE)\nMUTABLE VALUE VARIABLE value: integer = "
         f"seeded.count + seeded.parity",
         f"IMMUTABLE VALUE VARIABLE seeded: Seeded = NEW "
         f"Seeded(FALSE)\nMUTABLE VALUE VARIABLE value: integer = "
         f"seeded.count + seeded.parity",
         f"MUTABLE VALUE VARIABLE value: integer = NEW "
         f"Seeded(TRUE).count + NEW Seeded(FALSE).count"]))
    kinds.append((
        "FROM std IMPORT typing\n\n"
        "PRIVATE GENERIC STRUCTURE Slot WHERE T: "
        "typing::AnyType:\n\tPUBLIC MUTABLE VALUE FIELD items: "
        "ARRAY OF T = ARRAY END\n\tPUBLIC MUTABLE VALUE FIELD "
        f"fill: integer = {b}\n\tPUBLIC MUTABLE VALUE FIELD "
        "value: T\nEND STRUCTURE Slot\n\n"
        "PRIVATE STRUCTURE Offset:\n\tPUBLIC MUTABLE VALUE FIELD "
        f"x: integer = {a}\n\tPUBLIC MUTABLE VALUE FIELD y: "
        "integer\nEND STRUCTURE Offset\n\n",
        [f"IMMUTABLE VALUE VARIABLE slot: Slot OF integer = NEW "
         f"Slot OF integer(value: {a})\nMUTABLE VALUE VARIABLE "
         f"value: integer = len(slot.items) + slot.fill + "
         f"slot.value",
         f"IMMUTABLE VALUE VARIABLE offset: Offset = NEW "
         f"Offset(y: {b})\nMUTABLE VALUE VARIABLE value: integer "
         f"= offset.x + offset.y",
         f"IMMUTABLE VALUE VARIABLE slot: Slot OF string = NEW "
         f"Slot OF string(value: \"freya\")\nMUTABLE VALUE "
         f"VARIABLE value: integer = len(slot.value) + slot.fill"]))
    kinds.append((
        "PRIVATE STRUCTURE Node:\n\tPUBLIC MUTABLE VALUE FIELD "
        "value: integer\n\tPUBLIC MUTABLE REFERENCE FIELD next: "
        "Maybe OF Node = None\nEND STRUCTURE Node\n\n"
        "PRIVATE CLASS Holder:\n\tPUBLIC IMMUTABLE REFERENCE "
        "FIELD held: integer\n\n\tPUBLIC CONSTRUCTOR(IMMUTABLE "
        "REFERENCE held: integer):\n\t\tBIND held TO SELF.held\n"
        "\tEND CONSTRUCTOR\nEND CLASS Holder\n\n",
        [f"IMMUTABLE VALUE VARIABLE node: Node = NEW "
         f"Node(value: {a})\nMUTABLE VALUE VARIABLE value: "
         f"integer = MATCH node.next {{ CASE None THEN {a}, "
         f"CASE Some(IMMUTABLE VALUE inner) THEN inner.value }}",
         f"MUTABLE VALUE VARIABLE first_node: Node = NEW "
         f"Node(value: {a})\nMUTABLE VALUE VARIABLE second_node: "
         f"Node = NEW Node(value: {a})\nBIND Some(NEW "
         f"Node(value: {b})) TO first_node.next\nMUTABLE VALUE "
         f"VARIABLE value: integer = MATCH second_node.next "
         f"{{ CASE None THEN {a} + {b}, CASE Some(IMMUTABLE "
         f"VALUE inner) THEN inner.value }}",
         f"MUTABLE VALUE VARIABLE held: integer = {a}\n"
         f"IMMUTABLE VALUE VARIABLE holder: Holder = NEW "
         f"Holder(held)\nBIND held + {b} TO held\nMUTABLE "
         f"VALUE VARIABLE value: integer = holder.held"]))
    kinds.append((
        "PRIVATE TRAIT Measure:\n\tPUBLIC FUNCTION measure"
        "(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE integer\n"
        "END TRAIT Measure\n\n"
        "PRIVATE TRAIT NamedMeasure: Measure:\n\tPUBLIC FUNCTION "
        "bonus(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE integer\n"
        "END TRAIT NamedMeasure\n\n"
        "PRIVATE STRUCTURE Span:\n\tPUBLIC MUTABLE VALUE FIELD length: "
        "integer\nEND STRUCTURE Span\n\n"
        "IMPLEMENT Measure FOR Span:\n\tPUBLIC FUNCTION "
        "measure(IMMUTABLE VALUE SELF: Span) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.length * 2\n\tEND FUNCTION measure\n"
        "END IMPLEMENT Span\n\n"
        "IMPLEMENT NamedMeasure FOR Span:\n\tPUBLIC FUNCTION "
        "bonus(IMMUTABLE VALUE SELF: Span) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.length\n\tEND FUNCTION bonus\n"
        "END IMPLEMENT Span\n\n",
        [f"IMMUTABLE VALUE VARIABLE shown: SHARED DYNAMIC Measure = "
         f"NEW Span(length: {a}) AS SHARED DYNAMIC Measure\n"
         f"MUTABLE VALUE VARIABLE value: integer = shown.measure() "
         f"+ {b}",
         f"IMMUTABLE VALUE VARIABLE items: ARRAY OF "
         f"(SHARED DYNAMIC Measure) = ARRAY NEW Span(length: {a}) "
         f"AS SHARED DYNAMIC Measure, NEW Span(length: {b}) "
         f"AS SHARED DYNAMIC Measure END\n"
         f"MUTABLE VALUE VARIABLE value: integer = "
         f"(items AT 0).measure() + (items AT 1).measure()",
         f"IMMUTABLE VALUE VARIABLE named: SHARED DYNAMIC "
         f"NamedMeasure = NEW Span(length: {a}) AS SHARED DYNAMIC "
         f"NamedMeasure\n"
         f"IMMUTABLE VALUE VARIABLE shown: SHARED DYNAMIC Measure = "
         f"named AS SHARED DYNAMIC Measure\n"
         f"MUTABLE VALUE VARIABLE value: integer = shown.measure() "
         f"+ named.bonus() + {b}"]))
    prelude, uses = kinds[kind_i]
    body = uses[shape_i % len(uses)]
    # Oracle: recompute from the shape table below.
    oracles = [
        [a + b, b if a == 0 else a, a + b],
        [a + b, a + 3 * b, a + b],
        [a + b, a + b, a],
        [a + b, 5 + a, a + b],
        [a + b, 8 + a, a + b],
        [a * 100 + b, a * 100, a * 100 + b],
        [a * 2 + b, 8 + a, a * 2 + 5],
        [a * 2 + b, a * 2 + b * 2, a * 2],
        [a + b + 1, a + b + 2, 2 * (a + b)],
        [a + b, a + b, 5 + b],
        [a, a + b, a + b],
        [a * 2 + b, a * 2 + b * 2, a * 3 + b],
    ]
    value = oracles[kind_i][shape_i % len(uses)]
    prelude_k, body_k, lines = int_sink(use_i % 12, b)
    source = main_wrap(f"{body}\n{body_k}", prelude + prelude_k)
    return source, "output", "".join(
        line + "\n" for line in lines(value))


# ----------------------------------------------------------------
# Hostile and runtime-error families
# ----------------------------------------------------------------

def hostile_case(axes):
    mutation_i, base_i, value_i = axes
    a = A_POOL[value_i % len(A_POOL)]
    bases = [
        f"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        f"\tMUTABLE VALUE VARIABLE x: integer = {a}\n"
        f"\tBIND x + 1 TO x\n\tprint(x)\nEND FUNCTION main\n",
        f"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        f"\tprint({a} GREATER THAN 0)\nEND FUNCTION main\n",
        f"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        f"\tIMMUTABLE VALUE VARIABLE word: string = \"freya\"\n"
        f"\tprint(len(word))\nEND FUNCTION main\n",
        f"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        f"\tIMMUTABLE VALUE VARIABLE items: ARRAY OF integer = ARRAY {a} END\n"
        f"\tprint(items AT 0)\nEND FUNCTION main\n",
    ]
    # Each mutation names the base it applies to; the base
    # axis selects among the mutations for that base shape
    # by rotating the mutation list, so a mutation is never
    # applied to a base that lacks the pattern it breaks.
    mutations = [
        (0, lambda t: t.replace("BIND x + 1 TO x",
                                f"x = {a}"), "error["),
        (1, lambda t: t.replace("GREATER THAN", "=="),
         "error["),
        (2, lambda t: t.replace('"freya"', '""'),
         "empty string literal"),
        (3, lambda t: t.replace("ARRAY", "[").replace(
            "END", "]", 1), "error["),
        (0, lambda t: t.replace("END FUNCTION main", "END"),
         "bare 'END'"),
        (1, lambda t: t.replace("END FUNCTION main",
                                "END FUNCTION other"),
         "does not close"),
        (2, lambda t: t.replace("PRIVATE FUNCTION",
                                "private function"), "error["),
        (3, lambda t: t.replace("RETURNS IMMUTABLE VALUE void",
                                "RETURNS IMMUTABLE VALUE integer"), "error["),
        (0, lambda t: t.replace("print(",
                                "print(unknown_name + "),
         "error["),
        (1, lambda t: t.replace("GREATER THAN 0",
                                "GREATER THAN \"text\""),
         "error["),
        (2, lambda t: t + "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
         "void:\n\tDO NOTHING\nEND FUNCTION main\n",
         "error["),
        (3, lambda t: t.replace(
            "\tprint", "\tIMMUTABLE VALUE VARIABLE value: integer = "
            "\"text\"\n\tprint"), "error["),
        (0, lambda t: "PRIVATE FUNCTION main() RETURNS "
         "IMMUTABLE VALUE void:\n"
         "\tIMMUTABLE VALUE VARIABLE x: float = 1e309\n"
         "\tprint(x)\nEND FUNCTION main\n",
         "float literal is out of range"),
        (1, lambda t: "PRIVATE FUNCTION main() RETURNS "
         "IMMUTABLE VALUE void:\n"
         "\tprint(1e309f32)\nEND FUNCTION main\n",
         "f32 literal is out of range"),
    ]
    base_index, mutate, needle = mutations[
        (mutation_i + base_i) % len(mutations)]
    source = mutate(bases[base_index])
    return source, "error", needle


def runtime_error_case(axes):
    fault_i, context_i, value_i = axes
    a = A_POOL[value_i % len(A_POOL)]
    faults = [
        (f"IMMUTABLE VALUE VARIABLE items: ARRAY OF integer = ARRAY {a} END\n"
         f"print(items AT 5)", "error["),
        (f"print({a} / 0)", "error["),
        (f"print({a} % 0)", "error["),
        ("IMMUTABLE VALUE VARIABLE maybe: Maybe OF integer = None\n"
         "IMMUTABLE VALUE VARIABLE unwrapped: integer = maybe OTHERWISE "
         "ABSENT\nprint(unwrapped)", "error["),
        ("IMMUTABLE VALUE VARIABLE word: string = \"freya\"\n"
         "print(word AT 99)", "error["),
        (f"IMMUTABLE VALUE VARIABLE table: Map OF string TO integer = Map OF "
         f"string TO integer {{ \"a\": {a} }}\n"
         f"IMMUTABLE VALUE VARIABLE unwrapped: integer = "
         f"table.get(\"missing\") OTHERWISE ABSENT\n"
         f"print(unwrapped)", "error["),
        ("IMMUTABLE VALUE VARIABLE channel: Channel OF integer = NEW Channel "
         "OF integer(capacity: 0)\nchannel.close()\n"
         "IMMUTABLE VALUE VARIABLE received: integer = channel.recv() "
         "OTHERWISE ABSENT\nprint(received)", "error["),
        (f"print((ARRAY {a} END) AT (0 - 1))", "error["),
        ("MUTABLE VALUE VARIABLE items: SHARED ARRAY OF integer = "
         f"ARRAY {a}, {a} + 1 END AS SHARED ARRAY OF integer\n"
         "items.sort(ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE "
         "items (IMMUTABLE VALUE x: integer, IMMUTABLE VALUE y: "
         "integer) RETURNS IMMUTABLE VALUE integer:\n"
         "\titems.push(x)\n"
         "\tRETURN x - y\n"
         "END)",
         "sort comparator mutated"),
        ("MUTABLE VALUE VARIABLE items: ARRAY OF integer = "
         f"ARRAY {a}, {a} + 1 END\n"
         "items.sort(ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE "
         "items (IMMUTABLE VALUE x: integer, IMMUTABLE VALUE y: "
         "integer) RETURNS IMMUTABLE VALUE integer:\n"
         "\tBIND x TO items AT 0\n"
         "\tRETURN x - y\n"
         "END)",
         "sort comparator mutated"),
        ("MUTABLE VALUE VARIABLE items: ARRAY OF integer = "
         f"ARRAY {a} + 2, {a}, {a} + 1 END\n"
         "MUTABLE VALUE VARIABLE outer: ARRAY OF (ARRAY OF "
         "integer) = ARRAY items, items END\n"
         "(outer AT 0).sort(ANONYMOUS FUNCTION CAPTURE MUTABLE "
         "VALUE outer (IMMUTABLE VALUE x: integer, IMMUTABLE "
         "VALUE y: integer) RETURNS IMMUTABLE VALUE integer:\n"
         "\t(outer AT 0).push(x)\n"
         "\tRETURN x - y\n"
         "END)",
         "sort comparator mutated"),
        ("MUTABLE VALUE VARIABLE items: ARRAY OF integer = "
         f"ARRAY {a} + 2, {a}, {a} + 1 END\n"
         "MUTABLE VALUE VARIABLE outer: ARRAY OF (ARRAY OF "
         "integer) = ARRAY items, items END\n"
         "(outer AT 0).sort(ANONYMOUS FUNCTION CAPTURE MUTABLE "
         "VALUE outer (IMMUTABLE VALUE x: integer, IMMUTABLE "
         "VALUE y: integer) RETURNS IMMUTABLE VALUE integer:\n"
         "\touter.reverse()\n"
         "\tRETURN x - y\n"
         "END)",
         "sort comparator mutated"),
        ("MUTABLE VALUE VARIABLE items: ARRAY OF integer = "
         f"ARRAY {a} + 2, {a}, {a} + 1 END\n"
         "MUTABLE VALUE VARIABLE maybe: Maybe OF (ARRAY OF "
         "integer) = Some(items)\n"
         "MATCH maybe:\n"
         "\tCASE Some(MUTABLE REFERENCE ys):\n"
         "\t\tys.sort(ANONYMOUS FUNCTION CAPTURE MUTABLE "
         "VALUE maybe (IMMUTABLE VALUE x: integer, IMMUTABLE "
         "VALUE y: integer) RETURNS IMMUTABLE VALUE integer:\n"
         "\t\t\tBIND None TO maybe\n"
         "\t\t\tRETURN x - y\n"
         "\t\tEND)\n"
         "\tEND\n"
         "\tCASE None:\n"
         "\t\tprint(0)\n"
         "\tEND\n"
         "END",
         "sort comparator mutated"),
    ]
    body, needle = faults[fault_i % len(faults)]
    contexts = [
        body,
        f"IF TRUE:\n\t{body.replace(chr(10), chr(10) + chr(9))}"
        f"\nEND",
        f"FOR IMMUTABLE VALUE i: integer IN 0..1:\n"
        f"\t{body.replace(chr(10), chr(10) + chr(9))}\nEND",
        f"MATCH TRUE:\n\tCASE TRUE THEN print(0)\n"
        f"\tCASE FALSE THEN print(1)\nEND\n{body}",
    ]
    source = main_wrap(contexts[context_i % len(contexts)])
    return source, "error", needle



# ----------------------------------------------------------------
# Sharing: form x container x operation x sink x values.
# The oracle differs by form: a bare alias never observes
# mutation, a SHARED alias always does.
# ----------------------------------------------------------------

def sharing_case(axes):
    op_i, sink_i, container_i, form_i, value_i = axes
    a = A_POOL[value_i % len(A_POOL)]
    b = A_POOL[(value_i // len(A_POOL)) % len(A_POOL)]
    shared = form_i == 1
    prefix = "SHARED " if shared else ""
    # Each operation mutates `items` and reads the alias
    # into the integer `value`.
    if container_i == 0:
        decl = (f"MUTABLE VALUE VARIABLE items: {prefix}ARRAY OF "
                f"integer = ARRAY {a}, {b} END"
                + (f" AS SHARED ARRAY OF integer" if shared else "")
                + f"\nIMMUTABLE VALUE VARIABLE alias: {prefix}"
                f"ARRAY OF integer = items\n")
        ops = [
            (f"items.push({a})\nMUTABLE VALUE VARIABLE value: "
             f"integer = len(alias)", 3 if shared else 2),
            (f"BIND {a} + 1 TO items AT 0\nMUTABLE VALUE "
             f"VARIABLE value: integer = alias AT 0",
             a + 1 if shared else a),
            ("MUTABLE VALUE VARIABLE value: integer = "
             "items.pop().value_or(0) + len(alias)",
             b + (1 if shared else 2)),
            (f"items.insert(0, {a})\nMUTABLE VALUE VARIABLE "
             f"value: integer = len(alias)", 3 if shared else 2),
            ("MUTABLE VALUE VARIABLE value: integer = "
             "items.remove(0).value_or(0) + len(alias)",
             a + (1 if shared else 2)),
            ("items.sort()\nMUTABLE VALUE VARIABLE value: "
             "integer = alias AT 0",
             min(a, b) if shared else a),
            ("items.reverse()\nMUTABLE VALUE VARIABLE value: "
             "integer = alias AT 0", b if shared else a),
            ("items.clear()\nMUTABLE VALUE VARIABLE value: "
             "integer = len(alias)", 0 if shared else 2),
            (f"MUTABLE VALUE VARIABLE value: integer = CHOOSE 1 "
             f"WHEN items EQUAL alias OTHERWISE 0", 1),
            ("MUTABLE VALUE VARIABLE value: integer = "
             "len(items.clone()) + len(alias)", 4),
            ("MUTABLE VALUE VARIABLE value: integer = "
             "len(items.share()) + len(alias)", 4),
            (f"BIND {b} TO items AT 1\nitems.push({a})\n"
             f"MUTABLE VALUE VARIABLE value: integer = "
             f"(alias AT 1) + len(alias)",
             (b + 3) if shared else (b + 2)),
            # A bare copy at another index place mutates
            # freely inside the comparator and keeps its
            # mutation; the SHARED form sorts a clone copy
            # instead, because its index place is an alias.
            ((f"MUTABLE VALUE VARIABLE copy: ARRAY OF integer "
              f"= items.clone()\n"
              f"MUTABLE VALUE VARIABLE done: boolean = FALSE\n"
              f"items.sort(ANONYMOUS FUNCTION CAPTURE MUTABLE "
              f"VALUE copy, MUTABLE VALUE done (IMMUTABLE VALUE "
              f"x: integer, IMMUTABLE VALUE y: integer) RETURNS "
              f"IMMUTABLE VALUE integer:\n"
              f"\tIF NOT done:\n"
              f"\t\tBIND TRUE TO done\n"
              f"\t\tcopy.push({a})\n"
              f"\tEND\n"
              f"\tRETURN x - y\n"
              f"END)\n"
              f"MUTABLE VALUE VARIABLE value: integer = "
              f"len(copy) + (items AT 0)")
             if shared else
             (f"MUTABLE VALUE VARIABLE outer: ARRAY OF (ARRAY "
              f"OF integer) = ARRAY items, items END\n"
              f"MUTABLE VALUE VARIABLE done: boolean = FALSE\n"
              f"items.sort(ANONYMOUS FUNCTION CAPTURE MUTABLE "
              f"VALUE outer, MUTABLE VALUE done (IMMUTABLE VALUE "
              f"x: integer, IMMUTABLE VALUE y: integer) RETURNS "
              f"IMMUTABLE VALUE integer:\n"
              f"\tIF NOT done:\n"
              f"\t\tBIND TRUE TO done\n"
              f"\t\t(outer AT 1).push({a})\n"
              f"\tEND\n"
              f"\tRETURN x - y\n"
              f"END)\n"
              f"MUTABLE VALUE VARIABLE value: integer = "
              f"len(outer AT 1) + (items AT 0)"),
             3 + min(a, b)),
        ]
    elif container_i == 1:
        decl = (f"MUTABLE VALUE VARIABLE items: {prefix}Map OF "
                f"string TO integer = Map OF string TO integer "
                f"{{ \"a\": {a}, \"b\": {b} }}"
                + (f" AS SHARED Map OF string TO integer"
                   if shared else "")
                + f"\nIMMUTABLE VALUE VARIABLE alias: {prefix}"
                f"Map OF string TO integer = items\n")
        ops = [
            (f"items.insert(\"c\", {a})\nMUTABLE VALUE "
             f"VARIABLE value: integer = len(alias)",
             3 if shared else 2),
            (f"items.insert(\"a\", {a} + 1)\nMUTABLE VALUE "
             f"VARIABLE value: integer = "
             f"alias.get(\"a\").value_or(0)",
             a + 1 if shared else a),
            ("items.remove(\"a\")\nMUTABLE VALUE VARIABLE "
             "value: integer = len(alias)", 1 if shared else 2),
            ("items.clear()\nMUTABLE VALUE VARIABLE value: "
             "integer = len(alias)", 0 if shared else 2),
            ("MUTABLE VALUE VARIABLE value: integer = CHOOSE 1 "
             "WHEN items EQUAL alias OTHERWISE 0", 1),
            ("MUTABLE VALUE VARIABLE value: integer = "
             "len(items.clone()) + len(alias)", 4),
            ("MUTABLE VALUE VARIABLE value: integer = "
             "len(items.share()) + len(alias)", 4),
            (f"items.insert(\"c\", {b})\nitems.remove(\"a\")"
             f"\nMUTABLE VALUE VARIABLE value: integer = "
             f"len(alias) + alias.get(\"c\").value_or(0)",
             (2 + b) if shared else 2),
            ("MUTABLE VALUE VARIABLE value: integer = "
             "alias.get(\"b\").value_or(0) + len(alias)", b + 2),
            (f"items.insert(\"b\", {a})\nMUTABLE VALUE "
             f"VARIABLE value: integer = "
             f"alias.get(\"b\").value_or(0)",
             a if shared else b),
            ("MUTABLE VALUE VARIABLE value: integer = "
             "len(alias.keys()) + len(alias.values())", 4),
            ("items.clear()\n"
             f"items.insert(\"z\", {a})\nMUTABLE VALUE "
             f"VARIABLE value: integer = len(alias) + "
             f"alias.get(\"z\").value_or(0)",
             (1 + a) if shared else 2),
            (f"items.insert(\"c\", {a})\n"
             f"items.remove(\"c\")\nMUTABLE VALUE VARIABLE "
             f"value: integer = len(alias)",
             2),
        ]
    else:
        decl = (f"MUTABLE VALUE VARIABLE items: {prefix}Set OF "
                f"integer = Set OF integer {{ {a}, {b} }}"
                + (f" AS SHARED Set OF integer" if shared else "")
                + f"\nIMMUTABLE VALUE VARIABLE alias: {prefix}"
                f"Set OF integer = items\n")
        base = 1 if a == b else 2
        ops = [
            (f"items.add({a} + 100000)\nMUTABLE VALUE VARIABLE "
             f"value: integer = len(alias)",
             base + 1 if shared else base),
            (f"items.remove({a})\nMUTABLE VALUE VARIABLE value: "
             f"integer = len(alias)",
             base - 1 if shared else base),
            ("items.clear()\nMUTABLE VALUE VARIABLE value: "
             "integer = len(alias)", 0 if shared else base),
            ("MUTABLE VALUE VARIABLE value: integer = CHOOSE 1 "
             "WHEN items EQUAL alias OTHERWISE 0", 1),
            ("MUTABLE VALUE VARIABLE value: integer = "
             "len(items.clone()) + len(alias)", 2 * base),
            ("MUTABLE VALUE VARIABLE value: integer = "
             "len(items.share()) + len(alias)", 2 * base),
            (f"MUTABLE VALUE VARIABLE value: integer = CHOOSE 1 "
             f"WHEN {a} IN alias OTHERWISE 0", 1),
            (f"items.add({b} + 200000)\nitems.remove({b})\n"
             f"MUTABLE VALUE VARIABLE value: integer = len(alias)",
             base if shared else base),
            ("MUTABLE VALUE VARIABLE value: integer = "
             "len(alias.elements()) + len(alias)", 2 * base),
            (f"items.remove({a})\nitems.remove({b})\nMUTABLE "
             f"VALUE VARIABLE value: integer = len(alias)",
             0 if shared else base),
            ("items.clear()\n"
             f"items.add({a})\nMUTABLE VALUE VARIABLE value: "
             f"integer = len(alias)", 1 if shared else base),
            (f"MUTABLE VALUE VARIABLE value: integer = "
             f"CHOOSE {a} WHEN {b} IN alias OTHERWISE {b}", a),
            (f"items.add({a} + 300000)\n"
             f"items.remove({a} + 300000)\nMUTABLE VALUE "
             f"VARIABLE value: integer = len(alias)",
             base),
        ]
    body, value = ops[op_i]
    prelude_k, body_k, lines = int_sink(sink_i % 12, b)
    source = main_wrap(f"{decl}{body}\n{body_k}", prelude_k)
    return source, "output", "".join(
        line + "\n" for line in lines(value))




# ----------------------------------------------------------------
# Trait sharing: mode x sink x container x form x values.
# Both bare and SHARED implements are declared; the oracle
# differs by exact form, and a mutable SELF bump is observed
# through the alias only in the SHARED form.
# ----------------------------------------------------------------

def trait_sharing_case(axes):
    mode_i, sink_i, container_i, form_i, value_i = axes
    a = A_POOL[value_i % len(A_POOL)]
    b = A_POOL[(value_i // len(A_POOL)) % len(A_POOL)]
    shared = form_i == 1
    prefix = "SHARED " if shared else ""
    offset = 1000 if shared else 100
    if container_i == 0:
        bare_type = "ARRAY OF integer"
        literal = f"ARRAY {a}, {b} END"
        bump_body = (
            "BIND SELF AT 0 + OFFSET TO SELF AT 0")
        read_alias = "alias AT 0"
        base = a
    elif container_i == 1:
        bare_type = "Map OF string TO integer"
        literal = (f"Map OF string TO integer "
                   f"{{ \"a\": {a}, \"b\": {b} }}")
        bump_body = (
            "SELF.insert(\"a\", SELF.get(\"a\").value_or(0) "
            "+ OFFSET)")
        read_alias = "alias.get(\"a\").value_or(0)"
        base = a
    else:
        bare_type = "Set OF integer"
        literal = f"Set OF integer {{ {a}, {b} }}"
        bump_body = "SELF.add(900000 + OFFSET)"
        read_alias = "len(alias)"
        base = 1 if a == b else 2
    exact_type = prefix + bare_type
    end_name = ("ARRAY" if container_i == 0 else
                "Map" if container_i == 1 else "Set")

    def implement(form_prefix, form_offset):
        form_type = form_prefix + bare_type
        body = bump_body.replace("OFFSET", str(form_offset))
        return (
            f"IMPLEMENT Score FOR {form_type}:\n"
            f"\tPUBLIC FUNCTION score(IMMUTABLE VALUE SELF: "
            f"{form_type}) RETURNS IMMUTABLE VALUE integer:\n"
            f"\t\tRETURN len(SELF) + {form_offset}\n"
            f"\tEND FUNCTION score\n"
            f"\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: "
            f"{form_type}) RETURNS IMMUTABLE VALUE void:\n"
            f"\t\t{body}\n"
            f"\tEND FUNCTION bump\n"
            f"END IMPLEMENT {end_name}\n\n")

    def iterator_implement(form_prefix, form_offset):
        form_type = form_prefix + bare_type
        return (
            f"IMPLEMENT Iterator OF integer FOR {form_type}:\n"
            f"\tPUBLIC FUNCTION next(MUTABLE VALUE SELF: "
            f"{form_type}) RETURNS IMMUTABLE VALUE Maybe OF "
            f"integer:\n"
            f"\t\tIF len(SELF) EQUAL 0:\n"
            f"\t\t\tRETURN None\n"
            f"\t\tEND\n"
            f"\t\tIMMUTABLE VALUE VARIABLE yielded: integer "
            f"= len(SELF) + {form_offset}\n"
            f"\t\tSELF.clear()\n"
            f"\t\tRETURN Some(yielded)\n"
            f"\tEND FUNCTION next\n"
            f"END IMPLEMENT {end_name}\n\n")

    def inherent_implement(form_prefix, form_offset):
        form_type = form_prefix + bare_type
        return (
            f"IMPLEMENT {form_type}:\n"
            f"\tPUBLIC FUNCTION inherent_score(IMMUTABLE "
            f"VALUE SELF: {form_type}) RETURNS IMMUTABLE "
            f"VALUE integer:\n"
            f"\t\tRETURN len(SELF) + {form_offset}\n"
            f"\tEND FUNCTION inherent_score\n"
            f"END IMPLEMENT {end_name}\n\n")

    prelude = (
        "FROM std IMPORT typing\n\n"
        "PRIVATE TRAIT Score:\n"
        "\tPUBLIC FUNCTION score(IMMUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE void\n"
        "\tPUBLIC FUNCTION doubled(IMMUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.score() * 2\n"
        "\tEND FUNCTION doubled\n"
        "END TRAIT Score\n\n"
        + implement("", 100)
        + implement("SHARED ", 1000)
        + "PRIVATE GENERIC FUNCTION describe(IMMUTABLE VALUE "
          "value: T) WHERE T: Score RETURNS IMMUTABLE VALUE "
          "integer:\n"
          "\tRETURN value.score()\n"
          "END FUNCTION describe\n\n"
        + f"GENERIC IMPLEMENT typing::Convert OF integer FOR "
          f"{bare_type}:\n"
          f"\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: "
          f"{bare_type}) RETURNS IMMUTABLE VALUE integer:\n"
          f"\t\tRETURN len(SELF) + 100\n"
          f"\tEND FUNCTION convert\n"
          f"END IMPLEMENT {end_name}\n\n"
        + f"GENERIC IMPLEMENT typing::Convert OF integer FOR "
          f"SHARED {bare_type}:\n"
          f"\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: "
          f"SHARED {bare_type}) RETURNS IMMUTABLE VALUE "
          f"integer:\n"
          f"\t\tRETURN len(SELF) + 1000\n"
          f"\tEND FUNCTION convert\n"
          f"END IMPLEMENT {end_name}\n\n"
        + iterator_implement("", 100)
        + iterator_implement("SHARED ", 1000)
        + inherent_implement("", 100)
        + inherent_implement("SHARED ", 1000))
    # Generic Convert with no parameters is written without
    # GENERIC; the two blocks above use the plain form.
    prelude = prelude.replace("GENERIC IMPLEMENT typing::Convert",
                              "IMPLEMENT typing::Convert")
    decl = (
        f"MUTABLE VALUE VARIABLE items: {exact_type} = "
        f"{literal}"
        + (f" AS {exact_type}" if shared else "")
        + f"\nIMMUTABLE VALUE VARIABLE alias: {exact_type} = "
          f"items\n")
    length = (1 if a == b else 2) if container_i == 2 else 2
    if mode_i == 0:
        body = "MUTABLE VALUE VARIABLE value: integer = items.score()"
        value = length + offset
    elif mode_i == 1:
        body = (f"MUTABLE VALUE VARIABLE value: integer = "
                f"describe OF ({exact_type})(items)")
        value = length + offset
    elif mode_i == 2:
        body = (f"IMMUTABLE VALUE VARIABLE dyn: SHARED DYNAMIC "
                f"Score = items AS SHARED DYNAMIC Score\n"
                f"MUTABLE VALUE VARIABLE value: integer = "
                f"dyn.score()")
        value = length + offset
    elif mode_i == 3:
        body = (f"items.bump()\n"
                f"MUTABLE VALUE VARIABLE value: integer = "
                f"{read_alias}")
        if container_i == 2:
            value = base + 1 if shared else base
        else:
            value = base + offset if shared else base
    elif mode_i == 4:
        body = ("MUTABLE VALUE VARIABLE value: integer = "
                "items.doubled()")
        value = (length + offset) * 2
    elif mode_i == 5:
        body = ("MUTABLE VALUE VARIABLE value: integer = "
                "items AS integer")
        value = length + offset
    elif mode_i == 6:
        # FOR dispatches the exact-form Iterator implement:
        # one yielded length-plus-offset value, then None.
        body = ("MUTABLE VALUE VARIABLE value: integer = 0\n"
                "FOR IMMUTABLE VALUE yielded: integer IN "
                "items:\n"
                "\tBIND value + yielded TO value\n"
                "  END")
        value = length + offset
    elif mode_i == 7:
        # Adapters dispatch the exact-form Iterator
        # implement: one yielded length-plus-offset value,
        # mapped up by one.
        body = ("MUTABLE VALUE VARIABLE value: integer = "
                "items.map(ANONYMOUS FUNCTION (IMMUTABLE "
                "VALUE yielded: integer) RETURNS IMMUTABLE "
                "VALUE integer THEN yielded + 1).sum()")
        value = length + offset + 1
    else:
        # Inherent container implements dispatch by exact
        # form.
        body = ("MUTABLE VALUE VARIABLE value: integer = "
                "items.inherent_score()")
        value = length + offset
    prelude_k, body_k, lines = int_sink(sink_i % 12, b)
    source = main_wrap(f"{decl}{body}\n{body_k}",
                       prelude + prelude_k)
    return source, "output", "".join(
        line + "\n" for line in lines(value))


# ----------------------------------------------------------------
# Family table and id addressing
# ----------------------------------------------------------------

# (name, axis sizes, builder). The last axis is always the
# boundary value set.
FAMILIES = [
    ("integer", [32, 16, 12, 8, len(A_POOL) ** 2],
     integer_case),
    ("string", [12, 12, 8, 8, len(WORDS) ** 2], string_case),
    ("boolean", [12, 10, 8, len(A_POOL) ** 2], boolean_case),
    ("float", [10, 10, 8, len(A_POOL) ** 2], float_case),
    ("container", [4, 12, 12, len(A_POOL) ** 2],
     container_case),
    ("sharing", [13, 12, 3, 2, len(A_POOL) ** 2],
     sharing_case),
    ("trait-sharing", [9, 12, 3, 2, len(A_POOL) ** 2],
     trait_sharing_case),
    ("declaration", [12, 3, 12, len(A_POOL) ** 2],
     declaration_case),
    ("hostile", [14, 4, len(A_POOL) ** 2], hostile_case),
    ("runtime-error", [13, 4, len(A_POOL) ** 2],
     runtime_error_case),
]


def family_space(axis_sizes):
    space = 1
    for size in axis_sizes:
        space *= size
    return space


def total_space():
    return sum(family_space(sizes)
               for _, sizes, _ in FAMILIES)


def structural_templates():
    """Distinct structures: axis combinations without the
    boundary value axis."""
    return sum(family_space(sizes[:-1])
               for _, sizes, _ in FAMILIES)


def permute_step(space):
    step = 2654435761 % space
    while math.gcd(step, space) != 1:
        step += 2
    return step


def permute(index, space):
    """Multiplicative permutation inside one family so a
    contiguous id shard spreads over every axis."""
    return (index * permute_step(space) + SEED % space) % space


def unpermute(permuted, space):
    """Inverse of permute: the local id whose permuted
    decomposition is the given mixed-radix index."""
    inverse = pow(permute_step(space), -1, space)
    return ((permuted - SEED % space) * inverse) % space


def decompose(index, axis_sizes):
    axes = []
    for size in reversed(axis_sizes):
        axes.append(index % size)
        index //= size
    return list(reversed(axes))


def compose(axes, axis_sizes):
    """Inverse of decompose."""
    index = 0
    for axis, size in zip(axes, axis_sizes):
        index = index * size + axis
    return index


def covering_core(axis_sizes):
    """Structural axis tuples covering every pair and every
    triple of axis values, deterministically.

    Families with at most three structural axes enumerate
    the full cross product. A four-axis family enumerates
    its first three axes and sets the fourth to the sum of
    the first three modulo its size: fixing any two of the
    first three axes, the remaining one ranges over at
    least as many values as the fourth axis has, so the
    sum reaches every fourth-axis value, which covers the
    three triples that include the fourth axis; the fourth
    triple is the enumeration itself. That argument needs
    each of the first three axes to be at least as large
    as the fourth, which is checked, not assumed: if the
    axes change shape, this raises instead of silently
    losing triple coverage.
    """
    structural = axis_sizes[:-1]
    if len(structural) <= 3:
        rows = [()]
        for size in structural:
            rows = [row + (value,) for row in rows
                    for value in range(size)]
        return rows
    if len(structural) != 4 or any(
            size < structural[3] for size in structural[:3]):
        raise ValueError(
            "covering core needs four structural axes with "
            f"the fourth no larger than the rest: {structural}")
    return [(first, second, third,
             (first + second + third) % structural[3])
            for first in range(structural[0])
            for second in range(structural[1])
            for third in range(structural[2])]


def shard_indices(name, count):
    """Local ids of one family's share of the stratified
    shard: the covering core first, so every pair and
    triple of structural axis values interacts whenever
    the share reaches the core size, then the permuted
    id range from zero, skipping ids the core already
    used. The boundary value axis of a core case is the
    permuted core position, so core cases do not all draw
    the same boundary values. Deterministic in the seed.
    """
    sizes = next(s for n, s, _ in FAMILIES if n == name)
    space = family_space(sizes)
    count = min(count, space)
    indices = []
    seen = set()
    for position, row in enumerate(covering_core(sizes)):
        if len(indices) >= count:
            return indices
        axes = row + (permute(position, sizes[-1]),)
        index = unpermute(compose(axes, sizes), space)
        indices.append(index)
        seen.add(index)
    candidate = 0
    while len(indices) < count:
        if candidate not in seen:
            indices.append(candidate)
        candidate += 1
    return indices


def case_axes(global_index):
    """Return (family name, axes) for one global case id."""
    remaining = global_index % total_space()
    for name, sizes, _ in FAMILIES:
        space = family_space(sizes)
        if remaining < space:
            return name, decompose(permute(remaining, space),
                                   sizes)
        remaining -= space
    raise AssertionError("unreachable")


def generate(global_index):
    """Return (case id, source, kind, expected)."""
    name, axes = case_axes(global_index)
    builder = next(b for n, _, b in FAMILIES if n == name)
    source, kind, expected = builder(axes)
    return f"{name}-{global_index}", source, kind, expected


def coverage(count):
    """Exact pair/triple axis coverage of the stratified
    shard run_corpus.py runs for `count`: count split evenly
    across families, each family's share selected by
    shard_indices (covering core first)."""
    report = {}
    seen = {name: [] for name, _, _ in FAMILIES}
    per = count // len(FAMILIES)
    offset = 0
    for name, sizes, _ in FAMILIES:
        for index in shard_indices(name, per):
            _, axes = case_axes(offset + index)
            seen[name].append(axes)
        offset += family_space(sizes)
    for name, sizes, _ in FAMILIES:
        rows = seen[name]
        pairs = {}
        triples = {}
        for i in range(len(sizes) - 1):
            for j in range(i + 1, len(sizes) - 1):
                covered = {(row[i], row[j]) for row in rows}
                pairs[f"{i}x{j}"] = (
                    len(covered), sizes[i] * sizes[j])
        for i in range(len(sizes) - 1):
            for j in range(i + 1, len(sizes) - 1):
                for k in range(j + 1, len(sizes) - 1):
                    covered = {(row[i], row[j], row[k])
                               for row in rows}
                    triples[f"{i}x{j}x{k}"] = (
                        len(covered),
                        sizes[i] * sizes[j] * sizes[k])
        report[name] = {
            "cases": len(rows),
            "structures": len({tuple(row[:-1])
                               for row in rows}),
            "pairs": pairs,
            "triples": triples,
        }
    return report


# ----------------------------------------------------------------
# Special families: run through the shipped binary, not the
# in-process runner, because they exercise process-level
# behavior (event loop, dynamic loading, package install).
# ----------------------------------------------------------------

def asynchronous_cases():
    cases = []
    for index, value in enumerate([0, 1, 7, 42, -5, 1000]):
        cases.append((
            f"asynchronous-sleep-spawn-task-{index}",
            "FROM std IMPORT asynchronous\n"
            "FROM std::asynchronous IMPORT spawn_task, "
            "block_on_task\n\n"
            "PRIVATE ASYNCHRONOUS FUNCTION fetch(IMMUTABLE VALUE x: integer) "
            "RETURNS IMMUTABLE VALUE Future OF integer:\n"
            "\tAWAIT asynchronous::sleep(1)\n"
            "\tRETURN x * 2\nEND FUNCTION fetch\n\n"
            "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE "
            "Future OF integer:\n"
            f"\tIMMUTABLE VALUE VARIABLE task: Task OF integer = spawn_task(fetch("
            f"{value}))\n"
            "\tIMMUTABLE VALUE VARIABLE direct: integer = AWAIT fetch(21)\n"
            "\tRETURN direct + AWAIT task\nEND FUNCTION run\n\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(block_on_task(run()))\nEND FUNCTION main\n",
            f"{42 + value * 2}\n"))
        cases.append((
            f"asynchronous-channel-{index}",
            "FROM std IMPORT asynchronous\n"
            "FROM std::asynchronous IMPORT spawn_task, "
            "block_on_task\n\n"
            "PRIVATE ASYNCHRONOUS FUNCTION produce(IMMUTABLE VALUE channel: "
            "Channel OF integer, IMMUTABLE VALUE value: integer) RETURNS IMMUTABLE VALUE "
            "Future OF void:\n"
            "\tAWAIT asynchronous::sleep(1)\n"
            "\tchannel.send(value)\n"
            "\tRETURN\nEND FUNCTION produce\n\n"
            "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE "
            "Future OF integer:\n"
            "\tIMMUTABLE VALUE VARIABLE channel: Channel OF integer = NEW "
            "Channel OF integer(capacity: 1)\n"
            f"\tIMMUTABLE VALUE VARIABLE task: Task OF void = spawn_task(produce("
            f"channel, {value}))\n"
            "\tIMMUTABLE VALUE VARIABLE received: integer = MATCH AWAIT "
            "asynchronous::recv OF integer(channel) { CASE Some(IMMUTABLE VALUE inner) "
            "THEN inner, CASE None THEN -1 }\n"
            "\tAWAIT task\n"
            "\tRETURN received\nEND FUNCTION run\n\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(block_on_task(run()))\nEND FUNCTION main\n",
            f"{value}\n"))
    for index, value in enumerate([3, 10, 25]):
        cases.append((
            f"asynchronous-task-group-{index}",
            "FROM std IMPORT asynchronous\n"
            "FROM std::asynchronous IMPORT block_on_task, "
            "TaskGroup\n\n"
            "PRIVATE ASYNCHRONOUS FUNCTION work(IMMUTABLE VALUE x: integer) "
            "RETURNS IMMUTABLE VALUE Future OF integer:\n"
            "\tAWAIT asynchronous::sleep(1)\n"
            "\tRETURN x + 1\nEND FUNCTION work\n\n"
            "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE "
            "Future OF integer:\n"
            "\tMUTABLE VALUE VARIABLE group: TaskGroup = NEW TaskGroup()\n"
            f"\tIMMUTABLE VALUE VARIABLE a: Task OF integer = group.spawn(work({value}))\n"
            "\tIMMUTABLE VALUE VARIABLE b: Task OF integer = group.spawn(work(20))\n"
            "\tIMMUTABLE VALUE VARIABLE total: integer = AWAIT a\n"
            "\tAWAIT group.join()\n"
            "\tRETURN total + AWAIT b\nEND FUNCTION run\n\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(block_on_task(run()))\nEND FUNCTION main\n",
            f"{value + 22}\n"))
        cases.append((
            f"asynchronous-detach-task-{index}",
            "FROM std IMPORT asynchronous\n"
            "FROM std::asynchronous IMPORT spawn_task, "
            "block_on_task, detach_task\n\n"
            "PRIVATE ASYNCHRONOUS FUNCTION slow() RETURNS IMMUTABLE VALUE "
            "Future OF void:\n"
            "\tDEFER print(\"detached cleanup\")\n"
            "\tAWAIT asynchronous::sleep(60000)\nEND FUNCTION slow\n\n"
            "PRIVATE ASYNCHRONOUS FUNCTION quick() RETURNS IMMUTABLE VALUE "
            "Future OF integer:\n"
            "\tAWAIT asynchronous::sleep(1)\n"
            f"\tRETURN {value}\nEND FUNCTION quick\n\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tIMMUTABLE VALUE VARIABLE task: Task OF void = spawn_task(slow())\n"
            "\tdetach_task(task)\n"
            "\tprint(block_on_task(quick()))\nEND FUNCTION main\n",
            f"detached cleanup\n{value}\n"))
    cases.append((
        "asynchronous-tcp-loopback",
        "FROM std IMPORT tcp\n"
        "FROM std::asynchronous IMPORT spawn_task, "
        "block_on_task\n\n"
        "PRIVATE ASYNCHRONOUS FUNCTION echo_server(IMMUTABLE VALUE listener: "
        "tcp::TcpListener) RETURNS IMMUTABLE VALUE Future OF (Result OF void "
        "AND string):\n"
        "\tIMMUTABLE VALUE VARIABLE stream: tcp::TcpStream = AWAIT listener."
        "accept_asynchronous() OTHERWISE ERROR\n"
        "\tIMMUTABLE VALUE VARIABLE text: string = AWAIT stream."
        "read_asynchronous(64) OTHERWISE ERROR\n"
        "\tIMMUTABLE VALUE VARIABLE sent: integer = AWAIT stream."
        "write_asynchronous(text + \"!\") OTHERWISE ERROR\n"
        "\tprint(sent)\n"
        "\tstream.close()\n"
        "\tRETURN Success()\nEND FUNCTION echo_server\n\n"
        "PRIVATE ASYNCHRONOUS FUNCTION client(IMMUTABLE VALUE port: integer) "
        "RETURNS IMMUTABLE VALUE Future OF (Result OF string AND string):\n"
        "\tIMMUTABLE VALUE VARIABLE stream: tcp::TcpStream = AWAIT tcp::"
        "TcpStream::connect_asynchronous(\"127.0.0.1\", port) "
        "OTHERWISE ERROR\n"
        "\tIMMUTABLE VALUE VARIABLE sent: integer = AWAIT stream."
        "write_asynchronous(\"ping\") OTHERWISE ERROR\n"
        "\tprint(sent)\n"
        "\tIMMUTABLE VALUE VARIABLE reply: string = AWAIT stream."
        "read_asynchronous(64) OTHERWISE ERROR\n"
        "\tstream.close()\n"
        "\tRETURN Success(reply)\nEND FUNCTION client\n\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future "
        "OF (Result OF string AND string):\n"
        "\tIMMUTABLE VALUE VARIABLE listener: tcp::TcpListener = tcp::"
        "TcpListener::bind(0) OTHERWISE ERROR\n"
        "\tIMMUTABLE VALUE VARIABLE port: integer = listener.local_port() "
        "OTHERWISE ERROR\n"
        "\tIMMUTABLE VALUE VARIABLE server: Task OF (Result OF void AND "
        "string) = spawn_task(echo_server(listener))\n"
        "\tIMMUTABLE VALUE VARIABLE reply: string = AWAIT client(port) "
        "OTHERWISE ERROR\n"
        "\tIMMUTABLE VALUE VARIABLE served: Result OF void AND string = AWAIT "
        "server\n"
        "\tprint(served.is_success())\n"
        "\tlistener.close()\n"
        "\tRETURN Success(reply)\nEND FUNCTION run\n\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(block_on_task(run()).value_or(\"failed\"))\n"
        "END FUNCTION main\n",
        "4\n5\ntrue\nping!\n"))
    for index, value in enumerate([5, 17]):
        cases.append((
            f"asynchronous-task-ownership-places-{index}",
            "FROM std IMPORT asynchronous\n"
            "FROM std::asynchronous IMPORT spawn_task, "
            "block_on_task, detach_task, TaskGroup\n\n"
            "PRIVATE ASYNCHRONOUS FUNCTION work(IMMUTABLE VALUE x: integer) "
            "RETURNS IMMUTABLE VALUE Future OF integer:\n"
            "\tAWAIT asynchronous::sleep(1)\n"
            "\tRETURN x + 1\nEND FUNCTION work\n\n"
            "PRIVATE STRUCTURE Holder:\n"
            "\tPUBLIC MUTABLE VALUE FIELD task: Task OF integer\n"
            "\tPUBLIC MUTABLE VALUE FIELD group: TaskGroup\n"
            "END STRUCTURE Holder\n\n"
            "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE "
            "Future OF integer:\n"
            "\tMUTABLE VALUE VARIABLE tasks: ARRAY OF (Task OF integer) = "
            "ARRAY END\n"
            f"\ttasks.push(spawn_task(work({value})))\n"
            "\ttasks.push(spawn_task(work(20)))\n"
            "\tMUTABLE VALUE VARIABLE holder: Holder = NEW Holder(task: "
            "spawn_task(work(30)), group: NEW TaskGroup())\n"
            "\tIMMUTABLE REFERENCE VARIABLE alias: Task OF integer = "
            "holder.task\n"
            "\tMUTABLE VALUE VARIABLE total: integer = AWAIT alias\n"
            "\tFOR IMMUTABLE VALUE task: Task OF integer IN tasks:\n"
            "\t\tBIND total + AWAIT task TO total\n\tEND\n"
            "\tIMMUTABLE VALUE VARIABLE grouped: Task OF integer = "
            "holder.group.spawn(work(40))\n"
            "\tDEFER AWAIT holder.group.join()\n"
            "\tMUTABLE VALUE VARIABLE groups: ARRAY OF TaskGroup = "
            "ARRAY NEW TaskGroup() END\n"
            "\tIMMUTABLE VALUE VARIABLE element: Task OF integer = "
            "(groups AT 0).spawn(work(60))\n"
            "\tAWAIT (groups AT 0).join()\n"
            "\tBIND total + AWAIT element TO total\n"
            "\tIMMUTABLE VALUE VARIABLE deferred: Task OF integer = "
            "spawn_task(work(50))\n"
            "\tDEFER print(AWAIT deferred)\n"
            "\tRETURN total + AWAIT grouped\nEND FUNCTION run\n\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(block_on_task(run()))\nEND FUNCTION main\n",
            f"51\n{value + 155}\n"))
    return cases


def iterator_place_cases():
    """FOR over an iterator stored in a place advances the
    place: field, array element, map entry, tuple element,
    and nested paths resume after BREAK and write back
    copy-on-write, a SHARED container iterator drains
    through its alias, and adapter and dynamic places
    advance through their shared cursor."""
    cases = []
    prelude = (
        "PRIVATE STRUCTURE Counter:\n"
        "\tPUBLIC MUTABLE VALUE FIELD current: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD limit: integer\n"
        "END STRUCTURE Counter\n\n"
        "IMPLEMENT Iterator OF integer FOR Counter:\n"
        "\tPUBLIC FUNCTION next(MUTABLE VALUE SELF: Counter) "
        "RETURNS IMMUTABLE VALUE Maybe OF integer:\n"
        "\t\tIF SELF.current GREATER THAN OR EQUAL SELF.limit:\n"
        "\t\t\tRETURN None\n\t\tEND\n"
        "\t\tIMMUTABLE VALUE VARIABLE value: integer = "
        "SELF.current\n"
        "\t\tBIND SELF.current + 1 TO SELF.current\n"
        "\t\tRETURN Some(value)\n"
        "\tEND FUNCTION next\n"
        "END IMPLEMENT Counter\n\n"
        "PRIVATE STRUCTURE Inner:\n"
        "\tPUBLIC MUTABLE VALUE FIELD counter: Counter\n"
        "END STRUCTURE Inner\n\n"
        "PRIVATE STRUCTURE Holder:\n"
        "\tPUBLIC MUTABLE VALUE FIELD counter: Counter\n"
        "\tPUBLIC MUTABLE VALUE FIELD counters: ARRAY OF "
        "Counter\n"
        "\tPUBLIC MUTABLE VALUE FIELD by_name: Map OF string "
        "TO Counter\n"
        "\tPUBLIC MUTABLE VALUE FIELD inner: Inner\n"
        "\tPUBLIC MUTABLE VALUE FIELD cursor: Iterator OF "
        "integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD dyn: SHARED DYNAMIC "
        "Iterator OF integer\n"
        "END STRUCTURE Holder\n\n")
    for index, value in enumerate([0, 5, 40]):
        cases.append((
            f"iterator-place-{index}",
            prelude
            + "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            f"\tMUTABLE VALUE VARIABLE holder: Holder = NEW "
            f"Holder(counter: NEW Counter(current: {value}, "
            f"limit: {value + 3}), counters: ARRAY NEW "
            f"Counter(current: {value + 10}, limit: "
            f"{value + 12}) END, by_name: Map OF string TO "
            f"Counter {{ \"a\": NEW Counter(current: "
            f"{value + 20}, limit: {value + 22}) }}, inner: "
            f"NEW Inner(counter: NEW Counter(current: "
            f"{value + 30}, limit: {value + 32})), cursor: "
            f"ARRAY {value + 1}, {value + 2} END.map(ANONYMOUS "
            "FUNCTION (IMMUTABLE VALUE x: integer) RETURNS "
            "IMMUTABLE VALUE integer THEN x), dyn: NEW "
            f"Counter(current: {value + 40}, limit: "
            f"{value + 42}) AS SHARED DYNAMIC Iterator OF "
            "integer)\n"
            "\tIMMUTABLE VALUE VARIABLE alias: Holder = "
            "holder\n"
            "\tFOR IMMUTABLE VALUE n: integer IN "
            "holder.counter:\n\t\tprint(n)\n\t\tBREAK\n"
            "\tEND\n"
            "\tFOR IMMUTABLE VALUE n: integer IN "
            "holder.counter:\n\t\tprint(n)\n\tEND\n"
            "\tprint(holder.counter.current)\n"
            "\tprint(alias.counter.current)\n"
            "\tFOR IMMUTABLE VALUE n: integer IN "
            "holder.counters AT 0:\n\t\tprint(n)\n\tEND\n"
            "\tprint((holder.counters AT 0).current)\n"
            "\tFOR IMMUTABLE VALUE n: integer IN "
            "holder.by_name AT \"a\":\n\t\tprint(n)\n"
            "\tEND\n"
            "\tprint((holder.by_name AT \"a\").current)\n"
            "\tFOR IMMUTABLE VALUE n: integer IN "
            "holder.inner.counter:\n\t\tprint(n)\n\tEND\n"
            "\tprint(holder.inner.counter.current)\n"
            "\tMUTABLE VALUE VARIABLE pair: (Counter, "
            f"integer) = (NEW Counter(current: {value + 50}, "
            f"limit: {value + 52}), 0)\n"
            "\tFOR IMMUTABLE VALUE n: integer IN pair.0:\n"
            "\t\tprint(n)\n\tEND\n"
            "\tprint(pair.0.current)\n"
            "\tFOR IMMUTABLE VALUE n: integer IN "
            "holder.cursor:\n\t\tprint(n)\n\t\tBREAK\n"
            "\tEND\n"
            "\tFOR IMMUTABLE VALUE n: integer IN "
            "holder.cursor:\n\t\tprint(n)\n\tEND\n"
            "\tFOR IMMUTABLE VALUE n: integer IN holder.dyn:\n"
            "\t\tprint(n)\n\t\tBREAK\n\tEND\n"
            "\tFOR IMMUTABLE VALUE n: integer IN holder.dyn:\n"
            "\t\tprint(n)\n\tEND\n"
            "END FUNCTION main\n",
            "".join(f"{n}\n" for n in [
                value, value + 1, value + 2, value + 3, value,
                value + 10, value + 11, value + 12,
                value + 20, value + 21, value + 22,
                value + 30, value + 31, value + 32,
                value + 50, value + 51, value + 52,
                value + 1, value + 2,
                value + 40, value + 41])))
        cases.append((
            f"iterator-place-container-{index}",
            "IMPLEMENT Iterator OF string FOR ARRAY OF "
            "integer:\n"
            "\tPUBLIC FUNCTION next(MUTABLE VALUE SELF: ARRAY "
            "OF integer) RETURNS IMMUTABLE VALUE Maybe OF "
            "string:\n"
            "\t\tMATCH SELF.pop():\n"
            "\t\t\tCASE Some(IMMUTABLE VALUE value):\n"
            "\t\t\t\tRETURN Some(\"bare\")\n"
            "\t\t\tEND\n"
            "\t\t\tCASE None:\n"
            "\t\t\t\tRETURN None\n"
            "\t\t\tEND\n"
            "\t\tEND\n"
            "\tEND FUNCTION next\n"
            "END IMPLEMENT ARRAY\n\n"
            "IMPLEMENT Iterator OF string FOR SHARED ARRAY OF "
            "integer:\n"
            "\tPUBLIC FUNCTION next(MUTABLE VALUE SELF: SHARED "
            "ARRAY OF integer) RETURNS IMMUTABLE VALUE Maybe "
            "OF string:\n"
            "\t\tMATCH SELF.pop():\n"
            "\t\t\tCASE Some(IMMUTABLE VALUE value):\n"
            "\t\t\t\tRETURN Some(\"shared\")\n"
            "\t\t\tEND\n"
            "\t\t\tCASE None:\n"
            "\t\t\t\tRETURN None\n"
            "\t\t\tEND\n"
            "\t\tEND\n"
            "\tEND FUNCTION next\n"
            "END IMPLEMENT ARRAY\n\n"
            "PRIVATE STRUCTURE Bags:\n"
            "\tPUBLIC MUTABLE VALUE FIELD bare: ARRAY OF "
            "integer\n"
            "\tPUBLIC MUTABLE VALUE FIELD shared: SHARED "
            "ARRAY OF integer\n"
            "END STRUCTURE Bags\n\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            f"\tMUTABLE VALUE VARIABLE bags: Bags = NEW "
            f"Bags(bare: ARRAY {value}, {value + 1} END, "
            f"shared: ARRAY {value}, {value + 1} END AS "
            "SHARED ARRAY OF integer)\n"
            "\tIMMUTABLE VALUE VARIABLE bare_alias: ARRAY OF "
            "integer = bags.bare\n"
            "\tIMMUTABLE VALUE VARIABLE shared_alias: SHARED "
            "ARRAY OF integer = bags.shared\n"
            "\tFOR IMMUTABLE VALUE s: string IN bags.bare:\n"
            "\t\tprint(s)\n\t\tBREAK\n\tEND\n"
            "\tprint(len(bags.bare))\n"
            "\tprint(len(bare_alias))\n"
            "\tFOR IMMUTABLE VALUE s: string IN bags.shared:\n"
            "\t\tprint(s)\n\t\tBREAK\n\tEND\n"
            "\tprint(len(shared_alias))\n"
            "END FUNCTION main\n",
            "bare\n1\n2\nshared\n1\n"))
    return cases


def ffi_cases():
    return [
        ("ffi-labs-strlen",
         "PRIVATE UNSAFE FOREIGN FUNCTION labs(IMMUTABLE VALUE x: i32) "
         "RETURNS IMMUTABLE VALUE i32 FROM LIBRARY \"c\" SYMBOL \"labs\"\n"
         "PRIVATE UNSAFE FOREIGN FUNCTION c_strlen(IMMUTABLE VALUE s: string) "
         "RETURNS IMMUTABLE VALUE u32 FROM LIBRARY \"c\" SYMBOL \"strlen\"\n\n"
         "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
         "\tprint(UNSAFE labs(-42 AS i32))\n"
         "\tprint(UNSAFE c_strlen(\"explicit\"))\n"
         "END FUNCTION main\n",
         "42\n8\n"),
        ("ffi-sqrt",
         "PRIVATE UNSAFE FOREIGN FUNCTION c_sqrt(IMMUTABLE VALUE x: float) "
         "RETURNS IMMUTABLE VALUE float FROM LIBRARY \"m\" SYMBOL \"sqrt\"\n\n"
         "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
         "\tprint(UNSAFE c_sqrt(16.0))\n"
         "\tprint(UNSAFE c_sqrt(2.0) GREATER THAN 1.4)\n"
         "END FUNCTION main\n",
         "4\ntrue\n"),
        ("ffi-qsort-callback",
         "FROM std IMPORT ffi\n\n"
         "PRIVATE UNSAFE FOREIGN FUNCTION c_qsort(IMMUTABLE VALUE base: "
         "pointer, IMMUTABLE VALUE count: u32, IMMUTABLE VALUE size: u32, IMMUTABLE VALUE compare: Function"
         "(IMMUTABLE VALUE pointer, IMMUTABLE VALUE pointer) RETURNS IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE void "
         "FROM LIBRARY \"c\" SYMBOL \"qsort\"\n\n"
         "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
         "\tIMMUTABLE VALUE VARIABLE p: pointer = UNSAFE ffi::alloc(40)\n"
         "\tMUTABLE VALUE VARIABLE values: ARRAY OF integer = "
         "ARRAY 5, 2, 9, 1, 7 END\n"
         "\tFOR IMMUTABLE VALUE i: integer IN 0..5:\n"
         "\t\tUNSAFE ffi::write_integer(UNSAFE ffi::"
         "pointer_add(p, i * 8), values AT i)\n\tEND\n"
         "\tUNSAFE c_qsort(p, 5 AS u32, 8 AS u32, ANONYMOUS "
         "FUNCTION (IMMUTABLE VALUE a: pointer, IMMUTABLE VALUE b: pointer) RETURNS IMMUTABLE VALUE integer:\n"
         "\t\tIMMUTABLE VALUE VARIABLE x: integer = UNSAFE ffi::read_integer(a)\n"
         "\t\tIMMUTABLE VALUE VARIABLE y: integer = UNSAFE ffi::read_integer(b)\n"
         "\t\tIF x LESS THAN y:\n\t\t\tRETURN -1\n\t\tEND\n"
         "\t\tIF x GREATER THAN y:\n\t\t\tRETURN 1\n\t\tEND\n"
         "\t\tRETURN 0\n\tEND)\n"
         "\tFOR IMMUTABLE VALUE i: integer IN 0..5:\n"
         "\t\tprint(UNSAFE ffi::read_integer(UNSAFE ffi::"
         "pointer_add(p, i * 8)))\n\tEND\n"
         "\tUNSAFE ffi::free(p)\nEND FUNCTION main\n",
         "1\n2\n5\n7\n9\n"),
    ]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--space", action="store_true",
                        help="print the case space")
    parser.add_argument("--case", type=int,
                        help="print one case by global id")
    parser.add_argument("--coverage", type=int,
                        help="axis coverage of the first N ids")
    args = parser.parse_args()
    if args.space:
        for name, sizes, _ in FAMILIES:
            print(f"{name}: axes {sizes} = "
                  f"{family_space(sizes)} cases, "
                  f"{family_space(sizes[:-1])} structures")
        print(f"total: {total_space()} cases, "
              f"{structural_templates()} distinct structures")
        return 0
    if args.case is not None:
        case_id, source, kind, expected = generate(args.case)
        print(f"{case_id} expect-{kind}: {expected!r}",
              file=sys.stderr)
        print(source, end="")
        return 0
    if args.coverage:
        for name, info in coverage(args.coverage).items():
            pairs = info["pairs"]
            triples = info["triples"]
            pair_text = ", ".join(
                f"{key} {hit}/{total}"
                for key, (hit, total) in pairs.items())
            triple_text = ", ".join(
                f"{key} {hit}/{total}"
                for key, (hit, total) in triples.items())
            print(f"{name}: {info['cases']} cases, "
                  f"{info['structures']} structures")
            print(f"  pairs: {pair_text}")
            print(f"  triples: {triple_text}")
        return 0
    parser.print_help()
    return 2


if __name__ == "__main__":
    sys.exit(main())
