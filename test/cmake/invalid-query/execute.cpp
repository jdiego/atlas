// Compiled once per case by check_invalid_queries.cmake, with ATLAS_CASE set to
// one of the constants below. Every case but `valid` must be rejected.

#include "atlas/runtime/session.hpp"

#include <cstdint>
#include <string>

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
#define entity_in_a_list 12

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
};

constexpr auto atlas_mapping(Post *) {
    return atlas::make_table<Post>("posts", atlas::make_column("id", &Post::id, atlas::primary_key()));
}

[[maybe_unused]] void run(atlas::session &db) {
    using atlas::col;
#if ATLAS_CASE == valid
    (void)db.update<User>().set(&User::name, "x").where(col(&User::id) == 1).execute();
    (void)db.update<User>().where(col(&User::id) == 1).set(&User::name, "x").execute();
    (void)db.update<User>().set(&User::name, "x").all_rows().execute();
    (void)db.remove<User>().where(col(&User::id) == 1).execute();
    (void)db.remove<User>().all_rows().execute();
    (void)db.select(&User::name, &User::id).where(col(&User::id) > 3).order_by(&User::name).limit(2).all();
    (void)db.select(atlas::count()).from<User>().one();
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
    (void)db.select(&User::id).where(atlas::count(&User::id)).all();
#elif ATLAS_CASE == expression_of_another_entity
    (void)db.select(&User::id, &Post::id).from<User>().all();
#elif ATLAS_CASE == entity_in_a_list
    (void)db.select(atlas::all<User>(), &User::id).all();
#endif
}

} // namespace fixture
