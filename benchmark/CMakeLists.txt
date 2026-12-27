# Opt-in: configure with -DATLAS_ENABLE_BENCHMARKS=ON. Build in Release, or the numbers mean nothing.
add_executable(atlas_benchmark statement_cache.cpp)
add_executable(atlas_decode_benchmark decode.cpp)

foreach(benchmark IN ITEMS atlas_benchmark atlas_decode_benchmark)
    target_compile_features(${benchmark} PRIVATE cxx_std_26)
    target_link_libraries(${benchmark} PRIVATE ${PROJECT_NAME_LOWERCASE}::${PROJECT_NAME_LOWERCASE})
endforeach()
