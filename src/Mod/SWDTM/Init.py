# SPDX-License-Identifier: LGPL-2.1-or-later

# FreeCAD init script of the SWDTM module
# (c) 2001 Juergen Riegel LGPL

# 在 FreeCAD 启动时加载 App 模块。这会触发 SWDTM.pyd 的
# PyInit_SWDTM 入口，从而执行 AppSWDTM.cpp 中的模块初始化与
# test() 调试输出（输出到 Report View）。
import SWDTM
