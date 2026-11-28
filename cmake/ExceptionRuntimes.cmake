# Assemble one self-contained source for both the target archives and the link-time fallback.
set(runtime_dir "${CMAKE_CURRENT_BINARY_DIR}/exception-runtimes")
set(runtime_source_file "${runtime_dir}/runtime.cpp")
set(runtime_inputs
    include/abi/exception_layout.h include/runtime/exceptions.h include/runtime/panic.h
    include/runtime/exception_trace.h include/runtime/exception_sources.h
    ${SUN_EXCEPTION_RUNTIME_SOURCES})
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${runtime_inputs})
set(runtime_source "")
foreach(path IN LISTS runtime_inputs)
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/${path}" part)
    string(REGEX REPLACE "#pragma once\n|#include \"[^\"]+\"\n" "" part "${part}")
    string(APPEND runtime_source "${part}\n")
endforeach()
file(CONFIGURE OUTPUT "${runtime_source_file}" CONTENT "@runtime_source@" @ONLY)

# Release packages require every archive. Source builds use the available toolchains.
option(SUN_REQUIRE_LINUX_RUNTIMES "Require all supported Linux exception runtimes" OFF)
set(linux_runtime_archives)
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    return()
endif()
foreach(arch IN ITEMS x86_64 aarch64)
    foreach(libc IN ITEMS gnu musl)
        set(target "${arch}-linux-${libc}")
        unset(runtime_cxx)
        find_program(runtime_cxx NAMES ${target}-g++ ${arch}-unknown-linux-${libc}-g++ NO_CACHE)
        if(NOT runtime_cxx)
            if(SUN_REQUIRE_LINUX_RUNTIMES)
                message(FATAL_ERROR "Missing C++ toolchain for ${target} exception runtime")
            endif()
            continue()
        endif()
        set(archive "${runtime_dir}/${target}.a")
        add_custom_command(OUTPUT "${archive}"
            COMMAND "${runtime_cxx}" -std=c++20 -O2 -fPIC -fno-exceptions
                -fno-rtti -funwind-tables -fno-lto -pthread
                -MD -MF "${archive}.d" -MQ "${archive}"
                -c "${runtime_source_file}" -o "${runtime_dir}/${target}.o"
            COMMAND "${CMAKE_AR}" rcs "${archive}" "${runtime_dir}/${target}.o"
            DEPENDS "${runtime_source_file}" "${runtime_cxx}"
            DEPFILE "${archive}.d"
            COMMENT "Building ${target} exception runtime"
            VERBATIM)
        list(APPEND linux_runtime_archives "${archive}")
    endforeach()
endforeach()
