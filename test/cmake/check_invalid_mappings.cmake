# Proves that mapping mistakes are rejected at compile time with a readable message, and that the same translation unit
# compiles when the mapping is valid.
set(ATLAS_CASES_SOURCE "${CMAKE_CURRENT_LIST_DIR}/invalid-mapping/mapping.cpp")
include("${CMAKE_CURRENT_LIST_DIR}/compile_cases.cmake")

expect_accepted(valid)
expect_accepted(reference_outside_the_schema)
expect_rejected(bare_value "is_constraint")
expect_rejected(duplicate_column [[two columns share the same name: "name" in table "entities"]])
expect_rejected(duplicate_member [[a member is mapped to more than one column: "other" and "again" in table "entities"]])
expect_rejected(optional_primary_key "a primary key cannot be std::optional")
expect_rejected(several_primary_keys "more than one primary_key()")
expect_rejected(foreign_key_type "a foreign key must have the same type as the column it references")
expect_rejected(generated_type "a generated column without a default_value() must be")
expect_rejected(missing_primary_key "find requires an entity mapping with exactly one primary key")
expect_rejected(unsupported_member "mapped member type has no PostgreSQL parameter codec")
expect_rejected(fractional_key "primary-key argument would be narrowed")
expect_rejected(default_type "a default_value() must convert to the column's type")
expect_rejected(fractional_default "a default_value() must convert to the column's type")
expect_rejected(several_defaults "a column has more than one default_value()")
expect_rejected(default_range "a default_value() is out of range for its column")
expect_rejected(unresolved_reference "pass a storage that registers the referenced entity")
expect_rejected(enum_codec_only "an enum with its own postgres_codec also needs its own pg_type")
expect_rejected(
    unmapped_reference
    [[column "owner_id" of table "entities": its foreign key references a member that table "owners" does not map]]
)
expect_rejected(
    unmapped_self_reference
    [[column "other" of table "entities": its foreign key references a member that table "entities" does not map]]
)

set(ATLAS_CASES_SOURCE "${CMAKE_CURRENT_LIST_DIR}/invalid-mapping/describe.cpp")
expect_accepted(described)
expect_rejected(described_generated_type "a generated column without a default_value() must be")
expect_rejected(described_unregistered_reference "Entity is not registered in this storage.")
expect_rejected(described_enum_codec_only "an enum with its own postgres_codec also needs its own pg_type")

set(ATLAS_CASES_SOURCE "${CMAKE_CURRENT_LIST_DIR}/invalid-mapping/enum.cpp")
set(unfixed_enum_message
    "declare the underlying type of the enum, as in `enum status : int`, or specialize postgres_codec for it"
)
expect_accepted(supported_enums)
expect_rejected(unfixed_enum_in_table_ddl "${unfixed_enum_message}")
expect_rejected(unfixed_enum_in_schema_ddl "${unfixed_enum_message}")
expect_rejected(unfixed_enum_in_describe "${unfixed_enum_message}")
expect_rejected(unfixed_enum_in_filter "${unfixed_enum_message}")
expect_rejected(unfixed_enum_in_assignment "${unfixed_enum_message}")
expect_rejected(unfixed_enum_in_insert "${unfixed_enum_message}")
expect_rejected(unfixed_enum_in_result "${unfixed_enum_message}")
expect_rejected(unfixed_optional_enum "${unfixed_enum_message}")
expect_rejected(unfixed_enum_with_only_a_type "${unfixed_enum_message}")
expect_rejected(unfixed_enum_with_only_a_type_in_describe "${unfixed_enum_message}")

report_cases()
