# Opt-in: configure with -DATLAS_ENABLE_BENCHMARKS=ON. Build in Release, or the numbers mean nothing.
add_executable(atlas_benchmark statement_cache.cpp)
target_compile_features(atlas_benchmark PRIVATE cxx_std_23)
target_link_libraries(atlas_benchmark PRIVATE ${PROJECT_NAME_LOWERCASE}::${PROJECT_NAME_LOWERCASE})
