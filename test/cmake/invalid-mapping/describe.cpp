// Compiled once per case by check_invalid_mappings.cmake, with ATLAS_CASE set to
// one of the constants below. describe() returns an error for most mistakes in a
// mapping; these are the ones it refuses to compile, as create_schema_sql() does.

#include "atlas/migrate/describe.hpp"

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

#define described 0
#define described_generated_type 1
#define described_unregistered_reference 2
#define described_enum_codec_only 3

namespace fixture {

enum class Color : std::int16_t { red };

struct Owner {
    std::int64_t id{};
};

struct Entity {
    std::int64_t id{};
    std::string name{};
    std::int64_t owner_id{};
    Color color{};
};

} // namespace fixture

#if ATLAS_CASE == described_enum_codec_only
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

auto describe() {
    using namespace atlas;
    using fixture::Entity;
    using fixture::Owner;

    const auto id = make_column("id", &Entity::id, primary_key(), generated());
#if ATLAS_CASE == described_generated_type
    return migrate::describe(
        make_storage(make_table<Entity>("entities", id, make_column("name", &Entity::name, generated()))));
#else
    const auto entities =
        make_table<Entity>("entities", id, make_column("owner_id", &Entity::owner_id, references<Owner>(&Owner::id)),
                           make_column("color", &Entity::color));
#if ATLAS_CASE == described_unregistered_reference
    return migrate::describe(make_storage(entities));
#else
    return migrate::describe(make_storage(entities, make_table<Owner>("owners", make_column("id", &Owner::id))));
#endif
#endif
}
