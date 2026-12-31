#ifndef FREYA_LSP_FEATURES_INTERNAL_HXX
#define FREYA_LSP_FEATURES_INTERNAL_HXX

#include <algorithm>
#include <cctype>
#include <memory>
#include <optional>
#include <set>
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
        "MAP", "MUTABLE",
        "NEW", "NEWLINE", "NOT",
        "EMPTY", "EXPORT", "NATIVE", "NOTHING", "OF", "OTHERWISE", "OVERLOAD",
        "OR", "OUTPUT", "PACKED", "PRIVATE",
        "PROPERTY", "PUBLIC", "REFERENCE", "RETURN",
        "REPRESENTATION", "RETURNS", "SELECT", "SELF", "SET", "SETUP", "SHADOW", "SHARED", "STATIC",
        "STRING", "STRUCTURE", "SYMBOL", "TEARDOWN", "TEST",
        "THAN", "THEN", "TO", "TRAILING", "TRAIT", "TRANSPARENT", "TRUE", "TYPE", "UNSAFE",
        "USING", "VALUE", "VARIABLE", "WHEN", "WHERE", "WHILE", "WITHOUT",
        "YIELD",
    };
    return words;
}

struct Builtin {
    const char *name;
    const char *detail;
    std::vector<const char *> params;
    const char *returnType = "";
    const char *documentation = "";
};

inline const std::vector<Builtin> &builtins() {
    static const std::vector<Builtin> items = {
        {"print", "FUNCTION print(IMMUTABLE VALUE value: numeric OR boolean OR string OR character) RETURNS IMMUTABLE VALUE void", {"IMMUTABLE VALUE value: numeric OR boolean OR string OR character"}, "void", "Builtin: no import needed."},
        {"len", "FUNCTION len(IMMUTABLE VALUE value: string OR ARRAY OR range OR Map OR Set) RETURNS IMMUTABLE VALUE integer", {"IMMUTABLE VALUE value: string OR ARRAY OR range OR Map OR Set"}, "integer", "Builtin: no import needed."},
        {"panic", "FUNCTION panic(IMMUTABLE VALUE value: non-void) RETURNS IMMUTABLE VALUE never", {"IMMUTABLE VALUE value: non-void"}, "never", "Builtin: diverges; fits any expected type."},
        {"abs", "GENERIC FUNCTION abs(IMMUTABLE VALUE value: T) WHERE T: numeric RETURNS IMMUTABLE VALUE T", {"IMMUTABLE VALUE value: T"}, "T", "Builtin: returns the argument numeric type."},
        {"min", "GENERIC FUNCTION min(IMMUTABLE VALUE a: T, IMMUTABLE VALUE b: T) WHERE T: numeric RETURNS IMMUTABLE VALUE T", {"IMMUTABLE VALUE a: T", "IMMUTABLE VALUE b: T"}, "T", "Builtin: both operands share one numeric type."},
        {"max", "GENERIC FUNCTION max(IMMUTABLE VALUE a: T, IMMUTABLE VALUE b: T) WHERE T: numeric RETURNS IMMUTABLE VALUE T", {"IMMUTABLE VALUE a: T", "IMMUTABLE VALUE b: T"}, "T", "Builtin: both operands share one numeric type."},
        {"sqrt", "GENERIC FUNCTION sqrt(IMMUTABLE VALUE value: T) WHERE T: float OR f32 RETURNS IMMUTABLE VALUE T", {"IMMUTABLE VALUE value: T"}, "T", "Builtin: float or f32, returns that type."},
        {"floor", "GENERIC FUNCTION floor(IMMUTABLE VALUE value: T) WHERE T: float OR f32 RETURNS IMMUTABLE VALUE T", {"IMMUTABLE VALUE value: T"}, "T", "Builtin: float or f32, returns that type."},
        {"ceil", "GENERIC FUNCTION ceil(IMMUTABLE VALUE value: T) WHERE T: float OR f32 RETURNS IMMUTABLE VALUE T", {"IMMUTABLE VALUE value: T"}, "T", "Builtin: float or f32, returns that type."},
        {"pow", "GENERIC FUNCTION pow(IMMUTABLE VALUE base: T, IMMUTABLE VALUE exponent: T) WHERE T: float OR f32 RETURNS IMMUTABLE VALUE T", {"IMMUTABLE VALUE base: T", "IMMUTABLE VALUE exponent: T"}, "T", "Builtin: both operands share float or f32."},
        {"assert", "FUNCTION assert(IMMUTABLE VALUE condition: boolean, IMMUTABLE VALUE message: string = \"\") RETURNS IMMUTABLE VALUE void", {"IMMUTABLE VALUE condition: boolean", "IMMUTABLE VALUE message: string = \"\""}, "void", "Builtin: message is optional."},
        {"assert_eq", "GENERIC FUNCTION assert_eq(IMMUTABLE VALUE actual: T, IMMUTABLE VALUE expected: T, IMMUTABLE VALUE message: string = \"\") WHERE T: comparable RETURNS IMMUTABLE VALUE void", {"IMMUTABLE VALUE actual: T", "IMMUTABLE VALUE expected: T", "IMMUTABLE VALUE message: string = \"\""}, "void", "Builtin: values share one comparable type; message optional."},
        {"assert_ne", "GENERIC FUNCTION assert_ne(IMMUTABLE VALUE actual: T, IMMUTABLE VALUE expected: T, IMMUTABLE VALUE message: string = \"\") WHERE T: comparable RETURNS IMMUTABLE VALUE void", {"IMMUTABLE VALUE actual: T", "IMMUTABLE VALUE expected: T", "IMMUTABLE VALUE message: string = \"\""}, "void", "Builtin: values share one comparable type; message optional."},
        {"assert_true", "FUNCTION assert_true(IMMUTABLE VALUE condition: boolean, IMMUTABLE VALUE message: string = \"\") RETURNS IMMUTABLE VALUE void", {"IMMUTABLE VALUE condition: boolean", "IMMUTABLE VALUE message: string = \"\""}, "void", "Builtin: message is optional."},
        {"assert_false", "FUNCTION assert_false(IMMUTABLE VALUE condition: boolean, IMMUTABLE VALUE message: string = \"\") RETURNS IMMUTABLE VALUE void", {"IMMUTABLE VALUE condition: boolean", "IMMUTABLE VALUE message: string = \"\""}, "void", "Builtin: message is optional."},
        {"args", "FUNCTION args() RETURNS IMMUTABLE VALUE ARRAY OF string", {}, "ARRAY OF string", "Builtin: no import needed."},
        {"env", "FUNCTION env(IMMUTABLE VALUE name: string) RETURNS IMMUTABLE VALUE Maybe OF string", {"IMMUTABLE VALUE name: string"}, "Maybe OF string", "Builtin: no import needed."},
        {"exit", "FUNCTION exit(IMMUTABLE VALUE code: integer) RETURNS IMMUTABLE VALUE void", {"IMMUTABLE VALUE code: integer"}, "void", "Builtin: no import needed."},
        {"thread_spawn", "GENERIC FUNCTION thread_spawn(IMMUTABLE VALUE work: Function() RETURNS IMMUTABLE VALUE T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE JoinHandle OF T", {"IMMUTABLE VALUE work: Function() RETURNS IMMUTABLE VALUE T"}, "JoinHandle OF T", "Builtin: captures must be transferable."},
        {"integer", "FUNCTION integer(IMMUTABLE VALUE value: numeric OR character) RETURNS IMMUTABLE VALUE integer", {"IMMUTABLE VALUE value: numeric OR character"}, "integer", "Builtin conversion; AS integer is the explicit form."},
        {"float", "FUNCTION float(IMMUTABLE VALUE value: numeric) RETURNS IMMUTABLE VALUE float", {"IMMUTABLE VALUE value: numeric"}, "float", "Builtin conversion; AS float is the explicit form."},
        {"i32", "FUNCTION i32(IMMUTABLE VALUE value: numeric OR character) RETURNS IMMUTABLE VALUE i32", {"IMMUTABLE VALUE value: numeric OR character"}, "i32", "Builtin conversion; AS i32 is the explicit form."},
        {"u32", "FUNCTION u32(IMMUTABLE VALUE value: numeric OR character) RETURNS IMMUTABLE VALUE u32", {"IMMUTABLE VALUE value: numeric OR character"}, "u32", "Builtin conversion; AS u32 is the explicit form."},
        {"u64", "FUNCTION u64(IMMUTABLE VALUE value: numeric OR character) RETURNS IMMUTABLE VALUE u64", {"IMMUTABLE VALUE value: numeric OR character"}, "u64", "Builtin conversion; AS u64 is the explicit form."},
        {"f32", "FUNCTION f32(IMMUTABLE VALUE value: numeric) RETURNS IMMUTABLE VALUE f32", {"IMMUTABLE VALUE value: numeric"}, "f32", "Builtin conversion; AS f32 is the explicit form."},
        {"character", "FUNCTION character(IMMUTABLE VALUE value: integer OR character) RETURNS IMMUTABLE VALUE character", {"IMMUTABLE VALUE value: integer OR character"}, "character", "Builtin conversion; AS character is the explicit form."},
    };
    return items;
}

inline const std::vector<Builtin> &builtinAnnotations() {
    static const std::vector<Builtin> items = {
        {"deprecated", "ANNOTATION deprecated(since: string, reason: string, replacement: string)", {"since: string", "reason: string", "replacement: string"}, "", "Builtin annotation."},
        {"must_use", "ANNOTATION must_use(reason: string)", {"reason: string"}, "", "Builtin annotation."},
        {"inline", "ANNOTATION inline()", {}, "", "Builtin annotation."},
        {"noinline", "ANNOTATION noinline()", {}, "", "Builtin annotation."},
        {"REPRESENTATION", "REPRESENTATION(C OR PACKED OR TRANSPARENT)", {}, "", "Builtin annotation."},
        {"ANNOTATIONS", "ANNOTATIONS ... END", {}, "", "Builtin annotation block."},
    };
    return items;
}

struct BuiltinType {
    const char *name;
    const char *detail;
    const char *documentation = "Builtin type: no source declaration; definition has no location.";
};

inline const std::vector<BuiltinType> &builtinTypeDefs() {
    static const std::vector<BuiltinType> items = {
        {"boolean", "TYPE boolean"},
        {"character", "TYPE character"},
        {"f32", "TYPE f32"},
        {"float", "TYPE float"},
        {"i32", "TYPE i32"},
        {"integer", "TYPE integer"},
        {"pointer", "TYPE pointer", "Builtin type: unsafe raw pointer."},
        {"range", "TYPE range"},
        {"string", "TYPE string"},
        {"u32", "TYPE u32"},
        {"u64", "TYPE u64"},
        {"void", "TYPE void"},
        {"Maybe", "GENERIC ENUMERATION Maybe WHERE T: typing::AnyType:\n    Some(IMMUTABLE VALUE value: T)\n    None", "Builtin type: write Maybe OF T; Some and None may be bare."},
        {"Result", "GENERIC ENUMERATION Result WHERE T: typing::AnyType, E: typing::AnyType:\n    Success(IMMUTABLE VALUE value: T)\n    Failure(IMMUTABLE VALUE error: E)", "Builtin type: write Result OF T AND E; Success and Failure may be bare."},
        {"Map", "GENERIC TYPE Map OF K TO V WHERE K: Hash AND typing::AnyType, V: typing::AnyType", "Builtin type: write Map OF K TO V, or SHARED Map OF K TO V."},
        {"Set", "GENERIC TYPE Set OF T WHERE T: Hash AND typing::AnyType", "Builtin type: write Set OF T, or SHARED Set OF T."},
        {"ARRAY", "GENERIC TYPE ARRAY OF T WHERE T: typing::AnyType", "Builtin type: write ARRAY OF T, or SHARED ARRAY OF T."},
        {"Iterator", "GENERIC TRAIT Iterator WHERE Item: typing::AnyType:\n    FUNCTION next(MUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE Maybe OF Item", "Builtin trait: write Iterator OF Item."},
        {"Future", "GENERIC TYPE Future OF T WHERE T: typing::AnyType", "Builtin type: await yields T."},
        {"Task", "GENERIC TYPE Task OF T WHERE T: typing::AnyType", "Builtin type: write Task OF T; cancel() and is_done() borrow, await yields T."},
        {"Channel", "GENERIC TYPE Channel OF T WHERE T: typing::AnyType\nNEW Channel OF T(capacity: integer) RETURNS IMMUTABLE VALUE Channel OF T\nNEW Channel OF T(capacity: unbounded) RETURNS IMMUTABLE VALUE Channel OF T", "Builtin type: write Channel OF T; send/recv/try_recv/close/is_closed are core methods."},
        {"JoinHandle", "GENERIC TYPE JoinHandle OF T WHERE T: typing::AnyType", "Builtin type: join() returns Result OF T AND string."},
        {"Callback", "GENERIC TYPE Callback OF F", "Builtin type: release/is_released; pointer is unsafe only."},
        {"Pair", "GENERIC STRUCTURE Pair WHERE A: typing::AnyType, B: typing::AnyType:\n    FIELD first: A\n    FIELD second: B", "Builtin type: write Pair OF A AND B."},
        {"Function", "TYPE Function(IMMUTABLE VALUE T) RETURNS IMMUTABLE VALUE U", "Builtin function type: parameter modes and RETURNS mode are written."},
        {"JsonValue", "ENUMERATION JsonValue:\n    Null\n    Boolean(IMMUTABLE VALUE value: boolean)\n    Number(IMMUTABLE VALUE value: float)\n    String(IMMUTABLE VALUE value: string)\n    Array(IMMUTABLE VALUE value: ARRAY OF JsonValue)\n    Object(IMMUTABLE VALUE value: Map OF string TO JsonValue)", "Builtin type: variants are JsonValue::Null, JsonValue::Boolean, JsonValue::Number, JsonValue::String, JsonValue::Array, JsonValue::Object."},
        {"Add", "TRAIT Add:\n    FUNCTION add(IMMUTABLE VALUE SELF: SELF, IMMUTABLE VALUE other: SELF) RETURNS IMMUTABLE VALUE SELF", "Builtin trait."},
        {"Sub", "TRAIT Sub:\n    FUNCTION sub(IMMUTABLE VALUE SELF: SELF, IMMUTABLE VALUE other: SELF) RETURNS IMMUTABLE VALUE SELF", "Builtin trait."},
        {"Mul", "TRAIT Mul:\n    FUNCTION mul(IMMUTABLE VALUE SELF: SELF, IMMUTABLE VALUE other: SELF) RETURNS IMMUTABLE VALUE SELF", "Builtin trait."},
        {"Div", "TRAIT Div:\n    FUNCTION DIV(IMMUTABLE VALUE SELF: SELF, IMMUTABLE VALUE other: SELF) RETURNS IMMUTABLE VALUE SELF", "Builtin trait."},
        {"Mod", "TRAIT Mod:\n    FUNCTION mod(IMMUTABLE VALUE SELF: SELF, IMMUTABLE VALUE other: SELF) RETURNS IMMUTABLE VALUE SELF", "Builtin trait."},
        {"Neg", "TRAIT Neg:\n    FUNCTION neg(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE SELF", "Builtin trait."},
        {"Eq", "TRAIT Eq:\n    FUNCTION eq(IMMUTABLE VALUE SELF: SELF, IMMUTABLE VALUE other: SELF) RETURNS IMMUTABLE VALUE boolean", "Builtin trait."},
        {"Ord", "TRAIT Ord:\n    FUNCTION cmp(IMMUTABLE VALUE SELF: SELF, IMMUTABLE VALUE other: SELF) RETURNS IMMUTABLE VALUE integer", "Builtin trait."},
        {"Hash", "TRAIT Hash", "Builtin trait: hashing is builtin; hash is not a callable user method."},
    };
    return items;
}

inline const std::vector<std::string> &builtinTypes() {
    static const std::vector<std::string> types = [] {
        std::vector<std::string> out;
        for (const BuiltinType &item : builtinTypeDefs())
            out.push_back(item.name);
        return out;
    }();
    return types;
}

inline const Builtin *builtinNamed(const std::string &name) {
    for (const Builtin &item : builtins())
        if (name == item.name) return &item;
    return nullptr;
}
inline const BuiltinType *builtinTypeNamed(const std::string &name) {
    for (const BuiltinType &item : builtinTypeDefs())
        if (name == item.name) return &item;
    return nullptr;
}
inline bool isBuiltinTraitName(const std::string &name) {
    static const char *names[] = {"Add","Sub","Mul","Div","Mod","Neg","Eq","Ord","Hash","Iterator"};
    for (const char *n : names) if (name == n) return true;
    return false;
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
    if (name.starts_with("SHARED DYNAMIC ")) {
        name = name.substr(15);
    } else if (name.starts_with("SHARED ")) {
        name = name.substr(7);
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
        "RETURNS", "SELF", "SHARED", "Set", "TO", "Task", "TaskGroup",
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


inline std::string stripShared(std::string type) {
    if (type.starts_with("SHARED DYNAMIC ")) return type.substr(15);
    if (type.starts_with("SHARED ")) return type.substr(7);
    return type;
}
inline std::string argOfRendered(const std::string &type,
                                 const std::string &head) {
    std::string text = stripShared(type);
    std::string prefix = head + " OF ";
    if (!text.starts_with(prefix)) return "";
    std::string rest = text.substr(prefix.size());
    if (rest.starts_with("(") && rest.ends_with(")"))
        rest = rest.substr(1, rest.size() - 2);
    return rest;
}
inline std::vector<std::string> splitRenderedArgs(
    const std::string &text) {
    std::vector<std::string> out;
    int depth = 0;
    std::size_t start = 0;
    for (std::size_t i = 0; i < text.size(); i++) {
        if (text[i] == '(') depth++;
        if (text[i] == ')') depth--;
        if (depth == 0 && text.compare(i, 5, " AND ") == 0) {
            out.push_back(text.substr(start, i - start));
            i += 4; start = i + 1;
        } else if (depth == 0 && text.compare(i, 4, " TO ") == 0) {
            out.push_back(text.substr(start, i - start));
            i += 3; start = i + 1;
        }
    }
    if (!text.empty()) out.push_back(text.substr(start));
    return out;
}
inline std::string receiverCategory(const std::string &receiver) {
    std::string text = stripShared(receiver);
    if (text == "string") return "string";
    if (text.starts_with("ARRAY OF ")) return "ARRAY";
    std::string base = baseContainerOf(receiver);
    static const char *cats[] = {"Map","Set","Maybe","Result","Iterator","Task","Future","Channel","JoinHandle","Callback","integer","i32","u32","u64","JsonValue","Pair"};
    for (const char *c : cats) if (base == c) return c;
    if (text == "range") return "range";
    return "";
}
inline bool isCoreReceiver(const std::string &receiver) {
    return !receiverCategory(receiver).empty();
}

struct CoreMethod {
    std::string name;
    std::string detail;
    std::string signature;
    std::vector<std::string> parameterNames;
    std::vector<std::string> parameterTypes;
    std::string returnType;
    std::string container;
};

inline CoreMethod makeCore(const std::string &receiver,
                           const std::string &name,
                           const std::vector<std::string> &params,
                           const std::string &ret,
                           const std::string &selfMode = "IMMUTABLE VALUE") {
    CoreMethod m;
    m.name = name;
    m.container = receiver;
    m.returnType = ret;
    std::string paramText = selfMode + " SELF: " + receiver;
    for (const std::string &param : params) {
        paramText += ", " + param;
        std::size_t colon = param.find(": ");
        std::string before = colon == std::string::npos ? param : param.substr(0, colon);
        std::size_t sp = before.rfind(' ');
        m.parameterNames.push_back(sp == std::string::npos ? before : before.substr(sp + 1));
        m.parameterTypes.push_back(param);
    }
    m.signature = "FUNCTION " + receiver + "::" + name + "(" + paramText +
                  ") RETURNS IMMUTABLE VALUE " + ret;
    m.detail = m.signature + "\nCore method on " + receiver + ".";
    return m;
}

inline std::vector<CoreMethod> coreMethods(
    const std::string &receiverInput) {
    std::string receiver = receiverInput;
    std::string cat = receiverCategory(receiver);
    std::vector<CoreMethod> out;
    if (cat.empty()) return out;
    auto add = [&](const std::string &name,
                   std::vector<std::string> params,
                   const std::string &ret,
                   const std::string &selfMode = "IMMUTABLE VALUE") {
        out.push_back(makeCore(receiver, name, params, ret, selfMode));
    };
    auto iterMethods = [&](const std::string &elem) {
        std::string t = elem.empty() ? "T" : elem;
        add("map", {"IMMUTABLE VALUE transform: Function(IMMUTABLE VALUE " + t + ") RETURNS IMMUTABLE VALUE U"}, "Iterator OF U");
        add("filter", {"IMMUTABLE VALUE predicate: Function(IMMUTABLE VALUE " + t + ") RETURNS IMMUTABLE VALUE boolean"}, "Iterator OF " + t);
        add("take", {"IMMUTABLE VALUE count: integer"}, "Iterator OF " + t);
        add("skip", {"IMMUTABLE VALUE count: integer"}, "Iterator OF " + t);
        add("enumerate", {}, "Iterator OF Pair OF integer AND " + t);
        add("zip", {"IMMUTABLE VALUE other: Iterator OF U"}, "Iterator OF Pair OF " + t + " AND U");
        add("collect", {}, "ARRAY OF " + t);
        add("count", {}, "integer");
        add("sum", {}, t);
        add("any", {"IMMUTABLE VALUE predicate: Function(IMMUTABLE VALUE " + t + ") RETURNS IMMUTABLE VALUE boolean"}, "boolean");
        add("all", {"IMMUTABLE VALUE predicate: Function(IMMUTABLE VALUE " + t + ") RETURNS IMMUTABLE VALUE boolean"}, "boolean");
        add("find", {"IMMUTABLE VALUE predicate: Function(IMMUTABLE VALUE " + t + ") RETURNS IMMUTABLE VALUE boolean"}, "Maybe OF " + t);
        add("for_each", {"IMMUTABLE VALUE action: Function(IMMUTABLE VALUE " + t + ") RETURNS IMMUTABLE VALUE void"}, "void");
        add("fold", {"IMMUTABLE VALUE initial: U", "IMMUTABLE VALUE combine: Function(IMMUTABLE VALUE U, IMMUTABLE VALUE " + t + ") RETURNS IMMUTABLE VALUE U"}, "U");
        add("reduce", {"IMMUTABLE VALUE initial: U", "IMMUTABLE VALUE combine: Function(IMMUTABLE VALUE U, IMMUTABLE VALUE " + t + ") RETURNS IMMUTABLE VALUE U"}, "U");
    };
    if (cat == "string") {
        add("split", {"IMMUTABLE VALUE separator: string"}, "ARRAY OF string");
        add("trim", {}, "string"); add("upper", {}, "string"); add("lower", {}, "string");
        add("starts_with", {"IMMUTABLE VALUE prefix: string"}, "boolean");
        add("ends_with", {"IMMUTABLE VALUE suffix: string"}, "boolean");
        add("contains", {"IMMUTABLE VALUE needle: string"}, "boolean");
        add("replace", {"IMMUTABLE VALUE from: string", "IMMUTABLE VALUE to: string"}, "string");
        add("byte_len", {}, "integer"); add("bytes", {}, "ARRAY OF integer");
        add("byte_at", {"IMMUTABLE VALUE index: integer"}, "Maybe OF integer");
        add("characters", {}, "ARRAY OF character");
        for (const char *target : {"integer","float","i32","u32","u64","f32"})
            add(std::string("parse_") + target, {}, std::string("Result OF ") + target + " AND string");
        iterMethods("character");
    } else if (cat == "ARRAY") {
        std::string t = argOfRendered(receiver, "ARRAY");
        if (t.empty()) t = "T";
        bool shared = receiver.starts_with("SHARED ");
        std::string mut = shared ? "IMMUTABLE VALUE" : "MUTABLE VALUE";
        add("push", {"IMMUTABLE VALUE value: " + t}, "void", mut);
        add("pop", {}, "Maybe OF " + t, mut);
        add("insert", {"IMMUTABLE VALUE index: integer", "IMMUTABLE VALUE value: " + t}, "void", mut);
        add("remove", {"IMMUTABLE VALUE index: integer"}, "Maybe OF " + t, mut);
        add("contains", {"IMMUTABLE VALUE value: " + t}, "boolean");
        add("sort", {"IMMUTABLE VALUE compare: Function(IMMUTABLE VALUE " + t + ", IMMUTABLE VALUE " + t + ") RETURNS IMMUTABLE VALUE integer = absent"}, receiver, mut);
        add("reverse", {}, receiver, mut);
        add("clear", {}, "void", mut);
        if (t == "string") add("join", {"IMMUTABLE VALUE separator: string"}, "string");
        add("clone", {}, "ARRAY OF " + t);
        add("share", {}, "SHARED ARRAY OF " + t);
        iterMethods(t);
    } else if (cat == "Map") {
        auto parts = splitRenderedArgs(argOfRendered(receiver, "Map"));
        std::string k = parts.empty() ? "K" : parts[0];
        std::string v = parts.size() > 1 ? parts[1] : "V";
        bool shared = receiver.starts_with("SHARED ");
        std::string mut = shared ? "IMMUTABLE VALUE" : "MUTABLE VALUE";
        add("get", {"IMMUTABLE VALUE key: " + k}, "Maybe OF " + v);
        add("get_or", {"IMMUTABLE VALUE key: " + k, "IMMUTABLE VALUE fallback: " + v}, v);
        add("insert", {"IMMUTABLE VALUE key: " + k, "IMMUTABLE VALUE value: " + v}, "Maybe OF " + v, mut);
        add("remove", {"IMMUTABLE VALUE key: " + k}, "Maybe OF " + v, mut);
        add("contains", {"IMMUTABLE VALUE key: " + k}, "boolean");
        add("contains_key", {"IMMUTABLE VALUE key: " + k}, "boolean");
        add("keys", {}, "ARRAY OF " + k);
        add("values", {}, "ARRAY OF " + v);
        add("entries", {}, "ARRAY OF (" + k + ", " + v + ")");
        add("is_empty", {}, "boolean");
        add("clear", {}, "void", mut);
        add("clone", {}, "Map OF " + k + " TO " + v);
        add("share", {}, "SHARED Map OF " + k + " TO " + v);
        iterMethods("(" + k + ", " + v + ")");
    } else if (cat == "Set") {
        std::string t = argOfRendered(receiver, "Set");
        if (t.empty()) t = "T";
        bool shared = receiver.starts_with("SHARED ");
        std::string mut = shared ? "IMMUTABLE VALUE" : "MUTABLE VALUE";
        add("add", {"IMMUTABLE VALUE value: " + t}, "boolean", mut);
        add("remove", {"IMMUTABLE VALUE value: " + t}, "boolean", mut);
        add("contains", {"IMMUTABLE VALUE value: " + t}, "boolean");
        add("elements", {}, "ARRAY OF " + t);
        add("is_empty", {}, "boolean");
        add("clear", {}, "void", mut);
        add("clone", {}, "Set OF " + t);
        add("share", {}, "SHARED Set OF " + t);
        iterMethods(t);
    } else if (cat == "Maybe") {
        std::string t = argOfRendered(receiver, "Maybe");
        if (t.empty()) t = "T";
        add("is_some", {}, "boolean"); add("is_none", {}, "boolean");
        add("value_or", {"IMMUTABLE VALUE fallback: " + t}, t);
        add("map", {"IMMUTABLE VALUE transform: Function(IMMUTABLE VALUE " + t + ") RETURNS IMMUTABLE VALUE U"}, "Maybe OF U");
        add("and_then", {"IMMUTABLE VALUE transform: Function(IMMUTABLE VALUE " + t + ") RETURNS IMMUTABLE VALUE Maybe OF U"}, "Maybe OF U");
    } else if (cat == "Result") {
        auto parts = splitRenderedArgs(argOfRendered(receiver, "Result"));
        std::string t = parts.empty() ? "T" : parts[0];
        std::string e = parts.size() > 1 ? parts[1] : "E";
        add("is_success", {}, "boolean"); add("is_failure", {}, "boolean");
        add("value_or", {"IMMUTABLE VALUE fallback: " + t}, t);
        add("map", {"IMMUTABLE VALUE transform: Function(IMMUTABLE VALUE " + t + ") RETURNS IMMUTABLE VALUE U"}, "Result OF U AND " + e);
        add("and_then", {"IMMUTABLE VALUE transform: Function(IMMUTABLE VALUE " + t + ") RETURNS IMMUTABLE VALUE Result OF U AND " + e}, "Result OF U AND " + e);
    } else if (cat == "Iterator" || cat == "range") {
        std::string t = cat == "range" ? "integer" : argOfRendered(receiver, "Iterator");
        if (t.empty()) t = "Item";
        if (cat == "Iterator") add("next", {}, "Maybe OF " + t, "MUTABLE VALUE");
        iterMethods(t);
    } else if (cat == "Task") {
        add("cancel", {}, "boolean"); add("is_done", {}, "boolean");
    } else if (cat == "Future") {
        add("is_done", {}, "boolean");
    } else if (cat == "Channel") {
        std::string t = argOfRendered(receiver, "Channel");
        if (t.empty()) t = "T";
        add("send", {"IMMUTABLE VALUE value: " + t}, "boolean");
        add("recv", {}, "Maybe OF " + t);
        add("try_recv", {}, "Maybe OF " + t);
        add("close", {}, "void");
        add("is_closed", {}, "boolean");
    } else if (cat == "JoinHandle") {
        std::string t = argOfRendered(receiver, "JoinHandle");
        if (t.empty()) t = "T";
        add("join", {}, "Result OF " + t + " AND string");
    } else if (cat == "Callback") {
        add("release", {}, "boolean");
        add("is_released", {}, "boolean");
        add("pointer", {}, "pointer");
    } else if (cat == "integer" || cat == "i32" || cat == "u32" || cat == "u64") {
        add("wrapping_add", {"IMMUTABLE VALUE other: " + cat}, cat);
        add("wrapping_sub", {"IMMUTABLE VALUE other: " + cat}, cat);
        add("wrapping_mul", {"IMMUTABLE VALUE other: " + cat}, cat);
    }
    return out;
}
inline std::optional<CoreMethod> coreMethodNamed(
    const std::string &receiver, const std::string &name) {
    for (CoreMethod &m : coreMethods(receiver))
        if (m.name == name) return m;
    return std::nullopt;
}

inline Symbol syntheticSymbol(const std::string &name,
                              SymbolKind kind,
                              const std::string &detail,
                              const std::string &signature,
                              const std::string &container,
                              const std::string &documentation) {
    Symbol symbol;
    symbol.name = name;
    symbol.kind = kind;
    symbol.uri = "freya-builtin:///" + container + "/" + name;
    symbol.detail = detail;
    symbol.signature = signature;
    symbol.container = container;
    symbol.documentation = documentation;
    symbol.isPublic = true;
    symbol.visibility = 2;
    return symbol;
}
inline Symbol builtinFunctionSymbol(const Builtin &item) {
    Symbol s = syntheticSymbol(item.name, SymbolKind::Function,
                               item.detail, item.detail, "builtin",
                               item.documentation);
    for (const char *param : item.params) {
        s.parameterTypes.push_back(param);
        std::string text = param;
        std::size_t colon = text.find(": ");
        std::string before = colon == std::string::npos ? text : text.substr(0, colon);
        std::size_t sp = before.rfind(' ');
        s.parameterNames.push_back(sp == std::string::npos ? before : before.substr(sp + 1));
    }
    s.returnType = std::string("IMMUTABLE VALUE ") + item.returnType;
    return s;
}
inline Symbol builtinTypeSymbol(const BuiltinType &item) {
    SymbolKind kind = isBuiltinTraitName(item.name)
                          ? SymbolKind::Trait
                          : (std::string(item.name) == "Maybe" ||
                                     std::string(item.name) == "Result" ||
                                     std::string(item.name) == "JsonValue"
                                 ? SymbolKind::Enum
                                 : SymbolKind::Struct);
    Symbol s = syntheticSymbol(item.name, kind, item.detail, "",
                               "builtin", item.documentation);
    s.typeName = item.name;
    return s;
}
inline std::optional<Symbol> builtinVariantSymbol(
    const std::string &qualifier, const std::string &name) {
    struct Variant { const char *qual; const char *name; const char *payload; const char *ret; };
    static const Variant variants[] = {
        {"Maybe","Some","T","Maybe OF T"},{"Maybe","None","","Maybe OF T"},
        {"Result","Success","T","Result OF T AND E"},{"Result","Failure","E","Result OF T AND E"},
        {"JsonValue","Null","","JsonValue"},
        {"JsonValue","Boolean","boolean","JsonValue"},
        {"JsonValue","Number","float","JsonValue"},
        {"JsonValue","String","string","JsonValue"},
        {"JsonValue","Array","ARRAY OF JsonValue","JsonValue"},
        {"JsonValue","Object","Map OF string TO JsonValue","JsonValue"},
    };
    for (const Variant &v : variants) {
        if (qualifier == v.qual && name == v.name) {
            std::string detail = std::string(v.qual) + "::" + v.name;
            std::string signature = detail;
            Symbol s;
            if (std::string(v.payload).empty()) {
                detail += "\n" + std::string(v.ret);
            } else {
                detail += "(IMMUTABLE VALUE value: " + std::string(v.payload) + ") RETURNS IMMUTABLE VALUE " + v.ret;
                signature = detail;
                s.parameterNames = {"value"};
                s.parameterTypes = {"IMMUTABLE VALUE value: " + std::string(v.payload)};
            }
            Symbol out = syntheticSymbol(name, SymbolKind::EnumVariant,
                                         detail, signature, qualifier,
                                         "Builtin variant: no source declaration; definition has no location.");
            out.parameterNames = s.parameterNames;
            out.parameterTypes = s.parameterTypes;
            out.returnType = std::string("IMMUTABLE VALUE ") + v.ret;
            out.typeName = v.ret;
            return out;
        }
    }
    return std::nullopt;
}
inline std::optional<Symbol> builtinFieldSymbol(
    const std::string &receiver, const std::string &name) {
    if (baseContainerOf(receiver) == "Pair") {
        auto parts = splitRenderedArgs(argOfRendered(receiver, "Pair"));
        std::string type;
        if (name == "first") type = parts.empty() ? "A" : parts[0];
        if (name == "second") type = parts.size() > 1 ? parts[1] : "B";
        if (!type.empty()) {
            Symbol s = syntheticSymbol(name, SymbolKind::Field,
                "GENERIC STRUCTURE Pair WHERE A: typing::AnyType, B: typing::AnyType\nFIELD " + name + ": " + type,
                "", receiver, "Builtin field.");
            s.typeName = type;
            return s;
        }
    }
    return std::nullopt;
}
inline bool isSynthetic(const Symbol &symbol) {
    return symbol.uri.starts_with("freya-builtin:///");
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
                symbol.kind != SymbolKind::Module &&
                symbol.kind != SymbolKind::Implement) {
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
                !symbol.container.empty() &&
                symbol.kind != SymbolKind::Implement) {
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
                    symbol.kind != SymbolKind::Implement &&
                    symbol.name == name &&
                    symbolMatchesReceiver(symbol, form, owner)) {
                    result.push_back(symbol);
                }
            }
        }
        return result;
    }

    std::vector<std::size_t> scopeChain(
        const std::shared_ptr<const ParsedAst> &snapshot,
        std::size_t scope) const {
        std::vector<std::size_t> chain;
        std::size_t at = scope;
        while (at != 0 && chain.size() < 256) {
            chain.push_back(at);
            std::size_t parent = 0;
            bool found = false;
            for (const auto &entry : snapshot->file().scopes) {
                if (entry.id == at) {
                    parent = entry.parent;
                    found = true;
                    break;
                }
            }
            if (!found) break;
            at = parent;
        }
        chain.push_back(0);
        return chain;
    }

    std::size_t scopeAt(
        const std::shared_ptr<const ParsedAst> &snapshot,
        std::size_t offset) const {
        std::size_t best = 0;
        int bestDepth = -1;
        std::size_t bestStart = 0;
        for (const auto &entry : snapshot->file().scopes) {
            std::size_t end = entry.end == 0
                                  ? snapshot->text().size()
                                  : entry.end;
            if (offset >= entry.start && offset <= end &&
                (entry.depth > bestDepth ||
                 (entry.depth == bestDepth &&
                  entry.start >= bestStart))) {
                best = entry.id;
                bestDepth = entry.depth;
                bestStart = entry.start;
            }
        }
        if (best != 0) return best;
        for (const Symbol &symbol : snapshot->file().symbols) {
            if ((symbol.kind == SymbolKind::Function ||
                 symbol.kind == SymbolKind::Method) &&
                symbol.fullRange.contains(offset)) {
                /* Function scope id is declaration span offset,
                   which lies inside fullRange; recover it from
                   a parameter/local scope when present. */
                for (const Symbol &local :
                     snapshot->file().symbols) {
                    if (local.parentOffset ==
                            symbol.nameRange.offset &&
                        local.scopeOffset != 0) {
                        return local.scopeOffset;
                    }
                }
            }
        }
        return 0;
    }

    const Symbol *localNamed(
        const std::shared_ptr<const ParsedAst> &snapshot,
        const std::string &name, std::size_t scope,
        std::size_t before) {
        SnapshotIndex &built = indexFor(snapshot);
        for (std::size_t current : scopeChain(snapshot, scope)) {
            const Symbol *best = nullptr;
            auto found = built.locals.find(
                std::to_string(current) + '\x1f' + name);
            if (found == built.locals.end()) continue;
            for (std::size_t at : found->second) {
                const Symbol &symbol =
                    snapshot->file().symbols[at];
                if ((symbol.visibleFrom == 0
                         ? symbol.nameRange.offset
                         : symbol.visibleFrom) > before) {
                    continue;
                }
                if (best == nullptr ||
                    symbol.nameRange.offset >
                        best->nameRange.offset) {
                    best = &symbol;
                }
            }
            if (best != nullptr) return best;
        }
        return nullptr;
    }

    std::string receiverType(
        const std::shared_ptr<const ParsedAst> &snapshot,
        const Reference &ref) {
        if (!ref.receiverType.empty()) {
            return expandAliasType(ref.receiverType, snapshot);
        }
        if (ref.qualifier.empty()) {
            return "";
        }
        const Symbol *local = localNamed(snapshot, ref.qualifier,
                                         ref.scopeOffset,
                                         ref.range.offset);
        if (local != nullptr && !local->typeName.empty()) {
            return expandAliasType(local->typeName, snapshot);
        }
        if (local != nullptr) return "";
        return ref.qualifier;
    }

    std::vector<Symbol> resolve(
        const std::shared_ptr<const ParsedAst> &snapshot,
        const Reference &ref) {
        std::vector<Symbol> result;
        if (snapshot == nullptr) {
            return result;
        }
        if (ref.targetOffset != 0) {
            for (const Symbol &symbol :
                 snapshot->file().symbols) {
                if (symbol.nameRange.offset == ref.targetOffset) {
                    result.push_back(symbol);
                    return result;
                }
            }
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
            /* alias::Enum::Variant carries qualifier Enum in
               the member reference; handled below. */
            if (ref.role != ReferenceRole::Variant &&
                ref.role != ReferenceRole::Call) {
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
                if (auto core = coreMethodNamed(receiver, ref.name)) {
                    Symbol symbol = syntheticSymbol(
                        core->name, SymbolKind::Method, core->detail,
                        core->signature, core->container,
                        "Core method: no source declaration; definition has no location.");
                    symbol.parameterNames = core->parameterNames;
                    symbol.parameterTypes = core->parameterTypes;
                    symbol.returnType =
                        "IMMUTABLE VALUE " + core->returnType;
                    symbol.typeName = receiver;
                    result.push_back(symbol);
                    return result;
                }
                if (auto field = builtinFieldSymbol(receiver, ref.name)) {
                    result.push_back(*field);
                    return result;
                }
                /* Known receiver: never fall back to a
                   same-named member of another type. */
                return result;
            }
            result = membersNamed("", ref.name, true);
            if (result.size() == 1) return result;
            return {};
        }
        if (ref.role == ReferenceRole::Variant ||
            (ref.role == ReferenceRole::Qualified &&
             !ref.qualifier.empty()) ||
            (ref.role == ReferenceRole::Call &&
             !ref.qualifier.empty())) {
            result = membersNamed(ref.qualifier, ref.name, false);
            /* Filter to the enum/type identity when the
               qualifier resolves in this file or an import:
               same container spelling in another module is
               a different declaration. */
            if (!result.empty()) {
                auto decl = typeDeclIn(snapshot, ref.qualifier);
                if (!decl.has_value()) {
                    for (const Import &import :
                         snapshot->file().imports) {
                        auto target =
                            importTarget(*snapshot, import.alias);
                        decl = typeDeclIn(target, ref.qualifier);
                        if (decl.has_value()) break;
                    }
                }
                if (decl.has_value()) {
                    std::vector<Symbol> filtered;
                    for (const Symbol &candidate : result) {
                        if (candidate.parentOffset ==
                                decl->symbol.nameRange.offset &&
                            candidate.uri == decl->symbol.uri) {
                            filtered.push_back(candidate);
                        }
                    }
                    if (!filtered.empty()) return filtered;
                    /* Parent identity may be absent for
                       class-body members; fall through only
                       when the candidate file is the decl
                       file. */
                    for (const Symbol &candidate : result) {
                        if (candidate.uri == decl->symbol.uri)
                            filtered.push_back(candidate);
                    }
                    if (!filtered.empty()) return filtered;
                    return {};
                }
                return result;
            }
            if (auto variant =
                    builtinVariantSymbol(ref.qualifier, ref.name)) {
                result.push_back(*variant);
                return result;
            }
            if (ref.role == ReferenceRole::Call) {
                /* Constructor: NEW Type(...) records the type
                   name as the call; Type::NEW likewise. */
                std::string typeName =
                    ref.name == "NEW" || ref.name == "CONSTRUCTOR"
                        ? ref.qualifier
                        : ref.name;
                result = topLevelIn(snapshot, typeName);
                if (!result.empty()) return result;
                if (const BuiltinType *type =
                        builtinTypeNamed(typeName)) {
                    result.push_back(builtinTypeSymbol(*type));
                    return result;
                }
            }
            return result;
        }
        if (ref.role == ReferenceRole::Qualified) {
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
            if (const BuiltinType *type =
                    builtinTypeNamed(ref.name)) {
                result.push_back(builtinTypeSymbol(*type));
                return result;
            }
            /* Collect every import candidate instead of
               silently choosing the first module. */
            std::set<std::string> seen;
            for (const Import &import : snapshot->file().imports) {
                auto target = importTarget(*snapshot, import.alias);
                for (const Symbol &candidate :
                     topLevelIn(target, ref.name)) {
                    std::string key =
                        candidate.uri + "#" +
                        std::to_string(candidate.nameRange.offset);
                    if (seen.insert(key).second)
                        result.push_back(candidate);
                }
            }
            return result;
        }
        /* Plain name: local, then top level, then use,
           then language builtins. A local or declared name
           shadows a builtin of the same spelling. */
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
        if (ref.role == ReferenceRole::Type ||
            ref.role == ReferenceRole::Qualified) {
            if (const BuiltinType *type =
                    builtinTypeNamed(ref.name)) {
                result.push_back(builtinTypeSymbol(*type));
                return result;
            }
        }
        if (const Builtin *builtin = builtinNamed(ref.name)) {
            result.push_back(builtinFunctionSymbol(*builtin));
            return result;
        }
        if (const BuiltinType *type = builtinTypeNamed(ref.name)) {
            result.push_back(builtinTypeSymbol(*type));
            return result;
        }
        for (const char *qualifier : {"Maybe", "Result"}) {
            if (auto variant =
                    builtinVariantSymbol(qualifier, ref.name)) {
                result.push_back(*variant);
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
                    symbol.receiverPattern ==
                        decl.receiverPattern &&
                    symbol.uri == decl.uri &&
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
        if (isSynthetic(left) || isSynthetic(right)) {
            return left.uri == right.uri &&
                   left.name == right.name &&
                   left.container == right.container &&
                   left.detail == right.detail;
        }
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
