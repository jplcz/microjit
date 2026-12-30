// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/**
 * @file compat.hpp
 * @brief Version and linkage macros of microjit; every other header includes it first.
 *
 * `MICROJIT_API` marks each non-template function whose body is in an `.ipp` file, as `RELOCO_API` does in reloco
 * (reloco `docs/shared-library.md`):
 *
 * | Defined | `MICROJIT_API` | The `.ipp` bodies |
 * |---|---|---|
 * | nothing (default) | `inline` | in every translation unit: header-only |
 * | `MICROJIT_SHARED` | a declaration | not included: they come from the library |
 * | `MICROJIT_SHARED` and `MICROJIT_SHARED_BUILD` | exported | emitted here: the one unit that makes the library |
 *
 * Every translation unit of a program must agree on `MICROJIT_SHARED`. The CMake targets take care of that.
 */

#include <reloco/detail/compat.hpp>

#define MICROJIT_VERSION_MAJOR 0
#define MICROJIT_VERSION_MINOR 1
#define MICROJIT_VERSION_PATCH 0

#if !defined(MICROJIT_SHARED)
#define MICROJIT_API inline
#define MICROJIT_SHARED_PROVIDE_DEFINITIONS 1
#elif defined(MICROJIT_SHARED_BUILD)
#if defined(_WIN32)
#define MICROJIT_API __declspec(dllexport)
#elif RELOCO_HAS_ATTRIBUTE(visibility)
#define MICROJIT_API __attribute__((visibility("default")))
#else
#define MICROJIT_API
#endif
#define MICROJIT_SHARED_PROVIDE_DEFINITIONS 1
#else
#if defined(_WIN32)
#define MICROJIT_API __declspec(dllimport)
#else
#define MICROJIT_API
#endif
#define MICROJIT_SHARED_PROVIDE_DEFINITIONS 0
#endif
