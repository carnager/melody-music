// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/core/cancellation.hpp"
#include "trackknife/core/result.hpp"
#include "trackknife/engine/catalogue_types.hpp"
#include "trackknife/engine/job_methods.hpp"
#include "trackknife/engine/metadata_services.hpp"
#include "trackknife/engine/workspace.hpp"
#include "trackknife/protocol/dispatch.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace trackknife::engine {

class LocalCatalogue;

inline constexpr std::size_t maximum_artist_image_bytes = 16U * 1024U * 1024U;

// The file picked on the client. Only the image bytes travel to the engine.
[[nodiscard]] core::Result<std::vector<std::uint8_t>>
read_picked_artist_image(const std::string& raw_path);

// Where fetched artist images are saved when library storage is enabled.
enum class ArtistImageLocation : std::uint8_t {
    // `<Artist>/artist.<ext>` when the artist has one unambiguous folder inside
    // a music root; falls back to `<music_root>/.melody/artists/` otherwise.
    artist_folder,
    // Always `<music_root>/.melody/artists/<key>.<ext>`.
    library_hidden,
};

[[nodiscard]] std::string artist_image_location_name(ArtistImageLocation location);
[[nodiscard]] std::optional<ArtistImageLocation>
parse_artist_image_location(std::string_view value);

struct DetectedImageFormat {
    std::string extension; // ".jpg", ".png", ".webp", ".gif"
    std::string mime;      // "image/jpeg", "image/png", ...
};
[[nodiscard]] std::optional<DetectedImageFormat>
detect_image_format(std::span<const std::uint8_t> bytes);

[[nodiscard]] bool is_musicbrainz_uuid(std::string_view value);
[[nodiscard]] std::string folded_artist_name(std::string_view name);
[[nodiscard]] std::string artist_image_key(std::string_view mbid, std::string_view artist);
// Human-readable filename stem for `.melody/artists/`:
// `<Sanitized Artist> (<8-char mbid>)` when both are known, `<Sanitized Artist>`
// without an MBID, or `<mbid>` when only an MBID is known.
[[nodiscard]] std::string hidden_artist_filename_stem(std::string_view artist,
                                                      std::string_view mbid);

// Computes an unambiguous dedicated folder for an artist whose library tracks
// are `track_paths` under `library_roots`, checking `has_other_artists` before
// accepting the candidate folder. Returns nullopt for flat libraries, shared
// genre/compilation folders, or artists spanning multiple folders.
[[nodiscard]] std::optional<std::filesystem::path>
find_artist_folder(const std::vector<std::string>& track_paths,
                   const std::vector<std::string>& library_roots,
                   const std::function<bool(const std::filesystem::path&)>& has_other_artists);

struct ArtistImageRequest {
    // Optional raw path of a track (resolves album artist / artist, MBID, and music root).
    std::string raw_path{};
    // Optional explicit artist name.
    std::string artist{};
    // Optional explicit MusicBrainz artist UUID.
    std::string mbid{};
    // Optional maximum edge in pixels (0 = original).
    int size{0};
    // Bypass a negative cache hit when retrying explicitly.
    bool force{false};
};

struct ArtistImageResult {
    // Encoded image bytes, or empty when no artist image is available.
    std::vector<std::uint8_t> bytes;
    // Where it came from: "custom", "local", "library", "cache", "fanart.tv", "discogs",
    // "wikipedia", or empty when none was found.
    std::string source;
    // MIME type of `bytes`, or empty when none was found.
    std::string mime;
};

// On-demand artist photo resolution, caching, and optional library storage
// owned by the engine so desktop, CLI, and remote clients share one source.
class ArtistImages final {
  public:
    struct HttpResponse {
        long status{0};
        std::string body;
    };
    using HttpGetter = std::function<core::Result<HttpResponse>(
        const std::string& url, const std::string& authorization,
        const core::CancellationToken& cancellation)>;

    ArtistImages(const std::filesystem::path& state_directory, MetadataServices& metadata_services,
                 LocalCatalogue& catalogue, Workspace& workspace, HttpGetter getter = {},
                 EventSink events = {});
    ArtistImages(const ArtistImages&) = delete;
    ArtistImages(ArtistImages&&) = delete;
    ArtistImages& operator=(const ArtistImages&) = delete;
    ArtistImages& operator=(ArtistImages&&) = delete;
    ~ArtistImages();

    [[nodiscard]] bool store_in_library() const;
    [[nodiscard]] ArtistImageLocation storage_location() const;
    [[nodiscard]] core::Result<void> set_store_in_library(bool store);
    [[nodiscard]] core::Result<void> set_storage_location(ArtistImageLocation location);

    [[nodiscard]] core::Result<ArtistImageResult>
    lookup(const ArtistImageRequest& request, const core::CancellationToken& cancellation = {});

    // A personal choice for the library artist, independent of automatic photos.
    // No image restores the automatic lookup.
    [[nodiscard]] core::Result<void> set_image(const std::string& artist,
                                               std::optional<std::span<const std::uint8_t>> image,
                                               const core::CancellationToken& cancellation);

    // Local folder, hidden library folder, and engine disk cache only -- never
    // touches the network.
    [[nodiscard]] core::Result<ArtistImageResult>
    lookup_cached(const ArtistImageRequest& request,
                  const core::CancellationToken& cancellation = {});

    // Fetches images for every artist in the library without a local or cached
    // one, on a thread of its own: an hour's work for a large library, so it
    // outlasts the window that asked for it, and an engine stopped in the
    // middle goes on with it. Told of by `artist_images.fetching`.
    ArtistImageFetch start_fetch();
    ArtistImageFetch stop_fetch();
    [[nodiscard]] ArtistImageFetch fetch_state() const;
    // The one this engine was stopped in the middle of, if any.
    void resume_fetch();

  private:
    void walk_artists(const core::CancellationToken& cancellation);
    void tell_fetch(const ArtistImageFetch& state);
    struct ResolvedIdentity {
        std::string artist;
        std::string mbid;
        std::vector<std::string> artist_tracks;
        std::vector<std::string> library_roots;
        std::optional<std::filesystem::path> music_root;
        std::optional<std::filesystem::path> artist_folder;
    };

    [[nodiscard]] core::Result<ArtistImageResult>
    lookup_impl(const ArtistImageRequest& request, const core::CancellationToken& cancellation,
                bool allow_network, bool* network_used = nullptr);
    [[nodiscard]] std::string current_sources_flag() const;
    [[nodiscard]] ResolvedIdentity resolve_identity(const ArtistImageRequest& request,
                                                    const core::CancellationToken& cancellation);
    [[nodiscard]] std::optional<ArtistImageResult>
    read_artist_folder_image(const std::filesystem::path& folder) const;
    [[nodiscard]] std::optional<ArtistImageResult>
    read_hidden_library_image(const std::filesystem::path& music_root, const std::string& artist,
                              const std::string& mbid) const;
    [[nodiscard]] std::optional<ArtistImageResult> read_cache(const std::string& cache_key,
                                                              bool& negative_hit) const;
    void write_cache(const std::string& cache_key, std::span<const std::uint8_t> bytes,
                     const std::string& extension, const std::string& source, bool failed) const;
    void maybe_store_in_library(const ResolvedIdentity& identity,
                                std::span<const std::uint8_t> bytes,
                                const std::string& extension) const;
    void notify_changed(const std::string& artist) const;
    void prune_cache() const;

    [[nodiscard]] core::Result<HttpResponse> http_get(const std::string& url,
                                                      const std::string& authorization,
                                                      const core::CancellationToken& cancellation);

    [[nodiscard]] std::optional<std::string>
    search_musicbrainz_artist_id(const std::string& artist,
                                 const core::CancellationToken& cancellation, bool& failed);
    [[nodiscard]] std::optional<std::string>
    fanart_photo_url(const std::string& mbid, const std::string& fanart_key,
                     const core::CancellationToken& cancellation, bool& failed);
    [[nodiscard]] std::optional<std::string>
    discogs_photo_url(const std::string& discogs_artist_id, const std::string& artist_name,
                      const std::string& discogs_token, const core::CancellationToken& cancellation,
                      bool& failed);
    [[nodiscard]] std::optional<std::string>
    wikipedia_photo_url(const std::string& wikidata_id, const core::CancellationToken& cancellation,
                        bool& failed);

    [[nodiscard]] std::filesystem::path custom_path(const std::string& artist) const;
    std::filesystem::path cache_dir_;
    MetadataServices& metadata_services_;
    LocalCatalogue& catalogue_;
    Workspace& workspace_;
    HttpGetter getter_;
    EventSink events_;

    mutable std::mutex settings_mutex_;
    bool store_in_library_{false};
    ArtistImageLocation location_{ArtistImageLocation::artist_folder};

    mutable std::mutex fetch_mutex_;
    ArtistImageFetch fetch_;
    core::CancellationSource fetch_cancellation_;
    std::thread fetcher_;
};

[[nodiscard]] protocol::Json encode(const ArtistImageFetch& state);
[[nodiscard]] ArtistImageFetch decode_artist_image_fetch(const protocol::Json& json);

// Registers synchronous artist-image RPC methods:
// - `catalogue.artist_artwork {artist, size?}` -> `{image: base64|null}` (local/cache only)
// - `artist_images.fetch {on?}` -> how the fetch of all missing images stands
void register_artist_image_methods(protocol::Dispatcher& dispatcher, ArtistImages& artist_images);

// Registers the `artist.image` and `artist.set_image` async jobs.
void register_artist_image_jobs(JobCatalog& jobs, ArtistImages& artist_images);

} // namespace trackknife::engine
