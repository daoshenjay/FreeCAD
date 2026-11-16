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

#ifndef SWDTM_FEATUREDTM_H
#define SWDTM_FEATUREDTM_H

#include <App/GeoFeature.h>
#include <App/PropertyStandard.h>
#include <App/PropertyGeo.h>
#include <App/PropertyUnits.h>

#include "PropertyIndexList.h"

#include <Base/Vector3D.h>
#include <Mod/SWDTM/SWDTMGlobal.h>

class QTimer;
namespace SWDTM
{

/** TIN 三角网特征。
 *  属性中保存 TIN 顶点、三角形索引和边界边索引，
 *  供 Gui 侧 ViewProviderDTM 直接渲染三角网。
 *
 *  出厂默认显示/构建参数（见构造函数）：
 *  - ShowTriangles = false   默认不画三角面
 *  - ShowEdges     = true    只显示边界边线
 *  - ShowContours  = true    显示等高线
 *  - ContourInterval = 2500  等高线间距 2500 mm（0 才表示自动）
 *  - EnableTexture = false   默认不渲染贴图材质
 *  - EdgeMethod    = "Max Edge Length", MaxEdgeLength = 100000 (mm)
 */
class SWDTMExport FeatureDTM: public App::GeoFeature
{
    PROPERTY_HEADER_WITH_OVERRIDE(SWDTM::FeatureDTM);

public:
    FeatureDTM();
    ~FeatureDTM() override;
    // 对象含缓存 TIN（m_tinCache）非平凡指针，禁止值拷贝。
    // FreeCAD 复制对象走 DocumentObject::copy()（新实例+属性复制），不需要拷贝构造。
    FeatureDTM(const FeatureDTM&) = delete;
    FeatureDTM& operator=(const FeatureDTM&) = delete;

    /// 输入散点（构建 TIN 的原始数据）
    App::PropertyVectorList Points;
    /// 输入硬断线折线顶点（如等高线；各折线首尾相接拼接，构建 TIN 时的约束输入，边必须保留在三角网中）
    App::PropertyVectorList BreaklinePoints;
    /// 输入硬断线折线（如等高线）：每折线顶点数（与 BreaklinePoints 配套）
    App::PropertyIntegerList Breaklines;
    /// 挖孔（void）折线顶点：各闭合折线首尾相接拼接。
    /// 建网时按 DTMF_VOID 特征存入，区域内不生成三角形（建筑/湖泊/基坑等）。
    App::PropertyVectorList HolePoints;
    /// 挖孔折线：每折线的顶点数（与 HolePoints 配套）
    App::PropertyIntegerList Holes;
    /// TIN 顶点（三角化后的点集，索引基准 0）
    App::PropertyVectorList TINPoints;
    /// 三角形索引，每 3 个一组，索引基准 0。
    /// 类型为 SWDTM::PropertyIndexList（语义同 App::PropertyIntegerList，但落盘走
    /// **二进制独立条目**，避免百万级索引以 XML 文本内联 —— 实测 266 万面的文档
    /// 会因此从 320 MB 降到约 32 MB，打开时间从 8 s 降到 2~3 s，见
    /// doc/DTM_LIBRARY_NOTES.md §15）。
    PropertyIndexList Triangles;
    /// 外轮廓边界边索引（仅最外层闭环，剔除内部孔洞/碎块边界），每 2 个一组，索引基准 0
    App::PropertyIntegerList Edges;
    /// 是否显示三角面（默认 false：不显示三角网面）
    App::PropertyBool ShowTriangles;
    /// 是否显示边线（默认 true：只显示边界边线）
    App::PropertyBool ShowEdges;
    /// 是否显示等高线（默认 true）
    App::PropertyBool ShowContours;
    /// 是否显示两曲面边坡线（默认 false：辅助线按需打开；仅在 slopeLinesFrom() 写入数据后可见）
    App::PropertyBool ShowSlopeLines;
    /// 是否显示断面采样线（默认 false：辅助线按需打开；仅在 sectionAlong() 写入数据后可见）
    App::PropertyBool ShowSection;
    /// 等高线间隔（**长度属性**：属性面板按用户单位方案带单位显示，如 2500 mm / 2.5 m，
    /// 也可直接按任何长度单位输入；内部与 Python 取值统一为 mm。默认 2500；
    /// 0 = 按高差自动计算）
    App::PropertyLength ContourInterval;
    /// 三角网构建边处理方式(作为 edgeOption 传给 bcdtmObject_createTinDtmObject):
    ///   "None"           - 不对超长/狭长三角形做额外处理
    ///   "Sliver"         - 删除狭长三角形
    ///   "Max Edge Length" - 删除最长边超过 MaxEdgeLength 的外部三角形（默认）
    App::PropertyEnumeration EdgeMethod;
    /// Max Edge Length 模式下的最长边长度（**长度属性**：面板按用户单位方案带单位显示，
    /// 如 100000 mm / 100 m，可直接按任何长度单位输入；内部与 Python 取值统一为 mm。
    /// 0 = 不限制；默认 100000）
    /// ⚠️ 数据换单位时本值必须一起改：整体 ×1000（米→mm）而本值不变，等于阈值相对
    ///    数据缩小 1000 倍，库会按它删掉大量三角形（实测曲面碎成碎片、耗时 ×60），
    ///    详见 doc/DTM_LIBRARY_NOTES.md §14.14。
    App::PropertyLength MaxEdgeLength;
    /// 贴图文件路径（正射影像 PNG）
    App::PropertyString TextureFile;
    /// 是否启用贴图渲染（默认 false：不渲染材质；关闭也可排查 GL 纹理驱动崩溃）
    App::PropertyBool EnableTexture;
    /// 等高线显示点数上限（0 = 不限；仅在显示层抽稀，不改变原始数据）
    App::PropertyInteger MaxContourPoints;
    /// 是否显示等高线高程注记（默认 false）。
    /// 只注**计曲线**（`isMajorContourLevel()`：主间距整数倍上的线，外加**数据最高一级**
    /// 这个例外），**每个计曲线级至少一处**（该级最长线，长度不设门槛），最高一级排到
    /// 队首。注记由 Gui 侧在 ViewProviderDTM 里用 **SoText2** 绘制（屏幕对齐、固定像素
    /// 字号 18 px ⇒ 缩放时大小不变），文字是**名义高程**（按首曲线间距取整到实际高程级）。
    /// 只读 ContourPoints/ContourLines，**不产生任何几何数据、不落盘**。
    /// ⚠️ 注记刻意只有这一个开关：计曲线间距 = 5 × 实际间距是**内置**规则（图式惯例），
    /// 节奏与条数上限也是 Gui 侧内部常量 —— 用户口径"不需要额外属性"，
    /// tests/test_dtm_api.py 里钉住了"属性表里不出现这类旋钮"。
    App::PropertyBool ShowContourLabels;
    /// 等高线折线顶点（各折线首尾相接拼接）
    App::PropertyVectorList ContourPoints;
    /// 等高线折线：每折线的顶点数
    App::PropertyIntegerList ContourLines;
    /// 是否显示孔洞边界（默认 **false**；孔内无三角面，靠边线才能看出洞）
    App::PropertyBool ShowVoids;
    /// 孔洞边界折线顶点（从建成的 TIN 中提取的 DTMF_VOID 特征，只读）
    App::PropertyVectorList VoidPoints;
    /// 孔洞边界折线：每折线的顶点数（只读）
    App::PropertyIntegerList VoidLines;

    /// 三角面着色方式：None = 不按坡度/坡向着色（默认，与既有行为一致）；
    /// Slope = 按坡度分级配色（绿→黄→红，0..45°）；Aspect = 按坡向方位配色。
    /// 颜色由 Gui 侧按只读属性 TriangleSlopes/TriangleAspects **逐面**生成
    /// （前提：两属性条数与顺序同 Triangles，已由测试钉住）。
    App::PropertyEnumeration ShadeMode;
    /// 每个有效三角形的质心（只读；由 triangleAttributes() 写入）
    App::PropertyVectorList TriangleCentroids;
    /// 每个有效三角形的坡度，单位度（只读）
    App::PropertyFloatList TriangleSlopes;
    /// 每个有效三角形的坡率，单位 %（只读）
    App::PropertyFloatList TriangleSlopePercents;
    /// 每个有效三角形的坡向，单位度（只读）
    App::PropertyFloatList TriangleAspects;
    /// 两曲面边坡线段顶点（每段 2 点首尾相接，只读；由 slopeLinesFrom() 写入）
    App::PropertyVectorList SlopeLinePoints;
    /// 两曲面边坡线段：每段顶点数（恒为 2，只读）
    App::PropertyIntegerList SlopeLines;
    /// 断面采样点（只读；由 sectionAlong() 写入）
    App::PropertyVectorList SectionPoints;
    /// 断面折线段数/每段采样点数（只读；sectionAlong() 写 {采样点数}，即一段）
    App::PropertyIntegerList SectionLines;
    /// 断面每个采样点的库 drapeType（只读；0=在 TIN 外、1=三角形内、2=断线上、4=void 内…）
    App::PropertyIntegerList SectionTypes;

    /// 从散点构建 TIN，成功后填充 Points/TINPoints/Triangles/Edges
    bool buildTIN(const std::vector<Base::Vector3d>& pts, double maxSide = 0.0);
    /// 从散点 + 硬断线折线（等高线等）构建 TIN：
    /// 断线折线顶点并入三角网并作为硬断线约束（三角网边沿折线走，不能跨越）。
    /// breaklines 为空等价于 buildTIN(pts,maxSide)。
    bool buildTIN(const std::vector<Base::Vector3d>& pts,
                  const std::vector<std::vector<Base::Vector3d>>& breaklines,
                  double maxSide = 0.0);
    /// 从 XYZ 散点文件加载并构建 TIN（每行 "X Y Z"，跳过注释/空行）
    bool loadXYZ(const char* filePath);
    /// 从 DTM 对象（BC_DTM_OBJ*，对象层）提取顶点/三角形/边界边/孔边界到属性。
    /// 形参用 void* 以保持头文件不依赖 DTM 库类型。
    bool loadFromDtmObject(void* dtmObj);
    /// 用属性中保存的输入（Points 散点 + BreaklinePoints/Breaklines 硬断线）
    /// 重建 TIN。Python 侧 buildTIN() 直接落到这里（可用输入存档重算）。
    bool rebuildTINFromProperties();

    /// 按当前输入数据估算"合理"的 MaxEdgeLength（mm；0 = 数据不足，估不出来）。
    ///
    /// 估法（与 buildTIN() 里"阈值低于点间距"那条告警同一套尺度）：
    ///     spacing        ≈ sqrt(XY 包围盒面积 / 参与三角化的顶点总数)
    ///     MaxEdgeLength  = 5 × spacing   （再取 2 位有效数字，面板里读写整齐）
    /// 顶点数必须含 **BreaklinePoints / HolePoints**：库会把断线顶点全部并入三角网，
    /// 只数 Points 会严重高估间距（实测用户数据 Points 16,255 ⇒ 54 m，含断线顶点
    /// 133 万 ⇒ 6 m，而真实网格边长中位 1.6 m / 99% ≤ 10.7 m）。
    /// 取 5× 的理由：内部合法三角形的边长都在局部间距量级（≲2~3×），5× 只削掉跨
    /// 断口 / 凸包外的"填缝"三角形，不会动地形本体（上例 ⇒ 30 m，只影响 >30 m 的
    /// 那极小部分）。**只计算、不写属性**。
    double suggestMaxEdgeLength() const;

    /// 导入数据后调用：若 MaxEdgeLength 仍是**出厂默认值**（100000 mm，即用户没自
    /// 己设过）就替换为 suggestMaxEdgeLength() 的结果并同步防抖去重值，返回是否
    /// 真的改过；用户改过就保持不动（尊重显式设置 ⇒ 重复导入也不会被覆盖）。
    /// ⚠️ 调用前输入必须已经写进属性（Points / BreaklinePoints），否则估不出值、
    ///    原样返回 false（保持默认值）。
    bool autoFitMaxEdgeLength();

    /// 按当前输入数据估算"合理"的等高线间距（mm；0 = 数据不足/无高差，估不出来）。
    ///
    /// 直接用等高线提取走的那套自动规则 `autoContourInterval()`：
    ///     间距 = 高差 / 30 之后取 1 / 2 / 5 × 10^k 档
    /// 例如高差 342 m ⇒ 10 m（≈34 条等高线）；高差 4138 m ⇒ 100 m（≈41 条）。
    /// 高差取自 Points + BreaklinePoints + HolePoints（断线顶点也带高程）。
    /// **只计算、不写属性**。
    ///
    /// 为什么需要它：`loadXYZ()` 早先对"绝对长度参数"统一按文件单位比例换算，米制文件
    /// 会把出厂默认的 2500 mm 变成 2 500 000 mm = **2500 m** —— 在几百米高差的地形上
    /// 等于一条等高线都不出（2026-09-22 用户反馈）。间距应随**数据高差**走，而不是随
    /// 坐标单位走。
    double suggestContourInterval() const;

    /// 导入数据后调用：若 ContourInterval 仍是**出厂默认值**（2500 mm）就替换为
    /// suggestContourInterval() 的结果并同步防抖去重值，返回是否真的改过；
    /// 用户改过（含显式设 0 = 自动）就保持不动。
    bool autoFitContourInterval();

    /// 实际用于提取等高线的间距（mm；0 = 还没提取过）。
    /// `ContourInterval > 0` 时就是它，否则是自动算出的那个值 —— 主/次判定要用
    /// （`ContourInterval = 0`（自动）时拿不到真实间距）。**不是属性**（用户口径：
    /// 不需要额外属性），值经 `info()["EffectiveContourInterval"]` 暴露给脚本。
    double effectiveContourInterval() const;
    /// 由 `extractContours()` 写入（提取时解析出的实际间距）
    void setEffectiveContourInterval(double mm);

    /// 计曲线（主曲线）间距（mm；0 = 现在无法判定主次）。
    /// **内置规则**：`5 × 有效等高线间距`（图式惯例：每 5 条首曲线一根计曲线），
    /// 不做成属性（用户口径"不需要额外属性"）。有效间距未就绪时退回 `ContourInterval`。
    double majorContourInterval() const;

    /// 判定某条等高线（用它的高程 z）是不是**计曲线**。
    /// 级别 = `z / majorContourInterval()`（基准是库的 conReg = 0），
    /// 容差 = 半个首曲线间距换算成"级别"单位；没有线落在主高程上时返回 false。
    /// **例外**：数据**最高一级**也算计曲线（见 setTopContourLevel）。
    bool isMajorContourLevel(double z) const;

    /// 最高一级等高线的**级别高程**（mm；0 = 数据不足）。
    ///
    /// 为什么需要这个例外：主高程是"主间距的整数倍"，而数据最高处那条线往往不是
    /// ——例如间距 2.5 m、主间距 12.5 m，数据最高 780 m ⇒ 775 m 是计曲线、**780 m 不是**
    /// ⇒ 整幅图最高处一条加粗的都没有（用户 2026-09-22："最高处等高线是没有加粗的"）。
    /// 所以把最高一级也当计曲线（加粗 + 注记都走同一个判定）。
    ///
    /// ⚠️ **必须惰性现算**：文档从磁盘打开时 `ContourPoints` 是存档数据，
    /// `extractContours()` 不会再跑 ⇒ 只靠提取时写缓存会导致"重开文档后最高一级又变回
    /// 首曲线"（实测踩过）。
    double topContourLevel() const;
    /// 提取等高线后直接写入缓存（省一次扫描）
    void setTopContourLevel(double mm)
    {
        m_topContourLevelZ = mm > 0.0 ? mm : 0.0;
        m_bTopLevelValid = true;
    }

    // ------------------------------------------------------------------
    // Python / 脚本接口（对应 FeatureDTMPyImp.cpp 中导出的同名方法）
    // ------------------------------------------------------------------

    /// 是否有可用的 TIN 内存缓存（文档重开后缓存为空，需先 buildTIN）。
    bool hasTinCache() const { return m_tinCache != nullptr; }

    /// 保证有可用的 TIN 缓存：已有缓存直接 true；没有但属性里存有输入
    /// （Points 散点 / BreaklinePoints 硬断线）就按属性重建一次并返回结果；
    /// 连输入都没有才返回 false。
    /// 用途：TIN 缓存是内存态、**不落盘** ⇒ 重开文档后所有依赖缓存的操作
    /// （土方/合并/边坡线/挖孔/裁剪/断面/坡度/查询…）都需要先建网。
    /// GUI 命令在动手前调用本方法，做到"打开存档文档即可用"，不必先跑 Python。
    bool ensureTinCache();

    /// 按"各折线顶点首尾相接拼接 + 每折线顶点数"的约定拆分折线属性。
    /// （Breaklines / Holes / VoidLines 三者共用同一约定；长度不合法时安全截断）
    static std::vector<std::vector<Base::Vector3d>> splitPolylines(
        const std::vector<Base::Vector3d>& flat,
        const std::vector<long>& sizes);

    /// 写入挖孔折线（自动闭合首尾；空列表 = 清除孔洞）。写入后需 buildTIN() 生效。
    bool setHoles(const std::vector<std::vector<Base::Vector3d>>& holes);
    /// 读取当前挖孔折线（解析 Holes/HolePoints 属性）
    std::vector<std::vector<Base::Vector3d>> holesFromProperties() const;
    /// 读取从 TIN 提取到的孔洞边界折线（解析 VoidLines/VoidPoints 属性）
    std::vector<std::vector<Base::Vector3d>> voidBoundaries() const;

    /// 在缓存的 TIN 上做 (x, y) -> 高程插值。
    /// \param z        输出：插值高程
    /// \param drapeFlag 输出：0=在 TIN 外，1=在 TIN 内，2=在 void 内，3=在边/点上
    /// \return 缓存有效且查询成功
    bool drape(double x, double y, double& z, long& drapeFlag) const;

    /// 在缓存的 TIN 上做 (x, y) -> 高程 + 坡度/坡向属性查询。
    /// 与 drape() 的差别：额外返回所在三角形的坡度(度)/坡率(%)/坡向(度)/三角形高度。
    /// 注意：这些属性仅在查询点严格落在三角形内部(drapeFlag=1)时才被库填充。
    bool queryPoint(double x,
                    double y,
                    double& z,
                    long& drapeFlag,
                    double& slopeDeg,
                    double& slopePct,
                    double& aspect,
                    double& height) const;

    /// 库侧统计（对象层 bcdtmUtility_getStatisticsDtmObject 的裁剪版），
    /// 用于核对"特征是否登记成功"（孔/岛/断线计数）与库内点数/三角形数。
    struct DtmStats
    {
        long state = 0;           ///< 库状态（3 = TIN）
        long numPoints = 0;       ///< 库内点数（含孔内残留点）
        long numTriangles = 0;    ///< 库内三角形数（含 void 三角形）
        long numDtmFeatures = 0;  ///< 特征总数
        long numBreaks = 0;       ///< 断线特征数
        long numContours = 0;     ///< 等高线特征数
        long numVoids = 0;        ///< 挖孔特征数（DTMF_VOID）
        long numIslands = 0;      ///< 岛特征数
        long numHoles = 0;        ///< 洞特征数
        long memSize = 0;         ///< 库内占用内存
    };

    /// 读取库侧统计；无缓存返回 false。
    bool libStats(DtmStats& out) const;

    /// 折线贴合采样点：x/y/z + 库给出的 drapeType
    /// （0=在 TIN 外，1=三角形内，2=在断线上，3=在断三角形边上，4=在 void 内，
    ///   5=在三角形顶点上，6=在三角形边上）
    struct DrapePoint
    {
        double x = 0.0;
        double y = 0.0;
        double z = 0.0;
        long type = 0;
    };

    /// 把另一个 DTM 曲面合并进本对象（对象层 `bcdtmMerge_dtmObjects`）。
    /// \param other        要并入的另一个 FeatureDTM（需已 buildTIN()）；
    ///                     **不会被修改**（实测：合并只改第 1 个参数）
    /// \param internalFlag 0 = 自动判定（推荐；内部用 `bcdtmMerge_checkTinsIntersectDtmObject`
    ///                     求值）、1 = other 完全在本曲面内、2 = 部分内外
    /// \return 成功时用合并结果替换内部缓存，并刷新全部输出属性
    /// 实现先克隆本对象的缓存再合并（库会就地改第 1 个参数），因此**失败不影响现有数据**。
    /// 需两个对象都有 TIN 缓存。
    bool mergeTIN(const FeatureDTM* other, long internalFlag = 0);

    /// 逐三角形坡度分析（对象层 `bcdtmTheme_loadTriangleAttributesDtmObject`）。
    /// 库对每个有效三角形（已排除 void）回调一次，给出质心与 (坡度°, 坡率%, 坡向°)，
    /// 写入只读属性 TriangleCentroids / TriangleSlopes / TriangleSlopePercents /
    /// TriangleAspects。坡度/坡向的定义与 drape()/queryPoint() 完全一致。
    /// \return 有效三角形数；<0 表示失败（无 TIN 缓存或库报错）
    long triangleAttributes();

    /// 投影面积 / 展开坡面面积。
    /// 逐三角形累加：`flatArea` = 各有效三角形**水平投影面积**之和；
    /// `slopeArea` = 把每个三角形先按坡向绕 Z、再按坡度绕 Y 旋转到水平后求得的
    /// 面积之和（**展开坡面面积**），恒 >= flatArea。
    /// 实现走 **TIN 层** `bcdtmSlope_calculateSlopeAreaTinObject(loadOption=FALSE)`，
    /// 先用 `bcdtmGeopak_copyDtmObjectToTinObject` 拷一个 TIN 副本、算完销毁；
    /// **刻意不用对象层版本**：后者 `*numSlopePolygonsP` 恒为 0（库缺陷，权威源码同样如此），
    /// 其内部 malloc 出的多边形出参数组既拿不到个数也无法安全释放。
    /// \param polygon 限定计算范围（空 = 整个 TIN 的凸包）；内部会补显式闭合
    /// \return 成功与否（失败时两个面积均为 0）
    bool slopeAreas(const std::vector<Base::Vector3d>& polygon,
                    double& flatArea,
                    double& slopeArea);

    /// 与另一个已建网曲面之间的边坡线（对象层
    /// `bcdtmInterruptLoad_slopeLinesBetweenDtmObjects`），每段 2 点
    /// （起点在高程高的一侧、终点在低的一侧），写入 SlopeLinePoints/SlopeLines。
    /// \param other         另一块曲面（需已 buildTIN()），只读、不被修改
    /// \param majorInterval 主坡线间隔（>0，必填）
    /// \param minorInterval 次坡线间隔（<=0 或 > majorInterval 时库按 majorInterval 处理）
    /// \return 线段数；<0 表示失败
    long slopeLinesFrom(const FeatureDTM* other, double majorInterval, double minorInterval);

    /// 沿一条折线做断面采样（对象层 `drapeLine`，库内部按地形自适应加密）。
    /// 结果写入只读属性 SectionPoints（采样点）/ SectionLines（一段，值=采样点数）/
    /// SectionTypes（每点 drapeType：0=在 TIN 外、1=三角形内、2=断线上、4=void 内…）。
    /// \param polyline 断面线顶点（世界单位 mm，至少 2 点；输入 Z 被忽略，采样贴在 TIN 上）
    /// \return 采样点数；<0 表示失败（无 TIN 缓存或库报错）
    /// ⚠️ 每次调用**覆盖**上一次结果：要保留多条断面请在调用后取走属性值。
    long sectionAlong(const std::vector<Base::Vector3d>& polyline);

    /// 与另一个 DTM 曲面之间的挖填方（典型用法：本方 = 地面，other = 设计面）。
    /// \param other  作为对照曲面的另一个 FeatureDTM（需已 buildTIN()）
    /// \param cut    本方高于 other 的体积（挖方）
    /// \param fill   本方低于 other 的体积（填方）
    /// \param balance cut - fill
    /// \param area   XY 投影面积
    /// 需两个对象都有 TIN 缓存；实测（笔记 §14.4）：整体平移 10 m 的设计面得到
    /// 体积 = 面积 × 10 m，极性为"地面在下方 ⇒ 全填方"。
    /// 挖填方分层区间（对应库 `VOLRANGETAB{Low,High,Cut,Fill}`，`dtmdefs.h:286`）：
    /// 入参给 low/high（高程区间），出参回填该层的 cut/fill。
    /// 用于**基坑分层开挖**与**道路分层借方/结构层**统计。
    struct VolumeBand
    {
        double low = 0.0;
        double high = 0.0;
        double cut = 0.0;
        double fill = 0.0;
    };

    bool volumeToSurface(const FeatureDTM* other,
                         double& cut,
                         double& fill,
                         double& balance,
                         double& area,
                         const std::vector<Base::Vector3d>& polygon = {},
                         std::vector<VolumeBand>* bands = nullptr) const;

    /// 把折线贴合到缓存的 TIN 上（纵/横断面采样）。
    /// \param points 折线顶点（世界单位 mm，至少 2 个点）
    /// \param out    输出采样点（含库给出的 drapeType，见 DrapePoint 注释）
    /// 需先 buildTIN()。
    bool drapeLine(const std::vector<Base::Vector3d>& points,
                   std::vector<DrapePoint>& out) const;

    /// 用多边形裁剪缓存的 TIN（对象层 clone+clip，源三角网不被修改）。
    /// \param polygon    闭合边界（世界单位 mm）；内部自动补首点闭合，少于 3 点非法
    /// \param keepInside true  保留多边形内部（库 DTM_EXTERNAL，只保留红线范围内）
    ///                   false 保留外部、把内部挖成 void（库 DTM_INTERNAL）
    /// \return 成功时用裁剪结果替换内部缓存，并刷新全部输出属性
    /// 需先 buildTIN()（缓存是内存态，文档重开后需重建）。
    bool clipToPolygon(const std::vector<Base::Vector3d>& polygon, bool keepInside);

    /// 在缓存 TIN 上按多边形挖孔（不重建三角网）：等价 clipToPolygon(polygon, false)。
    bool cutHole(const std::vector<Base::Vector3d>& polygon);

    /// 计算缓存 TIN 到指定设计高程的挖填方（棱柱法，体积/面积用世界单位）。
    /// 实测符号约定（见 doc/DTM_LIBRARY_NOTES.md §14.2）：
    ///   cut     = 高于设计面的体积（要挖掉的方量）
    ///   fill    = 低于设计面的体积（要填的方量）
    ///   balance = cut - fill
    ///   area    = XY 投影面积
    /// \param polygon 限定计算范围（空 = 全凸包）；内部补显式闭合。**基坑按红线算量**即用此参数。
    /// \param bands   非空时按这些高程区间**分层**回填 `cut/fill`（库语义：先清零再累加）
    bool volumeToPlane(double elevation,
                       double& cut,
                       double& fill,
                       double& balance,
                       double& area,
                       const std::vector<Base::Vector3d>& polygon = {},
                       std::vector<VolumeBand>* bands = nullptr);

    /// 单点积水盆地分析（对象层 `bcdtmDrainage_determineLowPointPondAboutPointDtmObject`）：
    /// 从 (x,y) 沿地形下溯到低点，给出该盆地的水面高程 / 最大水深 / 积水面积 / 积水量。
    /// \param falseLowDepth > 0 时把起伏小于该值的"假低点"也连起来（**基坑/路基积水**分析常用）
    /// \param determined    出：是否判定出盆地
    /// \return 失败（无缓存或库报错）返回 false；判定不出盆地时 determined=false、其余为 0
    bool pondAt(double x,
                double y,
                double falseLowDepth,
                long& determined,
                double& elevation,
                double& depth,
                double& area,
                double& volume) const;

    void onChanged(const App::Property* prop) override;
    /// 文档恢复完成后的**一次性旧格式迁移**：`Triangles` 的类型名由
    /// `App::PropertyIntegerList` 升级为 `SWDTM::PropertyIndexList`，而
    /// `PropertyContainer::Restore()` 是**按类型名严格相等**决定读不读的，所以旧文档里
    /// 那段内联索引会被跳过（打开后几何为空）。这里用已保存的输入重算一次补回来，
    /// 另存即为新格式，之后不再触发。
    void onDocumentRestored() override;

    PyObject* getPyObject() override;
    unsigned int getMemSize() const override;
    const char* getViewProviderName() const override;

    /// 是否正处于成批写入属性阶段（buildTIN 置位）。
    /// ViewProviderDTM::updateData 据此跳过中间的全量场景重建，
    /// 写入结束 touch 后只重建一次。
    bool isBulkWriting() const { return m_bBulkWriting; }
    void setBulkWriting(bool on) { m_bBulkWriting = on; }

protected:
    App::DocumentObjectExecReturn* execute() override;

private:
    bool m_bRebuildingContours = false;  ///< 防止 ContourInterval 变化触发重建时的递归
    bool m_bBulkWriting = false;          ///< buildTIN 成批写属性期间为 true
    /// 最近一次 buildTIN 生成的 DTM 对象（BC_DTM_OBJ*，对象层）缓存，
    /// 用 void* 以避开 DTM 库头文件。等高线间隔修改只影响等高线提取、不影响
    /// 三角网，可直接在此缓存对象上重新提取等高线，避免每次改动都重新 Delaunay
    /// 全量重建（改间隔卡顿主因）。成功 buildTIN 后替换；对象析构时销毁。
    void* m_tinCache = nullptr;

    /// 释放缓存的 TIN 对象（若存在）
    void clearTinCache();

    /// 是否有足够的 TIN 输入数据（散点 >=3 或断线折线顶点合计 >=3）
    bool hasTinInput() const;
    /// 估算"参与三角化的顶点数 + 平均点间距(mm)"（散点 + 断线顶点 + 挖孔顶点一起
    /// 统计，理由见 suggestMaxEdgeLength() 注释）。顶点太少（< 16）或 XY 包围盒
    /// 退化成一条线时返回 false。
    /// ⚠️ 统计时**必须跳过 VectorList 属性的默认值**（长度 1、值为 (0,0,0)）：没挖孔
    /// 时 HolePoints 就是这个值，照单全收会把大坐标数据的包围盒撑成"整幅图"
    /// （实测建议值 30 m -> 1000 m，等于不生效）。
    bool spacingEstimate(long& numPoints, double& spacingMM) const;
    /// 估算"数据高差 + 建议等高线间距(mm)"（同样跳过 VectorList 的属性默认值）；
    /// 顶点太少或高差为 0（纯平面）时返回 false。
    bool contourIntervalEstimate(double& reliefMM, double& suggestedMM) const;
    /// 是否配置了挖孔折线
    bool hasHolesInput() const;
    /// 相应后处理数据是否已保存在属性里（生成时开关关闭会被跳过；
    /// 之后把开关打开时据此触发按需补算，避免对超大 TIN 无条件计算）。
    bool hasContoursData() const;
    /// 最近一次等高线提取实际用的间距（mm；0 = 还没提取过）。
    /// 不是属性：只服务主/次判定与 info()（见 effectiveContourInterval()）。
    double m_effectiveContourInterval = 0.0;

    /// 最高一级等高线的级别高程缓存（mm）。见 topContourLevel()：`m_bTopLevelValid`
    /// 为 false 时按当前 ContourPoints 现算一次；ContourPoints 变化时置回 false。
    mutable double m_topContourLevelZ = 0.0;  // mutable：topContourLevel() 是 const，惰性写入
    mutable bool m_bTopLevelValid = false;

public:
    /// ContourPoints 变化时让最高一级缓存失效（onChanged 调用）
    void invalidateTopContourLevel() { m_bTopLevelValid = false; }

private:

    /// 属性面板连续输入防抖（如 MaxEdgeLength 输入 2500 时不会依次执行
    /// 2/25/250/2500，而是停止输入后才重建一次）。
    /// 两项重建需求分开记录、可叠加：同一防抖窗口内先改 EdgeMethod/
    /// MaxEdgeLength 再改 ContourInterval（或反之）时，超时后按最新属性值
    /// 一并决策，避免后一次排队覆盖前一次导致重建被吞掉。
    bool m_bNeedTinRebuild = false;     ///< 需整树重建（EdgeMethod/MaxEdgeLength 变化；无缓存时也含应用 ContourInterval）
    bool m_bNeedContourExtract = false; ///< 需在缓存 TIN 上增量重提等高线（ContourInterval 变化）
    QTimer* m_debounceTimer = nullptr;
    /// 最近一次用于 TIN 重建的参数，避免改回原值时做无意义重建
    std::string m_lastEdgeMethod;
    double m_lastMaxEdgeLength = -1.0;
    /// 最近一次用于等高线提取的间隔
    double m_lastContourInterval = -1.0;

    void startDebounce(bool needTin, bool needContour);
    void onDebounceTimeout();
    /// 文档载入/undo-redo 恢复期间属性逐声写回。恢复期抑制参数防抖排队与按需
    /// 补算（避免恢复中途/完成后做无意义重算）；显示重建的合并由 ViewProvider
    /// 负责（恢复期跳过 + finishRestoring 收尾，undo/redo 走批尾定时器）。
    /// 当前是否处于文档载入恢复或 undo/redo 恢复中
    bool inRestoreOrUndo() const;
};

}  // namespace SWDTM

#endif  // SWDTM_FEATUREDTM_H
