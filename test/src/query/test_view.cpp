#include <boost/ut.hpp>

#include "atlas/query/view.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <type_traits>

namespace ut = boost::ut;

namespace view_fixture {

struct Player {
    std::int64_t id{};
    std::string name{};
    std::string nickname{}; // the same type as name, so only the member tells them apart
};

constexpr auto atlas_mapping(Player *) {
    return atlas::make_table<Player>("players", atlas::make_column("id", &Player::id, atlas::primary_key()),
                                     atlas::make_column("name", &Player::name),
                                     atlas::make_column("nickname", &Player::nickname));
}

struct rival {};

// Two members of one type, bound in another order than they are declared.
struct Names {
    std::string shown;
    std::string real;
    std::int64_t players;
};

constexpr auto atlas_view(Names *) {
    return atlas::make_view<Names>(atlas::field(&Names::players, atlas::count()),
                                   atlas::field(&Names::real, &Player::name),
                                   atlas::field(&Names::shown, atlas::col<rival>(&Player::nickname)));
}

// Its members are all declared in the base, so it decomposes into them.
struct RenamedNames : Names {};

constexpr auto atlas_view(RenamedNames *) {
    return atlas::make_view<RenamedNames>(atlas::field(&RenamedNames::real, &Player::name),
                                          atlas::field(&RenamedNames::shown, &Player::nickname),
                                          atlas::field(&RenamedNames::players, atlas::count(&Player::id)));
}

// atlas_view(Names *) accepts it, but binds another type.
struct UnboundNames : Names {};

struct Single {
    std::int64_t value;
};

struct Mixed {
    std::unique_ptr<int> move_only;
    std::optional<std::string> text;
    int bits : 3;
    Single nested;
};

} // namespace view_fixture

ut::suite<"query/view"> query_view_suite = [] {
    using namespace ut;
    using namespace view_fixture;

    "a view is found by its binding"_test = [] {
        static_assert(atlas::mapped_view<Names>);
        static_assert(atlas::mapped_view<RenamedNames>);
        static_assert(!atlas::mapped_view<UnboundNames>);
        static_assert(!atlas::mapped_view<Player>);
        static_assert(!atlas::mapped_view<int>);
        static_assert(!atlas::mapped_entity<Names>);
        expect(true);
    };

    "the members of a view are counted"_test = [] {
        static_assert(atlas::detail::member_count<Names> == 3);
        static_assert(atlas::detail::member_count<RenamedNames> == 3);
        static_assert(atlas::detail::member_count<Single> == 1);
        static_assert(atlas::detail::member_count<Mixed> == 4);
        expect(true);
    };

    "a member bound twice is told apart by its pointer"_test = [] {
        constexpr auto real = atlas::field(&Names::real, &Player::name);
        constexpr auto shown = atlas::field(&Names::shown, &Player::name);
        constexpr auto real_again = atlas::field(&Names::real, &Player::nickname);
        static_assert(!atlas::detail::binds_a_member_twice(atlas::make_view<Names>(real, shown)));
        static_assert(atlas::detail::binds_a_member_twice(atlas::make_view<Names>(real, shown, real_again)));
        expect(true);
    };

    "a view selects its expressions in the order of its fields"_test = [] {
        constexpr auto query = atlas::detail::select_view<Names>();
        using selected = std::tuple<atlas::count_star_expr, atlas::column_ref<Player, std::string>,
                                    atlas::column_ref<Player, std::string, rival>>;
        static_assert(std::is_same_v<decltype(query.selected), selected>);
        static_assert(std::get<1>(query.selected).ptr == &Player::name);
        static_assert(std::get<2>(query.selected).ptr == &Player::nickname);
        expect(true);
    };
};
