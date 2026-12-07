target_sources(sun_tests PRIVATE
    semantic_type_headers.cpp
    test_native_compilation.cpp
    test_type_lowering.cpp
    test_compilation.cpp
    test_optimization.cpp
    test_debug.cpp
    test_debug_info.cpp
    test_input_hash.cpp
    test_moon_search_path.cpp
)

# Compile without the test PCH so its LLVM includes cannot hide this boundary.
set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/semantic_type_headers.cpp"
    TARGET_DIRECTORY sun_tests PROPERTIES
    SKIP_PRECOMPILE_HEADERS ON)
