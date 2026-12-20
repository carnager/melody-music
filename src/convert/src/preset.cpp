// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/convert/preset.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libswresample/swresample.h>
}

#include <optional>
#include <utility>

namespace trackknife::convert {

core::Result<void> validate_encoder_preset(const EncoderPreset& preset) {
    const auto invalid = [](std::string message) {
        return core::fail(core::ErrorCode::invalid_argument, std::move(message));
    };
    if (preset.id.empty() || preset.id.size() > 128U) {
        return invalid("Encoder preset identifiers must be 1-128 bytes");
    }
    if (preset.display_name.empty() || preset.display_name.size() > 1'024U) {
        return invalid("Encoder preset names must be 1-1024 bytes");
    }
    if (preset.codec_name.empty() || preset.codec_name.size() > 128U ||
        preset.container_name.empty() || preset.container_name.size() > 128U) {
        return invalid("Encoder preset codec and container names must be 1-128 bytes");
    }
    if (preset.file_extension.empty() || preset.file_extension.size() > 32U ||
        preset.file_extension.find_first_of("/.") != std::string::npos) {
        return invalid("Encoder preset extensions must be 1-32 bytes without separators");
    }
    if (preset.version < 1) {
        return invalid("Encoder preset versions start at 1");
    }
    if (preset.bit_rate && preset.vbr_quality) {
        return invalid("Encoder presets choose bit rate or VBR quality, never both");
    }
    if (preset.bit_rate && (*preset.bit_rate < 8'000 || *preset.bit_rate > 2'000'000)) {
        return invalid("Encoder preset bit rates must be 8-2000 kbps");
    }
    if (preset.vbr_quality && (*preset.vbr_quality < -2 || *preset.vbr_quality > 12)) {
        return invalid("Encoder preset VBR qualities must be between -2 and 12");
    }
    if (preset.sample_format_hint.size() > 32U) {
        return invalid("Encoder preset sample-format hints must be at most 32 bytes");
    }
    if (preset.target_sample_rate && preset.sample_rate_cap) {
        return invalid("Encoder presets choose a sample rate or a cap, never both");
    }
    for (const auto rate : {preset.target_sample_rate, preset.sample_rate_cap}) {
        if (rate && (*rate < 8'000 || *rate > 768'000)) {
            return invalid("Encoder preset sample rates must be 8-768 kHz");
        }
    }
    if (preset.target_bit_depth && preset.keep_source_bit_depth) {
        return invalid("Encoder presets choose a bit depth or keep the source's, never both");
    }
    if (preset.target_bit_depth && *preset.target_bit_depth != 16 &&
        *preset.target_bit_depth != 24) {
        return invalid("Encoder preset bit depths are 16 or 24");
    }
    return {};
}

const std::vector<EncoderPreset>& builtin_encoder_presets() {
    static const std::vector<EncoderPreset> presets{
        {
            .id = "wav",
            .version = 1,
            .display_name = "WAV (PCM 16-bit)",
            .codec_name = "pcm_s16le",
            .container_name = "wav",
            .file_extension = "wav",
            .lossless = true,
            .bit_rate = std::nullopt,
            .vbr_quality = std::nullopt,
            .sample_format_hint = "s16",
            .carries_artwork = false,
        },
        {
            .id = "flac",
            .version = 1,
            .display_name = "FLAC (lossless)",
            .codec_name = "flac",
            .container_name = "flac",
            .file_extension = "flac",
            .lossless = true,
            .bit_rate = std::nullopt,
            .vbr_quality = std::nullopt,
            .sample_format_hint = "s32",
        },
        {
            .id = "opus-192",
            .version = 1,
            .display_name = "Opus 192 kbps",
            .codec_name = "libopus",
            .container_name = "opus",
            .file_extension = "opus",
            .lossless = false,
            .bit_rate = 192'000,
            .vbr_quality = std::nullopt,
            .sample_format_hint = {},
        },
        {
            .id = "mp3-v0",
            .version = 1,
            .display_name = "MP3 V0",
            .codec_name = "libmp3lame",
            .container_name = "mp3",
            .file_extension = "mp3",
            .lossless = false,
            .bit_rate = std::nullopt,
            .vbr_quality = 0,
            .sample_format_hint = {},
        },
        {
            .id = "vorbis-q6",
            .version = 1,
            .display_name = "Ogg Vorbis q6",
            .codec_name = "libvorbis",
            .container_name = "ogg",
            .file_extension = "ogg",
            .lossless = false,
            .bit_rate = std::nullopt,
            .vbr_quality = 6,
            .sample_format_hint = {},
        },
    };
    return presets;
}

std::optional<EncoderPreset> find_encoder_preset(const std::string_view id) {
    for (const auto& preset : builtin_encoder_presets()) {
        if (preset.id == id) {
            return preset;
        }
    }
    return std::nullopt;
}

EncoderPresetAvailability probe_encoder_preset(const EncoderPreset& preset) {
    const auto* const codec = avcodec_find_encoder_by_name(preset.codec_name.c_str());
    if (codec == nullptr) {
        return {.available = false,
                .detail = "encoder " + preset.codec_name + " is not built into this FFmpeg"};
    }
    const auto* const muxer = av_guess_format(preset.container_name.c_str(), nullptr, nullptr);
    if (muxer == nullptr) {
        return {.available = false,
                .detail = "muxer " + preset.container_name + " is not built into this FFmpeg"};
    }
    return {.available = true, .detail = {}};
}

std::string conversion_backend_versions() {
    return "ffmpeg=" + std::string{av_version_info()} +
           ";libavcodec=" + std::to_string(avcodec_version()) +
           ";libavformat=" + std::to_string(avformat_version()) +
           ";libswresample=" + std::to_string(swresample_version());
}

} // namespace trackknife::convert
