// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/convert/preset.hpp"
#include "trackknife/core/stable_id.hpp"

namespace trackknife::persistence {

// A user-defined encode target beside the built-in presets. Editing any
// preset saves a new profile; built-ins are immutable.
struct SavedEncoderPreset {
    core::StableId id;
    convert::EncoderPreset preset;

    friend bool operator==(const SavedEncoderPreset&, const SavedEncoderPreset&) = default;
};

} // namespace trackknife::persistence
