#include <boost/ut.hpp>

#include "atlas/migrate/describe.hpp"
#include "atlas/migrate/snapshot.hpp"
#include "atlas/schema/mapping.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ut = boost::ut;

namespace snapshot_fixture {

using atlas::migrate::column;
using atlas::migrate::read_snapshot;
using atlas::migrate::snapshot;
using atlas::migrate::table;
using atlas::migrate::table_name;
using atlas::migrate::write_snapshot;

struct Reading {
    std::int64_t id{};
    double value{};
};

[[nodiscard]] auto golden_file() -> std::string {
    std::ifstream file{ATLAS_TEST_DATA_DIR "/migrate/schema.json", std::ios::binary};
    return {std::istreambuf_iterator<char>{file}, {}};
}

// What the golden file holds, with the tables in the order of the file.
[[nodiscard]] auto golden_snapshot() -> snapshot {
    const table_name users{.schema = "app", .name = "users"};
    return {
        .parent = "0001_initial",
        .contents = {
            .tables = {{.name = {.name = "settings"}},
                       {.name = {.schema = "app", .name = "posts"},
                        .columns = {{.name = "id", .type = "bigint", .not_null = true, .identity = true},
                                    {.name = "title", .type = "text", .not_null = true, .default_value = "'untitled'"},
                                    {.name = "user_id", .type = "bigint"}},
                        .primary_key = {{.name = "posts_pkey", .columns = {"id"}}},
                        .unique = {{.name = "posts_title_key", .columns = {"title"}}},
                        .foreign_keys = {{.name = "posts_user_id_fkey",
                                          .columns = {"user_id"},
                                          .referenced_table = users,
                                          .referenced_columns = {"id"}}}},
                       {.name = users,
                        .columns = {{.name = "id", .type = "bigint", .not_null = true, .identity = true},
                                    {.name = "score", .type = "double precision", .default_value = "0.5"},
                                    {.name = "motto",
                                     .type = "character varying(80)",
                                     .default_value = "E'caf\\\\\xC3\xA9 \"noir\"\n\tnow/later'"}},
                        .primary_key = {{.name = "users_pkey", .columns = {"id"}}}},
                       {.name = {.schema = "app", .name = "votes"},
                        .columns = {{.name = "user_id", .type = "bigint", .not_null = true},
                                    {.name = "post_id", .type = "bigint", .not_null = true},
                                    {.name = "setting", .type = "text"}},
                        .primary_key = {{.name = "votes_pkey", .columns = {"user_id", "post_id"}}},
                        .unique = {{.name = "votes_setting_key", .columns = {"setting"}},
                                   {.name = "votes_post_id_setting_key", .columns = {"post_id", "setting"}}},
                        .foreign_keys = {{.name = "votes_user_id_fkey",
                                          .columns = {"user_id"},
                                          .referenced_table = users,
                                          .referenced_columns = {"id"}},
                                         {.name = "votes_setting_fkey",
                                          .columns = {"setting"},
                                          .referenced_table = {.name = "settings"},
                                          .referenced_columns = {"name"}}}}}}};
}

[[nodiscard]] auto snapshot_of(std::vector<table> tables) -> snapshot {
    return {.contents = {.tables = std::move(tables)}};
}

// A table called "notes" with one column and the default given.
[[nodiscard]] auto notes_with_default(std::string literal) -> snapshot {
    return snapshot_of({{.name = {.name = "notes"},
                         .columns = {{.name = "text", .type = "text", .default_value = std::move(literal)}}}});
}

// The error of writing the snapshot, or an empty text if there is none.
[[nodiscard]] auto write_error(const snapshot &source) -> std::string {
    const auto text = write_snapshot(source);
    if (text) {
        return {};
    }
    ut::expect(text.error().code == atlas::pg::errc::mapping_failure);
    return text.error().message;
}

[[nodiscard]] auto write_error(table source) -> std::string {
    return write_error(snapshot_of({std::move(source)}));
}

constexpr std::string_view file_name = "migrations/0002_votes/schema.json";

// The error of reading the text, without the file name that every error starts
// with, or an empty text if there is none.
[[nodiscard]] auto read_error(std::string_view text) -> std::string {
    const auto read = read_snapshot(text, file_name);
    if (read) {
        return {};
    }
    const std::string start = "snapshot \"" + std::string{file_name} + "\"";
    ut::expect(read.error().code == atlas::pg::errc::decoding_failure);
    ut::expect(read.error().message.starts_with(start)) << read.error().message;
    return read.error().message.substr(std::min(start.size(), read.error().message.size()));
}

[[nodiscard]] auto replaced(std::string text, std::string_view from, std::string_view to) -> std::string {
    using namespace ut;
    const auto at = text.find(from);
    expect((at != std::string::npos) >> fatal) << "the text does not have" << from;
    return text.replace(at, from.size(), to);
}

// The error of reading the golden file with one part replaced.
[[nodiscard]] auto error_with(std::string_view from, std::string_view to) -> std::string {
    return read_error(replaced(golden_file(), from, to));
}

// The error of reading a snapshot whose parent is written like this.
[[nodiscard]] auto error_with_parent(std::string_view json) -> std::string {
    return error_with(R"("0001_initial")", json);
}

} // namespace snapshot_fixture

ut::suite<"migrate/snapshot: write"> migrate_write_snapshot_suite = [] {
    using namespace ut;
    using namespace snapshot_fixture;

    "a snapshot has the bytes of the golden file"_test = [] {
        const auto expected = golden_file();
        expect((!expected.empty()) >> fatal) << "the golden file cannot be read";

        const auto text = write_snapshot(golden_snapshot());

        expect(text.has_value() >> fatal);
        expect(eq(*text, expected));
    };

    "the first migration has a null parent, and a schema without tables an empty list"_test = [] {
        const auto text = write_snapshot({});

        expect(text.has_value() >> fatal);
        expect(eq(*text, std::string{"{\n"
                                     "  \"format\": 1,\n"
                                     "  \"dialect\": \"postgresql\",\n"
                                     "  \"parent\": null,\n"
                                     "  \"tables\": []\n"
                                     "}\n"}));
    };

    "tables are sorted by the bytes of their schema and name"_test = [] {
        const auto text = write_snapshot(snapshot_of({{.name = {.schema = "b", .name = "a"}},
                                                      {.name = {.schema = "a", .name = "\xC3\xA9"}},
                                                      {.name = {.schema = "a", .name = "a_b"}},
                                                      {.name = {.schema = "a", .name = "ab"}},
                                                      {.name = {.schema = "a", .name = "Z"}},
                                                      {.name = {.name = "z"}}}));

        expect(text.has_value() >> fatal);
        std::vector<std::string> names;
        for (std::size_t at = 0; (at = text->find("\"name\": \"", at)) != std::string::npos;) {
            at += std::string_view{"\"name\": \""}.size();
            names.push_back(text->substr(at, text->find('"', at) - at));
        }
        expect(names == std::vector<std::string>{"z", "Z", "a_b", "ab", "\xC3\xA9", "a"});
    };

    "only what JSON requires is escaped"_test = [] {
        const auto text = write_snapshot(notes_with_default("\"\\/\b\f\n\r\t\x01\x1F\x7F\xC3\xA9\xF0\x9F\x90\x98"));

        expect(text.has_value() >> fatal);
        expect(text->contains("\"default\": \"\\\"\\\\/\\b\\f\\n\\r\\t\\u0001\\u001f\x7F\xC3\xA9\xF0\x9F\x90\x98\" }"))
            << *text;
    };

    "a described type is stored under the name PostgreSQL reports"_test = [] {
        const auto described = atlas::migrate::describe(
            atlas::make_storage(atlas::make_table<Reading>("readings", atlas::make_column("value", &Reading::value))));
        expect(described.has_value() >> fatal);

        const auto text = write_snapshot({.contents = *described});

        expect(text.has_value() >> fatal);
        expect(text->contains(R"({ "name": "value", "type": "double precision", "not_null": true })")) << *text;
    };

    "a constraint without a name is refused"_test = [] {
        const std::vector<column> columns{{.name = "id", .type = "bigint"}};
        const table_name name{.schema = "app", .name = "notes"};

        expect(eq(write_error({.name = name, .columns = columns, .primary_key = {{.columns = {"id"}}}}),
                  std::string{R"(table "app.notes": the name of its primary key is empty)"}));
        expect(eq(write_error({.name = name, .columns = columns, .unique = {{.columns = {"id"}}}}),
                  std::string{R"(table "app.notes": the name of its unique constraint on ("id") is empty)"}));
        expect(eq(write_error(
                      {.name = name,
                       .columns = columns,
                       .foreign_keys = {{.columns = {"id"}, .referenced_table = name, .referenced_columns = {"id"}}}}),
                  std::string{R"(table "app.notes": the name of its foreign key on ("id") is empty)"}));
    };

    "a described mapping is refused until its constraints have names"_test = [] {
        const auto described = atlas::migrate::describe(atlas::make_storage(
            atlas::make_table<Reading>("readings", atlas::make_column("id", &Reading::id, atlas::primary_key()))));
        expect(described.has_value() >> fatal);

        expect(eq(write_error({.contents = *described}),
                  std::string{R"(table "readings": the name of its primary key is empty)"}));
    };

    "a name or text that describe() refuses is refused"_test = [] {
        expect(eq(write_error({.name = {.name = "a\nb"}}),
                  std::string{R"(table "a\x0Ab": its name contains a control character)"}));
        expect(eq(write_error(notes_with_default("caf\xE9")),
                  std::string{R"(column "text" of table "notes": its default is not valid UTF-8)"}));
        expect(eq(write_error(
                      {.name = {.name = "notes"}, .primary_key = {{.name = std::string(64, 'n'), .columns = {"id"}}}}),
                  std::string{R"(table "notes": the name of its primary key is longer than 63 bytes)"}));
        expect(eq(
            write_error({.name = {.name = "notes"}, .primary_key = {{.name = "notes_pkey", .columns = {"caf\xE9"}}}}),
            std::string{R"(table "notes": the name of a column of its primary key is not valid UTF-8)"}));
        expect(eq(
            write_error({.name = {.name = "notes"},
                         .foreign_keys = {{.name = "notes_fkey",
                                           .columns = {"id"},
                                           .referenced_table = {.name = ""},
                                           .referenced_columns = {"id"}}}}),
            std::string{R"(table "notes": the name of the table that its foreign key on ("id") references is empty)"}));
    };

    "a reference to a name that describe() refuses is refused"_test = [] {
        const auto error_with_reference = [](table_name referenced, std::string column) {
            return write_error({.name = {.name = "notes"},
                                .foreign_keys = {{.name = "notes_fkey",
                                                  .columns = {"id"},
                                                  .referenced_table = std::move(referenced),
                                                  .referenced_columns = {std::move(column)}}}});
        };

        expect(eq(error_with_reference({.schema = "", .name = "users"}, "id"),
                  std::string{R"(table "notes": the name of the schema that its foreign key on ("id") references )"
                              "is empty"}));
        expect(eq(error_with_reference({.name = "users"}, "a\tb"),
                  std::string{R"(table "notes": the name of a column of the table that its foreign key on ("id") )"
                              "references contains a control character"}));
    };

    "a constraint without columns is refused"_test = [] {
        expect(eq(write_error({.name = {.name = "notes"}, .primary_key = {{.name = "notes_pkey"}}}),
                  std::string{R"(table "notes": its primary key has no columns)"}));
        expect(eq(
            write_error(
                {.name = {.name = "notes"},
                 .foreign_keys = {{.name = "notes_fkey", .columns = {"id"}, .referenced_table = {.name = "notes"}}}}),
            std::string{R"(table "notes": its foreign key on ("id") references no columns)"}));
    };

    "two tables or two columns with one name are refused"_test = [] {
        const table notes{.name = {.schema = "app", .name = "notes"}};

        expect(eq(write_error(snapshot_of({notes, notes})), std::string{R"(table "app.notes": it appears twice)"}));
        expect(eq(write_error({.name = {.name = "notes"},
                               .columns = {{.name = "id", .type = "bigint"}, {.name = "id", .type = "text"}}}),
                  std::string{R"(column "id" of table "notes": it appears twice)"}));
        // Two tables, although both are spelled a.b.c.
        expect(eq(write_error(snapshot_of(
                      {{.name = {.schema = "a", .name = "b.c"}}, {.name = {.schema = "a.b", .name = "c"}}})),
                  std::string{}));
    };

    "a parent that cannot be a folder is refused"_test = [] {
        expect(eq(write_error({.parent = "", .contents = {}}), std::string{"the name of the parent is empty"}));
        expect(eq(write_error({.parent = "caf\xE9", .contents = {}}),
                  std::string{"the name of the parent is not valid UTF-8"}));
    };
};

ut::suite<"migrate/snapshot: read"> migrate_read_snapshot_suite = [] {
    using namespace ut;
    using namespace snapshot_fixture;

    "a snapshot that is written and read is the same"_test = [] {
        const auto read = read_snapshot(golden_file(), file_name);

        expect(read.has_value() >> fatal);
        expect(*read == golden_snapshot());
    };

    "a snapshot that is written, read and written again has the same bytes"_test = [] {
        auto source = golden_snapshot();
        std::ranges::reverse(source.contents.tables);
        const auto first = write_snapshot(source);
        expect(first.has_value() >> fatal);

        const auto read = read_snapshot(*first, file_name);
        expect(read.has_value() >> fatal);
        const auto second = write_snapshot(*read);

        expect(second.has_value() >> fatal);
        expect(eq(*second, *first));
    };

    "every character survives"_test = [] {
        std::string text;
        for (char character = 1; character < 0x7F; ++character) {
            text.push_back(character);
        }
        const auto source = notes_with_default(text + "\x7F\xC2\x85\xC3\xA9\xE2\x82\xAC\xF0\x9F\x90\x98");
        const auto written = write_snapshot(source);
        expect(written.has_value() >> fatal);

        const auto read = read_snapshot(*written, file_name);

        expect(read.has_value() >> fatal);
        expect(*read == source);
    };

    "the first migration has no parent"_test = [] {
        const auto read = read_snapshot(replaced(golden_file(), R"("0001_initial")", "null"), file_name);

        expect(read.has_value() >> fatal);
        expect(!read->parent.has_value());
    };

    "spacing and the order of fields do not matter"_test = [] {
        const snapshot expected{.contents = {.tables = {{.name = {.name = "notes"},
                                                         .columns = {{.name = "id", .type = "bigint", .not_null = true},
                                                                     {.name = "text", .type = "text"}},
                                                         .primary_key = {{.name = "notes_pkey", .columns = {"id"}}}}}}};

        const auto read =
            read_snapshot("{\"tables\":[{\"foreign_keys\":[],\"unique\":[ ],\r\n\t"
                          "\"primary_key\":{\"columns\":[\"id\"],\"name\":\"notes_pkey\"},"
                          "\"columns\":[{\"type\":\"bigint\",\"name\":\"id\",\"not_null\":true},"
                          "{\"name\":\"text\",\"not_null\":false,\"type\":\"text\"}],\"name\":\"notes\"}],"
                          "\"parent\":null,\"dialect\":\"postgresql\",\"format\":1}",
                          file_name);

        expect(read.has_value() >> fatal);
        expect(*read == expected);
    };

    "Windows line endings do not matter"_test = [] {
        std::string text;
        for (const char character : golden_file()) {
            text += character == '\n' ? std::string{"\r\n"} : std::string{character};
        }

        const auto read = read_snapshot(text, file_name);

        expect(read.has_value() >> fatal);
        expect(*read == golden_snapshot());
    };

    "every escape of JSON is read"_test = [] {
        const auto read = read_snapshot(
            replaced(golden_file(), "'untitled'", R"(\"\\\/\b\f\n\r\t\u0041\u00E9\u20ac\ud83d\uDC18)"), file_name);

        expect(read.has_value() >> fatal);
        expect(read->contents.tables.at(1).columns.at(1).default_value ==
               "\"\\/\b\f\n\r\tA\xC3\xA9\xE2\x82\xAC\xF0\x9F\x90\x98");
    };

    "an unknown format is refused"_test = [] {
        expect(eq(error_with(R"("format": 1)", R"("format": 2)"),
                  std::string{", line 2: unknown format 2; this version of Atlas reads format 1"}));
        expect(eq(error_with(R"("format": 1)", R"("format": 1.0)"),
                  std::string{", line 2: unknown format 1.0; this version of Atlas reads format 1"}));
        expect(eq(error_with(R"("format": 1)", R"("format": 99999999999999999999)"),
                  std::string{", line 2: unknown format 99999999999999999999; this version of Atlas reads format 1"}));
    };

    "a newer format is reported before the fields that it adds"_test = [] {
        expect(eq(error_with(R"("format": 1,)", R"("comment": "new", "format": 2,)"),
                  std::string{", line 2: unknown format 2; this version of Atlas reads format 1"}));
    };

    "an unknown dialect is refused"_test = [] {
        expect(eq(error_with(R"("dialect": "postgresql")", R"("dialect": "PostgreSQL")"),
                  std::string{R"(, line 3: unknown dialect "PostgreSQL")"}));
        expect(eq(error_with(R"("dialect": "postgresql")", R"("dialect": "mariadb")"),
                  std::string{R"(, line 3: unknown dialect "mariadb")"}));
    };

    "a snapshot for another database is refused, whatever its format"_test = [] {
        expect(eq(error_with(R"("dialect": "postgresql")", R"("dialect": "mysql")"),
                  std::string{R"(, line 3: it is for "mysql", but this program is for "postgresql")"}));
        expect(eq(read_error(R"({ "format": 7, "dialect": "sqlite", "strict": true })"),
                  std::string{R"(, line 1: it is for "sqlite", but this program is for "postgresql")"}));
    };

    "an unknown field is refused wherever it is"_test = [] {
        expect(eq(error_with(R"("parent": )", R"("Parent": null, "parent": )"),
                  std::string{R"(, line 4: unknown field "Parent")"}));
        expect(eq(error_with(R"("name": "settings")", R"("name": "settings", "indexes": [])"),
                  std::string{R"(, line 7: unknown field "indexes")"}));
        expect(eq(error_with(R"("type": "bigint",)", R"("type": "bigint", "collation": "C",)"),
                  std::string{R"(, line 14: unknown field "collation")"}));
        expect(eq(error_with(R"("name": "posts_pkey",)", R"("name": "posts_pkey", "include": [],)"),
                  std::string{R"(, line 18: unknown field "include")"}));
        expect(eq(error_with(R"("name": "posts_title_key",)", R"("name": "posts_title_key", "a\nb": 1,)"),
                  std::string{R"(, line 20: unknown field "a\x0Ab")"}));
        expect(eq(error_with(R"("name": "posts_user_id_fkey",)", R"("name": "posts_user_id_fkey", "on_delete": "",)"),
                  std::string{R"(, line 24: unknown field "on_delete")"}));
        expect(eq(error_with(R"("table": "users",)", R"("table": "users", "match": "full",)"),
                  std::string{R"(, line 26: unknown field "match")"}));
    };

    "a repeated field is refused"_test = [] {
        expect(eq(error_with(R"("format": 1,)", R"("format": 1, "format": 1,)"),
                  std::string{R"(, line 2: field "format" appears twice)"}));
        expect(eq(error_with(R"("type": "bigint",)", R"("type": "bigint", "t\u0079pe": "text",)"),
                  std::string{R"(, line 14: field "type" appears twice)"}));
    };

    "a missing field is refused"_test = [] {
        expect(eq(read_error("{}"), std::string{R"(, line 1: field "dialect" is missing)"}));
        expect(eq(error_with(R"("format": 1,)", ""), std::string{R"(, line 1: field "format" is missing)"}));
        expect(
            eq(error_with(R"("parent": "0001_initial",)", ""), std::string{R"(, line 1: field "parent" is missing)"}));
        expect(eq(read_error(R"({ "format": 1, "dialect": "postgresql", "parent": null })"),
                  std::string{R"(, line 1: field "tables" is missing)"}));
        expect(eq(error_with(R"("name": "settings",)", ""), std::string{R"(, line 6: field "name" is missing)"}));
        expect(eq(error_with("\"name\": \"settings\",\n      \"columns\": []", R"("name": "settings")"),
                  std::string{R"(, line 6: field "columns" is missing)"}));
        expect(eq(error_with(R"("name": "id", )", ""), std::string{R"(, line 14: field "name" is missing)"}));
        expect(eq(error_with(R"("type": "bigint", )", ""), std::string{R"(, line 14: field "type" is missing)"}));
        expect(eq(error_with(R"("name": "posts_pkey", )", ""), std::string{R"(, line 18: field "name" is missing)"}));
        expect(eq(error_with(R"("name": "posts_title_key", "columns": ["title"])", R"("name": "posts_title_key")"),
                  std::string{R"(, line 20: field "columns" is missing)"}));
        expect(eq(error_with(R"("name": "posts_user_id_fkey",)", ""),
                  std::string{R"(, line 23: field "name" is missing)"}));
        expect(eq(error_with(R"("table": "users", )", ""), std::string{R"(, line 26: field "table" is missing)"}));
    };

    "a value of the wrong type is refused"_test = [] {
        expect(eq(read_error("[]"), std::string{", line 1: the snapshot must be an object, not a list"}));
        expect(eq(error_with(R"("format": 1)", R"("format": "1")"),
                  std::string{R"(, line 2: field "format" must be a number, not "1")"}));
        expect(eq(error_with(R"("dialect": "postgresql")", R"("dialect": null)"),
                  std::string{R"(, line 3: field "dialect" must be a string, not null)"}));
        expect(eq(error_with_parent("1"), std::string{R"(, line 4: field "parent" must be a string or null, not 1)"}));
        expect(eq(error_with(R"("columns": [])", R"("columns": {})"),
                  std::string{R"(, line 8: field "columns" must be a list, not an object)"}));
        expect(eq(error_with(R"("columns": [])", R"("columns": [true])"),
                  std::string{", line 8: an item of the list must be an object, not true"}));
        expect(eq(error_with(R"("schema": "app")", R"("schema": null)"),
                  std::string{R"(, line 11: field "schema" must be a string, not null)"}));
        expect(eq(error_with(R"("not_null": true)", R"("not_null": "yes")"),
                  std::string{R"(, line 14: field "not_null" must be true or false, not "yes")"}));
        expect(eq(error_with(R"("identity": "by default")", R"("identity": "always")"),
                  std::string{R"(, line 14: field "identity" must be "by default", not "always")"}));
        expect(eq(error_with(R"("identity": "by default")", R"("identity": true)"),
                  std::string{R"(, line 14: field "identity" must be a string, not true)"}));
        expect(eq(error_with(R"("default": "'untitled'")", R"("default": 5)"),
                  std::string{R"(, line 15: field "default" must be a string, not 5)"}));
        expect(eq(error_with(R"("columns": ["id"])", R"("columns": [["id"]])"),
                  std::string{", line 18: an item of the list must be a string, not a list"}));
        expect(eq(error_with(R"({ "name": "posts_pkey", "columns": ["id"] })", "null"),
                  std::string{R"(, line 18: field "primary_key" must be an object, not null)"}));
        expect(eq(error_with(R"({ "schema": "app", "table": "users", "columns": ["id"] })", R"("users")"),
                  std::string{R"(, line 26: field "references" must be an object, not "users")"}));
    };

    "what cannot be written cannot be read"_test = [] {
        expect(eq(error_with("posts_pkey", ""),
                  std::string{R"(: table "app.posts": the name of its primary key is empty)"}));
        expect(eq(error_with(R"("columns": ["title"])", R"("columns": [])"),
                  std::string{R"(: table "app.posts": its unique constraint on () has no columns)"}));
        expect(eq(error_with(R"("name": "votes")", R"("name": "posts")"),
                  std::string{R"(: table "app.posts": it appears twice)"}));
        expect(eq(error_with("'untitled'", R"(\u0000)"),
                  std::string{R"(: column "title" of table "app.posts": its default contains a NUL byte)"}));
        expect(eq(error_with_parent(R"("")"), std::string{": the name of the parent is empty"}));
    };

    "text that is not JSON is refused"_test = [] {
        expect(eq(read_error(""), std::string{", line 1: expected a value"}));
        expect(eq(read_error("\n\n"), std::string{", line 3: expected a value"}));
        expect(eq(read_error("{} {}"), std::string{", line 1: expected the end of the file"}));
        expect(eq(read_error("{,}"), std::string{", line 1: expected a field name"}));
        expect(eq(read_error("{\"a\"}"), std::string{", line 1: expected ':'"}));
        expect(eq(read_error("{\"a\":1,}"), std::string{", line 1: expected a field name"}));
        expect(eq(read_error("{\"a\":1\n\"b\":1}"), std::string{", line 2: expected ',' or '}'"}));
        expect(eq(read_error("[1 2]"), std::string{", line 1: expected ',' or ']'"}));
        expect(eq(read_error("[1,]"), std::string{", line 1: expected a value"}));
        expect(eq(read_error("// comment"), std::string{", line 1: expected a value"}));
        for (const std::string_view word : {"nul", "True", "truely", "NaN", "'a'", "\xEF\xBB\xBF{}"}) {
            expect(eq(error_with_parent(word), std::string{", line 4: expected a value"}));
        }
        for (const std::string_view number : {"01", "+1", ".5", "1.", "-", "1e", "1e+", "0x1", "--1", "1a"}) {
            expect(error_with_parent(number).starts_with(", line 4: expected ")) << number;
        }
        for (const std::string_view number : {"0", "-0", "10", "-1.50", "1e5", "1E-05", "0.0e+1"}) {
            expect(eq(error_with_parent(number),
                      ", line 4: field \"parent\" must be a string or null, not " + std::string{number}));
        }
    };

    "a malformed string is refused"_test = [] {
        expect(eq(read_error("\"abc"), std::string{", line 1: a string has no closing quote"}));
        expect(eq(read_error("\"abc\\"), std::string{", line 1: a string has no closing quote"}));
        expect(
            eq(error_with_parent("\"a\nb\""), std::string{", line 4: a control character in a string is not escaped"}));
        expect(eq(error_with_parent("\"a\x01\""),
                  std::string{", line 4: a control character in a string is not escaped"}));
        expect(eq(error_with_parent(R"("\q")"), std::string{R"(, line 4: unknown escape "\q")"}));
        expect(eq(error_with_parent("\"caf\xE9\""), std::string{", line 4: a string is not valid UTF-8"}));
        for (const std::string_view escape : {R"("\u12")", R"("\u12G4")", R"("\u+123")", R"("\u")"}) {
            expect(
                eq(error_with_parent(escape), std::string{R"(, line 4: expected four hexadecimal digits after \u)"}));
        }
        for (const std::string_view escape : {R"("\ud83d")", R"("\udc18")", R"("\ud83dx")", R"("\ud83d\n")",
                                              R"("\ud83d\u0041")", R"("\udc18\ud83d")"}) {
            expect(eq(error_with_parent(escape), std::string{", line 4: a string has half of a surrogate pair"}));
        }
    };

    "deep nesting is refused"_test = [] {
        expect(eq(read_error(std::string(1'000'000, '[')), std::string{", line 1: too many levels of nesting"}));
    };

    "a file that is cut short is refused"_test = [] {
        const auto text = golden_file();
        const auto end = text.rfind('}');
        for (std::size_t size = 0; size <= end; ++size) {
            expect(!read_snapshot(std::string_view{text}.substr(0, size), file_name).has_value()) << size;
        }
    };

    "the file name is safe to print"_test = [] {
        const auto read = read_snapshot("", "a\nb");

        expect((!read.has_value()) >> fatal);
        expect(eq(read.error().message, std::string{R"(snapshot "a\x0Ab", line 1: expected a value)"}));
    };
};
