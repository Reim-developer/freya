#!/usr/bin/env python3
"""Generate the Freya end-to-end corpus deterministically.

Every program is built from a structured template with a
typed parameter set drawn from a fixed seed; the expected
outcome is computed beside the template, never copied from
a run. Regenerate with:

    python3 tests/corpus/generate_corpus.py

The first line of each program states its expected outcome
for tests/corpus/run_corpus.py:

    // expect-output: <stdout with \\n escapes>
    // expect-error: <stderr substring>
"""

import random
import shutil
from pathlib import Path

ROOT = Path(__file__).resolve().parent / "programs"
SEED = 20261228
PER_CATEGORY = 2000


def program(body, expect):
    return f"// {expect}\n{body}"


def ok(body, output):
    escaped = output.replace("\\", "\\\\").replace("\n", "\\n")
    return program(body, f"expect-output: {escaped}")


def err(body, needle):
    return program(body, f"expect-error: {needle}")


def main_wrap(statements, prelude=""):
    indented = "\n".join(
        "\t" + line if line else line
        for line in statements.strip("\n").split("\n"))
    return (f"{prelude}PRIVATE FUNCTION main() RETURNS void:\n"
            f"{indented}\nEND FUNCTION main\n")


def arithmetic(rng):
    a = rng.randint(-500, 500)
    b = rng.randint(1, 97)
    c = rng.randint(-50, 50)
    raw = a + b * 3 - c
    value = raw % 1000 if raw >= 0 else -((-raw) % 1000)
    body = main_wrap(f"""MUTABLE VARIABLE total: integer = {a}
BIND total + {b} * 3 - {c} TO total
BIND total % 1000 TO total
print(total)
print(total GREATER THAN OR EQUAL 0)
print(total LESS THAN 1000 AND total NOT EQUAL -1)
print(CHOOSE total WHEN total GREATER THAN OR EQUAL 0 OTHERWISE -total)""")
    return ok(body, f"{value}\n{str(value >= 0).lower()}\n"
                    f"{str(value < 1000 and value != -1).lower()}\n"
                    f"{abs(value)}\n")


def comparisons(rng):
    a = rng.randint(-100, 100)
    b = rng.randint(-100, 100)
    body = main_wrap(f"""VARIABLE left: integer = {a}
VARIABLE right: integer = {b}
print(left EQUAL right)
print(left NOT EQUAL right)
print(left GREATER THAN right)
print(left LESS THAN OR EQUAL right)""")
    out = "\n".join(str(x).lower() for x in
                    (a == b, a != b, a > b, a <= b)) + "\n"
    return ok(body, out)


def strings(rng):
    word = rng.choice(["freya", "explicit", "readable", "consistent",
                       "channel", "maybe", "export", "convert"])
    n = rng.randint(0, 20)
    body = main_wrap(f"""VARIABLE word: string = "{word}"
VARIABLE empty: string = EMPTY STRING
print(word + empty + "-{n}")
print(len(word))
print(word AT 0)
MATCH empty:
\tCASE EMPTY STRING THEN print("empty")
\tCASE other THEN print(other)
END""")
    return ok(body, f"{word}-{n}\n{len(word)}\n{word[0]}\nempty\n")


def arrays(rng):
    values = [rng.randint(-99, 99) for _ in range(5)]
    index = rng.randrange(5)
    literal = ", ".join(str(v) for v in values)
    body = main_wrap(f"""MUTABLE VARIABLE values: ARRAY OF integer = ARRAY {literal} END
BIND values AT {index} + 1 TO values AT {index}
print(values AT {index})
print(len(values))
VARIABLE empty: ARRAY OF integer = EMPTY ARRAY OF integer
print(len(empty))
print((values AT 1..3) AT 0)""")
    sliced = values[1] + (1 if index == 1 else 0)
    return ok(body, f"{values[index] + 1}\n5\n0\n{sliced}\n")


def maps(rng):
    a = rng.randint(0, 999)
    b = rng.randint(0, 999)
    body = main_wrap(f"""VARIABLE table: Map OF string TO integer = Map OF string TO integer {{ "a": {a}, "b": {b} }}
VARIABLE found: integer = table.get("a") OTHERWISE ABSENT
print(found + {b})
VARIABLE empty: Map OF string TO integer = EMPTY MAP OF string TO integer
print(len(empty))
VARIABLE seen: Set OF integer = EMPTY SET OF integer
print(len(seen))""")
    return ok(body, f"{a + b}\n0\n0\n")


def maybe_result(rng):
    n = rng.randint(0, 500)
    present = rng.random() < 0.5
    init = f"Some({n})" if present else "None"
    body = main_wrap(f"""VARIABLE value: Maybe OF (Result OF integer AND string) = Some(Success({n}))
MATCH value:
\tCASE Some(Success(inner)) THEN print(inner)
\tCASE Some(Failure(message)) THEN print(message)
\tCASE None THEN print("none")
END
VARIABLE maybe: Maybe OF integer = {init}
VARIABLE fallback: integer = maybe OTHERWISE ABSENT
print(fallback)""")
    # OTHERWISE ABSENT on None is a runtime error path in the
    # language; keep the corpus program total instead.
    if not present:
        body = main_wrap(f"""VARIABLE value: Maybe OF (Result OF integer AND string) = Some(Success({n}))
MATCH value:
\tCASE Some(Success(inner)) THEN print(inner)
\tCASE Some(Failure(message)) THEN print(message)
\tCASE None THEN print("none")
END
VARIABLE maybe: Maybe OF integer = None
MATCH maybe:
\tCASE Some(inner) THEN print(inner)
\tCASE None THEN print("absent")
END""")
        return ok(body, f"{n}\nabsent\n")
    return ok(body, f"{n}\n{n}\n")


def structures(rng):
    x = rng.randint(-100, 100)
    y = rng.randint(-100, 100)
    body = main_wrap(
        f"""VARIABLE point: Point = NEW Point(x: {x}, y: {y})
print(point.x + point.y)
print(point.sum())""",
        prelude="""EXPORT STRUCTURE Point:
\tEXPORT FIELD x: integer
\tPUBLIC FIELD y: integer
END STRUCTURE Point

IMPLEMENT Point:
\tPUBLIC FUNCTION sum(SELF: Point) RETURNS integer:
\t\tRETURN SELF.x + SELF.y
\tEND FUNCTION sum
END IMPLEMENT Point

""")
    return ok(body, f"{x + y}\n{x + y}\n")


def classes(rng):
    start = rng.randint(0, 100)
    step = rng.randint(1, 20)
    body = main_wrap(
        f"""MUTABLE VARIABLE counter: Counter = NEW Counter(start: {start})
counter.bump({step})
counter.bump({step})
print(counter.value())
counter.reset()
print(counter.value())""",
        prelude="""EXPORT CLASS Counter:
\tPRIVATE MUTABLE FIELD count: integer

\tPUBLIC CONSTRUCTOR(start: integer):
\t\tBIND start TO SELF.count
\tEND CONSTRUCTOR

\tPUBLIC FUNCTION bump(MUTABLE VARIABLE SELF: SELF, amount: integer) RETURNS void:
\t\tBIND SELF.count + amount TO SELF.count
\tEND FUNCTION bump

\tPUBLIC FUNCTION value(SELF: SELF) RETURNS integer:
\t\tRETURN SELF.count
\tEND FUNCTION value

\tPUBLIC FUNCTION reset(SELF: SELF) RETURNS void:
\t\tDO NOTHING
\tEND FUNCTION reset
END CLASS Counter

""")
    return ok(body, f"{start + 2 * step}\n{start + 2 * step}\n")


def generics(rng):
    n = rng.randint(0, 999)
    word = rng.choice(["alpha", "beta", "gamma", "delta"])
    body = main_wrap(
        f"""VARIABLE boxed: Box OF (Box OF integer) = NEW Box OF (Box OF integer)(value: NEW Box OF integer(value: {n}))
print(boxed.value.value)
print(identity OF integer({n}))
print(identity OF string("{word}"))
VARIABLE pair: Duo OF string AND integer = NEW Duo OF string AND integer(first: "{word}", second: {n})
print(pair.first)
print(pair.second)""",
        prelude="""IMPORT std::typing FROM std AS typing

PRIVATE GENERIC STRUCTURE Box WHERE T: typing::AnyType:
\tPUBLIC FIELD value: T
END STRUCTURE Box

PRIVATE GENERIC STRUCTURE Duo WHERE T: typing::AnyType, U: typing::AnyType:
\tPUBLIC FIELD first: T
\tPUBLIC FIELD second: U
END STRUCTURE Duo

PRIVATE GENERIC FUNCTION identity(value: T) WHERE T: typing::AnyType RETURNS T:
\tRETURN value
END FUNCTION identity

""")
    return ok(body, f"{n}\n{n}\n{word}\n{word}\n{n}\n")


def convert(rng):
    n = rng.randint(0, 200)
    body = main_wrap(
        f"""MUTABLE VARIABLE ratio: float = 0.0
BIND {n} + 2 AS float TO ratio
print(ratio)
print({n}.9 AS integer)
VARIABLE warm: Fahrenheit = NEW Celsius(degrees: {n}) AS Fahrenheit
print(warm.degrees)""",
        prelude="""IMPORT std::typing FROM std AS typing

PRIVATE STRUCTURE Celsius:
\tPUBLIC FIELD degrees: integer
END STRUCTURE Celsius

PRIVATE STRUCTURE Fahrenheit:
\tPUBLIC FIELD degrees: integer
END STRUCTURE Fahrenheit

IMPLEMENT typing::Convert OF Fahrenheit FOR Celsius:
\tPUBLIC FUNCTION convert(SELF: Celsius) RETURNS Fahrenheit:
\t\tRETURN NEW Fahrenheit(degrees: SELF.degrees * 9 / 5 + 32)
\tEND FUNCTION convert
END IMPLEMENT Celsius

""")
    return ok(body, f"{float(n + 2):g}\n{n}\n{n * 9 // 5 + 32}\n")


def channels(rng):
    a = rng.randint(0, 100)
    b = rng.randint(0, 100)
    capacity = rng.choice(["unbounded", "0", "2", "16"])
    if capacity == "0":
        body = main_wrap(f"""VARIABLE channel: Channel OF integer = NEW Channel OF integer(capacity: 0)
MATCH channel.try_recv():
\tCASE Some(value) THEN print(value)
\tCASE None THEN print(TRUE)
END""")
        return ok(body, "true\n")
    body = main_wrap(f"""VARIABLE channel: Channel OF integer = NEW Channel OF integer(capacity: {capacity})
channel.send({a})
channel.send({b})
VARIABLE first: integer = channel.recv() OTHERWISE ABSENT
VARIABLE second: integer = channel.recv() OTHERWISE ABSENT
print(first + second)""")
    return ok(body, f"{a + b}\n")


def shadow_reference(rng):
    n = rng.randint(1, 100)
    body = main_wrap(
        f"""VARIABLE total: integer = {n}
IF TRUE:
\tSHADOW VARIABLE total: integer = total + 1
\tprint(total)
END
print(total)
MUTABLE VARIABLE node: Node = NEW Node(value: {n})
REFERENCE VARIABLE alias: Node = node
print(alias IDENTICAL TO node)
print(alias NOT IDENTICAL TO node)""",
        prelude="""PRIVATE CLASS Node:
\tPUBLIC MUTABLE FIELD value: integer

\tPUBLIC CONSTRUCTOR(value: integer):
\t\tBIND value TO SELF.value
\tEND CONSTRUCTOR
END CLASS Node

""")
    return ok(body, f"{n + 1}\n{n}\ntrue\nfalse\n")


def annotations(rng):
    n = rng.randint(0, 999)
    body = (f"""ANNOTATIONS
\tmust_use()
\tAND inline()
END
PRIVATE FUNCTION answer() RETURNS integer:
\tRETURN {n}
END FUNCTION answer

PRIVATE FUNCTION main() RETURNS void:
\tprint(answer())
\tIF FALSE:
\t\tDO NOTHING
\tEND
\tWHILE FALSE:
\t\tDO NOTHING
\tEND
END FUNCTION main
""")
    return ok(body, f"{n}\n")


def hostile(rng):
    n = rng.randint(0, 99)
    cases = [
        (f"""PRIVATE FUNCTION main() RETURNS void:
\tMUTABLE VARIABLE x: integer = {n}
\tx = {n + 1}
\tprint(x)
END FUNCTION main
""", "error["),
        (f"""PRIVATE FUNCTION main() RETURNS void:
\tprint({n} == {n})
END FUNCTION main
""", "error["),
        (f"""PRIVATE FUNCTION main() RETURNS void:
\tprint("")
END FUNCTION main
""", "empty string literal"),
        (f"""PRIVATE FUNCTION main() RETURNS void:
\tVARIABLE value: Option OF integer = None
\tprint({n})
END FUNCTION main
""", "unknown type 'Option'"),
        (f"""PRIVATE FUNCTION main() RETURNS void:
\tVARIABLE value: Maybe OF Result OF integer AND string = None
\tprint({n})
END FUNCTION main
""", "ambiguous OF chain"),
        (f"""PRIVATE FUNCTION main() RETURNS void:
\tprint(float({n}))
END FUNCTION main
""", "error["),
        (f"""@must_use
PRIVATE FUNCTION answer() RETURNS integer:
\tRETURN {n}
END FUNCTION answer

PRIVATE FUNCTION main() RETURNS void:
\tprint(answer())
END FUNCTION main
""", "error["),
        (f"""PRIVATE FUNCTION noop() RETURNS void:
END FUNCTION noop

PRIVATE FUNCTION main() RETURNS void:
\tnoop()
\tprint({n})
END FUNCTION main
""", "empty body"),
        (f"""PRIVATE FUNCTION main() RETURNS void:
\tprint({n})
END
""", "bare 'END'"),
        (f"""PRIVATE FUNCTION main() RETURNS void:
\tprint({n})
END FUNCTION other
""", "does not close"),
        (f"""EXPORT PUBLIC FUNCTION answer() RETURNS integer:
\tRETURN {n}
END FUNCTION answer

PRIVATE FUNCTION main() RETURNS void:
\tprint(answer())
END FUNCTION main
""", "visibility is declared more than once"),
        (f"""private function main() returns void:
\tprint({n})
end
""", "error["),
        (f"""PRIVATE FUNCTION main() RETURNS void:
\tVARIABLE values: ARRAY OF integer = [1, 2, 3]
\tprint(values AT 0)
END FUNCTION main
""", "error["),
        (f"""PRIVATE FUNCTION main() RETURNS void:
\tVARIABLE value: integer = {n} AS integer
\tprint(value)
END FUNCTION main
""", "redundant"),
    ]
    body, needle = cases[rng.randrange(len(cases))]
    return err(body, needle)


CATEGORIES = [
    ("arithmetic", arithmetic),
    ("comparisons", comparisons),
    ("strings", strings),
    ("arrays", arrays),
    ("maps", maps),
    ("maybe-result", maybe_result),
    ("structures", structures),
    ("classes", classes),
    ("generics", generics),
    ("convert", convert),
    ("channels", channels),
    ("shadow-reference", shadow_reference),
    ("annotations", annotations),
    ("hostile", hostile),
]


def main():
    if ROOT.exists():
        shutil.rmtree(ROOT)
    total = 0
    for name, template in CATEGORIES:
        directory = ROOT / name
        directory.mkdir(parents=True)
        rng = random.Random(f"{SEED}:{name}")
        for index in range(PER_CATEGORY):
            source = template(rng)
            path = directory / f"{index:04d}.frey"
            path.write_text(source, encoding="utf-8")
            total += 1
    print(f"generated {total} programs in {len(CATEGORIES)} categories")


if __name__ == "__main__":
    main()
