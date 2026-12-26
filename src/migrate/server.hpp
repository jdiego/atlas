#pragma once

// What the commands that connect to a database do on the server, apart from the history
// (SPEC-0011, rules 4, 5, 8, 13, 14, 17 to 19 and 22).

#include "atlas/pg/connection.hpp"
#include "atlas/pg/error.hpp"

#include <expected>
#include <iosfwd>
#include <optional>
#include <string>
#include <string_view>

namespace atlas::migrate::detail {

// PostgreSQL's message, which has the detail and the hint, and then the SQLSTATE.
[[nodiscard]] auto describe_error(const pg::error &problem) -> std::string;

// Says what the runner was doing, for an error outside a section: "Error while
// connecting to the database: ...".
[[nodiscard]] auto error_while(std::string_view doing, const pg::error &problem) -> std::unexpected<pg::error>;

// A new connection, with UTF-8 and with transactions that are READ COMMITTED and READ
// WRITE. No error has the connection string.
[[nodiscard]] auto open_connection(const std::string &conninfo) -> std::expected<pg::connection, pg::error>;

// The database, the role and the server of the connection, for a person.
[[nodiscard]] auto describe_connection(pg::connection &connection) -> std::expected<std::string, pg::error>;

// The lock that lets one migration run at a time in each database. The session has it
// until it gives it back or closes. `says_waiting` is whether taking it can still say
// that it waits, which a command does once.
[[nodiscard]] auto take_lock(pg::connection &connection, bool &says_waiting, std::ostream &output)
    -> std::expected<void, pg::error>;
void give_lock_back(pg::connection &connection);

// Whether a session has that lock. It does not try to take it, because a runner that
// tried at the same moment would then wait.
[[nodiscard]] auto is_lock_taken(pg::connection &connection) -> std::expected<bool, pg::error>;

// The error is that of PostgreSQL, without what the runner was doing.
[[nodiscard]] auto begin_transaction(pg::connection &connection) -> std::expected<void, pg::error>;

// `what` is what the transaction has, for the error.
[[nodiscard]] auto commit_transaction(pg::connection &connection, std::string_view what)
    -> std::expected<void, pg::error>;

// Rolls back what is open, so that nothing is left when the command ends. If it fails, the
// connection is lost, and PostgreSQL does it.
void roll_back(pg::connection &connection);

// Lets the statements that follow run and wait for as long as they need.
[[nodiscard]] auto turn_timeouts_off(pg::connection &connection) -> std::expected<void, pg::error>;

struct section_result {
    // The first command that began or ended a transaction, such as "COMMIT". Empty when
    // there was none.
    std::string transaction_command{};
    std::optional<pg::error> failure{};
};

// Runs every statement of a section, and looks at the result of each one, also when a
// later one fails.
[[nodiscard]] auto run_section(pg::connection &connection, std::string_view sql) -> section_result;

} // namespace atlas::migrate::detail
