// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/engine/remote_file_work.hpp"

#include "requests.hpp"

#include "trackknife/engine/file_work_methods.hpp"
#include "trackknife/engine/file_work_wire.hpp"
#include "trackknife/engine/list_methods.hpp"
#include "trackknife/formats/probe.hpp"

#include <curl/curl.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <mutex>

#include <iterator>
#include <unordered_map>
#include <utility>
#include <vector>

namespace trackknife::engine {

using protocol::Json;

namespace {

template <typename Report, typename Decode> auto report_steps(const Report& report, Decode decode) {
    return [&report, decode](const Json& value) {
        if (report) {
            if (auto step = decode(value)) {
                report(*step);
            }
        }
    };
}

[[nodiscard]] core::Error unexpected_answer(const std::string& what) {
    return core::Error{.code = core::ErrorCode::backend,
                       .message = "the engine answered " + what + " with something unexpected",
                       .context = {}};
}

// A single path uses the same reply as a batch. Keep the file's own error
// separate from a broken connection or an invalid reply.
[[nodiscard]] core::Result<Json> single_file(core::Result<Json> answer, const std::string& method) {
    if (!answer) {
        return std::unexpected(std::move(answer.error()));
    }
    const auto files = answer->find("files");
    if (files == answer->end() || !files->is_array() || files->size() != 1U) {
        return std::unexpected(unexpected_answer(method));
    }
    return std::move(files->front());
}

[[nodiscard]] std::unexpected<core::Error> file_error(const Json& file, const std::string& method) {
    const auto error = file.find("error");
    if (error == file.end()) {
        return std::unexpected(unexpected_answer(method));
    }
    auto decoded = wire::decode_error(*error);
    return std::unexpected(decoded ? std::move(*decoded) : std::move(decoded.error()));
}

// A job's outcome: its {result} decoded, or its {error}.
template <typename Decode>
[[nodiscard]] auto outcome_of(const core::Result<Json>& answer, Decode decode)
    -> decltype(decode(*answer)) {
    if (!answer) {
        return std::unexpected(answer.error());
    }
    const auto& outcome = *answer;
    if (const auto error = outcome.find("error"); error != outcome.end()) {
        auto decoded = wire::decode_error(*error);
        return std::unexpected(decoded ? std::move(*decoded) : unexpected_answer("a job"));
    }
    const auto result = outcome.find("result");
    if (result == outcome.end()) {
        return std::unexpected(unexpected_answer("a job"));
    }
    return decode(*result);
}

// Writes a download into its file, stopping when cancelled.
struct Download {
    std::FILE* file;
    const core::CancellationToken* cancellation;
};

std::size_t write_download(char* data, std::size_t size, std::size_t count, void* user) {
    auto* download = static_cast<Download*>(user);
    return std::fwrite(data, size, count, download->file) * size;
}

int stop_download(void* user, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    return static_cast<Download*>(user)->cancellation->is_cancellation_requested() ? 1 : 0;
}

} // namespace

core::Result<FileTechnicals> probe_local_technicals(const std::string& raw_path,
                                                    const core::CancellationToken& cancellation) {
    auto probe = formats::probe_local_media(raw_path, cancellation);
    if (!probe) {
        return std::unexpected(std::move(probe.error()));
    }
    const auto best = probe->best_audio_stream
                          ? std::ranges::find(probe->audio_streams, *probe->best_audio_stream,
                                              &formats::AudioStreamInfo::stream_index)
                          : probe->audio_streams.end();
    if (best == probe->audio_streams.end()) {
        return core::fail(core::ErrorCode::unsupported, "no audio stream");
    }
    return FileTechnicals{.codec = best->codec_name,
                          .sample_rate = best->sample_rate,
                          .bits = formats::bits_per_sample_hint(best->sample_format),
                          .channels = best->channels,
                          .bit_rate = best->bit_rate > 0 ? best->bit_rate : probe->bit_rate,
                          .duration_ms = probe->duration_ms.value_or(-1)};
}

struct RemoteFileWork::Link {
    explicit Link(protocol::Endpoint target) : endpoint(std::move(target)) {}

    requests::Connection client();
    core::Result<Json> read_one(const std::string& raw_path,
                                const core::CancellationToken& cancellation);
    core::Result<std::vector<core::Result<metadata::LocalMetadataRead>>>
    read_many(const std::vector<std::string>& raw_paths,
              const core::CancellationToken& cancellation);

    protocol::Endpoint endpoint;
    std::mutex mutex;
    std::shared_ptr<protocol::Client> connection;
};

RemoteFileWork::RemoteFileWork(protocol::Endpoint endpoint)
    : link_(std::make_shared<Link>(std::move(endpoint))) {}

requests::Connection RemoteFileWork::client() { return link_->client(); }

requests::Connection RemoteFileWork::Link::client() {
    const std::lock_guard guard{mutex};
    if (connection && connection->connected()) {
        return connection;
    }
    auto connected = protocol::Client::connect(endpoint);
    if (!connected) {
        return std::unexpected(std::move(connected.error()));
    }
    connection = std::shared_ptr<protocol::Client>{std::move(*connected)};
    return connection;
}

core::Result<Json> RemoteFileWork::Link::read_one(const std::string& raw_path,
                                                  const core::CancellationToken& cancellation) {
    if (cancellation.is_cancellation_requested()) {
        return core::fail(core::ErrorCode::cancelled, "reading cancelled");
    }
    return single_file(
        requests::call(client(), "metadata.read",
                       Json{{"paths", Json::array({protocol::encode_raw_path(raw_path)})}}),
        "metadata.read");
}

namespace {

// One file of a metadata.read answer: what was read, or why not.
[[nodiscard]] core::Result<metadata::LocalMetadataRead> read_of(const Json& file) {
    if (const auto read = file.find("read"); read != file.end()) {
        return wire::decode_metadata_read(*read);
    }
    return file_error(file, "metadata.read");
}

} // namespace

core::Result<std::vector<core::Result<metadata::LocalMetadataRead>>>
RemoteFileWork::Link::read_many(const std::vector<std::string>& raw_paths,
                                const core::CancellationToken& cancellation) {
    using Reads = std::vector<core::Result<metadata::LocalMetadataRead>>;
    if (raw_paths.empty()) {
        return Reads{};
    }
    if (cancellation.is_cancellation_requested()) {
        return core::fail(core::ErrorCode::cancelled, "reading cancelled");
    }
    return requests::batches<Reads>(
        client(), {"metadata.read", "paths", "files", requests::Rows::ordered, metadata_read_limit},
        raw_paths, cancellation, protocol::encode_raw_path, [](Reads& reads, const Json& file) {
            reads.push_back(read_of(file));
            return true;
        });
}

metadata::MetadataFileAccess RemoteFileWork::access() {
    return metadata::MetadataFileAccess{
        .read = [link = link_](const std::string& raw_path,
                               const core::CancellationToken& cancellation)
            -> core::Result<metadata::LocalMetadataRead> {
            return link->read_one(raw_path, cancellation).and_then(read_of);
        },
        .revision =
            [link = link_](const std::string& raw_path) -> core::Result<core::LocalSourceRevision> {
            auto file = link->read_one(raw_path, {});
            if (!file) {
                return std::unexpected(std::move(file.error()));
            }
            if (const auto read = file->find("read"); read != file->end()) {
                const auto revision = read->find("revision");
                return revision != read->end()
                           ? wire::decode_revision(*revision)
                           : std::unexpected(unexpected_answer("metadata.read"));
            }
            if (const auto revision = file->find("revision");
                revision != file->end() && !revision->is_null()) {
                return wire::decode_revision(*revision);
            }
            // Not there at all: the engine's error says why.
            return file_error(*file, "metadata.read");
        },
        .read_many =
            [link = link_](const std::vector<std::string>& raw_paths,
                           const core::CancellationToken& cancellation) {
                return link->read_many(raw_paths, cancellation);
            }};
}

core::Result<loudness::LoudnessScanResult>
RemoteFileWork::scan(const std::span<const loudness::LoudnessScanItem> items,
                     const loudness::LoudnessScanOptions& options,
                     const loudness::LoudnessScanProgressCallback& progress,
                     const core::CancellationToken& cancellation) {
    auto connection = client();
    if (!connection) {
        return std::unexpected(std::move(connection.error()));
    }
    // Several jobs, each under the engine's line limit: an album's tracks
    // stay in one, for its album gain is measured across them; a track with
    // no album goes wherever there is room. In order of first appearance.
    std::vector<std::vector<std::size_t>> groups;
    {
        std::unordered_map<std::string, std::size_t> album_group;
        for (std::size_t position = 0; position < items.size(); ++position) {
            const auto& key = items[position].album_key;
            if (!key) {
                groups.push_back({position});
                continue;
            }
            const auto [found, added] = album_group.emplace(*key, groups.size());
            if (added) {
                groups.emplace_back();
            }
            groups[found->second].push_back(position);
        }
    }
    std::vector<Json> encoded(items.size());
    for (std::size_t position = 0; position < items.size(); ++position) {
        encoded[position] = wire::encode(items[position]);
    }
    std::vector<std::vector<std::size_t>> jobs;
    {
        std::vector<std::size_t> job;
        std::size_t bytes = 0;
        for (const auto& group : groups) {
            std::size_t size = 0;
            for (const auto position : group) {
                size += encoded[position].dump().size() + 1U;
            }
            if (size > job_bytes_) {
                return std::unexpected(
                    core::Error{.code = core::ErrorCode::limit_exceeded,
                                .message = "an album of " + std::to_string(group.size()) +
                                           " tracks is too large to measure in one piece; group by "
                                           "release instead of the whole selection",
                                .context = {}});
            }
            if (!job.empty() && bytes + size > job_bytes_) {
                jobs.push_back(std::move(job));
                job.clear();
                bytes = 0;
            }
            job.insert(job.end(), group.begin(), group.end());
            bytes += size;
        }
        if (!job.empty()) {
            jobs.push_back(std::move(job));
        }
    }
    std::unordered_map<std::size_t, const std::string*> paths;
    for (const auto& item : items) {
        paths.emplace(item.item_index, &item.raw_path);
    }
    loudness::LoudnessScanResult merged;
    merged.tracks.resize(items.size());
    std::size_t done_before = 0;
    for (const auto& job : jobs) {
        if (cancellation.is_cancellation_requested()) {
            merged.cancellation_requested = true;
            break;
        }
        auto batch = Json::array();
        for (const auto position : job) {
            batch.push_back(std::move(encoded[position]));
        }
        Json params{{"options", wire::encode(options)}};
        params["items"] = std::move(batch);
        auto outcome =
            (*connection)
                ->run_job(
                    "loudness.scan", std::move(params),
                    [&paths, &progress, done_before, total = items.size()](const Json& reported) {
                        if (!progress) {
                            return;
                        }
                        loudness::LoudnessScanProgress step;
                        step.item_index = reported.value("item_index", std::size_t{0});
                        step.completed_items =
                            done_before + reported.value("completed_items", std::size_t{0});
                        step.total_items = total;
                        step.state = loudness::LoudnessScanState::analyzed;
                        if (const auto found = paths.find(step.item_index); found != paths.end()) {
                            step.raw_path = *found->second;
                        }
                        progress(step);
                    },
                    cancellation);
        auto result = outcome_of(outcome, wire::decode_scan_result);
        if (!result) {
            return std::unexpected(std::move(result.error()));
        }
        if (result->tracks.size() != job.size()) {
            return std::unexpected(unexpected_answer("loudness.scan"));
        }
        // Back where each item was given, as one scan answers.
        for (std::size_t index = 0; index < job.size(); ++index) {
            merged.tracks[job[index]] = std::move(result->tracks[index]);
        }
        std::ranges::move(result->albums, std::back_inserter(merged.albums));
        merged.cancellation_requested =
            merged.cancellation_requested || result->cancellation_requested;
        done_before += job.size();
    }
    // Stopped part way: what no job reached is reported as cancelled.
    for (std::size_t position = 0; position < items.size(); ++position) {
        auto& track = merged.tracks[position];
        if (track.state == loudness::LoudnessScanState::pending) {
            track.item_index = items[position].item_index;
            track.raw_path = items[position].raw_path;
            track.state = loudness::LoudnessScanState::cancelled;
        }
    }
    return merged;
}

core::Result<OpenedFiles> RemoteFileWork::open_paths(const std::vector<std::string>& raw_paths) {
    auto encoded = Json::array();
    for (const auto& raw_path : raw_paths) {
        encoded.push_back(protocol::encode_raw_path(raw_path));
    }
    auto answer = requests::call(client(), "files.open", Json{{"paths", std::move(encoded)}});
    if (!answer) {
        return std::unexpected(std::move(answer.error()));
    }
    const auto items = answer->find("items");
    if (items == answer->end() || !items->is_array()) {
        return std::unexpected(unexpected_answer("files.open"));
    }
    OpenedFiles opened;
    opened.items.reserve(items->size());
    for (const auto& value : *items) {
        auto item = list_item_from_json(value);
        if (!item) {
            return std::unexpected(unexpected_answer("files.open"));
        }
        opened.items.push_back(std::move(*item));
    }
    if (const auto issues = answer->find("issues"); issues != answer->end() && issues->is_array()) {
        opened.unopened = issues->size();
    }
    opened.truncated = answer->value("truncated", false);
    return opened;
}

core::Result<std::vector<lists::PlaylistEntry>>
RemoteFileWork::read_playlist(const std::string& raw_path) {
    auto answer = requests::call(client(), "playlists.read",
                                 Json{{"path", protocol::encode_raw_path(raw_path)}});
    if (!answer) {
        return std::unexpected(std::move(answer.error()));
    }
    const auto entries = answer->find("entries");
    if (entries == answer->end() || !entries->is_array()) {
        return std::unexpected(unexpected_answer("playlists.read"));
    }
    std::vector<lists::PlaylistEntry> read;
    read.reserve(entries->size());
    for (const auto& value : *entries) {
        auto path = value.is_object() && value.contains("path") && value.at("path").is_string()
                        ? protocol::decode_raw_path(value.at("path").get<std::string>())
                        : core::Result<std::string>{std::unexpected(core::Error{})};
        if (!path) {
            return std::unexpected(unexpected_answer("playlists.read"));
        }
        lists::PlaylistEntry entry;
        entry.raw_path = std::move(*path);
        entry.title = value.value("title", std::string{});
        if (const auto duration = value.find("duration_ms");
            duration != value.end() && duration->is_number_integer()) {
            entry.duration_ms = duration->get<std::int64_t>();
        }
        read.push_back(std::move(entry));
    }
    return read;
}

core::Result<ReplayGainRound>
RemoteFileWork::replaygain(const ReplayGainRequest& request, const ReplayGainReport& report,
                           const core::CancellationToken& cancellation) {
    auto outcome =
        requests::run_job(client(), "replaygain.apply", wire::encode(request),
                          report_steps(report, wire::decode_replaygain_step), cancellation);
    return outcome_of(outcome, wire::decode_replaygain_round);
}

core::Result<ConvertedFiles>
RemoteFileWork::convert_held(const std::vector<ConvertTrack>& tracks,
                             const convert::EncoderPreset& preset, const std::string& held,
                             const ConvertReport& report,
                             const core::CancellationToken& cancellation) {
    auto encoded = Json::array();
    for (const auto& track : tracks) {
        encoded.push_back(encode_convert_track(track));
    }
    auto outcome = requests::run_job(
        client(), "convert.apply",
        Json{{"tracks", std::move(encoded)},
             {"held", held},
             {"encoder", encode_encoder_preset(preset)}},
        [&report](const Json& reported) {
            if (report && reported.is_object()) {
                report(reported.value("completed", std::size_t{0U}),
                       reported.value("total", std::size_t{0U}));
            }
        },
        cancellation);
    return outcome_of(outcome, decode_converted_files);
}

core::Result<void> RemoteFileWork::discard_converted(const std::string& held) {
    return requests::acknowledge(
        requests::call(client(), "convert.discard", Json{{"held", held}}, std::chrono::minutes{1}));
}

core::Result<FileTechnicals> RemoteFileWork::probe(const std::string& raw_path,
                                                   const core::CancellationToken& cancellation) {
    if (cancellation.is_cancellation_requested()) {
        return core::fail(core::ErrorCode::cancelled, "probe cancelled");
    }
    auto answer = single_file(
        requests::call(client(), "media.probe",
                       Json{{"paths", Json::array({protocol::encode_raw_path(raw_path)})}}),
        "media.probe");
    if (!answer) {
        return std::unexpected(std::move(answer.error()));
    }
    const auto& file = *answer;
    if (const auto facts = file.find("technicals"); facts != file.end() && facts->is_object()) {
        return FileTechnicals{.codec = facts->value("codec", std::string{}),
                              .sample_rate = facts->value("sample_rate", 0),
                              .bits = facts->value("bits", 0),
                              .channels = facts->value("channels", 0),
                              .bit_rate = facts->value("bit_rate", std::int64_t{0}),
                              .duration_ms = facts->value("duration_ms", std::int64_t{-1})};
    }
    return file_error(file, "media.probe");
}

core::Result<operations::MetadataApplyResult>
RemoteFileWork::apply(const metadata::MetadataWritePlan& plan,
                      const operations::MetadataApplyProgressCallback& progress,
                      const core::CancellationToken& cancellation, const bool keep_undo) {
    auto connection = client();
    if (!connection) {
        return std::unexpected(std::move(connection.error()));
    }
    // The engine can only check the part it receives. A blocking issue
    // in the last part must prevent even the first file from being written.
    if (!plan.ready()) {
        return core::fail(core::ErrorCode::conflict,
                          "the plan has blocking issues; nothing was written", {{"param", "plan"}});
    }
    wire::WritePlanParts parts(plan);
    operations::MetadataApplyResult merged;
    merged.sources.reserve(plan.sources.size());
    while (!parts.empty()) {
        if (merged.cancellation_requested || cancellation.is_cancellation_requested()) {
            merged.cancel_remaining(plan);
            break;
        }
        const auto sources_before = merged.sources.size();
        Json params{{"keep_undo", keep_undo}};
        auto part = parts.next(job_bytes_);
        const auto sources = part.at("sources").size();
        const auto sheets = part.at("cue_sheets").size();
        const auto sidecars = part.at("sidecars").size();
        params["plan"] = std::move(part);
        auto outcome =
            (*connection)
                ->run_job(
                    "metadata.apply", std::move(params),
                    [&progress, sources_before, total = plan.sources.size()](const Json& reported) {
                        if (!progress) {
                            return;
                        }
                        if (auto step = wire::decode_apply_progress(reported)) {
                            step->source_index += sources_before;
                            step->completed_sources += sources_before;
                            step->total_sources = total;
                            progress(*step);
                        }
                    },
                    cancellation);
        auto result = outcome_of(outcome, wire::decode_apply_result);
        if (!result) {
            return std::unexpected(std::move(result.error()));
        }
        if (result->sources.size() != sources || result->cue_sheets.size() != sheets ||
            result->sidecars.size() != sidecars) {
            return std::unexpected(unexpected_answer("metadata.apply"));
        }
        for (auto& source : result->sources) {
            source.source_index += sources_before;
            merged.sources.push_back(std::move(source));
        }
        std::ranges::move(result->cue_sheets, std::back_inserter(merged.cue_sheets));
        std::ranges::move(result->sidecars, std::back_inserter(merged.sidecars));
        merged.cancellation_requested =
            merged.cancellation_requested || result->cancellation_requested;
    }
    return merged;
}

namespace {

// A lookup job's {result: {body}}, decoded.
[[nodiscard]] core::Result<std::string> body_of(const core::Result<Json>& outcome) {
    return outcome_of(outcome, [](const Json& result) -> core::Result<std::string> {
        const auto body = result.find("body");
        if (body == result.end() || !body->is_string()) {
            return std::unexpected(unexpected_answer("a lookup"));
        }
        return protocol::decode_raw_path(body->get<std::string>());
    });
}

} // namespace

core::Result<std::string> RemoteFileWork::fetch(const std::string& url,
                                                const core::CancellationToken& cancellation) {
    return body_of(
        requests::run_job(client(), "musicbrainz.fetch", Json{{"url", url}}, {}, cancellation));
}

core::Result<MetadataServices::Fingerprint>
RemoteFileWork::fingerprint(const std::string& raw_path,
                            const core::CancellationToken& cancellation) {
    auto outcome =
        requests::run_job(client(), "acoustid.fingerprint",
                          Json{{"path", protocol::encode_raw_path(raw_path)}}, {}, cancellation);
    return outcome_of(
        outcome, [](const Json& result) -> core::Result<MetadataServices::Fingerprint> {
            MetadataServices::Fingerprint fingerprint{
                .duration_seconds = result.value("duration_seconds", std::size_t{0}),
                .fingerprint = result.value("fingerprint", std::string{})};
            if (fingerprint.duration_seconds == 0U || fingerprint.fingerprint.empty()) {
                return std::unexpected(unexpected_answer("acoustid.fingerprint"));
            }
            return fingerprint;
        });
}

core::Result<std::string>
RemoteFileWork::acoustid_lookup(const MetadataServices::Fingerprint& fingerprint,
                                const core::CancellationToken& cancellation) {
    return body_of(requests::run_job(client(), "acoustid.lookup",
                                     Json{{"duration_seconds", fingerprint.duration_seconds},
                                          {"fingerprint", fingerprint.fingerprint}},
                                     {}, cancellation));
}

core::Result<void> RemoteFileWork::set_acoustid_key(const std::string& key) {
    return requests::acknowledge(
        requests::call(client(), "metadata_services.set", Json{{"acoustid_client_key", key}}));
}

core::Result<void> RemoteFileWork::set_discogs_token(const std::string& token) {
    return requests::acknowledge(
        requests::call(client(), "metadata_services.set", Json{{"discogs_token", token}}));
}

core::Result<void> RemoteFileWork::set_fanart_key(const std::string& key) {
    return requests::acknowledge(
        requests::call(client(), "metadata_services.set", Json{{"fanart_key", key}}));
}

core::Result<void> RemoteFileWork::set_musicbrainz_server(const std::string& address) {
    return requests::acknowledge(
        requests::call(client(), "metadata_services.set", Json{{"musicbrainz_server", address}}));
}

core::Result<void> RemoteFileWork::set_artist_images(const bool fetch, const bool store,
                                                     const std::string& location) {
    return requests::acknowledge(requests::call(client(), "metadata_services.set",
                                                Json{{"artist_image_fetch", fetch},
                                                     {"artist_image_store", store},
                                                     {"artist_image_location", location}}));
}

core::Result<void>
RemoteFileWork::set_artist_image(const std::string& artist,
                                 const std::optional<std::span<const std::uint8_t>> image,
                                 const core::CancellationToken& cancellation) {
    Json params{{"artist", artist}, {"image", nullptr}};
    if (image) {
        params["image"] = protocol::encode_raw_path(
            std::string_view{reinterpret_cast<const char*>(image->data()), image->size()});
    }
    auto outcome =
        requests::run_job(client(), "artist.set_image", std::move(params), {}, cancellation);
    return outcome_of(outcome, [](const Json&) -> core::Result<void> { return {}; });
}

core::Result<std::vector<std::uint8_t>>
RemoteFileWork::artist_image(const std::string& raw_path, const std::string& artist,
                             const std::string& mbid, const int size,
                             const core::CancellationToken& cancellation) {
    Json params = Json::object();
    if (!raw_path.empty()) {
        params["path"] = protocol::encode_raw_path(raw_path);
    }
    if (!artist.empty()) {
        params["artist"] = artist;
    }
    if (!mbid.empty()) {
        params["mbid"] = mbid;
    }
    if (size > 0) {
        params["size"] = size;
    }
    auto outcome = requests::run_job(client(), "artist.image", params, {}, cancellation);
    return outcome_of(outcome, [](const Json& result) -> core::Result<std::vector<std::uint8_t>> {
        const auto image = result.find("image");
        if (image == result.end() || image->is_null()) {
            return std::vector<std::uint8_t>{};
        }
        if (!image->is_string()) {
            return core::fail(core::ErrorCode::backend,
                              "the engine returned a malformed artist image");
        }
        auto decoded = protocol::decode_raw_path(image->get_ref<const std::string&>());
        if (!decoded) {
            return core::fail(core::ErrorCode::backend,
                              "the engine sent an artist image that does not decode");
        }
        return std::vector<std::uint8_t>(decoded->begin(), decoded->end());
    });
}

namespace {

// Artwork transfers have a longer timeout than ordinary requests.
[[nodiscard]] core::Result<Json> artwork_call(const requests::Connection& connection,
                                              const std::string& method, const Json& params) {
    return requests::call(connection, method, params, std::chrono::seconds{60});
}

[[nodiscard]] core::Result<metadata::ArtworkImageFile> image_of(const core::Result<Json>& answer,
                                                                const std::string& method) {
    if (!answer) {
        return std::unexpected(answer.error());
    }
    const auto image = answer->find("image");
    if (image == answer->end() || image->is_null()) {
        return std::unexpected(unexpected_answer(method));
    }
    return wire::decode_image_file(*image);
}

} // namespace

operations::ArtworkFileAccess RemoteFileWork::artwork_access() {
    return operations::ArtworkFileAccess{
        .inventory = [link = link_](const std::string& raw_path,
                                    const metadata::ArtworkInventoryPolicy& policy,
                                    const core::CancellationToken& cancellation)
            -> core::Result<metadata::LocalArtworkInventory> {
            if (cancellation.is_cancellation_requested()) {
                return core::fail(core::ErrorCode::cancelled, "reading cancelled");
            }
            auto answer = single_file(
                artwork_call(link->client(), "artwork.inventory",
                             Json{{"paths", Json::array({protocol::encode_raw_path(raw_path)})},
                                  {"policy", wire::encode(policy)}}),
                "artwork.inventory");
            if (!answer) {
                return std::unexpected(std::move(answer.error()));
            }
            const auto& file = *answer;
            if (const auto inventory = file.find("inventory"); inventory != file.end()) {
                return wire::decode_inventory(*inventory);
            }
            return file_error(file, "artwork.inventory");
        },
        .image_file =
            [link = link_](const std::string& raw_path, const std::uint64_t maximum_bytes,
                           const core::CancellationToken&) {
                return image_of(artwork_call(link->client(), "artwork.image_file",
                                             Json{{"path", protocol::encode_raw_path(raw_path)},
                                                  {"maximum_bytes", maximum_bytes}}),
                                "artwork.image_file");
            },
        .image_bytes =
            [link = link_](
                const metadata::ArtworkImageFile& image, const std::uint64_t maximum_bytes,
                const core::CancellationToken&) -> core::Result<std::vector<unsigned char>> {
            auto answer = artwork_call(
                link->client(), "artwork.image_bytes",
                Json{{"image", wire::encode(image)}, {"maximum_bytes", maximum_bytes}});
            if (!answer) {
                return std::unexpected(std::move(answer.error()));
            }
            const auto bytes = answer->find("bytes");
            if (bytes == answer->end() || !bytes->is_string()) {
                return std::unexpected(unexpected_answer("artwork.image_bytes"));
            }
            auto decoded = protocol::decode_raw_path(bytes->get_ref<const std::string&>());
            if (!decoded) {
                return std::unexpected(std::move(decoded.error()));
            }
            return std::vector<unsigned char>(decoded->begin(), decoded->end());
        },
        .revision = access().revision,
        .destination = [link = link_](const std::string& raw_path, const core::CancellationToken&)
            -> core::Result<std::optional<metadata::ArtworkImageFile>> {
            auto answer = artwork_call(link->client(), "artwork.destination",
                                       Json{{"path", protocol::encode_raw_path(raw_path)}});
            if (!answer) {
                return std::unexpected(std::move(answer.error()));
            }
            const auto image = answer->find("image");
            if (image == answer->end() || image->is_null()) {
                return std::optional<metadata::ArtworkImageFile>{};
            }
            auto decoded = wire::decode_image_file(*image);
            if (!decoded) {
                return std::unexpected(std::move(decoded.error()));
            }
            return std::optional{std::move(*decoded)};
        }};
}

core::Result<metadata::ArtworkImageFile>
RemoteFileWork::stage(const std::span<const unsigned char> bytes) {
    const auto encoded = [&bytes](const std::size_t from, const std::size_t length) {
        return protocol::encode_raw_path(
            std::string{reinterpret_cast<const char*>(bytes.data()) + from, length});
    };
    // Whole when it fits well within the engine's line; a larger image --
    // an original cover, a scan -- goes in parts.
    constexpr std::size_t part_bytes = 384U * 1024U;
    if (bytes.size() <= part_bytes) {
        return image_of(
            artwork_call(client(), "artwork.stage", Json{{"bytes", encoded(0U, bytes.size())}}),
            "artwork.stage");
    }
    auto upload = core::StableId::random().to_string();
    std::erase(upload, '-');
    for (std::size_t from = 0; from < bytes.size(); from += part_bytes) {
        const auto length = std::min(part_bytes, bytes.size() - from);
        const bool last = from + length == bytes.size();
        auto answer = artwork_call(client(), "artwork.stage_part",
                                   Json{{"upload", upload},
                                        {"offset", from},
                                        {"bytes", encoded(from, length)},
                                        {"last", last}});
        if (!answer) {
            return std::unexpected(std::move(answer.error()));
        }
        if (last) {
            return image_of(answer, "artwork.stage_part");
        }
    }
    return std::unexpected(unexpected_answer("artwork.stage_part"));
}

core::Result<operations::ArtworkApplyResult>
RemoteFileWork::artwork_apply(const metadata::ArtworkWritePlan& plan,
                              const operations::MetadataApplyProgressCallback& progress,
                              const core::CancellationToken& cancellation, const bool keep_undo) {
    auto outcome = requests::run_job(
        client(), "artwork.apply", Json{{"plan", wire::encode(plan)}, {"keep_undo", keep_undo}},
        report_steps(progress, wire::decode_apply_progress), cancellation);
    return outcome_of(outcome, wire::decode_artwork_apply_result);
}

core::Result<operations::OutputPathPreflight>
RemoteFileWork::preflight(const operations::OutputPathPlan& plan,
                          const core::CancellationToken& cancellation) {
    auto outcome = requests::run_job(
        client(), "paths.preflight", Json{{"plan", wire::encode(plan)}}, [](const Json&) {},
        cancellation);
    return outcome_of(outcome, wire::decode_path_preflight);
}

core::Result<operations::FilePublicationApplyResult>
RemoteFileWork::publish(const operations::PreparationPlan& plan,
                        const operations::FilePublicationApplyProgressCallback& progress,
                        const core::CancellationToken& cancellation, const bool keep_undo) {
    auto outcome = requests::run_job(
        client(), "preparation.apply", Json{{"plan", wire::encode(plan)}, {"keep_undo", keep_undo}},
        report_steps(progress, wire::decode_publication_apply_progress), cancellation);
    return outcome_of(outcome, wire::decode_publication_apply_result);
}

core::Result<std::vector<operations::UndoOutcome>>
RemoteFileWork::undo(const std::span<const operations::UndoRequest> requests,
                     const operations::UndoProgressCallback& progress,
                     const core::CancellationToken& cancellation) {
    auto outcome = requests::run_job(
        client(), "operations.undo", Json{{"operations", wire::encode(requests)}},
        [&progress](const Json& reported) {
            if (progress && reported.contains("completed") && reported.contains("total") &&
                reported.at("completed").is_number_unsigned() &&
                reported.at("total").is_number_unsigned()) {
                progress(reported.at("completed").get<std::size_t>(),
                         reported.at("total").get<std::size_t>());
            }
        },
        cancellation);
    return outcome_of(outcome, wire::decode_undo_outcomes);
}

core::Result<RemoteFileWork::Sent>
RemoteFileWork::send(const std::vector<SendFile>& files, const std::string& address,
                     const std::string& password, const SendReport& report,
                     const core::CancellationToken& cancellation) {
    auto listed = Json::array();
    for (const auto& file : files) {
        listed.push_back(Json{{"path", protocol::encode_raw_path(file.raw_path)},
                              {"target", protocol::encode_raw_path(file.target)}});
    }
    auto outcome = requests::run_job(
        client(), "files.send",
        Json{{"address", address}, {"password", password}, {"files", std::move(listed)}},
        [&report](const Json& reported) {
            if (report && reported.is_object()) {
                report(reported.value("completed", std::int64_t{0}),
                       reported.value("total", std::int64_t{0}));
            }
        },
        cancellation);
    return outcome_of(outcome, [](const Json& result) -> core::Result<Sent> {
        Sent decoded;
        const auto path = [](const Json& item, const char* key) {
            return item.contains(key) && item.at(key).is_string()
                       ? protocol::decode_raw_path(item.at(key).get<std::string>())
                       : core::Result<std::string>{std::unexpected(core::Error{})};
        };
        for (const auto& item : result.value("sent", Json::array())) {
            auto raw = path(item, "path");
            auto target = path(item, "target");
            auto revision =
                item.contains("revision")
                    ? wire::decode_revision(item.at("revision"))
                    : core::Result<core::LocalSourceRevision>{std::unexpected(core::Error{})};
            if (!raw || !target || !revision) {
                return std::unexpected(unexpected_answer("files.send"));
            }
            decoded.sent.push_back(SentFile{
                .raw_path = std::move(*raw), .target = std::move(*target), .revision = *revision});
        }
        for (const auto& item : result.value("failed", Json::array())) {
            auto raw = path(item, "path");
            if (!raw) {
                return std::unexpected(unexpected_answer("files.send"));
            }
            decoded.failed.push_back(SendFailure{.raw_path = std::move(*raw),
                                                 .reason = item.value("reason", std::string{})});
        }
        return decoded;
    });
}

core::Result<std::string> RemoteFileWork::outbox(const std::vector<std::string>& folders) {
    auto answer = requests::call(client(), "files.outbox", Json{{"folders", folders}});
    if (!answer) {
        return std::unexpected(std::move(answer.error()));
    }
    const auto path = answer->find("path");
    auto raw = path != answer->end() && path->is_string()
                   ? protocol::decode_raw_path(path->get<std::string>())
                   : core::Result<std::string>{std::unexpected(core::Error{})};
    if (!raw) {
        return std::unexpected(unexpected_answer("files.outbox"));
    }
    return raw;
}

core::Result<void> RemoteFileWork::release_sent(const std::vector<std::string>& raw_paths) {
    auto encoded = Json::array();
    for (const auto& path : raw_paths) {
        encoded.push_back(protocol::encode_raw_path(path));
    }
    return requests::acknowledge(
        requests::call(client(), "files.release_sent", Json{{"paths", std::move(encoded)}}));
}

core::Result<void> RemoteFileWork::unreceive(const std::string& raw_path,
                                             const core::LocalSourceRevision& revision) {
    return requests::acknowledge(requests::call(
        client(), "files.unreceive",
        Json{{"path", protocol::encode_raw_path(raw_path)}, {"revision", wire::encode(revision)}}));
}

core::Result<void> RemoteFileWork::download_original(const std::string& raw_path,
                                                     const std::filesystem::path& to,
                                                     const core::CancellationToken& cancellation) {
    auto ticket =
        requests::call(client(), "streams.ticket",
                       Json{{"path", protocol::encode_raw_path(raw_path)}, {"format", "original"}});
    if (!ticket) {
        return std::unexpected(std::move(ticket.error()));
    }
    if (!ticket->contains("port") || !ticket->at("port").is_number_integer() ||
        !ticket->contains("query") || !ticket->at("query").is_string()) {
        return std::unexpected(unexpected_answer("a download ticket"));
    }
    // The stream port is beside the one this connection uses; an engine
    // reached through its socket is this machine's.
    auto host = link_->endpoint.host.empty() ? std::string{"127.0.0.1"} : link_->endpoint.host;
    if (host.find(':') != std::string::npos) {
        host = "[" + host + "]";
    }
    const auto url = "http://" + host + ":" + std::to_string(ticket->at("port").get<int>()) +
                     "/stream?" + ticket->at("query").get<std::string>();

    auto part = to;
    part += ".part";
    struct Close {
        void operator()(std::FILE* open) const { static_cast<void>(std::fclose(open)); }
    };
    std::unique_ptr<std::FILE, Close> file{std::fopen(part.c_str(), "wb")};
    if (!file) {
        return core::fail(core::ErrorCode::io, "could not create " + part.string());
    }
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl{curl_easy_init(), curl_easy_cleanup};
    if (!curl) {
        return core::fail(core::ErrorCode::backend, "curl did not start");
    }
    Download download{.file = file.get(), .cancellation = &cancellation};
    curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_PROTOCOLS_STR, "http");
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, write_download);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &download);
    curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT_MS, 10'000L);
    curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl.get(), CURLOPT_XFERINFOFUNCTION, stop_download);
    curl_easy_setopt(curl.get(), CURLOPT_XFERINFODATA, &download);
    const auto performed = curl_easy_perform(curl.get());
    long status = 0;
    curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status);
    const auto closed = std::fclose(file.release()) == 0;
    std::error_code ignored;
    if (cancellation.is_cancellation_requested()) {
        std::filesystem::remove(part, ignored);
        return core::fail(core::ErrorCode::cancelled, "the download was cancelled");
    }
    if (performed != CURLE_OK || status != 200 || !closed) {
        std::filesystem::remove(part, ignored);
        return core::fail(core::ErrorCode::io,
                          performed != CURLE_OK ? std::string{"the engine could not be reached: "} +
                                                      curl_easy_strerror(performed)
                                                : "the engine answered " + std::to_string(status));
    }
    std::error_code renamed;
    std::filesystem::rename(part, to, renamed);
    if (renamed) {
        std::filesystem::remove(part, ignored);
        return core::fail(core::ErrorCode::io, renamed.message());
    }
    return {};
}

core::Result<void> RemoteFileWork::set_rating_tags(const bool write_tags) {
    return requests::acknowledge(
        requests::call(client(), "ratings.set_tags", Json{{"write_tags", write_tags}}));
}

core::Result<void> RemoteFileWork::set_rating_scale(const std::string& scale) {
    return requests::acknowledge(
        requests::call(client(), "ratings.set_tags", Json{{"rating_scale", scale}}));
}

core::Result<void> RemoteFileWork::set_rating_backup_tag(const std::string& tag) {
    return requests::acknowledge(
        requests::call(client(), "ratings.set_tags", Json{{"backup_tag", tag}}));
}

namespace {

[[nodiscard]] core::Result<RemoteFileWork::BackupLocation> location_from(const Json& answer) {
    const auto decoded = [&answer](const char* key) -> std::string {
        const auto found = answer.find(key);
        if (found == answer.end() || !found->is_string()) {
            return {};
        }
        auto raw = protocol::decode_raw_path(found->get<std::string>());
        return raw ? std::move(*raw) : std::string{};
    };
    if (!answer.is_object() || !answer.contains("place")) {
        return std::unexpected(unexpected_answer("where undo copies are kept"));
    }
    return RemoteFileWork::BackupLocation{.place = answer.value("place", std::string{}),
                                          .folder = decoded("folder"),
                                          .kept_in = decoded("kept_in")};
}

} // namespace

namespace {

[[nodiscard]] RemoteFileWork::PlaylistFolder playlist_folder_from(const Json& answer) {
    const auto decoded = [&answer](const char* key) {
        const auto found = answer.find(key);
        if (found == answer.end() || !found->is_string()) {
            return std::string{};
        }
        auto raw = protocol::decode_raw_path(found->get<std::string>());
        return raw ? std::move(*raw) : std::string{};
    };
    return RemoteFileWork::PlaylistFolder{.folder = decoded("folder"),
                                          .default_folder = decoded("default"),
                                          .chosen = decoded("chosen"),
                                          .style = answer.value("style", std::string{"root"})};
}

} // namespace

core::Result<RemoteFileWork::PlaylistFolder> RemoteFileWork::playlist_folder() {
    auto answer = requests::call(client(), "playlists.folder");
    if (!answer) {
        return std::unexpected(std::move(answer.error()));
    }
    return playlist_folder_from(*answer);
}

core::Result<RemoteFileWork::PlaylistFolder>
RemoteFileWork::set_playlist_folder(const std::optional<std::string>& folder,
                                    const std::optional<std::string>& style) {
    Json params = Json::object();
    if (folder) {
        params["folder"] = protocol::encode_raw_path(*folder);
    }
    if (style) {
        params["style"] = *style;
    }
    // The lists are written to a new folder, and its files read.
    auto answer = requests::call(client(), "playlists.set_folder", params, std::chrono::minutes{5});
    if (!answer) {
        return std::unexpected(std::move(answer.error()));
    }
    return playlist_folder_from(*answer);
}

core::Result<RemoteFileWork::BackupLocation> RemoteFileWork::backup_location() {
    auto answer = requests::call(client(), "backups.location");
    if (!answer) {
        return std::unexpected(std::move(answer.error()));
    }
    return location_from(*answer);
}

core::Result<RemoteFileWork::BackupLocation>
RemoteFileWork::set_backup_location(const std::string& place, const std::string& folder) {
    Json params{{"place", place}};
    if (place == "folder") {
        params["folder"] = protocol::encode_raw_path(folder);
    }
    // Every undo copy there may be moved, some copied across a network.
    auto answer =
        requests::call(client(), "backups.set_location", params, std::chrono::minutes{30});
    if (!answer) {
        return std::unexpected(std::move(answer.error()));
    }
    return location_from(*answer);
}

core::Result<void>
RemoteFileWork::release_undo_copies(const std::span<const operations::UndoRequest> requests) {
    if (requests.empty()) {
        return {};
    }
    // Each copy checked and deleted: on a NAS, a while for a big batch.
    return requests::acknowledge(requests::call(client(), "backups.release",
                                                Json{{"operations", wire::encode(requests)}},
                                                std::chrono::minutes{10}));
}

namespace {

[[nodiscard]] core::Result<std::vector<persistence::SavedDestinationProfile>>
destinations_of(const core::Result<Json>& answer) {
    if (!answer) {
        return std::unexpected(answer.error());
    }
    const auto listed = answer->find("destinations");
    if (listed == answer->end() || !listed->is_array()) {
        return std::unexpected(unexpected_answer("the destinations"));
    }
    std::vector<persistence::SavedDestinationProfile> result;
    for (const auto& value : *listed) {
        auto destination = wire::decode_saved_destination(value);
        if (!destination) {
            return std::unexpected(std::move(destination.error()));
        }
        result.push_back(std::move(*destination));
    }
    return result;
}

} // namespace

core::Result<std::vector<persistence::SavedDestinationProfile>> RemoteFileWork::destinations() {
    return destinations_of(requests::call(client(), "destinations.list"));
}

core::Result<void>
RemoteFileWork::save_destination(const persistence::SavedDestinationProfile& destination) {
    auto saved = destinations_of(requests::call(client(), "destinations.save",
                                                Json{{"destination", wire::encode(destination)}}));
    if (!saved) {
        return std::unexpected(std::move(saved.error()));
    }
    return {};
}

core::Result<void> RemoteFileWork::remove_destination(const core::StableId& id) {
    auto removed = destinations_of(
        requests::call(client(), "destinations.remove", Json{{"id", id.to_string()}}));
    if (!removed) {
        return std::unexpected(std::move(removed.error()));
    }
    return {};
}

core::Result<std::vector<std::string>>
RemoteFileWork::missing(const std::vector<std::string>& paths) {
    if (paths.empty()) {
        return std::vector<std::string>{};
    }
    return requests::batches<std::vector<std::string>>(
        client(), {"files.missing", "paths", "missing", requests::Rows::subset, 2'000}, paths, {},
        protocol::encode_raw_path, [](auto& gone, const Json& value) {
            if (!value.is_string()) {
                return false;
            }
            auto raw = protocol::decode_raw_path(value.get_ref<const std::string&>());
            if (!raw) {
                return false;
            }
            gone.push_back(std::move(*raw));
            return true;
        });
}

core::Result<std::vector<std::optional<RemoteFileWork::Moved>>> RemoteFileWork::resolve_moves(
    const std::vector<std::pair<std::string, core::LocalSourceRevision>>& sources) {
    using Moves = std::vector<std::optional<Moved>>;
    if (sources.empty()) {
        return Moves{};
    }
    return requests::batches<Moves>(
        client(), {"catalogue.resolve_moves", "items", "items", requests::Rows::ordered, 2'000},
        sources, {},
        [](const auto& source) {
            return Json{{"path", protocol::encode_raw_path(source.first)},
                        {"revision", wire::describe_revision(source.second)}};
        },
        [&sources](Moves& moved, const Json& item) {
            const auto found = item.find("moved");
            if (found == item.end() || !item.contains("path") ||
                item.at("path") != protocol::encode_raw_path(sources[moved.size()].first)) {
                return false;
            }
            if (found->is_null()) {
                moved.emplace_back(std::nullopt);
                return true;
            }
            const auto revision = wire::described_revision(*found);
            const auto path = found->find("path");
            if (!revision || path == found->end() || !path->is_string()) {
                return false;
            }
            auto raw = protocol::decode_raw_path(path->get_ref<const std::string&>());
            if (!raw) {
                return false;
            }
            moved.emplace_back(Moved{.raw_path = std::move(*raw), .revision = *revision});
            return true;
        });
}

core::Result<RemoteFileWork::FolderListing> RemoteFileWork::folders(const std::string& path,
                                                                    const bool links) {
    Json params = Json::object();
    if (!path.empty()) {
        params["path"] = protocol::encode_raw_path(path);
    }
    if (links) {
        params["links"] = true;
    }
    auto answer = requests::call(client(), "folders.list", params);
    if (!answer) {
        return std::unexpected(std::move(answer.error()));
    }
    const auto decoded = [](const Json& value) -> std::optional<std::string> {
        if (!value.is_string()) {
            return std::nullopt;
        }
        auto raw = protocol::decode_raw_path(value.get<std::string>());
        return raw ? std::optional{std::move(*raw)} : std::nullopt;
    };
    FolderListing listing;
    auto here = decoded(answer->value("path", Json()));
    if (!here || !answer->contains("folders") || !answer->at("folders").is_array()) {
        return std::unexpected(unexpected_answer("a folder listing"));
    }
    listing.path = std::move(*here);
    listing.parent = decoded(answer->value("parent", Json()));
    for (const auto& name : answer->at("folders")) {
        if (auto folder = decoded(name)) {
            listing.folders.push_back(std::move(*folder));
        }
    }
    for (const auto& name : answer->value("linked", Json::array())) {
        if (auto folder = decoded(name)) {
            listing.linked.push_back(std::move(*folder));
        }
    }
    listing.home = decoded(answer->value("home", Json())).value_or(std::string{});
    for (const auto& root : answer->value("roots", Json::array())) {
        if (auto folder = decoded(root)) {
            listing.roots.push_back(std::move(*folder));
        }
    }
    return listing;
}

core::Result<std::string> RemoteFileWork::make_folder(const std::string& path,
                                                      const std::string& name) {
    auto answer = requests::call(client(), "folders.make",
                                 Json{{"path", protocol::encode_raw_path(path)}, {"name", name}});
    if (!answer) {
        return std::unexpected(std::move(answer.error()));
    }
    auto made = protocol::decode_raw_path(answer->value("path", std::string{}));
    if (!made) {
        return std::unexpected(unexpected_answer("a folder made"));
    }
    return std::move(*made);
}

core::Result<std::vector<std::optional<std::string>>>
RemoteFileWork::folder_tops(const std::vector<std::string>& folders) {
    auto listed = Json::array();
    for (const auto& folder : folders) {
        listed.push_back(protocol::encode_raw_path(folder));
    }
    auto answer = requests::call(client(), "folders.tops", Json{{"folders", std::move(listed)}});
    if (!answer) {
        return std::unexpected(std::move(answer.error()));
    }
    std::vector<std::optional<std::string>> tops;
    for (const auto& given : answer->value("tops", Json::array())) {
        auto& top = tops.emplace_back();
        if (given.is_string()) {
            auto folder = protocol::decode_raw_path(given.get<std::string>());
            if (!folder) {
                return std::unexpected(std::move(folder.error()));
            }
            top = std::move(*folder);
        }
    }
    if (tops.size() != folders.size()) {
        return std::unexpected(unexpected_answer("the folders to keep"));
    }
    return tops;
}

core::Result<Json> RemoteFileWork::interrupted() {
    return requests::call(client(), "metadata.interrupted");
}

bool RemoteFileWork::reached() {
    {
        const std::lock_guard guard{link_->mutex};
        if (reached_) {
            return true;
        }
    }
    // An engine that is not reachable now may be later, and is asked again
    // then.
    if (!interrupted()) {
        return false;
    }
    const std::lock_guard guard{link_->mutex};
    reached_ = true;
    return true;
}

} // namespace trackknife::engine
