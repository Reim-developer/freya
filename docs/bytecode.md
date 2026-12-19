# freya bytecode reference

freya compiles a type-checked program to bytecode, one chunk per
function, and executes it on a stack-based virtual machine. There is
no bytecode file format; bytecode exists only in memory for the
duration of a run. `freya disasm <file.frey>` prints the compiled
listing: function name and arity, local slot count, then one line
per instruction with byte offset, opcode, operands, constant
annotation, and source line.

## Machine model

- The operand stack holds owned references. Loading a local retains
  its value; storing transfers ownership into the slot and releases
  the previous contents. Every instruction consumes its operands
  exactly once, so reference counts always include stack and frame
  values and the cycle collector never reclaims a reachable cycle
  or a mid-expression temporary.
- Call frames hold the function, instruction pointer, and the stack
  index of local slot 0. Arguments become locals 0 through arity-1;
  remaining locals start as void. At most 256 frames may be live;
  exceeding the limit is a runtime error, never a crash.
- Each chunk has a constant pool (int, float, bool, and string
  literals) and a source span for every code byte, so runtime
  errors report the exact `file:line:column` of the instruction.
- Jump operands are signed 32-bit offsets relative to the next
  instruction. Other operands are unsigned 16-bit unless noted.

## Instructions

Stack effect is written `before -> after`, with the top of the stack
on the right.

| Opcode | Operands | Stack effect | Meaning |
| --- | --- | --- | --- |
| CONST | u16 index | `-> value` | Push a retained copy of a constant. |
| VOID | | `-> void` | Push void. |
| TRUE | | `-> true` | Push true. |
| FALSE | | `-> false` | Push false. |
| LOAD_LOCAL | u16 slot | `-> value` | Retain and push a local. |
| STORE_LOCAL | u16 slot | `value ->` | Release the old local, store value. |
| RELEASE_LOCAL | u16 slot | `->` | Release a local and set it to void. |
| INC_LOCAL | u16 slot | `->` | Increment an int local by one. |
| POP | | `value ->` | Release and discard the top value. |
| DUP | | `value -> value value` | Retain and push a copy of the top value. |
| ADD_INT, SUB_INT, MUL_INT | | `int int -> int` | Checked int arithmetic; overflow is a runtime error. |
| ADD_FLOAT, SUB_FLOAT, MUL_FLOAT, DIV_FLOAT | | `float float -> float` | Float arithmetic; division by zero is a runtime error. |
| CONCAT | | `string string -> string` | String concatenation. |
| DIV_INT, MOD_INT | | `int int -> int` | Truncating division and remainder; zero divisor is a runtime error. |
| NEG_INT, NEG_FLOAT | | `number -> number` | Negation; negating the minimum int is a runtime error. |
| NOT | | `bool -> bool` | Logical negation. |
| EQ_INT, NE_INT, LT_INT, LE_INT, GT_INT, GE_INT | | `int int -> bool` | Int comparison. |
| EQ_FLOAT, NE_FLOAT, LT_FLOAT, LE_FLOAT, GT_FLOAT, GE_FLOAT | | `float float -> bool` | Float comparison. |
| EQ_BOOL, NE_BOOL | | `bool bool -> bool` | Bool equality. |
| EQ_STRING, NE_STRING, LT_STRING, LE_STRING, GT_STRING, GE_STRING | | `string string -> bool` | Byte-wise string comparison. |
| JUMP | i32 offset | `->` | Unconditional jump. |
| JUMP_IF_FALSE | i32 offset | `bool ->` | Pop and jump when false. |
| JUMP_IF_FALSE_KEEP | i32 offset | `bool -> bool` | Jump when false, keeping the value (short-circuit `and`). |
| JUMP_IF_TRUE_KEEP | i32 offset | `bool -> bool` | Jump when true, keeping the value (short-circuit `or`). |
| CALL | u16 function, u16 argc | `arg... -> value` | Call a function; arguments become its first locals. |
| CALL_BUILTIN | u8 builtin | `value -> value` | Call `print`, `len`, `int`, or `float`. |
| RETURN | | `value ->` | Release frame locals and return value to the caller. |
| BUILD_ARRAY | u16 count | `value... -> array` | Build an array from count values, in order. |
| BUILD_STRUCT | u16 struct, u16 count, count u16 field indexes | `value... -> struct` | Build a struct; values are in source order and each field index says where it lands. |
| INDEX_LOAD | | `array int -> value` | Bounds-checked element load, retained. |
| FIELD_LOAD | u16 field | `struct -> value` | Field load, retained (structs copy). |
| STORE_PATH | u16 root slot, u16 step count, steps | `value index... ->` | Store value through a field/index path from a root local. Each step is a kind byte (0 field, 1 index) plus a u16 field index; index values are consumed from the stack in path order. Bounds are checked during traversal. |

## Compilation notes

- Scopes resolve to local slots at compile time. Leaving a scope
  emits RELEASE_LOCAL for its locals on normal, break, continue,
  and return paths. Slots are reused by later sibling scopes.
- Assignment evaluates the value first, then index expressions left
  to right, matching the language evaluation order. Struct literal
  fields also evaluate in source order.
- Arithmetic and comparison opcodes are typed: the compiler selects
  them from the checked operand types, so the VM never branches on
  value kind for operators.

## Baseline JIT

On x86-64 Linux, hot scalar functions compile from this bytecode to
native code. The supported subset, threshold, and fallback rules
are specified in [jit.md](jit.md).
