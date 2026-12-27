#ifndef FREYA_LSP_FEATURES_INTERNAL_HXX
#define FREYA_LSP_FEATURES_INTERNAL_HXX

#include <algorithm>
#include <cctype>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "lsp/features/features.hxx"

namespace freya::lsp::detail {


inline bool identChar(char ch) {
    return std::isalnum(static_cast<unsigned char>(ch)) || ch == '_';
}

inline std::string wordAt(const std::string &text, std::size_t offset,
                   ByteRange &range) {
    if (offset > text.size()) {
        offset = text.size();
    }
    std::size_t start = offset;
    while (start > 0 && identChar(text[start - 1])) {
        start--;
    }
    std::size_t end = offset;
    while (end < text.size() && identChar(text[end])) {
        end++;
    }
    range = {start, end - start};
    return text.substr(start, end - start);
}

inline bool containsCursor(ByteRange range, std::size_t offset) {
    return range.contains(offset) ||
           (range.length > 0 && offset == range.offset + range.length);
}

inline const std::vector<std::string> &keywords() {
    static const std::vector<std::string> words = {
        "and", "annotation", "annotations", "as", "asynchronous",
        "await", "break", "class",
        "constant", "continue", "defer", "else", "end",
        "enumeration", "false", "field", "foreign", "for", "function",
        "generator", "generic", "if", "implement", "import",
        "in",
        "constructor", "macro", "match", "mutable", "new", "not",
        "native", "overload",
        "or", "private", "property", "public", "return", "returns",
        "self", "shadow",
        "static", "structure",
        "trait",
        "true", "type", "unsafe", "use", "using", "variable",
        "where", "while", "yield",
    };
    return words;
}

struct Builtin {
    const char *name;
    const char *detail;
};

inline const std::vector<Builtin> &builtins() {
    static const std::vector<Builtin> items = {
        {"print", "function print(value) returns void"},
        {"len", "function len(value) returns integer"},
        {"integer", "function integer(value) returns integer"},
        {"i32", "function i32(value) returns i32"},
        {"u32", "function u32(value) returns u32"},
        {"u64", "function u64(value) returns u64"},
        {"float", "function float(value) returns float"},
        {"f32", "function f32(value) returns f32"},
        {"character", "function character(value) returns character"},
        {"abs", "function abs(value) returns value"},
        {"min", "function min(a, b) returns value"},
        {"max", "function max(a, b) returns value"},
        {"sqrt", "function sqrt(value: float) returns float"},
        {"floor", "function floor(value: float) returns float"},
        {"ceil", "function ceil(value: float) returns float"},
        {"pow", "function pow(base: float, exponent: float) returns float"},
        {"assert", "function assert(condition: boolean) returns void"},
        {"assert_eq", "function assert_eq(actual, expected) returns void"},
        {"assert_ne", "function assert_ne(actual, expected) returns void"},
        {"assert_true", "function assert_true(condition: boolean) returns void"},
        {"assert_false",
         "function assert_false(condition: boolean) returns void"},
        {"args", "function args() returns string[]"},
        {"env", "function env(name: string) returns Option<string>"},
        {"exit", "function exit(code: integer) returns void"},
        {"block_on", "function block_on(future: Future<T>) returns T"},
        {"spawn", "function spawn(future: Future<T>) returns Task<T>"},
        {"Channel", "new Channel<T>(capacity: integer) returns Channel<T>; new Channel<T>(capacity: unbounded) returns Channel<T>"},
        {"thread_spawn",
         "function thread_spawn(work: Function() returns T) returns JoinHandle<T>"},
    };
    return items;
}

inline const std::vector<Builtin> &builtinAnnotations() {
    static const std::vector<Builtin> items = {
        {"deprecated",
         "@deprecated::warning(since, reason, replacement)"},
        {"must_use", "@must_use(reason)"},
        {"inline", "@inline"},
        {"noinline", "@noinline"},
        {"annotations", "@annotations[...]"},
    };
    return items;
}

inline const std::vector<std::string> &builtinTypes() {
    static const std::vector<std::string> types = {
        "boolean", "character", "f32", "float", "i32", "integer", "pointer",
        "range", "string", "u32", "u64", "void", "Option",
        "Result", "Map", "Set", "Iterator", "Future", "Task",
        "Channel", "JoinHandle", "Callback", "Pair", "Function",
    };
    return types;
}

inline bool isBuiltinName(const std::string &name) {
    for (const Builtin &builtin : builtins()) {
        if (name == builtin.name) {
            return true;
        }
    }
    return false;
}

inline std::string baseOf(const std::string &rendered) {
    std::string name = rendered;
    std::size_t cut = name.find_first_of("<[(");
    if (cut != std::string::npos) {
        name = name.substr(0, cut);
    }
    std::size_t colon = name.rfind("::");
    if (colon != std::string::npos) {
        name = name.substr(colon + 2);
    }
    if (name.starts_with("dynamic ")) {
        name = name.substr(4);
    }
    return name;
}


struct FeatureResolver {
    Features &features;
    Index &index;

    explicit FeatureResolver(Features &owner)
        : features(owner), index(owner.index_) {}

    /* Per-snapshot symbol indexes, built once per resolver.
       Semantic tokens and inlay hints resolve every
       reference in the file; scanning every symbol per
       reference made those requests quadratic in the
       declaration count. The cached snapshot is held so
       its address cannot be reused by another snapshot
       while the resolver lives. */
    struct SnapshotIndex {
        std::shared_ptr<const ParsedAst> snapshot;
        std::unordered_map<std::string, std::vector<std::size_t>>
            topLevel;
        std::unordered_map<std::string, std::vector<std::size_t>>
            locals;
        std::unordered_map<std::string, std::vector<std::size_t>>
            members;
        std::unordered_map<std::string, std::vector<std::size_t>>
            membersAnyContainer;
        std::unordered_map<std::string, std::size_t> modules;
    };
    std::unordered_map<const ParsedAst *,
                       std::unique_ptr<SnapshotIndex>>
        snapshotIndexes;

    SnapshotIndex &indexFor(
        const std::shared_ptr<const ParsedAst> &snapshot) {
        auto found = snapshotIndexes.find(snapshot.get());
        if (found != snapshotIndexes.end()) {
            return *found->second;
        }
        auto built = std::make_unique<SnapshotIndex>();
        built->snapshot = snapshot;
        const auto &symbols = snapshot->file().symbols;
        for (std::size_t i = 0; i < symbols.size(); i++) {
            const Symbol &symbol = symbols[i];
            if (symbol.scopeOffset == 0 &&
                symbol.container.empty() &&
                symbol.kind != SymbolKind::Module) {
                built->topLevel[symbol.name].push_back(i);
            }
            if (symbol.kind == SymbolKind::Variable ||
                symbol.kind == SymbolKind::Parameter ||
                symbol.kind == SymbolKind::TypeParameter) {
                built->locals[std::to_string(symbol.scopeOffset) +
                              '\x1f' + symbol.name]
                    .push_back(i);
            }
            if (symbol.scopeOffset == 0 &&
                !symbol.container.empty()) {
                built->members[symbol.container + '\x1f' +
                               symbol.name]
                    .push_back(i);
                built->membersAnyContainer[symbol.name]
                    .push_back(i);
            }
            if (symbol.kind == SymbolKind::Module) {
                built->modules.emplace(symbol.name, i);
            }
        }
        SnapshotIndex &result = *built;
        snapshotIndexes.emplace(snapshot.get(), std::move(built));
        return result;
    }

    const Symbol *declAt(const ParsedAst &snapshot,
                         std::size_t offset) const {
        const Symbol *best = nullptr;
        for (const Symbol &symbol : snapshot.file().symbols) {
            if (containsCursor(symbol.nameRange, offset)) {
                if (best == nullptr ||
                    symbol.nameRange.length < best->nameRange.length) {
                    best = &symbol;
                }
            }
        }
        return best;
    }

    const Reference *refAt(const ParsedAst &snapshot,
                           std::size_t offset) const {
        const Reference *best = nullptr;
        for (const Reference &ref : snapshot.file().references) {
            if (containsCursor(ref.range, offset)) {
                if (best == nullptr ||
                    ref.range.length < best->range.length) {
                    best = &ref;
                }
            }
        }
        return best;
    }

    const Import *importNamed(const ParsedAst &snapshot,
                              const std::string &alias) const {
        for (const Import &import : snapshot.file().imports) {
            if (import.alias == alias) {
                return &import;
            }
        }
        return nullptr;
    }

    std::shared_ptr<const ParsedAst> importTarget(
        const ParsedAst &snapshot, const std::string &alias) {
        const Import *import = importNamed(snapshot, alias);
        if (import == nullptr) {
            return nullptr;
        }
        std::string path =
            index.resolveImport(snapshot.path(), import->path);
        if (path.empty()) {
            return nullptr;
        }
        return index.loadPath(path);
    }

    /* Top-level declaration in one file, following public use
       re-exports. Depth-bounded against use cycles. */
    std::vector<Symbol> topLevelIn(
        const std::shared_ptr<const ParsedAst> &snapshot,
        const std::string &name, int depth = 0) {
        std::vector<Symbol> result;
        if (snapshot == nullptr || depth > 8) {
            return result;
        }
        SnapshotIndex &built = indexFor(snapshot);
        auto found = built.topLevel.find(name);
        if (found != built.topLevel.end()) {
            for (std::size_t at : found->second) {
                result.push_back(snapshot->file().symbols[at]);
            }
        }
        if (!result.empty()) {
            return result;
        }
        for (const auto &use : snapshot->file().uses) {
            if (use.asName == name) {
                auto target =
                    importTarget(*snapshot, use.moduleAlias);
                auto reexported =
                    topLevelIn(target, use.name, depth + 1);
                result.insert(result.end(), reexported.begin(),
                              reexported.end());
            }
        }
        return result;
    }

    std::vector<Symbol> membersNamed(const std::string &container,
                                     const std::string &name,
                                     bool anyContainer) {
        std::vector<Symbol> result;
        for (const auto &file : index.allFiles()) {
            SnapshotIndex &built = indexFor(file);
            const auto &table = anyContainer
                                    ? built.membersAnyContainer
                                    : built.members;
            auto found = table.find(anyContainer
                                        ? name
                                        : container + '\x1f' + name);
            if (found == table.end()) {
                continue;
            }
            for (std::size_t at : found->second) {
                result.push_back(file->file().symbols[at]);
            }
        }
        return result;
    }

    const Symbol *localNamed(
        const std::shared_ptr<const ParsedAst> &snapshot,
        const std::string &name, std::size_t scope,
        std::size_t before) {
        const Symbol *best = nullptr;
        SnapshotIndex &built = indexFor(snapshot);
        auto found = built.locals.find(std::to_string(scope) +
                                       '\x1f' + name);
        if (found == built.locals.end()) {
            return nullptr;
        }
        for (std::size_t at : found->second) {
            const Symbol &symbol = snapshot->file().symbols[at];
            if ((symbol.visibleFrom == 0
                     ? symbol.nameRange.offset
                     : symbol.visibleFrom) > before) {
                continue;
            }
            if (best == nullptr ||
                symbol.nameRange.offset > best->nameRange.offset) {
                best = &symbol;
            }
        }
        return best;
    }

    std::string receiverType(
        const std::shared_ptr<const ParsedAst> &snapshot,
        const Reference &ref) {
        if (ref.qualifier.empty()) {
            return "";
        }
        const Symbol *local = localNamed(snapshot, ref.qualifier,
                                         ref.scopeOffset,
                                         ref.range.offset);
        if (local != nullptr && !local->typeName.empty()) {
            return baseOf(local->typeName);
        }
        /* A type name used as receiver: Type::member and
           Type.member both land here. */
        return ref.qualifier;
    }

    std::vector<Symbol> resolve(
        const std::shared_ptr<const ParsedAst> &snapshot,
        const Reference &ref) {
        std::vector<Symbol> result;
        if (snapshot == nullptr) {
            return result;
        }
        /* alias::name */
        if (!ref.qualifier.empty() &&
            importNamed(*snapshot, ref.qualifier) != nullptr &&
            ref.role != ReferenceRole::Field &&
            ref.role != ReferenceRole::Method) {
            auto target = importTarget(*snapshot, ref.qualifier);
            result = topLevelIn(target, ref.name);
            if (!result.empty()) {
                return result;
            }
        }
        if (ref.role == ReferenceRole::Field ||
            ref.role == ReferenceRole::Method) {
            std::string receiver = receiverType(snapshot, ref);
            if (!receiver.empty()) {
                result = membersNamed(receiver, ref.name, false);
                if (!result.empty()) {
                    return result;
                }
            }
            return membersNamed("", ref.name, true);
        }
        if (ref.role == ReferenceRole::Variant ||
            (ref.role == ReferenceRole::Qualified &&
             !ref.qualifier.empty()) ||
            (ref.role == ReferenceRole::Call &&
             !ref.qualifier.empty())) {
            result = membersNamed(ref.qualifier, ref.name, false);
            if (!result.empty()) {
                return result;
            }
            /* Enum::Variant where the enum lives in an imported
               file reached as alias::Enum::Variant: the member
               reference only carries the enum name. */
            if (ref.role == ReferenceRole::Variant ||
                ref.role == ReferenceRole::Call) {
                return membersNamed("", ref.name, true);
            }
        }
        if (ref.role == ReferenceRole::Qualified) {
            /* The qualifier itself: a module alias or a type. */
            {
                SnapshotIndex &built = indexFor(snapshot);
                auto found = built.modules.find(ref.name);
                if (found != built.modules.end()) {
                    result.push_back(
                        snapshot->file().symbols[found->second]);
                    return result;
                }
            }
            result = topLevelIn(snapshot, ref.name);
            if (!result.empty()) {
                return result;
            }
            for (const Import &import : snapshot->file().imports) {
                auto target = importTarget(*snapshot, import.alias);
                result = topLevelIn(target, ref.name);
                if (!result.empty()) {
                    return result;
                }
            }
            return result;
        }
        /* Plain name: local, then top level, then use. */
        if (const Symbol *local =
                localNamed(snapshot, ref.name, ref.scopeOffset,
                           ref.range.offset)) {
            result.push_back(*local);
            return result;
        }
        result = topLevelIn(snapshot, ref.name);
        if (!result.empty()) {
            return result;
        }
        {
            SnapshotIndex &built = indexFor(snapshot);
            auto found = built.modules.find(ref.name);
            if (found != built.modules.end()) {
                result.push_back(
                    snapshot->file().symbols[found->second]);
                return result;
            }
        }
        return result;
    }

    struct Occurrence {
        std::string name;
        ByteRange range;
        std::vector<Symbol> declarations;
        bool isDeclaration = false;
    };

    Occurrence occurrenceAt(
        const std::shared_ptr<const ParsedAst> &snapshot,
        std::size_t offset) {
        Occurrence occurrence;
        if (snapshot == nullptr) {
            return occurrence;
        }
        if (const Symbol *decl = declAt(*snapshot, offset)) {
            occurrence.name = decl->name;
            occurrence.range = decl->nameRange;
            occurrence.declarations = {*decl};
            occurrence.isDeclaration = true;
            return occurrence;
        }
        if (const Reference *ref = refAt(*snapshot, offset)) {
            occurrence.name = ref->name;
            occurrence.range = ref->range;
            occurrence.declarations = resolve(snapshot, *ref);
            return occurrence;
        }
        occurrence.name = wordAt(snapshot->text(), offset,
                                 occurrence.range);
        return occurrence;
    }

    /* Every member of decl's overload set across the index:
       same name, kind, container, and static category. A
       plain declaration is its own set of one. */
    std::vector<Symbol> overloadSet(const Symbol &decl) {
        std::vector<Symbol> result;
        if (!decl.isOverload) {
            result.push_back(decl);
            return result;
        }
        for (const auto &file : index.allFiles()) {
            for (const Symbol &symbol : file->file().symbols) {
                if (symbol.isOverload &&
                    symbol.name == decl.name &&
                    symbol.kind == decl.kind &&
                    symbol.container == decl.container &&
                    symbol.isStatic == decl.isStatic &&
                    symbol.scopeOffset == 0) {
                    result.push_back(symbol);
                }
            }
        }
        if (result.empty()) {
            result.push_back(decl);
        }
        return result;
    }

    static bool sameDecl(const Symbol &left, const Symbol &right) {
        return left.uri == right.uri && left.name == right.name &&
               left.nameRange.offset == right.nameRange.offset;
    }

    /* Every reference in the merged index that resolves to
       decl. Prefiltered by name; locals stay in their file. */
    std::vector<std::pair<std::shared_ptr<const ParsedAst>,
                          Reference>>
    referencesTo(const Symbol &decl) {
        std::vector<std::pair<std::shared_ptr<const ParsedAst>,
                              Reference>> result;
        bool local = decl.scopeOffset != 0;
        for (const auto &file : index.allFiles()) {
            if (local && file->uri() != decl.uri) {
                continue;
            }
            for (const Reference &ref : file->file().references) {
                if (ref.name != decl.name) {
                    continue;
                }
                for (const Symbol &candidate : resolve(file, ref)) {
                    if (sameDecl(candidate, decl)) {
                        result.emplace_back(file, ref);
                        break;
                    }
                }
            }
        }
        std::sort(result.begin(), result.end(),
                  [](const auto &left, const auto &right) {
                      if (left.first->uri() != right.first->uri()) {
                          return left.first->uri() <
                                 right.first->uri();
                      }
                      return left.second.range.offset <
                             right.second.range.offset;
                  });
        return result;
    }
};


} // namespace freya::lsp::detail

#endif
