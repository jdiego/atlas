#include "apply.hpp"

#include "atlas/pg/connection.hpp"
#include "history.hpp"
#include "history_table.hpp"
#include "instructions.hpp"
#include "migration_state.hpp"
#include "server.hpp"
#include "text.hpp"
#include "up_sql.hpp"

#include <algorithm>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace atlas::migrate::detail {

namespace {

[[nodiscard]] auto up_sql_of(const stored_migration &migration) -> std::string {
    return printable(migration.folder + "/up.sql");
}

// ---------------------------------------------------------------------------
// One migration (rules 15 to 18 and 22)
// ---------------------------------------------------------------------------

// When the first one fails, the tables may already exist (rule 22).
[[nodiscard]] auto adopt_hint(const stored_migration &migration) -> std::string_view {
    return migration.number == 1 ? "\nIf the tables of this database were created in another way, such as with psql, "
                                   "record the migrations that it already has with: adopt <migration>"
                                 : "";
}

// The file took the transaction from the runner. This records it, so that the next apply
// does not run it on a database that may have a part of it (rule 17).
[[nodiscard]] auto file_controls_transaction(pg::connection &connection, const std::string &conninfo,
                                             const stored_migration &migration, std::string message)
    -> std::unexpected<pg::error> {
    roll_back(connection);
    // The file may have changed the role or the settings of its own connection, which
    // stays open because it has the lock.
    const auto recorded = open_connection(conninfo).and_then(
        [&](pg::connection other) { return record_migration(other, migration, false); });
    if (recorded) {
        message +=
            "\nThe migration is recorded as unfinished, so apply does not run it again." + way_out(migration.folder);
    } else {
        message += "\nThe migration could not be recorded as unfinished, so the next apply runs it again. " +
                   recorded.error().message;
        message += adopt_hint(migration);
    }
    return refused(std::move(message));
}

[[nodiscard]] auto run_migration(pg::connection &connection, const database_options &options,
                                 const stored_migration &migration) -> std::expected<void, pg::error> {
    const auto fail = [&](pg::error problem) -> std::expected<void, pg::error> {
        roll_back(connection);
        problem.message += adopt_hint(migration);
        return std::unexpected(std::move(problem));
    };
    const auto begun = connection.exec(std::format("SET lock_timeout = '{}s'", options.lock_timeout_seconds))
                           .and_then([&](const auto &) { return begin_transaction(connection); });
    if (!begun) {
        return fail(error_while(std::format("starting {}", migration.folder), begun.error()).error());
    }

    std::size_t number = 0;
    for (const auto &section : read_sections(migration.up_sql)) {
        const auto place = std::format("{}, section {}, line {}: ", up_sql_of(migration), ++number, section.line);
        const auto result = run_section(connection, section.text);
        if (!result.transaction_command.empty()) {
            auto message = std::format("{}up.sql cannot control the transaction, but a statement did ({}). The "
                                       "database may be partly changed.",
                                       place, result.transaction_command);
            if (result.failure) {
                message += "\nA statement also failed: " + describe_error(*result.failure);
            }
            return file_controls_transaction(connection, options.database, migration, std::move(message));
        }
        if (result.failure) {
            auto failure = *result.failure;
            failure.message = place + describe_error(failure) + "\nNothing of this migration was applied.";
            return fail(std::move(failure));
        }
    }

    // The file may have changed the role. The second statement gives back the one that the
    // connection string or the server set.
    return connection.exec("RESET SESSION AUTHORIZATION; RESET ROLE")
        .transform_error(
            [](const pg::error &problem) { return error_while("going back to the role", problem).error(); })
        .and_then([&](const auto &) { return record_migration(connection, migration, true); })
        .and_then([&] { return commit_transaction(connection, migration.folder); })
        .or_else(fail);
}

[[nodiscard]] auto check_pending(std::span<const stored_migration> pending) -> std::expected<void, pg::error> {
    const auto found = std::ranges::find_if(
        pending, [](const stored_migration &migration) { return runs_without_transaction(migration.up_sql); });
    if (found == pending.end()) {
        return {};
    }
    return refused(std::format("{} has \"{}\", which apply cannot run yet. Nothing was run.", up_sql_of(*found),
                               no_transaction_instruction));
}

} // namespace

auto apply(const database_options &options, const std::filesystem::path &directory, std::ostream &output)
    -> std::expected<void, pg::error> {
    const auto read = read_migrations(directory);
    if (!read) {
        return std::unexpected(read.error());
    }
    const std::span<const stored_migration> files{*read};

    bool says_waiting = true;
    bool says_later = true;
    bool is_first = true;
    // Each turn runs one migration, on a new connection. Another runner can run some of
    // them between two turns, so only the history says which one is next.
    while (true) {
        auto connection = open_connection(options.database);
        if (!connection) {
            return std::unexpected(std::move(connection.error()));
        }
        if (is_first) {
            const auto place = describe_connection(*connection);
            if (!place) {
                return std::unexpected(place.error());
            }
            output << *place << '\n' << std::flush;
        }
        if (auto locked = take_lock(*connection, says_waiting, output); !locked) {
            return locked;
        }

        const auto recorded = read_matching_history(*connection, files, history_access::write);
        if (!recorded) {
            return std::unexpected(recorded.error());
        }
        const std::span<const history_row> rows{recorded->migrations};
        if (rows.size() > files.size() && std::exchange(says_later, false)) {
            output << describe_later(files, rows) << std::flush;
        }
        if (const auto unfinished = describe_unfinished(files, rows)) {
            return refused(*unfinished);
        }
        const auto pending = pending_migrations(files, rows);
        if (pending.empty()) {
            if (is_first) {
                output << "Nothing is pending.\n";
            }
            return {};
        }

        if (auto checked = check_pending(pending); !checked) {
            return checked;
        }
        if (!recorded->has_table) {
            if (auto created = create_history_table(*connection); !created) {
                return created;
            }
        }
        if (auto applied = run_migration(*connection, options, pending.front()); !applied) {
            return applied;
        }
        output << "Applied " << pending.front().folder << '\n' << std::flush;
        // The server takes a moment to see that a connection closed, and the next one
        // would wait for this lock meanwhile.
        give_lock_back(*connection);
        if (pending.size() == 1) {
            return {};
        }
        is_first = false;
    }
}

} // namespace atlas::migrate::detail
