#include "lsp/features/features.hxx"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <functional>
#include <map>
#include <set>
#include <utility>

#include "freya/tools.h"
#include "lsp/core/uri.hxx"

#include "lsp/features/features_internal.hxx"
#include "lsp/core/text.hxx"

namespace freya::lsp {
using namespace detail;

namespace {

bool isTopLevelKind(SymbolKind kind) {
    return kind != SymbolKind::Parameter &&
           kind != SymbolKind::Variable &&
           kind != SymbolKind::TypeParameter;
}

} // namespace

JsonBuilder::Value Features::documentSymbols(
    JsonBuilder &json,
    const std::shared_ptr<const ParsedAst> &snapshot,
    bool hierarchical) {
    JsonBuilder::Value result = json.array();
    Document document(snapshot->uri(), snapshot->text(), 0);
    auto rangeOf = [&](ByteRange range) {
        return rangeJson(json, document.rangeOf(range.offset,
                                                range.length,
                                                encoding_));
    };
    std::vector<const Symbol *> symbols;
    for (const Symbol &symbol : snapshot->file().symbols) {
        if (symbol.kind == SymbolKind::Parameter ||
            symbol.kind == SymbolKind::Variable ||
            symbol.kind == SymbolKind::Module) {
            continue;
        }
        /* Top-level and members have scope 0; type
           parameters carry their declaring scope and belong
           as children of that declaration. */
        if (symbol.scopeOffset == 0 ||
            symbol.kind == SymbolKind::TypeParameter) {
            symbols.push_back(&symbol);
        }
    }
    std::sort(symbols.begin(), symbols.end(),
              [](const Symbol *left, const Symbol *right) {
                  if (left->fullRange.offset !=
                      right->fullRange.offset)
                      return left->fullRange.offset <
                             right->fullRange.offset;
                  return left->nameRange.offset <
                         right->nameRange.offset;
              });
    auto containerName = [&](const Symbol *symbol) {
        if (!symbol->container.empty()) return symbol->container;
        return std::string();
    };
    if (!hierarchical) {
        for (const Symbol *symbol : symbols) {
            JsonBuilder::Value item = json.object();
            json.add(item, "name", json.string(symbol->name));
            json.add(item, "kind",
                     json.integer(lspSymbolKind(symbol->kind)));
            std::string container = containerName(symbol);
            if (!container.empty()) {
                json.add(item, "containerName",
                         json.string(container));
            }
            json.add(item, "location",
                     locationJson(json, snapshot->uri(),
                                  snapshot->text(),
                                  symbol->nameRange));
            json.push(result, item);
        }
        return result;
    }
    std::map<std::size_t, const Symbol *> byOffset;
    for (const Symbol *symbol : symbols) {
        byOffset.emplace(symbol->nameRange.offset, symbol);
        /* Implement parent identity is its keyword offset,
           which is also its selection range. */
        byOffset.emplace(symbol->fullRange.offset, symbol);
    }
    std::function<JsonBuilder::Value(const Symbol *,
                                     std::set<std::size_t> &)>
        build = [&](const Symbol *symbol,
                    std::set<std::size_t> &visiting) {
            JsonBuilder::Value item = json.object();
            json.add(item, "name", json.string(symbol->name));
            json.add(item, "detail", json.string(symbol->detail));
            json.add(item, "kind",
                     json.integer(lspSymbolKind(symbol->kind)));
            json.add(item, "range", rangeOf(symbol->fullRange));
            json.add(item, "selectionRange",
                     rangeOf(symbol->nameRange));
            JsonBuilder::Value children = json.array();
            visiting.insert(symbol->nameRange.offset);
            for (const Symbol *child : symbols) {
                if (child == symbol ||
                    visiting.count(child->nameRange.offset)) {
                    continue;
                }
                bool isChild = false;
                if (child->parentOffset != 0 &&
                    (child->parentOffset ==
                         symbol->nameRange.offset ||
                     (symbol->kind == SymbolKind::Implement &&
                      child->parentOffset ==
                          symbol->fullRange.offset))) {
                    isChild = true;
                } else if (child->parentOffset == 0 &&
                           !child->container.empty() &&
                           child->container == symbol->name &&
                           symbol->kind != SymbolKind::Implement) {
                    /* Legacy members without parent identity:
                       only attach when this is the sole
                       declaration of that container name. */
                    int sameName = 0;
                    for (const Symbol *other : symbols)
                        if (other->name == symbol->name &&
                            other->container.empty())
                            sameName++;
                    isChild = sameName == 1;
                }
                if (isChild) {
                    json.push(children, build(child, visiting));
                }
            }
            visiting.erase(symbol->nameRange.offset);
            json.add(item, "children", children);
            return item;
        };
    std::set<std::size_t> emitted;
    for (const Symbol *symbol : symbols) {
        bool hasParent = false;
        if (symbol->parentOffset != 0 &&
            byOffset.count(symbol->parentOffset) &&
            byOffset[symbol->parentOffset] != symbol) {
            hasParent = true;
        }
        if (!hasParent && symbol->parentOffset == 0 &&
            !symbol->container.empty()) {
            int sameName = 0;
            for (const Symbol *other : symbols)
                if (other->name == symbol->container &&
                    other->container.empty())
                    sameName++;
            hasParent = sameName == 1;
        }
        if (!hasParent &&
            emitted.insert(symbol->nameRange.offset).second) {
            std::set<std::size_t> visiting;
            json.push(result, build(symbol, visiting));
        }
    }
    return result;
}

namespace {

/* Case-insensitive substring test against an already
   lowered needle, without allocating a lowered copy of
   every symbol name in the workspace per query. */
bool containsLowered(std::string_view name,
                     const std::string &needle) {
    if (needle.size() > name.size()) {
        return false;
    }
    for (std::size_t at = 0; at + needle.size() <= name.size();
         at++) {
        std::size_t i = 0;
        while (i < needle.size() &&
               std::tolower(
                   static_cast<unsigned char>(name[at + i])) ==
                   needle[i]) {
            i++;
        }
        if (i == needle.size()) {
            return true;
        }
    }
    return false;
}

} // namespace

JsonBuilder::Value Features::workspaceSymbols(
    JsonBuilder &json, const std::string &query) {
    JsonBuilder::Value result = json.array();
    std::string needle = lowerAscii(query);
    std::size_t emitted = 0;
    for (const auto &file : index_.allFiles()) {
        /* Built lazily on the first match in this file and
           reused for its other matches: constructing it per
           symbol copied the whole text and rebuilt the line
           index for every result. */
        std::optional<Document> document;
        for (const Symbol &symbol : file->file().symbols) {
            if (symbol.scopeOffset != 0 ||
                !isTopLevelKind(symbol.kind) ||
                symbol.kind == SymbolKind::Module ||
                symbol.kind == SymbolKind::Implement) {
                continue;
            }
            if (!needle.empty() &&
                !containsLowered(symbol.name, needle) &&
                !containsLowered(symbol.container, needle) &&
                !containsLowered(symbol.detail, needle)) {
                continue;
            }
            if (!document.has_value()) {
                document.emplace(file->uri(), file->text(), 0);
            }
            JsonBuilder::Value item = json.object();
            json.add(item, "name", json.string(symbol.name));
            json.add(item, "kind",
                     json.integer(lspSymbolKind(symbol.kind)));
            if (!symbol.container.empty()) {
                json.add(item, "containerName",
                         json.string(symbol.container));
            }
            JsonBuilder::Value location = json.object();
            json.add(location, "uri", json.string(file->uri()));
            json.add(location, "range",
                     rangeJson(json,
                               document->rangeOf(
                                   symbol.nameRange.offset,
                                   symbol.nameRange.length,
                                   encoding_)));
            json.add(item, "location", location);
            json.push(result, item);
            if (++emitted >= 1000) {
                return result;
            }
        }
    }
    return result;
}

namespace {

int completionKind(SymbolKind kind) {
    switch (kind) {
    case SymbolKind::Function:
        return 3;
    case SymbolKind::Annotation:
        return 7;
    case SymbolKind::Method:
        return 2;
    case SymbolKind::Struct:
    case SymbolKind::Class:
        return 7;
    case SymbolKind::Enum:
        return 13;
    case SymbolKind::EnumVariant:
        return 20;
    case SymbolKind::Trait:
        return 8;
    case SymbolKind::Field:
    case SymbolKind::Property:
        return 10;
    case SymbolKind::Constant:
        return 21;
    case SymbolKind::Alias:
    case SymbolKind::TypeParameter:
        return 25;
    case SymbolKind::Module:
    case SymbolKind::Implement:
        return 9;
    case SymbolKind::Parameter:
    case SymbolKind::Variable:
        return 6;
    }
    return 6;
}

} // namespace

namespace {

/* One completion candidate as views into the snapshot, the
   index, or static tables -- all held alive by the caller
   for the duration of the request. Collecting views
   instead of emitting JSON per candidate is what lets the
   item list be fingerprinted and cached: the serialized
   items are a deterministic function of this sequence and
   the edit range, nothing else. */
struct CompletionCandidate {
    std::string_view label;
    int kind = 0;
    std::string_view detail;
    std::string_view documentation;
};

/* Deduplication key: the label alone, or label and detail
   for an overload set, whose members share a label and
   differ by signature. Views, hashed without allocating a
   composite string per symbol. */
struct CompletionDedupKey {
    std::string_view label;
    std::string_view detail;
    int kind = 0;
    bool byDetail = false;
    bool operator==(const CompletionDedupKey &other) const {
        return label == other.label && kind == other.kind &&
               byDetail == other.byDetail &&
               (!byDetail || detail == other.detail);
    }
};

/* Open-addressing dedup set over candidate views: one
   flat allocation sized by the caller, no node allocation
   per candidate the way a node hash set pays. */
struct CompletionDedupSet {
    std::vector<CompletionDedupKey> slots;
    std::vector<char> used;
    std::size_t count = 0;

    void reserve(std::size_t expected) {
        std::size_t capacity = 64;
        while (capacity < expected * 2) {
            capacity *= 2;
        }
        if (capacity > slots.size()) {
            slots.assign(capacity, CompletionDedupKey{});
            used.assign(capacity, 0);
            count = 0;
        }
    }

    static std::uint64_t hashOf(const CompletionDedupKey &key) {
        std::uint64_t hash = 1469598103934665603ull;
        auto mix = [&hash](std::string_view text) {
            for (unsigned char byte : text) {
                hash ^= byte;
                hash *= 1099511628211ull;
            }
            hash ^= 0xffu;
            hash *= 1099511628211ull;
        };
        mix(key.label);
        hash ^= static_cast<std::uint64_t>(key.kind + 1);
        hash *= 1099511628211ull;
        if (key.byDetail) {
            mix(key.detail);
        }
        return hash;
    }

    bool insert(const CompletionDedupKey &key) {
        if (slots.empty()) {
            reserve(64);
        }
        if ((count + 1) * 2 > slots.size()) {
            CompletionDedupSet grown;
            grown.reserve(slots.size());
            for (std::size_t i = 0; i < slots.size(); i++) {
                if (used[i] != 0) {
                    grown.insert(slots[i]);
                }
            }
            *this = std::move(grown);
        }
        std::size_t mask = slots.size() - 1;
        std::size_t at =
            static_cast<std::size_t>(hashOf(key)) & mask;
        while (used[at] != 0) {
            if (slots[at] == key) {
                return false;
            }
            at = (at + 1) & mask;
        }
        used[at] = 1;
        slots[at] = key;
        count++;
        return true;
    }
};

/* Sentinel edit-range numbers in a cached fragment. A real
   line or character cannot reach them in a file the server
   indexes, and the store path counts occurrences: a
   detail or document containing a sentinel digit sequence
   makes the count wrong and the list is simply not
   cached, never spliced wrong. */
constexpr std::int64_t kSentinelStartLine = 987654321;
constexpr std::int64_t kSentinelStartChar = 987654322;
constexpr std::int64_t kSentinelEndLine = 987654323;
constexpr std::int64_t kSentinelEndChar = 987654324;

std::size_t countOccurrences(const std::string &text,
                             const std::string &needle) {
    std::size_t count = 0;
    std::size_t at = 0;
    while ((at = text.find(needle, at)) != std::string::npos) {
        count++;
        at += needle.size();
    }
    return count;
}

/* The cached fragment with the real edit range spliced
   over the sentinels, in one scan. */
std::string spliceCompletionRange(const std::string &fragment,
                                  Range range) {
    const std::string values[4] = {
        std::to_string(range.start.line),
        std::to_string(range.start.character),
        std::to_string(range.end.line),
        std::to_string(range.end.character)};
    /* Every sentinel shares the prefix 98765432 and differs
       in the last digit, so one search per occurrence
       finds the next range number to splice. */
    static const std::string prefix = "98765432";
    std::string out;
    out.reserve(fragment.size());
    std::size_t at = 0;
    while (at < fragment.size()) {
        std::size_t found = fragment.find(prefix, at);
        if (found == std::string::npos ||
            found + prefix.size() >= fragment.size()) {
            out.append(fragment, at, std::string::npos);
            break;
        }
        char last = fragment[found + prefix.size()];
        int which = last >= '1' && last <= '4' ? last - '1' : -1;
        if (which < 0) {
            out.append(fragment, at, found + prefix.size() - at);
            at = found + prefix.size();
            continue;
        }
        out.append(fragment, at, found - at);
        out += values[which];
        at = found + prefix.size() + 1;
    }
    return out;
}

} // namespace

JsonBuilder::Value Features::completion(
    JsonBuilder &json,
    const std::shared_ptr<const ParsedAst> &snapshot,
    std::size_t offset) {
    const std::string &text = snapshot->text();
    offset = std::min(offset, text.size());
    ByteRange wordRange;
    std::string prefix = wordAt(text, offset, wordRange);
    if (wordRange.offset + wordRange.length > offset) {
        prefix = text.substr(wordRange.offset,
                             offset - wordRange.offset);
        wordRange.length = offset - wordRange.offset;
    }
    (void)prefix;

    std::vector<CompletionCandidate> candidates;
    CompletionDedupSet seen;
    /* Storage for candidate views that name local strings
       (qualified path segments) and for index snapshots
       whose symbols candidates view into. A deque, not a
       vector: pushing another segment must not move a
       short string whose bytes a candidate already views. */
    std::deque<std::string> keepAlive;
    std::vector<std::shared_ptr<const ParsedAst>> allFiles;
    std::shared_ptr<const ParsedAst> importTarget;
    auto addCandidate = [&](std::string_view label, int kind,
                            std::string_view detail,
                            std::string_view documentation,
                            bool byDetail) {
        CompletionDedupKey key{label, detail, kind, byDetail};
        if (seen.insert(key)) {
            candidates.push_back(
                {label, kind, detail, documentation});
        }
    };
    auto addSymbol = [&](const Symbol &symbol) {
        addCandidate(symbol.name, completionKind(symbol.kind),
                     symbol.detail, symbol.documentation, true);
    };
    auto addSynthesized = [&](const std::string &label, int kind,
                              const std::string &detail,
                              const std::string &documentation) {
        keepAlive.push_back(label);
        std::string_view labelView = keepAlive.back();
        keepAlive.push_back(detail);
        std::string_view detailView = keepAlive.back();
        keepAlive.push_back(documentation);
        std::string_view docView = keepAlive.back();
        addCandidate(labelView, kind, detailView, docView, true);
    };

    /* Context: qualifier:: or receiver. before the word. */
    std::size_t before = wordRange.offset;
    std::string qualifier;
    enum class Context { General, Qualified, Member } context =
        Context::General;
    if (before >= 2 && text.compare(before - 2, 2, "::") == 0) {
        context = Context::Qualified;
        /* The qualifier is the whole ident(::ident)* run: a
           full-path import binds "std::strings", not just its
           last segment, so completion after std::strings::
           must look up that full bound name. */
        std::size_t end = before - 2;
        std::size_t start = end;
        while (start > 0 && identChar(text[start - 1])) {
            start--;
        }
        while (start >= 3 &&
               text.compare(start - 2, 2, "::") == 0 &&
               identChar(text[start - 3])) {
            start -= 2;
            while (start > 0 && identChar(text[start - 1])) {
                start--;
            }
        }
        qualifier = text.substr(start, end - start);
    } else if (before >= 1 && text[before - 1] == '.') {
        context = Context::Member;
        ByteRange receiverRange;
        qualifier = wordAt(text, before - 1, receiverRange);
    }

    FeatureResolver resolver(*this);
    bool annotationContext = false;
    {
        /* Inside an ANNOTATIONS block: the nearest preceding
           ANNOTATIONS opener has no closing END line between
           it and the cursor, or the cursor sits after
           ANNOTATIONS on its own line before END. */
        std::size_t lineStart = text.rfind('\n', before);
        lineStart = lineStart == std::string::npos ? 0 : lineStart + 1;
        std::string line = text.substr(lineStart, before - lineStart);
        std::size_t open = line.find("ANNOTATIONS");
        if (open != std::string::npos &&
            line.find("END", open) == std::string::npos) {
            annotationContext = true;
        } else {
            std::size_t pos = lineStart;
            for (int scanned = 0; scanned < 32 && pos > 0;
                 scanned++) {
                std::size_t prevEnd = pos - 1;
                std::size_t prevStart =
                    text.rfind('\n', prevEnd - 1);
                prevStart = prevStart == std::string::npos
                                ? 0
                                : prevStart + 1;
                std::string prev =
                    text.substr(prevStart, prevEnd - prevStart);
                std::size_t first = prev.find_first_not_of(" \t");
                std::string trimmed =
                    first == std::string::npos
                        ? ""
                        : prev.substr(first);
                if (trimmed.rfind("ANNOTATIONS", 0) == 0) {
                    annotationContext = true;
                    break;
                }
                if (trimmed == "END" || trimmed.empty()) {
                    break;
                }
                pos = prevStart;
                if (prevStart == 0) {
                    break;
                }
            }
        }
    }
    if (annotationContext) {
        for (const Builtin &item : builtinAnnotations()) {
            addCandidate(item.name, 7, item.detail,
                         item.documentation, true);
        }
        for (const Symbol &symbol : snapshot->file().symbols) {
            if (symbol.kind == SymbolKind::Annotation &&
                symbol.scopeOffset == 0) {
                addSymbol(symbol);
            }
        }
        /* Imported annotations only: every public annotation
           in the workspace is not in scope here. */
        for (const Import &import : snapshot->file().imports) {
            auto target = resolver.importTarget(*snapshot, import.alias);
            if (target == nullptr) continue;
            for (const Symbol &symbol : target->file().symbols) {
                if (symbol.kind == SymbolKind::Annotation &&
                    symbol.isPublic && symbol.scopeOffset == 0 &&
                    symbol.container.empty()) {
                    addSymbol(symbol);
                }
            }
        }
    } else if (context == Context::Qualified) {
        bool offered = false;
        importTarget = resolver.importTarget(*snapshot, qualifier);
        if (importTarget != nullptr) {
            offered = true;
            for (const Symbol &symbol :
                 importTarget->file().symbols) {
                if (symbol.scopeOffset == 0 &&
                    symbol.container.empty() && symbol.isPublic &&
                    symbol.kind != SymbolKind::Implement &&
                    symbol.kind != SymbolKind::Module) {
                    addSymbol(symbol);
                }
            }
            /* Re-exports of the target module. */
            for (const auto &use : importTarget->file().uses) {
                if (!use.isPublic) continue;
                auto reTarget = resolver.importTarget(
                    *importTarget, use.moduleAlias);
                for (const Symbol &symbol :
                     resolver.topLevelIn(reTarget, use.name)) {
                    keepAlive.push_back(use.asName);
                    addCandidate(keepAlive.back(),
                                 completionKind(symbol.kind),
                                 symbol.detail,
                                 symbol.documentation, true);
                }
            }
        }
        if (!qualifier.empty()) {
            std::string qualifierPrefix = qualifier + "::";
            for (const Import &import : snapshot->file().imports) {
                if (import.synthetic ||
                    !import.alias.starts_with(qualifierPrefix)) {
                    continue;
                }
                std::string rest =
                    import.alias.substr(qualifierPrefix.size());
                std::string segment =
                    rest.substr(0, rest.find("::"));
                if (!segment.empty()) {
                    offered = true;
                    keepAlive.push_back(std::move(segment));
                    addCandidate(keepAlive.back(),
                                 completionKind(SymbolKind::Module),
                                 import.alias, "", true);
                }
            }
        }
        if (!offered) {
            std::vector<std::string> segments;
            std::size_t at = 0;
            while (at < qualifier.size()) {
                std::size_t split = qualifier.find("::", at);
                segments.push_back(qualifier.substr(
                    at, split == std::string::npos
                            ? std::string::npos
                            : split - at));
                if (split == std::string::npos) break;
                at = split + 2;
            }
            std::string container =
                segments.empty() ? "" : segments.back();
            if (const BuiltinType *type =
                    builtinTypeNamed(container)) {
                offered = true;
                for (const char *variant :
                     {"Some", "None", "Success", "Failure", "Null",
                      "Boolean", "Number", "String", "Array",
                      "Object"}) {
                    if (auto symbol =
                            builtinVariantSymbol(container, variant)) {
                        addSynthesized(symbol->name, 20,
                                       symbol->detail,
                                       symbol->documentation);
                    }
                }
                if (container == "Pair") {
                    for (const char *field : {"first", "second"}) {
                        if (auto symbol = builtinFieldSymbol(
                                "Pair OF A AND B", field)) {
                            addSynthesized(symbol->name, 10,
                                           symbol->detail,
                                           symbol->documentation);
                        }
                    }
                }
                if (isBuiltinTraitName(container)) {
                    addSynthesized(container, 8, type->detail,
                                   type->documentation);
                }
            }
            if (!offered && !container.empty()) {
                auto decl = segments.size() == 1
                                ? resolver.typeDeclIn(snapshot,
                                                      container)
                                : resolver.qualifiedTypeDeclIn(
                                      snapshot, segments);
                if (decl.has_value()) {
                    allFiles = index_.allFiles();
                    for (const auto &file : allFiles) {
                        for (const Symbol &symbol :
                             file->file().symbols) {
                            if (symbol.scopeOffset != 0 ||
                                symbol.kind ==
                                    SymbolKind::Implement) {
                                continue;
                            }
                            bool member =
                                symbol.parentOffset ==
                                    decl->symbol.nameRange.offset &&
                                symbol.uri == decl->symbol.uri;
                            if (!member &&
                                symbol.container == container &&
                                symbol.uri == decl->symbol.uri &&
                                symbol.parentOffset == 0) {
                                member = true;
                            }
                            if (member) addSymbol(symbol);
                        }
                    }
                }
                /* No resolved container identity: offer
                   nothing rather than every same-named
                   container in the workspace. */
            }
        }
    } else if (context == Context::Member) {
        std::size_t scope = resolver.scopeAt(snapshot, offset);
        std::string receiverType;
        std::size_t dot = before - 1;
        /* Receiver expression text before the dot, balancing
           calls and indexes: xs, box.value, jobs.recv(),
           squares(4), "text", [1, 2]. */
        std::size_t receiverEnd = dot;
        while (receiverEnd > 0 &&
               (text[receiverEnd - 1] == ' ' ||
                text[receiverEnd - 1] == '\t')) {
            receiverEnd--;
        }
        std::size_t receiverStart = receiverEnd;
        {
            int depth = 0;
            while (receiverStart > 0) {
                char ch = text[receiverStart - 1];
                if (ch == ')' || ch == ']') {
                    depth++;
                } else if (ch == '(' || ch == '[') {
                    depth--;
                    if (depth < 0) break;
                } else if (depth == 0 &&
                           !(identChar(ch) || ch == '.' ||
                             ch == ':' || ch == '"' ||
                             ch == '\'')) {
                    break;
                }
                receiverStart--;
            }
        }
        std::string receiverText = text.substr(
            receiverStart, receiverEnd - receiverStart);
        auto stripMode = [](std::string type) {
            for (const char *prefix :
                 {"IMMUTABLE VALUE ", "IMMUTABLE REFERENCE "}) {
                std::string p = prefix;
                if (type.starts_with(p)) return type.substr(p.size());
            }
            return type;
        };
        std::function<std::string(const std::string &)> typeOfExpr =
            [&](const std::string &expr) -> std::string {
            if (expr.empty()) return "";
            if (expr.front() == '"') return "string";
            if (expr.front() == '[') return "";
            if (expr.back() == ')') {
                int depth = 0;
                std::size_t open = std::string::npos;
                for (std::size_t i = expr.size(); i-- > 0;) {
                    if (expr[i] == ')') depth++;
                    if (expr[i] == '(') {
                        depth--;
                        if (depth == 0) { open = i; break; }
                    }
                }
                if (open == std::string::npos) return "";
                std::string callee = expr.substr(0, open);
                std::size_t nameStart = callee.size();
                while (nameStart > 0 &&
                       identChar(callee[nameStart - 1]))
                    nameStart--;
                std::string name = callee.substr(nameStart);
                std::size_t nameOffset =
                    receiverStart + (expr.data() - receiverText.data()) +
                    nameStart;
                for (const Reference &ref :
                     snapshot->file().references) {
                    if (ref.range.offset == nameOffset &&
                        ref.name == name) {
                        for (const Symbol &decl :
                             resolver.resolve(snapshot, ref)) {
                            if (!decl.returnType.empty())
                                return stripMode(decl.returnType);
                        }
                    }
                }
                if (nameStart > 0 && callee[nameStart - 1] == '.') {
                    std::string recv =
                        typeOfExpr(callee.substr(0, nameStart - 1));
                    if (auto core = coreMethodNamed(
                            resolver.expandAliasType(recv, snapshot),
                            name)) {
                        return core->returnType;
                    }
                }
                return "";
            }
            std::size_t split = expr.rfind('.');
            if (split != std::string::npos) {
                std::string recv = typeOfExpr(expr.substr(0, split));
                std::string field = expr.substr(split + 1);
                if (recv.empty()) return "";
                std::string expanded =
                    resolver.expandAliasType(recv, snapshot);
                for (const Symbol &decl :
                     resolver.membersForReceiver(expanded, field,
                                                 snapshot)) {
                    if (!decl.typeName.empty())
                        return decl.typeName;
                    if (!decl.returnType.empty())
                        return stripMode(decl.returnType);
                }
                if (auto fieldSymbol =
                        builtinFieldSymbol(expanded, field)) {
                    return fieldSymbol->typeName;
                }
                return "";
            }
            if (const Symbol *local = resolver.localNamed(
                    snapshot, expr, scope, offset)) {
                return local->typeName;
            }
            for (const Symbol &decl :
                 resolver.topLevelIn(snapshot, expr)) {
                if (decl.kind == SymbolKind::Constant)
                    return decl.typeName;
            }
            return "";
        };
        receiverType = typeOfExpr(receiverText);
        if (receiverType.empty() && !qualifier.empty()) {
            if (const Symbol *local = resolver.localNamed(
                    snapshot, qualifier, scope, offset)) {
                receiverType = local->typeName;
            }
        }
        std::string expandedReceiver =
            resolver.expandAliasType(receiverType, snapshot);
        if (!expandedReceiver.empty()) {
            FeatureResolver::ReceiverForm receiverForm =
                resolver.receiverForm(receiverType, snapshot);
            allFiles = index_.allFiles();
            for (const auto &file : allFiles) {
                for (const Symbol &symbol : file->file().symbols) {
                    if (symbol.scopeOffset == 0 &&
                        !symbol.container.empty() &&
                        symbol.kind != SymbolKind::Implement &&
                        resolver.symbolMatchesReceiver(
                            symbol, receiverForm, snapshot)) {
                        addSymbol(symbol);
                    }
                }
            }
            for (const CoreMethod &method :
                 coreMethods(expandedReceiver)) {
                addSynthesized(method.name, 2, method.detail,
                               "Core method.");
            }
            if (baseContainerOf(expandedReceiver) == "Pair") {
                for (const char *field : {"first", "second"}) {
                    if (auto symbol = builtinFieldSymbol(
                            expandedReceiver, field)) {
                        addSynthesized(symbol->name, 10,
                                       symbol->detail,
                                       symbol->documentation);
                    }
                }
            }
        }
        /* Unknown receiver: offer nothing rather than every
           member declared in the file. */
    } else {
        candidates.reserve(snapshot->file().symbols.size() + 128);
        seen.reserve(snapshot->file().symbols.size() + 128);
        for (const std::string &keyword : keywords()) {
            addCandidate(keyword, 14, "keyword", "", false);
        }
        for (const Builtin &builtin : builtins()) {
            addCandidate(builtin.name, 3, builtin.detail,
                         builtin.documentation, true);
        }
        for (const BuiltinType &type : builtinTypeDefs()) {
            addCandidate(type.name,
                         isBuiltinTraitName(type.name) ? 8 : 25,
                         type.detail, type.documentation, true);
        }
        for (const char *variant :
             {"Some", "None", "Success", "Failure"}) {
            for (const char *variantQualifier :
                 {"Maybe", "Result"}) {
                if (auto symbol = builtinVariantSymbol(
                        variantQualifier, variant)) {
                    addSynthesized(symbol->name, 20, symbol->detail,
                                   symbol->documentation);
                }
            }
        }
        /* Top-level declarations of this file only; members
           are not bare candidates. */
        for (const Symbol &symbol : snapshot->file().symbols) {
            if (symbol.scopeOffset == 0 &&
                symbol.container.empty() &&
                symbol.kind != SymbolKind::Implement &&
                symbol.kind != SymbolKind::Module) {
                addSymbol(symbol);
            }
        }
        /* Import bindings resolved to the declaration they
           name, with its kind and signature. */
        for (const auto &use : snapshot->file().uses) {
            auto target =
                resolver.importTarget(*snapshot, use.moduleAlias);
            bool offered = false;
            for (const Symbol &symbol :
                 resolver.topLevelIn(target, use.name)) {
                offered = true;
                keepAlive.push_back(use.asName);
                addCandidate(keepAlive.back(),
                             completionKind(symbol.kind),
                             symbol.detail, symbol.documentation,
                             true);
            }
            if (!offered) {
                keepAlive.push_back(use.asName);
                addCandidate(keepAlive.back(),
                             completionKind(SymbolKind::Module),
                             use.fromPath, "", true);
            }
        }
        for (const Import &import : snapshot->file().imports) {
            if (import.synthetic) continue;
            bool isUse = false;
            for (const auto &use : snapshot->file().uses)
                if (use.asName == import.alias) isUse = true;
            if (!isUse) {
                addCandidate(import.alias,
                             completionKind(SymbolKind::Module),
                             import.path + "::" + import.itemName,
                             "", true);
            }
        }
        /* Locals, parameters, and type parameters in the
           cursor scope chain only, nearest binding winning
           a shadowed name. */
        std::size_t scope = resolver.scopeAt(snapshot, offset);
        std::set<std::string> shadowed;
        for (std::size_t current :
             resolver.scopeChain(snapshot, scope)) {
            std::vector<const Symbol *> locals;
            for (const Symbol &symbol : snapshot->file().symbols) {
                if (symbol.scopeOffset == current &&
                    (symbol.kind == SymbolKind::Variable ||
                     symbol.kind == SymbolKind::Parameter ||
                     symbol.kind == SymbolKind::TypeParameter) &&
                    (symbol.visibleFrom == 0
                         ? symbol.nameRange.offset
                         : symbol.visibleFrom) <= offset) {
                    locals.push_back(&symbol);
                }
            }
            std::sort(locals.begin(), locals.end(),
                      [](const Symbol *a, const Symbol *b) {
                          return a->nameRange.offset >
                                 b->nameRange.offset;
                      });
            for (const Symbol *symbol : locals) {
                if (shadowed.insert(symbol->name).second) {
                    addSymbol(*symbol);
                }
            }
        }
    }

    /* Fingerprint the exact candidate sequence. A hit also
       compares the stored sequence byte for byte, so the
       fingerprint only buckets: no collision can serve a
       list built from other candidates. */
    std::uint64_t fingerprint = 1469598103934665603ull;
    auto mix = [&fingerprint](std::string_view text) {
        for (unsigned char byte : text) {
            fingerprint ^= byte;
            fingerprint *= 1099511628211ull;
        }
        fingerprint ^= 0xffu;
        fingerprint *= 1099511628211ull;
    };
    /* Labels, kinds, and detail and documentation lengths:
       the fingerprint only buckets, and the exact sequence
       comparison below is what authorizes a hit, so hashing
       every detail byte would pay for certainty the
       comparison already provides. */
    auto mixInt = [&fingerprint](std::uint64_t value) {
        for (int i = 0; i < 8; i++) {
            fingerprint ^= value & 0xffu;
            fingerprint *= 1099511628211ull;
            value >>= 8;
        }
    };
    mixInt(candidates.size());
    for (const CompletionCandidate &candidate : candidates) {
        mix(candidate.label);
        mixInt(static_cast<std::uint64_t>(candidate.kind));
        mixInt(candidate.detail.size());
        mixInt(candidate.documentation.size());
    }

    Document document(snapshot->uri(), text, 0);
    Range editRange = document.rangeOf(wordRange.offset,
                                       wordRange.length,
                                       encoding_);
    for (const CachedCompletion &entry : completionCache_) {
        if (entry.fingerprint != fingerprint ||
            entry.candidates.size() != candidates.size()) {
            continue;
        }
        bool exact = true;
        for (std::size_t i = 0; i < candidates.size(); i++) {
            const CachedCompletion::Candidate &held =
                entry.candidates[i];
            const CompletionCandidate &candidate = candidates[i];
            if (held.label != candidate.label ||
                held.kind != candidate.kind ||
                held.detail != candidate.detail ||
                held.documentation != candidate.documentation) {
                exact = false;
                break;
            }
        }
        if (!exact) {
            continue;
        }
        completionCacheHits_++;
        JsonBuilder::Value result = json.object();
        json.add(result, "isIncomplete", json.boolean(false));
        keepAlive.push_back(
            spliceCompletionRange(entry.fragment, editRange));
        json.add(result, "items", json.raw(keepAlive.back()));
        return result;
    }
    completionCacheMisses_++;

    /* Build the items array once, with sentinel range
       numbers, serialize it as the cache fragment, and
       splice the real range in for this response. When a
       candidate text carries a sentinel digit sequence the
       occurrence count is wrong: rebuild with the real
       range and cache nothing. */
    auto buildItems = [&](JsonBuilder &builder, Range range) {
        JsonBuilder::Value items = builder.array();
        for (const CompletionCandidate &candidate : candidates) {
            JsonBuilder::Value item = builder.object();
            builder.add(item, "label",
                        builder.string(candidate.label));
            builder.add(item, "kind",
                        builder.integer(candidate.kind));
            if (!candidate.detail.empty()) {
                builder.add(item, "detail",
                            builder.string(candidate.detail));
            }
            if (!candidate.documentation.empty()) {
                JsonBuilder::Value docs = builder.object();
                builder.add(docs, "kind",
                            builder.string("markdown"));
                builder.add(docs, "value",
                            builder.string(
                                candidate.documentation));
                builder.add(item, "documentation", docs);
            }
            JsonBuilder::Value edit = builder.object();
            builder.add(edit, "range", rangeJson(builder, range));
            builder.add(edit, "newText",
                        builder.string(candidate.label));
            builder.add(item, "textEdit", edit);
            builder.push(items, item);
        }
        return items;
    };
    Range sentinel{{kSentinelStartLine, kSentinelStartChar},
                   {kSentinelEndLine, kSentinelEndChar}};
    JsonBuilder fragmentBuilder;
    JsonBuilder::Value fragmentItems =
        buildItems(fragmentBuilder, sentinel);
    fragmentBuilder.setRoot(fragmentItems);
    std::string fragment = fragmentBuilder.serialize();
    bool spliceable =
        countOccurrences(fragment,
                         std::to_string(kSentinelStartLine)) ==
            candidates.size() &&
        countOccurrences(fragment,
                         std::to_string(kSentinelStartChar)) ==
            candidates.size() &&
        countOccurrences(fragment,
                         std::to_string(kSentinelEndLine)) ==
            candidates.size() &&
        countOccurrences(fragment,
                         std::to_string(kSentinelEndChar)) ==
            candidates.size();
    JsonBuilder::Value result = json.object();
    json.add(result, "isIncomplete", json.boolean(false));
    if (spliceable) {
        CachedCompletion entry;
        entry.fingerprint = fingerprint;
        entry.candidates.reserve(candidates.size());
        for (const CompletionCandidate &candidate : candidates) {
            entry.candidates.push_back(
                {std::string(candidate.label), candidate.kind,
                 std::string(candidate.detail),
                 std::string(candidate.documentation)});
        }
        entry.fragment = fragment;
        completionCache_.push_back(std::move(entry));
        /* Bounded: a handful of contexts (general,
           qualified, member, annotation) rotate in one
           editing session; older lists are evicted whole. */
        while (completionCache_.size() > 8) {
            completionCache_.pop_front();
        }
        keepAlive.push_back(
            spliceCompletionRange(fragment, editRange));
        json.add(result, "items", json.raw(keepAlive.back()));
    } else {
        json.add(result, "items", buildItems(json, editRange));
    }
    return result;
}

JsonBuilder::Value Features::signatureHelp(
    JsonBuilder &json,
    const std::shared_ptr<const ParsedAst> &snapshot,
    std::size_t offset) {
    /* Innermost call reference whose argument list contains
       the cursor: the nearest call starting before offset
       with no closing paren between its last argument and
       the cursor, approximated by argument ranges. */
    const Reference *best = nullptr;
    for (const Reference &ref : snapshot->file().references) {
        if (ref.argumentRanges.empty() &&
            ref.role != ReferenceRole::Call &&
            ref.role != ReferenceRole::Method) {
            continue;
        }
        if (ref.range.offset >= offset) {
            continue;
        }
        if (best == nullptr ||
            ref.range.offset > best->range.offset) {
            /* Reject calls already closed before the cursor by
               scanning for a closing paren at depth zero. */
            const std::string &text = snapshot->text();
            int depth = 0;
            bool closed = false;
            for (std::size_t i = ref.range.offset + ref.range.length;
                 i < offset && i < text.size(); i++) {
                if (text[i] == '(') {
                    depth++;
                } else if (text[i] == ')') {
                    depth--;
                    if (depth <= 0) {
                        closed = true;
                        break;
                    }
                }
            }
            if (!closed && depth > 0) {
                best = &ref;
            }
        }
    }
    if (best == nullptr) {
        return json.null();
    }
    FeatureResolver resolver(*this);
    auto declarations = resolver.resolve(snapshot, *best);
    /* Constructor call: the reference names the type; the
       callable is its CONSTRUCTOR member, or the field
       construction form when no constructor is declared. */
    std::vector<Symbol> expanded;
    for (const Symbol &decl : declarations) {
        if (decl.kind == SymbolKind::Struct ||
            decl.kind == SymbolKind::Class) {
            bool foundConstructor = false;
            for (const Symbol &member : resolver.membersNamed(
                     decl.name, "CONSTRUCTOR", false)) {
                if (member.uri == decl.uri &&
                    (member.parentOffset ==
                         decl.nameRange.offset ||
                     member.parentOffset == 0)) {
                    expanded.push_back(member);
                    foundConstructor = true;
                }
            }
            if (!foundConstructor) {
                Symbol ctor = decl;
                ctor.kind = SymbolKind::Method;
                ctor.name = "CONSTRUCTOR";
                ctor.container = decl.name;
                if (isSynthetic(decl) && decl.name == "Channel") {
                    ctor.signature =
                        "NEW Channel OF T(capacity: integer) "
                        "RETURNS IMMUTABLE VALUE Channel OF T";
                    ctor.detail = decl.detail;
                    ctor.parameterNames = {"capacity"};
                    ctor.parameterTypes = {
                        "IMMUTABLE VALUE capacity: integer OR unbounded"};
                } else {
                    ctor.signature = "NEW " + decl.name + "(";
                    bool first = true;
                    for (const Symbol &field :
                         resolver.membersNamed(decl.name, "", true)) {
                        (void)field;
                    }
                    /* Fields of this declaration, in order. */
                    auto owner = index_.findByUri(decl.uri);
                    if (owner != nullptr) {
                        for (const Symbol &field :
                             owner->file().symbols) {
                            if (field.kind == SymbolKind::Field &&
                                field.parentOffset ==
                                    decl.nameRange.offset) {
                                if (!first) ctor.signature += ", ";
                                first = false;
                                std::string param =
                                    "IMMUTABLE VALUE " + field.name +
                                    ": " + field.typeName;
                                ctor.signature += param;
                                ctor.parameterNames.push_back(
                                    field.name);
                                ctor.parameterTypes.push_back(param);
                            }
                        }
                    }
                    ctor.signature +=
                        ") RETURNS IMMUTABLE VALUE " + decl.name;
                    ctor.detail = ctor.signature;
                }
                expanded.push_back(ctor);
            }
        } else {
            for (const Symbol &member :
                 resolver.overloadSet(decl)) {
                expanded.push_back(member);
            }
        }
    }
    {
        std::vector<Symbol> unique;
        std::set<std::string> seen;
        for (const Symbol &decl : expanded) {
            std::string key = decl.uri + "#" +
                              std::to_string(decl.nameRange.offset) +
                              "#" + decl.detail;
            if (seen.insert(key).second) unique.push_back(decl);
        }
        declarations = unique;
    }
    if (declarations.empty()) {
        return json.null();
    }
    std::size_t active = 0;
    for (std::size_t i = 0; i < best->argumentRanges.size(); i++) {
        if (best->argumentRanges[i].offset <= offset) {
            active = i;
        }
    }
    /* A trailing comma starts the next parameter before
       its argument is written. */
    {
        const std::string &text = snapshot->text();
        int depth = 0;
        std::size_t commas = 0;
        bool inString = false;
        for (std::size_t i = best->range.offset + best->range.length;
             i < offset && i < text.size(); i++) {
            char ch = text[i];
            if (inString) {
                if (ch == '"') inString = false;
                continue;
            }
            if (ch == '"') inString = true;
            else if (ch == '(' || ch == '[') depth++;
            else if (ch == ')' || ch == ']') depth--;
            else if (ch == ',' && depth == 1) commas++;
        }
        if (commas > active) active = commas;
    }
    JsonBuilder::Value result = json.object();
    JsonBuilder::Value signatures = json.array();
    /* An overload set offers every member signature; the
       checker selects by argument types. */
    for (const Symbol &decl : declarations) {
        JsonBuilder::Value signature = json.object();
        json.add(signature, "label",
                 json.string(decl.signature.empty() ? decl.detail
                                                    : decl.signature));
        if (!decl.documentation.empty()) {
            JsonBuilder::Value docs = json.object();
            json.add(docs, "kind", json.string("markdown"));
            json.add(docs, "value",
                     json.string(decl.documentation));
            json.add(signature, "documentation", docs);
        }
        JsonBuilder::Value parameters = json.array();
        std::size_t skip = 0;
        if (!decl.parameterNames.empty() &&
            decl.parameterNames.front() == "SELF") {
            skip = 1;
        }
        for (std::size_t i = skip; i < decl.parameterNames.size();
             i++) {
            JsonBuilder::Value parameter = json.object();
            std::string label =
                i < decl.parameterTypes.size() &&
                        !decl.parameterTypes[i].empty()
                    ? decl.parameterTypes[i]
                    : decl.parameterNames[i];
            json.add(parameter, "label", json.string(label));
            json.push(parameters, parameter);
        }
        json.add(signature, "parameters", parameters);
        json.add(signature, "activeParameter",
                 json.integer(static_cast<std::int64_t>(active)));
        json.push(signatures, signature);
    }
    json.add(result, "signatures", signatures);
    json.add(result, "activeSignature", json.integer(0));
    json.add(result, "activeParameter",
             json.integer(static_cast<std::int64_t>(active)));
    return result;
}

} // namespace freya::lsp
