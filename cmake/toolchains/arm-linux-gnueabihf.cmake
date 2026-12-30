# SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
#
# SPDX-License-Identifier: BSD-2-Clause

set(MICROJIT_CROSS_TRIPLE arm-linux-gnueabihf)
set(MICROJIT_CROSS_PROCESSOR armv7)
set(MICROJIT_CROSS_QEMU qemu-arm)
include(${CMAKE_CURRENT_LIST_DIR}/clang-linux-cross.cmake)
