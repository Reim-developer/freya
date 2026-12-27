# std/path

Lexical path utilities, written in Freya. Both `/` and `\` are
treated as separators on input; `join` and `normalize` emit `/`.
These functions never touch the filesystem.

```text
import std::path from std as path
```

| Function | Semantics |
| --- | --- |
| `basename(path: string) returns string` | Final component: `basename("a/b/c.txt")` is `"c.txt"`. A trailing separator is ignored; the root has an empty basename. |
| `dirname(path: string) returns string` | Everything before the final component: `dirname("a/b")` is `"a"`, `dirname("b")` is `"."`, `dirname("/b")` is `"/"`. |
| `extension(path: string) returns string` | Extension without the dot, or `""` when there is none. A leading dot in the basename does not start an extension. |
| `stem(path: string) returns string` | Basename without its extension. |
| `is_absolute(path: string) returns boolean` | Whether the path starts with a separator or a Windows drive form such as `C:/...`. |
| `join(left: string, right: string) returns string` | Joins with `/`. An absolute right side replaces the left; an empty side yields the other. |
| `normalize(path: string) returns string` | Lexical normalization: `.` components drop, `..` cancels a preceding normal component and is kept only when it would escape a relative path. The result uses `/`; an empty relative result is `"."`. |

```freya run
import std::path from std as path

private function main() returns void:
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
end
// output:
// c.txt
// a/b
// .
// txt
// c
// true
// false
// a/b/c.txt
// /c.txt
// a/c
// ../a
```

---

Previous: [std/reflect](reflect.md) | Next: [std/random](random.md)
