// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/engine/catalogue.hpp"
#include "trackknife/engine/library_views.hpp"

#include <filesystem>
#include <functional>
#include <memory>

namespace trackknife::engine {

// The catalogue as a database this process can open.
class LocalCatalogue final : public Catalogue {
  public:
    explicit LocalCatalogue(std::filesystem::path database) : database_(std::move(database)) {}

    // What changed in the library: the paths re-read or dropped, the albums
    // they touched before and after (a cover's too), or, after a scan or a
    // change of folders, everything.
    struct Change {
        std::vector<std::string> paths;
        std::vector<std::string> albums;
        bool everything{false};
    };
    using ChangeObserver = std::function<void(const Change&)>;
    // Told of every change, on the thread that made it.
    void observe(ChangeObserver observer) { observer_ = std::move(observer); }

    // Opens the catalogue once, creating and migrating it. Callers do not need
    // this -- every operation opens for itself -- but a daemon does: a
    // migration failure should surface at startup rather than in the response
    // to some client's first request, and the store should exist on disk from
    // the moment the engine says it is listening.
    [[nodiscard]] core::Result<void> prepare() const;

    [[nodiscard]] core::Result<persistence::LibraryScanResult>
    scan(const core::CancellationToken& cancellation,
         persistence::LibraryScanProgress& progress) override;
    // Only these paths: see LocalLibrary::scan.
    [[nodiscard]] core::Result<persistence::LibraryScanResult>
    scan(const std::vector<std::string>& within, const core::CancellationToken& cancellation,
         persistence::LibraryScanProgress& progress);

    [[nodiscard]] core::Result<std::vector<persistence::LibraryRoot>> roots() const override;
    // See LocalLibrary::albums_arrived_since.
    [[nodiscard]] core::Result<std::vector<persistence::AlbumArrival>>
    albums_arrived_since(std::int64_t since) const;
    [[nodiscard]] core::Result<void> add_root(const std::string& raw_path) override;
    [[nodiscard]] core::Result<void> remove_root(const std::string& raw_path) override;
    [[nodiscard]] core::Result<persistence::LibraryPage>
    query(const persistence::LibraryQuery& request,
          const core::CancellationToken& cancellation = {}) const override;
    [[nodiscard]] core::Result<std::vector<std::string>>
    paths(const persistence::LibraryQuery& request,
          const core::CancellationToken& cancellation = {}) const override;
    [[nodiscard]] core::Result<persistence::LibraryPage>
    filter(const query::CompiledTkq& compiled, std::size_t offset, std::size_t limit,
           const core::CancellationToken& cancellation = {}) const override;
    [[nodiscard]] core::Result<std::string> revision() const override;
    [[nodiscard]] core::Result<std::vector<unsigned>>
    ratings(const std::vector<std::string>& hashes,
            const core::CancellationToken& cancellation = {}) const override;
    [[nodiscard]] core::Result<void> set_rating(const std::string& hash, bool album,
                                                unsigned rating) override;
    [[nodiscard]] core::Result<std::vector<std::string>>
    filter_paths(const query::CompiledTkq& compiled,
                 const core::CancellationToken& cancellation = {}) const override;
    [[nodiscard]] core::Result<std::optional<std::string>>
    artwork_source(const std::string& album_key,
                   const core::CancellationToken& cancellation = {}) const override;
    [[nodiscard]] core::Result<std::vector<unsigned char>>
    artwork(const std::string& raw_path,
            const core::CancellationToken& cancellation = {}) const override;
    [[nodiscard]] core::Result<std::optional<metadata::Lyrics>>
    lyrics(const std::string& raw_path,
           const core::CancellationToken& cancellation = {}) const override;
    [[nodiscard]] core::Result<std::size_t>
    refresh(const std::vector<std::string>& raw_paths,
            const core::CancellationToken& cancellation = {}, bool changed_only = false) override;
    [[nodiscard]] core::Result<std::vector<persistence::LibraryTrackSnapshot>>
    cached_tracks(const std::vector<std::string>& raw_paths,
                  const core::CancellationToken& cancellation = {}) const override;
    [[nodiscard]] core::Result<std::vector<persistence::LibraryTrackSnapshot>>
    read_tracks(const std::vector<std::string>& raw_paths,
                const core::CancellationToken& cancellation = {}) const override;
    // Each path's indexed tags and revision, nothing for one the
    // library does not index. The engine's own; no client asks it of a
    // catalogue.
    [[nodiscard]] core::Result<std::vector<std::optional<persistence::LibraryTrackSnapshot>>>
    described_tracks(const std::vector<std::string>& raw_paths,
                     const core::CancellationToken& cancellation = {}) const;
    [[nodiscard]] core::Result<std::vector<std::array<std::int64_t, 6>>>
    history_facts(const std::vector<persistence::LibraryHistorySource>& sources,
                  const core::CancellationToken& cancellation = {}) const override;
    [[nodiscard]] core::Result<persistence::LibraryFolder>
    folder(const std::string& raw_path,
           const core::CancellationToken& cancellation = {}) const override;
    [[nodiscard]] core::Result<persistence::LibraryInventoryPage>
    inventory(const std::string& folder, const std::string& after,
              std::size_t limit) const override;

    // The files carrying a track rating, and every rated
    // track with its rating and its file's indexed values under `field`.
    [[nodiscard]] core::Result<std::vector<std::string>>
    rated_paths(const std::string& track_hash) const;
    [[nodiscard]] core::Result<std::vector<persistence::RatedTrack>>
    rated_tracks(std::string_view field, const core::CancellationToken& cancellation = {}) const;
    [[nodiscard]] core::Result<std::size_t> import_indexed_tag_ratings();

  private:
    void changed(Change change) const {
        if (observer_) {
            observer_(change);
        }
    }
    ChangeObserver observer_;

    [[nodiscard]] core::Result<persistence::LocalLibrary> open() const;

    std::filesystem::path database_;
    // The views grouped so far, shared by copies of this catalogue.
    std::shared_ptr<LibraryViews> views_ = std::make_shared<LibraryViews>();
};

} // namespace trackknife::engine
