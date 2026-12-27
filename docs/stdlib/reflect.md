# std/reflect

Controlled reflection over the declared types of the program,
written in Freya over the native type registry,
imported as the one module `std::reflect`.

```text
import std::reflect from std as reflect
```

## The registry

At compile time the program's structure, class, enumeration, and trait
declarations are snapshotted into a registry. Ordering is
deterministic: declaration order within each kind (structures and
classes, then enumerations, then traits), with generic instantiations
such as `Box<integer>` appended in monomorphization order. Registry
names are the declared name for entry-module types, the qualified
`module::Name` for imported types, and the instantiation name for
generic instantiations. Lookup accepts an exact registry name or
a unique unqualified name; unknown or ambiguous names return
`None`.

Reflection is controlled. Only declared types are in the
registry; there is no arbitrary memory access and no way to name
a type the program does not declare. Private class fields appear
in field metadata with `is_public` false, but their values are never
read by `get_field` and never serialized by `to_json`: reflection
does not bypass visibility. Runtime-retention custom
annotations are part of the metadata (below); source-retention
and builtin annotations never appear. See
[Annotations](../reference/annotations.md).

## Types

`TypeInfo` carries `name`, `kind` (`"structure"`, `"class"`,
`"enumeration"`, or `"trait"`), `is_public`, `type_params`, `fields`,
`methods`, `variants`, `supertraits`, `implemented_traits`,
and `annotations`.
A generic declaration reflects its parameter types (`Box` has a
field of type `T`); an instantiation reflects concrete types
(`Box<integer>` has a field of type `integer`). Cyclic types are flat
registry entries that name each other; lookup never expands
recursively.

`FieldInfo` carries `name`, `type_name`, `is_public`, and `annotations`.
`VariantInfo` carries `name`, `payload_type_name` (`None` for a unit
variant), and `annotations`. `AnnotationInfo` carries `name` (the
registry name, qualified for imported annotations) and `arguments`, a
`Map<string, JsonValue>` with declared defaults materialized for omitted
arguments. Integer arguments are JSON numbers, so integers above 2^53
lose precision. `MethodInfo` carries `name`, `signature` (rendered
`name(param: Type, ...) returns Return`, prefixed with `mutable variable
self` for a mutating receiver), `declaring_trait` (`None` for inherent
and class-body methods), `param_type_names`, `return_type_name`, and the
flags `is_public`, `is_static`, `is_property`, `is_property_setter`,
`is_constructor`, `mutable_self`, `has_default`, and `annotations`. A
property getter keeps the property name; a setter is named
`$set$<property>`, which source code cannot spell. For a structure or
class, trait implementation methods, including default methods the implement
does not override, are part of its method list. For a trait, only its
own methods are listed; `method` walks supertraits.

## Functions

Generic functions take explicit type arguments, as everywhere in
Freya: `reflect::to_json<Config>(config)`.

| Function | Semantics |
| --- | --- |
| `type_names() returns string[]` | Every registry name, in registry order. |
| `annotations(info: TypeInfo, name: string) returns AnnotationInfo[]` | Runtime-retention annotations on the type with that name, matching the exact registry name or its unqualified suffix, in declaration order. |
| `type_info(name: string) returns Option<TypeInfo>` | Registry entry by exact or unique unqualified name; `None` when unknown or ambiguous. |
| `field(info: TypeInfo, name: string) returns Option<FieldInfo>` | Field by name, or `None`. |
| `variant(info: TypeInfo, name: string) returns Option<VariantInfo>` | Enum variant by name, or `None`. |
| `method(info: TypeInfo, name: string) returns Option<MethodInfo>` | Method by name, walking supertraits for trait types, or `None`. |
| `type_name(value: T) where T: typing::AnyType returns string` | Declared type name of a value. A `dynamic` value reports its concrete type; a generic instantiation reports `Box<integer>`; scalars report `integer`, `string`, and so on; arrays, tuples, maps, and sets report `array`, `tuple`, `Map`, and `Set`. |
| `get_field(value: T, name: string) where T: typing::AnyType returns Result<JsonValue, string>` | Public field of a structure or class value by name, converted to `JsonValue`. Private fields, unknown fields, `dynamic` values, and non-structure values are `Failure`. |
| `call_dynamic(value: T, name: string, args: JsonValue[]) where T: typing::AnyType returns Result<JsonValue, string>` | Trait or supertrait method of a `dynamic` value by name. Arguments convert from `JsonValue` by the registry signature; a `mutable variable self` method writes back into the `dynamic` value; the return converts to `JsonValue`. Unknown methods, wrong argument counts, and shape mismatches are `Failure`. |
| `to_json(value: T) where T: typing::AnyType returns Result<JsonValue, string>` | Serialize by reflection (below). |
| `from_json(value: JsonValue) where T: typing::AnyType returns Result<T, string>` | Deserialize by reflection (below). |

## Serialization

`to_json` converts a value to `JsonValue`:

- `integer`, `i32`, `u32`, `u64`, `float`, and `f32` become numbers
  (JSON numbers are `float`, so integers above 2^53 lose
  precision); a non-finite float is `Failure`.
- `boolean` becomes a boolean; `character` and `string` become strings;
  `void` becomes null; a range becomes
  `{"start": n, "end": n, "inclusive": boolean}`.
- Arrays, tuples, and sets become arrays, in order.
- A `Map<string, V>` becomes an object in insertion order; any
  other map is `Failure`.
- A structure or class becomes an object of its public fields, in
  declaration order. Private class fields are excluded.
- An enumeration becomes `{"variant": name, "payload": value}`, with
  `payload` omitted for a unit variant. `Option` is the
  exception: `None` is null and `Some` is its payload.
- A `dynamic` value serializes its concrete value.
- Function, iterator, and cell values are `Failure`. Nesting deeper
  than 128, which includes cyclic values, is `Failure`.

`from_json` is the inverse, checked against `T`: numbers must
be integral and in range for integer types, a `character` is a
one-character string, tuples require exact length, structure and
class objects require exactly the declared public fields, enumeration
objects require a declared variant, and `Option` accepts null
or a payload. A class with private fields cannot be
deserialized, because reflection will not invent private state;
neither can `dynamic`, function, iterator, or type-parameter types,
whose concrete form JSON alone does not name. Every mismatch is
a `Failure` naming the expected form.

```freya run
import std::json from std as json

import std::reflect from std as reflect

private structure Config:
    public field host: string
    public field port: integer
end

private function main() returns void:
    match reflect::type_info("Config"):
        case Some(info):
            print(info.kind)
            print(len(info.fields))
        end
        case None:
            print("missing")
        end
    end
    print(reflect::type_info("Nope").is_none())
    variable config: Config = new Config(host: "localhost", port: 8080)
    match reflect::to_json<Config>(config):
        case Success(value):
            print(json::stringify(value))
            match reflect::from_json<Config>(value):
                case Success(back):
                    print(back.port)
                end
                case Failure(message):
                    print(message)
                end
            end
        end
        case Failure(message):
            print(message)
        end
    end
end
// output:
// structure
// 2
// true
// {"host":"localhost","port":8080}
// 8080
```

---

Previous: [HTTP and HTTPS](https.md) | Next: [std/path](path.md)
