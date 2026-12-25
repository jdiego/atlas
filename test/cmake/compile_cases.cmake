# Shared by the check_invalid_*.cmake scripts. Set ATLAS_CASES_SOURCE to a translation unit that selects its content with
# ATLAS_CASE, then call expect_accepted and expect_rejected, and finish with report_cases.
# ATLAS_DEPENDENCY_DIRS holds the include directories of Atlas's dependencies, separated by "|"; only a source that
# includes the runtime layer needs them.
#
# With ATLAS_CASE_JOBS above 1, the calling script only counts its cases. report_cases then runs the script again in that
# many processes, each with its own ATLAS_CASE_WORKER number. Worker n compiles every case whose position leaves the
# remainder n, and writes how many it compiled and what failed to a file in ATLAS_CASES_BINARY_DIR.
if(NOT DEFINED ATLAS_CASE_JOBS)
    set(ATLAS_CASE_JOBS 1)
endif()
if(NOT ATLAS_CASE_JOBS MATCHES "^[1-9][0-9]*$")
    message(FATAL_ERROR "ATLAS_CASE_JOBS must be a positive integer")
endif()

set(failures "")
set(cases_seen 0)
set(cases_compiled 0)
set(include_flags "-I${ATLAS_INCLUDE_DIR}")
string(REPLACE "|" ";" dependency_dirs "${ATLAS_DEPENDENCY_DIRS}")
foreach(dir IN LISTS dependency_dirs)
    # Naming the compiler's own directory would break the order in which it searches its headers.
    if(dir AND NOT dir STREQUAL "/usr/include")
        list(APPEND include_flags -isystem "${dir}")
    endif()
endforeach()

# Counts a case, and sets case_is_mine to whether this process compiles it.
macro(next_case)
    math(EXPR case_owner "${cases_seen} % ${ATLAS_CASE_JOBS}")
    math(EXPR cases_seen "${cases_seen} + 1")
    set(cases_seen "${cases_seen}" PARENT_SCOPE)
    set(case_is_mine FALSE)
    if(ATLAS_CASE_JOBS EQUAL 1 OR "${ATLAS_CASE_WORKER}" STREQUAL "${case_owner}")
        set(case_is_mine TRUE)
        math(EXPR cases_compiled "${cases_compiled} + 1")
        set(cases_compiled "${cases_compiled}" PARENT_SCOPE)
    endif()
endmacro()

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
    next_case()
    if(NOT case_is_mine)
        return()
    endif()
    compile_case(${name})
    if(NOT result EQUAL 0)
        string(APPEND failures "${name}: rejected, but should have compiled:\n${errors}\n")
    endif()
    set(failures "${failures}" PARENT_SCOPE)
endfunction()

function(expect_rejected name message)
    next_case()
    if(NOT case_is_mine)
        return()
    endif()
    compile_case(${name})
    string(FIND "${errors}" "${message}" position)
    if(result EQUAL 0)
        string(APPEND failures "${name}: compiled, but should have been rejected\n")
    elseif(position EQUAL -1)
        string(APPEND failures "${name}: rejected without \"${message}\":\n${errors}\n")
    endif()
    set(failures "${failures}" PARENT_SCOPE)
endfunction()

# Sets failures to what every worker reports. A worker that stops early, or a case that no worker compiled, is a failure.
function(run_workers)
    get_filename_component(script_name "${CMAKE_SCRIPT_MODE_FILE}" NAME_WE)
    file(MAKE_DIRECTORY "${ATLAS_CASES_BINARY_DIR}")
    math(EXPR last_worker "${ATLAS_CASE_JOBS} - 1")
    set(commands "")
    foreach(worker RANGE ${last_worker})
        set(report "${ATLAS_CASES_BINARY_DIR}/${script_name}-${worker}.txt")
        file(REMOVE "${report}")
        list(
            APPEND
            commands
            COMMAND
            "${CMAKE_COMMAND}"
            "-DATLAS_CXX_COMPILER=${ATLAS_CXX_COMPILER}"
            "-DATLAS_INCLUDE_DIR=${ATLAS_INCLUDE_DIR}"
            "-DATLAS_DEPENDENCY_DIRS=${ATLAS_DEPENDENCY_DIRS}"
            "-DATLAS_CASE_JOBS=${ATLAS_CASE_JOBS}"
            "-DATLAS_CASE_WORKER=${worker}"
            "-DATLAS_CASE_REPORT=${report}"
            -P
            "${CMAKE_SCRIPT_MODE_FILE}"
        )
    endforeach()

    # execute_process starts all of its commands at the same time.
    execute_process(${commands} OUTPUT_VARIABLE output ERROR_VARIABLE output)

    set(compiled 0)
    foreach(worker RANGE ${last_worker})
        set(report "${ATLAS_CASES_BINARY_DIR}/${script_name}-${worker}.txt")
        if(EXISTS "${report}")
            file(READ "${report}" contents)
            string(REGEX MATCH "^[0-9]+" count "${contents}")
            math(EXPR compiled "${compiled} + ${count}")
            string(REGEX REPLACE "^[0-9]+\n" "" contents "${contents}")
            string(APPEND failures "${contents}")
        endif()
    endforeach()
    if(NOT compiled EQUAL cases_seen)
        string(APPEND failures "only ${compiled} of ${cases_seen} cases were compiled:\n${output}\n")
    endif()
    set(failures "${failures}" PARENT_SCOPE)
endfunction()

macro(report_cases)
    if(DEFINED ATLAS_CASE_WORKER)
        file(WRITE "${ATLAS_CASE_REPORT}" "${cases_compiled}\n${failures}")
    else()
        if(ATLAS_CASE_JOBS GREATER 1)
            run_workers()
        endif()
        if(failures)
            message(FATAL_ERROR "${failures}")
        endif()
        message(STATUS "${cases_seen} cases checked")
    endif()
endmacro()
