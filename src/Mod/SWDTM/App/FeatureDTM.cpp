// SPDX-License-Identifier: LGPL-2.1-or-later

/***************************************************************************
 *   Copyright (c) YEAR YOUR NAME <Your e-mail address>                    *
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

// 与 DTM 算法静态库链接所需的宏设置（必须与库编译时保持一致）。
// DTMSTATICLIB：dtmevars.h 等头文件中的全局变量走 extern 声明分支。
// BCIVILDTM_EXPORTS 由 CMake 在 SWDTM 目标上定义，但本文件包含 DTM
// 头文件前需先撤销，避免生成 __declspec(dllimport)。
// 先包含预编译头（定义 SWDTMAppExport 导出宏）
#include "PreCompiled.h"

// 与 DTM 算法静态库链接所需的宏设置（必须与库编译时保持一致）。
#define DTMSTATICLIB
#ifdef BCIVILDTM_EXPORTS
#undef BCIVILDTM_EXPORTS
#endif
#include <bcDTMBaseDef.h>
// dtm2dfns.h 提供 DTM 算法库全部函数的权威声明（extern "C"）。
#include <dtm2dfns.h>

#include <QObject>
#include <QTimer>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <Base/Console.h>
#include <Base/FileInfo.h>
#include <Base/Stream.h>
#include <App/Document.h>
#include "FeatureDTM.h"
// Python 包装类（由 src/Tools/bindings/generate.py 从 FeatureDTM.pyi 生成到
// 构建目录），提供 buildTIN()/loadXYZ()/drape() 等脚本接口。
#include "FeatureDTMPy.h"

using namespace SWDTM;

namespace
{

// 一次 buildTIN 会成批写入 TINPoints/Triangles/Edges/等高线等十几组
// 大属性。成批期间置 isBulkWriting=true，ViewProviderDTM::updateData 会跳过每
// 组 setValues 引发的全量场景重建；本守卫析构时恢复标志并 touch Points 触发一次
// 最终属性变更，让显示只重建一次（大模型下可省掉几十次全量 rebuild）。
struct BulkWriteGuard
{
    FeatureDTM* feat;
    explicit BulkWriteGuard(FeatureDTM* f) : feat(f)
    {
        if (feat) {
            feat->setBulkWriting(true);
        }
    }
    ~BulkWriteGuard()
    {
        if (!feat) {
            return;
        }
        feat->setBulkWriting(false);
        // 属性已在成批期间全部就绪：touch 触发一次变更，ViewProvider 借此重建显示
        feat->Points.touch();
    }
    BulkWriteGuard(const BulkWriteGuard&) = delete;
    BulkWriteGuard& operator=(const BulkWriteGuard&) = delete;
};

// 等高线收集器：回调填充折线数据
struct ContourCollector
{
    std::vector<Base::Vector3d> points;  // 各折线顶点拼接
    std::vector<long> lineSizes;         // 每折线顶点数
};

// 等高线加载回调：bcdtmLoad_contoursFromDtmObject 对每条等高线调用一次。
// 参考 imgui_tin_viewer.cpp onLoadFeature()：库会在折线末尾追加一个"方向点"
// （last.Y == 0 且 last.X ∈ {0,1}），需要丢弃。
int onLoadContourFeature(long dtmFeatureType,
                         DTM_USER_TAG /*userTag*/,
                         DTM_GUID /*userGuid*/,
                         P3D* featurePtsP,
                         long numFeaturePts,
                         void* userP)
{
    if (dtmFeatureType != DTMF_CONTOURS || !featurePtsP || numFeaturePts < 3) {
        return DTM_SUCCESS;
    }
    long n = numFeaturePts;
    const P3D& last = featurePtsP[n - 1];
    if (last.Y == 0.0 && (last.X == 0.0 || last.X == 1.0)) {
        --n;  // 丢弃方向点
    }
    if (n < 2) {
        return DTM_SUCCESS;
    }
    auto* col = static_cast<ContourCollector*>(userP);
    col->lineSizes.push_back(n);
    for (long i = 0; i < n; i++) {
        col->points.emplace_back(featurePtsP[i].X, featurePtsP[i].Y, featurePtsP[i].Z);
    }
    return DTM_SUCCESS;
}


// 孔洞边界收集器：回调填充折线数据（与 ContourCollector 同构）
struct VoidCollector
{
    std::vector<Base::Vector3d> points;  // 各孔边界折线顶点拼接
    std::vector<long> lineSizes;         // 每折线顶点数
};

// 从 DTM 对象提取孔洞边界（DTMF_VOID 特征）写入只读属性；必须在对象释放前调用。
// 走对象层 API：bcdtmList_copyAllDtmFeatureTypePointsToPointArraysDtmObject 会把
// 每个 DTMF_VOID 特征（一条闭合边界环）作为一个 DTM_POINT_ARRAY 返回，
// 顶点数与位置都由库给出（含沿孔边插入的额外顶点，比输入的孔多边形顶点更多，
// 正好用于画孔边；孔内三角形已被库剔除，但孔内原始散点仍留在顶点表里）。
void extractVoids(BC_DTM_OBJ* dtm, FeatureDTM* feat)
{
    VoidCollector col;
    DTM_POLYGON_OBJ* polys = nullptr;
    if (!dtm) {
        return;
    }
    if (bcdtmPolygon_createPolygonObject(&polys) != DTM_SUCCESS || !polys) {
        return;
    }
    // 把 DTMF_VOID 的全部特征转成多边形对象（每条闭合环一个多边形）。
    // 注意不要用 bcdtmList_copyAllDtmFeatureTypePointsToPointArraysDtmObject：
    // 该函数只 malloc 了指针数组、未分配元素结构体（bcdtmList.c:2950-2956 直接
    // 对未初始化指针写 ->pointsP），释放时会 free 野指针而崩溃。
    if (bcdtmUtility_copyTinDtmFeatureTypeToPolygonObjectDtmObject(dtm,
                                                                 polys,
                                                                 DTMF_VOID,
                                                                 DTM_NULL_USER_TAG)
        != DTM_SUCCESS) {
        Base::Console().warning(
            "FeatureDTM: copyTinDtmFeatureTypeToPolygonObjectDtmObject(VOID) failed\n");
        bcdtmPolygon_deletePolygonObject(&polys);
        return;
    }
    for (long i = 0; i < polys->numPolygons; i++) {
        P3D* ringPts = nullptr;
        long numRingPts = 0;
        if (bcdtmPolygon_copyPolygonObjectPolygonToPointArrayPolygon(polys,
                                                                    i,
                                                                    &ringPts,
                                                                    &numRingPts)
            != DTM_SUCCESS) {
            continue;
        }
        if (ringPts && numRingPts >= 3) {
            col.lineSizes.push_back(numRingPts);
            for (long j = 0; j < numRingPts; j++) {
                col.points.emplace_back(ringPts[j].X, ringPts[j].Y, ringPts[j].Z);
            }
        }
        // 该转换函数用 malloc 分配输出数组，需要 free
        if (ringPts) {
            free(ringPts);
        }
    }
    bcdtmPolygon_deletePolygonObject(&polys);
    Base::Console().log("FeatureDTM: void boundaries: %d lines, %d points\n",
                        (int)col.lineSizes.size(),
                        (int)col.points.size());
    feat->VoidPoints.setValues(col.points);
    feat->VoidLines.setValues(col.lineSizes);
}

// 三角形坡度属性收集器 + 回调：bcdtmTheme_loadTriangleAttributesDtmObject 对每个
// 有效三角形回调一次，特征类型 DTMF_THEME、固定 2 点（库源码 bcdtmTheme.c:134-141）：
//   pts[0] = 三角形质心 (X, Y, Z)
//   pts[1] = (坡度°, 坡率%, 坡向°)  —— 三个标量装在点的 X/Y/Z 里
// 库内部用 bcdtmMath_getTriangleAttributesDtmObject，与 drape()/queryPoint()
// 是同一定义，因此数值口径一致。
struct TriangleAttrCollector
{
    std::vector<Base::Vector3d> centroids;
    std::vector<double> slopeDeg;
    std::vector<double> slopePct;
    std::vector<double> aspect;
};

int onLoadTriangleAttribute(long dtmFeatureType,
                            DTM_USER_TAG /*userTag*/,
                            DTM_GUID /*userGuid*/,
                            P3D* featurePtsP,
                            long numFeaturePts,
                            void* userP)
{
    if (dtmFeatureType != DTMF_THEME || !featurePtsP || numFeaturePts < 2) {
        return DTM_SUCCESS;
    }
    auto* col = static_cast<TriangleAttrCollector*>(userP);
    col->centroids.emplace_back(featurePtsP[0].X, featurePtsP[0].Y, featurePtsP[0].Z);
    col->slopeDeg.push_back(featurePtsP[1].X);
    col->slopePct.push_back(featurePtsP[1].Y);
    col->aspect.push_back(featurePtsP[1].Z);
    return DTM_SUCCESS;
}

// 边坡线收集器 + 回调：bcdtmInterruptLoad_slopeLinesBetweenDtmObjects 每段调用一次，
// 特征类型 DTMF_SLOPE_LINE、固定 2 点（起点/终点）；userTag 0 = 主间隔、1 = 次间隔
// （库源码 bcdtmLoadFeatures.c:5117-5125）。回调里的点数组归库所有，不能 free。
struct SlopeLineCollector
{
    std::vector<Base::Vector3d> points;
    std::vector<long> segSizes;
    long numMajor = 0;
    long numMinor = 0;
};

int onLoadSlopeLine(long dtmFeatureType,
                    DTM_USER_TAG userTag,
                    DTM_GUID /*userGuid*/,
                    P3D* featurePtsP,
                    long numFeaturePts,
                    void* userP)
{
    if (dtmFeatureType != DTMF_SLOPE_LINE || !featurePtsP || numFeaturePts < 2) {
        return DTM_SUCCESS;
    }
    auto* col = static_cast<SlopeLineCollector*>(userP);
    col->segSizes.push_back(2);
    col->points.emplace_back(featurePtsP[0].X, featurePtsP[0].Y, featurePtsP[0].Z);
    col->points.emplace_back(featurePtsP[1].X, featurePtsP[1].Y, featurePtsP[1].Z);
    if (userTag == 0) {
        ++col->numMajor;
    }
    else {
        ++col->numMinor;
    }
    return DTM_SUCCESS;
}

// 自动等高线间隔：范围/30 后取 1/2/5×10^k 档（参考 imgui_tin_viewer.cpp）
double autoContourInterval(double zMin, double zMax)
{
    double span = zMax - zMin;
    if (span <= 0.0) {
        return 1.0;
    }
    double c = span / 30.0;
    double mag = std::pow(10.0, std::floor(std::log10(c)));
    double n = c / mag;
    return (n < 1.5 ? 1.0 : n < 3.5 ? 2.0 : n < 7.5 ? 5.0 : 10.0) * mag;
}

// ---- 建议 MaxEdgeLength 用的尺度估算 --------------------------------------
// 倍数取 5：内部合法三角形的边长都在局部点间距量级（≲2~3×），5× 只削掉跨断口 /
// 凸包外的"填缝"三角形，不会动地形本体。实测（用户 dtm.fcstd：含断线顶点后间距
// 6.0 m、网格边长中位 1.6 m / 99% ≤ 10.7 m ⇒ 建议 30 m）落在"能削外围、不删本体"
// 的区间里；matterhorn（82,944 点、间距 212 m ⇒ 建议 1000 m）也远高于其危险值。
constexpr double kMaxEdgeSpacingFactor = 5.0;
// 估算点间距所需的最少顶点数（与 buildTIN() 里那条告警同一门槛）
constexpr long kMinPointsForSpacing = 16;

// 计曲线（主曲线）= 每 N 条首曲线一根。5 是地形图图式惯例（1:500/1:1000 图上每 5 条
// 首曲线画一根计曲线）。**内置常量**，不是属性（用户口径"不需要添加额外属性"；
// 曾短暂加过 MajorContourInterval，已删 —— 见 doc/DEVELOPMENT.md §4.6.1）。
constexpr double kMajorContourFactor = 5.0;

// 取 2 位有效数字：属性面板里读起来整齐（30000 而不是 29873.1），便于用户记与比对。
double roundToTwoSignificant(double v)
{
    if (!(v > 0.0)) {
        return 0.0;
    }
    const double step = std::pow(10.0, std::floor(std::log10(v)) - 1.0);
    return std::round(v / step) * step;
}

// XY 包围盒 + 顶点数累加器（散点 / 断线顶点 / 挖孔顶点一起统计）。
struct XYBBoxAccumulator
{
    bool empty = true;
    long count = 0;
    double minX = 0.0;
    double maxX = 0.0;
    double minY = 0.0;
    double maxY = 0.0;
    double minZ = 0.0;  // 高差用于等高线间距建议（suggestContourInterval）
    double maxZ = 0.0;

    void add(const std::vector<Base::Vector3d>& pts)
    {
        for (const Base::Vector3d& p : pts) {
            if (empty) {
                minX = maxX = p.x;
                minY = maxY = p.y;
                minZ = maxZ = p.z;
                empty = false;
            }
            else {
                minX = std::min(minX, p.x);
                maxX = std::max(maxX, p.x);
                minY = std::min(minY, p.y);
                maxY = std::max(maxY, p.y);
                minZ = std::min(minZ, p.z);
                maxZ = std::max(maxZ, p.z);
            }
            ++count;
        }
    }

    void addList(const std::vector<Base::Vector3d>& pts)
    {
        // 跳过"属性未设置时的默认值"：App::PropertyVectorList 注册时带的默认值让它
        // 长度恒 >= 1，值正是 (0,0,0)。⛔ 实测坑：用户文档没挖孔，HolePoints 仍是
        // 1 个 (0,0,0)，照单全收会把包围盒从 8.4 × 5.7 km 撑成 2.5e8 × 2.1e8 mm，
        // 建议值从 30 m 虚高到 1000 m（等于"不生效"）。只跳过"长度为 1 且正好在
        // 原点"这一种情况；真实数据里恰好落在原点的点不会被丢（单个原点对尺度
        // 估算也无影响）。
        if (pts.size() == 1 && pts.front().x == 0.0 && pts.front().y == 0.0
            && pts.front().z == 0.0) {
            return;
        }
        add(pts);
    }

    double area() const
    {
        return empty ? 0.0 : (maxX - minX) * (maxY - minY);
    }
};

// FeatureDTM::VolumeBand <-> 库 VOLRANGETAB{Low,High,Cut,Fill}（dtmdefs.h:286）。
// 库语义（bcdtmTinVolume.c:358-365）：numRanges>0 时先把各层 Cut/Fill 清零，再逐三角形回填。
std::vector<VOLRANGETAB> toVolRanges(const std::vector<FeatureDTM::VolumeBand>* bands)
{
    std::vector<VOLRANGETAB> out;
    if (!bands || bands->empty()) {
        return out;
    }
    out.resize(bands->size());
    for (std::size_t i = 0; i < bands->size(); ++i) {
        out[i].Low = (*bands)[i].low;
        out[i].High = (*bands)[i].high;
        out[i].Cut = 0.0;
        out[i].Fill = 0.0;
    }
    return out;
}

void fromVolRanges(const std::vector<VOLRANGETAB>& ranges,
                   std::vector<FeatureDTM::VolumeBand>* bands)
{
    if (!bands) {
        return;
    }
    for (std::size_t i = 0; i < bands->size() && i < ranges.size(); ++i) {
        (*bands)[i].cut = ranges[i].Cut;
        (*bands)[i].fill = ranges[i].Fill;
    }
}

// 把折线转成库用的 P3D 数组，并按需"末点重复首点"显式闭合。
// 库的 pointInPolygon 只遍历 p[i-1]->p[i] 这些边、不补收尾边，未闭合的多边形
// 会导致判内外错误（实测 clip 结果会少近 40%），因此这里统一闭合。
std::vector<P3D> toP3DClosed(const std::vector<Base::Vector3d>& pts)
{
    std::vector<P3D> out;
    out.reserve(pts.size() + 1);
    for (const Base::Vector3d& v : pts) {
        if (out.empty() || v.x != out.back().X || v.y != out.back().Y
            || v.z != out.back().Z) {
            out.push_back({v.x, v.y, v.z});
        }
    }
    if (out.size() >= 3) {
        const P3D first = out.front();
        const P3D last = out.back();
        if (first.X != last.X || first.Y != last.Y || first.Z != last.Z) {
            out.push_back(first);  // 自动闭合
        }
    }
    return out;
}

// 从三角形索引计算 TIN 外轮廓边界边（只保留最外层闭环）。
//
// 步骤：1) 用无向边编码 + 排序统计找出"只被 1 个三角形使用"的边界边；
//       2) 把边界边按顶点相邻关系连接成若干闭合环（每条边界环的顶点在图
//          中的边界度通常为 2；退化顶点按剩余邻接继续走）；
//       3) 只输出面积（XY 投影）最大的那个环——即剩余区域的最外层轮廓。
//
// 原因：EdgeMethod 删除三角形后，删除位置会留下内部孔洞/碎块，若把所有
// 单次边都画出来会是一片杂乱短线；边线只应显示整体外轮廓一圈。
// tris/verts 为 0-based、已过滤越界索引。
void extractBoundaryEdges(const std::vector<long>& tris,
                          const std::vector<Base::Vector3d>& verts,
                          std::vector<long>& outEdges)
{
    outEdges.clear();
    const long numPts = static_cast<long>(verts.size());
    if (tris.size() < 3 || numPts <= 0) {
        return;
    }

    // 1) 只出现一次的边（每对按端点排序存储）
    const long N = numPts + 1;  // 无向边编码基数（min*N + max 保证唯一）
    std::vector<unsigned long long> keys;
    keys.reserve(tris.size());
    for (size_t i = 0; i + 2 < tris.size(); i += 3) {
        long a = tris[i], b = tris[i + 1], c = tris[i + 2];
        if (a < 0 || b < 0 || c < 0 || a >= numPts || b >= numPts || c >= numPts) {
            continue;
        }
        long x = a < b ? a : b, y = a < b ? b : a;
        keys.push_back(static_cast<unsigned long long>(x) * N + y);
        x = b < c ? b : c; y = b < c ? c : b;
        keys.push_back(static_cast<unsigned long long>(x) * N + y);
        x = c < a ? c : a; y = c < a ? a : c;
        keys.push_back(static_cast<unsigned long long>(x) * N + y);
    }
    std::sort(keys.begin(), keys.end());
    std::vector<std::pair<long, long>> singles;
    singles.reserve(keys.size());
    for (size_t i = 0; i < keys.size();) {
        size_t j = i;
        while (j < keys.size() && keys[j] == keys[i]) {
            ++j;
        }
        if (j - i == 1) {  // 只出现一次的边 = 边界边
            const unsigned long long k = keys[i];
            singles.emplace_back(static_cast<long>(k / N),
                                 static_cast<long>(k % N));
        }
        i = j;
    }
    if (singles.empty()) {
        return;
    }

    // 2) 无向邻接（每边双向各记一次），把边界边连成闭合环
    std::unordered_map<long, std::vector<long>> adj;
    adj.reserve(singles.size() * 2);
    auto consume = [&adj](long a, long b) {
        auto ia = adj.find(a);
        if (ia != adj.end()) {
            for (size_t i = 0; i < ia->second.size(); ++i) {
                if (ia->second[i] == b) {
                    ia->second[i] = ia->second.back();
                    ia->second.pop_back();
                    break;
                }
            }
            if (ia->second.empty()) {
                adj.erase(ia);
            }
        }
        auto ib = adj.find(b);
        if (ib != adj.end()) {
            for (size_t i = 0; i < ib->second.size(); ++i) {
                if (ib->second[i] == a) {
                    ib->second[i] = ib->second.back();
                    ib->second.pop_back();
                    break;
                }
            }
            if (ib->second.empty()) {
                adj.erase(ib);
            }
        }
    };
    for (const auto& pr : singles) {
        adj[pr.first].push_back(pr.second);
        adj[pr.second].push_back(pr.first);
    }

    std::vector<std::vector<long>> rings;  // 每个环按行走顺序存顶点索引
    std::vector<double> ringAreas;         // XY 投影有向面积（未取绝对值）
    const size_t stepLimit = adj.size() * 2 + 8;
    while (!adj.empty()) {
        const long start = adj.begin()->first;
        std::vector<long> ring;
        long cur = start;
        long prev = -1;
        bool closed = false;
        size_t steps = 0;
        while (steps++ <= stepLimit) {
            ring.push_back(cur);
            auto it = adj.find(cur);
            if (it == adj.end() || it->second.empty()) {
                break;  // 走到链端点（非闭合），丢弃该残余链
            }
            std::vector<long>& nb = it->second;
            long chosen = -1;
            for (long cand : nb) {
                if (cand != prev) {
                    chosen = cand;
                    break;
                }
            }
            if (chosen < 0) {
                chosen = nb.back();
            }
            consume(cur, chosen);
            if (chosen == start) {
                closed = true;
                break;
            }
            prev = cur;
            cur = chosen;
        }
        if (closed && ring.size() >= 3) {
            double a2 = 0.0;  // 鞋带公式（XY 投影）
            const size_t n = ring.size();
            for (size_t i = 0; i < n; ++i) {
                const size_t j = (i + 1) % n;
                a2 += verts[ring[i]].x * verts[ring[j]].y
                    - verts[ring[j]].x * verts[ring[i]].y;
            }
            rings.push_back(std::move(ring));
            ringAreas.push_back(a2);
        }
        else {
            Base::Console().log(
                "FeatureDTM: discard open boundary chain (%zu verts) from TIN\n",
                ring.size());
        }
    }

    if (rings.empty()) {
        return;
    }
    // 3) 只保留面积（绝对值）最大的最外层环；内部孔洞/分离碎块的边界丢弃
    size_t best = 0;
    double bestArea = std::fabs(ringAreas[0]);
    for (size_t r = 1; r < rings.size(); ++r) {
        const double ar = std::fabs(ringAreas[r]);
        if (ar > bestArea) {
            bestArea = ar;
            best = r;
        }
    }
    const std::vector<long>& ring = rings[best];
    Base::Console().log(
        "FeatureDTM: boundary rings=%zu, outer ring edges=%zu%s\n",
        rings.size(), ring.size(),
        rings.size() > 1 ? " (inner/hole boundaries dropped)" : "");
    outEdges.reserve(ring.size() * 2);
    for (size_t i = 0; i < ring.size(); ++i) {
        const size_t j = (i + 1) % ring.size();
        outEdges.push_back(ring[i]);
        outEdges.push_back(ring[j]);
    }
}


// 统计 DTM 对象点数与 Z 范围（对象层不暴露结构体字段，需自行遍历）。
// 返回点数组长度；zMin/zMax 用于等高线的"按范围加载"。
long dtmPointCountAndZRange(BC_DTM_OBJ* dtm, double& zMin, double& zMax)
{
    DTM_TIN_POINT tp;
    long n = 0;
    bool first = true;
    zMin = 0.0;
    zMax = 0.0;
    if (!dtm) {
        return 0;
    }
    while (bcdtmObject_getPointByIndexDtmObject(dtm, n, &tp) == DTM_SUCCESS) {
        if (first) {
            zMin = tp.Z;
            zMax = tp.Z;
            first = false;
        }
        else {
            zMin = std::min(zMin, tp.Z);
            zMax = std::max(zMax, tp.Z);
        }
        ++n;
    }
    return n;
}

// 从 DTM 对象提取等高线并写入属性（必须在对象释放前调用）
void extractContours(BC_DTM_OBJ* dtm, FeatureDTM* feat)
{
    ContourCollector col;
    double zMin = 0.0, zMax = 0.0;
    dtmPointCountAndZRange(dtm, zMin, zMax);
    double conInt = feat->ContourInterval.getValue();
    if (conInt <= 0.0) {
        conInt = autoContourInterval(zMin, zMax);
    }
    // 记下"实际用的间距"：ContourInterval = 0（自动）时主/次判定与 Python 侧都需要它
    // （见 effectiveContourInterval()/majorContourInterval()）。
    feat->setEffectiveContourInterval(conInt);
    // 平滑：**内置 Vertex**（库枚举 0=None / 1=Vertex / 2=Spline(带自交检测) / 3=Spline），
    // 用户 2026-09-22 口径："ContourSmooth / ContourSmoothFactor 属性去掉，默认给等高线传
    // Vertex" ⇒ 不再暴露属性、也不再读属性（Spline 的那套旋钮一并删除）。
    // smoothFactor 传 0 ⇒ 库取默认（Vertex 0.3）；smoothDensity/smoothLength 同样传 0。
    const long smoothOption = 1;  // Vertex
    const double smoothFactor = 0.0;
    // loadRange=1 表示按 conMin..conMax 范围出线（与 L1 用法一致）；若给 0 则
    // 走 loadValues/conValuesP 的"指定高程列表"分支，传空列表会一条线都不出。
    long rc = bcdtmLoad_contoursFromDtmObject(
        dtm,
        conInt,
        0.0,
        1, zMin, zMax,
        0, nullptr, 0,
        smoothOption, smoothFactor, 0, 0.0,  // smoothOption/factor/density/length
        0, 1, 0, nullptr, 0,  // useFence/fenceOption/fenceType/fencePts/numFencePts
        0, 0, 0.0,           // depressionOption / maxSlopeOption / maxSlopeValue
        (int (*)())&onLoadContourFeature,
        &col);
    if (rc != DTM_SUCCESS) {
        Base::Console().error("FeatureDTM: bcdtmLoad_contoursFromDtmObject() failed (rc=%ld)\n",
                              rc);
        return;
    }
    Base::Console().log("FeatureDTM: contours collected: %d lines, %d points\n",
                        (int)col.lineSizes.size(), (int)col.points.size());
    // 注意：setValues 会触发 updateData -> buildDisplay()（GUI 线程同步执行），
    // 若渲染层（贴图 GL 上传等）存在问题，崩溃会出现在这些 setValues 调用内部。
    Base::Console().log("FeatureDTM: setValues ContourPoints...\n");
    feat->ContourPoints.setValues(col.points);
    Base::Console().log("FeatureDTM: setValues ContourLines...\n");
    feat->ContourLines.setValues(col.lineSizes);
    // 记下最高一级的级别高程（放在 setValues **之后**：setValues 触发的 onChanged 会把
    // 这个缓存置为无效）。数据最高处那条线常常不是"主间距整数倍"，按整数倍规则整幅图
    // 最高处会一条计曲线都没有 ⇒ isMajorContourLevel() 把这一级也算作计曲线（见
    // topContourLevel()）。
    {
        double topZ = 0.0;
        for (const Base::Vector3d& p : col.points) {
            topZ = std::max(topZ, p.z);
        }
        if (topZ > 0.0 && conInt > 0.0) {
            feat->setTopContourLevel(std::round(topZ / conInt) * conInt);
        }
    }
    Base::Console().log("FeatureDTM: %d contour lines, %d contour points (interval %.1f)\n",
                        (int)col.lineSizes.size(), (int)col.points.size(), conInt);
}


}  // namespace

PROPERTY_SOURCE(SWDTM::FeatureDTM, App::GeoFeature)

FeatureDTM::FeatureDTM()
{
    ADD_PROPERTY_TYPE(Points, (Base::Vector3d()), "DTM", App::Prop_None, "Input scatter points");
    ADD_PROPERTY_TYPE(BreaklinePoints,
                      (Base::Vector3d()),
                      "DTM",
                      App::Prop_None,
                      "Input hard-breakline polyline vertices (contours), concatenated");
    ADD_PROPERTY_TYPE(Breaklines, (0), "DTM", App::Prop_None, "Vertex count per input breakline polyline");
    ADD_PROPERTY_TYPE(HolePoints,
                      (Base::Vector3d()),
                      "DTM",
                      App::Prop_None,
                      "Input void/hole polyline vertices (closed loops, concatenated)");
    ADD_PROPERTY_TYPE(Holes,
                      (0),
                      "DTM",
                      App::Prop_None,
                      "Vertex count per input hole polyline");
    // 以下为推导结果（重算产物），与输入分开放置并标记只读，避免被误当作
    // 可直接编辑的输入；它们始终由 buildTIN()/extractContours() 成组写回。
    // 说明：不能标 App::Prop_Output——本特征 execute() 不重算，undo 快照会
    // 依赖这些属性被正常记录，Output 属性不参与 undo 会造成几何无法回退。
    ADD_PROPERTY_TYPE(TINPoints, (Base::Vector3d()), "TIN Output", App::Prop_ReadOnly, "TIN vertices (0-based)");
    ADD_PROPERTY_TYPE(Triangles, (0), "TIN Output", App::Prop_ReadOnly, "Triangle indices, 3 per triangle (0-based)");
    ADD_PROPERTY_TYPE(Edges, (0), "TIN Output", App::Prop_ReadOnly, "Outermost boundary ring edge indices, 2 per edge (0-based)");
    // 出厂默认显示参数：
    //  - 只显示边界边线（不画三角面）
    //  - 显示等高线，间距 2500 mm
    //  - 不渲染贴图材质
    ADD_PROPERTY_TYPE(ShowTriangles, (false), "Display", App::Prop_None, "Show triangle faces");
    ADD_PROPERTY_TYPE(ShowEdges, (true), "Display", App::Prop_None, "Show edge lines");
    ADD_PROPERTY_TYPE(ShowContours, (true), "Display", App::Prop_None, "Show contour lines");
    ADD_PROPERTY_TYPE(ContourInterval,
                      (2500.0),
                      "Display",
                      App::Prop_None,
                      "Contour interval (length property: displayed/entered in mm, m, "
                      "... ; the Python value is always mm; 0 = auto from height range)");
    ADD_PROPERTY_TYPE(EdgeMethod,
                      (App::Enumeration("Max Edge Length")),
                      "Build",
                      App::Prop_None,
                      "External-triangle edge method (edgeOption of "
                      "bcdtmObject_createTinDtmObject): None / Sliver / Max Edge Length");
    {
        static const char* edgeMethodEnums[] = {"None", "Sliver",
                                                "Max Edge Length", nullptr};
        EdgeMethod.setEnums(edgeMethodEnums);
        EdgeMethod.setValue(2L);  // 默认 "Max Edge Length"(删除超长外部三角形)
    }
    ADD_PROPERTY_TYPE(MaxEdgeLength,
                      (100000.0),
                      "Build",
                      App::Prop_None,
                      "Max external-triangle side when EdgeMethod=Max Edge Length "
                      "(length property: displayed/entered in mm, m, ... ; the Python "
                      "value is always mm; 0 = unlimited)");
    ADD_PROPERTY_TYPE(TextureFile, (""), "Display", App::Prop_None, "Texture image file (PNG)");
    ADD_PROPERTY_TYPE(EnableTexture, (false), "Display", App::Prop_None, "Enable texture rendering");
    ADD_PROPERTY_TYPE(MaxContourPoints, (0), "Display", App::Prop_None, "Max displayed contour points (0 = unlimited)");
    // 等高线高程注记（默认关闭 ⇒ 与既有显示逐位一致）。注记是**纯显示层**：
    // Gui 侧读 ContourPoints/ContourLines，只给**计曲线**（主间距整数倍那几级，
    // 外加数据最高一级）标注，**每个计曲线级至少一处**（SoText2，屏幕对齐、
    // 固定像素字号 18 px），不产生几何数据、不落盘、不参与建网，
    // 所以关掉此开关时与加该功能前完全一样。
    ADD_PROPERTY_TYPE(ShowContourLabels,
                      (false),
                      "Display",
                      App::Prop_None,
                      "Show elevation labels on the index (main) contours: at least one "
                      "label per index level (plus the topmost level), drawn with SoText2 "
                      "at a fixed on-screen size; display only, no geometry data");
    ADD_PROPERTY_TYPE(ContourPoints, (Base::Vector3d()), "TIN Output", App::Prop_ReadOnly, "Contour polyline vertices");
    ADD_PROPERTY_TYPE(ContourLines, (0), "TIN Output", App::Prop_ReadOnly, "Vertex count per contour line");
    // 计曲线（主曲线）**不做成属性**（用户口径："不需要添加额外属性"）：
    //   * 间距 = 内置 5 × 有效等高线间距（图式惯例：每 5 条首曲线一根计曲线）；
    //   * 线宽加宽 = 显示层始终生效（ViewProviderDTM 里计曲线单独一条加粗线集）；
    //   * 高程注记 = 只标计曲线（ShowContourLabels 一个开关）。
    // 库没有主/次概念（笔记 §11.1），主/次由显示层按高程判定 —— 见
    // FeatureDTM::majorContourInterval() / isMajorContourLevel()。
    // 有效间距（主/次判定必需）经 info() 暴露，也不是属性。
    ADD_PROPERTY_TYPE(ShowVoids,
                      (false),
                      "Display",
                      App::Prop_None,
                      "Show hole/void boundary lines");
    ADD_PROPERTY_TYPE(ShowSlopeLines,
                      (false),
                      "Display",
                      App::Prop_None,
                      "Show slope lines between two surfaces (from slopeLinesFrom())");
    ADD_PROPERTY_TYPE(ShowSection,
                      (false),
                      "Display",
                      App::Prop_None,
                      "Show section sample line (from sectionAlong())");
    ADD_PROPERTY_TYPE(VoidPoints,
                      (Base::Vector3d()),
                      "TIN Output",
                      App::Prop_ReadOnly,
                      "Void/hole boundary polyline vertices");
    ADD_PROPERTY_TYPE(VoidLines,
                      (0),
                      "TIN Output",
                      App::Prop_ReadOnly,
                      "Vertex count per void boundary polyline");
    // 等高线平滑**不做成属性**：内置 Vertex（库 smoothOption=1，系数走库默认 0.3）。
    // 用户口径 2026-09-22："ContourSmooth / ContourSmoothFactor 属性去掉，默认给等高线传
    // Vertex" ⇒ 见 extractContours()。
    ADD_PROPERTY_TYPE(ShadeMode,
                      (App::Enumeration("None")),
                      "Display",
                      App::Prop_None,
                      "Per-face shading from triangle attributes: None / Slope / Aspect");
    {
        static const char* shadeModeEnums[] = {"None", "Slope", "Aspect", nullptr};
        ShadeMode.setEnums(shadeModeEnums);
        ShadeMode.setValue(0L);  // 默认 None：与既有显示完全一致
    }
    ADD_PROPERTY_TYPE(TriangleCentroids,
                      (Base::Vector3d()),
                      "TIN Output",
                      App::Prop_ReadOnly,
                      "Triangle centroids (from triangleAttributes())");
    ADD_PROPERTY_TYPE(TriangleSlopes,
                      (0.0),
                      "TIN Output",
                      App::Prop_ReadOnly,
                      "Triangle slopes in degrees (from triangleAttributes())");
    ADD_PROPERTY_TYPE(TriangleSlopePercents,
                      (0.0),
                      "TIN Output",
                      App::Prop_ReadOnly,
                      "Triangle slopes in percent (from triangleAttributes())");
    ADD_PROPERTY_TYPE(TriangleAspects,
                      (0.0),
                      "TIN Output",
                      App::Prop_ReadOnly,
                      "Triangle aspects in degrees (from triangleAttributes())");
    ADD_PROPERTY_TYPE(SlopeLinePoints,
                      (Base::Vector3d()),
                      "TIN Output",
                      App::Prop_ReadOnly,
                      "Slope-line segment vertices (from slopeLinesFrom())");
    ADD_PROPERTY_TYPE(SlopeLines,
                      (0),
                      "TIN Output",
                      App::Prop_ReadOnly,
                      "Vertex count per slope-line segment (2 each)");
    ADD_PROPERTY_TYPE(SectionPoints,
                      (Base::Vector3d()),
                      "TIN Output",
                      App::Prop_ReadOnly,
                      "Section sample points (from sectionAlong())");
    ADD_PROPERTY_TYPE(SectionLines,
                      (0),
                      "TIN Output",
                      App::Prop_ReadOnly,
                      "Vertex count per section polyline (one segment)");
    ADD_PROPERTY_TYPE(SectionTypes,
                      (0),
                      "TIN Output",
                      App::Prop_ReadOnly,
                      "Library drapeType per section sample (0=outside TIN, 4=in void, ...)");

    m_debounceTimer = new QTimer(nullptr);
    m_debounceTimer->setSingleShot(true);
    m_debounceTimer->setInterval(400);
    QObject::connect(m_debounceTimer, &QTimer::timeout, [this]() {
        this->onDebounceTimeout();
    });
}

FeatureDTM::~FeatureDTM()
{
    if (m_debounceTimer) {
        m_debounceTimer->stop();
        delete m_debounceTimer;
        m_debounceTimer = nullptr;
    }
    clearTinCache();
}

bool FeatureDTM::inRestoreOrUndo() const
{
    // 任意文档正在载入/导入恢复（全局标志，覆盖本对象可能尚未挂回文档
    // 的阶段）或 undo/redo 恢复（undoing/rollback）期间，均视为恢复期。
    if (App::Document::isAnyRestoring()) {
        return true;
    }
    App::Document* doc = getDocument();
    if (!doc) {
        return false;
    }
    return doc->isPerformingTransaction() || doc->testStatus(App::Document::Restoring);
}

void FeatureDTM::clearTinCache()
{
    if (!m_tinCache) {
        return;
    }
    Base::Console().log("FeatureDTM: releasing cached DTM object...\n");
    BC_DTM_OBJ* dtm = static_cast<BC_DTM_OBJ*>(m_tinCache);
    m_tinCache = nullptr;
    bcdtmObject_destroyDtmObject(&dtm);
}

App::DocumentObjectExecReturn* FeatureDTM::execute()
{
    // TIN 数据由 buildTIN()/loadFromDtmObject() 直接填充属性，
    // 这里不需要做几何计算。
    return App::DocumentObject::StdReturn;
}

unsigned int FeatureDTM::getMemSize() const
{
    return Points.getValues().size() * sizeof(Base::Vector3d)
        + BreaklinePoints.getValues().size() * sizeof(Base::Vector3d)
        + Breaklines.getValues().size() * sizeof(long)
        + HolePoints.getValues().size() * sizeof(Base::Vector3d)
        + Holes.getValues().size() * sizeof(long)
        + TINPoints.getValues().size() * sizeof(Base::Vector3d)
        + Triangles.getValues().size() * sizeof(long)
        + Edges.getValues().size() * sizeof(long)
        + ContourPoints.getValues().size() * sizeof(Base::Vector3d)
        + ContourLines.getValues().size() * sizeof(long)
        + VoidPoints.getValues().size() * sizeof(Base::Vector3d)
        + VoidLines.getValues().size() * sizeof(long);
}

PyObject* FeatureDTM::getPyObject()
{
    // 返回带脚本接口的 Python 包装类（FeatureDTMPy : App.GeoFeaturePy）。
    // 继承 App::GeoFeature 的包装，因此属性访问/序列化行为与基类完全一致，
    // 额外多出 buildTIN()/loadXYZ()/drape()/queryPoint()/info() 等方法。
    if (PythonObject.is(Py::_None())) {
        // ref counter is set to 1
        PythonObject = Py::Object(new FeatureDTMPy(this), true);
    }
    return Py::new_reference_to(PythonObject);
}

const char* FeatureDTM::getViewProviderName() const
{
    return "SWDTMGui::ViewProviderDTM";
}

void FeatureDTM::onChanged(const App::Property* prop)
{
    // 文档载入/undo-redo 恢复期间属性被逐一声写回：只抑制参数防抖排队与
    // 按需补算，避免恢复中途/完成后做无意义重算。显示重建的合并由
    // ViewProvider 负责（恢复期 isRestoring 跳过 + finishRestoring 收尾，
    // undo/redo 走批尾 0ms 定时器）。
    if (inRestoreOrUndo()) {
        App::GeoFeature::onChanged(prop);
        return;
    }

    if (prop == &ContourInterval) {
        // 等高线间隔只影响等高线提取，不影响三角网本身。
        // 需要等高线数据的场景才处理（与 buildTIN 内部提取条件一致）：
        // 当前显示开关打开、或已有等高线数据需要随间隔刷新。
        const bool wantContours = ShowContours.getValue() || hasContoursData();
        if (m_tinCache) {
            // 缓存 TIN 仍有效：通过防抖定时器合并连续输入（如 2/25/250/2500），
            // 停止输入后才以最终间隔重新提取等高线。
            if (wantContours) {
                startDebounce(false, true);
            }
            else {
                Base::Console().log(
                    "[SWDTM] ContourInterval change ignored (ShowContours off, no contour data)\n");
            }
            App::GeoFeature::onChanged(prop);
            return;
        }
        // 无缓存（如文档重新打开后）：TIN 已释放，无法增量重提等高线。
        // 改用保存的输入(Points 散点 + BreaklinePoints 等高线断线)重新构建
        // TIN 并重新提取等高线（Delaunay 三角化确定性不变）。
        if (wantContours && hasTinInput() && !m_bRebuildingContours) {
            startDebounce(true, false);
        }
    }
    else if (prop == &ShadeMode) {
        // 逐面着色依赖 TriangleSlopes/TriangleAspects，其长度必须与当前三角网面数一致。
        // ⚠️ 坑：这些列表属性注册时带的默认值（如 0.0）会让长度**恒 ≥ 1**，
        //    所以不能用 `getSize() == 0` 判断"没算过"——那会让本分支永不触发
        //    （实测：属性长度是 1、面数 315，ShadeMode 打开后一片不变色）。
        //    改成"长度 != 面数"，顺带能自动修复重建后三角形数变化导致的过期属性。
        const long numTri = static_cast<long>(Triangles.getSize() / 3);
        if (std::string(ShadeMode.getValueAsString()) != "None" && m_tinCache
            && TriangleSlopes.getSize() != numTri && !m_bRebuildingContours) {
            Base::Console().log(
                "FeatureDTM: ShadeMode=%s -> computing triangle attributes (%ld attrs vs "
                "%ld triangles)\n",
                ShadeMode.getValueAsString(),
                TriangleSlopes.getSize(),
                numTri);
            triangleAttributes();
        }
    }
    else if (prop == &EdgeMethod || prop == &MaxEdgeLength) {
        // 三角网构建边处理方式 / MaxEdgeLength 变化：用现有散点重新构建 TIN。
        // 属性面板连续输入时（如 MaxEdgeLength=2500 会依次产生 2/25/250/2500）
        // 通过防抖定时器合并为一次最终重建。
        if (hasTinInput() && !m_bRebuildingContours) {
            startDebounce(true, false);
        }
        else if (!hasTinInput()) {
            Base::Console().log(
                "[SWDTM] EdgeMethod/MaxEdgeLength change ignored: no TIN input "
                "(Points/Breaklines empty)\n");
        }
    }
    else if (prop == &HolePoints || prop == &Holes) {
        // 挖孔折线变化必须重新三角化（孔是数据层特征，只在建网时生效）。
        // 与 EdgeMethod 一样走防抖合并（脚本侧请直接调用 buildTIN()）。
        if (hasTinInput() && !m_bRebuildingContours) {
            startDebounce(true, false);
        }
        else if (!hasTinInput()) {
            Base::Console().log(
                "[SWDTM] Hole change ignored: no TIN input (Points/Breaklines empty)\n");
        }
    }
    else if (prop == &ContourPoints) {
        // 等高线数据换了 ⇒ "最高一级"缓存作废（下次判定时重扫一遍，见 topContourLevel()）
        invalidateTopContourLevel();
    }
    else if (prop == &ShowContours) {
        // 显示开关被打开，但等高线数据在生成时因开关关闭被跳过（按需提取）。
        // 缓存 TIN 有效时直接在原三角网上补算等高线（同步、无需整树重建）；
        // 无缓存（如重新打开文档）需整树重建补算——Delaunay 重建可能较重，
        // 排入防抖队列异步执行，避免阻塞属性面板操作。
        const bool need = ShowContours.getValue() && !hasContoursData();
        if (need && m_tinCache) {
            Base::Console().log(
                "FeatureDTM: ShowContours enabled -> extract on cached TIN\n");
            BulkWriteGuard bulkWrite(this);
            extractContours(static_cast<BC_DTM_OBJ*>(m_tinCache), this);
        }
        else if (need && hasTinInput() && !m_bRebuildingContours) {
            Base::Console().log(
                "FeatureDTM: Show flag enabled but no cached TIN -> queuing "
                "async rebuild to fill contour data...\n");
            startDebounce(true, false);
        }
    }
    App::GeoFeature::onChanged(prop);
}

bool FeatureDTM::hasTinInput() const
{
    if (Points.getValues().size() >= 3) {
        return true;
    }
    std::size_t total = 0;
    for (long n : Breaklines.getValues()) {
        total += static_cast<std::size_t>(std::max(n, 0L));
    }
    return total >= 3;
}

bool FeatureDTM::hasHolesInput() const
{
    return !Holes.getValues().empty() && !HolePoints.getValues().empty();
}

// 折线属性约定："所有折线顶点首尾相接拼接成一个大数组" + "每条折线的顶点数"。
// Breaklines / Holes / VoidLines 三者共用该约定，长度不合法时按可解析部分截断。
std::vector<std::vector<Base::Vector3d>> FeatureDTM::splitPolylines(
    const std::vector<Base::Vector3d>& flat,
    const std::vector<long>& sizes)
{
    std::vector<std::vector<Base::Vector3d>> lines;
    std::size_t offset = 0;
    for (long n : sizes) {
        if (n <= 0) {
            continue;
        }
        const std::size_t cnt = static_cast<std::size_t>(n);
        if (offset + cnt > flat.size()) {
            Base::Console().warning("FeatureDTM: polyline sizes exceed vertex array "
                                    "(%zu + %zu > %zu), truncating\n",
                                    offset,
                                    cnt,
                                    flat.size());
            break;
        }
        lines.emplace_back(flat.begin() + static_cast<std::ptrdiff_t>(offset),
                           flat.begin() + static_cast<std::ptrdiff_t>(offset + cnt));
        offset += cnt;
    }
    return lines;
}

std::vector<std::vector<Base::Vector3d>> FeatureDTM::holesFromProperties() const
{
    return splitPolylines(HolePoints.getValues(), Holes.getValues());
}

std::vector<std::vector<Base::Vector3d>> FeatureDTM::voidBoundaries() const
{
    return splitPolylines(VoidPoints.getValues(), VoidLines.getValues());
}

bool FeatureDTM::setHoles(const std::vector<std::vector<Base::Vector3d>>& holes)
{
    std::vector<Base::Vector3d> flat;
    std::vector<long> lens;
    lens.reserve(holes.size());
    for (const auto& line : holes) {
        if (line.size() < 3) {
            continue;  // 少于 3 点构不成闭合孔
        }
        flat.insert(flat.end(), line.begin(), line.end());
        lens.push_back(static_cast<long>(line.size()));
    }
    // 成批写两个属性：期间抑制显示重建，写完由 Points.touch() 收敛为一次
    BulkWriteGuard bulkWrite(this);
    HolePoints.setValues(flat);
    Holes.setValues(lens);
    Base::Console().log("FeatureDTM: setHoles -> %d hole(s), %d vertices\n",
                        (int)lens.size(),
                        (int)flat.size());
    return true;
}

// 数据"是否已提取"依据属性数组判断而不是内存标记：文档保存再打开后
// 属性仍在，切换显示开关不会误触发耗时的整树重建。
bool FeatureDTM::hasContoursData() const
{
    return ContourPoints.getSize() > 0;
}

// 保证有可用的 TIN 缓存 —— GUI 命令"打开存档文档即可用"的入口。
// 缓存不落盘（见 hasTinCache 注释），因此重开后必然为空：这里按属性里存档的
// 输入重建一次；连输入都没有（Points 与断线全空）才算失败。
bool FeatureDTM::ensureTinCache()
{
    if (m_tinCache) {
        return true;
    }
    if (!hasTinInput()) {
        Base::Console().error("FeatureDTM: ensureTinCache(): no stored TIN input "
                              "(Points/Breaklines are empty)\n");
        return false;
    }
    Base::Console().log("FeatureDTM: ensureTinCache(): rebuilding TIN from stored input...\n");
    return rebuildTINFromProperties();
}

bool FeatureDTM::rebuildTINFromProperties()
{
    const std::vector<Base::Vector3d>& pts = Points.getValues();
    // 硬断线折线与挖孔折线都由 buildTIN 从属性中解析（孔洞固定取自属性），
    // 这里只需把散点与断线折线交给 buildTIN。
    return buildTIN(pts, splitPolylines(BreaklinePoints.getValues(), Breaklines.getValues()));
}

// 旧格式迁移（一次性）：见 FeatureDTM.h 的说明。
void FeatureDTM::onDocumentRestored()
{
    App::GeoFeature::onDocumentRestored();

    // 只有 Triangles 会因类型名变化而丢失（TINPoints/BreaklinePoints 都是
    // PropertyVectorList，类型没变、照常恢复），所以只判它：
    // 空（只剩默认占位 1 个元素）说明是旧格式文档，重建一次补回几何。
    if (Triangles.getSize() > 1) {
        return;  // 新格式：几何随文档保存，无需重建
    }
    if (!hasTinInput()) {
        return;  // 连输入都没有（空对象），无事可做
    }

    Base::Console().message(
        "[SWDTM] '%s': 旧格式文档（Triangles 落盘格式已升级为二进制条目）"
        "→ 用已保存的输入重建一次几何...\n",
        getNameInDocument() ? getNameInDocument() : "");
    rebuildTINFromProperties();
}

// (x, y) -> 高程插值（脚本接口 buildTIN/drape 的后端实现）。
// 必须在 buildTIN() 之后调用：缓存 DTM 对象是内存态、不落盘，重开文档后为空。
// 统一走对象层（BC_DTM_OBJ）：drapeFlag 语义 0=在 TIN 外 / 1=在 TIN 内 /
// 2=在 void（挖孔）内 / 3=落在 TIN 的边或点上。
bool FeatureDTM::drape(double x, double y, double& z, long& drapeFlag) const
{
    z = 0.0;
    drapeFlag = -1;
    if (!m_tinCache) {
        return false;
    }
    auto* dtm = static_cast<BC_DTM_OBJ*>(m_tinCache);
    return bcdtmDrape_pointDtmObject(dtm, x, y, &z, &drapeFlag) == DTM_SUCCESS;
}

// (x, y) -> 高程 + 坡度/坡率/坡向/所在三角形高度。
// 库只会在查询点严格落在三角形内部(drapeFlag=1)时填充这些属性。
bool FeatureDTM::queryPoint(double x,
                            double y,
                            double& z,
                            long& drapeFlag,
                            double& slopeDeg,
                            double& slopePct,
                            double& aspect,
                            double& height) const
{
    z = 0.0;
    drapeFlag = -1;
    slopeDeg = 0.0;
    slopePct = 0.0;
    aspect = 0.0;
    height = 0.0;
    if (!m_tinCache) {
        return false;
    }
    auto* dtm = static_cast<BC_DTM_OBJ*>(m_tinCache);
    P3D tri[3] = {};
    return bcdtmDrape_pointReturnAttributesDtmObject(dtm,
                                                     x,
                                                     y,
                                                     &z,
                                                     &drapeFlag,
                                                     tri,
                                                     &slopeDeg,
                                                     &slopePct,
                                                     &aspect,
                                                     &height)
        == DTM_SUCCESS;
}

// 把另一个 DTM 曲面合并进本对象（对象层 bcdtmMerge_dtmObjects）。
// 关键约束（实验 F 实测，见 doc/DTM_LIBRARY_NOTES.md §14.6）：
//   * 库**就地改写第 1 个参数**（合并目标）→ 必须先克隆本对象缓存；
//   * 第 2 个参数（并入源）**不被修改** → 可复用，无需克隆；
//   * 合并前后对象计数不变、无泄漏。
bool FeatureDTM::mergeTIN(const FeatureDTM* other, long internalFlag)
{
    if (!m_tinCache || !other || !other->m_tinCache) {
        Base::Console().error("FeatureDTM: mergeTIN() needs two built TINs "
                              "(build both objects first)\n");
        return false;
    }
    auto* self = static_cast<BC_DTM_OBJ*>(m_tinCache);
    auto* src = static_cast<BC_DTM_OBJ*>(other->m_tinCache);

    long flag = internalFlag;
    if (flag != 1 && flag != 2) {
        long detected = 0;
        const long chk = bcdtmMerge_checkTinsIntersectDtmObject(self, src, &detected);
        if (chk != DTM_SUCCESS || (detected != 1 && detected != 2)) {
            Base::Console().error("FeatureDTM: bcdtmMerge_checkTinsIntersectDtmObject() failed "
                                  "(rc=%ld, detected=%ld)\n",
                                  chk,
                                  detected);
            return false;
        }
        flag = detected;
        Base::Console().log("FeatureDTM: mergeTIN auto internalFlag=%ld "
                            "(1 = other 完全在本曲面内, 2 = 部分内外)\n",
                            flag);
    }

    // 先克隆，再合并（失败也不动现有缓存）
    BC_DTM_OBJ* merged = nullptr;
    if (bcdtmObject_cloneDtmObject(self, &merged) != DTM_SUCCESS || !merged) {
        Base::Console().error("FeatureDTM: bcdtmObject_cloneDtmObject() failed\n");
        return false;
    }
    const long rc = bcdtmMerge_dtmObjects(merged, src, flag);
    if (rc != DTM_SUCCESS) {
        Base::Console().error("FeatureDTM: bcdtmMerge_dtmObjects() failed (rc=%ld)\n", rc);
        bcdtmObject_destroyDtmObject(&merged);
        return false;
    }

    BulkWriteGuard bulkWrite(this);
    clearTinCache();  // 先置空再销毁旧缓存，避免误删合并结果
    m_tinCache = merged;
    const bool ok = loadFromDtmObject(merged);
    if (ok && (ShowContours.getValue() || hasContoursData())) {
        extractContours(merged, this);
    }
    Base::Console().log("FeatureDTM: mergeTIN(internalFlag=%ld) -> %d vertices, %d triangles\n",
                        flag,
                        (int)TINPoints.getSize(),
                        (int)(Triangles.getSize() / 3));
    return ok;
}

// 逐三角形坡度/坡向提取（对象层 bcdtmTheme_loadTriangleAttributesDtmObject）。
// 库会自动跳过 void 三角形（孔洞区域），并可选围栏过滤；这里全量、不要围栏。
long FeatureDTM::triangleAttributes()
{
    if (!m_tinCache) {
        Base::Console().error("FeatureDTM: triangleAttributes() needs a built TIN "
                              "(call buildTIN() first)\n");
        return -1;
    }
    TriangleAttrCollector col;
    const long rc = bcdtmTheme_loadTriangleAttributesDtmObject(
        static_cast<BC_DTM_OBJ*>(m_tinCache),
        (int (*)())&onLoadTriangleAttribute,
        0,
        nullptr,
        0,
        &col);
    if (rc != DTM_SUCCESS) {
        Base::Console().error("FeatureDTM: bcdtmTheme_loadTriangleAttributesDtmObject() failed "
                              "(rc=%ld)\n",
                              rc);
        return -1;
    }
    BulkWriteGuard bulkWrite(this);
    TriangleCentroids.setValues(col.centroids);
    TriangleSlopes.setValues(col.slopeDeg);
    TriangleSlopePercents.setValues(col.slopePct);
    TriangleAspects.setValues(col.aspect);
    Base::Console().log("FeatureDTM: triangleAttributes() -> %d triangles\n",
                        (int)col.slopeDeg.size());
    return static_cast<long>(col.slopeDeg.size());
}

// 两曲面边坡线（对象层 bcdtmInterruptLoad_slopeLinesBetweenDtmObjects）。
// 库要求两个 DTM 都已三角化；只在两者之间出线，结果全部通过回调给出（无出参数组，
// 也无需调用方释放）。第 2 个参数（other）只读，不被修改。
long FeatureDTM::slopeLinesFrom(const FeatureDTM* other, double majorInterval, double minorInterval)
{
    if (!m_tinCache || !other || !other->m_tinCache) {
        Base::Console().error("FeatureDTM: slopeLinesFrom() needs two built TINs "
                              "(build both objects first)\n");
        return -1;
    }
    if (majorInterval <= 0.0) {
        Base::Console().error("FeatureDTM: slopeLinesFrom() needs a positive majorInterval\n");
        return -1;
    }
    SlopeLineCollector col;
    const long rc = bcdtmInterruptLoad_slopeLinesBetweenDtmObjects(
        static_cast<BC_DTM_OBJ*>(m_tinCache),
        static_cast<BC_DTM_OBJ*>(other->m_tinCache),
        (int (*)())&onLoadSlopeLine,
        majorInterval,
        minorInterval,
        &col);
    if (rc != DTM_SUCCESS) {
        Base::Console().error(
            "FeatureDTM: bcdtmInterruptLoad_slopeLinesBetweenDtmObjects() failed (rc=%ld)\n",
            rc);
        return -1;
    }
    BulkWriteGuard bulkWrite(this);
    SlopeLinePoints.setValues(col.points);
    SlopeLines.setValues(col.segSizes);
    Base::Console().log("FeatureDTM: slopeLinesFrom(major=%.3f, minor=%.3f) -> %d segments "
                        "(%ld major / %ld minor)\n",
                        majorInterval,
                        minorInterval,
                        (int)col.segSizes.size(),
                        col.numMajor,
                        col.numMinor);
    return static_cast<long>(col.segSizes.size());
}

// 投影面积 / 展开坡面面积。
// 语义：flatArea = 各有效三角形水平投影面积之和；slopeArea = 把每个三角形按坡向绕 Z、
// 按坡度绕 Y 旋转到水平后求得的面积之和（展开坡面面积），恒 >= flatArea。
//
// 实现选择（重要）：**不用对象层的 bcdtmSlope_calculateSlopeAreaDtmObject**，改为
//   ① 数据拷贝出一个 L1 TIN：bcdtmGeopak_copyDtmObjectToTinObject（纯拷贝，不重新三角化；
//      库自身的 L1 clip 包装也是这么做的，见 dtmclip1.c:133-155）；
//   ② bcdtmSlope_calculateSlopeAreaTinObject(..., loadOption = FALSE) 算两个面积；
//   ③ bcdtmObject_deleteTinObject 销毁副本。
// 原因：对象层那个版本有库自身缺陷 —— `bcdtmSlope.c:107` 把 `*numSlopePolygonsP` 初始化
// 成 0 后**再未写回**（权威源码 dtm\2d\bcdtmSlope.c 同样如此），而它内部会用 malloc
// （未初始化）分配一块"每个相交多边形一项"的出参数组：调用方既拿不到个数、也无法安全释放
// （按猜测个数释放可能释放未初始化指针而崩溃，少释放则残留；库自带的 Civil 封装
// bcDTMClass.cpp 也是按 0 释放）。而 L1 版本用 loadOption 控制是否输出多边形，
// 传 FALSE 时**根本不分配该数组**，面积公式与对象层逐行同源（dtmslope.c:333 对 bcdtmSlope.c:350），
// 并且它自己会把 hull/polyObj/temp/tin2P 全部释放（dtmslope.c:343-354）⇒ 零残留。
// 代价：每次调用多一次 TIN 数据拷贝（仅在用户主动做坡度面积分析时发生）。
bool FeatureDTM::slopeAreas(const std::vector<Base::Vector3d>& polygon,
                            double& flatArea,
                            double& slopeArea)
{
    flatArea = 0.0;
    slopeArea = 0.0;
    if (!m_tinCache) {
        Base::Console().error(
            "FeatureDTM: slopeAreas() needs a built TIN (call buildTIN() first)\n");
        return false;
    }

    DTM_TIN_OBJ* tin = nullptr;
    if (bcdtmGeopak_copyDtmObjectToTinObject(static_cast<BC_DTM_OBJ*>(m_tinCache), &tin)
            != DTM_SUCCESS
        || !tin) {
        Base::Console().error(
            "FeatureDTM: bcdtmGeopak_copyDtmObjectToTinObject() failed\n");
        return false;
    }

    std::vector<P3D> poly;
    if (!polygon.empty()) {
        poly = toP3DClosed(polygon);  // 库只按 p[i-1]->p[i] 判边，必须显式闭合
    }
    const long rc = bcdtmSlope_calculateSlopeAreaTinObject(
        tin,
        poly.empty() ? nullptr : poly.data(),
        static_cast<long>(poly.size()),
        0,  // loadOption=FALSE：不输出坡面多边形（也就不分配出参数组）
        &flatArea,
        &slopeArea);
    bcdtmObject_deleteTinObject(&tin);  // 副本必须销毁（库内部同样以该函数释放临时 TIN）

    if (rc != DTM_SUCCESS) {
        Base::Console().error(
            "FeatureDTM: bcdtmSlope_calculateSlopeAreaTinObject() failed (rc=%ld)\n",
            rc);
        flatArea = 0.0;
        slopeArea = 0.0;
        return false;
    }
    Base::Console().log("FeatureDTM: slopeAreas() -> flatArea=%.3f slopeArea=%.3f "
                        "(ratio %.6f)\n",
                        flatArea,
                        slopeArea,
                        flatArea > 0.0 ? slopeArea / flatArea : 0.0);
    return true;
}

// 沿折线做断面采样（对象层 drapeLine），结果落到三个只读属性。
// 库内部按地形自适应加密，采样点已带 drapeType（0=在 TIN 外、4=在 void 内…），
// 因此调用方能一眼看出"这条断面有没有跑到范围外/洞里"。
long FeatureDTM::sectionAlong(const std::vector<Base::Vector3d>& polyline)
{
    if (!m_tinCache) {
        Base::Console().error("FeatureDTM: sectionAlong() needs a built TIN "
                              "(call buildTIN() first)\n");
        return -1;
    }
    if (polyline.size() < 2) {
        Base::Console().error("FeatureDTM: sectionAlong() needs at least 2 polyline "
                              "vertices (got %d)\n",
                              static_cast<int>(polyline.size()));
        return -1;
    }

    std::vector<DrapePoint> samples;
    if (!drapeLine(polyline, samples)) {
        Base::Console().error("FeatureDTM: sectionAlong(): drapeLine() failed\n");
        return -1;
    }

    std::vector<Base::Vector3d> pts;
    std::vector<long> types;
    pts.reserve(samples.size());
    types.reserve(samples.size());
    for (const DrapePoint& s : samples) {
        pts.emplace_back(s.x, s.y, s.z);
        types.push_back(s.type);
    }

    BulkWriteGuard bulkWrite(this);
    SectionPoints.setValues(pts);
    SectionLines.setValues(std::vector<long>{static_cast<long>(pts.size())});
    SectionTypes.setValues(types);
    Base::Console().log("FeatureDTM: sectionAlong(%d vertices) -> %d samples\n",
                        static_cast<int>(polyline.size()),
                        static_cast<int>(pts.size()));
    return static_cast<long>(pts.size());
}

// 读取库侧统计（对象层）。注意 numTriangles 含 void 三角形，numPoints 含孔内残留点，
// 与属性里的 Triangles/TINPoints 口径不完全相同，可用于交叉核对。
bool FeatureDTM::libStats(DtmStats& out) const
{
    out = DtmStats();
    if (!m_tinCache) {
        return false;
    }
    auto* dtm = static_cast<BC_DTM_OBJ*>(m_tinCache);
    long numTinLines = 0;
    long cListSize = 0;
    long fListSize = 0;
    long numGroupSpots = 0;
    const long rc = bcdtmUtility_getStatisticsDtmObject(dtm,
                                                       &out.state,
                                                       &out.numPoints,
                                                       &numTinLines,
                                                       &out.numTriangles,
                                                       &cListSize,
                                                       &fListSize,
                                                       &out.numDtmFeatures,
                                                       &out.numBreaks,
                                                       &out.numContours,
                                                       &out.numVoids,
                                                       &out.numIslands,
                                                       &out.numHoles,
                                                       &numGroupSpots,
                                                       &out.memSize);
    return rc == DTM_SUCCESS;
}

// 与另一个 DTM 曲面之间的挖填方（对象层：bcdtmTinVolume_surfaceToSurfaceDtmObjects）。
// 语义与"到设计高程"版本一致：cut = 本方高于对方曲面的体积（要挖掉），
// fill = 本方低于对方的体积（要填）。本方通常放地面、other 放设计面。
bool FeatureDTM::volumeToSurface(const FeatureDTM* other,
                                double& cut,
                                double& fill,
                                double& balance,
                                double& area,
                                const std::vector<Base::Vector3d>& polygon,
                                std::vector<VolumeBand>* bands) const
{
    cut = 0.0;
    fill = 0.0;
    balance = 0.0;
    area = 0.0;
    if (!m_tinCache || !other || !other->m_tinCache) {
        Base::Console().error("FeatureDTM: volumeToSurface() needs two built TINs "
                              "(build both objects first)\n");
        return false;
    }
    // 同类内可以直接访问另一个实例的私有缓存指针
    auto* from = static_cast<BC_DTM_OBJ*>(m_tinCache);          // 本方：地面
    auto* to = static_cast<BC_DTM_OBJ*>(other->m_tinCache);     // 对方：设计面
    std::vector<P3D> poly;
    if (!polygon.empty()) {
        poly = toP3DClosed(polygon);
    }
    std::vector<VOLRANGETAB> ranges = toVolRanges(bands);
    const long rc = bcdtmTinVolume_surfaceToSurfaceDtmObjects(from,
                                                             to,
                                                             ranges.empty() ? nullptr
                                                                            : ranges.data(),
                                                             static_cast<long>(ranges.size()),
                                                             poly.empty() ? nullptr : poly.data(),
                                                             static_cast<long>(poly.size()),
                                                             nullptr,
                                                             nullptr,
                                                             &cut,
                                                             &fill,
                                                             &balance,
                                                             &area);
    if (rc != DTM_SUCCESS) {
        Base::Console().error(
            "FeatureDTM: bcdtmTinVolume_surfaceToSurfaceDtmObjects() failed (rc=%ld)\n", rc);
        return false;
    }
    fromVolRanges(ranges, bands);
    Base::Console().log("FeatureDTM: volumeToSurface(): cut=%.3f fill=%.3f balance=%.3f "
                        "area=%.3f\n",
                        cut,
                        fill,
                        balance,
                        area);
    return true;
}

// 折线贴合（对象层：bcdtmDrape_stringDtmObject）——断面采样。
// 库要求输出指针进来时必须为 NULL，返回的内存用 bcdtmDrape_freeDrapePointMemory 释放。
bool FeatureDTM::drapeLine(const std::vector<Base::Vector3d>& points,
                           std::vector<DrapePoint>& out) const
{
    out.clear();
    if (!m_tinCache) {
        Base::Console().error(
            "FeatureDTM: drapeLine() needs a built TIN (call buildTIN() first)\n");
        return false;
    }
    if (points.size() < 2) {
        Base::Console().error("FeatureDTM: drapeLine() needs at least 2 points\n");
        return false;
    }
    std::vector<P3D> line;
    line.reserve(points.size());
    for (const Base::Vector3d& v : points) {
        line.push_back({v.x, v.y, v.z});
    }
    auto* dtm = static_cast<BC_DTM_OBJ*>(m_tinCache);
    DTM_DRAPE_POINT* dps = nullptr;  // 库要求初始化为 NULL
    long numDps = 0;
    const long rc = bcdtmDrape_stringDtmObject(dtm,
                                              line.data(),
                                              static_cast<long>(line.size()),
                                              0,  // dtmFeatureOption：不返回各点的特征
                                              &dps,
                                              &numDps);
    if (rc != DTM_SUCCESS) {
        Base::Console().error("FeatureDTM: bcdtmDrape_stringDtmObject() failed (rc=%ld)\n", rc);
        if (dps) {
            bcdtmDrape_freeDrapePointMemory(&dps, &numDps);
        }
        return false;
    }
    if (dps && numDps > 0) {
        out.reserve(static_cast<std::size_t>(numDps));
        for (long i = 0; i < numDps; ++i) {
            DrapePoint p;
            p.x = dps[i].drapeX;
            p.y = dps[i].drapeY;
            p.z = dps[i].drapeZ;
            p.type = dps[i].drapeType;
            out.push_back(p);
        }
        bcdtmDrape_freeDrapePointMemory(&dps, &numDps);
    }
    Base::Console().log("FeatureDTM: drapeLine(%d 点) -> %d 个采样点\n",
                        (int)points.size(),
                        (int)out.size());
    return true;
}

// 用多边形裁剪缓存的 TIN（对象层：bcdtmClip_cloneAndClipToPolygonDtmObject）。
// 裁剪在副本上进行，源对象不被修改（实测见 doc/DTM_LIBRARY_NOTES.md §13.5）；
// 成功后用副本替换缓存并重提全部属性。语义与库内部约定一致（bcdtmClip.c:5322-5329）：
//   DTM_EXTERNAL(2) = 保留多边形内部（"只要这个范围"）
//   DTM_INTERNAL(1) = 保留外部、把内部挖成 void（"按多边形挖掉一块"）
bool FeatureDTM::clipToPolygon(const std::vector<Base::Vector3d>& polygon, bool keepInside)
{
    if (!m_tinCache) {
        Base::Console().error(
            "FeatureDTM: clipToPolygon() needs a built TIN (call buildTIN() first)\n");
        return false;
    }
    std::vector<P3D> poly = toP3DClosed(polygon);
    if (poly.size() < 4) {  // 3 个顶点 + 闭合首点
        Base::Console().error("FeatureDTM: clipToPolygon() needs at least 3 points\n");
        return false;
    }
    auto* dtm = static_cast<BC_DTM_OBJ*>(m_tinCache);
    const long clipOption = keepInside ? DTM_EXTERNAL : DTM_INTERNAL;
    BC_DTM_OBJ* clipped = nullptr;
    const long rc = bcdtmClip_cloneAndClipToPolygonDtmObject(dtm,
                                                            &clipped,
                                                            poly.data(),
                                                            static_cast<long>(poly.size()),
                                                            clipOption);
    if (rc != DTM_SUCCESS || !clipped) {
        Base::Console().error("FeatureDTM: bcdtmClip_cloneAndClipToPolygonDtmObject() "
                              "failed (rc=%ld, keepInside=%d)\n",
                              rc,
                              keepInside ? 1 : 0);
        if (clipped) {
            bcdtmObject_destroyDtmObject(&clipped);  // 防御：失败时也回收副本
        }
        return false;
    }

    BulkWriteGuard bulkWrite(this);
    clearTinCache();          // 释放旧对象（先置空 m_tinCache，避免误删副本）
    m_tinCache = clipped;
    const bool ok = loadFromDtmObject(clipped);
    if (ok && (ShowContours.getValue() || hasContoursData())) {
        extractContours(clipped, this);
    }
    if (ok && Triangles.getSize() == 0) {
        Base::Console().warning(
            "FeatureDTM: clipToPolygon() result has no triangles - the kept area may "
            "already be a void or lie outside the TIN\n");
    }
    Base::Console().log("FeatureDTM: clipToPolygon(%s) -> %d vertices, %d triangles\n",
                        keepInside ? "keepInside" : "keepOutside",
                        (int)TINPoints.getSize(),
                        (int)(Triangles.getSize() / 3));
    return ok;
}

// 在缓存 TIN 上按多边形挖孔（不重建三角网）：等价 clipToPolygon(polygon, false)。
bool FeatureDTM::cutHole(const std::vector<Base::Vector3d>& polygon)
{
    return clipToPolygon(polygon, false);
}

// 计算缓存 TIN 到指定设计高程的挖填方（棱柱法）。
// 可选：polygon 限定范围（**基坑按红线算量**）、bands 分层统计（**基坑分层开挖/道路分层借方**）。
bool FeatureDTM::volumeToPlane(double elevation,
                              double& cut,
                              double& fill,
                              double& balance,
                              double& area,
                              const std::vector<Base::Vector3d>& polygon,
                              std::vector<VolumeBand>* bands)
{
    cut = 0.0;
    fill = 0.0;
    balance = 0.0;
    area = 0.0;
    if (!m_tinCache) {
        Base::Console().error(
            "FeatureDTM: volumeToPlane() needs a built TIN (call buildTIN() first)\n");
        return false;
    }
    auto* dtm = static_cast<BC_DTM_OBJ*>(m_tinCache);
    std::vector<P3D> poly;
    if (!polygon.empty()) {
        poly = toP3DClosed(polygon);  // 库只按 p[i-1]->p[i] 判边，必须显式闭合
    }
    std::vector<VOLRANGETAB> ranges = toVolRanges(bands);
    const long rc = bcdtmTinVolume_surfaceToElevationDtmObject(dtm,
                                                              ranges.empty() ? nullptr
                                                                             : ranges.data(),
                                                              static_cast<long>(ranges.size()),
                                                              poly.empty() ? nullptr : poly.data(),
                                                              static_cast<long>(poly.size()),
                                                              elevation,
                                                              nullptr,
                                                              nullptr,
                                                              &cut,
                                                              &fill,
                                                              &balance,
                                                              &area);
    if (rc != DTM_SUCCESS) {
        Base::Console().error(
            "FeatureDTM: bcdtmTinVolume_surfaceToElevationDtmObject() failed (rc=%ld)\n", rc);
        return false;
    }
    fromVolRanges(ranges, bands);
    Base::Console().log("FeatureDTM: volumeToPlane(%.3f): cut=%.3f fill=%.3f "
                        "balance=%.3f area=%.3f (polygon=%d pts, %d bands)\n",
                        elevation,
                        cut,
                        fill,
                        balance,
                        area,
                        static_cast<int>(poly.size()),
                        static_cast<int>(ranges.size()));
    return true;
}

// 单点积水盆地分析（对象层 bcdtmDrainage_determineLowPointPondAboutPointDtmObject，dtm2dfns.h:3277）。
// 从 (x,y) 沿地形下溯找低点，再算该盆地的水面高程/最大水深/积水面积/积水量。
// 用途：**基坑、路基雨后积水**评估，涵洞与排水口选址。
// falseLowDepth > 0 时把起伏小于它的"假低点"也连起来（地形抖动时不至于把盆地切碎）。
// 回调传 nullptr 且 drawPond=0：只要数值，不要盆地范围多边形。
bool FeatureDTM::pondAt(double x,
                        double y,
                        double falseLowDepth,
                        long& determined,
                        double& elevation,
                        double& depth,
                        double& area,
                        double& volume) const
{
    determined = 0;
    elevation = 0.0;
    depth = 0.0;
    area = 0.0;
    volume = 0.0;
    if (!m_tinCache) {
        Base::Console().error(
            "FeatureDTM: pondAt() needs a built TIN (call buildTIN() first)\n");
        return false;
    }
    const long rc = bcdtmDrainage_determineLowPointPondAboutPointDtmObject(
        static_cast<BC_DTM_OBJ*>(m_tinCache),
        x,
        y,
        falseLowDepth,
        nullptr,
        0,  // drawPond = FALSE
        &determined,
        &elevation,
        &depth,
        &area,
        &volume,
        nullptr);
    if (rc != DTM_SUCCESS) {
        Base::Console().error("FeatureDTM: "
                              "bcdtmDrainage_determineLowPointPondAboutPointDtmObject() "
                              "failed (rc=%ld)\n",
                              rc);
        return false;
    }
    Base::Console().log("FeatureDTM: pondAt(%.3f,%.3f): determined=%ld elev=%.3f depth=%.3f "
                        "area=%.3f volume=%.3f\n",
                        x,
                        y,
                        determined,
                        elevation,
                        depth,
                        area,
                        volume);
    return true;
}

// 启动防抖定时器，把属性面板里的连续输入合并为一次最终处理。
// 两项需求可叠加（needTin/needContour 各自或置位）：同一窗口内多个参数先后
// 变化不会被后一次覆盖，超时后统一按最新属性值决策执行。
void FeatureDTM::startDebounce(bool needTin, bool needContour)
{
    m_bNeedTinRebuild = m_bNeedTinRebuild || needTin;
    m_bNeedContourExtract = m_bNeedContourExtract || needContour;
    if (!m_debounceTimer) {
        return;
    }
    if (!m_debounceTimer->isActive()) {
        Base::Console().log("FeatureDTM: property change -> debounce started "
                            "(tin=%d, contours=%d)\n",
                            static_cast<int>(m_bNeedTinRebuild),
                            static_cast<int>(m_bNeedContourExtract));
    }
    m_debounceTimer->start();
}

// 防抖超时后的实际处理：只使用停止输入时的最终属性值。
void FeatureDTM::onDebounceTimeout()
{
    if (m_bRebuildingContours) {
        // 若仍在重建（理论上不应发生），稍后再试
        if (m_debounceTimer) {
            m_debounceTimer->start(100);
        }
        return;
    }
    // 根因规避：属性面板每改一次数值都处于一个 GUI undo 事务中。若在这个
    // 事务里同步写入 TIN 大数组（TINPoints/Triangles/ContourPoints 等），
    // FreeCAD 的 Transaction 会先对每个数组做一次完整深拷贝（undo 快照），
    // 几何数据越大越慢——这就是"初次生成（无事务，数组空/直接写）极快，
    // 修改参数很慢"的原因。防抖定时器天然脱离该事务（不再有活动事务时
    // 大数组写入不做 undo 快照）；若事务仍挂起则再等一拍，避免中途落进事务。
    if (getDocument() && getDocument()->hasPendingTransaction()) {
        if (m_debounceTimer) {
            m_debounceTimer->start(200);
        }
        return;
    }

    const bool wantTin = m_bNeedTinRebuild;
    const bool wantContour = m_bNeedContourExtract;
    m_bNeedTinRebuild = false;
    m_bNeedContourExtract = false;

    const bool wantContours = ShowContours.getValue() || hasContoursData();
    const double curInt = ContourInterval.getValue();
    const bool intChanged = std::abs(curInt - m_lastContourInterval) >= 1e-9;
    const std::string curMethod = EdgeMethod.getValueAsString();
    const double curMax = MaxEdgeLength.getValue();
    const bool tinChanged =
        curMethod != m_lastEdgeMethod
        || std::abs(curMax - m_lastMaxEdgeLength) >= 1e-9;

    // 整树重建只能跑 Delaunay（内部按 wantContours 用当前间隔提取等高线），
    // 需要它的场景：EdgeMethod/MaxEdgeLength 生效、显示需求缺口（显示开关开
    // 而无等高线数据）、以及无缓存时应用 ContourInterval（无法增量提取）。
    const bool needFullRebuild =
        (wantTin && tinChanged)                  // 建网参数真变化
        || (wantTin && wantContours && !hasContoursData())  // 补算等高线缺口
        || (wantTin && !m_tinCache && intChanged);          // 无缓存应用间隔
    if (needFullRebuild) {
        if (!hasTinInput()) {
            Base::Console().error(
                "FeatureDTM: rebuild skipped: no TIN input "
                "(Points/Breaklines empty)\n");
            return;
        }
        m_bRebuildingContours = true;
        Base::Console().log(
            "FeatureDTM: debounce -> rebuilding TIN (method=%s, max=%.3f)\n",
            curMethod.c_str(),
            curMax);
        const bool ok = rebuildTINFromProperties();
        m_bRebuildingContours = false;
        if (ok) {
            m_lastEdgeMethod = curMethod;
            m_lastMaxEdgeLength = curMax;
            // rebuildTINFromProperties 内部按 wantContours 使用当前间隔提取
            if (wantContours) {
                m_lastContourInterval = curInt;
            }
        }
        return;
    }

    // 无需整树重建时的增量路径：缓存有效且等高线间隔真变化才提取。
    // （整树重建已覆盖的情形不会走到这里；TIN 参数改回原值时也在此被去重。）
    if (wantContour && m_tinCache && wantContours && intChanged) {
        m_bRebuildingContours = true;
        Base::Console().log(
            "FeatureDTM: debounce -> re-extract contours (interval=%.3f)\n",
            curInt);
        {
            BulkWriteGuard bulkWrite(this);
            extractContours(static_cast<BC_DTM_OBJ*>(m_tinCache), this);
        }
        m_lastContourInterval = curInt;
        m_bRebuildingContours = false;
        return;
    }

    Base::Console().log(
        "FeatureDTM: debounce -> nothing to do (TIN params/interval unchanged, "
        "or ShowContours off with no data)\n");
}

// 将 DTM 对象中的顶点/三角形/边界边提取到属性（对象层：点数组通过
// bcdtmObject_getPointByIndexDtmObject 逐点遍历取得，顺序与库内部点数组一致，
// 因此下列三角形索引可与该顺序直接对应）。
// 参考实现：PowerCivilV8i dtm_source_standalone/tools/imgui_dtm_editor.cpp 的 extractTerrain()。
bool FeatureDTM::loadFromDtmObject(void* dtmObj)
{
    BC_DTM_OBJ* dtm = static_cast<BC_DTM_OBJ*>(dtmObj);
    if (!dtm) {
        return false;
    }

    // 1. 顶点（含挖孔后残留的孔内散点与孔边插入点；它们不参与有效三角形，
    //    但索引必须保持原样，不能压缩——否则 Triangles 会错位）
    std::vector<Base::Vector3d> verts;
    {
        DTM_TIN_POINT tp;
        while (bcdtmObject_getPointByIndexDtmObject(dtm, static_cast<long>(verts.size()), &tp)
               == DTM_SUCCESS) {
            verts.emplace_back(tp.X, tp.Y, tp.Z);
        }
    }

    // 2. 三角形（库返回索引为 1-based，每 3 个一组，转 0-based 存储）。
    //    注意：必须过滤越界索引（负数 / >= numPts）。Coin3D 的 SoIndexedFaceSet
    //    渲染时会用 coordIndex 直接读取坐标数组，越界索引会导致 Illegal
    //    storage access（SIGSEGV）。imgui 工具越界只是画错线，FreeCAD 会崩。
    std::vector<long> tris;
    long numTri = 0;
    long* triPP = nullptr;
    // 该出参是"指向 DTM 内部点数组的指针"，库要求传入非空地址（不能传 nullptr，
    // 它会在入口直接解引用）；指向的内存归库所有，调用方不得释放。
    DTM_TIN_POINT** ptsOut = nullptr;
    if (bcdtmLoad_tinTrianglesFromDtmObject(dtm, 0, 0, nullptr, 0, &numTri, &triPP, &ptsOut)
        == DTM_SUCCESS) {
        const long nPts = static_cast<long>(verts.size());
        if (numTri > 0 && triPP && nPts > 0) {
            tris.reserve(static_cast<size_t>(numTri));
            long dropped = 0, minIdx = 0, maxIdx = 0;
            bool first = true;
            for (long i = 0; i + 2 < numTri; i += 3) {
                long a = triPP[i] - 1;      // 1-based -> 0-based
                long b = triPP[i + 1] - 1;
                long c = triPP[i + 2] - 1;
                if (first) {
                    minIdx = maxIdx = a;
                    first = false;
                }
                minIdx = std::min(minIdx, std::min(a, std::min(b, c)));
                maxIdx = std::max(maxIdx, std::max(a, std::max(b, c)));
                if (a >= 0 && a < nPts && b >= 0 && b < nPts && c >= 0 && c < nPts) {
                    tris.push_back(a);
                    tris.push_back(b);
                    tris.push_back(c);
                }
                else {
                    ++dropped;
                }
            }
            if (dropped > 0) {
                Base::Console().warning(
                    "FeatureDTM: dropped %ld/%ld triangles with out-of-range indices "
                    "(pts=%ld, idx [%ld..%ld])\n",
                    dropped, numTri / 3, nPts, minIdx, maxIdx);
            }
            else if (maxIdx >= nPts) {
                Base::Console().warning(
                    "FeatureDTM: triangle indices up to %ld with %ld points\n", maxIdx, nPts);
            }
        }
        free(triPP);
    }
    // 出参 ptsOut 只是库内点数组的地址副本，不涉及所有权，用完置空即可。

    // 3. 外轮廓边线：不用库的 bcdtmLoadNgp_tinEdgesFromTinObject（返回全部
    //    TIN 边，8 万点约 24.7 万条边，全画出来是杂乱线网）。从已过滤的
    //    Triangles 提取边界边，再只保留最外层闭环（丢弃删除三角形留下的
    //    内部孔洞/碎块边界），即 ShowEdges 期望的凸包/外轮廓边线。
    std::vector<long> edges;
    extractBoundaryEdges(tris, verts, edges);

    TINPoints.setValues(verts);
    Triangles.setValues(tris);
    Edges.setValues(edges);

    // 3.5 孔洞边界（DTMF_VOID 特征）：孔内三角形已被库剔除，但孔内原始散点仍留在
    //     顶点表里（孤儿点），所以必须把边界环提出来供显示/外部消费。
    //     注意：不要压缩顶点表——Triangles 的索引直接指向 TINPoints，压缩会串位。
    extractVoids(dtm, this);

    Base::Console().log("FeatureDTM: %d points, %d triangles, %d boundary edges\n",
                        (int)verts.size(), (int)(tris.size() / 3), (int)(edges.size() / 2));
    return !verts.empty();
}


bool FeatureDTM::buildTIN(const std::vector<Base::Vector3d>& pts, double maxSide)
{
    
    return buildTIN(pts, std::vector<std::vector<Base::Vector3d>>(), maxSide);
}

bool FeatureDTM::buildTIN(const std::vector<Base::Vector3d>& pts,
                          const std::vector<std::vector<Base::Vector3d>>& breaklines,
                          double maxSide)
{
    autoFitMaxEdgeLength();
    // 少于 3 个顶点无法构成三角形。等高线(硬断线)模式允许 pts 不足 3 个，
    // 但断线折线顶点(每条 >=2 个点)合计也至少需要 3 个。
    std::size_t breakVerts = 0;
    for (const auto& line : breaklines) {
        if (line.size() >= 2) {
            breakVerts += line.size();
        }
    }
    if (pts.size() + breakVerts < 3) {
        return false;
    }

    // 从进入本函数到返回全程处于成批写属性阶段：ViewProvider 跳过中间的全量
    // 场景重建，所有属性(含各后处理数组)写入完成后在析构时统一重建一次显示。
    BulkWriteGuard bulkWrite(this);

    // 阶段计时:大模型(万条等高线)生成时用于定位耗时瓶颈
    auto tStage = std::chrono::steady_clock::now();
    auto markMs = [&tStage](const char* what) {
        const auto now = std::chrono::steady_clock::now();
        Base::Console().log(
            "[SWDTM] buildTIN: %-22s %8lld ms\n", what,
            static_cast<long long>(
                std::chrono::duration_cast<std::chrono::milliseconds>(now
                                                                      - tStage)
                    .count()));
        tStage = now;
    };

    // 0. 库初始化：必须最先调用
    if (bcdtmInitialise() != DTM_SUCCESS) {
        Base::Console().error("FeatureDTM: bcdtmInitialise() failed\n");
        return false;
    }

    // 1. 创建 DTM 对象（对象层 BC_DTM_OBJ）并整批存入散点。
    //    统一使用对象层：裁剪/查询/特征提取/等高线全部有对应且经实测可用的接口，
    //    L1（裸 DTM_TIN_OBJ）的裁剪入口存在缺陷且会泄漏对象，详见
    //    doc/DTM_LIBRARY_NOTES.md §13；库自身的 Delta/Lattice/Volume 等模块也全走对象层。
    BC_DTM_OBJ* dtm = nullptr;
    if (bcdtmObject_createDtmObject(&dtm) != DTM_SUCCESS || !dtm) {
        Base::Console().error("FeatureDTM: bcdtmObject_createDtmObject() failed\n");
        return false;
    }
    // indexOption=3 的用法同 DTMTest.cpp；对 DTMF_RANDOM_SPOT，库内部会把
    // userTag/featureId 强制置空（见 bcdtmObj.c）。整批存入即可，无需逐点设置
    // feature code（那是 L1 的 DataObject 才需要的）。
    DTM_FEATURE_ID featId = DTM_NULL_FEATURE_ID;
    if (!pts.empty()) {
        std::vector<P3D> p3d;
        p3d.reserve(pts.size());
        for (const Base::Vector3d& v : pts) {
            p3d.push_back({v.x, v.y, v.z});
        }
        if (bcdtmObject_storeDtmFeatureInDtmObject(dtm,
                                                   DTMF_RANDOM_SPOT,
                                                   static_cast<DTM_USER_TAG>(0),
                                                   3,
                                                   &featId,
                                                   p3d.data(),
                                                   static_cast<long>(p3d.size()))
            != DTM_SUCCESS) {
            Base::Console().error(
                "FeatureDTM: bcdtmObject_storeDtmFeatureInDtmObject(RANDOM_SPOT) failed\n");
            bcdtmObject_destroyDtmObject(&dtm);
            return false;
        }
    }
    markMs("store points");

    // 1.5 存入等高线/硬断线折线。每条折线用独立 userTag 存储（库按 userTag
    //     分组以在 XY 排序后还原各条折线的顶点顺序；不能是 nullUserTag）。
    //     库建网时把这些折线顶点并入 TIN 顶点，并把折线作为硬断线特征处理、
    //     沿折线重三角化，使三角网边必须沿折线走（等高线约束，不会横穿折线）。
    {
        long lineIdx = 0;
        for (const auto& line : breaklines) {
            if (line.size() < 2) {
                continue;  // 单点折线无法构成断线
            }
            // 去掉连续重复顶点,避免零长度断线边
            std::vector<P3D> poly;
            poly.reserve(line.size());
            for (const Base::Vector3d& v : line) {
                if (poly.empty()
                    || v.x != poly.back().X || v.y != poly.back().Y || v.z != poly.back().Z) {
                    poly.push_back({v.x, v.y, v.z});
                }
            }
            if (poly.size() < 2) {
                continue;
            }
            const DTM_USER_TAG tag = static_cast<DTM_USER_TAG>(1000) + lineIdx;
            if (bcdtmObject_storeDtmFeatureInDtmObject(dtm,
                                                      DTMF_HARD_BREAK,
                                                      tag,
                                                      3,
                                                      &featId,
                                                      poly.data(),
                                                      static_cast<long>(poly.size()))
                != DTM_SUCCESS) {
                Base::Console().error(
                    "FeatureDTM: bcdtmObject_storeDtmFeatureInDtmObject(HARD_BREAK) failed at breakline #%ld\n",
                    lineIdx);
                bcdtmObject_destroyDtmObject(&dtm);
                return false;
            }
            ++lineIdx;
        }
    }
    markMs("store breaklines");

    // 1.7 存入挖孔折线（DTMF_VOID）：孔内不生成三角形（建筑/湖泊/基坑等）。
    //     对象层在三角化时统一处理该特征（等价于 L1 里"存 VOID 再建网"）。
    //     孔折线需闭合，这里自动把首点补到末尾；少于 3 点的折线忽略。
    //     实测：孔心点 drape 返回 drapeFlag=2（在 void 内），见
    //     doc/DTM_LIBRARY_NOTES.md §13.5。
    if (hasHolesInput()) {
        long holeIdx = 0;
        for (const auto& line : holesFromProperties()) {
            std::vector<P3D> poly;
            poly.reserve(line.size() + 1);
            for (const Base::Vector3d& v : line) {
                if (poly.empty()
                    || v.x != poly.back().X || v.y != poly.back().Y || v.z != poly.back().Z) {
                    poly.push_back({v.x, v.y, v.z});
                }
            }
            if (poly.size() < 3) {
                continue;  // 少于 3 点构不成闭合孔
            }
            const P3D firstPt = poly.front();  // 拷贝：下方 push_back 可能重分配
            const P3D lastPt = poly.back();
            if (firstPt.X != lastPt.X || firstPt.Y != lastPt.Y || firstPt.Z != lastPt.Z) {
                poly.push_back(firstPt);  // 自动闭合
            }
            const DTM_USER_TAG tag = static_cast<DTM_USER_TAG>(2000) + holeIdx;
            if (bcdtmObject_storeDtmFeatureInDtmObject(dtm,
                                                       DTMF_VOID,
                                                       tag,
                                                       3,
                                                       &featId,
                                                       poly.data(),
                                                       static_cast<long>(poly.size()))
                != DTM_SUCCESS) {
                Base::Console().error(
                    "FeatureDTM: bcdtmObject_storeDtmFeatureInDtmObject(VOID) failed at hole #%ld\n",
                    holeIdx);
                bcdtmObject_destroyDtmObject(&dtm);
                return false;
            }
            ++holeIdx;
        }
        Base::Console().log("FeatureDTM: stored %ld hole(s) as DTMF_VOID\n", holeIdx);
    }
    markMs("store voids");

    // 2. 三角化（edgeOption 来自 EdgeMethod 属性；maxSide 为世界单位，
    //    仅在 Max Edge Length 档生效）。对象层沿用同一套档位语义：
    //    1=None / 2=Sliver / 3=Max Edge Length；数据里存在 DTMF_VOID 时库内部会
    //    改用"按边界线裁剪"（maxSide 仍生效），详见 doc/DTM_LIBRARY_NOTES.md §10.6。
    long edgeOption = 1;  // 未知枚举回退 None
    const std::string m = EdgeMethod.getValueAsString();
    if (m == "Sliver") {
        edgeOption = 2;
    }
    else if (m == "Max Edge Length") {
        edgeOption = 3;
    }
    const double maxSideVal = MaxEdgeLength.getValue();

    // ⚠️ 绝对长度的尺度陷阱（实测数据见 doc/DTM_LIBRARY_NOTES.md §14.14）：
    // MaxEdgeLength 是"外部三角形最大边长"约束。当它**小于原始点间距**时约束无解，
    // 库不报错，而是把三角网退化成碎片（matterhorn 82,944 点、间距约 212 m 实测：
    // MaxEdgeLength=100 m 让三角形 164,738 -> 82,957、边界边 1,148 -> 82,929、
    // 耗时 0.19 s -> 11.7 s）。最常见触发方式是：把数据从"米"整体 ×1000 变成 mm，
    // 却没同步放大本参数。这里按 bbox 面积/点数估平均点间距，明显小于它就告警。
    if (edgeOption == 3 && maxSideVal > 0.0 && pts.size() >= 16) {
        double minX = pts.front().x;
        double maxX = minX;
        double minY = pts.front().y;
        double maxY = minY;
        for (const Base::Vector3d& v : pts) {
            minX = std::min(minX, v.x);
            maxX = std::max(maxX, v.x);
            minY = std::min(minY, v.y);
            maxY = std::max(maxY, v.y);
        }
        const double bboxArea = (maxX - minX) * (maxY - minY);
        if (bboxArea > 0.0) {
            const double spacing =
                std::sqrt(bboxArea / static_cast<double>(pts.size()));
            if (maxSideVal < 0.5 * spacing) {
                Base::Console().warning(
                    "FeatureDTM: MaxEdgeLength=%.1f mm is far below the estimated point "
                    "spacing (%.1f mm = sqrt(bbox area / %d points)) -> the library cannot "
                    "satisfy this constraint and may degrade the triangulation into "
                    "fragments. Fix: scale MaxEdgeLength together with the data (it must "
                    "exceed the mesh's longest edges), set 0 = unlimited, or use "
                    "EdgeMethod=\"None\". Typical cause: input scaled from metres to "
                    "millimetres without scaling this parameter.\n",
                    maxSideVal,
                    spacing,
                    static_cast<int>(pts.size()));
            }
        }
    }

    long rc = bcdtmObject_createTinDtmObject(dtm, edgeOption, maxSideVal);
    if (rc != DTM_SUCCESS) {
        Base::Console().error("FeatureDTM: bcdtmObject_createTinDtmObject() failed (rc=%ld)\n", rc);
        bcdtmObject_destroyDtmObject(&dtm);
        return false;
    }
    markMs("createTinDtmObject");

    // 3. 提取顶点/三角形/边到属性
    bool ok = loadFromDtmObject(dtm);
    markMs("loadFromDtmObject");
    Base::Console().log("FeatureDTM: loadFromDtmObject done (ok=%d)\n", ok ? 1 : 0);

    // 3.5 等高线后处理，按需提取：
    // 只有当等高线显示开关打开、或该数据已存在（此前开关开过/需保持刷新）时才
    // 计算。否则（如从等高线+文字生成自然地形 DTM 时开关被显式关闭）直接跳过；
    // 之后用户把开关打开时由 onChanged() 触发整树重建补算。
    if (ok && (ShowContours.getValue() || hasContoursData())) {
        extractContours(dtm, this);
        markMs("extractContours");
        Base::Console().log("FeatureDTM: extractContours done\n");
    }
    else if (ok) {
        Base::Console().log("[SWDTM] extractContours skipped (ShowContours off, no data)\n");
    }


    // 记录当前用于重建/提取的参数，供防抖去重使用。
    m_lastEdgeMethod = EdgeMethod.getValueAsString();
    m_lastMaxEdgeLength = MaxEdgeLength.getValue();
    m_lastContourInterval = ContourInterval.getValue() > 0.0 ? ContourInterval.getValue() : -1.0;

    // 4. DTM 对象保留为缓存（供修改 ContourInterval 时直接重提等高线，
    //    避免每次改动都全量重建三角网）。对象层把散点/TIN/特征都装在一个
    //    BC_DTM_OBJ 里，没有第二个对象需要释放。
    clearTinCache();
    m_tinCache = dtm;
    double zMin = 0.0, zMax = 0.0;
    const long numPts = dtmPointCountAndZRange(dtm, zMin, zMax);
    Base::Console().log("FeatureDTM: DTM object kept as cache (%ld points)\n", numPts);
    return ok;
}

// 解析 XYZ 文件**注释行里声明的单位**，返回"换算到 mm 的倍数"
// （0 = 这一行没有单位声明；同时把识别到的词回传给 tokenOut，供日志/告警用）。
//
// 约定与实测样例（`matterhorn.xyz` 第一行）：
//   `# ... Matterhorn -> xyz meter, center=(7.69,45.98)`
// 认两种写法：`xyz <单位>`（该样例）与 `<单位>` 紧跟 `unit`（如 `unit: m`）。
// 支持 mm/cm/m/km/in/ft/yd（含全称与复数），大小写不敏感；认不出来按"未声明"处理
// （仍按 mm 读），由调用侧告警提示。
static double parseXyzUnitScale(const std::string& line, std::string& tokenOut)
{
    tokenOut.clear();
    std::string low;
    low.reserve(line.size());
    for (char c : line) {
        low += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    size_t pos = low.find("xyz");
    if (pos != std::string::npos) {
        pos += 3;
    }
    else {
        pos = low.find("unit");
        if (pos == std::string::npos) {
            return 0.0;  // 这一行没提单位
        }
        pos += 4;
    }
    // 跳过 `=`、`:`、`->`、空白等，取后面第一个字母词
    while (pos < low.size() && !std::isalpha(static_cast<unsigned char>(low[pos]))) {
        ++pos;
    }
    size_t end = pos;
    while (end < low.size()
           && (std::isalpha(static_cast<unsigned char>(low[end])) || low[end] == '"')) {
        ++end;
    }
    tokenOut = low.substr(pos, end - pos);
    if (tokenOut.empty()) {
        return 0.0;
    }
    if (tokenOut == "mm" || tokenOut.compare(0, 10, "millimetre") == 0
        || tokenOut.compare(0, 10, "millimeter") == 0) {
        return 1.0;
    }
    if (tokenOut == "cm" || tokenOut.compare(0, 10, "centimetre") == 0
        || tokenOut.compare(0, 10, "centimeter") == 0) {
        return 10.0;
    }
    if (tokenOut == "m" || tokenOut.compare(0, 5, "meter") == 0
        || tokenOut.compare(0, 5, "metre") == 0) {
        return 1000.0;
    }
    if (tokenOut == "km" || tokenOut.compare(0, 9, "kilometre") == 0
        || tokenOut.compare(0, 9, "kilometer") == 0) {
        return 1.0e6;
    }
    if (tokenOut == "in" || tokenOut.compare(0, 4, "inch") == 0) {
        return 25.4;
    }
    if (tokenOut == "ft" || tokenOut == "foot" || tokenOut == "feet") {
        return 304.8;
    }
    if (tokenOut == "yd" || tokenOut.compare(0, 4, "yard") == 0) {
        return 914.4;
    }
    return 0.0;  // 认不出来的词（tokenOut 非空 ⇒ 调用侧告警）
}

// 从 XYZ 散点文件加载并构建 TIN。每行三个数字 "X Y Z"，支持 '#'/'/'/';'
// 开头的注释行与空行。路径含中文/空格时由 Base::ifstream（宽字符）处理。
//
// **单位**：文件数值默认按 mm 读（FreeCAD 内部单位）。若注释行里声明了单位
// （如 `xyz meter`，见 parseXyzUnitScale），则在**读入时一次性换算成 mm** ——
// 存进 Points / TINPoints 的就是换算后的实际数值，**不引入任何"比例"属性**、
// 也不留待后续步骤使用（教训见 doc/DTM_LIBRARY_NOTES.md §14.14）。
//
// 换算比例 ≠ 1 时，`ContourInterval` 若仍是出厂默认值（2500）会按同一比例一起换算
// —— 只换坐标不换参数会让等高线间距相对数据缩小 scale 倍（实测 775 万点等高线、
// 耗时暴涨，见 §14.14）。参数已被改过（非出厂默认）就保持用户的意图不变，这样
// 重复载入同一文件也不会越乘越大。
//
// `MaxEdgeLength` **不**按比例换算，而是读入后由 `autoFitMaxEdgeLength()` 按**换算
// 后的实际数据尺度**推算（见 suggestMaxEdgeLength()）—— 数据本身才是判据，这也顺带
// 补上了"CmdSWDTMTextLayerDTM 的单位下拉不换这两个参数"的缺口（§14.14 末尾）。同样
// 只在出厂默认值（100000）时才覆盖，用户自己设过就保持不动。
bool FeatureDTM::loadXYZ(const char* filePath)
{
    std::vector<Base::Vector3d> pts;
    Base::FileInfo fi(filePath);
    if (!fi.isFile()) {
        Base::Console().error("FeatureDTM: file not found: %s\n", filePath);
        return false;
    }
    Base::ifstream str(fi, std::ios::in);
    if (!str) {
        Base::Console().error("FeatureDTM: cannot open file: %s\n", filePath);
        return false;
    }
    double unitScale = 0.0;  // 文件声明的单位 -> mm 的倍数（0 = 未声明）
    std::string unitToken;
    std::string line;
    while (std::getline(str, line)) {
        const char* p = line.c_str();
        while (*p == ' ' || *p == '\t') {
            ++p;
        }
        if (*p == '\0') {
            continue;
        }
        if (*p == '#' || *p == '/' || *p == ';') {
            if (unitScale == 0.0) {  // 取第一个能认出来的声明（通常就在文件头那行）
                std::string token;
                const double s = parseXyzUnitScale(line, token);
                if (s > 0.0) {
                    unitScale = s;
                    unitToken = token;
                }
                else if (!token.empty()) {
                    unitToken = token;  // 认不出来的词，留着告警
                }
            }
            continue;  // 注释行 / 空行
        }
        std::istringstream iss(line);
        double x = 0.0, y = 0.0, z = 0.0;
        if (iss >> x >> y >> z) {
            pts.emplace_back(x, y, z);
        }
    }
    if (pts.empty()) {
        Base::Console().error("FeatureDTM: no valid points in: %s\n", filePath);
        return false;
    }

    // ---- 单位换算：只在这里做一次，之后 DTM 里存的就是 mm 实际数值 ----
    const bool scaledCoordinates = (unitScale > 0.0 && std::abs(unitScale - 1.0) > 1e-12);
    if (scaledCoordinates) {
        for (Base::Vector3d& v : pts) {
            v *= unitScale;
        }
        // ⚠️ 两个"绝对长度参数"都**不再**在这里按比例换算：改由下面按**换算后的实际
        //    数据**推算。老规则"出厂默认值 ×scale"只看单位、不看数据，米制文件会把
        //    ContourInterval 变成 2500 mm × 1000 = **2500 m** —— 几百米高差的地形上
        //    一条等高线都不出（2026-09-22 用户反馈）；MaxEdgeLength 同样的问题表现为
        //    网格被删碎（§14.14）。判据只能是数据。
        // 让"防抖去重"的上次值跟上，否则参数刚落定会被当成用户改动，
        // 200ms 后再白重建一次（本次末尾自己就 buildTIN 了）。
        m_lastEdgeMethod = EdgeMethod.getValueAsString();
        m_lastMaxEdgeLength = MaxEdgeLength.getValue();
        m_lastContourInterval = ContourInterval.getValue() > 0.0 ? ContourInterval.getValue() : -1.0;
        Base::Console().log(
            "FeatureDTM: loadXYZ: header unit \"%s\" -> coordinates x%g to mm "
            "(MaxEdgeLength / ContourInterval are auto-fitted from the data)\n",
            unitToken.c_str(),
            unitScale);
    }
    else if (unitScale > 0.0) {
        Base::Console().log("FeatureDTM: loadXYZ: header unit \"%s\" = mm, no conversion needed\n",
                            unitToken.c_str());
    }
    else if (!unitToken.empty()) {
        // 声明了单位但认不出来：按 mm 读，并提醒一句（避免"以为换算了其实没有"）
        Base::Console().warning(
            "FeatureDTM: loadXYZ: file header unit \"%s\" is not recognised -> values are "
            "read as millimetres (mm). Supported: mm/cm/m/km/in/ft/yd.\n",
            unitToken.c_str());
    }

    Points.setValues(pts);
    // 数据已就绪 ⇒ 按它推算合理的 MaxEdgeLength（5 × 点间距）与 ContourInterval
    // （高差/30 → 1/2/5 档）。两者都只在**仍是出厂默认值**时覆盖，用户自己设过的
    // 保持不动（含显式设 ContourInterval = 0 = 自动）。
    const bool edgeFitted = autoFitMaxEdgeLength();
    const bool intervalFitted = autoFitContourInterval();
    if (scaledCoordinates) {
        // 兜底：数据太少/退化到估不出建议值时，退回老行为"随单位一起换算"，
        // 至少不会让参数相对数据缩小 scale 倍（§14.14 的教训）。
        if (!edgeFitted && std::abs(MaxEdgeLength.getValue() - 100000.0) < 1e-9) {
            MaxEdgeLength.setValue(100000.0 * unitScale);
        }
        if (!intervalFitted && std::abs(ContourInterval.getValue() - 2500.0) < 1e-9) {
            ContourInterval.setValue(2500.0 * unitScale);
        }
        m_lastMaxEdgeLength = MaxEdgeLength.getValue();
        m_lastContourInterval = ContourInterval.getValue() > 0.0 ? ContourInterval.getValue() : -1.0;
    }
    Base::Console().log("FeatureDTM: loaded %d points from %s\n", (int)pts.size(), filePath);
    return buildTIN(pts);
}

// ---- 建议值：按输入数据估一个合理的 MaxEdgeLength -------------------------------
// 为什么把断线/挖孔顶点也算进去：库会把硬断线（等高线）的顶点**全部并入三角网**并
// 沿折线约束，所以真实网格边长由"全部顶点"决定，只数 Points 会严重高估间距 ——
// 实测用户数据 Points 16,255（估 54 m）vs 含断线顶点 133 万（估 6 m），而真实网格
// 边长中位 1.6 m、99% ≤ 10.7 m。用错的那一套会把建议值抬到 270 m 这种不生效的量级。
bool FeatureDTM::spacingEstimate(long& numPoints, double& spacingMM) const
{
    XYBBoxAccumulator box;
    box.addList(Points.getValues());
    box.addList(BreaklinePoints.getValues());
    box.addList(HolePoints.getValues());
    numPoints = box.count;
    spacingMM = 0.0;
    if (box.count < kMinPointsForSpacing) {
        return false;
    }
    const double area = box.area();
    if (!(area > 0.0)) {
        return false;
    }
    spacingMM = std::sqrt(area / static_cast<double>(box.count));
    return true;
}

double FeatureDTM::suggestMaxEdgeLength() const
{
    long numPoints = 0;
    double spacing = 0.0;
    if (!spacingEstimate(numPoints, spacing)) {
        return 0.0;
    }
    return roundToTwoSignificant(kMaxEdgeSpacingFactor * spacing);
}

bool FeatureDTM::autoFitMaxEdgeLength()
{
    // 只在"用户没动过"时自动适配：出厂默认 100000 mm（= 100 m）
    if (std::abs(MaxEdgeLength.getValue() - 100000.0) > 1e-9) {
        return false;
    }
    long numPoints = 0;
    double spacing = 0.0;
    if (!spacingEstimate(numPoints, spacing)) {
        return false;
    }
    const double suggested = roundToTwoSignificant(kMaxEdgeSpacingFactor * spacing);
    if (!(suggested > 0.0)) {
        return false;
    }
    MaxEdgeLength.setValue(suggested);
    // 防抖去重记录跟上：否则这次"程序改参数"会被当成用户改动，200ms 后白重建一次
    m_lastMaxEdgeLength = suggested;
    Base::Console().log(
        "FeatureDTM: MaxEdgeLength auto-fitted to %.1f mm = %g x estimated point spacing "
        "(spacing %.1f mm over %ld vertices incl. breaklines)\n",
        suggested,
        kMaxEdgeSpacingFactor,
        spacing,
        numPoints);
    return true;
}

// ---- 建议等高线间距：按**数据高差**走，而不是按坐标单位走 -----------------------
// 老做法（已废弃）是在 loadXYZ 里把出厂默认 2500 mm 随文件单位 ×1000 ⇒ 米制文件得到
// 2 500 000 mm = 2500 m；几百米高差的地形上一条等高线都出不来（2026-09-22 用户反馈）。
bool FeatureDTM::contourIntervalEstimate(double& reliefMM, double& suggestedMM) const
{
    XYBBoxAccumulator box;
    box.addList(Points.getValues());
    box.addList(BreaklinePoints.getValues());
    box.addList(HolePoints.getValues());
    reliefMM = 0.0;
    suggestedMM = 0.0;
    if (box.count < kMinPointsForSpacing) {
        return false;
    }
    const double span = box.maxZ - box.minZ;
    if (!(span > 0.0)) {
        return false;  // 纯平面：没有高差就谈不上"等高线间距"
    }
    reliefMM = span;
    suggestedMM = autoContourInterval(box.minZ, box.maxZ);  // 高差/30 → 1/2/5×10^k
    return suggestedMM > 0.0;
}

double FeatureDTM::suggestContourInterval() const
{
    double relief = 0.0;
    double suggested = 0.0;
    if (!contourIntervalEstimate(relief, suggested)) {
        return 0.0;
    }
    return suggested;
}

bool FeatureDTM::autoFitContourInterval()
{
    // 出厂默认值（2500 mm）才动；用户设过（**含显式设 0 = 自动**）就保持不动
    if (std::abs(ContourInterval.getValue() - 2500.0) > 1e-9) {
        return false;
    }
    double relief = 0.0;
    double suggested = 0.0;
    if (!contourIntervalEstimate(relief, suggested)) {
        return false;
    }
    ContourInterval.setValue(suggested);
    m_lastContourInterval = suggested;  // 防抖去重跟上，避免白重建一次
    Base::Console().log(
        "FeatureDTM: ContourInterval auto-fitted to %.1f mm (data relief %.1f mm / 30 "
        "-> 1-2-5 ladder; the factory default 2500 mm would give %.0f contour lines)\n",
        suggested,
        relief,
        relief / 2500.0);
    return true;
}

// ---- 计曲线（主曲线）判定：显示层概念，库不提供（笔记 §11.1） --------------------
double FeatureDTM::effectiveContourInterval() const
{
    const double used = m_effectiveContourInterval;
    if (used > 0.0) {
        return used;  // 最近一次提取实际用的间距（ContourInterval 为 0 时是自动值）
    }
    return ContourInterval.getValue();  // 还没提取过（或老文档）：退回属性值
}

void FeatureDTM::setEffectiveContourInterval(double mm)
{
    m_effectiveContourInterval = mm > 0.0 ? mm : 0.0;
}

double FeatureDTM::majorContourInterval() const
{
    const double base = effectiveContourInterval();
    if (!(base > 0.0)) {
        return 0.0;  // 自动间距且尚未提取 ⇒ 现在算不出主间距
    }
    return kMajorContourFactor * base;
}

double FeatureDTM::topContourLevel() const
{
    if (!m_bTopLevelValid) {
        const double minor = effectiveContourInterval();
        double topZ = 0.0;
        if (minor > 0.0) {
            for (const Base::Vector3d& p : ContourPoints.getValues()) {
                topZ = std::max(topZ, p.z);
            }
        }
        m_topContourLevelZ = topZ > 0.0 ? std::round(topZ / minor) * minor : 0.0;
        m_bTopLevelValid = true;
    }
    return m_topContourLevelZ;
}

bool FeatureDTM::isMajorContourLevel(double z) const
{
    const double major = majorContourInterval();
    if (!(major > 0.0)) {
        return false;
    }
    double minor = effectiveContourInterval();
    if (!(minor > 0.0)) {
        minor = major / kMajorContourFactor;
    }
    // 级别 = z / major（库的 conReg 固定传 0，见 extractContours）。
    // 容差取"半个首曲线间距"换算到级别单位：线只出现在首曲线间距的整数倍上，离主高程
    // 最近的一条最多偏半格；**主间距不是首间距整数倍时，某些主高程上一条线都没有**
    // ⇒ 这条返回 false（宁可不标，也不凑到邻线上去）。
    const double level = z / major;
    const double tolerance = 0.5 * (minor / major) + 1e-9;
    if (std::abs(level - std::round(level)) <= tolerance) {
        return true;
    }
    // 例外：**最高一级也算计曲线**（否则整幅图最高处一条加粗的都没有，
    // 用户 2026-09-22 反馈"最高处等高线是没有加粗的"，见 topContourLevel()）
    const double top = topContourLevel();
    return top > 0.0 && std::abs(z - top) <= 0.5 * minor + 1e-9;
}
