# SPDX-License-Identifier: LGPL-2.1-or-later

# LibreDWG is mandatory for this workbench: the sources include dwg.h
# unconditionally, so without the library the build only fails later, inside
# the compile step. Resolve it here and skip the whole workbench with an
# explicit message instead (the App subdirectory consumes the same cache
# variable).
set(SWDWG_LIBREDWG_DIR "${SWDWG_LIBREDWG_DIR}" CACHE PATH
    "Path to the LibreDWG directory containing include/dwg.h and the built library")
if(NOT SWDWG_LIBREDWG_DIR)
    set(SWDWG_LIBREDWG_DIR "D:/libredwg-master/libredwg")
endif()

set(SWDWG_LIBREDWG_OK FALSE)
if(EXISTS "${SWDWG_LIBREDWG_DIR}/include/dwg.h")
    foreach(_swdwg_lib_candidate
            "${SWDWG_LIBREDWG_DIR}/lib/libredwg.lib"
            "${SWDWG_LIBREDWG_DIR}/src/.libs/libredwg.a"
            "${SWDWG_LIBREDWG_DIR}/src/libredwg.lib"
            "${SWDWG_LIBREDWG_DIR}/Release/libredwg.lib")
        if(EXISTS "${_swdwg_lib_candidate}")
            set(SWDWG_LIBREDWG_OK TRUE)
            break()
        endif()
    endforeach()
endif()
unset(_swdwg_lib_candidate)

if(NOT SWDWG_LIBREDWG_OK)
    message(WARNING
        "SWDWG: LibreDWG not found in '${SWDWG_LIBREDWG_DIR}'. "
        "The SWDWG workbench is skipped; configure with "
        "-DSWDWG_LIBREDWG_DIR=<dir with include/dwg.h and lib/libredwg.lib> to enable it.")
    return()
endif()

add_subdirectory(App)
if(BUILD_GUI)
    add_subdirectory(Gui)
endif(BUILD_GUI)

set(SWDWG_Scripts
    Init.py
    # ======================= 导出功能 BEGIN =======================
    # File > Export 的 DWG 适配模块（FreeCAD 导出注册表只认 Python 模块名）
    export_dwg.py
    # ======================= 导出功能 END =========================
)

if(BUILD_GUI)
    list (APPEND SWDWG_Scripts InitGui.py)
endif(BUILD_GUI)

add_custom_target(SWDWGScripts ALL
    SOURCES ${SWDWG_Scripts}
)

fc_target_copy_resource_flat(SWDWGScripts
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_BINARY_DIR}/Mod/SWDWG
    ${SWDWG_Scripts}
)

install(
    FILES
        ${SWDWG_Scripts}
    DESTINATION
        Mod/SWDWG
)
