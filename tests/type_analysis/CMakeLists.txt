# Register pure type analysis and semantic integration regression tests.
target_sources(sun_tests PRIVATE
    test_analysis_session.cpp
    test_inference.cpp
    test_integration.cpp
    test_type_checking.cpp
    test_type_registration.cpp
    test_semantic_analyzer.cpp
    test_specialization_bodies.cpp
)
