# std/path

Lexical path utilities, written in Freya. Both `/` and `\` are
treated as separators on input; `join` and `normalize` emit `/`.
These functions never touch the filesystem.

```text
FROM std IMPORT path
```

| Function | Semantics |
| --- | --- |
| `basename(IMMUTABLE VALUE path: string) RETURNS IMMUTABLE VALUE string` | Final component: `basename("a/b/c.txt")` is `"c.txt"`. A trailing separator is ignored; the root has an empty basename. |
| `dirname(IMMUTABLE VALUE path: string) RETURNS IMMUTABLE VALUE string` | Everything before the final component: `dirname("a/b")` is `"a"`, `dirname("b")` is `"."`, `dirname("/b")` is `"/"`. |
| `extension(IMMUTABLE VALUE path: string) RETURNS IMMUTABLE VALUE string` | Extension without the dot, or `EMPTY STRING` when there is none. A leading dot in the basename does not start an extension. |
| `stem(IMMUTABLE VALUE path: string) RETURNS IMMUTABLE VALUE string` | Basename without its extension. |
| `is_absolute(IMMUTABLE VALUE path: string) RETURNS IMMUTABLE VALUE boolean` | Whether the path starts with a separator or a Windows drive form such as `C:/...`. |
| `join(IMMUTABLE VALUE left: string, IMMUTABLE VALUE right: string) RETURNS IMMUTABLE VALUE string` | Joins with `/`. An absolute right side replaces the left; an empty side yields the other. |
| `normalize(IMMUTABLE VALUE path: string) RETURNS IMMUTABLE VALUE string` | Lexical normalization: `.` components drop, `..` cancels a preceding normal component and is kept only when it would escape a relative path. The result uses `/`; an empty relative result is `"."`. |

```freya run
FROM std IMPORT path

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
    print(path::basename("a/b/c.txt"))
    print(path::dirname("a/b/c.txt"))
    print(path::dirname("b"))
    print(path::extension("a/b/c.txt"))
    print(path::stem("a/b/c.txt"))
    print(path::is_absolute("/a/b"))
    print(path::is_absolute("a/b"))
    print(path::join("a/b", "c.txt"))
    print(path::join("a/b", "/c.txt"))
    print(path::normalize("a/./b/../c"))
    print(path::normalize("../a"))
END FUNCTION main
```

**Results**

```text
c.txt
a/b
.
txt
c
true
false
a/b/c.txt
/c.txt
a/c
../a
```

---

Previous: [std/reflect](reflect.md) | Next: [std/random](random.md)
