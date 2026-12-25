#pragma once

// A database of its own for one test, because the history of the migrations always has
// the same name (SPEC-0011, rule 10).

#include "../../async/async_test_support.hpp"
#include "atlas/pg/connection.hpp"

#include <boost/ut.hpp>

#include <cstddef>
#include <format>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <unistd.h>

namespace migrate_test {

// A connection for the statements of a test.
class client {
public:
    explicit client(const std::string &conninfo) : connection_(open(conninfo)) {
        run("SET client_min_messages = warning");
    }

    // Runs statements, and gives the rows of the last one: "1|a\n2|b\n".
    auto run(const std::string &sql) -> std::string {
        using namespace boost::ut;
        const auto result = connection_.exec(sql);
        expect(eq(result ? std::string{} : result.error().message, std::string{})) << sql;
        expect(result.has_value() >> fatal);
        std::string text;
        for (std::size_t row = 0; row < result->rows(); ++row) {
            for (std::size_t field = 0; field < result->columns(); ++field) {
                const auto cell = result->get(row, field);
                text += field == 0 ? "" : "|";
                text += cell && *cell ? **cell : "NULL";
            }
            text += '\n';
        }
        return text;
    }

private:
    [[nodiscard]] static auto open(const std::string &conninfo) -> atlas::pg::connection {
        using namespace boost::ut;
        auto connection = atlas::pg::connection::connect(conninfo);
        expect(eq(connection ? std::string{} : connection.error().message, std::string{}));
        expect(connection.has_value() >> fatal);
        return *std::move(connection);
    }

    atlas::pg::connection connection_;
};

class test_database {
public:
    explicit test_database(const std::string &server)
        : name_(std::format("atlas_apply_{}_{}", ::getpid(), ++count_)),
          conninfo_(atlas_test::with_database(server, name_)), admin_(server) {
        admin_.run(std::format("DROP DATABASE IF EXISTS {} WITH (FORCE)", name_));
        // Other sessions can be using template1.
        admin_.run(std::format("CREATE DATABASE {} TEMPLATE template0 ENCODING 'UTF8'", name_));
    }
    ~test_database() {
        admin_.run(std::format("DROP DATABASE {} WITH (FORCE)", name_));
        for (const auto &role : roles_) {
            admin_.run("DROP ROLE " + role);
        }
    }
    test_database(const test_database &) = delete;
    test_database(test_database &&) = delete;
    auto operator=(const test_database &) -> test_database & = delete;
    auto operator=(test_database &&) -> test_database & = delete;

    [[nodiscard]] auto name() const -> const std::string & {
        return name_;
    }

    // The connection string, with settings for the session such as {"role=x"}. A value
    // cannot have spaces.
    [[nodiscard]] auto conninfo(std::initializer_list<std::string_view> settings = {}) const -> std::string {
        if (settings.size() == 0) {
            return conninfo_;
        }
        const bool is_uri = conninfo_.contains("://");
        std::string options;
        for (const auto &setting : settings) {
            options += is_uri ? "%20-c%20" : " -c ";
            for (const char character : setting) {
                options += is_uri && character == '=' ? std::string{"%3D"} : std::string{character};
            }
        }
        if (is_uri) {
            return conninfo_ + (conninfo_.contains('?') ? "&" : "?") + "options=" + options;
        }
        return conninfo_ + " options='" + options + "'";
    }

    [[nodiscard]] auto connect() const -> client {
        return client{conninfo_};
    }

    auto run(const std::string &sql) const -> std::string {
        return connect().run(sql);
    }

    // A role that cannot log in; a connection takes it with the setting role=<name>.
    [[nodiscard]] auto create_role(std::string_view suffix) -> std::string {
        auto role = name_ + "_" + std::string{suffix};
        admin_.run("DROP ROLE IF EXISTS " + role);
        admin_.run("CREATE ROLE " + role);
        roles_.push_back(role);
        return role;
    }

private:
    static inline int count_ = 0;
    std::string name_;
    std::string conninfo_;
    client admin_;
    std::vector<std::string> roles_;
};

} // namespace migrate_test
