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
#include <initializer_list>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ut = boost::ut;

namespace comparison_fixture {

struct Email {
    std::string value{};
};

// Like most JSON types, reads {document} as a list holding one document.
struct Document {
    std::string text{};

    Document() = default;
    explicit Document(std::string value) : text{std::move(value)} {
    }
    Document(std::initializer_list<Document> items) {
        for (const auto &item : items) {
            text += "[" + item.text + "]";
        }
    }
};

struct manager {
    static constexpr std::string_view alias = "m";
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

template <>
struct atlas::pg_type<comparison_fixture::Document> {
    static constexpr std::string_view sql_name = "JSONB";
    static constexpr atlas::pg_oid oid = 3802;
};

template <>
struct atlas::postgres_codec<comparison_fixture::Document> {
    static auto encode(const comparison_fixture::Document &document)
        -> std::expected<std::optional<std::string>, atlas::pg::error> {
        return document.text;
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
    std::optional<Document> settings{};
};

constexpr auto atlas_mapping(Account *) {
    return atlas::make_table<Account>(
        "accounts", atlas::make_column("id", &Account::id, atlas::primary_key(), atlas::generated()),
        atlas::make_column("level", &Account::level), atlas::make_column("ratio", &Account::ratio),
        atlas::make_column("balance", &Account::balance), atlas::make_column("active", &Account::active),
        atlas::make_column("name", &Account::name), atlas::make_column("nickname", &Account::nickname),
        atlas::make_column("parent_id", &Account::parent_id), atlas::make_column("email", &Account::email),
        atlas::make_column("settings", &Account::settings));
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
        binds(atlas::in(&Account::nickname, std::vector<const char *>{"a", "b"}), {{R"({"a","b"})"}});
    };

    "an integer compares with any numeric column it fits"_test = [&] {
        binds(atlas::eq(&Account::id, 42), {{"42"}});
        binds(atlas::eq(&Account::parent_id, 42), {{"42"}});
        binds(atlas::lt(&Account::level, 32767), {{"32767"}});
        binds(atlas::gt(&Account::balance, 3), {{"3"}});
        binds(atlas::gt(&Account::ratio, 3), {{"3"}});
        binds(atlas::in(&Account::level, std::vector{1, 2}), {{R"({"1","2"})"}});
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

    const auto assigns = [](auto query) {
        return std::move(query).where(atlas::eq(&Account::id, 1)).to_command(atlas::make_schema<Account>());
    };

    "set converts a value to the column's type"_test = [&] {
        const auto command = assigns(atlas::update<Account>()
                                         .set(&Account::name, "Diego")
                                         .set(&Account::nickname, std::string_view{"Di"})
                                         .set(&Account::level, 7)
                                         .set(&Account::balance, 3));
        expect(command.has_value() >> fatal);
        expect(command->sql ==
               R"(UPDATE "accounts" SET "name" = $1, "nickname" = $2, "level" = $3, "balance" = $4 WHERE "id" = $5)");
        expect(command->parameters == sql_parameters{{"Diego"}, {"Di"}, {"7"}, {"3"}, {"1"}});
    };

    "set writes NULL and optional values to a nullable column"_test = [&] {
        const auto command = assigns(atlas::update<Account>()
                                         .set(&Account::nickname, std::nullopt)
                                         .set(&Account::parent_id, std::optional<int>{5})
                                         .set(&Account::parent_id, std::optional<int>{}));
        expect(command.has_value() >> fatal);
        expect(command->parameters == sql_parameters{std::nullopt, {"5"}, std::nullopt, {"1"}});
    };

    "set reports a value that does not fit the column"_test = [&] {
        const auto plain = assigns(atlas::update<Account>().set(&Account::level, 70000));
        expect(!plain.has_value() >> fatal);
        expect(plain.error().code == pg::errc::invalid_argument);

        const auto optional = assigns(atlas::update<Account>().set(
            &Account::parent_id, std::optional{std::numeric_limits<std::uint64_t>::max()}));
        expect(!optional.has_value() >> fatal);
        expect(optional.error().code == pg::errc::invalid_argument);
    };

    "set can copy another column"_test = [&] {
        const auto command = assigns(atlas::update<Account>().set(&Account::nickname, &Account::name));
        expect(command.has_value() >> fatal);
        expect(command->sql == R"(UPDATE "accounts" SET "nickname" = "name" WHERE "id" = $1)");
    };

    "set refuses a generated column"_test = [&] {
        const auto command = assigns(atlas::update<Account>().set(&Account::id, 9));
        expect(!command.has_value() >> fatal);
        expect(command.error().code == pg::errc::invalid_argument);
        expect(command.error().message.contains(R"("id")")) << command.error().message;
    };

    "set keeps an optional value that has a list constructor"_test = [&] {
        using comparison_fixture::Document;
        const auto command = assigns(atlas::update<Account>().set(
            &Account::settings, std::optional<Document>{std::in_place, std::string{"{}"}}));
        expect(command.has_value() >> fatal);
        expect(command->parameters == sql_parameters{{"{}"}, {"1"}});
    };

    // UPDATE and DELETE name one table without an alias, so a tag would be lost
    // and the column read from the row being changed.
    "update and remove refuse a tagged column"_test = [&] {
        using comparison_fixture::manager;
        const auto filter = render(atlas::col<manager>(&Account::active) == false);
        expect(!filter.has_value() >> fatal);
        expect(filter.error().code == pg::errc::invalid_argument);

        const auto assignment =
            assigns(atlas::update<Account>().set(&Account::name, atlas::col<manager>(&Account::name)));
        expect(!assignment.has_value() >> fatal);
        expect(assignment.error().code == pg::errc::invalid_argument);
    };
};
