// Compiled once per case by check_invalid_queries.cmake, with ATLAS_CASE set to
// one of the constants below. Every case but `valid` must be rejected.

#include "atlas/query/select.hpp"
#include "atlas/schema/mapping.hpp"

#include <cstdint>

#define valid 0
#define predicate_on_another_entity 1

namespace fixture {

struct User {
    std::int64_t id{};
};

constexpr auto atlas_mapping(User *) {
    return atlas::make_table<User>("users", atlas::make_column("id", &User::id, atlas::primary_key()));
}

struct Post {
    std::int64_t id{};
};

constexpr auto atlas_mapping(Post *) {
    return atlas::make_table<Post>("posts", atlas::make_column("id", &Post::id, atlas::primary_key()));
}

[[nodiscard]] auto render() {
    constexpr auto schema = atlas::make_schema<User>();
#if ATLAS_CASE == valid
    return atlas::select_all<User>().where(atlas::eq(&User::id, std::int64_t{1})).to_command(schema);
#elif ATLAS_CASE == predicate_on_another_entity
    return atlas::select_all<User>().where(atlas::eq(&Post::id, std::int64_t{1})).to_command(schema);
#endif
}

} // namespace fixture

int main() {
    return fixture::render() ? 0 : 1;
}
