#include "history_table.hpp"

#include "atlas/pg/result.hpp"
#include "server.hpp"
#include "sha256.hpp"
#include "text.hpp"

#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

namespace atlas::migrate::detail {

namespace {

// It looks in the catalog, because to_regclass() fails for a role without USAGE on the
// schema. The columns are sorted by name.
constexpr std::string_view inspect_sql = R"(
SELECT current_user,
       pg_catalog.has_schema_privilege(n.oid, 'USAGE'),
       pg_catalog.has_schema_privilege(n.oid, 'CREATE'),
       c.relkind,
       (SELECT pg_catalog.string_agg(a.attname || ' ' || pg_catalog.format_type(a.atttypid, a.atttypmod), ', '
                                     ORDER BY a.attname COLLATE "C")
        FROM pg_catalog.pg_attribute a WHERE a.attrelid = c.oid AND a.attnum > 0 AND NOT a.attisdropped),
       pg_catalog.has_table_privilege(c.oid, 'SELECT'),
       pg_catalog.has_table_privilege(c.oid, 'INSERT'),
       pg_catalog.has_table_privilege(c.oid, 'UPDATE'),
       pg_catalog.pg_get_userbyid(c.relowner),
       (SELECT o.rolsuper OR o.rolname = current_user OR o.oid = d.datdba
        FROM pg_catalog.pg_roles o, pg_catalog.pg_database d
        WHERE o.oid = c.relowner AND d.datname = pg_catalog.current_database())
FROM pg_catalog.pg_namespace n
LEFT JOIN pg_catalog.pg_class c ON c.relnamespace = n.oid AND c.relname = 'atlas_migrations'
WHERE n.nspname = 'public')";

constexpr std::string_view expected_columns = "adopted boolean, applied_at timestamp with time zone, checksum text, "
                                              "name text, number bigint";

constexpr std::string_view create_sql = R"(
CREATE TABLE public.atlas_migrations (
    number bigint PRIMARY KEY,
    name text NOT NULL,
    checksum text NOT NULL,
    adopted boolean NOT NULL,
    applied_at timestamp with time zone
))";

constexpr std::string_view read_sql =
    "SELECT number, name, checksum, applied_at IS NOT NULL, adopted, "
    "pg_catalog.to_char(applied_at AT TIME ZONE 'UTC', 'YYYY-MM-DD HH24:MI:SS \"UTC\"') "
    "FROM public.atlas_migrations ORDER BY number";

// The time is when the migration finished, not when its transaction began.
constexpr std::string_view record_sql =
    "INSERT INTO public.atlas_migrations (number, name, checksum, adopted, applied_at) "
    "VALUES ($1, $2, $3, false, CASE WHEN $4::boolean THEN pg_catalog.clock_timestamp() END)";

constexpr std::string_view update_sql = "UPDATE public.atlas_migrations SET checksum = $2, adopted = false, "
                                        "applied_at = CASE WHEN $3::boolean THEN pg_catalog.clock_timestamp() END "
                                        "WHERE number = $1 AND applied_at IS NULL";

constexpr std::string_view record_adopted_sql =
    "INSERT INTO public.atlas_migrations (number, name, checksum, adopted, applied_at) "
    "VALUES ($1, $2, $3, true, pg_catalog.clock_timestamp()) "
    "ON CONFLICT (number) DO UPDATE "
    "SET checksum = excluded.checksum, adopted = excluded.adopted, applied_at = excluded.applied_at";

[[nodiscard]] auto refused(std::string message) -> std::unexpected<pg::error> {
    return std::unexpected(pg::error{std::move(message), pg::errc::invalid_state});
}

// An empty text for NULL.
[[nodiscard]] auto text_at(const pg::result &result, std::size_t row, std::size_t column) -> std::string_view {
    return result.get(row, column).value_or(std::nullopt).value_or("");
}

[[nodiscard]] auto error_in_history(const pg::error &problem) -> std::unexpected<pg::error> {
    return error_while(std::format("reading the history in {}", history_table), problem);
}

[[nodiscard]] auto error_in_record(const stored_migration &migration, const pg::error &problem)
    -> std::unexpected<pg::error> {
    return error_while(std::format("writing {} in the history", migration.folder), problem);
}

// Whether the table exists, or what stops this role or this version from using it.
[[nodiscard]] auto find_table(pg::connection &connection, history_access access) -> std::expected<bool, pg::error> {
    const bool writes = access == history_access::write;
    const auto found = connection.exec(inspect_sql);
    if (!found) {
        return error_in_history(found.error());
    }
    if (found->empty()) {
        if (!writes) {
            return false;
        }
        return refused(std::format("The database has no schema public, where {} belongs.", history_table));
    }
    const auto is_true = [&](std::size_t column) { return text_at(*found, 0, column) == "t"; };
    const auto role = printable(text_at(*found, 0, 0));
    const auto kind = text_at(*found, 0, 3);
    if (kind.empty() && !writes) {
        return false;
    }
    if (!is_true(1)) {
        return refused(
            std::format("The role {} needs USAGE on the schema public, for the history in {}.", role, history_table));
    }
    if (kind.empty()) {
        if (!is_true(2)) {
            return refused(std::format("The role {} needs CREATE on the schema public, to create the history in {}.",
                                       role, history_table));
        }
        return false;
    }
    if (kind != "r" && kind != "p") {
        return refused(std::format("{} is not a table, so it cannot be the history.", history_table));
    }
    // The owner can add a trigger, which runs with the privileges of the role that writes.
    if (!is_true(9)) {
        return refused(std::format(
            "{0} belongs to the role {1}, which is not the role of this connection, the owner of the database or a "
            "superuser. That role can make the table run code as {2}. If this is your history, check its rows and "
            "its triggers, and then change its owner with ALTER TABLE {0} OWNER TO.",
            history_table, printable(text_at(*found, 0, 8)), role));
    }
    if (const auto columns = text_at(*found, 0, 4); columns != expected_columns) {
        return refused(std::format("{} does not have the columns of this version of Atlas. A later version may have "
                                   "written it.\n  expected: {}\n  found: {}",
                                   history_table, expected_columns, columns));
    }
    std::string missing;
    for (const auto &[column, privilege, is_needed] : std::array{
             std::tuple{5U, "SELECT", true}, std::tuple{6U, "INSERT", writes}, std::tuple{7U, "UPDATE", writes}}) {
        if (is_needed && !is_true(column)) {
            missing += (missing.empty() ? "" : ", ") + std::string{privilege};
        }
    }
    if (!missing.empty()) {
        return refused(std::format("The role {} needs {} on {}.", role, missing, history_table));
    }
    return true;
}

} // namespace

auto checksum_of(std::string_view up_sql) -> std::string {
    std::string text;
    text.reserve(up_sql.size());
    for (std::size_t index = 0; index < up_sql.size(); ++index) {
        if (!up_sql.substr(index).starts_with("\r\n")) {
            text.push_back(up_sql[index]);
        }
    }
    return sha256_hex(text);
}

auto read_history_table(pg::connection &connection, history_access access)
    -> std::expected<recorded_history, pg::error> {
    const auto has_table = find_table(connection, access);
    if (!has_table) {
        return std::unexpected(has_table.error());
    }
    recorded_history history{.has_table = *has_table};
    if (!*has_table) {
        return history;
    }
    const auto rows = connection.exec(read_sql);
    if (!rows) {
        return error_in_history(rows.error());
    }
    for (std::size_t row = 0; row < rows->rows(); ++row) {
        const auto number_text = text_at(*rows, row, 0);
        std::int64_t number = 0;
        std::from_chars(number_text.data(), number_text.data() + number_text.size(), number);
        history.migrations.push_back({.number = number,
                                      .name = std::string{text_at(*rows, row, 1)},
                                      .checksum = std::string{text_at(*rows, row, 2)},
                                      .is_finished = text_at(*rows, row, 3) == "t",
                                      .is_adopted = text_at(*rows, row, 4) == "t",
                                      .applied_at = std::string{text_at(*rows, row, 5)}});
    }
    return history;
}

auto create_history_table(pg::connection &connection) -> std::expected<void, pg::error> {
    // A statement on its own is a transaction of its own.
    if (const auto created = connection.exec(create_sql); !created) {
        return error_while(std::format("creating the history in {}", history_table), created.error());
    }
    return find_table(connection, history_access::write).transform([](bool) {});
}

auto record_migration(pg::connection &connection, const stored_migration &migration, bool is_finished)
    -> std::expected<void, pg::error> {
    const auto number = std::to_string(migration.number);
    const auto checksum = checksum_of(migration.up_sql);
    const std::array<pg::text_param, 4> parameters{number, migration.folder, checksum, is_finished ? "t" : "f"};
    if (const auto recorded = connection.exec_params(record_sql, parameters); !recorded) {
        return error_in_record(migration, recorded.error());
    }
    return {};
}

auto update_migration(pg::connection &connection, const stored_migration &migration, bool is_finished)
    -> std::expected<void, pg::error> {
    const auto number = std::to_string(migration.number);
    const auto checksum = checksum_of(migration.up_sql);
    const std::array<pg::text_param, 3> parameters{number, checksum, is_finished ? "t" : "f"};
    const auto updated = connection.exec_params(update_sql, parameters);
    if (!updated) {
        return error_in_record(migration, updated.error());
    }
    if (updated->affected_rows() != 1) {
        return error_in_record(migration, {"the history no longer has it as unfinished.", pg::errc::invalid_state});
    }
    return {};
}

auto record_adopted(pg::connection &connection, const stored_migration &migration) -> std::expected<void, pg::error> {
    const auto number = std::to_string(migration.number);
    const auto checksum = checksum_of(migration.up_sql);
    const std::array<pg::text_param, 3> parameters{number, migration.folder, checksum};
    if (const auto recorded = connection.exec_params(record_adopted_sql, parameters); !recorded) {
        return error_in_record(migration, recorded.error());
    }
    return {};
}

auto compare_history(std::span<const stored_migration> files, std::span<const history_row> rows)
    -> std::expected<void, pg::error> {
    for (std::size_t index = 0; index < rows.size(); ++index) {
        const auto &row = rows[index];
        const auto *const file = index < files.size() ? &files[index] : nullptr;
        if (std::cmp_not_equal(row.number, index + 1)) {
            const auto missing =
                file != nullptr ? printable(file->folder) : std::format("a migration with the number {}", index + 1);
            return refused(std::format("The history does not have {}, but it has {} with the number {}.", missing,
                                       printable(row.name), row.number));
        }
        if (file == nullptr) {
            continue;
        }
        if (row.name != file->folder) {
            return refused(std::format("The migration with the number {} is {} in the history, but {} in the "
                                       "directory. Restore the name of the folder.",
                                       row.number, printable(row.name), printable(file->folder)));
        }
        // A person may have to correct the file of a migration that did not finish.
        if (row.is_finished && row.checksum != checksum_of(file->up_sql)) {
            return refused(std::format("{} has changed since it was applied. Restore the file, and make a new "
                                       "migration for the change.",
                                       printable(file->folder + "/up.sql")));
        }
    }
    return {};
}

} // namespace atlas::migrate::detail
