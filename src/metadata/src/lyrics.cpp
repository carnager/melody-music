// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/metadata/lyrics.hpp"

#include "trackknife/core/local_sources.hpp"

#include <fileref.h>
#include <id3v2tag.h>
#include <mpegfile.h>
#include <synchronizedlyricsframe.h>
#include <tfile.h>
#include <tfilestream.h>
#include <tpropertymap.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <utility>

namespace trackknife::metadata {
namespace {

constexpr std::uintmax_t sidecar_limit = 1024U * 1024U;
constexpr std::size_t directory_limit = 10'000U;

[[nodiscard]] std::string_view trimmed(std::string_view text) {
    constexpr std::string_view space = " \t\r\n";
    const auto first = text.find_first_not_of(space);
    if (first == std::string_view::npos) {
        return {};
    }
    return text.substr(first, text.find_last_not_of(space) - first + 1U);
}

[[nodiscard]] bool digits(const std::string_view text) {
    return !text.empty() &&
           std::ranges::all_of(text, [](const char c) { return c >= '0' && c <= '9'; });
}

[[nodiscard]] std::int64_t number(const std::string_view text) {
    std::int64_t value = 0;
    std::from_chars(text.data(), text.data() + text.size(), value);
    return value;
}

// mm:ss, mm:ss.f, mm:ss.ff, mm:ss.fff, or mm:ss:ff; nullopt when it is none.
[[nodiscard]] std::optional<std::int64_t> timing(const std::string_view tag) {
    const auto colon = tag.find(':');
    if (colon == std::string_view::npos || !digits(tag.substr(0, colon))) {
        return std::nullopt;
    }
    auto rest = tag.substr(colon + 1U);
    const auto separator = rest.find_first_of(".:");
    const auto seconds = rest.substr(0, separator);
    if (!digits(seconds) || seconds.size() > 2U || number(seconds) >= 60) {
        return std::nullopt;
    }
    std::int64_t fraction_ms = 0;
    if (separator != std::string_view::npos) {
        const auto fraction = rest.substr(separator + 1U);
        if (!digits(fraction) || fraction.size() > 3U) {
            return std::nullopt;
        }
        fraction_ms = number(fraction);
        for (auto size = fraction.size(); size < 3U; ++size) {
            fraction_ms *= 10;
        }
    }
    return number(tag.substr(0, colon)) * 60'000 + number(seconds) * 1'000 + fraction_ms;
}

// The text without its word timings: <mm:ss.xx>.
[[nodiscard]] std::string without_word_timings(std::string_view text) {
    std::string result;
    while (!text.empty()) {
        const auto open = text.find('<');
        if (open == std::string_view::npos) {
            result.append(text);
            break;
        }
        const auto close = text.find('>', open);
        if (close == std::string_view::npos || !timing(text.substr(open + 1U, close - open - 1U))) {
            result.append(text.substr(0, open + 1U));
            text.remove_prefix(open + 1U);
            continue;
        }
        result.append(text.substr(0, open));
        text.remove_prefix(close + 1U);
    }
    return std::string{trimmed(result)};
}

[[nodiscard]] std::vector<std::string_view> lines_of(std::string_view text) {
    if (text.starts_with("\xEF\xBB\xBF")) {
        text.remove_prefix(3U);
    }
    std::vector<std::string_view> lines;
    while (!text.empty()) {
        const auto end = text.find('\n');
        auto line = text.substr(0, end);
        if (line.ends_with('\r')) {
            line.remove_suffix(1U);
        }
        lines.push_back(line);
        if (end == std::string_view::npos) {
            break;
        }
        text.remove_prefix(end + 1U);
    }
    return lines;
}

[[nodiscard]] std::string lower(std::string text) {
    for (auto& byte : text) {
        if (byte >= 'A' && byte <= 'Z') {
            byte = static_cast<char>(byte - 'A' + 'a');
        }
    }
    return text;
}

[[nodiscard]] std::optional<std::string> read_small_file(const std::filesystem::path& path) {
    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    if (error || size > sidecar_limit) {
        return std::nullopt;
    }
    std::string bytes(static_cast<std::size_t>(size), '\0');
    std::ifstream input{path, std::ios::binary};
    if (!input.read(bytes.data(), static_cast<std::streamsize>(bytes.size())) && !bytes.empty()) {
        return std::nullopt;
    }
    return bytes;
}

[[nodiscard]] bool valid_utf8(const std::string_view text) {
    std::size_t i = 0U;
    while (i < text.size()) {
        const auto byte = static_cast<unsigned char>(text[i]);
        std::size_t length = 0U;
        if (byte < 0x80U) {
            length = 1U;
        } else if ((byte & 0xE0U) == 0xC0U && byte >= 0xC2U) {
            length = 2U;
        } else if ((byte & 0xF0U) == 0xE0U) {
            length = 3U;
        } else if ((byte & 0xF8U) == 0xF0U && byte <= 0xF4U) {
            length = 4U;
        } else {
            return false;
        }
        if (i + length > text.size()) {
            return false;
        }
        for (std::size_t k = 1U; k < length; ++k) {
            if ((static_cast<unsigned char>(text[i + k]) & 0xC0U) != 0x80U) {
                return false;
            }
        }
        i += length;
    }
    return true;
}

// An .lrc that is not UTF-8 is, almost always, Latin-1 from an older tool.
[[nodiscard]] std::string as_utf8(std::string text) {
    if (valid_utf8(text)) {
        return text;
    }
    std::string converted;
    converted.reserve(text.size() * 2U);
    for (const char c : text) {
        const auto byte = static_cast<unsigned char>(c);
        if (byte < 0x80U) {
            converted.push_back(c);
        } else {
            converted.push_back(static_cast<char>(0xC0U | (byte >> 6U)));
            converted.push_back(static_cast<char>(0x80U | (byte & 0x3FU)));
        }
    }
    return converted;
}

[[nodiscard]] bool has_lines(const Lyrics& lyrics) {
    return std::ranges::any_of(lyrics.lines,
                               [](const LyricsLine& line) { return !line.text.empty(); });
}

} // namespace

Lyrics parse_lyrics(const std::string_view text) {
    Lyrics synced{.source = {}, .synced = true, .lines = {}, .declared_length_ms = {}};
    Lyrics plain;
    std::int64_t offset_ms = 0;
    std::optional<std::int64_t> declared_length_ms;
    for (const auto raw : lines_of(text)) {
        auto line = trimmed(raw);
        std::vector<std::int64_t> times;
        bool tagged = false;
        while (line.starts_with('[')) {
            const auto close = line.find(']');
            if (close == std::string_view::npos) {
                break;
            }
            const auto tag = line.substr(1U, close - 1U);
            if (const auto time = timing(tag)) {
                times.push_back(*time);
            } else if (const auto colon = tag.find(':');
                       colon != std::string_view::npos && colon > 0U &&
                       std::ranges::all_of(tag.substr(0, colon), [](const char c) {
                           return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
                       })) {
                const auto key = lower(std::string{tag.substr(0, colon)});
                if (key == "length") {
                    declared_length_ms = timing(trimmed(tag.substr(colon + 1U)));
                }
                if (key == "offset") {
                    auto value = trimmed(tag.substr(colon + 1U));
                    const bool negative = value.starts_with('-');
                    if (negative || value.starts_with('+')) {
                        value.remove_prefix(1U);
                    }
                    if (digits(value)) {
                        offset_ms = negative ? -number(value) : number(value);
                    }
                }
            } else {
                break;
            }
            tagged = true;
            line = trimmed(line.substr(close + 1U));
        }
        if (!times.empty()) {
            auto words = without_word_timings(line);
            for (const auto time : times) {
                synced.lines.push_back({.time_ms = time, .text = words});
            }
        } else if (!tagged) {
            plain.lines.push_back({.time_ms = std::nullopt, .text = std::string{line}});
        }
    }
    if (!synced.lines.empty()) {
        // A positive offset shows the lines sooner.
        for (auto& line : synced.lines) {
            line.time_ms = std::max<std::int64_t>(0, *line.time_ms - offset_ms);
        }
        std::ranges::stable_sort(synced.lines, {},
                                 [](const LyricsLine& line) { return *line.time_ms; });
        synced.declared_length_ms = declared_length_ms;
        return synced;
    }
    while (!plain.lines.empty() && plain.lines.back().text.empty()) {
        plain.lines.pop_back();
    }
    while (!plain.lines.empty() && plain.lines.front().text.empty()) {
        plain.lines.erase(plain.lines.begin());
    }
    return plain;
}

std::string clean_pasted_lyrics(const std::string_view text) {
    // Pass 1: normalise line separators, drop invisible formatting characters,
    // and turn Unicode / tab horizontal whitespace into ASCII spaces.
    std::string normalized;
    normalized.reserve(text.size());
    for (std::size_t i = 0U; i < text.size();) {
        const auto b0 = static_cast<unsigned char>(text[i]);
        if (b0 == '\r') {
            normalized.push_back('\n');
            if (i + 1U < text.size() && text[i + 1U] == '\n') {
                i += 2U;
            } else {
                ++i;
            }
            continue;
        }
        if (b0 == '\t') {
            normalized.push_back(' ');
            ++i;
            continue;
        }
        if (b0 == 0xC2U && i + 1U < text.size()) {
            const auto b1 = static_cast<unsigned char>(text[i + 1U]);
            if (b1 == 0xA0U) { // U+00A0 NBSP
                normalized.push_back(' ');
                i += 2U;
                continue;
            }
            if (b1 == 0xADU) { // U+00AD soft hyphen
                i += 2U;
                continue;
            }
        }
        if (b0 == 0xE2U && i + 2U < text.size()) {
            const auto b1 = static_cast<unsigned char>(text[i + 1U]);
            const auto b2 = static_cast<unsigned char>(text[i + 2U]);
            if (b1 == 0x80U) {
                if (b2 >= 0x80U && b2 <= 0x8AU) { // U+2000..U+200A spaces
                    normalized.push_back(' ');
                    i += 3U;
                    continue;
                }
                if (b2 >= 0x8BU && b2 <= 0x8DU) { // U+200B..U+200D ZWSP/ZWNJ/ZWJ
                    i += 3U;
                    continue;
                }
                if (b2 == 0xA8U || b2 == 0xA9U) { // U+2028/U+2029 line/paragraph separators
                    normalized.push_back('\n');
                    i += 3U;
                    continue;
                }
                if (b2 == 0xAFU) { // U+202F narrow NBSP
                    normalized.push_back(' ');
                    i += 3U;
                    continue;
                }
            } else if (b1 == 0x81U && b2 == 0x9FU) { // U+205F medium math space
                normalized.push_back(' ');
                i += 3U;
                continue;
            }
        }
        if (b0 == 0xE3U && i + 2U < text.size() &&
            static_cast<unsigned char>(text[i + 1U]) == 0x80U &&
            static_cast<unsigned char>(text[i + 2U]) == 0x80U) { // U+3000 ideographic space
            normalized.push_back(' ');
            i += 3U;
            continue;
        }
        if (b0 == 0xEFU && i + 2U < text.size() &&
            static_cast<unsigned char>(text[i + 1U]) == 0xBBU &&
            static_cast<unsigned char>(text[i + 2U]) == 0xBFU) { // U+FEFF BOM / ZWNBSP
            i += 3U;
            continue;
        }
        normalized.push_back(text[i]);
        ++i;
    }

    // Pass 2: split lines, trim ends, and collapse repeated internal spaces.
    std::vector<std::string> lines;
    for (const auto raw : lines_of(normalized)) {
        const auto span = trimmed(raw);
        std::string collapsed;
        collapsed.reserve(span.size());
        bool in_space = false;
        for (const char c : span) {
            if (c == ' ') {
                if (!in_space) {
                    collapsed.push_back(' ');
                    in_space = true;
                }
            } else {
                collapsed.push_back(c);
                in_space = false;
            }
        }
        lines.push_back(std::move(collapsed));
    }

    const auto trim_blank_ends = [](std::vector<std::string>& items) {
        while (!items.empty() && items.back().empty()) {
            items.pop_back();
        }
        while (!items.empty() && items.front().empty()) {
            items.erase(items.begin());
        }
    };
    trim_blank_ends(lines);
    if (lines.empty()) {
        return {};
    }

    // Strip a trailing Google lyrics attribution footer ("Source: LyricFind" or
    // "Source: Musixmatch", followed by Songwriters / copyright lines).
    constexpr std::size_t footer_window = 8U;
    const auto search_start = lines.size() > footer_window ? lines.size() - footer_window : 0U;
    for (auto pos = lines.size(); pos > search_start; --pos) {
        const auto index = pos - 1U;
        const auto lowered = lower(lines[index]);
        if (lowered != "source: lyricfind" && lowered != "source: musixmatch") {
            continue;
        }
        bool footer_only = true;
        for (auto tail = index + 1U; tail < lines.size(); ++tail) {
            if (lines[tail].empty()) {
                continue;
            }
            const auto tail_lower = lower(lines[tail]);
            if (!tail_lower.starts_with("songwriters:") &&
                tail_lower.find("\xC2\xA9") == std::string::npos &&
                tail_lower.find("lyrics") == std::string::npos) {
                footer_only = false;
                break;
            }
        }
        if (footer_only) {
            lines.resize(index);
            trim_blank_ends(lines);
            break;
        }
    }

    // Drop Genius's injected standalone "You might also like" lines when other
    // lyric lines are present.
    const auto other_lines = std::ranges::count_if(lines, [](const std::string& line) {
        return !line.empty() && lower(line) != "you might also like";
    });
    if (other_lines >= 2) {
        std::erase_if(lines,
                      [](const std::string& line) { return lower(line) == "you might also like"; });
        trim_blank_ends(lines);
    }
    if (lines.empty()) {
        return {};
    }

    // Join helper.
    const auto join_lines = [](const std::vector<std::string>& items) {
        std::string out;
        for (std::size_t i = 0U; i < items.size(); ++i) {
            if (i > 0U) {
                out.push_back('\n');
            }
            out.append(items[i]);
        }
        return out;
    };

    // Synced LRC lyrics: keep header/timed lines intact and drop blank gaps.
    if (parse_lyrics(join_lines(lines)).synced) {
        std::erase_if(lines, [](const std::string& line) { return line.empty(); });
        return join_lines(lines);
    }

    // Plain lyrics: detect double-spaced HTML copies (every non-empty line is
    // isolated by one blank line while stanza breaks have 2+ blank lines),
    // otherwise collapse runs of 2+ blank lines down to a single blank line.
    std::size_t non_empty_count = 0U;
    bool has_adjacent_non_empty = false;
    std::size_t max_blank_run = 0U;
    std::size_t current_blank_run = 0U;
    bool prev_non_empty = false;
    for (const auto& line : lines) {
        if (line.empty()) {
            ++current_blank_run;
            max_blank_run = std::max(max_blank_run, current_blank_run);
            prev_non_empty = false;
        } else {
            ++non_empty_count;
            if (prev_non_empty) {
                has_adjacent_non_empty = true;
            }
            current_blank_run = 0U;
            prev_non_empty = true;
        }
    }
    const bool double_spaced =
        non_empty_count >= 4U && !has_adjacent_non_empty && max_blank_run >= 2U;

    std::vector<std::string> tidied;
    tidied.reserve(lines.size());
    std::size_t blanks = 0U;
    for (auto& line : lines) {
        if (line.empty()) {
            ++blanks;
            continue;
        }
        if (!tidied.empty() && blanks > 0U) {
            if (!double_spaced || blanks >= 2U) {
                tidied.emplace_back();
            }
        }
        blanks = 0U;
        tidied.push_back(std::move(line));
    }
    return join_lines(tidied);
}

std::string format_lyrics(const Lyrics& lyrics) {
    std::string out;
    for (std::size_t i = 0U; i < lyrics.lines.size(); ++i) {
        if (i > 0U) {
            out.push_back('\n');
        }
        const auto& line = lyrics.lines[i];
        if (lyrics.synced) {
            const auto ms = std::max<std::int64_t>(0, line.time_ms.value_or(0));
            const auto minutes = ms / 60'000;
            const auto seconds = (ms / 1'000) % 60;
            const auto centiseconds = (ms % 1'000) / 10;
            std::array<char, 32> stamp{};
            const auto written =
                std::snprintf(stamp.data(), stamp.size(), "[%02lld:%02lld.%02lld]",
                              static_cast<long long>(minutes), static_cast<long long>(seconds),
                              static_cast<long long>(centiseconds));
            if (written > 0) {
                out.append(stamp.data(), static_cast<std::size_t>(written));
            }
        }
        out.append(line.text);
    }
    return out;
}

std::optional<std::string> lyrics_sidecar_path(const std::string& raw_audio_path) {
    const std::filesystem::path audio{raw_audio_path};
    auto exact = audio;
    exact.replace_extension(".lrc");
    std::error_code error;
    if (std::filesystem::is_regular_file(exact, error)) {
        return exact.native();
    }
    const auto wanted = lower(exact.filename().native());
    std::filesystem::directory_iterator iterator{
        audio.parent_path(), std::filesystem::directory_options::skip_permission_denied, error};
    if (error) {
        return std::nullopt;
    }
    std::size_t visited = 0U;
    for (; iterator != std::filesystem::directory_iterator{}; iterator.increment(error)) {
        if (error || ++visited > directory_limit) {
            return std::nullopt;
        }
        if (lower(iterator->path().filename().native()) == wanted &&
            iterator->is_regular_file(error)) {
            return iterator->path().native();
        }
        error.clear();
    }
    return std::nullopt;
}

core::Result<std::optional<Lyrics>> read_lyrics(const std::string& raw_path,
                                                const core::CancellationToken& cancellation) {
    const auto cancelled = [&raw_path] {
        return core::Error{
            .code = core::ErrorCode::cancelled,
            .message = "lyrics read was cancelled",
            .context = {{.key = "path", .value = core::escape_raw_path(raw_path)}},
        };
    };
    std::vector<Lyrics> found;
    std::optional<std::int64_t> track_length_ms;
    if (const auto sidecar = lyrics_sidecar_path(raw_path)) {
        if (const auto bytes = read_small_file(*sidecar)) {
            auto lyrics = parse_lyrics(as_utf8(*bytes));
            lyrics.source = "sidecar";
            found.push_back(std::move(lyrics));
        }
    }
    if (cancellation.is_cancellation_requested()) {
        return std::unexpected(cancelled());
    }
    // Read-only, as the metadata reader opens files; with the
    // audio's length, to tell which version of timed lyrics fits.
    TagLib::FileStream stream{raw_path.c_str(), true};
    TagLib::FileRef reference{&stream, true, TagLib::AudioProperties::Fast};
    if (!reference.isNull() && reference.file() != nullptr && reference.file()->isValid()) {
        if (const auto* audio = reference.audioProperties(); audio != nullptr) {
            track_length_ms = audio->lengthInMilliseconds();
        }
        if (auto* mpeg = dynamic_cast<TagLib::MPEG::File*>(reference.file());
            mpeg != nullptr && mpeg->hasID3v2Tag()) {
            for (auto* frame : mpeg->ID3v2Tag()->frameList("SYLT")) {
                const auto* sylt = dynamic_cast<TagLib::ID3v2::SynchronizedLyricsFrame*>(frame);
                if (sylt == nullptr ||
                    sylt->timestampFormat() !=
                        TagLib::ID3v2::SynchronizedLyricsFrame::AbsoluteMilliseconds) {
                    continue;
                }
                Lyrics lyrics{
                    .source = "sylt", .synced = true, .lines = {}, .declared_length_ms = {}};
                for (const auto& entry : sylt->synchedText()) {
                    lyrics.lines.push_back({.time_ms = static_cast<std::int64_t>(entry.time),
                                            .text = std::string{trimmed(entry.text.to8Bit(true))}});
                }
                std::ranges::stable_sort(lyrics.lines, {},
                                         [](const LyricsLine& line) { return *line.time_ms; });
                found.push_back(std::move(lyrics));
                break;
            }
        }
        // An ID3 USLT frame with a description reads as LYRICS:<description>.
        const auto properties = reference.file()->properties();
        std::vector<std::string> keys{"LYRICS"};
        for (const auto& [key, values] : properties) {
            if (const auto name = key.to8Bit(true); name.starts_with("LYRICS:")) {
                keys.push_back(name);
            }
        }
        keys.emplace_back("UNSYNCEDLYRICS");
        for (const auto& key : keys) {
            const auto values = properties.find(TagLib::String{key, TagLib::String::UTF8});
            if (values == properties.end() || values->second.isEmpty()) {
                continue;
            }
            for (const auto& value : values->second) {
                auto lyrics = parse_lyrics(value.to8Bit(true));
                lyrics.source = "tag:" + key;
                found.push_back(std::move(lyrics));
            }
        }
    }
    if (cancellation.is_cancellation_requested()) {
        return std::unexpected(cancelled());
    }
    std::erase_if(found, [](const Lyrics& lyrics) { return !has_lines(lyrics); });
    // A copy of a version already found is no second version.
    std::vector<Lyrics> versions;
    for (auto& lyrics : found) {
        if (std::ranges::none_of(versions, [&lyrics](const Lyrics& kept) {
                return kept.synced == lyrics.synced && kept.lines == lyrics.lines;
            })) {
            versions.push_back(std::move(lyrics));
        }
    }
    found = std::move(versions);
    // Timed for another edit of the song: its declared length is not this
    // track's. Within a few seconds is the same recording.
    const auto fits = [&track_length_ms](const Lyrics& lyrics) {
        return !lyrics.declared_length_ms || !track_length_ms || *track_length_ms <= 0 ||
               std::llabs(*lyrics.declared_length_ms - *track_length_ms) <= 3'000;
    };
    if (const auto synced = std::ranges::find_if(
            found, [&fits](const Lyrics& lyrics) { return lyrics.synced && fits(lyrics); });
        synced != found.end()) {
        return std::optional<Lyrics>{std::move(*synced)};
    }
    if (const auto synced = std::ranges::find_if(found, &Lyrics::synced); synced != found.end()) {
        return std::optional<Lyrics>{std::move(*synced)};
    }
    if (!found.empty()) {
        return std::optional<Lyrics>{std::move(found.front())};
    }
    return std::optional<Lyrics>{};
}

} // namespace trackknife::metadata
