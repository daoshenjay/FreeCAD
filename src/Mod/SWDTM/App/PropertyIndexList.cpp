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

#include "PropertyIndexList.h"

#include <Python.h>

#include <cstdint>
#include <limits>
#include <vector>

#include <Base/Console.h>
#include <Base/Reader.h>
#include <Base/Stream.h>
#include <Base/Writer.h>

using namespace SWDTM;

TYPESYSTEM_SOURCE(SWDTM::PropertyIndexList, App::PropertyLists)

//**************************************************************************
// 与 App::PropertyIntegerList 对齐的接口
//**************************************************************************

PyObject* PropertyIndexList::getPyObject()
{
    PyObject* list = PyList_New(getSize());
    if (!list) {
        return nullptr;
    }
    for (int i = 0; i < getSize(); i++) {
        PyList_SetItem(list, i, PyLong_FromLong(_lValueList[i]));
    }
    return list;
}

long PropertyIndexList::getPyValue(PyObject* item) const
{
    if (PyLong_Check(item)) {
        return PyLong_AsLong(item);
    }
    std::string error = std::string("type in list must be int, not ");
    error += item->ob_type->tp_name;
    throw Base::TypeError(error);
}

App::Property* PropertyIndexList::Copy() const
{
    auto* prop = new PropertyIndexList();
    prop->_lValueList = _lValueList;
    return prop;
}

void PropertyIndexList::Paste(const App::Property& from)
{
    setValues(dynamic_cast<const PropertyIndexList&>(from)._lValueList);
}

unsigned int PropertyIndexList::getMemSize() const
{
    return static_cast<unsigned int>(_lValueList.size() * sizeof(long));
}

//**************************************************************************
// 落盘：二进制独立条目（照 App::PropertyVectorList）
//**************************************************************************

void PropertyIndexList::Save(Base::Writer& writer) const
{
    // 常规保存：Document.xml 里只写一行引用，数据交给 SaveDocFile() 以二进制写进
    // 独立条目（条目名 = 属性名，例如 "Triangles"）。这就是把 797 万个索引从
    // "320 MB XML 文本"降到"约 32 MB 二进制"的关键。
    if (!writer.isForceXML()) {
        writer.Stream() << writer.ind() << "<IntegerList file=\""
                        << writer.addFile(getName(), this) << "\"/>" << std::endl;
        return;
    }

    // 纯文本导出模式：退回内联文本（与 App::PropertyIntegerList 的写法一致，
    // 保证这种保存方式下文档依旧是完整的、可被本类 Restore 读回）。
    writer.Stream() << writer.ind() << "<IntegerList count=\"" << getSize() << "\">" << std::endl;
    writer.incInd();
    for (int i = 0; i < getSize(); i++) {
        writer.Stream() << writer.ind() << "<I v=\"" << _lValueList[i] << "\"/>" << std::endl;
    }
    writer.decInd();
    writer.Stream() << writer.ind() << "</IntegerList>" << std::endl;
}

void PropertyIndexList::Restore(Base::XMLReader& reader)
{
    // 元素名刻意与旧格式保持一致（IntegerList），这样"旧文档"与"新文档"只靠
    // file 属性区分，不会出现元素名不匹配。
    reader.readElement("IntegerList");

    if (reader.hasAttribute("file")) {
        const char* file = reader.getAttribute<const char*>("file");
        if (file && *file) {
            reader.addFile(file, this);  // 稍后回调 RestoreDocFile()
            return;
        }
    }

    // 旧格式：内联文本 <IntegerList count="N"><I v="..."/>…（老文档、或 isForceXML 保存）
    const long count = reader.getAttribute<long>("count", 0);
    std::vector<long> values;
    if (count > 0) {
        values.reserve(static_cast<std::size_t>(count));
    }
    for (long i = 0; i < count; i++) {
        reader.readElement("I");
        values.push_back(reader.getAttribute<long>("v"));
    }
    reader.readEndElement("IntegerList");
    setValues(values);
}

void PropertyIndexList::SaveDocFile(Base::Writer& writer) const
{
    // 落盘格式（都是定长小端二进制，跨平台一致）：
    //   [uint32 version][uint32 count][indices...]
    //     version = 1：索引按 int32（4 B/索引，DTM 顶点数到不了 INT32_MAX）
    //     version = 2：索引按 int64（兜底，仅当真出现超大索引）
    // 用 int32 而不是 int64 是有意的：797 万个 int64 是 64 MB（压缩后仍约 32 MB），
    // 会把文档反而撑大；int32 只要 32 MB（压缩后约 16 MB），总大小与原来的内联
    // XML 相当，但打开时不必解析 320 MB 文本（见 doc/DTM_LIBRARY_NOTES.md §15）。
    constexpr uint32_t kFmtInt32 = 1;
    constexpr uint32_t kFmtInt64 = 2;

    Base::OutputStream str(writer.Stream());
    const uint32_t count = static_cast<uint32_t>(getSize());

    bool fits32 = true;
    for (const long value : _lValueList) {
        if (value < std::numeric_limits<int32_t>::min()
            || value > std::numeric_limits<int32_t>::max()) {
            fits32 = false;
            break;
        }
    }

    const uint32_t version = fits32 ? kFmtInt32 : kFmtInt64;
    str << version << count;
    if (fits32) {
        for (const long value : _lValueList) {
            str << static_cast<int32_t>(value);
        }
    }
    else {
        for (const long value : _lValueList) {
            str << static_cast<int64_t>(value);
        }
    }
}

void PropertyIndexList::RestoreDocFile(Base::Reader& reader)
{
    constexpr uint32_t kFmtInt32 = 1;
    constexpr uint32_t kFmtInt64 = 2;

    Base::InputStream str(reader);
    uint32_t version = 0;
    uint32_t count = 0;
    str >> version >> count;

    std::vector<long> values;
    values.reserve(static_cast<std::size_t>(count));
    if (version == kFmtInt32) {
        for (uint32_t i = 0; i < count; i++) {
            int32_t raw = 0;
            str >> raw;
            values.push_back(static_cast<long>(raw));
        }
    }
    else if (version == kFmtInt64) {
        for (uint32_t i = 0; i < count; i++) {
            int64_t raw = 0;
            str >> raw;
            values.push_back(static_cast<long>(raw));
        }
    }
    else {
        Base::Console().error("SWDTM: PropertyIndexList 独立条目格式版本未知（%u），已忽略\n",
                              static_cast<unsigned>(version));
    }
    setValues(values);
}
