// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/query/tkq.hpp"

#include <optional>
#include <string>

namespace trackknife::persistence::internal {

// Technical pseudo-fields resolve to typed index columns; nullptr means
// the canonical name is an ordinary tag field. Shared by the SQL planner
// and the in-memory row evaluation.
[[nodiscard]] const char* tkq_technical_column(const std::string& canonical);

// `codec IS lossless` (true) and `codec IS lossy` (false) name a kind of
// codec, not one: no codec has either name.
[[nodiscard]] std::optional<bool> tkq_codec_kind(const query::TkqPredicate& predicate);

// Index-level canonicalization of a query field name.
[[nodiscard]] std::string tkq_canonical_field(const std::string& field);
// The name as the library keeps a tag it does not know: as it is spelled,
// in lower case, underscores and all -- `fmps_rating`, which the folded name
// above (`fmpsrating`) never finds. A field is looked up under both.
[[nodiscard]] std::string tkq_spelled_field(const std::string& field);

} // namespace trackknife::persistence::internal
