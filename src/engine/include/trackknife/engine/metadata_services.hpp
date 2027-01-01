// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/core/cancellation.hpp"
#include "trackknife/core/result.hpp"
#include "trackknife/protocol/dispatch.hpp"

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <mutex>
#include <string>

namespace trackknife::engine {

class ArtistImages;
class JobCatalog;

// The tagger's online lookups, made by the engine that holds the
// files -- MusicBrainz and the Cover Art Archive, AcoustID with the key the
// engine keeps, and Discogs with the token it keeps. The client still reads the answers;
// the engine fetches, paces and caches them, and fingerprints its own files.
//
// Fetches reach only MusicBrainz's web service, the Cover Art Archive,
// Bandcamp's album pages and Discogs' interface and images, over HTTPS: an
// engine is not a way to fetch anything for anyone. A MusicBrainz server of
// one's own takes musicbrainz.org's place, over HTTP too.
class MetadataServices final {
  public:
    // `database` holds the response cache; `state` the keys, the Discogs token
    // and the MusicBrainz server's address.
    MetadataServices(std::filesystem::path database, std::filesystem::path state);

    [[nodiscard]] core::Result<std::string> fetch(const std::string& url,
                                                  const core::CancellationToken& cancellation);

    struct Fingerprint {
        std::size_t duration_seconds{0};
        std::string fingerprint;
    };
    // fpcalc, as Picard ships it, on a file of this machine.
    [[nodiscard]] core::Result<Fingerprint>
    fingerprint(const std::string& raw_path, const core::CancellationToken& cancellation);

    [[nodiscard]] core::Result<std::string>
    acoustid_lookup(const Fingerprint& fingerprint, const core::CancellationToken& cancellation);

    [[nodiscard]] core::Result<void> set_acoustid_key(const std::string& key);
    [[nodiscard]] bool has_acoustid_key();
    // Sent with every request to Discogs' interface; an empty one
    // forgets it.
    [[nodiscard]] core::Result<void> set_discogs_token(const std::string& token);
    [[nodiscard]] bool has_discogs_token();
    [[nodiscard]] std::string discogs_token();
    // Sent with artist-photo lookups on fanart.tv; an empty one forgets it.
    [[nodiscard]] core::Result<void> set_fanart_key(const std::string& key);
    [[nodiscard]] bool has_fanart_key();
    [[nodiscard]] std::string fanart_key();
    // The MusicBrainz server asked instead of musicbrainz.org; empty for none.
    [[nodiscard]] core::Result<void> set_musicbrainz_server(const std::string& address);
    [[nodiscard]] std::string musicbrainz_server();

    // One HTTPS GET on behalf of engine-internal lookups (never exposed to
    // arbitrary client URLs). Follows HTTPS redirects only and respects
    // cancellation and response size caps.
    struct HttpAnswer {
        long status{0};
        std::string body;
    };
    [[nodiscard]] static core::Result<HttpAnswer>
    https_get(const std::string& url, const core::CancellationToken& cancellation,
              const std::string& authorization = {}, std::size_t max_bytes = 16U * 1024U * 1024U);

    // Whether a URL is one fetch() will reach.
    [[nodiscard]] static bool fetchable(std::string_view url);

    // What fetch() does with MusicBrainz's answer `status` to
    // attempt `attempt` (0 the first), which asked to wait
    // `retry_after_seconds` (0: it did not say): take it, wait that many
    // seconds and ask again, or give up -- twice asked again at most, and
    // never after more than 30 s.
    struct Throttle {
        enum class Kind : std::uint8_t { answer, wait, give_up };
        Kind kind{Kind::answer};
        std::int64_t seconds{0};

        friend bool operator==(const Throttle&, const Throttle&) = default;
    };
    [[nodiscard]] static Throttle throttle(long status, std::int64_t retry_after_seconds,
                                           int attempt);
    // A service that did not answer (`answered` false: a timeout,
    // a connection refused or dropped) or failed on its side (500, 502, 504)
    // is asked again after a pause -- twice, then given up on. `attempt`
    // counts the failures so far.
    [[nodiscard]] static Throttle transient(bool answered, long status, int attempt);

  private:
    // Waits until `interval` has passed since the last dispatch of its kind.
    void pace(std::chrono::steady_clock::time_point& last, std::chrono::milliseconds interval);
    [[nodiscard]] std::string acoustid_key();
    // A key or token kept in a file of its own, its owner's only.
    [[nodiscard]] std::string secret(const std::filesystem::path& file);
    [[nodiscard]] core::Result<void> keep_secret(const std::filesystem::path& file,
                                                 const std::string& key);

    std::filesystem::path database_;
    std::filesystem::path key_file_;
    std::filesystem::path discogs_file_;
    std::filesystem::path fanart_file_;
    std::filesystem::path server_file_;
    std::mutex pacing_;
    std::chrono::steady_clock::time_point last_musicbrainz_{};
    std::chrono::steady_clock::time_point last_acoustid_{};
    std::chrono::steady_clock::time_point last_discogs_{};
    std::mutex key_mutex_;
};

// musicbrainz.fetch {url} finishes with {result: {body}} -- the body as
// encoded bytes -- or {error}; acoustid.fingerprint {path} with {result:
// {duration_seconds, fingerprint}}; acoustid.lookup {duration_seconds,
// fingerprint} with {result: {body}}. All three are jobs: pacing and the
// network make them slow, and they must not hold a connection.
void register_metadata_service_jobs(JobCatalog& jobs, MetadataServices& services);

// metadata_services.set {acoustid_client_key?, discogs_token?, fanart_key?,
// musicbrainz_server?, artist_image_fetch?, artist_image_store?,
// artist_image_location?} keeps what it is given (an empty key or address
// forgets it); metadata_services.status answers {acoustid, discogs, fanart,
// musicbrainz_server, artist_image_fetch, artist_image_store,
// artist_image_location}.
void register_metadata_service_methods(protocol::Dispatcher& dispatcher, MetadataServices& services,
                                       ArtistImages* artist_images = nullptr);

} // namespace trackknife::engine
