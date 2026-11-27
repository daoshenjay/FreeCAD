# SPDX-License-Identifier: LGPL-2.1-or-later

# swdtm DTM 算法静态库根目录（包含 include/ 与 lib/，由独立的 dtm_swdtm 工程构建）
set(SWDTM_DTM_LIB_DIR "E:/FreeCADWS/dtm" CACHE PATH
    "Path to the swdtm DTM algorithm library (contains include/ and lib/)")

# Part / OCC：LayerPolylines 需要读取 DWGLineGroup.DWGSourceShape 的 OCC 几何
# （按图层还原等高线折线），与 SWDWG App / SWDTM Gui 的链接方式一致。
set(SWDTM_LIBS
    FreeCADApp
    Part
    ${OCC_LIBRARIES}
    ${OCC_DEBUG_LIBRARIES}
)

# FeatureDTM 的 Python 绑定：FeatureDTM.pyi 声明接口，generate_from_py 生成
# ${CMAKE_CURRENT_BINARY_DIR}/FeatureDTMPy.h/.cpp，方法体在 FeatureDTMPyImp.cpp
# 中手写实现（该文件已存在，生成器不会覆盖）。
generate_from_py(FeatureDTM)

SET(SWDTM_Python_SRCS
    FeatureDTM.pyi
    FeatureDTMPyImp.cpp
)
SOURCE_GROUP("Python" FILES ${SWDTM_Python_SRCS})

SET(SWDTM_SRCS
    AppSWDTM.cpp
    DTMTest.cpp
    DTMTest.h
    FeatureDTM.cpp
    FeatureDTM.h
    LayerPolylines.cpp
    LayerPolylines.h
    PropertyIndexList.cpp
    PropertyIndexList.h
    PreCompiled.h
    ${SWDTM_Python_SRCS}
)

add_library(SWDTM SHARED ${SWDTM_SRCS})
target_link_libraries(SWDTM ${SWDTM_LIBS})

# 生成的 FeatureDTMPy.h/.cpp 位于构建目录；FeatureDTMPy.h 里以
# <Mod/SWDTM/App/FeatureDTM.h> 和 <App/GeoFeaturePy.h> 的形式包含头文件，
# 因此源码根与构建产物根都要在搜索路径上。
target_include_directories(SWDTM PRIVATE
    ${CMAKE_BINARY_DIR}
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_BINARY_DIR}/src
    ${CMAKE_CURRENT_BINARY_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${OCC_INCLUDE_DIR}
)


SET_BIN_DIR(SWDTM SWDTM /Mod/SWDTM)
SET_PYTHON_PREFIX_SUFFIX(SWDTM)

# 自建工作台：运行期文件都收在自己的目录里，方便单独重编后整体替换。
# pyd 与 Init.py/InitGui.py 同处 Mod/SWDTM；只有 import 库（.lib）仍进 lib。
install(TARGETS SWDTM
    RUNTIME DESTINATION Mod/SWDTM
    LIBRARY DESTINATION Mod/SWDTM
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)

# ----------------------------------------------------------------------------
#  连接外部 DTM 算法静态库（dtm_swdtm/lib/swdtm.lib）
# ----------------------------------------------------------------------------
if(EXISTS "${SWDTM_DTM_LIB_DIR}/lib/swdtm.lib")
    target_include_directories(SWDTM PRIVATE "${SWDTM_DTM_LIB_DIR}/include")
    target_link_libraries(SWDTM "${SWDTM_DTM_LIB_DIR}/lib/swdtm.lib")

    # 头文件展开需与库编译宏保持一致（尤其 dtmevars.h 的全局变量走 extern
    # 声明分支，否则生成 __declspec(dllimport) 会导致静态库链接失败）
    target_compile_definitions(SWDTM PRIVATE
        WIN32
        BC_NOMDLENV
        BCIVILDTM_EXPORTS
        BCGEOM_EXPORTS
        _VISCXX
        __BENTLEYDTM_BUILD__
    )
    message(STATUS "SWDTM: 已连接 DTM 算法库 -> ${SWDTM_DTM_LIB_DIR}")
else()
    message(WARNING "SWDTM: 未找到 DTM 算法库 ${SWDTM_DTM_LIB_DIR}/lib/swdtm.lib，DTM 功能将不可用")
endif()
