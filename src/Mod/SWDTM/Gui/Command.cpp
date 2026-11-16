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

#include <App/Application.h>
#include <App/Document.h>
#include <App/DocumentObject.h>
#include <App/PropertyGeo.h>
#include <App/PropertyStandard.h>
#include <Base/Console.h>
#include <Base/Vector3D.h>
#include <Gui/Application.h>
#include <Gui/Command.h>
#include <Gui/MainWindow.h>
#include <Gui/Selection/Selection.h>
#include <Gui/ViewProvider.h>

// 读取 DWGLineGroup.DWGSourceShape (OCC 几何)还原等高线折线
#include <Mod/Part/App/PropertyTopoShape.h>
// 折线提取的唯一实现（App 侧）：Python 接口 FeatureDTM.layerPolylines() 与
// 本文件的 collectContainerContourPolylines() 转发共用同一份代码
#include <Mod/SWDTM/App/LayerPolylines.h>

#include <BRep_Tool.hxx>
#include <Geom_Curve.hxx>
#include <Geom_Line.hxx>
#include <Standard_Type.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Shape.hxx>
#include <gp_Pnt.hxx>

#include <QAbstractItemView>
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QGroupBox>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QStringList>
#include <QVBoxLayout>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <map>
#include <unordered_map>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <chrono>

#include "../App/DTMTest.h"
#include "../App/FeatureDTM.h"
#include "ViewProviderDTM.h"


//++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++

//===========================================================================
// CmdSWDTMTest THIS IS JUST A TEST COMMAND
//===========================================================================
DEF_STD_CMD(CmdSWDTMTest)

CmdSWDTMTest::CmdSWDTMTest()
    : Command("SWDTM_Test")
{
    sAppModule = "SWDTM";
    sGroup = QT_TR_NOOP("SWDTM");
    sMenuText = QT_TR_NOOP("Hello");
    sToolTipText = QT_TR_NOOP("SWDTM Test function");
    sWhatsThis = "SWDTM_Test";
    sStatusTip = QT_TR_NOOP("SWDTM Test function");
    sPixmap = "SWDTM_Test";
    sAccel = "CTRL+H";
}

void CmdSWDTMTest::activated(int)
{
    // 调用 App 模块导出的 test()，运行 DTM 算法库示例（TIN 构建 + 插值查询）
    SWDTM::test();
}


//===========================================================================
// CmdSWDTMCreateDTM 创建 DTM 三角网特征
//===========================================================================
DEF_STD_CMD(CmdSWDTMCreateDTM)

CmdSWDTMCreateDTM::CmdSWDTMCreateDTM()
    : Command("SWDTM_CreateDTM")
{
    sAppModule = "SWDTM";
    sGroup = QT_TR_NOOP("SWDTM");
    sMenuText = QT_TR_NOOP("Create DTM");
    sToolTipText = QT_TR_NOOP("Create a DTM (TIN) object from scatter points");
    sWhatsThis = "SWDTM_CreateDTM";
    sStatusTip = QT_TR_NOOP("Create a DTM (TIN) object from scatter points");
    sPixmap = "SWDTM_CreateDTM";
}

// 示例数据目录：PowerCivilV8i dtm_source_standalone/data（Matterhorn 地形）。
// 路径含中文字符（"源码"），源码文件按 UTF-8 保存，此处用 \x 十六进制
// 转义写出对应 UTF-8 字节，避免依赖 /utf-8 编译选项造成乱码。
static const char* kMatterhornXyz =
    "D:\\SourceCode Research\\SourceCode Research\\PowerCivilV8i"
    "\xE6\xBA\x90\xE7\xA0\x81"
    "\\Civil\\bclib\\dtm_source_standalone\\data\\matterhorn.xyz";
static const char* kMatterhornTex =
    "D:\\SourceCode Research\\SourceCode Research\\PowerCivilV8i"
    "\xE6\xBA\x90\xE7\xA0\x81"
    "\\Civil\\bclib\\dtm_source_standalone\\data\\matterhorn_tex.png";

void CmdSWDTMCreateDTM::activated(int)
{
    App::Document* doc = App::GetApplication().getActiveDocument();
    if (!doc) {
        doc = App::GetApplication().newDocument("SWDTMDoc");
    }

    auto* feat = doc->addObject<SWDTM::FeatureDTM>("DTM");
    if (!feat) {
        Base::Console().error("CmdSWDTMCreateDTM: failed to create FeatureDTM\n");
        return;
    }

    // 加载 Matterhorn 示例地形点云并构建 TIN（内部提取三角网/边/等高线）。
    // 贴图渲染默认关闭（EnableTexture 出厂为 false），本示例命令显式打开以演示
    // 正射影像贴图能力；用户可在属性面板随时关掉。
    feat->TextureFile.setValue(kMatterhornTex);
    feat->EnableTexture.setValue(true);
    if (!feat->loadXYZ(kMatterhornXyz)) {
        Base::Console().error("CmdSWDTMCreateDTM: loadXYZ failed: %s\n", kMatterhornXyz);
        return;
    }

    doc->recompute();
    Gui::Command::updateActive();

    // 使新对象在树中可见并更新视图
    auto* vp = Gui::Application::Instance->getViewProvider(feat);
    if (vp) {
        vp->show();
    }
}

//===========================================================================
// CmdSWDTMTextLayerDTM 从导入 DWG 的文字图层生成 DTM(TIN)
//
// 数据来源约定(与 SWDWG 模块一致,仅通过属性系统读取,不链接 SWDWG 库):
//   SWDWG::DWGText 对象含 Layer / Position / LabelText / EntityKind
//   - 点 XY = Position(x,y)                  (DWG 世界坐标)
//   - 高程 Z = 文字内容解析出的数字          (典型"高程点注记"层)
//   - 内容无法解析为数字的文字自动跳过
// 生成物: SWDTM::FeatureDTM, 输入散点同时写回 Points 供参数变更重建。
//===========================================================================
namespace
{

bool isSwdwgTextObject(const App::DocumentObject* o)
{
    if (!o) {
        return false;
    }
    // Type::getName() returns a std::string_view since FreeCAD 27.
    const std::string tn(o->getTypeId().getName());
    return tn == "SWDWG::DWGText";
}

// 等高线: DWG 线实体导入后统一归入 SWDWG::DWGLineGroup(按图层+颜色+线型分组),
// 每条折线的原始几何(OCC 边)在 DWGSourceShape 属性里,顶点 XYZ 均保留。
//
// 线对象判断与字符串属性读取都**复用 App 侧那一份**，不再各写一份：
//   SWDTM::isDwgLineGroupObject()（App/LayerPolylines.h）
//   SWDTM::objectStringProperty() （App/LayerPolylines.h）

//! 文档里的一个"图层容器"（一个图层 = 一棵子树）。
//!
//! SWDWG 现在按 App::Part 组织导入树（不再是 Group）：
//!     DWG(Part) -> "图层: <name>"(Part) -> "<kind>"(Part) -> 线 / 文字对象
//! 旧文件里同样的树由 App::DocumentObjectGroup 组成。这里沿 Group 成员**递归**
//! 下钻，把"子树里只含单一图层"的容器识别为一个图层 —— 图层归属由容器表达，
//! 不再靠"全文档平铺 + Layer 属性字符串匹配"。
struct LayerContainer
{
    App::DocumentObject* container = nullptr;  // 容器对象（Part / Group，或单个数据对象）
    std::vector<std::string> layers;           // 子树里出现过的图层名（首现顺序）
    int lines = 0;                             // 子树里的 DWGLineGroup 数
    int texts = 0;                             // 子树里的 DWGText 数

    const std::string& layer() const { return layers.front(); }
};

//! 子树的 DWG 统计（图层名集合 + 线 / 文字计数）。
struct SubtreeStat
{
    std::vector<std::string> layers;  // 子树里出现过的图层名（首现顺序）
    int lines = 0;
    int texts = 0;

    void addLayer(const std::string& name)
    {
        if (std::find(layers.begin(), layers.end(), name) == layers.end()) {
            layers.push_back(name);
        }
    }
};

//! 对象属于哪个图层（没有 Layer 属性或为空 -> "(no layer)"）。
std::string objectLayer(App::DocumentObject* o)
{
    std::string layer = SWDTM::objectStringProperty(o, "Layer");
    return layer.empty() ? std::string("(no layer)") : layer;
}

//! 自底向上算子树统计，并把"最外层单图层容器"写进 byLayer。
//!
//! **每个对象只真正计算一次**：结果进 stats 缓存，重复到达直接命中。
//! 这一点是必须的 —— doc->getObjects() 并不保证父先于子，若靠"边递归边收集
//! 父集合"来判断顶层入口，子对象会先被当成顶层完整递归一遍、父再递归一遍，
//! 同一批节点被访问 depth 次（O(N × 深度)），大图纸上仅这一步就能把图层列表
//! 拖慢数倍。
//!
//! "最外层"也顺手得到了：父的合并一定晚于子完成，所以同一图层谁后写谁在外层，
//! 直接覆盖即可，不需要第二遍自上而下的挑选。
SubtreeStat computeSubtreeStat(
    App::DocumentObject* o,
    std::unordered_map<const App::DocumentObject*, SubtreeStat>& stats,
    std::map<std::string, LayerContainer>& byLayer)
{
    SubtreeStat stat;
    if (!o) {
        return stat;
    }
    const auto cached = stats.find(o);
    if (cached != stats.end()) {
        return cached->second;
    }

    if (isSwdwgTextObject(o)) {
        ++stat.texts;
        stat.addLayer(objectLayer(o));
    }
    else if (SWDTM::isDwgLineGroupObject(o)) {
        ++stat.lines;
        stat.addLayer(objectLayer(o));
    }
    else {
        for (App::DocumentObject* child : SWDTM::groupMembers(o)) {
            const SubtreeStat sub = computeSubtreeStat(child, stats, byLayer);
            stat.lines += sub.lines;
            stat.texts += sub.texts;
            for (const std::string& layer : sub.layers) {
                stat.addLayer(layer);
            }
        }
    }
    stats.emplace(o, stat);

    if (stat.layers.size() == 1 && (stat.lines > 0 || stat.texts > 0)) {
        // 本子树只含单一图层 -> 它代表该图层。更外层的同图层容器会在之后完成
        // 并覆盖这一条，所以最终留下的是最外层那个；平铺的数据对象（没有容器）
        // 也在这里自动成为它自己的图层入口。
        LayerContainer& lc = byLayer[stat.layers.front()];
        lc.container = o;
        lc.layers = stat.layers;
        lc.lines = stat.lines;
        lc.texts = stat.texts;
    }
    return stat;
}

//! 文档里的全部图层容器：一遍自底向上统计（带缓存），整体 O(N)。
std::vector<LayerContainer> scanLayerContainers(App::Document* doc)
{
    std::vector<LayerContainer> out;
    if (!doc) {
        return out;
    }
    std::unordered_map<const App::DocumentObject*, SubtreeStat> stats;
    std::map<std::string, LayerContainer> byLayer;
    for (App::DocumentObject* o : doc->getObjects()) {
        computeSubtreeStat(o, stats, byLayer);
    }
    out.reserve(byLayer.size());
    for (auto& entry : byLayer) {
        out.push_back(std::move(entry.second));
    }
    return out;
}

std::string trimCopy(const std::string& s)
{
    const std::size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) {
        return std::string();
    }
    const std::size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

//! 文字对象的首个非空行文本(LabelText 是逐行列表)。
std::string textFirstLine(App::DocumentObject* o)
{
    App::Property* p = o ? o->getPropertyByName("LabelText") : nullptr;
    if (!p || !p->isDerivedFrom(App::PropertyStringList::getClassTypeId())) {
        return std::string();
    }
    const std::vector<std::string>& lines =
        static_cast<App::PropertyStringList*>(p)->getValues();
    for (const std::string& ln : lines) {
        const std::string t = trimCopy(ln);
        if (!t.empty()) {
            return t;
        }
    }
    return std::string();
}

//! 整串必须可解析为一个数字(允许 +/- 与小数点),否则返回 false。
bool parseElevationText(const std::string& text, double& out)
{
    const char* p = text.c_str();
    char* end = nullptr;
    out = std::strtod(p, &end);
    if (end == p) {
        return false;
    }
    while (*end == ' ' || *end == '\t') {
        ++end;
    }
    return *end == '\0';
}

//! 递归收集容器子树里的 DWGText 对象。
void collectSubtreeTexts(App::DocumentObject* o,
                         std::vector<App::DocumentObject*>& out)
{
    if (!o) {
        return;
    }
    if (isSwdwgTextObject(o)) {
        out.push_back(o);
        return;
    }
    for (App::DocumentObject* child : SWDTM::groupMembers(o)) {
        collectSubtreeTexts(child, out);
    }
}

//! 收集一个**图层容器**下全部可解析文字为三维散点,并做 XY 去重。
//! \param mmPerUnit 源坐标换算到 FreeCAD 内部长度(mm)的系数,默认 1(1:1)。
//! \param total     该容器里文字对象总数
//! \param nonNumeric 内容不是数字被跳过的文字数
//! \param duplicates XY 近似重复被剔除的点数
//! \return 去重后最终点数(= outPts.size())
int collectContainerTextPoints(App::DocumentObject* container, double mmPerUnit,
                               std::vector<Base::Vector3d>& outPts, int& total,
                               int& nonNumeric, int& duplicates)
{
    total = 0;
    nonNumeric = 0;
    duplicates = 0;
    outPts.clear();

    std::vector<App::DocumentObject*> texts;
    collectSubtreeTexts(container, texts);

    const double kXyTol = 1e-4;  // XY 去重容差(源单位,0.1 mm)
    std::vector<Base::Vector3d> raw;
    for (App::DocumentObject* o : texts) {
        ++total;

        App::Property* pp = o->getPropertyByName("Position");
        if (!pp || !pp->isDerivedFrom(App::PropertyVector::getClassTypeId())) {
            continue;
        }
        const Base::Vector3d pos =
            static_cast<App::PropertyVector*>(pp)->getValue();
        double z = 0.0;
        if (!parseElevationText(textFirstLine(o), z)) {
            ++nonNumeric;
            continue;
        }
        raw.emplace_back(pos.x, pos.y, z);
    }

    // 先在源坐标系下去重(容差语义相对源单位稳定)
    std::set<std::pair<long long, long long>> seen;
    for (const Base::Vector3d& p : raw) {
        const long long ix =
            static_cast<long long>(std::llround(p.x / kXyTol));
        const long long iy =
            static_cast<long long>(std::llround(p.y / kXyTol));
        if (!seen.insert({ix, iy}).second) {
            ++duplicates;
            continue;
        }
        // 再统一换算到 FreeCAD 内部长度(mm):地形图通常以米为单位。
        outPts.emplace_back(p.x * mmPerUnit, p.y * mmPerUnit,
                            p.z * mmPerUnit);
    }
    return static_cast<int>(outPts.size());
}

//! 文档里是否含 DWG 导入的数据对象(文字/线对象),这类文档只能当"参考",
//! 不能当地形目标文档。
bool docIsDwgReferenceDoc(App::Document* d)
{
    if (!d) {
        return false;
    }
    for (App::DocumentObject* o : d->getObjects()) {
        if (isSwdwgTextObject(o) || SWDTM::isDwgLineGroupObject(o)) {
            return true;
        }
    }
    return false;
}

//! 已打开、且含 DWG 文字对象或线对象(等高线)的文档,可作为参考来源。
struct RefDocInfo
{
    App::Document* doc;
    int texts;   // SWDWG::DWGText 个数
    int lines;   // SWDWG::DWGLineGroup 个数
};
std::vector<RefDocInfo> scanDwgRefDocs()
{
    std::vector<RefDocInfo> result;
    for (App::Document* d : App::GetApplication().getDocuments()) {
        int nText = 0;
        int nLine = 0;
        for (App::DocumentObject* o : d->getObjects()) {
            if (isSwdwgTextObject(o)) {
                ++nText;
            }
            else if (SWDTM::isDwgLineGroupObject(o)) {
                ++nLine;
            }
        }
        if (nText > 0 || nLine > 0) {
            result.push_back({d, nText, nLine});
        }
    }
    return result;
}

// 等高线折线提取（把 DWGSourceShape 里的离散边按端点坐标串成连续折线，还原每条
// DWG 多段线/样条的顶点顺序）已上移到 App 侧 App/LayerPolylines.cpp —— 见下方
// collectContainerContourPolylines() 的转发，以及 Python 接口 FeatureDTM.layerPolylines()。

// OCC 边的采样（sampleEdgePoints）与端点串链（ContourChainBuilder）在 App 侧
// App/LayerPolylines.cpp：Python 接口 FeatureDTM.layerPolylines() 与
// 本文件的 collectContainerContourPolylines() 转发用的是同一份实现。

//! 收集一个**图层容器**下全部 DWGLineGroup 的等高线折线(3D 多段线顶点自带 Z),换算为 mm。
//!
//! 实现统一到 App 侧 `SWDTM::collectContainerPolylines()`（`App/LayerPolylines.cpp`）
//! —— Python 接口 `FeatureDTM.layerPolylines()` 传容器时用的是**同一份代码**，这里只做
//! 转发，避免"对话框提取"与"脚本提取"两套串链逻辑各自漂移。
//!
//! \param container 图层容器（沿 Group 成员递归取其下全部线对象）
//! \param mmPerUnit 源坐标换算到 FreeCAD 内部 mm 的系数
//! \param groupTotal 容器内 DWGLineGroup 对象个数
//! \param groupsWithShape 真正读到了 DWGSourceShape 的组个数
//! \return 最终折线数(= outLines.size())
int collectContainerContourPolylines(App::DocumentObject* container,
                                     double mmPerUnit,
                                     std::vector<std::vector<Base::Vector3d>>& outLines,
                                     int& groupTotal,
                                     int& groupsWithShape)
{
    return SWDTM::collectContainerPolylines(container,
                                            mmPerUnit,
                                            outLines,
                                            groupTotal,
                                            groupsWithShape);
}

// 批量写入十几组大属性(Points/BreaklinePoints/TIN/Triangles/等高线等)期间
// 暂停 ViewProviderDTM 的 updateData 全量场景重建——否则每组 setValues
// 都会同步 buildDisplay() 一次,大模型等于把整棵场景重复构建十几遍。
// 作用域结束(或显式 resume)时计数归零,用最终数据只重建一次。
struct ViewProviderDTMPauseGuard
{
    SWDTMGui::ViewProviderDTM* vp;
    bool active;

    explicit ViewProviderDTMPauseGuard(SWDTMGui::ViewProviderDTM* vp_)
        : vp(vp_), active(vp_ != nullptr)
    {
        if (active) {
            vp->pauseUpdates();
        }
    }
    void resume()
    {
        if (active) {
            vp->resumeUpdates();
            active = false;
        }
    }
    ~ViewProviderDTMPauseGuard() { resume(); }
    ViewProviderDTMPauseGuard(const ViewProviderDTMPauseGuard&) = delete;
    ViewProviderDTMPauseGuard& operator=(const ViewProviderDTMPauseGuard&) = delete;
};

}  // namespace

namespace
{

// 把图层名列表拼成 "a; b; c" 用于日志/对象 Label。
std::string joinLayerNames(const std::vector<std::string>& layers)
{
    std::string out;
    for (const std::string& l : layers) {
        if (!out.empty()) {
            out += "; ";
        }
        out += l;
    }
    return out;
}

//! 统一的选择对话框：一次完成 参考文档 / 文字图层(多选) / 等高线图层(多选)
//! / 源长度单位 / DTM 目标文档 的全部选择，替代原来一串连续弹出的窗口。
//! 不含 Q_OBJECT（无自定义信号/槽，仅用 Qt 自带信号 lambda 连接），故不需要
//! Command.moc。
class TextLayerDtmDialog : public QDialog
{
public:
    struct UnitItem
    {
        const char* label;
        double mmPerUnit;
    };

    TextLayerDtmDialog(const std::vector<RefDocInfo>& refDocs, QWidget* parent)
        : QDialog(parent)
        , m_refs(refDocs)
    {
        setWindowTitle(QObject::tr("Generate DTM from DWG Layers"));
        resize(600, 680);

        auto* root = new QVBoxLayout(this);

        // 1) 参考文档
        auto* refGroup = new QGroupBox(
            QObject::tr("Reference drawing document"), this);
        auto* refLay = new QVBoxLayout(refGroup);
        m_refCombo = new QComboBox(refGroup);
        for (std::size_t i = 0; i < m_refs.size(); ++i) {
            const RefDocInfo& kv = m_refs[i];
            const std::string internal(kv.doc->getName());
            m_refCombo->addItem(
                QStringLiteral("%1  [%2]  (%3 texts, %4 line objects)")
                    .arg(QString::fromUtf8(kv.doc->Label.getValue()))
                    .arg(QString::fromUtf8(internal.c_str()))
                    .arg(kv.texts)
                    .arg(kv.lines),
                static_cast<qlonglong>(i));
        }
        auto* refHint = new QLabel(
            QObject::tr("Used only as a reference drawing; it is left "
                        "untouched."),
            refGroup);
        refHint->setWordWrap(true);
        refLay->addWidget(m_refCombo);
        refLay->addWidget(refHint);
        root->addWidget(refGroup);

        // 2) 文字图层(多选，可空)
        auto* txtGroup = new QGroupBox(
            QObject::tr("Text layers -> DTM spot points (multi-select)"),
            this);
        auto* txtLay = new QVBoxLayout(txtGroup);
        m_textList = new QListWidget(txtGroup);
        m_textList->setSelectionMode(QAbstractItemView::ExtendedSelection);
        m_textList->setToolTip(QObject::tr(
            "The text content of the selected layers must parse as a "
            "number (elevation). Leave empty to skip text spot points."));
        auto* txtHint = new QLabel(
            QObject::tr("Leave empty to skip text spot points."), txtGroup);
        txtHint->setWordWrap(true);
        txtLay->addWidget(m_textList);
        txtLay->addWidget(txtHint);
        root->addWidget(txtGroup);

        // 3) 等高线图层(多选，可空)
        auto* linGroup = new QGroupBox(
            QObject::tr("Contour layers -> breaklines (multi-select)"), this);
        auto* linLay = new QVBoxLayout(linGroup);
        m_contourList = new QListWidget(linGroup);
        m_contourList->setSelectionMode(QAbstractItemView::ExtendedSelection);
        m_contourList->setToolTip(QObject::tr(
            "3D polylines of the selected layers are used as contour "
            "breaklines. Contours are often split across several DWG "
            "layers; select all of them."));
        auto* linHint = new QLabel(
            QObject::tr("Leave empty to skip contour breaklines."), linGroup);
        linHint->setWordWrap(true);
        linLay->addWidget(m_contourList);
        linLay->addWidget(linHint);
        root->addWidget(linGroup);

        // 4) 源长度单位
        auto* unitGroup =
            new QGroupBox(QObject::tr("Source length unit"), this);
        auto* unitLay = new QVBoxLayout(unitGroup);
        m_unitCombo = new QComboBox(unitGroup);
        for (const UnitItem& u : kUnits()) {
            m_unitCombo->addItem(QObject::tr(u.label), u.mmPerUnit);
        }
        m_unitCombo->setCurrentIndex(0);
        auto* unitHint = new QLabel(
            QObject::tr("FreeCAD stores lengths internally in millimetres."),
            unitGroup);
        unitHint->setWordWrap(true);
        unitLay->addWidget(m_unitCombo);
        unitLay->addWidget(unitHint);
        root->addWidget(unitGroup);

        // 5) DTM 目标文档
        auto* tgtGroup = new QGroupBox(
            QObject::tr("Document in which the DTM is created"), this);
        auto* tgtLay = new QVBoxLayout(tgtGroup);
        m_targetCombo = new QComboBox(tgtGroup);
        auto* tgtHint = new QLabel(
            QObject::tr("The DWG reference document itself cannot be the "
                        "target."),
            tgtGroup);
        tgtHint->setWordWrap(true);
        tgtLay->addWidget(m_targetCombo);
        tgtLay->addWidget(tgtHint);
        root->addWidget(tgtGroup);

        auto* buttons = new QDialogButtonBox(
            QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
        connect(buttons, &QDialogButtonBox::accepted, this,
                &TextLayerDtmDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, this,
                &TextLayerDtmDialog::reject);
        root->addWidget(buttons);

        connect(m_refCombo,
                QOverload<int>::of(&QComboBox::currentIndexChanged), this,
                [this](int) { refreshForRef(); });

        // 初始填充（选中默认参考文档）
        if (m_refCombo->count() > 0) {
            refreshForRef();
        }
    }

    App::Document* referenceDoc() const
    {
        const int idx = m_refCombo->currentIndex();
        if (idx < 0 || idx >= static_cast<int>(m_refs.size())) {
            return nullptr;
        }
        return m_refs[static_cast<std::size_t>(idx)].doc;
    }

    //! 选中的文字图层容器（值是容器对象名；提取时按容器递归取数据）。
    std::vector<std::string> selectedTextContainers() const
    {
        return selectedKeys(m_textList);
    }

    //! 选中的等高线图层容器（值是容器对象名）。
    std::vector<std::string> selectedContourContainers() const
    {
        return selectedKeys(m_contourList);
    }

    double unitMmPerUnit() const
    {
        const QVariant v = m_unitCombo->currentData();
        return v.isValid() ? v.toDouble() : 1.0;
    }

    /// 返回空串表示“(新建文档)”。
    QString targetDocumentName() const
    {
        return m_targetCombo->currentData().toString();
    }

    void accept() override
    {
        // 至少需要文字或等高线二者之一，否则没有可用地形数据
        if (selectedTextContainers().empty() && selectedContourContainers().empty()) {
            QMessageBox::warning(
                this,
                QObject::tr("Generate DTM from DWG Layers"),
                QObject::tr(
                    "Select at least one text layer or one contour layer "
                    "to build the DTM."));
            return;
        }
        QDialog::accept();
    }

    static const std::vector<UnitItem>& kUnits()
    {
        static const std::vector<UnitItem> items = {
            {"米 (m)  -> ×1000 mm", 1000.0},
            {"厘米 (cm) -> ×10 mm", 10.0},
            {"毫米 (mm) -> ×1 mm", 1.0},
            {"千米 (km) -> ×1000000 mm", 1.0e6},
            {"英尺 (ft) -> ×304.8 mm", 304.8},
            {"英寸 (in) -> ×25.4 mm", 25.4},
            {"原样(不换算,1:1)", 1.0},
        };
        return items;
    }

private:
    static std::vector<std::string> selectedKeys(const QListWidget* list)
    {
        std::vector<std::string> keys;
        const QList<QListWidgetItem*> sel = list->selectedItems();
        keys.reserve(static_cast<std::size_t>(sel.size()));
        for (const QListWidgetItem* it : sel) {
            const QString key = it->data(Qt::UserRole).toString();
            if (!key.isEmpty()) {
                keys.push_back(key.toUtf8().constData());
            }
        }
        return keys;
    }

    void refreshForRef()
    {
        App::Document* ref = referenceDoc();
        if (!ref) {
            m_textList->clear();
            m_contourList->clear();
            return;
        }

        // 图层归属由 SWDWG 的容器树表达（Part / Group），这里列出"图层容器"：
        // 显示图层名，UserRole 存**容器对象名**（提取时按容器递归取数据）。
        m_textList->clear();
        m_contourList->clear();
        for (const LayerContainer& lc : scanLayerContainers(ref)) {
            const char* cname = lc.container->getNameInDocument();
            const QString key = QString::fromUtf8(cname ? cname : "");
            if (lc.texts > 0) {
                auto* item = new QListWidgetItem(
                    QStringLiteral("%1  (%2 texts)")
                        .arg(QString::fromUtf8(lc.layer().c_str()))
                        .arg(lc.texts),
                    m_textList);
                item->setData(Qt::UserRole, key);
            }
            if (lc.lines > 0) {
                auto* item = new QListWidgetItem(
                    QStringLiteral("%1  (%2 line objects)")
                        .arg(QString::fromUtf8(lc.layer().c_str()))
                        .arg(lc.lines),
                    m_contourList);
                item->setData(Qt::UserRole, key);
            }
        }

        refreshTargetCombo();
    }

    void refreshTargetCombo()
    {
        const int prev = m_targetCombo ? m_targetCombo->currentIndex() : 0;
        m_targetCombo->clear();
        m_targetCombo->addItem(QObject::tr("(Create a new document)"),
                               QString());
        App::Document* ref = referenceDoc();
        App::Document* active = App::GetApplication().getActiveDocument();
        int defIdx = 0;
        int idx = 1;
        for (App::Document* d : App::GetApplication().getDocuments()) {
            if (!d || d == ref || docIsDwgReferenceDoc(d)) {
                continue;
            }
            const std::string internal(d->getName());
            m_targetCombo->addItem(
                QStringLiteral("%1  [%2]")
                    .arg(QString::fromUtf8(d->Label.getValue()))
                    .arg(QString::fromUtf8(internal.c_str())),
                QString::fromUtf8(internal.c_str()));
            if (d == active) {
                defIdx = idx;
            }
            ++idx;
        }
        // 尽量保持用户上次的选择；否则默认活动文档(或新建)
        if (prev > 0 && prev < m_targetCombo->count()) {
            m_targetCombo->setCurrentIndex(prev);
        }
        else {
            m_targetCombo->setCurrentIndex(defIdx);
        }
    }

    std::vector<RefDocInfo> m_refs;
    QComboBox* m_refCombo = nullptr;
    QListWidget* m_textList = nullptr;
    QListWidget* m_contourList = nullptr;
    QComboBox* m_unitCombo = nullptr;
    QComboBox* m_targetCombo = nullptr;
};

}  // namespace

//===========================================================================
// CmdSWDTMTextLayerDTM 命令
//===========================================================================
DEF_STD_CMD(CmdSWDTMTextLayerDTM)

CmdSWDTMTextLayerDTM::CmdSWDTMTextLayerDTM()
    : Command("SWDTM_TextLayerDTM")
{
    sAppModule = "SWDTM";
    sGroup = QT_TR_NOOP("SWDTM");
    sMenuText = QT_TR_NOOP("Generate DTM from Layer Text");
    sToolTipText = QT_TR_NOOP(
        "Pick an open DWG-imported .fcstd as the reference drawing, choose "
        "one of its text layers and build a DTM (TIN) in the active terrain "
        "document; text content is parsed as elevation, no link to the DWG "
        "document is created");
    sWhatsThis = "SWDTM_TextLayerDTM";
    sStatusTip = QT_TR_NOOP(
        "Build a DTM in the active document from the texts of one layer of a "
        "referenced DWG-imported .fcstd (no DWG links)");
    sPixmap = "SWDTM_TextLayerDTM";
}

void CmdSWDTMTextLayerDTM::activated(int)
{
    // ---- 参考文档: 已打开且含 DWG 文字或等高线线对象的 .fcstd ----
    const std::vector<RefDocInfo> refDocs = scanDwgRefDocs();
    if (refDocs.empty()) {
        QMessageBox::warning(
            Gui::getMainWindow(),
            QObject::tr("Generate DTM from DWG Layers"),
            QObject::tr(
                "No open document contains DWG texts or contour polylines "
                "(SWDWG::DWGText / DWGLineGroup).\n"
                "Open the .fcstd produced from an imported DWG first; it is "
                "only used as the reference drawing and is left untouched."));
        return;
    }

    // ---- 单一合成对话框: 参考文档 / 文字图层(多选) / 等高线图层(多选) /
    //      源长度单位 / DTM 目标文档 ----
    TextLayerDtmDialog dlg(refDocs, Gui::getMainWindow());
    if (dlg.exec() != QDialog::Accepted) {
        return;  // 用户取消
    }
    App::Document* ref = dlg.referenceDoc();
    if (!ref) {
        return;
    }
    const std::string refLabel = ref->Label.getValue();
    const double mmPerUnit = dlg.unitMmPerUnit();
    // 选中的是**图层容器**（SWDWG 导入树里的 Part / Group），按容器取数据
    const std::vector<std::string> textContainers = dlg.selectedTextContainers();
    const std::vector<std::string> contourContainers =
        dlg.selectedContourContainers();

    // ---- 多图层合并提取文字散点(已换算为 mm,各容器结果累积) ----
    std::vector<Base::Vector3d> pts;
    std::vector<std::string> textLabels;  // 容器显示名(对象 Label),用于对象 Label/日志
    int total = 0;
    int nonNumeric = 0;
    int duplicates = 0;
    for (const std::string& name : textContainers) {
        App::DocumentObject* container = ref->getObject(name.c_str());
        if (!container) {
            continue;
        }
        textLabels.push_back(container->Label.getValue());
        int t = 0, nn = 0, dup = 0;
        collectContainerTextPoints(container, mmPerUnit, pts, t, nn, dup);
        total += t;
        nonNumeric += nn;
        duplicates += dup;
    }

    // ---- 多图层合并提取等高线折线(各容器输出追加到同一容器) ----
    std::vector<std::vector<Base::Vector3d>> contourLines;
    std::vector<std::string> contourLabels;
    int lineGroups = 0;
    int groupsWithShape = 0;
    std::size_t contourVertices = 0;
    for (const std::string& name : contourContainers) {
        App::DocumentObject* container = ref->getObject(name.c_str());
        if (!container) {
            continue;
        }
        contourLabels.push_back(container->Label.getValue());
        int gt = 0, gws = 0;
        std::vector<std::vector<Base::Vector3d>> lines;
        collectContainerContourPolylines(container, mmPerUnit, lines, gt, gws);
        lineGroups += gt;
        groupsWithShape += gws;
        for (auto& ln : lines) {
            contourVertices += ln.size();
            contourLines.emplace_back(std::move(ln));
        }
    }

    // ---- 有效性检查: 文字散点和等高线折线至少提供 3 个非共线顶点 ----
    if (pts.size() + contourVertices < 3) {
        QMessageBox::warning(
            Gui::getMainWindow(),
            QObject::tr("Generate DTM from DWG Layers"),
            QObject::tr(
                "Not enough terrain data in document '%1'.\n"
                "Usable text spot points: %2;  contour polyline vertices: %3."
                "\nAt least 3 vertices are required to build a TIN.")
                .arg(QString::fromUtf8(refLabel.c_str()))
                .arg(pts.size())
                .arg(contourVertices));
        return;
    }

    // ---- DTM 目标文档(对话框已选定; 空名 = 新建文档) ----
    App::Document* target = nullptr;
    const QString tgtNameQ = dlg.targetDocumentName();
    if (tgtNameQ.isEmpty()) {
        std::string docName = "DTM";
        for (int n = 1;
             App::GetApplication().getDocument(docName.c_str()); ++n) {
            docName = "DTM_" + std::to_string(n);
        }
        target = App::GetApplication().newDocument(docName.c_str());
        if (!target) {
            Base::Console().error(
                "[SWDTM] failed to create a new DTM document\n");
            return;
        }
        Base::Console().message(
            "[SWDTM] created new DTM document '%s'\n", docName.c_str());
    }
    else {
        target = App::GetApplication().getDocument(
            tgtNameQ.toUtf8().constData());
    }
    if (!target) {
        return;
    }
    const std::string targetName =
        target->getName() ? target->getName() : std::string();
    if (target != App::GetApplication().getActiveDocument()
        && !targetName.empty()) {
        // 让所选目标文档变为活动文档,便于立即查看/保存
        doCommand(Gui::Command::Gui,
                  ("App.setActiveDocument('" + targetName + "')\n"
                   "Gui.activateDocument('" + targetName + "')").c_str());
    }
    Base::Console().message(
        "[SWDTM] DTM target document: '%s'\n", targetName.c_str());

    // ---- 在当前(地形)文档创建 FeatureDTM ----
    const auto tGenStart = std::chrono::steady_clock::now();
    std::string base = "DTM_TextLayer";
    std::string name = base;
    for (int n = 1; target->getObject(name.c_str()); ++n) {
        name = base + "_" + std::to_string(n);
    }
    auto* feat = target->addObject<SWDTM::FeatureDTM>(name.c_str());
    if (!feat) {
        Base::Console().error(
            "[SWDTM] CmdSWDTMTextLayerDTM: failed to create FeatureDTM\n");
        return;
    }
    {
        std::string label = "DTM - " + refLabel;
        if (!textLabels.empty()) {
            label += " / " + joinLayerNames(textLabels);
        }
        if (!contourLabels.empty()) {
            label += " + " + joinLayerNames(contourLabels);
        }
        label += " (" + std::to_string(pts.size()) + " pts, "
            + std::to_string(contourLines.size()) + " contour lines)";
        feat->Label.setValue(label.c_str());
    }

    // 接下来会一次性写入十几组大属性(Points/BreaklinePoints/Breaklines +
    // TIN 顶点/三角形/边 + 等高线等)。若不去抑制,每一组
    // setValues 都会触发 ViewProviderDTM::updateData -> buildDisplay() 同步
    // 全量重建场景,大模型会被重复构建十几遍——这是等高线多时生成极慢的
    // 主因。暂停期间只记录数据,show 前恢复并用最终数据重建一次。
    Gui::ViewProvider* vpRaw =
        Gui::Application::Instance->getViewProvider(feat);
    auto* vpDTM = dynamic_cast<SWDTMGui::ViewProviderDTM*>(vpRaw);
    ViewProviderDTMPauseGuard scenePause(vpDTM);

    // 先存输入(供等高线间距、最大边长等参数变更后重建,保持等高线约束),
    // 再构建 TIN。
    feat->Points.setValues(pts);
    std::vector<Base::Vector3d> flatBreakPts;
    std::vector<long> breakLineLens;
    for (const auto& ln : contourLines) {
        for (const Base::Vector3d& v : ln) {
            flatBreakPts.push_back(v);
        }
        breakLineLens.push_back(static_cast<long>(ln.size()));
    }
    feat->BreaklinePoints.setValues(flatBreakPts);
    feat->Breaklines.setValues(breakLineLens);

    // 输入就绪 ⇒ 按这批数据自动适配 MaxEdgeLength（仍是出厂默认值时才覆盖，
    // 用户改过就保持不动）。⚠️ 这个导入路径的单位下拉只换算坐标、不换算这两个
    // 绝对长度参数（笔记 §14.14），自动适配正好补上这个缺口：建议值是按换算后
    // 的**实际坐标**算的，因此不会再出现"阈值比数据小 1000 倍 ⇒ 网格碎成一片"。
    //feat->autoFitMaxEdgeLength();
    // 等高线间距同理：老的"默认值随单位 ×1000"会把 2500 mm 变成 2500 m（一条等高线
    // 都不出），这里按数据高差给（高差/30 → 1/2/5 档）。
    feat->autoFitContourInterval();

    if (!feat->buildTIN(pts, contourLines)) {
        Base::Console().error(
            "[SWDTM] CmdSWDTMTextLayerDTM: buildTIN(pts+contours) failed\n");
        scenePause.resume();  // 先恢复更新,避免删除对象后守卫析构悬垂调用
        target->removeObject(name.c_str());
        return;
    }

    // 对地形文档做一次重算,让 DTM 三角网/等高线等属性真正落库。
    // 注: 不插入任何指向 DWG 参考文档的 App::Link,地形文档只含 DTM。
    target->recompute();
    Gui::Command::updateActive();

    Base::Console().message(
        "[SWDTM] DTM '%s' built in document '%s' of reference '%s': "
        "textContainers='%s'(%d texts,%d numeric,%d nonNumeric,%d dup -> %d pts) "
        "contourContainers='%s'(%d line objects,%d with shape -> %d polylines, "
        "%d vertices) unitScale=%g MaxEdgeLength=%.1f mm (data suggestion %.1f mm)\n",
        name.c_str(), target->getName() ? target->getName() : "",
        refLabel.c_str(), joinLayerNames(textLabels).c_str(), total,
        total - nonNumeric, nonNumeric, duplicates, static_cast<int>(pts.size()),
        joinLayerNames(contourLabels).c_str(), lineGroups, groupsWithShape,
        static_cast<int>(contourLines.size()),
        static_cast<int>(contourVertices), mmPerUnit,
        feat->MaxEdgeLength.getValue(),
        feat->suggestMaxEdgeLength());

    // 所有属性已就绪:先恢复 ViewProvider 更新(此时用最终数据重建一次场景),
    // 再显示对象,避免显示时场景仍是暂停期间的旧内容。
    scenePause.resume();
    if (vpRaw) {
        vpRaw->show();
    }
    const long long genMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - tGenStart)
            .count();
    Base::Console().message(
        "[SWDTM] TextLayer DTM generation (create+TIN+display) took %lld ms\n",
        genMs);
}

//===========================================================================
// 常用操作命令：土方计算 / 合并两块 DTM / 两曲面边坡线
//
// 三个命令的交互形状一致 —— "选目标 DTM + 可选第二块 DTM + 一两个数值" ——
// 因此共用 DtmOpDialog。命令体只负责校验与调用 App 侧方法：算法实现全在
// FeatureDTM::volumeToPlane/volumeToSurface/mergeTIN/slopeLinesFrom 里，
// 保证 GUI 与 Python 走同一条路径（不存在两份逻辑）。
//===========================================================================

namespace
{

// 文档里所有 DTM 对象（供下拉列表）
std::vector<SWDTM::FeatureDTM*> collectDocDtms(App::Document* doc)
{
    std::vector<SWDTM::FeatureDTM*> out;
    if (!doc) {
        return out;
    }
    for (auto* obj : doc->getObjects()) {
        if (obj && obj->isDerivedFrom<SWDTM::FeatureDTM>()) {
            out.push_back(static_cast<SWDTM::FeatureDTM*>(obj));
        }
    }
    return out;
}

// 当前选中的 DTM（没选中就取列表第一个）⇒ "选中对象再点命令"即可直接确定目标
SWDTM::FeatureDTM* preferredDtm(const std::vector<SWDTM::FeatureDTM*>& dtms)
{
    for (const auto& sel : Gui::Selection().getSelection()) {
        if (!sel.pObject || !sel.pObject->isDerivedFrom<SWDTM::FeatureDTM>()) {
            continue;
        }
        auto* feat = static_cast<SWDTM::FeatureDTM*>(sel.pObject);
        if (std::find(dtms.begin(), dtms.end(), feat) != dtms.end()) {
            return feat;
        }
    }
    return dtms.empty() ? nullptr : dtms.front();
}

QString dtmItemText(SWDTM::FeatureDTM* feat)
{
    const char* name = feat->getNameInDocument();
    return QStringLiteral("%1  [%2]  (%3 pts / %4 tri)")
        .arg(QString::fromUtf8(feat->Label.getValue()))
        .arg(QString::fromUtf8(name ? name : ""))
        .arg(feat->TINPoints.getSize())
        .arg(feat->Triangles.getSize() / 3);
}

// 内部一律按 mm / mm³ 计算，界面同时给 m³ / m²（工程上更直观）
QString asCubicMeter(double mm3)
{
    return QString::number(mm3 / 1.0e9, 'f', 3) + QStringLiteral(" m³");
}

QString asSquareMeter(double mm2)
{
    return QString::number(mm2 / 1.0e6, 'f', 3) + QStringLiteral(" m²");
}

// TIN 高程中值（土方命令的默认设计高程，与测试里的口径一致）
double middleElevation(SWDTM::FeatureDTM* feat, double fallback)
{
    if (!feat) {
        return fallback;
    }
    const std::vector<Base::Vector3d>& pts = feat->TINPoints.getValues();
    if (pts.empty()) {
        return fallback;
    }
    double zmin = pts.front().z;
    double zmax = zmin;
    for (const Base::Vector3d& p : pts) {
        zmin = std::min(zmin, p.z);
        zmax = std::max(zmax, p.z);
    }
    return 0.5 * (zmin + zmax);
}

//! 三个命令共用的对话框：目标 DTM / 可选第二块 DTM / 主次两个数值。
//! 不含 Q_OBJECT（只用 Qt 自带信号 + 成员函数指针连接），故不需要 moc。
class DtmOpDialog: public QDialog
{
public:
    struct Config
    {
        QString title;
        QString intro;
        QString targetLabel;
        QString otherLabel;     // 空 = 不显示第二块 DTM
        QString otherNoneText;  // 非空 = 第二块下拉首项为"不使用"，文案即此项
        QString primaryLabel;   // 空 = 不显示
        double primaryValue = 0.0;
        double primaryMin = -1.0e12;
        double primaryMax = 1.0e12;
        int primaryDecimals = 0;
        QString primarySuffix;
        QString primaryHint;
        QString secondaryLabel;  // 空 = 不显示
        double secondaryValue = 0.0;
        double secondaryMin = 0.0;
        double secondaryMax = 1.0e12;
        int secondaryDecimals = 0;
        QString secondarySuffix;
        QString secondaryHint;
    };

    DtmOpDialog(const Config& cfg,
                const std::vector<SWDTM::FeatureDTM*>& dtms,
                SWDTM::FeatureDTM* targetDefault,
                SWDTM::FeatureDTM* otherDefault,
                QWidget* parent)
        : QDialog(parent)
        , m_cfg(cfg)
    {
        setWindowTitle(cfg.title);
        setMinimumWidth(580);
        auto* root = new QVBoxLayout(this);

        if (!cfg.intro.isEmpty()) {
            auto* intro = new QLabel(cfg.intro, this);
            intro->setWordWrap(true);
            root->addWidget(intro);
        }

        auto* dtmGroup = new QGroupBox(QObject::tr("DTM objects"), this);
        auto* dtmLay = new QVBoxLayout(dtmGroup);
        dtmLay->addWidget(new QLabel(cfg.targetLabel, dtmGroup));
        m_targetCombo = new QComboBox(dtmGroup);
        for (SWDTM::FeatureDTM* feat : dtms) {
            m_targetCombo->addItem(
                dtmItemText(feat),
                QVariant::fromValue(reinterpret_cast<quintptr>(feat)));
        }
        dtmLay->addWidget(m_targetCombo);
        if (!cfg.otherLabel.isEmpty()) {
            dtmLay->addWidget(new QLabel(cfg.otherLabel, dtmGroup));
            m_otherCombo = new QComboBox(dtmGroup);
            if (!cfg.otherNoneText.isEmpty()) {
                m_otherCombo->addItem(
                    cfg.otherNoneText,
                    QVariant::fromValue(static_cast<quintptr>(0)));
            }
            for (SWDTM::FeatureDTM* feat : dtms) {
                m_otherCombo->addItem(
                    dtmItemText(feat),
                    QVariant::fromValue(reinterpret_cast<quintptr>(feat)));
            }
            dtmLay->addWidget(m_otherCombo);
        }
        root->addWidget(dtmGroup);

        addNumberField(root,
                       cfg.primaryLabel,
                       cfg.primaryValue,
                       cfg.primaryMin,
                       cfg.primaryMax,
                       cfg.primaryDecimals,
                       cfg.primarySuffix,
                       cfg.primaryHint,
                       &m_primary);
        addNumberField(root,
                       cfg.secondaryLabel,
                       cfg.secondaryValue,
                       cfg.secondaryMin,
                       cfg.secondaryMax,
                       cfg.secondaryDecimals,
                       cfg.secondarySuffix,
                       cfg.secondaryHint,
                       &m_secondary);

        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
                                             this);
        connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        root->addWidget(buttons);

        // 默认值：目标 = 当前选中；第二块尽量预选"与目标不同的那一块"
        setComboTo(m_targetCombo, targetDefault);
        if (m_otherCombo) {
            setComboTo(m_otherCombo, otherDefault != targetDefault ? otherDefault : nullptr);
            if (otherObject() == targetObject()) {
                for (int i = 0; i < m_otherCombo->count(); ++i) {
                    m_otherCombo->setCurrentIndex(i);
                    if (otherObject() != targetObject()) {
                        break;
                    }
                }
            }
        }
    }

    SWDTM::FeatureDTM* targetObject() const { return objectOf(m_targetCombo); }
    /// 第二块 DTM；nullptr = 未选（仅"允许不使用"的对话框会出现）
    SWDTM::FeatureDTM* otherObject() const { return objectOf(m_otherCombo); }
    double primaryValue() const { return m_primary ? m_primary->value() : m_cfg.primaryValue; }
    double secondaryValue() const
    {
        return m_secondary ? m_secondary->value() : m_cfg.secondaryValue;
    }

private:
    static SWDTM::FeatureDTM* objectOf(QComboBox* combo)
    {
        if (!combo || combo->currentIndex() < 0) {
            return nullptr;
        }
        return reinterpret_cast<SWDTM::FeatureDTM*>(combo->currentData().value<quintptr>());
    }

    void setComboTo(QComboBox* combo, SWDTM::FeatureDTM* wanted)
    {
        const quintptr want = reinterpret_cast<quintptr>(wanted);
        for (int i = 0; i < combo->count(); ++i) {
            if (combo->itemData(i).value<quintptr>() == want) {
                combo->setCurrentIndex(i);
                return;
            }
        }
        if (combo->count() > 0) {
            combo->setCurrentIndex(0);
        }
    }

    void addNumberField(QVBoxLayout* root,
                        const QString& label,
                        double value,
                        double lo,
                        double hi,
                        int decimals,
                        const QString& suffix,
                        const QString& hint,
                        QDoubleSpinBox** out)
    {
        if (label.isEmpty()) {
            return;
        }
        auto* box = new QGroupBox(label, this);
        auto* lay = new QVBoxLayout(box);
        auto* spin = new QDoubleSpinBox(box);
        spin->setRange(lo, hi);
        spin->setDecimals(decimals);
        spin->setSuffix(suffix);
        spin->setValue(value);
        lay->addWidget(spin);
        if (!hint.isEmpty()) {
            auto* hintLabel = new QLabel(hint, box);
            hintLabel->setWordWrap(true);
            lay->addWidget(hintLabel);
        }
        root->addWidget(box);
        *out = spin;
    }

    Config m_cfg;
    QComboBox* m_targetCombo = nullptr;
    QComboBox* m_otherCombo = nullptr;
    QDoubleSpinBox* m_primary = nullptr;
    QDoubleSpinBox* m_secondary = nullptr;
};

//! 目标/第二块 DTM 与"至少两个 DTM"的通用校验；通过返回 true。
bool checkTwoDtms(const std::vector<SWDTM::FeatureDTM*>& dtms, const QString& title)
{
    if (dtms.size() >= 2) {
        return true;
    }
    QMessageBox::warning(Gui::getMainWindow(),
                         title,
                         QObject::tr("This command needs at least two DTM objects in the "
                                     "active document (found %1).")
                             .arg(static_cast<int>(dtms.size())));
    return false;
}

bool checkTargetIsNotSource(SWDTM::FeatureDTM* target,
                            SWDTM::FeatureDTM* other,
                            const QString& title)
{
    if (target && other && target != other) {
        return true;
    }
    QMessageBox::warning(Gui::getMainWindow(),
                         title,
                         QObject::tr("Pick two different DTM objects (target and source)."));
    return false;
}

// 六个"两曲面 / 折线"命令的共同前置：确保涉及的 DTM 都有可用 TIN 缓存。
// TIN 缓存是内存态、不落盘 ⇒ 打开存档文档后它必然是空的；这里按存档输入
// 自动重建一次（`ensureTinCache()` 会写日志），因此使用者不必先跑 Python 的
// buildTIN()。只有"连输入都没有"（Points/Breaklines 全空）才报错返回 false。
bool prepareTin(const std::vector<SWDTM::FeatureDTM*>& targets, const QString& title)
{
    for (SWDTM::FeatureDTM* feat : targets) {
        if (!feat) {
            continue;
        }
        if (feat->ensureTinCache()) {
            continue;
        }
        QMessageBox::warning(
            Gui::getMainWindow(),
            title,
            QObject::tr("%1 has no usable TIN and no stored input to rebuild it from.\n"
                        "Create the terrain first (Create DTM / Generate DTM from Layer "
                        "Text), or check that its Points / Breaklines are not empty.")
                .arg(dtmItemText(feat)));
        return false;
    }
    return true;
}

// 计算失败时的统一提示（前置 prepareTin 已经保证过缓存，走到这里多是库侧失败）
void warnNeedTin(const QString& title)
{
    QMessageBox::warning(Gui::getMainWindow(),
                         title,
                         QObject::tr("The operation failed in the DTM library.\n"
                                     "Check the Report view for the library message; "
                                     "the existing data is left untouched."));
}

}  // namespace

//===========================================================================
// CmdSWDTMVolume 土方计算：恒定设计高程 或 与另一块 DTM（设计面）对比
//===========================================================================
DEF_STD_CMD(CmdSWDTMVolume)

CmdSWDTMVolume::CmdSWDTMVolume()
    : Command("SWDTM_Volume")
{
    sAppModule = "SWDTM";
    sGroup = QT_TR_NOOP("SWDTM");
    sMenuText = QT_TR_NOOP("Earthwork Volume");
    sToolTipText = QT_TR_NOOP(
        "Cut/fill volume of a DTM against a design elevation or another DTM");
    sWhatsThis = "SWDTM_Volume";
    sStatusTip = QT_TR_NOOP("Cut/fill volume of the selected DTM");
    sPixmap = "SWDTM_Volume";
}

void CmdSWDTMVolume::activated(int)
{
    App::Document* doc = App::GetApplication().getActiveDocument();
    const std::vector<SWDTM::FeatureDTM*> dtms = collectDocDtms(doc);
    if (dtms.empty()) {
        QMessageBox::warning(Gui::getMainWindow(),
                             QObject::tr("Earthwork Volume"),
                             QObject::tr("The active document contains no DTM object.\n"
                                         "Create a DTM and build its TIN first."));
        return;
    }
    SWDTM::FeatureDTM* targetDefault = preferredDtm(dtms);

    DtmOpDialog::Config cfg;
    cfg.title = QObject::tr("Earthwork Volume");
    cfg.intro = QObject::tr(
        "Cut/fill of the ground DTM against a design surface.\n"
        "cut = volume above the design surface (to be removed); "
        "fill = volume below it (to be filled).\n"
        "Leave the design surface at \"constant elevation\" to compare with a plane.");
    cfg.targetLabel = QObject::tr("Ground DTM (target)");
    cfg.otherLabel = QObject::tr("Design surface");
    cfg.otherNoneText = QObject::tr("— constant elevation (use the value below) —");
    cfg.primaryLabel = QObject::tr("Design elevation");
    cfg.primarySuffix = QStringLiteral(" mm");
    cfg.primaryDecimals = 2;
    cfg.primaryValue = middleElevation(targetDefault, 0.0);
    cfg.primaryHint = QObject::tr("Ignored when a design DTM is selected above.");

    DtmOpDialog dlg(cfg, dtms, targetDefault, nullptr, Gui::getMainWindow());
    if (dlg.exec() != QDialog::Accepted) {
        return;
    }
    SWDTM::FeatureDTM* target = dlg.targetObject();
    SWDTM::FeatureDTM* other = dlg.otherObject();
    if (!target) {
        return;
    }

    if (!prepareTin({target, other}, QObject::tr("Earthwork Volume"))) {
        return;
    }

    double cut = 0.0;
    double fill = 0.0;
    double balance = 0.0;
    double area = 0.0;
    bool ok = false;
    QString design;
    if (other) {
        ok = target->volumeToSurface(other, cut, fill, balance, area);
        design = QObject::tr("design DTM: %1").arg(dtmItemText(other));
    }
    else {
        ok = target->volumeToPlane(dlg.primaryValue(), cut, fill, balance, area);
        design = QObject::tr("design elevation: %1 mm").arg(dlg.primaryValue());
    }
    if (!ok) {
        warnNeedTin(QObject::tr("Earthwork Volume"));
        return;
    }

    // 原始单位（mm³/mm²）写日志，便于与脚本/Python API 的输出逐位对照
    Base::Console().message(
        "[SWDTM] volume: cut=%.6e fill=%.6e balance=%.6e area=%.6e (mm^3 / mm^2)\n",
        cut,
        fill,
        balance,
        area);

    QStringList lines;
    lines << dtmItemText(target);
    lines << design;
    lines << QString();
    lines << QObject::tr("Cut     : %1").arg(asCubicMeter(cut));
    lines << QObject::tr("Fill    : %1").arg(asCubicMeter(fill));
    lines << QObject::tr("Balance : %1").arg(asCubicMeter(balance));
    lines << QObject::tr("Area    : %1").arg(asSquareMeter(area));
    lines << QString();
    lines << QObject::tr("Balance = cut - fill (positive = material to remove).");
    QMessageBox::information(Gui::getMainWindow(),
                             QObject::tr("Earthwork Volume"),
                             lines.join(QStringLiteral("\n")));
}

//===========================================================================
// CmdSWDTMMerge 合并两块 DTM（源对象只读）
//===========================================================================
DEF_STD_CMD(CmdSWDTMMerge)

CmdSWDTMMerge::CmdSWDTMMerge()
    : Command("SWDTM_Merge")
{
    sAppModule = "SWDTM";
    sGroup = QT_TR_NOOP("SWDTM");
    sMenuText = QT_TR_NOOP("Merge Two DTMs");
    sToolTipText = QT_TR_NOOP(
        "Merge a source DTM into the target DTM; the source stays untouched");
    sWhatsThis = "SWDTM_Merge";
    sStatusTip = QT_TR_NOOP("Merge another DTM into the selected one");
    sPixmap = "SWDTM_Merge";
}

void CmdSWDTMMerge::activated(int)
{
    App::Document* doc = App::GetApplication().getActiveDocument();
    const std::vector<SWDTM::FeatureDTM*> dtms = collectDocDtms(doc);
    if (!checkTwoDtms(dtms, QObject::tr("Merge Two DTMs"))) {
        return;
    }
    SWDTM::FeatureDTM* targetDefault = preferredDtm(dtms);

    DtmOpDialog::Config cfg;
    cfg.title = QObject::tr("Merge Two DTMs");
    cfg.intro = QObject::tr(
        "The source DTM is merged into the target.\n"
        "The target's TIN is replaced by the merged result; the source is left "
        "untouched and stays reusable.");
    cfg.targetLabel = QObject::tr("Target DTM (keeps the merged result)");
    cfg.otherLabel = QObject::tr("Source DTM (merged in, unchanged)");

    DtmOpDialog dlg(cfg, dtms, targetDefault, nullptr, Gui::getMainWindow());
    if (dlg.exec() != QDialog::Accepted) {
        return;
    }
    SWDTM::FeatureDTM* target = dlg.targetObject();
    SWDTM::FeatureDTM* other = dlg.otherObject();
    if (!checkTargetIsNotSource(target, other, QObject::tr("Merge Two DTMs"))) {
        return;
    }

    if (!prepareTin({target, other}, QObject::tr("Merge Two DTMs"))) {
        return;
    }

    const int triBefore = static_cast<int>(target->Triangles.getSize() / 3);
    if (!target->mergeTIN(other)) {
        warnNeedTin(QObject::tr("Merge Two DTMs"));
        return;
    }
    const int triAfter = static_cast<int>(target->Triangles.getSize() / 3);
    Base::Console().message("[SWDTM] merge: triangles %d -> %d, vertices %d\n",
                            triBefore,
                            triAfter,
                            static_cast<int>(target->TINPoints.getSize()));

    QMessageBox::information(
        Gui::getMainWindow(),
        QObject::tr("Merge Two DTMs"),
        QObject::tr("%1\nmerged with\n%2\n\nTriangles : %3 -> %4\nVertices  : %5")
            .arg(dtmItemText(target))
            .arg(dtmItemText(other))
            .arg(triBefore)
            .arg(triAfter)
            .arg(target->TINPoints.getSize()));
}

//===========================================================================
// CmdSWDTMSlopeLines 两曲面边坡线
//===========================================================================
DEF_STD_CMD(CmdSWDTMSlopeLines)

CmdSWDTMSlopeLines::CmdSWDTMSlopeLines()
    : Command("SWDTM_SlopeLines")
{
    sAppModule = "SWDTM";
    sGroup = QT_TR_NOOP("SWDTM");
    sMenuText = QT_TR_NOOP("Slope Lines Between Two DTMs");
    sToolTipText = QT_TR_NOOP(
        "Load slope lines between two DTM surfaces and display them");
    sWhatsThis = "SWDTM_SlopeLines";
    sStatusTip = QT_TR_NOOP("Load slope lines between two DTM surfaces");
    sPixmap = "SWDTM_SlopeLines";
}

void CmdSWDTMSlopeLines::activated(int)
{
    App::Document* doc = App::GetApplication().getActiveDocument();
    const std::vector<SWDTM::FeatureDTM*> dtms = collectDocDtms(doc);
    if (!checkTwoDtms(dtms, QObject::tr("Slope Lines"))) {
        return;
    }
    SWDTM::FeatureDTM* targetDefault = preferredDtm(dtms);

    DtmOpDialog::Config cfg;
    cfg.title = QObject::tr("Slope Lines Between Two DTMs");
    cfg.intro = QObject::tr(
        "Loads slope lines (daylight / intersection indicators) between two DTM "
        "surfaces.\nThe result is stored in SlopeLinePoints / SlopeLines and drawn as "
        "magenta lines (toggle with ShowSlopeLines).");
    cfg.targetLabel = QObject::tr("Surface A");
    cfg.otherLabel = QObject::tr("Surface B");
    cfg.primaryLabel = QObject::tr("Major interval");
    cfg.primarySuffix = QStringLiteral(" mm");
    cfg.primaryDecimals = 1;
    cfg.primaryValue = 20000.0;
    cfg.primaryMin = 1.0;
    cfg.secondaryLabel = QObject::tr("Minor interval");
    cfg.secondarySuffix = QStringLiteral(" mm");
    cfg.secondaryDecimals = 1;
    cfg.secondaryValue = 5000.0;
    cfg.secondaryMin = 0.0;
    cfg.secondaryHint = QObject::tr(
        "0 or a value larger than the major interval: the library uses the major "
        "interval only.");

    DtmOpDialog dlg(cfg, dtms, targetDefault, nullptr, Gui::getMainWindow());
    if (dlg.exec() != QDialog::Accepted) {
        return;
    }
    SWDTM::FeatureDTM* target = dlg.targetObject();
    SWDTM::FeatureDTM* other = dlg.otherObject();
    if (!checkTargetIsNotSource(target, other, QObject::tr("Slope Lines"))) {
        return;
    }

    if (!prepareTin({target, other}, QObject::tr("Slope Lines"))) {
        return;
    }

    const long numSegments =
        target->slopeLinesFrom(other, dlg.primaryValue(), dlg.secondaryValue());
    if (numSegments < 0) {
        warnNeedTin(QObject::tr("Slope Lines"));
        return;
    }
    Base::Console().message("[SWDTM] slope lines: %ld segments (major=%.3f, minor=%.3f)\n",
                            numSegments,
                            dlg.primaryValue(),
                            dlg.secondaryValue());

    QMessageBox::information(
        Gui::getMainWindow(),
        QObject::tr("Slope Lines"),
        QObject::tr("%1\n<-> %2\n\n%3 slope-line segments loaded.\n"
                    "Shown as magenta lines — toggle with ShowSlopeLines.")
            .arg(dtmItemText(target))
            .arg(dtmItemText(other))
            .arg(numSegments));
}

//===========================================================================
// 依赖"多边形/折线"的三个命令：挖孔 / 裁剪到多边形 / 断面
//
// 折线来源统一走既有机制：参考文档(DWG 导入的 .fcstd) + 图层，复用
// scanDwgRefDocs / scanLayerContainers / collectContainerContourPolylines（读，不改）。
// 三个命令共用 PolyPickDialog：一次选好目标 DTM 与折线，不弹一串窗口。
//===========================================================================

namespace
{

// 源长度单位表（与 TextLayerDtmDialog 的取值保持一致）
const std::vector<std::pair<QString, double>>& kLengthUnits()
{
    static const std::vector<std::pair<QString, double>> items = {
        {QStringLiteral("米 (m)  -> ×1000 mm"), 1000.0},
        {QStringLiteral("厘米 (cm) -> ×10 mm"), 10.0},
        {QStringLiteral("毫米 (mm) -> ×1 mm"), 1.0},
        {QStringLiteral("千米 (km) -> ×1000000 mm"), 1.0e6},
        {QStringLiteral("英尺 (ft) -> ×304.8 mm"), 304.8},
        {QStringLiteral("英寸 (in) -> ×25.4 mm"), 25.4},
        {QStringLiteral("原样(不换算,1:1)"), 1.0},
    };
    return items;
}

// 折线指标：让用户能按顶点数/闭合与否/长度/面积挑对那一条
struct PolyInfo
{
    int vertices = 0;
    bool closed = false;
    double lengthMm = 0.0;  // XY 投影长度
    double areaMm2 = 0.0;   // |XY 面积|（闭合时才计算）
};

PolyInfo measurePolyline(const std::vector<Base::Vector3d>& pts)
{
    PolyInfo info;
    info.vertices = static_cast<int>(pts.size());
    if (pts.empty()) {
        return info;
    }
    double minX = pts.front().x;
    double maxX = minX;
    double minY = pts.front().y;
    double maxY = minY;
    for (const Base::Vector3d& p : pts) {
        minX = std::min(minX, p.x);
        maxX = std::max(maxX, p.x);
        minY = std::min(minY, p.y);
        maxY = std::max(maxY, p.y);
    }
    for (std::size_t i = 0; i + 1 < pts.size(); ++i) {
        info.lengthMm += std::hypot(pts[i + 1].x - pts[i].x, pts[i + 1].y - pts[i].y);
    }
    // 首尾距离 < max(1mm, 1e-4·对角线) 视为闭合（DWG 折线常有微小接缝误差）
    const double diag = std::hypot(maxX - minX, maxY - minY);
    info.closed =
        std::hypot(pts.front().x - pts.back().x, pts.front().y - pts.back().y)
        <= std::max(1.0, 1.0e-4 * diag);
    if (info.closed && pts.size() >= 3) {
        double sum = 0.0;
        for (std::size_t i = 0; i + 1 < pts.size(); ++i) {
            sum += pts[i].x * pts[i + 1].y - pts[i + 1].x * pts[i].y;
        }
        sum += pts.back().x * pts.front().y - pts.front().x * pts.back().y;
        info.areaMm2 = std::abs(0.5 * sum);
    }
    return info;
}

//! "选目标 DTM + 从某个 DWG 参考文档的图层里挑一条折线"的对话框。
//! 挖孔 / 裁剪 / 断面共用；与 TextLayerDtmDialog 一样不含 Q_OBJECT（无自定义信号）。
class PolyPickDialog: public QDialog
{
public:
    PolyPickDialog(const QString& title,
                   const QString& intro,
                   const QString& polyLabel,
                   const std::vector<SWDTM::FeatureDTM*>& dtms,
                   SWDTM::FeatureDTM* targetDefault,
                   int minVertices,
                   QWidget* parent)
        : QDialog(parent)
        , m_minVertices(minVertices)
        , m_refs(scanDwgRefDocs())
    {
        setWindowTitle(title);
        setMinimumWidth(620);
        auto* root = new QVBoxLayout(this);

        auto* introLabel = new QLabel(intro, this);
        introLabel->setWordWrap(true);
        root->addWidget(introLabel);

        // 1) 目标 DTM
        auto* dtmGroup = new QGroupBox(QObject::tr("Target DTM"), this);
        auto* dtmLay = new QVBoxLayout(dtmGroup);
        m_dtmCombo = new QComboBox(dtmGroup);
        for (SWDTM::FeatureDTM* feat : dtms) {
            m_dtmCombo->addItem(
                dtmItemText(feat),
                QVariant::fromValue(reinterpret_cast<quintptr>(feat)));
        }
        dtmLay->addWidget(m_dtmCombo);
        root->addWidget(dtmGroup);

        // 2) 折线来源：参考文档 + 图层 + 单位 + 候选列表
        auto* srcGroup = new QGroupBox(polyLabel, this);
        auto* srcLay = new QVBoxLayout(srcGroup);
        m_refCombo = new QComboBox(srcGroup);
        for (std::size_t i = 0; i < m_refs.size(); ++i) {
            const RefDocInfo& kv = m_refs[i];
            const std::string internal(kv.doc->getName());
            m_refCombo->addItem(QStringLiteral("%1  [%2]  (%3 line objects)")
                                    .arg(QString::fromUtf8(kv.doc->Label.getValue()))
                                    .arg(QString::fromUtf8(internal.c_str()))
                                    .arg(kv.lines),
                                static_cast<qlonglong>(i));
        }
        srcLay->addWidget(new QLabel(QObject::tr("Reference drawing (read-only):"), srcGroup));
        srcLay->addWidget(m_refCombo);

        m_layerCombo = new QComboBox(srcGroup);
        srcLay->addWidget(new QLabel(QObject::tr("Layer:"), srcGroup));
        srcLay->addWidget(m_layerCombo);

        m_unitCombo = new QComboBox(srcGroup);
        for (const auto& unit : kLengthUnits()) {
            m_unitCombo->addItem(unit.first, unit.second);
        }
        m_unitCombo->setCurrentIndex(0);
        srcLay->addWidget(new QLabel(QObject::tr("Source length unit:"), srcGroup));
        srcLay->addWidget(m_unitCombo);

        m_info = new QLabel(srcGroup);
        m_info->setWordWrap(true);
        srcLay->addWidget(m_info);

        m_list = new QListWidget(srcGroup);
        m_list->setMinimumHeight(150);
        srcLay->addWidget(new QLabel(QObject::tr("Pick one polyline:"), srcGroup));
        srcLay->addWidget(m_list);
        root->addWidget(srcGroup);

        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
                                             this);
        connect(buttons, &QDialogButtonBox::accepted, this, &PolyPickDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        root->addWidget(buttons);

        connect(m_refCombo,
                QOverload<int>::of(&QComboBox::currentIndexChanged),
                this,
                [this](int) { reloadLayers(); });
        connect(m_layerCombo,
                QOverload<int>::of(&QComboBox::currentIndexChanged),
                this,
                [this](int) { reloadPolylines(); });
        connect(m_unitCombo,
                QOverload<int>::of(&QComboBox::currentIndexChanged),
                this,
                [this](int) { reloadPolylines(); });

        setComboToObject(m_dtmCombo, targetDefault);
        reloadLayers();
    }

    SWDTM::FeatureDTM* targetObject() const
    {
        return reinterpret_cast<SWDTM::FeatureDTM*>(
            m_dtmCombo->currentData().value<quintptr>());
    }

    /// 用户确认的那条折线（已按所选单位换算为 mm）
    const std::vector<Base::Vector3d>& polyline() const { return m_polyline; }

    void accept() override
    {
        const int row = m_list->currentRow();
        if (row < 0 || row >= static_cast<int>(m_candidates.size())) {
            QMessageBox::warning(this,
                                 windowTitle(),
                                 QObject::tr("Select one polyline from the list first."));
            return;
        }
        const std::vector<Base::Vector3d>& line =
            m_candidates[static_cast<std::size_t>(row)];
        if (static_cast<int>(line.size()) < m_minVertices) {
            QMessageBox::warning(this,
                                 windowTitle(),
                                 QObject::tr("The selected polyline has %1 vertices; at least %2 "
                                             "are required.")
                                     .arg(static_cast<int>(line.size()))
                                     .arg(m_minVertices));
            return;
        }
        m_polyline = line;
        QDialog::accept();
    }

private:
    void setComboToObject(QComboBox* combo, SWDTM::FeatureDTM* wanted)
    {
        const quintptr want = reinterpret_cast<quintptr>(wanted);
        for (int i = 0; i < combo->count(); ++i) {
            if (combo->itemData(i).value<quintptr>() == want) {
                combo->setCurrentIndex(i);
                return;
            }
        }
        if (combo->count() > 0) {
            combo->setCurrentIndex(0);
        }
    }

    App::Document* referenceDoc() const
    {
        const int idx = m_refCombo->currentIndex();
        if (idx < 0 || idx >= static_cast<int>(m_refs.size())) {
            return nullptr;
        }
        return m_refs[static_cast<std::size_t>(idx)].doc;
    }

    double unitMmPerUnit() const
    {
        const QVariant v = m_unitCombo->currentData();
        return v.isValid() ? v.toDouble() : 1.0;
    }

    //! 当前选中的图层容器（值是容器对象名）。
    std::string currentContainerName() const
    {
        return m_layerCombo->currentData().toString().toUtf8().constData();
    }

    void reloadLayers()
    {
        m_layerCombo->blockSignals(true);
        m_layerCombo->clear();
        if (App::Document* ref = referenceDoc()) {
            // 图层 = SWDWG 导入树里的容器（Part / Group）：下拉显示图层名，
            // UserData 存容器对象名。
            for (const LayerContainer& lc : scanLayerContainers(ref)) {
                if (lc.lines == 0) {
                    continue;
                }
                const char* cname = lc.container->getNameInDocument();
                m_layerCombo->addItem(
                    QStringLiteral("%1  (%2 line objects)")
                        .arg(QString::fromUtf8(lc.layer().c_str()))
                        .arg(lc.lines),
                    QString::fromUtf8(cname ? cname : ""));
            }
        }
        m_layerCombo->blockSignals(false);
        reloadPolylines();
    }

    void reloadPolylines()
    {
        m_candidates.clear();
        m_list->clear();
        m_polyline.clear();

        App::Document* ref = referenceDoc();
        const std::string containerName = currentContainerName();
        App::DocumentObject* container =
            (ref && !containerName.empty())
                ? ref->getObject(containerName.c_str())
                : nullptr;
        if (!container) {
            m_info->setText(QObject::tr("This document has no DWG line layer."));
            return;
        }

        std::vector<std::vector<Base::Vector3d>> lines;
        int groupTotal = 0;
        int groupsWithShape = 0;
        QApplication::setOverrideCursor(Qt::WaitCursor);
        collectContainerContourPolylines(container,
                                         unitMmPerUnit(),
                                         lines,
                                         groupTotal,
                                         groupsWithShape);
        QApplication::restoreOverrideCursor();
        m_candidates = std::move(lines);

        int closedCount = 0;
        std::size_t best = 0;
        double bestArea = -1.0;
        for (std::size_t i = 0; i < m_candidates.size(); ++i) {
            const PolyInfo info = measurePolyline(m_candidates[i]);
            if (info.closed) {
                ++closedCount;
            }
            if (info.areaMm2 > bestArea) {
                bestArea = info.areaMm2;
                best = i;
            }
            m_list->addItem(QStringLiteral("#%1   %2 vertices   %3   L=%4 m   A=%5 m²")
                                .arg(static_cast<int>(i + 1))
                                .arg(info.vertices)
                                .arg(info.closed ? QObject::tr("closed") : QObject::tr("open"))
                                .arg(info.lengthMm / 1000.0, 0, 'f', 2)
                                .arg(info.areaMm2 / 1.0e6, 0, 'f', 2));
        }
        if (!m_candidates.empty()) {
            m_list->setCurrentRow(static_cast<int>(best));  // 默认选面积最大者（多半是外轮廓）
        }
        m_info->setText(QObject::tr("%1 polyline(s) in this layer, %2 closed. "
                                    "Default selection = largest enclosed area.")
                            .arg(static_cast<int>(m_candidates.size()))
                            .arg(closedCount));
    }

    int m_minVertices = 3;
    std::vector<RefDocInfo> m_refs;
    std::vector<std::vector<Base::Vector3d>> m_candidates;
    std::vector<Base::Vector3d> m_polyline;
    QComboBox* m_dtmCombo = nullptr;
    QComboBox* m_refCombo = nullptr;
    QComboBox* m_layerCombo = nullptr;
    QComboBox* m_unitCombo = nullptr;
    QListWidget* m_list = nullptr;
    QLabel* m_info = nullptr;
};

// 挖孔/裁剪/断面 的共同前置：有 DTM、且存在可用的 DWG 折线来源
bool preparePolyOp(const QString& title,
                   std::vector<SWDTM::FeatureDTM*>& dtms,
                   SWDTM::FeatureDTM*& targetDefault)
{
    dtms = collectDocDtms(App::GetApplication().getActiveDocument());
    if (dtms.empty()) {
        QMessageBox::warning(Gui::getMainWindow(),
                             title,
                             QObject::tr("The active document contains no DTM object.\n"
                                         "Create a DTM and build its TIN first."));
        return false;
    }
    if (scanDwgRefDocs().empty()) {
        QMessageBox::warning(
            Gui::getMainWindow(),
            title,
            QObject::tr("No open document contains DWG line objects "
                        "(SWDWG::DWGLineGroup) to take the polyline from.\n"
                        "Open the .fcstd produced from an imported DWG first; it is used "
                        "read-only."));
        return false;
    }
    targetDefault = preferredDtm(dtms);
    return true;
}

}  // namespace

//===========================================================================
// CmdSWDTMCutHole 用折线挖孔（多边形内部变 void）
//===========================================================================
DEF_STD_CMD(CmdSWDTMCutHole)

CmdSWDTMCutHole::CmdSWDTMCutHole()
    : Command("SWDTM_CutHole")
{
    sAppModule = "SWDTM";
    sGroup = QT_TR_NOOP("SWDTM");
    sMenuText = QT_TR_NOOP("Cut Hole by Polygon");
    sToolTipText = QT_TR_NOOP(
        "Cut a hole (void) into the DTM using a polyline from a DWG layer");
    sWhatsThis = "SWDTM_CutHole";
    sStatusTip = QT_TR_NOOP("Cut a hole into the selected DTM from a polyline");
    sPixmap = "SWDTM_CutHole";
}

void CmdSWDTMCutHole::activated(int)
{
    const QString title = QObject::tr("Cut Hole by Polygon");
    std::vector<SWDTM::FeatureDTM*> dtms;
    SWDTM::FeatureDTM* targetDefault = nullptr;
    if (!preparePolyOp(title, dtms, targetDefault)) {
        return;
    }

    PolyPickDialog dlg(
        title,
        QObject::tr("Cuts a void into the DTM using a polyline from a DWG layer.\n"
                    "The polyline is closed automatically; everything inside becomes a void "
                    "(no triangles, queries there report drapeFlag = 2)."),
        QObject::tr("Hole boundary polyline"),
        dtms,
        targetDefault,
        3,
        Gui::getMainWindow());
    if (dlg.exec() != QDialog::Accepted) {
        return;
    }
    SWDTM::FeatureDTM* target = dlg.targetObject();
    if (!target) {
        return;
    }

    if (!prepareTin({target}, title)) {
        return;
    }

    const int triBefore = static_cast<int>(target->Triangles.getSize() / 3);
    if (!target->cutHole(dlg.polyline())) {
        // 挖孔（库 INTERNAL 裁剪）对个别多边形几何敏感，实测会报
        // `Line Before Point Insert Error`：同一形状换个朝向/尺寸即可通过。
        // 这里给出可操作的下一步，而不是笼统的"失败"。
        QMessageBox::warning(
            Gui::getMainWindow(),
            title,
            QObject::tr("Cutting the hole failed in the DTM library.\n\n"
                        "The library is picky about some boundary geometries (it reports "
                        "\"Line Before Point Insert Error\"). Try rotating, moving or resizing "
                        "the polyline slightly.\n\n"
                        "Note: \"Clip to Polygon\" (keep inside) accepts the same polyline "
                        "without that restriction — use it if you only need the range."));
        return;
    }
    const int triAfter = static_cast<int>(target->Triangles.getSize() / 3);
    const int voids = static_cast<int>(target->VoidLines.getSize());
    Base::Console().message(
        "[SWDTM] cutHole: polygon %d vertices, triangles %d -> %d, void boundaries %d\n",
        static_cast<int>(dlg.polyline().size()),
        triBefore,
        triAfter,
        voids);

    QMessageBox::information(
        Gui::getMainWindow(),
        title,
        QObject::tr("%1\n\nPolygon vertices : %2\nTriangles        : %3 -> %4\n"
                    "Void boundaries  : %5\n\n"
                    "The TIN cache was replaced by the cut result; call buildTIN() in Python "
                    "to rebuild from the stored input.")
            .arg(dtmItemText(target))
            .arg(static_cast<int>(dlg.polyline().size()))
            .arg(triBefore)
            .arg(triAfter)
            .arg(voids));
}

//===========================================================================
// CmdSWDTMClipByPolygon 裁剪到多边形（只保留内部，典型用途：按红线范围算量）
//===========================================================================
DEF_STD_CMD(CmdSWDTMClipByPolygon)

CmdSWDTMClipByPolygon::CmdSWDTMClipByPolygon()
    : Command("SWDTM_ClipByPolygon")
{
    sAppModule = "SWDTM";
    sGroup = QT_TR_NOOP("SWDTM");
    sMenuText = QT_TR_NOOP("Clip to Polygon");
    sToolTipText = QT_TR_NOOP(
        "Keep only the part of the DTM inside a polyline from a DWG layer");
    sWhatsThis = "SWDTM_ClipByPolygon";
    sStatusTip = QT_TR_NOOP("Clip the selected DTM to a polyline range");
    sPixmap = "SWDTM_ClipByPolygon";
}

void CmdSWDTMClipByPolygon::activated(int)
{
    const QString title = QObject::tr("Clip to Polygon");
    std::vector<SWDTM::FeatureDTM*> dtms;
    SWDTM::FeatureDTM* targetDefault = nullptr;
    if (!preparePolyOp(title, dtms, targetDefault)) {
        return;
    }

    PolyPickDialog dlg(
        title,
        QObject::tr("Keeps only the part of the DTM inside a polyline from a DWG layer "
                    "(typical use: a red-line range).\n"
                    "Everything outside is discarded; queries outside report drapeFlag = 0. "
                    "For the opposite (a void inside) use Cut Hole."),
        QObject::tr("Range polyline (kept inside)"),
        dtms,
        targetDefault,
        3,
        Gui::getMainWindow());
    if (dlg.exec() != QDialog::Accepted) {
        return;
    }
    SWDTM::FeatureDTM* target = dlg.targetObject();
    if (!target) {
        return;
    }

    if (!prepareTin({target}, title)) {
        return;
    }

    const PolyInfo info = measurePolyline(dlg.polyline());
    const int triBefore = static_cast<int>(target->Triangles.getSize() / 3);
    if (!target->clipToPolygon(dlg.polyline(), true)) {
        warnNeedTin(title);
        return;
    }
    const int triAfter = static_cast<int>(target->Triangles.getSize() / 3);
    Base::Console().message(
        "[SWDTM] clipToPolygon(keepInside): polygon %d vertices (%.3f m²), triangles %d -> %d\n",
        info.vertices,
        info.areaMm2 / 1.0e6,
        triBefore,
        triAfter);

    QMessageBox::information(
        Gui::getMainWindow(),
        title,
        QObject::tr("%1\n\nPolygon vertices : %2  (%3 m²)\nTriangles        : %4 -> %5\n\n"
                    "The TIN cache was replaced by the clip result; call buildTIN() in Python "
                    "to rebuild from the stored input.")
            .arg(dtmItemText(target))
            .arg(info.vertices)
            .arg(info.areaMm2 / 1.0e6, 0, 'f', 2)
            .arg(triBefore)
            .arg(triAfter));
}

//===========================================================================
// CmdSWDTMSection 沿折线做断面采样
//===========================================================================
DEF_STD_CMD(CmdSWDTMSection)

CmdSWDTMSection::CmdSWDTMSection()
    : Command("SWDTM_Section")
{
    sAppModule = "SWDTM";
    sGroup = QT_TR_NOOP("SWDTM");
    sMenuText = QT_TR_NOOP("Cross Section Along Polyline");
    sToolTipText = QT_TR_NOOP(
        "Sample the DTM along a polyline and store the section samples");
    sWhatsThis = "SWDTM_Section";
    sStatusTip = QT_TR_NOOP("Sample a cross section along a polyline");
    sPixmap = "SWDTM_Section";
}

void CmdSWDTMSection::activated(int)
{
    const QString title = QObject::tr("Cross Section");
    std::vector<SWDTM::FeatureDTM*> dtms;
    SWDTM::FeatureDTM* targetDefault = nullptr;
    if (!preparePolyOp(title, dtms, targetDefault)) {
        return;
    }

    PolyPickDialog dlg(
        title,
        QObject::tr("Samples the DTM along a polyline (a road centre line, a cross-section "
                    "line, ...).\nThe library densifies the line along the terrain; the "
                    "samples go to SectionPoints / SectionLines / SectionTypes.\n"
                    "Turn on ShowSection to display the sampled trace in the 3D view."),
        QObject::tr("Section polyline"),
        dtms,
        targetDefault,
        2,
        Gui::getMainWindow());
    if (dlg.exec() != QDialog::Accepted) {
        return;
    }
    SWDTM::FeatureDTM* target = dlg.targetObject();
    if (!target) {
        return;
    }

    if (!prepareTin({target}, title)) {
        return;
    }

    const long numSamples = target->sectionAlong(dlg.polyline());
    if (numSamples < 0) {
        warnNeedTin(title);
        return;
    }

    // 出范围(0)/进 void(4) 的采样点数是判断"这条断面是否有效"的关键指标
    const std::vector<Base::Vector3d>& pts = target->SectionPoints.getValues();
    const std::vector<long>& types = target->SectionTypes.getValues();
    int outside = 0;
    int inVoid = 0;
    double zmin = 0.0;
    double zmax = 0.0;
    for (std::size_t i = 0; i < pts.size(); ++i) {
        const long t = (i < types.size()) ? types[i] : 1;
        if (t == 0) {
            ++outside;
        }
        else if (t == 4) {
            ++inVoid;
        }
        if (i == 0 || pts[i].z < zmin) {
            zmin = pts[i].z;
        }
        if (i == 0 || pts[i].z > zmax) {
            zmax = pts[i].z;
        }
    }
    Base::Console().message(
        "[SWDTM] section: %ld samples, z=%.3f..%.3f mm, outside TIN %d, in void %d\n",
        numSamples,
        zmin,
        zmax,
        outside,
        inVoid);

    QMessageBox::information(
        Gui::getMainWindow(),
        title,
        QObject::tr("%1\n\nPolyline vertices : %2\nSamples           : %3\n"
                    "Elevation range   : %4 .. %5 mm\nOutside the TIN   : %6\n"
                    "Inside a void     : %7\n\n"
                    "Displayed as an orange line once ShowSection is on.")
            .arg(dtmItemText(target))
            .arg(static_cast<int>(dlg.polyline().size()))
            .arg(numSamples)
            .arg(zmin, 0, 'f', 3)
            .arg(zmax, 0, 'f', 3)
            .arg(outside)
            .arg(inVoid));
}

void CreateSWDTMCommands(void)
{
    Gui::CommandManager& rcCmdMgr = Gui::Application::Instance->commandManager();
    rcCmdMgr.addCommand(new CmdSWDTMTest());
    rcCmdMgr.addCommand(new CmdSWDTMCreateDTM());
    rcCmdMgr.addCommand(new CmdSWDTMTextLayerDTM());
    rcCmdMgr.addCommand(new CmdSWDTMVolume());
    rcCmdMgr.addCommand(new CmdSWDTMMerge());
    rcCmdMgr.addCommand(new CmdSWDTMSlopeLines());
    rcCmdMgr.addCommand(new CmdSWDTMCutHole());
    rcCmdMgr.addCommand(new CmdSWDTMClipByPolygon());
    rcCmdMgr.addCommand(new CmdSWDTMSection());
}
