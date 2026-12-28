# std/env

Environment and platform identity. Reading a variable is
the `env` builtin; setting one and naming the platform are
explicit imports, because they observe and change process
state every later read sees.

```text
IMPORT std::env FROM std AS env
```

| Function | Type | Semantics |
| --- | --- | --- |
| `set(name, value)` | `void` | Sets an environment variable for this process. |
| `os()` | `string` | The operating system by its documented name: `"windows"`, `"macos"`, `"linux"`, `"freebsd"`, `"netbsd"`, `"openbsd"`, or `"dragonfly"`; `"unknown"` on a platform with no documented name. Branch on this instead of probing variables only some platforms set. |
| `arch()` | `string` | The CPU architecture by its documented name: `"x86_64"`, `"aarch64"`, `"x86"`, `"arm"`, or `"riscv64"`; `"unknown"` otherwise. |

```freya run
IMPORT std::env FROM std AS env

PRIVATE FUNCTION main() RETURNS void:
    env::set("FREYA_EXAMPLE_MODE", "on")
    print(env("FREYA_EXAMPLE_MODE").value_or("off"))
    print(env::os() NOT EQUAL EMPTY STRING)
    print(env::arch() NOT EQUAL EMPTY STRING)
END FUNCTION main
```

**Results**

```text
on
true
true
```

---

Previous: [std/ffi](ffi.md) | Next: [std/process](process.md)
