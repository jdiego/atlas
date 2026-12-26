#include "apply.hpp"

#include "atlas/pg/connection.hpp"
#include "history.hpp"
#include "history_table.hpp"
#include "migration_state.hpp"
#include "server.hpp"
#include "text.hpp"
#include "up_sql.hpp"

#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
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

// A migration that runs now. `is_retry` is whether the history already has it, as
// unfinished.
struct attempt {
    const stored_migration &migration;
    bool is_retry{};
};

[[nodiscard]] auto place_of(const stored_migration &migration, std::size_t number, const section &section)
    -> std::string {
    return std::format("{}, section {}, line {}: ", up_sql_of(migration), number, section.line);
}

// When the first one fails, the tables may already exist (rule 22).
[[nodiscard]] auto adopt_hint(const stored_migration &migration) -> std::string_view {
    return migration.number == 1 ? "\nIf the tables of this database were created in another way, such as with psql, "
                                   "record the migrations that it already has with: adopt <migration>"
                                 : "";
}

// How the message of a migration that failed ends, by what the history says about it.
[[nodiscard]] auto what_next(const stored_migration &migration, bool is_unfinished) -> std::string {
    return is_unfinished
               ? "\nThe migration is unfinished, so apply does not run it again by itself." + way_out(migration.folder)
               : std::string{adopt_hint(migration)};
}

// The same after a failure that PostgreSQL took back.
[[nodiscard]] auto nothing_changed(const attempt &attempt) -> std::string {
    return (attempt.is_retry ? "\nThis try changed nothing." : "\nNothing of this migration was applied.") +
           what_next(attempt.migration, attempt.is_retry);
}

[[nodiscard]] auto describe_transaction_command(const section_result &result) -> std::string {
    auto message = std::format("up.sql cannot control the transaction, but a statement did ({}). The database may be "
                               "partly changed.",
                               result.transaction_command);
    if (result.failure) {
        message += "\nA statement also failed: " + describe_error(*result.failure);
    }
    return message;
}

// The row that says that the migration started, or that it finished.
[[nodiscard]] auto record(pg::connection &connection, const attempt &attempt, bool is_finished)
    -> std::expected<void, pg::error> {
    return attempt.is_retry ? update_migration(connection, attempt.migration, is_finished)
                            : record_migration(connection, attempt.migration, is_finished);
}

// `was_unfinished` is what the history says if the commit fails.
[[nodiscard]] auto commit(pg::connection &connection, const stored_migration &migration, std::string_view what,
                          bool was_unfinished) -> std::expected<void, pg::error> {
    auto committed = commit_transaction(connection, what);
    // After a lost connection it may have finished, so only status can say what to do.
    if (!committed && (connection.is_alive() || !was_unfinished)) {
        committed.error().message += what_next(migration, was_unfinished);
    }
    return committed;
}

// ---------------------------------------------------------------------------
// In a transaction (rules 15 to 18 and 22)
// ---------------------------------------------------------------------------

// The file took the transaction from the runner. This records it, so that the next apply
// does not run it on a database that may have a part of it (rule 17).
[[nodiscard]] auto file_controls_transaction(pg::connection &connection, const std::string &conninfo,
                                             const attempt &attempt, std::string message)
    -> std::unexpected<pg::error> {
    roll_back(connection);
    const auto &migration = attempt.migration;
    // The file may have changed the role or the settings of its own connection, which
    // stays open because it has the lock. A retry is already recorded.
    const auto recorded = attempt.is_retry ? std::expected<void, pg::error>{}
                                           : open_connection(conninfo).and_then([&](pg::connection other) {
                                                 return record_migration(other, migration, false);
                                             });
    if (recorded) {
        message += what_next(migration, true);
    } else {
        message += "\nThe migration could not be recorded as unfinished, so the next apply runs it again. " +
                   recorded.error().message;
        message += adopt_hint(migration);
    }
    return refused(std::move(message));
}

[[nodiscard]] auto run_in_transaction(pg::connection &connection, const database_options &options,
                                      const attempt &attempt) -> std::expected<void, pg::error> {
    const auto &migration = attempt.migration;
    const auto fail = [&](pg::error problem, const std::string &ending) -> std::expected<void, pg::error> {
        roll_back(connection);
        problem.message += ending;
        return std::unexpected(std::move(problem));
    };
    const auto begun = connection.exec(std::format("SET lock_timeout = '{}s'", options.lock_timeout_seconds))
                           .and_then([&](const auto &) { return begin_transaction(connection); });
    if (!begun) {
        return fail(error_while(std::format("starting {}", migration.folder), begun.error()).error(),
                    what_next(migration, attempt.is_retry));
    }

    std::size_t number = 0;
    for (const auto &section : read_sections(migration.up_sql)) {
        const auto place = place_of(migration, ++number, section);
        const auto result = run_section(connection, section.text);
        if (!result.transaction_command.empty()) {
            return file_controls_transaction(connection, options.database, attempt,
                                             place + describe_transaction_command(result));
        }
        if (result.failure) {
            auto failure = *result.failure;
            failure.message = place + describe_error(failure);
            return fail(std::move(failure), nothing_changed(attempt));
        }
    }

    // The file may have changed the role. The second statement gives back the one that the
    // connection string or the server set.
    const auto recorded = connection.exec("RESET SESSION AUTHORIZATION; RESET ROLE")
                              .transform_error([](const pg::error &problem) {
                                  return error_while("going back to the role", problem).error();
                              })
                              .and_then([&](const auto &) { return record(connection, attempt, true); });
    if (!recorded) {
        return fail(recorded.error(), what_next(migration, attempt.is_retry));
    }
    return commit(connection, migration, migration.folder, attempt.is_retry);
}

// ---------------------------------------------------------------------------
// Outside a transaction (rules 19 and 22)
// ---------------------------------------------------------------------------

// Writes the row in a transaction of its own.
[[nodiscard]] auto record_alone(pg::connection &connection, const attempt &attempt, bool is_finished)
    -> std::expected<void, pg::error> {
    const auto &migration = attempt.migration;
    auto recorded = begin_transaction(connection)
                        .transform_error([](const pg::error &problem) {
                            return error_while("starting to write in the history", problem).error();
                        })
                        .and_then([&] { return record(connection, attempt, is_finished); });
    if (!recorded) {
        roll_back(connection);
        recorded.error().message += what_next(migration, attempt.is_retry);
        return recorded;
    }
    return commit(connection, migration,
                  std::format("the {} of {} in the history", is_finished ? "end" : "start", migration.folder),
                  attempt.is_retry);
}

[[nodiscard]] auto run_alone(pg::connection &connection, const std::string &conninfo, const attempt &attempt)
    -> std::expected<void, pg::error> {
    const auto &migration = attempt.migration;
    const auto section = read_sections(migration.up_sql).front(); // the only one
    const auto place = place_of(migration, 1, section);
    const auto fail = [&](pg::error problem, std::string message) -> std::expected<void, pg::error> {
        problem.message = place + std::move(message);
        return std::unexpected(std::move(problem));
    };

    // PostgreSQL refuses to parse more than one statement. If they ran, it would put them
    // in one transaction.
    if (const auto parsed = connection.prepare("", section.text); !parsed) {
        return fail(parsed.error(), describe_error(parsed.error()) + nothing_changed(attempt));
    }
    // From here on the migration is unfinished, also if this program stops.
    if (const auto started = record_alone(connection, attempt, false); !started) {
        return fail(started.error(),
                    "the statement did not run, because its start could not be recorded.\n" + started.error().message);
    }
    if (const auto ready = turn_timeouts_off(connection); !ready) {
        return fail(ready.error(), ready.error().message + what_next(migration, true));
    }
    const auto result = run_section(connection, section.text);
    if (!result.transaction_command.empty()) {
        roll_back(connection);
        return refused(place + describe_transaction_command(result) + what_next(migration, true));
    }
    if (result.failure) {
        return fail(*result.failure, describe_error(*result.failure) + what_next(migration, true));
    }

    // The statement may have changed the role or the settings of its own connection, which
    // stays open because it has the lock. The other one does not need the lock.
    const auto finished = open_connection(conninfo)
                              .transform_error([&](pg::error problem) {
                                  problem.message += what_next(migration, true);
                                  return problem;
                              })
                              .and_then([&](pg::connection other) {
                                  return record_alone(other, {.migration = migration, .is_retry = true}, true);
                              });
    if (!finished) {
        return fail(finished.error(),
                    "the statement finished, but this could not be recorded.\n" + finished.error().message);
    }
    return {};
}

[[nodiscard]] auto run_migration(pg::connection &connection, const database_options &options, const attempt &attempt)
    -> std::expected<void, pg::error> {
    return runs_without_transaction(attempt.migration.up_sql) ? run_alone(connection, options.database, attempt)
                                                              : run_in_transaction(connection, options, attempt);
}

// Only an unfinished migration can be tried again (rule 21).
[[nodiscard]] auto check_retry(std::span<const stored_migration> files, std::span<const history_row> rows,
                               std::size_t index) -> std::expected<void, pg::error> {
    const bool is_recorded = index < rows.size();
    if (is_recorded && !rows[index].is_finished) {
        return {};
    }
    auto message = std::format("{} is {}, and --retry is only for an unfinished migration. Nothing was run.",
                               files[index].folder, is_recorded ? "already applied" : "pending");
    if (const auto unfinished = describe_unfinished(files, rows)) {
        message += "\n" + *unfinished;
    }
    return refused(std::move(message));
}

} // namespace

auto apply(const database_options &options, const std::filesystem::path &directory, std::ostream &output)
    -> std::expected<void, pg::error> {
    const auto read = read_migrations(directory);
    if (!read) {
        return std::unexpected(read.error());
    }
    const std::span<const stored_migration> files{*read};
    std::optional<std::size_t> retried; // only until it has run
    if (options.retry) {
        const auto found = find_migration(files, *options.retry, directory, "--retry");
        if (!found) {
            return std::unexpected(found.error());
        }
        retried = *found;
    }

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
        const auto pending = pending_migrations(files, rows);
        if (retried) {
            if (auto checked = check_retry(files, rows, *retried); !checked) {
                return checked;
            }
        } else if (const auto unfinished = describe_unfinished(files, rows)) {
            return refused(*unfinished);
        } else if (pending.empty()) {
            if (is_first) {
                output << "Nothing is pending.\n";
            }
            return {};
        }

        if (!recorded->has_table) {
            if (auto created = create_history_table(*connection); !created) {
                return created;
            }
        }
        const attempt next{.migration = retried ? files[*retried] : pending.front(), .is_retry = retried.has_value()};
        if (auto applied = run_migration(*connection, options, next); !applied) {
            return applied;
        }
        output << "Applied " << next.migration.folder << '\n' << std::flush;
        // The server takes a moment to see that a connection closed, and the next one
        // would wait for this lock meanwhile.
        give_lock_back(*connection);
        // After a retry there is one more turn, because another one can be unfinished too.
        if (!retried && pending.size() == 1) {
            return {};
        }
        retried.reset();
        is_first = false;
    }
}

} // namespace atlas::migrate::detail
