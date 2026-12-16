# Proves that mapping mistakes are rejected at compile time with a readable message, and that the same translation unit
# compiles when the mapping is valid.
function(compile_case name)
    execute_process(
        COMMAND "${ATLAS_CXX_COMPILER}" -std=c++23 -fsyntax-only "-DATLAS_CASE=${name}" "-I${ATLAS_INCLUDE_DIR}"
                "${CMAKE_CURRENT_LIST_DIR}/invalid-mapping/mapping.cpp"
        RESULT_VARIABLE result
        ERROR_VARIABLE errors
        OUTPUT_VARIABLE errors
    )
    set(result "${result}" PARENT_SCOPE)
    set(errors "${errors}" PARENT_SCOPE)
endfunction()

set(failures "")

compile_case(valid)
if(NOT result EQUAL 0)
    string(APPEND failures "the valid mapping was rejected:\n${errors}\n")
endif()

function(expect_rejected name message)
    compile_case(${name})
    string(FIND "${errors}" "${message}" position)
    if(result EQUAL 0)
        string(APPEND failures "${name}: compiled, but should have been rejected\n")
    elseif(position EQUAL -1)
        string(APPEND failures "${name}: rejected without \"${message}\":\n${errors}\n")
    endif()
    set(failures "${failures}" PARENT_SCOPE)
endfunction()

expect_rejected(duplicate_column "two columns share the same name")
expect_rejected(duplicate_member "a member is mapped to more than one column")
expect_rejected(optional_primary_key "a primary key cannot be std::optional")
expect_rejected(several_primary_keys "more than one primary_key()")
expect_rejected(foreign_key_type "a foreign key must have the same type as the column it references")
expect_rejected(generated_type "a generated column without a default_value() must be")
expect_rejected(missing_primary_key "find requires an entity mapping with exactly one primary key")
expect_rejected(unsupported_member "mapped member type has no PostgreSQL parameter codec")
expect_rejected(fractional_key "primary-key argument would be narrowed")

if(failures)
    message(FATAL_ERROR "${failures}")
endif()
