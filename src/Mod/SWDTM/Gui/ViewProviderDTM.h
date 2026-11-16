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

#ifndef SWDTM_VIEWPROVIDERDTM_H
#define SWDTM_VIEWPROVIDERDTM_H

#include "../SWDTMGlobal.h"

#include <Inventor/nodes/SoCoordinate3.h>
#include <Inventor/nodes/SoDrawStyle.h>
#include <Inventor/nodes/SoFont.h>
#include <Inventor/nodes/SoIndexedFaceSet.h>
#include <Inventor/nodes/SoIndexedLineSet.h>
#include <Inventor/nodes/SoLightModel.h>
#include <Inventor/nodes/SoMaterial.h>
#include <Inventor/nodes/SoMaterialBinding.h>
#include <Inventor/nodes/SoPickStyle.h>
#include <Inventor/nodes/SoPointSet.h>
#include <Inventor/nodes/SoSeparator.h>
#include <Inventor/nodes/SoSwitch.h>
#include <Inventor/nodes/SoTexture2.h>
#include <Inventor/nodes/SoTextureCoordinate2.h>

#include <Gui/ViewProviderGeometryObject.h>
#include <Gui/ViewProviderBuilder.h>
#include <Gui/View3DInventor.h>

#include <QPointer>

class QMenu;
class QObject;
class QTimer;
class SoGroup;

namespace Gui
{
class SoFCSelection;
}

namespace SWDTM
{
class FeatureDTM;
}

namespace SWDTMGui
{

class SWDTMGuiExport ViewProviderDTM: public Gui::ViewProviderGeometryObject
{
    PROPERTY_HEADER_WITH_OVERRIDE(SWDTMGui::ViewProviderDTM);

public:
    ViewProviderDTM();
    ~ViewProviderDTM() override;

    void attach(App::DocumentObject* pcObject) override;
    void updateData(const App::Property* prop) override;
    void onChanged(const App::Property* prop) override;
    /// Gui 在对象文档恢复完成后调用：此时所有属性已就绪，用最终数据统一
    /// 重建一次场景（恢复期间 updateData 会按 isRestoring 跳过逐属性重建）。
    void finishRestoring() override;

    /// 批量填充属性期间暂停 updateData 触发的场景重建（计数器可嵌套）。
    /// 用于大模型一次性写入 Points/BreaklinePoints/TINPoints/Triangles/等高线
    /// 等十几组大数组时，避免每组 setValues 都全量重建一次显示场景。
    void pauseUpdates();
    /// 恢复更新；计数归零时用最新数据重建一次场景。
    void resumeUpdates();

    bool doubleClicked() override;
    void setupContextMenu(QMenu* menu, QObject* receiver, const char* member) override;
    bool setEdit(int ModNum) override;
    void unsetEdit(int ModNum) override;

    std::vector<std::string> getDisplayModes() const override;
    void setDisplayMode(const char* ModeName) override;

protected:
    /// 从 FeatureDTM 属性重建显示节点
    void buildDisplay();

private:
    /// 加载贴图并填充 UV 坐标（按 XY 包围盒归一化）
    void applyTexture(SWDTM::FeatureDTM* feature);
    /// 仅按当前显隐属性切换 7 个 SoSwitch（ShowTriangles / ShowEdges / ShowContours /
    /// ShowVoids / ShowSlopeLines / ShowSection / ShowContourLabels 变化时无需全量重建几何场景）
    void applyVisibilitySwitches(SWDTM::FeatureDTM* feature);
    /// 仅按 MaxContourPoints 重新抽稀等高线显示索引（坐标/逐顶点颜色不变）
    void updateContourDecimation(SWDTM::FeatureDTM* feature);
    /// 重建等高线高程注记子树（ShowContourLabels 或等高线数据变化时调用）。
    /// **只标计曲线**：按高程判定（库不提供主/次，见 doc/DTM_LIBRARY_NOTES.md §11.1），
    /// **每个计曲线级至少一处**（该级最长线、不设长度门槛，最高一级排到队首），
    /// 用 SoText2 写名义高程（按首曲线间距取整到实际高程级）；
    /// 纯显示层，不读改任何几何属性。开关关闭时清空子树。
    void updateContourLabels(SWDTM::FeatureDTM* feature);
    /// 按 VoidPoints/VoidLines 重建孔洞边界（红色虚线；孔内无三角面，靠它才看得出洞）
    void updateVoidGeometry(SWDTM::FeatureDTM* feature);
    /// 按 SlopeLinePoints/SlopeLines 重建边坡线（品红实线；每段 2 点）。
    /// 长度对不上就整体不画 —— 与逐面着色同一纪律：宁可空，也不画错位的线。
    void updateSlopeLineGeometry(SWDTM::FeatureDTM* feature);
    /// 按 SectionPoints/SectionLines 重建断面采样线（橙色实线；贴在 TIN 上）。
    /// 与边坡线同一纪律：长度对不上就整体不画。
    void updateSectionGeometry(SWDTM::FeatureDTM* feature);

    /// 暂停场景重建的嵌套计数（>0 时 updateData 跳过 buildDisplay）
    int m_updatePause = 0;
    /// 批量写入（pauseUpdates / App 侧 BulkWriteGuard）期间有显示属性被改，
    /// 置位后等批量结束的下一声属性通知统一重建一次场景。
    bool m_bSceneDirty = false;
    /// undo/redo 期间（isPerformingTransaction）整批属性写回，批尾经此 0ms
    /// 单次定时器统一重建一次场景（ViewProvider 非 QObject，不能给
    /// QTimer::singleShot 传 this 作 context，因此用成员定时器，析构时删除）。
    QTimer* m_sceneFlushTimer = nullptr;
    void flushPendingSceneUpdate();
    /// 文档载入/导入恢复期间是否需要推迟全量重建（Gui::isRestoring 位、
    /// 对象自身恢复位或任意文档正在恢复）。推迟的重建由 finishRestoring()
    /// 在对象恢复完成后执行恰好一次。（Gui::ViewProvider::isRestoring 非
    /// const，故本方法不能为 const。）
    bool deferRebuild();

    Gui::SoFCSelection* pcHighlight;
    SoCoordinate3* pcCoords;
    SoIndexedFaceSet* pcFaceSet;
    SoIndexedLineSet* pcLineSet;
    SoSeparator* pcTriGroup;   // 三角面+纹理状态隔离组（防止纹理状态泄漏到边线/等高线）
    SoMaterial* pcShadeMaterial;        // 三角面逐面着色材质（ShadeMode=Slope/Aspect）
    SoMaterialBinding* pcShadeBinding;  // 逐面材质绑定（PER_FACE；关闭时 OVERALL）
    SoSwitch* pcTriSwitch;     // 控制三角面显隐（ShowTriangles）
    SoSwitch* pcEdgeSwitch;    // 控制边线显隐（ShowEdges）
    SoSwitch* pcContourSwitch; // 控制等高线显隐（ShowContours）
    SoCoordinate3* pcContourCoords;
    SoMaterial* pcContourMaterial;
    SoMaterialBinding* pcContourBinding;  // 等高线按高程逐顶点着色（PER_VERTEX）
    SoIndexedLineSet* pcContourSet;
    /// 计曲线（主等高线）**加粗**分支：**按高程级分组，每组一个"单色"材质**。
    /// 它是**叠加层** —— 首曲线集合仍然包含全部折线（含计曲线），加粗只是盖在它们
    /// 上面；⛔ 不要把计曲线从首曲线里挑出去（那会让首曲线索引变稀疏、逐顶点颜色
    /// 错位，实测表现为"高处的线显示成中段的绿"）。
    /// ⚠️ 为什么不给加粗那套用逐顶点颜色（2026-09-22 两次实测）：
    ///   ① 共用首曲线的材质 ⇒ 加粗线整片偏蓝（= 该材质颜色数组的**第 1 个**，而第 1 个
    ///      正是最低高程的蓝）—— 用户："主等高线是蓝色"；
    ///   ② 自带一份同序的坐标 + 颜色数组 ⇒ 加粗线整片浅绿（= 该数组第 1 个颜色）——
    ///      用户："次等高线丢失了渐变色"。
    ///   两次都说明：**同一组里的第二套线集，逐顶点取色在真机上不生效，回落到材质第
    ///   1 个颜色**（首曲线那套始终正常渐变）。⇒ 加粗这套改成 **OVERALL 单色材质、
    ///   一个高程级一个颜色**，彻底不依赖逐顶点取色（等高线本身就是一个高程一条线，
    ///   级色 = 该级的标称高程色，语义上更准）。
    SoMaterialBinding* pcIndexContourBinding;  // OVERALL
    SoSeparator* pcIndexContourGroup;          // 每个计曲线级一个 {SoMaterial,SoIndexedLineSet}
    /// 计曲线的线型：加粗实线（lineWidth 见 attach）
    SoDrawStyle* pcIndexContourDrawStyle;
    SoSwitch* pcContourLabelSwitch;      // 控制等高线高程注记显隐（ShowContourLabels）
    SoSeparator* pcContourLabelGroup;    // 注记内容（每次重建：先清空再逐条挂 Translation+Text2）
    SoFont* pcContourLabelFont;          // 注记字体（Coin 缺省 Helvetica；字号是固定像素值）
    SoMaterial* pcContourLabelMaterial;  // 注记颜色（亮黄，与边界线同色系）
    SoLightModel* pcContourLabelLight;   // BASE_COLOR：注记用材质原色，不受光照影响
    SoPickStyle* pcContourLabelPick;     // UNPICKABLE：注记是装饰，不参与拾取
    SoSwitch* pcVoidSwitch;               // 控制孔洞边界显隐（ShowVoids）
    SoCoordinate3* pcVoidCoords;          // 孔洞边界折线顶点（VoidPoints）
    SoMaterial* pcVoidMaterial;           // 孔洞边界材质（红色虚线）
    SoMaterialBinding* pcVoidBinding;     // 孔洞边界统一材质绑定
    SoIndexedLineSet* pcVoidSet;
    SoDrawStyle* pcVoidDrawStyle;         // 孔洞边界虚线样式
    SoSwitch* pcSlopeLineSwitch;          // 控制边坡线显隐（ShowSlopeLines）
    SoCoordinate3* pcSlopeLineCoords;     // 边坡线段端点（SlopeLinePoints）
    SoMaterial* pcSlopeLineMaterial;      // 边坡线材质（品红实线）
    SoMaterialBinding* pcSlopeLineBinding;// 边坡线统一材质绑定（OVERALL）
    SoIndexedLineSet* pcSlopeLineSet;
    SoDrawStyle* pcSlopeLineDrawStyle;    // 边坡线线宽样式
    SoSwitch* pcSectionSwitch;            // 控制断面采样线显隐（ShowSection）
    SoCoordinate3* pcSectionCoords;       // 断面采样点（SectionPoints）
    SoMaterial* pcSectionMaterial;        // 断面线材质（橙色实线）
    SoMaterialBinding* pcSectionBinding;  // 断面线统一材质绑定（OVERALL）
    SoIndexedLineSet* pcSectionSet;
    SoDrawStyle* pcSectionDrawStyle;      // 断面线线宽样式
    SoDrawStyle* pcEdgeDrawStyle;         // 边界线线宽样式
    SoMaterial* pcEdgeMaterial;           // 边界线亮色材质（凸包轮廓醒目）
    SoMaterialBinding* pcEdgeBinding;     // 边界线统一材质绑定（OVERALL，防止被 PER_VERTEX 泄漏影响）
    SoTexture2* pcTexture;
    SoTextureCoordinate2* pcTexCoords;

    std::string m_lastTextureFile;  ///< 已成功加载的贴图路径（用于避免重复读盘）
    /// 双击树元素时打开的独立三维编辑窗口（仅显示本对象）
    QPointer<Gui::View3DInventor> m_pEditView3D;
};

}  // namespace SWDTMGui

#endif  // SWDTM_VIEWPROVIDERDTM_H
