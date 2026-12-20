# Shared by the check_invalid_*.cmake scripts. Set ATLAS_CASES_SOURCE to a translation unit that selects its content with
# ATLAS_CASE, then call expect_accepted and expect_rejected, and finish with report_cases.
# ATLAS_DEPENDENCY_DIRS holds the include directories of Atlas's dependencies, separated by "|"; only a source that
# includes the runtime layer needs them.
set(failures "")
set(include_flags "-I${ATLAS_INCLUDE_DIR}")
string(REPLACE "|" ";" dependency_dirs "${ATLAS_DEPENDENCY_DIRS}")
foreach(dir IN LISTS dependency_dirs)
    # Naming the compiler's own directory would break the order in which it searches its headers.
    if(dir AND NOT dir STREQUAL "/usr/include")
        list(APPEND include_flags -isystem "${dir}")
    endif()
endforeach()

function(compile_case name)
    execute_process(
        COMMAND "${ATLAS_CXX_COMPILER}" -std=c++26 -fsyntax-only "-DATLAS_CASE=${name}" ${ATLAS_CASE_FLAGS} ${include_flags}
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
