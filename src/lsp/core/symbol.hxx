#ifndef FREYA_LSP_SYMBOL_HXX
#define FREYA_LSP_SYMBOL_HXX

#include <cstddef>
#include <string>
#include <vector>

namespace freya::lsp {

/* The symbol model every feature shares, extracted from the
   real AST by the analysis layer. A Symbol is a declaration;
   a Reference is one name occurrence. Ranges are byte
   offsets into the file text, converted to LSP positions
   only at the protocol boundary. This is the contract that
   keeps LSP code out of the compiler's internal headers:
   analysis consumes FreyaProgram, features consume this. */

enum class SymbolKind {
    Function,
    Method,
    Struct,
    Class,
    Enum,
    EnumVariant,
    Trait,
    Field,
    Property,
    Constant,
    Alias,
    Annotation,
    Module,
    Parameter,
    Variable,
    TypeParameter,
    Implement,
};

struct ByteRange {
    std::size_t offset = 0;
    std::size_t length = 0;
    bool contains(std::size_t at) const {
        return at >= offset && at < offset + length;
    }
    bool empty() const { return length == 0; }
};

struct Symbol {
    std::string name;
    SymbolKind kind = SymbolKind::Variable;
    std::string uri;
    ByteRange nameRange;
    ByteRange fullRange;
    /* Signature or declaration line, for hover and completion.
       A member detail carries its enclosing declaration
       header (structure, trait, implement, class) on the
       line before the member line, so generic bounds and
       the implement receiver and trait stay visible. */
    std::string detail;
    /* One-line callable signature for signature help: the
       declaration line without annotations or the enclosing
       header. Empty for non-callables. */
    std::string signature;
    /* Doc comment text above the declaration, when present. */
    std::string documentation;
    /* Enclosing declaration name: struct of a field, function
       of a local, enum of a variant. Empty at top level. */
    std::string container;
    /* Declared type name for locals, parameters, and fields;
       receiver type for methods. Drives member completion. */
    std::string typeName;
    /* Implement method receiver pattern in rendered form,
       such as "SHARED ARRAY OF T", with the implement type
       parameter names that may bind during member lookup.
       Empty for declarations that are not implement methods. */
    std::string receiverPattern;
    std::vector<std::string> receiverTypeParams;
    bool isPublic = false;
    /* Visibility tier as written: 0 PRIVATE, 1 PUBLIC,
       2 EXPORT, -1 when the declaration carries none
       (implement blocks, variants, locals). isPublic is
       tier >= 1, the access question; detail and the
       signature fingerprint need the exact tier. */
    int visibility = -1;
    /* Byte offset of the enclosing declaration (structure,
       enumeration, trait, class, implement block), or 0.
       Identity, not the container name: a member name may
       equal another container name. */
    std::size_t parentOffset = 0;
    /* A trait method signature or foreign/native
       declaration has no body and no named END. */
    bool hasBody = true;
    bool isStatic = false;
    bool isAsync = false;
    /* One member of an explicit overload set: hover,
       references, rename, and completion treat the set as
       one name with several signatures. */
    bool isOverload = false;
    bool isMutable = false;
    /* Reference binding, parameter, or field: the name aliases
       a place; isMutable then governs rebinding only. */
    bool isReference = false;
    /* typeName came from the initializer, not an annotation:
       an inlay hint may show it, hover states it as inferred. */
    bool typeIsInferred = false;
    /* Parameter names and rendered parameters (binding
       mode, name, type, default, variadic marker) for
       functions, methods, and function-typed bindings, in
       order, for signature help and inlay hints. */
    std::vector<std::string> parameterNames;
    std::vector<std::string> parameterTypes;
    std::string returnType;
    /* Scope identity for locals: the byte offset of the
       enclosing function declaration, or 0 at top level.
       Two locals with one name in different functions are
       different symbols; shadowing inside one function is
       resolved by nearest preceding declaration. */
    std::size_t scopeOffset = 0;
    /* Offset from which a local binding is visible: after
       its initializer, so `variable value: integer = value + 1` reads the
       outer value on the right. Zero means the name itself. */
    std::size_t visibleFrom = 0;
};

enum class ReferenceRole {
    Name,       /* plain identifier use */
    Call,       /* callee */
    Type,       /* type position */
    Field,      /* after a dot */
    Method,     /* method call after a dot */
    Variant,    /* Enum::Variant */
    Qualified,  /* alias::name or Type::name */
};

struct Reference {
    std::string name;
    std::string uri;
    ByteRange range;
    ReferenceRole role = ReferenceRole::Name;
    /* Qualifier before "::", or empty. For Field and Method
       this is the receiver variable name when the receiver
       is a plain name, else empty. */
    std::string qualifier;
    std::size_t scopeOffset = 0;
    /* Call arguments as byte ranges, for inlay hints and
       signature help. Empty for non-calls. */
    std::vector<ByteRange> argumentRanges;
    /* True when the argument at the same index is a plain
       name identical to its text, so a parameter hint would
       repeat it. Filled by analysis. */
    std::vector<std::string> argumentNames;
    /* Parallel to argumentRanges: the argument was written
       with an explicit name, so no hint is needed. */
    std::vector<bool> argumentNamed;
    /* Rendered receiver type for Field and Method when
       analysis could determine it from the receiver
       expression, not only a plain local name: a call
       result, a field, a construction, a literal. Empty
       when unknown; resolution then falls back to the
       qualifier name and, failing that, reports every
       candidate instead of guessing one. */
    std::string receiverType;
    /* Same-file declaration identity for occurrences the
       syntax binds directly, such as the name in a named
       END: the declaration name offset. Zero means resolve
       by name, scope, and container as usual. */
    std::size_t targetOffset = 0;
};

struct Import {
    /* One FROM ... IMPORT item: path is the written parent
       ("std", "std::build", "core::net"), itemName the name
       after IMPORT, and alias the bound name (the AS alias,
       or itemName itself). The item names a declaration of
       the parent module or a submodule under it; which one
       is the loader's resolution, so target lookup tries
       path::itemName first and then path. */
    std::string path;
    std::string crateName;
    std::string itemName;
    std::string alias;
    ByteRange range; /* the AS alias, or the item name */
    bool isPublic = false;
    int visibility = -1; /* 0 PRIVATE, 1 PUBLIC, 2 EXPORT */
    bool synthetic = false;
};

/* Everything one file contributes to the index. */
struct FileSymbols {
    std::string uri;
    std::string path; /* filesystem path, empty for non-file URIs */
    std::vector<Symbol> symbols;
    std::vector<Reference> references;
    std::vector<Import> imports;
    /* Declaration bindings from FROM ... IMPORT items,
       re-exported when isPublic. */
    struct Use {
        /* The bound name, matching the Import entry. */
        std::string moduleAlias;
        /* The written parent path the item is named from. */
        std::string fromPath;
        std::string name;
        std::string asName;
        bool isPublic = false;
        int visibility = -1;
        ByteRange range;
    };
    std::vector<Use> uses;
    /* Lexical scopes: function, lambda, and block scopes
       with their parent, so a binding declared in a match
       arm, select arm, loop, or anonymous function is not
       visible after it. Ranges are byte offsets; the end
       is where the next sibling statement begins, or the
       end of the enclosing declaration. */
    struct Scope {
        std::size_t id = 0;
        std::size_t parent = 0;
        std::size_t start = 0;
        std::size_t end = 0;
        int depth = 0;
    };
    std::vector<Scope> scopes;
    /* Inlay hints naming what an AUTO CAPTURE anonymous
       function actually captures, at the end of its capture
       list. */
    struct CaptureHint {
        std::size_t offset = 0;
        std::string label;
    };
    std::vector<CaptureHint> captureHints;
};

int lspSymbolKind(SymbolKind kind);
const char *symbolKindName(SymbolKind kind);

} // namespace freya::lsp

#endif
