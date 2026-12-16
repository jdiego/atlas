#pragma once

#include "atlas/async/pool.hpp"
#include "atlas/async/transaction.hpp"

#include <span>
#include <string_view>

namespace atlas {

class database {
public:
    explicit database(pool &connections) noexcept : connections_{&connections} {
    }

    database(const database &) = delete;
    auto operator=(const database &) -> database & = delete;

    [[nodiscard]] auto execute(std::string_view sql, std::span<const char *const> parameters)
        -> pg_awaitable<pg::result> {
        return connections_->execute(sql, parameters);
    }

    [[nodiscard]] auto begin() -> pg_awaitable<atlas::transaction> {
        return connections_->begin();
    }

private:
    pool *connections_;
};

} // namespace atlas
