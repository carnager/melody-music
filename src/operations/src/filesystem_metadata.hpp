// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/core/local_file.hpp"
#include "trackknife/core/stable_id.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace trackknife::operations::detail {

struct ExtendedAttribute {
    std::string name;
    std::vector<unsigned char> value;

    friend bool operator==(const ExtendedAttribute&, const ExtendedAttribute&) = default;
};

// Unsupported (e.g. on FAT) is different from a supported, empty list.
struct ExtendedAttributeListing {
    std::vector<ExtendedAttribute> attributes;
    bool supported{true};

    [[nodiscard]] bool differs_from(const ExtendedAttributeListing& other) const {
        return supported && other.supported && attributes != other.attributes;
    }
};

struct AppliedFilesystemMetadata {
    bool ownership_preserved{true};
    bool mode_preserved{true};
    std::vector<std::string> notes;
};

// A tag save replaces the source in place. A move has a separate target
// and reports what its destination filesystem could not preserve.
struct FileOperation {
    std::string_view source;
    std::string_view target{};
    std::optional<core::StableId> journal_id{};

    [[nodiscard]] core::Error error(core::ErrorCode code, std::string message) const;
    [[nodiscard]] core::Error system_error(std::string_view operation, int number) const;

    [[nodiscard]] core::Result<ExtendedAttributeListing>
    attributes(const core::FileDescriptor& file, std::string_view description = {}) const;
    [[nodiscard]] core::Result<void> verify_attributes(const core::FileDescriptor& original,
                                                       const core::FileDescriptor& prepared,
                                                       const ExtendedAttributeListing& expected,
                                                       std::string_view conflict) const;
    [[nodiscard]] core::Result<AppliedFilesystemMetadata>
    preserve(const core::FileDescriptor& original, const struct stat& status,
             const ExtendedAttributeListing& expected, const core::FileDescriptor& prepared) const;
};

} // namespace trackknife::operations::detail
