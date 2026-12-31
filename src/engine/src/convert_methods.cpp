// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/convert/preset.hpp"
#include "trackknife/convert/scan.hpp"
#include "trackknife/core/stable_id.hpp"
#include "trackknife/engine/convert_wire.hpp"
#include "trackknife/engine/job_methods.hpp"
#include "trackknife/engine/local_catalogue.hpp"
#include "trackknife/engine/workspace.hpp"
#include "trackknife/metadata/local_reader.hpp"
#include "trackknife/operations/output_path_plan.hpp"
#include "trackknife/protocol/message.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <filesystem>
#include <format>
#include <map>
#include <set>
#include <thread>

namespace trackknife::engine {
namespace {

using protocol::Json;

[[nodiscard]] core::Error bad_params(std::string message, std::string member) {
    return core::Error{.code = core::ErrorCode::invalid_argument,
                       .message = std::move(message),
                       .context = {{.key = "param", .value = std::move(member)}}};
}

// What a folder holds for music: the formats the library takes.
[[nodiscard]] bool audio_file(const std::filesystem::path& path) {
    static const std::vector<std::string> extensions{
        ".flac", ".mp3", ".m4a",  ".mp4", ".aac", ".ogg", ".oga", ".opus", ".wv",
        ".wav",  ".aif", ".aiff", ".ape", ".mpc", ".tta", ".wma", ".dsf",  ".dff"};
    auto extension = path.extension().string();
    std::ranges::transform(extension, extension.begin(), [](const unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return std::ranges::contains(extensions, extension);
}

// What a conversion is called in its original's folder -- `stem` with the
// preset's extension, or, that being the original itself or taken, the
// preset's name added: "01 Song (FLAC 16-44).flac", and a number where that is
// taken too. What is there is never replaced, nor one this job makes
// (`planned`).
[[nodiscard]] std::string beside_name(const std::filesystem::path& folder, const std::string& stem,
                                      const convert::EncoderPreset& preset,
                                      std::set<std::string>& planned) {
    const auto extension = "." + preset.file_extension;
    std::error_code looked;
    const auto free = [&](const std::filesystem::path& candidate) {
        return !planned.contains(candidate.native()) && !std::filesystem::exists(candidate, looked);
    };
    auto named = stem;
    named.append(" (").append(preset.display_name).append(")");
    std::ranges::replace(named, '/', '-');
    auto candidate = folder / (stem + extension);
    for (int number = 1; !free(candidate); ++number) {
        candidate = folder / (number == 1 ? std::format("{}{}", named, extension)
                                          : std::format("{} {}{}", named, number, extension));
    }
    planned.insert(candidate.native());
    return candidate.filename().native();
}

// A part's own name, with room left for what beside_name adds to it.
[[nodiscard]] std::string part_stem(const ConvertTrack& track, const bool shared) {
    const auto file = std::filesystem::path{track.raw_path}.stem().native();
    auto name = operations::part_basename(track.tags, file, shared);
    std::ranges::replace_if(name, [](const char c) { return c == '/' || c == '\0'; }, '-');
    if (constexpr std::size_t longest = 160U; name.size() > longest) {
        auto end = longest;
        while (end > 0U && (static_cast<unsigned char>(name[end]) & 0xC0U) == 0x80U) {
            --end;
        }
        name.resize(end);
    }
    return name;
}

// Where the conversions a client holds under this id are. Nothing for what is
// no id: it names a folder.
[[nodiscard]] std::optional<std::filesystem::path>
held_folder(const std::filesystem::path& directory, const Json& params) {
    const auto held = params.find("held");
    if (held == params.end() || !held->is_string()) {
        return std::nullopt;
    }
    const auto id = core::StableId::parse(held->get<std::string>());
    return id ? std::optional{directory / id->to_string()} : std::nullopt;
}

struct ConvertRequest {
    std::vector<std::string> paths;
    std::string to;
    // These instead, converted into this folder of the engine's own, for the
    // client that names it to put in place -- the tagger's Convert step.
    std::optional<std::filesystem::path> held;
    std::vector<ConvertTrack> tracks;
    // The naming layout itself, as the asker holds it -- an engine
    // keeps none; none keeps the files' places below the music folder.
    std::optional<operations::OutputLayoutProfile> layout;
    convert::EncoderPreset preset;
    convert::ConversionGainMode gain{convert::ConversionGainMode::none};
    bool artwork{true};
    std::uint32_t artwork_edge{1000U};
    bool dry_run{false};
};

[[nodiscard]] core::Result<ConvertRequest> request_of(const Json& params,
                                                      const std::filesystem::path& directory) {
    ConvertRequest request;
    const auto* const listed = params.contains("held") ? "tracks" : "paths";
    const auto sources = params.find(listed);
    if (sources == params.end() || !sources->is_array() || sources->empty() ||
        sources->size() > 100'000) {
        return std::unexpected(
            bad_params(std::format("between 1 and 100000 {} are required", listed), listed));
    }
    if (params.contains("held")) {
        for (const auto& encoded : *sources) {
            auto track = decode_convert_track(encoded);
            if (!track) {
                return std::unexpected(std::move(track.error()));
            }
            request.tracks.push_back(std::move(*track));
        }
        request.held = held_folder(directory, params);
        std::error_code looked;
        if (!request.held || std::filesystem::exists(*request.held, looked)) {
            return std::unexpected(bad_params("held is a new id", "held"));
        }
        if (params.contains("to") || params.contains("layout")) {
            return std::unexpected(
                bad_params("held conversions are put in place later; no to or layout", "held"));
        }
    } else {
        for (const auto& encoded : *sources) {
            auto raw = encoded.is_string()
                           ? protocol::decode_raw_path(encoded.get<std::string>())
                           : core::Result<std::string>{std::unexpected(core::Error{})};
            if (!raw) {
                return std::unexpected(bad_params("a path is not an encoded path", "paths"));
            }
            request.paths.push_back(std::move(*raw));
        }
        auto to = protocol::decode_raw_path(params.value("to", std::string{}));
        if (!to || !std::filesystem::path{*to}.is_absolute()) {
            return std::unexpected(bad_params("to is an absolute folder, an encoded path", "to"));
        }
        request.to = std::filesystem::path{*to}.lexically_normal().native();
        while (request.to.size() > 1U && request.to.ends_with('/')) {
            request.to.pop_back();
        }
    }
    if (const auto layout = params.find("layout"); layout != params.end() && !layout->is_null()) {
        if (!layout->is_object() || !layout->contains("basename") ||
            !(*layout)["basename"].is_string() ||
            (layout->contains("directory") && !(*layout)["directory"].is_string())) {
            return std::unexpected(
                bad_params("layout is {directory, basename}, two expressions", "layout"));
        }
        operations::OutputLayoutProfile profile;
        profile.name = layout->value("name", std::string{"layout"});
        profile.relative_directory_expression = layout->value("directory", std::string{});
        profile.basename_expression = (*layout)["basename"].get<std::string>();
        if (profile.basename_expression.empty()) {
            return std::unexpected(bad_params("a layout names its files", "layout"));
        }
        request.layout = std::move(profile);
    }
    // The preset itself, as the asker holds it, or a built-in's id.
    std::optional<convert::EncoderPreset> preset;
    if (const auto encoder = params.find("encoder"); encoder != params.end()) {
        if (params.contains("preset")) {
            return std::unexpected(bad_params("an encoder or a preset, not both", "encoder"));
        }
        auto decoded = decode_encoder_preset(*encoder);
        if (!decoded) {
            return std::unexpected(std::move(decoded.error()));
        }
        preset = std::move(*decoded);
    } else {
        preset = convert::find_encoder_preset(params.value("preset", std::string{"opus-192"}));
    }
    if (!preset) {
        return std::unexpected(bad_params("there is no such preset (convert.presets)", "preset"));
    }
    if (const auto here = convert::probe_encoder_preset(*preset); !here.available) {
        return core::fail(core::ErrorCode::unsupported,
                          preset->display_name +
                              " cannot be made by this engine's FFmpeg: " + here.detail,
                          {{.key = "param", .value = "preset"}});
    }
    request.preset = *preset;
    const auto gain = params.value("gain", std::string{"none"});
    if (gain == "track") {
        request.gain = convert::ConversionGainMode::track;
    } else if (gain == "album") {
        request.gain = convert::ConversionGainMode::album;
    } else if (gain != "none") {
        return std::unexpected(bad_params("gain is none, track or album", "gain"));
    }
    request.artwork = params.value("artwork", true);
    // The embedded-cover limit of the asker's Cover settings; 0
    // carries covers as they are.
    request.artwork_edge = params.value("artwork_edge", std::uint32_t{1000U});
    request.dry_run = params.value("dry_run", false);
    return request;
}

} // namespace

void register_convert_methods(protocol::Dispatcher& dispatcher,
                              const std::filesystem::path& directory) {
    dispatcher.on("convert.discard", [directory](const Json& params) -> core::Result<Json> {
        const auto folder = held_folder(directory, params);
        if (!folder) {
            return std::unexpected(bad_params("the id held is required", "held"));
        }
        std::error_code error;
        std::filesystem::remove_all(*folder, error);
        if (error) {
            return core::fail(core::ErrorCode::io,
                              "the conversions could not be removed: " + error.message());
        }
        return Json::object();
    });
    dispatcher.on("convert.presets", [](const Json&) -> core::Result<Json> {
        auto presets = Json::array();
        for (const auto& preset : convert::builtin_encoder_presets()) {
            const auto here = convert::probe_encoder_preset(preset);
            presets.push_back(Json{{"id", preset.id},
                                   {"name", preset.display_name},
                                   {"extension", preset.file_extension},
                                   {"available", here.available},
                                   {"detail", here.detail}});
        }
        return Json{{"presets", std::move(presets)}};
    });
}

void register_convert_jobs(JobCatalog& jobs, LocalCatalogue& catalogue,
                           const std::filesystem::path& directory) {
    using Work = core::Result<JobRegistry::Work>;
    jobs.on("convert.apply", [&catalogue, directory](const Json& params) -> Work {
        auto request = request_of(params, directory);
        if (!request) {
            return std::unexpected(std::move(request.error()));
        }
        auto layout = request->layout;
        std::vector<std::string> roots;
        if (!layout && !request->held) {
            if (auto known = catalogue.roots()) {
                for (const auto& root : *known) {
                    roots.push_back(
                        std::filesystem::path{root.raw_path}.lexically_normal().native());
                }
            }
        }
        return [request = std::move(*request), layout = std::move(layout),
                roots = std::move(roots)](const core::CancellationToken& token,
                                          const JobRegistry::Reporter& report) mutable {
            Json problems = Json::array();
            // Held only once all of them are made; until then, whatever ends
            // this leaves nothing behind.
            struct Held {
                std::optional<std::filesystem::path> folder;
                ~Held() {
                    if (folder) {
                        std::error_code ignored;
                        std::filesystem::remove_all(*folder, ignored);
                    }
                }
            } unfinished{.folder = request.held};
            // The files, and the audio files in the folders.
            std::vector<std::string> sources;
            for (const auto& path : request.paths) {
                std::error_code looked;
                if (std::filesystem::is_directory(path, looked)) {
                    for (auto entry = std::filesystem::recursive_directory_iterator(
                             path, std::filesystem::directory_options::skip_permission_denied,
                             looked);
                         !looked && entry != std::filesystem::recursive_directory_iterator{};
                         entry.increment(looked)) {
                        if (entry->is_regular_file() && audio_file(entry->path())) {
                            sources.push_back(entry->path().native());
                        }
                    }
                } else {
                    sources.push_back(path);
                }
            }
            std::ranges::sort(sources);
            sources.erase(std::ranges::unique(sources).begin(), sources.end());
            const auto root_of = [&roots](const std::string& path) {
                std::string found;
                for (const auto& candidate : roots) {
                    if ((path.starts_with(candidate + "/") || candidate == "/") &&
                        candidate.size() > found.size()) {
                        found = candidate;
                    }
                }
                return found;
            };
            // Read here, and planned as the converter window plans
            // them: a plan for each music folder when mirroring.
            std::map<std::string, std::vector<operations::OutputPathPlanningItem>> groups;
            std::vector<metadata::MetadataDocument> documents;
            std::vector<convert::ConversionScanItem> work;
            // Held: each track in the order asked, a part of a file with the
            // tags it was given. Files of one name in different folders are
            // kept apart; parts of several files in one folder say which.
            std::set<std::string> beside_targets;
            std::map<std::string, std::size_t> held_folders;
            std::map<std::string, std::set<std::string>> parted;
            const auto folder_of = [](const ConvertTrack& track) {
                return std::filesystem::path{track.raw_path}.parent_path();
            };
            for (const auto& track : request.tracks) {
                if (track.part()) {
                    parted[folder_of(track).native()].insert(track.raw_path);
                }
            }
            for (auto& track : request.tracks) {
                if (token.is_cancellation_requested()) {
                    return Json{{"error", Json{{"message", "stopped"}}}};
                }
                if (!track.part()) {
                    auto read = metadata::read_local_metadata(track.raw_path, token);
                    if (!read) {
                        problems.push_back(protocol::displayable_text(track.raw_path) + ": " +
                                           read.error().message);
                        continue;
                    }
                    track.tags = std::move(read->document);
                }
                const auto folder = folder_of(track);
                const auto stem = track.part()
                                      ? part_stem(track, parted[folder.native()].size() > 1U)
                                      : std::filesystem::path{track.raw_path}.stem().native();
                const auto number =
                    held_folders.try_emplace(folder.native(), held_folders.size()).first->second;
                const auto target = *request.held / std::to_string(number) /
                                    beside_name(folder, stem, request.preset, beside_targets);
                work.push_back(convert::ConversionScanItem{.item_index = work.size(),
                                                           .source_raw_path = track.raw_path,
                                                           .selection = track.selection,
                                                           .range = track.range,
                                                           .destination_raw_path = target.native(),
                                                           .metadata = std::move(track.tags)});
            }
            for (const auto& path : sources) {
                if (token.is_cancellation_requested()) {
                    return Json{{"error", Json{{"message", "stopped"}}}};
                }
                auto read = metadata::read_local_metadata(path, token);
                if (!read) {
                    problems.push_back(protocol::displayable_text(path) + ": " +
                                       read.error().message);
                    continue;
                }
                const auto group = layout ? std::string{} : root_of(path);
                if (!layout && group.empty()) {
                    problems.push_back(protocol::displayable_text(path) +
                                       ": not in a music folder; name a layout");
                    continue;
                }
                groups[group].push_back(
                    operations::OutputPathPlanningItem{.item_index = documents.size(),
                                                       .source_raw_path = path,
                                                       .source_revision = read->source_revision,
                                                       .final_metadata = read->document});
                documents.push_back(std::move(read->document));
            }
            std::size_t passed = 0;
            for (auto& [group, items] : groups) {
                auto used = layout.value_or(
                    operations::OutputLayoutProfile{.schema_version = 1U,
                                                    .name = "mirror",
                                                    .dialect = {},
                                                    .relative_directory_expression = "%directory%",
                                                    .basename_expression = "%filename%",
                                                    .sanitization_policy = {"linux", 1U}});
                operations::ConvertedPublicationPolicy converted{
                    .target_extension = request.preset.file_extension,
                    .mirror_source_root_raw_path = layout ? std::nullopt : std::optional{group}};
                auto planned = operations::plan_output_paths(
                    items, {.rename_files = true, .move_files = true}, std::move(used),
                    operations::DestinationProfile{
                        .schema_version = 1U,
                        .name = "convert",
                        .root_raw_path = request.to,
                        .containment_policy = {"lexical-beneath-root", 1U}},
                    {}, token, {}, converted);
                if (!planned) {
                    return Json{{"error", Json{{"message", planned.error().message}}}};
                }
                for (const auto& issue : planned->issues) {
                    problems.push_back(issue.message);
                }
                for (const auto& source : planned->sources) {
                    std::error_code looked;
                    if (std::filesystem::exists(source.target_raw_path, looked)) {
                        ++passed;
                        continue;
                    }
                    for (const auto item : source.item_indexes) {
                        work.push_back(convert::ConversionScanItem{
                            .item_index = item,
                            .source_raw_path = source.source_raw_path,
                            .selection = {},
                            .range = std::nullopt,
                            .destination_raw_path = source.target_raw_path,
                            .metadata = documents[item]});
                    }
                }
            }
            Json files = Json::array();
            if (request.dry_run) {
                for (const auto& item : work) {
                    files.push_back(
                        Json{{"source", protocol::encode_raw_path(item.source_raw_path)},
                             {"target", protocol::encode_raw_path(item.destination_raw_path)},
                             {"converted", false},
                             {"error", nullptr}});
                }
                return Json{{"result", Json{{"files", std::move(files)},
                                            {"passed", passed},
                                            {"problems", std::move(problems)}}}};
            }
            for (const auto& item : work) {
                std::error_code created;
                std::filesystem::create_directories(
                    std::filesystem::path{item.destination_raw_path}.parent_path(), created);
            }
            const auto hardware = std::thread::hardware_concurrency();
            report(Json{{"completed", 0}, {"total", work.size()}});
            auto scanned = convert::scan_conversion(
                work,
                {.preset = request.preset,
                 .maximum_parallelism =
                     std::max<std::size_t>(1U, hardware == 0U ? 2U : hardware / 2U),
                 // What the preset does to the signal.
                 .target_sample_rate = request.preset.target_sample_rate,
                 .sample_rate_cap = request.preset.sample_rate_cap,
                 .target_bit_depth = request.preset.target_bit_depth,
                 .keep_source_bit_depth = request.preset.keep_source_bit_depth,
                 .channel_policy = convert::ConversionChannelPolicy::keep,
                 .gain_mode = request.gain,
                 .gain_preamp_db = 0.0F,
                 .carry_artwork = request.artwork,
                 .lossy_artwork_edge = request.artwork_edge},
                [&report](const convert::ConversionScanProgress& progress) {
                    report(Json{{"completed", progress.completed_items},
                                {"total", progress.total_items}});
                },
                token);
            if (!scanned) {
                return Json{{"error", Json{{"message", scanned.error().message}}}};
            }
            bool all_made = problems.empty() && !token.is_cancellation_requested();
            for (const auto& item : scanned->items) {
                const bool made = item.state == convert::ConversionScanState::converted;
                all_made = all_made && made;
                files.push_back(
                    Json{{"source", protocol::encode_raw_path(item.source_raw_path)},
                         {"target", protocol::encode_raw_path(item.destination_raw_path)},
                         {"converted", made},
                         {"error", made || !item.issue ? Json() : Json(item.issue->message)}});
            }
            if (all_made) {
                unfinished.folder.reset();
            }
            return Json{{"result", Json{{"files", std::move(files)},
                                        {"passed", passed},
                                        {"problems", std::move(problems)}}}};
        };
    });
}

} // namespace trackknife::engine
