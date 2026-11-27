# SPDX-License-Identifier: LGPL-2.1-or-later

include_directories(
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_CURRENT_BINARY_DIR}
    ${OCC_INCLUDE_DIR}
)

# Part / OCC: SWDTM 命令需要读取参考文档里 DWGLineGroup 的 OCC Shape,
# 把等高线折线作为断链线参与 DTM(与 SWDWG App 的链接方式一致)。
set(SWDTMGui_LIBS
    SWDTM
    FreeCADGui
    Part
    ${OCC_LIBRARIES}
    ${OCC_DEBUG_LIBRARIES}
)

qt_add_resources(SWDTM_QRC_SRCS Resources/SWDTM.qrc)

SET(SWDTMGui_SRCS
    ${SWDTM_QRC_SRCS}
    AppSWDTMGui.cpp
    Command.cpp
    PreCompiled.h
    ViewProviderDTM.cpp
    ViewProviderDTM.h
    Workbench.cpp
    Workbench.h
)

add_library(SWDTMGui SHARED ${SWDTMGui_SRCS})
target_link_libraries(SWDTMGui ${SWDTMGui_LIBS})

SET_BIN_DIR(SWDTMGui SWDTMGui /Mod/SWDTM)
SET_PYTHON_PREFIX_SUFFIX(SWDTMGui)

# 自建工作台：GUI 的 pyd 也装进模块自己的目录（与 App 的 pyd 同处）。
install(TARGETS SWDTMGui
    RUNTIME DESTINATION Mod/SWDTM
    LIBRARY DESTINATION Mod/SWDTM
)
