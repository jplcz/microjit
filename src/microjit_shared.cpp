// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// The one translation unit of the shared library (JPLCZ_MICROJIT_BUILD_SHARED). CMake defines MICROJIT_SHARED and
// MICROJIT_SHARED_BUILD, so the header below emits and exports every MICROJIT_API function.
#include <microjit/microjit_compile.hpp>
