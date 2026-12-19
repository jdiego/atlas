// Covers the bookkeeping of prepared statements, without a server.
#include <boost/ut.hpp>

#include "async/detail/statement_cache.hpp"

#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

namespace ut = boost::ut;

namespace {

using atlas::detail::statement_cache;

// Prepares `sql` as a connection would when the server accepts it.
auto add(statement_cache &cache, std::string_view sql) -> std::string {
    auto name = cache.begin_prepare();
    cache.finish_prepare(sql, name);
    return name;
}

// The name of the next statement to close, or "" when there is none.
auto next_to_close(const statement_cache &cache) -> std::string {
    const auto *name = cache.next_abandoned();
    return name != nullptr ? *name : std::string{};
}

} // namespace

ut::suite<"async/statement_cache"> statement_cache_suite = [] {
    using namespace ut;

    "a prepared statement is found by its SQL"_test = [] {
        statement_cache cache{2, 7};
        expect(cache.find("SELECT 1") == nullptr);

        const auto name = add(cache, "SELECT 1");

        const auto *found = cache.find("SELECT 1");
        expect((found != nullptr) >> fatal);
        expect(*found == name);
        expect(cache.find("SELECT 2") == nullptr);
        expect(next_to_close(cache).empty());
    };

    "the least recently used statement makes room for a new one"_test = [] {
        statement_cache cache{2, 7};
        const auto first = add(cache, "first");
        const auto second = add(cache, "second");
        expect(cache.find("first") != nullptr); // now "second" is the older one

        add(cache, "third");

        expect(cache.size() == 2_ul);
        expect(cache.find("second") == nullptr);
        expect(cache.find("first") != nullptr);
        expect(cache.find("third") != nullptr);
        expect(next_to_close(cache) == second);
    };

    "a prepare that never finished is closed later"_test = [] {
        statement_cache cache{2, 7};
        const auto unfinished = cache.begin_prepare();
        expect(cache.size() == 0_ul);
        expect(next_to_close(cache) == unfinished);

        cache.forget_abandoned(unfinished);
        expect(next_to_close(cache).empty());
    };

    "a discarded statement is not found again and is closed later"_test = [] {
        statement_cache cache{2, 7};
        const auto name = add(cache, "SELECT 1");

        cache.discard("SELECT 1");
        cache.discard("SELECT 1"); // already gone

        expect(cache.find("SELECT 1") == nullptr);
        expect(next_to_close(cache) == name);
        cache.forget_abandoned(name);
        expect(next_to_close(cache).empty());
    };

    "a name is never used twice"_test = [] {
        statement_cache cache{2, 7};
        statement_cache other{2, 8};
        const auto first = add(cache, "SELECT 1");
        cache.discard("SELECT 1");
        cache.forget_abandoned(first);

        expect(add(cache, "SELECT 1") != first);
        expect(add(other, "SELECT 1") != first);
    };

    // Behind a pooler two clients can report the same backend pid.
    "caches given the same backend pid name their statements differently"_test = [] {
        statement_cache cache{2, 7};
        statement_cache other{2, 7};

        const auto name = add(cache, "SELECT 1");

        expect(name.starts_with("atlas_"));
        expect(add(other, "SELECT 1") != name);
    };

    "without a random source the names still differ between caches"_test = [] {
        const auto failing_source = []() -> std::uint64_t { throw std::runtime_error{"no entropy"}; };
        statement_cache cache{2, 7, failing_source};
        statement_cache other{2, 7, failing_source};

        const auto name = add(cache, "SELECT 1");

        expect(name.starts_with("atlas_"));
        expect(add(other, "SELECT 1") != name);
    };

    "a capacity of zero turns the cache off"_test = [] {
        expect(!statement_cache{0, 7}.enabled());
        expect(statement_cache{1, 7}.enabled());
    };
};
