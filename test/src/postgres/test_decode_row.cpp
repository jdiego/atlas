#include <boost/ut.hpp>

#include "atlas/postgres/codec.hpp"
#include "atlas/schema/column.hpp"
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
};
