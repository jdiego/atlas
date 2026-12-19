// The installed-package contract's program (SPEC-0002). It uses Atlas the way a
// downstream project does: through the headers and library that find_package
// found. Without ATLAS_TEST_CONNINFO it checks what needs no server; with it, it
// also takes one entity through the runtime against PostgreSQL.

#include "atlas/atlas.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/steady_timer.hpp>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace asio = boost::asio;

namespace consumer {

struct Item {
    std::int64_t id{};
    std::string name{};
    std::optional<std::string> note;
};

constexpr auto atlas_mapping(Item * /*unused*/) {
    return atlas::make_table<Item>("atlas_installed_consumer_items",
                                   atlas::make_column("id", &Item::id, atlas::primary_key(), atlas::generated()),
                                   atlas::make_column("name", &Item::name), atlas::make_column("note", &Item::note));
}

[[nodiscard]] auto fail(std::string_view step, const atlas::pg::error &error) -> bool {
    std::cerr << "installed consumer: " << step << " failed: " << error.message << '\n';
    return false;
}

// Needs no server: the DSL renders from installed headers, and the library
// links and answers.
[[nodiscard]] auto check_offline() -> bool {
    const auto ddl = atlas::create_table_sql(atlas::mapping_of<Item>());
    if (ddl.find("atlas_installed_consumer_items") == std::string::npos) {
        std::cerr << "installed consumer: unexpected DDL: " << ddl << '\n';
        return false;
    }

    auto url = atlas::apply_ssl_mode("host=localhost", atlas::ssl_mode::disable);
    if (!url) {
        return fail("apply_ssl_mode", url.error());
    }
    if (url->find("sslmode=disable") == std::string::npos) {
        std::cerr << "installed consumer: unexpected conninfo: " << *url << '\n';
        return false;
    }
    return true;
}

[[nodiscard]] auto round_trip(atlas::pool &pool) -> asio::awaitable<bool> {
    constexpr std::span<const char *const> no_parameters{};
    const std::string drop = "DROP TABLE IF EXISTS atlas_installed_consumer_items";
    if (auto dropped = co_await pool.execute(drop, no_parameters); !dropped) {
        co_return fail("dropping the table", dropped.error());
    }
    if (auto created = co_await pool.execute(atlas::create_table_sql(atlas::mapping_of<Item>()), no_parameters);
        !created) {
        co_return fail("creating the table", created.error());
    }

    atlas::database database{pool};
    atlas::session session{database};

    auto inserted = co_await session.insert(Item{0, "installed", std::nullopt});
    if (!inserted) {
        co_return fail("insert", inserted.error());
    }

    auto found = co_await session.select<Item>().where(atlas::eq(&Item::name, "installed")).one();
    if (!found) {
        co_return fail("select", found.error());
    }
    if (found->id != inserted->id || found->note.has_value()) {
        std::cerr << "installed consumer: select returned a different row\n";
        co_return false;
    }

    auto removed = co_await session.remove(*found);
    if (!removed) {
        co_return fail("remove", removed.error());
    }
    if (!*removed) {
        std::cerr << "installed consumer: remove matched no row\n";
        co_return false;
    }

    if (auto dropped = co_await pool.execute(drop, no_parameters); !dropped) {
        co_return fail("dropping the table", dropped.error());
    }
    co_return true;
}

// The pool keeps reconnecting to a server it lost until it is destroyed, so the
// pool is released as soon as the round trip ends; only then can the context
// run out of work.
[[nodiscard]] auto round_trip_then_release(std::unique_ptr<atlas::pool> &pool) -> asio::awaitable<bool> {
    const bool passed = co_await round_trip(*pool);
    pool.reset();
    co_return passed;
}

[[nodiscard]] auto check_live(std::string conninfo) -> bool {
    asio::io_context context;
    auto pool = std::make_unique<atlas::pool>(context.get_executor(),
                                              atlas::pool_config{.url = std::move(conninfo), .max_size = 1});

    // A server that stops answering fails the check instead of hanging it.
    asio::steady_timer watchdog{context, std::chrono::seconds{30}};
    watchdog.async_wait([&context](const boost::system::error_code &error) {
        if (!error) {
            context.stop();
        }
    });

    std::optional<bool> passed;
    std::exception_ptr failure;
    asio::co_spawn(context, round_trip_then_release(pool), [&](std::exception_ptr error, bool value) {
        watchdog.cancel();
        if (error) {
            failure = error;
            context.stop();
            return;
        }
        passed = value;
    });
    context.run();

    if (failure) {
        std::rethrow_exception(failure);
    }
    if (!passed) {
        std::cerr << "installed consumer: the round trip did not finish within 30 seconds\n";
        return false;
    }
    return *passed;
}

} // namespace consumer

auto main() -> int {
    try {
        if (!consumer::check_offline()) {
            return EXIT_FAILURE;
        }

        const char *conninfo = std::getenv("ATLAS_TEST_CONNINFO");
        if (conninfo == nullptr || *conninfo == '\0') {
            std::cout << "installed consumer: ATLAS_TEST_CONNINFO is not set; skipped the round trip\n";
            return EXIT_SUCCESS;
        }
        if (!consumer::check_live(conninfo)) {
            return EXIT_FAILURE;
        }
        std::cout << "installed consumer: round trip passed\n";
        return EXIT_SUCCESS;
    } catch (const std::exception &error) {
        std::cerr << "installed consumer: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
