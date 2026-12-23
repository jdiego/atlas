#include <boost/ut.hpp>

#include "../../async/async_test_support.hpp"
#include "atlas/atlas.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace ut = boost::ut;
namespace asio = boost::asio;
using namespace std::chrono_literals;

namespace joins_fixture {

// The tables share their first letter, so every join here needs its own aliases.

struct Author {
    std::int64_t id{};
    std::string name{};
    std::optional<std::int64_t> mentor_id{};

    auto operator==(const Author &) const -> bool = default;
};

constexpr auto atlas_mapping(Author *) {
    return atlas::make_table<Author>(
        "atlas_phase3_authors", atlas::make_column("id", &Author::id, atlas::primary_key()),
        atlas::make_column("name", &Author::name), atlas::make_column("mentor_id", &Author::mentor_id));
}

struct Article {
    std::int64_t id{};
    std::int64_t author_id{};
    std::string title{};
    std::optional<std::string> summary{};
    double weight{};

    auto operator==(const Article &) const -> bool = default;
};

constexpr auto atlas_mapping(Article *) {
    return atlas::make_table<Article>(
        "atlas_phase3_articles", atlas::make_column("id", &Article::id, atlas::primary_key()),
        atlas::make_column("author_id", &Article::author_id), atlas::make_column("title", &Article::title),
        atlas::make_column("summary", &Article::summary), atlas::make_column("weight", &Article::weight));
}

// No primary key: its row is missing when every column is NULL.
struct Award {
    std::optional<std::string> name{};
    std::optional<std::int32_t> year{};

    auto operator==(const Award &) const -> bool = default;
};

constexpr auto atlas_mapping(Award *) {
    return atlas::make_table<Award>("atlas_phase3_awards", atlas::make_column("name", &Award::name),
                                    atlas::make_column("year", &Award::year));
}

// Reads the text column of the articles as an integer.
struct NumberedArticle {
    std::int64_t id{};
    std::int64_t author_id{};
    std::int32_t title{};
};

constexpr auto atlas_mapping(NumberedArticle *) {
    return atlas::make_table<NumberedArticle>("atlas_phase3_articles",
                                              atlas::make_column("id", &NumberedArticle::id, atlas::primary_key()),
                                              atlas::make_column("author_id", &NumberedArticle::author_id),
                                              atlas::make_column("title", &NumberedArticle::title));
}

struct as_mentor {
    static constexpr std::string_view alias = "mentor";
};
using Mentor = atlas::table_instance<Author, as_mentor>;

[[nodiscard]] constexpr auto by_author() {
    return atlas::col(&Article::author_id) == atlas::col(&Author::id);
}

// Stands in for a session: keeps the command each terminal asks it to run.
struct recording_owner {
    std::string sql;
    atlas::sql_parameters parameters;
    std::optional<atlas::detail::statement_reuse> reuse;

    template <typename First, typename... Rest>
    auto select() {
        return atlas::detail::start_entity_select<First, Rest...>(*this);
    }

    template <typename... Expressions>
        requires(sizeof...(Expressions) > 0)
    auto select(Expressions &&...expressions) {
        return atlas::detail::start_select(*this, std::forward<Expressions>(expressions)...);
    }

    auto run(std::expected<atlas::sql_command, atlas::pg::error> command, atlas::detail::statement_reuse requested)
        -> atlas::pg_awaitable<atlas::pg::result> {
        sql = command ? command->sql : command.error().message;
        parameters = command ? command->parameters : atlas::sql_parameters{};
        reuse = requested;
        return never_awaited();
    }

private:
    static auto never_awaited() -> atlas::pg_awaitable<atlas::pg::result> {
        co_return std::unexpected(atlas::pg::error{"not awaited", atlas::pg::errc::invalid_state});
    }
};

template <typename Query, typename Row>
consteval void check_rows() {
    using std::is_same_v;
    static_assert(is_same_v<decltype(std::declval<Query>().all()), atlas::pg_awaitable<std::vector<Row>>>);
    static_assert(is_same_v<decltype(std::declval<Query>().first()), atlas::pg_awaitable<std::optional<Row>>>);
    static_assert(is_same_v<decltype(std::declval<Query>().one()), atlas::pg_awaitable<Row>>);
}

template <typename Handle>
consteval void check_terminals() {
    using std::declval;
    using titles = decltype(declval<Handle &>()
                                .select(&Article::title, &Author::name)
                                .template from<Article>()
                                .template inner_join<Author>(by_author()));
    check_rows<titles, std::tuple<std::string, std::string>>();

    using entities =
        decltype(declval<Handle &>().template select<Author, Article>().template left_join<Article>(by_author()));
    check_rows<entities, std::tuple<Author, std::optional<Article>>>();

    using mentors = decltype(declval<Handle &>().template select<Author, Mentor>().template inner_join<Mentor>(
        atlas::col<Mentor>(&Author::id) == atlas::col(&Author::mentor_id)));
    check_rows<mentors, std::tuple<Author, Author>>();

    using missing = decltype(declval<Handle &>()
                                 .select(atlas::all<Article>())
                                 .template from<Author>()
                                 .template left_join<Article>(by_author()));
    check_rows<missing, std::optional<Article>>();
}

// Runs SQL that returns nothing the test looks at.
[[nodiscard]] auto run_sql(atlas::pool &pool, std::string sql) -> asio::awaitable<bool> {
    auto result = co_await pool.execute(sql, std::span<const char *const>{});
    co_return result.has_value();
}

const Author ana{1, "Ana", std::nullopt};
const Author bia{2, "Bia", 1};
const Author caio{3, "Caio", 1};
const Article first_article{10, 1, "One", "short", 0.5};
const Article second_article{11, 1, "Two", std::nullopt, 0.1};
const Article third_article{12, 2, "Three", std::nullopt, 2.5};

// Recreates the tables and runs `body(session, pool)`. Ana wrote two articles,
// Bia one and Caio none; Ana mentors the others.
template <typename Body>
[[nodiscard]] auto run_seeded(const std::string &connection, Body body, std::size_t pool_size = 2) -> bool {
    asio::io_context context;
    atlas::pool_config configuration;
    configuration.url = connection;
    configuration.max_size = pool_size;
    configuration.timeout = 5s;
    atlas::pool pool{context.get_executor(), configuration};
    atlas::database database{pool};
    atlas::session session{database};

    return atlas_test::run_on(context, [&]() -> asio::awaitable<bool> {
        for (std::string sql : {std::string{"DROP TABLE IF EXISTS atlas_phase3_authors"},
                                std::string{"DROP TABLE IF EXISTS atlas_phase3_articles"},
                                std::string{"DROP TABLE IF EXISTS atlas_phase3_awards"},
                                atlas::create_table_sql(atlas::mapping_of<Author>()),
                                atlas::create_table_sql(atlas::mapping_of<Article>()),
                                atlas::create_table_sql(atlas::mapping_of<Award>()),
                                std::string{"INSERT INTO atlas_phase3_awards VALUES ('Ana', 2020), (NULL, NULL)"}}) {
            if (!(co_await run_sql(pool, std::move(sql)))) {
                co_return false;
            }
        }
        for (const auto &author : {ana, bia, caio}) {
            if (!(co_await session.insert(author))) {
                co_return false;
            }
        }
        for (const auto &article : {first_article, second_article, third_article}) {
            if (!(co_await session.insert(article))) {
                co_return false;
            }
        }
        co_await body(session, pool);
        co_return true;
    }());
}

// Runs `check(handle)` on the session, then on a transaction.
template <typename Check>
[[nodiscard]] auto run_on_both_handles(const std::string &connection, Check check) -> bool {
    return run_seeded(connection, [check](atlas::session &db, atlas::pool &) -> asio::awaitable<void> {
        using namespace ut;
        co_await check(db);
        auto transaction = co_await db.transaction();
        ut::expect(transaction.has_value() >> fatal);
        co_await check(*transaction);
        auto committed = co_await transaction->commit();
        ut::expect(committed.has_value());
    });
}

} // namespace joins_fixture

ut::suite<"runtime/joins"> runtime_joins_suite = [] {
    using namespace ut;
    using namespace joins_fixture;
    using atlas::col;
    using atlas::detail::statement_reuse;

    "terminals return the joined shape"_test = [] {
        check_terminals<atlas::session>();
        check_terminals<atlas::session_transaction>();
        expect(true);
    };

    "joins render on a session as in the builder"_test = [] {
        recording_owner owner;

        (void)owner.select(&Article::title, &Author::name)
            .from<Article>()
            .where(col(&Author::name) != "Bia")
            .inner_join<Author>(by_author() && col(&Author::id) > 0)
            .order_by(col(&Article::id).desc())
            .order_by(&Author::name)
            .limit(5)
            .all();
        expect(owner.sql == R"(SELECT a."title", a2."name" FROM "atlas_phase3_articles" a )"
                            R"(INNER JOIN "atlas_phase3_authors" a2 ON (a."author_id" = a2."id" AND a2."id" > $1) )"
                            R"(WHERE a2."name" != $2 ORDER BY a."id" DESC, a2."name" ASC LIMIT $3)")
            << owner.sql;
        expect(owner.parameters == atlas::sql_parameters{"0", "Bia", "5"});
    };

    "from replaces the entity the columns name"_test = [] {
        recording_owner owner;

        (void)owner.select(&Author::name).from<Author>().all();
        expect(owner.sql == R"(SELECT a."name" FROM "atlas_phase3_authors" a)") << owner.sql;

        (void)owner.select(&Article::title).from<Author>().left_join<Article>(by_author()).all();
        expect(owner.sql == R"(SELECT a2."title" FROM "atlas_phase3_authors" a )"
                            R"(LEFT JOIN "atlas_phase3_articles" a2 ON a2."author_id" = a."id")")
            << owner.sql;
    };

    "columns of one entity need no from to join another"_test = [] {
        recording_owner owner;

        (void)owner.select(&Article::title).inner_join<Author>(by_author()).all();
        expect(owner.sql == R"(SELECT a."title" FROM "atlas_phase3_articles" a )"
                            R"(INNER JOIN "atlas_phase3_authors" a2 ON a."author_id" = a2."id")")
            << owner.sql;
    };

    "select with several entities reads from the first"_test = [] {
        recording_owner owner;

        (void)owner.select<Author, Mentor>()
            .left_join<Mentor>(col<Mentor>(&Author::id) == col(&Author::mentor_id))
            .order_by(col<Mentor>(&Author::name).desc())
            .all();
        expect(owner.sql == R"(SELECT a."id", a."name", a."mentor_id", mentor."id", mentor."name", mentor."mentor_id" )"
                            R"(FROM "atlas_phase3_authors" a LEFT JOIN "atlas_phase3_authors" mentor )"
                            R"(ON mentor."id" = a."mentor_id" ORDER BY mentor."name" DESC)")
            << owner.sql;
    };

    "a parameter in ON decides whether a query is prepared"_test = [] {
        recording_owner owner;

        (void)owner.select(&Author::name).inner_join<Article>(by_author()).all();
        expect(owner.reuse == statement_reuse::cached);
        (void)owner.select(&Author::name).inner_join<Article>(by_author() && col(&Article::weight) > 1).all();
        expect(owner.reuse == statement_reuse::never);
        (void)owner.select<Author, Article>().inner_join<Article>(by_author() && col(&Article::weight) > 1).all();
        expect(owner.reuse == statement_reuse::cached);
    };
};

ut::suite<"runtime/joins/integration"> runtime_joins_integration_suite = [] {
    using namespace ut;
    using namespace joins_fixture;
    using atlas::col;
    namespace pg = atlas::pg;

    const auto connection = atlas_test::conninfo();
    if (!connection) {
        skip / "requires a live server via ATLAS_TEST_CONNINFO"_test = [] {};
        return;
    }

    "joined columns and entities come back"_test = [&connection] {
        const auto check = [](auto &db) -> asio::awaitable<void> {
            const auto titles = [&db] {
                return db.select(&Article::title, &Author::name)
                    .template from<Article>()
                    .template inner_join<Author>(by_author());
            };
            using title_and_name = std::tuple<std::string, std::string>;

            auto several = co_await titles().order_by(&Article::id).all();
            expect(several.has_value() >> fatal);
            expect(*several == std::vector<title_and_name>{{"One", "Ana"}, {"Two", "Ana"}, {"Three", "Bia"}});

            auto none = co_await titles().where(col(&Author::name) == "Caio").all();
            expect(none.has_value() >> fatal);
            expect(none->empty());
            auto no_first = co_await titles().where(col(&Author::name) == "Caio").first();
            expect(no_first.has_value() >> fatal);
            expect(!no_first->has_value());
            auto no_one = co_await titles().where(col(&Author::name) == "Caio").one();
            expect(!no_one.has_value() >> fatal);
            expect(no_one.error().code == pg::errc::not_found);

            auto last = co_await titles().order_by(col(&Article::id).desc()).first();
            expect(last.has_value() >> fatal);
            expect(*last == std::optional<title_and_name>{{"Three", "Bia"}});
            auto one = co_await titles().where(col(&Author::name) == "Bia").one();
            expect(one.has_value() >> fatal);
            expect(*one == title_and_name{"Three", "Bia"});
            auto many = co_await titles().where(col(&Author::name) == "Ana").one();
            expect(!many.has_value() >> fatal);
            expect(many.error().code == pg::errc::multiple_rows);

            auto entities = co_await db.template select<Article, Author>()
                                .template inner_join<Author>(by_author())
                                .order_by(&Article::id)
                                .all();
            expect(entities.has_value() >> fatal);
            expect(*entities == std::vector<std::tuple<Article, Author>>{
                                    {first_article, ana}, {second_article, ana}, {third_article, bia}});
            auto no_entities = co_await db.template select<Article, Author>()
                                   .template inner_join<Author>(by_author())
                                   .where(col(&Author::name) == "Caio")
                                   .all();
            expect(no_entities.has_value() >> fatal);
            expect(no_entities->empty());

            // An entity between columns: each expression reads its own cells.
            auto between = co_await db.select(&Article::title, atlas::all<Author>(), &Article::weight)
                               .template from<Article>()
                               .template inner_join<Author>(by_author())
                               .where(col(&Article::id) == 12)
                               .one();
            expect(between.has_value() >> fatal);
            expect(*between == std::tuple<std::string, Author, double>{"Three", bia, 2.5});
        };
        expect(run_on_both_handles(*connection, check));
    };

    "a left join keeps rows without a match"_test = [&connection] {
        const auto check = [](auto &db) -> asio::awaitable<void> {
            using name_title_summary = std::tuple<std::string, std::optional<std::string>, std::optional<std::string>>;
            auto columns = co_await db.select(&Author::name, &Article::title, &Article::summary)
                               .template from<Author>()
                               .template left_join<Article>(by_author())
                               .order_by(&Author::id)
                               .order_by(&Article::id)
                               .all();
            expect(columns.has_value() >> fatal);
            expect(*columns == std::vector<name_title_summary>{{"Ana", "One", "short"},
                                                               {"Ana", "Two", std::nullopt},
                                                               {"Bia", "Three", std::nullopt},
                                                               {"Caio", std::nullopt, std::nullopt}});

            auto entities = co_await db.template select<Author, Article>()
                                .template left_join<Article>(by_author())
                                .where(col(&Author::id) > 1)
                                .order_by(&Author::id)
                                .all();
            expect(entities.has_value() >> fatal);
            expect(*entities ==
                   std::vector<std::tuple<Author, std::optional<Article>>>{{bia, third_article}, {caio, std::nullopt}});

            // first() keeps "no row" apart from "a row without an article".
            auto alone = co_await db.select(atlas::all<Article>())
                             .template from<Author>()
                             .template left_join<Article>(by_author())
                             .where(col(&Author::name) == "Caio")
                             .first();
            expect(alone.has_value() >> fatal);
            expect(alone->has_value() >> fatal);
            expect(!(*alone)->has_value());
        };
        expect(run_on_both_handles(*connection, check));
    };

    "an entity without a key is missing when all its columns are NULL"_test = [&connection] {
        const auto check = [](auto &db) -> asio::awaitable<void> {
            auto matched = co_await db.template select<Author, Award>()
                               .template left_join<Award>(col(&Award::name) == col(&Author::name))
                               .order_by(&Author::id)
                               .all();
            expect(matched.has_value() >> fatal);
            expect(*matched == std::vector<std::tuple<Author, std::optional<Award>>>{
                                   {ana, Award{"Ana", 2020}}, {bia, std::nullopt}, {caio, std::nullopt}});

            // This row exists, but nothing in it tells it from a missing one.
            auto all_null = co_await db.template select<Author, Award>()
                                .template left_join<Award>(col(&Award::year).is_null())
                                .where(col(&Author::id) == 1)
                                .one();
            expect(all_null.has_value() >> fatal);
            expect(*all_null == std::tuple<Author, std::optional<Award>>{ana, std::nullopt});
        };
        expect(run_on_both_handles(*connection, check));
    };

    "a table joins itself"_test = [&connection] {
        const auto check = [](auto &db) -> asio::awaitable<void> {
            auto pairs = co_await db.template select<Author, Mentor>()
                             .template left_join<Mentor>(col<Mentor>(&Author::id) == col(&Author::mentor_id))
                             .order_by(&Author::id)
                             .all();
            expect(pairs.has_value() >> fatal);
            expect(*pairs == std::vector<std::tuple<Author, std::optional<Author>>>{
                                 {ana, std::nullopt}, {bia, ana}, {caio, ana}});
        };
        expect(run_on_both_handles(*connection, check));
    };

    "totals cover the joined rows"_test = [&connection] {
        const auto check = [](auto &db) -> asio::awaitable<void> {
            auto totals = co_await db.select(atlas::count(), atlas::count(&Article::id), atlas::max(&Article::title))
                              .template from<Author>()
                              .template left_join<Article>(by_author())
                              .one();
            expect(totals.has_value() >> fatal);
            expect(*totals == std::tuple<std::int64_t, std::int64_t, std::optional<std::string>>{4, 3, "Two"});
        };
        expect(run_on_both_handles(*connection, check));
    };

    // One connection, so that a kept statement would be used again.
    "an ON parameter follows a column that changes type"_test = [&connection] {
        const auto body = [](atlas::session &db, atlas::pool &pool) -> asio::awaitable<void> {
            const auto find = [&db] {
                return db.select(&Author::name).inner_join<Article>(by_author() && col(&Article::weight) == 0.1).all();
            };
            const std::vector<std::string> expected{"Ana"};

            expect(co_await run_sql(pool, "ALTER TABLE atlas_phase3_articles ALTER COLUMN weight TYPE real"));
            auto before = co_await find();
            expect(before.has_value() >> fatal);
            expect(*before == expected);

            expect(
                co_await run_sql(pool, "ALTER TABLE atlas_phase3_articles ALTER COLUMN weight TYPE double precision"));
            expect(co_await run_sql(pool, "UPDATE atlas_phase3_articles SET weight = 0.1 WHERE id = 11"));
            auto after = co_await find();
            expect(after.has_value() >> fatal);
            expect(*after == expected);
        };
        expect(run_seeded(*connection, body, 1));
    };

    "one undecodable joined value fails the whole read"_test = [&connection] {
        const auto body = [](atlas::session &db, atlas::pool &pool) -> asio::awaitable<void> {
            expect(co_await run_sql(pool, "UPDATE atlas_phase3_articles SET title = '1' WHERE id = 10"));
            auto rows = co_await db.select<Author, NumberedArticle>()
                            .left_join<NumberedArticle>(col(&NumberedArticle::author_id) == col(&Author::id))
                            .order_by(&NumberedArticle::id)
                            .all();
            expect(!rows.has_value() >> fatal);
            expect(rows.error().code == pg::errc::decoding_failure);

            auto names = co_await db.select(&Author::name).all();
            expect(names.has_value() >> fatal);
            expect(names->size() == 3_u);
        };
        expect(run_seeded(*connection, body));
    };
};
