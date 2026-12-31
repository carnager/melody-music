// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/engine/artist_images.hpp"
#include "trackknife/engine/local_catalogue.hpp"

#include "trackknife/engine/file_work_wire.hpp"
#include "trackknife/formats/cover_fitting.hpp"
#include "trackknife/musicbrainz/discogs.hpp"
#include "trackknife/protocol/message.hpp"
#include "trackknife/query/tkq.hpp"

#include <openssl/sha.h>

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

namespace trackknife::engine {
namespace {

using protocol::Json;

constexpr std::string_view store_state_key = "artist_images.store";
constexpr std::string_view location_state_key = "artist_images.location";
// "1" from a fetch's start until it is through or stopped by someone.
constexpr std::string_view fetching_state_key = "artist_images.fetching";
// The longest a fetch says nothing of how far it is.
constexpr auto fetch_report_interval = std::chrono::milliseconds{250};

constexpr std::int64_t cache_ttl_seconds = 7LL * 24 * 3600;
constexpr std::int64_t retry_ttl_seconds = 3600;
constexpr std::int64_t prune_age_seconds = 30LL * 24 * 3600;
constexpr std::size_t max_cache_images = 4000U;

constexpr std::array<std::string_view, 4> image_extensions{".jpg", ".jpeg", ".png", ".webp"};

std::atomic<std::uint64_t> temp_counter{0U};

[[nodiscard]] std::int64_t now_seconds() { return static_cast<std::int64_t>(std::time(nullptr)); }

[[nodiscard]] std::int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

[[nodiscard]] std::string sha256_hex(const std::string_view text) {
    std::array<unsigned char, SHA256_DIGEST_LENGTH> digest{};
    SHA256(reinterpret_cast<const unsigned char*>(text.data()), text.size(), digest.data());
    static constexpr char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(digest.size() * 2U);
    for (const unsigned char byte : digest) {
        out.push_back(hex[byte >> 4U]);
        out.push_back(hex[byte & 0x0FU]);
    }
    return out;
}

[[nodiscard]] std::string ascii_lower(const std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char raw : text) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(raw))));
    }
    return out;
}

[[nodiscard]] std::string url_encode(const std::string_view value) {
    static constexpr char hex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(value.size() + 16U);
    for (const char raw : value) {
        const auto ch = static_cast<unsigned char>(raw);
        const bool unreserved = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                                (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.' ||
                                ch == '~';
        if (unreserved) {
            out.push_back(static_cast<char>(ch));
        } else {
            out.push_back('%');
            out.push_back(hex[ch >> 4U]);
            out.push_back(hex[ch & 0x0FU]);
        }
    }
    return out;
}

[[nodiscard]] std::string tkq_quoted(const std::string_view text) {
    std::string out;
    out.reserve(text.size() + 4U);
    out.push_back('"');
    for (const char ch : text) {
        if (ch == '\\' || ch == '"') {
            out.push_back('\\');
        }
        out.push_back(ch);
    }
    out.push_back('"');
    return out;
}

[[nodiscard]] std::string mb_quoted(const std::string_view text) { return tkq_quoted(text); }

[[nodiscard]] std::string first_field(const persistence::TkqRowFacts& facts,
                                      const std::string& field) {
    const auto found = facts.fields.find(field);
    if (found == facts.fields.end() || found->second.empty()) {
        return {};
    }
    return found->second.front().first;
}

[[nodiscard]] bool is_disc_subfolder_name(const std::string_view name) {
    const auto lower = ascii_lower(name);
    std::string_view rest = lower;
    if (rest.starts_with("disc")) {
        rest.remove_prefix(4);
    } else if (rest.starts_with("disk")) {
        rest.remove_prefix(4);
    } else if (rest.starts_with("cd")) {
        rest.remove_prefix(2);
    } else {
        return false;
    }
    while (!rest.empty() && (rest.front() == ' ' || rest.front() == '_' || rest.front() == '-')) {
        rest.remove_prefix(1);
    }
    if (rest.empty()) {
        return false;
    }
    std::size_t digits = 0;
    while (digits < rest.size() && std::isdigit(static_cast<unsigned char>(rest[digits])) != 0) {
        ++digits;
    }
    return digits > 0 && digits <= 3 && digits == rest.size();
}

[[nodiscard]] std::filesystem::path normalized_path(const std::filesystem::path& path) {
    auto clean = path.lexically_normal();
    while (clean.has_filename() && clean.filename().empty() && clean != clean.root_path()) {
        clean = clean.parent_path();
    }
    return clean;
}

[[nodiscard]] bool is_strictly_inside(const std::filesystem::path& candidate,
                                      const std::filesystem::path& root) {
    const auto clean_candidate = normalized_path(candidate);
    const auto clean_root = normalized_path(root);
    if (clean_candidate == clean_root || clean_root.empty()) {
        return false;
    }
    auto root_it = clean_root.begin();
    auto cand_it = clean_candidate.begin();
    for (; root_it != clean_root.end(); ++root_it, ++cand_it) {
        if (cand_it == clean_candidate.end() || *root_it != *cand_it) {
            return false;
        }
    }
    return cand_it != clean_candidate.end();
}

[[nodiscard]] std::optional<std::filesystem::path>
enclosing_root(const std::filesystem::path& path, const std::vector<std::string>& roots) {
    std::optional<std::filesystem::path> best;
    for (const auto& raw_root : roots) {
        const auto root = normalized_path(std::filesystem::path{raw_root});
        if (is_strictly_inside(path, root)) {
            if (!best || root.native().size() > best->native().size()) {
                best = root;
            }
        }
    }
    return best;
}

[[nodiscard]] std::optional<std::vector<std::uint8_t>>
read_file_bytes(const std::filesystem::path& path,
                const std::size_t max_bytes = maximum_artist_image_bytes) {
    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    if (error || size == 0U || size > max_bytes) {
        return std::nullopt;
    }
    std::ifstream input{path, std::ios::binary};
    if (!input) {
        return std::nullopt;
    }
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (input.gcount() != static_cast<std::streamsize>(bytes.size())) {
        return std::nullopt;
    }
    return bytes;
}

[[nodiscard]] bool write_atomic_file(const std::filesystem::path& target,
                                     const std::span<const std::uint8_t> bytes,
                                     const bool refuse_overwrite) {
    std::error_code error;
    std::filesystem::create_directories(target.parent_path(), error);
    if (error) {
        return false;
    }
    if (refuse_overwrite && std::filesystem::exists(target, error)) {
        return false;
    }
    const auto seq = temp_counter.fetch_add(1U, std::memory_order_relaxed);
    auto partial = target;
    partial += "." + std::to_string(::getpid()) + "." + std::to_string(seq) + ".partial";
    {
        std::ofstream output{partial, std::ios::binary | std::ios::trunc};
        if (!output) {
            return false;
        }
        output.write(reinterpret_cast<const char*>(bytes.data()),
                     static_cast<std::streamsize>(bytes.size()));
        output.flush();
        if (!output.good()) {
            output.close();
            std::filesystem::remove(partial, error);
            return false;
        }
    }
    if (refuse_overwrite) {
        // Atomic link fails with EEXIST if another writer beat us; fall back
        // to rename only on filesystems without hard links (e.g. SMB/FAT).
        if (::link(partial.c_str(), target.c_str()) == 0) {
            std::filesystem::remove(partial, error);
            return true;
        }
        const int err = errno;
        if (err == EEXIST) {
            std::filesystem::remove(partial, error);
            return false;
        }
        if (err != EPERM && err != EOPNOTSUPP && err != EXDEV && err != ENOSYS) {
            std::filesystem::remove(partial, error);
            return false;
        }
        if (std::filesystem::exists(target, error)) {
            std::filesystem::remove(partial, error);
            return false;
        }
    }
    std::filesystem::rename(partial, target, error);
    if (error) {
        std::filesystem::remove(partial, error);
        return false;
    }
    return true;
}

[[nodiscard]] std::string extract_discogs_artist_id(const Json& relations) {
    if (!relations.is_array()) {
        return {};
    }
    for (const auto& relation : relations) {
        if (!relation.is_object()) {
            continue;
        }
        const auto url_obj = relation.find("url");
        if (url_obj == relation.end() || !url_obj->is_object()) {
            continue;
        }
        const auto resource = url_obj->value("resource", std::string{});
        const auto pos = resource.find("discogs.com/");
        if (pos == std::string::npos) {
            continue;
        }
        std::string_view tail{resource};
        tail.remove_prefix(pos + std::string_view{"discogs.com/"}.size());
        // Optional two-letter locale prefix such as "de/" or "en/".
        if (tail.size() >= 3 && std::isalpha(static_cast<unsigned char>(tail[0])) != 0 &&
            std::isalpha(static_cast<unsigned char>(tail[1])) != 0 && tail[2] == '/') {
            tail.remove_prefix(3);
        }
        if (!tail.starts_with("artist/")) {
            continue;
        }
        tail.remove_prefix(std::string_view{"artist/"}.size());
        std::size_t digits = 0;
        while (digits < tail.size() &&
               std::isdigit(static_cast<unsigned char>(tail[digits])) != 0) {
            ++digits;
        }
        if (digits > 0) {
            return std::string{tail.substr(0, digits)};
        }
    }
    return {};
}

[[nodiscard]] std::string extract_wikidata_id(const Json& relations) {
    if (!relations.is_array()) {
        return {};
    }
    for (const auto& relation : relations) {
        if (!relation.is_object() || relation.value("type", std::string{}) != "wikidata") {
            continue;
        }
        const auto url_obj = relation.find("url");
        if (url_obj == relation.end() || !url_obj->is_object()) {
            continue;
        }
        auto resource = url_obj->value("resource", std::string{});
        while (!resource.empty() && resource.back() == '/') {
            resource.pop_back();
        }
        const auto slash = resource.rfind('/');
        if (slash != std::string::npos && slash + 1 < resource.size()) {
            return resource.substr(slash + 1);
        }
    }
    return {};
}

[[nodiscard]] std::string strip_discogs_disambiguator(std::string_view title) {
    // Strip trailing " (N)" Discogs artist disambiguator.
    if (title.size() >= 4 && title.back() == ')') {
        auto pos = title.size() - 2;
        std::size_t digits = 0;
        while (pos > 0 && std::isdigit(static_cast<unsigned char>(title[pos])) != 0) {
            --pos;
            ++digits;
        }
        if (digits > 0 && pos >= 1 && title[pos] == '(' && title[pos - 1] == ' ') {
            return std::string{title.substr(0, pos - 1)};
        }
    }
    return std::string{title};
}

} // namespace

core::Result<std::vector<std::uint8_t>> read_picked_artist_image(const std::string& raw_path) {
    auto bytes = read_file_bytes(raw_path);
    if (!bytes) {
        return core::fail(core::ErrorCode::io, "Choose a readable image up to 16 MiB.");
    }
    return std::move(*bytes);
}

std::string artist_image_location_name(const ArtistImageLocation location) {
    switch (location) {
    case ArtistImageLocation::artist_folder:
        return "artist-folder";
    case ArtistImageLocation::library_hidden:
        return "library-hidden";
    }
    return "artist-folder";
}

std::optional<ArtistImageLocation> parse_artist_image_location(const std::string_view value) {
    if (value == "artist-folder") {
        return ArtistImageLocation::artist_folder;
    }
    if (value == "library-hidden") {
        return ArtistImageLocation::library_hidden;
    }
    return std::nullopt;
}

std::optional<DetectedImageFormat> detect_image_format(const std::span<const std::uint8_t> bytes) {
    if (bytes.size() >= 3 && bytes[0] == 0xFF && bytes[1] == 0xD8 && bytes[2] == 0xFF) {
        return DetectedImageFormat{.extension = ".jpg", .mime = "image/jpeg"};
    }
    if (bytes.size() >= 8 && bytes[0] == 0x89 && bytes[1] == 0x50 && bytes[2] == 0x4E &&
        bytes[3] == 0x47 && bytes[4] == 0x0D && bytes[5] == 0x0A && bytes[6] == 0x1A &&
        bytes[7] == 0x0A) {
        return DetectedImageFormat{.extension = ".png", .mime = "image/png"};
    }
    if (bytes.size() >= 12 && bytes[0] == 'R' && bytes[1] == 'I' && bytes[2] == 'F' &&
        bytes[3] == 'F' && bytes[8] == 'W' && bytes[9] == 'E' && bytes[10] == 'B' &&
        bytes[11] == 'P') {
        return DetectedImageFormat{.extension = ".webp", .mime = "image/webp"};
    }
    if (bytes.size() >= 6 && bytes[0] == 'G' && bytes[1] == 'I' && bytes[2] == 'F' &&
        bytes[3] == '8' && (bytes[4] == '7' || bytes[4] == '9') && bytes[5] == 'a') {
        return DetectedImageFormat{.extension = ".gif", .mime = "image/gif"};
    }
    return std::nullopt;
}

bool is_musicbrainz_uuid(const std::string_view value) {
    if (value.size() != 36U) {
        return false;
    }
    for (std::size_t i = 0; i < value.size(); ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (value[i] != '-') {
                return false;
            }
        } else if (std::isxdigit(static_cast<unsigned char>(value[i])) == 0) {
            return false;
        }
    }
    return true;
}

std::string folded_artist_name(const std::string_view name) {
    std::string out;
    out.reserve(name.size());
    bool space = false;
    for (const char raw : name) {
        const auto ch = static_cast<unsigned char>(raw);
        if (std::isspace(ch) != 0) {
            if (!out.empty()) {
                space = true;
            }
            continue;
        }
        if (space) {
            out.push_back(' ');
            space = false;
        }
        out.push_back(static_cast<char>(std::tolower(ch)));
    }
    return out;
}

std::string artist_image_key(const std::string_view mbid, const std::string_view artist) {
    if (is_musicbrainz_uuid(mbid)) {
        return ascii_lower(mbid);
    }
    return "name-" + sha256_hex(folded_artist_name(artist)).substr(0, 24);
}

namespace {

[[nodiscard]] std::string sanitize_artist_filename(const std::string_view name) {
    std::string out;
    out.reserve(name.size());
    bool pending_space = false;
    for (const char raw : name) {
        const auto ch = static_cast<unsigned char>(raw);
        if (std::isspace(ch) != 0) {
            if (!out.empty()) {
                pending_space = true;
            }
            continue;
        }
        if (pending_space) {
            out.push_back(' ');
            pending_space = false;
        }
        const bool unsafe = ch < 0x20 || ch == 0x7F || raw == '/' || raw == '\\' || raw == ':' ||
                            raw == '*' || raw == '?' || raw == '"' || raw == '<' || raw == '>' ||
                            raw == '|';
        out.push_back(unsafe ? '_' : raw);
    }
    constexpr std::size_t max_name_bytes = 120U;
    if (out.size() > max_name_bytes) {
        std::size_t cut = max_name_bytes;
        // Do not slice in the middle of a multi-byte UTF-8 sequence.
        while (cut > 0U && (static_cast<unsigned char>(out[cut]) & 0xC0U) == 0x80U) {
            --cut;
        }
        out.resize(cut);
    }
    auto trim_edge = [](const char c) { return c == ' ' || c == '.'; };
    while (!out.empty() && trim_edge(out.front())) {
        out.erase(out.begin());
    }
    while (!out.empty() && trim_edge(out.back())) {
        out.pop_back();
    }
    if (out == "." || out == "..") {
        return {};
    }
    return out;
}

} // namespace

std::string hidden_artist_filename_stem(const std::string_view artist,
                                        const std::string_view mbid) {
    const auto safe = sanitize_artist_filename(artist);
    const bool has_mbid = is_musicbrainz_uuid(mbid);
    if (!safe.empty() && has_mbid) {
        return safe + " (" + ascii_lower(mbid.substr(0, 8)) + ")";
    }
    if (!safe.empty()) {
        return safe;
    }
    if (has_mbid) {
        return ascii_lower(mbid);
    }
    return artist_image_key(mbid, artist);
}

std::optional<std::filesystem::path>
find_artist_folder(const std::vector<std::string>& track_paths,
                   const std::vector<std::string>& library_roots,
                   const std::function<bool(const std::filesystem::path&)>& has_other_artists) {
    if (track_paths.empty() || library_roots.empty()) {
        return std::nullopt;
    }
    std::optional<std::filesystem::path> shared_candidate;
    for (const auto& raw : track_paths) {
        const auto track = normalized_path(std::filesystem::path{raw});
        const auto root = enclosing_root(track, library_roots);
        if (!root) {
            return std::nullopt;
        }
        auto album_dir = track.parent_path();
        if (is_disc_subfolder_name(album_dir.filename().string()) &&
            is_strictly_inside(album_dir.parent_path(), *root)) {
            album_dir = album_dir.parent_path();
        }
        const auto candidate = album_dir.parent_path();
        if (!is_strictly_inside(candidate, *root)) {
            return std::nullopt;
        }
        if (!shared_candidate) {
            shared_candidate = candidate;
        } else if (*shared_candidate != candidate) {
            return std::nullopt;
        }
    }
    if (!shared_candidate) {
        return std::nullopt;
    }
    if (has_other_artists && has_other_artists(*shared_candidate)) {
        return std::nullopt;
    }
    return shared_candidate;
}

ArtistImages::ArtistImages(const std::filesystem::path& state_directory,
                           MetadataServices& metadata_services, LocalCatalogue& catalogue,
                           Workspace& workspace, HttpGetter getter, EventSink events)
    : cache_dir_(state_directory / "artist-images"), metadata_services_(metadata_services),
      catalogue_(catalogue), workspace_(workspace), getter_(std::move(getter)),
      events_(std::move(events)) {
    if (auto stored = workspace_.load_engine_state(store_state_key); stored && *stored) {
        store_in_library_ = **stored == "1";
    }
    if (auto stored = workspace_.load_engine_state(location_state_key); stored && *stored) {
        if (const auto parsed = parse_artist_image_location(**stored)) {
            location_ = *parsed;
        }
    }
}

ArtistImages::~ArtistImages() {
    {
        const std::lock_guard guard{fetch_mutex_};
        fetch_cancellation_.request_cancellation();
    }
    if (fetcher_.joinable()) {
        fetcher_.join();
    }
}

bool ArtistImages::store_in_library() const {
    const std::lock_guard guard{settings_mutex_};
    return store_in_library_;
}

ArtistImageLocation ArtistImages::storage_location() const {
    const std::lock_guard guard{settings_mutex_};
    return location_;
}

core::Result<void> ArtistImages::set_store_in_library(const bool store) {
    if (auto saved = workspace_.save_engine_state(store_state_key, store ? "1" : "0", now_ms());
        !saved) {
        return std::unexpected(std::move(saved.error()));
    }
    const std::lock_guard guard{settings_mutex_};
    store_in_library_ = store;
    return {};
}

core::Result<void> ArtistImages::set_storage_location(const ArtistImageLocation location) {
    if (auto saved = workspace_.save_engine_state(location_state_key,
                                                  artist_image_location_name(location), now_ms());
        !saved) {
        return std::unexpected(std::move(saved.error()));
    }
    const std::lock_guard guard{settings_mutex_};
    location_ = location;
    return {};
}

ArtistImages::ResolvedIdentity
ArtistImages::resolve_identity(const ArtistImageRequest& request,
                               const core::CancellationToken& cancellation) {
    ResolvedIdentity id;
    id.artist = request.artist;
    if (is_musicbrainz_uuid(request.mbid)) {
        id.mbid = ascii_lower(request.mbid);
    }

    if (auto roots = catalogue_.roots()) {
        id.library_roots.reserve(roots->size());
        for (const auto& root : *roots) {
            id.library_roots.push_back(root.raw_path);
        }
    }

    if (!request.raw_path.empty()) {
        id.music_root = enclosing_root(std::filesystem::path{request.raw_path}, id.library_roots);
        if (auto tracks = catalogue_.read_tracks({request.raw_path}, cancellation);
            tracks && !tracks->empty()) {
            const auto& facts = tracks->front().facts;
            const auto album_artist = first_field(facts, "albumartist");
            if (id.artist.empty()) {
                id.artist = !album_artist.empty() ? album_artist : first_field(facts, "artist");
                if (id.artist.empty()) {
                    id.artist = facts.artist;
                }
            }
            if (id.mbid.empty()) {
                const auto candidate = !album_artist.empty()
                                           ? first_field(facts, "musicbrainzalbumartistid")
                                           : first_field(facts, "musicbrainzartistid");
                if (is_musicbrainz_uuid(candidate)) {
                    id.mbid = ascii_lower(candidate);
                }
            }
        }
    }

    // Find this artist's library tracks to locate an unambiguous artist folder
    // (and a music root when requested by artist name or MBID alone).
    if (!id.artist.empty() || !id.mbid.empty()) {
        std::string query_expr;
        if (!id.artist.empty()) {
            query_expr = "albumartist IS " + tkq_quoted(id.artist) +
                         " OR (albumartist MISSING AND artist IS " + tkq_quoted(id.artist) + ")";
        }
        if (!id.mbid.empty()) {
            if (!query_expr.empty()) {
                query_expr += " OR ";
            }
            query_expr += "musicbrainzalbumartistid IS " + tkq_quoted(id.mbid);
        }
        if (auto compiled = query::compile_tkq(query_expr)) {
            if (auto paths = catalogue_.filter_paths(*compiled, cancellation)) {
                id.artist_tracks = std::move(*paths);
            }
        }
    }

    if (!id.music_root && !id.artist_tracks.empty()) {
        id.music_root =
            enclosing_root(std::filesystem::path{id.artist_tracks.front()}, id.library_roots);
    }

    // When queried by artist name alone (e.g. from the library tree or CLI),
    // pick up an already-indexed MusicBrainz artist ID so fanart.tv can be
    // queried directly without a MusicBrainz text search.
    if (id.mbid.empty() && !id.artist_tracks.empty()) {
        if (auto tracks = catalogue_.cached_tracks({id.artist_tracks.front()}, cancellation);
            tracks && !tracks->empty()) {
            const auto& facts = tracks->front().facts;
            const auto album_artist = first_field(facts, "albumartist");
            const auto candidate = !album_artist.empty()
                                       ? first_field(facts, "musicbrainzalbumartistid")
                                       : first_field(facts, "musicbrainzartistid");
            if (is_musicbrainz_uuid(candidate)) {
                id.mbid = ascii_lower(candidate);
            }
        }
    }

    if (!id.artist_tracks.empty() && !id.library_roots.empty()) {
        const std::unordered_set<std::string> owned{id.artist_tracks.begin(),
                                                    id.artist_tracks.end()};
        id.artist_folder = find_artist_folder(
            id.artist_tracks, id.library_roots,
            [this, &owned](const std::filesystem::path& candidate) -> bool {
                // Any indexed track under `candidate` not belonging to this
                // artist means `candidate` is shared (e.g. Various Artists or
                // a genre folder).
                const auto limit = owned.size() + 1U;
                auto page = catalogue_.inventory(candidate.string(), {}, limit);
                if (!page) {
                    return true;
                }
                if (page->more) {
                    return true;
                }
                return std::ranges::any_of(page->entries, [&owned](const auto& item) {
                    return !owned.contains(item.raw_path);
                });
            });
    }

    return id;
}

std::optional<ArtistImageResult>
ArtistImages::read_artist_folder_image(const std::filesystem::path& folder) const {
    std::error_code error;
    if (!std::filesystem::is_directory(folder, error)) {
        return std::nullopt;
    }
    // Check common lowercase names directly first, then scan case-insensitively.
    for (const auto ext : image_extensions) {
        const auto candidate = folder / ("artist" + std::string{ext});
        if (std::filesystem::is_regular_file(candidate, error)) {
            if (auto bytes = read_file_bytes(candidate)) {
                if (const auto fmt = detect_image_format(*bytes)) {
                    return ArtistImageResult{
                        .bytes = std::move(*bytes), .source = "local", .mime = fmt->mime};
                }
            }
        }
    }
    for (const auto& entry : std::filesystem::directory_iterator(folder, error)) {
        if (!entry.is_regular_file(error)) {
            continue;
        }
        const auto filename = entry.path().filename().string();
        const auto dot = filename.rfind('.');
        if (dot == std::string::npos) {
            continue;
        }
        const auto stem = ascii_lower(std::string_view{filename}.substr(0, dot));
        const auto ext = ascii_lower(std::string_view{filename}.substr(dot));
        if (stem == "artist" &&
            std::ranges::find(image_extensions, ext) != image_extensions.end()) {
            if (auto bytes = read_file_bytes(entry.path())) {
                if (const auto fmt = detect_image_format(*bytes)) {
                    return ArtistImageResult{
                        .bytes = std::move(*bytes), .source = "local", .mime = fmt->mime};
                }
            }
        }
    }
    return std::nullopt;
}

std::optional<ArtistImageResult>
ArtistImages::read_hidden_library_image(const std::filesystem::path& music_root,
                                        const std::string& artist, const std::string& mbid) const {
    const auto dir = music_root / ".melody" / "artists";
    std::error_code error;
    if (!std::filesystem::is_directory(dir, error)) {
        return std::nullopt;
    }
    const auto primary_stem = hidden_artist_filename_stem(artist, mbid);
    for (const auto ext : image_extensions) {
        const auto candidate = dir / (primary_stem + std::string{ext});
        if (std::filesystem::is_regular_file(candidate, error)) {
            if (auto bytes = read_file_bytes(candidate)) {
                if (const auto fmt = detect_image_format(*bytes)) {
                    return ArtistImageResult{
                        .bytes = std::move(*bytes), .source = "library", .mime = fmt->mime};
                }
            }
        }
    }

    // Fallback scan (case-insensitive):
    // 1. `<Artist> (<8-char mbid>).*` (or any `... (<8-char mbid>).*` when only MBID is known)
    // 2. `<full mbid>.*`
    // 3. `<Artist>.*` (hand-placed override without MBID)
    const auto safe = sanitize_artist_filename(artist);
    const auto safe_lower = ascii_lower(safe);
    const bool has_mbid = is_musicbrainz_uuid(mbid);
    const auto full_mbid = has_mbid ? ascii_lower(mbid) : std::string{};
    const auto mbid_suffix = has_mbid ? (" (" + full_mbid.substr(0, 8) + ")") : std::string{};
    const auto disambiguated_lower =
        (!safe_lower.empty() && has_mbid) ? (safe_lower + mbid_suffix) : std::string{};

    std::array<std::optional<std::filesystem::path>, 3> ranked;
    for (const auto& entry : std::filesystem::directory_iterator(dir, error)) {
        if (!entry.is_regular_file(error)) {
            continue;
        }
        const auto filename = entry.path().filename().string();
        const auto dot = filename.rfind('.');
        if (dot == std::string::npos) {
            continue;
        }
        const auto ext = ascii_lower(std::string_view{filename}.substr(dot));
        if (std::ranges::find(image_extensions, ext) == image_extensions.end()) {
            continue;
        }
        const auto stem_lower = ascii_lower(std::string_view{filename}.substr(0, dot));
        if (!disambiguated_lower.empty() && stem_lower == disambiguated_lower) {
            ranked[0] = entry.path();
            break;
        }
        if (safe_lower.empty() && !mbid_suffix.empty() && stem_lower.ends_with(mbid_suffix)) {
            if (!ranked[0]) {
                ranked[0] = entry.path();
            }
        } else if (!full_mbid.empty() && stem_lower == full_mbid) {
            if (!ranked[1]) {
                ranked[1] = entry.path();
            }
        } else if (!safe_lower.empty() && stem_lower == safe_lower) {
            if (!ranked[2]) {
                ranked[2] = entry.path();
            }
        }
    }
    for (const auto& match : ranked) {
        if (!match) {
            continue;
        }
        if (auto bytes = read_file_bytes(*match)) {
            if (const auto fmt = detect_image_format(*bytes)) {
                return ArtistImageResult{
                    .bytes = std::move(*bytes), .source = "library", .mime = fmt->mime};
            }
        }
    }
    return std::nullopt;
}

std::optional<ArtistImageResult> ArtistImages::read_cache(const std::string& cache_key,
                                                          bool& negative_hit) const {
    negative_hit = false;
    const auto meta_path = cache_dir_ / (cache_key + ".json");
    auto meta_bytes = read_file_bytes(meta_path, 64U * 1024U);
    if (!meta_bytes) {
        return std::nullopt;
    }
    const auto meta = Json::parse(
        std::string_view{reinterpret_cast<const char*>(meta_bytes->data()), meta_bytes->size()},
        nullptr, false);
    if (!meta.is_object()) {
        return std::nullopt;
    }
    const auto fetched_at = meta.value("fetched_at", std::int64_t{0});
    const auto failed = meta.value("failed", false);
    const auto age = now_seconds() - fetched_at;
    if (age < 0 || age >= (failed ? retry_ttl_seconds : cache_ttl_seconds)) {
        return std::nullopt;
    }
    const auto file = meta.value("file", std::string{});
    if (file.empty()) {
        negative_hit = true;
        return std::nullopt;
    }
    auto image_bytes = read_file_bytes(cache_dir_ / file);
    if (!image_bytes) {
        return std::nullopt;
    }
    const auto fmt = detect_image_format(*image_bytes);
    if (!fmt) {
        return std::nullopt;
    }
    return ArtistImageResult{
        .bytes = std::move(*image_bytes), .source = "cache", .mime = fmt->mime};
}

void ArtistImages::write_cache(const std::string& cache_key,
                               const std::span<const std::uint8_t> bytes,
                               const std::string& extension, const std::string& source,
                               const bool failed) const {
    std::string image_filename;
    if (!bytes.empty() && !extension.empty()) {
        image_filename = cache_key + extension;
        if (!write_atomic_file(cache_dir_ / image_filename, bytes, false)) {
            return;
        }
    }
    Json meta{{"fetched_at", now_seconds()},
              {"source", source},
              {"file", image_filename},
              {"failed", failed}};
    const auto dumped = meta.dump();
    static_cast<void>(
        write_atomic_file(cache_dir_ / (cache_key + ".json"),
                          std::span<const std::uint8_t>{
                              reinterpret_cast<const std::uint8_t*>(dumped.data()), dumped.size()},
                          false));
    prune_cache();
}

void ArtistImages::maybe_store_in_library(const ResolvedIdentity& identity,
                                          const std::span<const std::uint8_t> bytes,
                                          const std::string& extension) const {
    if (!store_in_library() || bytes.empty() || extension.empty()) {
        return;
    }
    const auto location = storage_location();
    if (location == ArtistImageLocation::artist_folder && identity.artist_folder) {
        // Never overwrite an existing artist.* file.
        if (read_artist_folder_image(*identity.artist_folder)) {
            return;
        }
        if (write_atomic_file(*identity.artist_folder / ("artist" + extension), bytes, true)) {
            return;
        }
        // Fall through to hidden library folder if artist folder was unwritable.
    }
    if (identity.music_root) {
        if (read_hidden_library_image(*identity.music_root, identity.artist, identity.mbid)) {
            return;
        }
        const auto stem = hidden_artist_filename_stem(identity.artist, identity.mbid);
        const auto target = *identity.music_root / ".melody" / "artists" / (stem + extension);
        static_cast<void>(write_atomic_file(target, bytes, true));
    }
}

void ArtistImages::prune_cache() const {
    std::error_code error;
    if (!std::filesystem::is_directory(cache_dir_, error)) {
        return;
    }
    struct Entry {
        std::filesystem::path path;
        std::filesystem::file_time_type mtime;
    };
    std::vector<Entry> metas;
    const auto now = std::filesystem::file_time_type::clock::now();
    for (const auto& entry : std::filesystem::directory_iterator(cache_dir_, error)) {
        if (!entry.is_regular_file(error) || entry.path().extension() != ".json") {
            continue;
        }
        const auto mtime = entry.last_write_time(error);
        if (error) {
            continue;
        }
        const auto age = std::chrono::duration_cast<std::chrono::seconds>(now - mtime).count();
        if (age > prune_age_seconds) {
            const auto stem = entry.path().stem().string();
            std::filesystem::remove(entry.path(), error);
            for (const auto ext : image_extensions) {
                std::filesystem::remove(cache_dir_ / (stem + std::string{ext}), error);
            }
            continue;
        }
        metas.push_back({entry.path(), mtime});
    }
    if (metas.size() <= max_cache_images) {
        return;
    }
    std::ranges::sort(metas, [](const Entry& a, const Entry& b) { return a.mtime < b.mtime; });
    const auto to_drop = metas.size() - max_cache_images;
    for (std::size_t i = 0; i < to_drop; ++i) {
        const auto stem = metas[i].path.stem().string();
        std::filesystem::remove(metas[i].path, error);
        for (const auto ext : image_extensions) {
            std::filesystem::remove(cache_dir_ / (stem + std::string{ext}), error);
        }
    }
}

core::Result<ArtistImages::HttpResponse>
ArtistImages::http_get(const std::string& url, const std::string& authorization,
                       const core::CancellationToken& cancellation) {
    if (getter_) {
        return getter_(url, authorization, cancellation);
    }
    // Route MusicBrainz and Discogs API calls through MetadataServices::fetch
    // so they share its rate pacing, retries, and SQLite response cache.
    if (url.starts_with("https://musicbrainz.org/ws/2/") || musicbrainz::is_discogs_api(url)) {
        auto fetched = metadata_services_.fetch(url, cancellation);
        if (!fetched) {
            if (fetched.error().code == core::ErrorCode::not_found) {
                return HttpResponse{.status = 404, .body = {}};
            }
            return std::unexpected(std::move(fetched.error()));
        }
        return HttpResponse{.status = 200, .body = std::move(*fetched)};
    }
    auto answer =
        MetadataServices::https_get(url, cancellation, authorization, maximum_artist_image_bytes);
    if (!answer) {
        return std::unexpected(std::move(answer.error()));
    }
    return HttpResponse{.status = answer->status, .body = std::move(answer->body)};
}

std::optional<std::string> ArtistImages::search_musicbrainz_artist_id(
    const std::string& artist, const core::CancellationToken& cancellation, bool& failed) {
    if (artist.empty()) {
        return std::nullopt;
    }
    const auto url = "https://musicbrainz.org/ws/2/artist/?fmt=json&limit=3&query=" +
                     url_encode("artist:" + mb_quoted(artist));
    auto answer = http_get(url, {}, cancellation);
    if (!answer) {
        if (answer.error().code != core::ErrorCode::not_found) {
            failed = true;
        }
        return std::nullopt;
    }
    if (answer->status == 404) {
        return std::nullopt;
    }
    if (answer->status < 200 || answer->status >= 300) {
        failed = true;
        return std::nullopt;
    }
    const auto parsed = Json::parse(answer->body, nullptr, false);
    if (!parsed.is_object() || !parsed.contains("artists") || !parsed["artists"].is_array()) {
        return std::nullopt;
    }
    const auto target = folded_artist_name(artist);
    for (const auto& candidate : parsed["artists"]) {
        if (!candidate.is_object()) {
            continue;
        }
        if (candidate.value("score", 0) < 95) {
            continue;
        }
        const auto name = candidate.value("name", std::string{});
        const auto mbid = candidate.value("id", std::string{});
        if (folded_artist_name(name) == target && is_musicbrainz_uuid(mbid)) {
            return ascii_lower(mbid);
        }
    }
    return std::nullopt;
}

std::optional<std::string>
ArtistImages::fanart_photo_url(const std::string& mbid, const std::string& fanart_key,
                               const core::CancellationToken& cancellation, bool& failed) {
    if (mbid.empty() || fanart_key.empty()) {
        return std::nullopt;
    }
    const auto url = "https://webservice.fanart.tv/v3/music/" + url_encode(mbid) +
                     "?api_key=" + url_encode(fanart_key);
    auto answer = http_get(url, {}, cancellation);
    if (!answer) {
        failed = true;
        return std::nullopt;
    }
    if (answer->status == 404) {
        return std::nullopt;
    }
    if (answer->status < 200 || answer->status >= 300) {
        failed = true;
        return std::nullopt;
    }
    const auto parsed = Json::parse(answer->body, nullptr, false);
    if (!parsed.is_object() || !parsed.contains("artistthumb") ||
        !parsed["artistthumb"].is_array()) {
        return std::nullopt;
    }
    std::string best_url;
    long best_likes = -1;
    for (const auto& item : parsed["artistthumb"]) {
        if (!item.is_object()) {
            continue;
        }
        const auto thumb_url = item.value("url", std::string{});
        if (!thumb_url.starts_with("https://")) {
            continue;
        }
        long likes = 0;
        if (const auto found = item.find("likes"); found != item.end()) {
            if (found->is_number_integer()) {
                likes = found->get<long>();
            } else if (found->is_string()) {
                try {
                    likes = std::stol(found->get<std::string>());
                } catch (...) {
                    likes = 0;
                }
            }
        }
        if (best_url.empty() || likes > best_likes) {
            best_likes = likes;
            best_url = thumb_url;
        }
    }
    if (best_url.empty()) {
        return std::nullopt;
    }
    return best_url;
}

std::optional<std::string>
ArtistImages::discogs_photo_url(const std::string& discogs_artist_id,
                                const std::string& artist_name, const std::string& discogs_token,
                                const core::CancellationToken& cancellation, bool& failed) {
    if (discogs_token.empty()) {
        return std::nullopt;
    }
    const auto auth = "Discogs token=" + discogs_token;
    std::string id = discogs_artist_id;
    if (id.empty() && !artist_name.empty()) {
        const auto search_url =
            "https://api.discogs.com/database/search?type=artist&per_page=5&q=" +
            url_encode(artist_name);
        auto search = http_get(search_url, auth, cancellation);
        if (!search) {
            failed = true;
            return std::nullopt;
        }
        if (search->status >= 200 && search->status < 300) {
            const auto parsed = Json::parse(search->body, nullptr, false);
            const auto target = folded_artist_name(artist_name);
            if (parsed.is_object() && parsed.contains("results") && parsed["results"].is_array()) {
                for (const auto& result : parsed["results"]) {
                    if (!result.is_object()) {
                        continue;
                    }
                    const auto title =
                        strip_discogs_disambiguator(result.value("title", std::string{}));
                    if (folded_artist_name(title) == target && result.contains("id") &&
                        result["id"].is_number_integer()) {
                        id = std::to_string(result["id"].get<std::int64_t>());
                        break;
                    }
                }
            }
        } else if (search->status != 404) {
            failed = true;
            return std::nullopt;
        }
    }
    if (id.empty()) {
        return std::nullopt;
    }
    auto answer = http_get("https://api.discogs.com/artists/" + id, auth, cancellation);
    if (!answer) {
        failed = true;
        return std::nullopt;
    }
    if (answer->status == 404) {
        return std::nullopt;
    }
    if (answer->status < 200 || answer->status >= 300) {
        failed = true;
        return std::nullopt;
    }
    const auto parsed = Json::parse(answer->body, nullptr, false);
    if (!parsed.is_object() || !parsed.contains("images") || !parsed["images"].is_array()) {
        return std::nullopt;
    }
    std::string fallback_url;
    for (const auto& img : parsed["images"]) {
        if (!img.is_object()) {
            continue;
        }
        const auto uri = img.value("uri", std::string{});
        if (!uri.starts_with("https://")) {
            continue;
        }
        if (img.value("type", std::string{}) == "primary") {
            return uri;
        }
        if (fallback_url.empty()) {
            fallback_url = uri;
        }
    }
    if (fallback_url.empty()) {
        return std::nullopt;
    }
    return fallback_url;
}

std::optional<std::string>
ArtistImages::wikipedia_photo_url(const std::string& wikidata_id,
                                  const core::CancellationToken& cancellation, bool& failed) {
    if (wikidata_id.empty()) {
        return std::nullopt;
    }
    const auto wd_url =
        "https://www.wikidata.org/wiki/Special:EntityData/" + url_encode(wikidata_id) + ".json";
    auto wd = http_get(wd_url, {}, cancellation);
    if (!wd) {
        failed = true;
        return std::nullopt;
    }
    if (wd->status == 404) {
        return std::nullopt;
    }
    if (wd->status < 200 || wd->status >= 300) {
        failed = true;
        return std::nullopt;
    }
    const auto parsed = Json::parse(wd->body, nullptr, false);
    if (!parsed.is_object() || !parsed.contains("entities") || !parsed["entities"].is_object()) {
        return std::nullopt;
    }
    const auto entity = parsed["entities"].find(wikidata_id);
    if (entity == parsed["entities"].end() || !entity->is_object()) {
        return std::nullopt;
    }
    const auto sitelinks = entity->find("sitelinks");
    if (sitelinks == entity->end() || !sitelinks->is_object()) {
        return std::nullopt;
    }
    const auto enwiki = sitelinks->find("enwiki");
    if (enwiki == sitelinks->end() || !enwiki->is_object()) {
        return std::nullopt;
    }
    auto title = enwiki->value("title", std::string{});
    if (title.empty()) {
        return std::nullopt;
    }
    std::ranges::replace(title, ' ', '_');
    const auto summary_url =
        "https://en.wikipedia.org/api/rest_v1/page/summary/" + url_encode(title);
    auto summary = http_get(summary_url, {}, cancellation);
    if (!summary) {
        failed = true;
        return std::nullopt;
    }
    if (summary->status == 404) {
        return std::nullopt;
    }
    if (summary->status < 200 || summary->status >= 300) {
        failed = true;
        return std::nullopt;
    }
    const auto summary_json = Json::parse(summary->body, nullptr, false);
    if (!summary_json.is_object()) {
        return std::nullopt;
    }
    if (const auto thumb = summary_json.find("thumbnail");
        thumb != summary_json.end() && thumb->is_object()) {
        const auto src = thumb->value("source", std::string{});
        if (src.starts_with("https://")) {
            return src;
        }
    }
    return std::nullopt;
}

std::string ArtistImages::current_sources_flag() const {
    const auto fanart_key = metadata_services_.fanart_key();
    const auto discogs_token = metadata_services_.discogs_token();
    std::string sources_flag;
    if (!fanart_key.empty()) {
        sources_flag.push_back('f');
    }
    if (!discogs_token.empty()) {
        sources_flag.push_back('d');
    }
    if (sources_flag.empty()) {
        sources_flag = "w";
    }
    return sources_flag;
}

std::filesystem::path ArtistImages::custom_path(const std::string& artist) const {
    // Match the library's artist rows by name. About can discover an MBID
    // online that the library and other clients have never seen.
    return cache_dir_.parent_path() / "custom-artist-images" /
           (artist_image_key({}, artist) + ".jpg");
}

core::Result<void> ArtistImages::set_image(const std::string& artist,
                                           const std::optional<std::span<const std::uint8_t>> image,
                                           const core::CancellationToken& cancellation) {
    if (folded_artist_name(artist).empty()) {
        return core::fail(core::ErrorCode::invalid_argument, "artist is required");
    }
    const auto target = custom_path(artist);
    if (cancellation.is_cancellation_requested()) {
        return core::fail(core::ErrorCode::cancelled, "Artist image change cancelled");
    }
    if (image) {
        if (image->empty() || image->size() > maximum_artist_image_bytes) {
            return core::fail(core::ErrorCode::invalid_argument, "Choose an image up to 16 MiB.");
        }
        // Decode before replacing the previous choice, even for an existing JPEG.
        auto fitted = formats::fit_cover_for_writing(*image, 2048);
        if (!fitted) {
            return core::fail(core::ErrorCode::unsupported, "Could not read the artist image.");
        }
        if (cancellation.is_cancellation_requested()) {
            return core::fail(core::ErrorCode::cancelled, "Artist image change cancelled");
        }
        const std::span<const std::uint8_t> bytes = *fitted ? (*fitted)->bytes : *image;
        if (!write_atomic_file(target, bytes, false)) {
            return core::fail(core::ErrorCode::io, "Could not save the artist image.");
        }
    } else {
        std::error_code error;
        std::filesystem::remove(target, error);
        if (error) {
            return core::fail(core::ErrorCode::io, "Could not remove the custom artist image.");
        }
    }
    notify_changed(artist);
    return {};
}

void ArtistImages::notify_changed(const std::string& artist) const {
    if (events_ && !artist.empty()) {
        events_(protocol::Event{.name = "artist_image.changed",
                                .data = Json{{"artist", protocol::displayable_text(artist)}}});
    }
}

core::Result<ArtistImageResult> ArtistImages::lookup(const ArtistImageRequest& request,
                                                     const core::CancellationToken& cancellation) {
    return lookup_impl(request, cancellation, /*allow_network=*/true, nullptr);
}

core::Result<ArtistImageResult>
ArtistImages::lookup_cached(const ArtistImageRequest& request,
                            const core::CancellationToken& cancellation) {
    return lookup_impl(request, cancellation, /*allow_network=*/false, nullptr);
}

core::Result<ArtistImageResult>
ArtistImages::lookup_impl(const ArtistImageRequest& request,
                          const core::CancellationToken& cancellation, const bool allow_network,
                          bool* const network_used) {
    if (network_used != nullptr) {
        *network_used = false;
    }
    if (cancellation.is_cancellation_requested()) {
        return core::fail(core::ErrorCode::cancelled, "lookup cancelled");
    }

    auto finalize = [&](ArtistImageResult result) -> core::Result<ArtistImageResult> {
        if (request.size > 0 && !result.bytes.empty()) {
            auto fitted = formats::fit_cover(result.bytes, request.size);
            if (!fitted) {
                return std::unexpected(std::move(fitted.error()));
            }
            result.bytes = std::move(*fitted);
            if (const auto fmt = detect_image_format(result.bytes)) {
                result.mime = fmt->mime;
            }
        }
        return result;
    };

    auto identity = resolve_identity(request, cancellation);
    if (identity.artist.empty() && identity.mbid.empty()) {
        return ArtistImageResult{};
    }

    if (!identity.artist.empty()) {
        if (auto bytes = read_file_bytes(custom_path(identity.artist))) {
            return finalize(ArtistImageResult{
                .bytes = std::move(*bytes), .source = "custom", .mime = "image/jpeg"});
        }
    }

    // 1. Local artist folder.
    if (identity.artist_folder) {
        if (auto local = read_artist_folder_image(*identity.artist_folder)) {
            return finalize(std::move(*local));
        }
    }

    const auto key_initial = artist_image_key(identity.mbid, identity.artist);

    // 2. Hidden library folder (`.melody/artists/`) next.
    if (identity.music_root) {
        if (auto hidden =
                read_hidden_library_image(*identity.music_root, identity.artist, identity.mbid)) {
            return finalize(std::move(*hidden));
        }
    }

    const auto fanart_key = metadata_services_.fanart_key();
    const auto discogs_token = metadata_services_.discogs_token();
    const auto sources_flag = current_sources_flag();
    const auto cache_key_for = [&sources_flag](const std::string& key) {
        return key + "-" + sources_flag;
    };

    // 3. Engine disk cache.
    if (!request.force) {
        bool negative_hit = false;
        if (auto cached = read_cache(cache_key_for(key_initial), negative_hit)) {
            if (const auto fmt = detect_image_format(cached->bytes)) {
                maybe_store_in_library(identity, cached->bytes, fmt->extension);
            }
            return finalize(std::move(*cached));
        }
        if (!allow_network) {
            // For local/cache-only browsing, also check the artist-name cache
            // key (in case the photo was cached before an MBID was known) and
            // older source-flag variants so adding an API key does not blank
            // out already-cached library avatars before a refresh.
            const std::array<std::string_view, 4> flags{"fd", "f", "d", "w"};
            std::vector<std::string> candidate_keys{key_initial};
            if (!identity.mbid.empty() && !identity.artist.empty()) {
                const auto name_key = artist_image_key({}, identity.artist);
                if (name_key != key_initial) {
                    candidate_keys.push_back(name_key);
                }
            }
            for (const auto& base : candidate_keys) {
                for (const auto flag : flags) {
                    const auto candidate = base + "-" + std::string{flag};
                    if (candidate == cache_key_for(key_initial)) {
                        continue;
                    }
                    bool ignored_negative = false;
                    if (auto cached = read_cache(candidate, ignored_negative)) {
                        return finalize(std::move(*cached));
                    }
                }
            }
            return ArtistImageResult{};
        }
        if (negative_hit) {
            return ArtistImageResult{};
        }
    } else if (!allow_network) {
        return ArtistImageResult{};
    }

    if (cancellation.is_cancellation_requested()) {
        return core::fail(core::ErrorCode::cancelled, "lookup cancelled");
    }

    // 4. On-demand network lookup.
    if (network_used != nullptr) {
        *network_used = true;
    }
    bool any_failure = false;
    if (identity.mbid.empty() && !identity.artist.empty()) {
        if (auto found_mbid =
                search_musicbrainz_artist_id(identity.artist, cancellation, any_failure)) {
            identity.mbid = std::move(*found_mbid);
            const auto mbid_key = artist_image_key(identity.mbid, identity.artist);
            // Re-check hidden library folder and cache under the resolved MBID.
            if (identity.music_root) {
                if (auto hidden = read_hidden_library_image(*identity.music_root, identity.artist,
                                                            identity.mbid)) {
                    return finalize(std::move(*hidden));
                }
            }
            if (!request.force) {
                bool mbid_negative = false;
                if (auto cached = read_cache(cache_key_for(mbid_key), mbid_negative)) {
                    if (const auto fmt = detect_image_format(cached->bytes)) {
                        maybe_store_in_library(identity, cached->bytes, fmt->extension);
                    }
                    return finalize(std::move(*cached));
                }
                if (mbid_negative) {
                    return ArtistImageResult{};
                }
            }
        }
    }

    if (cancellation.is_cancellation_requested()) {
        return core::fail(core::ErrorCode::cancelled, "lookup cancelled");
    }

    const auto final_key = artist_image_key(identity.mbid, identity.artist);

    auto try_download = [&](const std::string& url,
                            const std::string& source) -> std::optional<ArtistImageResult> {
        if (cancellation.is_cancellation_requested()) {
            return std::nullopt;
        }
        auto img = http_get(url, {}, cancellation);
        if (!img || img->status < 200 || img->status >= 300 || img->body.empty()) {
            any_failure = true;
            return std::nullopt;
        }
        std::vector<std::uint8_t> bytes(img->body.begin(), img->body.end());
        const auto fmt = detect_image_format(bytes);
        if (!fmt) {
            any_failure = true;
            return std::nullopt;
        }
        write_cache(cache_key_for(final_key), bytes, fmt->extension, source, any_failure);
        if (final_key != key_initial) {
            write_cache(cache_key_for(key_initial), bytes, fmt->extension, source, any_failure);
        }
        maybe_store_in_library(identity, bytes, fmt->extension);
        notify_changed(identity.artist);
        return ArtistImageResult{.bytes = std::move(bytes), .source = source, .mime = fmt->mime};
    };

    // Priority order: fanart.tv -> Discogs -> Wikipedia. Only ask lower-priority
    // services when higher-priority ones have no photo or fail to download.
    if (!identity.mbid.empty() && !fanart_key.empty()) {
        if (auto url = fanart_photo_url(identity.mbid, fanart_key, cancellation, any_failure)) {
            if (auto downloaded = try_download(*url, "fanart.tv")) {
                return finalize(std::move(*downloaded));
            }
        }
    }
    if (cancellation.is_cancellation_requested()) {
        return core::fail(core::ErrorCode::cancelled, "lookup cancelled");
    }

    std::string discogs_artist_id;
    std::string wikidata_id;
    if (!identity.mbid.empty()) {
        const auto rels_url = "https://musicbrainz.org/ws/2/artist/" + url_encode(identity.mbid) +
                              "?inc=url-rels&fmt=json";
        auto rels = http_get(rels_url, {}, cancellation);
        if (!rels) {
            if (rels.error().code != core::ErrorCode::not_found) {
                any_failure = true;
            }
        } else if (rels->status >= 200 && rels->status < 300) {
            const auto parsed = Json::parse(rels->body, nullptr, false);
            if (parsed.is_object() && parsed.contains("relations")) {
                discogs_artist_id = extract_discogs_artist_id(parsed["relations"]);
                wikidata_id = extract_wikidata_id(parsed["relations"]);
            }
        } else if (rels->status != 404) {
            any_failure = true;
        }
    }
    if (cancellation.is_cancellation_requested()) {
        return core::fail(core::ErrorCode::cancelled, "lookup cancelled");
    }

    if (!discogs_token.empty()) {
        if (auto url = discogs_photo_url(discogs_artist_id, identity.artist, discogs_token,
                                         cancellation, any_failure)) {
            if (auto downloaded = try_download(*url, "discogs")) {
                return finalize(std::move(*downloaded));
            }
        }
    }
    if (cancellation.is_cancellation_requested()) {
        return core::fail(core::ErrorCode::cancelled, "lookup cancelled");
    }

    if (!wikidata_id.empty()) {
        if (auto url = wikipedia_photo_url(wikidata_id, cancellation, any_failure)) {
            if (auto downloaded = try_download(*url, "wikipedia")) {
                return finalize(std::move(*downloaded));
            }
        }
    }
    if (cancellation.is_cancellation_requested()) {
        return core::fail(core::ErrorCode::cancelled, "lookup cancelled");
    }

    // Negative cache so repeated requests don't hammer remote APIs.
    write_cache(cache_key_for(final_key), {}, {}, {}, any_failure);
    if (final_key != key_initial) {
        write_cache(cache_key_for(key_initial), {}, {}, {}, any_failure);
    }
    return ArtistImageResult{};
}

protocol::Json encode(const ArtistImageFetch& state) {
    return Json{
        {"running", state.running}, {"done", state.done},           {"total", state.total},
        {"fetched", state.fetched}, {"existing", state.existing},   {"missing", state.missing},
        {"failed", state.failed},   {"cancelled", state.cancelled}, {"error", state.error}};
}

ArtistImageFetch decode_artist_image_fetch(const protocol::Json& json) {
    const auto count = [&json](const char* key) { return json.value(key, std::size_t{0}); };
    return {.running = json.value("running", false),
            .done = count("done"),
            .total = count("total"),
            .fetched = count("fetched"),
            .existing = count("existing"),
            .missing = count("missing"),
            .failed = count("failed"),
            .cancelled = json.value("cancelled", false),
            .error = json.value("error", std::string{})};
}

ArtistImageFetch ArtistImages::fetch_state() const {
    const std::lock_guard guard{fetch_mutex_};
    return fetch_;
}

void ArtistImages::tell_fetch(const ArtistImageFetch& state) {
    {
        const std::lock_guard guard{fetch_mutex_};
        fetch_ = state;
    }
    if (events_) {
        events_(protocol::Event{.name = "artist_images.fetching", .data = encode(state)});
    }
}

ArtistImageFetch ArtistImages::start_fetch() {
    const std::lock_guard guard{fetch_mutex_};
    if (fetch_.running) {
        return fetch_;
    }
    if (fetcher_.joinable()) {
        fetcher_.join();
    }
    // Not remembered, it is only not gone on with after a restart.
    static_cast<void>(workspace_.save_engine_state(fetching_state_key, "1", now_ms()));
    fetch_ = ArtistImageFetch{.running = true};
    fetch_cancellation_ = core::CancellationSource{};
    fetcher_ = std::thread{[this, token = fetch_cancellation_.token()] { walk_artists(token); }};
    return fetch_;
}

ArtistImageFetch ArtistImages::stop_fetch() {
    static_cast<void>(workspace_.save_engine_state(fetching_state_key, "0", now_ms()));
    auto state = [this] {
        const std::lock_guard guard{fetch_mutex_};
        fetch_cancellation_.request_cancellation();
        return fetch_;
    }();
    // Whoever asked took it to be running.
    if (!state.running) {
        tell_fetch(state);
    }
    return state;
}

void ArtistImages::resume_fetch() {
    if (const auto left = workspace_.load_engine_state(fetching_state_key);
        left && *left && **left == "1") {
        static_cast<void>(start_fetch());
    }
}

void ArtistImages::walk_artists(const core::CancellationToken& cancellation) {
    ArtistImageFetch state{.running = true};
    const auto finish = [this, &state] {
        state.running = false;
        tell_fetch(state);
    };
    tell_fetch(state);
    // Collect every distinct artist in the library first so progress has a
    // stable denominator.
    std::vector<std::string> artists;
    std::unordered_set<std::string> seen;
    constexpr std::size_t page_size = 500U;
    std::size_t offset = 0U;
    while (true) {
        persistence::LibraryQuery request;
        request.kind = persistence::LibraryEntryKind::artist;
        request.offset = offset;
        request.limit = page_size;
        auto page = catalogue_.query(request, cancellation);
        if (!page) {
            state.cancelled = cancellation.is_cancellation_requested();
            state.error = state.cancelled ? std::string{} : page.error().message;
            return finish();
        }
        for (const auto& entry : page->entries) {
            const auto& name = entry.artist.empty() ? entry.label : entry.artist;
            if (!name.empty() && seen.insert(name).second) {
                artists.push_back(name);
            }
        }
        if (!page->more || page->entries.empty()) {
            break;
        }
        offset += page->entries.size();
    }

    state.total = artists.size();
    tell_fetch(state);
    auto told = std::chrono::steady_clock::now();
    for (const auto& artist : artists) {
        bool network_used = false;
        auto found =
            lookup_impl(ArtistImageRequest{.artist = artist}, cancellation, true, &network_used);
        if (cancellation.is_cancellation_requested()) {
            state.cancelled = true;
            return finish();
        }
        if (!found) {
            ++state.failed;
        } else if (found->bytes.empty()) {
            ++state.missing;
        } else if (found->source == "custom" || found->source == "local" ||
                   found->source == "library" || found->source == "cache") {
            ++state.existing;
        } else {
            ++state.fetched;
        }
        ++state.done;
        if (const auto now = std::chrono::steady_clock::now();
            now - told >= fetch_report_interval) {
            told = now;
            tell_fetch(state);
        }
        // Gently pace consecutive remote lookups (skipped when a custom HTTP
        // getter is injected in tests).
        if (network_used && !getter_) {
            for (int slice = 0; slice < 5 && !cancellation.is_cancellation_requested(); ++slice) {
                std::this_thread::sleep_for(std::chrono::milliseconds{50});
            }
        }
    }
    static_cast<void>(workspace_.save_engine_state(fetching_state_key, "0", now_ms()));
    finish();
}

void register_artist_image_methods(protocol::Dispatcher& dispatcher, ArtistImages& artist_images) {
    dispatcher.on(
        "catalogue.artist_artwork", [&artist_images](const Json& params) -> core::Result<Json> {
            const auto artist = params.find("artist");
            if (artist == params.end() || !artist->is_string() ||
                artist->get<std::string>().empty()) {
                return core::fail(core::ErrorCode::invalid_argument, "artist is required",
                                  {{.key = "param", .value = "artist"}});
            }
            ArtistImageRequest request{.artist = artist->get<std::string>()};
            if (const auto size = params.find("size");
                size != params.end() && size->is_number_integer()) {
                request.size = size->get<int>();
            }
            auto found = artist_images.lookup_cached(request);
            if (!found) {
                return std::unexpected(std::move(found.error()));
            }
            Json answer = Json::object();
            answer["image"] = found->bytes.empty()
                                  ? Json(nullptr)
                                  : Json(protocol::encode_raw_path(std::string_view{
                                        reinterpret_cast<const char*>(found->bytes.data()),
                                        found->bytes.size()}));
            return answer;
        });
    dispatcher.on(
        "artist_images.fetch", [&artist_images](const Json& params) -> core::Result<Json> {
            const auto on = params.find("on");
            if (on == params.end()) {
                return encode(artist_images.fetch_state());
            }
            if (!on->is_boolean()) {
                return core::fail(core::ErrorCode::invalid_argument, "on is true or false",
                                  {{.key = "param", .value = "on"}});
            }
            return encode(on->get<bool>() ? artist_images.start_fetch()
                                          : artist_images.stop_fetch());
        });
}

void register_artist_image_jobs(JobCatalog& jobs, ArtistImages& artist_images) {
    jobs.on(
        "artist.image", [&artist_images](const Json& params) -> core::Result<JobRegistry::Work> {
            ArtistImageRequest request;
            if (const auto path = params.find("path");
                path != params.end() && path->is_string() && !path->get<std::string>().empty()) {
                auto decoded = protocol::decode_raw_path(path->get<std::string>());
                if (!decoded) {
                    return core::fail(core::ErrorCode::invalid_argument,
                                      "path is not an encoded path",
                                      {{.key = "param", .value = "path"}});
                }
                request.raw_path = std::move(*decoded);
            }
            if (const auto artist = params.find("artist");
                artist != params.end() && artist->is_string()) {
                request.artist = artist->get<std::string>();
            }
            if (const auto mbid = params.find("mbid"); mbid != params.end() && mbid->is_string()) {
                request.mbid = mbid->get<std::string>();
            }
            if (const auto size = params.find("size");
                size != params.end() && size->is_number_integer()) {
                request.size = size->get<int>();
            }
            if (const auto force = params.find("force");
                force != params.end() && force->is_boolean()) {
                request.force = force->get<bool>();
            }
            if (request.raw_path.empty() && request.artist.empty() && request.mbid.empty()) {
                return core::fail(core::ErrorCode::invalid_argument,
                                  "path, artist, or mbid is required",
                                  {{.key = "param", .value = "artist"}});
            }
            return [&artist_images, request = std::move(request)](
                       const core::CancellationToken& token, const JobRegistry::Reporter&) {
                auto found = artist_images.lookup(request, token);
                if (!found) {
                    return Json{{"error", wire::encode(found.error())}};
                }
                Json result = Json::object();
                if (found->bytes.empty()) {
                    result["image"] = Json(nullptr);
                    result["source"] = Json(nullptr);
                } else {
                    result["image"] = protocol::encode_raw_path(std::string_view{
                        reinterpret_cast<const char*>(found->bytes.data()), found->bytes.size()});
                    result["source"] = found->source;
                    result["mime"] = found->mime;
                }
                return Json{{"result", std::move(result)}};
            };
        });

    jobs.on("artist.set_image",
            [&artist_images](const Json& params) -> core::Result<JobRegistry::Work> {
                const auto artist = params.find("artist");
                const auto image = params.find("image");
                if (artist == params.end() || !artist->is_string() ||
                    folded_artist_name(artist->get_ref<const std::string&>()).empty() ||
                    image == params.end() || (!image->is_null() && !image->is_string())) {
                    return core::fail(core::ErrorCode::invalid_argument,
                                      "Expected artist and image (base64 or null)");
                }
                std::optional<std::string> bytes;
                if (image->is_string()) {
                    const auto& encoded = image->get_ref<const std::string&>();
                    if (encoded.size() > (maximum_artist_image_bytes + 2U) / 3U * 4U) {
                        return core::fail(core::ErrorCode::limit_exceeded,
                                          "Artist image exceeds 16 MiB.");
                    }
                    auto decoded = protocol::decode_raw_path(encoded);
                    if (!decoded || decoded->empty()) {
                        return core::fail(core::ErrorCode::invalid_argument,
                                          "Invalid encoded artist image");
                    }
                    bytes = std::move(*decoded);
                }
                return [&artist_images, name = artist->get<std::string>(),
                        bytes = std::move(bytes)](const core::CancellationToken& token,
                                                  const JobRegistry::Reporter&) {
                    std::optional<std::span<const std::uint8_t>> data;
                    if (bytes) {
                        data.emplace(reinterpret_cast<const std::uint8_t*>(bytes->data()),
                                     bytes->size());
                    }
                    auto saved = artist_images.set_image(name, data, token);
                    return saved ? Json{{"result", Json::object()}}
                                 : Json{{"error", wire::encode(saved.error())}};
                };
            });
}

} // namespace trackknife::engine
