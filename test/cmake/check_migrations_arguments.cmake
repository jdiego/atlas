# atlas_add_migrations() stops when an argument is missing or unknown. Without
# ATLAS_CALL this runs the calls, each in a process of its own.
if(ATLAS_CALL)
    include("${ATLAS_FUNCTION_FILE}")
    cmake_language(EVAL CODE "atlas_add_migrations(${ATLAS_CALL})")
    return()
endif()

function(expect_error expected call)
    execute_process(
        COMMAND
            "${CMAKE_COMMAND}"
            "-DATLAS_FUNCTION_FILE=${ATLAS_FUNCTION_FILE}"
            "-DATLAS_CALL=${call}"
            -P "${CMAKE_CURRENT_FUNCTION_LIST_FILE}"
        RESULT_VARIABLE status
        OUTPUT_VARIABLE output
        ERROR_VARIABLE output
    )
    if(status EQUAL 0 OR NOT output MATCHES "${expected}")
        message(FATAL_ERROR "`${call}` did not fail with \"${expected}\":\n${output}")
    endif()
endfunction()

expect_error("needs SCHEMA_HEADER" "app SCHEMA s DIRECTORY d")
expect_error("needs SCHEMA\n" "app SCHEMA_HEADER h DIRECTORY d")
expect_error("needs DIRECTORY" "app SCHEMA_HEADER h SCHEMA s")
expect_error("does not know: SOURCES a.cpp" "app SCHEMA_HEADER h SCHEMA s DIRECTORY d SOURCES a.cpp")
