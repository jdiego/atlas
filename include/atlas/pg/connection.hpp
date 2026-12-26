#pragma once

#include "atlas/pg/error.hpp"
#include "atlas/pg/result.hpp"
#include "atlas/pg/types.hpp"
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
namespace atlas::pg {

using text_param = std::optional<std::string_view>;
using text_parameters = std::span<const text_param>;
enum class poll_state : std::uint8_t {
    reading,
    writing,
    active,
    ready,
};

class connection {
public:
    connection() noexcept;
    ~connection();

    connection(const connection &) = delete;
    auto operator=(const connection &) -> connection & = delete;

    connection(connection &&) noexcept;
    auto operator=(connection &&) noexcept -> connection &;

    [[nodiscard]] static auto connect(std::string_view conninfo) -> std::expected<connection, error>;
    [[nodiscard]] static auto connect_start(std::string_view conninfo) -> std::expected<connection, error>;

    // Whether libpq can parse the connection string. When it cannot, the message of
    // connect() may quote part of the string, and so part of a password.
    [[nodiscard]] static auto is_valid_conninfo(std::string_view conninfo) -> bool;

    [[nodiscard]] auto poll_connect() -> std::expected<poll_state, error>;

    [[nodiscard]] auto exec(std::string_view sql) -> std::expected<result, error>;
    [[nodiscard]] auto exec_params(std::string_view sql, text_parameters params) -> std::expected<result, error>;
    // Has PostgreSQL parse one statement, without running it. The statement stays in the
    // session under this name. With an empty name, the next query replaces it.
    [[nodiscard]] auto prepare(std::string_view name, std::string_view sql) -> std::expected<void, error>;

    [[nodiscard]] auto send_query(std::string_view sql) -> std::expected<void, error>;
    [[nodiscard]] auto send_query_params(std::string_view sql, text_parameters params) -> std::expected<void, error>;

    [[nodiscard]] auto flush() -> std::expected<bool, error>;
    [[nodiscard]] auto consume_input() -> std::expected<void, error>;
    [[nodiscard]] auto next_result() -> std::expected<std::optional<result>, error>;
    // Ends a COPY after next_result() gave copy_in or copy_out, so that it can give the
    // results that follow. The server gets an error in place of the rows it waits for,
    // and the rows it sends are dropped.
    [[nodiscard]] auto cancel_copy() -> std::expected<void, error>;

    [[nodiscard]] auto reset() -> std::expected<void, error>;
    [[nodiscard]] auto reset_start() -> std::expected<void, error>;
    [[nodiscard]] auto poll_reset() -> std::expected<poll_state, error>;

    [[nodiscard]] auto is_busy() const noexcept -> bool;
    [[nodiscard]] auto is_alive() const noexcept -> bool;
    // Whether a transaction is open, also one that failed. False while a command runs.
    [[nodiscard]] auto in_transaction() const noexcept -> bool;
    [[nodiscard]] auto status() const noexcept -> connection_status;
    [[nodiscard]] auto backend_pid() const noexcept -> int;
    [[nodiscard]] auto socket_fd() const noexcept -> int;
    // Where the server is, as libpq says it. The host can be the directory of a socket.
    [[nodiscard]] auto host() const -> std::string;
    [[nodiscard]] auto port() const -> std::string;

private:
    struct impl;

    explicit connection(std::unique_ptr<impl> impl) noexcept;

    std::unique_ptr<impl> impl_ {};
};

} // namespace atlas::pg
