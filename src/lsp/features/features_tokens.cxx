#include "lsp/features/features.hxx"
#include "lsp/core/text.hxx"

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

const std::vector<std::string> &Features::semanticTokenTypes() {
    static const std::vector<std::string> types = {
        "namespace", "type", "class", "enum", "interface",
        "struct", "typeParameter", "parameter", "variable",
        "property", "enumMember", "function", "method",
        "keyword", "modifier", "comment", "string", "number",
        "operator", "decorator",
    };
    return types;
}

const std::vector<std::string> &Features::semanticTokenModifiers() {
    static const std::vector<std::string> modifiers = {
        "declaration", "readonly", "static", "async",
        "defaultLibrary",
    };
    return modifiers;
}

namespace {

int semanticTypeFor(SymbolKind kind) {
    switch (kind) {
    case SymbolKind::Module: return 0;
    case SymbolKind::Alias: return 1;
    case SymbolKind::Class: return 2;
    case SymbolKind::Enum: return 3;
    case SymbolKind::Trait: return 4;
    case SymbolKind::Struct: return 5;
    case SymbolKind::TypeParameter: return 6;
    case SymbolKind::Parameter: return 7;
    case SymbolKind::Variable: return 8;
    case SymbolKind::Field:
    case SymbolKind::Property: return 9;
    case SymbolKind::EnumVariant: return 10;
    case SymbolKind::Function: return 11;
    case SymbolKind::Method: return 12;
    case SymbolKind::Constant: return 8;
    case SymbolKind::Annotation: return 19; /* decorator */
    case SymbolKind::Implement: return 0;
    }
    return 8;
}

} // namespace

JsonBuilder::Value Features::semanticTokens(
    JsonBuilder &json,
    const std::shared_ptr<const ParsedAst> &snapshot,
    std::optional<Range> range) {
    struct Entry {
        std::size_t offset;
        std::size_t length;
        int type;
        int modifiers;
    };
    std::vector<Entry> entries;
    FeatureResolver resolver(*this);
    std::set<std::size_t> classified;
    for (const Symbol &symbol : snapshot->file().symbols) {
        if (symbol.kind == SymbolKind::Implement) {
            continue; /* selection range is the keyword */
        }
        int modifiers = 1; /* declaration */
        if (symbol.kind == SymbolKind::Constant ||
            (symbol.kind == SymbolKind::Variable &&
             !symbol.isMutable)) {
            modifiers |= 2; /* readonly */
        }
        if (symbol.isStatic) {
            modifiers |= 4;
        }
        if (symbol.isAsync) {
            modifiers |= 8;
        }
        entries.push_back({symbol.nameRange.offset,
                           symbol.nameRange.length,
                           semanticTypeFor(symbol.kind), modifiers});
        classified.insert(symbol.nameRange.offset);
    }
    for (const Reference &ref : snapshot->file().references) {
        if (classified.count(ref.range.offset) > 0) {
            continue;
        }
        int type = 8;
        int modifiers = 0;
        auto declarations = resolver.resolve(snapshot, ref);
        if (!declarations.empty()) {
            type = semanticTypeFor(declarations.front().kind);
            if (declarations.front().isStatic) {
                modifiers |= 4;
            }
            if (declarations.front().isAsync) {
                modifiers |= 8;
            }
            if (declarations.front().kind == SymbolKind::Constant) {
                modifiers |= 2;
            }
            if (isSynthetic(declarations.front())) {
                modifiers |= 16; /* defaultLibrary */
            }
        } else if (builtinNamed(ref.name) != nullptr) {
            type = 11;
            modifiers |= 16;
        } else if (std::find(builtinTypes().begin(),
                             builtinTypes().end(), ref.name) !=
                   builtinTypes().end()) {
            type = 1;
            modifiers |= 16;
        } else if (ref.role == ReferenceRole::Type) {
            type = 1;
        } else if (ref.role == ReferenceRole::Field ||
                   ref.role == ReferenceRole::Method) {
            type = ref.role == ReferenceRole::Field ? 9 : 12;
        } else if (ref.role == ReferenceRole::Variant) {
            type = 10;
        } else if (ref.role == ReferenceRole::Call) {
            type = 11;
        } else if (ref.role == ReferenceRole::Qualified) {
            type = 0;
        }
        entries.push_back(
            {ref.range.offset, ref.range.length, type, modifiers});
        classified.insert(ref.range.offset);
    }
    for (const TokenInfo &token : snapshot->tokens()) {
        int type = -1;
        if (token.kind == TokenClass::Keyword) {
            type = 13;
        } else if (token.kind == TokenClass::Number) {
            type = 17;
        } else if (token.kind == TokenClass::String) {
            type = 16;
        } else if (token.kind == TokenClass::Operator) {
            type = 18;
        } else if (token.kind == TokenClass::Identifier &&
                   classified.count(token.range.offset) == 0) {
            if (std::find(builtinTypes().begin(),
                          builtinTypes().end(), token.text) !=
                builtinTypes().end()) {
                type = 1;
                entries.push_back({token.range.offset,
                                   token.range.length, type, 16});
                continue;
            }
            static const char *const contextual[] = {
                "STATIC", "OVERLOAD", "RETURNS", "CONSTANT",
                "GENERIC", "WHERE", "PROPERTY", "CONSTRUCTOR",
                "SELF", "SET", "TEST", "IMMUTABLE", "VALUE",
                "REFERENCE", "SETUP", "TEARDOWN", "FROM",
                "DYNAMIC", "REPRESENTATION", "OTHERWISE",
                "CLASS", "ANONYMOUS", "CAPTURE", "FOREIGN",
                "NATIVE", "LIBRARY", "SYMBOL", "SHADOW",
                "SELECT", "DEFAULT", "AFTER", "DIV", "MAP",
                "FIELD", "ABSENT", "ERROR", "PACKED",
                "TRANSPARENT",
            };
            bool contextualKeyword = false;
            for (const char *word : contextual) {
                if (token.text == word) {
                    contextualKeyword = true;
                    break;
                }
            }
            if (contextualKeyword) {
                type = 13;
            } else {
                type = 8;
            }
        }
        if (type >= 0 && token.range.length > 0) {
            entries.push_back(
                {token.range.offset, token.range.length, type, 0});
        }
    }
    /* Comments: structured COMMENT blocks arrive as comment
       tokens; block comments are scanned for outside string
       token ranges, nesting as the lexer nests them. A
       semantic token is single-line, so a comment spanning
       lines contributes one entry per line. */
    {
        const std::string &text = snapshot->text();
        std::vector<ByteRange> strings;
        auto pushComment = [&](std::size_t begin, std::size_t end) {
            std::size_t line = begin;
            while (line < end) {
                std::size_t newline = text.find('\n', line);
                std::size_t lineEnd =
                    newline == std::string::npos || newline > end
                        ? end
                        : newline;
                if (lineEnd > line) {
                    entries.push_back({line, lineEnd - line, 15, 0});
                }
                if (newline == std::string::npos || newline >= end) {
                    break;
                }
                line = newline + 1;
            }
        };
        for (const TokenInfo &token : snapshot->tokens()) {
            if (token.kind == TokenClass::String) {
                strings.push_back(token.range);
            } else if (token.kind == TokenClass::Comment) {
                pushComment(token.range.offset,
                            token.range.offset + token.range.length);
            }
        }
        for (std::size_t i = 0; i + 1 < text.size(); i++) {
            if (text[i] != '/' || text[i + 1] != '*') {
                continue;
            }
            bool inString = false;
            for (const ByteRange &stringRange : strings) {
                if (stringRange.contains(i)) {
                    inString = true;
                    break;
                }
            }
            if (inString) {
                continue;
            }
            std::size_t begin = i;
            int depth = 0;
            while (i + 1 < text.size()) {
                if (text[i] == '/' && text[i + 1] == '*') {
                    depth++;
                    i += 2;
                } else if (text[i] == '*' && text[i + 1] == '/') {
                    depth--;
                    i += 2;
                    if (depth == 0) {
                        break;
                    }
                } else {
                    i++;
                }
            }
            pushComment(begin, i);
            if (i >= text.size()) {
                break;
            }
            i--;
        }
    }
    std::sort(entries.begin(), entries.end(),
              [](const Entry &left, const Entry &right) {
                  return left.offset < right.offset;
              });
    Document document(snapshot->uri(), snapshot->text(), 0);
    std::optional<std::size_t> rangeStart;
    std::optional<std::size_t> rangeEnd;
    if (range.has_value()) {
        rangeStart = document.offsetAt(range->start, encoding_);
        rangeEnd = document.offsetAt(range->end, encoding_);
    }
    JsonBuilder::Value data = json.array();
    std::int64_t prevLine = 0;
    std::int64_t prevChar = 0;
    bool first = true;
    for (const Entry &entry : entries) {
        if (rangeStart.has_value() &&
            (entry.offset < *rangeStart ||
             entry.offset >= *rangeEnd)) {
            continue;
        }
        Position position =
            document.positionAt(entry.offset, encoding_);
        Position end = document.positionAt(
            entry.offset + entry.length, encoding_);
        if (end.line != position.line) {
            continue; /* semantic tokens are single-line */
        }
        std::int64_t deltaLine =
            first ? position.line : position.line - prevLine;
        std::int64_t deltaChar =
            (first || deltaLine > 0)
                ? position.character
                : position.character - prevChar;
        if (deltaLine < 0 || deltaChar < 0) {
            continue;
        }
        json.push(data, json.integer(deltaLine));
        json.push(data, json.integer(deltaChar));
        json.push(data, json.integer(end.character -
                                     position.character));
        json.push(data, json.integer(entry.type));
        json.push(data, json.integer(entry.modifiers));
        prevLine = position.line;
        prevChar = position.character;
        first = false;
    }
    JsonBuilder::Value result = json.object();
    json.add(result, "data", data);
    return result;
}

JsonBuilder::Value Features::inlayHints(
    JsonBuilder &json,
    const std::shared_ptr<const ParsedAst> &snapshot, Range range) {
    JsonBuilder::Value result = json.array();
    Document document(snapshot->uri(), snapshot->text(), 0);
    std::size_t start =
        document.offsetAt(range.start, encoding_).value_or(0);
    std::size_t end = document.offsetAt(range.end, encoding_)
                          .value_or(snapshot->text().size());
    auto addHint = [&](std::size_t offset, const std::string &label,
                       int kind, bool paddingLeft,
                       bool paddingRight) {
        if (offset < start || offset > end) {
            return;
        }
        JsonBuilder::Value hint = json.object();
        json.add(hint, "position",
                 positionJson(json,
                              document.positionAt(offset,
                                                  encoding_)));
        json.add(hint, "label", json.string(label));
        json.add(hint, "kind", json.integer(kind));
        json.add(hint, "paddingLeft", json.boolean(paddingLeft));
        json.add(hint, "paddingRight", json.boolean(paddingRight));
        json.push(result, hint);
    };
    if (options_.inlayTypeHints) {
        for (const FileSymbols::CaptureHint &hint :
             snapshot->file().captureHints) {
            addHint(hint.offset, " " + hint.label, 1, false, false);
        }
        for (const Symbol &symbol : snapshot->file().symbols) {
            if (symbol.kind == SymbolKind::Variable &&
                symbol.typeIsInferred && !symbol.typeName.empty()) {
                addHint(symbol.nameRange.offset +
                            symbol.nameRange.length,
                        ": " + symbol.typeName, 1, false, false);
            }
        }
    }
    if (options_.inlayParameterNames) {
        FeatureResolver resolver(*this);
        for (const Reference &ref : snapshot->file().references) {
            if (ref.argumentRanges.empty()) {
                continue;
            }
            auto declarations = resolver.resolve(snapshot, ref);
            if (declarations.empty()) {
                continue;
            }
            const Symbol &decl = declarations.front();
            /* Skip the self parameter of methods: it is not
               written at the call site. */
            std::size_t skip = 0;
            if (!decl.parameterNames.empty() &&
                decl.parameterNames.front() == "SELF") {
                skip = 1;
            }
            for (std::size_t i = 0; i < ref.argumentRanges.size();
                 i++) {
                std::size_t param = i + skip;
                if (param >= decl.parameterNames.size()) {
                    break;
                }
                if (i < ref.argumentNamed.size() &&
                    ref.argumentNamed[i]) {
                    continue;
                }
                if (i < ref.argumentNames.size() &&
                    ref.argumentNames[i] ==
                        decl.parameterNames[param]) {
                    continue;
                }
                addHint(ref.argumentRanges[i].offset,
                        decl.parameterNames[param] + ":", 2, false,
                        true);
            }
        }
    }
    return result;
}

JsonBuilder::Value Features::codeActions(
    JsonBuilder &json,
    const std::shared_ptr<const ParsedAst> &snapshot, Range range,
    const std::vector<Diagnostic> &diagnostics) {
    JsonBuilder::Value result = json.array();
    Document document(snapshot->uri(), snapshot->text(), 0);
    std::size_t start =
        document.offsetAt(range.start, encoding_).value_or(0);
    std::size_t end = document.offsetAt(range.end, encoding_)
                          .value_or(snapshot->text().size());
    auto addActionMulti =
        [&](const std::string &title, const std::string &kind,
            const std::vector<std::pair<ByteRange, std::string>>
                &actionEdits) {
            JsonBuilder::Value action = json.object();
            json.add(action, "title", json.string(title));
            json.add(action, "kind", json.string(kind));
            JsonBuilder::Value edit = json.object();
            JsonBuilder::Value changes = json.object();
            JsonBuilder::Value edits = json.array();
            for (const auto &[editRange, newText] : actionEdits) {
                JsonBuilder::Value textEdit = json.object();
                json.add(textEdit, "range",
                         rangeJson(json,
                                   document.rangeOf(
                                       editRange.offset,
                                       editRange.length,
                                       encoding_)));
                json.add(textEdit, "newText",
                         json.string(newText));
                json.push(edits, textEdit);
            }
            json.add(changes, snapshot->uri(), edits);
            json.add(edit, "changes", changes);
            json.add(action, "edit", edit);
            json.push(result, action);
        };
    auto addAction = [&](const std::string &title,
                         const std::string &kind, ByteRange editRange,
                         const std::string &newText) {
        addActionMulti(title, kind, {{editRange, newText}});
    };
    for (const Diagnostic &diagnostic : diagnostics) {
        if (diagnostic.range.offset < start ||
            diagnostic.range.offset > end) {
            continue;
        }
        /* Visibility and mutability quickfixes. */
        if (diagnostic.message.find(
                "must declare 'PRIVATE', 'PUBLIC', or "
                "'EXPORT'") !=
            std::string::npos) {
            std::size_t insert = diagnostic.range.offset;
            {
                const std::string &text = snapshot->text();
                std::size_t lineStart =
                    text.rfind('\n', insert == 0 ? 0 : insert - 1);
                lineStart = lineStart == std::string::npos
                                ? 0
                                : lineStart + 1;
                std::string prefix =
                    text.substr(lineStart, insert - lineStart);
                /* Only prefix words may precede the keyword;
                   visibility goes before GENERIC and friends,
                   after indentation. */
                std::size_t first =
                    prefix.find_first_not_of(" \t");
                if (first != std::string::npos)
                    insert = lineStart + first;
            }
            addAction("Declare 'PUBLIC'", "quickfix",
                      {insert, 0}, "PUBLIC ");
            addAction("Declare 'PRIVATE'", "quickfix",
                      {insert, 0}, "PRIVATE ");
            addAction("Declare 'EXPORT'", "quickfix",
                      {insert, 0}, "EXPORT ");
            continue;
        }
        if (diagnostic.message.find("because it is immutable") !=
                std::string::npos ||
            diagnostic.message.find("but it is immutable") !=
                std::string::npos ||
            diagnostic.message.find("cannot rebind reference") !=
                std::string::npos) {
            ByteRange word;
            std::string name = wordAt(
                snapshot->text(), diagnostic.range.offset, word);
            FeatureResolver resolver(*this);
            auto occurrence =
                resolver.occurrenceAt(snapshot, word.offset);
            if (!name.empty() &&
                occurrence.declarations.size() == 1) {
                const Symbol &decl = occurrence.declarations.front();
                if (decl.uri == snapshot->uri() &&
                    (decl.kind == SymbolKind::Variable ||
                     decl.kind == SymbolKind::Parameter) &&
                    !decl.isMutable) {
                    /* Replace the IMMUTABLE token of this
                       declaration, preserving VALUE/REFERENCE
                       and SHADOW. Search backwards on the
                       declaration line only. */
                    const std::string &text = snapshot->text();
                    std::size_t lineStart = text.rfind(
                        '\n', decl.nameRange.offset == 0
                                  ? 0
                                  : decl.nameRange.offset - 1);
                    lineStart = lineStart == std::string::npos
                                    ? 0
                                    : lineStart + 1;
                    std::string line = text.substr(
                        lineStart,
                        decl.nameRange.offset - lineStart);
                    std::size_t at = line.rfind("IMMUTABLE");
                    if (at != std::string::npos) {
                        addAction(
                            "Declare '" + name +
                                "' as MUTABLE (replace IMMUTABLE)",
                            "quickfix",
                            {lineStart + at, 9}, "MUTABLE");
                    }
                }
            }
            continue;
        }
        if (diagnostic.message.find("missing type annotation") !=
                std::string::npos &&
            diagnostic.help.find("write '") != std::string::npos) {
            std::size_t colon = diagnostic.help.find(": ");
            std::size_t quote = diagnostic.help.find('\'', colon);
            if (colon != std::string::npos &&
                quote != std::string::npos) {
                std::string type = diagnostic.help.substr(
                    colon + 2, quote - colon - 2);
                /* Preserve the full written type: ARRAY OF
                   integer, Maybe OF integer, Map OF string
                   TO integer, Function(...) RETURNS .... */
                while (!type.empty() &&
                       (type.back() == ' ' || type.back() == '\t'))
                    type.pop_back();
                if (!type.empty() && type != "type") {
                    addAction("Add type annotation ': " + type + "'",
                              "quickfix",
                              {diagnostic.range.offset +
                                   diagnostic.range.length,
                               0},
                              ": " + type);
                }
            }
            continue;
        }
        /* did-you-mean quickfix from the checker's help. */
        const std::string marker = "did you mean '";
        std::size_t at = diagnostic.help.find(marker);
        if (at == std::string::npos) {
            at = diagnostic.message.find(marker);
            if (at != std::string::npos) {
                std::size_t nameStart = at + marker.size();
                std::size_t nameEnd =
                    diagnostic.message.find('\'', nameStart);
                if (nameEnd != std::string::npos) {
                    std::string suggestion = diagnostic.message.substr(
                        nameStart, nameEnd - nameStart);
                    ByteRange word;
                    wordAt(snapshot->text(), diagnostic.range.offset,
                           word);
                    addAction("Change to '" + suggestion + "'",
                              "quickfix", word, suggestion);
                }
            }
            continue;
        }
        std::size_t nameStart = at + marker.size();
        std::size_t nameEnd = diagnostic.help.find('\'', nameStart);
        if (nameEnd == std::string::npos) {
            continue;
        }
        std::string suggestion =
            diagnostic.help.substr(nameStart, nameEnd - nameStart);
        ByteRange word;
        wordAt(snapshot->text(), diagnostic.range.offset, word);
        addAction("Change to '" + suggestion + "'", "quickfix", word,
                  suggestion);
    }
    /* Missing import: offer every viable candidate as its
       own explicitly titled action; never silently choose
       the first module exporting the name. */
    for (const Diagnostic &diagnostic : diagnostics) {
        if (diagnostic.range.offset < start ||
            diagnostic.range.offset > end) {
            continue;
        }
        ByteRange word;
        std::string name =
            wordAt(snapshot->text(), diagnostic.range.offset, word);
        if (name.empty() || diagnostic.message.find(name) ==
                                std::string::npos) {
            continue;
        }
        struct Candidate {
            std::string importPath;
            std::string detail;
        };
        std::vector<Candidate> candidates;
        std::set<std::string> seenPaths;
        for (const auto &file :
             index_.allFilesIncludingDetached()) {
            if (file->uri() == snapshot->uri() ||
                file->path().empty()) {
                continue;
            }
            for (const Symbol &symbol : file->file().symbols) {
                if (symbol.name == name && symbol.isPublic &&
                    symbol.scopeOffset == 0 &&
                    symbol.container.empty() &&
                    symbol.kind != SymbolKind::Implement &&
                    symbol.kind != SymbolKind::Module) {
                    std::string importPath =
                        index_.importPathForFile(snapshot->path(),
                                                 file->path());
                    if (importPath.empty() ||
                        !seenPaths.insert(importPath).second) {
                        continue;
                    }
                    candidates.push_back(
                        {importPath, symbol.detail});
                }
            }
        }
        std::sort(candidates.begin(), candidates.end(),
                  [](const Candidate &a, const Candidate &b) {
                      return a.importPath < b.importPath;
                  });
        for (const Candidate &candidate : candidates) {
            const std::string &importPath = candidate.importPath;
            std::size_t cut = importPath.rfind("::");
            std::string stem = cut == std::string::npos
                                   ? importPath
                                   : importPath.substr(cut + 2);
            std::string parent = cut == std::string::npos
                                     ? importPath
                                     : importPath.substr(0, cut);
            if (!isValidIdentifier(stem)) {
                continue;
            }
            bool directBound = false;
            bool stemBoundElsewhere = false;
            bool stemBoundSame = false;
            for (const Import &import : snapshot->file().imports) {
                if (import.path == importPath &&
                    import.itemName == name) {
                    directBound = true;
                }
                if (import.alias == name &&
                    !(import.path == importPath &&
                      import.itemName == name)) {
                    directBound = true;
                }
                if (import.alias == stem) {
                    if (import.path == parent &&
                        import.itemName == stem) {
                        stemBoundSame = true;
                    } else {
                        stemBoundElsewhere = true;
                    }
                }
            }
            if (!directBound) {
                addAction("Import '" + name + "' from " +
                              importPath + " (" +
                              candidate.detail + ")",
                          "quickfix", {0, 0},
                          "FROM " + importPath + " IMPORT " +
                              name + "\n");
            }
            if (!stemBoundElsewhere) {
                std::vector<std::pair<ByteRange, std::string>>
                    edits;
                if (!stemBoundSame) {
                    edits.push_back(
                        {{0, 0}, "FROM " + parent + " IMPORT " +
                                     stem + "\n"});
                }
                edits.push_back({word, stem + "::" + name});
                addActionMulti(
                    "Import " + importPath + " as " + stem +
                        " and qualify as " + stem + "::" + name +
                        " (" + candidate.detail + ")",
                    "quickfix", edits);
            }
        }
    }
    return result;
}

JsonBuilder::Value Features::formatting(
    JsonBuilder &json,
    const std::shared_ptr<const ParsedAst> &snapshot) {
    JsonBuilder::Value result = json.array();
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    freya_diag_init(&diags);
    char *formatted = freya_format_source(
        arena, snapshot->text().data(), snapshot->text().size(),
        &diags);
    if (formatted != nullptr &&
        snapshot->text() != formatted) {
        Document document(snapshot->uri(), snapshot->text(), 0);
        JsonBuilder::Value edit = json.object();
        Range whole{{0, 0},
                    document.positionAt(snapshot->text().size(),
                                        encoding_)};
        json.add(edit, "range", rangeJson(json, whole));
        json.add(edit, "newText", json.string(formatted));
        json.push(result, edit);
    }
    std::free(formatted);
    freya_arena_free(arena);
    return result;
}

namespace {

std::string trimmedLine(const std::string &line) {
    std::size_t first = line.find_first_not_of(" \t\r");
    if (first == std::string::npos) {
        return "";
    }
    std::size_t last = line.find_last_not_of(" \t\r");
    return line.substr(first, last - first + 1);
}

bool startsWord(const std::string &line, const char *word) {
    std::size_t length = std::string(word).size();
    return line.compare(0, length, word) == 0 &&
           (line.size() == length ||
            !(std::isalnum(
                  static_cast<unsigned char>(line[length])) ||
              line[length] == '_'));
}

bool endsColon(const std::string &line) {
    return !line.empty() && line.back() == ':';
}

/* A line that opens a block body one tab deeper: a header
   ending in a colon, or a COMMENT, ANNOTATIONS, or section
   header. ELSE, CASE, and DEFAULT headers are handled by
   the caller: their body sits at the depth the enclosing
   block already established. */
bool opensBlock(const std::string &line) {
    static const char *const headers[] = {
        "COMMENT", "ANNOTATIONS", "DESCRIPTION", "EXAMPLE",
        "OUTPUT", "OUTPUT WITHOUT TRAILING NEWLINE", "RETURNS",
    };
    for (const char *header : headers) {
        if (line == header) {
            return true;
        }
    }
    return endsColon(line);
}

} // namespace

JsonBuilder::Value Features::onTypeFormatting(
    JsonBuilder &json,
    const std::shared_ptr<const ParsedAst> &snapshot,
    std::size_t offset, const std::string &character) {
    JsonBuilder::Value result = json.array();
    const std::string &text = snapshot->text();
    if (offset > text.size()) {
        return result;
    }
    std::size_t lineStart =
        offset == 0 ? 0 : text.rfind('\n', offset - 1);
    lineStart = lineStart == std::string::npos ? 0 : lineStart + 1;
    std::size_t lineEnd = text.find('\n', lineStart);
    if (lineEnd == std::string::npos) {
        lineEnd = text.size();
    }
    std::string line =
        trimmedLine(text.substr(lineStart, lineEnd - lineStart));
    bool isEnd = character == "D" && line == "END" &&
                 offset == lineStart +
                               (text.find_first_not_of(
                                    " \t", lineStart) -
                                lineStart) +
                               3;
    bool isElse = character == ":" && endsColon(line) &&
                  startsWord(line, "ELSE");
    bool isArm = character == ":" && endsColon(line) &&
                 (startsWord(line, "CASE") ||
                  startsWord(line, "DEFAULT"));
    if (!isEnd && !isElse && !isArm) {
        return result;
    }
    /* Body depth established by the lines before this one:
       an opener deepens it, END shallows it, and an ELSE or
       arm header leaves it where the enclosing block put
       it. END and ELSE align one tab shallower than the
       body; an arm aligns with the body depth itself,
       because MATCH already deepened past its own line. */
    int depth = 0;
    std::size_t at = 0;
    while (at < lineStart) {
        std::size_t end = text.find('\n', at);
        if (end == std::string::npos || end >= lineStart) {
            break;
        }
        std::string prior =
            trimmedLine(text.substr(at, end - at));
        if (startsWord(prior, "END")) {
            depth = depth > 0 ? depth - 1 : 0;
        } else if ((startsWord(prior, "ELSE") ||
                    startsWord(prior, "CASE") ||
                    startsWord(prior, "DEFAULT")) &&
                   endsColon(prior)) {
            /* arm or else body: depth already established */
        } else if (opensBlock(prior)) {
            depth++;
        }
        at = end + 1;
    }
    int desired = isArm ? depth : (depth > 0 ? depth - 1 : 0);
    std::size_t firstText =
        text.find_first_not_of(" \t", lineStart);
    if (firstText == std::string::npos || firstText > lineEnd) {
        firstText = lineEnd;
    }
    std::string indent(static_cast<std::size_t>(desired), '\t');
    if (text.compare(lineStart, firstText - lineStart, indent) ==
        0) {
        return result;
    }
    Document document(snapshot->uri(), text, 0);
    JsonBuilder::Value edit = json.object();
    Range range{document.positionAt(lineStart, encoding_),
                document.positionAt(firstText, encoding_)};
    json.add(edit, "range", rangeJson(json, range));
    json.add(edit, "newText", json.string(indent));
    json.push(result, edit);
    return result;
}

} // namespace freya::lsp
