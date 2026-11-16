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

#include "PreCompiled.h"

#include "ViewProviderDTM.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <unordered_map>

#include <QEvent>
#include <QImage>
#include <QMenu>
#include <QTimer>

#include <Inventor/nodes/SoAnnotation.h>
#include <Inventor/nodes/SoSeparator.h>
#include <Inventor/nodes/SoGroup.h>
#include <Inventor/nodes/SoMaterial.h>
#include <Inventor/nodes/SoText2.h>
#include <Inventor/nodes/SoTranslation.h>

#include <App/Document.h>
#include <App/DocumentObject.h>
#include <Base/Quantity.h>
#include <Gui/Application.h>
#include <Gui/BitmapFactory.h>
#include <Gui/Document.h>
#include <Gui/MainWindow.h>
#include <Gui/Selection/SoFCSelection.h>
#include <Gui/View3DInventor.h>
#include <Gui/View3DInventorViewer.h>

#include "../App/FeatureDTM.h"

using namespace SWDTMGui;

namespace
{
// 独立编辑窗口的"首次显示即 fit all"过滤器：
// 窗口 show() 后映射/视口尺寸可能尚未就绪，此时 viewAll() 的
// 取景基准无效（getBoundingBox 返回空盒），直接调用或 singleShot(0)
// 都会错过时机。这里监听窗口的 Resize 事件，等窗口拿到有效尺寸后
// 自动执行一次 viewAll，然后自我移除。
class FitAllOnResizeFilter : public QObject
{
public:
    explicit FitAllOnResizeFilter(Gui::View3DInventor* view)
        : QObject(view)
        , m_view(view)
    {
        m_view->installEventFilter(this);
    }

protected:
    bool eventFilter(QObject* obj, QEvent* ev) override
    {
        if (obj == m_view && ev->type() == QEvent::Resize) {
            const auto* re = static_cast<QResizeEvent*>(ev);
            if (re->size().width() > 0 && re->size().height() > 0) {
                m_view->removeEventFilter(this);
                m_view->viewAll();
                deleteLater();
                return false;
            }
        }
        return QObject::eventFilter(obj, ev);
    }

private:
    QPointer<Gui::View3DInventor> m_view;
};

// HSV(h 0..360, s/v 0..1) -> RGB
void hsvToRgb(double hue, double s, double v, float rgb[3])
{
    int i = static_cast<int>(hue / 60.0) % 6;
    double f = hue / 60.0 - i;
    double p = v * (1.0 - s);
    double q = v * (1.0 - f * s);
    double tt = v * (1.0 - (1.0 - f) * s);
    double r, g, b;
    switch (i) {
        case 0: r = v;  g = tt; b = p;   break;
        case 1: r = q;  g = v;  b = p;   break;
        case 2: r = p;  g = v;  b = tt;  break;
        case 3: r = p;  g = q;  b = v;   break;
        case 4: r = tt; g = p;  b = v;   break;
        default: r = v; g = p;  b = q;   break;
    }
    rgb[0] = static_cast<float>(r);
    rgb[1] = static_cast<float>(g);
    rgb[2] = static_cast<float>(b);
}

// 等高线按高程着色，色带参考 imgui_tin_viewer.cpp 的 zColor：
// 低处蓝(240°) → 青 → 绿 → 黄 → 高处红(0°)，纯色饱和（HSV 色相线性插值）。
void contourZColor(double z, double zMin, double zMax, float rgb[3])
{
    double t = (zMax > zMin) ? (z - zMin) / (zMax - zMin) : 0.5;
    t = std::clamp(t, 0.0, 1.0);
    hsvToRgb((1.0 - t) * 240.0, 1.0, 1.0, rgb);  // 240°(蓝) -> 0°(红)
}

// 等高线逐顶点着色的高程范围：首曲线与计曲线**两套颜色必须共用同一个范围**，
// 否则同一高程在加粗那套上会显示成另一种颜色（2026-09-22 踩过，见 §4.7）。
// 空数据返回 (0,0)：此时 contourZColor 退化成单色，不会除零。
void contourZRange(const std::vector<Base::Vector3d>& cpts, double& zMin, double& zMax)
{
    zMin = zMax = 0.0;
    if (cpts.empty()) {
        return;
    }
    zMin = zMax = cpts.front().z;
    for (const auto& p : cpts) {
        zMin = std::min(zMin, p.z);
        zMax = std::max(zMax, p.z);
    }
}

// 坡度着色（ShadeMode=Slope）：0° 绿(120°) → 30° 黄(60°) → 45° 及以上红(0°)
void slopeShadeColor(double slopeDeg, float rgb[3])
{
    const double t = std::clamp(slopeDeg / 45.0, 0.0, 1.0);
    hsvToRgb((1.0 - t) * 120.0, 1.0, 1.0, rgb);
}

// 坡向着色（ShadeMode=Aspect）：色相直接编码方位 —— 北(0°)红 → 东(90°)黄绿
// → 南(180°)青 → 西(270°)紫，便于肉眼判断朝向。
void aspectShadeColor(double aspectDeg, float rgb[3])
{
    double hue = std::fmod(aspectDeg, 360.0);
    if (hue < 0.0) {
        hue += 360.0;
    }
    hsvToRgb(hue, 1.0, 1.0, rgb);
}

// 等高线高程注记的文字：按**用户单位方案**换算（默认 mm 方案 → "3700000 mm"，
// 用户换成 m 方案 → "3700 m"），小数位随量级收敛，单位取方案里的符号。
//
// 为什么不用 `Base::Quantity::getUserString()` 现成的字符串：那条路会带上本地化的
// 小数分隔符（"，"）和单位名，而 Coin 的字体只保证渲染 ASCII —— 单位名一旦被翻译
// 就会变成方块/乱码。这里只借它取「换算系数 + 单位符号」（"mm"/"m"/"in" 都是
// ASCII），数字自己按 C 语言环境格式化。
//
// ⚠️ 注记用 **SoText2** 绘制，它用 Coin 的字体渲染：英制方案的英寸符号 " 之类仍是
// ASCII，但万一单位串里出现非 ASCII（如 ′ ″ 或翻译过的单位名），字体可能画出乱码
// ⇒ 这里直接把 >127 的字节丢掉，宁可少一个符号也别出方块。
std::string contourLabelText(double z)
{
    Base::Quantity q(z, Base::Unit::Length);
    double factor = 1.0;   // schemaTranslate 的约定：显示值 = 内部值 / factor
    std::string unit;
    q.getUserString(factor, unit);
    if (!(factor > 0.0)) {
        factor = 1.0;
    }
    const double value = z / factor;
    const double magnitude = std::abs(value);
    int decimals = magnitude < 10.0 ? 2 : (magnitude < 1000.0 ? 1 : 0);
    // 计曲线高程常是间距的非整倍（如 12.5 m 间距 ⇒ 1862.5）：整数位规则会把它抹成
    // "1863"，这里补一位小数；mm 方案下这些值本来就是整数 ⇒ 不受影响。
    if (decimals == 0 && std::abs(value - std::round(value)) > 1e-6) {
        decimals = 1;
    }
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.*f", decimals, value);
    std::string text(buffer);
    if (!unit.empty()) {
        text += ' ';
        text += unit;
    }
    text.erase(std::remove_if(text.begin(),
                             text.end(),
                             [](unsigned char c) {
                                 return c > 127;
                             }),
               text.end());
    return text;
}

}  // namespace

PROPERTY_SOURCE(SWDTMGui::ViewProviderDTM, Gui::ViewProviderGeometryObject)

ViewProviderDTM::ViewProviderDTM()
{
    pcHighlight = Gui::ViewProviderBuilder::createSelection();
    pcHighlight->ref();
    pcCoords = new SoCoordinate3();
    pcCoords->ref();
    pcFaceSet = new SoIndexedFaceSet();
    pcFaceSet->ref();
    pcLineSet = new SoIndexedLineSet();
    pcLineSet->ref();
    pcTriGroup = new SoSeparator();
    pcTriGroup->ref();
    pcShadeMaterial = new SoMaterial();
    pcShadeMaterial->ref();
    pcShadeBinding = new SoMaterialBinding();
    pcShadeBinding->ref();
    pcTriSwitch = new SoSwitch();
    pcTriSwitch->ref();
    pcEdgeSwitch = new SoSwitch();
    pcEdgeSwitch->ref();
    pcContourSwitch = new SoSwitch();
    pcContourSwitch->ref();
    pcContourCoords = new SoCoordinate3();
    pcContourCoords->ref();
    pcContourMaterial = new SoMaterial();
    pcContourMaterial->ref();
    pcContourBinding = new SoMaterialBinding();
    pcContourBinding->ref();
    pcContourSet = new SoIndexedLineSet();
    pcContourSet->ref();
    pcIndexContourBinding = new SoMaterialBinding();
    pcIndexContourBinding->ref();
    pcIndexContourGroup = new SoSeparator();
    pcIndexContourGroup->ref();
    pcIndexContourDrawStyle = new SoDrawStyle();
    pcIndexContourDrawStyle->ref();
    pcContourLabelSwitch = new SoSwitch();
    pcContourLabelSwitch->ref();
    pcContourLabelGroup = new SoSeparator();
    pcContourLabelGroup->ref();
    pcContourLabelFont = new SoFont();
    pcContourLabelFont->ref();
    pcContourLabelMaterial = new SoMaterial();
    pcContourLabelMaterial->ref();
    pcContourLabelLight = new SoLightModel();
    pcContourLabelLight->ref();
    pcContourLabelPick = new SoPickStyle();
    pcContourLabelPick->ref();
    pcVoidSwitch = new SoSwitch();
    pcVoidSwitch->ref();
    pcVoidCoords = new SoCoordinate3();
    pcVoidCoords->ref();
    pcVoidMaterial = new SoMaterial();
    pcVoidMaterial->ref();
    pcVoidBinding = new SoMaterialBinding();
    pcVoidBinding->ref();
    pcVoidSet = new SoIndexedLineSet();
    pcVoidSet->ref();
    pcVoidDrawStyle = new SoDrawStyle();
    pcVoidDrawStyle->ref();
    pcSlopeLineSwitch = new SoSwitch();
    pcSlopeLineSwitch->ref();
    pcSlopeLineCoords = new SoCoordinate3();
    pcSlopeLineCoords->ref();
    pcSlopeLineMaterial = new SoMaterial();
    pcSlopeLineMaterial->ref();
    pcSlopeLineBinding = new SoMaterialBinding();
    pcSlopeLineBinding->ref();
    pcSlopeLineSet = new SoIndexedLineSet();
    pcSlopeLineSet->ref();
    pcSlopeLineDrawStyle = new SoDrawStyle();
    pcSlopeLineDrawStyle->ref();
    pcSectionSwitch = new SoSwitch();
    pcSectionSwitch->ref();
    pcSectionCoords = new SoCoordinate3();
    pcSectionCoords->ref();
    pcSectionMaterial = new SoMaterial();
    pcSectionMaterial->ref();
    pcSectionBinding = new SoMaterialBinding();
    pcSectionBinding->ref();
    pcSectionSet = new SoIndexedLineSet();
    pcSectionSet->ref();
    pcSectionDrawStyle = new SoDrawStyle();
    pcSectionDrawStyle->ref();
    pcEdgeDrawStyle = new SoDrawStyle();
    pcEdgeDrawStyle->ref();
    pcEdgeMaterial = new SoMaterial();
    pcEdgeMaterial->ref();
    pcEdgeBinding = new SoMaterialBinding();
    pcEdgeBinding->ref();
    pcTexture = new SoTexture2();
    pcTexture->ref();
    pcTexCoords = new SoTextureCoordinate2();
    pcTexCoords->ref();
    // 恢复期批尾统一重建的定时器（非 QObject 接收者，须用成员定时器管理生命周期）
    m_sceneFlushTimer = new QTimer(nullptr);
    m_sceneFlushTimer->setSingleShot(true);
    QObject::connect(m_sceneFlushTimer, &QTimer::timeout, [this]() {
        this->flushPendingSceneUpdate();
    });
}

ViewProviderDTM::~ViewProviderDTM()
{
    if (m_sceneFlushTimer) {
        m_sceneFlushTimer->stop();
        delete m_sceneFlushTimer;
        m_sceneFlushTimer = nullptr;
    }

    pcHighlight->unref();
    pcCoords->unref();
    pcFaceSet->unref();
    pcLineSet->unref();
    pcTriGroup->unref();
    pcShadeMaterial->unref();
    pcShadeBinding->unref();
    pcTriSwitch->unref();
    pcEdgeSwitch->unref();
    pcContourSwitch->unref();
    pcContourCoords->unref();
    pcContourMaterial->unref();
    pcContourBinding->unref();
    pcContourSet->unref();
    pcIndexContourBinding->unref();
    pcIndexContourGroup->unref();
    pcIndexContourDrawStyle->unref();
    pcContourLabelSwitch->unref();
    pcContourLabelGroup->unref();
    pcContourLabelFont->unref();
    pcContourLabelMaterial->unref();
    pcContourLabelLight->unref();
    pcContourLabelPick->unref();
    pcVoidSwitch->unref();
    pcVoidCoords->unref();
    pcVoidMaterial->unref();
    pcVoidBinding->unref();
    pcVoidSet->unref();
    pcVoidDrawStyle->unref();
    pcSlopeLineSwitch->unref();
    pcSlopeLineCoords->unref();
    pcSlopeLineMaterial->unref();
    pcSlopeLineBinding->unref();
    pcSlopeLineSet->unref();
    pcSlopeLineDrawStyle->unref();
    pcSectionSwitch->unref();
    pcSectionCoords->unref();
    pcSectionMaterial->unref();
    pcSectionBinding->unref();
    pcSectionSet->unref();
    pcSectionDrawStyle->unref();
    pcEdgeDrawStyle->unref();
    pcEdgeMaterial->unref();
    pcEdgeBinding->unref();
    pcTexture->unref();
    pcTexCoords->unref();
}

void ViewProviderDTM::attach(App::DocumentObject* pcObject)
{
    // 调用父类的 attach 以建立显示模式框架
    ViewProviderGeometryObject::attach(pcObject);

    // ★ 视图属性 `Selectable` 默认关掉（用户口径 2026-09-22："默认把 FeatureDTM 的视图属性
    //   Selectable 设为 false，不允许选"）：DTM 是结果对象，鼠标点一下就选中很碍事
    //   （在曲面/等高线上浏览、平移、量断面时尤其明显）。
    //   老文档里这个值可能存着 true ⇒ finishRestoring() 里恢复完属性后再压一次。
    Selectable.setValue(false);

    pcHighlight->objectName = pcObject->getNameInDocument();
    pcHighlight->documentName = pcObject->getDocument()->getName();
    pcHighlight->subElementName = "Main";

    // 三角面与边线分别挂到开关节点下，供 ShowTriangles/ShowEdges 控制显隐。
    // 贴图节点（UV 坐标 + 纹理图像）放在三角面之前，只作用于 pcFaceSet。
    //
    // ★ 关键：pcTexCoords/pcTexture 是状态节点，若直接挂在 pcTriSwitch 下，
    //   状态会沿场景图继续向下传播到兄弟节点 pcEdgeSwitch/pcContourSwitch。
    //   等高线 pcContourSet 有 19 万点，而 UV 数组只有 TIN 顶点数（8.3 万），
    //   PER_VERTEX 纹理绑定下渲染等高线会越界访问 UV 数组 → Illegal storage
    //   access（鼠标移动触发重绘/拾取时 SIGSEGV，正是之前崩溃的根因）。
    //   因此用 SoSeparator（pcTriGroup）包裹三角面+贴图，渲染完自动恢复状态，
    //   杜绝纹理状态泄漏到边线与等高线。
    pcTriGroup->addChild(pcTexCoords);
    pcTriGroup->addChild(pcTexture);
    // 逐面着色材质（ShadeMode=Slope/Aspect 时由 buildDisplay 填色；None 时颜色数组为空
    // 且绑定为 OVERALL ⇒ 场景图里等价于不存在，外观与加此功能前完全一致）。
    pcShadeBinding->value = SoMaterialBinding::OVERALL;
    pcTriGroup->addChild(pcShadeMaterial);
    pcTriGroup->addChild(pcShadeBinding);
    pcTriGroup->addChild(pcFaceSet);
    pcTriSwitch->whichChild = SO_SWITCH_ALL;
    pcTriSwitch->addChild(pcTriGroup);
    // 边界线（凸包轮廓）：亮黄色 + 2.0 线宽，在曲面/贴图上醒目。
    pcEdgeDrawStyle->lineWidth = 2.0f;
    pcEdgeDrawStyle->linePattern = 0xffff;
    pcEdgeMaterial->diffuseColor.setValue(1.0f, 0.84f, 0.25f);
    pcEdgeMaterial->emissiveColor.setValue(1.0f, 0.84f, 0.25f);
    pcEdgeSwitch->whichChild = SO_SWITCH_NONE;
    pcEdgeSwitch->addChild(pcEdgeDrawStyle);
    pcEdgeSwitch->addChild(pcEdgeMaterial);
    pcEdgeBinding->value = SoMaterialBinding::OVERALL;
    pcEdgeSwitch->addChild(pcEdgeBinding);
    pcEdgeSwitch->addChild(pcLineSet);

    // 等高线：独立坐标/材质/线集，挂在开关节点下供 ShowContours 控制。
    // 材质绑定为 PER_VERTEX：每个顶点一个颜色（由 buildDisplay 按高程填色），
    // 色带参考 imgui_tin_viewer 的 zColor（蓝→青→绿→黄→红）。
    pcContourBinding->value = SoMaterialBinding::PER_VERTEX;
    // 首曲线：共用坐标 + 逐顶点高程色（蓝 240° → 红 0°）—— 这套在真机上正常渐变。
    // 计曲线（加粗 4.0，用户口径："只需要主等高线加粗 4"）：挂在**后面一个 SoSeparator
    // 里**（按高程级分组的单色材质，见 updateContourDecimation）。
    // ⚠️ 加粗那套的 OVERALL 绑定与 4.0 线宽都放在 `pcIndexContourGroup` **内部**
    //    （每次重建时重新挂上），不让任何状态节点插在首曲线之后 —— 首曲线是"原样正常"
    //    的那套，尽量不给它任何可能受影响的机会。
    pcIndexContourBinding->value = SoMaterialBinding::OVERALL;
    pcIndexContourDrawStyle->lineWidth = 4.0f;
    pcIndexContourDrawStyle->linePattern = 0xffff;
    pcContourSwitch->whichChild = SO_SWITCH_ALL;
    pcContourSwitch->addChild(pcContourBinding);
    pcContourSwitch->addChild(pcContourMaterial);
    pcContourSwitch->addChild(pcContourCoords);
    pcContourSwitch->addChild(pcContourSet);
    pcContourSwitch->addChild(pcIndexContourGroup);

    // 孔洞边界（DTMF_VOID）：孔内不生成三角面，必须用独立的边界线才能看出洞。
    // 红色虚线；材质绑定 OVERALL，避免被等高线的 PER_VERTEX 影响。
    pcVoidDrawStyle->lineWidth = 1.5f;
    pcVoidDrawStyle->linePattern = 0xf0f0;  // 虚线
    pcVoidMaterial->diffuseColor.setValue(0.95f, 0.25f, 0.20f);
    pcVoidMaterial->emissiveColor.setValue(0.95f, 0.25f, 0.20f);
    pcVoidBinding->value = SoMaterialBinding::OVERALL;
    pcVoidSwitch->whichChild = SO_SWITCH_ALL;
    pcVoidSwitch->addChild(pcVoidDrawStyle);
    pcVoidSwitch->addChild(pcVoidMaterial);
    pcVoidSwitch->addChild(pcVoidBinding);
    pcVoidSwitch->addChild(pcVoidCoords);
    pcVoidSwitch->addChild(pcVoidSet);

    // 两曲面边坡线（slopeLinesFrom 的结果）：品红实线 + 2.5 线宽。
    // 独立开关/坐标/材质，避免与等高线的 PER_VERTEX、孔洞的虚线样式互相干扰。
    pcSlopeLineDrawStyle->lineWidth = 2.5f;
    pcSlopeLineDrawStyle->linePattern = 0xffff;  // 实线
    pcSlopeLineMaterial->diffuseColor.setValue(1.0f, 0.15f, 1.0f);
    pcSlopeLineMaterial->emissiveColor.setValue(1.0f, 0.15f, 1.0f);
    pcSlopeLineBinding->value = SoMaterialBinding::OVERALL;
    pcSlopeLineSwitch->whichChild = SO_SWITCH_ALL;
    pcSlopeLineSwitch->addChild(pcSlopeLineDrawStyle);
    pcSlopeLineSwitch->addChild(pcSlopeLineMaterial);
    pcSlopeLineSwitch->addChild(pcSlopeLineBinding);
    pcSlopeLineSwitch->addChild(pcSlopeLineCoords);
    pcSlopeLineSwitch->addChild(pcSlopeLineSet);

    // 断面采样线（sectionAlong 的结果）：橙色实线 + 2.0 线宽，贴在 TIN 上，
    // 用来确认"这条断面到底采了哪一段"。默认关闭（与 ShowVoids/ShowSlopeLines 一致）。
    pcSectionDrawStyle->lineWidth = 2.0f;
    pcSectionDrawStyle->linePattern = 0xffff;
    pcSectionMaterial->diffuseColor.setValue(1.0f, 0.5f, 0.0f);
    pcSectionMaterial->emissiveColor.setValue(1.0f, 0.5f, 0.0f);
    pcSectionBinding->value = SoMaterialBinding::OVERALL;
    pcSectionSwitch->whichChild = SO_SWITCH_NONE;
    pcSectionSwitch->addChild(pcSectionDrawStyle);
    pcSectionSwitch->addChild(pcSectionMaterial);
    pcSectionSwitch->addChild(pcSectionBinding);
    pcSectionSwitch->addChild(pcSectionCoords);
    pcSectionSwitch->addChild(pcSectionSet);

    // 等高线高程注记（ShowContourLabels）：**SoText2 屏幕对齐文字 + 固定像素字号**
    // ⇒ 任意缩放/旋转下都正对相机、大小恒定（用户明确要这个；代价是注记只能水平
    // 排布、无法沿线旋转 —— 要"字头朝坡上/沿线走"只能用世界尺寸的 SoAsciiText）。
    // 每条注记 = SoSeparator{ SoTranslation(落点), SoText2(高程) }，整体再挂在一个
    // **SoAnnotation** 下（关深度测试 ⇒ 文字永不被地形遮住，见 updateContourLabels）。
    // 共用的状态节点（光源/材质/字体/拾取）由 updateContourLabels() 在每次重建时
    // 挂进 pcContourLabelGroup（removeAllChildren 会把它们一起摘掉，故每次重挂）。
    //   SoLightModel(BASE_COLOR)：注记直接用材质原色，不受光照/背面影响；
    //   SoPickStyle(UNPICKABLE)：注记是纯装饰，不参与拾取，避免改变
    //   选择与高亮行为（点文字不该选中 DTM）。
    pcContourLabelLight->model = SoLightModel::BASE_COLOR;
    pcContourLabelMaterial->diffuseColor.setValue(1.0f, 0.95f, 0.35f);
    pcContourLabelMaterial->emissiveColor.setValue(1.0f, 0.95f, 0.35f);
    pcContourLabelFont->name.setValue("Helvetica");  // Coin 缺省字体（与 Sketcher 一致）
    pcContourLabelFont->size.setValue(18.0f);        // 像素字号：固定大小，不随缩放变
                                                    // （14 → 18，用户 2026-09-22："字号再大一点"）
    pcContourLabelPick->style = SoPickStyle::UNPICKABLE;
    // 渲染缓存：文字多时把整棵注记子树冻结成 display list，避免任何视图操作都重走
    // 一遍场景（照抄 SWDWG::ViewProviderDWGText 对文字子树的处理）。
    pcContourLabelGroup->renderCaching = SoSeparator::ON;
    pcContourLabelGroup->boundingBoxCaching = SoSeparator::ON;
    pcContourLabelSwitch->whichChild = SO_SWITCH_NONE;  // 由 applyVisibilitySwitches 决定
    pcContourLabelSwitch->addChild(pcContourLabelGroup);

    // 选择高亮节点：包含坐标、三角面、边线、等高线、孔洞边界，使对象可被拾取
    pcHighlight->addChild(pcCoords);
    pcHighlight->addChild(pcTriSwitch);
    pcHighlight->addChild(pcEdgeSwitch);
    pcHighlight->addChild(pcContourSwitch);
    pcHighlight->addChild(pcContourLabelSwitch);
    pcHighlight->addChild(pcVoidSwitch);
    pcHighlight->addChild(pcSlopeLineSwitch);
    pcHighlight->addChild(pcSectionSwitch);

    // 显示模式：面 + 边线（显隐由 ShowTriangles/ShowEdges 属性控制）
    // 注意：不能把同一 Coin3D 节点同时挂到多个父节点（后者会将其从
    // 前一个父节点中移除），因此只注册这一个显示模式。
    SoGroup* pcFlatRoot = new SoGroup();
    pcFlatRoot->addChild(pcShapeMaterial);
    pcFlatRoot->addChild(pcHighlight);
    addDisplayMaskMode(pcFlatRoot, "Flat Lines");

    // 文档载入恢复期间 attach 时属性尚未就绪，先不建（避免空场景全量构建），
    // 恢复完成后由 finishRestoring() 用最终数据统一构建一次。
    if (!deferRebuild()) {
        buildDisplay();
    }

    // 激活默认显示模式：_iActualMode 默认为 -1（所有模式隐藏），
    // 必须显式 setDisplayMaskMode 才会显示（见 ViewProvider.h）。
    setDisplayMaskMode("Flat Lines");
}

void ViewProviderDTM::buildDisplay()
{
    auto feature = getObject<SWDTM::FeatureDTM>();
    if (!feature) {
        return;
    }

    const std::vector<Base::Vector3d>& verts = feature->TINPoints.getValues();
    const std::vector<long>& tris = feature->Triangles.getValues();
    const std::vector<long>& edges = feature->Edges.getValues();

    // 顶点
    pcCoords->point.setNum(static_cast<int>(verts.size()));
    SbVec3f* p = pcCoords->point.startEditing();
    for (size_t i = 0; i < verts.size(); i++) {
        p[i].setValue(static_cast<float>(verts[i].x),
                      static_cast<float>(verts[i].y),
                      static_cast<float>(verts[i].z));
    }
    pcCoords->point.finishEditing();

    // 三角形面（每个三角形 3 索引 + -1 分隔符）。
    // 防御：越界索引会让 Coin 渲染时访问非法内存（Illegal storage access），
    // 这里在渲染前再做一次范围过滤。
    const int32_t nVerts = static_cast<int32_t>(verts.size());
    // 逐面着色（ShadeMode = Slope/Aspect）：靠"面序号 ↔ TriangleSlopes/Aspects 序号"
    // 一一对应填色。两者都来自库对同一批有效三角形的遍历，顺序一致（测试已钉住该前提）。
    // 若某三角形因索引越界被下面的防御逻辑剔除，面序号就会与属性序号错位 ——
    // 此时直接放弃着色（回退统一材质），避免颜色张冠李戴。
    const std::string shadeMode = feature->ShadeMode.getValueAsString();
    const size_t numTriangles = tris.size() / 3;
    const std::vector<double>* faceVals = nullptr;
    if (shadeMode == "Slope") {
        faceVals = &feature->TriangleSlopes.getValues();
    }
    else if (shadeMode == "Aspect") {
        faceVals = &feature->TriangleAspects.getValues();
    }
    // 属性列表注册时带默认值 ⇒ 未计算时长度是 1 而不是 0。长度与面数不符时
    // 必须**整体放弃着色**：否则逐面取越界会退化成整片白色（比不着色更难看）。
    if (faceVals && faceVals->size() != numTriangles) {
        Base::Console().warning("ViewProviderDTM: ShadeMode=%s but %d attributes for %d "
                                "triangles -> shading skipped\n",
                                shadeMode.c_str(),
                                static_cast<int>(faceVals->size()),
                                static_cast<int>(numTriangles));
        faceVals = nullptr;
    }
    std::vector<SbColor> faceColors;
    bool skippedFace = false;
    std::vector<int32_t> triIdx;
    triIdx.reserve(tris.size() + tris.size() / 3);
    for (size_t i = 0; i + 2 < tris.size(); i += 3) {
        int32_t a = static_cast<int32_t>(tris[i]);
        int32_t b = static_cast<int32_t>(tris[i + 1]);
        int32_t c = static_cast<int32_t>(tris[i + 2]);
        if (a >= 0 && a < nVerts && b >= 0 && b < nVerts && c >= 0 && c < nVerts) {
            triIdx.push_back(a);
            triIdx.push_back(b);
            triIdx.push_back(c);
            triIdx.push_back(-1);
            if (faceVals) {
                const size_t faceNo = triIdx.size() / 4 - 1;  // 刚推入的面序号
                float rgb[3] = {1.0f, 1.0f, 1.0f};
                if (faceNo < faceVals->size()) {
                    if (shadeMode == "Slope") {
                        slopeShadeColor((*faceVals)[faceNo], rgb);
                    }
                    else {
                        aspectShadeColor((*faceVals)[faceNo], rgb);
                    }
                }
                faceColors.emplace_back(rgb[0], rgb[1], rgb[2]);
            }
        }
        else {
            skippedFace = true;
        }
    }
    // 只有"颜色数 == 实际面数"才启用逐面着色，否则退回统一材质
    const size_t numFaces = triIdx.size() / 4;
    if (faceVals && !skippedFace && faceColors.size() == numFaces && numFaces > 0) {
        pcShadeMaterial->diffuseColor.setNum(static_cast<int>(faceColors.size()));
        pcShadeMaterial->diffuseColor.setValues(0,
                                                static_cast<int>(faceColors.size()),
                                                faceColors.data());
        pcShadeBinding->value = SoMaterialBinding::PER_FACE;
    }
    else {
        pcShadeMaterial->diffuseColor.setNum(0);
        pcShadeBinding->value = SoMaterialBinding::OVERALL;
    }
    if (faceVals && (skippedFace || faceColors.size() != numFaces)) {
        Base::Console().warning(
            "ViewProviderDTM: per-face shading skipped (index/attribute mismatch)\n");
    }
    // 注意：setValues 只覆盖开头，不会截短数组。网格缩小时（如 Edges
    // 2814->581）字段尾部会残留旧索引并被继续渲染，必须先 setNum(0) 截断。
    pcFaceSet->coordIndex.setNum(0);
    pcFaceSet->coordIndex.setValues(0, static_cast<int>(triIdx.size()), triIdx.data());

    // 边线（每条边 2 索引 + -1 分隔符）
    std::vector<int32_t> edIdx;
    edIdx.reserve(edges.size() + edges.size() / 2);
    for (size_t i = 0; i + 1 < edges.size(); i += 2) {
        int32_t a = static_cast<int32_t>(edges[i]);
        int32_t b = static_cast<int32_t>(edges[i + 1]);
        if (a >= 0 && a < nVerts && b >= 0 && b < nVerts) {
            edIdx.push_back(a);
            edIdx.push_back(b);
            edIdx.push_back(-1);
        }
    }
    pcLineSet->coordIndex.setNum(0);  // 同上：先截断再覆盖，避免旧索引残留
    pcLineSet->coordIndex.setValues(0, static_cast<int>(edIdx.size()), edIdx.data());

    // 等高线折点（折线划分/显示抽稀用 ContourLines，见 updateContourDecimation）
    const std::vector<Base::Vector3d>& cpts = feature->ContourPoints.getValues();
    pcContourCoords->point.setNum(static_cast<int>(cpts.size()));
    SbVec3f* cp = pcContourCoords->point.startEditing();
    for (size_t i = 0; i < cpts.size(); i++) {
        cp[i].setValue(static_cast<float>(cpts[i].x),
                       static_cast<float>(cpts[i].y),
                       static_cast<float>(cpts[i].z));
    }
    pcContourCoords->point.finishEditing();

    // 等高线按高程着色：先扫完整点集求 z 范围，再为每个顶点赋 zColor。
    // 材质绑定为 PER_VERTEX（颜色索引 = 顶点索引），与坐标数组一一对应，
    // 抽稀只影响 coordIndex，不影响逐顶点颜色。
    // ⚠️ **全部等高线一律按高程着色，不做任何主/次区分**（用户口径 2026-09-22："不要
    //    改颜色，还原回原来的颜色"）。当天试过两种都被否掉并已回退：
    //    ① 计曲线固定亮黄；② 计曲线另拆一条 SoIndexedLineSet 加粗 —— 第 ② 种那条
    //    集合复用同一份坐标时**逐顶点颜色对不上**（整片偏蓝，用户："丢失原来颜色"）。
    //    ⛔ 别再动这段配色逻辑；要加粗请先读 doc/DEVELOPMENT.md §4.7。
    if (!cpts.empty()) {
        // 高程范围：与计曲线那套（updateContourDecimation）**共用同一个** helper，
        // 保证同一高程在两套上颜色一致。
        double zMin = 0.0;
        double zMax = 0.0;
        contourZRange(cpts, zMin, zMax);
        std::vector<SbColor> colors(cpts.size());
        float rgb[3];
        for (size_t i = 0; i < cpts.size(); i++) {
            contourZColor(cpts[i].z, zMin, zMax, rgb);
            colors[i].setValue(rgb[0], rgb[1], rgb[2]);
        }
        pcContourMaterial->diffuseColor.setNum(static_cast<int>(colors.size()));
        pcContourMaterial->diffuseColor.setValues(0, static_cast<int>(colors.size()),
                                                  colors.data());
        // emissive 同色，使等高线不受光照影响、在贴图曲面上保持鲜明
        pcContourMaterial->emissiveColor.setNum(static_cast<int>(colors.size()));
        pcContourMaterial->emissiveColor.setValues(0, static_cast<int>(colors.size()),
                                                   colors.data());
    }
    else {
        pcContourMaterial->diffuseColor.setValue(0.55f, 0.35f, 0.10f);
        pcContourMaterial->emissiveColor.setValue(0.55f, 0.35f, 0.10f);
    }

    // 显示层抽稀与开关刷新（供 MaxContourPoints/Show* 变化时单独复用）
    updateContourDecimation(feature);
    updateContourLabels(feature);
    updateVoidGeometry(feature);
    updateSlopeLineGeometry(feature);
    updateSectionGeometry(feature);
    applyVisibilitySwitches(feature);

    // 贴图
    Base::Console().log("ViewProviderDTM: buildDisplay applying texture...\n");
    applyTexture(feature);
    Base::Console().log("ViewProviderDTM: buildDisplay done\n");
}

void ViewProviderDTM::updateContourDecimation(SWDTM::FeatureDTM* feature)
{
    if (!feature) {
        return;
    }
    // 等高线显示抽稀：19 万点的折线集在鼠标移动触发的重绘/拾取中开销极大，
    // 且在高负载下可能触发虚拟显卡驱动崩溃。MaxContourPoints 限制显示顶点
    // 总数（0 = 不限），只在显示层抽稀，原始属性数据不受影响。
    // 每线预算 = 上限/线数（至少 2 点），超出则等间隔取点并保留首尾。
    const std::vector<Base::Vector3d>& cpts = feature->ContourPoints.getValues();
    const std::vector<long>& clines = feature->ContourLines.getValues();
    std::vector<int32_t> cIdx;  // 首曲线：索引进共用的 pcContourCoords（逐顶点高程色）
    // 计曲线：按**高程级**分组（级 = 平均高程 / 主间距），每级一个单色材质，**叠加**在
    // 首曲线之上（不做排他分流）。
    // ⚠️ 两件事必须同时做到，否则逐顶点颜色会错位（2026-09-22 连续踩过）：
    //   ① 首曲线集合必须收**全部**折线（含计曲线）⇒ 索引连续；
    //   ② 计曲线那套**不能用逐顶点材质**（真机上会回落到材质第 1 个颜色）⇒ 用单色分组。
    // 早先的实现把计曲线从首曲线里**挑出去**（排他分流）⇒ 首曲线索引变**稀疏**，
    // 逐顶点颜色随之错位：高处的线显示成中段的绿（用户："没加粗的渐变色不对"）。
    std::map<long long, std::vector<int32_t>> majorIdx;
    const double majorInterval = feature->majorContourInterval();
    // 分组与取色按**首曲线间距**（= 实际高程级）来，而不是主间距：最高一级常常不是
    // 主间距整数倍（见 FeatureDTM::setTopContourLevel），用主间距会把它并到下面那一级、
    // 颜色也差几米 ⇒ 按级分组才是每个高程级一个准确颜色。
    double levelStep = feature->effectiveContourInterval();
    if (!(levelStep > 0.0)) {
        levelStep = majorInterval / 5.0;  // 退回：主间距 / 5
    }
    const int32_t nCPts = static_cast<int32_t>(cpts.size());
    const long maxDisplayPts = feature->MaxContourPoints.getValue();
    double zMin = 0.0;
    double zMax = 0.0;
    contourZRange(cpts, zMin, zMax);  // 与首曲线同一套色标
    size_t base = 0;
    size_t dispTotal = 0;
    for (size_t k = 0; k < clines.size(); k++) {
        long n = clines[k];
        long step = 1;
        if (maxDisplayPts > 0 && !clines.empty()) {
            long budgetPerLine =
                std::max<long>(2, maxDisplayPts / static_cast<long>(clines.size()));
            if (n > budgetPerLine) {
                step = std::max<long>(1, (n - 1) / (budgetPerLine - 1));
            }
        }
        // 主/次分流：整条线按**平均高程**判定（Spline 平滑后同一条线的 z 有小幅浮动，
        // 取平均比取首点稳；判定容差本身就是"半个首曲线间距"，够用）。与注记用的是
        // 同一个判定（isMajorContourLevel）⇒ 否则会出现"线加粗了但标签不在它上面"。
        bool isMajor = false;
        long long levelKey = 0;
        if (n >= 2 && base + static_cast<size_t>(n) <= cpts.size()) {
            double zsum = 0.0;
            for (long j = 0; j < n; ++j) {
                zsum += cpts[base + static_cast<size_t>(j)].z;
            }
            const double zavg = zsum / static_cast<double>(n);
            isMajor = feature->isMajorContourLevel(zavg);
            if (isMajor && levelStep > 0.0) {
                levelKey = std::llround(zavg / levelStep);
            }
        }
        // 抽稀等间隔取点（保留首尾）
        std::vector<int32_t> lineIdx;
        for (long j = 0; j < n; j += step) {
            const size_t src = base + static_cast<size_t>(j);
            if (src < cpts.size()) {
                lineIdx.push_back(static_cast<int32_t>(src));
                ++dispTotal;
            }
        }
        // 确保折线收尾闭合（步长不整除时补上最后一个点）
        if (n > 1 && (n - 1) % step != 0) {
            const size_t src = base + static_cast<size_t>(n - 1);
            if (src < cpts.size()) {
                lineIdx.push_back(static_cast<int32_t>(src));
                ++dispTotal;
            }
        }
        lineIdx.push_back(-1);  // 折线分隔符
        // ① 首曲线集合：**全部**折线（含计曲线）⇒ 索引连续，逐顶点颜色不错位
        cIdx.insert(cIdx.end(), lineIdx.begin(), lineIdx.end());
        // ② 计曲线：同一条线再进一份自己的高程级分组，用来在上面叠加加粗
        if (isMajor && levelStep > 0.0) {
            auto& vec = majorIdx[levelKey];
            vec.insert(vec.end(), lineIdx.begin(), lineIdx.end());
        }
        base += static_cast<size_t>(n);
    }
    if (maxDisplayPts > 0 && dispTotal < cpts.size()) {
        Base::Console().log("ViewProviderDTM: contours decimated %zu -> %zu points\n",
                            cpts.size(), dispTotal);
    }
    // 首曲线（共用坐标数组 + buildDisplay 里那套逐顶点颜色）
    pcContourSet->coordIndex.setNum(0);  // 先截断再覆盖，避免旧索引残留
    pcContourSet->coordIndex.setValues(0, static_cast<int>(cIdx.size()), cIdx.data());
    // 计曲线：一个高程级 = 一个 SoSeparator{ 单色材质, 线集 }。
    // 颜色取**该级的标称高程**（级 × 首曲线间距）在同一条色带上的颜色 ⇒ 与旁边首曲线连续。
    pcIndexContourGroup->removeAllChildren();
    // 加粗分支自己的状态节点（放在分组内部，见 attach 的说明）
    pcIndexContourGroup->addChild(pcIndexContourBinding);   // OVERALL：单色材质按级生效
    pcIndexContourGroup->addChild(pcIndexContourDrawStyle); // lineWidth 4.0
    float rgb[3];
    for (const auto& kv : majorIdx) {
        const double levelZ = static_cast<double>(kv.first) * levelStep;
        contourZColor(levelZ, zMin, zMax, rgb);
        auto* mat = new SoMaterial();
        mat->diffuseColor.setValue(rgb[0], rgb[1], rgb[2]);
        mat->emissiveColor.setValue(rgb[0], rgb[1], rgb[2]);  // 同首曲线：不受光照影响
        auto* lines = new SoIndexedLineSet();
        lines->coordIndex.setNum(static_cast<int>(kv.second.size()));
        lines->coordIndex.setValues(0, static_cast<int>(kv.second.size()), kv.second.data());
        auto* sep = new SoSeparator();
        sep->addChild(mat);
        sep->addChild(lines);
        pcIndexContourGroup->addChild(sep);
    }
}

// 等高线高程注记：读 ContourPoints/ContourLines，**只标计曲线（主等高线）**：
//   ① 计曲线 = `FeatureDTM::isMajorContourLevel(z)` 为真的那些线：高程落在主间距
//      （= 5 × 有效等高线间距）整数倍上；**例外**：数据**最高一级**也算计曲线
//      （见 `FeatureDTM::topContourLevel()`，否则最高处一条加粗/注记都没有）；
//   ② **每个计曲线级至少标一处**：先取该级**最长**的一条（不设长度门槛），其余碎段
//      按长度门槛 + **按级的**空间去重补充（比"每级只一处"密、比"每段一处"稀）；
//   ③ 最高一级排到**队首**（去重是先到先得，排最前才不会被邻线吃掉）；
//   ④ 文字用 **SoText2**（屏幕对齐 + 固定像素字号 = 18 px，缩放时大小不变），写**名义
//      高程**（按**首曲线间距**取整到实际高程级 —— 例 `702.5 m`，不是按主间距取整的
//      `700 m`；也不是折线实测平均高程 ⇒ 不会出现 "1862.47" 这种数）；
//   ⑤ 注记整体挂在 **SoAnnotation** 下（见下），按用户选择**不断开等高线**。
// **纯显示层** —— 不写任何属性、不落盘、不参与建网。
//
// ⚠️ **SoAnnotation 不能省**（2026-09-22 用户截图："现在看不见标签"）：注记落在
// 等高线上，只是被**地表自己挡住** —— 起伏地形里从任何视角看，绝大多数注记都在
// 山体背面/被前景曲面遮住，只有地形边缘那一圈能看见。SoAnnotation 渲染子树时
// **关闭深度测试**，文字永远画在最上层，这样整幅图都能读到高程。
// ⚠️ 三个坑（都实测踩过）：
//   1. **别给每条折线都注**：用户数据的等高线是碎的，逐段全注实测"整条走廊糊成
//      一团黄"（3,567 条注记，固定像素字号必然叠死）。
//   2. **别用"按高程排序后每 5 条折线标一条"**（2026-09-22 之前的口径）：那是把
//      "每 5 段里的那一段"当计曲线，与真实计曲线无关 —— 产品口径应是**按高程判定**。
//   3. **别按"每 5 个高程级取一条"再乘间距**：级号基准由库决定，早期版本用
//      "绝对级号 % N == 0" 出现过"整幅图一条都不标"（见 git 历史与笔记 §17）。
void ViewProviderDTM::updateContourLabels(SWDTM::FeatureDTM* feature)
{
    // 先清空：关掉开关时也走这条路，把上万个节点释放掉
    pcContourLabelGroup->removeAllChildren();
    // removeAllChildren() 会把共用状态节点一并摘掉，重建时重新挂上（顺序：
    // 光源 → 材质 → 字体 → 拾取，之后是装注记的 SoAnnotation）
    pcContourLabelGroup->addChild(pcContourLabelLight);
    pcContourLabelGroup->addChild(pcContourLabelMaterial);
    pcContourLabelGroup->addChild(pcContourLabelFont);
    pcContourLabelGroup->addChild(pcContourLabelPick);
    // ★ 注记挂 SoAnnotation 下：渲染子树时**关闭深度测试**，文字永远画在最上层。
    //   不加会被地形自己挡住 —— 起伏地形里从任何视角看，注记基本都在曲面背面，
    //   只有地形边缘那一圈可见（用户截图："现在看不见标签"）。
    auto* anno = new SoAnnotation();
    pcContourLabelGroup->addChild(anno);

    if (!feature || !feature->ShowContourLabels.getValue()) {
        return;
    }
    const std::vector<Base::Vector3d>& cpts = feature->ContourPoints.getValues();
    const std::vector<long>& clines = feature->ContourLines.getValues();
    if (cpts.size() < 2 || clines.empty()) {
        return;
    }

    // 包围盒对角线：只用于决定"抬多高"（避免与曲面 z-fighting）
    double minX = cpts[0].x, maxX = minX, minY = cpts[0].y, maxY = minY;
    for (const Base::Vector3d& p : cpts) {
        minX = std::min(minX, p.x);
        maxX = std::max(maxX, p.x);
        minY = std::min(minY, p.y);
        maxY = std::max(maxY, p.y);
    }
    const double diag = std::hypot(maxX - minX, maxY - minY);
    // 抬高一丁点避免与曲面 z-fighting：大坐标下 SbVec3f 只有 float32 精度
    // （6.1e7 mm 的域上约 4 mm），取域对角线的 1e-5 既稳赢深度比较又看不出来。
    const double zOffset = std::max(diag * 1e-5, 1e-3);

    // 逐线准备：平均高程（Spline 平滑后同一条线的高程会小幅浮动，取平均比取首点稳）
    // + 平面长度。长度 0（退化成一个点）的线没有落点、标不出来。
    struct LineInfo
    {
        size_t base;
        long count;
        double z;
        double len;
    };
    std::vector<LineInfo> lines;
    lines.reserve(clines.size());
    size_t base = 0;
    for (size_t li = 0; li < clines.size(); ++li) {
        const long n = clines[li];
        if (n >= 2 && base + static_cast<size_t>(n) <= cpts.size()) {
            double zsum = 0.0;
            double len = 0.0;
            for (long j = 0; j < n; ++j) {
                const Base::Vector3d& p = cpts[base + static_cast<size_t>(j)];
                zsum += p.z;
                if (j > 0) {
                    const Base::Vector3d& q = cpts[base + static_cast<size_t>(j) - 1];
                    len += std::hypot(p.x - q.x, p.y - q.y);
                }
            }
            if (len > 0.0) {
                lines.push_back({base, n, zsum / static_cast<double>(n), len});
            }
        }
        base += static_cast<size_t>(n);
    }

    // ---- 只标计曲线：按高程判定（库不提供主/次，见 doc/DTM_LIBRARY_NOTES.md §11.1）
    // 候选 = 每条够长的计曲线碎段（落在该折线的弧长中点）**加上每个计曲线级的
    // 最长一条**（不设长度门槛 ⇒ 保证每级至少一处）。数量再由**内部上限**（超限时
    // 长线优先）与**按级的**空间去重（域对角线 2% 半径）控制。
    // 节奏/上限/去重半径全是 Gui 侧内部常量，不做成属性（注记只要一个开关，
    // tests/test_dtm_api.py::test_contour_labels 钉住了这一点）。
    const double majorInterval = feature->majorContourInterval();
    if (!(majorInterval > 0.0)) {
        return;  // 现在还判不出主间距（未建网 / 数据不足）
    }
    // 注记文字取整到**实际高程级**（首曲线间距）—— 最高一级不是主间距整数倍，
    // 用主间距会把它的高程写成下面那一级（见 FeatureDTM::setTopContourLevel）
    const double levelStep = feature->effectiveContourInterval() > 0.0
                                 ? feature->effectiveContourInterval()
                                 : majorInterval / 5.0;
    constexpr size_t kMaxLabels = 2000;          // 条数上限（超限时长线优先）
    constexpr double kMinLabelLenRatio = 0.001;  // 短于域对角线 0.1% 的碎段不标
    constexpr double kMinLabelSepRatio = 0.02;   // 注记之间最小间距 = 域对角线 2%
    const double minLabelLen = diag * kMinLabelLenRatio;
    const double minSep = diag * kMinLabelSepRatio;
    std::vector<size_t> chosen;
    chosen.reserve(lines.size());
    // ★ **最高一级必须标出来**（用户 2026-09-22："最高点等高线也要标记"）：山顶那条
    //   往往是个很短的小圈，会被下面两道闸门挡掉 —— "碎段下限长度"（域对角线 0.1%）
    //   和"注记间距去重"（域对角线 2%）。所以单独把它挑出来（该级**最长**的一条，
    //   同高程的碎段里挑最长的），长度不设门槛，并在后面排到队首优先落注记。
    //   判定用 `topContourLevel()`（与加粗同一个规则，见 FeatureDTM::topContourLevel）。
    // 每个计曲线级的**最长一条**先挑出来（`levelBest`）：它**不设长度门槛** ⇒ 保证
    // "每个计曲线级至少标一处"，碎段很短的山顶小圈也不例外（用户："最高点等高线也要
    // 标记"、"部分主等高线没有标记"）。其余碎段仍按长度门槛 + 去重控制密度。
    std::map<long long, size_t> bestOfLevel;  // 级 -> 该级最长线的下标
    for (size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].len <= 0.0 || !feature->isMajorContourLevel(lines[i].z)) {
            continue;
        }
        const long long lv = std::llround(lines[i].z / levelStep);
        const auto it = bestOfLevel.find(lv);
        if (it == bestOfLevel.end() || lines[i].len > lines[it->second].len) {
            bestOfLevel[lv] = i;
        }
    }
    for (size_t i = 0; i < lines.size(); ++i) {
        const auto it = bestOfLevel.find(std::llround(lines[i].z / levelStep));
        const bool levelBest = (it != bestOfLevel.end() && it->second == i);
        if ((levelBest || lines[i].len >= minLabelLen)
            && feature->isMajorContourLevel(lines[i].z)) {
            chosen.push_back(i);
        }
    }
    // 最高一级的候选：山顶点那条要排到队首（去重是"先到先得"，排最前才不会被吃掉）
    size_t topLine = lines.size();
    {
        const auto it = bestOfLevel.find(std::llround(feature->topContourLevel() / levelStep));
        if (it != bestOfLevel.end()) {
            topLine = it->second;
        }
    }
    if (chosen.empty()) {
        return;
    }
    const size_t indexLines = chosen.size();
    // 长线优先（同长度按原始顺序 ⇒ 结果确定可复现）
    std::stable_sort(chosen.begin(), chosen.end(), [&](size_t a, size_t b) {
        return lines[a].len > lines[b].len;
    });
    if (chosen.size() > kMaxLabels) {
        chosen.resize(kMaxLabels);
    }
    // 最高一级插到队首：落注记是"先到先得 + 附近已有注记就跳过"，只有排最前才能保证
    // 山顶点那条一定标上（它是最后一道闸门——空间去重——唯一可能吃掉它的地方）。
    if (topLine != lines.size()) {
        chosen.erase(std::remove(chosen.begin(), chosen.end(), topLine), chosen.end());
        chosen.insert(chosen.begin(), topLine);
        if (chosen.size() > kMaxLabels) {
            chosen.resize(kMaxLabels);  // 只裁掉末尾（最短）的，队首的最高一级保留
        }
    }
    // ⚠️ 为什么还要"空间去重"（2026-09-22 用户两轮反馈的夹缝）：
    //   "每个计曲线**级**只标一处" ⇒ 整幅图只有几十个，局部放大几乎看不到
    //     （用户："主等高线标签大部分没有，只有几十条有"）；
    //   "每条计曲线**碎段**各标一处" ⇒ 实测 385 个，整条走廊糊成一片黄（用户数据
    //     一条高程线被切成二十多段，碎段中位长度只有几十米）。
    //   碎段太碎 ⇒ 只能按**世界尺度**保证注记之间可读：域对角线的 2%。
    //   （用户数据对角线 ≈ 10 km ⇒ 200 m：放大到约 1:4 时正好互不重叠，缩到全图
    //     仍会偏密 —— 要"全图也不密"只能按相机动态增减注记，那是另一件事。）

    // 弧长中点：单趟遍历折线，累计到一半长度就取该点
    auto midPoint = [&](const LineInfo& li, double& outX, double& outY) {
        const double half = li.len * 0.5;
        double acc = 0.0;
        outX = cpts[li.base].x;
        outY = cpts[li.base].y;
        for (long j = 1; j < li.count; ++j) {
            const Base::Vector3d& p1 = cpts[li.base + static_cast<size_t>(j)];
            const Base::Vector3d& p0 = cpts[li.base + static_cast<size_t>(j) - 1];
            acc += std::hypot(p1.x - p0.x, p1.y - p0.y);
            if (acc >= half) {
                outX = p1.x;
                outY = p1.y;
                break;
            }
        }
    };

    // 空间去重：均匀格网 + 3×3 邻域查询（每条 O(1)），已有注记 minSep 半径内不再放
    const double cellSize = minSep > 0.0 ? minSep : 1.0;
    std::vector<std::pair<double, double>> placed;
    std::unordered_map<long long, std::vector<size_t>> cells;
    auto cellKey = [](long gx, long gy) {
        return (static_cast<long long>(gx) << 32) ^ (static_cast<long long>(gy) & 0xffffffffLL);
    };
    size_t emitted = 0;
    // ★ 每个计曲线级**至少标一处**（用户 2026-09-22："部分主等高线没有标记"）：
    //   前面的"碎段下限长度 + 注记间距去重"是两道只认几何、不认高程的闸门，会把
    //   某些级整体吃掉（一条计曲线被切成许多碎段时尤其明显）。所以去重改成
    //   **按级生效**：某一级还没标过时，这条线的注记不受"附近已有注记"限制；
    //   标过之后再按 minSep 去重（保持整体不糊）。
    //   `chosen` 已按"长线优先（且最高一级在队首）"排序 ⇒ 每级第一条被处理的就是
    //   该级最长的碎段，落点最合适。
    std::map<long long, size_t> levelLabeled;  // 级 -> 已标条数
    for (size_t idx : chosen) {
        const LineInfo& li = lines[idx];
        double x = 0.0;
        double y = 0.0;
        midPoint(li, x, y);
        const long gx = static_cast<long>(std::floor(x / cellSize));
        const long gy = static_cast<long>(std::floor(y / cellSize));
        const long long levelKey = std::llround(li.z / levelStep);
        const bool levelCovered = levelLabeled.count(levelKey) > 0;
        bool tooClose = false;
        if (levelCovered) {  // 该级已有注记 ⇒ 才走去重；否则必须给这一级标上
            for (long dx = -1; dx <= 1 && !tooClose; ++dx) {
                for (long dy = -1; dy <= 1 && !tooClose; ++dy) {
                    const auto it = cells.find(cellKey(gx + dx, gy + dy));
                    if (it == cells.end()) {
                        continue;
                    }
                    for (size_t k : it->second) {
                        if (std::hypot(placed[k].first - x, placed[k].second - y) < minSep) {
                            tooClose = true;  // 附近已有注记：这条碎段不再标（不是错误）
                            break;
                        }
                    }
                }
            }
        }
        if (tooClose) {
            continue;
        }
        cells[cellKey(gx, gy)].push_back(placed.size());
        placed.emplace_back(x, y);
        ++emitted;
        ++levelLabeled[levelKey];
        const double level = std::round(li.z / levelStep) * levelStep;  // 名义高程
        auto* textSep = new SoSeparator();
        auto* trans = new SoTranslation();
        trans->translation.setValue(
            SbVec3f(static_cast<float>(x), static_cast<float>(y), static_cast<float>(li.z + zOffset)));
        auto* text = new SoText2();  // 屏幕对齐 + 固定像素字号（缩放时大小不变）
        text->string = contourLabelText(level).c_str();
        text->justification = SoText2::CENTER;
        textSep->addChild(trans);
        textSep->addChild(text);
        anno->addChild(textSep);
    }
    Base::Console().log(
        "ViewProviderDTM: contour labels: %zu index line(s) -> %zu label(s) over %zu "
        "level(s) (min separation %.0f mm, major %.1f, minor %.1f, top level %.1f)\n",
        indexLines,
        emitted,
        levelLabeled.size(),
        minSep,
        majorInterval,
        levelStep,
        feature->topContourLevel());
}




void ViewProviderDTM::updateVoidGeometry(SWDTM::FeatureDTM* feature)
{
    if (!feature) {
        return;
    }
    // 孔洞边界：孔内没有三角面，只有把这些边界画出来用户才能看到"洞"。
    // VoidPoints/VoidLines 是"顶点拼接 + 每线点数"约定，转成 (a,b,-1) 小段。
    const std::vector<Base::Vector3d>& vpts = feature->VoidPoints.getValues();
    const std::vector<long>& vlines = feature->VoidLines.getValues();

    pcVoidCoords->point.setNum(static_cast<int>(vpts.size()));
    if (!vpts.empty()) {
        SbVec3f* p = pcVoidCoords->point.startEditing();
        for (size_t i = 0; i < vpts.size(); i++) {
            p[i].setValue(static_cast<float>(vpts[i].x),
                          static_cast<float>(vpts[i].y),
                          static_cast<float>(vpts[i].z));
        }
        pcVoidCoords->point.finishEditing();
    }

    const int32_t nVPts = static_cast<int32_t>(vpts.size());
    std::vector<int32_t> vIdx;
    size_t base = 0;
    for (size_t k = 0; k < vlines.size(); k++) {
        const long n = vlines[k];
        for (long j = 0; j + 1 < n; j++) {
            const int32_t a = static_cast<int32_t>(base + j);
            const int32_t b = static_cast<int32_t>(base + j + 1);
            if (a >= 0 && a < nVPts && b >= 0 && b < nVPts) {
                vIdx.push_back(a);
                vIdx.push_back(b);
            }
        }
        // 孔洞是闭合环：末点回连首点
        if (n > 2) {
            const int32_t a = static_cast<int32_t>(base + n - 1);
            const int32_t b = static_cast<int32_t>(base);
            if (a >= 0 && a < nVPts && b >= 0 && b < nVPts) {
                vIdx.push_back(a);
                vIdx.push_back(b);
            }
        }
        vIdx.push_back(-1);
        base += static_cast<size_t>(n);
    }
    pcVoidSet->coordIndex.setNum(0);  // 先截断再覆盖，避免旧索引残留
    pcVoidSet->coordIndex.setValues(0, static_cast<int>(vIdx.size()), vIdx.data());
}

// 两曲面边坡线（slopeLinesFrom 的结果；库固定给每段 2 点）。
// 约定：SlopeLinePoints 是所有线段端点顺序拼接，SlopeLines 记录每段点数。
// 未计算过时读到的是属性默认占位值（1 个元素）→ 视为无数据，不画也不告警；
// 只有"看着有数据但长度对不上"才告警（宁可空，也不画错位的线）。
void ViewProviderDTM::updateSlopeLineGeometry(SWDTM::FeatureDTM* feature)
{
    if (!feature) {
        return;
    }
    const std::vector<Base::Vector3d>& spts = feature->SlopeLinePoints.getValues();
    const std::vector<long>& slines = feature->SlopeLines.getValues();

    size_t expect = 0;
    bool plausible = !slines.empty();
    for (size_t k = 0; plausible && k < slines.size(); k++) {
        if (slines[k] < 2) {  // 默认占位值 0 ⇒ 无数据
            plausible = false;
            break;
        }
        expect += static_cast<size_t>(slines[k]);
    }
    if (!plausible || expect != spts.size()) {
        if (plausible) {
            Base::Console().warning(
                "ViewProviderDTM: slope lines skipped (points=%d, declared=%d)\n",
                static_cast<int>(spts.size()),
                static_cast<int>(expect));
        }
        pcSlopeLineCoords->point.setNum(0);
        pcSlopeLineSet->coordIndex.setNum(0);
        return;
    }

    pcSlopeLineCoords->point.setNum(static_cast<int>(spts.size()));
    SbVec3f* p = pcSlopeLineCoords->point.startEditing();
    for (size_t i = 0; i < spts.size(); i++) {
        p[i].setValue(static_cast<float>(spts[i].x),
                      static_cast<float>(spts[i].y),
                      static_cast<float>(spts[i].z));
    }
    pcSlopeLineCoords->point.finishEditing();

    const int32_t nPts = static_cast<int32_t>(spts.size());
    std::vector<int32_t> idx;
    idx.reserve(spts.size() + slines.size());
    size_t base = 0;
    for (size_t k = 0; k < slines.size(); k++) {
        const long n = slines[k];
        for (long j = 0; j + 1 < n; j++) {
            const int32_t a = static_cast<int32_t>(base + static_cast<size_t>(j));
            const int32_t b = static_cast<int32_t>(base + static_cast<size_t>(j) + 1);
            if (a >= 0 && a < nPts && b >= 0 && b < nPts) {
                idx.push_back(a);
                idx.push_back(b);
            }
        }
        idx.push_back(-1);
        base += static_cast<size_t>(n);
    }
    pcSlopeLineSet->coordIndex.setNum(0);
    pcSlopeLineSet->coordIndex.setValues(0, static_cast<int>(idx.size()), idx.data());
}

// 断面采样线（sectionAlong 的结果）：贴在 TIN 上，用来确认"这条断面到底采了哪一段"。
// 与边坡线同一纪律：点数与各段点数之和不符就整体不画（宁可空，不画错位线）。
void ViewProviderDTM::updateSectionGeometry(SWDTM::FeatureDTM* feature)
{
    if (!feature) {
        return;
    }
    const std::vector<Base::Vector3d>& spts = feature->SectionPoints.getValues();
    const std::vector<long>& slines = feature->SectionLines.getValues();

    size_t expect = 0;
    bool plausible = !slines.empty();
    for (size_t k = 0; plausible && k < slines.size(); k++) {
        if (slines[k] < 2) {  // 默认占位值 0 ⇒ 无数据
            plausible = false;
            break;
        }
        expect += static_cast<size_t>(slines[k]);
    }
    if (!plausible || expect != spts.size()) {
        if (plausible) {
            Base::Console().warning(
                "ViewProviderDTM: section line skipped (points=%d, declared=%d)\n",
                static_cast<int>(spts.size()),
                static_cast<int>(expect));
        }
        pcSectionCoords->point.setNum(0);
        pcSectionSet->coordIndex.setNum(0);
        return;
    }

    pcSectionCoords->point.setNum(static_cast<int>(spts.size()));
    SbVec3f* p = pcSectionCoords->point.startEditing();
    for (size_t i = 0; i < spts.size(); i++) {
        p[i].setValue(static_cast<float>(spts[i].x),
                      static_cast<float>(spts[i].y),
                      static_cast<float>(spts[i].z));
    }
    pcSectionCoords->point.finishEditing();

    const int32_t nPts = static_cast<int32_t>(spts.size());
    std::vector<int32_t> idx;
    idx.reserve(spts.size() + slines.size());
    size_t base = 0;
    for (size_t k = 0; k < slines.size(); k++) {
        const long n = slines[k];
        for (long j = 0; j + 1 < n; j++) {
            const int32_t a = static_cast<int32_t>(base + static_cast<size_t>(j));
            const int32_t b = static_cast<int32_t>(base + static_cast<size_t>(j) + 1);
            if (a >= 0 && a < nPts && b >= 0 && b < nPts) {
                idx.push_back(a);
                idx.push_back(b);
            }
        }
        idx.push_back(-1);
        base += static_cast<size_t>(n);
    }
    pcSectionSet->coordIndex.setNum(0);
    pcSectionSet->coordIndex.setValues(0, static_cast<int>(idx.size()), idx.data());
}

void ViewProviderDTM::applyVisibilitySwitches(SWDTM::FeatureDTM* feature)
{
    if (!feature) {
        return;
    }
    // 按属性刷新显隐（仅切 SoSwitch，几何/颜色不变）
    pcTriSwitch->whichChild =
        feature->ShowTriangles.getValue() ? SO_SWITCH_ALL : SO_SWITCH_NONE;
    pcEdgeSwitch->whichChild =
        feature->ShowEdges.getValue() ? SO_SWITCH_ALL : SO_SWITCH_NONE;
    pcContourSwitch->whichChild =
        feature->ShowContours.getValue() ? SO_SWITCH_ALL : SO_SWITCH_NONE;
    // 高程注记只受自己的开关控制（不跟 ShowContours 联动：关掉等高线线体时
    // 仍可只看高程文字，反之亦然 —— 两个开关各管各的，避免"开了却没反应"）
    pcContourLabelSwitch->whichChild =
        feature->ShowContourLabels.getValue() ? SO_SWITCH_ALL : SO_SWITCH_NONE;
    pcVoidSwitch->whichChild =
        feature->ShowVoids.getValue() ? SO_SWITCH_ALL : SO_SWITCH_NONE;
    pcSlopeLineSwitch->whichChild =
        feature->ShowSlopeLines.getValue() ? SO_SWITCH_ALL : SO_SWITCH_NONE;
    pcSectionSwitch->whichChild =
        feature->ShowSection.getValue() ? SO_SWITCH_ALL : SO_SWITCH_NONE;
}

// 加载贴图并计算 UV 坐标。
// UV 映射参考 imgui_tin_viewer.cpp：u=(X-xMin)/(xMax-xMin)，v=(yMax-Y)/(yMax-yMin)
// （v 随 y 翻转，使正北方向在贴图上方）。
void ViewProviderDTM::applyTexture(SWDTM::FeatureDTM* feature)
{
    std::string tex = feature->TextureFile.getValue();
    // EnableTexture = false 时禁用贴图（用于排查 GL 纹理驱动崩溃，
    // 虚拟显卡/远程桌面的大纹理上传可能触发驱动层段错误）。
    if (!feature->EnableTexture.getValue()) {
        tex.clear();
    }
    if (tex.empty()) {
        // 仅在状态变化时清空，避免每次 buildDisplay 重复清理
        if (!m_lastTextureFile.empty()) {
            pcTexture->image.setValue(SbVec2s(0, 0), 0, nullptr);
            pcTexCoords->point.setNum(0);
            m_lastTextureFile.clear();
        }
        return;
    }
    // 贴图路径未变化时复用已加载的纹理，避免每次 updateData 都重新读盘
    // 并重新上传 GL 纹理（Matterhorn 贴图较大，反复 convert 容易出问题）。
    if (m_lastTextureFile != tex) {
        QImage img(QString::fromUtf8(tex.c_str()));
        if (img.isNull()) {
            Base::Console().error("ViewProviderDTM: cannot load texture '%s'\n", tex.c_str());
            pcTexture->image.setValue(SbVec2s(0, 0), 0, nullptr);
            pcTexCoords->point.setNum(0);
            m_lastTextureFile.clear();
            return;
        }
        // 纹理尺寸上限：非 2 次幂大纹理在部分 OpenGL 驱动（尤其虚拟显卡，
        // GL_MAX_TEXTURE_SIZE 常为 2048 甚至 1024）上上传会失败，个别驱动会
        // 直接导致 Illegal storage access。matterhorn_tex.png 为 2304x2304，
        // 统一缩放到 1024 以内（4MB RGBA），大幅降低驱动崩溃风险。
        if (img.width() > 1024 || img.height() > 1024) {
            Base::Console().log("ViewProviderDTM: resizing texture %dx%d -> ",
                                img.width(), img.height());
            img = img.scaled(1024, 1024, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            Base::Console().log("%dx%d\n", img.width(), img.height());
        }
        Gui::BitmapFactory().convert(img.convertToFormat(QImage::Format_RGB32), pcTexture->image);
        Base::Console().log("ViewProviderDTM: texture loaded %dx%d\n",
                            img.width(), img.height());
        m_lastTextureFile = tex;
    }

    const std::vector<Base::Vector3d>& verts = feature->TINPoints.getValues();
    if (verts.empty()) {
        return;
    }
    double xMin = verts[0].x, xMax = xMin, yMin = verts[0].y, yMax = yMin;
    for (const auto& v : verts) {
        xMin = std::min(xMin, v.x);
        xMax = std::max(xMax, v.x);
        yMin = std::min(yMin, v.y);
        yMax = std::max(yMax, v.y);
    }
    double invX = (xMax > xMin) ? 1.0 / (xMax - xMin) : 1.0;
    double invY = (yMax > yMin) ? 1.0 / (yMax - yMin) : 1.0;
    pcTexCoords->point.setNum(static_cast<int>(verts.size()));
    SbVec2f* uv = pcTexCoords->point.startEditing();
    for (size_t i = 0; i < verts.size(); i++) {
        uv[i].setValue(static_cast<float>((verts[i].x - xMin) * invX),
                       static_cast<float>((yMax - verts[i].y) * invY));
    }
    pcTexCoords->point.finishEditing();
}

void ViewProviderDTM::flushPendingSceneUpdate()
{
    if (m_bSceneDirty) {
        m_bSceneDirty = false;
        if (getObject()) {
            buildDisplay();
        }
    }
}

bool ViewProviderDTM::deferRebuild()
{
    // Gui::isRestoring 状态位（Gui::Document 恢复每个对象期间置位，恢复完成
    // 后清除并调用 finishRestoring()）；App 对象自身恢复位；或任意文档正处
    // 于载入/导入恢复（全局标志）。
    if (isRestoring()) {
        return true;
    }
    if (pcObject && pcObject->isRestoring()) {
        return true;
    }
    return App::Document::isAnyRestoring();
}

void ViewProviderDTM::finishRestoring()
{
    // App + 视图属性已全部恢复：用最终数据统一重建一次场景。
    // （恢复期间 updateData 一律跳过；若期间有批量抑制残留的 dirty 一并清掉，
    // 避免此后又被一声无关通知触发重复重建。）
    m_bSceneDirty = false;
    buildDisplay();
    // ⚠️ 这里必须**再压一次** Selectable：视图属性是从文档里恢复的，老文档存的是当年的
    //    默认值 true ⇒ 只写在 attach() 里会被恢复覆盖掉（attach 在前、恢复在后）。
    //    用户口径是"不允许选"，所以以"恢复完之后的最终值"为准。
    Selectable.setValue(false);
    ViewProviderGeometryObject::finishRestoring();
}

void ViewProviderDTM::pauseUpdates()
{
    ++m_updatePause;
}

void ViewProviderDTM::resumeUpdates()
{
    if (m_updatePause > 0 && --m_updatePause == 0) {
        // 批量填充结束：用最终数据重建一次场景（若对象已被删除则跳过）
        m_bSceneDirty = false;
        if (getObject()) {
            buildDisplay();
        }
    }
}

void ViewProviderDTM::updateData(const App::Property* prop)
{
    ViewProviderGeometryObject::updateData(prop);

    // 批量填充属性（一次建 TIN 会连续写入 Points/BreaklinePoints/TINPoints/
    // Triangles/等高线等十几组大数组）期间暂停全量重建，避免每组 setValues
    // 都同步 rebuildDisplay 一次（大模型下等价于把整棵场景重复构建十几遍，
    // 是生成卡顿的主因之一）。期间只做标记，等批量结束后的下一声属性通知
    // 统一重建一次。
    // 两条抑制通道：
    //  1) m_updatePause>0 —— 命令(CmdSWDTMTextLayerDTM)批量填充时显式暂停；
    //  2) FeatureDTM::isBulkWriting() —— buildTIN/extractContours 内部成批写
    //     属性期间置位（含参数编辑触发的重建路径）。
    auto* feature = dynamic_cast<SWDTM::FeatureDTM*>(getObject());
    if (!feature) {
        return;
    }
    if (m_updatePause > 0 || feature->isBulkWriting()) {
        m_bSceneDirty = true;
        return;
    }

    // 文档载入/导入恢复：整批属性写回期间（只触发本 updateData，不触发 App
    // 侧 onChanged，App 侧 BulkWriteGuard 拦不到）。逐属性全量重建没有意义
    // ——Gui 会在对象恢复完成后调用 finishRestoring() 统一重建一次，这里直接
    // 跳过即可（也不再置 dirty，避免收尾重复）。
    if (deferRebuild()) {
        return;
    }

    // undo/redo：属性同样在整批写回期间逐声到达（isPerformingTransaction）。
    // 与文件恢复不同，undo/redo 没有 finishRestoring 收尾钩子，批尾用 0ms
    // 定时器统一重建一次。
    App::Document* doc = feature->getDocument();
    if (doc && doc->isPerformingTransaction()) {
        m_bSceneDirty = true;
        if (m_sceneFlushTimer && !m_sceneFlushTimer->isActive()) {
            m_sceneFlushTimer->start(0);
        }
        return;
    }

    // 批量写入刚结束：数据已就绪，借任意一声通知重建一次场景。
    if (m_bSceneDirty) {
        m_bSceneDirty = false;
        buildDisplay();
        return;
    }

    // 精确区分触发场景重建的属性（buildDisplay()/applyTexture() 实际读取的
    // 显示相关属性），而不是按属性类型一刀切——后者会把 Points 等输入数据、
    // 只读/无关属性（以及未来新增的任何 VectorList/Bool/String 属性）的写入
    // 都误当成"需要重建显示"，造成无意义的全量重建。
    //
    // 输入参数（Points/Breaklines/EdgeMethod/MaxEdgeLength/ContourInterval）
    // 不在此列：它们变化时 App 侧 onChanged 才刚启动防抖重算，新几何尚未
    // 算出，此刻重建拿到的是旧数据；其影响最终由"重算 -> BulkWriteGuard
    // 成组写几何 -> touch(Points)"收敛成一次统一重建（上面的 dirty 通道）。
    // 几何输出数组（TINPoints/Triangles/Edges/ContourPoints/ContourLines）
    // 在正常生成/重建中同样被 BulkWriteGuard 包裹，走 bulk 抑制；把它们列
    // 出来是兜底 undo/redo、文档恢复、脚本/属性面板直接改输出数组这些
    // 非 bulk 的逐属性写入——漏掉则 undo 后显示不刷新。
    //
    // 其余命中项只影响显示层的局部状态，按粒度分别更新，避免翻开关/换纹理/
    // 调抽稀也把几十万顶点的几何场景整体重建一遍。
    if (prop == &feature->TINPoints ||       // 三角网顶点（bulk 外兜底）
        prop == &feature->Triangles ||       // 三角面（bulk 外兜底）
        prop == &feature->Edges ||           // 外轮廓环（bulk 外兜底）
        prop == &feature->ContourPoints ||   // 等高线折点（bulk 外兜底）
        prop == &feature->ContourLines ||    // 等高线线长（bulk 外兜底）
        prop == &feature->ShadeMode ||       // 逐面着色方式（None/Slope/Aspect）
        prop == &feature->TriangleSlopes ||  // triangleAttributes() 写入的逐面坡度
        prop == &feature->TriangleAspects) { // 逐面坡向
        buildDisplay();
    }
    else if (prop == &feature->ShowTriangles ||   // 显隐开关：只切 SoSwitch
             prop == &feature->ShowEdges ||
             prop == &feature->ShowContours ||
             prop == &feature->ShowVoids ||
             prop == &feature->ShowSlopeLines ||
             prop == &feature->ShowSection) {
        applyVisibilitySwitches(feature);
    }
    else if (prop == &feature->VoidPoints ||      // 孔洞边界：只重建该子树
             prop == &feature->VoidLines) {
        updateVoidGeometry(feature);
    }
    else if (prop == &feature->SlopeLinePoints ||  // 边坡线：只重建该子树
             prop == &feature->SlopeLines) {
        updateSlopeLineGeometry(feature);
    }
    else if (prop == &feature->SectionPoints ||    // 断面采样线：只重建该子树
             prop == &feature->SectionLines) {
        updateSectionGeometry(feature);
    }
    else if (prop == &feature->MaxContourPoints) { // 抽稀预算：只重算等高线索引
        updateContourDecimation(feature);
    }
    else if (prop == &feature->ShowContourLabels) {  // 注记：只重建注记子树
        // 开关打开时注记内容还没建（关闭态会清空子树），所以这里先重建内容，
        // 再顺手刷新开关
        updateContourLabels(feature);
        applyVisibilitySwitches(feature);
    }
    else if (prop == &feature->TextureFile ||      // 贴图：只重载纹理并算 UV
             prop == &feature->EnableTexture) {
        applyTexture(feature);
    }
}

void ViewProviderDTM::onChanged(const App::Property* prop)
{
    // App 侧属性（ShowTriangles/ShowEdges/ShowContours/TextureFile 等）已由
    // updateData() 处理；此处只需转发基类，处理 ViewProvider 自身属性。
    ViewProviderGeometryObject::onChanged(prop);
}

bool ViewProviderDTM::doubleClicked()
{
    Gui::Document* doc = getDocument();
    if (!doc) {
        return false;
    }

    // 已有独立编辑窗口则直接激活（QPointer 在窗口关闭后自动置空）
    if (m_pEditView3D) {
        m_pEditView3D->show();
        m_pEditView3D->raise();
        m_pEditView3D->setFocus();
        return true;
    }

    // 创建独立三维编辑窗口，仅显示本 DTM 对象（类似道路纵断面设计的独立编辑视图）
    auto* view = new Gui::View3DInventor(doc, Gui::getMainWindow());
    view->getViewer()->addViewProvider(this);
    if (getObject()) {
        view->setWindowTitle(QString::fromUtf8(getObject()->Label.getValue()));
    }
    view->resize(900, 650);
    Gui::getMainWindow()->addWindow(view);
    view->show();
    // 首次显示即 fit all：窗口以 MDI 选项卡形式加入主窗口工作区，
    // show() 后视口尺寸可能尚未就绪，监听窗口 Resize 事件，
    // 尺寸有效后自动执行一次 viewAll 并移除过滤器。
    new FitAllOnResizeFilter(view);
    m_pEditView3D = view;
    return true;
}

void ViewProviderDTM::setupContextMenu(QMenu* menu, QObject* receiver, const char* member)
{
    Q_UNUSED(menu)
    Q_UNUSED(receiver)
    Q_UNUSED(member)
}

bool ViewProviderDTM::setEdit(int ModNum)
{
    Q_UNUSED(ModNum)
    return false;
}

void ViewProviderDTM::unsetEdit(int ModNum)
{
    Q_UNUSED(ModNum)
    // 无编辑模式
}

std::vector<std::string> ViewProviderDTM::getDisplayModes() const
{
    return {"Flat Lines"};
}

void ViewProviderDTM::setDisplayMode(const char* ModeName)
{
    if (strcmp(ModeName, "Flat Lines") == 0) {
        setDisplayMaskMode("Flat Lines");
    }
    ViewProviderGeometryObject::setDisplayMode(ModeName);
}
