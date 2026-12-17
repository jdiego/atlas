// Covers the values each column type accepts in a comparison, and what reaches
// PostgreSQL. The comparisons that must not compile are in
// test/cmake/invalid-query/query.cpp.
//
// Includes the umbrella header on purpose: it brings the schema layer in before
// the query layer, as applications do.
#include <boost/ut.hpp>

#include "atlas/atlas.hpp"

#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ut = boost::ut;

namespace comparison_fixture {

struct Email {
    std::string value{};
};

} // namespace comparison_fixture

template <>
struct atlas::pg_type<comparison_fixture::Email> : atlas::pg_type<std::string> {};

template <>
struct atlas::postgres_codec<comparison_fixture::Email> {
    static auto encode(const comparison_fixture::Email &email)
        -> std::expected<std::optional<std::string>, atlas::pg::error> {
        return email.value;
    }
};

namespace comparison_fixture {

struct Account {
    std::int64_t id{};
    std::int16_t level{};
    float ratio{};
    double balance{};
    bool active{};
    std::string name{};
    std::optional<std::string> nickname{};
    std::optional<std::int64_t> parent_id{};
    Email email{};
};

constexpr auto atlas_mapping(Account *) {
    return atlas::make_table<Account>(
        "accounts", atlas::make_column("id", &Account::id, atlas::primary_key(), atlas::generated()),
        atlas::make_column("level", &Account::level), atlas::make_column("ratio", &Account::ratio),
        atlas::make_column("balance", &Account::balance), atlas::make_column("active", &Account::active),
        atlas::make_column("name", &Account::name), atlas::make_column("nickname", &Account::nickname),
        atlas::make_column("parent_id", &Account::parent_id), atlas::make_column("email", &Account::email));
}

// The outcome of rendering DELETE ... WHERE predicate.
template <typename Predicate>
[[nodiscard]] auto render(Predicate predicate) -> std::expected<atlas::sql_command, atlas::pg::error> {
    return atlas::remove<Account>().where(std::move(predicate)).to_command(atlas::make_schema<Account>());
}

} // namespace comparison_fixture

ut::suite<"query/comparison"> query_comparison_suite = [] {
    using namespace ut;
    using atlas::sql_parameters;
    using comparison_fixture::Account;
    using comparison_fixture::Email;
    using comparison_fixture::render;
    namespace pg = atlas::pg;

    const auto binds = [](const auto &predicate, const sql_parameters &expected) {
        const auto command = render(predicate);
        expect(command.has_value() >> fatal);
        expect(command->parameters == expected);
    };
    const auto out_of_range = [](const auto &predicate) {
        const auto command = render(predicate);
        expect(!command.has_value() >> fatal);
        expect(command.error().code == pg::errc::invalid_argument);
    };

    "text compares with literals and views"_test = [&] {
        binds(atlas::eq(&Account::name, "Diego"), {{"Diego"}});
        binds(atlas::eq(&Account::nickname, "Di"), {{"Di"}});
        binds(atlas::ne(&Account::name, std::string_view{"Ana"}), {{"Ana"}});
        binds(atlas::in(&Account::nickname, std::vector<const char *>{"a", "b"}), {{"a"}, {"b"}});
    };

    "an integer compares with any numeric column it fits"_test = [&] {
        binds(atlas::eq(&Account::id, 42), {{"42"}});
        binds(atlas::eq(&Account::parent_id, 42), {{"42"}});
        binds(atlas::lt(&Account::level, 32767), {{"32767"}});
        binds(atlas::gt(&Account::balance, 3), {{"3"}});
        binds(atlas::gt(&Account::ratio, 3), {{"3"}});
        binds(atlas::in(&Account::level, std::vector{1, 2}), {{"1"}, {"2"}});
    };

    "an integer that does not fit its column is reported"_test = [&] {
        out_of_range(atlas::eq(&Account::level, 70000));
        out_of_range(atlas::eq(&Account::id, std::numeric_limits<std::uint64_t>::max()));
        out_of_range(atlas::eq(&Account::parent_id, std::numeric_limits<std::uint64_t>::max()));
        out_of_range(atlas::in(&Account::level, std::vector{1, 70000}));
    };

    "a double compares with a float column as a float"_test = [&] {
        binds(atlas::eq(&Account::ratio, 0.1), {{"0.1"}});
        binds(atlas::lt(&Account::ratio, std::numeric_limits<double>::infinity()), {{"Infinity"}});
        out_of_range(atlas::lt(&Account::ratio, 1e300));
    };

    "columns compare whether or not they are nullable"_test = [] {
        const auto same = render(atlas::eq(&Account::parent_id, &Account::id));
        expect(same.has_value() >> fatal);
        expect(same->sql == R"(DELETE FROM "accounts" WHERE "parent_id" = "id")");
        const auto text = render(atlas::ne(&Account::name, atlas::col(&Account::nickname)));
        expect(text.has_value() >> fatal);
        expect(text->sql == R"(DELETE FROM "accounts" WHERE "name" != "nickname")");
    };

    "like takes a text pattern, also for a domain type stored as text"_test = [&] {
        binds(atlas::like(&Account::nickname, "D%"), {{"D%"}});
        binds(atlas::like(&Account::email, "%@corp.com"), {{"%@corp.com"}});
        binds(atlas::eq(&Account::email, Email{"a@corp.com"}), {{"a@corp.com"}});
    };
};
