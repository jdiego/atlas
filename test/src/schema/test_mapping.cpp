#include <boost/ut.hpp>

#include "atlas/schema/mapping.hpp"

#include <cstdint>
#include <string>
#include <type_traits>

namespace ut = boost::ut;

namespace mapping_fixture {

struct User {
    std::int64_t id{};
    std::string name{};
};

constexpr auto atlas_mapping(User *) {
    return atlas::make_table<User>(
        "users", atlas::make_column("id", &User::id, atlas::primary_key(), atlas::generated()),
        atlas::make_column("name", &User::name));
}

} // namespace mapping_fixture

ut::suite<"schema/mapping"> mapping_suite = [] {
    using namespace ut;
    using mapping_fixture::User;

    "mapping_of discovers the entity mapping through ADL"_test = [] {
        constexpr auto mapping = atlas::mapping_of<User>();

        static_assert(atlas::mapped_entity<User>);
        static_assert(std::is_same_v<typename decltype(mapping)::entity_type, User>);
        expect(mapping.name == "users");
    };

    "generated is retained as compile-time column metadata"_test = [] {
        constexpr auto mapping = atlas::mapping_of<User>();
        constexpr auto id = std::get<0>(mapping.columns);

        static_assert(decltype(id)::template has_constraint<atlas::primary_key_t>());
        static_assert(decltype(id)::template has_constraint<atlas::generated_t>());
    };

    "make_schema collects ADL mappings without runtime resources"_test = [] {
        constexpr auto schema = atlas::make_schema<User>();

        static_assert(decltype(schema)::table_count == 1);
        expect(schema.get_table<User>().name == "users");
    };
};
