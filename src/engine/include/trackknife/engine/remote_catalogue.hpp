// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/engine/catalogue.hpp"
#include "trackknife/protocol/client.hpp"

#include <future>
#include <memory>

namespace trackknife::engine {

// A worker's view of one connection. An eager open and a deferred open
// both hold on to that connection (or its error) until the work ends.
class RemoteCatalogue final : public Catalogue {
  public:
    using Connection = core::Result<std::shared_ptr<protocol::Client>>;
    explicit RemoteCatalogue(Connection client)
        : RemoteCatalogue([client = std::move(client)]() mutable { return std::move(client); }) {}

    // The first caller connects on its own thread. shared_future synchronizes
    // concurrent readers without holding a lock across subsequent requests.
    explicit RemoteCatalogue(std::function<Connection()> open)
        : client_(std::async(std::launch::deferred, std::move(open))) {}

    [[nodiscard]] core::Result<std::vector<persistence::LibraryRoot>> roots() const override;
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
    [[nodiscard]] core::Result<persistence::LibraryFolder>
    folder(const std::string& raw_path,
           const core::CancellationToken& cancellation = {}) const override;
    [[nodiscard]] core::Result<std::vector<FoundTrack>>
    find(const query::CompiledTkq& compiled, const std::string& format, std::size_t limit,
         const core::CancellationToken& cancellation = {}) const override;
    [[nodiscard]] core::Result<DynamicSelected>
    select(const DynamicSelection& selection, const std::set<std::string>& exclude = {},
           const core::CancellationToken& cancellation = {}) const override;
    [[nodiscard]] core::Result<std::vector<persistence::LibraryTrackSnapshot>>
    cached_tracks(const std::vector<std::string>& raw_paths,
                  const core::CancellationToken& cancellation = {}) const override;
    [[nodiscard]] core::Result<std::vector<persistence::LibraryTrackSnapshot>>
    read_tracks(const std::vector<std::string>& raw_paths,
                const core::CancellationToken& cancellation = {}) const override;
    [[nodiscard]] core::Result<std::vector<std::array<std::int64_t, 6>>>
    history_facts(const std::vector<persistence::LibraryHistorySource>& sources,
                  const core::CancellationToken& cancellation = {}) const override;

    // Submits catalogue.scan as a job and blocks until it finishes, feeding
    // the caller's counters from its progress events. The caller sees the
    // same blocking-call-with-atomics it sees locally.
    [[nodiscard]] core::Result<persistence::LibraryScanResult>
    scan(const core::CancellationToken& cancellation,
         persistence::LibraryScanProgress& progress) override;

    [[nodiscard]] core::Result<std::vector<unsigned char>>
    artist_artwork(const std::string& artist, int size = 0,
                   const core::CancellationToken& cancellation = {}) const override;

    [[nodiscard]] core::Result<bool>
    fetch_artist_image(const std::string& artist, bool force = false,
                       const core::CancellationToken& cancellation = {}) override;

    [[nodiscard]] core::Result<ArtistImageFetchResult>
    fetch_missing_artist_images(const core::CancellationToken& cancellation,
                                ArtistImageFetchProgress& progress) override;

  private:
    std::shared_future<Connection> client_;
};

} // namespace trackknife::engine
