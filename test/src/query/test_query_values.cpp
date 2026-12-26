// Covers how query values and columns reach SQL: every value through
// postgres_codec, and every failure reported by to_command().
#include <boost/ut.hpp>

#include "atlas/query/builder.hpp"
#include "atlas/schema/mapping.hpp"

#include <array>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ut = boost::ut;

namespace query_values_fixture {

enum class Status : std::int16_t { open = 1, paid = 2 };

struct Order {
    std::int64_t id{};
    double total{};
    std::optional<std::string> note{};
    Status status{Status::open};
    std::int32_t cached{}; // deliberately unmapped
};

constexpr auto atlas_mapping(Order *) {
    return atlas::make_table<Order>(
        "2026_orders", atlas::make_column("id", &Order::id, atlas::primary_key(), atlas::generated()),
        atlas::make_column("total", &Order::total), atlas::make_column("note", &Order::note),
        atlas::make_column("status", &Order::status));
}

struct Counter {
    std::int64_t id{};
};

constexpr auto atlas_mapping(Counter *) {
    return atlas::make_table<Counter>("counters",
                                      atlas::make_column("id", &Counter::id, atlas::primary_key(), atlas::generated()));
}

struct Reading {
    std::int16_t level{};
};

constexpr auto atlas_mapping(Reading *) {
    return atlas::make_table<Reading>("readings", atlas::make_column("level", &Reading::level));
}

struct Flag {
    bool on{};
};

constexpr auto atlas_mapping(Flag *) {
    return atlas::make_table<Flag>("flags", atlas::make_column("on", &Flag::on));
}

// Whether the query has one parameter, equal to expected.
template <typename Query>
[[nodiscard]] auto binds(const Query &query, const atlas::sql_parameter &expected) -> bool {
    const auto parameters = query.params(atlas::make_schema<Order>());
    return parameters && *parameters == atlas::sql_parameters{expected};
}

} // namespace query_values_fixture

ut::suite<"query/values"> query_values_suite = [] {
    using namespace ut;
    using atlas::sql_parameters;
    using query_values_fixture::binds;
    using query_values_fixture::Counter;
    using query_values_fixture::Flag;
    using query_values_fixture::Order;
    using query_values_fixture::Reading;
    using query_values_fixture::Status;
    namespace pg = atlas::pg;

    static constexpr auto schema = atlas::make_schema<Order>();

    "doubles keep their precision"_test = [] {
        const auto command = atlas::select_all<Order>().where(atlas::eq(&Order::total, 0.1234567)).to_command(schema);
        expect(command.has_value() >> fatal);
        expect(command->parameters == sql_parameters{{"0.1234567"}});
    };

    "enums bind through their codec"_test = [] {
        const auto parameters = atlas::select_all<Order>().where(atlas::eq(&Order::status, Status::paid)).params(schema);
        expect(parameters.has_value() >> fatal);
        expect(*parameters == sql_parameters{{"2"}});
    };

    "in binds each element through its codec"_test = [] {
        const auto command = atlas::select_all<Order>()
                                 .where(atlas::in(&Order::status, std::vector{Status::open, Status::paid}))
                                 .to_command(schema);
        expect(command.has_value() >> fatal);
        expect(command->parameters == sql_parameters{{R"({"1","2"})"}});
    };

    // A query may be stored and rendered later, so it must not refer to the
    // caller's data. Changing that data first makes a leftover view visible.
    "a stored query keeps the list it was given"_test = [] {
        std::vector<std::int64_t> ids{1, 2};
        const auto query = atlas::remove<Order>().where(atlas::in(&Order::id, std::span{ids}));
        ids = {8, 9};

        const auto parameters = query.params(schema);
        expect(parameters.has_value() >> fatal);
        expect(*parameters == sql_parameters{{R"({"1","2"})"}});
    };

    "a stored query keeps the text it was given"_test = [] {
        std::string text{"before"};
        const auto query = atlas::remove<Order>().where(atlas::eq(&Order::note, std::string_view{text}));
        text.replace(0, text.size(), "after!");

        const auto parameters = query.params(schema);
        expect(parameters.has_value() >> fatal);
        expect(*parameters == sql_parameters{{"before"}});
    };

    "in accepts an initializer list and a list of bool"_test = [] {
        const auto numbers =
            atlas::select_all<Order>().where(atlas::in(&Order::id, std::initializer_list<std::int64_t>{3, 4}));
        const auto parameters = numbers.params(schema);
        expect(parameters.has_value() >> fatal);
        expect(*parameters == sql_parameters{{R"({"3","4"})"}});

        atlas::serialize_context ctx;
        const auto flags = atlas::serialize_predicate(
            atlas::in(&Flag::on, std::array{true, false}), atlas::make_schema<Flag>(), ctx);
        expect(flags == R"(f."on" = ANY($1))");
        expect(ctx.params == sql_parameters{{R"({"t","f"})"}});
    };

    "an unmapped member is a mapping failure"_test = [] {
        const auto command = atlas::select_all<Order>().where(atlas::eq(&Order::cached, 1)).to_command(schema);
        expect(!command.has_value() >> fatal);
        expect(command.error().code == pg::errc::mapping_failure);
        expect(command.error().message.find("2026_orders") != std::string::npos);
    };

    "an unmapped member is reported from every clause"_test = [] {
        const auto code = [](const auto &query) {
            const auto command = query.to_command(schema);
            return command ? pg::errc::unknown : command.error().code;
        };
        const auto unmapped = pg::errc::mapping_failure;

        expect(code(atlas::select(&Order::cached).from<Order>()) == unmapped);
        expect(code(atlas::select(atlas::sum(&Order::cached)).from<Order>()) == unmapped);
        expect(code(atlas::select_all<Order>().order_by(&Order::cached)) == unmapped);
        expect(code(atlas::select_all<Order>().where(atlas::in(&Order::cached, std::vector<std::int32_t>{}))) ==
               unmapped);
        expect(code(atlas::update<Order>().set(&Order::cached, 1)) == unmapped);
        expect(code(atlas::remove<Order>().where(atlas::is_null(&Order::cached))) == unmapped);
        expect(code(atlas::insert<Order>().set(&Order::cached, 1)) == unmapped);
    };

    "to_sql marks an unmapped column instead of throwing"_test = [] {
        const auto sql = atlas::remove<Order>().where(atlas::eq(&Order::cached, 1)).to_sql(schema);
        expect(sql == R"(DELETE FROM "2026_orders" WHERE /* ERROR: unmapped column */ = $1)");
    };

    "text that cannot be encoded is reported"_test = [] {
        const auto command =
            atlas::remove<Order>().where(atlas::eq(&Order::note, std::string{"a\0b", 3})).to_command(schema);
        expect(!command.has_value() >> fatal);
        expect(command.error().code == pg::errc::invalid_argument);
    };

    "update can set a nullable column to NULL"_test = [] {
        const auto command = atlas::update<Order>()
                                 .set(&Order::note, std::optional<std::string>{})
                                 .where(atlas::eq(&Order::id, std::int64_t{1}))
                                 .to_command(schema);
        expect(command.has_value() >> fatal);
        expect(command->sql == R"(UPDATE "2026_orders" SET "note" = $1 WHERE "id" = $2)");
        expect(command->parameters == sql_parameters{std::nullopt, {"1"}});
    };

    "repeated where calls combine in select"_test = [] {
        const auto sql = atlas::select(&Order::id)
                             .from<Order>()
                             .where(atlas::gt(&Order::total, 1.0))
                             .where(atlas::eq(&Order::status, Status::paid))
                             .to_sql(schema);
        expect(sql == R"(SELECT t."id" FROM "2026_orders" t WHERE (t."total" > $1 AND t."status" = $2))");
    };

    "repeated where calls combine in update"_test = [] {
        const auto command = atlas::update<Order>()
                                 .set(&Order::total, 2.5)
                                 .where(atlas::gt(&Order::total, 1.0))
                                 .where(atlas::eq(&Order::status, Status::paid))
                                 .to_command(schema);
        expect(command.has_value() >> fatal);
        expect(command->sql == R"(UPDATE "2026_orders" SET "total" = $1 WHERE ("total" > $2 AND "status" = $3))");
        expect(command->parameters == sql_parameters{{"2.5"}, {"1"}, {"2"}});
    };

    "repeated where calls combine in remove"_test = [] {
        const auto sql = atlas::remove<Order>()
                             .where(atlas::gt(&Order::total, 1.0))
                             .where(atlas::eq(&Order::status, Status::paid))
                             .to_sql(schema);
        expect(sql == R"(DELETE FROM "2026_orders" WHERE ("total" > $1 AND "status" = $2))");
    };

    "a whole-object insert leaves generated columns to the database"_test = [] {
        const auto command =
            atlas::insert<Order>().value(Order{.total = 1.5, .status = Status::paid}).to_command(schema);
        expect(command.has_value() >> fatal);
        expect(command->sql == R"(INSERT INTO "2026_orders" ("total", "note", "status") VALUES ($1, $2, $3))");
        expect(command->parameters == sql_parameters{{"1.5"}, std::nullopt, {"2"}});
    };

    "a column-by-column insert can still set a generated column"_test = [] {
        const auto sql = atlas::insert<Order>().set(&Order::id, std::int64_t{7}).to_sql(schema);
        expect(sql == R"(INSERT INTO "2026_orders" ("id") VALUES ($1))");
    };

    "an insert converts values as an update does"_test = [] {
        const auto command = atlas::insert<Order>()
                                 .set(&Order::id, 7)
                                 .set(&Order::total, 3)
                                 .set(&Order::note, std::string_view{"paid in cash"})
                                 .set(&Order::status, Status::paid)
                                 .to_command(schema);
        expect(command.has_value() >> fatal);
        expect(command->sql ==
               R"(INSERT INTO "2026_orders" ("id", "total", "note", "status") VALUES ($1, $2, $3, $4))");
        expect(command->parameters == sql_parameters{{"7"}, {"3"}, {"paid in cash"}, {"2"}});
    };

    "an insert can set a nullable column to NULL"_test = [] {
        expect(binds(atlas::insert<Order>().set(&Order::note, std::nullopt), std::nullopt));
        expect(binds(atlas::insert<Order>().set(&Order::note, {}), std::nullopt));
        expect(binds(atlas::insert<Order>().set(&Order::note, std::optional<std::string>{}), std::nullopt));
        expect(binds(atlas::insert<Order>().set(&Order::note, std::optional<std::string>{"x"}), "x"));
    };

    "empty braces give a column of an insert its zero value"_test = [] {
        const auto parameters = atlas::insert<Order>().set(&Order::total, {}).params(schema);
        expect(parameters.has_value() >> fatal);
        expect(*parameters == sql_parameters{{"0"}});
    };

    "an insert refuses a number that its column cannot hold"_test = [] {
        const auto command =
            atlas::insert<Reading>().set(&Reading::level, 40'000).to_command(atlas::make_schema<Reading>());
        expect(!command.has_value() >> fatal);
        expect(command.error().code == pg::errc::invalid_argument);
    };

    "a stored insert keeps the text it was given"_test = [] {
        std::string text{"before"};
        const auto query = atlas::insert<Order>().set(&Order::note, std::string_view{text});
        text.replace(0, text.size(), "after!");

        const auto parameters = query.params(schema);
        expect(parameters.has_value() >> fatal);
        expect(*parameters == sql_parameters{{"before"}});
    };

    "an insert without writable columns uses the defaults"_test = [] {
        expect(atlas::insert<Counter>().value(Counter{}).to_sql(atlas::make_schema<Counter>()) ==
               R"(INSERT INTO "counters" DEFAULT VALUES)");
    };
};
