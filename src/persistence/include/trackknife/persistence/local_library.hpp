// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/core/cancellation.hpp"
#include "trackknife/persistence/library_types.hpp"
#include "trackknife/persistence/list_repository.hpp"
#include "trackknife/persistence/tkq_row.hpp"

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct sqlite3;

namespace trackknife::persistence {

struct StateDatabase;

// Synchronous, Qt-free service. Each worker owns its own connection; all
// traversal, probing, SQL, and query formatting must run off the UI thread.
class LocalLibrary final {
  public:
    static core::Result<LocalLibrary> open(const std::filesystem::path& database_path);
    LocalLibrary(LocalLibrary&&) noexcept;
    LocalLibrary& operator=(LocalLibrary&&) noexcept;
    ~LocalLibrary();
    LocalLibrary(const LocalLibrary&) = delete;
    LocalLibrary& operator=(const LocalLibrary&) = delete;

    core::Result<std::vector<LibraryRoot>> roots() const;
    core::Result<void> add_root(const std::string& raw_path);
    core::Result<void> remove_root(const std::string& raw_path);
    core::Result<LibraryPage> query(const LibraryQuery& query,
                                    const core::CancellationToken& cancellation = {}) const;
    core::Result<std::vector<std::string>>
    paths(const LibraryQuery& query, const core::CancellationToken& cancellation = {}) const;
    // Structured tkq evaluation over the cached index only.
    // Indexable predicates push down into SQL; tkfmt expression predicates
    // evaluate per candidate row. A sort clause materializes the match set
    // (bounded like paths) before paging.
    core::Result<LibraryPage> filter(const query::CompiledTkq& compiled, std::size_t offset,
                                     std::size_t limit,
                                     const core::CancellationToken& cancellation = {}) const;
    core::Result<std::vector<std::string>>
    filter_paths(const query::CompiledTkq& compiled,
                 const core::CancellationToken& cancellation = {}) const;
    core::Result<std::vector<std::array<std::int64_t, 6>>>
    history_facts(const std::vector<LibraryHistorySource>& sources,
                  const core::CancellationToken& cancellation = {}) const;
    // Every indexed track, available or not, in library order, with
    // all its fields -- and its listening history when `history` -- handed
    // to `visit` one at a time, so a whole library is never held at once.
    core::Result<void> each_track(const std::function<void(LibraryViewTrack&&)>& visit,
                                  bool history,
                                  const core::CancellationToken& cancellation = {}) const;
    // What a view grouped from each_track depends on, as one
    // string: the tracks' revision, the ratings when `ratings`, and the
    // listening history when `history`. Equal stamps, equal views.
    core::Result<std::string> view_stamp(bool ratings, bool history) const;
    // Reads cached fields/technicals in input order, preserving raw paths and duplicates.
    // No filesystem access; missing index records fail rather than trigger discovery.
    core::Result<std::vector<LibraryTrackSnapshot>>
    cached_tracks(const std::vector<std::string>& raw_paths,
                  const core::CancellationToken& cancellation = {}) const;
    // The same, with nothing for a path the library does not
    // index -- a list may hold files from anywhere.
    core::Result<std::vector<std::optional<LibraryTrackSnapshot>>>
    described_tracks(const std::vector<std::string>& raw_paths,
                     const core::CancellationToken& cancellation = {}) const;
    // What a list's rows show for these files, in input order:
    // an indexed track as the index has it, any other file read as a scan
    // reads it, without storing it. A file that cannot be read is left out.
    core::Result<std::vector<LibraryTrackSnapshot>>
    read_tracks(const std::vector<std::string>& raw_paths,
                const core::CancellationToken& cancellation = {}) const;
    // Only the codec, rate, depth and channels of these files, in input
    // order, as read_tracks finds them; nothing for one that cannot be read.
    core::Result<std::vector<std::optional<TkqRowTechnicals>>>
    technicals(const std::vector<std::string>& raw_paths,
               const core::CancellationToken& cancellation = {}) const;
    core::Result<std::optional<std::string>>
    artwork_source(const std::string& album_key,
                   const core::CancellationToken& cancellation = {}) const;
    // 0-10 content-identity ratings shared with Melody's scale.
    // Rating 0 deletes the stored row; hashes come from rating_identity() or
    // library entries, so files outside the library rate identically.
    core::Result<void> set_rating(const std::string& hash, bool album, unsigned rating);
    // Whether the library changed since a listing: its id and a count that
    // goes up when a track comes, goes, or changes what a listing shows, as
    // "id:count". Equal means a cached listing is still true.
    core::Result<std::string> revision() const;
    // Stored ratings for each hash in input order; 0 means unrated.
    core::Result<std::vector<unsigned>>
    ratings(const std::vector<std::string>& hashes,
            const core::CancellationToken& cancellation = {}) const;
    // The files a track rating belongs to, and every rated
    // track with its rating -- what writing ratings into tags visits -- with
    // the values its file was indexed with under `field` (a canonical name),
    // so what already holds its rating is known without opening it.
    core::Result<std::vector<std::string>> rated_paths(const std::string& track_hash) const;
    using RatedTrack = persistence::RatedTrack;
    core::Result<std::vector<RatedTrack>>
    rated_tracks(std::string_view field, const core::CancellationToken& cancellation = {}) const;
    // For a library indexed before ratings were imported, and again when
    // the plain RATING scale changes: each unrated track takes the rating
    // its files' tags carry, from what was indexed. Returns how many were
    // rated.
    core::Result<std::size_t> import_indexed_tag_ratings();
    // Walks every library folder, or with `within` only those paths: a
    // folder is walked as a scan walks a root, and what is no longer in it
    // is dropped, the rest of its root left as it was; a file is re-read as
    // refresh() reads it. A path holding a library folder scans it whole.
    core::Result<LibraryScanResult> scan(const core::CancellationToken& cancellation,
                                         LibraryScanProgress& progress,
                                         const std::vector<std::string>& within = {});
    // Re-reads the named files now, without a walk: after they were tagged
    // or moved by someone else. A file inside a library folder is indexed
    // as a scan would; one that is gone is dropped from the index, as a
    // moved file's old path is. Paths outside every folder are ignored.
    // Returns how many were re-read or dropped.
    //
    // A path that is gone and was a folder -- moved or deleted as a whole --
    // drops every track indexed under it, provided the folder it
    // was in is still there: a share that is not mounted must not read as a
    // library that was deleted.
    // `changed_only`: a file indexed with its size and
    // modification time as they are now is not read again, only marked
    // available.
    core::Result<std::size_t> refresh(const std::vector<std::string>& raw_paths,
                                      const core::CancellationToken& cancellation = {},
                                      bool changed_only = false);
    // The albums a change at these paths touches, by album key: a track's
    // own; every album under a folder; and for a path with none under it --
    // a cover image -- every album in its folder and below. No filesystem
    // access.
    [[nodiscard]] core::Result<std::vector<std::string>>
    albums_touching(const std::vector<std::string>& raw_paths) const;
    // The albums every track of which came into the library at or after
    // `since` (Unix seconds): albums new since then, not ones that grew.
    [[nodiscard]] core::Result<std::vector<AlbumArrival>>
    albums_arrived_since(std::int64_t since) const;
    // See LibraryFolder. A trailing slash names the same folder.
    [[nodiscard]] core::Result<LibraryFolder>
    folder(const std::string& raw_path, const core::CancellationToken& cancellation = {}) const;
    // What is indexed under `folder`, in path order, the page after
    // the path `after` (empty for the first). No filesystem access.
    core::Result<LibraryInventoryPage> inventory(const std::string& folder,
                                                 const std::string& after, std::size_t limit) const;

  private:
    explicit LocalLibrary(std::unique_ptr<StateDatabase> connection);
    std::unique_ptr<StateDatabase> connection_;
};

// Called inside ListRepository's existing metadata/relocation transaction.
// No filesystem I/O or nested transaction; only already indexed rows change.
core::Result<void> refresh_library_source(sqlite3* database, const std::string& source,
                                          const std::string& target,
                                          const metadata::MetadataDocument* document);

} // namespace trackknife::persistence
