// SPDX-License-Identifier: LGPL-2.1-or-later

/***************************************************************************
 *   Copyright (c) 2026 SWDTM                                              *
 *                                                                         *
 *   This file is part of the FreeCAD CAx development system.              *
 *                                                                         *
 *   This library is free software; you can redistribute it and/or         *
 *   modify it under the terms of the GNU Library General Public           *
 *   License as published by the Free Software Foundation; either          *
 *   version 2 of the License, or (at your option) any later version.      *
 *                                                                         *
 *   This library  is distributed in the hope that it will be useful,      *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU Library General Public License for more details.                  *
 *                                                                         *
 *   You should have received a copy of the GNU Library General Public     *
 *   License along with this library; see the file COPYING.LIB. If not,    *
 *   write to the Free Software Foundation, Inc., 59 Temple Place,         *
 *   Suite 330, Boston, MA  02111-1307, USA                                *
 *                                                                         *
 ***************************************************************************/

// 从 DWG 导入的参考文档里按**图层**提取线对象折线（"多图层合并提取等高线折线"）。
//
// 数据来源：SWDWG::DWGLineGroup 的 DWGSourceShape（OCC 几何；`PropertyShapeBinary`
// 派生自 Part::PropertyPartShape）。为不引入对 SWDWG 模块的编译期依赖，这里与
// Gui 命令一样**按类型名/属性名**访问：
//   TypeId == "SWDWG::DWGLineGroup"、属性 "Layer"、"DWGSourceShape"。
//
// 单位：DWGSourceShape 里的坐标**已经是 FreeCAD 内部 mm**（DWG 导入时已按图纸单位
// 换算到文档单位；实测 DGX 图层 Shape.BoundBox 的 X 跨度为 8386667.4、Z 为
// 440000..780000，即 8.39 km / 440~780 m 的真实地形），因此常规调用传
// `mmPerUnit = 1.0`。该参数保留是为了让 GUI 的"源长度单位"下拉仍能处理手工构造 /
// 旧版数据。本模块输出的折线顶点一律是内部 **mm**，Python 接口再除以 1000 得到米。

#ifndef SWDTM_LAYERPOLYLINES_H
#define SWDTM_LAYERPOLYLINES_H

#include <Base/Vector3D.h>
#include <Mod/SWDTM/SWDTMGlobal.h>

#include <string>
#include <vector>

namespace App
{
class Document;
class DocumentObject;
}  // namespace App

namespace SWDTM
{

/// 读对象的字符串属性（按属性名访问，不依赖具体类型定义）；没有该属性或类型
/// 不符时返回空串。App 与 Gui 共用这一份实现，避免各自复制一份。
SWDTMExport std::string objectStringProperty(App::DocumentObject* obj, const char* name);

/// 该对象是不是 DWG 线对象组（按 TypeId 名判断，不依赖 SWDWG 模块）。
SWDTMExport bool isDwgLineGroupObject(const App::DocumentObject* obj);

/// 容器的直接成员（按属性名取 "Group"，即 App::Part / 图层组的成员链；
/// 没有该属性的对象返回空表）。返回**属性内部的引用**，不做拷贝 ——
/// 遍历容器树时这个函数会被调用很多次，拷贝会白白放大开销。
SWDTMExport const std::vector<App::DocumentObject*>&
groupMembers(App::DocumentObject* obj);

/// 收集**一个容器**下的折线：SWDWG 导入结果按 App::Part 组织
/// （"DWG" -> "图层: <name>" -> "<kind>" -> SWDWG::DWGLineGroup），
/// 这里沿 Group 成员**递归**下钻，把碰到线对象的几何串成折线。
///
/// \param container   容器对象；传 DWGLineGroup 自身也行（等效于只取它）
/// \param mmPerUnit   源坐标 -> 内部 mm 的系数
/// \param outLines    出参：折线顶点表（**内部 mm**，已过滤掉不足 2 点的残段）
/// \param lineGroups  出参：容器内收集到的 DWGLineGroup 对象个数
/// \param groupsWithShape 出参：其中真正读到几何的对象个数
/// \return 折线数（= outLines.size()）
SWDTMExport int collectContainerPolylines(App::DocumentObject* container,
                                          double mmPerUnit,
                                          std::vector<std::vector<Base::Vector3d>>& outLines,
                                          int& lineGroups,
                                          int& groupsWithShape);

/// 收集**单个图层**的折线。
///
/// 一个 DWGLineGroup 的原始几何里按（图层+颜色+线型）混有多条线，这里按端点
/// 坐标串链，断开的线段各自成为独立折线；闭环不重复首点。
///
/// \param doc          参考文档（含 DWGLineGroup 对象）
/// \param layer        图层名（空字符串在数据侧记为 "(no layer)"）
/// \param mmPerUnit    源坐标 -> 内部 mm 的系数
/// \param outLines     出参：折线顶点表（**内部 mm**，已过滤掉不足 2 点的残段）
/// \param layerGroups  出参：命中的 DWGLineGroup 对象个数
/// \param groupsWithShape 出参：其中真正读到几何的对象个数
/// \return 折线数（= outLines.size()）
SWDTMExport int collectLayerPolylines(App::Document* doc,
                                      const std::string& layer,
                                      double mmPerUnit,
                                      std::vector<std::vector<Base::Vector3d>>& outLines,
                                      int& layerGroups,
                                      int& groupsWithShape);

}  // namespace SWDTM

#endif  // SWDTM_LAYERPOLYLINES_H
