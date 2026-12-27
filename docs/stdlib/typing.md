# std/typing

Names for bounds that state a type parameter constraint
explicitly.

```text
import std::typing from std as typing
```

| Name | Semantics |
| --- | --- |
| `typing::AnyType` | The explicitly unconstrained bound: every type satisfies it and it grants no capability. Written in a `where` clause where no narrower bound applies. It cannot be implemented by hand. |

```freya run
import std::typing from std as typing

private generic function identity(value: T) where T: typing::AnyType returns T:
    return value
end

private function main() returns void:
    print(identity<integer>(42))
    print(identity<string>("freya"))
end
// output:
// 42
// freya
```

---

Previous: [std/tls](tls.md) | Next: [std/testing](testing.md)
