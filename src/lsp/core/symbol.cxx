#include "lsp/core/symbol.hxx"

namespace freya::lsp {

/* LSP SymbolKind values. */
int lspSymbolKind(SymbolKind kind) {
    switch (kind) {
    case SymbolKind::Function: return 12;
    case SymbolKind::Method: return 6;
    case SymbolKind::Struct: return 23;
    case SymbolKind::Class: return 5;
    case SymbolKind::Enum: return 10;
    case SymbolKind::EnumVariant: return 22;
    case SymbolKind::Trait: return 11;
    case SymbolKind::Field: return 8;
    case SymbolKind::Property: return 7;
    case SymbolKind::Constant: return 14;
    case SymbolKind::Alias: return 26;
    case SymbolKind::Macro: return 12;
    case SymbolKind::Annotation: return 5;
    case SymbolKind::Module: return 2;
    case SymbolKind::Parameter: return 13;
    case SymbolKind::Variable: return 13;
    case SymbolKind::TypeParameter: return 26;
    }
    return 13;
}

const char *symbolKindName(SymbolKind kind) {
    switch (kind) {
    case SymbolKind::Function: return "function";
    case SymbolKind::Method: return "method";
    case SymbolKind::Struct: return "structure";
    case SymbolKind::Class: return "class";
    case SymbolKind::Enum: return "enumeration";
    case SymbolKind::EnumVariant: return "enumeration variant";
    case SymbolKind::Trait: return "trait";
    case SymbolKind::Field: return "field";
    case SymbolKind::Property: return "property";
    case SymbolKind::Constant: return "constant";
    case SymbolKind::Alias: return "type alias";
    case SymbolKind::Macro: return "macro";
    case SymbolKind::Annotation: return "annotation";
    case SymbolKind::Module: return "module";
    case SymbolKind::Parameter: return "parameter";
    case SymbolKind::Variable: return "variable";
    case SymbolKind::TypeParameter: return "type parameter";
    }
    return "symbol";
}

} // namespace freya::lsp
