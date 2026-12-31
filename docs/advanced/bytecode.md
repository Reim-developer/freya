# Bytecode reference

Freya compiles a type-checked program to bytecode, one chunk per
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
- Each chunk has a constant pool (integer, float, boolean, and string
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
| INC_LOCAL | u16 slot | `->` | Increment an integer local by one. |
| POP | | `value ->` | Release and discard the top value. |
| DUP | | `value -> value value` | Retain and push a copy of the top value. |
| ADD_INTEGER, SUB_INTEGER, MUL_INTEGER | | `integer integer -> integer` | Checked integer arithmetic; overflow is a runtime error. |
| ADD_FLOAT, SUB_FLOAT, MUL_FLOAT, DIV_FLOAT | | `float float -> float` | Float arithmetic; division by zero is a runtime error. |
| CONCAT | | `string string -> string` | String concatenation. |
| DIV_INTEGER, MOD_INTEGER | | `integer integer -> integer` | Truncating division and remainder; zero divisor is a runtime error. |
| NEG_INTEGER, NEG_FLOAT | | `number -> number` | Negation; negating the minimum integer is a runtime error. |
| NOT | | `boolean -> boolean` | Logical negation. |
| EQ_INTEGER, NE_INTEGER, LT_INTEGER, LE_INTEGER, GT_INTEGER, GE_INTEGER | | `integer integer -> boolean` | Integer comparison. |
| EQ_FLOAT, NE_FLOAT, LT_FLOAT, LE_FLOAT, GT_FLOAT, GE_FLOAT | | `float float -> boolean` | Float comparison. |
| EQ_BOOLEAN, NE_BOOLEAN | | `boolean boolean -> boolean` | Boolean equality. |
| EQ_STRING, NE_STRING, LT_STRING, LE_STRING, GT_STRING, GE_STRING | | `string string -> boolean` | Byte-wise string comparison. |
| JUMP | i32 offset | `->` | Unconditional jump. |
| JUMP_IF_FALSE | i32 offset | `boolean ->` | Pop and jump when false. |
| JUMP_IF_FALSE_KEEP | i32 offset | `boolean -> boolean` | Jump when false, keeping the value (short-circuit `AND`). |
| JUMP_IF_TRUE_KEEP | i32 offset | `boolean -> boolean` | Jump when true, keeping the value (short-circuit `OR`). |
| CALL | u16 function, u16 argc | `arg... -> value` | Call a function; arguments become its first locals. |
| CALL_BUILTIN | u8 builtin, u8 argc | `arg... -> value` | Call a builtin: `print`, `len`, `integer`, `float`, `assert`, or a math builtin. |
| RETURN | | `value ->` | Release frame locals and operand temporaries below the value, then return value to the caller. The `OTHERWISE ERROR` early return relies on this to fire mid-expression. |
| BUILD_ARRAY | u16 count | `value... -> array` | Build an array from count values, in order. |
| BUILD_STRUCT | u16 structure, u16 count, count u16 field indexes | `value... -> structure` | Build a structure; values are in source order and each field index says where it lands. |
| BUILD_STRUCT_FUSED | u16 structure, u16 count, count u16 field indexes, u16 fused count, fused count triples of u16 source position, u16 enumeration, u16 variant | `value... -> structure` | Build a structure like BUILD_STRUCT, except the value at each fused source position is the payload of the named enumeration variant: the payload slot is the tail of the structure field array allocation and the field holds the enumeration value pointing into that tail. A retained copy allocates its own payload slot, and a take that moves the enumeration out of its field materializes a private slot before it escapes. |
| INDEX_LOAD | | `array integer -> value` | Bounds-checked element load, retained. |
| MAP_GET_OR_PROBE | | `map key -> value-or-void` | Map lookup for `get_or` and for `get(key).value_or(default)`: the stored value retained, or void when the key is absent. The default expression evaluates after the probe, and MAP_GET_OR_SELECT picks between the two, so no Maybe value is built. |
| MAP_GET_OR_SELECT | | `value-or-void default -> value` | The second half of the fused map lookup: the probed value when it is not void, otherwise the default; the loser is released. |
| FIELD_LOAD | u16 field | `STRUCTURE - GREATER THAN value` | Field load, retained (structures copy). |
| STORE_PATH | u16 root slot, u16 step count, steps | `value index... ->` | Store value through a field/index path from a root local. Each step is a kind byte (0 field, 1 array index, 3 map entry) plus a u16 field index; index and key values are consumed from the stack in path order. Bounds and map keys are checked during traversal, and a bare array or map spine another owner names copy-on-writes into a private clone before the store lands. |
| LOAD_PATH | u16 root slot, u16 step count, steps | `index... -> value` | Borrowed place load through a field/index/payload path from a root local: intermediate structures, tuples, and payloads are walked by slot pointer and never copied, and only the final value is retained, dereferencing a reference field. Step kinds are 0 field, 1 array index, 2 enum payload, 3 map entry; index and key values are consumed from the stack in path order and bounds and map keys are checked during traversal. Zero steps loads the root local itself. The compiler emits it only where the load-then-step sequence could not observe a difference: field and payload steps evaluate nothing, and an index step carries a literal or plain local index; a mutating method receiver place snapshot is the one form whose index or key operands are arbitrary expressions, evaluated once into hidden locals before the load. |
| TAKE_PATH | u16 root slot, u16 step count, steps | `index... -> value` | Like LOAD_PATH, but an unshared destination place moves its value out and is left void instead of retaining a copy. The compiler emits it only for a wider value binding inside a private hidden local it owns outright: a pattern binding in an arm with no guard and with pairwise disjoint binding places, a destructuring element, a select result, or an iterator option payload. A destination reached through a capture or reference cell, an index step, or an inline payload is shared and keeps the retained copy LOAD_PATH makes. |
| ENUM_TAG_PATH | u16 root slot, u16 step count, steps | `index... -> integer` | Borrowed variant tag read through a field/index/payload path from a root local: the walk follows slot pointers exactly as LOAD_PATH does and pushes only the variant index, retaining and releasing nothing, so a pattern tag test never copies the destination value. A destination that is not an enumeration pushes zero. |
| LOAD_REFERENCE_PATH | u16 root slot, u16 step count, steps | `index... -> reference` | Promote the place named by the path to a reference cell in place and push a retained copy of the cell. |
| STORE_PATH_RAW | u16 root slot, u16 step count, steps | `value index... ->` | Store value into the final slot itself instead of writing through a reference cell there; a mutable reference field rebind. |
| BIT_AND_INTEGER, BIT_OR_INTEGER, BIT_XOR_INTEGER | | `integer integer -> integer` | Bitwise operations on the 64-bit pattern. |
| BIT_NOT_INTEGER | | `integer -> integer` | Bitwise negation. |
| SHL_INTEGER, SHR_INTEGER | | `integer integer -> integer` | Shift; count outside 0..63 is a runtime error. Right shift is arithmetic. |
| POW_INTEGER | | `integer integer -> integer` | Checked integer power; overflow and negative exponent are runtime errors. |
| POW_FLOAT | | `float float -> float` | C `pow`. |
| FLOOR_DIV_INTEGER, FLOOR_DIV_FLOAT | | `number number -> number` | Floor division; zero divisor is a runtime error. |
| REPEAT_STRING | | `string integer -> string` or `integer string -> string` | String repeat; negative count or a result over 64 MiB is a runtime error. |
| CONTAINS_INTEGER, CONTAINS_FLOAT, CONTAINS_BOOLEAN, CONTAINS_STRING, CONTAINS_ENUM, CONTAINS_RANGE, CONTAINS_TUPLE | | `element array -> boolean` | Array membership by scalar, enumeration, or range equality. |
| SUBSTRING | | `string string -> boolean` | Byte-wise substring test. |
| IN_RANGE | | `integer range -> boolean` | Range membership. |
| SLICE_ARRAY, SLICE_STRING | u8 flags | `value integer integer -> value` | Copy a slice; flags mark omitted bounds. Out-of-range bounds are a runtime error, never clamped. |
| BUILD_RANGE | u8 inclusive | `integer integer -> range` | Build a range value. |
| RANGE_START, RANGE_END, RANGE_INCLUSIVE | | `range -> integer/integer/boolean` | Range parts, for loop compilation. |
| BUILD_ENUM | u16 enumeration, u16 variant | `payload -> enumeration` | Build an enumeration value; unit variants consume a void payload. |
| ENUM_TAG | | `ENUMERATION - GREATER THAN integer` | Variant index of an owned enumeration value, releasing it. The compiler emits ENUM_TAG_PATH for every tag test on a local place, so this form serves owned temporaries. |
| ENUM_PAYLOAD | | `ENUMERATION - GREATER THAN payload` | Retained payload copy, for match binding. |
| EQ_ENUM, NE_ENUM | | `ENUMERATION ENUMERATION - GREATER THAN boolean` | Variant and scalar payload equality. |
| EQ_RANGE, NE_RANGE | | `range range -> boolean` | Range equality. |
| CALL_METHOD | u16 function, u16 argc, u16 writeback slot | `arg... -> value` | Call an implement method; on return, local 0 (`SELF`) is moved back into the caller's writeback slot, or discarded when the slot is 0xFFFF. A self slot shared through a capture or reference cell copies its pointee instead, so the shared place keeps its value. |
| TAKE_LOCAL | u16 slot | `-> value` | Move a plain local onto the stack, leaving void in the slot, with no retain. A slot holding a capture or reference cell keeps its pointee and pushes a retained copy, exactly as LOAD_LOCAL does. Emitted for a plain local method receiver moving into its call, by the JIT method splice exit for the writeback move, and for the proven last read of a `VALUE` structure, tuple, or enumeration binding, which transfers instead of copying. |
| MAKE_DYNAMIC | u8 mode, u16 count, count u16 entries | `TRAIT-name concrete-name value - GREATER THAN DYNAMIC`, or `TRAIT-name SHARED DYNAMIC - GREATER THAN DYNAMIC` for an upcast | Build a trait object: the concrete value plus a vtable of count entries (function indexes, or the `Maybe OF T` enumeration index for a `SHARED DYNAMIC Iterator OF T` built from an iterable). The mode selects a concrete, abstract, upcast, or iterator conversion, each written with `AS` in source; an upcast copies the selected vtable slots from the source `DYNAMIC` value. |
| CALL_DYNAMIC | u16 slot, u16 argc, u8 variable-self | `SHARED DYNAMIC arg... - GREATER THAN value` | Call the trait method in vtable slot of a trait object. When variable-self is set, the mutated concrete value is written back into the shared `DYNAMIC` value, so every alias observes it. |
| MAKE_CELL | | `value -> cell` | Box a captured `MUTABLE VALUE VARIABLE` value in a shared cell. Only `MUTABLE VALUE VARIABLE` bindings captured by an anonymous function are boxed. |
| LOAD_RAW_LOCAL | u16 slot | `-> value` | Push a local without dereferencing a cell; used to capture a `MUTABLE VALUE VARIABLE` cell itself. LOAD_LOCAL and STORE_LOCAL dereference cells transparently. |
| MAKE_CLOSURE | u16 function, u16 capture count | `CAPTURE... - GREATER THAN closure` | Build a closure value: function index plus captured values (cells for `MUTABLE VALUE VARIABLE` captures, copies otherwise). A named function value is a closure with zero captures. |
| CALL_VALUE | u16 argc | `closure arg... -> value` | Call a closure; captures become locals after the parameters. |
| MAKE_ITERATOR | u8 source kind, u16 aux | `source -> iterator` | Wrap an array, string, range, or user iterator (aux is the `next` function index) as lazy adapter state. |
| ITER_NEXT | u16 enumeration | `iterator - GREATER THAN Maybe OF T` | Pull one element from adapter state; the operand is the concrete `Maybe OF T` enumeration index. |
| BUILD_TUPLE | u16 count | `value... -> tuple` | Build a tuple from count values, in order. Tuple element load and store reuse FIELD_LOAD and STORE_PATH field steps. |
| TO_STRING_INTEGER / TO_STRING_FLOAT / TO_STRING_BOOLEAN | - | `scalar -> string` | Format with the same rule as print. Emitted only by interpolations wider than 64 pieces, which concatenate pieces with CONCAT. |
| CALL_STD | u8 std function, u8 argc, u16 enumeration index | `args... -> result` | Core stdlib call. The enumeration index names the Maybe/Result instantiation to construct, or 65535 when the result is not an enumeration. |
| EQ_TUPLE, NE_TUPLE | | `tuple tuple -> boolean` | Element-wise equality, recursive over scalar, range, enumeration, and tuple elements. |
| CONTAINS_TUPLE | | `tuple array -> boolean` | Array membership by tuple equality. |
| YIELD | | `value ->` | Suspend the running generator, handing the value to the pull that resumed it. Emitted only in generator bodies, where the generator frame is the sole frame at the statement boundary. Generator bodies compile on the general JIT path as native state machines that resume after YIELD; see [Baseline JIT](jit.md). |
| TO_STRING_CHARACTER | | `character -> string` | Format one codepoint as UTF-8. Emitted only by interpolations wider than 64 pieces. |
| FORMAT_VALUE | u16 width, u16 precision+1 | `scalar/string -> string` | Interpolation format spec for interpolations wider than 64 pieces: left-pad with spaces to width codepoints; precision is decimal places for floats and a codepoint cap for strings and characters. Precision 0 in the operand means no precision. |
| BUILD_STRING | u16 count, count + 1 u16 literal indexes, count (u16 width, u16 precision+1) pairs | `value... -> string` | Fused string interpolation of at most 64 pieces. The count values were evaluated left to right and sit on the stack in source order; the literal indexes name string constants before, between, and after the pieces, and each pair is that piece's format spec under the FORMAT_VALUE rules. The whole result is built in one allocation, integers formatted directly into it. |
| BUILD_COLLECTION | u8 is-map, u16 count | `key value... / element... -> collection` | Build a Map (count key/value pairs) or Set (count elements) literal, insertion-ordered with duplicate keys taking the last value at the first position. |
| EQ_COLLECTION | | `collection collection -> boolean` | Order-insensitive map/set equality. |
| CONTAINS_COLLECTION | | `element collection -> boolean` | Map key or set element membership (`IN`). |
| CALL_CORE_METHOD | u16 method, u16 argc, u16 writeback slot, u16 aux | `receiver arg... -> value` | Call a builtin iterator, Maybe/Result, array, or string method. The writeback slot receives the mutated array for mutating array methods (0xFFFF when none); aux is the concrete enumeration or `Pair` structure index the result needs. A comparator sort on a bare field or index place sets aux bit 0x8000 and appends the receiver place after the fixed operands: u16 root local, u16 step count, the path steps (kind byte plus u16 field each, as STORE_PATH), and one u16 index local per index step. |

## Compilation notes

- Scopes resolve to local slots at compile time. Leaving a scope
  emits RELEASE_LOCAL for its locals on normal, break, continue,
  and return paths. Slots are reused by later sibling scopes.
  Each compiled function also retains a named-local table for the
  debugger: every named binding (parameters and captures from
  offset 0) records its slot and the half-open instruction range
  in which the name is in scope, closing at scope exit, match-arm
  exit, or the end of the function. Hidden slots have no entry.
  A borrowed alias binding records the root slot and field or
  payload steps of the place it aliases, and the debugger walks
  that place instead of reading the void slot the alias leaves.
- Assignment evaluates target index expressions first, left to
  right, into hidden locals, then the value, then stores through
  the saved path, matching the language evaluation order.
  Construction fields evaluate in source order. A field or index
  read rooted at a local compiles to one borrowed LOAD_PATH when
  its index, if any, is a literal or a plain local; a computed
  index keeps the load-then-step sequence so its side effects
  observe the snapshot that sequence took.
- Arithmetic and comparison opcodes are typed: the compiler selects
  them from the checked operand types, so the VM never branches on
  value kind for operators.
- Compound assignment compiles index expressions once into hidden
  locals, evaluates the right-hand side, loads the current target,
  applies the typed operator, and stores through the saved path.
- Match evaluates the scrutinee once into a hidden local and
  dispatches on ENUM_TAG_PATH from that local; the payload binding
  is an ordinary local released at arm exit. A wider scrutinee
  that is a plain local or a field path from one is borrowed in
  place instead of copied into the hidden local when no arm has
  a guard and no pattern binds by REFERENCE, because the tests
  and binding loads run no user code before the chosen arm's
  bindings are stored; bindings from the borrowed place copy.
  A guard the compiler proves stable - it runs no call, trait
  dispatch, identity test, or reference-context use, and assigns
  only plain value locals - borrows the scrutinee place the same
  way instead of snapshotting it, and a wider `IMMUTABLE VALUE`
  binding in a stable arm that is only read through field and
  index paths aliases the borrowed place: its slot stays void,
  each field read is a LOAD_PATH walk from the scrutinee root,
  and the arm-exit release is a no-op. Any other guard or arm
  keeps the hidden local snapshot and the binding copy.
  Exhaustiveness is checked before compilation, so the
  fallthrough path is unreachable. The same stability proof
  over the rest of a block aliases a wider `IMMUTABLE VALUE`
  variable declaration whose initializer names a plain local
  or a field path from one: no load or store is emitted, the
  slot stays void, and each field read is a LOAD_PATH walk
  from the root. A remaining block that calls user code,
  rebinds the root, stores through a reference alias, or
  captures or whole-reads the binding keeps the copying load,
  as does a declaration in the outermost block of `main`,
  whose slot the REPL holds between chunks.
- A half-open range literal loop compiles to scalar locals and a
  plain comparison, keeping it on the scalar JIT path. Other iterables hold
  the iterable and length in hidden locals; a user iterator calls
  `next` through CALL_METHOD each iteration and ends on `None`.
- - Anonymous functions compile to ordinary functions whose captures are
  extra locals after the parameters. Only a `MUTABLE VALUE VARIABLE` that an
  anonymous function captures is boxed in a cell (MAKE_CELL at
  declaration, or at function entry for a captured `MUTABLE VALUE VARIABLE`
  parameter); uncaptured `MUTABLE VALUE VARIABLE` locals stay plain slots, so
  scalar loops remain on the scalar JIT path.
- A generator call (CALL or CALL_VALUE to a function marked as a
  generator) does not enter a frame: it packages the arguments and
  captures as the suspended stack of a generator iterator state.
  Pulling it swaps that stack and its sole frame into the VM and
  runs the ordinary dispatch loop -- or, once pulls make the body
  hot, its native state machine, which dispatches on the saved
  instruction pointer -- until YIELD, return, or failure, then
  swaps the caller's stack and frames back. The suspended
  stack is stored as a heap array inside the iterator state, so
  reference counting and cycle collection treat suspended locals
  as ordinary heap edges; there are no fibers or extra C stacks.
- Adapter state is a heap value with the same ownership rules as an
  array: source, position, and any closure or nested iterator are
  owned slots, so reference counting and cycle collection cover
  adapter chains. Terminal adapter operations and core methods run
  in the VM core-method handler, which calls closures and user
  `next` methods synchronously under the shared frame limit.

## Baseline JIT

On x86-64 and ARM64 under Linux, macOS, and Windows, hot
functions compile from this bytecode to
native code: scalar functions on a scalar-slot path, every other
function, generator bodies included, on a general path over
`FreyaValue` frame slots. The paths, threshold, eligibility,
and ownership rules are specified in [Baseline JIT](jit.md).

---

Previous: [Intermediate representation](ir.md) | Next: [Baseline JIT](jit.md)
