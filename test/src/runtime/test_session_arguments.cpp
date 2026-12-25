// When the operations of a session and of a transaction handle read their
// arguments (SPEC-0012, rules 1 and 2).

#include <boost/ut.hpp>

#include "../../async/async_test_support.hpp"
#include "atlas/atlas.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>

namespace ut = boost::ut;
namespace asio = boost::asio;

namespace session_arguments_fixture {

struct Document {
    std::string key{};
    std::string body{};
};

constexpr auto atlas_mapping(Document *) {
    return atlas::make_table<Document>("atlas_session_documents",
                                       atlas::make_column("key", &Document::key, atlas::primary_key()),
                                       atlas::make_column("body", &Document::body));
}

struct Counter {
    std::int32_t id{};
    std::int32_t total{};
};

constexpr auto atlas_mapping(Counter *) {
    return atlas::make_table<Counter>("atlas_session_counters",
                                      atlas::make_column("id", &Counter::id, atlas::primary_key()),
                                      atlas::make_column("total", &Counter::total));
}

inline constexpr std::int64_t key_out_of_range = 5'000'000'000;

// Too long to be stored inside the std::string, so that a string which was
// destroyed leaves freed memory for AddressSanitizer to report.
[[nodiscard]] auto long_text(char letter) -> std::string {
    return std::string(100, letter);
}

[[nodiscard]] auto stored_document() -> Document {
    return Document{long_text('k'), long_text('b')};
}

// These are not coroutines: the argument is destroyed when they return, before
// anything can await the operation.
template <typename Handle>
[[nodiscard]] auto insert_temporary(Handle &handle) {
    return handle.insert(Document{long_text('n'), long_text('c')});
}

template <typename Handle>
[[nodiscard]] auto find_temporary(Handle &handle) {
    return handle.template find<Document>(long_text('k'));
}

template <typename Handle>
[[nodiscard]] auto get_temporary(Handle &handle) {
    return handle.template get<Document>(long_text('k'));
}

template <typename Handle>
[[nodiscard]] auto update_temporary(Handle &handle) {
    return handle.update(Document{long_text('k'), long_text('u')});
}

template <typename Handle>
[[nodiscard]] auto remove_temporary_key(Handle &handle) {
    return handle.template remove<Document>(long_text('k'));
}

template <typename Handle>
[[nodiscard]] auto remove_temporary_entity(Handle &handle) {
    return handle.remove(stored_document());
}

template <typename Entity>
[[nodiscard]] auto prepare_table(atlas::pool &pool) -> asio::awaitable<bool> {
    constexpr std::span<const char *const> no_parameters{};
    constexpr auto mapping = atlas::mapping_of<Entity>();
    auto dropped = co_await pool.execute("DROP TABLE IF EXISTS " + std::string{mapping.name}, no_parameters);
    if (!dropped) {
        co_return false;
    }
    auto created = co_await pool.execute(atlas::create_table_sql(mapping), no_parameters);
    co_return created.has_value();
}

// Runs `check` on a session and then on a transaction handle. The table holds
// stored_document() each time.
template <typename Check>
void on_each_handle(const std::string &url, Check check) {
    using namespace boost::ut;
    asio::io_context context;
    atlas::pool pool{context.get_executor(), atlas::pool_config{.url = url, .max_size = 2}};
    atlas::database database{pool};
    atlas::session session{database};

    const auto completed = atlas_test::run_on(context, [&]() -> asio::awaitable<bool> {
        expect((co_await prepare_table<Document>(pool)) >> fatal);
        const auto document = stored_document();
        expect((co_await session.insert(document)).has_value() >> fatal);
        co_await check(session);

        expect((co_await prepare_table<Document>(pool)) >> fatal);
        expect((co_await session.insert(document)).has_value() >> fatal);
        auto transaction = co_await session.transaction();
        expect(transaction.has_value() >> fatal);
        co_await check(*transaction);
        expect((co_await transaction->rollback()).has_value());
        co_return true;
    }());
    expect(completed);
}

} // namespace session_arguments_fixture

ut::suite<"runtime/session/arguments"> session_arguments_suite = [] {
    using namespace ut;
    using namespace session_arguments_fixture;

    const auto connection = atlas_test::conninfo();
    if (!connection) {
        skip / "requires a live server via ATLAS_TEST_CONNINFO"_test = [] {};
        return;
    }

    "insert owns an entity destroyed before it starts"_test = [&connection] {
        on_each_handle(*connection, [](auto &handle) -> asio::awaitable<void> {
            auto pending = insert_temporary(handle);
            auto inserted = co_await std::move(pending);
            expect(inserted.has_value() >> fatal);
            expect(inserted->key == long_text('n'));
            expect(inserted->body == long_text('c'));
        });
    };

    "find owns a key destroyed before it starts"_test = [&connection] {
        on_each_handle(*connection, [](auto &handle) -> asio::awaitable<void> {
            auto pending = find_temporary(handle);
            auto found = co_await std::move(pending);
            expect(found.has_value() >> fatal);
            expect(found->has_value() >> fatal);
            expect((*found)->body == long_text('b'));
        });
    };

    "get owns a key destroyed before it starts"_test = [&connection] {
        on_each_handle(*connection, [](auto &handle) -> asio::awaitable<void> {
            auto pending = get_temporary(handle);
            auto loaded = co_await std::move(pending);
            expect(loaded.has_value() >> fatal);
            expect(loaded->body == long_text('b'));
        });
    };

    "update owns an entity destroyed before it starts"_test = [&connection] {
        on_each_handle(*connection, [](auto &handle) -> asio::awaitable<void> {
            auto pending = update_temporary(handle);
            auto updated = co_await std::move(pending);
            expect(updated.has_value() >> fatal);
            const auto key = long_text('k');
            auto loaded = co_await handle.template get<Document>(key);
            expect(loaded.has_value() >> fatal);
            expect(loaded->body == long_text('u'));
        });
    };

    "remove owns a key destroyed before it starts"_test = [&connection] {
        on_each_handle(*connection, [](auto &handle) -> asio::awaitable<void> {
            auto pending = remove_temporary_key(handle);
            auto removed = co_await std::move(pending);
            expect(removed.has_value() >> fatal);
            expect(*removed);
        });
    };

    "remove owns an entity destroyed before it starts"_test = [&connection] {
        on_each_handle(*connection, [](auto &handle) -> asio::awaitable<void> {
            auto pending = remove_temporary_entity(handle);
            auto removed = co_await std::move(pending);
            expect(removed.has_value() >> fatal);
            expect(*removed);
        });
    };

    "an entity is stored with the values it had at the call"_test = [&connection] {
        on_each_handle(*connection, [](auto &handle) -> asio::awaitable<void> {
            Document document{long_text('n'), long_text('1')};
            auto insertion = handle.insert(document);
            document.body = long_text('2');
            auto inserted = co_await std::move(insertion);
            expect(inserted.has_value() >> fatal);
            expect(inserted->body == long_text('1'));

            auto change = handle.update(document);
            document.body = long_text('3');
            auto changed = co_await std::move(change);
            expect(changed.has_value() >> fatal);
            auto loaded = co_await handle.template get<Document>(document.key);
            expect(loaded.has_value() >> fatal);
            expect(loaded->body == long_text('2'));
        });
    };

    "an operation that is never awaited sends nothing"_test = [&connection] {
        on_each_handle(*connection, [](auto &handle) -> asio::awaitable<void> {
            const auto key = long_text('k');
            {
                auto never_awaited = remove_temporary_key(handle);
            }
            auto found = co_await handle.template find<Document>(key);
            expect(found.has_value() >> fatal);
            expect(found->has_value());
        });
    };

    "a key out of range is reported by the awaitable, after an active transaction"_test = [&connection] {
        asio::io_context context;
        atlas::pool pool{context.get_executor(), atlas::pool_config{.url = *connection, .max_size = 2}};
        atlas::database database{pool};
        atlas::session session{database};

        const auto completed = atlas_test::run_on(context, [&]() -> asio::awaitable<bool> {
            // The code each operation that takes a key fails with, or nullopt if
            // they differ or one succeeds.
            auto failure_of_each = [](auto &handle) -> asio::awaitable<std::optional<atlas::pg::errc>> {
                auto found = co_await handle.template find<Counter>(key_out_of_range);
                auto loaded = co_await handle.template get<Counter>(key_out_of_range);
                auto removed = co_await handle.template remove<Counter>(key_out_of_range);
                if (found || loaded || removed || found.error().code != loaded.error().code ||
                    found.error().code != removed.error().code) {
                    co_return std::nullopt;
                }
                co_return found.error().code;
            };

            expect((co_await failure_of_each(session)) == std::optional{atlas::pg::errc::invalid_argument});
            auto transaction = co_await session.transaction();
            expect(transaction.has_value() >> fatal);
            expect((co_await failure_of_each(session)) == std::optional{atlas::pg::errc::invalid_state});
            expect((co_await failure_of_each(*transaction)) == std::optional{atlas::pg::errc::invalid_argument});
            expect((co_await transaction->rollback()).has_value());
            co_return true;
        }());
        expect(completed);
    };
};
