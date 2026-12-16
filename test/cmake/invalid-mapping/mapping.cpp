// Compiled once per case by check_invalid_mappings.cmake, with ATLAS_CASE set to
// one of the constants below. Every case but `valid` must be rejected.

#include "atlas/schema/mapping.hpp"
#include "atlas/runtime/crud.hpp"
#include "atlas/schema/ddl.hpp"

#include <cstdint>
#include <optional>
#include <string>

#define valid 0
#define duplicate_column 1
#define duplicate_member 2
#define optional_primary_key 3
#define several_primary_keys 4
#define foreign_key_type 5
#define generated_type 6
#define missing_primary_key 7
#define unsupported_member 8
#define fractional_key 9

namespace fixture {

struct Owner {
    std::int64_t id{};
};

constexpr auto atlas_mapping(Owner *) {
    return atlas::make_table<Owner>("owners", atlas::make_column("id", &Owner::id, atlas::primary_key()));
}

struct Opaque {};

struct Entity {
    std::int64_t id{};
    std::int64_t other{};
    std::int32_t narrow{};
    std::string name{};
    std::optional<std::int64_t> nullable{};
    Opaque opaque{};
};

constexpr auto atlas_mapping(Entity *) {
    using namespace atlas;
    const auto id = make_column("id", &Entity::id, primary_key(), generated());
#if ATLAS_CASE == valid || ATLAS_CASE == fractional_key
    // A nullable foreign key may reference a non-nullable column.
    return make_table<Entity>("entities", id, make_column("name", &Entity::name),
                              make_column("owner_id", &Entity::nullable, references<Owner>(&Owner::id)));
#elif ATLAS_CASE == duplicate_column
    return make_table<Entity>("entities", id, make_column("name", &Entity::name), make_column("name", &Entity::other));
#elif ATLAS_CASE == duplicate_member
    return make_table<Entity>("entities", id, make_column("other", &Entity::other),
                              make_column("again", &Entity::other));
#elif ATLAS_CASE == optional_primary_key
    return make_table<Entity>("entities", make_column("id", &Entity::nullable, primary_key()));
#elif ATLAS_CASE == several_primary_keys
    return make_table<Entity>("entities", id, make_column("other", &Entity::other, primary_key()));
#elif ATLAS_CASE == foreign_key_type
    return make_table<Entity>("entities", id, make_column("owner_id", &Entity::narrow, references<Owner>(&Owner::id)));
#elif ATLAS_CASE == generated_type
    return make_table<Entity>("entities", id, make_column("name", &Entity::name, generated()));
#elif ATLAS_CASE == missing_primary_key
    return make_table<Entity>("entities", make_column("name", &Entity::name));
#elif ATLAS_CASE == unsupported_member
    return make_table<Entity>("entities", id, make_column("opaque", &Entity::opaque));
#endif
}

} // namespace fixture

constexpr auto mapping = atlas::mapping_of<fixture::Entity>();

#if ATLAS_CASE == valid || ATLAS_CASE == generated_type
auto ddl() -> std::string {
    return atlas::create_table_sql(mapping);
}
#endif

#if ATLAS_CASE == valid || ATLAS_CASE == missing_primary_key
auto find() {
    return atlas::detail::make_find_command<fixture::Entity>(std::int64_t{1});
}
#endif

#if ATLAS_CASE == valid || ATLAS_CASE == unsupported_member
auto insert() {
    return atlas::detail::make_insert_command(fixture::Entity{});
}
#endif

#if ATLAS_CASE == fractional_key
auto find_fractional() {
    return atlas::detail::make_find_command<fixture::Entity>(1.5);
}
#endif
