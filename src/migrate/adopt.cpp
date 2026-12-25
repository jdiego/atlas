#include "adopt.hpp"

#include "atlas/pg/connection.hpp"
#include "history.hpp"
#include "history_table.hpp"
#include "migration_state.hpp"
#include "server.hpp"
#include "text.hpp"

#include <algorithm>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <ostream>
#include <span>
#include <string>
#include <utility>

namespace atlas::migrate::detail {

namespace {

// The name can be a connection string in the wrong place, which can have a password.
[[nodiscard]] auto not_in_directory(const std::string &name, const std::filesystem::path &directory,
                                    const stored_migration &example) -> std::unexpected<pg::error> {
    return refused(std::format("{} is not in the directory {}. adopt needs the full name of a folder there, such as "
                               "{}.",
                               is_migration_name(name) ? printable(name) : "The given migration",
                               printable(directory.string()), example.folder));
}

// Records all of them, or none.
[[nodiscard]] auto record(pg::connection &connection, std::span<const stored_migration> migrations)
    -> std::expected<void, pg::error> {
    if (const auto begun = begin_transaction(connection); !begun) {
        return error_while("starting to write in the history", begun.error());
    }
    for (const auto &migration : migrations) {
        if (auto recorded = record_adopted(connection, migration); !recorded) {
            roll_back(connection);
            return recorded;
        }
    }
    return commit_transaction(connection, "the history");
}

} // namespace

auto adopt(const database_options &options, const std::filesystem::path &directory, std::ostream &output)
    -> std::expected<void, pg::error> {
    const auto read = read_migrations(directory);
    if (!read) {
        return std::unexpected(read.error());
    }
    const std::span<const stored_migration> files{*read};
    const auto named = std::ranges::find(files, options.migration, &stored_migration::folder);
    if (named == files.end()) {
        return not_in_directory(options.migration, directory, files.back());
    }
    const auto index = static_cast<std::size_t>(named - files.begin());

    auto connection = open_connection(options.database);
    if (!connection) {
        return std::unexpected(std::move(connection.error()));
    }
    const auto place = describe_connection(*connection);
    if (!place) {
        return std::unexpected(place.error());
    }
    output << *place << '\n' << std::flush;
    bool says_waiting = true;
    if (auto locked = take_lock(*connection, says_waiting, output); !locked) {
        return locked;
    }

    const auto recorded = read_matching_history(*connection, files, history_access::write);
    if (!recorded) {
        return std::unexpected(recorded.error());
    }
    const std::span<const history_row> rows{recorded->migrations};
    output << describe_later(files, rows);
    const bool is_recorded = index < rows.size();
    if (is_recorded && rows[index].is_finished) {
        output << named->folder << " is already applied, so nothing was changed.\n";
        return {};
    }
    if (!is_recorded) {
        if (const auto unfinished = describe_unfinished(files, rows)) {
            return refused("Nothing was adopted. " + *unfinished);
        }
    }
    if (!recorded->has_table) {
        if (auto created = create_history_table(*connection); !created) {
            return created;
        }
    }
    const auto first = is_recorded ? index : rows.size();
    const auto adopted = files.subspan(first, index - first + 1);
    if (auto done = record(*connection, adopted); !done) {
        return done;
    }
    // Or an apply that starts right after this one could find it taken for a moment.
    give_lock_back(*connection);
    for (const auto &migration : adopted) {
        output << "Adopted " << migration.folder << '\n';
    }
    output << "Atlas ran nothing, and did not compare the tables of the database with these migrations.\n";
    return {};
}

} // namespace atlas::migrate::detail
