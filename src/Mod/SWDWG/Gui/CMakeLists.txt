# SPDX-License-Identifier: LGPL-2.1-or-later

include_directories(
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_CURRENT_BINARY_DIR}
)

set(SWDWGGui_LIBS
    SWDWG
    FreeCADGui
)

qt_add_resources(SWDWG_QRC_SRCS Resources/SWDWG.qrc)

SET(SWDWGGui_SRCS
    ${SWDWG_QRC_SRCS}
    AppSWDWGGui.cpp
    Command.cpp
    PreCompiled.h
    ViewProviderDWGLineGroup.cpp
    ViewProviderDWGLineGroup.h
    ViewProviderDWGText.cpp
    ViewProviderDWGText.h
    ViewProviderDWGSurfaceMesh.cpp
    ViewProviderDWGSurfaceMesh.h
    ViewProviderDWGDimension.cpp
    ViewProviderDWGDimension.h
    ViewProviderMultiInstanceTest.cpp
    ViewProviderMultiInstanceTest.h
)

add_library(SWDWGGui SHARED ${SWDWGGui_SRCS})
target_link_libraries(SWDWGGui ${SWDWGGui_LIBS})

SET_BIN_DIR(SWDWGGui SWDWGGui /Mod/SWDWG)
SET_PYTHON_PREFIX_SUFFIX(SWDWGGui)

# 自建工作台：GUI 的 pyd 也装进模块自己的目录（与 App 的 pyd 同处），
# 这样 "Mod/SWDWG" 一个目录就是该模块的全部运行期文件。
install(TARGETS SWDWGGui
    RUNTIME DESTINATION Mod/SWDWG
    LIBRARY DESTINATION Mod/SWDWG
)

# The module icon is also installed as a plain resource so that Python code and
# documentation can reference it by path, the same layout as the Material and
# Import modules. It lives inside the module directory together with the pyd
# files, so the whole module can be replaced as one folder.
install(
    DIRECTORY
        Resources
    DESTINATION
        Mod/SWDWG
)
