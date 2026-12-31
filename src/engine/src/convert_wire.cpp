// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/engine/convert_wire.hpp"

#include "trackknife/convert/preset.hpp"
#include "trackknife/engine/file_work_wire.hpp"

#include <utility>

namespace trackknife::engine {
namespace {

using protocol::Json;

// JSON integers can be signed or unsigned. Check before narrowing so a
// large value cannot wrap into the range of a valid encoder setting.
template <class T>
bool optional_integer(const Json& object, const char* key, std::optional<T>& into) {
    const auto field = object.find(key);
    if (field == object.end() || field->is_null())
        return true;
    if (field->is_number_unsigned()) {
        if (!std::in_range<T>(field->get<std::uint64_t>()))
            return false;
    } else if (!field->is_number_integer() || !std::in_range<T>(field->get<std::int64_t>())) {
        return false;
    }
    into = field->get<T>();
    return true;
}

} // namespace

Json encode_encoder_preset(const convert::EncoderPreset& preset) {
    Json value{{"id", preset.id},
               {"version", preset.version},
               {"name", preset.display_name},
               {"codec", preset.codec_name},
               {"container", preset.container_name},
               {"extension", preset.file_extension},
               {"lossless", preset.lossless},
               {"sample_format", preset.sample_format_hint},
               {"artwork", preset.carries_artwork},
               {"keep_source_bit_depth", preset.keep_source_bit_depth}};
    const auto put = [&value](const char* key, const auto& optional) {
        if (optional) {
            value[key] = *optional;
        }
    };
    put("bit_rate", preset.bit_rate);
    put("vbr_quality", preset.vbr_quality);
    put("sample_rate", preset.target_sample_rate);
    put("sample_rate_cap", preset.sample_rate_cap);
    put("bit_depth", preset.target_bit_depth);
    return value;
}

core::Result<convert::EncoderPreset> decode_encoder_preset(const Json& value) {
    const auto invalid = [](std::string message) {
        return core::fail(core::ErrorCode::invalid_argument, std::move(message),
                          {{"param", "encoder"}});
    };
    if (!value.is_object())
        return invalid("encoder is an encoder preset, an object");

    convert::EncoderPreset preset;
    try {
        preset.id = value.value("id", std::string{});
        preset.display_name = value.value("name", std::string{});
        preset.codec_name = value.value("codec", std::string{});
        preset.container_name = value.value("container", std::string{});
        preset.file_extension = value.value("extension", std::string{});
        preset.sample_format_hint = value.value("sample_format", std::string{});
        preset.lossless = value.value("lossless", false);
        preset.carries_artwork = value.value("artwork", true);
        preset.keep_source_bit_depth = value.value("keep_source_bit_depth", false);
    } catch (const Json::type_error&) {
        return invalid("an encoder preset has a field of the wrong type");
    }
    std::optional<int> version;
    if (!optional_integer(value, "version", version) ||
        !optional_integer(value, "bit_rate", preset.bit_rate) ||
        !optional_integer(value, "vbr_quality", preset.vbr_quality) ||
        !optional_integer(value, "sample_rate", preset.target_sample_rate) ||
        !optional_integer(value, "sample_rate_cap", preset.sample_rate_cap) ||
        !optional_integer(value, "bit_depth", preset.target_bit_depth))
        return invalid("an encoder preset has an invalid integer");
    preset.version = version.value_or(1);
    if (auto valid = convert::validate_encoder_preset(preset); !valid)
        return std::unexpected(std::move(valid.error()).with_context("param", "encoder"));
    return preset;
}

Json encode_convert_track(const ConvertTrack& track) {
    Json value{{"path", protocol::encode_raw_path(track.raw_path)}};
    if (track.part()) {
        wire::put_part(value, track.selection, track.range);
        value["tags"] = wire::encode(track.tags);
    }
    return value;
}

core::Result<ConvertTrack> decode_convert_track(const Json& value) {
    const auto invalid = [](std::string message) {
        return core::fail(core::ErrorCode::invalid_argument, std::move(message),
                          {{"param", "tracks"}});
    };
    const auto path = value.is_object() ? value.find("path") : value.end();
    if (path == value.end() || !path->is_string()) {
        return invalid("a track is {path, ...}");
    }
    auto raw = protocol::decode_raw_path(path->get<std::string>());
    if (!raw) {
        return invalid("a path is not an encoded path");
    }
    ConvertTrack track{.raw_path = std::move(*raw), .selection = {}, .range = {}, .tags = {}};
    if (auto part = wire::read_part(value, track.selection, track.range); !part) {
        return invalid(part.error().message);
    }
    const auto tags = value.find("tags");
    if (track.part() != (tags != value.end())) {
        return invalid("a part of a file is given its tags, and a whole file has its own");
    }
    if (track.part()) {
        auto decoded = wire::decode_document(*tags);
        if (!decoded) {
            return std::unexpected(std::move(decoded.error()).with_context("param", "tracks"));
        }
        track.tags = std::move(*decoded);
    }
    return track;
}

core::Result<ConvertedFiles> decode_converted_files(const Json& value) {
    const auto unexpected = [] {
        return core::fail(core::ErrorCode::backend, "convert.apply answered unexpectedly");
    };
    const auto files = value.find("files");
    if (!value.is_object() || files == value.end() || !files->is_array()) {
        return unexpected();
    }
    ConvertedFiles converted;
    for (const auto& file : *files) {
        if (!file.is_object()) {
            return unexpected();
        }
        auto source = protocol::decode_raw_path(file.value("source", std::string{}));
        auto target = protocol::decode_raw_path(file.value("target", std::string{}));
        if (!source || !target) {
            return unexpected();
        }
        const auto error = file.find("error");
        converted.files.push_back(
            ConvertedFile{.source_raw_path = std::move(*source),
                          .target_raw_path = std::move(*target),
                          .converted = file.value("converted", false),
                          .error = error != file.end() && error->is_string()
                                       ? std::optional{error->get<std::string>()}
                                       : std::nullopt});
    }
    converted.passed = value.value("passed", std::size_t{0U});
    if (const auto problems = value.find("problems");
        problems != value.end() && problems->is_array()) {
        for (const auto& problem : *problems) {
            if (problem.is_string()) {
                converted.problems.push_back(problem.get<std::string>());
            }
        }
    }
    return converted;
}

} // namespace trackknife::engine
