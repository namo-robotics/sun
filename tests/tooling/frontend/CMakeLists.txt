target_sources(sun_tests PRIVATE
    test_semantic_unit.cpp
    test_source_construction.cpp
    test_scalar_pipeline.cpp
    test_enum_pipeline.cpp
    test_class_pipeline.cpp
    semantic_unit_headers.cpp
    test_persistent_id.cpp
    test_declaration_identity.cpp
    test_declaration_naming_pass.cpp
    test_lexer.cpp
    test_lowering.cpp
    test_parser.cpp
    test_positions.cpp
)

# Check the storage API without LLVM or AST headers from the test PCH.
set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/semantic_unit_headers.cpp"
    TARGET_DIRECTORY sun_tests PROPERTIES SKIP_PRECOMPILE_HEADERS ON)

# Each public header must compile on its own, without transitive help from a PCH.
foreach(header IN ITEMS
        ids program_id source initialization constant_eval_result
        ../declarations/records/alias_declaration_record
        ../declarations/records/binding_declaration_record
        ../declarations/records/callable_declaration_record
        ../declarations/capture_description
        ../declarations/records/class_declaration_record
        ../declarations/records/declaration_record
        ../declarations/records/typed_declaration_record
        ../declarations/records/generic_declaration_record
        ../declarations/definition_kind
        ../declarations/records/enum_declaration_record
        ../declarations/records/field_declaration_record
        ../declarations/records/function_declaration_record
        ../declarations/records/interface_declaration_record
        ../declarations/records/lambda_declaration_record
        ../declarations/lifetime_contract
        ../declarations/lifetime_kind
        ../declarations/records/lifetime_parameter_declaration_record
        ../declarations/lifetime_use
        ../declarations/records/module_declaration_record
        ../declarations/records/parameter_declaration_record
        ../declarations/records/reference_declaration_record
        ../specialization/specialization
        ../specialization/specialization_identity
        ../declarations/template_record
        ../declarations/records/type_parameter_declaration_record
        ../declarations/records/variable_declaration_record
        ../declarations/records/variant_declaration_record
        ../declaration ../declaration_registry ../declaration_kind
        ../type_registry type record_state
        nodes/assign_node
        nodes/block_node
        nodes/branch_node
        nodes/call_node
        nodes/capture
        nodes/capture_mode
        nodes/closure_node
        nodes/compare_node
        nodes/constant_node
        nodes/construct_node
        nodes/conversion_kind
        nodes/convert_node
        nodes/field_node
        nodes/handler
        nodes/index_node
        nodes/integer_binary_node
        nodes/iterate_node
        nodes/iteration_protocol
        nodes/load_node
        nodes/loop_exit_node
        nodes/loop_node
        nodes/match_arm
        nodes/match_node
        nodes/pattern_binding
        nodes/pattern_kind
        nodes/return_node
        nodes/semantic_node
        nodes/semantic_node_kind
        nodes/storage_node
        nodes/throw_node
        nodes/try_node
        nodes/unsafe_node
        nodes/value_category
        semantic_node semantic_tree
        semantic_unit
        builder/semantic_unit_builder
        builder/call_inputs
        builder/source_construction_state
        builder/expression_inputs)
    string(REPLACE "/" "_" header_name "${header}")
    set(header_check "${CMAKE_CURRENT_BINARY_DIR}/program_${header_name}_header.cpp")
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
