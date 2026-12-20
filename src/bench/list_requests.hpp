// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <QHashFunctions>

#include <cstddef>
#include <functional>

namespace trackknife::bench {

// Session-local comparison only. Hash fields separately so optional values,
// raw bytes and floating-point gains never need a text representation.
template <typename... Fields> [[nodiscard]] std::size_t entry_fingerprint(const Fields&... fields) {
    return qHashMulti(0, std::hash<Fields>{}(fields)...);
}

} // namespace trackknife::bench
