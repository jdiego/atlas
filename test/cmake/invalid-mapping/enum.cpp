// Compiled once per case by check_invalid_mappings.cmake, with ATLAS_CASE set to
// one of the constants below. An enum without a fixed underlying type and without
// its own postgres_codec is refused, with the same message, wherever it is used.

#include "atlas/migrate/describe.hpp"
#include "atlas/pg/result.hpp"
#include "atlas/query/select.hpp"
#include "atlas/query/update.hpp"
#include "atlas/runtime/crud.hpp"
#include "atlas/schema/ddl.hpp"
#include "atlas/schema/mapping.hpp"

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

#define supported_enums 0
#define unfixed_enum_in_table_ddl 1
#define unfixed_enum_in_schema_ddl 2
#define unfixed_enum_in_describe 3
#define unfixed_enum_in_filter 4
#define unfixed_enum_in_assignment 5
#define unfixed_enum_in_insert 6
#define unfixed_enum_in_result 7
#define unfixed_optional_enum 8
#define unfixed_enum_with_only_a_type 9
#define unfixed_enum_with_only_a_type_in_describe 10

namespace fixture {

enum class scoped { a, b };
enum fixed : unsigned int { fixed_a, fixed_b };
enum with_codec { with_codec_a, with_codec_b };
enum plain { plain_a, plain_b };

struct Entity {
    std::int64_t id{};
    scoped first{};
    fixed second{};
    with_codec third{};
    plain unfixed{};
    std::optional<plain> maybe{};
};

constexpr auto atlas_mapping(Entity *) {
    using namespace atlas;
    const auto id = make_column("id", &Entity::id, primary_key());
#if ATLAS_CASE == supported_enums
    return make_table<Entity>("entities", id, make_column("first", &Entity::first),
                              make_column("second", &Entity::second), make_column("third", &Entity::third));
#elif ATLAS_CASE == unfixed_optional_enum
    return make_table<Entity>("entities", id, make_column("maybe", &Entity::maybe));
#else
    return make_table<Entity>("entities", id, make_column("unfixed", &Entity::unfixed));
#endif
}

} // namespace fixture

template <>
struct atlas::postgres_codec<fixture::with_codec> {
    static auto encode(fixture::with_codec) -> std::expected<std::optional<std::string>, pg::error> {
        return "a";
    }
    static auto decode(std::optional<std::string_view>) -> std::expected<fixture::with_codec, pg::error> {
        return fixture::with_codec_a;
    }
};
template <>
struct atlas::pg_type<fixture::with_codec> : atlas::pg_type<std::string> {};

#if ATLAS_CASE == unfixed_enum_with_only_a_type || ATLAS_CASE == unfixed_enum_with_only_a_type_in_describe
template <>
struct atlas::pg_type<fixture::plain> : atlas::pg_type<std::string> {};
#endif

constexpr auto mapping = atlas::mapping_of<fixture::Entity>();
constexpr auto schema = atlas::make_schema<fixture::Entity>();

#if ATLAS_CASE == supported_enums || ATLAS_CASE == unfixed_enum_in_table_ddl || ATLAS_CASE == unfixed_optional_enum ||  \
    ATLAS_CASE == unfixed_enum_with_only_a_type
auto table_ddl() {
    return atlas::create_table_sql(mapping);
}
#endif

#if ATLAS_CASE == supported_enums || ATLAS_CASE == unfixed_enum_in_schema_ddl
auto schema_ddl() {
    return atlas::create_schema_sql(schema);
}
#endif

#if ATLAS_CASE == supported_enums || ATLAS_CASE == unfixed_enum_in_describe ||                                          \
    ATLAS_CASE == unfixed_enum_with_only_a_type_in_describe
auto describe() {
    return atlas::migrate::describe(atlas::make_storage(mapping));
}
#endif

#if ATLAS_CASE == supported_enums
auto filter() {
    return atlas::select_all<fixture::Entity>()
        .where(atlas::col(&fixture::Entity::first) == fixture::scoped::a &&
               atlas::col(&fixture::Entity::second) == fixture::fixed_a &&
               atlas::col(&fixture::Entity::third) == fixture::with_codec_a)
        .to_command(schema);
}
#elif ATLAS_CASE == unfixed_enum_in_filter
auto filter() {
    return atlas::select_all<fixture::Entity>()
        .where(atlas::eq(&fixture::Entity::unfixed, fixture::plain_a))
        .to_command(schema);
}
#elif ATLAS_CASE == unfixed_enum_in_assignment
auto assign() {
    return atlas::update<fixture::Entity>().set(&fixture::Entity::unfixed, fixture::plain_a).to_command(schema);
}
#endif

#if ATLAS_CASE == supported_enums || ATLAS_CASE == unfixed_enum_in_insert
auto insert() {
    return atlas::detail::make_insert_command(fixture::Entity{});
}
#endif

#if ATLAS_CASE == supported_enums || ATLAS_CASE == unfixed_enum_in_result
auto read(const atlas::pg::result &result) {
    return atlas::decode_row(result, 0, mapping);
}
#endif
