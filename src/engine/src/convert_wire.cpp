// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/engine/convert_wire.hpp"

#include <utility>

namespace trackknife::engine {
namespace {

using protocol::Json;

[[nodiscard]] core::Error invalid(std::string message) {
    return core::Error{.code = core::ErrorCode::invalid_argument,
                       .message = std::move(message),
                       .context = {{.key = "param", .value = "encoder"}}};
}

[[nodiscard]] std::optional<int> optional_int(const Json& object, const char* key) {
    const auto found = object.find(key);
    if (found == object.end() || found->is_null() || !found->is_number_integer()) {
        return std::nullopt;
    }
    return found->get<int>();
}

[[nodiscard]] bool text(const Json& object, const char* key, const std::size_t most,
                        std::string& into, const bool may_be_empty = false) {
    const auto found = object.find(key);
    if (found == object.end() || !found->is_string()) {
        return may_be_empty && found == object.end();
    }
    into = found->get<std::string>();
    return (may_be_empty || !into.empty()) && into.size() <= most;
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
    if (!value.is_object()) {
        return std::unexpected(invalid("encoder is an encoder preset, an object"));
    }
    convert::EncoderPreset preset;
    if (!text(value, "id", 128U, preset.id) || !text(value, "name", 1'024U, preset.display_name) ||
        !text(value, "codec", 128U, preset.codec_name) ||
        !text(value, "container", 128U, preset.container_name) ||
        !text(value, "extension", 32U, preset.file_extension) ||
        !text(value, "sample_format", 32U, preset.sample_format_hint, true)) {
        return std::unexpected(
            invalid("an encoder preset has an id, name, codec, container and extension"));
    }
    if (preset.file_extension.find_first_of("/.") != std::string::npos) {
        return std::unexpected(invalid("an encoder preset's extension has no separators"));
    }
    preset.version = optional_int(value, "version").value_or(1);
    preset.lossless = value.value("lossless", false);
    preset.carries_artwork = value.value("artwork", true);
    preset.keep_source_bit_depth = value.value("keep_source_bit_depth", false);
    if (const auto bit_rate = value.find("bit_rate");
        bit_rate != value.end() && bit_rate->is_number_integer()) {
        preset.bit_rate = bit_rate->get<std::int64_t>();
    }
    preset.vbr_quality = optional_int(value, "vbr_quality");
    preset.target_sample_rate = optional_int(value, "sample_rate");
    preset.sample_rate_cap = optional_int(value, "sample_rate_cap");
    preset.target_bit_depth = optional_int(value, "bit_depth");
    if (preset.version < 1) {
        return std::unexpected(invalid("an encoder preset's version starts at 1"));
    }
    if (preset.bit_rate && preset.vbr_quality) {
        return std::unexpected(invalid("an encoder preset has a bit rate or a VBR quality"));
    }
    if (preset.bit_rate && (*preset.bit_rate < 8'000 || *preset.bit_rate > 2'000'000)) {
        return std::unexpected(invalid("an encoder preset's bit rate is 8-2000 kbps"));
    }
    if (preset.vbr_quality && (*preset.vbr_quality < -2 || *preset.vbr_quality > 12)) {
        return std::unexpected(invalid("an encoder preset's VBR quality is -2 to 12"));
    }
    if (preset.target_sample_rate && preset.sample_rate_cap) {
        return std::unexpected(invalid("an encoder preset has a sample rate or a cap"));
    }
    for (const auto rate : {preset.target_sample_rate, preset.sample_rate_cap}) {
        if (rate && (*rate < 8'000 || *rate > 768'000)) {
            return std::unexpected(invalid("an encoder preset's sample rate is 8-768 kHz"));
        }
    }
    if (preset.target_bit_depth &&
        (preset.keep_source_bit_depth ||
         (*preset.target_bit_depth != 16 && *preset.target_bit_depth != 24))) {
        return std::unexpected(
            invalid("an encoder preset's bit depth is 16 or 24, or the source's kept"));
    }
    return preset;
}

core::Result<ConvertedFiles> decode_converted_files(const Json& value) {
    const auto unexpected = [] {
        return std::unexpected(core::Error{.code = core::ErrorCode::backend,
                                           .message = "convert.apply answered unexpectedly",
                                           .context = {}});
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
