// Compiled once per case by check_invalid_mappings.cmake, with ATLAS_CASE set to
// one of the constants below. The script says which cases must be rejected.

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
#define default_type 10
#define fractional_default 11
#define several_defaults 12
#define default_range 13
#define unresolved_reference 14
#define enum_codec_only 15
#define bare_value 16
#define unmapped_reference 17
#define unmapped_self_reference 18
#define reference_outside_the_schema 19

namespace fixture {

struct Owner {
    std::int64_t id{};
    std::int64_t unmapped{};
};

constexpr auto atlas_mapping(Owner *) {
    return atlas::make_table<Owner>("owners", atlas::make_column("id", &Owner::id, atlas::primary_key()));
}

struct Opaque {};

// Has no atlas_mapping.
struct Unmapped {
    std::int64_t id{};
};

enum class Color : std::int16_t { red };

struct Entity {
    std::int64_t id{};
    std::int64_t other{};
    std::int32_t narrow{};
    std::string name{};
    std::optional<std::int64_t> nullable{};
    Opaque opaque{};
    Color color{};
};

constexpr auto atlas_mapping(Entity *) {
    using namespace atlas;
    const auto id = make_column("id", &Entity::id, primary_key(), generated());
#if ATLAS_CASE == valid || ATLAS_CASE == fractional_key
    // A nullable foreign key may reference a non-nullable column.
    return make_table<Entity>("entities", id, make_column("name", &Entity::name, default_value("none")),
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
#elif ATLAS_CASE == default_type
    return make_table<Entity>("entities", id, make_column("name", &Entity::name, default_value(1)));
#elif ATLAS_CASE == fractional_default
    return make_table<Entity>("entities", id, make_column("other", &Entity::other, default_value(1.5)));
#elif ATLAS_CASE == several_defaults
    return make_table<Entity>("entities", id, make_column("other", &Entity::other, default_value(1), default_value(2)));
#elif ATLAS_CASE == default_range
    return make_table<Entity>("entities", id, make_column("narrow", &Entity::narrow, default_value(3'000'000'000)));
#elif ATLAS_CASE == unresolved_reference
    return make_table<Entity>("entities", id,
                              make_column("other", &Entity::other, references<Unmapped>(&Unmapped::id)));
#elif ATLAS_CASE == enum_codec_only
    return make_table<Entity>("entities", id, make_column("color", &Entity::color));
#elif ATLAS_CASE == bare_value
    return make_table<Entity>("entities", id, make_column("other", &Entity::other, 42));
#elif ATLAS_CASE == unmapped_reference || ATLAS_CASE == reference_outside_the_schema
    return make_table<Entity>("entities", id,
                              make_column("owner_id", &Entity::other, references<Owner>(&Owner::unmapped)));
#elif ATLAS_CASE == unmapped_self_reference
    return make_table<Entity>("entities", id,
                              make_column("other", &Entity::other, references<Entity>(&Entity::nullable)));
#endif
}

} // namespace fixture

#if ATLAS_CASE == enum_codec_only
// Stores the enum as text, which the default column type would not match.
template <>
struct atlas::postgres_codec<fixture::Color> {
    static auto encode(fixture::Color) -> std::expected<std::optional<std::string>, pg::error> {
        return "red";
    }
    static auto decode(std::optional<std::string_view>) -> std::expected<fixture::Color, pg::error> {
        return fixture::Color::red;
    }
};
#endif

constexpr auto mapping = atlas::mapping_of<fixture::Entity>();

#if ATLAS_CASE == valid || ATLAS_CASE == unmapped_reference
constexpr auto schema = atlas::make_schema<fixture::Entity, fixture::Owner>();
#elif ATLAS_CASE == unmapped_self_reference || ATLAS_CASE == reference_outside_the_schema
constexpr auto schema = atlas::make_schema<fixture::Entity>();
#endif

#if ATLAS_CASE == valid || ATLAS_CASE == generated_type || ATLAS_CASE == unresolved_reference ||                       \
    ATLAS_CASE == enum_codec_only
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
