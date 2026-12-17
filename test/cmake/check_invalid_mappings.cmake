# Proves that mapping mistakes are rejected at compile time with a readable message, and that the same translation unit
# compiles when the mapping is valid.
set(ATLAS_CASES_SOURCE "${CMAKE_CURRENT_LIST_DIR}/invalid-mapping/mapping.cpp")
include("${CMAKE_CURRENT_LIST_DIR}/compile_cases.cmake")

expect_accepted(valid)
expect_rejected(duplicate_column "two columns share the same name")
expect_rejected(duplicate_member "a member is mapped to more than one column")
expect_rejected(optional_primary_key "a primary key cannot be std::optional")
expect_rejected(several_primary_keys "more than one primary_key()")
expect_rejected(foreign_key_type "a foreign key must have the same type as the column it references")
expect_rejected(generated_type "a generated column without a default_value() must be")
expect_rejected(missing_primary_key "find requires an entity mapping with exactly one primary key")
expect_rejected(unsupported_member "mapped member type has no PostgreSQL parameter codec")
expect_rejected(fractional_key "primary-key argument would be narrowed")

report_cases()
