#include <boost/ut.hpp>

#include "atlas/query/projection.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

namespace ut = boost::ut;

namespace projection_fixture {

struct Score {
    std::int64_t id{};
    std::string name{};
    std::int16_t level{};
    std::int16_t grade{}; // the same type as level, so only the member tells them apart
    float ratio{};
    double weight{};
    bool active{};
    std::optional<std::int32_t> rank{};
};

struct Other {
    std::int64_t id{};
    std::optional<std::string> note{};
};

struct rival {
    static constexpr std::string_view alias = "r";
};

template <typename Expression>
using result = atlas::detail::expression_result_t<atlas::select_expr_t<Expression>>;

template <typename Query>
using row = atlas::detail::row_type_t<decltype(Query::selected)>;

template <typename Query>
using joined_row = atlas::detail::row_type_t<decltype(Query::selected), typename Query::left_joined_sources>;

template <typename Query>
using source = atlas::detail::sole_source_t<decltype(Query::selected)>;

template <typename Query>
inline constexpr bool mixes = atlas::detail::mixes_aggregates_v<decltype(Query::selected)>;

} // namespace projection_fixture

ut::suite<"query/projection"> query_projection_suite = [] {
    using namespace ut;
    using namespace projection_fixture;
    using std::is_same_v;

    "each expression has its result type"_test = [] {
        static_assert(is_same_v<result<decltype(&Score::name)>, std::string>);
        static_assert(is_same_v<result<decltype(atlas::col(&Score::rank))>, std::optional<std::int32_t>>);
        static_assert(is_same_v<result<decltype(atlas::count())>, std::int64_t>);
        static_assert(is_same_v<result<decltype(atlas::count(&Score::rank))>, std::int64_t>);
        static_assert(is_same_v<result<decltype(atlas::min(&Score::name))>, std::optional<std::string>>);
        static_assert(is_same_v<result<decltype(atlas::max(&Score::level))>, std::optional<std::int16_t>>);
        static_assert(is_same_v<result<decltype(atlas::min(&Score::rank))>, std::optional<std::int32_t>>);
        static_assert(is_same_v<result<decltype(atlas::sum(&Score::level))>, std::optional<std::int64_t>>);
        static_assert(is_same_v<result<decltype(atlas::sum(&Score::rank))>, std::optional<std::int64_t>>);
        static_assert(is_same_v<result<decltype(atlas::sum(&Score::ratio))>, std::optional<float>>);
        static_assert(is_same_v<result<decltype(atlas::sum(&Score::weight))>, std::optional<double>>);
        static_assert(is_same_v<result<decltype(atlas::avg(&Score::level))>, std::optional<double>>);
        static_assert(is_same_v<result<decltype(atlas::avg(&Score::ratio))>, std::optional<double>>);
        static_assert(is_same_v<result<decltype(atlas::avg(&Score::rank))>, std::optional<double>>);
        expect(true);
    };

    "one expression is a value and several are a tuple"_test = [] {
        using name = decltype(atlas::select(&Score::name));
        using name_and_id = decltype(atlas::select(&Score::name, &Score::id));
        using total = decltype(atlas::select(atlas::count()));
        using totals = decltype(atlas::select(atlas::count(), atlas::max(&Score::id)));
        using whole = decltype(atlas::select(atlas::all<Score>()));

        static_assert(is_same_v<row<name>, std::string>);
        static_assert(is_same_v<row<name_and_id>, std::tuple<std::string, std::int64_t>>);
        static_assert(is_same_v<row<total>, std::int64_t>);
        static_assert(is_same_v<row<totals>, std::tuple<std::int64_t, std::optional<std::int64_t>>>);
        static_assert(is_same_v<row<whole>, Score>);
        expect(true);
    };

    "the source comes from the expressions"_test = [] {
        using name_and_id = decltype(atlas::select(&Score::name, &Score::id));
        using total = decltype(atlas::select(atlas::count()));
        using totals = decltype(atlas::select(atlas::count(), atlas::max(&Score::id)));
        using two_entities = decltype(atlas::select(&Score::id, &Other::id));
        using tagged = decltype(atlas::select(atlas::col<rival>(&Score::id)));
        using two_instances = decltype(atlas::select(&Score::id, atlas::col<rival>(&Score::id)));
        using whole = decltype(atlas::select(atlas::all<Score>()));

        static_assert(is_same_v<source<name_and_id>, Score>);
        static_assert(is_same_v<source<total>, void>);
        static_assert(is_same_v<source<totals>, Score>);
        static_assert(is_same_v<source<two_entities>, void>);
        static_assert(is_same_v<source<tagged>, atlas::table_instance<Score, rival>>);
        static_assert(is_same_v<source<two_instances>, void>);
        static_assert(is_same_v<source<whole>, Score>);
        expect(true);
    };

    "an aggregate does not mix with a column"_test = [] {
        static_assert(!mixes<decltype(atlas::select(&Score::name, &Score::id))>);
        static_assert(!mixes<decltype(atlas::select(atlas::count(), atlas::max(&Score::id)))>);
        static_assert(mixes<decltype(atlas::select(atlas::count(), &Score::id))>);
        static_assert(mixes<decltype(atlas::select(&Score::id, atlas::count()))>);
        expect(true);
    };

    "a query is reusable when it returns what it compares"_test = [] {
        using atlas::col;
        const auto reusable = [](const auto &query) { return atlas::detail::returns_compared_columns(query); };

        expect(reusable(atlas::select(&Score::name)));
        expect(reusable(atlas::select(&Score::name).limit(1).offset(2)));
        expect(reusable(atlas::select(&Score::level).where(col(&Score::level) == 1)));
        expect(!reusable(atlas::select(&Score::grade).where(col(&Score::level) == 1)));
        expect(reusable(atlas::select(&Score::level, &Score::grade)
                            .where(col(&Score::level) == 1 && col(&Score::grade) == 2)));
        expect(!reusable(atlas::select(&Score::level).where(col(&Score::level) == 1 || !(col(&Score::name) == "x"))));
        expect(!reusable(atlas::select(&Score::name).where(col(&Score::level).in({1, 2}))));
        expect(!reusable(atlas::select(&Score::id).where(col(&Score::name).like("a%"))));
        expect(reusable(atlas::select(&Score::name).where(col(&Score::rank).is_null())));
        expect(reusable(atlas::select(&Score::name).where(col(&Score::level) == col(&Score::grade))));
        expect(!reusable(atlas::select(atlas::count()).where(col(&Score::level) == 1)));
        expect(!reusable(atlas::select(atlas::max(&Score::level)).where(col(&Score::level) == 1)));
        expect(reusable(atlas::select(atlas::all<Score>()).where(col(&Score::level) == 1)));

        // Another instance of the same table is another column.
        expect(!reusable(atlas::select(&Score::level).where(col<rival>(&Score::level) == 1)));
        expect(!reusable(atlas::select(atlas::all<Score>()).where(col<rival>(&Score::level) == 1)));
    };

    "a left join makes its results optional"_test = [] {
        using atlas::col;
        const auto join_other = [](auto query) {
            return std::move(query).template from<Score>().template left_join<Other>(col(&Other::id) ==
                                                                                     col(&Score::id));
        };

        using ids = decltype(join_other(atlas::select(&Score::id, &Other::id)));
        using note = decltype(join_other(atlas::select(&Other::note)));
        using entities = decltype(join_other(atlas::select(atlas::all<Score>(), atlas::all<Other>())));
        using totals = decltype(join_other(atlas::select(atlas::count(&Other::id), atlas::max(&Other::id))));

        static_assert(is_same_v<joined_row<ids>, std::tuple<std::int64_t, std::optional<std::int64_t>>>);
        static_assert(is_same_v<joined_row<note>, std::optional<std::string>>);
        static_assert(is_same_v<joined_row<entities>, std::tuple<Score, std::optional<Other>>>);
        static_assert(is_same_v<joined_row<totals>, std::tuple<std::int64_t, std::optional<std::int64_t>>>);

        const auto inner =
            atlas::select(&Score::id, &Other::id).from<Score>().inner_join<Other>(col(&Other::id) == col(&Score::id));
        static_assert(is_same_v<joined_row<decltype(inner)>, std::tuple<std::int64_t, std::int64_t>>);

        // Only the instance that is left-joined, not the entity.
        using rivals = atlas::table_instance<Score, rival>;
        const auto itself = atlas::select(col<rivals>(&Score::id), &Score::id)
                                .from<Score>()
                                .left_join<rivals>(col<rivals>(&Score::id) == col(&Score::id));
        static_assert(is_same_v<joined_row<decltype(itself)>, std::tuple<std::optional<std::int64_t>, std::int64_t>>);
        expect(true);
    };

    "a parameter in ON counts as a comparison"_test = [] {
        using atlas::col;
        const auto reusable = [](const auto &query) { return atlas::detail::returns_compared_columns(query); };
        const auto same_id = [] { return col(&Other::id) == col(&Score::id); };

        expect(reusable(atlas::select(&Score::name).from<Score>().inner_join<Other>(same_id())));
        expect(
            !reusable(atlas::select(&Score::name).from<Score>().inner_join<Other>(same_id() && col(&Other::id) > 3)));
        expect(reusable(
            atlas::select(&Score::name, &Other::id).from<Score>().left_join<Other>(same_id() && col(&Other::id) > 3)));
        expect(!reusable(atlas::select(&Score::name, &Other::id)
                             .from<Score>()
                             .inner_join<Other>(same_id() && col(&Other::id) > 3)
                             .where(col(&Score::level) == 1)));

        using rivals = atlas::table_instance<Score, rival>;
        expect(!reusable(atlas::select(atlas::all<Other>())
                             .from<Score>()
                             .inner_join<rivals>(col<rivals>(&Score::level) == 1)
                             .inner_join<Other>(same_id())));
    };
};
