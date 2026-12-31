#ifndef FREYA_LSP_FEATURES_INTERNAL_HXX
#define FREYA_LSP_FEATURES_INTERNAL_HXX

#include <algorithm>
#include <cctype>
#include <memory>
#include <optional>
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
        "ABSENT", "AFTER", "AND", "ANNOTATION", "ANNOTATIONS",
        "ANONYMOUS", "ARRAY", "AS", "ASYNCHRONOUS", "AT", "AUTO",
        "AWAIT", "BIND", "BREAK", "CAPTURE", "CASE", "CHOOSE", "CLASS",
        "COMMENT", "CONSTANT", "CONSTRUCTOR", "CONTINUE",
        "DEFAULT", "DEFER", "DESCRIPTION", "DIV", "DO", "DYNAMIC", "ELSE", "END",
        "ENUMERATION", "EQUAL", "ERROR", "EXAMPLE", "FALSE", "FIELD",
        "FOREIGN", "FOR", "FROM", "FUNCTION", "GENERATOR",
        "GENERIC", "GREATER", "IDENTICAL", "IF", "IMPLEMENT",
        "IMMUTABLE", "IMPORT", "IN", "LESS", "LIBRARY", "MATCH",
        "MUTABLE",
        "NEW", "NOT",
        "EMPTY", "EXPORT", "NATIVE", "NOTHING", "OF", "OTHERWISE", "OVERLOAD",
        "OR", "PRIVATE",
        "PROPERTY", "PUBLIC", "REFERENCE", "RETURN",
        "RETURNS", "SELECT", "SELF", "SETUP", "SHADOW", "SHARED", "STATIC",
        "STRING", "STRUCTURE", "SYMBOL", "TEARDOWN", "TEST",
        "THAN", "THEN", "TO", "TRAIT", "TRUE", "TYPE", "UNSAFE",
        "USING", "VALUE", "VARIABLE", "WHEN", "WHERE", "WHILE",
        "YIELD",
    };
    return words;
}

struct Builtin {
    const char *name;
    const char *detail;
};

inline const std::vector<Builtin> &builtins() {
    static const std::vector<Builtin> items = {
        {"print", "FUNCTION print(value) RETURNS IMMUTABLE VALUE void"},
        {"len", "FUNCTION len(value) RETURNS IMMUTABLE VALUE integer"},
        {"integer", "FUNCTION integer(value) RETURNS IMMUTABLE VALUE integer"},
        {"i32", "FUNCTION i32(value) RETURNS IMMUTABLE VALUE i32"},
        {"u32", "FUNCTION u32(value) RETURNS IMMUTABLE VALUE u32"},
        {"u64", "FUNCTION u64(value) RETURNS IMMUTABLE VALUE u64"},
        {"float", "FUNCTION float(value) RETURNS IMMUTABLE VALUE float"},
        {"f32", "FUNCTION f32(value) RETURNS IMMUTABLE VALUE f32"},
        {"character", "FUNCTION character(value) RETURNS IMMUTABLE VALUE character"},
        {"abs", "FUNCTION abs(value) RETURNS IMMUTABLE VALUE value"},
        {"min", "FUNCTION min(a, b) RETURNS IMMUTABLE VALUE value"},
        {"max", "FUNCTION max(a, b) RETURNS IMMUTABLE VALUE value"},
        {"sqrt", "FUNCTION sqrt(IMMUTABLE VALUE value: float) RETURNS IMMUTABLE VALUE float"},
        {"floor", "FUNCTION floor(IMMUTABLE VALUE value: float) RETURNS IMMUTABLE VALUE float"},
        {"ceil", "FUNCTION ceil(IMMUTABLE VALUE value: float) RETURNS IMMUTABLE VALUE float"},
        {"pow", "FUNCTION pow(IMMUTABLE VALUE base: float, IMMUTABLE VALUE exponent: float) RETURNS IMMUTABLE VALUE float"},
        {"assert", "FUNCTION assert(IMMUTABLE VALUE condition: boolean) RETURNS IMMUTABLE VALUE void"},
        {"assert_eq", "FUNCTION assert_eq(actual, expected) RETURNS IMMUTABLE VALUE void"},
        {"assert_ne", "FUNCTION assert_ne(actual, expected) RETURNS IMMUTABLE VALUE void"},
        {"assert_true", "FUNCTION assert_true(IMMUTABLE VALUE condition: boolean) RETURNS IMMUTABLE VALUE void"},
        {"assert_false",
         "FUNCTION assert_false(IMMUTABLE VALUE condition: boolean) RETURNS IMMUTABLE VALUE void"},
        {"args", "FUNCTION args() RETURNS IMMUTABLE VALUE ARRAY OF string"},
        {"env", "FUNCTION env(IMMUTABLE VALUE name: string) RETURNS IMMUTABLE VALUE Maybe OF string"},
        {"exit", "FUNCTION exit(IMMUTABLE VALUE code: integer) RETURNS IMMUTABLE VALUE void"},
        {"Channel", "NEW Channel OF T(capacity: integer) RETURNS IMMUTABLE VALUE Channel OF T; NEW Channel OF T(capacity: unbounded) RETURNS IMMUTABLE VALUE Channel OF T"},
        {"thread_spawn",
         "FUNCTION thread_spawn(IMMUTABLE VALUE work: Function() RETURNS IMMUTABLE VALUE T) RETURNS IMMUTABLE VALUE JoinHandle OF T"},
    };
    return items;
}

inline const std::vector<Builtin> &builtinAnnotations() {
    static const std::vector<Builtin> items = {
        {"deprecated",
         "deprecated::warning(since, reason, replacement)"},
        {"must_use", "must_use(reason)"},
        {"inline", "inline()"},
        {"noinline", "noinline()"},
        {"REPRESENTATION",
         "REPRESENTATION(C | PACKED | TRANSPARENT)"},
        {"ANNOTATIONS", "ANNOTATIONS ... END"},
    };
    return items;
}

inline const std::vector<std::string> &builtinTypes() {
    static const std::vector<std::string> types = {
        "boolean", "character", "f32", "float", "i32", "integer", "pointer",
        "range", "string", "u32", "u64", "void", "Maybe",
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



inline std::vector<std::string> typeTokens(
    const std::string &rendered) {
    std::vector<std::string> tokens;
    std::size_t i = 0;
    while (i < rendered.size()) {
        if (identChar(rendered[i])) {
            std::size_t start = i;
            while (i < rendered.size() && identChar(rendered[i])) {
                i++;
            }
            tokens.push_back(rendered.substr(start, i - start));
        } else if (rendered.compare(i, 2, "::") == 0) {
            tokens.push_back("::");
            i += 2;
        } else if (rendered[i] == '(' || rendered[i] == ')' ||
                   rendered[i] == ',') {
            tokens.push_back(rendered.substr(i, 1));
            i++;
        } else {
            i++;
        }
    }
    return tokens;
}

inline bool matchTypeTokens(
    const std::vector<std::string> &pattern, std::size_t at,
    const std::vector<std::string> &receiver, std::size_t pos,
    const std::vector<std::string> &params,
    std::unordered_map<std::string, std::vector<std::string>>
        &bindings) {
    if (at == pattern.size()) {
        return pos == receiver.size();
    }
    bool isParam = false;
    for (const std::string &param : params) {
        if (param == pattern[at]) {
            isParam = true;
            break;
        }
    }
    if (!isParam) {
        return pos < receiver.size() &&
               pattern[at] == receiver[pos] &&
               matchTypeTokens(pattern, at + 1, receiver, pos + 1,
                               params, bindings);
    }
    auto bound = bindings.find(pattern[at]);
    if (bound != bindings.end()) {
        const std::vector<std::string> &want = bound->second;
        if (pos + want.size() > receiver.size()) {
            return false;
        }
        for (std::size_t i = 0; i < want.size(); i++) {
            if (receiver[pos + i] != want[i]) {
                return false;
            }
        }
        return matchTypeTokens(pattern, at + 1, receiver,
                               pos + want.size(), params, bindings);
    }
    /* A parameter binds a balanced type token sequence. Try
       every extent and let the rest of the pattern decide;
       repeated parameters then require the same sequence. */
    for (std::size_t end = pos + 1; end <= receiver.size();
         end++) {
        int depth = 0;
        bool balanced = true;
        for (std::size_t i = pos; i < end; i++) {
            if (receiver[i] == "(") {
                depth++;
            } else if (receiver[i] == ")") {
                depth--;
                if (depth < 0) {
                    balanced = false;
                    break;
                }
            }
        }
        if (!balanced || depth != 0) {
            continue;
        }
        bindings[pattern[at]] = std::vector<std::string>(
            receiver.begin() + static_cast<long>(pos),
            receiver.begin() + static_cast<long>(end));
        if (matchTypeTokens(pattern, at + 1, receiver, end, params,
                            bindings)) {
            return true;
        }
        bindings.erase(pattern[at]);
    }
    return false;
}

/* Rendered type words that never name a declaration: the
   container and sharing forms, the OF/TO/AND connectives,
   function binding modes, primitives, and SELF. Every other
   name in a rendered type resolves to a declaration in the
   file that wrote it, so two modules may each declare one
   alias name for different forms without either expansion
   leaking into the other. */
inline bool isRenderedTypeKeyword(const std::string &name) {
    static const std::vector<std::string> words = {
        "AND", "ARRAY", "Callback", "Channel", "DYNAMIC",
        "Function", "Future", "IMMUTABLE", "Iterator",
        "JoinHandle", "Map", "MUTABLE", "OF", "REFERENCE",
        "RETURNS", "SELF", "SHARED", "Set", "TO", "Task",
        "VALUE", "boolean", "character", "f32", "float",
        "i32", "integer", "pointer", "range", "string",
        "u32", "u64", "void",
    };
    for (const std::string &word : words) {
        if (name == word) {
            return true;
        }
    }
    return false;
}

inline std::string baseContainerOf(const std::string &rendered) {
    std::string name = rendered;
    if (name.starts_with("SHARED DYNAMIC ")) {
        name = name.substr(15);
    } else if (name.starts_with("SHARED ")) {
        name = name.substr(7);
    }
    std::size_t cut = name.find_first_of(" ([<");
    if (cut != std::string::npos) {
        name = name.substr(0, cut);
    }
    std::size_t colon = name.rfind("::");
    if (colon != std::string::npos) {
        name = name.substr(colon + 2);
    }
    return name;
}

inline bool isContainerRendered(const std::string &rendered) {
    return rendered.starts_with("ARRAY OF ") ||
           rendered.starts_with("SHARED ARRAY OF ") ||
           rendered.starts_with("Map OF ") ||
           rendered.starts_with("SHARED Map OF ") ||
           rendered.starts_with("Set OF ") ||
           rendered.starts_with("SHARED Set OF ");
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
        /* The item is a submodule under the written parent
           or a declaration of it: try the submodule path
           first, then the parent module, mirroring the
           loader resolution. */
        std::string path = index.resolveImport(
            snapshot.path(),
            import->path + "::" + import->itemName);
        if (path.empty()) {
            path = index.resolveImport(snapshot.path(),
                                       import->path);
        }
        if (path.empty()) {
            return nullptr;
        }
        return index.loadPath(path);
    }

    /* Top-level declaration in one file, following import
       bindings and re-exports. Depth-bounded against
       import cycles. */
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

    /* One type declaration and the snapshot that declares
       it: the identity a rendered name resolves to. The
       snapshot matters because an alias target is written
       in the declaring file, so nested names resolve
       against that file's imports, not the use site's. */
    struct TypeDecl {
        Symbol symbol;
        std::shared_ptr<const ParsedAst> owner;
    };

    static bool isTypeDeclKind(SymbolKind kind) {
        return kind == SymbolKind::Alias ||
               kind == SymbolKind::Struct ||
               kind == SymbolKind::Class ||
               kind == SymbolKind::Enum ||
               kind == SymbolKind::Trait;
    }

    /* The type declaration `name` names in one file: a
       top-level declaration of that file first, then an
       import binding, following re-exports. Depth-bounded
       against import cycles. */
    std::optional<TypeDecl> typeDeclIn(
        const std::shared_ptr<const ParsedAst> &snapshot,
        const std::string &name, int depth = 0) {
        if (snapshot == nullptr || depth > 8) {
            return std::nullopt;
        }
        SnapshotIndex &built = indexFor(snapshot);
        auto found = built.topLevel.find(name);
        if (found != built.topLevel.end()) {
            for (std::size_t at : found->second) {
                const Symbol &symbol =
                    snapshot->file().symbols[at];
                if (isTypeDeclKind(symbol.kind)) {
                    return TypeDecl{symbol, snapshot};
                }
            }
        }
        for (const auto &use : snapshot->file().uses) {
            if (use.asName == name) {
                auto target =
                    importTarget(*snapshot, use.moduleAlias);
                auto decl =
                    typeDeclIn(target, use.name, depth + 1);
                if (decl.has_value()) {
                    return decl;
                }
            }
        }
        return std::nullopt;
    }

    /* The declaration a qualified chain names in one file:
       the longest leading segment sequence that is an
       import binding of that file is the module, and the
       one remaining segment is the declaration in it. */
    std::optional<TypeDecl> qualifiedTypeDeclIn(
        const std::shared_ptr<const ParsedAst> &snapshot,
        const std::vector<std::string> &segments) {
        if (snapshot == nullptr || segments.size() < 2) {
            return std::nullopt;
        }
        for (std::size_t split = segments.size() - 1;
             split >= 1; split--) {
            std::string qualifier;
            for (std::size_t i = 0; i < split; i++) {
                if (i > 0) {
                    qualifier += "::";
                }
                qualifier += segments[i];
            }
            if (importNamed(*snapshot, qualifier) == nullptr) {
                continue;
            }
            if (split + 1 != segments.size()) {
                return std::nullopt;
            }
            auto target = importTarget(*snapshot, qualifier);
            return typeDeclIn(target, segments.back());
        }
        return std::nullopt;
    }

    static std::string declIdentity(const Symbol &symbol) {
        return "\x1f" "decl:" + symbol.uri + "#" +
               std::to_string(symbol.nameRange.offset);
    }

    void appendDeclTokens(
        const TypeDecl &decl, int depth,
        std::vector<std::string> &visiting,
        std::vector<std::string> &out) {
        std::string identity = declIdentity(decl.symbol);
        if (decl.symbol.kind == SymbolKind::Alias &&
            !decl.symbol.typeName.empty() && depth <= 16) {
            for (const std::string &seen : visiting) {
                if (seen == identity) {
                    out.push_back(identity);
                    return;
                }
            }
            visiting.push_back(identity);
            appendCanonicalTokens(decl.symbol.typeName,
                                  decl.owner, {}, depth + 1,
                                  visiting, out);
            visiting.pop_back();
            return;
        }
        out.push_back(identity);
    }

    /* Canonical token form of one rendered type as written
       in `owner`: keywords and implement parameters stay
       words, every declaration name becomes its identity,
       and an alias expands to its target form in the
       declaring file's context. An unresolvable name stays
       a name token, so identical unknown spellings still
       match and different ones do not. */
    void appendCanonicalTokens(
        const std::string &rendered,
        const std::shared_ptr<const ParsedAst> &owner,
        const std::vector<std::string> &params, int depth,
        std::vector<std::string> &visiting,
        std::vector<std::string> &out) {
        std::vector<std::string> tokens = typeTokens(rendered);
        for (std::size_t i = 0; i < tokens.size(); i++) {
            const std::string &token = tokens[i];
            if (token == "(" || token == ")" || token == ",") {
                out.push_back(token);
                continue;
            }
            if (token == "::") {
                continue;
            }
            /* One qualified chain: ident (:: ident)+ */
            if (i + 2 < tokens.size() &&
                tokens[i + 1] == "::") {
                std::vector<std::string> segments = {token};
                std::size_t at = i;
                while (at + 2 < tokens.size() &&
                       tokens[at + 1] == "::") {
                    segments.push_back(tokens[at + 2]);
                    at += 2;
                }
                auto decl =
                    qualifiedTypeDeclIn(owner, segments);
                if (decl.has_value()) {
                    appendDeclTokens(*decl, depth, visiting,
                                     out);
                } else {
                    std::string written;
                    for (std::size_t k = 0;
                         k < segments.size(); k++) {
                        if (k > 0) {
                            written += "::";
                        }
                        written += segments[k];
                    }
                    out.push_back("\x1f" "name:" + written);
                }
                i = at;
                continue;
            }
            bool isParam = false;
            for (const std::string &param : params) {
                if (param == token) {
                    isParam = true;
                    break;
                }
            }
            if (isParam || isRenderedTypeKeyword(token)) {
                out.push_back(token);
                continue;
            }
            auto decl = typeDeclIn(owner, token);
            if (decl.has_value()) {
                appendDeclTokens(*decl, depth, visiting,
                                 out);
            } else {
                out.push_back("\x1f" "name:" + token);
            }
        }
    }

    std::vector<std::string> canonicalTypeTokens(
        const std::string &rendered,
        const std::shared_ptr<const ParsedAst> &owner,
        const std::vector<std::string> &params) {
        std::vector<std::string> out;
        std::vector<std::string> visiting;
        appendCanonicalTokens(rendered, owner, params, 0,
                              visiting, out);
        return out;
    }

    /* Whole-type alias expansion in rendered form, for the
       container-form and core-method checks that read the
       spelling. The alias resolves in `owner`, the file
       that wrote the type, and its target in the declaring
       file. A SHARED prefix over an alias to a bare
       container expands to the SHARED form of the target. */
    std::string expandAliasType(
        const std::string &rendered,
        const std::shared_ptr<const ParsedAst> &owner,
        int depth = 0) {
        if (depth > 16) {
            return rendered;
        }
        std::string prefix;
        std::string rest = rendered;
        if (rest.starts_with("SHARED ") &&
            !rest.starts_with("SHARED DYNAMIC ")) {
            prefix = "SHARED ";
            rest = rest.substr(7);
        }
        std::vector<std::string> tokens = typeTokens(rest);
        std::vector<std::string> segments;
        bool wholeName = !tokens.empty();
        for (std::size_t i = 0; i < tokens.size() && wholeName;
             i++) {
            if (i % 2 == 0) {
                if (tokens[i] == "(" || tokens[i] == ")" ||
                    tokens[i] == "," || tokens[i] == "::") {
                    wholeName = false;
                } else {
                    segments.push_back(tokens[i]);
                }
            } else if (tokens[i] != "::") {
                wholeName = false;
            }
        }
        if (!wholeName || segments.empty() ||
            (segments.size() == 1 &&
             isRenderedTypeKeyword(segments[0]))) {
            return rendered;
        }
        auto decl = segments.size() == 1
                        ? typeDeclIn(owner, segments[0])
                        : qualifiedTypeDeclIn(owner, segments);
        if (!decl.has_value() ||
            decl->symbol.kind != SymbolKind::Alias ||
            decl->symbol.typeName.empty()) {
            return rendered;
        }
        std::string expanded = expandAliasType(
            decl->symbol.typeName, decl->owner, depth + 1);
        if (prefix.empty() ||
            expanded.starts_with("SHARED ")) {
            return expanded;
        }
        return prefix + expanded;
    }

    /* The receiver form member lookup matches against:
       canonical tokens plus the rendered expansion. Built
       once per lookup, not once per candidate symbol. */
    struct ReceiverForm {
        std::vector<std::string> tokens;
        std::string expanded;
    };

    ReceiverForm receiverForm(
        const std::string &receiver,
        const std::shared_ptr<const ParsedAst> &owner) {
        ReceiverForm form;
        form.tokens = canonicalTypeTokens(receiver, owner, {});
        form.expanded = expandAliasType(receiver, owner);
        return form;
    }

    bool symbolMatchesReceiver(
        const Symbol &symbol, const ReceiverForm &receiver,
        const std::shared_ptr<const ParsedAst> &receiverOwner) {
        std::shared_ptr<const ParsedAst> patternOwner =
            index.findByUri(symbol.uri);
        if (!symbol.receiverPattern.empty()) {
            std::vector<std::string> pattern =
                canonicalTypeTokens(
                    symbol.receiverPattern, patternOwner,
                    symbol.receiverTypeParams);
            std::unordered_map<
                std::string, std::vector<std::string>>
                bindings;
            return matchTypeTokens(
                pattern, 0, receiver.tokens, 0,
                symbol.receiverTypeParams, bindings);
        }
        std::string base = baseContainerOf(receiver.expanded);
        if (symbol.container != base &&
            symbol.container != receiver.expanded) {
            return false;
        }
        /* A named container matches by declaration identity
           when both sides resolve: one module's Point is not
           another module's Point. Builtin containers and
           unresolvable names match by spelling. */
        std::string written = receiver.expanded;
        if (written.starts_with("SHARED DYNAMIC ")) {
            written = written.substr(15);
        } else if (written.starts_with("SHARED ")) {
            written = written.substr(7);
        }
        std::size_t cut = written.find_first_of(" ([<");
        if (cut != std::string::npos) {
            written = written.substr(0, cut);
        }
        std::vector<std::string> segments;
        for (const std::string &token : typeTokens(written)) {
            if (token != "::") {
                segments.push_back(token);
            }
        }
        if (segments.empty() ||
            isRenderedTypeKeyword(segments.back())) {
            return true;
        }
        auto receiverDecl =
            segments.size() == 1
                ? typeDeclIn(receiverOwner, segments[0])
                : qualifiedTypeDeclIn(receiverOwner, segments);
        auto containerDecl =
            typeDeclIn(patternOwner, symbol.container);
        if (!receiverDecl.has_value() ||
            !containerDecl.has_value()) {
            return true;
        }
        return declIdentity(receiverDecl->symbol) ==
               declIdentity(containerDecl->symbol);
    }

    std::vector<Symbol> membersForReceiver(
        const std::string &receiver, const std::string &name,
        const std::shared_ptr<const ParsedAst> &owner) {
        std::vector<Symbol> result;
        ReceiverForm form = receiverForm(receiver, owner);
        for (const auto &file : index.allFiles()) {
            for (const Symbol &symbol : file->file().symbols) {
                if (symbol.scopeOffset == 0 &&
                    !symbol.container.empty() &&
                    symbol.name == name &&
                    symbolMatchesReceiver(symbol, form, owner)) {
                    result.push_back(symbol);
                }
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
            return local->typeName;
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
                result = membersForReceiver(receiver, ref.name,
                                            snapshot);
                if (!result.empty()) {
                    return result;
                }
                /* A known receiver form resolves only against
                   that form: a SHARED container method is not
                   the bare container method, and the reverse. */
                if (isContainerRendered(
                        expandAliasType(receiver, snapshot))) {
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
