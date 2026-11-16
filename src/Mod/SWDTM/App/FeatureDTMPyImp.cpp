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

// FeatureDTM 的 Python 方法实现。
// 声明来自 FeatureDTM.pyi 生成的 FeatureDTMPy.h / FeatureDTMPy.cpp，
// 这里只实现「方法体」，属性的读写由基类 App.GeoFeature 的绑定完成。
//
// ★ 单位约定：Python 方法接口的坐标 / 长度 / 面积 / 体积一律用**米制基本单位**
//   （m / m^2 / m^3）；C++ 侧与 DTM 库内部一律用 FreeCAD 内部单位**毫米**
//   （mm / mm^2 / mm^3）。换算集中在本文件：入参在进库前乘系数，出参在返回
//   Python 前除系数（见下方 lenIn/lenOut/areaIn/areaOut/volIn/volOut/ptIn/ptOut）。
//   角度（度）、比例、计数、布尔、枚举不换算。FreeCAD 属性（如
//   MaxEdgeLength / ContourInterval 是 App::PropertyLength）与 .FCStd 存档
//   仍是 FreeCAD 原生语义（mm），本约定只作用于方法调用。

#include <App/Application.h>     // 按名取文档（layerPolylines 的 document 参数）
#include <App/Document.h>        // 取本对象所属文档（toMeshObject 用）
#include <App/DocumentObjectPy.h>  // 识别 DocumentObject 参数（layerPolylines 的容器）
#include <Base/Console.h>
#include <Base/GeometryPyCXX.h>  // Py::Vector（VectorPy.h 只是生成的类型头，不含 Py::Vector）
#include <Base/Vector3D.h>

#include "FeatureDTMPy.h"
#include "FeatureDTMPy.cpp"

#include "LayerPolylines.h"  // 按图层从 DWG 线对象提取折线（App 侧实现）

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

using namespace SWDTM;

namespace
{

// ------------------------------------------------------------------
// 单位约定（Python 接口 <-> C++ / DTM 库内部）
// ------------------------------------------------------------------
// Python 侧：所有**坐标、长度、面积、体积**一律使用国际单位制基本单位 ——
//            米（m）、平方米（m^2）、立方米（m^3）。
// C++ 侧：DTM 库与 FreeCAD 属性沿用 FreeCAD 内部单位 —— 毫米（mm）。
// 换算只发生在本文件：入参在进入库之前乘、出参在返回 Python 之前除。
// 因此 .FCStd 存档格式、ViewProvider 渲染，以及其它直接读 TINPoints /
// Triangles 属性的 C++ 消费者（如 Infra3D_Roadway）看到的仍然是 mm，
// 完全不受本约定影响。
// 不换算的量：角度（度）、比例、计数、布尔、枚举。
constexpr double kMeterToMm = 1000.0;
constexpr double kMmToMeter = 1.0 / kMeterToMm;
constexpr double kM2ToMm2 = 1.0e6;
constexpr double kMm2ToM2 = 1.0 / kM2ToMm2;
constexpr double kM3ToMm3 = 1.0e9;
constexpr double kMm3ToM3 = 1.0 / kM3ToMm3;

/// 长度入参：米 -> 毫米
inline double lenIn(double meters)
{
    return meters * kMeterToMm;
}

/// 长度出参：毫米 -> 米
inline double lenOut(double mm)
{
    return mm * kMmToMeter;
}

/// 面积入参：平方米 -> 平方毫米
/// （当前没有"以面积为入参"的方法，预留以保持换算工具成对齐全）
[[maybe_unused]] inline double areaIn(double m2)
{
    return m2 * kM2ToMm2;
}

/// 面积出参：平方毫米 -> 平方米
inline double areaOut(double mm2)
{
    return mm2 * kMm2ToM2;
}

/// 体积入参：立方米 -> 立方毫米
/// （同上，预留）
[[maybe_unused]] inline double volIn(double m3)
{
    return m3 * kM3ToMm3;
}

/// 体积出参：立方毫米 -> 立方米
inline double volOut(double mm3)
{
    return mm3 * kMm3ToM3;
}

/// 点坐标入参：米 -> 毫米
inline Base::Vector3d ptIn(const Base::Vector3d& m)
{
    return Base::Vector3d(m.x * kMeterToMm, m.y * kMeterToMm, m.z * kMeterToMm);
}

/// 点坐标出参：毫米 -> 米
inline Base::Vector3d ptOut(const Base::Vector3d& mm)
{
    return Base::Vector3d(mm.x * kMmToMeter, mm.y * kMmToMeter, mm.z * kMmToMeter);
}

// ------------------------------------------------------------------
// Python -> C++ 参数转换辅助
// ------------------------------------------------------------------

/// 单个点：既支持 Base.Vector（或任何带 x/y/z 属性的对象），
/// 也支持 (x, y[, z]) 形式的序列。
/// **Python 侧传入单位为米(m)**，这里一次性换算成库内部使用的毫米(mm)。
bool pyToVector3dMm(PyObject* item, Base::Vector3d& out)
{
    if (!item) {
        return false;
    }
    PyObject* px = PyObject_GetAttrString(item, "x");
    if (px) {
        PyObject* py = PyObject_GetAttrString(item, "y");
        PyObject* pz = PyObject_GetAttrString(item, "z");
        const double x = PyFloat_AsDouble(px);
        const double y = py ? PyFloat_AsDouble(py) : 0.0;
        const double z = pz ? PyFloat_AsDouble(pz) : 0.0;
        Py_DECREF(px);
        Py_XDECREF(py);
        Py_XDECREF(pz);
        if (PyErr_Occurred()) {
            PyErr_Clear();
        }
        else {
            out.Set(x * kMeterToMm, y * kMeterToMm, z * kMeterToMm);
            return true;
        }
    }
    else {
        PyErr_Clear();  // 不是带 x/y/z 的对象，按序列处理
    }

    PyObject* seq = PySequence_Fast(item, "point must be a Vector or an (x, y[, z]) sequence");
    if (!seq) {
        return false;
    }
    const Py_ssize_t n = PySequence_Fast_GET_SIZE(seq);
    if (n < 2) {
        Py_DECREF(seq);
        PyErr_SetString(PyExc_ValueError, "point sequence needs at least x and y");
        return false;
    }
    const double x = PyFloat_AsDouble(PySequence_Fast_GET_ITEM(seq, 0));
    const double y = PyFloat_AsDouble(PySequence_Fast_GET_ITEM(seq, 1));
    const double z = (n > 2) ? PyFloat_AsDouble(PySequence_Fast_GET_ITEM(seq, 2)) : 0.0;
    Py_DECREF(seq);
    if (PyErr_Occurred()) {
        return false;
    }
    out.Set(x * kMeterToMm, y * kMeterToMm, z * kMeterToMm);
    return true;
}

/// 点列表：[(x,y,z), ...] 或 [Vector, ...]（坐标单位为**米**，内部换算为毫米）
bool pyToPointList(PyObject* obj, std::vector<Base::Vector3d>& out)
{
    PyObject* seq = PySequence_Fast(obj, "points must be a sequence of Vector/(x, y, z) items");
    if (!seq) {
        return false;
    }
    const Py_ssize_t n = PySequence_Fast_GET_SIZE(seq);
    out.clear();
    out.reserve(static_cast<std::size_t>(n));
    for (Py_ssize_t i = 0; i < n; ++i) {
        Base::Vector3d v;
        if (!pyToVector3dMm(PySequence_Fast_GET_ITEM(seq, i), v)) {
            Py_DECREF(seq);
            return false;
        }
        out.push_back(v);
    }
    Py_DECREF(seq);
    return true;
}

/// 折线列表：[[(x,y,z), ...], ...]（坐标单位为**米**，内部换算为毫米）
bool pyToPolylineList(PyObject* obj, std::vector<std::vector<Base::Vector3d>>& out)
{
    PyObject* seq = PySequence_Fast(obj, "breaklines must be a sequence of point sequences");
    if (!seq) {
        return false;
    }
    const Py_ssize_t n = PySequence_Fast_GET_SIZE(seq);
    out.clear();
    out.reserve(static_cast<std::size_t>(n));
    for (Py_ssize_t i = 0; i < n; ++i) {
        std::vector<Base::Vector3d> line;
        if (!pyToPointList(PySequence_Fast_GET_ITEM(seq, i), line)) {
            Py_DECREF(seq);
            return false;
        }
        out.push_back(std::move(line));
    }
    Py_DECREF(seq);
    return true;
}

// ------------------------------------------------------------------
// dict 填值辅助（PyDict_SetItemString 会接管引用，临时对象需自行释放）
// ------------------------------------------------------------------
void dictSetLong(PyObject* dict, const char* key, long value)
{
    PyObject* v = PyLong_FromLong(value);
    if (v) {
        PyDict_SetItemString(dict, key, v);
        Py_DECREF(v);
    }
}

void dictSetBool(PyObject* dict, const char* key, bool value)
{
    PyObject* v = PyBool_FromLong(value ? 1 : 0);
    if (v) {
        PyDict_SetItemString(dict, key, v);
        Py_DECREF(v);
    }
}

void dictSetDouble(PyObject* dict, const char* key, double value)
{
    PyObject* v = PyFloat_FromDouble(value);
    if (v) {
        PyDict_SetItemString(dict, key, v);
        Py_DECREF(v);
    }
}

void dictSetString(PyObject* dict, const char* key, const std::string& value)
{
    PyObject* v = PyUnicode_FromString(value.c_str());
    if (v) {
        PyDict_SetItemString(dict, key, v);
        Py_DECREF(v);
    }
}

}  // namespace

// returns a string which represents the object e.g. when printed in python
std::string FeatureDTMPy::representation() const
{
    return {"<SWDTM.FeatureDTM object>"};
}

PyObject* FeatureDTMPy::getCustomAttributes(const char* /*attr*/) const
{
    return nullptr;
}

int FeatureDTMPy::setCustomAttributes(const char* /*attr*/, PyObject* /*obj*/)
{
    return 0;
}

// ------------------------------------------------------------------
// loadXYZ(filePath) -> bool
//   参数是文件路径（不是坐标），因此不涉及本文件的 m<->mm 换算：文件内容
//   的默认单位是 mm，可在注释行里用 "xyz <unit>" / "unit: <unit>" 声明
//   （支持 mm/cm/m/km/in/ft/yd），由 FeatureDTM::loadXYZ() 在读入时一次性
//   换算为 mm。存进 Points / TINPoints 的始终是 mm。
// ------------------------------------------------------------------
PyObject* FeatureDTMPy::loadXYZ(PyObject* args, PyObject* kwd)
{
    const char* path = nullptr;
    if (!PyArg_ParseTuple(args, "s", &path)) {
        return nullptr;
    }
    bool ok = false;
    PY_TRY
    {
        ok = getFeatureDTMPtr()->loadXYZ(path);
    }
    PY_CATCH;
    return Py::new_reference_to(Py::Boolean(ok));
}

// ------------------------------------------------------------------
// layerPolylines(sources[, document]) -> list[list[(x, y, z)]]
//   收集 DWG 导入的等高线折线，即 GUI「由 DWG 图层生成 DTM」命令里那一步
//   "多图层合并提取等高线折线"。
//
//   SWDWG 的导入结果按 **App::Part 容器**组织（不再是 Group）：
//       DWG (Part) -> "图层: <name>" (Part) -> "<kind>" (Part) -> DWGLineGroup
//   因此 sources 的每一项可以是：
//     * 一个容器对象（DocumentObject，如树上那个"图层: DGX" Part）——沿 Group
//       成员**递归**取其下全部 DWGLineGroup 的几何；
//     * 一个名字（str）——是文档里的对象名时按容器处理，否则按**图层名**匹配
//       DWGLineGroup 的 Layer 属性（兼容旧文档与手工构造的数据）。
//   多项结果**依次追加到同一容器**（与 GUI 命令同一语义）。
//
//   单位：DWGSourceShape 里就是 FreeCAD 内部**毫米**（DWG 导入时已按图纸单位换算
//   到文档单位），因此按 mm 读（系数 1.0），再按接口约定除以 1000 输出**米**。
//   document 指定在哪个文档里找（文档名或 Document 对象）—— DWG 参考文档通常
//   不是 DTM 所在文档；省略时用本对象所属文档。
// ------------------------------------------------------------------
PyObject* FeatureDTMPy::layerPolylines(PyObject* args, PyObject* kwd)
{
    PyObject* sourcesPy = nullptr;
    PyObject* docPy = Py_None;
    if (!PyArg_ParseTuple(args, "O|O", &sourcesPy, &docPy)) {
        return nullptr;
    }

    // sources：容器对象 / 名字（对象名或图层名）/ 由它们组成的序列
    std::vector<PyObject*> items;  // 借用引用
    PyObject* seq = nullptr;       // items 来自序列时由它持有引用
    const bool singleItem = PyUnicode_Check(sourcesPy)
                            || PyObject_TypeCheck(sourcesPy, &App::DocumentObjectPy::Type);
    if (singleItem) {
        items.push_back(sourcesPy);
    }
    else {
        seq = PySequence_Fast(
            sourcesPy, "sources must be a container/layer name, a document object, "
                       "or a sequence of those");
        if (!seq) {
            return nullptr;
        }
        const Py_ssize_t n = PySequence_Fast_GET_SIZE(seq);
        items.reserve(static_cast<std::size_t>(n));
        for (Py_ssize_t i = 0; i < n; ++i) {
            items.push_back(PySequence_Fast_GET_ITEM(seq, i));
        }
    }

    // 扫描哪个文档：默认本对象所属文档；也可传文档名或 Document 对象
    App::Document* doc = nullptr;
    if (docPy && docPy != Py_None) {
        std::string docName;
        if (PyUnicode_Check(docPy)) {
            const char* name = PyUnicode_AsUTF8(docPy);
            if (!name) {
                return nullptr;
            }
            docName = name;
        }
        else {
            PyObject* nameObj = PyObject_GetAttrString(docPy, "Name");
            if (!nameObj) {
                PyErr_SetString(PyExc_TypeError,
                                "layerPolylines(): document must be a document name "
                                "or a FreeCAD document object");
                return nullptr;
            }
            const char* name = PyUnicode_AsUTF8(nameObj);
            if (name) {
                docName = name;
            }
            Py_DECREF(nameObj);
            if (!name) {
                return nullptr;
            }
        }
        doc = App::GetApplication().getDocument(docName.c_str());
        if (!doc) {
            PyErr_Format(PyExc_ValueError,
                         "layerPolylines(): there is no open document named '%s'",
                         docName.c_str());
            return nullptr;
        }
    }
    else {
        doc = getFeatureDTMPtr()->getDocument();
    }
    if (!doc) {
        PyErr_SetString(PyExc_RuntimeError,
                        "layerPolylines(): the object is not attached to any document "
                        "and no document was given");
        return nullptr;
    }

    // 逐项收集（结果依次追加到同一容器），折线坐标是内部 mm
    std::vector<std::vector<Base::Vector3d>> lines;
    PY_TRY
    {
        auto takeOver = [&lines](std::vector<std::vector<Base::Vector3d>>& part) {
            for (std::vector<Base::Vector3d>& ln : part) {
                lines.emplace_back(std::move(ln));
            }
        };
        // 容器 -> 沿 Group 成员递归收集其下全部线对象；
        // 名字 -> 先按文档对象名（容器），找不到再按图层名。
        auto collect = [&](PyObject* item, bool& ok) {
            ok = true;
            std::vector<std::vector<Base::Vector3d>> part;
            int groups = 0;
            int withShape = 0;
            if (PyObject_TypeCheck(item, &App::DocumentObjectPy::Type)) {
                collectContainerPolylines(
                    static_cast<App::DocumentObjectPy*>(item)->getDocumentObjectPtr(),
                    1.0,
                    part,
                    groups,
                    withShape);
            }
            else if (PyUnicode_Check(item)) {
                const char* name = PyUnicode_AsUTF8(item);
                if (!name) {
                    ok = false;
                    return;
                }
                if (App::DocumentObject* obj = doc->getObject(name)) {
                    collectContainerPolylines(obj, 1.0, part, groups, withShape);
                }
                else {
                    collectLayerPolylines(doc, name, 1.0, part, groups, withShape);
                }
            }
            else {
                PyErr_SetString(PyExc_TypeError,
                                "sources must contain only names or document objects");
                ok = false;
                return;
            }
            takeOver(part);
        };

        for (PyObject* item : items) {
            bool ok = false;
            collect(item, ok);
            if (!ok) {
                if (seq) {
                    Py_DECREF(seq);
                }
                return nullptr;
            }
        }
        if (seq) {
            Py_DECREF(seq);
        }
    }
    PY_CATCH;

    // 返回 list[list[(x, y, z)]]，坐标 mm -> m
    PyObject* outer = PyList_New(static_cast<Py_ssize_t>(lines.size()));
    if (!outer) {
        return nullptr;
    }
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const std::vector<Base::Vector3d>& line = lines[i];
        PyObject* inner = PyList_New(static_cast<Py_ssize_t>(line.size()));
        if (!inner) {
            Py_DECREF(outer);
            return nullptr;
        }
        for (std::size_t j = 0; j < line.size(); ++j) {
            const Base::Vector3d p = ptOut(line[j]);
            PyObject* item = Py_BuildValue("(ddd)", p.x, p.y, p.z);
            if (!item) {
                Py_DECREF(inner);
                Py_DECREF(outer);
                return nullptr;
            }
            PyList_SET_ITEM(inner, static_cast<Py_ssize_t>(j), item);  // 接管引用
        }
        PyList_SET_ITEM(outer, static_cast<Py_ssize_t>(i), inner);
    }
    return outer;
}

// ------------------------------------------------------------------
// suggestMaxEdgeLength() -> float（**m**；0 = 输入太少、估不出来）
//   只计算、不写属性：要应用请自行赋值给 MaxEdgeLength（导入路径会自动采用，
//   见 FeatureDTM::autoFitMaxEdgeLength()）。
// ------------------------------------------------------------------
PyObject* FeatureDTMPy::suggestMaxEdgeLength(PyObject* args)
{
    if (!PyArg_ParseTuple(args, "")) {
        return nullptr;
    }
    double suggested = 0.0;
    PY_TRY
    {
        suggested = getFeatureDTMPtr()->suggestMaxEdgeLength();
    }
    PY_CATCH;
    return PyFloat_FromDouble(lenOut(suggested));  // mm -> m
}

// ------------------------------------------------------------------
// isMajorContourLevel(z) -> bool
//   高程 z（**m**）是不是计曲线级？主/次是显示层概念（库不提供，笔记 §11.1）。
// ------------------------------------------------------------------
PyObject* FeatureDTMPy::isMajorContourLevel(PyObject* args, PyObject* kwd)
{
    double z = 0.0;
    if (!PyArg_ParseTuple(args, "d", &z)) {
        return nullptr;
    }
    bool isMajor = false;
    PY_TRY
    {
        isMajor = getFeatureDTMPtr()->isMajorContourLevel(lenIn(z));  // m -> mm
    }
    PY_CATCH;
    return Py::new_reference_to(Py::Boolean(isMajor));
}

// ------------------------------------------------------------------
// suggestContourInterval() -> float（**m**；0 = 数据不足或无高差）
//   同样只计算、不写属性。
// ------------------------------------------------------------------
PyObject* FeatureDTMPy::suggestContourInterval(PyObject* args)
{
    if (!PyArg_ParseTuple(args, "")) {
        return nullptr;
    }
    double suggested = 0.0;
    PY_TRY
    {
        suggested = getFeatureDTMPtr()->suggestContourInterval();
    }
    PY_CATCH;
    return PyFloat_FromDouble(lenOut(suggested));  // mm -> m
}

// ------------------------------------------------------------------
// buildTIN([points[, breaklines]]) -> bool
//   不给参数 = 用属性中保存的输入重算（等价于「重建」）。
//   points / breaklines 的坐标单位为**米(m)**（见文件头的单位约定）。
// ------------------------------------------------------------------
PyObject* FeatureDTMPy::buildTIN(PyObject* args, PyObject* kwd)
{
    PyObject* pointsPy = nullptr;
    PyObject* breaklinesPy = nullptr;

    if (!PyArg_ParseTuple(args, "|OO", &pointsPy, &breaklinesPy)) {
        return nullptr;
    }

    FeatureDTM* feat = getFeatureDTMPtr();

    PY_TRY
    {
        if (pointsPy && pointsPy != Py_None) {
            std::vector<Base::Vector3d> pts;
            if (!pyToPointList(pointsPy, pts)) {
                return nullptr;  // 参数非法，异常已由转换函数设置
            }
            feat->Points.setValues(pts);
        }

        if (breaklinesPy && breaklinesPy != Py_None) {
            std::vector<std::vector<Base::Vector3d>> lines;
            if (!pyToPolylineList(breaklinesPy, lines)) {
                return nullptr;
            }
            std::vector<Base::Vector3d> flat;
            std::vector<long> lens;
            lens.reserve(lines.size());
            for (const auto& line : lines) {
                flat.insert(flat.end(), line.begin(), line.end());
                lens.push_back(static_cast<long>(line.size()));
            }
            feat->BreaklinePoints.setValues(flat);
            feat->Breaklines.setValues(lens);
        }

        const bool ok = feat->rebuildTINFromProperties();
        return Py::new_reference_to(Py::Boolean(ok));
    }
    PY_CATCH;
}

namespace
{

/// 保证有可用的 TIN 缓存。TIN 缓存只在内存里、不落盘，所以**重新打开文档后必然
/// 为空**：这里按属性里存档的输入（Points / BreaklinePoints+Breaklines）自动重建
/// 一次 —— 与 GUI 命令走同一个入口 FeatureDTM::ensureTinCache()，于是脚本也不必
/// 先手工 buildTIN()。失败时已设置好 Python 异常。
bool ensureTinAvailable(FeatureDTM* feat, const char* who)
{
    if (feat->hasTinCache() || feat->ensureTinCache()) {
        return true;
    }
    PyErr_Format(PyExc_RuntimeError,
                 "%s needs a built TIN and it cannot be rebuilt from the stored input "
                 "(Points/Breaklines are empty): call buildTIN()/loadXYZ() first",
                 who);
    return false;
}

}  // namespace

// ------------------------------------------------------------------
// drape(x, y) -> (z, drapeFlag)          x/y 单位 m，返回 z 单位 m
// ------------------------------------------------------------------
PyObject* FeatureDTMPy::drape(PyObject* args, PyObject* kwd)
{
    double x = 0.0;
    double y = 0.0;
    if (!PyArg_ParseTuple(args, "dd", &x, &y)) {
        return nullptr;
    }

    FeatureDTM* feat = getFeatureDTMPtr();
    if (!ensureTinAvailable(feat, "drape()")) {
        return nullptr;
    }

    double z = 0.0;
    long drapeFlag = -1;
    if (!feat->drape(lenIn(x), lenIn(y), z, drapeFlag)) {  // m -> mm
        PyErr_SetString(PyExc_RuntimeError, "drape() failed on the built TIN");
        return nullptr;
    }
    return Py_BuildValue("(dl)", lenOut(z), drapeFlag);  // mm -> m
}

// ------------------------------------------------------------------
// queryPoint(x, y) -> dict               x/y 单位 m，Z / TriangleHeight 单位 m
//   角度（Slope/SlopePercent/Aspect）与标志位不换算。
// ------------------------------------------------------------------
PyObject* FeatureDTMPy::queryPoint(PyObject* args, PyObject* kwd)
{
    double x = 0.0;
    double y = 0.0;
    if (!PyArg_ParseTuple(args, "dd", &x, &y)) {
        return nullptr;
    }

    FeatureDTM* feat = getFeatureDTMPtr();
    if (!ensureTinAvailable(feat, "queryPoint()")) {
        return nullptr;
    }

    double z = 0.0;
    double slopeDeg = 0.0;
    double slopePct = 0.0;
    double aspect = 0.0;
    double height = 0.0;
    long drapeFlag = -1;
    if (!feat->queryPoint(lenIn(x),  // m -> mm
                          lenIn(y),
                          z,
                          drapeFlag,
                          slopeDeg,
                          slopePct,
                          aspect,
                          height)) {
        PyErr_SetString(PyExc_RuntimeError, "queryPoint() failed on the built TIN");
        return nullptr;
    }

    PyObject* dict = PyDict_New();
    if (!dict) {
        return nullptr;
    }
    dictSetDouble(dict, "Z", lenOut(z));  // mm -> m
    dictSetLong(dict, "DrapeFlag", drapeFlag);
    dictSetDouble(dict, "Slope", slopeDeg);
    dictSetDouble(dict, "SlopePercent", slopePct);
    dictSetDouble(dict, "Aspect", aspect);
    dictSetDouble(dict, "TriangleHeight", lenOut(height));  // mm -> m
    return dict;
}

// ------------------------------------------------------------------
// 折线列表 -> Python（list[list[(x, y, z)]]，坐标由 mm 换算为 **m**）
// ------------------------------------------------------------------
namespace
{
PyObject* polylinesToPy(const std::vector<std::vector<Base::Vector3d>>& lines)
{
    PyObject* outer = PyList_New(static_cast<Py_ssize_t>(lines.size()));
    if (!outer) {
        return nullptr;
    }
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const std::vector<Base::Vector3d>& line = lines[i];
        PyObject* inner = PyList_New(static_cast<Py_ssize_t>(line.size()));
        if (!inner) {
            Py_DECREF(outer);
            return nullptr;
        }
        for (std::size_t j = 0; j < line.size(); ++j) {
            const Base::Vector3d p = ptOut(line[j]);  // mm -> m
            PyObject* item = Py_BuildValue("(ddd)", p.x, p.y, p.z);
            if (!item) {
                Py_DECREF(inner);
                Py_DECREF(outer);
                return nullptr;
            }
            PyList_SET_ITEM(inner, static_cast<Py_ssize_t>(j), item);  // 接管引用
        }
        PyList_SET_ITEM(outer, static_cast<Py_ssize_t>(i), inner);
    }
    return outer;
}
}  // namespace

// ------------------------------------------------------------------
// clipToPolygon(polygon[, keepInside]) -> bool        polygon 坐标单位 m
//  对象层：bcdtmClip_cloneAndClipToPolygonDtmObject（裁剪在副本上，源 TIN 不变）
// ------------------------------------------------------------------
PyObject* FeatureDTMPy::clipToPolygon(PyObject* args, PyObject* kwd)
{
    PyObject* polyPy = nullptr;
    PyObject* keepInsidePy = nullptr;
    if (!PyArg_ParseTuple(args, "O|O", &polyPy, &keepInsidePy)) {
        return nullptr;
    }
    bool keepInside = true;
    if (keepInsidePy && keepInsidePy != Py_None) {
        const int truth = PyObject_IsTrue(keepInsidePy);
        if (truth < 0) {
            return nullptr;
        }
        keepInside = (truth != 0);
    }
    std::vector<Base::Vector3d> poly;
    if (!pyToPointList(polyPy, poly)) {
        return nullptr;
    }
    bool ok = false;
    PY_TRY
    {
        ok = getFeatureDTMPtr()->clipToPolygon(poly, keepInside);
    }
    PY_CATCH;
    return Py::new_reference_to(Py::Boolean(ok));
}

// ------------------------------------------------------------------
// cutHole(polygon) -> bool                            polygon 坐标单位 m
// ------------------------------------------------------------------
PyObject* FeatureDTMPy::cutHole(PyObject* args, PyObject* kwd)
{
    PyObject* polyPy = nullptr;
    if (!PyArg_ParseTuple(args, "O", &polyPy)) {
        return nullptr;
    }
    std::vector<Base::Vector3d> poly;
    if (!pyToPointList(polyPy, poly)) {
        return nullptr;
    }
    bool ok = false;
    PY_TRY
    {
        ok = getFeatureDTMPtr()->cutHole(poly);
    }
    PY_CATCH;
    return Py::new_reference_to(Py::Boolean(ok));
}

// ------------------------------------------------------------------
// 挖填方分层区间：Python [[low, high], ...] <-> std::vector<VolumeBand>
//   入参 low/high 单位为 **m**（内部换算为 mm）；出参 Low/High 为 m，
//   Cut/Fill 由 mm^3 换算为 **m^3**。
// ------------------------------------------------------------------
bool pyToVolumeBands(PyObject* obj, std::vector<FeatureDTM::VolumeBand>& bands)
{
    bands.clear();
    if (!obj || obj == Py_None) {
        return true;
    }
    PyObject* seq = PySequence_Fast(obj, "bands must be a sequence of [low, high] pairs");
    if (!seq) {
        return false;
    }
    const Py_ssize_t n = PySequence_Fast_GET_SIZE(seq);
    bands.reserve(static_cast<std::size_t>(n));
    for (Py_ssize_t i = 0; i < n; ++i) {
        PyObject* pair = PySequence_Fast(PySequence_Fast_GET_ITEM(seq, i),
                                         "each band must be [low, high]");
        if (!pair) {
            Py_DECREF(seq);
            return false;
        }
        if (PySequence_Fast_GET_SIZE(pair) < 2) {
            Py_DECREF(pair);
            Py_DECREF(seq);
            PyErr_SetString(PyExc_ValueError, "each band must be [low, high]");
            return false;
        }
        const double lo = PyFloat_AsDouble(PySequence_Fast_GET_ITEM(pair, 0));
        const double hi = PyFloat_AsDouble(PySequence_Fast_GET_ITEM(pair, 1));
        Py_DECREF(pair);
        if (PyErr_Occurred()) {
            Py_DECREF(seq);
            return false;
        }
        FeatureDTM::VolumeBand band;
        band.low = lenIn(lo);  // m -> mm
        band.high = lenIn(hi);
        bands.push_back(band);
    }
    Py_DECREF(seq);
    return true;
}

PyObject* volumeBandsToPy(const std::vector<FeatureDTM::VolumeBand>& bands)
{
    PyObject* list = PyList_New(static_cast<Py_ssize_t>(bands.size()));
    if (!list) {
        return nullptr;
    }
    for (std::size_t i = 0; i < bands.size(); ++i) {
        PyObject* item = PyDict_New();
        if (!item) {
            Py_DECREF(list);
            return nullptr;
        }
        dictSetDouble(item, "Low", lenOut(bands[i].low));    // mm -> m
        dictSetDouble(item, "High", lenOut(bands[i].high));  // mm -> m
        dictSetDouble(item, "Cut", volOut(bands[i].cut));    // mm^3 -> m^3
        dictSetDouble(item, "Fill", volOut(bands[i].fill));  // mm^3 -> m^3
        PyList_SET_ITEM(list, static_cast<Py_ssize_t>(i), item);  // 接管引用
    }
    return list;
}

// ------------------------------------------------------------------
// volumeToPlane(elevation[, polygon[, bands]]) -> dict
//   {Ok, Elevation, Cut, Fill, Balance, Area, Bands}
//   elevation / polygon / bands[low,high] 单位 m；返回 Elevation 为 m、
//   Cut/Fill/Balance 为 m^3、Area 为 m^2。
//   polygon 限定范围（基坑按红线算量）；bands = [[low, high], ...] 分层统计
// ------------------------------------------------------------------
PyObject* FeatureDTMPy::volumeToPlane(PyObject* args, PyObject* kwd)
{
    double elevation = 0.0;  // m（Python 接口单位）
    PyObject* polyPy = nullptr;
    PyObject* bandsPy = nullptr;
    if (!PyArg_ParseTuple(args, "d|OO", &elevation, &polyPy, &bandsPy)) {
        return nullptr;
    }
    std::vector<Base::Vector3d> poly;
    if (polyPy && polyPy != Py_None && !pyToPointList(polyPy, poly)) {
        return nullptr;
    }
    std::vector<FeatureDTM::VolumeBand> bands;
    if (!pyToVolumeBands(bandsPy, bands)) {
        return nullptr;
    }
    double cut = 0.0;
    double fill = 0.0;
    double balance = 0.0;
    double area = 0.0;
    bool ok = false;
    PY_TRY
    {
        ok = getFeatureDTMPtr()->volumeToPlane(lenIn(elevation),  // m -> mm
                                               cut,
                                               fill,
                                               balance,
                                               area,
                                               poly,
                                               &bands);
    }
    PY_CATCH;
    PyObject* dict = PyDict_New();
    if (!dict) {
        return nullptr;
    }
    dictSetBool(dict, "Ok", ok);
    dictSetDouble(dict, "Elevation", lenOut(elevation));  // 原值回显（m）
    dictSetDouble(dict, "Cut", volOut(cut));              // mm^3 -> m^3
    dictSetDouble(dict, "Fill", volOut(fill));            // mm^3 -> m^3
    dictSetDouble(dict, "Balance", volOut(balance));      // mm^3 -> m^3
    dictSetDouble(dict, "Area", areaOut(area));           // mm^2 -> m^2
    PyObject* bandsOut = volumeBandsToPy(bands);
    if (bandsOut) {
        PyDict_SetItemString(dict, "Bands", bandsOut);
        Py_DECREF(bandsOut);
    }
    return dict;
}

// ------------------------------------------------------------------
// pondAt(x, y[, falseLowDepth]) -> dict
//   {Ok, Determined, Elevation, Depth, Area, Volume}
//   x/y/falseLowDepth 单位 m；返回 Elevation/Depth 为 m、Area 为 m^2、
//   Volume 为 m^3。
//   基坑/路基雨后积水：水面高程、最大水深、积水面积、积水量
// ------------------------------------------------------------------
PyObject* FeatureDTMPy::pondAt(PyObject* args, PyObject* kwd)
{
    double x = 0.0;
    double y = 0.0;
    double falseLowDepth = 0.0;
    if (!PyArg_ParseTuple(args, "dd|d", &x, &y, &falseLowDepth)) {
        return nullptr;
    }
    long determined = 0;
    double elevation = 0.0;
    double depth = 0.0;
    double area = 0.0;
    double volume = 0.0;
    bool ok = false;
    PY_TRY
    {
        ok = getFeatureDTMPtr()->pondAt(lenIn(x),             // m -> mm
                                        lenIn(y),             // m -> mm
                                        lenIn(falseLowDepth), // m -> mm
                                        determined,
                                        elevation,
                                        depth,
                                        area,
                                        volume);
    }
    PY_CATCH;
    PyObject* dict = PyDict_New();
    if (!dict) {
        return nullptr;
    }
    dictSetBool(dict, "Ok", ok);
    dictSetBool(dict, "Determined", determined != 0);
    dictSetDouble(dict, "Elevation", lenOut(elevation));  // mm -> m
    dictSetDouble(dict, "Depth", lenOut(depth));          // mm -> m
    dictSetDouble(dict, "Area", areaOut(area));           // mm^2 -> m^2
    dictSetDouble(dict, "Volume", volOut(volume));        // mm^3 -> m^3
    return dict;
}

// ------------------------------------------------------------------
// triangleAttributes() -> int（逐三角形坡度/坡率/坡向 + 质心）
//   本方法不返回坐标：结果写进只读**属性** TriangleCentroids（FreeCAD 属性，
//   仍为 mm）/ TriangleSlopes / TriangleSlopePercents / TriangleAspects。
// ------------------------------------------------------------------
PyObject* FeatureDTMPy::triangleAttributes(PyObject* args)
{
    if (!PyArg_ParseTuple(args, "")) {
        return nullptr;
    }
    long num = -1;
    PY_TRY
    {
        num = getFeatureDTMPtr()->triangleAttributes();
    }
    PY_CATCH;
    return Py::new_reference_to(Py::Long(num));
}

// ------------------------------------------------------------------
// slopeLinesFrom(other, majorInterval[, minorInterval]) -> int
//   other 必须是 SWDTM.FeatureDTM（只读，用来取它的 TIN 缓存）；
//   两个间隔单位为 **m**（内部换算为 mm）。
// ------------------------------------------------------------------
PyObject* FeatureDTMPy::slopeLinesFrom(PyObject* args, PyObject* kwd)
{
    PyObject* otherPy = nullptr;
    double majorInterval = 0.0;
    double minorInterval = 0.0;
    if (!PyArg_ParseTuple(args, "Od|d", &otherPy, &majorInterval, &minorInterval)) {
        return nullptr;
    }
    if (!PyObject_TypeCheck(otherPy, &FeatureDTMPy::Type)) {
        PyErr_SetString(PyExc_TypeError, "slopeLinesFrom() expects a SWDTM.FeatureDTM object");
        return nullptr;
    }
    auto* other = static_cast<FeatureDTMPy*>(otherPy)->getFeatureDTMPtr();
    long num = -1;
    PY_TRY
    {
        num = getFeatureDTMPtr()->slopeLinesFrom(other,
                                                 lenIn(majorInterval),  // m -> mm
                                                 lenIn(minorInterval));  // m -> mm
    }
    PY_CATCH;
    return Py::new_reference_to(Py::Long(num));
}

// ------------------------------------------------------------------
// slopeAreas([polygon]) -> dict {Ok, FlatArea, SlopeArea, Ratio, NumPolygons, Polygons}
//   polygon 坐标单位 m；返回 FlatArea/SlopeArea 为 m^2（Ratio 无量纲）。
// ------------------------------------------------------------------
PyObject* FeatureDTMPy::slopeAreas(PyObject* args, PyObject* kwd)
{
    PyObject* polyPy = nullptr;
    if (!PyArg_ParseTuple(args, "|O", &polyPy)) {
        return nullptr;
    }
    std::vector<Base::Vector3d> poly;
    if (polyPy && polyPy != Py_None && !pyToPointList(polyPy, poly)) {
        return nullptr;
    }
    double flatArea = 0.0;
    double slopeArea = 0.0;
    bool ok = false;
    PY_TRY
    {
        ok = getFeatureDTMPtr()->slopeAreas(poly, flatArea, slopeArea);
    }
    PY_CATCH;

    PyObject* dict = PyDict_New();
    if (!dict) {
        return nullptr;
    }
    dictSetBool(dict, "Ok", ok);
    dictSetDouble(dict, "FlatArea", areaOut(flatArea));    // mm^2 -> m^2
    dictSetDouble(dict, "SlopeArea", areaOut(slopeArea));  // mm^2 -> m^2
    dictSetDouble(dict, "Ratio", flatArea > 0.0 ? slopeArea / flatArea : 0.0);
    return dict;
}

// ------------------------------------------------------------------
// toMeshObject([name]) -> Mesh::Feature
//   把当前 TIN 转成曲面网格对象。
//   ⚠️ 不参与 m<->mm 换算：本方法产出的是**文档对象**，其几何必须与文档里的
//   TIN/边界保持同一单位（FreeCAD 内部 mm），否则网格会比地形小 1000 倍。
//   Mesh 只在**运行期** import（不产生编译期链接），因此 App 目标依旧不依赖
//   Mesh 模块 —— 满足 doc/DTM_OPS_API_PLAN.md §1.2 / 约束 C5。
// ------------------------------------------------------------------
PyObject* FeatureDTMPy::toMeshObject(PyObject* args, PyObject* kwd)
{
    char* name = nullptr;
    if (!PyArg_ParseTuple(args, "|s", &name)) {
        return nullptr;
    }

    auto* dtm = getFeatureDTMPtr();
    const auto& pts = dtm->TINPoints.getValues();
    const auto& tris = dtm->Triangles.getValues();
    if (tris.size() < 3 || tris.size() % 3 != 0) {
        PyErr_SetString(PyExc_ValueError, "toMeshObject(): no triangles, call buildTIN() first");
        return nullptr;
    }

    // 1) facets = [(v1, v2, v3), ...]（孔洞区域在提取 Triangles 时已被剔除）
    Py::List facets;
    for (std::size_t i = 0; i + 2 < tris.size(); i += 3) {
        const long idx[3] = {tris[i], tris[i + 1], tris[i + 2]};
        Py::Tuple tri(3);
        for (int k = 0; k < 3; ++k) {
            if (idx[k] < 0 || static_cast<std::size_t>(idx[k]) >= pts.size()) {
                PyErr_SetString(PyExc_ValueError, "toMeshObject(): triangle index out of range");
                return nullptr;
            }
            // ⚠️ 这里**不做** mm -> m 换算：本方法创建的是文档中的
            // Mesh::Feature 对象，必须与文档里的 TIN / 边界保持同一单位
            // （FreeCAD 内部 mm），否则网格会比地形小 1000 倍。
            tri.setItem(k, Py::Vector(pts[static_cast<std::size_t>(idx[k])]));
        }
        facets.append(tri);
    }

    // 2) 运行期构造 Mesh.Mesh(object) 并写入全部三角形
    PyObject* meshMod = PyImport_ImportModule("Mesh");
    if (!meshMod) {
        return nullptr;  // ImportError 已设置
    }
    PyObject* meshType = PyObject_GetAttrString(meshMod, "Mesh");
    Py_DECREF(meshMod);
    if (!meshType) {
        return nullptr;
    }
    PyObject* mesh = PyObject_CallFunctionObjArgs(meshType, nullptr);
    Py_DECREF(meshType);
    if (!mesh) {
        return nullptr;
    }
    PyObject* addRet = PyObject_CallMethod(mesh, "addFacets", "O", facets.ptr());
    if (!addRet) {
        Py_DECREF(mesh);
        return nullptr;
    }
    Py_DECREF(addRet);

    // 3) 在本对象所属文档中新建 Mesh::Feature 并赋值。
    //    优先用对象自己的 Document（脚本/FreeCADCmd 下不一定有"活动文档"）；
    //    退路才是 FreeCAD.ActiveDocument —— 注意它是**属性**而不是可调用对象。
    PyObject* doc = nullptr;
    if (App::Document* cppDoc = getFeatureDTMPtr()->getDocument()) {
        doc = cppDoc->getPyObject();  // 新引用
    }
    else {
        PyObject* appMod = PyImport_ImportModule("FreeCAD");
        PyObject* active = appMod ? PyObject_GetAttrString(appMod, "ActiveDocument") : nullptr;
        Py_XDECREF(appMod);
        if (active && active != Py_None) {
            doc = active;  // GetAttrString 返回新引用
        }
        else {
            Py_XDECREF(active);
        }
    }
    if (!doc) {
        Py_DECREF(mesh);
        PyErr_SetString(PyExc_RuntimeError,
                        "toMeshObject(): the object is not attached to any document");
        return nullptr;
    }

    PyObject* obj = PyObject_CallMethod(doc,
                                        "addObject",
                                        "ss",
                                        "Mesh::Feature",
                                        (name && *name) ? name : "DTM_Mesh");
    if (!obj) {
        Py_DECREF(doc);
        Py_DECREF(mesh);
        return nullptr;
    }
    if (PyObject_SetAttrString(obj, "Mesh", mesh) != 0) {
        Py_DECREF(mesh);
        Py_DECREF(doc);
        Py_DECREF(obj);
        return nullptr;
    }
    Py_DECREF(mesh);
    PyObject* recRet = PyObject_CallMethod(doc, "recompute", nullptr);
    Py_XDECREF(recRet);
    Py_DECREF(doc);

    Base::Console().log("FeatureDTM: toMeshObject() -> %d facets\n", (int)(tris.size() / 3));
    return obj;  // 返回新引用给 Python
}

// ------------------------------------------------------------------
// mergeTIN(other[, internalFlag]) -> bool
//   other 必须是 SWDTM.FeatureDTM；库只改第 1 个参数，故实现里先克隆本对象
// ------------------------------------------------------------------
PyObject* FeatureDTMPy::mergeTIN(PyObject* args, PyObject* kwd)
{
    PyObject* otherPy = nullptr;
    int internalFlag = 0;
    if (!PyArg_ParseTuple(args, "O|i", &otherPy, &internalFlag)) {
        return nullptr;
    }
    if (!PyObject_TypeCheck(otherPy, &FeatureDTMPy::Type)) {
        PyErr_SetString(PyExc_TypeError, "mergeTIN() expects a SWDTM.FeatureDTM object");
        return nullptr;
    }
    auto* other = static_cast<FeatureDTMPy*>(otherPy)->getFeatureDTMPtr();
    bool ok = false;
    PY_TRY
    {
        ok = getFeatureDTMPtr()->mergeTIN(other, static_cast<long>(internalFlag));
    }
    PY_CATCH;
    return Py::new_reference_to(Py::Boolean(ok));
}

// ------------------------------------------------------------------
// volumeToSurface(other) -> dict {Ok, Cut, Fill, Balance, Area}
//   other 必须是 SWDTM.FeatureDTM（取它的 C++ 孪生对象指针）；
//   polygon/bands 入参单位 m，返回 Cut/Fill/Balance 为 m^3、Area 为 m^2。
// ------------------------------------------------------------------
PyObject* FeatureDTMPy::volumeToSurface(PyObject* args, PyObject* kwd)
{
    PyObject* otherPy = nullptr;
    PyObject* polyPy = nullptr;
    PyObject* bandsPy = nullptr;
    if (!PyArg_ParseTuple(args, "O|OO", &otherPy, &polyPy, &bandsPy)) {
        return nullptr;
    }
    if (!PyObject_TypeCheck(otherPy, &FeatureDTMPy::Type)) {
        PyErr_SetString(PyExc_TypeError,
                        "volumeToSurface() expects a SWDTM.FeatureDTM object as first argument");
        return nullptr;
    }
    auto* other = static_cast<FeatureDTMPy*>(otherPy)->getFeatureDTMPtr();
    std::vector<Base::Vector3d> poly;
    if (polyPy && polyPy != Py_None && !pyToPointList(polyPy, poly)) {
        return nullptr;
    }
    std::vector<FeatureDTM::VolumeBand> bands;
    if (!pyToVolumeBands(bandsPy, bands)) {
        return nullptr;
    }
    double cut = 0.0;
    double fill = 0.0;
    double balance = 0.0;
    double area = 0.0;
    bool ok = false;
    PY_TRY
    {
        ok = getFeatureDTMPtr()->volumeToSurface(other, cut, fill, balance, area, poly, &bands);
    }
    PY_CATCH;
    PyObject* dict = PyDict_New();
    if (!dict) {
        return nullptr;
    }
    dictSetBool(dict, "Ok", ok);
    dictSetDouble(dict, "Cut", volOut(cut));          // mm^3 -> m^3
    dictSetDouble(dict, "Fill", volOut(fill));        // mm^3 -> m^3
    dictSetDouble(dict, "Balance", volOut(balance));  // mm^3 -> m^3
    dictSetDouble(dict, "Area", areaOut(area));       // mm^2 -> m^2
    PyObject* bandsOut = volumeBandsToPy(bands);
    if (bandsOut) {
        PyDict_SetItemString(dict, "Bands", bandsOut);
        Py_DECREF(bandsOut);
    }
    return dict;
}

// ------------------------------------------------------------------
// ensureTinCache() -> bool
//   重开文档后 TIN 缓存为空（缓存不落盘）：按存档输入重建一次，供脚本直接用
// ------------------------------------------------------------------
PyObject* FeatureDTMPy::ensureTinCache(PyObject* args)
{
    if (!PyArg_ParseTuple(args, "")) {
        return nullptr;
    }
    bool ok = false;
    PY_TRY
    {
        ok = getFeatureDTMPtr()->ensureTinCache();
    }
    PY_CATCH;
    return Py::new_reference_to(Py::Boolean(ok));
}

// ------------------------------------------------------------------
// sectionAlong(polyline) -> int（断面采样，结果落到 3 个只读属性）
//   polyline 坐标单位 m（输入的 Z 会被忽略，采样点向曲面贴合）。
// ------------------------------------------------------------------
PyObject* FeatureDTMPy::sectionAlong(PyObject* args, PyObject* kwd)
{
    PyObject* pointsPy = nullptr;
    if (!PyArg_ParseTuple(args, "O", &pointsPy)) {
        return nullptr;
    }
    std::vector<Base::Vector3d> pts;
    if (!pyToPointList(pointsPy, pts)) {
        return nullptr;
    }
    long num = -1;
    PY_TRY
    {
        num = getFeatureDTMPtr()->sectionAlong(pts);
    }
    PY_CATCH;
    return Py::new_reference_to(Py::Long(num));
}

// ------------------------------------------------------------------
// drapeLine(points) -> list[(x, y, z, drapeType)]
//   points 坐标单位 m；返回的 x/y/z 同样为 m。
// ------------------------------------------------------------------
PyObject* FeatureDTMPy::drapeLine(PyObject* args, PyObject* kwd)
{
    PyObject* pointsPy = nullptr;
    if (!PyArg_ParseTuple(args, "O", &pointsPy)) {
        return nullptr;
    }
    std::vector<Base::Vector3d> pts;
    if (!pyToPointList(pointsPy, pts)) {
        return nullptr;
    }
    std::vector<FeatureDTM::DrapePoint> out;
    bool ok = false;
    PY_TRY
    {
        ok = getFeatureDTMPtr()->drapeLine(pts, out);
    }
    PY_CATCH;
    if (!ok) {
        PyErr_SetString(PyExc_RuntimeError,
                        "drapeLine() failed - build a TIN first (buildTIN()/loadXYZ())");
        return nullptr;
    }
    PyObject* list = PyList_New(static_cast<Py_ssize_t>(out.size()));
    if (!list) {
        return nullptr;
    }
    for (std::size_t i = 0; i < out.size(); ++i) {
        const Base::Vector3d p = ptOut(Base::Vector3d(out[i].x, out[i].y, out[i].z));  // mm -> m
        PyObject* item = Py_BuildValue("(dddl)", p.x, p.y, p.z, out[i].type);
        if (!item) {
            Py_DECREF(list);
            return nullptr;
        }
        PyList_SET_ITEM(list, static_cast<Py_ssize_t>(i), item);
    }
    return list;
}

// ------------------------------------------------------------------
// stats() -> dict（库侧统计；全部为计数量，不涉及单位换算）
// ------------------------------------------------------------------
PyObject* FeatureDTMPy::stats(PyObject* args)
{
    if (!PyArg_ParseTuple(args, "")) {
        return nullptr;
    }
    FeatureDTM::DtmStats st;
    bool ok = false;
    PY_TRY
    {
        ok = getFeatureDTMPtr()->libStats(st);
    }
    PY_CATCH;
    PyObject* dict = PyDict_New();
    if (!dict) {
        return nullptr;
    }
    dictSetBool(dict, "Ok", ok);
    dictSetLong(dict, "State", st.state);
    dictSetLong(dict, "Points", st.numPoints);
    dictSetLong(dict, "Triangles", st.numTriangles);
    dictSetLong(dict, "Features", st.numDtmFeatures);
    dictSetLong(dict, "Breaks", st.numBreaks);
    dictSetLong(dict, "Contours", st.numContours);
    dictSetLong(dict, "Voids", st.numVoids);
    dictSetLong(dict, "Islands", st.numIslands);
    dictSetLong(dict, "Holes", st.numHoles);
    dictSetLong(dict, "MemSize", st.memSize);
    return dict;
}

// ------------------------------------------------------------------
// setHoles(holes) / addHole(hole) / clearHoles() -> bool
//   折线坐标单位 m（内部换算为 mm）。
// ------------------------------------------------------------------
PyObject* FeatureDTMPy::setHoles(PyObject* args, PyObject* kwd)
{
    PyObject* holesPy = nullptr;
    if (!PyArg_ParseTuple(args, "O", &holesPy)) {
        return nullptr;
    }
    std::vector<std::vector<Base::Vector3d>> holes;
    if (!pyToPolylineList(holesPy, holes)) {
        return nullptr;
    }
    bool ok = false;
    PY_TRY
    {
        ok = getFeatureDTMPtr()->setHoles(holes);
    }
    PY_CATCH;
    return Py::new_reference_to(Py::Boolean(ok));
}

PyObject* FeatureDTMPy::addHole(PyObject* args, PyObject* kwd)
{
    PyObject* holePy = nullptr;
    if (!PyArg_ParseTuple(args, "O", &holePy)) {
        return nullptr;
    }
    std::vector<Base::Vector3d> hole;
    if (!pyToPointList(holePy, hole)) {
        return nullptr;
    }
    bool ok = false;
    PY_TRY
    {
        FeatureDTM* feat = getFeatureDTMPtr();
        std::vector<std::vector<Base::Vector3d>> holes = feat->holesFromProperties();
        holes.push_back(std::move(hole));
        ok = feat->setHoles(holes);
    }
    PY_CATCH;
    return Py::new_reference_to(Py::Boolean(ok));
}

PyObject* FeatureDTMPy::clearHoles(PyObject* args)
{
    if (!PyArg_ParseTuple(args, "")) {
        return nullptr;
    }
    bool ok = false;
    PY_TRY
    {
        ok = getFeatureDTMPtr()->setHoles({});
    }
    PY_CATCH;
    return Py::new_reference_to(Py::Boolean(ok));
}

// ------------------------------------------------------------------
// holes() / voids() -> list[list[(x, y, z)]]
//   返回坐标单位为 m（内部 mm 换算而来）。
// ------------------------------------------------------------------
PyObject* FeatureDTMPy::holes(PyObject* args)
{
    if (!PyArg_ParseTuple(args, "")) {
        return nullptr;
    }
    return polylinesToPy(getFeatureDTMPtr()->holesFromProperties());
}

PyObject* FeatureDTMPy::voids(PyObject* args)
{
    if (!PyArg_ParseTuple(args, "")) {
        return nullptr;
    }
    return polylinesToPy(getFeatureDTMPtr()->voidBoundaries());
}

// ------------------------------------------------------------------
// info() -> dict
//   所有长度字段（MaxEdgeLength / ContourInterval / Suggested* /
//   *ContourInterval）统一返回 **米(m)**；计数与开关不换算。
// ------------------------------------------------------------------
PyObject* FeatureDTMPy::info(PyObject* args)
{
    if (!PyArg_ParseTuple(args, "")) {
        return nullptr;
    }

    FeatureDTM* feat = getFeatureDTMPtr();
    PyObject* dict = PyDict_New();
    if (!dict) {
        return nullptr;
    }

    dictSetLong(dict, "Points", static_cast<long>(feat->Points.getSize()));
    dictSetLong(dict, "TINPoints", static_cast<long>(feat->TINPoints.getSize()));
    dictSetLong(dict, "Triangles", static_cast<long>(feat->Triangles.getSize() / 3));
    dictSetLong(dict, "Edges", static_cast<long>(feat->Edges.getSize() / 2));
    dictSetLong(dict, "BreaklinePoints", static_cast<long>(feat->BreaklinePoints.getSize()));
    dictSetLong(dict, "ContourPoints", static_cast<long>(feat->ContourPoints.getSize()));
    dictSetLong(dict, "ContourLines", static_cast<long>(feat->ContourLines.getSize()));
    // Holes = 孔洞折线条数（与 ContourLines/VoidLines 同口径）；
    // HolePoints = 孔洞折线顶点总数（与 BreaklinePoints 同口径）。
    dictSetLong(dict, "Holes", static_cast<long>(feat->Holes.getSize()));
    dictSetLong(dict, "HolePoints", static_cast<long>(feat->HolePoints.getSize()));
    dictSetLong(dict, "VoidLines", static_cast<long>(feat->VoidLines.getSize()));
    dictSetLong(dict, "VoidPoints", static_cast<long>(feat->VoidPoints.getSize()));
    dictSetBool(dict, "HasTINCache", feat->hasTinCache());
    dictSetString(dict, "EdgeMethod", feat->EdgeMethod.getValueAsString());
    // 以下长度字段内部是 mm，统一换算为 m 输出
    dictSetDouble(dict, "MaxEdgeLength", lenOut(feat->MaxEdgeLength.getValue()));
    // 不是属性，而是按当前输入现算的"建议值"（见 suggestMaxEdgeLength()）：
    // 导入时若 MaxEdgeLength 仍是出厂默认会被自动采用，这里给出它以便脚本比对。
    dictSetDouble(dict, "SuggestedMaxEdgeLength", lenOut(feat->suggestMaxEdgeLength()));
    dictSetDouble(dict, "ContourInterval", lenOut(feat->ContourInterval.getValue()));
    // 同上，不是属性而是按当前输入现算的"建议值"（高差/30 → 1/2/5 档）
    dictSetDouble(dict, "SuggestedContourInterval", lenOut(feat->suggestContourInterval()));
    // 计曲线（主曲线）：主间距（内置 5 × 有效间距，0 = 现在还判定不了）与提取时实际
    // 用的间距。两者都是**现算的值、不是属性**（用户口径"不需要额外属性"），放出来是
    // 为了让脚本能自己判"这条线是不是计曲线"（库没有主/次概念，见笔记 §11.1）。
    dictSetDouble(dict, "MajorContourInterval", lenOut(feat->majorContourInterval()));
    dictSetDouble(dict, "EffectiveContourInterval", lenOut(feat->effectiveContourInterval()));
    dictSetBool(dict, "ShowTriangles", feat->ShowTriangles.getValue());
    dictSetBool(dict, "ShowEdges", feat->ShowEdges.getValue());
    dictSetBool(dict, "ShowContours", feat->ShowContours.getValue());
    dictSetBool(dict, "ShowVoids", feat->ShowVoids.getValue());
    dictSetBool(dict, "ShowContourLabels", feat->ShowContourLabels.getValue());
    dictSetBool(dict, "EnableTexture", feat->EnableTexture.getValue());
    dictSetString(dict, "TextureFile", feat->TextureFile.getValue());
    return dict;
}
