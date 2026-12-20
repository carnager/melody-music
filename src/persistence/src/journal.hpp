// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "sqlite.hpp"
#include "trackknife/operations/metadata_journal.hpp"

#include <vector>

namespace trackknife::persistence::journal {

[[nodiscard]] inline bool bind_optional_id(sqlite3_stmt* statement, int column,
                                           const std::optional<core::StableId>& id) {
    return id ? sql::bind_blob(statement, column, id->to_string())
              : sqlite3_bind_null(statement, column) == SQLITE_OK;
}

[[nodiscard]] inline bool bind_failure(sqlite3_stmt* statement, int first,
                                       const std::optional<core::Error>& failure) {
    if (!failure) {
        return sqlite3_bind_null(statement, first) == SQLITE_OK &&
               sqlite3_bind_null(statement, first + 1) == SQLITE_OK;
    }
    return sqlite3_bind_int(statement, first, static_cast<int>(failure->code)) == SQLITE_OK &&
           sql::bind_blob(statement, first + 1, failure->message);
}

[[nodiscard]] inline bool
bind_backup_transition(sqlite3_stmt* statement, const core::StableId& id,
                       const operations::MetadataOperationBackupTransition& transition) {
    return sqlite3_bind_int(statement, 1, static_cast<int>(transition.state)) == SQLITE_OK &&
           bind_optional_id(statement, 2, transition.undo_id) &&
           bind_failure(statement, 3, transition.failure) &&
           sql::bind_blob(statement, 5, id.to_string()) &&
           sqlite3_bind_int(statement, 6, static_cast<int>(transition.expected_state)) == SQLITE_OK;
}

// All five fields must be present or all absent. Each journal validates
// a complete revision according to its own evidence rules.
[[nodiscard]] inline core::Result<std::optional<core::LocalSourceRevision>>
optional_revision(sqlite3_stmt* statement, int first, auto read_revision, const char* partial) {
    const bool absent = sqlite3_column_type(statement, first) == SQLITE_NULL;
    for (int i = 1; i < 5; ++i) {
        if ((sqlite3_column_type(statement, first + i) == SQLITE_NULL) != absent) {
            return core::fail(core::ErrorCode::database, partial);
        }
    }
    if (absent) {
        return std::nullopt;
    }
    return read_revision(statement, first).transform([](auto revision) {
        return std::optional{revision};
    });
}

template <class Record>
[[nodiscard]] core::Result<std::optional<Record>>
single_record(sqlite3* database, core::Result<std::vector<Record>> rows, const char* duplicate) {
    if (!rows) {
        return std::unexpected(std::move(rows.error()));
    }
    if (rows->empty()) {
        return std::nullopt;
    }
    if (rows->size() != 1U) {
        return std::unexpected(sql::database_error(database, duplicate));
    }
    return std::move(rows->front());
}

} // namespace trackknife::persistence::journal
