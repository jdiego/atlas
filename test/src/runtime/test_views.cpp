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
#include <type_traits>
#include <utility>
#include <vector>

namespace ut = boost::ut;
namespace asio = boost::asio;
using namespace std::chrono_literals;

namespace runtime_views_fixture {

struct Poet {
    std::int64_t id{};
    std::string name{};
    std::optional<std::int64_t> teacher_id{};
};

constexpr auto atlas_mapping(Poet *) {
    return atlas::make_table<Poet>("atlas_phase3_poets", atlas::make_column("id", &Poet::id, atlas::primary_key()),
                                   atlas::make_column("name", &Poet::name),
                                   atlas::make_column("teacher_id", &Poet::teacher_id));
}

struct Poem {
    std::int64_t id{};
    std::int64_t poet_id{};
    std::string title{};
    std::optional<std::string> note{};
    double weight{};
};

constexpr auto atlas_mapping(Poem *) {
    return atlas::make_table<Poem>("atlas_phase3_poems", atlas::make_column("id", &Poem::id, atlas::primary_key()),
                                   atlas::make_column("poet_id", &Poem::poet_id),
                                   atlas::make_column("title", &Poem::title), atlas::make_column("note", &Poem::note),
                                   atlas::make_column("weight", &Poem::weight));
}

struct as_teacher {
    static constexpr std::string_view alias = "teacher";
};
using Teacher = atlas::table_instance<Poet, as_teacher>;

// Two columns of one type, bound in another order than the members are declared.
struct PoemLine {
    std::string title;
    std::string poet;

    auto operator==(const PoemLine &) const -> bool = default;
};

constexpr auto atlas_view(PoemLine *) {
    return atlas::make_view<PoemLine>(atlas::field(&PoemLine::poet, &Poet::name),
                                      atlas::field(&PoemLine::title, &Poem::title));
}

struct PoetStats {
    std::string poet;
    std::int64_t poems;
    std::optional<double> heaviest;

    auto operator==(const PoetStats &) const -> bool = default;
};

constexpr auto atlas_view(PoetStats *) {
    return atlas::make_view<PoetStats>(atlas::field(&PoetStats::poet, &Poet::name),
                                       atlas::field(&PoetStats::poems, atlas::count(&Poem::id)),
                                       atlas::field(&PoetStats::heaviest, atlas::max(&Poem::weight)));
}

// For a left join of the poems.
struct PoetPoem {
    std::string poet;
    std::optional<std::string> title;
    std::optional<std::string> note;

    auto operator==(const PoetPoem &) const -> bool = default;
};

constexpr auto atlas_view(PoetPoem *) {
    return atlas::make_view<PoetPoem>(atlas::field(&PoetPoem::poet, &Poet::name),
                                      atlas::field(&PoetPoem::title, &Poem::title),
                                      atlas::field(&PoetPoem::note, &Poem::note));
}

struct Lesson {
    std::string pupil;
    std::string teacher;

    auto operator==(const Lesson &) const -> bool = default;
};

constexpr auto atlas_view(Lesson *) {
    return atlas::make_view<Lesson>(atlas::field(&Lesson::pupil, &Poet::name),
                                    atlas::field(&Lesson::teacher, atlas::col<Teacher>(&Poet::name)));
}

// One entity, so the query needs no from<>().
struct PoemWeight {
    double weight;

    auto operator==(const PoemWeight &) const -> bool = default;
};

constexpr auto atlas_view(PoemWeight *) {
    return atlas::make_view<PoemWeight>(atlas::field(&PoemWeight::weight, &Poem::weight));
}

// Names no entity.
struct Total {
    std::int64_t rows;

    auto operator==(const Total &) const -> bool = default;
};

constexpr auto atlas_view(Total *) {
    return atlas::make_view<Total>(atlas::field(&Total::rows, atlas::count()));
}

[[nodiscard]] constexpr auto by_poet() {
    return atlas::col(&Poem::poet_id) == atlas::col(&Poet::id);
}

// Stands in for a session: keeps the command each terminal asks it to run.
struct recording_owner {
    std::string sql;
    atlas::sql_parameters parameters;
    std::optional<atlas::detail::statement_reuse> reuse;

    template <atlas::mapped_view View>
    auto select() {
        return atlas::detail::start_view_select<View>(*this);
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
    using line =
        decltype(declval<Handle &>().template select<PoemLine>().template from<Poem>().template inner_join<Poet>(
            by_poet()));
    check_rows<line, PoemLine>();

    using stats = decltype(declval<Handle &>()
                               .template select<PoetStats>()
                               .template from<Poet>()
                               .template inner_join<Poem>(by_poet())
                               .where(atlas::col(&Poem::weight) > 0)
                               .group_by(&Poet::id)
                               .having(atlas::count(&Poem::id) >= 5)
                               .order_by(atlas::count(&Poem::id).desc())
                               .limit(10)
                               .offset(1));
    check_rows<stats, PoetStats>();

    check_rows<decltype(declval<Handle &>().template select<PoemWeight>()), PoemWeight>();
}

[[nodiscard]] auto run_sql(atlas::pool &pool, std::string sql) -> asio::awaitable<bool> {
    auto result = co_await pool.execute(sql, std::span<const char *const>{});
    co_return result.has_value();
}

// Recreates the tables and runs `body(session, pool)`. Ana wrote two poems, Bia
// one and Caio none; Ana teaches the others.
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
        for (std::string sql :
             {std::string{"DROP TABLE IF EXISTS atlas_phase3_poets"},
              std::string{"DROP TABLE IF EXISTS atlas_phase3_poems"},
              atlas::create_table_sql(atlas::mapping_of<Poet>()), atlas::create_table_sql(atlas::mapping_of<Poem>()),
              std::string{"INSERT INTO atlas_phase3_poets VALUES (1, 'Ana', NULL), (2, 'Bia', 1), (3, 'Caio', 1)"},
              std::string{"INSERT INTO atlas_phase3_poems VALUES (10, 1, 'One', 'short', 0.5), "
                          "(11, 1, 'Two', NULL, 0.1), (12, 2, 'Three', NULL, 2.5)"}}) {
            if (!(co_await run_sql(pool, std::move(sql)))) {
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

} // namespace runtime_views_fixture

ut::suite<"runtime/views"> runtime_views_suite = [] {
    using namespace ut;
    using namespace runtime_views_fixture;
    using atlas::col;
    using atlas::detail::statement_reuse;

    "terminals return the view"_test = [] {
        check_terminals<atlas::session>();
        check_terminals<atlas::session_transaction>();
        expect(true);
    };

    "a view renders the expressions of its fields"_test = [] {
        recording_owner owner;

        (void)owner.select<PoetStats>()
            .from<Poet>()
            .left_join<Poem>(by_poet())
            .where(col(&Poet::name) != "Bia")
            .group_by(&Poet::id)
            .having(atlas::count(&Poem::id) >= 2)
            .order_by(atlas::count(&Poem::id).desc())
            .limit(5)
            .offset(1)
            .all();
        expect(owner.sql == R"(SELECT a."name", COUNT(a2."id"), MAX(a2."weight") FROM "atlas_phase3_poets" a )"
                            R"(LEFT JOIN "atlas_phase3_poems" a2 ON a2."poet_id" = a."id" WHERE a."name" != $1 )"
                            R"(GROUP BY a."id" HAVING COUNT(a2."id") >= $2 ORDER BY COUNT(a2."id") DESC )"
                            R"(LIMIT $3 OFFSET $4)")
            << owner.sql;
        expect(owner.parameters == atlas::sql_parameters{"Bia", "2", "5", "1"});
    };

    "a view of one entity reads from it unless from says otherwise"_test = [] {
        recording_owner owner;

        (void)owner.select<PoemWeight>().all();
        expect(owner.sql == R"(SELECT a."weight" FROM "atlas_phase3_poems" a)") << owner.sql;
        (void)owner.select<PoemWeight>().from<Poet>().inner_join<Poem>(by_poet()).all();
        expect(owner.sql == R"(SELECT a2."weight" FROM "atlas_phase3_poets" a )"
                            R"(INNER JOIN "atlas_phase3_poems" a2 ON a2."poet_id" = a."id")")
            << owner.sql;
        (void)owner.select<Total>().from<Poet>().all();
        expect(owner.sql == R"(SELECT COUNT(*) FROM "atlas_phase3_poets" a)") << owner.sql;
    };

    "a view is prepared when it returns what the query compares"_test = [] {
        recording_owner owner;
        const auto stats = [&owner] {
            return owner.select<PoetStats>().from<Poet>().inner_join<Poem>(by_poet()).group_by(&Poet::id);
        };

        (void)stats().where(col(&Poet::name) == "Ana").having(atlas::count(&Poem::id) > 1).all();
        expect(owner.reuse == statement_reuse::cached);
        // The view returns its maximum, not the column.
        (void)stats().where(col(&Poem::weight) > 1).all();
        expect(owner.reuse == statement_reuse::never);
        (void)stats().having(atlas::sum(&Poem::weight) > 1).all();
        expect(owner.reuse == statement_reuse::never);
    };
};

ut::suite<"runtime/views/integration"> runtime_views_integration_suite = [] {
    using namespace ut;
    using namespace runtime_views_fixture;
    using atlas::col;
    namespace pg = atlas::pg;

    const auto connection = atlas_test::conninfo();
    if (!connection) {
        skip / "requires a live server via ATLAS_TEST_CONNINFO"_test = [] {};
        return;
    }

    "joined rows fill a view"_test = [&connection] {
        const auto check = [](auto &db) -> asio::awaitable<void> {
            const auto lines_of = [&db](std::string_view name) {
                return db.template select<PoemLine>()
                    .template from<Poem>()
                    .template inner_join<Poet>(by_poet())
                    .where(col(&Poet::name) == name)
                    .order_by(&Poem::id);
            };

            auto several = co_await lines_of("Ana").all();
            expect(several.has_value() >> fatal);
            expect(*several == std::vector<PoemLine>{{"One", "Ana"}, {"Two", "Ana"}});
            auto single = co_await lines_of("Bia").all();
            expect(single.has_value() >> fatal);
            expect(*single == std::vector<PoemLine>{{"Three", "Bia"}});
            auto none = co_await lines_of("Caio").all();
            expect(none.has_value() >> fatal);
            expect(none->empty());

            auto first = co_await lines_of("Ana").first();
            expect(first.has_value() >> fatal);
            expect(*first == std::optional<PoemLine>{{"One", "Ana"}});
            auto no_first = co_await lines_of("Caio").first();
            expect(no_first.has_value() >> fatal);
            expect(!no_first->has_value());

            auto one = co_await lines_of("Bia").one();
            expect(one.has_value() >> fatal);
            expect(*one == PoemLine{"Three", "Bia"});
            auto no_one = co_await lines_of("Caio").one();
            expect(!no_one.has_value() >> fatal);
            expect(no_one.error().code == pg::errc::not_found);
            auto too_many = co_await lines_of("Ana").one();
            expect(!too_many.has_value() >> fatal);
            expect(too_many.error().code == pg::errc::multiple_rows);

            auto weights = co_await db.template select<PoemWeight>().order_by(&Poem::weight).offset(1).limit(1).all();
            expect(weights.has_value() >> fatal);
            expect(*weights == std::vector<PoemWeight>{{0.5}});
            auto total = co_await db.template select<Total>().template from<Poet>().one();
            expect(total.has_value() >> fatal);
            expect(*total == Total{3});
        };
        expect(run_on_both_handles(*connection, check));
    };

    "groups fill a view"_test = [&connection] {
        const auto check = [](auto &db) -> asio::awaitable<void> {
            const auto stats = [&db] {
                return db.template select<PoetStats>()
                    .template from<Poet>()
                    .template left_join<Poem>(by_poet())
                    .group_by(&Poet::id)
                    .order_by(atlas::count(&Poem::id).desc());
            };

            auto all = co_await stats().all();
            expect(all.has_value() >> fatal);
            expect(*all == std::vector<PoetStats>{{"Ana", 2, 0.5}, {"Bia", 1, 2.5}, {"Caio", 0, std::nullopt}});
            auto busy = co_await stats().having(atlas::count(&Poem::id) >= 2).one();
            expect(busy.has_value() >> fatal);
            expect(*busy == PoetStats{"Ana", 2, 0.5});
            auto none = co_await stats().having(atlas::count(&Poem::id) > 2).all();
            expect(none.has_value() >> fatal);
            expect(none->empty());
        };
        expect(run_on_both_handles(*connection, check));
    };

    "a left join leaves the fields of a missing row empty"_test = [&connection] {
        const auto check = [](auto &db) -> asio::awaitable<void> {
            auto poems = co_await db.template select<PoetPoem>()
                             .template from<Poet>()
                             .template left_join<Poem>(by_poet())
                             .order_by(&Poet::id)
                             .order_by(&Poem::id)
                             .all();
            expect(poems.has_value() >> fatal);
            expect(*poems == std::vector<PoetPoem>{{"Ana", "One", "short"},
                                                   {"Ana", "Two", std::nullopt},
                                                   {"Bia", "Three", std::nullopt},
                                                   {"Caio", std::nullopt, std::nullopt}});
        };
        expect(run_on_both_handles(*connection, check));
    };

    "a view names both instances of a self-join"_test = [&connection] {
        const auto check = [](auto &db) -> asio::awaitable<void> {
            auto lessons = co_await db.template select<Lesson>()
                               .template from<Poet>()
                               .template inner_join<Teacher>(col<Teacher>(&Poet::id) == col(&Poet::teacher_id))
                               .order_by(&Poet::id)
                               .all();
            expect(lessons.has_value() >> fatal);
            expect(*lessons == std::vector<Lesson>{{"Bia", "Ana"}, {"Caio", "Ana"}});
        };
        expect(run_on_both_handles(*connection, check));
    };

    // One connection, so that a kept statement would be used again.
    "a view follows a column that changes type"_test = [&connection] {
        const auto body = [](atlas::session &db, atlas::pool &pool) -> asio::awaitable<void> {
            const auto find = [&db] { return db.select<PoemWeight>().where(col(&Poem::weight) == 0.1).all(); };
            const std::vector<PoemWeight> expected{{0.1}};

            expect(co_await run_sql(pool, "ALTER TABLE atlas_phase3_poems ALTER COLUMN weight TYPE real"));
            auto before = co_await find();
            expect(before.has_value() >> fatal);
            expect(*before == expected);

            expect(co_await run_sql(pool, "ALTER TABLE atlas_phase3_poems ALTER COLUMN weight TYPE double precision"));
            expect(co_await run_sql(pool, "UPDATE atlas_phase3_poems SET weight = 0.1 WHERE id = 11"));
            auto after = co_await find();
            expect(after.has_value() >> fatal);
            expect(*after == expected);
        };
        expect(run_seeded(*connection, body, 1));
    };

    "one undecodable field fails the whole read"_test = [&connection] {
        const auto body = [](atlas::session &db, atlas::pool &pool) -> asio::awaitable<void> {
            expect(co_await run_sql(pool, "ALTER TABLE atlas_phase3_poems ALTER COLUMN title DROP NOT NULL"));
            expect(co_await run_sql(pool, "UPDATE atlas_phase3_poems SET title = NULL WHERE id = 12"));
            const auto lines = [&db] {
                return db.select<PoemLine>().from<Poem>().inner_join<Poet>(by_poet()).order_by(&Poem::id);
            };
            auto all = co_await lines().all();
            expect(!all.has_value() >> fatal);
            expect(all.error().code == pg::errc::decoding_failure);
            auto first = co_await lines().first();
            expect(first.has_value());
        };
        expect(run_seeded(*connection, body));
    };
};
