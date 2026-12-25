#include "apply.hpp"

#include "atlas/pg/connection.hpp"
#include "history.hpp"
#include "history_table.hpp"
#include "instructions.hpp"
#include "server.hpp"
#include "text.hpp"
#include "up_sql.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace atlas::migrate::detail {

namespace {

[[nodiscard]] auto refused(std::string message) -> std::unexpected<pg::error> {
    return std::unexpected(pg::error{std::move(message), pg::errc::invalid_state});
}

[[nodiscard]] auto up_sql_of(const stored_migration &migration) -> std::string {
    return printable(migration.folder + "/up.sql");
}

// Unlike for make and check, no migrations is an error: the path may be wrong.
[[nodiscard]] auto read_files(const std::filesystem::path &directory)
    -> std::expected<std::vector<stored_migration>, pg::error> {
    auto history = read_history(directory);
    if (!history) {
        return std::unexpected(std::move(history.error()));
    }
    if (history->migrations.empty()) {
        std::error_code ignored;
        const bool exists = std::filesystem::exists(directory, ignored);
        return refused(std::format("The directory {} {}.", printable(directory.string()),
                                   exists ? "has no migrations" : "does not exist"));
    }
    return std::move(history->migrations);
}

// ---------------------------------------------------------------------------
// One migration (rules 15 to 18 and 22)
// ---------------------------------------------------------------------------

// Rolls back what is open, so that nothing is left when the command ends. If it fails, the
// connection is lost, and PostgreSQL does it.
void roll_back(pg::connection &connection) {
    if (connection.in_transaction()) {
        [[maybe_unused]] const auto ended = connection.exec("ROLLBACK");
    }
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
        message += "\nThe migration is recorded as unfinished, so apply does not run it again.";
    } else {
        message += "\nThe migration could not be recorded as unfinished, so the next apply runs it again. " +
                   recorded.error().message;
    }
    return refused(std::move(message));
}

[[nodiscard]] auto commit(pg::connection &connection, const stored_migration &migration)
    -> std::expected<void, pg::error> {
    const auto doing = std::format("committing {}", migration.folder);
    const auto committed = connection.exec("COMMIT");
    if (!committed) {
        auto failure = error_while(doing, committed.error());
        if (!connection.is_alive()) {
            failure.error().message += std::format("\nThe connection was lost, so the result is not known. If the "
                                                   "migration was applied, {} has its row.",
                                                   history_table);
        }
        return failure;
    }
    // PostgreSQL also reports success when it turns the commit into a rollback.
    if (committed->command_tag() != "COMMIT") {
        return error_while(doing, {"PostgreSQL rolled the transaction back.", pg::errc::transaction_aborted});
    }
    return {};
}

[[nodiscard]] auto run_migration(pg::connection &connection, const apply_options &options,
                                 const stored_migration &migration) -> std::expected<void, pg::error> {
    const auto begun =
        connection.exec(std::format("SET lock_timeout = '{}s'", options.lock_timeout_seconds))
            .and_then([&](const auto &) { return connection.exec("BEGIN ISOLATION LEVEL READ COMMITTED READ WRITE"); });
    if (!begun) {
        return error_while(std::format("starting {}", migration.folder), begun.error());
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
            roll_back(connection);
            auto failure = *result.failure;
            failure.message = place + describe_error(failure) + "\nNothing of this migration was applied.";
            return std::unexpected(std::move(failure));
        }
    }

    // The file may have changed the role. The second statement gives back the one that the
    // connection string or the server set.
    return connection.exec("RESET SESSION AUTHORIZATION; RESET ROLE")
        .transform_error(
            [](const pg::error &problem) { return error_while("going back to the role", problem).error(); })
        .and_then([&](const auto &) { return record_migration(connection, migration, true); })
        .and_then([&] { return commit(connection, migration); })
        .or_else([&](pg::error problem) -> std::expected<void, pg::error> {
            roll_back(connection);
            return std::unexpected(std::move(problem));
        });
}

// ---------------------------------------------------------------------------
// What is pending (rules 9 to 12)
// ---------------------------------------------------------------------------

[[nodiscard]] auto check_unfinished(std::span<const history_row> rows) -> std::expected<void, pg::error> {
    const auto unfinished = std::ranges::find(rows, false, &history_row::is_finished);
    if (unfinished == rows.end()) {
        return {};
    }
    return refused(std::format("{} is unfinished: it started, but the history does not say that it finished. Atlas "
                               "cannot know what it left in the database, so nothing was run.",
                               printable(unfinished->name)));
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

// The migrations that a database has and the directory does not (rule 12).
[[nodiscard]] auto describe_later(std::span<const history_row> later) -> std::string {
    std::string text = "The database also has these migrations, which are not in the directory:";
    for (const auto &migration : later) {
        text += "\n  " + printable(migration.name);
    }
    return text + "\n";
}

} // namespace

auto apply(const apply_options &options, const std::filesystem::path &directory, std::ostream &output)
    -> std::expected<void, pg::error> {
    const auto read = read_files(options.directory ? std::filesystem::path{*options.directory} : directory);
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

        const auto recorded = read_history_table(*connection);
        if (!recorded) {
            return std::unexpected(recorded.error());
        }
        const std::span<const history_row> rows{recorded->migrations};
        if (auto compared = compare_history(files, rows); !compared) {
            return compared;
        }
        if (rows.size() > files.size() && std::exchange(says_later, false)) {
            output << describe_later(rows.subspan(files.size())) << std::flush;
        }
        if (auto finished = check_unfinished(rows); !finished) {
            return finished;
        }
        if (rows.size() >= files.size()) {
            if (is_first) {
                output << "Nothing is pending.\n";
            }
            return {};
        }

        const auto pending = files.subspan(rows.size());
        if (auto checked = check_pending(pending); !checked) {
            return checked;
        }
        if (!recorded->has_table) {
            // Reads it again to check the privileges on the new table.
            const auto created =
                create_history_table(*connection).and_then([&] { return read_history_table(*connection); });
            if (!created) {
                return std::unexpected(created.error());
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
