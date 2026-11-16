// SPDX-License-Identifier: LGPL-2.1-or-later

/***************************************************************************
 *   Copyright (c) 2026 SWDTM                                              *
 *                                                                         *
 *   This file is part of the FreeCAD CAx development system.             *
 *                                                                         *
 *   This library is free software; you can redistribute it and/or         *
 *   modify it under the terms of the GNU Library General Public           *
 *   License as published by the Free Software Foundation; either          *
 *   version 2 of the License, or (at your option) any later version.      *
 ***************************************************************************/

#ifndef SWDTM_PROPERTYINDEXLIST_H
#define SWDTM_PROPERTYINDEXLIST_H

#include <vector>

#include <App/PropertyStandard.h>
#include <Mod/SWDTM/SWDTMGlobal.h>

namespace SWDTM
{

/** 索引列表属性（三角网 / 等高线的顶点索引）。

 *  语义与 `App::PropertyIntegerList` 完全一致（0-based 顶点索引、
 *  `std::vector<long>`、Python 侧是 `list[int]`、`setValues/getValues/getSize`
 *  同名同义），**只把落盘方式换掉**（照 `App::PropertyVectorList` 的做法）：
 *
 *  ```
 *  Document.xml:  <IntegerList file="Triangles"/>      ← 只留一行引用
 *  zip 条目:      "Triangles"                          ← 真正的数据（二进制 long）
 *  ```
 *
 *  **为什么需要它**（实测，见 doc/DTM_LIBRARY_NOTES.md §15）：
 *  `App::PropertyIntegerList` 把每个索引写成 `<I v="1234567"/>`（约 40 B/索引），
 *  266 万面的三角网有 797 万个索引 ⇒ `Document.xml` 涨到约 320 MB、打开文档要 8 s。
 *  改成二进制条目后同一份几何约 32 MB。
 *
 *  **兼容性**：
 *  - **旧文档照常打开**：`Restore()` 在没有 `file` 属性时按旧的内联格式逐项读入
 *    （新格式刻意沿用同一个元素名 `IntegerList`，避免元素名不匹配）；
 *  - 独立条目是 FreeCAD 核心的机制（`PropertyVectorList` 已在用），**磁盘上仍然
 *    只有一个 `.fcstd` 文件**，只是 zip 内部多一个条目；
 *  - 唯一不保证的方向是"用更老的 SWDTM 打开新文档"：旧代码读不到条目 ⇒ 该属性为
 *    空、几何缺失（**不会崩**），重新 `buildTIN()` 即可恢复。
 */
class SWDTMExport PropertyIndexList: public App::PropertyListsT<long>
{
    TYPESYSTEM_HEADER_WITH_OVERRIDE();
    using inherited = App::PropertyListsT<long>;

public:
    PropertyIndexList() = default;
    ~PropertyIndexList() override = default;

    /// Document.xml 里只写 `<IntegerList file="..."/>`（`isForceXML` 时退回内联文本）
    void Save(Base::Writer& writer) const override;
    /// 兼容两种写法：有 `file` ⇒ 二进制独立条目；没有 ⇒ 旧的内联文本
    void Restore(Base::XMLReader& reader) override;
    /// 独立条目的内容：`[uint32 version][uint32 count][索引]`
    ///   v1 = int32（4 B/索引，默认；DTM 顶点数到不了 INT32_MAX）
    ///   v2 = int64（兜底）
    /// 用 int32 是有意的：int64 会让文档反而变大（64 MB vs 32 MB，
    /// 压缩后 32 MB vs 12 MB），int32 下新文件比旧的内联 XML **更小**。
    void SaveDocFile(Base::Writer& writer) const override;
    void RestoreDocFile(Base::Reader& reader) override;

    App::Property* Copy() const override;
    void Paste(const App::Property& from) override;
    unsigned int getMemSize() const override;

    PyObject* getPyObject() override;
    long getPyValue(PyObject* item) const;
};

}  // namespace SWDTM

#endif  // SWDTM_PROPERTYINDEXLIST_H
