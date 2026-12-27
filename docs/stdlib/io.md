# std/io

Standard input. Output is the `print` builtin; reading a line
is an explicit import, so a program that never reads stdin
says so in its imports.

```text
IMPORT std::io FROM std AS io
```

| Function | Type | Semantics |
| --- | --- | --- |
| `read_line()` | `Maybe OF string` | One stdin line without its terminator. LF, CRLF, and CR each terminate a line. `None` at end of input; a final line without a terminator is `Some`, and an empty line is `Some("")`. Invalid UTF-8 input is a runtime error. |

```freya check
IMPORT std::io FROM std AS io

PRIVATE FUNCTION main() RETURNS void:
    MATCH io::read_line():
        CASE Some(line):
            print(line)
        END
        CASE None:
            print("end of input")
        END
    END
END FUNCTION main
```

---

Previous: [std/fs](fs.md) | Next: [std/asynchronous](asynchronous.md)
