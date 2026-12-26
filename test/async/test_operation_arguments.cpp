// What with_retry, the savepoint operations and async_connection::connect keep
// of their arguments (SPEC-0012, rules 3 and 4).

#include "async_test_support.hpp"
#include "atlas/atlas.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/ut.hpp>

#include <chrono>
#include <expected>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace ut = boost::ut;
namespace asio = boost::asio;
using namespace std::chrono_literals;

namespace {

using atlas::pg::errc;
using text_result = std::expected<std::string, atlas::pg::error>;

// Too long to be stored inside the std::string, so that a string which was
// destroyed leaves freed memory for AddressSanitizer to report. Short enough for
// PostgreSQL to keep a savepoint name whole.
[[nodiscard]] auto long_text(char letter) -> std::string {
    return std::string(50, letter);
}

[[nodiscard]] auto transient_failure() -> text_result {
    return std::unexpected(atlas::pg::error{"could not serialize access", errc::serialization_failure});
}

// Fails once, after changing its text, and then returns the text.
struct CopyableOperation {
    std::string text = long_text('a');
    int calls = 0;

    auto operator()(atlas::pool_connection &) -> asio::awaitable<text_result> {
        if (++calls == 1) {
            text += long_text('b');
            co_return transient_failure();
        }
        co_return text;
    }
};

// As CopyableOperation, but it can only be moved.
struct MoveOnlyOperation {
    std::unique_ptr<CopyableOperation> state = std::make_unique<CopyableOperation>();

    auto operator()(atlas::pool_connection &connection) -> asio::awaitable<text_result> {
        return (*state)(connection);
    }
};

template <typename Operation>
concept accepted_by_with_retry = requires(atlas::pool &pool, Operation operation) {
    atlas::with_retry<std::string>(pool, 2, std::forward<Operation>(operation));
};

// These are not coroutines: what they pass is destroyed when they return, before
// anything can await the operation.
[[nodiscard]] auto retry_temporary_lambda(atlas::pool &pool) {
    return atlas::with_retry<std::string>(
        pool, 2,
        [text = long_text('a'), failed = false](atlas::pool_connection &) mutable -> asio::awaitable<text_result> {
            if (!failed) {
                failed = true;
                text += long_text('b');
                co_return transient_failure();
            }
            co_return text;
        },
        1ms, 1ms);
}

[[nodiscard]] auto retry_temporary_move_only(atlas::pool &pool) {
    return atlas::with_retry<std::string>(pool, 2, MoveOnlyOperation{}, 1ms, 1ms);
}

template <typename Operation>
[[nodiscard]] auto retry_by_reference(atlas::pool &pool, Operation &operation) {
    return atlas::with_retry<std::string>(pool, 2, std::ref(operation), 1ms, 1ms);
}

[[nodiscard]] auto savepoint_temporary(auto &transaction) {
    return transaction.savepoint(long_text('s'));
}

[[nodiscard]] auto rollback_to_temporary(auto &transaction) {
    return transaction.rollback_to(long_text('s'));
}

[[nodiscard]] auto release_temporary(auto &transaction) {
    return transaction.release_savepoint(long_text('s'));
}

[[nodiscard]] auto connect_temporary(asio::io_context &context, const std::string &url) {
    return atlas::async_connection::connect(context.get_executor(), std::string{url});
}

[[nodiscard]] auto fails_with(const auto &result, errc code) -> bool {
    return !result.has_value() && result.error().code == code;
}

// Runs `check` on a transaction and then on the handle that a session returns.
template <typename Check>
void on_each_transaction(const std::string &url, Check check) {
    using namespace boost::ut;
    asio::io_context context;
    atlas::pool pool{context.get_executor(), atlas::pool_config{.url = url, .max_size = 2}};
    atlas::database database{pool};
    atlas::session session{database};

    const auto completed = atlas_test::run_on(context, [&]() -> asio::awaitable<bool> {
        auto plain = co_await pool.begin();
        expect(plain.has_value() >> fatal);
        co_await check(*plain);

        auto handle = co_await session.transaction();
        expect(handle.has_value() >> fatal);
        co_await check(*handle);
        co_return true;
    }());
    expect(completed);
}

} // namespace

ut::suite<"async/arguments"> operation_arguments_suite = [] {
    using namespace ut;

    const auto url = atlas_test::conninfo();
    if (!url) {
        skip / "requires a live server via ATLAS_TEST_CONNINFO"_test = [] {};
        return;
    }

    "with_retry owns a lambda destroyed before it starts, and keeps its state"_test = [&url] {
        asio::io_context context;
        atlas::pool pool{context.get_executor(), atlas::pool_config{.url = *url, .max_size = 1}};

        const auto result = atlas_test::run_on(context, retry_temporary_lambda(pool));

        expect(result.has_value() >> fatal);
        expect(*result == long_text('a') + long_text('b'));
    };

    "with_retry owns an operation that can only be moved"_test = [&url] {
        asio::io_context context;
        atlas::pool pool{context.get_executor(), atlas::pool_config{.url = *url, .max_size = 1}};

        const auto result = atlas_test::run_on(context, retry_temporary_move_only(pool));

        expect(result.has_value() >> fatal);
        expect(*result == long_text('a') + long_text('b'));
    };

    "with_retry uses the caller's object through std::ref"_test = [&url] {
        asio::io_context context;
        atlas::pool pool{context.get_executor(), atlas::pool_config{.url = *url, .max_size = 1}};
        MoveOnlyOperation operation;

        const auto result = atlas_test::run_on(context, retry_by_reference(pool, operation));

        expect(result.has_value() >> fatal);
        expect(*result == long_text('a') + long_text('b'));
        expect(operation.state->calls == 2_i);
    };

    "with_retry copies an lvalue and leaves it unchanged"_test = [&url] {
        asio::io_context context;
        atlas::pool pool{context.get_executor(), atlas::pool_config{.url = *url, .max_size = 1}};
        CopyableOperation operation;

        const auto result = atlas_test::run_on(context, atlas::with_retry<std::string>(pool, 2, operation, 1ms, 1ms));

        expect(result.has_value() >> fatal);
        expect(*result == long_text('a') + long_text('b'));
        expect(operation.calls == 0_i);
        expect(operation.text == long_text('a'));
        expect(accepted_by_with_retry<CopyableOperation &>);
        expect(accepted_by_with_retry<MoveOnlyOperation>);
        expect(!accepted_by_with_retry<MoveOnlyOperation &>);
    };

    "savepoint owns a name destroyed before it starts"_test = [&url] {
        on_each_transaction(*url, [](auto &transaction) -> asio::awaitable<void> {
            auto pending = savepoint_temporary(transaction);
            expect((co_await std::move(pending)).has_value());
            const auto name = long_text('s');
            expect((co_await transaction.rollback_to(std::string_view{name})).has_value());
        });
    };

    "rollback_to owns a name destroyed before it starts"_test = [&url] {
        on_each_transaction(*url, [](auto &transaction) -> asio::awaitable<void> {
            const auto name = long_text('s');
            expect((co_await transaction.savepoint(std::string_view{name})).has_value() >> fatal);
            auto pending = rollback_to_temporary(transaction);
            expect((co_await std::move(pending)).has_value());
        });
    };

    "release_savepoint owns a name destroyed before it starts"_test = [&url] {
        on_each_transaction(*url, [](auto &transaction) -> asio::awaitable<void> {
            const auto name = long_text('s');
            expect((co_await transaction.savepoint(std::string_view{name})).has_value() >> fatal);
            auto pending = release_temporary(transaction);
            expect((co_await std::move(pending)).has_value());
        });
    };

    "a transaction that has ended is reported before a name that is not valid"_test = [&url] {
        on_each_transaction(*url, [](auto &transaction) -> asio::awaitable<void> {
            expect(fails_with(co_await transaction.savepoint(""), errc::invalid_argument));
            expect((co_await transaction.rollback()).has_value() >> fatal);
            expect(fails_with(co_await transaction.savepoint(""), errc::invalid_state));
            expect(fails_with(co_await transaction.rollback_to(""), errc::invalid_state));
            expect(fails_with(co_await transaction.release_savepoint(""), errc::invalid_state));
        });
    };

    "connect owns a connection string destroyed before it starts"_test = [&url] {
        asio::io_context context;
        // Longer than any text that is stored inside a std::string.
        expect((url->size() > sizeof(std::string)) >> fatal);

        const auto connected = atlas_test::run_on(context, [&]() -> asio::awaitable<bool> {
            auto pending = connect_temporary(context, *url);
            auto from_temporary = co_await std::move(pending);
            auto from_view = co_await atlas::async_connection::connect(context.get_executor(), std::string_view{*url});
            co_return from_temporary.has_value() && from_view.has_value();
        }());
        expect(connected);
    };
};
