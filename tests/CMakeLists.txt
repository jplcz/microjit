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
        test_ir_variables.cpp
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

# The same as real firmware: for a Cortex-M3 and for RISC-V with 32 bits, without any system, on boards that QEMU emulates
# (M3, M4 and M7, and `virt`). It is built next to the tests for 32-bit Arm, whose C++ headers it borrows.
#
#   _jplcz_microjit_firmware(<name> <linker script> <file for the CPU> <flags for the CPU>...)
function(_jplcz_microjit_firmware name script source)
    set(_firmware "${CMAKE_CURRENT_SOURCE_DIR}/firmware")
    add_executable(${name} firmware/firmware.cpp firmware/startup.c firmware/${source} "${_programs}")
    set_target_properties(${name} PROPERTIES CXX_EXTENSIONS OFF LINK_DEPENDS "${_firmware}/${script}")
    target_link_libraries(${name} PRIVATE jplcz_microjit::microjit jplcz_microjit_warnings)
    target_include_directories(${name} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/firmware")
    # CMake leaves out directories that the compiler already knows, but for this CPU it does not know them.
    foreach(directory "${_firmware}/libc" ${CMAKE_CXX_IMPLICIT_INCLUDE_DIRECTORIES})
        target_compile_options(${name} PRIVATE "SHELL:-isystem \"${directory}\"")
    endforeach()
    # The headers expect _GNU_SOURCE, which Clang does not define for every target.
    target_compile_definitions(${name} PRIVATE
        RELOCO_KERNEL=1 MICROFMT_DISABLE_ASSERT_STDIO=1 _GLIBCXX_NO_ASSERTIONS "$<$<COMPILE_LANGUAGE:CXX>:_GNU_SOURCE>")
    target_compile_options(${name} PRIVATE ${ARGN} -Os -ffunction-sections -fdata-sections
        "$<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions;-fno-rtti;-fno-threadsafe-statics>"
        "$<$<COMPILE_LANGUAGE:CXX>:SHELL:-include \"${CMAKE_CURRENT_SOURCE_DIR}/freestanding_port.hpp\">")
    target_link_options(${name} PRIVATE ${ARGN} -nostdlib -static "LINKER:-T,${_firmware}/${script},--gc-sections")
endfunction()

#   _jplcz_microjit_firmware_test(<target> <board> <emulator> <arguments>...)
function(_jplcz_microjit_firmware_test target board emulator)
    add_test(NAME firmware.${board} COMMAND "${emulator}" -M ${board} ${ARGN} -display none -monitor none -serial none
        -semihosting-config enable=on,target=native -kernel "$<TARGET_FILE:${target}>")
    set_tests_properties(firmware.${board} PROPERTIES PASS_REGULAR_EXPRESSION "all programs agree"
        FAIL_REGULAR_EXPRESSION "FAILED" TIMEOUT 900)
endfunction()

find_program(JPLCZ_MICROJIT_QEMU_SYSTEM_ARM qemu-system-arm)
find_program(JPLCZ_MICROJIT_QEMU_SYSTEM_RISCV32 qemu-system-riscv32)
if(CMAKE_SYSTEM_PROCESSOR STREQUAL "armv7" AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CROSSCOMPILING_EMULATOR
        AND (JPLCZ_MICROJIT_QEMU_SYSTEM_ARM OR JPLCZ_MICROJIT_QEMU_SYSTEM_RISCV32))
    enable_language(C)
    add_executable(jplcz_microjit_make_programs firmware/make_programs.cpp)
    target_link_libraries(jplcz_microjit_make_programs PRIVATE jplcz_microjit::microjit jplcz_microjit_warnings)
    set(_programs "${CMAKE_CURRENT_BINARY_DIR}/firmware/programs.inc")
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/firmware")
    add_custom_command(OUTPUT "${_programs}"
        COMMAND jplcz_microjit_make_programs "${_programs}" 1 100
        DEPENDS jplcz_microjit_make_programs VERBATIM)
    add_custom_target(jplcz_microjit_programs DEPENDS "${_programs}")

    if(JPLCZ_MICROJIT_QEMU_SYSTEM_ARM)
        _jplcz_microjit_firmware(jplcz_microjit_firmware cortex_m.ld cortex_m.c
            --target=thumbv7m-none-eabi -mcpu=cortex-m3 -mfloat-abi=soft)
        add_dependencies(jplcz_microjit_firmware jplcz_microjit_programs)
        foreach(board mps2-an385 mps2-an386 mps2-an500)
            _jplcz_microjit_firmware_test(jplcz_microjit_firmware ${board} "${JPLCZ_MICROJIT_QEMU_SYSTEM_ARM}")
        endforeach()
    endif()
    if(JPLCZ_MICROJIT_QEMU_SYSTEM_RISCV32)
        _jplcz_microjit_firmware(jplcz_microjit_firmware_riscv32 riscv.ld riscv.c
            --target=riscv32-unknown-elf -march=rv32ima -mabi=ilp32 -mcmodel=medany)
        add_dependencies(jplcz_microjit_firmware_riscv32 jplcz_microjit_programs)
        _jplcz_microjit_firmware_test(jplcz_microjit_firmware_riscv32 virt "${JPLCZ_MICROJIT_QEMU_SYSTEM_RISCV32}"
            -cpu max -bios none)
    endif()
endif()
