# SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
#
# SPDX-License-Identifier: BSD-2-Clause

# jplcz_reloco and jplcz_microfmt.
#
# Each one is taken, in this order of preference, from:
#   1. a target the parent project already created (add_subdirectory/FetchContent before ours);
#   2. a local checkout: -DJPLCZ_MICROJIT_<NAME>_SOURCE_DIR=... or the environment variable of the same name;
#   3. its GitHub repository at JPLCZ_MICROJIT_<NAME>_GIT_TAG, by default the release named below; the
#      environment variable of the same name overrides it (CI follows the dependencies' master).
# With JPLCZ_MICROJIT_USE_INSTALLED_DEPENDENCIES, 2 and 3 are replaced by find_package (package managers).
#
# reloco is resolved before microfmt, so microfmt reuses it instead of fetching its own copy.
# The dependencies' own development targets (tests, examples, header checks, strict warnings) stay out of
# this build, and they install their packages exactly when this project installs its own. Their headers are
# SYSTEM includes, so this project's warning policy applies to its own code only; the dependencies are checked
# with their own policies in their own trees.

# The oldest releases that work (also in jplcz_microjitConfig.cmake).
set(JPLCZ_MICROJIT_RELOCO_VERSION 0.14.0)
set(JPLCZ_MICROJIT_MICROFMT_VERSION 0.10.0)

include(FetchContent)

function(_jplcz_microjit_dependency name target repository)
    string(TOUPPER "${name}" upper)
    if(TARGET ${target})
        return()
    endif()

    if(JPLCZ_MICROJIT_USE_INSTALLED_DEPENDENCIES)
        find_package(jplcz_${name} ${JPLCZ_MICROJIT_${upper}_VERSION} CONFIG REQUIRED GLOBAL)
        return()
    endif()

    set(JPLCZ_MICROJIT_${upper}_SOURCE_DIR "" CACHE PATH
        "Path to a local jplcz_${name} checkout to use instead of fetching it")
    if(NOT JPLCZ_MICROJIT_${upper}_SOURCE_DIR AND DEFINED ENV{JPLCZ_MICROJIT_${upper}_SOURCE_DIR})
        set(JPLCZ_MICROJIT_${upper}_SOURCE_DIR "$ENV{JPLCZ_MICROJIT_${upper}_SOURCE_DIR}" CACHE PATH
            "Path to a local jplcz_${name} checkout to use instead of fetching it" FORCE)
    endif()
    set(JPLCZ_MICROJIT_${upper}_GIT_REPOSITORY "${repository}" CACHE STRING
        "Git repository to fetch jplcz_${name} from when JPLCZ_MICROJIT_${upper}_SOURCE_DIR is unset")
    set(tag "v${JPLCZ_MICROJIT_${upper}_VERSION}")
    if(DEFINED ENV{JPLCZ_MICROJIT_${upper}_GIT_TAG})
        set(tag "$ENV{JPLCZ_MICROJIT_${upper}_GIT_TAG}")
    endif()
    set(JPLCZ_MICROJIT_${upper}_GIT_TAG "${tag}" CACHE STRING
        "Git tag or commit to fetch jplcz_${name} from when JPLCZ_MICROJIT_${upper}_SOURCE_DIR is unset")

    set(_system "")
    if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.25)
        set(_system SYSTEM)
    endif()
    if(JPLCZ_MICROJIT_${upper}_SOURCE_DIR)
        message(STATUS "jplcz_microjit: using jplcz_${name} from ${JPLCZ_MICROJIT_${upper}_SOURCE_DIR}")
        FetchContent_Declare(jplcz_${name} SOURCE_DIR "${JPLCZ_MICROJIT_${upper}_SOURCE_DIR}" ${_system})
    else()
        FetchContent_Declare(jplcz_${name}
            GIT_REPOSITORY "${JPLCZ_MICROJIT_${upper}_GIT_REPOSITORY}"
            GIT_TAG "${JPLCZ_MICROJIT_${upper}_GIT_TAG}"
            GIT_SHALLOW TRUE
            ${_system}
        )
    endif()

    foreach(opt BUILD_TESTS BUILD_EXAMPLES BUILD_DEMOS BUILD_BENCHMARKS BUILD_HEADER_CHECKS BUILD_MANPAGES
                BUILD_TIDY CHECK_NO_STD_TYPES ENABLE_STRICT_WARNINGS ENABLE_UNSAFE_BUFFER_USAGE ENABLE_WERROR)
        set(JPLCZ_${upper}_${opt} OFF CACHE BOOL "" FORCE)
    endforeach()
    set(JPLCZ_${upper}_INSTALL ${JPLCZ_MICROJIT_INSTALL} CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(jplcz_${name})

    if(NOT TARGET ${target})
        message(FATAL_ERROR "jplcz_microjit: jplcz_${name} did not define ${target}")
    endif()
endfunction()

_jplcz_microjit_dependency(reloco jplcz_reloco::reloco "https://github.com/jplcz/reloco.git")
_jplcz_microjit_dependency(microfmt jplcz_microfmt::microfmt "https://github.com/jplcz/microfmt.git")
