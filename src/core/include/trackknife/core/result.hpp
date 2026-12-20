// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/core/error.hpp"

#include <expected>

namespace trackknife::core {

template <typename T> using Result = std::expected<T, Error>;

// Construct a failure for any Result<T>, including Result<void>.
[[nodiscard]] inline std::unexpected<Error> fail(ErrorCode code, std::string message,
                                                 std::vector<ErrorContext> context = {}) {
    return std::unexpected(Error{code, std::move(message), std::move(context)});
}

} // namespace trackknife::core
