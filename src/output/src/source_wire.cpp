// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/output/source_wire.hpp"

#include <array>
#include <utility>

namespace trackknife::output {
namespace {
using protocol::Json;
using Gain = formats::ReplayGainInfo;
using Selection = formats::AudioSourceSelection;

constexpr std::array gains{
    std::pair{"track_gain_db", &Gain::track_gain_db}, std::pair{"track_peak", &Gain::track_peak},
    std::pair{"album_gain_db", &Gain::album_gain_db}, std::pair{"album_peak", &Gain::album_peak}};
constexpr std::array indexes{std::pair{"stream_index", &Selection::stream_index},
                             std::pair{"subsong_index", &Selection::subsong_index}};

void put(Json& object, const char* name, const auto& number, MissingFields missing) {
    if (number) {
        object[name] = *number;
    } else if (missing == MissingFields::null) {
        object[name] = nullptr;
    }
}

auto invalid(const char* parameter, std::string message) {
    return core::fail(core::ErrorCode::invalid_argument, std::move(message),
                      {{"param", parameter}});
}

template <typename Number> bool fits(const Json& value) {
    return value.is_number_unsigned()
               ? std::in_range<Number>(value.get<std::uint64_t>())
               : value.is_number_integer() && std::in_range<Number>(value.get<std::int64_t>());
}

} // namespace

Json selection_json(const Selection& selection, MissingFields missing) {
    auto result = Json::object();
    for (const auto& [name, field] : indexes) {
        put(result, name, selection.*field, missing);
    }
    return result;
}

Json segment_json(const formats::SampleRange& range, MissingFields missing) {
    Json result{{"start_sample", range.start_sample}};
    put(result, "end_sample", range.end_sample, missing);
    return result;
}

Json gain_json(const Gain& gain, MissingFields missing) {
    auto result = Json::object();
    for (const auto& [name, field] : gains) {
        put(result, name, gain.*field, missing);
    }
    return result;
}

core::Result<Selection> selection_from_json(const Json& value) {
    if (!value.is_object()) {
        return invalid("selection", "selection must be an object");
    }
    Selection selection;
    for (const auto& [name, field] : indexes) {
        const auto index = value.find(name);
        if (index != value.end() && !index->is_null()) {
            if (!fits<int>(*index)) {
                return invalid("selection", std::string{name} + " must be an integer");
            }
            selection.*field = index->get<int>();
        }
    }
    return selection;
}

core::Result<formats::SampleRange> segment_from_json(const Json& value) {
    if (!value.is_object()) {
        return invalid("segment", "segment must be an object");
    }
    const auto start = value.find("start_sample");
    if (start == value.end() || !fits<std::int64_t>(*start)) {
        return invalid("segment", "a segment needs start_sample");
    }
    formats::SampleRange range;
    range.start_sample = start->get<std::int64_t>();
    if (const auto end = value.find("end_sample"); end != value.end() && !end->is_null()) {
        if (!fits<std::int64_t>(*end)) {
            return invalid("segment", "end_sample must be an integer");
        }
        range.end_sample = end->get<std::int64_t>();
    }
    return range;
}

core::Result<AudioFields> audio_fields(const Json& object) {
    AudioFields fields;
    if (const auto selection = object.find("selection");
        selection != object.end() && !selection->is_null()) {
        auto parsed = selection_from_json(*selection);
        if (!parsed) {
            return std::unexpected(std::move(parsed.error()));
        }
        fields.selection = *parsed;
    }
    if (const auto segment = object.find("segment");
        segment != object.end() && !segment->is_null()) {
        auto parsed = segment_from_json(*segment);
        if (!parsed) {
            return std::unexpected(std::move(parsed.error()));
        }
        fields.segment = *parsed;
    }
    const auto found = object.find("replay_gain");
    if (found == object.end() || found->is_null()) {
        return fields;
    }
    const auto& value = *found;
    if (!value.is_object()) {
        return invalid("replay_gain", "replay_gain must be an object");
    }
    Gain gain;
    for (const auto& [name, field] : gains) {
        const auto number = value.find(name);
        if (number != value.end() && !number->is_null()) {
            if (!number->is_number()) {
                return invalid("replay_gain", std::string{name} + " must be a number");
            }
            gain.*field = number->get<double>();
        }
    }
    // An empty override must not suppress the decoder's own tags.
    if (gain != Gain{}) {
        fields.replay_gain = gain;
    }
    return fields;
}

} // namespace trackknife::output
