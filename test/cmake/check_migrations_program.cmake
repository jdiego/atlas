# Runs a program built with atlas_add_migrations() as a person does, with no server
# available: make and check do not need one, and the others say that it is missing.
# ATLAS_NEXT_PROGRAM, if given, is the program after a change to the mapping.
file(REMOVE_RECURSE "${ATLAS_MIGRATIONS_DIRECTORY}")

function(run program expected_status expected_text)
    execute_process(
        COMMAND
            "${CMAKE_COMMAND}" -E env
            PGHOST=/nonexistent PGPORT=1 PGCONNECT_TIMEOUT=1
            "${program}" ${ARGN}
        RESULT_VARIABLE status
        OUTPUT_VARIABLE output
        ERROR_VARIABLE output
    )
    if(NOT status EQUAL expected_status)
        message(FATAL_ERROR "`${ARGN}` returned ${status}, not ${expected_status}:\n${output}")
    endif()
    string(FIND "${output}" "${expected_text}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "`${ARGN}` did not print \"${expected_text}\":\n${output}")
    endif()
endfunction()

function(expect_folders)
    file(GLOB folders RELATIVE "${ATLAS_MIGRATIONS_DIRECTORY}" "${ATLAS_MIGRATIONS_DIRECTORY}/*")
    list(SORT folders)
    if(NOT folders STREQUAL "${ARGN}")
        message(FATAL_ERROR "The directory has ${folders}, not ${ARGN}")
    endif()
endfunction()

run("${ATLAS_PROGRAM}" 2 "usage:")
run("${ATLAS_PROGRAM}" 1 "create table notes" check)
run("${ATLAS_PROGRAM}" 1 "does not exist" apply)
run("${ATLAS_PROGRAM}" 0 "0001_initial" make initial)
run("${ATLAS_PROGRAM}" 0 "match the mapping" check)
run("${ATLAS_PROGRAM}" 0 "nothing was written" make again)
expect_folders(0001_initial head)
run("${ATLAS_PROGRAM}" 1 "Error while connecting to the database" apply)
run("${ATLAS_PROGRAM}" 1 "Error while connecting to the database" plan)
run("${ATLAS_PROGRAM}" 1 "Error while connecting to the database" status)
run("${ATLAS_PROGRAM}" 1 "Error while connecting to the database" adopt 0001_initial)
run("${ATLAS_PROGRAM}" 1 "is not in the directory" adopt 0002_later)
run("${ATLAS_PROGRAM}" 1 "is not in the directory" apply --retry 0002_later)
run("${ATLAS_PROGRAM}" 2 "usage:" apply --lock-timeout soon)

if(ATLAS_NEXT_PROGRAM)
    run("${ATLAS_NEXT_PROGRAM}" 1 "add unique constraint notes_text_key" check)
    run("${ATLAS_NEXT_PROGRAM}" 0 "0002_unique_text" make unique_text)
    run("${ATLAS_NEXT_PROGRAM}" 0 "match the mapping" check)
    expect_folders(0001_initial 0002_unique_text head)
endif()

file(REMOVE_RECURSE "${ATLAS_MIGRATIONS_DIRECTORY}")
