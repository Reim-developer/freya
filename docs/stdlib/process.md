# std/process

Child processes. Exiting and reading argv are the `exit`
and `args` builtins; running another program is an
explicit import.

```text
import std::process from std as process
```

| Function | Type | Semantics |
| --- | --- | --- |
| `run_shell(command)` | `Result<int, string>` | Runs a shell command and waits for it; `Ok` is the system status. The command is one shell string, with everything that implies: quote untrusted input yourself, or do not put it in the string at all. |

```freya check
import std::process from std as process

private function main() -> void:
    match process::run_shell("echo freya"):
        Ok(status):
            print(status)
        end
        Err(message):
            print(message)
        end
    end
end
```

---

Previous: [std/env](env.md) | Next: [std/crypto](crypto.md)
