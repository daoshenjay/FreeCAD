# SPDX-License-Identifier: LGPL-2.1-or-later

add_subdirectory(App)
if(BUILD_GUI)
    add_subdirectory(Gui)
endif(BUILD_GUI)

set(SWDTM_Scripts
    Init.py
)

if(BUILD_GUI)
    list (APPEND SWDTM_Scripts InitGui.py)
endif(BUILD_GUI)

add_custom_target(SWDTMScripts ALL
    SOURCES ${SWDTM_Scripts}
)

fc_target_copy_resource_flat(SWDTMScripts
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_BINARY_DIR}/Mod/SWDTM
    ${SWDTM_Scripts}
)

install(
    FILES
        ${SWDTM_Scripts}
    DESTINATION
        Mod/SWDTM
)

# Python API 自检脚本与使用示例：随模块一起拷贝到构建目录/安装目录的 tests 子目录，
# 可用 FreeCADCmd 直接运行（见 doc/DEVELOPMENT.md）。
set(SWDTM_Tests
    tests/example_dtm_create.py
    tests/test_dtm_api.py
    tests/test_layer_polylines.py
)

add_custom_target(SWDTMTests ALL
    SOURCES ${SWDTM_Tests}
)

fc_copy_sources(SWDTMTests
    ${CMAKE_BINARY_DIR}/Mod/SWDTM
    ${SWDTM_Tests}
)

install(
    FILES
        ${SWDTM_Tests}
    DESTINATION
        Mod/SWDTM/tests
)
