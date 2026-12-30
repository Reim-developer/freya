#ifndef FREYA_LSP_QUERY_HXX
#define FREYA_LSP_QUERY_HXX

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "lsp/analysis/analysis.hxx"

namespace freya::lsp {

/* The incremental query database: rust-analyzer's Salsa
   model, scaled to FreyaLSP. Inputs are file texts, set only
   from outside a query (the server loop, the background
   scan); everything derived is a memoized query over them:

     syntax(uri)    lex, parse, extract symbols
     signature(uri) fingerprint of the public surface
     checked(uri)   loader and checker diagnostics

   Each input set that actually changes text advances the
   database revision and stamps the input. A query memo
   records the revision it was verified at, the input hash
   it was computed from, and the revision its value last
   changed at. Re-asking a query revalidates it red-green:
   unchanged inputs verify green and reuse the memo, changed
   inputs recompute red. When a recomputation produces the
   same signature as before -- an edit inside a function
   body -- the changed-at revision is backdated, so
   dependents that recorded the signature see no change and
   stay green. That is the firewall behind the invariant
   that typing in a body never invalidates importers.

   Durability separates inputs by how likely they are to
   change: open buffers are Low, standard library and installed package
   files are High. A memo that read only High inputs skips
   revalidation entirely while no High input has changed,
   however many keystrokes land elsewhere.

   Queries are pure functions of their inputs and may run on
   any thread; the database serializes its bookkeeping and
   builds snapshots outside the lock. */

using Revision = std::uint64_t;

enum class Durability {
    /* Open buffers and workspace files: edited as you type. */
    Low,
    /* Standard library and installed package files: change rarely. */
    High,
};

/* One recorded dependency of a checked query: the signature
   fingerprint of an imported file at computation time. */
struct Dependency {
    std::string uri;
    std::uint64_t signature = 0;
    bool operator==(const Dependency &other) const {
        return uri == other.uri && signature == other.signature;
    }
};

struct QueryStats {
    std::size_t syntaxRecomputes = 0;
    std::size_t checkedRecomputes = 0;
    std::size_t greenHits = 0;
};

class Database {
public:
    Database();
    ~Database();
    Database(const Database &) = delete;
    Database &operator=(const Database &) = delete;

    /* Sets one input. Returns true when the text changed;
       setting identical text only refreshes the version and
       advances nothing, so a save or a re-open with the same
       content invalidates no query. */
    bool setInput(std::string uri, std::string path,
                  std::string text, std::int64_t version,
                  Durability durability);
    void removeInput(const std::string &uri);
    bool hasInput(const std::string &uri) const;
    /* Hash of the input text for uri, absent when the file
       is unknown. Lets a caller holding a snapshot prove
       the input still holds that snapshot's text -- after
       a buffer closes over the disk text, say -- without
       copying or re-hashing either text. */
    std::optional<std::uint64_t> inputHash(
        const std::string &uri) const;

    /* Memoized derived queries. Absent input, absent result.
       retainEntryParse keeps the clean entry parse in the
       syntax snapshot for the checked build of the same
       text; it is monotonic, so a later plain syntax query
       returns the retained snapshot instead of rebuilding
       without it. Open documents retain, background files
       do not. */
    std::shared_ptr<const ParsedAst> syntax(
        const std::string &uri, bool retainEntryParse = false);
    /* The checked query additionally records the signatures
       of the files it imports; it recomputes when its own
       text changes or any recorded signature moves. The
       caller resolves imports from the syntax snapshot and
       passes the current fingerprints, keeping filesystem
       resolution out of the database. */
    std::shared_ptr<const ParsedAst> checked(
        const std::string &uri,
        std::vector<Dependency> dependencies);
    /* Fingerprint of the public surface: exported names,
       kinds, parameter and return types, fields, variants,
       and re-exports. Bodies, locals, comments, and private
       declarations are excluded by construction. Zero when
       the file is unknown. */
    std::uint64_t signature(const std::string &uri);
    /* Revision at which the signature last changed, with
       backdating applied. Zero when unknown. */
    Revision signatureChangedAt(const std::string &uri);

    Revision revision() const;
    QueryStats stats() const;

    /* The linkage revision: advances only when something
       the reachable module set reads actually moves -- a
       file's imports, whether it declares main, an input
       appearing or disappearing, or an explicit resolution
       invalidation. A body edit advances the database
       revision but not this one, so linkage answers verify
       against it instead of recomputing the reachable set
       on every keystroke. linkageSettled is false while
       some input's imports are not yet known (text set,
       syntax not yet built); a cached reachable set is
       only trusted once settled. */
    Revision linkageRevision() const;
    bool linkageSettled() const;
    void invalidateLinkage();

    /* Fingerprint of one snapshot's import list, the
       linkage-relevant surface beside hasMain. */
    static std::uint64_t importsHashOf(
        const ParsedAst &snapshot);

    /* The fingerprint itself, exposed for tests and for
       callers that already hold a snapshot. */
    static std::uint64_t signatureOf(const ParsedAst &snapshot);
    static std::uint64_t hashText(const std::string &text);

private:
    struct Input {
        std::string path;
        std::string text;
        std::int64_t version = 0;
        std::uint64_t hash = 0;
        Durability durability = Durability::Low;
        Revision changedAt = 0;
        /* Linkage surface of the last syntax build of this
           text. linkageKnown is false between a text change
           and the syntax build that reads its imports. */
        std::uint64_t importsHash = 0;
        bool hasMain = false;
        bool linkageKnown = false;
    };
    struct Memo {
        std::shared_ptr<const ParsedAst> value;
        std::uint64_t inputHash = 0;
        std::uint64_t signature = 0;
        std::vector<Dependency> dependencies;
        Durability durability = Durability::Low;
        Revision verifiedAt = 0;
        Revision changedAt = 0;
        /* A retain request already built this memo: a parse
           with diagnostics retains nothing, and without this
           mark every retain query would rebuild the syntax
           snapshot hunting for a parse that cannot exist. */
        bool retainAttempted = false;
    };

    /* Green check shared by both queries. Caller holds the
       lock; on green the memo is marked verified. */
    bool verifyGreen(Memo &memo, const Input &input,
                     const std::vector<Dependency> *dependencies);
    std::shared_ptr<const ParsedAst> query(
        const std::string &uri, bool check,
        std::vector<Dependency> dependencies,
        bool retainEntryParse = false);
    /* Path index maintenance. Caller holds the lock. */
    void indexPath(const std::string &uri,
                   const std::string &path);
    void unindexPath(const std::string &uri,
                     const std::string &path);

    /* Parsed imported modules and checked-body records,
       shared by every checked query in this process: an
       edit reloads the entry file against cached imports
       instead of reparsing and rechecking the standard
       library on every keystroke. */
    FreyaModuleCache *moduleCache_ = nullptr;
    mutable std::mutex mutex_;
    Revision revision_ = 1;
    /* Last revision at which an input of each durability
       changed, indexed by the enum. The durability firewall
       compares a memo against its own level only. */
    Revision durabilityChangedAt_[2] = {0, 0};
    std::map<std::string, Input> inputs_;
    /* Normalized path to the inputs at that path, for the
       source overlay: an import probe resolves through this
       index instead of scanning and normalizing every input
       per probe, which was quadratic in workspace size. */
    std::map<std::string, std::set<std::string>> pathIndex_;
    std::map<std::pair<std::string, bool>, Memo> memos_;
    Revision linkageRevision_ = 1;
    std::size_t unknownLinkage_ = 0;
    QueryStats stats_;
};

} // namespace freya::lsp

#endif
