// SPDX-License-Identifier: GPL-3.0-only

#include "sqlite.hpp"

#include "current_schema.hpp"

namespace trackknife::persistence {
namespace {
using detail::current_schema_version;
using sql::database_error;
using sql::execute;
using sql::prepare;

[[nodiscard]] std::optional<sqlite3_int64> current_version(sqlite3* database) {
    auto query = prepare(database, "SELECT version FROM schema_version LIMIT 1");
    if (!query || sqlite3_step(query->get()) != SQLITE_ROW) {
        return std::nullopt;
    }
    return sqlite3_column_int64(query->get(), 0);
}

// Copies the database beside itself before an upgrade changes it, as
// "<file>.v<version>-backup", with a number added when that name is taken.
// VACUUM INTO writes one consistent copy from a snapshot and will not write
// over a file, so two engines upgrading at once cannot share one copy. A
// database in memory has no file to keep a copy beside.
[[nodiscard]] core::Result<void> back_up_before_upgrade(sqlite3* database,
                                                        const sqlite3_int64 version) {
    const char* file = sqlite3_db_filename(database, "main");
    if (file == nullptr || *file == '\0') {
        return {};
    }
    const auto base = std::string{file} + ".v" + std::to_string(version) + "-backup";
    constexpr int attempts = 100;
    for (int attempt = 1; attempt <= attempts; ++attempt) {
        const auto target = attempt == 1 ? base : base + "-" + std::to_string(attempt);
        std::error_code ignored;
        if (std::filesystem::exists(target, ignored)) {
            continue;
        }
        auto copy = prepare(database, "VACUUM INTO ?1");
        if (!copy) {
            return std::unexpected(std::move(copy.error()));
        }
        sqlite3_bind_text(copy->get(), 1, target.data(), static_cast<int>(target.size()),
                          SQLITE_TRANSIENT);
        if (sqlite3_step(copy->get()) == SQLITE_DONE) {
            return {};
        }
        if (std::string_view{sqlite3_errmsg(database)}.find("already exists") ==
            std::string_view::npos) {
            return std::unexpected(database_error(
                database, "Could not copy the Melody state database before upgrading it"));
        }
    }
    return core::fail(core::ErrorCode::io,
                      "Could not find a free name for the copy of the Melody state database",
                      {{"path", base}});
}

[[nodiscard]] core::Result<void> migrate(sqlite3* database) {
    // The engine opens the database for every library request. A database
    // already at this version needs no write lock to say so -- taking one
    // made every read wait behind a scan or a tag write, and fail after the
    // busy timeout.
    const auto unlocked = current_version(database);
    if (unlocked == sqlite3_int64{current_schema_version}) {
        return {};
    }
    // The copy is made before the write lock: VACUUM INTO cannot run inside
    // a transaction. Should another engine upgrade it meanwhile, the copy is
    // still of the version before, and the step below finds nothing to do.
    const auto oldest = sqlite3_int64{detail::upgrade_steps.front().from};
    if (unlocked && *unlocked >= oldest && *unlocked < sqlite3_int64{current_schema_version}) {
        if (auto copied = back_up_before_upgrade(database, *unlocked); !copied) {
            return copied;
        }
    }
    sql::Transaction transaction{database};
    if (auto result = transaction.begin(); !result) {
        return result;
    }
    if (auto result = execute(database, "CREATE TABLE IF NOT EXISTS schema_version ("
                                        "version INTEGER NOT NULL CHECK(version >= 0))");
        !result) {
        return result;
    }
    if (auto result = execute(database, "INSERT INTO schema_version(version) "
                                        "SELECT 0 WHERE NOT EXISTS (SELECT 1 FROM schema_version)");
        !result) {
        return result;
    }
    auto query = prepare(database, "SELECT version FROM schema_version LIMIT 1");
    if (!query) {
        return std::unexpected(std::move(query.error()));
    }
    if (sqlite3_step(query->get()) != SQLITE_ROW) {
        return std::unexpected(database_error(database, "Could not read SQLite schema version"));
    }
    const auto version = sqlite3_column_int64(query->get(), 0);
    query->reset();
    if (version > current_schema_version) {
        return core::fail(core::ErrorCode::unsupported,
                          "Melody state database was created by a newer application version",
                          {{"schema_version", std::to_string(version)}});
    }
    if (version == current_schema_version) {
        // Nothing to change, so nothing to check. The engine opens the
        // database for every library request, and the foreign-key check below
        // reads all of it: on a library of 66,000 tracks that was half a
        // second per request, spent confirming that no migration had run.
        return transaction.commit();
    }
    if (version != 0 && version < oldest) {
        // Older than the first step kept: left exactly as it is.
        return std::unexpected(core::Error{
            .code = core::ErrorCode::unsupported,
            .message = "Melody state database is at schema " + std::to_string(version) +
                       ", and this Melody upgrades from schema " + std::to_string(oldest) +
                       " on; it was left unchanged",
            .context = {{"schema_version", std::to_string(version)}},
        });
    }
    if (version == 0) {
        if (auto result = execute(database, detail::current_schema_sql); !result) {
            return result;
        }
    }
    // Each step from the database's version on, in one transaction: a step
    // that fails leaves it as it was.
    for (const auto& step : detail::upgrade_steps) {
        if (version == 0 || sqlite3_int64{step.from} < version) {
            continue;
        }
        if (auto result = execute(database, step.sql); !result) {
            return result;
        }
    }
    // Foreign keys are off while the schema changes (see open()); a rebuild
    // that left a reference dangling is refused here rather than committed.
    auto dangling = prepare(database, "PRAGMA foreign_key_check");
    if (!dangling) {
        return std::unexpected(std::move(dangling.error()));
    }
    if (sqlite3_step(dangling->get()) == SQLITE_ROW) {
        auto error = database_error(database, "A schema migration left a dangling reference");
        dangling->reset();
        return std::unexpected(std::move(error));
    }
    dangling->reset();
    return transaction.commit();
}

} // namespace

core::Result<std::unique_ptr<StateDatabase>> StateDatabase::open(const std::filesystem::path& path,
                                                                 Use use) {
    auto connection = std::make_unique<StateDatabase>();
    const int locking = use == Use::library ? SQLITE_OPEN_NOMUTEX : SQLITE_OPEN_FULLMUTEX;
    const auto& encoded = path.native();
    if (sqlite3_open_v2(encoded.c_str(), &connection->db,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | locking,
                        nullptr) != SQLITE_OK) {
        return std::unexpected(
            database_error(connection->db, "Could not open Melody state database"));
    }
    sqlite3_busy_timeout(connection->db, 2'000);
    if (auto result = execute(connection->db, "PRAGMA journal_mode = WAL"); !result) {
        return std::unexpected(std::move(result.error()));
    }
    // Migrations run with foreign keys off. Rebuilding a table (create the
    // new shape, copy, drop the old, rename) is how SQLite changes a CHECK,
    // and with foreign keys on, the drop is a DELETE of every row that
    // cascades into every child table. Schemas 29 and 38 did exactly that
    // to the operation journal's evidence and its backup records. The pragma
    // is a no-op inside a transaction, so it is set before migrate() begins.
    if (auto result = execute(connection->db, "PRAGMA foreign_keys = OFF"); !result) {
        return std::unexpected(std::move(result.error()));
    }
    if (auto result = migrate(connection->db); !result) {
        return std::unexpected(std::move(result.error()));
    }
    if (auto result = execute(connection->db, "PRAGMA foreign_keys = ON"); !result) {
        return std::unexpected(std::move(result.error()));
    }
    if (use == Use::journal) {
        sqlite3_limit(connection->db, SQLITE_LIMIT_LENGTH, static_cast<int>(journal_limit));
        if (auto result = execute(connection->db, "PRAGMA synchronous = FULL"); !result) {
            return std::unexpected(std::move(result.error()));
        }
    } else if (use == Use::library) {
        // Only the rebuildable index can risk the final commit on power loss.
        // In WAL mode NORMAL avoids an fsync for every scanned file.
        sqlite3_busy_timeout(connection->db, 5'000);
        if (auto result = execute(connection->db, "PRAGMA synchronous = NORMAL"); !result) {
            return std::unexpected(std::move(result.error()));
        }
    }
    return connection;
}

} // namespace trackknife::persistence
