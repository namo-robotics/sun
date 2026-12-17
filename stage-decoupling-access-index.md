# Annotation access index

Snapshot for the [consumer inventory](stage-decoupling-inventory.md), December 7, 2026.

Verified branch: `separate_sun_types_from_llvm_layouts`.
Commit: `734c4fa4ed1252b7d16c9ad82ddcb2e528490118`. Source and tests were clean;
local migration documents were present. Regenerated from this checkout.

Each section lists every first-party C++ file matching its accessor or direct-field
search, with matching line numbers. This is a lexical navigation index, not a
C++ call graph: shared accessor names also match semantic types and test helpers.
The inventory classifies ownership and behavior. Header entries expose wrappers;
tests identify fixtures that need migration. Line numbers describe this snapshot.

Search roots: `include/`, `src/`, `tests/`; extensions: `.h`, `.cpp`;
generated protobuf files excluded. Rerun a section with
`rg -n 'PATTERN' include src tests -g '*.h' -g '*.cpp'`.

## declaration

`\b(?:getDeclarationId|setDeclarationId|declarationIdentity|serializeIdentity|deserializeIdentity)\b`

- [include/ast/expr_ast.h](include/ast/expr_ast.h): 157, 162, 167
- [include/ast/function_ast.h](include/ast/function_ast.h): 93, 94, 98, 99, 103, 105
- [include/ast/lambda_ast.h](include/ast/lambda_ast.h): 99, 100, 104, 106, 110, 112
- [include/ast/prototype_ast.h](include/ast/prototype_ast.h): 183, 188, 193
- [include/semantic_analysis/call_analysis/method_signature_set.h](include/semantic_analysis/call_analysis/method_signature_set.h): 32
- [include/semantic_analysis/semantic_scope.h](include/semantic_analysis/semantic_scope.h): 437, 1075, 1084, 1093, 1103, 1111, 1120, 1131
- [include/serialization/ast_deserializer.h](include/serialization/ast_deserializer.h): 82, 130
- [include/serialization/ast_serializer.h](include/serialization/ast_serializer.h): 83, 133
- [include/types/nominal_type.h](include/types/nominal_type.h): 43
- [src/borrow_checker/borrow_checker.cpp](src/borrow_checker/borrow_checker.cpp): 143
- [src/codegen/classes/classes.cpp](src/codegen/classes/classes.cpp): 44, 174, 222, 228, 231, 236, 243, 267, 279, 375, 378, 417, 461, 464, 522, 523, 1169
- [src/codegen/classes/interfaces.cpp](src/codegen/classes/interfaces.cpp): 26, 27, 58, 60
- [src/codegen/enums/drops.cpp](src/codegen/enums/drops.cpp): 25
- [src/codegen/enums/enum_generator.cpp](src/codegen/enums/enum_generator.cpp): 499
- [src/codegen/exceptions/exception_lowering.cpp](src/codegen/exceptions/exception_lowering.cpp): 92, 501
- [src/codegen/expressions/call_expressions.cpp](src/codegen/expressions/call_expressions.cpp): 740
- [src/codegen/functions/functions_lambdas.cpp](src/codegen/functions/functions_lambdas.cpp): 291, 373, 400, 402, 421, 453, 518, 569, 628, 669, 670, 819
- [src/codegen/loops/loops.cpp](src/codegen/loops/loops.cpp): 299
- [src/codegen/variables/variable_creation.cpp](src/codegen/variables/variable_creation.cpp): 80, 100, 104, 114, 117, 188, 206, 216, 225, 276, 293, 313, 324, 363, 376, 395, 417, 434, 532, 533, 560, 568, 588, 599
- [src/driver/pipeline/execution.cpp](src/driver/pipeline/execution.cpp): 272
- [src/driver/pipeline/main_entry.cpp](src/driver/pipeline/main_entry.cpp): 140
- [src/lsp/declarations.cpp](src/lsp/declarations.cpp): 312
- [src/lsp/references.cpp](src/lsp/references.cpp): 590
- [src/moon_bundling/metadata_extractor.cpp](src/moon_bundling/metadata_extractor.cpp): 162, 164, 307
- [src/moon_bundling/metadata_types.cpp](src/moon_bundling/metadata_types.cpp): 69, 71, 73
- [src/parsing/parser.cpp](src/parsing/parser.cpp): 4040
- [src/semantic_analysis/access_checker.cpp](src/semantic_analysis/access_checker.cpp): 154, 164, 172, 180
- [src/semantic_analysis/body_analysis/analysis_control_flow.cpp](src/semantic_analysis/body_analysis/analysis_control_flow.cpp): 288
- [src/semantic_analysis/body_analysis/body_analyzer.cpp](src/semantic_analysis/body_analysis/body_analyzer.cpp): 153, 174, 231, 328
- [src/semantic_analysis/body_analysis/exceptions.cpp](src/semantic_analysis/body_analysis/exceptions.cpp): 75
- [src/semantic_analysis/call_analysis/call_analyzer.cpp](src/semantic_analysis/call_analysis/call_analyzer.cpp): 596, 640
- [src/semantic_analysis/class_analysis/class_definitions.cpp](src/semantic_analysis/class_analysis/class_definitions.cpp): 87, 105, 178, 261, 293, 334
- [src/semantic_analysis/constants/constant_evaluator.cpp](src/semantic_analysis/constants/constant_evaluator.cpp): 965, 991, 1131
- [src/semantic_analysis/declaration_analysis/signatures.cpp](src/semantic_analysis/declaration_analysis/signatures.cpp): 98, 136
- [src/semantic_analysis/declaration_analysis/variable_declarations.cpp](src/semantic_analysis/declaration_analysis/variable_declarations.cpp): 44, 46, 121, 290, 318
- [src/semantic_analysis/enum_analysis/enum_analyzer.cpp](src/semantic_analysis/enum_analysis/enum_analyzer.cpp): 151, 335, 405, 564
- [src/semantic_analysis/expression_analysis/expression_resolution.cpp](src/semantic_analysis/expression_analysis/expression_resolution.cpp): 309
- [src/semantic_analysis/generic_analysis/generic_specializer.cpp](src/semantic_analysis/generic_analysis/generic_specializer.cpp): 111, 190, 337, 376, 385, 402, 432, 572, 610, 743, 857, 858, 908, 921, 980, 1080, 1081, 1150, 1196, 1204, 1274, 1286, 1287, 1361
- [src/semantic_analysis/interface_analysis/interface_analyzer.cpp](src/semantic_analysis/interface_analysis/interface_analyzer.cpp): 172, 187, 188, 328, 391, 402, 589, 591, 610, 611, 614, 732, 743, 754, 792, 796, 822
- [src/semantic_analysis/passes/declaration_collection_pass.cpp](src/semantic_analysis/passes/declaration_collection_pass.cpp): 137, 146, 209, 433, 440, 474, 485, 537, 568, 646
- [src/semantic_analysis/passes/declaration_identity_pass.cpp](src/semantic_analysis/passes/declaration_identity_pass.cpp): 168, 169, 177, 179, 186, 187, 188, 194, 208, 209, 237, 275, 277, 293, 295, 312
- [src/semantic_analysis/passes/global_registration_pass.cpp](src/semantic_analysis/passes/global_registration_pass.cpp): 14, 18
- [src/semantic_analysis/passes/type_registration_pass.cpp](src/semantic_analysis/passes/type_registration_pass.cpp): 41, 59, 77, 105, 107
- [src/semantic_analysis/portable_declaration_key.cpp](src/semantic_analysis/portable_declaration_key.cpp): 115, 116, 248
- [src/semantic_analysis/scope_declarations.cpp](src/semantic_analysis/scope_declarations.cpp): 104
- [src/semantic_analysis/semantic_context.cpp](src/semantic_analysis/semantic_context.cpp): 790
- [src/semantic_analysis/type_analysis/type_resolver.cpp](src/semantic_analysis/type_analysis/type_resolver.cpp): 686, 693
- [src/serialization/ast_deserializer.cpp](src/serialization/ast_deserializer.cpp): 72, 222, 223, 267, 268, 634, 635, 758, 942, 943, 1041, 1042, 1075, 1076, 1087, 1108, 1109
- [src/serialization/ast_serializer.cpp](src/serialization/ast_serializer.cpp): 20, 149, 151, 203, 733, 1030
- [src/types/class_type.cpp](src/types/class_type.cpp): 17, 27, 36, 37, 44
- [src/types/nominal_type.cpp](src/types/nominal_type.cpp): 13, 15
- [tests/tooling/backend/test_optimization.cpp](tests/tooling/backend/test_optimization.cpp): 22
- [tests/tooling/frontend/test_declaration_identity.cpp](tests/tooling/frontend/test_declaration_identity.cpp): 65, 66, 67, 68, 69, 71, 83, 84, 89, 90, 95, 99, 110, 113, 114, 115, 116, 117, 133, 134, 136, 161, 162, 176, 180, 188, 214, 216, 231, 232, 267, 275, 291, 316, 317, 322, 323, 391, 392, 394, 397, 447, 494, 495, 496, 497, 498, 499, 504, 505, 506, 507, 562, 584, 623, 624, 625, 627, 628, 629, 655, 673, 677, 685, 751, 753, 875, 876, 878, 879, 884, 885, 889, 890
- [tests/tooling/frontend/test_declaration_naming_pass.cpp](tests/tooling/frontend/test_declaration_naming_pass.cpp): 376, 380, 382, 383, 486
- [tests/type_analysis/test_integration.cpp](tests/type_analysis/test_integration.cpp): 110, 127
- [tests/type_analysis/test_semantic_pipeline.cpp](tests/type_analysis/test_semantic_pipeline.cpp): 40, 45, 148, 150, 194, 235, 238, 239, 261, 269, 315, 330, 340, 363, 410, 411, 412, 421, 422, 425, 426, 435, 436
- [tests/type_analysis/test_specialization_bodies.cpp](tests/type_analysis/test_specialization_bodies.cpp): 198, 209, 259

## targetDeclaration

`\b(?:getTargetDeclarationId|setTargetDeclarationId)\b`

- [include/ast/expr_ast.h](include/ast/expr_ast.h): 173, 178
- [src/borrow_checker/borrow_checker.cpp](src/borrow_checker/borrow_checker.cpp): 143, 1172, 3337, 3346, 3850
- [src/codegen/classes/classes.cpp](src/codegen/classes/classes.cpp): 557, 645, 657, 691, 741, 777, 833, 858, 1061, 1124, 1128, 1193
- [src/codegen/codegen_visitor.cpp](src/codegen/codegen_visitor.cpp): 195, 202
- [src/codegen/exceptions/exception_lowering.cpp](src/codegen/exceptions/exception_lowering.cpp): 249, 255, 290, 421
- [src/codegen/expressions/arrays.cpp](src/codegen/expressions/arrays.cpp): 360, 506, 618
- [src/codegen/expressions/call_expressions.cpp](src/codegen/expressions/call_expressions.cpp): 529, 567, 638, 785, 808, 1110, 1111, 1186, 1191
- [src/codegen/functions/functions_lambdas.cpp](src/codegen/functions/functions_lambdas.cpp): 473, 623, 624
- [src/codegen/variables/lvalues.cpp](src/codegen/variables/lvalues.cpp): 133, 150, 161, 168, 186, 196, 374, 384
- [src/codegen/variables/variable_creation.cpp](src/codegen/variables/variable_creation.cpp): 757
- [src/codegen/variables/variable_references.cpp](src/codegen/variables/variable_references.cpp): 153, 171, 189, 208, 218, 228, 231, 236, 251, 255, 262, 273, 276, 282, 290, 296, 303, 309, 352, 360, 384, 404
- [src/lsp/declarations.cpp](src/lsp/declarations.cpp): 579
- [src/moon_bundling/metadata_extractor.cpp](src/moon_bundling/metadata_extractor.cpp): 79
- [src/semantic_analysis/body_analysis/analysis_statements.cpp](src/semantic_analysis/body_analysis/analysis_statements.cpp): 41, 149, 216, 274
- [src/semantic_analysis/body_analysis/module_assignments.cpp](src/semantic_analysis/body_analysis/module_assignments.cpp): 87
- [src/semantic_analysis/call_analysis/call_analyzer.cpp](src/semantic_analysis/call_analysis/call_analyzer.cpp): 335, 337, 339, 378, 379, 404, 405, 507, 573, 596, 640, 666, 791, 833, 923, 957, 982, 1002, 1221
- [src/semantic_analysis/call_analysis/intrinsic_calls.cpp](src/semantic_analysis/call_analysis/intrinsic_calls.cpp): 220
- [src/semantic_analysis/class_analysis/class_definitions.cpp](src/semantic_analysis/class_analysis/class_definitions.cpp): 261, 335
- [src/semantic_analysis/constants/constant_evaluator.cpp](src/semantic_analysis/constants/constant_evaluator.cpp): 173, 417, 424, 429, 930, 1142, 1178
- [src/semantic_analysis/declaration_analysis/declaration_analyzer.cpp](src/semantic_analysis/declaration_analysis/declaration_analyzer.cpp): 39
- [src/semantic_analysis/expression_analysis/analysis_expressions.cpp](src/semantic_analysis/expression_analysis/analysis_expressions.cpp): 114, 325, 344, 384, 393
- [src/semantic_analysis/expression_analysis/expression_analyzer.cpp](src/semantic_analysis/expression_analysis/expression_analyzer.cpp): 302
- [src/semantic_analysis/expression_analysis/expression_dispatch.cpp](src/semantic_analysis/expression_analysis/expression_dispatch.cpp): 99, 126
- [src/semantic_analysis/expression_analysis/expression_resolution.cpp](src/semantic_analysis/expression_analysis/expression_resolution.cpp): 33, 60, 203, 243, 248, 269, 278, 309, 355, 374, 405
- [src/semantic_analysis/interface_analysis/interface_analyzer.cpp](src/semantic_analysis/interface_analysis/interface_analyzer.cpp): 885, 893
- [tests/tooling/backend/test_compilation.cpp](tests/tooling/backend/test_compilation.cpp): 170, 200, 234, 261, 296, 297, 328, 358, 365, 395, 413, 436
- [tests/tooling/frontend/test_declaration_identity.cpp](tests/tooling/frontend/test_declaration_identity.cpp): 86, 92, 180, 187, 192, 297
- [tests/type_analysis/test_integration.cpp](tests/type_analysis/test_integration.cpp): 109, 126

## resolvedType

`\b(?:getResolvedType|setResolvedType|hasResolvedType|clearResolvedType)\b`

- [include/ast/call_expr_ast.h](include/ast/call_expr_ast.h): 122
- [include/ast/expr_ast.h](include/ast/expr_ast.h): 75, 208, 213, 218, 223
- [include/codegen/support/type_checks.h](include/codegen/support/type_checks.h): 153, 165, 178, 193
- [include/semantic_analysis/class_analysis/packed_layout.h](include/semantic_analysis/class_analysis/packed_layout.h): 35
- [src/ast/ast_utils.cpp](src/ast/ast_utils.cpp): 13
- [src/borrow_checker/borrow_checker.cpp](src/borrow_checker/borrow_checker.cpp): 57, 142, 347, 435, 446, 452, 503, 532, 665, 680, 681, 692, 881, 904, 923, 1029, 1111, 1137, 1164, 1202, 1241, 1252, 1317, 1342, 1351, 1405, 1406, 1497, 1498, 1605, 1654, 1678, 1822, 1833, 1853, 1863, 1882, 1883, 1904, 1914, 1955, 2208, 2361, 2427, 2442, 2470, 2483, 2611, 2729, 2747, 2782, 2794, 3013, 3049, 3178, 3193, 3202, 3334, 3384, 3405, 3439, 3776, 3801, 3845, 3927, 3992, 4014, 4310, 4434, 4435, 4436, 4451, 4480
- [src/codegen/classes/classes.cpp](src/codegen/classes/classes.cpp): 617, 632, 647, 656, 677, 724, 839, 874, 937, 1091, 1147, 1159, 1264
- [src/codegen/codegen_visitor.cpp](src/codegen/codegen_visitor.cpp): 47, 201, 247, 281, 324, 481, 482
- [src/codegen/enums/enum_generator.cpp](src/codegen/enums/enum_generator.cpp): 73, 81, 102, 107, 126, 141, 196, 200, 231, 245, 266
- [src/codegen/exceptions/exception_handling.cpp](src/codegen/exceptions/exception_handling.cpp): 35
- [src/codegen/exceptions/exception_lowering.cpp](src/codegen/exceptions/exception_lowering.cpp): 432, 467
- [src/codegen/expressions/arrays.cpp](src/codegen/expressions/arrays.cpp): 178, 208, 227, 275, 354, 382, 397
- [src/codegen/expressions/call_expressions.cpp](src/codegen/expressions/call_expressions.cpp): 655, 675, 756, 781, 791, 811, 817, 820, 857, 883, 914, 1092
- [src/codegen/expressions/if_expressions.cpp](src/codegen/expressions/if_expressions.cpp): 192, 193, 211, 222, 237
- [src/codegen/expressions/match_expressions.cpp](src/codegen/expressions/match_expressions.cpp): 19, 40, 54, 140, 143
- [src/codegen/functions/return_statements.cpp](src/codegen/functions/return_statements.cpp): 28, 38, 67, 94, 97, 102, 103, 108
- [src/codegen/intrinsics/generic.cpp](src/codegen/intrinsics/generic.cpp): 30, 33, 46, 387, 448, 526, 559, 561
- [src/codegen/intrinsics/threads.cpp](src/codegen/intrinsics/threads.cpp): 321
- [src/codegen/loops/loops.cpp](src/codegen/loops/loops.cpp): 233
- [src/codegen/variables/lvalues.cpp](src/codegen/variables/lvalues.cpp): 38, 95, 124, 218, 324, 353, 361
- [src/codegen/variables/variable_creation.cpp](src/codegen/variables/variable_creation.cpp): 86, 217, 226, 242, 253, 258, 336, 354, 359, 430, 542, 593, 727, 801, 815, 818, 845
- [src/codegen/variables/variable_references.cpp](src/codegen/variables/variable_references.cpp): 138, 308, 334, 335, 336, 338, 342, 344, 348, 349, 355, 398, 416
- [src/lsp/declarations.cpp](src/lsp/declarations.cpp): 542, 1024
- [src/lsp/hover.cpp](src/lsp/hover.cpp): 254, 357, 501
- [src/lsp/references.cpp](src/lsp/references.cpp): 568
- [src/moon_bundling/metadata_extractor.cpp](src/moon_bundling/metadata_extractor.cpp): 213
- [src/semantic_analysis/body_analysis/analysis_control_flow.cpp](src/semantic_analysis/body_analysis/analysis_control_flow.cpp): 41, 51, 56, 85, 98, 124, 130, 151, 159, 292, 306, 349, 357
- [src/semantic_analysis/body_analysis/analysis_statements.cpp](src/semantic_analysis/body_analysis/analysis_statements.cpp): 87, 105, 107, 134, 138, 155, 174, 187, 193, 230, 248, 265, 281, 287
- [src/semantic_analysis/body_analysis/exceptions.cpp](src/semantic_analysis/body_analysis/exceptions.cpp): 23, 33, 73, 84
- [src/semantic_analysis/body_analysis/module_assignments.cpp](src/semantic_analysis/body_analysis/module_assignments.cpp): 93
- [src/semantic_analysis/body_analysis/statement_dispatch.cpp](src/semantic_analysis/body_analysis/statement_dispatch.cpp): 38, 65, 90
- [src/semantic_analysis/call_analysis/call_analyzer.cpp](src/semantic_analysis/call_analysis/call_analyzer.cpp): 74, 86, 158, 159, 221, 260, 372, 387, 407, 457, 470, 508, 519, 524, 531, 574, 614, 651, 654, 667, 683, 691, 705, 743, 797, 924, 985, 998, 1259, 1325
- [src/semantic_analysis/call_analysis/call_result_resolution.cpp](src/semantic_analysis/call_analysis/call_result_resolution.cpp): 31, 32, 35, 95, 138, 139, 140
- [src/semantic_analysis/call_analysis/intrinsic_calls.cpp](src/semantic_analysis/call_analysis/intrinsic_calls.cpp): 36, 71, 72, 79, 80, 95, 97, 134, 146, 157, 221
- [src/semantic_analysis/class_analysis/class_definitions.cpp](src/semantic_analysis/class_analysis/class_definitions.cpp): 80, 248, 350
- [src/semantic_analysis/constants/constant_evaluator.cpp](src/semantic_analysis/constants/constant_evaluator.cpp): 35, 101, 216, 222, 390, 439, 954, 1114, 1115, 1125
- [src/semantic_analysis/declaration_analysis/declaration_analyzer.cpp](src/semantic_analysis/declaration_analysis/declaration_analyzer.cpp): 58, 94, 121, 138
- [src/semantic_analysis/declaration_analysis/declaration_dispatch.cpp](src/semantic_analysis/declaration_analysis/declaration_dispatch.cpp): 41
- [src/semantic_analysis/declaration_analysis/variable_declarations.cpp](src/semantic_analysis/declaration_analysis/variable_declarations.cpp): 33, 117, 142, 165, 169, 192, 292, 320
- [src/semantic_analysis/enum_analysis/enum_analyzer.cpp](src/semantic_analysis/enum_analysis/enum_analyzer.cpp): 146, 188, 232, 274, 298, 299, 336, 350, 379, 428, 429, 470, 529, 624, 625
- [src/semantic_analysis/expression_analysis/analysis_expressions.cpp](src/semantic_analysis/expression_analysis/analysis_expressions.cpp): 37, 48, 55, 82, 88, 133, 145, 155, 156, 188, 203, 222, 274, 294, 312, 345, 364, 385, 394, 400
- [src/semantic_analysis/expression_analysis/analysis_utils.cpp](src/semantic_analysis/expression_analysis/analysis_utils.cpp): 32, 62, 99, 122, 157
- [src/semantic_analysis/expression_analysis/conditional_expressions.cpp](src/semantic_analysis/expression_analysis/conditional_expressions.cpp): 30, 32, 43
- [src/semantic_analysis/expression_analysis/expression_analyzer.cpp](src/semantic_analysis/expression_analysis/expression_analyzer.cpp): 89, 148, 181, 200, 301
- [src/semantic_analysis/expression_analysis/expression_dispatch.cpp](src/semantic_analysis/expression_analysis/expression_dispatch.cpp): 30, 38, 43, 48, 73, 96, 120, 158, 165, 172, 186
- [src/semantic_analysis/expression_analysis/expression_properties.cpp](src/semantic_analysis/expression_analysis/expression_properties.cpp): 106, 148, 184, 185, 209, 217, 230, 296, 304, 327, 333
- [src/semantic_analysis/expression_analysis/expression_resolution.cpp](src/semantic_analysis/expression_analysis/expression_resolution.cpp): 449, 458
- [src/semantic_analysis/expression_analysis/lambdas.cpp](src/semantic_analysis/expression_analysis/lambdas.cpp): 48
- [src/semantic_analysis/interface_analysis/interface_analyzer.cpp](src/semantic_analysis/interface_analysis/interface_analyzer.cpp): 748, 829
- [src/semantic_analysis/passes/declaration_collection_pass.cpp](src/semantic_analysis/passes/declaration_collection_pass.cpp): 419, 454
- [src/semantic_analysis/scope_lookup.cpp](src/semantic_analysis/scope_lookup.cpp): 457
- [src/semantic_analysis/type_analysis/type_rules.cpp](src/semantic_analysis/type_analysis/type_rules.cpp): 102, 127, 128, 185, 227, 235, 271
- [tests/tooling/frontend/test_declaration_identity.cpp](tests/tooling/frontend/test_declaration_identity.cpp): 85, 91, 789
- [tests/tooling/frontend/test_declaration_naming_pass.cpp](tests/tooling/frontend/test_declaration_naming_pass.cpp): 85, 236
- [tests/type_analysis/test_integration.cpp](tests/type_analysis/test_integration.cpp): 106, 131
- [tests/type_analysis/test_semantic_pipeline.cpp](tests/type_analysis/test_semantic_pipeline.cpp): 149, 220, 221, 242, 310, 313, 318
- [tests/type_analysis/test_specialization_bodies.cpp](tests/type_analysis/test_specialization_bodies.cpp): 124, 128

## moved

`\b(?:isMoved|setMoved)\b`

- [include/ast/expr_ast.h](include/ast/expr_ast.h): 76, 320, 324
- [include/semantic_analysis/semantic_scope.h](include/semantic_analysis/semantic_scope.h): 40
- [src/borrow_checker/borrow_checker.cpp](src/borrow_checker/borrow_checker.cpp): 327, 330, 508, 887, 1142, 1153, 1242, 1261, 1320, 1366, 1702, 2234, 2243, 3932, 3943, 3987, 3997, 4019, 4030
- [src/codegen/classes/classes.cpp](src/codegen/classes/classes.cpp): 798, 1145, 1220, 1276
- [src/codegen/enums/enum_generator.cpp](src/codegen/enums/enum_generator.cpp): 140, 188, 423
- [src/codegen/expressions/call_expressions.cpp](src/codegen/expressions/call_expressions.cpp): 789, 881
- [src/codegen/expressions/match_expressions.cpp](src/codegen/expressions/match_expressions.cpp): 211
- [src/codegen/intrinsics/generic.cpp](src/codegen/intrinsics/generic.cpp): 44

## targetType

`\b(?:getTargetType|setTargetType)\b`

- [include/ast/return_expr_ast.h](include/ast/return_expr_ast.h): 30, 35
- [src/codegen/functions/return_statements.cpp](src/codegen/functions/return_statements.cpp): 21, 100, 104, 110
- [src/semantic_analysis/body_analysis/analysis_control_flow.cpp](src/semantic_analysis/body_analysis/analysis_control_flow.cpp): 316
- [src/semantic_analysis/class_analysis/field_initialization.cpp](src/semantic_analysis/class_analysis/field_initialization.cpp): 611, 618
- [tests/tooling/frontend/test_declaration_identity.cpp](tests/tooling/frontend/test_declaration_identity.cpp): 953, 955, 956, 958, 959, 961

## fields

`\bresolvedFields\b`

- [include/ast/struct_literal_ast.h](include/ast/struct_literal_ast.h): 49
- [src/codegen/classes/classes.cpp](src/codegen/classes/classes.cpp): 1254
- [src/codegen/variables/variable_creation.cpp](src/codegen/variables/variable_creation.cpp): 714
- [src/semantic_analysis/expression_analysis/expression_analyzer.cpp](src/semantic_analysis/expression_analysis/expression_analyzer.cpp): 128, 146

## captures

`\b(?:getCaptures|setCaptures)\b`

- [include/ast/prototype_ast.h](include/ast/prototype_ast.h): 79, 84, 90, 147
- [src/borrow_checker/borrow_checker.cpp](src/borrow_checker/borrow_checker.cpp): 2552, 3514, 3537, 3545, 3616, 3624
- [src/codegen/functions/functions_lambdas.cpp](src/codegen/functions/functions_lambdas.cpp): 142, 226, 227, 743, 795
- [src/semantic_analysis/body_analysis/body_analyzer.cpp](src/semantic_analysis/body_analysis/body_analyzer.cpp): 180, 237
- [src/semantic_analysis/declaration_analysis/signatures.cpp](src/semantic_analysis/declaration_analysis/signatures.cpp): 149
- [src/semantic_analysis/generic_analysis/generic_specializer.cpp](src/semantic_analysis/generic_analysis/generic_specializer.cpp): 574, 800, 844
- [tests/tooling/frontend/test_declaration_identity.cpp](tests/tooling/frontend/test_declaration_identity.cpp): 653, 654, 670, 683

## qualifiedName

`\b(?:getQualifiedName|setQualifiedName|hasQualifiedName)\b`

- [include/ast/class_definition_ast.h](include/ast/class_definition_ast.h): 206, 211, 217
- [include/ast/enum_definition_ast.h](include/ast/enum_definition_ast.h): 67, 70, 73
- [include/ast/interface_definition_ast.h](include/ast/interface_definition_ast.h): 135, 140, 146
- [include/ast/member_access_ast.h](include/ast/member_access_ast.h): 149, 154, 160
- [include/ast/member_assignment_ast.h](include/ast/member_assignment_ast.h): 82, 87
- [include/ast/module_ast.h](include/ast/module_ast.h): 72, 75, 78
- [include/ast/prototype_ast.h](include/ast/prototype_ast.h): 225, 230, 236
- [include/ast/reference_creation_ast.h](include/ast/reference_creation_ast.h): 85, 90, 96
- [include/ast/variable_assignment_ast.h](include/ast/variable_assignment_ast.h): 72, 77
- [include/ast/variable_creation_ast.h](include/ast/variable_creation_ast.h): 176, 181, 208
- [include/ast/variable_reference_ast.h](include/ast/variable_reference_ast.h): 60, 65, 71
- [include/semantic_analysis/type_registry.h](include/semantic_analysis/type_registry.h): 109, 110, 115, 130, 131, 136, 150, 151, 156
- [include/types/class_type.h](include/types/class_type.h): 165, 170, 176, 192
- [include/types/enum_type.h](include/types/enum_type.h): 68, 73
- [include/types/interface_type.h](include/types/interface_type.h): 108, 113
- [src/borrow_checker/borrow_checker.cpp](src/borrow_checker/borrow_checker.cpp): 808, 1643
- [src/codegen/variables/variable_references.cpp](src/codegen/variables/variable_references.cpp): 314
- [src/lsp/declarations.cpp](src/lsp/declarations.cpp): 254, 256, 259, 261, 382, 397, 404, 551, 552, 600, 601, 637
- [src/parsing/parser.cpp](src/parsing/parser.cpp): 4037, 4119, 4139, 4166, 4184, 4203
- [src/semantic_analysis/body_analysis/analysis_statements.cpp](src/semantic_analysis/body_analysis/analysis_statements.cpp): 46
- [src/semantic_analysis/body_analysis/body_analyzer.cpp](src/semantic_analysis/body_analysis/body_analyzer.cpp): 98, 130, 310
- [src/semantic_analysis/body_analysis/module_assignments.cpp](src/semantic_analysis/body_analysis/module_assignments.cpp): 86
- [src/semantic_analysis/call_analysis/call_analyzer.cpp](src/semantic_analysis/call_analysis/call_analyzer.cpp): 360, 377, 403, 956, 981
- [src/semantic_analysis/class_analysis/class_definitions.cpp](src/semantic_analysis/class_analysis/class_definitions.cpp): 29, 277
- [src/semantic_analysis/declaration_analysis/signatures.cpp](src/semantic_analysis/declaration_analysis/signatures.cpp): 127, 129, 148
- [src/semantic_analysis/declaration_analysis/variable_declarations.cpp](src/semantic_analysis/declaration_analysis/variable_declarations.cpp): 43, 45, 119
- [src/semantic_analysis/enum_analysis/enum_analyzer.cpp](src/semantic_analysis/enum_analysis/enum_analyzer.cpp): 143, 152, 157
- [src/semantic_analysis/expression_analysis/analysis_expressions.cpp](src/semantic_analysis/expression_analysis/analysis_expressions.cpp): 324, 343, 354
- [src/semantic_analysis/expression_analysis/expression_dispatch.cpp](src/semantic_analysis/expression_analysis/expression_dispatch.cpp): 98, 106, 123
- [src/semantic_analysis/expression_analysis/expression_properties.cpp](src/semantic_analysis/expression_analysis/expression_properties.cpp): 319
- [src/semantic_analysis/expression_analysis/expression_resolution.cpp](src/semantic_analysis/expression_analysis/expression_resolution.cpp): 119, 129, 134, 147, 242
- [src/semantic_analysis/generic_analysis/generic_specializer.cpp](src/semantic_analysis/generic_analysis/generic_specializer.cpp): 350, 561, 562, 831, 954, 1057, 1293, 1377
- [src/semantic_analysis/interface_analysis/interface_analyzer.cpp](src/semantic_analysis/interface_analysis/interface_analyzer.cpp): 619, 620, 671, 735, 746, 762, 834
- [src/semantic_analysis/passes/declaration_collection_pass.cpp](src/semantic_analysis/passes/declaration_collection_pass.cpp): 136, 202, 418, 478, 484
- [src/semantic_analysis/passes/declaration_naming_pass.cpp](src/semantic_analysis/passes/declaration_naming_pass.cpp): 20, 21, 24
- [src/semantic_analysis/passes/global_registration_pass.cpp](src/semantic_analysis/passes/global_registration_pass.cpp): 14, 17
- [src/semantic_analysis/passes/type_registration_pass.cpp](src/semantic_analysis/passes/type_registration_pass.cpp): 34, 42, 51, 69, 74, 82, 93
- [src/semantic_analysis/scope_declarations.cpp](src/semantic_analysis/scope_declarations.cpp): 113, 114, 185, 186
- [src/types/argument_compatibility.cpp](src/types/argument_compatibility.cpp): 30, 32, 37, 38
- [tests/tooling/backend/test_compilation.cpp](tests/tooling/backend/test_compilation.cpp): 171, 201
- [tests/tooling/frontend/test_declaration_identity.cpp](tests/tooling/frontend/test_declaration_identity.cpp): 87, 93, 438, 532, 543, 563, 941
- [tests/tooling/frontend/test_declaration_naming_pass.cpp](tests/tooling/frontend/test_declaration_naming_pass.cpp): 59, 60, 62, 65, 68, 70, 73, 77, 81, 99, 100, 110, 116, 117, 127, 130, 147, 154, 156, 191, 229, 235, 285, 345, 347, 350, 373, 374, 375, 384, 484, 485
- [tests/type_analysis/test_semantic_pipeline.cpp](tests/type_analysis/test_semantic_pipeline.cpp): 417, 418, 419, 433

## resolvedParamTypes

`\b(?:getResolvedParamTypes|setResolvedParamTypes|hasResolvedParamTypes|getAllParamTypes|paramTypeNamed)\b`

- [include/ast/prototype_ast.h](include/ast/prototype_ast.h): 389, 395, 400, 443, 444, 473, 474, 477
- [include/codegen/codegen_visitor.h](include/codegen/codegen_visitor.h): 456, 457, 458
- [src/borrow_checker/borrow_checker.cpp](src/borrow_checker/borrow_checker.cpp): 2335, 2337
- [src/codegen/abi/extern_c.cpp](src/codegen/abi/extern_c.cpp): 52
- [src/codegen/classes/classes.cpp](src/codegen/classes/classes.cpp): 387, 393, 503, 504
- [src/codegen/functions/functions_lambdas.cpp](src/codegen/functions/functions_lambdas.cpp): 337, 338, 407, 414, 554, 563, 564, 673, 822
- [src/driver/pipeline/main_entry.cpp](src/driver/pipeline/main_entry.cpp): 72
- [src/lsp/hover.cpp](src/lsp/hover.cpp): 198, 199, 200
- [src/moon_bundling/metadata_extractor.cpp](src/moon_bundling/metadata_extractor.cpp): 145, 147
- [src/semantic_analysis/body_analysis/body_analyzer.cpp](src/semantic_analysis/body_analysis/body_analyzer.cpp): 98
- [src/semantic_analysis/call_analysis/call_analyzer.cpp](src/semantic_analysis/call_analysis/call_analyzer.cpp): 605, 642
- [src/semantic_analysis/class_analysis/class_definitions.cpp](src/semantic_analysis/class_analysis/class_definitions.cpp): 171, 187
- [src/semantic_analysis/constants/constant_evaluator.cpp](src/semantic_analysis/constants/constant_evaluator.cpp): 959, 964, 990
- [src/semantic_analysis/declaration_analysis/declaration_rules.cpp](src/semantic_analysis/declaration_analysis/declaration_rules.cpp): 67, 68
- [src/semantic_analysis/declaration_analysis/signatures.cpp](src/semantic_analysis/declaration_analysis/signatures.cpp): 150
- [src/semantic_analysis/generic_analysis/generic_specializer.cpp](src/semantic_analysis/generic_analysis/generic_specializer.cpp): 351, 534, 555, 842, 1070, 1294
- [src/semantic_analysis/interface_analysis/interface_analyzer.cpp](src/semantic_analysis/interface_analysis/interface_analyzer.cpp): 621
- [tests/tooling/frontend/test_declaration_identity.cpp](tests/tooling/frontend/test_declaration_identity.cpp): 70
- [tests/tooling/frontend/test_declaration_naming_pass.cpp](tests/tooling/frontend/test_declaration_naming_pass.cpp): 83, 193

## resolvedReturnType

`\b(?:getResolvedReturnType|setResolvedReturnType|hasResolvedReturnType)\b`

- [include/ast/prototype_ast.h](include/ast/prototype_ast.h): 405, 410, 415
- [src/codegen/abi/extern_c.cpp](src/codegen/abi/extern_c.cpp): 49
- [src/codegen/classes/classes.cpp](src/codegen/classes/classes.cpp): 399, 400
- [src/codegen/functions/functions_lambdas.cpp](src/codegen/functions/functions_lambdas.cpp): 313, 314, 407, 412, 543, 544, 582, 583, 748, 749
- [src/driver/pipeline/main_entry.cpp](src/driver/pipeline/main_entry.cpp): 54
- [src/lsp/hover.cpp](src/lsp/hover.cpp): 225, 226, 234, 235
- [src/moon_bundling/metadata_extractor.cpp](src/moon_bundling/metadata_extractor.cpp): 149, 151
- [src/semantic_analysis/body_analysis/body_analyzer.cpp](src/semantic_analysis/body_analysis/body_analyzer.cpp): 104, 221, 257
- [src/semantic_analysis/call_analysis/call_analyzer.cpp](src/semantic_analysis/call_analysis/call_analyzer.cpp): 604, 641
- [src/semantic_analysis/class_analysis/class_definitions.cpp](src/semantic_analysis/class_analysis/class_definitions.cpp): 174, 175
- [src/semantic_analysis/class_analysis/field_initialization.cpp](src/semantic_analysis/class_analysis/field_initialization.cpp): 430
- [src/semantic_analysis/declaration_analysis/declaration_rules.cpp](src/semantic_analysis/declaration_analysis/declaration_rules.cpp): 94, 95, 98
- [src/semantic_analysis/declaration_analysis/signatures.cpp](src/semantic_analysis/declaration_analysis/signatures.cpp): 151
- [src/semantic_analysis/generic_analysis/generic_specializer.cpp](src/semantic_analysis/generic_analysis/generic_specializer.cpp): 352, 556, 843, 1071, 1295
- [src/semantic_analysis/interface_analysis/interface_analyzer.cpp](src/semantic_analysis/interface_analysis/interface_analyzer.cpp): 622
- [tests/tooling/frontend/test_declaration_naming_pass.cpp](tests/tooling/frontend/test_declaration_naming_pass.cpp): 84
- [tests/type_analysis/test_semantic_pipeline.cpp](tests/type_analysis/test_semantic_pipeline.cpp): 290
- [tests/type_analysis/test_specialization_bodies.cpp](tests/type_analysis/test_specialization_bodies.cpp): 79

## resolvedVariadicTypes

`\b(?:getResolvedVariadicTypes|setResolvedVariadicTypes|hasResolvedVariadicTypes)\b`

- [include/ast/prototype_ast.h](include/ast/prototype_ast.h): 278, 423, 429, 434, 445, 460, 487
- [src/semantic_analysis/generic_analysis/generic_specializer.cpp](src/semantic_analysis/generic_analysis/generic_specializer.cpp): 597, 619, 653, 682, 850, 1092
- [src/semantic_analysis/passes/declaration_identity_pass.cpp](src/semantic_analysis/passes/declaration_identity_pass.cpp): 240

## typeBindings

`\b(?:getTypeBindings|setTypeBindings)\b`

- [include/ast/prototype_ast.h](include/ast/prototype_ast.h): 499, 504
- [src/lsp/declarations.cpp](src/lsp/declarations.cpp): 149, 161
- [src/moon_bundling/metadata_extractor.cpp](src/moon_bundling/metadata_extractor.cpp): 140
- [src/semantic_analysis/class_analysis/class_definitions.cpp](src/semantic_analysis/class_analysis/class_definitions.cpp): 197
- [src/semantic_analysis/generic_analysis/generic_specializer.cpp](src/semantic_analysis/generic_analysis/generic_specializer.cpp): 363, 528, 839, 1011, 1064, 1301
- [src/semantic_analysis/interface_analysis/interface_analyzer.cpp](src/semantic_analysis/interface_analysis/interface_analyzer.cpp): 623

## specializations

`\b(?:getSpecializations|getSpecialization|addSpecialization|hasSpecialization)\b`

- [include/ast/class_definition_ast.h](include/ast/class_definition_ast.h): 300, 308, 314, 322
- [include/ast/enum_definition_ast.h](include/ast/enum_definition_ast.h): 123, 131
- [include/ast/function_ast.h](include/ast/function_ast.h): 193, 200, 206, 215
- [src/borrow_checker/borrow_checker.cpp](src/borrow_checker/borrow_checker.cpp): 2263, 2264, 3738
- [src/codegen/classes/classes.cpp](src/codegen/classes/classes.cpp): 58, 75, 118, 161, 198, 262, 340
- [src/codegen/enums/enum_generator.cpp](src/codegen/enums/enum_generator.cpp): 489
- [src/codegen/functions/functions_lambdas.cpp](src/codegen/functions/functions_lambdas.cpp): 460, 484, 513
- [src/lsp/declarations.cpp](src/lsp/declarations.cpp): 142, 145, 157, 160
- [src/moon_bundling/metadata_extractor.cpp](src/moon_bundling/metadata_extractor.cpp): 115
- [src/semantic_analysis/generic_analysis/generic_specializer.cpp](src/semantic_analysis/generic_analysis/generic_specializer.cpp): 411, 450, 865, 908, 1096, 1303, 1422
- [tests/modules/test_generic_regressions.cpp](tests/modules/test_generic_regressions.cpp): 273
- [tests/tooling/frontend/test_declaration_identity.cpp](tests/tooling/frontend/test_declaration_identity.cpp): 289, 291, 389, 390, 416, 417, 529, 530, 591, 593
- [tests/tooling/frontend/test_declaration_naming_pass.cpp](tests/tooling/frontend/test_declaration_naming_pass.cpp): 480, 482

## resolvedLoopVarType

`\b(?:getResolvedLoopVarType|setResolvedLoopVarType|hasResolvedLoopVarType)\b`

- [include/ast/for_in_expr_ast.h](include/ast/for_in_expr_ast.h): 96, 101, 108
- [src/codegen/loops/loops.cpp](src/codegen/loops/loops.cpp): 289, 295
- [src/lsp/hover.cpp](src/lsp/hover.cpp): 420, 422
- [src/semantic_analysis/body_analysis/analysis_control_flow.cpp](src/semantic_analysis/body_analysis/analysis_control_flow.cpp): 164, 273

## iterator protocol

`\b(?:forInAnalysis|iteratorFactory|iteratorNext|iteratorResultType)\b`

- [include/ast/analysis.h](include/ast/analysis.h): 158, 159, 160
- [include/ast/for_in_expr_ast.h](include/ast/for_in_expr_ast.h): 40, 97
- [src/codegen/loops/loops.cpp](src/codegen/loops/loops.cpp): 252, 253, 255, 257, 276
- [src/semantic_analysis/body_analysis/analysis_control_flow.cpp](src/semantic_analysis/body_analysis/analysis_control_flow.cpp): 204, 226, 227

## resolvedTypeArgs

`\b(?:getResolvedTypeArgs|setResolvedTypeArgs|hasResolvedTypeArgs)\b`

- [include/ast/generic_call_ast.h](include/ast/generic_call_ast.h): 125, 130, 135
- [include/ast/member_access_ast.h](include/ast/member_access_ast.h): 101, 106, 111
- [src/codegen/classes/classes.cpp](src/codegen/classes/classes.cpp): 1039, 1043, 1110, 1152
- [src/codegen/intrinsics/generic.cpp](src/codegen/intrinsics/generic.cpp): 77, 119, 558
- [src/lsp/hover.cpp](src/lsp/hover.cpp): 470, 471
- [src/semantic_analysis/call_analysis/call_analyzer.cpp](src/semantic_analysis/call_analysis/call_analyzer.cpp): 584, 631, 978, 1121, 1176, 1188, 1190, 1191, 1197, 1266
- [src/semantic_analysis/call_analysis/call_result_resolution.cpp](src/semantic_analysis/call_analysis/call_result_resolution.cpp): 22, 189
- [src/semantic_analysis/call_analysis/intrinsic_calls.cpp](src/semantic_analysis/call_analysis/intrinsic_calls.cpp): 137, 186, 236
- [src/semantic_analysis/constants/constant_evaluator.cpp](src/semantic_analysis/constants/constant_evaluator.cpp): 785, 793
- [src/semantic_analysis/expression_analysis/expression_resolution.cpp](src/semantic_analysis/expression_analysis/expression_resolution.cpp): 159, 184, 214, 231, 232, 237, 294, 295, 296, 300

## resolvedVariadicArgTypes

`\b(?:getResolvedVariadicArgTypes|setResolvedVariadicArgTypes)\b`

- [include/ast/member_access_ast.h](include/ast/member_access_ast.h): 121, 126
- [src/semantic_analysis/call_analysis/call_analyzer.cpp](src/semantic_analysis/call_analysis/call_analyzer.cpp): 589

## isBoundMethodRef

`\b(?:isBoundMethodRef|setIsBoundMethodRef)\b`

- [include/ast/analysis.h](include/ast/analysis.h): 187
- [include/ast/member_access_ast.h](include/ast/member_access_ast.h): 134, 135, 139, 141
- [include/semantic_analysis/expression_analysis/expression_analyzer.h](include/semantic_analysis/expression_analysis/expression_analyzer.h): 206
- [src/borrow_checker/borrow_checker.cpp](src/borrow_checker/borrow_checker.cpp): 1643
- [src/codegen/classes/classes.cpp](src/codegen/classes/classes.cpp): 720
- [src/semantic_analysis/class_analysis/field_initialization.cpp](src/semantic_analysis/class_analysis/field_initialization.cpp): 577
- [src/semantic_analysis/expression_analysis/expression_analyzer.cpp](src/semantic_analysis/expression_analysis/expression_analyzer.cpp): 303
- [src/semantic_analysis/expression_analysis/expression_properties.cpp](src/semantic_analysis/expression_analysis/expression_properties.cpp): 319

## fieldWrite

`\b(?:getFieldWriteKind|setFieldWriteKind)\b`

- [include/ast/member_assignment_ast.h](include/ast/member_assignment_ast.h): 96
- [src/semantic_analysis/class_analysis/field_initialization.cpp](src/semantic_analysis/class_analysis/field_initialization.cpp): 384, 391, 395, 397

## initializedFields

`\b(?:getInitializedFields|setInitializedFields)\b`

- [include/ast/call_expr_ast.h](include/ast/call_expr_ast.h): 89, 95
- [src/ast/ast_utils.cpp](src/ast/ast_utils.cpp): 15
- [src/codegen/expressions/call_expressions.cpp](src/codegen/expressions/call_expressions.cpp): 653, 657
- [src/semantic_analysis/class_analysis/field_initialization.cpp](src/semantic_analysis/class_analysis/field_initialization.cpp): 454

## argConversions

`\b(?:getArgConversions|setArgConversions)\b`

- [include/ast/call_expr_ast.h](include/ast/call_expr_ast.h): 83, 100
- [include/ast/generic_call_ast.h](include/ast/generic_call_ast.h): 113, 119
- [src/borrow_checker/borrow_checker.cpp](src/borrow_checker/borrow_checker.cpp): 312
- [src/codegen/classes/classes.cpp](src/codegen/classes/classes.cpp): 786, 1060, 1092, 1134, 1203
- [src/codegen/expressions/call_expressions.cpp](src/codegen/expressions/call_expressions.cpp): 544, 612, 642, 1079, 1129, 1154, 1226
- [src/semantic_analysis/call_analysis/call_analyzer.cpp](src/semantic_analysis/call_analysis/call_analyzer.cpp): 237, 1254, 1316
- [src/semantic_analysis/call_analysis/intrinsic_calls.cpp](src/semantic_analysis/call_analysis/intrinsic_calls.cpp): 98, 142, 205, 227, 286
- [tests/type_analysis/test_integration.cpp](tests/type_analysis/test_integration.cpp): 104, 105, 129

## genericFunctionAST

`\b(?:getGenericFunctionAST|setGenericFunctionAST|hasGenericFunctionAST)\b`

- [include/ast/generic_call_ast.h](include/ast/generic_call_ast.h): 143, 148, 155
- [src/codegen/classes/classes.cpp](src/codegen/classes/classes.cpp): 1107
- [src/codegen/variables/variable_creation.cpp](src/codegen/variables/variable_creation.cpp): 625
- [src/semantic_analysis/call_analysis/call_analyzer.cpp](src/semantic_analysis/call_analysis/call_analyzer.cpp): 1163

## resolvedCalleeType

`\b(?:getResolvedCalleeType|setResolvedCalleeType)\b`

- [include/ast/generic_call_ast.h](include/ast/generic_call_ast.h): 162, 168
- [src/borrow_checker/borrow_checker.cpp](src/borrow_checker/borrow_checker.cpp): 62
- [src/codegen/classes/classes.cpp](src/codegen/classes/classes.cpp): 1117
- [src/semantic_analysis/call_analysis/call_analyzer.cpp](src/semantic_analysis/call_analysis/call_analyzer.cpp): 1220, 1321
- [src/semantic_analysis/call_analysis/call_result_resolution.cpp](src/semantic_analysis/call_analysis/call_result_resolution.cpp): 185
- [src/semantic_analysis/call_analysis/intrinsic_calls.cpp](src/semantic_analysis/call_analysis/intrinsic_calls.cpp): 145

## resolvedDeclaredType

`\b(?:getResolvedDeclaredType|setResolvedDeclaredType|hasResolvedDeclaredType)\b`

- [include/ast/declare_type_ast.h](include/ast/declare_type_ast.h): 75, 80, 87
- [src/codegen/codegen_visitor.cpp](src/codegen/codegen_visitor.cpp): 129
- [src/lsp/hover.cpp](src/lsp/hover.cpp): 531, 538, 585, 592
- [src/semantic_analysis/declaration_analysis/declaration_analyzer.cpp](src/semantic_analysis/declaration_analysis/declaration_analyzer.cpp): 129

## globalInit

`\b(?:getGlobalInit|setGlobalInit)\b`

- [include/ast/variable_creation_ast.h](include/ast/variable_creation_ast.h): 191, 199
- [include/semantic_analysis/constants/global_init.h](include/semantic_analysis/constants/global_init.h): 33
- [src/codegen/variables/variable_creation.cpp](src/codegen/variables/variable_creation.cpp): 157
- [src/moon_bundling/metadata_extractor.cpp](src/moon_bundling/metadata_extractor.cpp): 218
- [src/semantic_analysis/constants/constant_evaluator.cpp](src/semantic_analysis/constants/constant_evaluator.cpp): 142, 157, 240, 241, 384
- [src/semantic_analysis/passes/declaration_collection_pass.cpp](src/semantic_analysis/passes/declaration_collection_pass.cpp): 459, 466
- [src/semantic_analysis/type_analysis/type_resolver.cpp](src/semantic_analysis/type_analysis/type_resolver.cpp): 341
- [tests/constants/test_constant_evaluator.cpp](tests/constants/test_constant_evaluator.cpp): 79

## module binding

`\b(?:getModuleDeclaration|setModuleDeclaration)\b`

- [include/ast/expr_ast.h](include/ast/expr_ast.h): 86, 91
- [src/semantic_analysis/expression_analysis/expression_dispatch.cpp](src/semantic_analysis/expression_analysis/expression_dispatch.cpp): 72, 157, 171
- [src/semantic_analysis/expression_analysis/expression_resolution.cpp](src/semantic_analysis/expression_analysis/expression_resolution.cpp): 439, 586
- [src/semantic_analysis/passes/declaration_collection_pass.cpp](src/semantic_analysis/passes/declaration_collection_pass.cpp): 492, 494, 509
- [src/serialization/ast_deserializer.cpp](src/serialization/ast_deserializer.cpp): 227
- [src/serialization/ast_serializer.cpp](src/serialization/ast_serializer.cpp): 154, 155
- [tests/modules/test_file_imports.cpp](tests/modules/test_file_imports.cpp): 989, 991, 992, 995, 998, 999

## artifact flags

`\b(?:isPrecompiled|setPrecompiled|shouldSkipCodegen|setSkipCodegen|getSymbolPrefix|setSymbolPrefix)\b`

- [include/ast/expr_ast.h](include/ast/expr_ast.h): 294, 297, 302, 305, 310, 313
- [include/codegen/codegen_visitor.h](include/codegen/codegen_visitor.h): 445
- [include/codegen/functions/function_registry.h](include/codegen/functions/function_registry.h): 55
- [include/moon_bundling/moon.h](include/moon_bundling/moon.h): 266
- [src/codegen/classes/classes.cpp](src/codegen/classes/classes.cpp): 83, 183, 235
- [src/codegen/codegen_visitor.cpp](src/codegen/codegen_visitor.cpp): 37
- [src/codegen/functions/functions_lambdas.cpp](src/codegen/functions/functions_lambdas.cpp): 611, 632, 717
- [src/codegen/variables/variable_creation.cpp](src/codegen/variables/variable_creation.cpp): 69, 112
- [src/moon_bundling/module_linker.cpp](src/moon_bundling/module_linker.cpp): 363
- [src/parsing/formatter.cpp](src/parsing/formatter.cpp): 103, 513
- [src/parsing/lowering_pass.cpp](src/parsing/lowering_pass.cpp): 42
- [src/parsing/parser.cpp](src/parsing/parser.cpp): 3891, 3920, 4022, 4088, 4118, 4138, 4165, 4202
- [src/semantic_analysis/class_analysis/class_definitions.cpp](src/semantic_analysis/class_analysis/class_definitions.cpp): 224, 318
- [src/semantic_analysis/class_analysis/field_initialization.cpp](src/semantic_analysis/class_analysis/field_initialization.cpp): 66
- [src/semantic_analysis/constants/constant_evaluator.cpp](src/semantic_analysis/constants/constant_evaluator.cpp): 159, 211, 943
- [src/semantic_analysis/declaration_analysis/declaration_analyzer.cpp](src/semantic_analysis/declaration_analysis/declaration_analyzer.cpp): 72
- [src/semantic_analysis/declaration_analysis/signatures.cpp](src/semantic_analysis/declaration_analysis/signatures.cpp): 141
- [src/semantic_analysis/generic_analysis/generic_specializer.cpp](src/semantic_analysis/generic_analysis/generic_specializer.cpp): 197, 290, 396, 401, 863, 1086, 1302
- [src/semantic_analysis/interface_analysis/interface_analyzer.cpp](src/semantic_analysis/interface_analysis/interface_analyzer.cpp): 605, 624
- [src/semantic_analysis/passes/declaration_collection_pass.cpp](src/semantic_analysis/passes/declaration_collection_pass.cpp): 160, 214
- [src/semantic_analysis/passes/global_registration_pass.cpp](src/semantic_analysis/passes/global_registration_pass.cpp): 13
- [src/serialization/ast_deserializer.cpp](src/serialization/ast_deserializer.cpp): 230, 231, 232
- [src/serialization/ast_serializer.cpp](src/serialization/ast_serializer.cpp): 157, 158, 159
- [tests/ffi/test_moon_archives.cpp](tests/ffi/test_moon_archives.cpp): 198
- [tests/modules/test_generic_regressions.cpp](tests/modules/test_generic_regressions.cpp): 275
- [tests/type_analysis/test_semantic_pipeline.cpp](tests/type_analysis/test_semantic_pipeline.cpp): 201, 208, 260, 302, 328, 338
- [tests/type_analysis/test_specialization_bodies.cpp](tests/type_analysis/test_specialization_bodies.cpp): 206

## compiled specializations

`\b\w*CompiledSpecialization\w*\b`

- [include/ast/class_definition_ast.h](include/ast/class_definition_ast.h): 280, 287, 292
- [include/serialization/metadata_references.h](include/serialization/metadata_references.h): 20
- [src/abi/semantic_requirements.cpp](src/abi/semantic_requirements.cpp): 246
- [src/semantic_analysis/generic_analysis/generic_specializer.cpp](src/semantic_analysis/generic_analysis/generic_specializer.cpp): 198
- [src/serialization/ast_deserializer.cpp](src/serialization/ast_deserializer.cpp): 1028
- [src/serialization/ast_serializer.cpp](src/serialization/ast_serializer.cpp): 935
- [tests/modules/test_generic_regressions.cpp](tests/modules/test_generic_regressions.cpp): 270, 277, 287
- [tests/type_analysis/test_specialization_bodies.cpp](tests/type_analysis/test_specialization_bodies.cpp): 207

## pattern data

`\b(?:resolvedVariantTag|matchedVariantTags)|\bbinding\.resolvedType\b`

- [include/ast/match_expr_ast.h](include/ast/match_expr_ast.h): 38, 40
- [src/ast/ast_utils.cpp](src/ast/ast_utils.cpp): 22, 23, 25
- [src/borrow_checker/borrow_checker.cpp](src/borrow_checker/borrow_checker.cpp): 1398, 1407, 1436, 1437, 1455, 1462, 1477, 1478, 2391
- [src/codegen/enums/enum_generator.cpp](src/codegen/enums/enum_generator.cpp): 292, 315, 316, 326, 329, 348, 385, 386
- [src/codegen/expressions/match_expressions.cpp](src/codegen/expressions/match_expressions.cpp): 50
- [src/lsp/hover.cpp](src/lsp/hover.cpp): 515, 522
- [src/semantic_analysis/body_analysis/analysis_control_flow.cpp](src/semantic_analysis/body_analysis/analysis_control_flow.cpp): 97, 100
- [src/semantic_analysis/enum_analysis/enum_analyzer.cpp](src/semantic_analysis/enum_analysis/enum_analyzer.cpp): 484, 514, 520, 525, 531, 620, 631, 634
- [src/semantic_analysis/expression_analysis/expression_properties.cpp](src/semantic_analysis/expression_analysis/expression_properties.cpp): 177, 186, 241
- [src/semantic_analysis/passes/declaration_identity_pass.cpp](src/semantic_analysis/passes/declaration_identity_pass.cpp): 127, 128

## imported constants

`\b(?:getImportedConstant|setImportedConstant)\b`

- [include/ast/variable_creation_ast.h](include/ast/variable_creation_ast.h): 90, 95
- [src/semantic_analysis/passes/declaration_collection_pass.cpp](src/semantic_analysis/passes/declaration_collection_pass.cpp): 458, 460
- [src/serialization/ast_deserializer.cpp](src/serialization/ast_deserializer.cpp): 631

## generated constructors

`\b(?:getFieldInitializerCount|setFieldInitializerCount|isSynthesizedConstructor|setSynthesizedConstructor)\b`

- [include/ast/function_ast.h](include/ast/function_ast.h): 141, 144, 149, 152
- [include/types/class_type.h](include/types/class_type.h): 46
- [src/borrow_checker/borrow_checker.cpp](src/borrow_checker/borrow_checker.cpp): 2298, 2347
- [src/codegen/classes/classes.cpp](src/codegen/classes/classes.cpp): 549
- [src/lsp/declarations.cpp](src/lsp/declarations.cpp): 105
- [src/parsing/formatter.cpp](src/parsing/formatter.cpp): 965, 997
- [src/semantic_analysis/body_analysis/body_analyzer.cpp](src/semantic_analysis/body_analysis/body_analyzer.cpp): 163, 198, 319, 339
- [src/semantic_analysis/class_analysis/field_initialization.cpp](src/semantic_analysis/class_analysis/field_initialization.cpp): 97, 105, 123, 717, 718
- [src/semantic_analysis/expression_analysis/expression_analyzer.cpp](src/semantic_analysis/expression_analysis/expression_analyzer.cpp): 118
- [src/semantic_analysis/generic_analysis/generic_specializer.cpp](src/semantic_analysis/generic_analysis/generic_specializer.cpp): 294, 295, 344, 345
- [src/semantic_analysis/passes/declaration_collection_pass.cpp](src/semantic_analysis/passes/declaration_collection_pass.cpp): 653, 654
- [src/serialization/ast_deserializer.cpp](src/serialization/ast_deserializer.cpp): 842, 843, 971, 972
- [src/serialization/ast_serializer.cpp](src/serialization/ast_serializer.cpp): 799, 800, 818, 819
- [tests/tooling/frontend/test_declaration_naming_pass.cpp](tests/tooling/frontend/test_declaration_naming_pass.cpp): 190, 227, 282, 283
- [tests/tooling/serialization/test_serialization.cpp](tests/tooling/serialization/test_serialization.cpp): 1361, 1362
- [tests/type_analysis/test_semantic_pipeline.cpp](tests/type_analysis/test_semantic_pipeline.cpp): 437, 439

## portable type bindings

`\bdeclarationKey\b`

- [include/ast/class_definition_ast.h](include/ast/class_definition_ast.h): 56, 66
- [include/ast/type_annotation.h](include/ast/type_annotation.h): 53, 100, 127, 232, 233
- [include/ast/type_constraint.h](include/ast/type_constraint.h): 32, 49, 50, 73
- [include/lsp/references.h](include/lsp/references.h): 35
- [src/lsp/references.cpp](src/lsp/references.cpp): 57, 168, 676, 681
- [src/semantic_analysis/generic_analysis/generic_specializer.cpp](src/semantic_analysis/generic_analysis/generic_specializer.cpp): 252
- [src/semantic_analysis/type_analysis/type_resolver.cpp](src/semantic_analysis/type_analysis/type_resolver.cpp): 373, 374
- [src/serialization/ast_deserializer.cpp](src/serialization/ast_deserializer.cpp): 65, 167, 991
- [src/serialization/ast_serializer.cpp](src/serialization/ast_serializer.cpp): 105, 106, 193, 194, 953, 954
- [tests/modules/test_file_imports.cpp](tests/modules/test_file_imports.cpp): 812, 845, 846
- [tests/type_analysis/test_semantic_pipeline.cpp](tests/type_analysis/test_semantic_pipeline.cpp): 34, 325

## array dimensions

`\b(?:dimension|dim)\.size\b`

- [src/parsing/parser.cpp](src/parsing/parser.cpp): 1977
- [src/semantic_analysis/type_analysis/type_resolver.cpp](src/semantic_analysis/type_analysis/type_resolver.cpp): 300, 301, 363, 364
- [src/serialization/ast_deserializer.cpp](src/serialization/ast_deserializer.cpp): 194
- [src/serialization/ast_serializer.cpp](src/serialization/ast_serializer.cpp): 127, 128

## reset and clone

`\b(?:clearComputedAnalysis|resetAnalysisSession|clearAnalysis|resetAnalysis|cloneBase)\b`

- [include/ast/enum_definition_ast.h](include/ast/enum_definition_ast.h): 136, 137, 142, 143
- [include/ast/expr_ast.h](include/ast/expr_ast.h): 66, 183, 194
- [include/ast/function_ast.h](include/ast/function_ast.h): 109, 110, 111, 115, 116, 117
- [include/ast/lambda_ast.h](include/ast/lambda_ast.h): 116, 117, 118, 122, 123, 124
- [include/ast/prototype_ast.h](include/ast/prototype_ast.h): 198, 208
- [include/semantic_analysis/passes/declaration_identity_pass.h](include/semantic_analysis/passes/declaration_identity_pass.h): 46, 49
- [src/semantic_analysis/passes/declaration_identity_pass.cpp](src/semantic_analysis/passes/declaration_identity_pass.cpp): 383, 385, 387, 391, 392, 394
- [tests/tooling/frontend/test_declaration_identity.cpp](tests/tooling/frontend/test_declaration_identity.cpp): 88, 94, 138, 140, 152, 676, 684, 877, 957, 960

## declaration AST back references

`\b(?:astNode|bindAstNode)\b`

- [include/semantic_analysis/declaration_table.h](include/semantic_analysis/declaration_table.h): 62, 110, 112
- [include/semantic_analysis/globals.h](include/semantic_analysis/globals.h): 43
- [src/semantic_analysis/constants/constant_evaluator.cpp](src/semantic_analysis/constants/constant_evaluator.cpp): 931
- [src/semantic_analysis/generic_analysis/generic_specializer.cpp](src/semantic_analysis/generic_analysis/generic_specializer.cpp): 921, 1290
- [src/semantic_analysis/interface_analysis/interface_analyzer.cpp](src/semantic_analysis/interface_analysis/interface_analyzer.cpp): 603, 615
- [src/semantic_analysis/passes/declaration_identity_pass.cpp](src/semantic_analysis/passes/declaration_identity_pass.cpp): 191
- [src/semantic_analysis/scope_declarations.cpp](src/semantic_analysis/scope_declarations.cpp): 60, 61
- [tests/modules/test_modules.cpp](tests/modules/test_modules.cpp): 2297
