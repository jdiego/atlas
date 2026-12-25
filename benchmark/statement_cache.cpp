// Measures what the prepared statement cache saves, and what it costs when it
// never hits. Needs a server: set ATLAS_BENCH_CONNINFO. It creates the table
// atlas_phase2_bench and drops it at the end.
//
// The two sides of each case alternate in short batches, so that whatever else
// the machine does affects both alike.
#include "atlas/atlas.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace asio = boost::asio;

namespace bench {

struct Item {
    std::int64_t id{};
    std::int32_t category{};
    std::string name{};
    double score{};
};

constexpr auto atlas_mapping(Item *) {
    return atlas::make_table<Item>("atlas_phase2_bench", atlas::make_column("id", &Item::id, atlas::primary_key()),
                                   atlas::make_column("category", &Item::category),
                                   atlas::make_column("name", &Item::name), atlas::make_column("score", &Item::score));
}

constexpr std::int64_t row_count = 20'000;
constexpr std::int32_t category_count = 1'000;
constexpr int batches = 100;
constexpr int batch_size = 100;

// The worst case rotates through one statement more than this.
constexpr std::size_t small_cache = 16;

// One session on one connection, with its own cache size.
struct client {
    client(asio::io_context &context, const std::string &url, std::size_t cache_size)
        : pool{context.get_executor(),
               atlas::pool_config{.url = url, .max_size = 1, .statement_cache_size = cache_size}} {
    }

    atlas::pool pool;
    atlas::database database{pool};
    atlas::session session{database};
};

[[nodiscard]] auto percentile(std::vector<double> &samples, double fraction) -> double {
    std::ranges::sort(samples);
    return samples[static_cast<std::size_t>(fraction * static_cast<double>(samples.size() - 1))];
}

// Calls operation(client, n) for n = 0, 1, 2… on both clients and prints the
// latency of each side. Returns false if any call fails.
template <typename Operation>
[[nodiscard]] auto compare(std::string_view title, client &without, client &with, Operation operation)
    -> asio::awaitable<bool> {
    using clock = std::chrono::steady_clock;
    std::array<client *, 2> sides{&without, &with};
    std::array<std::vector<double>, 2> samples;

    // The first batch warms up connections and caches, and is not counted.
    for (int batch = 0; batch <= batches; ++batch) {
        for (std::size_t side = 0; side < sides.size(); ++side) {
            for (int call = 0; call < batch_size; ++call) {
                const auto started = clock::now();
                if (!(co_await operation(*sides[side], batch * batch_size + call))) {
                    co_return false;
                }
                const std::chrono::duration<double, std::micro> elapsed = clock::now() - started;
                if (batch > 0) {
                    samples[side].push_back(elapsed.count());
                }
            }
        }
    }

    const double median_without = percentile(samples[0], 0.5);
    const double median_with = percentile(samples[1], 0.5);
    std::printf("%-28.*s %9.1f %9.1f %9.1f %9.1f %+8.0f%%\n", static_cast<int>(title.size()), title.data(),
                median_without, median_with, percentile(samples[0], 0.95), percentile(samples[1], 0.95),
                (median_with / median_without - 1.0) * 100.0);
    co_return true;
}

[[nodiscard]] auto run_script(atlas::pool &pool, std::span<const std::string> statements) -> asio::awaitable<bool> {
    for (const auto &statement : statements) {
        if (auto result = co_await pool.execute(statement, {}); !result) {
            std::fprintf(stderr, "%s\n", result.error().message.c_str());
            co_return false;
        }
    }
    co_return true;
}

// Prints the memory the server keeps for the statements of one connection.
[[nodiscard]] auto report_memory(atlas::pool &pool) -> asio::awaitable<bool> {
    auto memory = co_await pool.execute(
        "SELECT (SELECT count(*) FROM pg_prepared_statements), "
        "coalesce(sum(total_bytes), 0)::bigint / 1024 FROM pg_backend_memory_contexts WHERE name LIKE 'CachedPlan%'",
        {});
    if (!memory) {
        std::fprintf(stderr, "%s\n", memory.error().message.c_str());
        co_return false;
    }
    const auto statements = memory->get(0, 0).value_or(std::nullopt).value_or("?");
    const auto kibibytes = memory->get(0, 1).value_or(std::nullopt).value_or("?");
    std::printf("\nserver memory: %.*s statements use %.*s KiB\n", static_cast<int>(statements.size()),
                statements.data(), static_cast<int>(kibibytes.size()), kibibytes.data());
    co_return true;
}

[[nodiscard]] auto run_cases(asio::io_context &context, std::string url) -> asio::awaitable<bool> {
    client without{context, url, 0};
    client with{context, url, 128};
    client thrashing{context, url, small_cache};

    const std::vector<std::string> setup{
        "DROP TABLE IF EXISTS atlas_phase2_bench",
        atlas::create_table_sql(atlas::mapping_of<Item>()),
        "INSERT INTO atlas_phase2_bench SELECT n, n % " + std::to_string(category_count) +
            ", 'item ' || n, random() FROM generate_series(1, " + std::to_string(row_count) + ") n",
        "CREATE INDEX ON atlas_phase2_bench (category, score)",
        "ANALYZE atlas_phase2_bench",
    };
    if (!(co_await run_script(without.pool, setup))) {
        co_return false;
    }

    std::printf("%-28s %9s %9s %9s %9s %9s\n", "microseconds per call", "p50 off", "p50 on", "p95 off", "p95 on",
                "p50");
    const auto find = [](client &side, int n) -> asio::awaitable<bool> {
        auto item = co_await side.session.find<Item>(std::int64_t{n % row_count + 1});
        co_return item.has_value() && item->has_value();
    };
    const auto select = [](client &side, int n) -> asio::awaitable<bool> {
        auto items = co_await side.session.select<Item>()
                         .where(atlas::col(&Item::category) == n % category_count && atlas::col(&Item::score) >= 0.25)
                         .order_by(atlas::col(&Item::score).desc())
                         .limit(10)
                         .all();
        co_return items.has_value();
    };
    // One statement more than the cache holds, in turn: it never hits. Only the
    // column names differ, so every statement costs the same.
    const auto never_hits = [](client &side, int n) -> asio::awaitable<bool> {
        const auto variant = std::to_string(static_cast<std::size_t>(n) % (small_cache + 1));
        const auto sql = "SELECT id AS id_" + variant + ", name FROM atlas_phase2_bench WHERE id = $1";
        const auto id = std::to_string(n % row_count + 1);
        const std::array<const char *, 1> parameters{id.c_str()};
        auto items = co_await side.database.execute_prepared(sql, parameters);
        co_return items.has_value();
    };

    const bool completed = co_await compare("find by primary key", without, with, find) &&
                           co_await compare("filtered, ordered select", without, with, select) &&
                           co_await compare("worst case: never hits", without, thrashing, never_hits) &&
                           co_await report_memory(thrashing.pool);

    const std::vector<std::string> teardown{"DROP TABLE atlas_phase2_bench"};
    co_return co_await run_script(without.pool, teardown) && completed;
}

} // namespace bench

auto main() -> int {
    const char *url = std::getenv("ATLAS_BENCH_CONNINFO");
    if (url == nullptr) {
        std::fputs("set ATLAS_BENCH_CONNINFO to a PostgreSQL connection string\n", stderr);
        return EXIT_FAILURE;
    }

    asio::io_context context;
    bool completed = false;
    asio::co_spawn(context, bench::run_cases(context, url),
                   [&](const std::exception_ptr &failure, bool result) { completed = !failure && result; });
    context.run();
    if (!completed) {
        std::fputs("the benchmark did not complete\n", stderr);
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
