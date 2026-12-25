#include <boost/ut.hpp>

#include "atlas/migrate/describe.hpp"
#include "atlas/schema/mapping.hpp"
#include "spelled_type.hpp"

#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ut = boost::ut;

namespace describe_fixture {

struct Opaque {};
struct Refused {};
struct WithNul {};

struct Post;

struct User {
    std::int64_t id{};
    std::string email{};
    std::optional<std::string> nickname{};
    double score{};
    std::optional<std::int64_t> favourite_id{};
};

struct Post {
    std::int64_t id{};
    std::int64_t user_id{};
    std::string author_email{};
    std::optional<std::string> title{};
    std::int32_t revision{};
};

constexpr auto atlas_mapping(User *) {
    using namespace atlas;
    return make_table<User>("app.users", make_column("id", &User::id, primary_key(), generated()),
                            make_column("email", &User::email, unique()), make_column("nickname", &User::nickname),
                            make_column("score", &User::score, default_value(0.5)),
                            make_column("favourite_id", &User::favourite_id, references<Post>(&Post::id)));
}

constexpr auto atlas_mapping(Post *) {
    using namespace atlas;
    return make_table<Post>("posts", make_column("id", &Post::id, primary_key()),
                            make_column("user_id", &Post::user_id, unique(), references<User>(&User::id)),
                            make_column("author_email", &Post::author_email, unique(), references<User>(&User::email)),
                            make_column("title", &Post::title, not_null(), default_value("O'Reilly")),
                            make_column("revision", &Post::revision, generated(), default_value(7)));
}

// For the mappings that make_storage() accepts and mapping_of() refuses.
struct Entity {
    std::int64_t id{};
    std::int64_t other{};
    std::int16_t narrow{};
    std::string text{};
    std::optional<std::int64_t> nullable{};
    Opaque opaque{};
    Refused refused{};
    WithNul with_nul{};
};

struct Other {
    std::int64_t id{};
    std::int64_t plain{};
};

// The error of describing the tables, or an empty text if there is none.
template <typename... Tables>
[[nodiscard]] auto error_of(const Tables &...tables) -> std::string {
    const auto described = atlas::migrate::describe(atlas::make_storage(tables...));
    if (described) {
        return {};
    }
    ut::expect(described.error().code == atlas::pg::errc::mapping_failure);
    return described.error().message;
}

// The error of describing a table of Entity, called "entities", with these columns.
template <typename... Columns>
[[nodiscard]] auto error_with(const Columns &...columns) -> std::string {
    return error_of(atlas::make_table<Entity>("entities", columns...));
}

[[nodiscard]] auto error_with_table_name(std::string_view name) -> std::string {
    return error_of(atlas::make_table<Entity>(name, atlas::make_column("id", &Entity::id)));
}

[[nodiscard]] auto error_with_column_name(std::string_view name) -> std::string {
    return error_with(atlas::make_column(name, &Entity::id));
}

} // namespace describe_fixture

template <>
struct atlas::pg_type<describe_fixture::Opaque> {
    static constexpr std::string_view sql_name = "point";
    static constexpr pg_oid oid = 600;
};

template <>
struct atlas::pg_type<describe_fixture::Refused> : atlas::pg_type<std::string> {};

template <>
struct atlas::postgres_codec<describe_fixture::Refused> {
    static auto encode(const describe_fixture::Refused &) -> std::expected<std::optional<std::string>, pg::error> {
        return std::unexpected(pg::error{"no text for this value", pg::errc::invalid_argument});
    }
};

template <>
struct atlas::pg_type<describe_fixture::WithNul> : atlas::pg_type<std::string> {};

template <>
struct atlas::postgres_codec<describe_fixture::WithNul> {
    static auto encode(const describe_fixture::WithNul &) -> std::expected<std::optional<std::string>, pg::error> {
        return std::string("a\0b", 3);
    }
};

ut::suite<"migrate/describe"> migrate_describe_suite = [] {
    using namespace ut;
    using namespace describe_fixture;
    using atlas::default_value;
    using atlas::generated;
    using atlas::make_column;
    using atlas::make_table;
    using atlas::not_null;
    using atlas::primary_key;
    using atlas::references;
    using atlas::unique;

    "everything a mapping declares is described, in the order of the mapping"_test = [] {
        const auto described = atlas::migrate::describe(atlas::make_schema<User, Post>());

        expect(described.has_value() >> fatal);
        const atlas::migrate::schema expected{
            .tables = {
                {.name = {.schema = "app", .name = "users"},
                 .columns = {{.name = "id", .type = "bigint", .not_null = true, .identity = true},
                             {.name = "email", .type = "text", .not_null = true},
                             {.name = "nickname", .type = "text"},
                             {.name = "score", .type = "double precision", .not_null = true, .default_value = "0.5"},
                             {.name = "favourite_id", .type = "bigint"}},
                 .primary_key = atlas::migrate::key_constraint{.columns = {"id"}},
                 .unique = {{.columns = {"email"}}},
                 .foreign_keys = {{.columns = {"favourite_id"},
                                   .referenced_table = {.schema = std::nullopt, .name = "posts"},
                                   .referenced_columns = {"id"}}}},
                {.name = {.schema = std::nullopt, .name = "posts"},
                 .columns = {{.name = "id", .type = "bigint", .not_null = true},
                             {.name = "user_id", .type = "bigint", .not_null = true},
                             {.name = "author_email", .type = "text", .not_null = true},
                             {.name = "title", .type = "text", .not_null = true, .default_value = "'O''Reilly'"},
                             {.name = "revision", .type = "integer", .not_null = true, .default_value = "7"}},
                 .primary_key = atlas::migrate::key_constraint{.columns = {"id"}},
                 .unique = {{.columns = {"user_id"}}, {.columns = {"author_email"}}},
                 .foreign_keys = {{.columns = {"user_id"},
                                   .referenced_table = {.schema = "app", .name = "users"},
                                   .referenced_columns = {"id"}},
                                  {.columns = {"author_email"},
                                   .referenced_table = {.schema = "app", .name = "users"},
                                   .referenced_columns = {"email"}}}}}};
        expect(*described == expected);
    };

    "a storage without tables gives an empty schema"_test = [] {
        const auto described = atlas::migrate::describe(atlas::make_storage());

        expect(described.has_value() >> fatal);
        expect(described->tables.empty());
    };

    "a table without a primary key has none"_test = [] {
        const auto described = atlas::migrate::describe(
            atlas::make_storage(make_table<Entity>("entities", make_column("other", &Entity::other))));

        expect((described.has_value() && described->tables.size() == 1) >> fatal);
        expect(!described->tables.front().primary_key.has_value());
    };

    "unique() on a primary key is left out"_test = [] {
        const auto described = atlas::migrate::describe(
            atlas::make_storage(make_table<Entity>("entities", make_column("id", &Entity::id, primary_key(), unique()),
                                                   make_column("other", &Entity::other, unique()))));

        expect((described.has_value() && described->tables.size() == 1) >> fatal);
        expect(described->tables.front().unique == std::vector<atlas::migrate::key_constraint>{{.columns = {"other"}}});
    };

    "a table can reference itself"_test = [] {
        const auto described = atlas::migrate::describe(atlas::make_storage(
            make_table<Entity>("entities", make_column("id", &Entity::id, primary_key()),
                               make_column("parent", &Entity::nullable, references<Entity>(&Entity::id)))));

        expect((described.has_value() && described->tables.size() == 1) >> fatal);
        const auto &table = described->tables.front();
        expect((table.foreign_keys.size() == 1_ul) >> fatal);
        expect(table.foreign_keys.front().referenced_table == table.name);
    };

    "a type is stored under the name PostgreSQL reports"_test = [] {
        using migrate_test::described_type;

        expect(eq(described_type<"INT2">(), std::string{"smallint"}));
        expect(eq(described_type<"SMALLINT">(), std::string{"smallint"}));
        expect(eq(described_type<"INT">(), std::string{"integer"}));
        expect(eq(described_type<"INT4">(), std::string{"integer"}));
        expect(eq(described_type<"INTEGER">(), std::string{"integer"}));
        expect(eq(described_type<"INT8">(), std::string{"bigint"}));
        expect(eq(described_type<"BIGINT">(), std::string{"bigint"}));
        expect(eq(described_type<"FLOAT4">(), std::string{"real"}));
        expect(eq(described_type<"REAL">(), std::string{"real"}));
        expect(eq(described_type<"FLOAT8">(), std::string{"double precision"}));
        expect(eq(described_type<"FLOAT">(), std::string{"double precision"}));
        expect(eq(described_type<"DOUBLE PRECISION">(), std::string{"double precision"}));
        expect(eq(described_type<"BOOL">(), std::string{"boolean"}));
        expect(eq(described_type<"BOOLEAN">(), std::string{"boolean"}));
        expect(eq(described_type<"TIMESTAMPTZ">(), std::string{"timestamp with time zone"}));
        expect(eq(described_type<"TIMESTAMPTZ(3)">(), std::string{"timestamp(3) with time zone"}));
        expect(eq(described_type<"TIMESTAMP">(), std::string{"timestamp without time zone"}));
        expect(eq(described_type<"TIMESTAMP(3)">(), std::string{"timestamp(3) without time zone"}));
        expect(eq(described_type<"VARCHAR">(), std::string{"character varying"}));
        expect(eq(described_type<"VARCHAR(80)">(), std::string{"character varying(80)"}));
        expect(eq(described_type<"CHAR">(), std::string{"character(1)"}));
        expect(eq(described_type<"CHAR(3)">(), std::string{"character(3)"}));
        expect(eq(described_type<"DECIMAL">(), std::string{"numeric"}));
        expect(eq(described_type<"DECIMAL(10)">(), std::string{"numeric(10,0)"}));
        expect(eq(described_type<"DECIMAL(10,2)">(), std::string{"numeric(10,2)"}));
        expect(eq(described_type<"NUMERIC">(), std::string{"numeric"}));
        expect(eq(described_type<"NUMERIC(10)">(), std::string{"numeric(10,0)"}));
        expect(eq(described_type<"NUMERIC(2,-3)">(), std::string{"numeric(2,-3)"}));
        expect(eq(described_type<"TEXT">(), std::string{"text"}));
        expect(eq(described_type<"BYTEA">(), std::string{"bytea"}));
        expect(eq(described_type<"UUID">(), std::string{"uuid"}));
        expect(eq(described_type<"DATE">(), std::string{"date"}));
        expect(eq(described_type<"JSON">(), std::string{"json"}));
        expect(eq(described_type<"JSONB">(), std::string{"jsonb"}));
    };

    "an array keeps its brackets"_test = [] {
        using migrate_test::described_type;

        expect(eq(described_type<"INT[]">(), std::string{"integer[]"}));
        expect(eq(described_type<"CHAR[]">(), std::string{"character(1)[]"}));
        expect(eq(described_type<"DECIMAL(10)[]">(), std::string{"numeric(10,0)[]"}));
        expect(eq(described_type<"TIMESTAMPTZ(3)[]">(), std::string{"timestamp(3) with time zone[]"}));
    };

    "letter case and spaces do not matter when a type is looked up"_test = [] {
        using migrate_test::described_type;

        expect(eq(described_type<"Double   Precision">(), std::string{"double precision"}));
        expect(eq(described_type<" varchar ( 80 ) ">(), std::string{"character varying(80)"}));
        expect(eq(described_type<"DECIMAL(10, 2)">(), std::string{"numeric(10,2)"}));
        expect(eq(described_type<"text []">(), std::string{"text[]"}));
    };

    "any other type is stored exactly as it is spelled"_test = [] {
        using migrate_test::described_type;

        expect(eq(described_type<"Citext">(), std::string{"Citext"}));
        expect(eq(described_type<R"(app."Mood")">(), std::string{R"(app."Mood")"}));
        expect(eq(described_type<"timestamp(3) with time zone">(), std::string{"timestamp(3) with time zone"}));
        expect(eq(described_type<"BIT  VARYING(5)">(), std::string{"BIT  VARYING(5)"}));
        // Known names with a modifier that the table does not give them.
        expect(eq(described_type<"FLOAT(24)">(), std::string{"FLOAT(24)"}));
        expect(eq(described_type<"VARCHAR(80,2)">(), std::string{"VARCHAR(80,2)"}));
        expect(eq(described_type<"VARCHAR()">(), std::string{"VARCHAR()"}));
        expect(eq(described_type<"VARCHAR(n)">(), std::string{"VARCHAR(n)"}));
        expect(eq(described_type<"VARCHAR(80">(), std::string{"VARCHAR(80"}));
        expect(eq(described_type<"INT[3]">(), std::string{"INT[3]"}));
    };

    "a default is the literal that the DDL generator writes"_test = [] {
        const auto table =
            make_table<Entity>("entities", make_column("narrow", &Entity::narrow, default_value(-5)),
                               make_column("text", &Entity::text, default_value(std::string(R"(a\'b)"))));

        const auto described = atlas::migrate::describe(atlas::make_storage(table));

        expect((described.has_value() && described->tables.size() == 1) >> fatal);
        const auto &columns = described->tables.front().columns;
        const auto sql = atlas::create_table_sql(table);
        expect((columns.size() == 2_ul) >> fatal);
        expect(columns[0].default_value == "-5");
        expect(columns[1].default_value == R"(E'a\\''b')");
        for (const auto &column : columns) {
            expect(sql.contains(" DEFAULT " + column.default_value.value_or("missing"))) << sql;
        }
    };

    "two columns with one name are refused"_test = [] {
        expect(eq(error_with(make_column("id", &Entity::id), make_column("id", &Entity::other)),
                  std::string{R"(table "entities": two columns share the same name)"}));
    };

    "a member mapped to two columns is refused"_test = [] {
        expect(eq(error_with(make_column("id", &Entity::id), make_column("again", &Entity::id)),
                  std::string{R"(table "entities": a member is mapped to more than one column)"}));
    };

    "two primary keys are refused"_test = [] {
        expect(
            eq(error_with(make_column("id", &Entity::id, primary_key()),
                          make_column("other", &Entity::other, primary_key())),
               std::string{R"(table "entities": more than one primary_key(); composite keys are not supported yet)"}));
    };

    "an optional primary key is refused"_test = [] {
        expect(eq(error_with(make_column("id", &Entity::nullable, primary_key())),
                  std::string{R"(column "id" of table "entities": a primary key cannot be std::optional)"}));
    };

    "a foreign key of another type is refused"_test = [] {
        const auto others = make_table<Other>("others", make_column("id", &Other::id, primary_key()));
        const auto entities =
            make_table<Entity>("entities", make_column("other_id", &Entity::narrow, references<Other>(&Other::id)));

        expect(eq(error_of(others, entities),
                  std::string{R"(column "other_id" of table "entities": a foreign key must have the same type as the )"
                              "column it references"}));
    };

    "a foreign key to a column without a primary key or unique constraint is refused"_test = [] {
        const auto others = make_table<Other>("app.others", make_column("id", &Other::id, primary_key()),
                                              make_column("plain", &Other::plain));
        const auto entities =
            make_table<Entity>("entities", make_column("other", &Entity::other, references<Other>(&Other::plain)));

        expect(eq(error_of(entities, others),
                  std::string{R"(column "other" of table "entities": its foreign key references column "plain" of )"
                              R"(table "app.others", which is neither a primary key nor unique)"}));
    };

    "a foreign key to a member without a column is refused"_test = [] {
        const auto others = make_table<Other>("others", make_column("id", &Other::id, primary_key()));
        const auto entities =
            make_table<Entity>("entities", make_column("other", &Entity::other, references<Other>(&Other::plain)));

        expect(eq(error_of(entities, others),
                  std::string{R"(column "other" of table "entities": its foreign key references a member that table )"
                              R"("others" does not map)"}));
    };

    "two entities on one table are refused"_test = [] {
        const auto entities = make_table<Entity>("app.same", make_column("id", &Entity::id));

        expect(eq(error_of(entities, make_table<Other>("app.same", make_column("id", &Other::id))),
                  std::string{R"(table "app.same": two entities map to it)"}));
        expect(eq(error_of(entities, make_table<Other>("same", make_column("id", &Other::id))), std::string{}));
        expect(eq(error_of(entities, make_table<Other>("other.same", make_column("id", &Other::id))), std::string{}));
    };

    "several defaults on a column are refused"_test = [] {
        expect(eq(error_with(make_column("other", &Entity::other, default_value(1), default_value(2))),
                  std::string{R"(column "other" of table "entities": a column has more than one default_value())"}));
    };

    "a default of another type is refused"_test = [] {
        expect(eq(
            error_with(make_column("text", &Entity::text, default_value(1))),
            std::string{R"(column "text" of table "entities": a default_value() must convert to the column's type)"}));
    };

    "a default out of range is refused"_test = [] {
        expect(eq(
            error_with(make_column("narrow", &Entity::narrow, default_value(40000))),
            std::string{R"(column "narrow" of table "entities": a default_value() is out of range for its column)"}));
    };

    "a default that cannot be written is refused"_test = [] {
        expect(eq(error_with(make_column("text", &Entity::text, default_value(std::string("a\0b", 3)))),
                  std::string{R"(column "text" of table "entities": a default_value() cannot be encoded: )"
                              "text parameter contains an embedded NUL byte"}));
        expect(eq(error_with(make_column("refused", &Entity::refused, default_value(Refused{}))),
                  std::string{R"(column "refused" of table "entities": a default_value() cannot be encoded: )"
                              "no text for this value"}));
        expect(eq(error_with(make_column("opaque", &Entity::opaque, default_value(Opaque{}))),
                  std::string{R"(column "opaque" of table "entities": a default_value() needs a postgres_codec for )"
                              "the column's type"}));
        expect(eq(error_with(make_column("with_nul", &Entity::with_nul, default_value(WithNul{}))),
                  std::string{R"(column "with_nul" of table "entities": its default contains a NUL byte)"}));
    };

    "an empty name is refused"_test = [] {
        expect(eq(error_with_table_name(""), std::string{R"(table "": its name is empty)"}));
        expect(eq(error_with_table_name("app."), std::string{R"(table "app.": its name is empty)"}));
        expect(eq(error_with_table_name(".users"), std::string{R"(table ".users": the name of its schema is empty)"}));
        expect(eq(error_with_column_name(""), std::string{R"(column "" of table "entities": its name is empty)"}));
    };

    "a name that PostgreSQL would cut is refused"_test = [] {
        const std::string longest(63, 'n');
        const std::string cut(64, 'n');
        // 62 bytes and one character of two: 64 bytes, but only 63 characters.
        const std::string cut_in_bytes = std::string(62, 'n') + "\xC3\xA9";

        expect(eq(error_with_table_name(longest + "." + longest), std::string{}));
        expect(eq(error_with_column_name(longest), std::string{}));
        expect(eq(error_with_table_name(cut), "table \"" + cut + "\": its name is longer than 63 bytes"));
        expect(eq(error_with_table_name(cut + ".users"),
                  "table \"" + cut + ".users\": the name of its schema is longer than 63 bytes"));
        expect(eq(error_with_column_name(cut_in_bytes),
                  "column \"" + cut_in_bytes + "\" of table \"entities\": its name is longer than 63 bytes"));
    };

    "a control character in a name is refused, and escaped in the message"_test = [] {
        expect(
            eq(error_with_table_name("a\nb"), std::string{R"(table "a\x0Ab": its name contains a control character)"}));
        expect(eq(error_with_table_name("a\tb.users"),
                  std::string{R"(table "a\x09b.users": the name of its schema contains a control character)"}));
        expect(eq(error_with_column_name("a\x7F"),
                  std::string{R"(column "a\x7F" of table "entities": its name contains a control character)"}));
        // U+0085, a control character that takes two bytes.
        expect(eq(error_with_column_name("a\xC2\x85"),
                  std::string{R"(column "a\xC2\x85" of table "entities": its name contains a control character)"}));
    };

    "names can have any other character"_test = [] {
        expect(eq(error_with_column_name("pre\xC3\xA7o \"\xE2\x82\xAC\" \xF0\x9F\x90\x98"), std::string{}));
    };

    "text that is not UTF-8 is refused"_test = [] {
        expect(eq(error_with_table_name("caf\xE9"), std::string{R"(table "caf\xE9": its name is not valid UTF-8)"}));
        expect(eq(error_with_table_name("caf\xE9.users"),
                  std::string{R"(table "caf\xE9.users": the name of its schema is not valid UTF-8)"}));
        for (const std::string_view invalid : {
                 "\x80",             // a continuation byte alone
                 "\xC3",             // cut short
                 "\xC3x",            // no continuation byte
                 "\xC0\xAF",         // overlong
                 "\xE0\x80\xAF",     // overlong
                 "\xF0\x80\x80\xAF", // overlong
                 "\xED\xA0\x80",     // a surrogate
                 "\xF4\x90\x80\x80", // after U+10FFFF
                 "\xFF",
             }) {
            expect(error_with_column_name(invalid).ends_with("its name is not valid UTF-8"));
        }
        expect(eq(error_with(make_column("text", &Entity::text, default_value("caf\xE9"))),
                  std::string{R"(column "text" of table "entities": its default is not valid UTF-8)"}));
        expect(eq(migrate_test::described_type<"caf\xE9">(),
                  std::string{R"(error: column "value" of table "spelled": its type is not valid UTF-8)"}));
    };
};
