// The neutral names for errors, from their own header alone (SPEC-0015, rules 1
// and 2). Keep atlas/error.hpp the first include and the only one of Atlas.
#include "atlas/error.hpp"

#include <boost/ut.hpp>

#include <concepts>
#include <expected>
#include <string>

namespace ut = boost::ut;

namespace error_names_fixture {

static_assert(std::same_as<atlas::error, atlas::pg::error>);
static_assert(std::same_as<atlas::errc, atlas::pg::errc>);
static_assert(std::same_as<atlas::expected<int>, std::expected<int, atlas::pg::error>>);
static_assert(std::same_as<atlas::expected<void>, std::expected<void, atlas::pg::error>>);

[[nodiscard]] auto half_of(int number) -> atlas::expected<int> {
    if (number % 2 != 0) {
        return std::unexpected(atlas::error{"odd number", atlas::errc::invalid_argument});
    }
    return number / 2;
}

} // namespace error_names_fixture

ut::suite<"error"> error_names_suite = [] {
    using namespace ut;

    "a function returns a value or an error with the neutral names"_test = [] {
        const auto half = error_names_fixture::half_of(4);
        expect(half.has_value() >> fatal);
        expect(*half == 2_i);

        const auto refused = error_names_fixture::half_of(3);
        expect(!refused.has_value() >> fatal);
        expect(refused.error().code == atlas::errc::invalid_argument);
        expect(refused.error().message == std::string{"odd number"});
    };
};
