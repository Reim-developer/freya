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

namespace freya::lsp {
using namespace detail;

bool isKeywordName(const std::string &name) {
    return std::find(keywords().begin(), keywords().end(), name) !=
           keywords().end();
}

bool isValidIdentifier(const std::string &name) {
    if (name.empty() || isKeywordName(name)) {
        return false;
    }
    if (!(std::isalpha(static_cast<unsigned char>(name[0])) ||
          name[0] == '_')) {
        return false;
    }
    for (char ch : name) {
        if (!identChar(ch)) {
            return false;
        }
    }
    return true;
}


/* Named blocks close with END KIND name, so renaming a
   declaration also renames its closing name. Scan the
   declaration file for END KIND <name> occurrences and
   return the name ranges. */
static std::vector<ByteRange> namedEndRanges(
    const std::string &text, const std::string &name) {
    static const char *kinds[] = {
        "FUNCTION", "CLASS", "STRUCTURE", "ENUMERATION",
        "TRAIT", "IMPLEMENT", "PROPERTY", "ANNOTATION",
        "MACRO_RULES",
    };
    std::vector<ByteRange> ranges;
    for (const char *kind : kinds) {
        std::string needle = std::string("END ") + kind + " " + name;
        std::size_t at = 0;
        while ((at = text.find(needle, at)) != std::string::npos) {
            std::size_t nameAt = at + needle.size() - name.size();
            std::size_t after = at + needle.size();
            bool boundaryBefore =
                at == 0 ||
                !(std::isalnum(static_cast<unsigned char>(
                      text[at - 1])) ||
                  text[at - 1] == '_');
            bool boundaryAfter =
                after >= text.size() ||
                !(std::isalnum(static_cast<unsigned char>(
                      text[after])) ||
                  text[after] == '_');
            if (boundaryBefore && boundaryAfter) {
                ranges.push_back({nameAt, name.size()});
            }
            at = after;
        }
    }
    return ranges;
}

JsonBuilder::Value Features::positionJson(JsonBuilder &json,
                                          Position position) {
    JsonBuilder::Value result = json.object();
    json.add(result, "line", json.integer(position.line));
    json.add(result, "character", json.integer(position.character));
    return result;
}

JsonBuilder::Value Features::rangeJson(JsonBuilder &json,
                                       Range range) {
    JsonBuilder::Value result = json.object();
    json.add(result, "start", positionJson(json, range.start));
    json.add(result, "end", positionJson(json, range.end));
    return result;
}

JsonBuilder::Value Features::locationJson(JsonBuilder &json,
                                          const std::string &uri,
                                          const std::string &text,
                                          ByteRange range) {
    Document document(uri, text, 0);
    JsonBuilder::Value result = json.object();
    json.add(result, "uri", json.string(uri));
    json.add(result, "range",
             rangeJson(json, document.rangeOf(range.offset,
                                              range.length,
                                              encoding_)));
    return result;
}

namespace {

std::string hoverMarkdown(const Symbol &symbol) {
    std::string result = "```freya\n" + symbol.detail + "\n```";
    if (!symbol.documentation.empty()) {
        result += "\n\n" + symbol.documentation;
    }
    if (symbol.typeIsInferred && !symbol.typeName.empty()) {
        result += "\n\nType inferred from the initializer.";
    }
    return result;
}

} // namespace

JsonBuilder::Value Features::hover(
    JsonBuilder &json,
    const std::shared_ptr<const ParsedAst> &snapshot,
    std::size_t offset) {
    FeatureResolver resolver(*this);
    auto occurrence = resolver.occurrenceAt(snapshot, offset);
    std::string markdown;
    if (!occurrence.declarations.empty()) {
        /* An overload set hovers as the whole set: the
           checker selects the member by argument types,
           which a name occurrence alone does not fix. */
        markdown = hoverMarkdown(occurrence.declarations.front());
        for (std::size_t i = 1; i < occurrence.declarations.size();
             i++) {
            const Symbol &decl = occurrence.declarations[i];
            if (decl.name ==
                    occurrence.declarations.front().name &&
                decl.detail !=
                    occurrence.declarations.front().detail) {
                markdown += "\n\n" + hoverMarkdown(decl);
            }
        }
    } else if ([&] {
                   for (const Builtin &item :
                        builtinAnnotations()) {
                       if (occurrence.name == item.name) {
                           markdown =
                               "```freya\n" +
                               std::string(item.detail) +
                               "\n```\n\nBuiltin annotation.";
                           return true;
                       }
                   }
                   return false;
               }()) {
    } else if (isBuiltinName(occurrence.name)) {
        for (const Builtin &builtin : builtins()) {
            if (occurrence.name == builtin.name) {
                markdown = "```freya\n" + std::string(builtin.detail) +
                           "\n```\n\nBuiltin: no import needed.";
            }
        }
    } else if (std::find(builtinTypes().begin(), builtinTypes().end(),
                         occurrence.name) != builtinTypes().end()) {
        markdown = "```freya\ntype " + occurrence.name +
                   "\n```\n\nBuiltin type.";
    } else {
        return json.null();
    }
    JsonBuilder::Value result = json.object();
    JsonBuilder::Value contents = json.object();
    json.add(contents, "kind", json.string("markdown"));
    json.add(contents, "value", json.string(markdown));
    json.add(result, "contents", contents);
    Document document(snapshot->uri(), snapshot->text(), 0);
    json.add(result, "range",
             rangeJson(json, document.rangeOf(
                                 occurrence.range.offset,
                                 occurrence.range.length,
                                 encoding_)));
    return result;
}

JsonBuilder::Value Features::definition(
    JsonBuilder &json,
    const std::shared_ptr<const ParsedAst> &snapshot,
    std::size_t offset) {
    FeatureResolver resolver(*this);
    auto occurrence = resolver.occurrenceAt(snapshot, offset);
    if (occurrence.declarations.empty()) {
        return json.null();
    }
    JsonBuilder::Value result = json.array();
    std::set<std::string> seen;
    for (const Symbol &decl : occurrence.declarations) {
        std::string key = decl.uri + ":" +
                          std::to_string(decl.nameRange.offset);
        if (!seen.insert(key).second) {
            continue;
        }
        auto file = index_.findByUri(decl.uri);
        std::string text = file == nullptr ? snapshot->text()
                                           : file->text();
        json.push(result, locationJson(json, decl.uri, text,
                                       decl.nameRange));
    }
    return result;
}

JsonBuilder::Value Features::references(
    JsonBuilder &json,
    const std::shared_ptr<const ParsedAst> &snapshot,
    std::size_t offset, bool includeDeclaration) {
    FeatureResolver resolver(*this);
    auto occurrence = resolver.occurrenceAt(snapshot, offset);
    JsonBuilder::Value result = json.array();
    if (occurrence.declarations.empty()) {
        return result;
    }
    const Symbol &decl = occurrence.declarations.front();
    if (includeDeclaration) {
        for (const Symbol &member : resolver.overloadSet(decl)) {
            auto file = index_.findByUri(member.uri);
            json.push(result,
                      locationJson(json, member.uri,
                                   file == nullptr
                                       ? snapshot->text()
                                       : file->text(),
                                   member.nameRange));
        }
    }
    for (const auto &[file, ref] : resolver.referencesTo(decl)) {
        json.push(result, locationJson(json, file->uri(),
                                       file->text(), ref.range));
    }
    return result;
}

JsonBuilder::Value Features::documentHighlight(
    JsonBuilder &json,
    const std::shared_ptr<const ParsedAst> &snapshot,
    std::size_t offset) {
    FeatureResolver resolver(*this);
    auto occurrence = resolver.occurrenceAt(snapshot, offset);
    JsonBuilder::Value result = json.array();
    if (occurrence.declarations.empty()) {
        return result;
    }
    const Symbol &decl = occurrence.declarations.front();
    Document document(snapshot->uri(), snapshot->text(), 0);
    auto addHighlight = [&](ByteRange range, int kind) {
        JsonBuilder::Value item = json.object();
        json.add(item, "range",
                 rangeJson(json, document.rangeOf(range.offset,
                                                  range.length,
                                                  encoding_)));
        json.add(item, "kind", json.integer(kind));
        json.push(result, item);
    };
    for (const Symbol &member : resolver.overloadSet(decl)) {
        if (member.uri == snapshot->uri()) {
            addHighlight(member.nameRange, 3); /* Write */
        }
    }
    for (const auto &[file, ref] : resolver.referencesTo(decl)) {
        if (file->uri() == snapshot->uri()) {
            addHighlight(ref.range, 2); /* Read */
        }
    }
    return result;
}

std::optional<std::string> Features::prepareRename(
    JsonBuilder &json,
    const std::shared_ptr<const ParsedAst> &snapshot,
    std::size_t offset, JsonBuilder::Value &result) {
    FeatureResolver resolver(*this);
    auto occurrence = resolver.occurrenceAt(snapshot, offset);
    if (occurrence.declarations.empty()) {
        return std::string("no symbol at this position to rename");
    }
    const Symbol &decl = occurrence.declarations.front();
    if (decl.detail.find("constructor(") != std::string::npos ||
        decl.name == "SELF") {
        return std::string("this name is fixed by the language");
    }
    Document document(snapshot->uri(), snapshot->text(), 0);
    result = json.object();
    json.add(result, "range",
             rangeJson(json, document.rangeOf(
                                 occurrence.range.offset,
                                 occurrence.range.length,
                                 encoding_)));
    json.add(result, "placeholder", json.string(occurrence.name));
    return std::nullopt;
}

std::optional<std::string> Features::rename(
    JsonBuilder &json,
    const std::shared_ptr<const ParsedAst> &snapshot,
    std::size_t offset, const std::string &newName,
    JsonBuilder::Value &result) {
    if (!isValidIdentifier(newName)) {
        return std::string("'" + newName +
                           "' is not a valid Freya identifier");
    }
    FeatureResolver resolver(*this);
    auto occurrence = resolver.occurrenceAt(snapshot, offset);
    if (occurrence.declarations.empty()) {
        return std::string("no symbol at this position to rename");
    }
    const Symbol &decl = occurrence.declarations.front();
    if (decl.name == "SELF" || decl.name == "NEW") {
        return std::string("this name is fixed by the language");
    }
    /* WorkspaceEdit with documentChanges, so each file edit
       carries the version the client must still hold for
       open documents. */
    result = json.object();
    JsonBuilder::Value changes = json.array();
    std::map<std::string, std::vector<std::pair<
                              std::shared_ptr<const ParsedAst>,
                              ByteRange>>>
        byUri;
    for (const Symbol &member : resolver.overloadSet(decl)) {
        auto memberFile = index_.findByUri(member.uri);
        if (memberFile == nullptr) {
            memberFile = snapshot;
        }
        byUri[member.uri].emplace_back(memberFile,
                                       member.nameRange);
        for (ByteRange range :
             namedEndRanges(memberFile->text(), decl.name)) {
            byUri[member.uri].emplace_back(memberFile, range);
        }
    }
    for (const auto &[file, ref] : resolver.referencesTo(decl)) {
        byUri[file->uri()].emplace_back(file, ref.range);
    }
    for (const auto &[uri, edits] : byUri) {
        JsonBuilder::Value change = json.object();
        JsonBuilder::Value textDocument = json.object();
        json.add(textDocument, "uri", json.string(uri));
        json.add(textDocument, "version",
                 json.integer(edits.front().first->version()));
        json.add(change, "textDocument", textDocument);
        JsonBuilder::Value editArray = json.array();
        std::set<std::size_t> seen;
        for (const auto &[file, range] : edits) {
            if (!seen.insert(range.offset).second) {
                continue;
            }
            Document document(uri, file->text(), 0);
            JsonBuilder::Value edit = json.object();
            json.add(edit, "range",
                     rangeJson(json, document.rangeOf(
                                         range.offset, range.length,
                                         encoding_)));
            json.add(edit, "newText", json.string(newName));
            json.push(editArray, edit);
        }
        json.add(change, "edits", editArray);
        json.push(changes, change);
    }
    json.add(result, "documentChanges", changes);
    return std::nullopt;
}

} // namespace freya::lsp
