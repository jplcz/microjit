# SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
#
# SPDX-License-Identifier: BSD-2-Clause

cmake_minimum_required(VERSION 3.20)
project(jplcz_microjit VERSION 0.1.0 LANGUAGES CXX)

# Everything but the header-only targets is off when another project embeds this one.
if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
    set(JPLCZ_MICROJIT_IS_TOP_LEVEL ON)
else()
    set(JPLCZ_MICROJIT_IS_TOP_LEVEL OFF)
endif()
set(JPLCZ_MICROJIT_DEVELOPMENT_DEFAULT ${JPLCZ_MICROJIT_IS_TOP_LEVEL})

option(JPLCZ_MICROJIT_ENABLE_STRICT_WARNINGS
    "Enable comprehensive GCC and Clang warnings" ${JPLCZ_MICROJIT_DEVELOPMENT_DEFAULT})
option(JPLCZ_MICROJIT_ENABLE_WERROR
    "Treat warnings as errors" ${JPLCZ_MICROJIT_DEVELOPMENT_DEFAULT})
option(JPLCZ_MICROJIT_BUILD_TESTS
    "Build the test suite (GoogleTest) and the freestanding link check" ${JPLCZ_MICROJIT_DEVELOPMENT_DEFAULT})
option(JPLCZ_MICROJIT_BUILD_HEADER_CHECKS
    "Compile all public headers under each supported C++ standard" ${JPLCZ_MICROJIT_DEVELOPMENT_DEFAULT})
option(JPLCZ_MICROJIT_BUILD_SHARED
    "Build microjit as a shared library, jplcz_microjit::microjit-so" OFF)
option(JPLCZ_MICROJIT_BUILD_TIDY
    "Add the jplcz_microjit_tidy target that runs reloco-tidy (strict profile) over the headers" OFF)
option(JPLCZ_MICROJIT_USE_INSTALLED_DEPENDENCIES
    "Find reloco and microfmt as installed packages instead of fetching them (package managers)" OFF)
option(JPLCZ_MICROJIT_INSTALL
    "Install the headers and the CMake package" ${JPLCZ_MICROJIT_IS_TOP_LEVEL})

include(GNUInstallDirs)
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

include(MicrojitDependencies)

# --- header-only target ---------------------------------------------------------------------------------------
#
# It does not configure reloco: a kernel that builds reloco with RELOCO_KERNEL and its own panic hook
# (JPLCZ_RELOCO_PORTING_HEADERS) gets a microjit that fails the same way, and a hosted program gets the hosted one.
add_library(jplcz_microjit INTERFACE)
add_library(jplcz_microjit::microjit ALIAS jplcz_microjit)
set_target_properties(jplcz_microjit PROPERTIES EXPORT_NAME microjit)
target_compile_features(jplcz_microjit INTERFACE cxx_std_17)
target_include_directories(jplcz_microjit INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_link_libraries(jplcz_microjit INTERFACE jplcz_reloco::reloco jplcz_microfmt::microfmt)

# --- shared-library targets -----------------------------------------------------------------------------------
#
# The two forwarders only set MICROJIT_SHARED / MICROJIT_SHARED_BUILD (detail/compat.hpp), as reloco's and microfmt's
# do: for a project that puts microjit into a library of its own. They leave reloco and microfmt header-only; to share
# those too, also link jplcz_reloco::reloco-shared and jplcz_microfmt::microfmt-shared, and provide their libraries.
add_library(jplcz_microjit_shared INTERFACE)
add_library(jplcz_microjit::microjit-shared ALIAS jplcz_microjit_shared)
set_target_properties(jplcz_microjit_shared PROPERTIES EXPORT_NAME microjit-shared)
target_link_libraries(jplcz_microjit_shared INTERFACE jplcz_microjit)
target_compile_definitions(jplcz_microjit_shared INTERFACE MICROJIT_SHARED)

add_library(jplcz_microjit_shared_export INTERFACE)
add_library(jplcz_microjit::microjit-shared-export ALIAS jplcz_microjit_shared_export)
set_target_properties(jplcz_microjit_shared_export PROPERTIES EXPORT_NAME microjit-shared-export)
target_link_libraries(jplcz_microjit_shared_export INTERFACE jplcz_microjit_shared)
target_compile_definitions(jplcz_microjit_shared_export INTERFACE MICROJIT_SHARED_BUILD)

if(JPLCZ_MICROJIT_BUILD_SHARED OR JPLCZ_MICROJIT_BUILD_TESTS)
    include(MicrojitCodeFlags)
    jplcz_microjit_code_flags(_jplcz_microjit_code_flags)
    include(MicrojitWarnings)
endif()

# The library itself. Link to it instead of jplcz_microjit::microjit; nothing else changes. The tests use it too.
if(JPLCZ_MICROJIT_BUILD_SHARED OR JPLCZ_MICROJIT_BUILD_TESTS)
    add_library(jplcz_microjit_so SHARED src/microjit_shared.cpp)
    add_library(jplcz_microjit::microjit-so ALIAS jplcz_microjit_so)
    set_target_properties(jplcz_microjit_so PROPERTIES
        EXPORT_NAME microjit-so
        OUTPUT_NAME microjit
        VERSION ${PROJECT_VERSION}
        SOVERSION ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}
        CXX_EXTENSIONS OFF
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
    )
    target_link_libraries(jplcz_microjit_so
        PUBLIC jplcz_microjit_shared
        PRIVATE $<BUILD_INTERFACE:jplcz_microjit_warnings>)
    target_compile_definitions(jplcz_microjit_so PRIVATE MICROJIT_SHARED_BUILD)
    target_compile_options(jplcz_microjit_so PRIVATE -fno-exceptions -fno-rtti ${_jplcz_microjit_code_flags})
endif()

# --- header checks --------------------------------------------------------------------------------------------
#
# Each public header is compiled on its own, under each standard, with this project's warnings.
if(JPLCZ_MICROJIT_BUILD_HEADER_CHECKS OR JPLCZ_MICROJIT_BUILD_TIDY)
    include(MicrojitWarnings)
    file(GLOB_RECURSE _jplcz_microjit_headers CONFIGURE_DEPENDS
        RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}/include" "${CMAKE_CURRENT_SOURCE_DIR}/include/*.hpp")
    set(_jplcz_microjit_header_units "")
    foreach(header IN LISTS _jplcz_microjit_headers)
        string(MAKE_C_IDENTIFIER "${header}" name)
        set(unit "${CMAKE_CURRENT_BINARY_DIR}/header_check/${name}.cpp")
        file(GENERATE OUTPUT "${unit}" CONTENT "#include <${header}>\n")
        list(APPEND _jplcz_microjit_header_units "${unit}")
    endforeach()
    foreach(standard 17 20 23)
        if(NOT "cxx_std_${standard}" IN_LIST CMAKE_CXX_COMPILE_FEATURES)
            continue()
        endif()
        set(target jplcz_microjit_header_check_cxx${standard})
        add_library(${target} OBJECT ${_jplcz_microjit_header_units})
        set_target_properties(${target} PROPERTIES CXX_STANDARD ${standard} CXX_EXTENSIONS OFF)
        target_link_libraries(${target} PRIVATE jplcz_microjit jplcz_microjit_warnings)
        target_compile_options(${target} PRIVATE -fno-exceptions -fno-rtti)
    endforeach()
endif()

# --- tests ----------------------------------------------------------------------------------------------------
if(JPLCZ_MICROJIT_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

# --- reloco-tidy ----------------------------------------------------------------------------------------------
if(JPLCZ_MICROJIT_BUILD_TIDY)
    include(MicrojitTidy)
endif()

# --- install --------------------------------------------------------------------------------------------------
if(JPLCZ_MICROJIT_INSTALL)
    include(MicrojitInstall)
endif()
