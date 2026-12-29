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
           kind != SymbolKind::Variable;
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
        if (symbol.scopeOffset == 0 && isTopLevelKind(symbol.kind)) {
            symbols.push_back(&symbol);
        }
    }
    std::sort(symbols.begin(), symbols.end(),
              [](const Symbol *left, const Symbol *right) {
                  return left->nameRange.offset <
                         right->nameRange.offset;
              });
    if (!hierarchical) {
        for (const Symbol *symbol : symbols) {
            JsonBuilder::Value item = json.object();
            json.add(item, "name", json.string(symbol->name));
            json.add(item, "kind",
                     json.integer(lspSymbolKind(symbol->kind)));
            if (!symbol->container.empty()) {
                json.add(item, "containerName",
                         json.string(symbol->container));
            }
            json.add(item, "location",
                     locationJson(json, snapshot->uri(),
                                  snapshot->text(),
                                  symbol->nameRange));
            json.push(result, item);
        }
        return result;
    }
    std::map<std::string, JsonBuilder::Value> parents;
    std::vector<const Symbol *> roots;
    for (const Symbol *symbol : symbols) {
        if (symbol->container.empty()) {
            roots.push_back(symbol);
        }
    }
    std::function<JsonBuilder::Value(const Symbol *)> build =
        [&](const Symbol *symbol) {
            JsonBuilder::Value item = json.object();
            json.add(item, "name", json.string(symbol->name));
            json.add(item, "detail", json.string(symbol->detail));
            json.add(item, "kind",
                     json.integer(lspSymbolKind(symbol->kind)));
            json.add(item, "range", rangeOf(symbol->fullRange));
            json.add(item, "selectionRange",
                     rangeOf(symbol->nameRange));
            JsonBuilder::Value children = json.array();
            for (const Symbol *child : symbols) {
                if (child->container == symbol->name &&
                    child != symbol) {
                    json.push(children, build(child));
                }
            }
            json.add(item, "children", children);
            return item;
        };
    for (const Symbol *root : roots) {
        json.push(result, build(root));
    }
    /* Members whose container is an implement receiver declared
       elsewhere still belong in the outline. */
    for (const Symbol *symbol : symbols) {
        if (symbol->container.empty()) {
            continue;
        }
        bool hasParent = false;
        for (const Symbol *root : roots) {
            if (root->name == symbol->container) {
                hasParent = true;
            }
        }
        if (!hasParent) {
            json.push(result, build(symbol));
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
                symbol.kind == SymbolKind::Module) {
                continue;
            }
            if (!needle.empty() &&
                !containsLowered(symbol.name, needle)) {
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
    case SymbolKind::Macro:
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
        return 9;
    case SymbolKind::Parameter:
    case SymbolKind::Variable:
        return 6;
    }
    return 6;
}

const std::vector<std::string> &coreMethodsFor(
    const std::string &typeName) {
    static const std::vector<std::string> stringMethods = {
        "split", "trim", "starts_with", "ends_with", "contains",
        "replace", "upper", "lower", "parse_integer", "parse_float",
        "parse_i32", "parse_u32", "parse_u64", "parse_f32",
        "byte_len", "bytes", "byte_at", "characters",
    };
    static const std::vector<std::string> arrayMethods = {
        "push", "pop", "insert", "remove", "contains", "sort",
        "reverse", "join", "is_empty", "clear",
    };
    static const std::vector<std::string> mapMethods = {
        "get", "get_or", "insert", "remove", "contains", "keys",
        "values",
        "entries", "is_empty", "clear",
    };
    static const std::vector<std::string> setMethods = {
        "add", "remove", "contains", "elements", "is_empty",
        "clear",
    };
    static const std::vector<std::string> optionMethods = {
        "is_some", "is_none", "value_or", "map",
        "and_then",
    };
    static const std::vector<std::string> resultMethods = {
        "is_success", "is_failure", "value_or", "map",
        "and_then",
    };
    static const std::vector<std::string> iteratorMethods = {
        "map", "filter", "take", "skip", "enumerate", "zip",
        "collect", "count", "sum", "any", "all", "find",
        "for_each", "fold",
    };
    static const std::vector<std::string> empty;
    if (typeName == "string") {
        return stringMethods;
    }
    if (typeName.ends_with("[]")) {
        return arrayMethods;
    }
    if (typeName == "Map") {
        return mapMethods;
    }
    if (typeName == "Set") {
        return setMethods;
    }
    if (typeName == "Maybe") {
        return optionMethods;
    }
    if (typeName == "Result") {
        return resultMethods;
    }
    if (typeName == "Iterator") {
        return iteratorMethods;
    }
    return empty;
}

} // namespace

JsonBuilder::Value Features::completion(
    JsonBuilder &json,
    const std::shared_ptr<const ParsedAst> &snapshot,
    std::size_t offset) {
    JsonBuilder::Value result = json.object();
    JsonBuilder::Value items = json.array();
    const std::string &text = snapshot->text();
    offset = std::min(offset, text.size());
    ByteRange wordRange;
    std::string prefix = wordAt(text, offset, wordRange);
    if (wordRange.offset + wordRange.length > offset) {
        prefix = text.substr(wordRange.offset,
                             offset - wordRange.offset);
        wordRange.length = offset - wordRange.offset;
    }
    Document document(snapshot->uri(), text, 0);
    auto addItem = [&](const std::string &label, int kind,
                       const std::string &detail,
                       const std::string &documentation) {
        JsonBuilder::Value item = json.object();
        json.add(item, "label", json.string(label));
        json.add(item, "kind", json.integer(kind));
        if (!detail.empty()) {
            json.add(item, "detail", json.string(detail));
        }
        if (!documentation.empty()) {
            JsonBuilder::Value docs = json.object();
            json.add(docs, "kind", json.string("markdown"));
            json.add(docs, "value", json.string(documentation));
            json.add(item, "documentation", docs);
        }
        JsonBuilder::Value edit = json.object();
        json.add(edit, "range",
                 rangeJson(json, document.rangeOf(
                                     wordRange.offset,
                                     wordRange.length, encoding_)));
        json.add(edit, "newText", json.string(label));
        json.add(item, "textEdit", edit);
        json.push(items, item);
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
        std::set<std::string> seen;
        for (const Builtin &item : builtinAnnotations()) {
            if (seen.insert(item.name).second) {
                addItem(item.name, 7, item.detail,
                        "Builtin annotation.");
            }
        }
        for (const Symbol &symbol : snapshot->file().symbols) {
            if (symbol.kind == SymbolKind::Annotation &&
                seen.insert(symbol.isOverload
                                ? symbol.name + '\x1f' +
                                      symbol.detail
                                : symbol.name)
                        .second) {
                addItem(symbol.name, 7, symbol.detail,
                        symbol.documentation);
            }
        }
        for (const auto &file : index_.allFiles()) {
            for (const Symbol &symbol : file->file().symbols) {
                if (symbol.kind == SymbolKind::Annotation &&
                    symbol.isPublic &&
                    seen.insert(symbol.isOverload
                                ? symbol.name + '\x1f' +
                                      symbol.detail
                                : symbol.name)
                        .second) {
                    addItem(symbol.name, 7, symbol.detail,
                            symbol.documentation);
                }
            }
        }
    } else if (context == Context::Qualified) {
        /* The bound module name is the full qualifier: an
           `as` alias ("strings") or a full path
           ("std::strings"). A qualifier that is only a proper
           prefix of a bound full path ("std" for
           "std::strings") completes to the next path segment.
           Both can apply at once (a crate root bound beside a
           submodule path), so offer both, deduplicated. */
        std::set<std::string> seen;
        bool offered = false;
        if (auto target = resolver.importTarget(*snapshot, qualifier)) {
            offered = true;
            for (const Symbol &symbol : target->file().symbols) {
                if (symbol.scopeOffset == 0 &&
                    symbol.container.empty() && symbol.isPublic &&
                    seen.insert(symbol.isOverload
                                ? symbol.name + '\x1f' +
                                      symbol.detail
                                : symbol.name)
                        .second) {
                    addItem(symbol.name, completionKind(symbol.kind),
                            symbol.detail, symbol.documentation);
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
                std::string rest = import.alias.substr(qualifierPrefix.size());
                std::string segment =
                    rest.substr(0, rest.find("::"));
                if (!segment.empty() &&
                    seen.insert(segment).second) {
                    offered = true;
                    addItem(segment, completionKind(SymbolKind::Module),
                            import.alias, "");
                }
            }
        }
        if (!offered) {
            /* Container fallback: Type::Variant, where the
               type may itself be qualified (lib::Shape::), so
               only the last segment names the container. */
            std::size_t split = qualifier.rfind("::");
            std::string container = split == std::string::npos
                                        ? qualifier
                                        : qualifier.substr(split + 2);
            if (!container.empty()) {
                for (const auto &file : index_.allFiles()) {
                    for (const Symbol &symbol : file->file().symbols) {
                        if (symbol.container == container &&
                            symbol.scopeOffset == 0 &&
                            seen.insert(symbol.isOverload
                                ? symbol.name + '\x1f' +
                                      symbol.detail
                                : symbol.name)
                        .second) {
                            addItem(symbol.name,
                                    completionKind(symbol.kind),
                                    symbol.detail, symbol.documentation);
                        }
                    }
                }
            }
        }
    } else if (context == Context::Member) {
        std::string receiverType;
        std::size_t scope = 0;
        for (const Symbol &symbol : snapshot->file().symbols) {
            if ((symbol.kind == SymbolKind::Function ||
                 symbol.kind == SymbolKind::Method) &&
                symbol.fullRange.contains(offset)) {
                scope = symbol.fullRange.offset;
            }
        }
        if (const Symbol *local = resolver.localNamed(
                snapshot, qualifier, scope, offset)) {
            receiverType = local->typeName;
        }
        std::string base = baseOf(receiverType);
        std::set<std::string> seen;
        for (const auto &file : index_.allFiles()) {
            for (const Symbol &symbol : file->file().symbols) {
                if (symbol.container == base &&
                    symbol.scopeOffset == 0 &&
                    seen.insert(symbol.isOverload
                                ? symbol.name + '\x1f' +
                                      symbol.detail
                                : symbol.name)
                        .second) {
                    addItem(symbol.name, completionKind(symbol.kind),
                            symbol.detail, symbol.documentation);
                }
            }
        }
        for (const std::string &method :
             coreMethodsFor(receiverType.empty() ? base
                                                 : receiverType)) {
            if (seen.insert(method).second) {
                addItem(method, 2, "core method", "");
            }
        }
        if (seen.empty()) {
            /* Unknown receiver: offer member names declared in
               this file rather than nothing. */
            for (const Symbol &symbol : snapshot->file().symbols) {
                if (!symbol.container.empty() &&
                    symbol.scopeOffset == 0 &&
                    seen.insert(symbol.isOverload
                                ? symbol.name + '\x1f' +
                                      symbol.detail
                                : symbol.name)
                        .second) {
                    addItem(symbol.name, completionKind(symbol.kind),
                            symbol.detail, symbol.documentation);
                }
            }
        }
    } else {
        std::set<std::string> seen;
        for (const std::string &keyword : keywords()) {
            if (seen.insert(keyword).second) {
                addItem(keyword, 14, "keyword", "");
            }
        }
        for (const Builtin &builtin : builtins()) {
            if (seen.insert(builtin.name).second) {
                addItem(builtin.name, 3, builtin.detail, "");
            }
        }
        for (const std::string &type : builtinTypes()) {
            if (seen.insert(type).second) {
                addItem(type, 25, "builtin type", "");
            }
        }
        for (const Symbol &symbol : snapshot->file().symbols) {
            bool visible =
                symbol.scopeOffset == 0 ||
                symbol.nameRange.offset < offset;
            if (visible && seen.insert(symbol.isOverload
                                ? symbol.name + '\x1f' +
                                      symbol.detail
                                : symbol.name)
                        .second) {
                addItem(symbol.name, completionKind(symbol.kind),
                        symbol.detail, symbol.documentation);
            }
        }
    }
    json.add(result, "isIncomplete", json.boolean(false));
    json.add(result, "items", items);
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
    if (declarations.empty()) {
        return json.null();
    }
    std::size_t active = 0;
    for (std::size_t i = 0; i < best->argumentRanges.size(); i++) {
        if (best->argumentRanges[i].offset <= offset) {
            active = i;
        }
    }
    JsonBuilder::Value result = json.object();
    JsonBuilder::Value signatures = json.array();
    /* An overload set offers every member signature; the
       checker selects by argument types. */
    for (const Symbol &decl : declarations) {
        JsonBuilder::Value signature = json.object();
        json.add(signature, "label", json.string(decl.detail));
        if (!decl.documentation.empty()) {
            JsonBuilder::Value docs = json.object();
            json.add(docs, "kind", json.string("markdown"));
            json.add(docs, "value",
                     json.string(decl.documentation));
            json.add(signature, "documentation", docs);
        }
        JsonBuilder::Value parameters = json.array();
        for (std::size_t i = 0; i < decl.parameterNames.size();
             i++) {
            JsonBuilder::Value parameter = json.object();
            std::string label = decl.parameterNames[i];
            if (i < decl.parameterTypes.size() &&
                !decl.parameterTypes[i].empty()) {
                label += ": " + decl.parameterTypes[i];
            }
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
