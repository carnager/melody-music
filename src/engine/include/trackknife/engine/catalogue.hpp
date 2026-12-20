// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/core/cancellation.hpp"
#include "trackknife/core/result.hpp"
#include "trackknife/engine/dynamic_selection.hpp"
#include "trackknife/metadata/lyrics.hpp"
#include "trackknife/persistence/library_types.hpp"
#include "trackknife/query/tkq.hpp"

#include <atomic>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace trackknife::engine {

// Live counters fed by `artist.fetch_missing` while it walks the library.
struct ArtistImageFetchProgress {
    std::atomic<std::size_t> done{0};
    std::atomic<std::size_t> total{0};
    std::atomic<std::size_t> fetched{0};
    std::atomic<std::size_t> existing{0};
    std::atomic<std::size_t> missing{0};
    std::atomic<std::size_t> failed{0};
};

struct ArtistImageFetchResult {
    std::size_t total{0};
    std::size_t fetched{0};
    std::size_t existing{0};
    std::size_t missing{0};
    std::size_t failed{0};
    bool cancelled{false};
};

// Catalogue operations are synchronous. Desktop callers run them on workers,
// including jobs whose progress the UI reads through atomic counters.
class Catalogue {
  public:
    Catalogue() = default;
    Catalogue(const Catalogue&) = delete;
    Catalogue(Catalogue&&) = delete;
    Catalogue& operator=(const Catalogue&) = delete;
    Catalogue& operator=(Catalogue&&) = delete;
    virtual ~Catalogue() = default;

    // The configured library roots, and adding or removing one. Mutating the
    // root set does not scan; that is a separate ask.
    [[nodiscard]] virtual core::Result<std::vector<persistence::LibraryRoot>> roots() const = 0;
    [[nodiscard]] virtual core::Result<void> add_root(const std::string& raw_path) = 0;
    [[nodiscard]] virtual core::Result<void> remove_root(const std::string& raw_path) = 0;

    // Browsing: a page of artists, albums or tracks, and the raw paths the
    // same browse would yield.
    [[nodiscard]] virtual core::Result<persistence::LibraryPage>
    query(const persistence::LibraryQuery& request,
          const core::CancellationToken& cancellation = {}) const = 0;
    [[nodiscard]] virtual core::Result<std::vector<std::string>>
    paths(const persistence::LibraryQuery& request,
          const core::CancellationToken& cancellation = {}) const = 0;

    // Searching: a bounded page of a compiled query.
    [[nodiscard]] virtual core::Result<persistence::LibraryPage>
    filter(const query::CompiledTkq& compiled, std::size_t offset, std::size_t limit,
           const core::CancellationToken& cancellation = {}) const = 0;

    // Whether the library changed since a listing -- see
    // LocalLibrary::revision. A catalogue that cannot say answers
    // unsupported, and a client lists afresh.
    [[nodiscard]] virtual core::Result<std::string> revision() const {
        return std::unexpected(core::Error{.code = core::ErrorCode::unsupported,
                                           .message = "this catalogue has no revision",
                                           .context = {}});
    }

    // 0-10 content-identity ratings, by hash. Reading is bulk
    // because a view asks for a screenful at once; writing is one at a time
    // because a rating is a deliberate act.
    [[nodiscard]] virtual core::Result<std::vector<unsigned>>
    ratings(const std::vector<std::string>& hashes,
            const core::CancellationToken& cancellation = {}) const = 0;
    [[nodiscard]] virtual core::Result<void> set_rating(const std::string& hash, bool album,
                                                        unsigned rating) = 0;

    // Raw paths matching a compiled query, in library order.
    [[nodiscard]] virtual core::Result<std::vector<std::string>>
    filter_paths(const query::CompiledTkq& compiled,
                 const core::CancellationToken& cancellation = {}) const = 0;

    // The stored artwork source for an album key, if the album has one. A
    // missing album and an album with no artwork are both an empty optional;
    // only an unreachable catalogue is an error.
    [[nodiscard]] virtual core::Result<std::optional<std::string>>
    artwork_source(const std::string& album_key,
                   const core::CancellationToken& cancellation = {}) const = 0;

    // Re-reads the named files now, after they were tagged or moved from
    // elsewhere: the ones in the library are indexed again, the ones gone
    // are dropped. Returns how many changed. `changed_only`:
    // a file indexed with its size and modification time as they are now
    // is not read again -- for a watcher's reports, which a file read and
    // closed unwritten makes too.
    [[nodiscard]] virtual core::Result<std::size_t>
    refresh(const std::vector<std::string>& raw_paths,
            const core::CancellationToken& cancellation = {}, bool changed_only = false) = 0;

    // A track's cover, as encoded bytes read on the engine's machine --
    // embedded, else a folder image beside it. Any file's, as its tags are
    // (metadata.read, catalogue.read_tracks): a list holds files from
    // anywhere, and who reaches the engine is its own user or authenticated,
    // as for every file read. Empty when there is no
    // cover.
    [[nodiscard]] virtual core::Result<std::vector<unsigned char>>
    artwork(const std::string& raw_path,
            const core::CancellationToken& cancellation = {}) const = 0;

    // A track's lyrics, read on the engine's machine -- an .lrc
    // beside it, else its tags. Only for a track in the library, as artwork
    // is. Nullopt when it has none.
    [[nodiscard]] virtual core::Result<std::optional<metadata::Lyrics>>
    lyrics(const std::string& raw_path, const core::CancellationToken& cancellation = {}) const = 0;

    // Cached fields and technicals for the given raw paths, in input order,
    // preserving duplicates. No filesystem access: a path missing from the
    // index is an error rather than a trigger for discovery.
    [[nodiscard]] virtual core::Result<std::vector<persistence::LibraryTrackSnapshot>>
    cached_tracks(const std::vector<std::string>& raw_paths,
                  const core::CancellationToken& cancellation = {}) const = 0;
    // What a list's rows show for these files, in input order --
    // an indexed track as the index has it, any other file read from its
    // file and not indexed. One that cannot be read is left out. How every
    // tab fills its rows, whichever engine it is of.
    [[nodiscard]] virtual core::Result<std::vector<persistence::LibraryTrackSnapshot>>
    read_tracks(const std::vector<std::string>& raw_paths,
                const core::CancellationToken& cancellation = {}) const = 0;

    // A query's matches, each as its file and one line in `format` (tkfmt-1,
    // formatted with the track's whole row), at most `limit` (0: every one),
    // in the query's order. For a list that shows lines: a search of 66,841
    // tracks needs their lines, not every tag of every one. Made from the
    // calls above; an engine elsewhere formats them where the tags are.
    struct FoundTrack {
        std::string raw_path;
        std::string text;
    };
    [[nodiscard]] virtual core::Result<std::vector<FoundTrack>>
    find(const query::CompiledTkq& compiled, const std::string& format, std::size_t limit,
         const core::CancellationToken& cancellation = {}) const;
    // Entries of a queue, Up Next or a list, each one line in
    // `format` (tkfmt-1), in order: formatted with the library's row for its
    // file, or -- a file the library does not index -- with what the entry
    // itself says of it (`known`).
    struct EntryToFormat {
        std::string raw_path;
        persistence::TkqRowFacts known;
    };
    [[nodiscard]] core::Result<std::vector<std::string>>
    format_entries(const std::vector<EntryToFormat>& entries, const std::string& format,
                   const core::CancellationToken& cancellation = {}) const;
    // The same with no library: each from what the entry says of itself.
    [[nodiscard]] static core::Result<std::vector<std::string>>
    format_known(const std::vector<EntryToFormat>& entries, const std::string& format,
                 const core::CancellationToken& cancellation = {});
    // What a dynamic playlist's library rule picks -- at most 500
    // files, chosen where the library is, so the matches never travel whole.
    // Never what `exclude` names.
    [[nodiscard]] virtual core::Result<DynamicSelected>
    select(const DynamicSelection& selection, const std::set<std::string>& exclude = {},
           const core::CancellationToken& cancellation = {}) const;

    // Play counts and timestamps for the given sources, in input order.
    [[nodiscard]] virtual core::Result<std::vector<std::array<std::int64_t, 6>>>
    history_facts(const std::vector<persistence::LibraryHistorySource>& sources,
                  const core::CancellationToken& cancellation = {}) const = 0;

    // A folder as the library holds it: the folders below it holding
    // music, and the tracks in it (persistence::LibraryFolder). From the
    // index, so a client browses a NAS's folders without reaching its files.
    [[nodiscard]] virtual core::Result<persistence::LibraryFolder>
    folder(const std::string& raw_path, const core::CancellationToken& cancellation = {}) const = 0;

    // What is indexed under a folder, a page at a time after the
    // path `after`, as it was when indexed. A catalogue that cannot say
    // answers unsupported.
    [[nodiscard]] virtual core::Result<persistence::LibraryInventoryPage>
    inventory(const std::string& folder, const std::string& after, std::size_t limit) const {
        static_cast<void>(folder);
        static_cast<void>(after);
        static_cast<void>(limit);
        return std::unexpected(core::Error{.code = core::ErrorCode::unsupported,
                                           .message = "this catalogue has no inventory",
                                           .context = {}});
    }

    // Walks the configured roots and updates the index. Blocks; `progress` is
    // a set of atomic counters the caller reads while it runs.
    [[nodiscard]] virtual core::Result<persistence::LibraryScanResult>
    scan(const core::CancellationToken& cancellation,
         persistence::LibraryScanProgress& progress) = 0;

    // An artist's local or cached photo, as encoded bytes read on the engine's
    // machine -- never hitting the network. Empty when none is stored or cached.
    [[nodiscard]] virtual core::Result<std::vector<unsigned char>>
    artist_artwork(const std::string& artist, int size = 0,
                   const core::CancellationToken& cancellation = {}) const {
        static_cast<void>(artist);
        static_cast<void>(size);
        static_cast<void>(cancellation);
        return std::vector<unsigned char>{};
    }

    // Resolves one artist's photo on the engine, including online sources.
    // Returns true when an image is available (local, cached, or fetched).
    [[nodiscard]] virtual core::Result<bool>
    fetch_artist_image(const std::string& artist, bool force = false,
                       const core::CancellationToken& cancellation = {}) {
        static_cast<void>(artist);
        static_cast<void>(force);
        static_cast<void>(cancellation);
        return std::unexpected(core::Error{.code = core::ErrorCode::unsupported,
                                           .message = "this catalogue cannot fetch artist images",
                                           .context = {}});
    }

    // Fetches missing artist images for the library on the engine, feeding
    // `progress` as it runs.
    [[nodiscard]] virtual core::Result<ArtistImageFetchResult>
    fetch_missing_artist_images(const core::CancellationToken& cancellation,
                                ArtistImageFetchProgress& progress) {
        static_cast<void>(cancellation);
        static_cast<void>(progress);
        return std::unexpected(core::Error{.code = core::ErrorCode::unsupported,
                                           .message = "this catalogue cannot fetch artist images",
                                           .context = {}});
    }
};

} // namespace trackknife::engine
