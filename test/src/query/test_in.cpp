// Covers the array parameter that in() binds: the text of each element and how
// it is numbered among the other parameters.
#include <boost/ut.hpp>

#include "atlas/query/builder.hpp"
#include "atlas/schema/mapping.hpp"

#include <chrono>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ut = boost::ut;

namespace in_fixture {

enum class Level : std::int16_t { low = 1, high = 2 };

// A type whose codec writes one of its values as NULL.
struct Label {
    std::string text{};
};

struct Item {
    std::int32_t id{};
    std::string name{};
    std::optional<double> score{};
    Level level{Level::low};
    atlas::pg_uuid token{};
    std::chrono::system_clock::time_point created{};
    std::vector<std::uint8_t> data{};
    Label label{};
};

} // namespace in_fixture

template <>
struct atlas::pg_type<in_fixture::Label> : atlas::pg_type<std::string> {};

template <>
struct atlas::postgres_codec<in_fixture::Label> {
    [[nodiscard]] static auto encode(const in_fixture::Label &label)
        -> std::expected<std::optional<std::string>, atlas::pg::error> {
        if (label.text.empty()) {
            return std::nullopt;
        }
        return label.text;
    }

    [[nodiscard]] static auto decode(std::optional<std::string_view> input)
        -> std::expected<in_fixture::Label, atlas::pg::error> {
        return in_fixture::Label{std::string{input.value_or("")}};
    }
};

namespace in_fixture {

constexpr auto atlas_mapping(Item *) {
    return atlas::make_table<Item>("items", atlas::make_column("id", &Item::id, atlas::primary_key()),
                                   atlas::make_column("name", &Item::name), atlas::make_column("score", &Item::score),
                                   atlas::make_column("level", &Item::level), atlas::make_column("token", &Item::token),
                                   atlas::make_column("created", &Item::created),
                                   atlas::make_column("data", &Item::data), atlas::make_column("label", &Item::label));
}

// The parameter that in() binds for these values.
template <typename Column, typename Value>
[[nodiscard]] auto array_of(Column column, std::vector<Value> values) -> std::string {
    const auto parameters = atlas::remove<Item>().where(atlas::in(column, values)).params(atlas::make_schema<Item>());
    if (!parameters) {
        return parameters.error().message;
    }
    return parameters->size() == 1 ? parameters->front().value_or("NULL") : "not one parameter";
}

} // namespace in_fixture

ut::suite<"query/in"> query_in_suite = [] {
    using namespace ut;
    using atlas::col;
    using in_fixture::array_of;
    using in_fixture::Item;
    using in_fixture::Label;
    using in_fixture::Level;
    using texts = std::vector<std::string>;

    static constexpr auto schema = atlas::make_schema<Item>();

    "the SQL does not depend on the length of the list"_test = [] {
        const auto sql = [](std::vector<std::int32_t> ids) {
            return atlas::remove<Item>().where(col(&Item::id).in(ids)).to_sql(schema);
        };
        expect(sql({}) == R"(DELETE FROM "items" WHERE "id" = ANY($1))");
        expect(sql({1}) == sql({}));
        expect(sql({1, 2, 3}) == sql({}));
    };

    "the list takes one parameter among the others"_test = [] {
        const auto command = atlas::remove<Item>()
                                 .where(col(&Item::name) == "a" && !col(&Item::id).in({1, 2}) && col(&Item::score) > 3)
                                 .to_command(schema);
        expect(command.has_value() >> fatal);
        expect(command->sql ==
               R"(DELETE FROM "items" WHERE (("name" = $1 AND NOT ("id" = ANY($2))) AND "score" > $3))");
        expect(command->parameters == atlas::sql_parameters{{"a"}, {R"({"1","2"})"}, {"3"}});
    };

    "text is quoted and escaped"_test = [] {
        expect(array_of(&Item::name, texts{}) == "{}");
        expect(array_of(&Item::name, texts{""}) == R"({""})");
        expect(array_of(&Item::name, texts{"a b", "a,b", "{a}", "NULL"}) == R"({"a b","a,b","{a}","NULL"})");
        expect(array_of(&Item::name, texts{R"(say "hi")", R"(a\b)"}) == R"({"say \"hi\"","a\\b"})");
    };

    "each type is written by its codec"_test = [] {
        using namespace std::chrono;
        atlas::pg_uuid token;
        token.bytes.front() = 0xAB;
        const auto created = system_clock::time_point{sys_days{2026y / 1 / 2} + 3h};
        const std::vector<std::uint8_t> data{0x01, 0xFF};

        expect(array_of(&Item::score, std::vector{0.5, 0.1234567}) == R"({"0.5","0.1234567"})");
        expect(array_of(&Item::level, std::vector{Level::low, Level::high}) == R"({"1","2"})");
        expect(array_of(&Item::token, std::vector{token}) == R"({"ab000000-0000-0000-0000-000000000000"})");
        expect(array_of(&Item::created, std::vector{created}) == R"({"2026-01-02T03:00:00.000000Z"})");
        expect(array_of(&Item::data, std::vector<std::vector<std::uint8_t>>{data}) == R"({"\\x01ff"})");
    };

    // Quoted, it would be the text NULL.
    "a codec that returns NULL gives a NULL element"_test = [] {
        expect(array_of(&Item::label, std::vector{Label{"a"}, Label{}}) == R"({"a",NULL})");
    };

    "an element that cannot be sent is reported"_test = [] {
        const auto code = [](const auto &query) {
            const auto command = query.to_command(schema);
            return command ? atlas::pg::errc::unknown : command.error().code;
        };
        const std::vector<std::int64_t> ids{1, std::int64_t{1} << 40};
        const std::vector<std::string> names{"a", std::string{"b\0c", 3}};
        expect(code(atlas::remove<Item>().where(col(&Item::id).in(ids))) == atlas::pg::errc::invalid_argument);
        expect(code(atlas::remove<Item>().where(col(&Item::name).in(names))) == atlas::pg::errc::invalid_argument);
    };
};
