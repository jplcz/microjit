# SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
#
# SPDX-License-Identifier: BSD-2-Clause

# jplcz_microjit_code_flags(<var>): flags for microjit's own code where this project compiles it (the shared library and
# the freestanding check), so that it can run in a kernel. Header-only users compile it with their own flags, which in a
# kernel already include these.
#
#   - no vector or floating-point registers. Kernels do not save them on entry, so a translator that touched them
#     would corrupt the interrupted program. (Generated code is separate: it may use them if its caller allows it.)
#   - no calls to libgcc's out-of-line atomics on AArch64, which a kernel does not have.
#
# Each candidate is accepted only if the target's standard headers still compile with it: Clang's x86
# -mgeneral-regs-only also removes x87, which breaks libstdc++'s long double overloads, so x86 falls back to
# -mno-sse -mno-mmx there. A target with neither (32-bit Arm, RISC-V) only gets a message.

include_guard(GLOBAL)
include(CheckCXXSourceCompiles)

function(jplcz_microjit_code_flags out_var)
    set(probe_source "#include <atomic>\n#include <bit>\n#include <cstdlib>\n#include <type_traits>\nint main() { std::atomic<unsigned> a{0}; return std::abs(static_cast<int>(a.load())); }\n")
    set(flags "")
    foreach(candidate "-mgeneral-regs-only" "-mno-sse -mno-mmx")
        string(MAKE_C_IDENTIFIER "JPLCZ_MICROJIT_HAS${candidate}" probe)
        set(CMAKE_REQUIRED_FLAGS "${candidate}")
        check_cxx_source_compiles("${probe_source}" ${probe})
        if(${probe})
            separate_arguments(flags UNIX_COMMAND "${candidate}")
            break()
        endif()
    endforeach()
    if(flags STREQUAL "")
        message(STATUS "jplcz_microjit: no flag keeps code off vector and FP registers with this compiler")
    endif()
    foreach(candidate -mno-implicit-float -mno-outline-atomics)
        string(MAKE_C_IDENTIFIER "JPLCZ_MICROJIT_HAS${candidate}" probe)
        set(CMAKE_REQUIRED_FLAGS "${candidate} -Werror")
        check_cxx_source_compiles("${probe_source}" ${probe})
        if(${probe})
            list(APPEND flags ${candidate})
        endif()
    endforeach()
    set(${out_var} "${flags}" PARENT_SCOPE)
endfunction()
