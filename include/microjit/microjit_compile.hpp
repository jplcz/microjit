// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/**
 * @file microjit_compile.hpp
 * @brief Every header of microjit: for the one translation unit that builds it as a shared library.
 *
 * With `MICROJIT_SHARED` and `MICROJIT_SHARED_BUILD` defined, including this emits every `MICROJIT_API` function. CMake
 * does it for you (`JPLCZ_MICROJIT_BUILD_SHARED`, target `jplcz_microjit::microjit-so`); to put microjit into a library
 * of your own, link that library to `jplcz_microjit::microjit-shared-export` and include this in one file. New headers
 * are added here.
 */

#include <microjit/arch/aarch64/encoder.hpp>
#include <microjit/arch/arch.hpp>
#include <microjit/arch/riscv/encoder.hpp>
#include <microjit/arch/thumb/encoder.hpp>
#include <microjit/arch/x86_64/encoder.hpp>
#include <microjit/codegen/aarch64.hpp>
#include <microjit/codegen/allocation.hpp>
#include <microjit/codegen/generator.hpp>
#include <microjit/codegen/machine_code.hpp>
#include <microjit/codegen/riscv.hpp>
#include <microjit/codegen/selection.hpp>
#include <microjit/codegen/stack_areas.hpp>
#include <microjit/codegen/switching.hpp>
#include <microjit/codegen/thumb.hpp>
#include <microjit/codegen/x86_64.hpp>
#include <microjit/detail/compat.hpp>
#include <microjit/ir/builder.hpp>
#include <microjit/ir/eval.hpp>
#include <microjit/ir/interpreter.hpp>
#include <microjit/ir/lower_long.hpp>
#include <microjit/ir/module.hpp>
#include <microjit/ir/optimizer.hpp>
#include <microjit/ir/profile.hpp>
#include <microjit/ir/text.hpp>
#include <microjit/ir/type.hpp>
#include <microjit/ir/verifier.hpp>
#include <microjit/os/backend.hpp>
#include <microjit/os/backend_archetype.hpp>
#include <microjit/os/flat_memory.hpp>
