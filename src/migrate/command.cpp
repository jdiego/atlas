#include "atlas/migrate/command.hpp"

#include "adopt.hpp"
#include "apply.hpp"
#include "atlas/migrate/generate.hpp"
#include "atlas/migrate/snapshot.hpp"
#include "checks.hpp"
#include "command_line.hpp"
#include "find.hpp"
#include "history.hpp"
#include "inspect.hpp"
#include "instructions.hpp"
#include "plan.hpp"
#include "up_sql.hpp"

#include <algorithm>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace atlas::migrate {

namespace {

constexpr int success = 0;
constexpr int problem_to_fix = 1;
constexpr int wrong_command_line = 2;

[[nodiscard]] auto refused(std::string message) -> std::unexpected<pg::error> {
    return std::unexpected(pg::error{std::move(message), pg::errc::invalid_state});
}

// The title, then one line for each item.
[[nodiscard]] auto list(std::string_view title, const std::vector<std::string> &items) -> std::string {
    std::string text{title};
    for (const auto &item : items) {
        text += "\n  " + item;
    }
    return text;
}

// ---------------------------------------------------------------------------
// Drops (SPEC-0010, rule 20)
// ---------------------------------------------------------------------------

[[nodiscard]] auto has_same_columns(const table &left, const table &right) -> bool {
    return std::ranges::is_permutation(left.columns, right.columns, [](const column &one, const column &other) {
        return one.name == other.name && one.type == other.type;
    });
}

// The options that would make a drop a rename. The table of a dropped column is in both
// schemas.
[[nodiscard]] auto possible_renames(const schema &before, const schema &after, const dropped_object &drop)
    -> std::vector<std::string> {
    std::vector<std::string> options;
    const auto add = [&](const auto &rename) {
        if (auto option = detail::rename_option(rename)) {
            options.push_back(*std::move(option));
        }
    };
    const auto &old_table = *detail::find_table(before, drop.table);
    if (!drop.column) {
        for (const auto &table : after.tables) {
            if (table.name.schema == drop.table.schema && detail::find_table(before, table.name) == nullptr &&
                has_same_columns(old_table, table)) {
                add(table_rename{.from = drop.table, .to = table.name});
            }
        }
        return options;
    }
    const auto &old_column = *detail::find_column(old_table, *drop.column);
    for (const auto &column : detail::find_table(after, drop.table)->columns) {
        if (column.type == old_column.type && detail::find_column(old_table, column.name) == nullptr) {
            add(column_rename{.table = drop.table, .from = *drop.column, .to = column.name});
        }
    }
    return options;
}

[[nodiscard]] auto describe_drops(const detail::planned_migration &plan) -> std::string {
    std::vector<std::string> dropped;
    std::vector<std::string> options;
    for (const auto &drop : plan.result.drops) {
        const auto table = detail::spelled_name(drop.table);
        dropped.push_back(drop.column ? std::format("column {}.{}", table, *drop.column) : "table " + table);
        options.append_range(possible_renames(plan.before, plan.result.contents, drop));
    }
    auto text = list("This migration drops:", dropped) +
                "\nNothing was written. To drop them and their data, add --allow-destructive.";
    if (!options.empty()) {
        text += list("\nIf one of them only has a new name, use its option instead:", options);
    }
    return text;
}

// ---------------------------------------------------------------------------
// The commands
// ---------------------------------------------------------------------------

struct current_state {
    detail::history history{};
    detail::planned_migration plan{};
};

// Checks the files before it looks at the mapping.
[[nodiscard]] auto read_state(const std::expected<schema, pg::error> &mapping, const std::filesystem::path &directory,
                              const renames &declared) -> std::expected<current_state, pg::error> {
    auto history = detail::read_history(directory);
    if (!history) {
        return std::unexpected(std::move(history.error()));
    }
    if (!mapping) {
        return std::unexpected(mapping.error());
    }
    auto plan = detail::plan_migration(history->contents, *mapping, declared);
    if (!plan) {
        return std::unexpected(std::move(plan.error()));
    }
    return current_state{.history = *std::move(history), .plan = *std::move(plan)};
}

// Turns what generate_migration() gives into what the options ask for.
[[nodiscard]] auto apply_options(const detail::command_line &options, const schema &old_schema,
                                 detail::planned_migration plan) -> std::expected<migration, pg::error> {
    auto &result = plan.result;
    if (options.empty) {
        if (!result.changes.empty()) {
            return refused(list("--empty needs a mapping without changes, but it has these:", result.changes));
        }
        migration empty{.contents = old_schema, .steps_by_hand = 1};
        detail::append_step_by_hand(empty.up_sql, {"Write the statements of this migration."});
        return empty;
    }
    if (options.manual && result.changes.empty()) {
        return refused("--manual needs a mapping with changes, but it has none.");
    }
    if (!result.drops.empty() && !options.allow_destructive) {
        return refused(describe_drops(plan));
    }
    if (options.manual) {
        std::vector<std::string> comments{"Make these changes:"};
        for (const auto &change : result.changes) {
            comments.push_back("  " + change);
        }
        result.up_sql.clear();
        detail::append_step_by_hand(result.up_sql, comments);
        if (!result.drops.empty()) {
            detail::mark_destructive(result.up_sql);
        }
        result.warnings.clear();
        result.steps_by_hand = 1;
        return std::move(result);
    }
    if (plan.refusal) {
        return std::unexpected(*std::move(plan.refusal));
    }
    return std::move(result);
}

// Returns what to print.
[[nodiscard]] auto make(const detail::command_line &options, const std::expected<schema, pg::error> &mapping,
                        const std::filesystem::path &directory) -> std::expected<std::string, pg::error> {
    auto state = read_state(mapping, directory, options.renamed);
    if (!state) {
        return std::unexpected(std::move(state.error()));
    }
    const auto &history = state->history;
    const auto created = apply_options(options, history.contents, std::move(state->plan));
    if (!created) {
        return std::unexpected(created.error());
    }
    if (created->up_sql.empty()) {
        return "The mapping has no changes, so nothing was written.";
    }

    auto snapshot_text = write_snapshot({.parent = history.newest, .contents = created->contents});
    if (!snapshot_text) {
        return std::unexpected(std::move(snapshot_text.error()));
    }
    const detail::migration_files files{.folder = detail::migration_folder(history.newest_number + 1, options.name),
                                        .up_sql = created->up_sql,
                                        .schema_json = *std::move(snapshot_text)};
    if (auto written = detail::write_migration(directory, files); !written) {
        return std::unexpected(std::move(written.error()));
    }

    auto text = list("Wrote " + (directory / files.folder).generic_string(), created->changes);
    for (const auto &warning : created->warnings) {
        text += "\nwarning: " + warning;
    }
    if (created->steps_by_hand > 0) {
        text += std::format("\nup.sql has {} step{} by hand, marked with \"{}\". check fails until {} written.",
                            created->steps_by_hand, created->steps_by_hand == 1 ? "" : "s", detail::todo_instruction,
                            created->steps_by_hand == 1 ? "it is" : "they are");
    }
    return text;
}

[[nodiscard]] auto check(const std::expected<schema, pg::error> &mapping, const std::filesystem::path &directory)
    -> std::expected<std::string, pg::error> {
    const auto state = read_state(mapping, directory, {});
    if (!state) {
        return std::unexpected(state.error());
    }
    if (const auto &changes = state->plan.result.changes; !changes.empty()) {
        return refused(list("The mapping has changes without a migration:", changes));
    }
    return "The migrations are valid and match the mapping.";
}

// They print what they do while they run, because that can take long.
[[nodiscard]] auto run_on_database(const detail::command_line &options, const std::filesystem::path &default_directory,
                                   std::ostream &output) -> std::expected<void, pg::error> {
    const auto &database = options.database;
    const auto directory = database.directory ? std::filesystem::path{*database.directory} : default_directory;
    switch (options.selected) {
    case detail::command::plan:
        return detail::plan(database, directory, output);
    case detail::command::status:
        return detail::status(database, directory, output);
    case detail::command::adopt:
        return detail::adopt(database, directory, output);
    default:
        return detail::apply(database, directory, output);
    }
}

} // namespace

auto run_command(std::span<const std::string> arguments, const std::expected<schema, pg::error> &mapping,
                 const std::filesystem::path &directory, std::ostream &output, std::ostream &errors) -> int {
    const auto options = detail::parse_command_line(arguments);
    if (!options) {
        errors << options.error().message << "\n\n" << detail::usage;
        return wrong_command_line;
    }
    if (options->selected != detail::command::make && options->selected != detail::command::check) {
        const auto done = run_on_database(*options, directory, output);
        if (!done) {
            errors << done.error().message << '\n';
        }
        return done ? success : problem_to_fix;
    }
    const auto result =
        options->selected == detail::command::make ? make(*options, mapping, directory) : check(mapping, directory);
    if (!result) {
        errors << result.error().message << '\n';
        return problem_to_fix;
    }
    output << *result << '\n';
    return success;
}

} // namespace atlas::migrate
