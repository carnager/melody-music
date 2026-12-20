// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "trackknife/core/local_sources.hpp"

#include <sqlite3.h>

#include <array>
#include <bit>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

namespace trackknife::persistence {

struct StateDatabase final {
    enum class Use { state, library, journal };
    static constexpr std::size_t journal_limit = 64U * 1024U * 1024U;

    [[nodiscard]] static core::Result<std::unique_ptr<StateDatabase>>
    open(const std::filesystem::path& path, Use use = Use::state);

    sqlite3* db{nullptr};
    std::mutex mutex; // Journals serialize whole operations on their connection.
    ~StateDatabase() { sqlite3_close_v2(db); }
};

namespace sql {

struct StatementDeleter {
    void operator()(sqlite3_stmt* statement) const noexcept {
        if (statement != nullptr) {
            sqlite3_finalize(statement);
        }
    }
};

using Statement = std::unique_ptr<sqlite3_stmt, StatementDeleter>;

[[nodiscard]] inline core::Error database_error(sqlite3* database, std::string message) {
    if (database != nullptr) {
        message += ": ";
        message += sqlite3_errmsg(database);
    }
    return core::Error{
        .code = core::ErrorCode::database, .message = std::move(message), .context = {}};
}

[[nodiscard]] inline core::Result<void> execute(sqlite3* database, const char* sql) {
    char* message = nullptr;
    const auto result = sqlite3_exec(database, sql, nullptr, nullptr, &message);
    if (result == SQLITE_OK) {
        return {};
    }
    auto error = database_error(database, message == nullptr ? "SQLite statement failed"
                                                             : std::string{message});
    sqlite3_free(message);
    return std::unexpected(std::move(error));
}

[[nodiscard]] inline core::Result<Statement>
prepare(sqlite3* database, const char* sql,
        const char* failure = "Could not prepare SQLite statement") {
    sqlite3_stmt* raw = nullptr;
    if (sqlite3_prepare_v2(database, sql, -1, &raw, nullptr) != SQLITE_OK) {
        return std::unexpected(database_error(database, failure));
    }
    return Statement{raw};
}

[[nodiscard]] inline bool bind_blob(sqlite3_stmt* statement, const int index,
                                    const std::string_view value) {
    return sqlite3_bind_blob64(statement, index, value.data(), value.size(), SQLITE_TRANSIENT) ==
           SQLITE_OK;
}

[[nodiscard]] inline std::string column_blob(sqlite3_stmt* statement, const int column) {
    const auto size = sqlite3_column_bytes(statement, column);
    const auto* data = static_cast<const char*>(sqlite3_column_blob(statement, column));
    return data == nullptr || size <= 0 ? std::string{} : std::string{data, data + size};
}

[[nodiscard]] inline std::optional<std::string> optional_blob(sqlite3_stmt* statement,
                                                              const int column) {
    return sqlite3_column_type(statement, column) == SQLITE_NULL
               ? std::nullopt
               : std::optional{column_blob(statement, column)};
}

[[nodiscard]] inline core::Result<void> step_done(sqlite3* database, sqlite3_stmt* statement,
                                                  std::string_view operation) {
    if (sqlite3_step(statement) != SQLITE_DONE) {
        return std::unexpected(database_error(database, std::string{operation}));
    }
    sqlite3_reset(statement);
    sqlite3_clear_bindings(statement);
    return {};
}

[[nodiscard]] inline bool bind_index(sqlite3_stmt* statement, const int column,
                                     const std::size_t value) {
    if (value > static_cast<std::size_t>(std::numeric_limits<sqlite3_int64>::max())) {
        return false;
    }
    return sqlite3_bind_int64(statement, column, static_cast<sqlite3_int64>(value)) == SQLITE_OK;
}

// Source revisions occupy five consecutive big-endian blobs. Keep the
// publication journal's extra inode check at its call site.
[[nodiscard]] inline std::string encode_unsigned(const std::uint64_t value) {
    std::string bytes(8U, '\0');
    for (std::size_t index = 0U; index < bytes.size(); ++index) {
        const auto shift = static_cast<unsigned>((bytes.size() - index - 1U) * 8U);
        bytes[index] = static_cast<char>((value >> shift) & 0xFFU);
    }
    return bytes;
}

[[nodiscard]] inline std::optional<std::uint64_t> decode_unsigned(const std::string_view bytes) {
    if (bytes.size() != 8U) {
        return std::nullopt;
    }
    std::uint64_t value = 0U;
    for (const auto character : bytes) {
        value = (value << 8U) | static_cast<unsigned char>(character);
    }
    return value;
}

[[nodiscard]] inline std::string encode_signed(const std::int64_t value) {
    return encode_unsigned(std::bit_cast<std::uint64_t>(value));
}

[[nodiscard]] inline std::optional<std::int64_t> decode_signed(const std::string_view bytes) {
    const auto value = decode_unsigned(bytes);
    return value ? std::optional{std::bit_cast<std::int64_t>(*value)} : std::nullopt;
}

[[nodiscard]] inline bool bind_revision(sqlite3_stmt* statement, const int first,
                                        const core::LocalSourceRevision& revision) {
    const std::array values{
        encode_unsigned(revision.device),
        encode_unsigned(revision.inode),
        encode_unsigned(revision.size),
        encode_signed(revision.modification_time_seconds),
        encode_signed(revision.modification_time_nanoseconds),
    };
    for (std::size_t index = 0U; index < values.size(); ++index) {
        if (!bind_blob(statement, first + static_cast<int>(index), values[index])) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] inline bool
bind_optional_revision(sqlite3_stmt* statement, const int first,
                       const std::optional<core::LocalSourceRevision>& revision) {
    if (revision) {
        return bind_revision(statement, first, *revision);
    }
    for (int index = 0; index < 5; ++index) {
        if (sqlite3_bind_null(statement, first + index) != SQLITE_OK) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] inline std::optional<core::LocalSourceRevision>
decode_revision(sqlite3_stmt* statement, const int first) {
    const auto device = decode_unsigned(column_blob(statement, first));
    const auto inode = decode_unsigned(column_blob(statement, first + 1));
    const auto size = decode_unsigned(column_blob(statement, first + 2));
    const auto seconds = decode_signed(column_blob(statement, first + 3));
    const auto nanoseconds = decode_signed(column_blob(statement, first + 4));
    if (!device || !inode || !size || !seconds || !nanoseconds) {
        return std::nullopt;
    }
    return core::LocalSourceRevision{
        .device = *device,
        .inode = *inode,
        .size = *size,
        .modification_time_seconds = *seconds,
        .modification_time_nanoseconds = *nanoseconds,
    };
}

// A failed BEGIN never owns a transaction. A failed COMMIT still does.
// All early returns, including a replay that made no changes, roll back.
class Transaction final {
  public:
    explicit Transaction(sqlite3* database) : database_(database) {}
    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;
    ~Transaction() {
        if (active_) {
            sqlite3_exec(database_, "ROLLBACK", nullptr, nullptr, nullptr);
        }
    }

    [[nodiscard]] core::Result<void> begin() {
        auto begun = execute(database_, "BEGIN IMMEDIATE");
        if (begun) {
            active_ = true;
        }
        return begun;
    }

    [[nodiscard]] core::Result<void> commit() {
        auto committed = execute(database_, "COMMIT");
        if (committed) {
            active_ = false;
        }
        return committed;
    }

  private:
    sqlite3* database_;
    bool active_{false};
};

} // namespace sql
} // namespace trackknife::persistence
