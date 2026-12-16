# Shared by the check_invalid_*.cmake scripts. Set ATLAS_CASES_SOURCE to a translation unit that selects its content with
# ATLAS_CASE, then call expect_accepted and expect_rejected, and finish with report_cases.
set(failures "")

function(compile_case name)
    execute_process(
        COMMAND "${ATLAS_CXX_COMPILER}" -std=c++23 -fsyntax-only "-DATLAS_CASE=${name}" "-I${ATLAS_INCLUDE_DIR}"
                "${ATLAS_CASES_SOURCE}"
        RESULT_VARIABLE result
        ERROR_VARIABLE errors
        OUTPUT_VARIABLE errors
    )
    set(result "${result}" PARENT_SCOPE)
    set(errors "${errors}" PARENT_SCOPE)
endfunction()

function(expect_accepted name)
    compile_case(${name})
    if(NOT result EQUAL 0)
        string(APPEND failures "${name}: rejected, but should have compiled:\n${errors}\n")
    endif()
    set(failures "${failures}" PARENT_SCOPE)
endfunction()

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

macro(report_cases)
    if(failures)
        message(FATAL_ERROR "${failures}")
    endif()
endmacro()
