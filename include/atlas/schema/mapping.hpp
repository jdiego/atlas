#pragma once

#include "atlas/query/source.hpp"
#include "atlas/schema/storage.hpp"
#include "atlas/schema/validation.hpp"

#include <concepts>
#include <type_traits>

namespace atlas {

namespace detail {

// Establish ordinary lookup while leaving the entity namespace as the only
// place where a viable overload can be found through ADL.
void atlas_mapping() = delete;

template<typename Entity>
constexpr auto adl_mapping(Entity *entity) noexcept(noexcept(atlas_mapping(entity)))
    -> decltype(atlas_mapping(entity)) {
    return atlas_mapping(entity);
}

} // namespace detail

template<typename Entity>
concept mapped_entity = requires {
    detail::adl_mapping(static_cast<std::remove_cvref_t<Entity> *>(nullptr));
    requires is_table<decltype(detail::adl_mapping(static_cast<std::remove_cvref_t<Entity> *>(nullptr)))>;
    requires std::same_as<
        typename decltype(detail::adl_mapping(static_cast<std::remove_cvref_t<Entity> *>(nullptr)))::entity_type,
        std::remove_cvref_t<Entity>>;
};

template<typename Entity>
    requires mapped_entity<Entity>
[[nodiscard]] constexpr auto mapping_of() noexcept(
    noexcept(detail::adl_mapping(static_cast<std::remove_cvref_t<Entity> *>(nullptr)))) {
    using entity_type = std::remove_cvref_t<Entity>;
    using checks = detail::table_checks<decltype(detail::adl_mapping(static_cast<entity_type *>(nullptr)))>;

    // atlas::migrate::describe() repeats these checks at runtime, because
    // make_storage() skips them.
    static_assert(!detail::find_duplicate_column_name(detail::adl_mapping(static_cast<entity_type *>(nullptr))),
                  detail::duplicate_column_name_message(detail::adl_mapping(static_cast<entity_type *>(nullptr))));
    static_assert(!detail::find_duplicate_member(detail::adl_mapping(static_cast<entity_type *>(nullptr))),
                  detail::duplicate_member_message(detail::adl_mapping(static_cast<entity_type *>(nullptr))));
    static_assert(!checks::has_optional_primary_key,
                  "invalid atlas_mapping: a primary key cannot be std::optional");
    static_assert(checks::primary_key_count <= 1,
                  "invalid atlas_mapping: more than one primary_key(); composite keys are not supported yet");
    static_assert(checks::has_compatible_foreign_keys,
                  "invalid atlas_mapping: a foreign key must have the same type as the column it references");
    static_assert(checks::has_single_defaults, "invalid atlas_mapping: a column has more than one default_value()");
    static_assert(checks::has_compatible_defaults,
                  "invalid atlas_mapping: a default_value() must convert to the column's type");
    static_assert(!detail::has_out_of_range_default(detail::adl_mapping(static_cast<entity_type *>(nullptr))),
                  "invalid atlas_mapping: a default_value() is out of range for its column");

    return detail::adl_mapping(static_cast<entity_type *>(nullptr));
}

// What a query can read from: a mapped entity, or a table_instance of one.
template <typename Source>
concept mapped_source = mapped_entity<detail::source_entity_t<Source>>;

template<typename... Entities>
    requires(mapped_entity<Entities> && ...)
[[nodiscard]] constexpr auto make_schema() {
    // mapping_of() cannot check this: two entities that reference each other would
    // each need the other's mapping first.
    static_assert(detail::find_unmapped_reference(make_storage(mapping_of<Entities>()...)).empty(),
                  "invalid atlas_mapping: " + detail::find_unmapped_reference(make_storage(mapping_of<Entities>()...)));
    return make_storage(mapping_of<Entities>()...);
}

} // namespace atlas
