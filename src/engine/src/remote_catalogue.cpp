// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/engine/remote_catalogue.hpp"

#include "requests.hpp"
#include "trackknife/engine/revision_wire.hpp"
#include "trackknife/engine/track_description.hpp"

#include <algorithm>

namespace trackknife::engine {
namespace {

using protocol::Json;

using requests::malformed;

// Paths cross base64, so decoding one is where a protocol disagreement would
// surface. It is reported as the engine's fault rather than silently yielding
// an empty path that looks like a missing file.
[[nodiscard]] core::Result<std::vector<std::string>> decode_paths(const Json& answer,
                                                                  const char* member) {
    const auto found = answer.find(member);
    if (found == answer.end() || !found->is_array()) {
        return std::unexpected(malformed(member));
    }
    std::vector<std::string> paths;
    paths.reserve(found->size());
    for (const auto& value : *found) {
        if (!value.is_string()) {
            return std::unexpected(malformed(member));
        }
        auto raw = protocol::decode_raw_path(value.get_ref<const std::string&>());
        if (!raw) {
            return std::unexpected(malformed(member));
        }
        paths.push_back(std::move(*raw));
    }
    return paths;
}

// A missing cover is a successful null. Its bytes and its source path both
// travel encoded, since neither is necessarily valid UTF-8.
core::Result<std::optional<std::string>> cover_data(core::Result<Json> answer, const char* member) {
    if (!answer) {
        return std::unexpected(std::move(answer.error()));
    }
    const auto value = answer->find(member);
    if (value != answer->end()) {
        if (value->is_null()) {
            return std::nullopt;
        }
        if (value->is_string()) {
            if (auto raw = protocol::decode_raw_path(value->get_ref<const std::string&>())) {
                return std::optional{std::move(*raw)};
            }
        }
    }
    return std::unexpected(malformed(member));
}

core::Result<std::vector<unsigned char>> cover_image(core::Result<Json> answer) {
    return cover_data(std::move(answer), "image").transform([](const auto& bytes) {
        return bytes ? std::vector<unsigned char>(bytes->begin(), bytes->end())
                     : std::vector<unsigned char>{};
    });
}

core::Result<Json> artist_result(core::Result<Json> outcome, const std::string& fallback) {
    if (!outcome) {
        return outcome;
    }
    if (const auto failed = outcome->find("error"); failed != outcome->end()) {
        const auto message = failed->is_object()   ? failed->value("message", fallback)
                             : failed->is_string() ? failed->get<std::string>()
                                                   : fallback;
        return core::fail(core::ErrorCode::backend, message);
    }
    const auto result = outcome->find("result");
    if (result == outcome->end() || !result->is_object()) {
        return std::unexpected(malformed("result"));
    }
    return std::move(*result);
}

bool append_snapshot(std::vector<persistence::LibraryTrackSnapshot>& tracks, const Json& value) {
    auto track = read_snapshot(value);
    if (!track) {
        return false;
    }
    tracks.push_back(std::move(*track));
    return true;
}

} // namespace

const RemoteCatalogue::Connection&
RemoteCatalogue::connection(const core::CancellationToken& cancellation) const {
    // A search can be superseded while queued, or while opening the shared link.
    // Cancellation belongs to that read only. Keep the link for the next one.
    static const Connection cancelled = core::fail(core::ErrorCode::cancelled, "reading cancelled");
    if (cancellation.is_cancellation_requested()) {
        return cancelled;
    }
    std::call_once(opened_, [this] {
        if (open_) {
            client_ = open_();
            open_ = {};
        }
    });
    return cancellation.is_cancellation_requested() ? cancelled : client_;
}

core::Result<std::vector<persistence::LibraryRoot>> RemoteCatalogue::roots() const {
    auto answer = requests::call(connection(), "catalogue.roots");
    if (!answer) {
        return std::unexpected(std::move(answer.error()));
    }
    const auto found = answer->find("roots");
    if (found == answer->end() || !found->is_array()) {
        return std::unexpected(malformed("roots"));
    }
    std::vector<persistence::LibraryRoot> roots;
    for (const auto& value : *found) {
        if (!value.is_object() || !value.contains("path")) {
            return std::unexpected(malformed("roots"));
        }
        auto raw = protocol::decode_raw_path(value.at("path").get<std::string>());
        if (!raw) {
            return std::unexpected(malformed("roots"));
        }
        roots.push_back({.raw_path = std::move(*raw),
                         .available = value.value("available", false),
                         .error = value.value("error", std::string{}),
                         .tracks = value.value("tracks", std::size_t{0})});
    }
    return roots;
}

core::Result<std::vector<std::string>>
RemoteCatalogue::filter_paths(const query::CompiledTkq& compiled,
                              const core::CancellationToken& cancellation) const {
    // The engine compiles for itself, so the query crosses as its source. A
    // client and engine agreeing on a compiled form would be a second wire
    // contract for no gain.
    auto answer = requests::call(connection(cancellation), "catalogue.filter_paths",
                                 Json{{"query", compiled.source}});
    if (!answer) {
        return std::unexpected(std::move(answer.error()));
    }
    return decode_paths(*answer, "paths");
}

core::Result<std::vector<unsigned>>
RemoteCatalogue::ratings(const std::vector<std::string>& hashes,
                         const core::CancellationToken& cancellation) const {
    return requests::batches<std::vector<unsigned>>(
        connection(), {"catalogue.ratings", "hashes", "ratings"}, hashes, cancellation,
        std::identity{}, [](auto& ratings, const Json& value) {
            if (!value.is_number_integer()) {
                return false;
            }
            ratings.push_back(value.get<unsigned>());
            return true;
        });
}

core::Result<void> RemoteCatalogue::set_rating(const std::string& hash, const bool album,
                                               const unsigned rating) {
    return requests::acknowledge(
        requests::call(connection(), "catalogue.set_rating",
                       Json{{"hash", hash}, {"album", album}, {"rating", rating}}));
}

core::Result<std::size_t> RemoteCatalogue::refresh(const std::vector<std::string>& raw_paths,
                                                   const core::CancellationToken& cancellation,
                                                   const bool changed_only) {
    return requests::batches<std::size_t>(
        connection(), {"catalogue.refresh", "paths", "refreshed", requests::Rows::count}, raw_paths,
        cancellation, protocol::encode_raw_path,
        [](std::size_t& total, const Json& count) {
            if (!count.is_number_unsigned()) {
                return false;
            }
            total += count.get<std::size_t>();
            return true;
        },
        Json{{"changed_only", changed_only}});
}

core::Result<std::vector<unsigned char>>
RemoteCatalogue::artwork(const std::string& raw_path, const core::CancellationToken&) const {
    return cover_image(requests::call(connection(), "catalogue.artwork",
                                      Json{{"path", protocol::encode_raw_path(raw_path)}}));
}

core::Result<std::optional<metadata::Lyrics>>
RemoteCatalogue::lyrics(const std::string& raw_path, const core::CancellationToken&) const {
    auto answer = requests::call(connection(), "catalogue.lyrics",
                                 Json{{"path", protocol::encode_raw_path(raw_path)}});
    if (!answer) {
        return std::unexpected(std::move(answer.error()));
    }
    const auto found = answer->find("lyrics");
    if (found == answer->end()) {
        return std::unexpected(malformed("lyrics"));
    }
    if (found->is_null()) {
        return std::optional<metadata::Lyrics>{};
    }
    const auto source = found->find("source");
    const auto synced = found->find("synced");
    const auto lines = found->find("lines");
    if (!found->is_object() || source == found->end() || !source->is_string() ||
        synced == found->end() || !synced->is_boolean() || lines == found->end() ||
        !lines->is_array()) {
        return std::unexpected(malformed("lyrics"));
    }
    metadata::Lyrics lyrics{.source = source->get<std::string>(),
                            .synced = synced->get<bool>(),
                            .lines = {},
                            .declared_length_ms = {}};
    for (const auto& line : *lines) {
        const auto text = line.find("text");
        if (!line.is_object() || text == line.end() || !text->is_string()) {
            return std::unexpected(malformed("lyrics.lines"));
        }
        metadata::LyricsLine entry{.time_ms = std::nullopt, .text = text->get<std::string>()};
        if (const auto time = line.find("time_ms"); time != line.end()) {
            if (!time->is_number_integer()) {
                return std::unexpected(malformed("lyrics.lines"));
            }
            entry.time_ms = time->get<std::int64_t>();
        }
        lyrics.lines.push_back(std::move(entry));
    }
    if (lyrics.synced && std::ranges::any_of(lyrics.lines, [](const metadata::LyricsLine& line) {
            return !line.time_ms;
        })) {
        return std::unexpected(malformed("lyrics.lines"));
    }
    return std::optional<metadata::Lyrics>{std::move(lyrics)};
}

core::Result<std::optional<std::string>>
RemoteCatalogue::artwork_source(const std::string& album_key,
                                const core::CancellationToken&) const {
    return cover_data(requests::call(connection(), "catalogue.artwork_source",
                                     Json{{"album_key", protocol::encode_raw_path(album_key)}}),
                      "source");
}

core::Result<persistence::LibraryScanResult>
RemoteCatalogue::scan(const core::CancellationToken& cancellation,
                      persistence::LibraryScanProgress& progress) {
    const auto update = [&progress](const Json& reported) {
        progress.visited.store(reported.value("visited", std::size_t{0}));
        progress.indexed.store(reported.value("indexed", std::size_t{0}));
        progress.failed.store(reported.value("failed", std::size_t{0}));
    };
    auto outcome =
        requests::run_job(connection(), "catalogue.scan", Json::object(), update, cancellation);
    if (!outcome) {
        return std::unexpected(std::move(outcome.error()));
    }
    // The job reports its own error in the outcome rather than failing the
    // submission, since by then the caller has already been told it started.
    if (const auto failed = outcome->find("error"); failed != outcome->end()) {
        return core::fail(core::ErrorCode::backend, failed->get<std::string>());
    }
    update(*outcome);
    // A malformed failure record must not invalidate a completed scan.
    std::vector<persistence::LibraryScanFailure> unreadable;
    if (const auto named = outcome->find("unreadable");
        named != outcome->end() && named->is_array()) {
        for (const auto& failure : *named) {
            if (!failure.is_object() || !failure.contains("path") || !failure["path"].is_string()) {
                continue;
            }
            auto raw = protocol::decode_raw_path(failure["path"].get<std::string>());
            if (!raw) {
                continue;
            }
            const auto reason = failure.find("reason");
            unreadable.push_back({.raw_path = std::move(*raw),
                                  .reason = reason != failure.end() && reason->is_string()
                                                ? reason->get<std::string>()
                                                : std::string{}});
        }
    }
    return persistence::LibraryScanResult{.cancelled = outcome->value("cancelled", false),
                                          .incomplete = outcome->value("incomplete", false),
                                          .outside = {},
                                          .unreadable = std::move(unreadable)};
}

core::Result<std::vector<unsigned char>>
RemoteCatalogue::artist_artwork(const std::string& artist, const int size,
                                const core::CancellationToken&) const {
    Json params{{"artist", artist}};
    if (size > 0) {
        params["size"] = size;
    }
    return cover_image(requests::call(connection(), "catalogue.artist_artwork", std::move(params)));
}

core::Result<bool>
RemoteCatalogue::fetch_artist_image(const std::string& artist, const bool force,
                                    const core::CancellationToken& cancellation) {
    Json params{{"artist", artist}};
    if (force) {
        params["force"] = true;
    }
    auto result = artist_result(
        requests::run_job(connection(), "artist.image", std::move(params), {}, cancellation),
        "artist image lookup failed");
    if (!result) {
        return std::unexpected(std::move(result.error()));
    }
    const auto image = result->find("image");
    return image != result->end() && image->is_string() &&
           !image->get_ref<const std::string&>().empty();
}

core::Result<ArtistImageFetchResult>
RemoteCatalogue::fetch_missing_artist_images(const core::CancellationToken& cancellation,
                                             ArtistImageFetchProgress& progress) {
    auto outcome = requests::run_job(
        connection(), "artist.fetch_missing", Json::object(),
        [&progress](const Json& reported) {
            progress.done.store(reported.value("done", std::size_t{0}));
            progress.total.store(reported.value("total", std::size_t{0}));
            progress.fetched.store(reported.value("fetched", std::size_t{0}));
            progress.existing.store(reported.value("existing", std::size_t{0}));
            progress.missing.store(reported.value("missing", std::size_t{0}));
            progress.failed.store(reported.value("failed", std::size_t{0}));
        },
        cancellation);
    auto result = artist_result(std::move(outcome), "artist image fetch failed");
    if (!result) {
        return std::unexpected(std::move(result.error()));
    }
    ArtistImageFetchResult summary{.total = result->value("total", std::size_t{0}),
                                   .fetched = result->value("fetched", std::size_t{0}),
                                   .existing = result->value("existing", std::size_t{0}),
                                   .missing = result->value("missing", std::size_t{0}),
                                   .failed = result->value("failed", std::size_t{0}),
                                   .cancelled = result->value("cancelled", false)};
    progress.done.store(summary.fetched + summary.existing + summary.missing + summary.failed);
    progress.total.store(summary.total);
    progress.fetched.store(summary.fetched);
    progress.existing.store(summary.existing);
    progress.missing.store(summary.missing);
    progress.failed.store(summary.failed);
    return summary;
}

core::Result<void> RemoteCatalogue::add_root(const std::string& raw_path) {
    return requests::acknowledge(requests::call(
        connection(), "catalogue.add_root", Json{{"path", protocol::encode_raw_path(raw_path)}}));
}

core::Result<void> RemoteCatalogue::remove_root(const std::string& raw_path) {
    return requests::acknowledge(
        requests::call(connection(), "catalogue.remove_root",
                       Json{{"path", protocol::encode_raw_path(raw_path)}}));
}

namespace {

[[nodiscard]] Json encode_query(const persistence::LibraryQuery& request) {
    Json params = Json::object();
    params["kind"] = static_cast<int>(request.kind);
    params["text"] = request.text;
    if (request.artist) {
        params["artist"] = protocol::encode_raw_path(*request.artist);
    }
    if (request.album_key) {
        params["album_key"] = protocol::encode_raw_path(*request.album_key);
    }
    if (request.raw_path) {
        params["path"] = protocol::encode_raw_path(*request.raw_path);
    }
    params["offset"] = request.offset;
    params["limit"] = request.limit;
    if (request.newest_first) {
        params["newest_first"] = true;
    }
    // Rows rather than objects; an engine older than that sends objects.
    params["compact"] = true;
    if (!request.view.empty()) {
        auto levels = Json::array();
        for (const auto& level : request.view) {
            levels.push_back(Json{
                {"format", level.format}, {"sort", level.sort}, {"descending", level.descending}});
        }
        params["view"] = std::move(levels);
        auto path = Json::array();
        for (const auto& label : request.view_path) {
            path.push_back(protocol::encode_raw_path(label));
        }
        params["view_path"] = std::move(path);
        if (!request.view_filter.empty()) {
            params["view_filter"] = request.view_filter;
        }
    }
    if (request.folders) {
        params["folders"] = true;
        if (request.folder) {
            params["folder"] = protocol::encode_raw_path(*request.folder);
        }
    }
    return params;
}

} // namespace

core::Result<std::vector<Catalogue::FoundTrack>>
RemoteCatalogue::find(const query::CompiledTkq& compiled, const std::string& format,
                      const std::size_t limit, const core::CancellationToken& cancellation) const {
    // Formatted there, where the tags are: only the lines cross.
    auto answer =
        requests::call(connection(cancellation), "catalogue.find",
                       Json{{"query", compiled.source}, {"format", format}, {"limit", limit}});
    if (!answer) {
        return std::unexpected(std::move(answer.error()));
    }
    const auto tracks = answer->find("tracks");
    if (tracks == answer->end() || !tracks->is_array()) {
        return std::unexpected(malformed("tracks"));
    }
    std::vector<FoundTrack> found;
    found.reserve(tracks->size());
    for (const auto& track : *tracks) {
        auto path = protocol::decode_raw_path(track.value("key", std::string{}));
        if (!path) {
            return std::unexpected(malformed("tracks"));
        }
        found.push_back({.raw_path = std::move(*path), .text = track.value("text", std::string{})});
    }
    return found;
}

core::Result<DynamicSelected> RemoteCatalogue::select(const DynamicSelection& selection,
                                                      const std::set<std::string>& exclude,
                                                      const core::CancellationToken&) const {
    // Chosen there, where the library is: only the chosen files cross.
    auto excluded = Json::array();
    for (const auto& path : exclude) {
        excluded.push_back(protocol::encode_raw_path(path));
    }
    auto answer = requests::call(connection(), "catalogue.select",
                                 Json{{"query", selection.query},
                                      {"limit", selection.limit},
                                      {"shuffle", selection.shuffle},
                                      {"group_by", selection.group_by},
                                      {"groups", selection.groups},
                                      {"per_group", selection.per_group},
                                      {"exclude", std::move(excluded)}});
    if (!answer) {
        return std::unexpected(std::move(answer.error()));
    }
    auto paths = decode_paths(*answer, "paths");
    if (!paths) {
        return std::unexpected(std::move(paths.error()));
    }
    return DynamicSelected{.paths = std::move(*paths),
                           .matched = answer->value("matched", std::size_t{0})};
}

core::Result<persistence::LibraryPage>
RemoteCatalogue::query(const persistence::LibraryQuery& request,
                       const core::CancellationToken& cancellation) const {
    auto answer =
        requests::call(connection(cancellation), "catalogue.query", encode_query(request));
    if (!answer) {
        return std::unexpected(std::move(answer.error()));
    }
    return decode_page(std::move(*answer));
}

core::Result<persistence::LibraryFolder>
RemoteCatalogue::folder(const std::string& raw_path, const core::CancellationToken&) const {
    auto answer = requests::call(connection(), "catalogue.folder",
                                 Json{{"path", protocol::encode_raw_path(raw_path)}});
    if (!answer) {
        return std::unexpected(std::move(answer.error()));
    }
    persistence::LibraryFolder folder;
    const auto folders = answer->find("folders");
    if (folders == answer->end() || !folders->is_array()) {
        return std::unexpected(malformed("folders"));
    }
    for (const auto& value : *folders) {
        auto path = protocol::decode_raw_path(value.value("path", std::string{}));
        if (!path) {
            return std::unexpected(malformed("folders"));
        }
        folder.folders.push_back(std::filesystem::path{*path}.filename().native());
    }
    auto tracks = decode_page(std::move(*answer), "tracks");
    if (!tracks) {
        return std::unexpected(std::move(tracks.error()));
    }
    folder.tracks = std::move(tracks->entries);
    return folder;
}

core::Result<persistence::LibraryPage>
RemoteCatalogue::filter(const query::CompiledTkq& compiled, const std::size_t offset,
                        const std::size_t limit, const core::CancellationToken&) const {
    // As with filter_paths, the query crosses as its source and the engine
    // compiles for itself; agreeing on a compiled form would be a second wire
    // contract for no gain.
    auto answer = requests::call(
        connection(), "catalogue.filter",
        Json{{"query", compiled.source}, {"offset", offset}, {"limit", limit}, {"compact", true}});
    if (!answer) {
        return std::unexpected(std::move(answer.error()));
    }
    return decode_page(std::move(*answer));
}

core::Result<std::vector<std::string>>
RemoteCatalogue::paths(const persistence::LibraryQuery& request,
                       const core::CancellationToken& cancellation) const {
    auto answer =
        requests::call(connection(cancellation), "catalogue.paths", encode_query(request));
    if (!answer) {
        return std::unexpected(std::move(answer.error()));
    }
    return decode_paths(*answer, "paths");
}

core::Result<std::vector<persistence::LibraryTrackSnapshot>>
RemoteCatalogue::cached_tracks(const std::vector<std::string>& raw_paths,
                               const core::CancellationToken& cancellation) const {
    return requests::batches<std::vector<persistence::LibraryTrackSnapshot>>(
        connection(cancellation), {"catalogue.cached_tracks", "paths", "tracks"}, raw_paths,
        cancellation, protocol::encode_raw_path, append_snapshot);
}

core::Result<std::vector<persistence::LibraryTrackSnapshot>>
RemoteCatalogue::read_tracks(const std::vector<std::string>& raw_paths,
                             const core::CancellationToken& cancellation) const {
    return requests::batches<std::vector<persistence::LibraryTrackSnapshot>>(
        connection(), {"catalogue.read_tracks", "paths", "tracks", requests::Rows::subset},
        raw_paths, cancellation, protocol::encode_raw_path, append_snapshot);
}

core::Result<std::vector<std::optional<persistence::TkqRowTechnicals>>>
RemoteCatalogue::technicals(const std::vector<std::string>& raw_paths,
                            const core::CancellationToken& cancellation) const {
    using Technicals = std::optional<persistence::TkqRowTechnicals>;
    return requests::batches<std::vector<Technicals>>(
        connection(cancellation), {"catalogue.technicals", "paths", "technicals"}, raw_paths,
        cancellation, protocol::encode_raw_path, [](auto& technicals, const Json& value) {
            if (value.is_null()) {
                technicals.emplace_back();
                return true;
            }
            if (!value.is_array() || value.size() != 4U || !value[0].is_string() ||
                !value[1].is_number_integer() || !value[2].is_number_integer() ||
                !value[3].is_number_integer()) {
                return false;
            }
            technicals.push_back(persistence::TkqRowTechnicals{.codec = value[0].get<std::string>(),
                                                               .sample_rate = value[1].get<int>(),
                                                               .bits = value[2].get<int>(),
                                                               .channels = value[3].get<int>()});
            return true;
        });
}

namespace {
Json history_source(const persistence::LibraryHistorySource& source) {
    Json entry = Json::object();
    entry["path"] = protocol::encode_raw_path(source.source.source_reference);
    if (source.source.source_revision) {
        entry["revision"] = wire::encode(*source.source.source_revision);
    }
    if (source.source.source_selection) {
        Json selection = Json::object();
        if (source.source.source_selection->stream_index) {
            selection["stream"] = *source.source.source_selection->stream_index;
        }
        if (source.source.source_selection->subsong_index) {
            selection["subsong"] = *source.source.source_selection->subsong_index;
        }
        entry["selection"] = std::move(selection);
    }
    if (source.source.segment) {
        Json segment = Json::object();
        segment["start"] = source.source.segment->start_sample;
        if (source.source.segment->end_sample) {
            segment["end"] = *source.source.segment->end_sample;
        }
        entry["segment"] = std::move(segment);
    }
    entry["album_hash"] = source.album_hash;
    return entry;
}
} // namespace

core::Result<std::vector<std::array<std::int64_t, 6>>>
RemoteCatalogue::history_facts(const std::vector<persistence::LibraryHistorySource>& sources,
                               const core::CancellationToken& cancellation) const {
    using Facts = std::array<std::int64_t, 6>;
    return requests::batches<std::vector<Facts>>(
        connection(cancellation), {"catalogue.history_facts", "sources", "facts"}, sources,
        cancellation, history_source, [](auto& history, const Json& value) {
            if (!value.is_array() || value.size() != 6U ||
                !std::ranges::all_of(value, &Json::is_number_integer)) {
                return false;
            }
            history.push_back(value.get<Facts>());
            return true;
        });
}

} // namespace trackknife::engine
