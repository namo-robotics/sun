target_sources(sun_tests PRIVATE
    test_semantic_program.cpp
    semantic_program_headers.cpp
    test_portable_declaration_key.cpp
    test_declaration_identity.cpp
    test_declaration_naming_pass.cpp
    test_lexer.cpp
    test_lowering.cpp
    test_parser.cpp
    test_positions.cpp
)

# Check the storage API without LLVM or AST headers from the test PCH.
set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/semantic_program_headers.cpp"
    TARGET_DIRECTORY sun_tests PROPERTIES SKIP_PRECOMPILE_HEADERS ON)

# Each public header must compile on its own, without transitive help from a PCH.
foreach(header IN ITEMS
        ids storage_identity source initialization
        declaration declaration_table type type_table
        semantic_node semantic_node_visitor semantic_tree
        semantic_program semantic_program_builder)
    set(header_check "${CMAKE_CURRENT_BINARY_DIR}/program_${header}_header.cpp")
    file(GENERATE OUTPUT "${header_check}" CONTENT
        "/** @file Checks a semantic header independently. */
#include \"semantic_analysis/program/${header}.h\"
#ifdef LLVM_IR_TYPE_H
#error Semantic storage must not depend on LLVM IR types
#endif
")
    target_sources(sun_tests PRIVATE "${header_check}")
    set_source_files_properties("${header_check}" TARGET_DIRECTORY sun_tests
        PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
endforeach()
