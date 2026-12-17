# Proves that query mistakes are rejected at compile time with a readable message, and that the same translation unit
# compiles when the query is valid.
set(ATLAS_CASES_SOURCE "${CMAKE_CURRENT_LIST_DIR}/invalid-query/query.cpp")
include("${CMAKE_CURRENT_LIST_DIR}/compile_cases.cmake")

expect_accepted(valid)
expect_rejected(predicate_on_another_entity "Entity is not registered in this storage")

report_cases()
