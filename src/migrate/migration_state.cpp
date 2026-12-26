#include "migration_state.hpp"

#include "text.hpp"

#include <algorithm>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace atlas::migrate::detail {

auto refused(std::string message) -> std::unexpected<pg::error> {
    return std::unexpected(pg::error{std::move(message), pg::errc::invalid_state});
}

auto read_migrations(const std::filesystem::path &directory)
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

auto find_migration(std::span<const stored_migration> files, const std::string &name,
                    const std::filesystem::path &directory, std::string_view who)
    -> std::expected<std::size_t, pg::error> {
    const auto found = std::ranges::find(files, name, &stored_migration::folder);
    if (found != files.end()) {
        return static_cast<std::size_t>(found - files.begin());
    }
    // The name can be a connection string in the wrong place, which can have a password.
    return refused(std::format("{} is not in the directory {}. {} needs the full name of a folder there, such as {}.",
                               is_migration_name(name) ? printable(name) : "The given migration",
                               printable(directory.string()), who, files.back().folder));
}

auto read_matching_history(pg::connection &connection, std::span<const stored_migration> files, history_access access)
    -> std::expected<recorded_history, pg::error> {
    auto recorded = read_history_table(connection, access);
    if (recorded) {
        if (auto compared = compare_history(files, recorded->migrations); !compared) {
            return std::unexpected(std::move(compared.error()));
        }
    }
    return recorded;
}

auto pending_migrations(std::span<const stored_migration> files, std::span<const history_row> rows)
    -> std::span<const stored_migration> {
    return files.subspan(std::min(files.size(), rows.size()));
}

auto describe_later(std::span<const stored_migration> files, std::span<const history_row> rows) -> std::string {
    if (rows.size() <= files.size()) {
        return {};
    }
    std::string text = "The database also has these migrations, which are not in the directory:\n";
    for (const auto &migration : rows.subspan(files.size())) {
        text += "  " + printable(migration.name) + "\n";
    }
    return text;
}

auto describe_unfinished(std::span<const stored_migration> files, std::span<const history_row> rows,
                         bool may_be_running) -> std::optional<std::string> {
    const auto unfinished = std::ranges::find(rows, false, &history_row::is_finished);
    if (unfinished == rows.end()) {
        return std::nullopt;
    }
    auto text = std::format("{} is unfinished: it started, but the history does not say that it finished. Until it "
                            "is finished, apply runs nothing else.",
                            printable(unfinished->name));
    if (may_be_running) {
        text += "\nAnother runner is working on this database, so the migration may still be running. Wait for that "
                "runner before you change anything.";
    }
    const auto index = static_cast<std::size_t>(unfinished - rows.begin());
    text += index < files.size() ? way_out(files[index].folder)
                                 : "\nAtlas cannot know what it left in the database. It is not in the directory, and "
                                   "only a directory that has it can finish it.";
    return text;
}

auto way_out(std::string_view folder) -> std::string {
    return std::format("\nAtlas cannot know what it left in the database, so look at it first. Then use one of these:"
                       "\n  if you removed what it left, to run it again: apply --retry {0}"
                       "\n  if you finished it by hand, to record that: adopt {0}",
                       folder);
}

} // namespace atlas::migrate::detail
