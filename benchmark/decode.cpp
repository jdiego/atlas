// Measures how long the rows of a result take to decode, once the result is in
// memory. Needs a server: set ATLAS_BENCH_CONNINFO. It creates no table.
//
// The cases take turns in short rounds, so that whatever else the machine does
// affects all of them alike.
#include "atlas/atlas.hpp"
#include "atlas/pg/connection.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bench {

// The columns are cheap to decode, so that most of the time goes to reading the
// cells and going over the columns.
struct Counters {
    std::int64_t id{};
    std::int32_t a{};
    std::int32_t b{};
    std::int32_t c{};
    std::int32_t d{};
    bool e{};
    bool f{};
    std::optional<std::int32_t> g{};
};

constexpr auto atlas_mapping(Counters *) {
    return atlas::make_table<Counters>(
        "counters", atlas::make_column("id", &Counters::id, atlas::primary_key()),
        atlas::make_column("a", &Counters::a), atlas::make_column("b", &Counters::b),
        atlas::make_column("c", &Counters::c), atlas::make_column("d", &Counters::d),
        atlas::make_column("e", &Counters::e), atlas::make_column("f", &Counters::f),
        atlas::make_column("g", &Counters::g));
}

// A row with the types of an ordinary table.
struct Person {
    std::int64_t id{};
    std::string name{};
    std::optional<std::string> email{};
    bool active{};
    double score{};
    std::chrono::system_clock::time_point created{};
};

constexpr auto atlas_mapping(Person *) {
    return atlas::make_table<Person>(
        "people", atlas::make_column("id", &Person::id, atlas::primary_key()),
        atlas::make_column("name", &Person::name), atlas::make_column("email", &Person::email),
        atlas::make_column("active", &Person::active), atlas::make_column("score", &Person::score),
        atlas::make_column("created", &Person::created));
}

constexpr std::size_t row_count = 1'000;
constexpr int rounds = 1'000;

[[nodiscard]] auto query(atlas::pg::connection &connection, std::string_view sql) -> std::optional<atlas::pg::result> {
    auto result = connection.exec(sql);
    if (!result) {
        std::fprintf(stderr, "%s\n", result.error().message.c_str());
        return std::nullopt;
    }
    return std::move(*result);
}

// Reads every row once with read(row), and returns the nanoseconds per row. A
// row that cannot be read ends the program, so that no case measures an error.
template <typename Read>
[[nodiscard]] auto time_rows(Read read) -> double {
    const auto started = std::chrono::steady_clock::now();
    for (std::size_t row = 0; row < row_count; ++row) {
        if (!read(row)) {
            std::fputs("a row could not be read\n", stderr);
            std::exit(EXIT_FAILURE);
        }
    }
    const std::chrono::duration<double, std::nano> elapsed = std::chrono::steady_clock::now() - started;
    return elapsed.count() / static_cast<double>(row_count);
}

void print(std::string_view title, std::vector<double> &samples) {
    std::ranges::sort(samples);
    const auto at = [&](double fraction) {
        return samples[static_cast<std::size_t>(fraction * static_cast<double>(samples.size() - 1))];
    };
    std::printf("%-32.*s %9.1f %9.1f\n", static_cast<int>(title.size()), title.data(), at(0.5), at(0.05));
}

void run(const atlas::pg::result &counters, const atlas::pg::result &people) {
    constexpr auto counters_table = atlas::mapping_of<Counters>();
    constexpr auto people_table = atlas::mapping_of<Person>();
    std::array<std::vector<double>, 4> samples;

    // The first round warms up the caches, and is not counted.
    for (int round = 0; round <= rounds; ++round) {
        const std::array<double, 4> elapsed{
            time_rows([&](std::size_t row) {
                bool read = true;
                for (std::size_t column = 0; column < counters_table.column_count; ++column) {
                    read = counters.get(row, column).has_value() && read;
                }
                return read;
            }),
            time_rows([&](std::size_t row) { return atlas::decode_row(counters, row, counters_table).has_value(); }),
            time_rows([&](std::size_t row) {
                const auto entity = atlas::decode_optional_row(counters, row, counters_table);
                return entity.has_value() && entity->has_value();
            }),
            time_rows([&](std::size_t row) { return atlas::decode_row(people, row, people_table).has_value(); }),
        };
        for (std::size_t index = 0; round > 0 && index < samples.size(); ++index) {
            samples[index].push_back(elapsed[index]);
        }
    }

    std::printf("%-32s %9s %9s\n", "nanoseconds per row", "p50", "p5");
    print("8 cells, not decoded", samples[0]);
    print("8 columns, decode_row", samples[1]);
    print("8 columns, decode_optional_row", samples[2]);
    print("6 mixed columns, decode_row", samples[3]);
}

} // namespace bench

auto main() -> int {
    const char *url = std::getenv("ATLAS_BENCH_CONNINFO");
    if (url == nullptr) {
        std::fputs("set ATLAS_BENCH_CONNINFO to a PostgreSQL connection string\n", stderr);
        return EXIT_FAILURE;
    }
    auto connection = atlas::pg::connection::connect(url);
    if (!connection) {
        std::fprintf(stderr, "%s\n", connection.error().message.c_str());
        return EXIT_FAILURE;
    }

    const std::string rows = " FROM generate_series(1, " + std::to_string(bench::row_count) + ") n";
    const auto counters =
        bench::query(*connection, "SELECT n::bigint, n, n * 2, n * 3, n * 4, n % 2 = 0, n % 3 = 0, nullif(n % 5, 0)" + rows);
    const auto people = bench::query(
        *connection, "SELECT n::bigint, 'person ' || n, CASE WHEN n % 2 = 0 THEN 'person' || n || '@example.com' END, "
                     "n % 3 = 0, n / 7.0::float8, timestamp '2026-01-01' + n * interval '1 minute'" + rows);
    if (!counters || !people) {
        return EXIT_FAILURE;
    }
    bench::run(*counters, *people);
    return EXIT_SUCCESS;
}
