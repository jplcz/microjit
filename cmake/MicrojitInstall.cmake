# SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
#
# SPDX-License-Identifier: BSD-2-Clause

include(CMakePackageConfigHelpers)

set(JPLCZ_MICROJIT_INSTALL_CMAKEDIR "${CMAKE_INSTALL_DATADIR}/cmake/jplcz_microjit" CACHE STRING
    "Install destination for the jplcz_microjit CMake package (relative to CMAKE_INSTALL_PREFIX)")

set(_jplcz_microjit_install_targets jplcz_microjit jplcz_microjit_shared jplcz_microjit_shared_export)
if(JPLCZ_MICROJIT_BUILD_SHARED)
    list(APPEND _jplcz_microjit_install_targets jplcz_microjit_so)
endif()

install(DIRECTORY include/ DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
install(FILES LICENSE README.md DESTINATION "${CMAKE_INSTALL_DOCDIR}")
install(TARGETS ${_jplcz_microjit_install_targets}
    EXPORT jplcz_microjitTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
)
install(EXPORT jplcz_microjitTargets
    NAMESPACE jplcz_microjit::
    DESTINATION "${JPLCZ_MICROJIT_INSTALL_CMAKEDIR}"
)

configure_package_config_file(
    "${CMAKE_CURRENT_LIST_DIR}/jplcz_microjitConfig.cmake.in"
    "${PROJECT_BINARY_DIR}/jplcz_microjitConfig.cmake"
    INSTALL_DESTINATION "${JPLCZ_MICROJIT_INSTALL_CMAKEDIR}"
)
write_basic_package_version_file(
    "${PROJECT_BINARY_DIR}/jplcz_microjitConfigVersion.cmake"
    COMPATIBILITY SameMinorVersion
)
install(FILES
    "${PROJECT_BINARY_DIR}/jplcz_microjitConfig.cmake"
    "${PROJECT_BINARY_DIR}/jplcz_microjitConfigVersion.cmake"
    DESTINATION "${JPLCZ_MICROJIT_INSTALL_CMAKEDIR}"
)
