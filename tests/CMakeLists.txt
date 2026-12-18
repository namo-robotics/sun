# Ubuntu's prebuilt libgtest.a carries GCC .sframe sections that lld 20
# cannot link; build GoogleTest from the distro-provided sources with our
# own toolchain instead (defines the same GTest::gtest_main targets).
if(EXISTS /usr/src/googletest/CMakeLists.txt)
    add_subdirectory(/usr/src/googletest ${CMAKE_BINARY_DIR}/_googletest EXCLUDE_FROM_ALL)
else()
    find_package(GTest REQUIRED)
endif()

# Optional: for Windows, if using a manually built GTest
# set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
# (Only needed if mixing CRT types; usually not required with package managers)

# One binary for every suite. Shared support is listed here; suite sources
# come from the group subdirectories below. Suite names mirror the directory path
# (e.g. tests/functions/generic/test_constraints.cpp ->
# Functions_Generic_Constraints), so --gtest_filter="Functions_*" selects a
# whole group. The stdlib's own tests are Sun code (stdlib/std/**/*_tests.sun) and
# run as the stdlib_sun_tests entry below, not through this binary.
add_executable(sun_tests
    support/execution_utils.cpp
    support/test_execution_utils.cpp
    support/timing/test_timing.cpp
    support/test_save_and_restore.cpp
    support/test_topological_sort.cpp
)

# Must come after add_executable: target_sources() needs the target to exist.
# Order among the groups themselves does not matter.
add_subdirectory(abi)
add_subdirectory(builtins)
add_subdirectory(classes)
add_subdirectory(constants)
add_subdirectory(control_flow)
add_subdirectory(end_to_end)
add_subdirectory(enums)
add_subdirectory(errors)
add_subdirectory(ffi)
add_subdirectory(functions)
add_subdirectory(interfaces)
add_subdirectory(lambdas)
add_subdirectory(memory_safety)
add_subdirectory(modules)
add_subdirectory(operators)
add_subdirectory(tooling)
add_subdirectory(type_analysis)

target_link_libraries(sun_tests
    PRIVATE
        sun_lib          # Your code
        GTest::gtest_main  # Provides main() and nice output
)

target_precompile_headers(sun_tests PRIVATE
    <gtest/gtest.h>
    ${CMAKE_SOURCE_DIR}/include/ast.h
    ${CMAKE_SOURCE_DIR}/include/parsing/parser.h
)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(sun_tests PRIVATE -Xclang -fno-pch-timestamp)
endif()

# Ensure stdlib.moon is built before tests run
if(NOT SKIP_STDLIB)
    add_dependencies(sun_tests stdlib_moon)

    # The stdlib's own Sun test suite (stdlib/std/**/*_tests.sun), AOT-compiled to
    # build/stdlib_tests_test by the root CMakeLists. One ctest entry runs the
    # whole suite sequentially; individual failures print as FAIL lines, and
    # `build/stdlib_tests_test --test-filter <name>` reruns one test.
    add_test(NAME stdlib_sun_tests
             COMMAND ${STDLIB_TEST_BIN}_test --test-sequential
             WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

    # TLS tests run sequentially because certificate tests change SSL_CERT_FILE.
    add_test(NAME tls_sun_tests
             COMMAND ${TLS_TEST_BIN}_test --test-sequential
             WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
endif()

# Shared library for the C FFI tests. Its symbols are deliberately absent
# from the test binary, so -l/-L are actually exercised rather than being
# satisfied by libc already being resident in the process.
add_library(sun_ffi_testlib SHARED fixtures/ffi_testlib.c)
set_target_properties(sun_ffi_testlib PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/tests
)
add_dependencies(sun_tests sun_ffi_testlib)

# Static archive counterpart, for the tests that JIT-load a .a named with -l
# (issue #133). Position-independent, as any archive meant for the JIT is.
add_library(sun_ffi_static_testlib STATIC fixtures/ffi_static_testlib.c)
set_target_properties(sun_ffi_static_testlib PROPERTIES
    ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/tests
    POSITION_INDEPENDENT_CODE ON
)
add_dependencies(sun_tests sun_ffi_static_testlib)

# A second version of the same archive, same file name in its own directory,
# for the tests where two bundles carry different versions of one library.
add_library(sun_ffi_static_testlib_v2 STATIC fixtures/ffi_static_testlib_v2.c)
set_target_properties(sun_ffi_static_testlib_v2 PROPERTIES
    OUTPUT_NAME sun_ffi_static_testlib
    ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/tests/v2
    POSITION_INDEPENDENT_CODE ON
)
add_dependencies(sun_tests sun_ffi_static_testlib_v2)
# Passed as defines rather than test ENVIRONMENT entries: gtest_discover_tests
# splits a multi-entry ENVIRONMENT list into separate property arguments.
target_compile_definitions(sun_tests
    PRIVATE SUN_FFI_TESTLIB_DIR="${CMAKE_BINARY_DIR}/tests"
            SUN_FFI_TESTLIB_PATH="$<TARGET_FILE:sun_ffi_testlib>"
            SUN_FFI_TESTLIB_V2_DIR="${CMAKE_BINARY_DIR}/tests/v2")

# One shard uses individual discovery for IDEs and isolated reruns.
set(SUN_TEST_SHARDS "1" CACHE STRING "Number of GoogleTest shards; 1 discovers individual tests")
if(NOT SUN_TEST_SHARDS MATCHES "^[1-9][0-9]*$")
    message(FATAL_ERROR "SUN_TEST_SHARDS must be a positive integer")
endif()
set(sun_individual_test_filter "*")
if(SUN_TEST_SHARDS GREATER 1)
    # FFI and signal tests change process-wide state and need fresh processes.
    # Slow integration tests stay separate so CTest can schedule them without
    # holding up an entire shard.
    set(sun_isolated_tests
        "ABI_Compatibility.*" "ABI_LibraryAbiSnapshot.*"
        "*Modules_NestedTypeArguments*.*" "*Errors_*.*"
        "EndToEnd_*.*" "Modules_GenericRegressions.*" "Tooling_Bindgen.*"
        "Ffi_Link.*" "Tooling_Backend_InputHash.*" "Modules_ProtoImport.*"
        "Tooling_Backend_DebugInfo.*" "Ffi_Abi_StaticLink.*"
        "Ffi_Abi_CrossTargetDarwin.*"
        "Builtins_Signals.*"
        "*DISABLED_*"
    )
    list(JOIN sun_isolated_tests ":" sun_individual_test_filter)
    math(EXPR sun_last_shard "${SUN_TEST_SHARDS} - 1")
    foreach(shard RANGE 0 ${sun_last_shard})
        add_test(NAME sun_tests.shard.${shard}
            COMMAND sun_tests "--gtest_filter=-${sun_individual_test_filter}"
                "--gtest_output=xml:${CMAKE_CURRENT_BINARY_DIR}/test-results/shard-${shard}.xml"
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
        set_tests_properties(sun_tests.shard.${shard} PROPERTIES
            ENVIRONMENT "SUN_PATH=${CMAKE_SOURCE_DIR};GTEST_TOTAL_SHARDS=${SUN_TEST_SHARDS};GTEST_SHARD_INDEX=${shard}")
    endforeach()
endif()

include(GoogleTest)
gtest_discover_tests(sun_tests
    TEST_FILTER "${sun_individual_test_filter}"
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    PROPERTIES ENVIRONMENT "SUN_PATH=${CMAKE_SOURCE_DIR}"
    XML_OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/test-results/individual"
    DISCOVERY_MODE PRE_TEST
)
