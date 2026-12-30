# SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
#
# SPDX-License-Identifier: BSD-2-Clause

# jplcz_microjit_tidy: runs reloco-tidy over every header (through the units of the header check), src/ and tests/, with
# the repository's .clang-tidy: all checks, as errors. Kept as a separate target so normal builds stay fast.
#
#   cmake -B build -DJPLCZ_MICROJIT_BUILD_TIDY=ON -DRELOCO_TIDY_PLUGIN=/path/to/libreloco-tidy.so
#   ninja -C build jplcz_microjit_tidy
#
# The plugin must be built with Clang against the same LLVM major version as the clang-tidy that loads it
# (reloco CODING_STANDARDS 2.1, 2.2).

set(RELOCO_TIDY_PLUGIN "" CACHE FILEPATH "Path to libreloco-tidy.so")
set(RELOCO_TIDY_EXECUTABLE "" CACHE FILEPATH "clang-tidy matching the plugin's LLVM major version")

if(NOT RELOCO_TIDY_PLUGIN)
    message(WARNING "jplcz_microjit: JPLCZ_MICROJIT_BUILD_TIDY needs RELOCO_TIDY_PLUGIN; "
                    "jplcz_microjit_tidy is not available")
    return()
endif()

if(NOT RELOCO_TIDY_EXECUTABLE)
    find_program(JPLCZ_MICROJIT_CLANG_TIDY NAMES clang-tidy-24 clang-tidy)
    set(_jplcz_microjit_tidy_bin "${JPLCZ_MICROJIT_CLANG_TIDY}")
else()
    set(_jplcz_microjit_tidy_bin "${RELOCO_TIDY_EXECUTABLE}")
endif()
if(NOT _jplcz_microjit_tidy_bin)
    message(WARNING "jplcz_microjit: clang-tidy not found; jplcz_microjit_tidy is not available")
    return()
endif()

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# One target per file, so that the build tool runs them at the same time.
add_custom_target(jplcz_microjit_tidy COMMENT "reloco-tidy (all checks, headers, src and tests)")
set(_seen "")
foreach(target IN ITEMS jplcz_microjit_header_check_cxx17 jplcz_microjit_so jplcz_microjit_header_only_tests
                        jplcz_microjit_freestanding_check)
    if(NOT TARGET ${target})
        message(WARNING "jplcz_microjit: no target ${target}; jplcz_microjit_tidy does not check its files")
        continue()
    endif()
    get_target_property(_sources ${target} SOURCES)
    get_target_property(_directory ${target} SOURCE_DIR)
    foreach(source IN LISTS _sources)
        cmake_path(ABSOLUTE_PATH source BASE_DIRECTORY "${_directory}" OUTPUT_VARIABLE _abs)
        cmake_path(GET _abs STEM _name)
        if(_name IN_LIST _seen)
            continue()
        endif()
        list(APPEND _seen "${_name}")
        add_custom_target(jplcz_microjit_tidy_${_name}
            COMMAND "${_jplcz_microjit_tidy_bin}" "--load=${RELOCO_TIDY_PLUGIN}"
                    "--config-file=${PROJECT_SOURCE_DIR}/.clang-tidy" --warnings-as-errors=*
                    -p "${PROJECT_BINARY_DIR}" --quiet "${_abs}"
            WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
            COMMENT "reloco-tidy ${_name}"
            VERBATIM
        )
        add_dependencies(jplcz_microjit_tidy jplcz_microjit_tidy_${_name})
    endforeach()
endforeach()
