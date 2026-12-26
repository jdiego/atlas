#include <boost/ut.hpp>

#include "atlas/query/select.hpp"
#include "atlas/schema/column.hpp"
#include "atlas/schema/constraints.hpp"
#include "atlas/schema/ddl.hpp"
#include "atlas/schema/mapping.hpp"
#include "atlas/schema/storage.hpp"
#include "atlas/schema/table.hpp"

#include <chrono>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ut = boost::ut;

// ---------------------------------------------------------------------------
// Test entities
// ---------------------------------------------------------------------------

struct User {
    int32_t     id{};
    std::string name{};
    std::string email{};
    double      score{};
};

struct Post {
    int32_t     id{};
    int32_t     user_id{};
    std::string title{};
};

struct Profile {
    int32_t                    id{};
    std::optional<std::string> nickname{};
};

namespace ddl_fixture {

enum class Level : std::int16_t { low = 1, high = 2 };

struct Setting {
    std::string text{};
    double number{};
    bool flag{};
    std::int64_t count{};
    Level level{};
    std::optional<std::string> note{};
    std::chrono::system_clock::time_point at{};
    std::vector<std::uint8_t> bytes{};
};

// The two tables reference each other, and the child is declared first.
struct Employee;

struct Team {
    std::int64_t id{};
    std::optional<std::int64_t> lead_id{};
};

struct Employee {
    std::int64_t id{};
    std::int64_t team_id{};
};

constexpr auto atlas_mapping(Employee *) {
    return atlas::make_table<Employee>(
        "employees", atlas::make_column("id", &Employee::id, atlas::primary_key()),
        atlas::make_column("team_id", &Employee::team_id, atlas::references<Team>(&Team::id)));
}

constexpr auto atlas_mapping(Team *) {
    return atlas::make_table<Team>(
        "app.teams", atlas::make_column("id", &Team::id, atlas::primary_key()),
        atlas::make_column("lead_id", &Team::lead_id, atlas::references<Employee>(&Employee::id)));
}

struct Category {
    std::int64_t id{};
    std::optional<std::int64_t> parent_id{};
};

constexpr auto atlas_mapping(Category *) {
    return atlas::make_table<Category>(
        "categories", atlas::make_column("id", &Category::id, atlas::primary_key()),
        atlas::make_column("parent_id", &Category::parent_id, atlas::references<Category>(&Category::id)));
}

struct Label {
    std::int64_t id{};
    std::int64_t unmapped{};
};

constexpr auto atlas_mapping(Label *) {
    return atlas::make_table<Label>("labels", atlas::make_column("id", &Label::id, atlas::primary_key()));
}

struct Item {
    std::int64_t id{};
    std::int64_t label{};
};

// Its foreign key references a member that Label does not map.
constexpr auto atlas_mapping(Item *) {
    return atlas::make_table<Item>(
        "items", atlas::make_column("id", &Item::id, atlas::primary_key()),
        atlas::make_column("label_id", &Item::label, atlas::references<Label>(&Label::unmapped)));
}

// The message of the std::invalid_argument that write() throws.
template <typename Write>
[[nodiscard]] auto refusal(Write write) -> std::string {
    try {
        (void)write();
    } catch (const std::invalid_argument &error) {
        return error.what();
    }
    return "nothing was thrown";
}

// The definition of a column of Setting with the given default.
template <typename T, typename Default>
[[nodiscard]] auto definition(T Setting::*member, Default &&value) -> std::string {
    const auto sql = atlas::create_table_sql(atlas::make_table<Setting>(
        "settings", atlas::make_column("c", member, atlas::default_value(std::forward<Default>(value)))));
    const auto first = sql.find("\"c\" ") + 4;
    return sql.substr(first, sql.rfind("\n);") - first);
}

} // namespace ddl_fixture

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static auto make_user_table() {
    return atlas::make_table<User>("users",
        atlas::make_column("id",    &User::id,    atlas::primary_key()),
        atlas::make_column("name",  &User::name,  atlas::not_null()),
        atlas::make_column("email", &User::email, atlas::not_null(), atlas::unique()),
        atlas::make_column("score", &User::score, atlas::default_value(0.0))
    );
}

static auto make_post_table() {
    return atlas::make_table<Post>("posts",
        atlas::make_column("id",      &Post::id,      atlas::primary_key()),
        atlas::make_column("user_id", &Post::user_id, atlas::not_null(),
                           atlas::references<User>(&User::id)),
        atlas::make_column("title",   &Post::title,   atlas::not_null())
    );
}

// ---------------------------------------------------------------------------
// Tests
// ---------------------------------------------------------------------------

ut::suite<"schema/ddl"> ddl_suite = [] {
    using namespace ut;

    "create_table_sql matches expected output for User"_test = [] {
        auto t   = make_user_table();
        auto sql = atlas::create_table_sql(t);

        const std::string expected = "CREATE TABLE IF NOT EXISTS \"users\" (\n"
                                     "  \"id\" INTEGER NOT NULL PRIMARY KEY,\n"
                                     "  \"name\" TEXT NOT NULL,\n"
                                     "  \"email\" TEXT NOT NULL UNIQUE,\n"
                                     "  \"score\" FLOAT8 NOT NULL DEFAULT 0\n"
                                     ");";

        expect(sql == expected);
    };

    "primary_key column contains PRIMARY KEY"_test = [] {
        auto t   = make_user_table();
        auto sql = atlas::create_table_sql(t);
        expect(sql.find("PRIMARY KEY") != std::string::npos);
    };

    "not_null column contains NOT NULL"_test = [] {
        auto t   = make_user_table();
        auto sql = atlas::create_table_sql(t);
        expect(sql.find("NOT NULL") != std::string::npos);
    };

    "optional member is nullable by default"_test = [] {
        const auto table = atlas::make_table<Profile>(
            "profiles", atlas::make_column("id", &Profile::id, atlas::primary_key()),
            atlas::make_column("nickname", &Profile::nickname));

        const auto sql = atlas::create_table_sql(table);

        expect(sql.find(R"("nickname" TEXT NOT NULL)") == std::string::npos);
        expect(sql.find(R"("nickname" TEXT)") != std::string::npos);
    };

    "unique column contains UNIQUE"_test = [] {
        auto t   = make_user_table();
        auto sql = atlas::create_table_sql(t);
        expect(sql.find("UNIQUE") != std::string::npos);
    };

    "default_value column contains DEFAULT"_test = [] {
        auto t   = make_user_table();
        auto sql = atlas::create_table_sql(t);
        expect(sql.find("DEFAULT") != std::string::npos);
    };

    "REFERENCES resolved when storage is provided"_test = [] {
        auto user_tbl = make_user_table();
        auto post_tbl = make_post_table();
        auto db       = atlas::make_storage(user_tbl, post_tbl);

        auto sql = atlas::create_table_sql(post_tbl, db);

        expect(sql.find(R"(REFERENCES "users"("id"))") != std::string::npos);
    };

    "a foreign key to a mapped entity needs no storage"_test = [] {
        const auto sql = atlas::create_table_sql(atlas::mapping_of<ddl_fixture::Employee>());

        expect(sql.find(R"("team_id" BIGINT NOT NULL REFERENCES "app"."teams"("id"))") != std::string::npos) << sql;
    };

    "a quote in a string default is escaped"_test = [] {
        using ddl_fixture::definition;
        using ddl_fixture::Setting;

        expect(definition(&Setting::text, std::string("O'Reilly")) == "TEXT NOT NULL DEFAULT 'O''Reilly'");
    };

    "a backslash in a string default is escaped whatever the server settings are"_test = [] {
        using ddl_fixture::definition;
        using ddl_fixture::Setting;

        expect(definition(&Setting::text, std::string(R"(a\'b)")) == R"(TEXT NOT NULL DEFAULT E'a\\''b')");
    };

    "a string default can be a literal or a view"_test = [] {
        using ddl_fixture::definition;
        using ddl_fixture::Setting;

        expect(definition(&Setting::text, "new") == "TEXT NOT NULL DEFAULT 'new'");
        expect(definition(&Setting::text, std::string_view{"new"}) == "TEXT NOT NULL DEFAULT 'new'");
        expect(definition(&Setting::note, "new") == "TEXT DEFAULT 'new'");
    };

    "a string default with a NUL byte is refused instead of cutting the statement"_test = [] {
        using ddl_fixture::definition;
        using ddl_fixture::Setting;

        expect(throws<std::invalid_argument>([] { (void)definition(&Setting::text, std::string("a\0b", 3)); }));
    };

    "a floating-point default keeps its value"_test = [] {
        using ddl_fixture::definition;
        using ddl_fixture::Setting;

        expect(definition(&Setting::number, 1e-9) == "FLOAT8 NOT NULL DEFAULT 1e-09");
        expect(definition(&Setting::number, 0.1) == "FLOAT8 NOT NULL DEFAULT 0.1");
        expect(definition(&Setting::number, 3) == "FLOAT8 NOT NULL DEFAULT 3");
        expect(definition(&Setting::number, std::numeric_limits<double>::infinity()) ==
               "FLOAT8 NOT NULL DEFAULT 'Infinity'");
    };

    "integer and bool defaults are written as SQL literals"_test = [] {
        using ddl_fixture::definition;
        using ddl_fixture::Setting;

        expect(definition(&Setting::count, -5) == "BIGINT NOT NULL DEFAULT -5");
        expect(definition(&Setting::flag, true) == "BOOLEAN NOT NULL DEFAULT TRUE");
    };

    "a default out of the column's range is refused"_test = [] {
        struct Small {
            std::int16_t value{};
        };
        const auto table =
            atlas::make_table<Small>("small", atlas::make_column("value", &Small::value, atlas::default_value(40000)));

        expect(throws<std::invalid_argument>([&] { (void)atlas::create_table_sql(table); }));
    };

    "an enum column uses its underlying integer"_test = [] {
        using ddl_fixture::definition;
        using ddl_fixture::Level;
        using ddl_fixture::Setting;

        expect(definition(&Setting::level, Level::high) == "SMALLINT NOT NULL DEFAULT '2'");
    };

    "a default of any type with a codec can be written"_test = [] {
        using ddl_fixture::definition;
        using ddl_fixture::Setting;

        expect(definition(&Setting::at, std::chrono::system_clock::time_point{}) ==
               "TIMESTAMPTZ NOT NULL DEFAULT '1970-01-01T00:00:00.000000Z'");
        expect(definition(&Setting::bytes, std::vector<std::uint8_t>{1, 255}) ==
               R"(BYTEA NOT NULL DEFAULT E'\\x01ff')");
    };

    "create_schema_sql adds foreign keys after every table exists"_test = [] {
        const auto schema = atlas::make_schema<ddl_fixture::Employee, ddl_fixture::Team>();

        const std::vector<std::string> statements = atlas::create_schema_sql(schema);

        expect((statements.size() == 4_ul) >> fatal);
        expect(statements[0] == "CREATE TABLE \"employees\" (\n"
                                "  \"id\" BIGINT NOT NULL PRIMARY KEY,\n"
                                "  \"team_id\" BIGINT NOT NULL\n"
                                ");");
        expect(statements[1] == "CREATE TABLE \"app\".\"teams\" (\n"
                                "  \"id\" BIGINT NOT NULL PRIMARY KEY,\n"
                                "  \"lead_id\" BIGINT\n"
                                ");");
        expect(statements[2] ==
               R"(ALTER TABLE "employees" ADD FOREIGN KEY ("team_id") REFERENCES "app"."teams"("id");)");
        expect(statements[3] ==
               R"(ALTER TABLE "app"."teams" ADD FOREIGN KEY ("lead_id") REFERENCES "employees"("id");)");
    };

    "a foreign key can reference its own table"_test = [] {
        const auto statements = atlas::create_schema_sql(atlas::make_schema<ddl_fixture::Category>());

        expect((statements.size() == 2_ul) >> fatal);
        expect(statements[1] ==
               R"(ALTER TABLE "categories" ADD FOREIGN KEY ("parent_id") REFERENCES "categories"("id");)");
    };

    "a foreign key to a member without a column is refused"_test = [] {
        using ddl_fixture::Item;
        using ddl_fixture::Label;
        using ddl_fixture::refusal;
        const auto items = atlas::mapping_of<Item>();
        const auto storage = atlas::make_storage(items, atlas::mapping_of<Label>());
        const std::string message =
            R"(column "label_id" of table "items": its foreign key references a member that table "labels" does not map)";

        expect(refusal([&] { return atlas::create_table_sql(items); }) == message);
        expect(refusal([&] { return atlas::create_table_sql(items, storage); }) == message);
        expect(refusal([&] { return atlas::create_schema_sql(storage); }) == message);
    };

    "a query ignores a foreign key to an entity it does not use"_test = [] {
        using ddl_fixture::Employee;
        const auto sql = atlas::select_all<Employee>().to_sql(atlas::make_schema<Employee>());

        expect(sql == R"(SELECT e."id", e."team_id" FROM "employees" e)") << sql;
    };

    "a generated integer column becomes an identity column"_test = [] {
        const auto table = atlas::make_table<Profile>(
            "profiles", atlas::make_column("id", &Profile::id, atlas::primary_key(), atlas::generated()),
            atlas::make_column("nickname", &Profile::nickname));

        const auto sql = atlas::create_table_sql(table);

        expect(sql.find(R"("id" INTEGER GENERATED BY DEFAULT AS IDENTITY NOT NULL PRIMARY KEY)") != std::string::npos)
            << sql;
    };

    "an explicit default supplies a generated column instead of an identity"_test = [] {
        const auto table = atlas::make_table<Post>(
            "posts", atlas::make_column("id", &Post::id, atlas::primary_key()),
            atlas::make_column("user_id", &Post::user_id, atlas::generated(), atlas::default_value(7)));

        const auto sql = atlas::create_table_sql(table);

        expect(sql.find("IDENTITY") == std::string::npos) << sql;
        expect(sql.find(R"("user_id" INTEGER NOT NULL DEFAULT 7)") != std::string::npos) << sql;
    };

    "a schema-qualified table name is quoted part by part"_test = [] {
        const auto table =
            atlas::make_table<Profile>("app.Profiles", atlas::make_column("odd\"name", &Profile::id));

        const auto sql = atlas::create_table_sql(table);

        expect(sql.find(R"(EXISTS "app"."Profiles" ()") != std::string::npos) << sql;
        expect(sql.find(R"("odd""name" INTEGER)") != std::string::npos) << sql;
    };

    "DDL has no trailing comma on last column"_test = [] {
        auto t   = make_user_table();
        auto sql = atlas::create_table_sql(t);
        auto close_paren = sql.rfind(");");
        auto segment = sql.substr(sql.rfind('\n', close_paren - 1));
        expect(segment.find(',') == std::string::npos);
    };
};
