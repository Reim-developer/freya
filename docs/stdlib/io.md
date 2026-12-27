# std/io

Standard input. Output is the `print` builtin; reading a line
is an explicit import, so a program that never reads stdin
says so in its imports.

```text
import std::io from std as io
```

| Function | Type | Semantics |
| --- | --- | --- |
| `read_line()` | `Option<string>` | One stdin line without its terminator. LF, CRLF, and CR each terminate a line. `None` at end of input; a final line without a terminator is `Some`, and an empty line is `Some("")`. Invalid UTF-8 input is a runtime error. |

```freya check
import std::io from std as io

private function main() returns void:
    match io::read_line():
        case Some(line):
            print(line)
        end
        case None:
            print("end of input")
        end
    end
end
```

---

Previous: [std/fs](fs.md) | Next: [std/asynchronous](asynchronous.md)
