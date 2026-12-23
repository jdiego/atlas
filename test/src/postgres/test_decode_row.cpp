#include <boost/ut.hpp>

#include "atlas/postgres/codec.hpp"
#include "atlas/schema/column.hpp"
#include "atlas/schema/constraints.hpp"
#include "atlas/schema/table.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ut = boost::ut;

namespace decode_row_fixture {

struct User {
    std::int32_t id{};
    std::string name{};
    std::string email{};
    double score{};
};

constexpr auto make_user_table() {
    return atlas::make_table<User>("users", atlas::make_column("id", &User::id), atlas::make_column("name", &User::name),
                                   atlas::make_column("email", &User::email), atlas::make_column("score", &User::score));
}

// Satisfies the pg::result contract that decode_row reads, without libpq.
struct expected_result {
    std::vector<std::vector<std::optional<std::string>>> rows;

    auto get(std::size_t row, std::size_t column) const
        -> std::expected<std::optional<std::string_view>, atlas::pg::error> {
        if (row >= rows.size() || column >= rows[row].size()) {
            return std::unexpected(atlas::pg::error{"cell out of range", atlas::pg::errc::invalid_argument});
        }
        if (!rows[row][column]) {
            return std::optional<std::string_view>{};
        }
        return std::optional<std::string_view>{std::string_view{*rows[row][column]}};
    }
};

// One entity with a key that is not its first column, and one without a key.
struct Keyed {
    std::optional<std::string> label{};
    std::int32_t id{};
    std::int32_t rank{};
};

constexpr auto make_keyed_table() {
    return atlas::make_table<Keyed>("keyed", atlas::make_column("label", &Keyed::label),
                                    atlas::make_column("id", &Keyed::id, atlas::primary_key()),
                                    atlas::make_column("rank", &Keyed::rank));
}

struct Keyless {
    std::optional<std::string> label{};
    std::optional<std::int32_t> rank{};
};

constexpr auto make_keyless_table() {
    return atlas::make_table<Keyless>("keyless", atlas::make_column("label", &Keyless::label),
                                      atlas::make_column("rank", &Keyless::rank));
}

} // namespace decode_row_fixture

ut::suite<"postgres/decode_row"> decode_row_suite = [] {
    using namespace ut;
    using namespace decode_row_fixture;

    "decode_row consumes the expected-based pg result contract"_test = [] {
        const expected_result result{{{{"7"}, {"Diego"}, {"diego@example.com"}, {"9.5"}}}};

        const auto user = atlas::decode_row<User>(result, 0, make_user_table());

        expect(user.has_value() >> fatal);
        expect(user->id == 7);
        expect(user->name == "Diego");
        expect(user->email == "diego@example.com");
        expect(user->score == 9.5);
    };

    "decode_row propagates invalid cells"_test = [] {
        const expected_result result{{{{"invalid"}, {"Diego"}, {"diego@example.com"}, {"9.5"}}}};

        const auto user = atlas::decode_row<User>(result, 0, make_user_table());

        expect(!user.has_value() >> fatal);
        expect(user.error().code == atlas::pg::errc::decoding_failure);
    };

    "decode_row starts at the column it is given"_test = [] {
        const expected_result result{{{{"1"}, {"2"}, {"7"}, {"Diego"}, {"diego@example.com"}, {"9.5"}}}};

        const auto user = atlas::decode_row<User>(result, 0, make_user_table(), 2);

        expect(user.has_value() >> fatal);
        expect(user->id == 7);
        expect(user->score == 9.5);
        expect(!atlas::decode_row<User>(result, 0, make_user_table(), 3).has_value());
    };

    "a missing entity has a NULL primary key"_test = [] {
        const expected_result result{{
            {{"0"}, {"label"}, std::nullopt, {"3"}},
            {{"0"}, std::nullopt, {"5"}, {"3"}},
            {{"0"}, std::nullopt, {"5"}, std::nullopt},
            {{"0"}, {"label"}},
        }};
        const auto read = [&result](std::size_t row) {
            return atlas::decode_optional_row<Keyed>(result, row, make_keyed_table(), 1);
        };

        const auto missing = read(0);
        expect(missing.has_value() >> fatal);
        expect(!missing->has_value());

        const auto present = read(1);
        expect(present.has_value() >> fatal);
        expect(present->has_value() >> fatal);
        expect((*present)->id == 5);
        expect((*present)->rank == 3);

        const auto broken = read(2);
        expect(!broken.has_value() >> fatal);
        expect(broken.error().code == atlas::pg::errc::decoding_failure);

        const auto truncated = read(3);
        expect(!truncated.has_value() >> fatal);
        expect(truncated.error().code == atlas::pg::errc::invalid_argument);
    };

    "a missing entity without a primary key has only NULLs"_test = [] {
        const expected_result result{{{std::nullopt, std::nullopt}, {std::nullopt, {"4"}}, {std::nullopt}}};
        const auto read = [&result](std::size_t row) {
            return atlas::decode_optional_row<Keyless>(result, row, make_keyless_table());
        };

        const auto missing = read(0);
        expect(missing.has_value() >> fatal);
        expect(!missing->has_value());

        const auto present = read(1);
        expect(present.has_value() >> fatal);
        expect(present->has_value() >> fatal);
        expect((*present)->rank == std::optional<std::int32_t>{4});

        expect(!read(2).has_value());
    };
};
