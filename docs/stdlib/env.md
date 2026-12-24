# std/env

Environment mutation. Reading a variable is the `env`
builtin; setting one is an explicit import, because it changes
process state every later read observes.

```text
import std::env from std as env
```

| Function | Type | Semantics |
| --- | --- | --- |
| `set(name, value)` | `void` | Sets an environment variable for this process. |

```freya run
import std::env from std as env

private function main() -> void:
    env::set("FREYA_EXAMPLE_MODE", "on")
    print(env("FREYA_EXAMPLE_MODE").unwrap_or("off"))
end
// output:
// on
```

---

Previous: [std/ffi](ffi.md) | Next: [std/process](process.md)
