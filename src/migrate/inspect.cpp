#include "inspect.hpp"

#include "history.hpp"
#include "history_table.hpp"
#include "instructions.hpp"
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
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace atlas::migrate::detail {

namespace {

constexpr std::string_view nothing_pending = "Nothing is pending.\n";

struct database_state {
    std::vector<stored_migration> files{};
    std::vector<history_row> rows{};
    std::optional<std::string> unfinished{}; // the problem, if a migration is unfinished
};

[[nodiscard]] auto read_state(const database_options &options, const std::filesystem::path &directory)
    -> std::expected<database_state, pg::error> {
    auto files = read_migrations(directory);
    if (!files) {
        return std::unexpected(std::move(files.error()));
    }
    auto connection = open_connection(options.database);
    if (!connection) {
        return std::unexpected(std::move(connection.error()));
    }
    // A runner can start or finish while this reads the history, so it looks for one both
    // before and after.
    const auto before = is_lock_taken(*connection);
    if (!before) {
        return std::unexpected(before.error());
    }
    auto recorded = read_matching_history(*connection, *files, history_access::read);
    if (!recorded) {
        return std::unexpected(std::move(recorded.error()));
    }
    const auto after = is_lock_taken(*connection);
    if (!after) {
        return std::unexpected(after.error());
    }
    auto unfinished = describe_unfinished(*files, recorded->migrations, *before || *after);
    return database_state{
        .files = *std::move(files), .rows = std::move(recorded->migrations), .unfinished = std::move(unfinished)};
}

[[nodiscard]] auto state_of(const history_row &row) -> std::string_view {
    if (!row.is_finished) {
        return "unfinished";
    }
    return row.is_adopted ? "adopted" : "applied";
}

// The states have a column of their own, as wide as the longest.
[[nodiscard]] auto line_of(std::string_view state, std::string_view name) -> std::string {
    return std::format("{:<10}  {}", state, name);
}

} // namespace

auto plan(const database_options &options, const std::filesystem::path &directory, std::ostream &output)
    -> std::expected<void, pg::error> {
    const auto state = read_state(options, directory);
    if (!state) {
        return std::unexpected(state.error());
    }
    output << describe_later(state->files, state->rows);
    const auto pending = pending_migrations(state->files, state->rows);
    if (!pending.empty()) {
        output << "Pending migrations, in order:\n";
    }
    for (const auto &migration : pending) {
        output << "  " << migration.folder << '\n';
        if (is_destructive(migration.up_sql)) {
            output << "    " << destructive_instruction << '\n';
        }
        if (runs_without_transaction(migration.up_sql)) {
            output << "    " << no_transaction_instruction << '\n';
        }
        for (const auto &warning : read_warnings(migration.up_sql)) {
            output << "    " << warning << '\n';
        }
    }
    if (state->unfinished) {
        return refused(*state->unfinished);
    }
    if (pending.empty()) {
        output << nothing_pending;
    }
    return {};
}

auto status(const database_options &options, const std::filesystem::path &directory, std::ostream &output)
    -> std::expected<void, pg::error> {
    const auto state = read_state(options, directory);
    if (!state) {
        return std::unexpected(state.error());
    }
    for (std::size_t index = 0; index < state->rows.size(); ++index) {
        const auto &row = state->rows[index];
        const bool has_file = index < state->files.size();
        output << line_of(state_of(row), has_file ? state->files[index].folder : printable(row.name));
        if (!row.applied_at.empty()) {
            output << "  " << row.applied_at;
        }
        output << (has_file ? "\n" : " (not in the directory)\n");
    }
    const auto pending = pending_migrations(state->files, state->rows);
    for (const auto &migration : pending) {
        output << line_of("pending", migration.folder) << '\n';
    }
    if (state->unfinished) {
        return refused(*state->unfinished);
    }
    if (!pending.empty()) {
        return refused(std::format(
            "{} pending.", pending.size() == 1 ? "1 migration is" : std::format("{} migrations are", pending.size())));
    }
    output << nothing_pending;
    return {};
}

} // namespace atlas::migrate::detail
