# std/typing

Names for bounds that state a type parameter constraint
explicitly, and the conversion trait.

```freya fragment
FROM std IMPORT typing
```

| Name | Semantics |
| --- | --- |
| `typing::AnyType` | The explicitly unconstrained bound: every type satisfies it and it grants no capability. Written in a `WHERE` clause where no narrower bound applies. It cannot be implemented by hand. |
| `typing::Convert OF Target` | The conversion trait: `IMPLEMENT typing::Convert OF Target FOR Source` declares the `convert` method that `value AS Target` runs. The conversion rules are in [Types](../reference/types.md#numeric-types). |

```freya run
FROM std IMPORT typing

PRIVATE GENERIC FUNCTION identity(IMMUTABLE VALUE value: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE T:
	RETURN value
END FUNCTION identity

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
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
