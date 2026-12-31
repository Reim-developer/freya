# std/io

Standard input. Output is the `print` builtin; reading a line
is an explicit import, so a program that never reads stdin
says so in its imports.

```text
FROM std IMPORT io
```

| Function | Type | Semantics |
| --- | --- | --- |
| `read_line()` | `Maybe OF string` | One stdin line without its terminator. LF, CRLF, and CR each terminate a line. `None` at end of input; a final line without a terminator is `Some`, and an empty line is `Some(EMPTY STRING)`. Invalid UTF-8 input is a runtime error. |

```freya check
FROM std IMPORT io

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    MATCH io::read_line():
        CASE Some(IMMUTABLE VALUE line):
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
