#include "lsp/query/query.hxx"

#include "lsp/core/uri.hxx"

#include <algorithm>
#include <utility>

namespace freya::lsp {
namespace {

/* FNV-1a: the fingerprint only needs to be stable within a
   process and cheap over symbol tables, never persisted. */
struct Fingerprint {
    std::uint64_t value = 1469598103934665603ull;
    void add(const std::string &text) {
        for (unsigned char byte : text) {
            value ^= byte;
            value *= 1099511628211ull;
        }
        value ^= 0xffu;
        value *= 1099511628211ull;
    }
    void addFlag(bool flag) { add(flag ? "1" : "0"); }
};

std::size_t durabilityIndex(Durability durability) {
    return durability == Durability::High ? 1 : 0;
}

} // namespace

Database::Database()
    : moduleCache_(freya_module_cache_new()) {}

Database::~Database() {
    freya_module_cache_free(moduleCache_);
}

std::uint64_t Database::hashText(const std::string &text) {
    Fingerprint hash;
    hash.add(text);
    return hash.value;
}

std::uint64_t Database::signatureOf(const ParsedAst &snapshot) {
    Fingerprint print;
    const FileSymbols &file = snapshot.file();
    /* Imports and re-exports are part of the surface an
       importer can observe through this module. */
    for (const Import &import : file.imports) {
        if (!import.isPublic) {
            continue;
        }
        print.add("IMPORT");
        print.add(import.path);
        print.add(import.crateName);
        print.add(import.itemName);
        print.add(import.alias);
    }
    for (const FileSymbols::Use &use : file.uses) {
        if (!use.isPublic) {
            continue;
        }
        print.add("IMPORT-ITEM");
        print.add(use.moduleAlias);
        print.add(use.fromPath);
        print.add(use.name);
        print.add(use.asName);
    }
    for (const Symbol &symbol : file.symbols) {
        /* Locals and parameters never cross a module
           boundary; parameter types ride on their function.
           Members carry their container, so a field or method
           of an exported type is in the fingerprint while a
           private helper at top level is not. */
        if (symbol.scopeOffset != 0 ||
            symbol.kind == SymbolKind::Parameter ||
            symbol.kind == SymbolKind::Variable) {
            continue;
        }
        if (symbol.container.empty() && !symbol.isPublic) {
            continue;
        }
        print.add(symbolKindName(symbol.kind));
        print.add(symbol.container);
        print.add(symbol.name);
        print.add(symbol.typeName);
        print.add(symbol.returnType);
        for (const std::string &type : symbol.parameterTypes) {
            print.add(type);
        }
        print.addFlag(symbol.isPublic);
        print.addFlag(symbol.isStatic);
        print.addFlag(symbol.isAsync);
        print.addFlag(symbol.isOverload);
        print.addFlag(symbol.isMutable);
        print.addFlag(symbol.isReference);
        print.add(symbol.detail);
    }
    return print.value;
}

bool Database::setInput(std::string uri, std::string path,
                        std::string text, std::int64_t version,
                        Durability durability) {
    std::uint64_t hash = hashText(text);
    std::lock_guard<std::mutex> lock(mutex_);
    auto found = inputs_.find(uri);
    if (found != inputs_.end() && found->second.hash == hash &&
        found->second.text == text) {
        /* Same content: refresh bookkeeping, advance nothing.
           A didSave or a watched-file event for an unchanged
           file must not cancel or invalidate anything. */
        found->second.version = version;
        found->second.path = std::move(path);
        return false;
    }
    revision_++;
    Input input;
    input.path = std::move(path);
    input.text = std::move(text);
    input.version = version;
    input.hash = hash;
    input.durability = durability;
    input.changedAt = revision_;
    inputs_[uri] = std::move(input);
    durabilityChangedAt_[durabilityIndex(durability)] = revision_;
    return true;
}

void Database::removeInput(const std::string &uri) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (inputs_.erase(uri) == 0) {
        return;
    }
    revision_++;
    memos_.erase({uri, false});
    memos_.erase({uri, true});
}

bool Database::hasInput(const std::string &uri) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return inputs_.count(uri) > 0;
}

std::optional<std::uint64_t> Database::inputHash(
    const std::string &uri) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto found = inputs_.find(uri);
    if (found == inputs_.end()) {
        return std::nullopt;
    }
    return found->second.hash;
}

Revision Database::revision() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return revision_;
}

QueryStats Database::stats() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return stats_;
}

bool Database::verifyGreen(
    Memo &memo, const Input &input,
    const std::vector<Dependency> *dependencies) {
    if (memo.value == nullptr) {
        return false;
    }
    if (memo.verifiedAt == revision_) {
        stats_.greenHits++;
        return true;
    }
    /* Durability firewall: a memo that read only durable
       inputs needs no dependency walk while no durable input
       has changed since it was verified. */
    if (memo.durability == Durability::High &&
        durabilityChangedAt_[durabilityIndex(Durability::High)] <=
            memo.verifiedAt &&
        (dependencies == nullptr ||
         *dependencies == memo.dependencies)) {
        memo.verifiedAt = revision_;
        stats_.greenHits++;
        return true;
    }
    if (memo.inputHash != input.hash) {
        return false;
    }
    if (dependencies != nullptr &&
        !(*dependencies == memo.dependencies)) {
        return false;
    }
    memo.verifiedAt = revision_;
    stats_.greenHits++;
    return true;
}

std::shared_ptr<const ParsedAst> Database::query(
    const std::string &uri, bool check,
    std::vector<Dependency> dependencies) {
    Input input;
    std::uint64_t previousSignature = 0;
    Revision previousChangedAt = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto found = inputs_.find(uri);
        if (found == inputs_.end()) {
            return nullptr;
        }
        input = found->second;
        auto memo = memos_.find({uri, check});
        if (memo != memos_.end()) {
            previousSignature = memo->second.signature;
            previousChangedAt = memo->second.changedAt;
            if (verifyGreen(memo->second, input,
                            check ? &dependencies : nullptr)) {
                return memo->second.value;
            }
        }
    }
    /* Build outside the lock: analysis is pure, and holding
       the database across a checker run would stall every
       other file behind one keystroke. */
    /* The database inputs are the virtual filesystem: an
       import resolves to the input text for its path -- the
       open buffer when there is one -- before disk. */
    ParsedAst::Overlay overlay =
        [this](const std::string &path)
        -> std::optional<std::string> {
        std::string wanted = normalizePath(path);
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto &[inputUri, candidate] : inputs_) {
            if (!candidate.path.empty() &&
                normalizePath(candidate.path) == wanted) {
                return candidate.text;
            }
        }
        return std::nullopt;
    };
    /* A checked build reuses the syntax snapshot of the
       same text: the entry file is lexed, parsed, and
       extracted once per version, not once per query. */
    std::shared_ptr<const ParsedAst> syntax;
    if (check) {
        syntax = query(uri, false, {});
    }
    auto value = ParsedAst::build(
        uri, input.path, input.text, input.version, check,
        overlay, check ? moduleCache_ : nullptr,
        syntax.get());
    std::uint64_t signature = signatureOf(*value);
    std::lock_guard<std::mutex> lock(mutex_);
    if (check) {
        stats_.checkedRecomputes++;
    } else {
        stats_.syntaxRecomputes++;
    }
    auto current = inputs_.find(uri);
    if (current == inputs_.end() ||
        current->second.hash != input.hash) {
        /* The input moved while building. The snapshot is
           still a consistent answer for the text it was built
           from, but it must not become the memo. */
        return value;
    }
    Memo memo;
    memo.value = value;
    memo.inputHash = input.hash;
    memo.signature = signature;
    memo.dependencies = std::move(dependencies);
    memo.durability = input.durability;
    memo.verifiedAt = revision_;
    /* Backdating: an unchanged signature keeps its old
       changed-at revision, so dependents recorded against
       it verify green instead of recomputing. */
    memo.changedAt = signature == previousSignature &&
                             previousChangedAt != 0
                         ? previousChangedAt
                         : revision_;
    memos_[{uri, check}] = std::move(memo);
    return value;
}

std::shared_ptr<const ParsedAst> Database::syntax(
    const std::string &uri) {
    return query(uri, false, {});
}

std::shared_ptr<const ParsedAst> Database::checked(
    const std::string &uri,
    std::vector<Dependency> dependencies) {
    std::sort(dependencies.begin(), dependencies.end(),
              [](const Dependency &left, const Dependency &right) {
                  return left.uri < right.uri;
              });
    dependencies.erase(
        std::unique(dependencies.begin(), dependencies.end()),
        dependencies.end());
    return query(uri, true, std::move(dependencies));
}

std::uint64_t Database::signature(const std::string &uri) {
    auto snapshot = syntax(uri);
    if (snapshot == nullptr) {
        return 0;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    auto memo = memos_.find({uri, false});
    return memo == memos_.end() ? signatureOf(*snapshot)
                                : memo->second.signature;
}

Revision Database::signatureChangedAt(const std::string &uri) {
    if (syntax(uri) == nullptr) {
        return 0;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    auto memo = memos_.find({uri, false});
    return memo == memos_.end() ? 0 : memo->second.changedAt;
}

} // namespace freya::lsp
