// Compiled once per case by check_invalid_queries.cmake, with ATLAS_CASE set to
// one of the constants below. Every case but `valid` must be rejected.

#include "atlas/query/insert.hpp"
#include "atlas/query/select.hpp"
#include "atlas/query/update.hpp"
#include "atlas/schema/mapping.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#define valid 0
#define predicate_on_another_entity 1
#define floating_value_for_integer 2
#define bool_for_integer 3
#define integer_for_bool 4
#define text_for_bool 5
#define null_literal 6
#define optional_value 7
#define columns_of_different_types 8
#define unrelated_value 9
#define like_on_integer 10
#define optional_values_in_list 11
#define column_on_the_right 12
#define operator_with_floating_value 13
#define null_for_required_column 14
#define optional_for_required_column 15
#define floating_assignment_to_integer 16
#define assignment_from_another_entity 17
#define character_for_integer 18
#define text_as_integer_list 19
#define sum_of_text 20
#define average_of_flag 21
#define sum_of_optional_text 22
#define insert_floating_for_integer 23
#define insert_null_for_required_column 24
#define insert_member_as_value 25
#define insert_column_as_value 26
#define insert_set_after_value 27
#define insert_value_after_set 28
#define insert_value_twice 29

namespace fixture {

struct User {
    std::int64_t id{};
    std::int32_t age{};
    bool active{};
    std::string name{};
    std::optional<std::string> email{};
};

constexpr auto atlas_mapping(User *) {
    return atlas::make_table<User>("users", atlas::make_column("id", &User::id, atlas::primary_key()),
                                   atlas::make_column("age", &User::age), atlas::make_column("active", &User::active),
                                   atlas::make_column("name", &User::name), atlas::make_column("email", &User::email));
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
#elif ATLAS_CASE == floating_value_for_integer
    return atlas::select_all<User>().where(atlas::eq(&User::age, 3.7)).to_command(schema);
#elif ATLAS_CASE == bool_for_integer
    return atlas::select_all<User>().where(atlas::eq(&User::age, true)).to_command(schema);
#elif ATLAS_CASE == integer_for_bool
    return atlas::select_all<User>().where(atlas::eq(&User::active, 1)).to_command(schema);
#elif ATLAS_CASE == text_for_bool
    return atlas::select_all<User>().where(atlas::eq(&User::active, "t")).to_command(schema);
#elif ATLAS_CASE == null_literal
    return atlas::select_all<User>().where(atlas::eq(&User::email, std::nullopt)).to_command(schema);
#elif ATLAS_CASE == optional_value
    return atlas::select_all<User>().where(atlas::eq(&User::email, std::optional<std::string>{"x"})).to_command(schema);
#elif ATLAS_CASE == columns_of_different_types
    return atlas::select_all<User>().where(atlas::eq(&User::age, &User::id)).to_command(schema);
#elif ATLAS_CASE == unrelated_value
    return atlas::select_all<User>().where(atlas::eq(&User::name, 5)).to_command(schema);
#elif ATLAS_CASE == like_on_integer
    return atlas::select_all<User>().where(atlas::like(&User::age, "1%")).to_command(schema);
#elif ATLAS_CASE == optional_values_in_list
    return atlas::select_all<User>()
        .where(atlas::in(&User::email, std::vector<std::optional<std::string>>{"x"}))
        .to_command(schema);
#elif ATLAS_CASE == column_on_the_right
    return atlas::select_all<User>().where(42 == atlas::col(&User::age)).to_command(schema);
#elif ATLAS_CASE == operator_with_floating_value
    return atlas::select_all<User>().where(atlas::col(&User::age) == 3.7).to_command(schema);
#elif ATLAS_CASE == null_for_required_column
    return atlas::update<User>().set(&User::name, std::nullopt).to_command(schema);
#elif ATLAS_CASE == optional_for_required_column
    return atlas::update<User>().set(&User::name, std::optional<std::string>{"x"}).to_command(schema);
#elif ATLAS_CASE == floating_assignment_to_integer
    return atlas::update<User>().set(&User::age, 3.7).to_command(schema);
#elif ATLAS_CASE == assignment_from_another_entity
    return atlas::update<User>().set(&User::id, &Post::id).to_command(schema);
#elif ATLAS_CASE == character_for_integer
    return atlas::select_all<User>().where(atlas::col(&User::age) == '7').to_command(schema);
#elif ATLAS_CASE == text_as_integer_list
    return atlas::select_all<User>().where(atlas::col(&User::age).in("123")).to_command(schema);
#elif ATLAS_CASE == sum_of_text
    return atlas::select(atlas::sum(&User::name)).from<User>().to_command(schema);
#elif ATLAS_CASE == average_of_flag
    return atlas::select(atlas::avg(&User::active)).from<User>().to_command(schema);
#elif ATLAS_CASE == sum_of_optional_text
    return atlas::select(atlas::sum(atlas::col(&User::email))).from<User>().to_command(schema);
#elif ATLAS_CASE == insert_floating_for_integer
    return atlas::insert<User>().set(&User::age, 3.9).to_command(schema);
#elif ATLAS_CASE == insert_null_for_required_column
    return atlas::insert<User>().set(&User::name, std::nullopt).to_command(schema);
#elif ATLAS_CASE == insert_member_as_value
    return atlas::insert<User>().set(&User::name, &User::email).to_command(schema);
#elif ATLAS_CASE == insert_column_as_value
    return atlas::insert<User>().set(&User::id, atlas::col(&User::id)).to_command(schema);
#elif ATLAS_CASE == insert_set_after_value
    return atlas::insert<User>().value(User{}).set(&User::age, 3).to_command(schema);
#elif ATLAS_CASE == insert_value_after_set
    return atlas::insert<User>().set(&User::age, 3).value(User{}).to_command(schema);
#elif ATLAS_CASE == insert_value_twice
    return atlas::insert<User>().value(User{}).value(User{}).to_command(schema);
#endif
}

} // namespace fixture

int main() {
    return fixture::render() ? 0 : 1;
}
