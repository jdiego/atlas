// The neutral names for errors in an application's own code (SPEC-0015).

#include <boost/ut.hpp>

#include "../../async/async_test_support.hpp"
#include "atlas/atlas.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>

#include <concepts>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace ut = boost::ut;
namespace asio = boost::asio;

namespace error_names_fixture {

struct Email {
    std::string value{};
};

struct Contact {
    std::int64_t id{};
    Email email{};
};

constexpr auto atlas_mapping(Contact *) {
    return atlas::make_table<Contact>("atlas_error_names_contacts",
                                      atlas::make_column("id", &Contact::id, atlas::primary_key()),
                                      atlas::make_column("email", &Contact::email));
}

} // namespace error_names_fixture

template <>
struct atlas::pg_type<error_names_fixture::Email> : atlas::pg_type<std::string> {};

template <>
struct atlas::postgres_codec<error_names_fixture::Email> {
    static auto encode(const error_names_fixture::Email &email) -> atlas::expected<std::optional<std::string>> {
        return email.value;
    }

    static auto decode(std::optional<std::string_view> text) -> atlas::expected<error_names_fixture::Email> {
        auto value = atlas::postgres_codec<std::string>::decode(text);
        if (!value) {
            return std::unexpected(value.error());
        }
        if (!value->contains('@')) {
            return std::unexpected(atlas::error{"invalid email", atlas::errc::decoding_failure});
        }
        return error_names_fixture::Email{std::move(*value)};
    }
};

namespace error_names_fixture {

// The names that came first are the same types.
static_assert(std::same_as<atlas::pg_expected<int>, atlas::expected<int>>);
static_assert(std::same_as<atlas::pg_awaitable<int>, asio::awaitable<atlas::expected<int>>>);

[[nodiscard]] auto load_contact(atlas::session &session, std::int64_t id) -> asio::awaitable<atlas::expected<Contact>> {
    co_return co_await session.get<Contact>(id);
}

template <typename T>
[[nodiscard]] auto code_of(const atlas::expected<T> &result) -> std::optional<atlas::errc> {
    static_assert(std::same_as<T, Contact>);
    if (result) {
        return std::nullopt;
    }
    return result.error().code;
}

} // namespace error_names_fixture

ut::suite<"runtime/error_names"> runtime_error_names_suite = [] {
    using namespace ut;
    using namespace error_names_fixture;

    "a codec written with the neutral names encodes and decodes"_test = [] {
        const auto encoded = atlas::encode_parameter(Email{"diego@example.com"});
        expect((encoded.has_value() && encoded->has_value()) >> fatal);
        expect(**encoded == "diego@example.com");

        const auto decoded = atlas::decode_value<Email>("diego@example.com");
        expect(decoded.has_value() >> fatal);
        expect(decoded->value == "diego@example.com");

        const auto malformed = atlas::decode_value<Email>("diego");
        expect(!malformed.has_value() >> fatal);
        expect(malformed.error().code == atlas::errc::decoding_failure);
    };
};

ut::suite<"runtime/error_names/integration"> runtime_error_names_integration_suite = [] {
    using namespace ut;
    using namespace error_names_fixture;

    const auto connection = atlas_test::conninfo();
    if (!connection) {
        skip / "requires a live server via ATLAS_TEST_CONNINFO"_test = [] {};
        return;
    }

    "a function returns and takes the result of a session operation"_test = [&connection] {
        asio::io_context context;
        atlas::pool pool{context.get_executor(), atlas::pool_config{.url = *connection, .max_size = 1}};
        atlas::database database{pool};
        atlas::session session{database};

        const auto completed = atlas_test::run_on(context, [&]() -> asio::awaitable<bool> {
            constexpr std::span<const char *const> no_parameters{};
            constexpr auto mapping = atlas::mapping_of<Contact>();
            const std::string drop = "DROP TABLE IF EXISTS " + std::string{mapping.name};
            expect((co_await pool.execute(drop, no_parameters)).has_value() >> fatal);
            const auto create = atlas::create_table_sql(mapping);
            expect((co_await pool.execute(create, no_parameters)).has_value() >> fatal);
            const Contact contact{1, Email{"diego@example.com"}};
            expect((co_await session.insert(contact)).has_value() >> fatal);

            const auto loaded = co_await load_contact(session, 1);
            expect(!code_of(loaded).has_value() >> fatal);
            expect(loaded->email.value == "diego@example.com");

            const auto missing = co_await load_contact(session, 2);
            const bool not_found = code_of(missing) == atlas::errc::not_found;
            expect(not_found);

            expect((co_await pool.execute(drop, no_parameters)).has_value());
            co_return true;
        }());

        expect(completed);
    };
};
