# Proves that configuring Atlas with a compiler that lacks structured binding packs stops early with the SPEC-0008
# message. Presetting ATLAS_HAS_STRUCTURED_BINDING_PACKS to 0 stands in for such a compiler: CMake then skips the probe
# and takes the result as given.
file(REMOVE_RECURSE "${ATLAS_PROBE_BINARY_DIR}")

execute_process(
    COMMAND
        "${CMAKE_COMMAND}" -S "${ATLAS_SOURCE_DIR}" -B "${ATLAS_PROBE_BINARY_DIR}" -G "${ATLAS_GENERATOR}"
        "-DCMAKE_CXX_COMPILER=${ATLAS_CXX_COMPILER}" -DATLAS_HAS_STRUCTURED_BINDING_PACKS=0 -DATLAS_ENABLE_TESTING=OFF
        -DATLAS_ENABLE_STANDALONE=OFF
    RESULT_VARIABLE configure_result
    OUTPUT_VARIABLE configure_output
    ERROR_VARIABLE configure_error
)
# A failed probe must not stay cached: after an in-place compiler upgrade, the same build directory would otherwise keep
# reporting the old compiler.
file(READ "${ATLAS_PROBE_BINARY_DIR}/CMakeCache.txt" probe_cache)
file(REMOVE_RECURSE "${ATLAS_PROBE_BINARY_DIR}")
string(FIND "${probe_cache}" "ATLAS_HAS_STRUCTURED_BINDING_PACKS:" cached_position)
if(NOT cached_position EQUAL -1)
    message(FATAL_ERROR "A failed structured binding pack probe stayed in the cache")
endif()

set(configure_log "${configure_output}\n${configure_error}")
if(configure_result EQUAL 0)
    message(FATAL_ERROR "Atlas configured with a compiler that lacks structured binding packs")
endif()
string(FIND "${configure_log}" "Atlas requires a C++26 compiler with structured binding packs" position)
if(position EQUAL -1)
    message(FATAL_ERROR "Configuration failed for the wrong reason:\n${configure_log}")
endif()
