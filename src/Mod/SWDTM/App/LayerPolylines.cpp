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

#include "LayerPolylines.h"

#include <App/Document.h>
#include <App/DocumentObject.h>
#include <App/PropertyLinks.h>
#include <App/PropertyStandard.h>

#include <Mod/Part/App/PropertyTopoShape.h>

#include <BRep_Tool.hxx>
#include <Geom_Curve.hxx>
#include <Geom_Line.hxx>
#include <Standard_Type.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Shape.hxx>
#include <gp_Pnt.hxx>

#include <cctype>
#include <cmath>
#include <cstring>
#include <map>
#include <utility>

using namespace SWDTM;

std::string SWDTM::objectStringProperty(App::DocumentObject* obj, const char* name)
{
    App::Property* p = obj ? obj->getPropertyByName(name) : nullptr;
    if (p && p->isDerivedFrom(App::PropertyString::getClassTypeId())) {
        return static_cast<App::PropertyString*>(p)->getValue();
    }
    return std::string();
}

namespace
{


/// 把一条 OCC 边采样为折线点列：直线段只取两端点（3D 多段线），圆弧/样条按参数均分。
void sampleEdgePoints(const TopoDS_Edge& edge, std::vector<Base::Vector3d>& pts)
{
    Standard_Real f = 0.0;
    Standard_Real l = 0.0;
    Handle(Geom_Curve) curve = BRep_Tool::Curve(edge, f, l);
    if (curve.IsNull() || !(l > f)) {
        return;
    }
    auto push = [&pts](const gp_Pnt& p) {
        pts.emplace_back(p.X(), p.Y(), p.Z());
    };
    if (curve->IsKind(STANDARD_TYPE(Geom_Line))) {
        push(curve->Value(f));
        push(curve->Value(l));
        return;
    }
    const Standard_Integer nSeg = 48;
    pts.reserve(static_cast<std::size_t>(nSeg) + 1);
    for (Standard_Integer k = 0; k <= nSeg; ++k) {
        push(curve->Value(f + (l - f) * static_cast<double>(k) / nSeg));
    }
}

/// 把离散边按端点坐标串成连续折线（还原每条 DWG 多段线/样条的顶点顺序）。
class ContourChainBuilder
{
public:
    void addSegment(const Base::Vector3d& a, const Base::Vector3d& b)
    {
        const std::size_t ia = addVertex(a);
        const std::size_t ib = addVertex(b);
        if (ia != ib) {
            m_segs.push_back({ia, ib, false});
        }
    }

    //! 输出端到端连续的折线（闭环不重复首点）。
    void collect(std::vector<std::vector<Base::Vector3d>>& outLines)
    {
        if (m_segs.empty()) {
            return;
        }
        std::vector<std::vector<std::size_t>> adj(m_pts.size());
        for (std::size_t i = 0; i < m_segs.size(); ++i) {
            adj[m_segs[i].a].push_back(i);
            adj[m_segs[i].b].push_back(i);
        }

        for (std::size_t i = 0; i < m_segs.size(); ++i) {
            if (m_segs[i].used) {
                continue;
            }
            m_segs[i].used = true;
            std::vector<std::size_t> chain;
            chain.push_back(m_segs[i].a);
            chain.push_back(m_segs[i].b);

            // 从 b 端向前延伸
            std::size_t cur = m_segs[i].b;
            std::size_t prev = m_segs[i].a;
            for (;;) {
                const std::size_t sid = pickNext(cur, prev, adj);
                if (sid == kNoIndex) {
                    break;
                }
                m_segs[sid].used = true;
                const std::size_t other = otherVertex(m_segs[sid], cur);
                if (other == chain.front()) {
                    break;  // 闭环回到起点，首点不重复
                }
                chain.push_back(other);
                prev = cur;
                cur = other;
            }

            // 从 a 端向后延伸
            cur = m_segs[i].a;
            prev = m_segs[i].b;
            std::vector<std::size_t> back;
            for (;;) {
                const std::size_t sid = pickNext(cur, prev, adj);
                if (sid == kNoIndex) {
                    break;
                }
                m_segs[sid].used = true;
                const std::size_t other = otherVertex(m_segs[sid], cur);
                if (other == chain.front()) {
                    break;
                }
                back.push_back(other);
                prev = cur;
                cur = other;
            }

            std::vector<Base::Vector3d> line;
            auto appendVertex = [this, &line](std::size_t vi) {
                if (line.empty() || line.back() != m_pts[vi]) {
                    line.push_back(m_pts[vi]);
                }
            };
            for (std::size_t k = back.size(); k-- > 0;) {
                appendVertex(back[k]);
            }
            for (std::size_t v : chain) {
                appendVertex(v);
            }
            if (line.size() >= 2) {
                outLines.emplace_back(std::move(line));
            }
        }
    }

private:
    struct Key
    {
        long long x;
        long long y;
        long long z;
        bool operator<(const Key& o) const
        {
            if (x != o.x) {
                return x < o.x;
            }
            if (y != o.y) {
                return y < o.y;
            }
            return z < o.z;
        }
    };
    struct Seg
    {
        std::size_t a;
        std::size_t b;
        bool used;
    };
    static constexpr std::size_t kNoIndex = ~std::size_t(0);
    static constexpr double kCellInv = 1.0e4;  // 端点按 1e-4 源单位网格合并

    std::map<Key, std::size_t> m_index;
    std::vector<Base::Vector3d> m_pts;
    std::vector<Seg> m_segs;

    std::size_t addVertex(const Base::Vector3d& p)
    {
        const Key k{static_cast<long long>(std::llround(p.x * kCellInv)),
                    static_cast<long long>(std::llround(p.y * kCellInv)),
                    static_cast<long long>(std::llround(p.z * kCellInv))};
        auto it = m_index.find(k);
        if (it != m_index.end()) {
            return it->second;
        }
        const std::size_t id = m_pts.size();
        m_pts.push_back(p);
        m_index.emplace(k, id);
        return id;
    }

    static std::size_t otherVertex(const Seg& s, std::size_t v)
    {
        return (s.a == v) ? s.b : s.a;
    }

    std::size_t pickNext(std::size_t at,
                         std::size_t notTo,
                         const std::vector<std::vector<std::size_t>>& adj) const
    {
        for (std::size_t sid : adj[at]) {
            if (m_segs[sid].used) {
                continue;
            }
            const std::size_t other = otherVertex(m_segs[sid], at);
            if (other == notTo) {
                continue;  // 不回退到上一个点
            }
            return sid;
        }
        return kNoIndex;
    }
};

}  // namespace

bool SWDTM::isDwgLineGroupObject(const App::DocumentObject* obj)
{
    if (!obj) {
        return false;
    }
    // Type::getName() returns a std::string_view since FreeCAD 27.
    const std::string tn(obj->getTypeId().getName());
    return tn == "SWDWG::DWGLineGroup";
}

const std::vector<App::DocumentObject*>& SWDTM::groupMembers(App::DocumentObject* obj)
{
    static const std::vector<App::DocumentObject*> kNoMembers;
    if (!obj) {
        return kNoMembers;
    }
    auto* links = dynamic_cast<App::PropertyLinkList*>(obj->getPropertyByName("Group"));
    return links ? links->getValues() : kNoMembers;
}

namespace
{

/// 把一个线对象的原始几何（DWGSourceShape）串成折线追加到 outLines；
/// 返回 true 表示确实读到了几何。
bool appendObjectPolylines(App::DocumentObject* o,
                           std::vector<std::vector<Base::Vector3d>>& outLines)
{
    App::Property* ps = o->getPropertyByName("DWGSourceShape");
    if (!ps || !ps->isDerivedFrom(Part::PropertyPartShape::getClassTypeId())) {
        return false;
    }
    const TopoDS_Shape& shape = static_cast<Part::PropertyPartShape*>(ps)->getValue();
    if (shape.IsNull()) {
        return false;
    }

    ContourChainBuilder chain;
    TopExp_Explorer exp(shape, TopAbs_EDGE);
    for (; exp.More(); exp.Next()) {
        const TopoDS_Edge& edge = TopoDS::Edge(exp.Current());
        std::vector<Base::Vector3d> pts;
        sampleEdgePoints(edge, pts);
        for (std::size_t i = 1; i < pts.size(); ++i) {
            chain.addSegment(pts[i - 1], pts[i]);
        }
    }
    chain.collect(outLines);
    return true;
}

/// 沿 Group 成员递归下钻，收集所有线对象的几何。
void collectRecursive(App::DocumentObject* o,
                      std::vector<std::vector<Base::Vector3d>>& raw,
                      int& lineGroups,
                      int& groupsWithShape)
{
    if (!o) {
        return;
    }
    if (SWDTM::isDwgLineGroupObject(o)) {
        ++lineGroups;
        if (appendObjectPolylines(o, raw)) {
            ++groupsWithShape;
        }
        return;
    }
    for (App::DocumentObject* child : SWDTM::groupMembers(o)) {
        collectRecursive(child, raw, lineGroups, groupsWithShape);
    }
}

/// 坐标换算到内部 mm，并丢弃串链后仍不足 2 点的残段。
void scaleToMm(std::vector<std::vector<Base::Vector3d>>& lines, double mmPerUnit)
{
    std::vector<std::vector<Base::Vector3d>> scaled;
    scaled.reserve(lines.size());
    for (std::vector<Base::Vector3d>& line : lines) {
        for (Base::Vector3d& v : line) {
            v.x *= mmPerUnit;
            v.y *= mmPerUnit;
            v.z *= mmPerUnit;
        }
        if (line.size() >= 2) {
            scaled.emplace_back(std::move(line));
        }
    }
    lines.swap(scaled);
}

}  // namespace

int SWDTM::collectContainerPolylines(App::DocumentObject* container,
                                     double mmPerUnit,
                                     std::vector<std::vector<Base::Vector3d>>& outLines,
                                     int& lineGroups,
                                     int& groupsWithShape)
{
    outLines.clear();
    lineGroups = 0;
    groupsWithShape = 0;
    if (!container) {
        return 0;
    }

    collectRecursive(container, outLines, lineGroups, groupsWithShape);
    scaleToMm(outLines, mmPerUnit);
    return static_cast<int>(outLines.size());
}

int SWDTM::collectLayerPolylines(App::Document* doc,
                                 const std::string& layer,
                                 double mmPerUnit,
                                 std::vector<std::vector<Base::Vector3d>>& outLines,
                                 int& layerGroups,
                                 int& groupsWithShape)
{
    layerGroups = 0;
    groupsWithShape = 0;
    outLines.clear();
    if (!doc) {
        return 0;
    }

    for (App::DocumentObject* o : doc->getObjects()) {
        if (!isDwgLineGroupObject(o)) {
            continue;
        }
        std::string l = objectStringProperty(o, "Layer");
        if (l.empty()) {
            l = "(no layer)";
        }
        if (l != layer) {
            continue;
        }
        ++layerGroups;
        if (appendObjectPolylines(o, outLines)) {
            ++groupsWithShape;
        }
    }

    scaleToMm(outLines, mmPerUnit);
    return static_cast<int>(outLines.size());
}
