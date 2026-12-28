# std/typing

Names for bounds that state a type parameter constraint
explicitly.

```text
IMPORT std::typing FROM std AS typing
```

| Name | Semantics |
| --- | --- |
| `typing::AnyType` | The explicitly unconstrained bound: every type satisfies it and it grants no capability. Written in a `WHERE` clause where no narrower bound applies. It cannot be implemented by hand. |

```freya run
IMPORT std::typing FROM std AS typing

PRIVATE GENERIC FUNCTION identity(value: T) WHERE T: typing::AnyType RETURNS T:
    RETURN value
END FUNCTION identity

PRIVATE FUNCTION main() RETURNS void:
    print(identity OF integer(42))
    print(identity OF string("freya"))
END FUNCTION main
```

**Results**

```text
42
freya
```

---

Previous: [std/tls](tls.md) | Next: [std/testing](testing.md)
