// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

// What a kernel's own reloco configuration provides: where assertion failures go, and no malloc by default.

#define RELOCO_DEFAULT_ALLOCATOR_CUSTOM 1

extern "C" [[noreturn]] void microjit_test_panic(const char *expression, const char *file, int line,
                                                 const char *message) noexcept;

#define RELOCO_KERNEL_PANIC(expression, file, line, message)                                                           \
  ::microjit_test_panic((expression), (file), (line), (message))
