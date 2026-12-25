cmake_minimum_required(VERSION 3.30...4.2)

set(MODULE_NAME atlas)
set(TEST_SUITE atlas_test_suite)

project(${TEST_SUITE} LANGUAGES CXX)

# ######################################################################################################################
# Options
# ######################################################################################################################
option(TEST_USE_INSTALLED_VERSION "Test the version found by find_package" OFF)
option(CPM_USE_LOCAL_PACKAGES "Always try to use `find_package` to get dependencies" TRUE)


include(../cmake/Utils.cmake)
include(../cmake/PackageProject.cmake)
# ######################################################################################################################
# Dependencies
# ######################################################################################################################
include(../cmake/CPM.cmake)

CPMAddPackage(
    NAME ut
    GITHUB_REPOSITORY boost-ext/ut
    VERSION  2.3.1
)

CPMAddPackage("gh:TheLartians/Format.cmake@1.8.1")

if(TEST_USE_INSTALLED_VERSION)
    find_package(${MODULE_NAME} REQUIRED)
elseif(NOT TARGET ${MODULE_NAME})
    # When invoked standalone; when used via add_subdirectory the target already exists
    CPMAddPackage(NAME ${MODULE_NAME} SOURCE_DIR ${CMAKE_CURRENT_LIST_DIR}/.. FORCE ON)
endif()

# ######################################################################################################################
# Adding unit test files
# ######################################################################################################################
file(GLOB_RECURSE TEST_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp
     ${CMAKE_CURRENT_SOURCE_DIR}/async/*.cpp)
verbose_message("Adding ${TEST_SOURCES} to ${TEST_SUITE} test suite.")

# ######################################################################################################################
# Create binary
# ######################################################################################################################
add_executable(${TEST_SUITE} ${TEST_SOURCES})
#add_dependencies(${TEST_SUITE} ${MODULE_NAME})


get_target_property(ut_include_dirs Boost::ut INTERFACE_INCLUDE_DIRECTORIES)
target_include_directories(${TEST_SUITE} PRIVATE ${ut_SOURCE_DIR}/include ${CMAKE_CURRENT_LIST_DIR}/../src)
target_link_libraries(${TEST_SUITE} PRIVATE Boost::ut ${MODULE_NAME}::${MODULE_NAME} ${MODULE_NAME}::migrate PkgConfig::ATLAS_LIBPQ)


target_compile_features(${TEST_SUITE} PRIVATE cxx_std_26)

# Disable Boost.UT C++20 modules (CI compilers may enable modules automatically)
target_compile_definitions(${TEST_SUITE} PRIVATE BOOST_UT_DISABLE_MODULE)

# Where the tests find the files they compare with.
target_compile_definitions(${TEST_SUITE} PRIVATE ATLAS_TEST_DATA_DIR="${CMAKE_CURRENT_LIST_DIR}/data")

# The tests of generated migrations also run them with psql, as SPEC-0010 says, and skip that without one.
find_program(ATLAS_TEST_PSQL_EXECUTABLE psql HINTS "${ATLAS_LIBPQ_PREFIX}/bin")
target_compile_definitions(
    ${TEST_SUITE} PRIVATE ATLAS_TEST_PSQL="$<$<BOOL:${ATLAS_TEST_PSQL_EXECUTABLE}>:${ATLAS_TEST_PSQL_EXECUTABLE}>"
)

# Programs built with atlas_add_migrations(), as a project that uses Atlas builds one. The second has a change in the
# mapping, and both use the same directory.
set(migrations_directory "${CMAKE_CURRENT_BINARY_DIR}/migrations program")
atlas_add_migrations(
    atlas_test_migrations
    SCHEMA_HEADER cmake/migrations-program/schema.hpp
    SCHEMA migrations_program::schema
    DIRECTORY "${migrations_directory}"
)
atlas_add_migrations(
    atlas_test_next_migrations
    SCHEMA_HEADER cmake/migrations-program/schema.hpp
    SCHEMA migrations_program::next_schema
    DIRECTORY "${migrations_directory}"
)

# ######################################################################################################################
# Enable compiler warnings
# ######################################################################################################################
if(NOT TEST_USE_INSTALLED_VERSION)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(${MODULE_NAME} PRIVATE -Wall -Wpedantic -Wextra -Werror)
        target_compile_options(${MODULE_NAME}_migrate PRIVATE -Wall -Wpedantic -Wextra -Werror)
        target_compile_options(${TEST_SUITE} PRIVATE -Wall -Wpedantic -Wextra -Werror)
        target_compile_options(atlas_test_migrations PRIVATE -Wall -Wpedantic -Wextra -Werror)
    elseif(MSVC)
        target_compile_options(${MODULE_NAME} PRIVATE /W4 /WX)
        target_compile_options(${MODULE_NAME}_migrate PRIVATE /W4 /WX)
        target_compile_options(${TEST_SUITE} PRIVATE /W4 /WX)
    endif()
endif()
# ######################################################################################################################
# ---- Enabling Tests ----
# ######################################################################################################################
enable_testing()
# Note: doctest and similar testing frameworks can automatically configure CMake tests.
# For other testing frameworks add the tests target instead:
# add_test(NAME ${PROJECT_NAME} COMMAND ${PROJECT_NAME})
add_test(NAME ${TEST_SUITE} COMMAND ${TEST_SUITE})
if(TEST_USE_INSTALLED_VERSION)
    set(atlas_package_config "${atlas_DIR}/atlasConfig.cmake")
else()
    set(atlas_package_config "${CMAKE_BINARY_DIR}/${MODULE_NAME}Config.cmake")
endif()
add_test(
    NAME atlas_package_config_libpq_floor
    COMMAND
        ${CMAKE_COMMAND}
        -DATLAS_PACKAGE_CONFIG=${atlas_package_config}
        -P ${CMAKE_CURRENT_LIST_DIR}/cmake/check_libpq_floor.cmake
)

add_test(
    NAME atlas_migrations_program
    COMMAND
        ${CMAKE_COMMAND}
        -DATLAS_PROGRAM=$<TARGET_FILE:atlas_test_migrations>
        -DATLAS_NEXT_PROGRAM=$<TARGET_FILE:atlas_test_next_migrations>
        "-DATLAS_MIGRATIONS_DIRECTORY=${migrations_directory}"
        -P ${CMAKE_CURRENT_LIST_DIR}/cmake/check_migrations_program.cmake
)
add_test(
    NAME atlas_add_migrations_rejects_wrong_arguments
    COMMAND
        ${CMAKE_COMMAND}
        -DATLAS_FUNCTION_FILE=${CMAKE_CURRENT_LIST_DIR}/../cmake/AtlasAddMigrations.cmake
        -P ${CMAKE_CURRENT_LIST_DIR}/cmake/check_migrations_arguments.cmake
)

if(NOT TEST_USE_INSTALLED_VERSION)
    # The installed-consumer contract builds with one job unless the caller asks for more (SPEC-0002).
    set(ATLAS_CONSUMER_BUILD_JOBS 1 CACHE STRING "Parallel jobs for the installed-consumer contract build")
    add_test(
        NAME atlas_package_rejects_old_libpq
        COMMAND
            ${CMAKE_COMMAND}
            -DATLAS_BINARY_DIR=${CMAKE_BINARY_DIR}
            -DATLAS_BUILD_CONFIG=${CMAKE_BUILD_TYPE}
            -DATLAS_CONSUMER_BINARY_DIR=${CMAKE_BINARY_DIR}/package-contract/old-libpq-consumer
            -DATLAS_CONSUMER_SOURCE_DIR=${CMAKE_CURRENT_LIST_DIR}/cmake/old-libpq-consumer
            -DATLAS_FAKE_PKGCONFIG_DIR=${CMAKE_CURRENT_LIST_DIR}/cmake/fake-libpq
            -DATLAS_GENERATOR=${CMAKE_GENERATOR}
            -DATLAS_PACKAGE_STAGE=${CMAKE_BINARY_DIR}/package-contract/old-libpq-stage
            -P ${CMAKE_CURRENT_LIST_DIR}/cmake/run_old_libpq_rejection.cmake
    )
    add_test(
        NAME atlas_installed_consumer_contract
        COMMAND
            ${CMAKE_COMMAND}
            -DATLAS_BINARY_DIR=${CMAKE_BINARY_DIR}
            -DATLAS_BUILD_CONFIG=${CMAKE_BUILD_TYPE}
            -DATLAS_CONSUMER_BINARY_DIR=${CMAKE_BINARY_DIR}/package-contract/installed-consumer
            -DATLAS_CONSUMER_BUILD_JOBS=${ATLAS_CONSUMER_BUILD_JOBS}
            -DATLAS_CTEST_COMMAND=${CMAKE_CTEST_COMMAND}
            -DATLAS_GENERATOR=${CMAKE_GENERATOR}
            "-DATLAS_PARENT_CXX_FLAGS=${CMAKE_CXX_FLAGS}"
            "-DATLAS_PARENT_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
            -DATLAS_PACKAGE_STAGE=${CMAKE_BINARY_DIR}/package-contract/installed-stage
            -DATLAS_SOURCE_DIR=${CMAKE_CURRENT_LIST_DIR}/..
            -P ${CMAKE_CURRENT_LIST_DIR}/cmake/run_installed_consumer.cmake
    )
    add_test(
        NAME atlas_configure_rejects_old_compiler
        COMMAND
            ${CMAKE_COMMAND}
            -DATLAS_SOURCE_DIR=${CMAKE_CURRENT_LIST_DIR}/..
            -DATLAS_PROBE_BINARY_DIR=${CMAKE_BINARY_DIR}/package-contract/baseline-probe
            -DATLAS_CXX_COMPILER=${CMAKE_CXX_COMPILER}
            -DATLAS_GENERATOR=${CMAKE_GENERATOR}
            -P ${CMAKE_CURRENT_LIST_DIR}/cmake/check_configure_baseline.cmake
    )
    add_test(
        NAME atlas_installed_consumer_rejects_invalid_jobs
        COMMAND
            ${CMAKE_COMMAND}
            -DATLAS_CONSUMER_SCRIPT=${CMAKE_CURRENT_LIST_DIR}/cmake/run_installed_consumer.cmake
            -P ${CMAKE_CURRENT_LIST_DIR}/cmake/check_consumer_build_jobs.cmake
    )
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        # Each of these tests compiles many small cases, one at a time unless the caller asks for more.
        set(ATLAS_CASE_JOBS 1 CACHE STRING "Parallel compilations in each test of code that must not compile")
        set(atlas_case_jobs_arguments
            "-DATLAS_CASE_JOBS=${ATLAS_CASE_JOBS}" "-DATLAS_CASES_BINARY_DIR=${CMAKE_CURRENT_BINARY_DIR}/compile-cases"
        )
        add_test(
            NAME atlas_rejects_invalid_mappings
            COMMAND
                ${CMAKE_COMMAND}
                -DATLAS_CXX_COMPILER=${CMAKE_CXX_COMPILER}
                -DATLAS_INCLUDE_DIR=${CMAKE_CURRENT_LIST_DIR}/../include
                ${atlas_case_jobs_arguments}
                -P ${CMAKE_CURRENT_LIST_DIR}/cmake/check_invalid_mappings.cmake
        )
        add_test(
            NAME atlas_rejects_invalid_queries
            COMMAND
                ${CMAKE_COMMAND}
                -DATLAS_CXX_COMPILER=${CMAKE_CXX_COMPILER}
                -DATLAS_INCLUDE_DIR=${CMAKE_CURRENT_LIST_DIR}/../include
                "-DATLAS_DEPENDENCY_DIRS=$<JOIN:$<TARGET_PROPERTY:${TEST_SUITE},INCLUDE_DIRECTORIES>,|>"
                ${atlas_case_jobs_arguments}
                -P ${CMAKE_CURRENT_LIST_DIR}/cmake/check_invalid_queries.cmake
        )
        add_test(
            NAME atlas_requires_cpp26
            COMMAND
                ${CMAKE_COMMAND}
                -DATLAS_CXX_COMPILER=${CMAKE_CXX_COMPILER}
                -DATLAS_INCLUDE_DIR=${CMAKE_CURRENT_LIST_DIR}/../include
                "-DATLAS_DEPENDENCY_DIRS=$<JOIN:$<TARGET_PROPERTY:${TEST_SUITE},INCLUDE_DIRECTORIES>,|>"
                ${atlas_case_jobs_arguments}
                -P ${CMAKE_CURRENT_LIST_DIR}/cmake/check_cpp26_baseline.cmake
        )
    endif()
    set_tests_properties(
        atlas_package_rejects_old_libpq
        atlas_installed_consumer_contract
        PROPERTIES RUN_SERIAL TRUE TIMEOUT 180
    )
endif()

# ######################################################################################################################
# Setup code coverage if enabled
# ######################################################################################################################
if((ATLAS_ENABLE_CODE_COVERAGE OR ENABLE_CODE_COVERAGE) AND TARGET ${MODULE_NAME})
    get_target_property(module_target_type ${MODULE_NAME} TYPE)
    set(module_compile_scope PUBLIC)
    if(module_target_type STREQUAL "INTERFACE_LIBRARY")
        set(module_compile_scope INTERFACE)
    endif()

    # ---- code coverage ----
    target_compile_options(${MODULE_NAME} ${module_compile_scope} -O0 -g -fprofile-arcs -ftest-coverage)
    target_link_options(${MODULE_NAME} ${module_compile_scope} -fprofile-arcs -ftest-coverage)
endif()


message(STATUS "Finished adding unit tests for ${TEST_SUITE}.")
