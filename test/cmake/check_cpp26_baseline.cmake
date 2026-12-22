# Proves that the public headers stop a compiler without C++26 structured binding packs with the SPEC-0008 message, and
# compile on one that has them. Redefining __cpp_structured_bindings to its C++17 value stands in for an older compiler.
set(ATLAS_CASES_SOURCE "${CMAKE_CURRENT_LIST_DIR}/baseline/headers.cpp")
include("${CMAKE_CURRENT_LIST_DIR}/compile_cases.cmake")

expect_accepted(baseline_all)

set(ATLAS_CASE_FLAGS -U__cpp_structured_bindings -D__cpp_structured_bindings=201606L)
set(message "Atlas requires a C++26 compiler with structured binding packs")
foreach(
    header IN
    ITEMS type_utils
          pg_error
          pg_types
          sql_command
          query_source
          schema_constraints
          schema_identifier
          schema_type_traits
)
    expect_rejected(baseline_${header} "${message}")
endforeach()

report_cases()
