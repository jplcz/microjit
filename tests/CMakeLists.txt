# SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
#
# SPDX-License-Identifier: BSD-2-Clause

if(NOT TARGET GTest::gtest_main)
    include(FetchContent)
    FetchContent_Declare(
        googletest
        URL https://github.com/google/googletest/archive/refs/tags/v1.18.0.zip
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)
endif()
include(GoogleTest)

# The same tests twice: header-only, and against the shared library.
foreach(variant header_only shared)
    set(target jplcz_microjit_${variant}_tests)
    add_executable(${target}
        test_arch.cpp
        test_codegen_allocation.cpp
        test_codegen_selection.cpp
        test_codegen_thumb.cpp
        test_codegen_x86_64.cpp
        test_ir_builder.cpp
        test_ir_eval.cpp
        test_ir_interpreter.cpp
        test_ir_lower_long.cpp
        test_ir_optimizer.cpp
        test_ir_profile.cpp
        test_ir_text.cpp
        test_os_backend.cpp
        test_thumb_encoder.cpp
        test_x86_64_encoder.cpp
    )
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_sources(${target} PRIVATE test_os_linux.cpp)
        if(CMAKE_CROSSCOMPILING_EMULATOR)
            target_compile_definitions(${target} PRIVATE MICROJIT_TEST_EMULATED=1)
        endif()
    endif()
    target_link_libraries(${target} PRIVATE jplcz_microjit_warnings GTest::gtest_main)
    target_compile_definitions(${target} PRIVATE
        "MICROJIT_TEST_DOCUMENT=\"${PROJECT_SOURCE_DIR}/docs/ir-design.md\"")
    gtest_discover_tests(${target} TEST_PREFIX "${variant}." DISCOVERY_TIMEOUT 120)
endforeach()
target_link_libraries(jplcz_microjit_header_only_tests PRIVATE jplcz_microjit::microjit)
target_link_libraries(jplcz_microjit_shared_tests PRIVATE jplcz_microjit::microjit-so)

# microjit must link into a kernel or firmware. All of it is compiled the way such a project would do it (reloco with
# RELOCO_KERNEL and its own panic function) and linked with nothing but the compiler's support library and the few
# functions freestanding_check.cpp defines: any other libc or C++ library reference fails the build. Clang also refuses
# global constructors, which a kernel might not run.
add_library(jplcz_microjit_freestanding_check SHARED freestanding_check.cpp)
set_target_properties(jplcz_microjit_freestanding_check PROPERTIES CXX_EXTENSIONS OFF)
target_link_libraries(jplcz_microjit_freestanding_check PRIVATE
    jplcz_microjit::microjit-shared-export jplcz_microjit_warnings gcc)
target_compile_definitions(jplcz_microjit_freestanding_check PRIVATE
    RELOCO_KERNEL=1 MICROFMT_DISABLE_ASSERT_STDIO=1 _GLIBCXX_NO_ASSERTIONS)
target_compile_options(jplcz_microjit_freestanding_check PRIVATE
    -fno-exceptions -fno-rtti -fno-stack-protector ${_jplcz_microjit_code_flags}
    "$<$<CXX_COMPILER_ID:Clang,AppleClang>:-Wglobal-constructors;-Wexit-time-destructors>"
    "SHELL:-include \"${CMAKE_CURRENT_SOURCE_DIR}/freestanding_port.hpp\"")
target_link_options(jplcz_microjit_freestanding_check PRIVATE -nostdlib "LINKER:--no-undefined")
