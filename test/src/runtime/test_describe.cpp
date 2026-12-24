// Creates the described tables on a server and compares describe() with what the
// catalog of PostgreSQL reports for them.
#include <boost/ut.hpp>

#include "../../async/async_test_support.hpp"
#include "../migrate/spelled_type.hpp"
#include "atlas/atlas.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>

#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace ut = boost::ut;
namespace asio = boost::asio;
using namespace std::chrono_literals;

namespace describe_server_fixture {

struct Book;

struct Author {
    std::int64_t id{};
    std::string email{};
    std::optional<std::int32_t> best_book_id{};
};

struct Book {
    std::int32_t id{};
    std::int64_t author_id{};
    std::optional<std::string> title{};
    std::vector<std::uint8_t> cover{};
    atlas::pg_uuid code{};
    double price{};
    float weight{};
    std::int16_t pages{};
    bool printed{};
    std::chrono::system_clock::time_point added{};
};

constexpr auto atlas_mapping(Author *) {
    using namespace atlas;
    return make_table<Author>(
        "atlas_describe.authors", make_column("id", &Author::id, primary_key(), unique(), generated()),
        make_column("email", &Author::email, unique()),
        make_column("best_book_id", &Author::best_book_id, unique(), references<Book>(&Book::id)));
}

constexpr auto atlas_mapping(Book *) {
    using namespace atlas;
    return make_table<Book>(
        "atlas_describe.books", make_column("id", &Book::id, primary_key()),
        make_column("author_id", &Book::author_id, references<Author>(&Author::id)),
        make_column("title", &Book::title, not_null()), make_column("cover", &Book::cover),
        make_column("code", &Book::code), make_column("price", &Book::price), make_column("weight", &Book::weight),
        make_column("pages", &Book::pages, generated(), default_value(12)),
        make_column("printed", &Book::printed, default_value(true)), make_column("added", &Book::added));
}

using row = std::vector<std::string>;

[[nodiscard]] auto run_sql(atlas::pool &pool, std::string sql) -> asio::awaitable<std::vector<row>> {
    using namespace ut;
    constexpr std::span<const char *const> no_parameters{};
    auto result = co_await pool.execute(sql, no_parameters);
    expect(result.has_value() >> fatal) << sql << (result ? "" : result.error().message);
    std::vector<row> rows(result->rows());
    for (std::size_t index = 0; index < rows.size(); ++index) {
        for (std::size_t column = 0; column < result->columns(); ++column) {
            const auto cell = result->get(index, column);
            rows[index].emplace_back(cell && *cell ? **cell : "NULL");
        }
    }
    co_return rows;
}

// One row per column: table, name, type, NOT NULL, identity, default.
constexpr std::string_view columns_query = R"(
SELECT c.relname, a.attname, format_type(a.atttypid, a.atttypmod), a.attnotnull::text,
       (a.attidentity = 'd')::text, pg_get_expr(d.adbin, d.adrelid)
FROM pg_attribute a
JOIN pg_class c ON c.oid = a.attrelid
LEFT JOIN pg_attrdef d ON d.adrelid = a.attrelid AND d.adnum = a.attnum
WHERE c.relnamespace = 'atlas_describe'::regnamespace AND c.relkind = 'r' AND a.attnum > 0
ORDER BY c.relname, a.attnum)";

// One row per constraint: table, kind, column, referenced table and column.
constexpr std::string_view constraints_query = R"(
SELECT c.relname, k.contype, a.attname, coalesce(r.relname, ''), coalesce(f.attname, '')
FROM pg_constraint k
JOIN pg_class c ON c.oid = k.conrelid
JOIN pg_attribute a ON a.attrelid = k.conrelid AND a.attnum = k.conkey[1]
LEFT JOIN pg_class r ON r.oid = k.confrelid
LEFT JOIN pg_attribute f ON f.attrelid = k.confrelid AND f.attnum = k.confkey[1]
WHERE k.connamespace = 'atlas_describe'::regnamespace AND k.contype IN ('p', 'u', 'f')
ORDER BY c.relname, k.contype, a.attnum)";

[[nodiscard]] auto text_of(bool value) -> std::string {
    return value ? "true" : "false";
}

} // namespace describe_server_fixture

ut::suite<"runtime/describe/integration"> runtime_describe_integration_suite = [] {
    using namespace ut;
    using namespace describe_server_fixture;

    const auto connection = atlas_test::conninfo();
    if (!connection) {
        skip / "requires a live server via ATLAS_TEST_CONNINFO"_test = [] {};
        return;
    }

    "a described schema matches the tables PostgreSQL created"_test = [&connection] {
        asio::io_context context;
        atlas::pool pool{context.get_executor(), atlas::pool_config{.url = *connection, .max_size = 1, .timeout = 5s}};

        expect(atlas_test::run_on(context, [&]() -> asio::awaitable<bool> {
            const auto storage = atlas::make_schema<Author, Book>();
            const auto described = atlas::migrate::describe(storage);
            expect(described.has_value() >> fatal);

            co_await run_sql(pool, "DROP SCHEMA IF EXISTS atlas_describe CASCADE");
            co_await run_sql(pool, "CREATE SCHEMA atlas_describe");
            for (const auto &statement : atlas::create_schema_sql(storage)) {
                co_await run_sql(pool, statement);
            }
            const auto columns = co_await run_sql(pool, std::string{columns_query});
            const auto constraints = co_await run_sql(pool, std::string{constraints_query});
            co_await run_sql(pool, "DROP SCHEMA atlas_describe CASCADE");

            // The catalog queries sort by table, then by column or constraint kind.
            std::vector<row> described_columns;
            std::vector<row> described_constraints;
            for (const auto &table : described->tables) {
                for (const auto &column : table.columns) {
                    described_columns.push_back({table.name.name, column.name, column.type, text_of(column.not_null),
                                                 text_of(column.identity), column.default_value.value_or("NULL")});
                }
                for (const auto &key : table.foreign_keys) {
                    described_constraints.push_back({table.name.name, "f", key.columns.at(0), key.referenced_table.name,
                                                     key.referenced_columns.at(0)});
                }
                if (table.primary_key) {
                    described_constraints.push_back({table.name.name, "p", table.primary_key->columns.at(0), "", ""});
                }
                for (const auto &key : table.unique) {
                    described_constraints.push_back({table.name.name, "u", key.columns.at(0), "", ""});
                }
            }

            expect((columns.size() == described_columns.size()) >> fatal);
            for (std::size_t index = 0; index < columns.size(); ++index) {
                for (std::size_t field = 0; field < columns[index].size(); ++field) {
                    // PostgreSQL writes the default TRUE as true.
                    const bool is_true = described_columns[index][field] == "TRUE";
                    expect(eq(columns[index][field], is_true ? std::string{"true"} : described_columns[index][field]))
                        << columns[index][0] << columns[index][1];
                }
            }
            expect(constraints == described_constraints);
            co_return true;
        }()));
    };

    "every spelling is stored under the name PostgreSQL reports"_test = [&connection] {
        asio::io_context context;
        atlas::pool pool{context.get_executor(), atlas::pool_config{.url = *connection, .max_size = 1, .timeout = 5s}};

        const auto check = [&]<migrate_test::spelling Spelling>() -> asio::awaitable<void> {
            constexpr std::string_view table = "pg_temp.atlas_describe_spelled";
            const auto storage = migrate_test::spelled_storage<Spelling>(table);
            co_await run_sql(pool, atlas::create_schema_sql(storage).at(0));
            const auto reported =
                co_await run_sql(pool, "SELECT format_type(atttypid, atttypmod) FROM pg_attribute WHERE attrelid = '" +
                                           std::string{table} + "'::regclass AND attname = 'value'");
            co_await run_sql(pool, "DROP TABLE " + std::string{table});
            expect((reported.size() == 1_ul) >> fatal);
            expect(eq(migrate_test::described_type<Spelling>(), reported.at(0).at(0))) << Spelling.view();
        };

        const auto check_all = [&]<migrate_test::spelling... Spellings>() -> asio::awaitable<bool> {
            (co_await check.template operator()<Spellings>(), ...);
            co_return true;
        };

        // Every spelling in SPEC-0010, rule 8, then arrays and spaces.
        expect(atlas_test::run_on(
            context,
            check_all.
            operator()<"INT2", "SMALLINT", "INT", "INT4", "INTEGER", "INT8", "BIGINT", "FLOAT4", "REAL", "FLOAT8",
                       "FLOAT", "DOUBLE PRECISION", "BOOL", "BOOLEAN", "TIMESTAMPTZ", "TIMESTAMPTZ(3)", "TIMESTAMP",
                       "TIMESTAMP(3)", "VARCHAR", "VARCHAR(80)", "CHAR", "CHAR(3)", "DECIMAL", "DECIMAL(10)",
                       "DECIMAL(10,2)", "NUMERIC", "NUMERIC(10)", "NUMERIC(10,2)", "NUMERIC(2,-3)", "TEXT", "BYTEA",
                       "UUID", "DATE", "JSON", "JSONB", "INT[]", "CHAR[]", "VARCHAR(80)[]", "DECIMAL(10)[]",
                       "TIMESTAMPTZ(3)[]", "TEXT []", "VARCHAR ( 80 )", "DECIMAL(10, 2)", "double   precision">()));
    };
};
