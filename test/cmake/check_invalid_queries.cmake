# Proves that query mistakes are rejected at compile time with a readable message, and that the same translation unit
# compiles when the query is valid.
set(ATLAS_CASES_SOURCE "${CMAKE_CURRENT_LIST_DIR}/invalid-query/query.cpp")
include("${CMAKE_CURRENT_LIST_DIR}/compile_cases.cmake")

expect_accepted(valid)
expect_rejected(predicate_on_another_entity "Entity is not registered in this storage")
expect_rejected(floating_value_for_integer "an integer column cannot be compared with a floating-point value")
expect_rejected(bool_for_integer "bool can only be compared with bool")
expect_rejected(integer_for_bool "bool can only be compared with bool")
expect_rejected(text_for_bool "bool can only be compared with bool")
expect_rejected(null_literal "use is_null() or is_not_null()")
expect_rejected(optional_value "use is_null() or is_not_null()")
expect_rejected(columns_of_different_types "columns of different types cannot be compared")
expect_rejected(unrelated_value "the value does not convert to the column's type")
expect_rejected(like_on_integer "like() requires a text column")
expect_rejected(optional_values_in_list "comparable_with")
expect_rejected(column_on_the_right "operand")
expect_rejected(operator_with_floating_value "an integer column cannot be compared with a floating-point value")

report_cases()
