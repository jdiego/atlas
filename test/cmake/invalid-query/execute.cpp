// Compiled once per case by check_invalid_queries.cmake, with ATLAS_CASE set to
// one of the constants below. Every case but `valid` must be rejected.

#include "atlas/runtime/session.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>

#define valid 0
#define update_without_filter 1
#define remove_without_filter 2
#define where_after_all_rows 3
#define all_rows_after_where 4
#define update_without_set 5
#define filter_on_another_entity 6
#define count_without_from 7
#define several_entities_without_from 8
#define aggregate_with_column 9
#define aggregate_in_where 10
#define expression_of_another_entity 11
#define unjoined_entity 12
#define unjoined_tag 13
#define order_by_another_entity 14
#define on_names_a_later_join 15
#define same_source_twice 16
#define same_tag_alias 17
#define from_without_selected_entity 18
#define join_without_from 19
#define from_after_join 20
#define from_after_entities 21
#define join_on_an_aggregate 22
#define unsupported_expression 23
#define entity_selected_twice 24
#define aggregate_as_predicate 25
#define aggregate_in_update_where 26
#define aggregate_in_remove_where 27
#define aggregate_in_on 28
#define entity_with_aggregate 29
#define having_without_group_by 30
#define group_by_an_aggregate 31
#define group_by_nothing 32
#define group_by_another_entity 33
#define having_on_another_entity 34
#define order_by_aggregate_of_another_entity 35
#define group_by_without_from 36
#define aggregate_compared_with_optional 37
#define count_compared_with_floating 38
#define view_member_bound_twice 39
#define view_member_not_bound 40
#define view_with_tuple_size 41
#define entity_and_view 42
#define view_field_of_the_wrong_type 43
#define view_field_of_another_width 44
#define view_optional_field_without_left_join 45
#define view_required_field_from_left_join 46
#define view_field_of_a_whole_entity 47
#define view_without_fields 48
#define view_field_of_another_struct 49
#define view_without_default_constructor 50
#define view_without_from 51
#define view_of_unjoined_entity 52
#define view_mixing_aggregates 53
#define view_from_after_join 54

namespace fixture {

struct User {
    std::int64_t id{};
    std::string name{};
};

constexpr auto atlas_mapping(User *) {
    return atlas::make_table<User>("users", atlas::make_column("id", &User::id, atlas::primary_key()),
                                   atlas::make_column("name", &User::name));
}

struct Post {
    std::int64_t id{};
    std::int64_t user_id{};
};

constexpr auto atlas_mapping(Post *) {
    return atlas::make_table<Post>("posts", atlas::make_column("id", &Post::id, atlas::primary_key()),
                                   atlas::make_column("user_id", &Post::user_id));
}

// Valid with an inner join of the posts, but not with a left join.
struct UserPost {
    std::string name;
    std::int64_t post_id;
};
constexpr auto atlas_view(UserPost *) {
    return atlas::make_view<UserPost>(atlas::field(&UserPost::post_id, &Post::id),
                                      atlas::field(&UserPost::name, &User::name));
}

struct UserPosts {
    std::string name;
    std::int64_t posts;
};
constexpr auto atlas_view(UserPosts *) {
    return atlas::make_view<UserPosts>(atlas::field(&UserPosts::name, &User::name),
                                       atlas::field(&UserPosts::posts, atlas::count(&Post::id)));
}

// Each view below has one mistake. The ones that are wrong in every query are
// found by select<View>().
struct TwiceBound {
    std::string first;
    std::string second;
};
constexpr auto atlas_view(TwiceBound *) {
    return atlas::make_view<TwiceBound>(atlas::field(&TwiceBound::first, &User::name),
                                        atlas::field(&TwiceBound::first, &User::name));
}

struct PartlyBound {
    std::string first;
    std::string second;
};
constexpr auto atlas_view(PartlyBound *) {
    return atlas::make_view<PartlyBound>(atlas::field(&PartlyBound::first, &User::name));
}

struct CustomSize {
    std::string name;
};
constexpr auto atlas_view(CustomSize *) {
    return atlas::make_view<CustomSize>(atlas::field(&CustomSize::name, &User::name));
}

struct EntityAndView {
    std::int64_t id{};
};
constexpr auto atlas_mapping(EntityAndView *) {
    return atlas::make_table<EntityAndView>("both", atlas::make_column("id", &EntityAndView::id, atlas::primary_key()));
}
constexpr auto atlas_view(EntityAndView *) {
    return atlas::make_view<EntityAndView>(atlas::field(&EntityAndView::id, &User::id));
}

struct WrongType {
    std::string id;
};
constexpr auto atlas_view(WrongType *) {
    return atlas::make_view<WrongType>(atlas::field(&WrongType::id, &User::id));
}

struct NarrowId {
    std::int32_t id;
};
constexpr auto atlas_view(NarrowId *) {
    return atlas::make_view<NarrowId>(atlas::field(&NarrowId::id, &User::id));
}

struct OptionalName {
    std::optional<std::string> name;
};
constexpr auto atlas_view(OptionalName *) {
    return atlas::make_view<OptionalName>(atlas::field(&OptionalName::name, &User::name));
}

struct NoDefault {
    explicit NoDefault(int);
    std::string name;
};
constexpr auto atlas_view(NoDefault *) {
    return atlas::make_view<NoDefault>(atlas::field(&NoDefault::name, &User::name));
}

struct Whole {
    User user;
};

} // namespace fixture

template <>
struct std::tuple_size<fixture::CustomSize> : std::integral_constant<std::size_t, 1> {};

namespace fixture {

struct first_tag {
    static constexpr std::string_view alias = "x";
};
struct second_tag {
    static constexpr std::string_view alias = "X";
};
using first_user = atlas::table_instance<User, first_tag>;
using second_user = atlas::table_instance<User, second_tag>;

[[maybe_unused]] void run(atlas::session &db) {
    using atlas::col;
    [[maybe_unused]] constexpr auto schema = atlas::make_schema<User, Post>();
#if ATLAS_CASE == valid
    (void)db.update<User>().set(&User::name, "x").where(col(&User::id) == 1).execute();
    (void)db.update<User>().where(col(&User::id) == 1).set(&User::name, "x").execute();
    (void)db.update<User>().set(&User::name, "x").all_rows().execute();
    (void)db.remove<User>().where(col(&User::id) == 1).execute();
    (void)db.remove<User>().all_rows().execute();
    (void)db.select(&User::name, &User::id).where(col(&User::id) > 3).order_by(&User::name).limit(2).all();
    (void)db.select(atlas::count()).from<User>().one();
    (void)db.select(atlas::all<User>(), &User::id).all();
    (void)db.select(&User::id).from<User>().all();
    (void)db.select<User, Post>().inner_join<Post>(col(&Post::user_id) == col(&User::id)).all();
    (void)db.select(&User::name, &Post::id)
        .from<User>()
        .where(col(&Post::id) > 1)
        .left_join<Post>(col(&Post::user_id) == col(&User::id))
        .order_by(&Post::id)
        .all();
    (void)db.select<User, first_user>().left_join<first_user>(col<first_user>(&User::id) == col(&User::id)).all();
    (void)db.select(atlas::all<User>(), atlas::count(&Post::id))
        .from<User>()
        .inner_join<Post>(col(&Post::user_id) == col(&User::id))
        .group_by(&User::id)
        .having(atlas::count(&Post::id) >= 5)
        .order_by(atlas::count(&Post::id).desc())
        .all();
    (void)db.select<UserPost>().from<User>().inner_join<Post>(col(&Post::user_id) == col(&User::id)).all();
    (void)db.select<UserPosts>()
        .from<User>()
        .left_join<Post>(col(&Post::user_id) == col(&User::id))
        .group_by(&User::id)
        .all();
    (void)db.select<OptionalName>().from<Post>().left_join<User>(col(&Post::user_id) == col(&User::id)).all();
    // A binding that would match another query is not an error until it is used.
    static_assert(atlas::mapped_view<WrongType> && atlas::mapped_view<PartlyBound>);
#elif ATLAS_CASE == update_without_filter
    (void)db.update<User>().set(&User::name, "x").execute();
#elif ATLAS_CASE == remove_without_filter
    (void)db.remove<User>().execute();
#elif ATLAS_CASE == where_after_all_rows
    (void)db.remove<User>().all_rows().where(col(&User::id) == 1).execute();
#elif ATLAS_CASE == all_rows_after_where
    (void)db.update<User>().set(&User::name, "x").where(col(&User::id) == 1).all_rows().execute();
#elif ATLAS_CASE == update_without_set
    (void)db.update<User>().where(col(&User::id) == 1).execute();
#elif ATLAS_CASE == filter_on_another_entity
    (void)db.remove<User>().where(col(&Post::id) == 1).execute();
#elif ATLAS_CASE == count_without_from
    (void)db.select(atlas::count()).all();
#elif ATLAS_CASE == several_entities_without_from
    (void)db.select(&User::id, &Post::id).all();
#elif ATLAS_CASE == aggregate_with_column
    (void)db.select(&User::name, atlas::count()).all();
#elif ATLAS_CASE == aggregate_in_where
    (void)db.select(&User::id).where(col(&User::id) > 1 && !(atlas::count(&User::id) > 1)).all();
#elif ATLAS_CASE == expression_of_another_entity
    (void)db.select(&User::id, &Post::id).from<User>().all();
#elif ATLAS_CASE == unjoined_entity
    (void)db.select<User, Post>().all();
#elif ATLAS_CASE == unjoined_tag
    (void)atlas::select(col<first_user>(&User::id)).from<User>().to_command(schema);
#elif ATLAS_CASE == order_by_another_entity
    (void)atlas::select(&User::id).from<User>().order_by(&Post::id).to_command(schema);
#elif ATLAS_CASE == on_names_a_later_join
    (void)atlas::select(&User::id)
        .from<User>()
        .inner_join<first_user>(col<first_user>(&User::id) == col(&Post::user_id))
        .inner_join<Post>(col(&Post::user_id) == col(&User::id))
        .to_command(schema);
#elif ATLAS_CASE == same_source_twice
    (void)atlas::select(&User::id).from<User>().inner_join<User>(col(&User::id) == 1).to_command(schema);
#elif ATLAS_CASE == same_tag_alias
    (void)atlas::select(col<first_user>(&User::id))
        .from<first_user>()
        .inner_join<second_user>(col<second_user>(&User::id) == col<first_user>(&User::id))
        .to_command(schema);
#elif ATLAS_CASE == from_without_selected_entity
    (void)db.select(&User::id).from<Post>().all();
#elif ATLAS_CASE == join_without_from
    (void)db.select(&User::id, &Post::id).inner_join<Post>(col(&Post::user_id) == col(&User::id));
#elif ATLAS_CASE == from_after_join
    (void)db.select(&User::id).inner_join<Post>(col(&Post::user_id) == col(&User::id)).from<User>();
#elif ATLAS_CASE == from_after_entities
    (void)db.select<User>().from<Post>();
#elif ATLAS_CASE == join_on_an_aggregate
    (void)db.select(&User::id).inner_join<Post>(atlas::count(&Post::id)).all();
#elif ATLAS_CASE == unsupported_expression
    (void)db.select(5).from<User>().all();
#elif ATLAS_CASE == entity_selected_twice
    (void)db.select<User, User>().all();
#elif ATLAS_CASE == aggregate_as_predicate
    (void)db.select(&User::id).where(atlas::count(&User::id)).all();
#elif ATLAS_CASE == aggregate_in_update_where
    (void)db.update<User>().set(&User::name, "x").where(atlas::count(&User::id) > 1).execute();
#elif ATLAS_CASE == aggregate_in_remove_where
    (void)db.remove<User>().where(atlas::count() > 1).execute();
#elif ATLAS_CASE == aggregate_in_on
    (void)db.select(&User::id).inner_join<Post>(atlas::count(&Post::id) == col(&User::id)).all();
#elif ATLAS_CASE == entity_with_aggregate
    (void)db.select(atlas::all<User>(), atlas::count()).all();
#elif ATLAS_CASE == having_without_group_by
    (void)db.select(atlas::count(&User::id)).having(atlas::count(&User::id) > 1).all();
#elif ATLAS_CASE == group_by_an_aggregate
    (void)db.select(&User::id).group_by(atlas::count(&User::id)).all();
#elif ATLAS_CASE == group_by_nothing
    (void)db.select(&User::id).group_by().all();
#elif ATLAS_CASE == group_by_another_entity
    (void)db.select(&User::id).group_by(&Post::id).all();
#elif ATLAS_CASE == having_on_another_entity
    (void)db.select(&User::id).group_by(&User::id).having(atlas::count(&Post::id) > 1).all();
#elif ATLAS_CASE == order_by_aggregate_of_another_entity
    (void)db.select(&User::id).group_by(&User::id).order_by(atlas::count(&Post::id)).all();
#elif ATLAS_CASE == group_by_without_from
    (void)db.select(atlas::count()).group_by(&User::name).all();
#elif ATLAS_CASE == aggregate_compared_with_optional
    (void)(atlas::max(&User::id) == std::optional<std::int64_t>{1});
#elif ATLAS_CASE == count_compared_with_floating
    (void)(atlas::count() > 2.5);
#elif ATLAS_CASE == view_member_bound_twice
    (void)db.select<TwiceBound>();
#elif ATLAS_CASE == view_member_not_bound
    (void)db.select<PartlyBound>();
#elif ATLAS_CASE == view_with_tuple_size
    (void)db.select<CustomSize>();
#elif ATLAS_CASE == entity_and_view
    (void)db.select<EntityAndView>();
#elif ATLAS_CASE == view_field_of_the_wrong_type
    (void)db.select<WrongType>().all();
#elif ATLAS_CASE == view_field_of_another_width
    (void)db.select<NarrowId>().all();
#elif ATLAS_CASE == view_optional_field_without_left_join
    (void)db.select<OptionalName>().all();
#elif ATLAS_CASE == view_required_field_from_left_join
    (void)db.select<UserPost>().from<User>().left_join<Post>(col(&Post::user_id) == col(&User::id)).all();
#elif ATLAS_CASE == view_field_of_a_whole_entity
    (void)atlas::field(&Whole::user, atlas::all<User>());
#elif ATLAS_CASE == view_without_fields
    (void)atlas::make_view<Whole>();
#elif ATLAS_CASE == view_field_of_another_struct
    (void)atlas::make_view<PartlyBound>(atlas::field(&TwiceBound::first, &User::name));
#elif ATLAS_CASE == view_without_default_constructor
    (void)db.select<NoDefault>();
#elif ATLAS_CASE == view_without_from
    (void)db.select<UserPost>().all();
#elif ATLAS_CASE == view_of_unjoined_entity
    (void)db.select<UserPost>().from<User>().all();
#elif ATLAS_CASE == view_mixing_aggregates
    (void)db.select<UserPosts>().from<User>().inner_join<Post>(col(&Post::user_id) == col(&User::id)).all();
#elif ATLAS_CASE == view_from_after_join
    (void)db.select<OptionalName>().inner_join<Post>(col(&Post::user_id) == col(&User::id)).from<User>();
#endif
}

} // namespace fixture
