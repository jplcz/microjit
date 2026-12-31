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
        test_aarch64_encoder.cpp
        test_arch.cpp
        test_codegen_aarch64.cpp
        test_codegen_allocation.cpp
        test_codegen_riscv.cpp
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
        test_os_flat_memory.cpp
        test_riscv_encoder.cpp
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

# The same as real firmware: for a Cortex-M3 without any system, on boards that QEMU emulates (M3, M4 and M7). It is built
# next to the tests for 32-bit Arm, whose C++ headers it borrows.
find_program(JPLCZ_MICROJIT_QEMU_SYSTEM_ARM qemu-system-arm)
if(CMAKE_SYSTEM_PROCESSOR STREQUAL "armv7" AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang"
        AND CMAKE_CROSSCOMPILING_EMULATOR AND JPLCZ_MICROJIT_QEMU_SYSTEM_ARM)
    set(_firmware "${CMAKE_CURRENT_SOURCE_DIR}/firmware")
    add_executable(jplcz_microjit_make_programs firmware/make_programs.cpp)
    target_link_libraries(jplcz_microjit_make_programs PRIVATE jplcz_microjit::microjit jplcz_microjit_warnings)
    set(_programs "${CMAKE_CURRENT_BINARY_DIR}/firmware/programs.inc")
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/firmware")
    add_custom_command(OUTPUT "${_programs}"
        COMMAND jplcz_microjit_make_programs "${_programs}" 1 100
        DEPENDS jplcz_microjit_make_programs VERBATIM)

    enable_language(C)
    add_executable(jplcz_microjit_firmware firmware/firmware.cpp firmware/startup.c "${_programs}")
    set_target_properties(jplcz_microjit_firmware PROPERTIES
        CXX_EXTENSIONS OFF LINK_DEPENDS "${_firmware}/cortex_m.ld")
    target_link_libraries(jplcz_microjit_firmware PRIVATE jplcz_microjit::microjit jplcz_microjit_warnings)
    target_include_directories(jplcz_microjit_firmware PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/firmware")
    # CMake leaves out directories that the compiler already knows, but for this CPU it does not know them.
    foreach(directory "${_firmware}/libc" ${CMAKE_CXX_IMPLICIT_INCLUDE_DIRECTORIES})
        target_compile_options(jplcz_microjit_firmware PRIVATE "SHELL:-isystem \"${directory}\"")
    endforeach()
    target_compile_definitions(jplcz_microjit_firmware PRIVATE
        RELOCO_KERNEL=1 MICROFMT_DISABLE_ASSERT_STDIO=1 _GLIBCXX_NO_ASSERTIONS)
    set(_cortex_m --target=thumbv7m-none-eabi -mcpu=cortex-m3 -mfloat-abi=soft)
    target_compile_options(jplcz_microjit_firmware PRIVATE ${_cortex_m} -Os -ffunction-sections -fdata-sections
        "$<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions;-fno-rtti;-fno-threadsafe-statics>"
        "$<$<COMPILE_LANGUAGE:CXX>:SHELL:-include \"${CMAKE_CURRENT_SOURCE_DIR}/freestanding_port.hpp\">")
    target_link_options(jplcz_microjit_firmware PRIVATE ${_cortex_m} -nostdlib -static
        "LINKER:-T,${_firmware}/cortex_m.ld,--gc-sections")
    foreach(board mps2-an385 mps2-an386 mps2-an500)
        add_test(NAME firmware.${board} COMMAND "${JPLCZ_MICROJIT_QEMU_SYSTEM_ARM}" -M ${board} -display none
            -monitor none -serial none -semihosting-config enable=on,target=native
            -kernel "$<TARGET_FILE:jplcz_microjit_firmware>")
        set_tests_properties(firmware.${board} PROPERTIES PASS_REGULAR_EXPRESSION "all programs agree"
            FAIL_REGULAR_EXPRESSION "FAILED" TIMEOUT 900)
    endforeach()
endif()
