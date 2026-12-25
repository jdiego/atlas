// Runs in() against PostgreSQL, which infers the type of the array parameter
// from the column.
#include <boost/ut.hpp>

#include "../../async/async_test_support.hpp"
#include "atlas/atlas.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ut = boost::ut;
namespace asio = boost::asio;
using namespace std::chrono_literals;

namespace in_runtime_fixture {

// Stored in a PostgreSQL enum type.
enum class Mood : std::uint8_t { calm, angry };

struct Note {
    std::int32_t id{};
    std::string body{};
    std::optional<std::int64_t> rank{};
    Mood mood{};
    std::string code{}; // a domain over text
    std::string tag{};  // character varying
    double score{};
    bool open{};
    atlas::pg_uuid token{};
    std::chrono::system_clock::time_point created{};
    std::vector<std::uint8_t> data{};
};

} // namespace in_runtime_fixture

template <>
struct atlas::pg_type<in_runtime_fixture::Mood> : atlas::pg_type<std::string> {};

template <>
struct atlas::postgres_codec<in_runtime_fixture::Mood> {
    using Mood = in_runtime_fixture::Mood;

    [[nodiscard]] static auto encode(Mood mood) -> std::expected<std::optional<std::string>, atlas::pg::error> {
        return std::optional<std::string>{mood == Mood::calm ? "calm" : "angry"};
    }

    [[nodiscard]] static auto decode(std::optional<std::string_view> input) -> std::expected<Mood, atlas::pg::error> {
        return input == "calm" ? Mood::calm : Mood::angry;
    }
};

namespace in_runtime_fixture {

constexpr auto atlas_mapping(Note *) {
    return atlas::make_table<Note>(
        "atlas_in_notes", atlas::make_column("id", &Note::id, atlas::primary_key()),
        atlas::make_column("body", &Note::body), atlas::make_column("rank", &Note::rank),
        atlas::make_column("mood", &Note::mood), atlas::make_column("code", &Note::code),
        atlas::make_column("tag", &Note::tag), atlas::make_column("score", &Note::score),
        atlas::make_column("open", &Note::open), atlas::make_column("token", &Note::token),
        atlas::make_column("created", &Note::created), atlas::make_column("data", &Note::data));
}

[[nodiscard]] auto token_of(std::uint8_t first) -> atlas::pg_uuid {
    atlas::pg_uuid token;
    token.bytes.front() = first;
    return token;
}

[[nodiscard]] auto day(int number) -> std::chrono::system_clock::time_point {
    return std::chrono::sys_days{std::chrono::year{2026} / 1 / number};
}

[[nodiscard]] auto notes() -> std::vector<Note> {
    return {
        {1, R"(a "quoted", {braced} \ text)", 10, Mood::calm, "A1", "x", 0.1, true, token_of(1), day(1), {0x01, 0x5C}},
        {2, "NULL", 20, Mood::angry, "B2", "y", 0.2, false, token_of(2), day(2), {0xFF}},
        {3, "", std::nullopt, Mood::calm, "C3", "z", 0.3, true, token_of(3), day(3), {}},
    };
}

// Runs `body(session, pool)` on one connection, against a table holding notes().
template <typename Body>
[[nodiscard]] auto run_seeded(const std::string &connection, Body body) -> bool {
    asio::io_context context;
    atlas::pool pool{context.get_executor(), atlas::pool_config{.url = connection, .max_size = 1, .timeout = 5s}};
    atlas::database database{pool};
    atlas::session session{database};

    return atlas_test::run_on(context, [&]() -> asio::awaitable<bool> {
        constexpr std::span<const char *const> no_parameters{};
        const std::vector<std::string> teardown{"DROP TABLE IF EXISTS atlas_in_notes",
                                                "DROP TYPE IF EXISTS atlas_in_mood",
                                                "DROP DOMAIN IF EXISTS atlas_in_code"};
        auto script = teardown;
        script.append_range(std::vector<std::string>{
            "CREATE TYPE atlas_in_mood AS ENUM ('calm', 'angry')",
            "CREATE DOMAIN atlas_in_code AS text CHECK (length(VALUE) = 2)",
            "CREATE TABLE atlas_in_notes (id integer PRIMARY KEY, body text NOT NULL, rank bigint, "
            "mood atlas_in_mood NOT NULL, code atlas_in_code NOT NULL, tag varchar(8) NOT NULL, "
            "score double precision NOT NULL, open boolean NOT NULL, token uuid NOT NULL, "
            "created timestamptz NOT NULL, data bytea NOT NULL)"});
        for (const auto &statement : script) {
            if (!(co_await pool.execute(statement, no_parameters))) {
                co_return false;
            }
        }
        for (const auto &note : notes()) {
            if (!(co_await session.insert(note))) {
                co_return false;
            }
        }
        co_await body(session, pool);
        for (const auto &statement : teardown) {
            if (!(co_await pool.execute(statement, no_parameters))) {
                co_return false;
            }
        }
        co_return true;
    }());
}

// The ids of the notes that match, in order, or {-1} when the query fails.
template <typename Predicate>
[[nodiscard]] auto matching(atlas::session &db, Predicate predicate) -> asio::awaitable<std::vector<std::int32_t>> {
    auto found = co_await db.select<Note>().where(std::move(predicate)).order_by(&Note::id).all();
    if (!found) {
        ut::log << found.error().message;
        co_return std::vector<std::int32_t>{-1};
    }
    std::vector<std::int32_t> ids;
    for (const auto &note : *found) {
        ids.push_back(note.id);
    }
    co_return ids;
}

} // namespace in_runtime_fixture

ut::suite<"runtime/in/integration"> runtime_in_integration_suite = [] {
    using namespace ut;
    using atlas::col;
    using in_runtime_fixture::day;
    using in_runtime_fixture::matching;
    using in_runtime_fixture::Mood;
    using in_runtime_fixture::Note;
    using in_runtime_fixture::run_seeded;
    using in_runtime_fixture::token_of;
    using ids = std::vector<std::int32_t>;
    using texts = std::vector<std::string>;

    const auto connection = atlas_test::conninfo();
    if (!connection) {
        skip / "requires a live server via ATLAS_TEST_CONNINFO"_test = [] {};
        return;
    }

    "in and its negation match lists of any length"_test = [&connection] {
        expect(run_seeded(*connection, [](atlas::session &db, atlas::pool &) -> asio::awaitable<void> {
            const auto check = [&db](auto column, auto none, auto one, auto two) -> asio::awaitable<void> {
                expect((co_await matching(db, col(column).in(none))) == ids{});
                expect((co_await matching(db, !col(column).in(none))) == ids{1, 2, 3});
                expect((co_await matching(db, col(column).in(one))) == ids{1});
                expect((co_await matching(db, !col(column).in(one))) == ids{2, 3});
                expect((co_await matching(db, col(column).in(two))) == ids{1, 2});
                expect((co_await matching(db, !col(column).in(two))) == ids{3});
            };
            const auto body = in_runtime_fixture::notes().front().body;
            co_await check(&Note::id, ids{}, ids{1}, ids{1, 2});
            co_await check(&Note::body, texts{}, texts{body}, texts{body, "NULL"});
            co_await check(&Note::code, texts{}, texts{"A1"}, texts{"A1", "B2"});

            using moods = std::vector<Mood>;
            expect((co_await matching(db, col(&Note::mood).in(moods{}))) == ids{});
            expect((co_await matching(db, !col(&Note::mood).in(moods{}))) == ids{1, 2, 3});
            expect((co_await matching(db, col(&Note::mood).in(moods{Mood::calm}))) == ids{1, 3});
            expect((co_await matching(db, !col(&Note::mood).in(moods{Mood::calm}))) == ids{2});
            expect((co_await matching(db, col(&Note::mood).in(moods{Mood::calm, Mood::angry}))) == ids{1, 2, 3});
        }));
    };

    "every type is read back as it was written"_test = [&connection] {
        expect(run_seeded(*connection, [](atlas::session &db, atlas::pool &) -> asio::awaitable<void> {
            using bytes = std::vector<std::uint8_t>;
            expect((co_await matching(db, col(&Note::body).in({""}))) == ids{3});
            expect((co_await matching(db, col(&Note::tag).in({"x", "z"}))) == ids{1, 3});
            expect((co_await matching(db, col(&Note::score).in({0.1, 0.3}))) == ids{1, 3});
            expect((co_await matching(db, col(&Note::open).in({false}))) == ids{2});
            expect((co_await matching(db, col(&Note::token).in({token_of(2), token_of(3)}))) == ids{2, 3});
            expect((co_await matching(db, col(&Note::created).in({day(1), day(9)}))) == ids{1});
            expect((co_await matching(db, col(&Note::data).in(std::vector{bytes{0x01, 0x5C}, bytes{}}))) == ids{1, 3});
        }));
    };

    // As with IN (...): a NULL column is in no list and out of none but the empty one.
    "a NULL column matches only the negation of an empty list"_test = [&connection] {
        expect(run_seeded(*connection, [](atlas::session &db, atlas::pool &) -> asio::awaitable<void> {
            expect((co_await matching(db, col(&Note::rank).in({10, 20}))) == ids{1, 2});
            expect((co_await matching(db, !col(&Note::rank).in({10}))) == ids{2});
            expect((co_await matching(db, !col(&Note::rank).in(ids{}))) == ids{1, 2, 3});
        }));
    };

    "lists of different lengths reuse one statement"_test = [&connection] {
        expect(run_seeded(*connection, [](atlas::session &db, atlas::pool &pool) -> asio::awaitable<void> {
            for (const auto &list : {ids{}, ids{1}, ids{1, 2}, ids{1, 2, 3}}) {
                expect((co_await matching(db, col(&Note::id).in(list))) == list);
            }
            auto count = co_await pool.execute(
                "SELECT count(*) FROM pg_prepared_statements WHERE statement LIKE 'SELECT%'",
                std::span<const char *const>{});
            expect(count.has_value() >> fatal);
            expect(count->get(0, 0).value() == "1");
        }));
    };
};
