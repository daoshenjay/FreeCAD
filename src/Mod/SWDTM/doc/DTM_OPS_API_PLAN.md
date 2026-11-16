# SWDTM DTM 操作类 API 规划（挖孔 / 裁剪 / 合并 / 提取三角网）

> 目标：在**不破坏现有 `SWDTM::FeatureDTM` 结构**的前提下，新增 DTM 挖孔、裁剪、合并、提取三角网四类能力，并提供完整 Python API。
> 本文的函数语义均已对照 `dtm_swdtm/include/*.h`（本工程实际链接的库）、Bentley 源码 `dtm/*.fdf`（权威说明）与参考实现 `dtm_source_standalone/tools/imgui_dtm_edit_sim.cpp`（真实调用序列）核实。
>
> ⚠️ **现状勘误（L2 迁移后必读）** —— 本文写于"生产代码走 L1（裸 `DTM_TIN_OBJ`）"时期，
> 下列结论**已被推翻**，请以 `doc/DTM_LIBRARY_NOTES.md` §13 / §14 为准：
> 1. **"保留外部不可用"只对 L1 成立。** 对象层（`BC_DTM_OBJ`）的
>    `bcdtmClip_cloneAndClipToPolygonDtmObject(..., DTM_INTERNAL)` 实测 **rc=0、无泄漏、不改源**
>    ⇒ 现已提供 `FeatureDTM.clipToPolygon(poly, keepInside=False)` 与 `cutHole(poly)`，
>    **不再需要"只支持 Inside"的妥协**（§8.1 的 S2b、§2.1 裁剪行、§8.2 第 4 条均只适用于 L1）。
> 2. 生产代码已**整体迁移到对象层（L2）**：建网 = `bcdtmObject_createDtmObject` +
>    `bcdtmObject_storeDtmFeatureInDtmObject` + `bcdtmObject_createTinDtmObject`；
>    提取/查询/裁剪/体积全部走 `*DtmObject`。本文的 `loadFromTinObject()` 已更名 `loadFromDtmObject()`。
> 3. 已额外落地：`clipToPolygon` / `cutHole` / `volumeToPlane` / `volumeToSurface` / `drapeLine` / `stats`。

---

## 1. 目标与约束

### 1.1 必须遵守（"不破坏现有结构"的可验证含义）

| # | 约束 | 验收方式 |
|---|---|---|
| C1 | 类型名 `SWDTM::FeatureDTM` 不变，属性集合只增不减 | `doc.addObject("SWDTM::FeatureDTM")` 仍可用；旧 `.FCStd` 打开后属性、几何、显示完全一致 |
| C2 | 现有属性名 / 类型 / 分组 / 语义**一律不动** | `Points`/`BreaklinePoints`/`Breaklines`/`TINPoints`/`Triangles`/`Edges`/`ContourPoints`/`ContourLines`/`Show*`/`ContourInterval`/`EdgeMethod`/`MaxEdgeLength`/`TextureFile`/`EnableTexture`/`MaxContourPoints` 同名同组。**例外（2026-09-22，用户要求）**：`MaxEdgeLength`/`ContourInterval` 由 `App::PropertyFloat` 改为 `App::PropertyLength` 以便属性面板**带单位显示**；属性名/分组/默认值/语义、`.FCStd` 存档格式均不变，但 Python 侧由 float 变为 `Base.Quantity`（`q - 100000.0` 抛 `Unit mismatch`，改用 `q.getValueAs("mm").Value` 或 `info()`），且不再接受负值 |
| C3 | 新增属性默认值 = 现状等价（空/关闭 ⇒ 建网与显示逐位一致） | 新增 `Holes` 为空时 `buildTIN()` 的库调用序列与当前完全相同 |
| C4 | 现有 Python 方法签名只增不改 | `buildTIN/loadXYZ/drape/queryPoint/info` 保持；`tests/test_dtm_api.py` 全绿。**2026-10 补充**：方法签名不变，但**接口单位改为米制基本单位**（坐标/长度 m、面积 m²、体积 m³），换算集中在 `FeatureDTMPyImp.cpp`，属性与存档仍为 mm —— 详见 `doc/DEVELOPMENT.md` §6.0 |
| C5 | `App` 目标**不新增**对 `Part`/`Mesh` 的编译期依赖 | `App/CMakeLists.txt` 的 `target_link_libraries` 不变 |
| C6 | 新增操作的特征对象**只读源对象**，不修改源的数据/属性 | 对源 DTM 做 clip/merge 后，源的 `TINPoints` 等属性字节级不变 |
| C7 | 内存态（TIN 缓存）不落盘，行为与现状一致 | 重开文档后 `HasTINCache == False`，`drape()` 抛 `RuntimeError` |

### 1.2 明确不做

- 不改 `Edges` 的"只保留最外层闭环"语义（孔洞边界走**新属性**，见 §4.1）。
- 不把 `FeatureDTM` 改成"结果容器"（即不把裁剪/合并结果烘焙回 `Points`）。
- 不引入 DTM 之外的文件格式中间层（DFM/TIN 文件）作为主流程，全部走内存对象。
- 不在 `App` 里实现 `toMesh()`（由 Python 层调用 `Mesh` 模块完成）。

---

## 2. 库能力盘点（已核实）

### 2.1 可用原语

| 能力 | 函数 | 语义（已核实） | 破坏性 |
|---|---|---|---|
| **裁剪（L1，已弃用）** | `bcdtmClip_tinToPointArrayPolygonTinObject(Tin1, &Tin2, clipPts, numPts, clipOption)` | 按多边形裁剪，出参 `Tin2` 为新对象；`clipOption`: **1 = 裁剪多边形内→保留外部（开挖/挖孔）**，**2 = 裁剪外部→保留内部（岛屿/范围裁剪）**。⚠️ **本构建里 `clipOption=1` 实测 rc=1 且泄漏 TIN 对象**（§8.1 S2b，仅 L1） | 源 Tin1 不被修改 |
| **★裁剪（L2，生产在用）** | `bcdtmClip_cloneAndClipToPolygonDtmObject(dtmP,&cloneDtmPP,clipPts,n,clipOption)` | 对象层裁剪：**1=`DTM_INTERNAL` 保留外部（内部变 void）**、**2=`DTM_EXTERNAL` 保留内部**；**两种模式实测均 rc=0**，裁剪在副本上做、源不变 | 源不被修改，无泄漏 |
| 裁剪（带偏移） | `bcdtmClip_usingOffsetsTinObject(tin, &clipTin, clipPts, n, clipOption, isHorOffset, horOffset, isVertOffset, vertOffset)` | 在裁剪基础上支持水平/垂直偏移（`horOffset<0` 向内、`>0` 向外）；L2 对应 `bcdtmClip_usingOffsetsDtmObject` | 源不被修改 |
| 裁剪（多级 / 两曲面） | `bcdtmClip_fromPolygonTinObjects`（L1）/ `bcdtmClip_toPolygonDtmObjects(dtm1,dtm2,poly,n,&o1,&o2)`（L2） | 一次用同一多边形裁两个结果：L1 出内外两份，L2 出两个曲面的同区域裁剪 | 源不被修改 |
| **合并** | `bcdtmMerge_tinObjects(tin1, tin2, internalFlag)` | **就地**把 Tin2 并入 Tin1。`internalFlag`: 1=Tin2 完全在 Tin1 内、2=部分内外、**0=自动判定（推荐）** | **修改 tin1**（需先克隆） |
| 合并（预判） | `bcdtmMerge_checkTinsIntersectTinObject(Tin1, Tin2, &internalFlag)` | 自动判定 internalFlag | 只读 |
| **TIN 深拷贝** | `bcdtmObject_createTinObject(&tin)` + `bcdtmObject_copyTinObjectToTinObject(src, dst)` | 逐点/节点/环链表/特征表/特征链/特征映射整体复制（已读源码确认是深拷贝，会先释放 dst 旧内存） | 只读 src |
| **提取三角网** | `bcdtmLoadNgp_tinTrianglesFromTinObject(tin, useFence, fencePts, nFence, &nTri, &triPP, &tinPts)` | 提取三角形索引（1-based，3 个一组）+ 顶点表；**支持 fence 范围过滤**（现状传 no-fence） | 只读 |
| 提取三角网格 | `bcdtmLoadNgp_tinMeshFromTinObject(tin, firstCall, maxMeshSize, useFence, fencePts, nFence, &meshPts, &nMeshPts, &meshFaces, &nMeshFaces)` | 提取 mesh（顶点 + 面），`maxMeshSize` 分页 | 只读 |
| 提取边 | `bcdtmLoadNgp_tinEdgesFromTinObject(tin, useFence, fencePts, nFence, &nEdges, &edgePP, &tinPts)` | 全部 TIN 边（现状未用，因数量太大） | 只读 |
| 提取任意特征 | `bcdtmLoadNgp_dtmFeatureTypeFromTinObject(tin, dtmFeatureType, loadFn, useFence, fenceOption, fencePts, nFence, userP)` | 按特征类型回调提取折线（等高线已在用同一族接口） | 只读 |
| **孔洞（数据层）** | `bcdtmObject_storeDtmFeatureInDataObject(data, DTMF_VOID, tag, guid, pts, n)` | 存为 `DTMF_VOID`（值 = 20，见 `dtmdefs.h`）闭合折线，**重新三角化后区域内不生成三角形**（参考实现场景 1） | 作用于 DataObject |
| 删除孔洞特征 | `bcdtmObject_deleteDtmFeatureUsingTagFromDataObject(data, tag)` | 按 tag 删除特征 | 作用于 DataObject |
| 孔洞（TIN 层） | `bcdtmMerge_extractAndInsertHoleTinObject(tin1, tin2, holePts, n)` / `bcdtmMerge_checkHoleInternalToHull(...)` | 在已有 TIN 上插入孔（`dtmmerge.c` 内部使用，语义较绕） | 需 spike 验证 |
| 多边形栅栏 → TIN | `bcdtmClip_buildClippingTinFromFencePointsTinObject(&tin, fencePts, n)` | 由闭合折线构造一个 TIN（可用于构造"孔洞 TIN"/"平台 TIN"） | 新建 |
| 点在多边形内 | `bcdtmClip_pointInPointArrayPolygon(poly, n, x, y)` | 归属判断（快速预校验） | 只读 |
| 挖填方体积 | `bcdtmPrismoidal_surfaceToPlaneTinObject(tin, rangeTab, nRange, padPts, nPad, elevation, &cut, &fill, &balance, &area)` | 相对设计平面的挖方/填方/净平衡/面积 | 只读 |

### 2.2 关键结论（**已实测**，见 §8 原始数据）

1. **挖孔只能走"数据层 `DTMF_VOID`"**：实测有效（内缩孔判据：孔内三角形 200 → **0**，98 → **0**）。它与本工程 `buildTIN()` 现有流程（新建 DataObject → 存散点 → 存硬断线 → `bcdtmBuild_triangles`）**完全兼容**：在"存硬断线"之后、"建三角网"之前多存一类特征即可。孔洞因此自动获得现有全部好处：随参数重建、随文档保存、可 undo、可改等高线间距。
   - 全新 DataObject 下**不需要** `deSortDataObject`（实测加与不加结果完全一致：tris 7420 vs 7420）——参考实现需要 deSort 是因为它复用同一个已被排序的 DataObject。
   - 孔内原始散点会**保留在 `pointsP` 中但不参与三角化**（孤儿点），因此不要用"孔内顶点数"判定挖孔是否生效，要用三角形判据；这也意味着 `TINPoints` 会含孔内点，**索引对齐必须保持**（不可压缩顶点表）。
   - TIN 层插孔（`bcdtmMerge_extractAndInsertHoleTinObject` + `buildClippingTinFromFencePointsTinObject`）实测 **rc=0 但完全无效果**（孔内三角形仍为 201）→ **不采用**。
2. **裁剪的"保留外部"在本库不可用**：`bcdtmClip_tinToPointArrayPolygonTinObject(..., DTM_INTERNAL)` 与 `bcdtmClip_usingOffsetsTinObject(..., DTM_INTERNAL)` 实测均 **rc=1**（库日志 `Line Before Point Insert Error`），且在 Matterhorn 真实数据上同样失败（见 `dtm_swdtm/tools/test_pit.c` 的既有记录）。**只有"保留内部"（`DTM_EXTERNAL`=2）可靠**（实测结果三角形全部在边界内、源不被修改）。
   - 因此"按边界开挖/挖掉某区域"必须用 **数据层 `DTMF_VOID`**，不能用裁剪。
   - `bcdtmClip_fromPolygonTinObjects(Tin1, Tin1, ...)` 传同一对象两次会返回两份相同结果，无"保留外部"语义。
   - ⚠ 失败的 INTERNAL 调用会**泄漏 TIN 对象**（实测 T3–T6 后对象池 inUse=4）→ 生产代码绝不调用该分支。
3. **合并只破坏第 1 个参数，第二个源是只读的**：实测 `bcdtmMerge_tinObjects(A, B, 0)` 后 A 增长（3600→4441 点 / 7160→8825 三角），**B 的顶点与三角形指纹逐位不变** → 只需把第 1 个源深拷贝为结果容器，第 2..N 个源**不需要克隆**（省一个数量级的开销）。`bcdtmMerge_checkTinsIntersectTinObject` 能自动给出 internalFlag（实测该场景返回 2）。
4. **裁剪与提取都只读源对象**（`clip 后源 TIN 未被修改` 实测通过）。
5. **偏移语义实测确认**：`bcdtmClip_usingOffsetsTinObject` 的 `horOffset=+800` 使结果 bbox 由 [1000,4000] 扩到 [200,4800]（向外），`-800` 缩到 [1800,3200]（向内）；`vertOffset=+1000` 使结果整体 Z 上移（z 范围 482..2000 → 1482..3000）。
6. **三角网格提取可直接全量取**：`bcdtmLoadNgp_tinMeshFromTinObject(tin, 1, 0, 0, nullptr, 0, ...)` 返回 `faces == tin->numTriangles`，用 `free()` 释放即可。
7. **两个必须记住的 API 陷阱**：
   - `bcdtmLoadNgp_tinTrianglesFromTinObject` 的 `numTrianglesP` 返回的是**索引个数**（= 3×三角形数），不是三角形数；最后一个出参 `tinPtsPP` **不能传 nullptr**（库内部会 `*tinPtsPP = NULL` 直接崩溃，实测 0xC0000005）。
   - `bcdtmClip_pointInPointArrayPolygon` 对**落在边界上**的点也判为"内部"（容差内）→ 用孔多边形统计时要用略微内缩的多边形。
8. **TIN 对象来自库的全局对象池**（`bcdtmObject_getNumberOfTinObjects`；失败路径会漏还）→ 必须严格配对 `bcdtmObject_deleteTinObject`，并在重算前后记录池占用以便发现泄漏。

---

## 3. 总体设计

### 3.1 分层

```
数据层（散点 + 硬断线 + 孔洞）           TIN 层（已有三角网）
   FeatureDTM.buildTIN()                     DTMClip / DTMMerge
   ├─ 存 DTMF_RANDOM_SPOT                   ├─ 读源 TIN 缓存（只读）
   ├─ 存 DTMF_HARD_BREAK                    ├─ bcdtmClip_* / bcdtmMerge_*（作用在副本上）
   └─ 存 DTMF_VOID  ← 新增挖孔              └─ 结果写入自身输出属性
```

- **数据层**承载"随参数重建"的孔洞（FeatureDTM 增强）。
- **TIN 层**承载"对任意来源三角网的裁剪/合并"（新特征类，可作用于 FeatureDTM / DTMClip / DTMMerge 的结果）。

两者互补：数据层挖孔质量最好（孔边参与三角化缝合），TIN 层挖孔/裁剪快且能作用于合并结果。

### 3.2 新增公共基类 `SWDTM::FeatureDTMBase`

**为什么需要**：裁剪/合并特征必须输出同一套三角网+显示属性，否则要三份重复的属性声明、等高线提取、边界提取、TIN 缓存、drape/queryPoint、ViewProvider 适配、Python 包装。

**抽什么**（从现有 `FeatureDTM` 原样搬移，不改一行逻辑）：

```
Base: SWDTM::FeatureDTMBase : App::GeoFeature
  ├ 输出属性(只读, "TIN Output"):  TINPoints / Triangles / Edges / ContourPoints / ContourLines
  │                               + 新增 VoidPoints / VoidLines（孔洞边界）
  ├ 显示属性("Display"):           ShowTriangles / ShowEdges / ShowContours / ContourInterval /
  │                               MaxContourPoints / TextureFile / EnableTexture
  │                               + 新增 ShowVoids（默认 false）
  ├ TIN 缓存:                      m_tinCache + clearTinCache() + hasTinCache()
  ├ 通用算法:                      loadFromTinObject() / extractBoundaryEdges() / extractContours()
  │                               / extractVoids() / drape() / queryPoint() / hasContoursData()
  ├ 生命周期:                      getMemSize() / getViewProviderName()（同一个 VP）
  └ 契约:                          virtual bool ensureTinObject() = 0;   // 取到可用 TIN
                                   virtual App::DocumentObjectExecReturn* execute();
```

**不抽什么**（留在 `FeatureDTM`，零风险）：`Points`/`BreaklinePoints`/`Breaklines`/`EdgeMethod`/`MaxEdgeLength` 输入属性、`buildTIN()`/`loadXYZ()`/`rebuildTINFromProperties()`/`onChanged()` 防抖路由/`BulkWriteGuard` 时序。

**兼容性**：属性按名字存档/恢复，属性迁移到基类不影响 `.FCStd` 读取；`PROPERTY_SOURCE(SWDTM::FeatureDTM, SWDTM::FeatureDTMBase)` 只改父类型，类型名不变。

### 3.3 统一输出契约（所有 DTM 类共有）

任何 DTM 类（FeatureDTM / DTMClip / DTMMerge）都提供同一组属性名 → 以下消费方**天然通用**，无需区分具体类型：

- `SWDTMGui::ViewProviderDTM`（渲染）
- `Infra3D_Roadway::GroundLineExtractor` / `Infra3D_Roadway::RoadCorridor.DTMLink`（已按 `TINPoints/Triangles` 属性名读取）
- 脚本侧 `drape()/queryPoint()/info()`

### 3.4 TIN 生命周期管理（RAII）

```cpp
// App/DTMTinHandle.h
struct TinObjectDeleter { void operator()(DTM_TIN_OBJ* t) const; };  // 调 bcdtmObject_deleteTinObject
using TinObjectPtr = std::unique_ptr<DTM_TIN_OBJ, TinObjectDeleter>;
```
- 每个特征对象**只保留一个** TIN 缓存（自己那棵树）；源的 TIN 由源对象自己持有。
- 中间产物（克隆体、平台 TIN、孔洞 TIN）用 `TinObjectPtr` 自动释放。
- `bcdtmObject_deleteTinObject` 需要 `&ptr`，删除器内部取地址即可（已确认库会置空）。

### 3.5 重算模型

| 类 | 触发 | 说明 |
|---|---|---|
| `FeatureDTM` | `onChanged` + 防抖定时器（现状） | 不移到 `execute()`（避免破坏现有行为）；但补一个**同步入口** `ensureTinObject()` 供上层按需驱动 |
| `DTMClip` / `DTMMerge` | `execute()`（进入依赖图） | 源变化 → `doc.recompute()` → 自动重算；脚本里 `doc.recompute()` 即可，**不依赖 Qt 定时器** |

**关键点**：`DTMClip::execute()` 里对每个源调用 `source->ensureTinObject()`：
- 源是 `FeatureDTM`：若缓存有效且**建网参数未变**直接用；若参数已变（`m_bNeedTinRebuild` / last 值不一致）则**同步重建一次**再返回 → 避免"Clip 读到源旧缓存"。
- 源是 `DTMClip/DTMMerge`：确保其结果缓存存在（必要时先算）。
- `mustExecute()` 覆写：检查 `Source`/`Sources` 是否 touched（源属性变化会 touch 自身）+ 自身参数 touched。

### 3.6 ViewProvider 改造（唯一需要动的现有 Gui 文件）

```cpp
// 现状: auto* feature = dynamic_cast<SWDTM::FeatureDTM*>(getObject());
// 改为: auto* feature = dynamic_cast<SWDTM::FeatureDTMBase*>(getObject());
```
另外新增孔洞渲染分支（`pcVoidSwitch` + 红色虚线 `SoIndexedLineSet`，数据源 `VoidPoints/VoidLines`，受 `ShowVoids` 控制）。**现有三角面/边线/等高线/贴图分支与抑制时序一律不动。**

---

## 4. 功能与 API 设计

### 4.1 挖孔（数据层，增强 `FeatureDTM`）

**新增属性**

| 属性 | 类型 | 分组 | 默认 | 说明 |
|---|---|---|---|---|
| `HolePoints` | VectorList | DTM | 空 | 孔洞闭合折线顶点（各折线首尾相接拼接） |
| `Holes` | IntegerList | DTM | 空 | 每条孔洞折线的顶点数（与 `HolePoints` 配套） |

**新增只读输出**

| 属性 | 类型 | 分组 | 说明 |
|---|---|---|---|
| `VoidPoints` | VectorList | TIN Output | 从建成的 TIN 中提取的孔洞边界折线（`DTMF_VOID` 特征），供渲染与外部消费 |
| `VoidLines` | IntegerList | TIN Output | 每条孔洞折线的顶点数 |

**行为**：`buildTIN()` 在存完硬断线后，对每条 `Holes` 折线调用 `bcdtmObject_storeDtmFeatureInDataObject(data, DTMF_VOID, tag, guid, pts, n)`（自动闭合首尾；tag 从 2000 起递增，与硬断线的 1000 起不冲突）。`Holes` 为空 ⇒ 与现状完全一致（C3）。

**Python API**

```python
dtm.setHoles([[(x,y,z), ...], [...]])   # 批量设置孔洞折线（自动闭合）
dtm.addHole([(x,y,z), ...])             # 追加一条
dtm.clearHoles()                        # 清空
dtm.holes() -> list[list[Vector]]       # 读取（属性解析结果）
dtm.voids() -> list[list[Vector]]       # 从 TIN 提取的孔洞边界（输出属性）
```

示例：
```python
dtm.setHoles([[(30000,30000,0), (60000,30000,0), (60000,60000,0), (30000,60000,0)]])
dtm.buildTIN()          # 孔内不再生成三角形
print(dtm.info()["Voids"], dtm.info()["VoidPoints"])
```

### 4.2 裁剪 `SWDTM::FeatureDTMClip`

**属性**

| 属性 | 类型 | 分组 | 默认 | 说明 |
|---|---|---|---|---|
| `Source` | Link | Clip | None | 源 DTM（FeatureDTM / DTMClip / DTMMerge 均可） |
| `Boundaries` | VectorList | Clip | 空 | 裁剪边界折线（可多条，逐条依次裁） |
| `BoundaryLines` | IntegerList | Clip | 空 | 每条边界折线的顶点数 |
| `ClipMode` | Enumeration | Clip | `Inside` | 只提供 `Inside` = 保留边界内（实测 `Outside`/`DTM_INTERNAL` 在本库 rc=1 不可用；"挖掉一块"请用挖孔） |
| `UseHorizontalOffset` | Bool | Clip | false | 是否对边界做水平偏移 |
| `HorizontalOffset` | Float | Clip | 0.0 | >0 向外扩、<0 向内缩（mm） |
| `UseVerticalOffset` | Bool | Clip | false | 是否对裁剪结果做垂直偏移 |
| `VerticalOffset` | Float | Clip | 0.0 | 垂直偏移量（mm） |
| + 继承 Base 的全部输出/显示属性 | | | | |

**实现**：`execute()` → `ensureTinObject()` → 逐条边界 `bcdtmClip_tinToPointArrayPolygonTinObject(cur, &next, pts, n, DTM_EXTERNAL)`（带偏移时改用 `bcdtmClip_usingOffsetsTinObject(..., DTM_EXTERNAL, ...)`）→ 最后一次结果 `loadFromTinObject` + `extractContours` + `extractVoids` → 结果存缓存。
（`DTM_INTERNAL` 分支实测 rc=1，代码里不提供该选项，`ClipMode` 枚举只保留 `Inside`；如需"挖掉一块"用 `FeatureDTM` 的孔洞。）

**Python API**

```python
clip = doc.addObject("SWDTM::FeatureDTMClip", "Clip")
clip.Source = dtm
clip.setBoundaries([boundary])      # 或直接写 Boundaries/BoundaryLines
clip.ClipMode = "Outside"
doc.recompute()

clip.apply()                        # 等价 recompute（脚本友好）
clip.info() / clip.drape(x,y) / clip.queryPoint(x,y) / clip.exportTriangles(path)
```

### 4.3 合并 `SWDTM::FeatureDTMMerge`

**属性**

| 属性 | 类型 | 分组 | 默认 | 说明 |
|---|---|---|---|---|
| `Sources` | LinkList | Merge | 空 | 待合并的 DTM 列表（≥2，按顺序：第 1 个为主，其余并入） |
| `IntersectMode` | Enumeration | Merge | `Auto` | `Auto`(0 自动判定) / `Inner`(1 全部在内) / `Partial`(2 部分内外) |
| + 继承 Base 的全部输出/显示属性 | | | | |

**实现**：`execute()` → 克隆第 1 个源的 TIN 到结果 → 对第 2..N 个源：`bcdtmMerge_tinObjects(result, srcTin, flag)`（`Auto` 时先 `bcdtmMerge_checkTinsIntersectTinObject`）→ 结果落属性。**源的 TIN 全程只读**（C6），需 spike 确认 merge 不改写 tin2（见 §8-S3）。

**Python API**

```python
mg = doc.addObject("SWDTM::FeatureDTMMerge", "Merge")
mg.Sources = [dtmA, dtmB, dtmC]
mg.IntersectMode = "Auto"
doc.recompute()
mg.info()
```

### 4.4 提取三角网（Base 上，所有 DTM 类共有）

| Python 方法 | 说明 | 用到的库原语 |
|---|---|---|
| `triangles([boundary]) -> list[(i,j,k)]` | 0-based 三角形索引；给 boundary 则只返回范围内的（fence 过滤） | `bcdtmLoadNgp_tinTrianglesFromTinObject(..., useFence=1, ...)` |
| `vertices() -> list[Vector]` | 顶点表（等价 `TINPoints`，返回 Python 原生元组便于下游） | 属性 |
| `extractMesh([boundary]) -> (points, faces)` | 顶点 + 面（可分页取全量） | `bcdtmLoadNgp_tinMeshFromTinObject` |
| `exportTriangles(path, format="obj")` | 导出 `obj` / `ply` / `stl` / `xyz` / `csv` | 纯 C++ 写文件（无新依赖） |
| `toMeshObject([name])` | 新建 `Mesh::Feature` 承载三角网（**Python 层**：`import Mesh` + `Mesh.Mesh(facets)`） | Python 侧 |
| `toShape()` | 由三角网生成 Part 壳（**Python 层**：`Part.Shape.makeShapeFromMesh`） | Python 侧 |
| `voids() -> list[list[Vector]]` | 孔洞边界折线 | `VoidPoints/VoidLines` |

示例：
```python
pts, faces = dtm.extractMesh()
dtm.exportTriangles(r"D:\terrain.obj")
mesh_obj = dtm.toMeshObject()          # 生成 Mesh::Feature，可被 Mesh/Part 工作台继续处理
part_obj = dtm.toShape()
```
> `toMeshObject/toShape` 放在 Python 层实现，保持 C5（App 不链接 Part/Mesh）。

### 4.5 （可选，Phase 5）土方量统计

`bcdtmPrismoidal_surfaceToPlaneTinObject` 可直接给出相对设计平面的 挖方/填方/净平衡/面积 → 可作为 `DTMVolume` 小特征或 `dtm.cutFill(boundary, designZ) -> dict` 方法。**不属于本次必做**，规划里预留位置。

---

## 5. Python API 一览（目标形态）

```python
import FreeCAD as App, SWDTM

# ── 挖孔（现有类增强） ───────────────────────────────
dtm = doc.addObject("SWDTM::FeatureDTM", "DTM")
dtm.buildTIN(points)
dtm.setHoles([hole1, hole2]); dtm.buildTIN()      # 数据层挖孔
dtm.voids()                                       # 读出孔洞边界

# ── 裁剪 / TIN 层挖孔 ───────────────────────────────
clip = doc.addObject("SWDTM::FeatureDTMClip", "Clip")
clip.Source = dtm
clip.setBoundaries([boundary])
clip.ClipMode = "Outside"        # 保留外部 = 挖掉边界内
clip.UseHorizontalOffset = True; clip.HorizontalOffset = -2000.0   # 向内 2 m
doc.recompute()

# ── 合并 ───────────────────────────────────────────
mg = doc.addObject("SWDTM::FeatureDTMMerge", "Merge")
mg.Sources = [dtmA, dtmB]; mg.IntersectMode = "Auto"; doc.recompute()

# ── 提取三角网 ─────────────────────────────────────
tri = mg.triangles()                              # [(i,j,k), ...]
tri_in = mg.triangles(boundary)                   # 只取范围内
mg.exportTriangles(r"D:\merged.obj", "obj")
mesh = mg.toMeshObject("MergedMesh")

# ── 共同能力（三个类都有） ──────────────────────────
for o in (dtm, clip, mg):
    print(o.info()); print(o.drape(x, y)); print(o.queryPoint(x, y))
```

**Python 包装生成要点**（沿用已验证的 `generate_from_py` 机制）：
- 4 个 `.pyi`：`FeatureDTMBase.pyi` / `FeatureDTM.pyi`（改）/ `FeatureDTMClip.pyi` / `FeatureDTMMerge.pyi`；
- 每个必须在 `@export(...)` 里**显式指定** `Include="Mod/SWDTM/App/<Twin>.h"` 与 `FatherInclude="Mod/SWDTM/App/FeatureDTMBasePy.h"`（生成器按 `.pyi` 所在目录推导出的默认路径会缺 `App/` 一层，这是已验证的坑）；
- `.pyi` 必须**纯 ASCII**（生成器用系统 locale 读文件，中文 Windows 下会 `UnicodeDecodeError`）；
- 方法体集中在 `FeatureDTMBasePyImp.cpp`（一次实现，三个子类复用）；`FeatureDTMPyImp.cpp` 保留现有 5 个方法并追加 `setHoles/addHole/clearHoles/holes/voids/...`。

---

## 6. 文件清单与改动量估计

| 文件 | 类型 | 内容 | 估计 |
|---|---|---|---|
| `App/FeatureDTMBase.h/.cpp` | 新增 | 基类：输出/显示属性 + 缓存 + 提取 + drape/queryPoint/info | ~600 行（多为搬移） |
| `App/FeatureDTM.h/.cpp` | 改 | 继承 Base；删搬移走的部分；新增 `HolePoints/Holes/VoidPoints/VoidLines` + 存 VOID + 提取 void + `ensureTinObject()` | -400/+250 行 |
| `App/DTMTinHandle.h/.cpp` | 新增 | `TinObjectPtr` RAII + P3D 数组转换 + 折线属性读写工具 | ~150 行 |
| `App/FeatureDTMClip.h/.cpp` | 新增 | 裁剪特征 | ~350 行 |
| `App/FeatureDTMMerge.h/.cpp` | 新增 | 合并特征 | ~300 行 |
| `App/FeatureDTMBase.pyi`、`FeatureDTM.pyi`（改）、`FeatureDTMClip.pyi`、`FeatureDTMMerge.pyi` | 新增/改 | 绑定声明 | ~250 行 |
| `App/FeatureDTMBasePyImp.cpp`、`FeatureDTMPyImp.cpp`（改） | 新增/改 | 方法体（含导出、toMesh 前置数据） | ~450 行 |
| `App/CMakeLists.txt` | 改 | 新增源文件 + 4 个 `generate_from_py` | ~15 行 |
| `Gui/ViewProviderDTM.cpp/.h` | 改 | cast 改 Base；新增孔洞虚线渲染分支 | ~80 行 |
| `App/AppSWDTM.cpp` | 改 | `init()` 新类型注册 | ~5 行 |
| `tests/test_dtm_ops.py` | 新增 | 挖孔/裁剪/合并/提取的自检 | ~300 行 |
| `tests/test_dtm_api.py` | 改 | 追加孔洞相关断言（可选） | ~40 行 |
| `doc/DEVELOPMENT.md` | 改 | 新增「DTM 操作类」章节 | ~120 行 |

---

## 7. 分阶段实施计划

### Phase 0 — 架构基线（必须先做，纯重构）

1. 抽出 `FeatureDTMBase`（搬移 + 转发，禁止逻辑改动的 diff）。
2. `FeatureDTM` 继承 Base；`ViewProviderDTM` cast 改 Base。
3. **验收**：`tests/test_dtm_api.py` 全绿；打开一份旧 `.FCStd` 显示/属性/几何与改动前一致；属性表对比（名字、分组、默认值）。
4. 回滚点：单独一个 commit，便于二分。

### Phase 1 — 挖孔（数据层）

1. `HolePoints/Holes` 输入属性 + `VoidPoints/VoidLines` 输出属性。
2. `buildTIN()` 存 `DTMF_VOID`；`loadFromTinObject()` 提取孔洞边界（`bcdtmLoadNgp_dtmFeatureTypeFromTinObject`）。
3. VP 渲染孔洞边界（新增 `ShowVoids`，红色虚线），**不改** `Edges` 语义。
4. Python：`setHoles/addHole/clearHoles/holes/voids`。
5. **验收**：用**内缩孔多边形**统计孔内三角形数 = 0（不要用"孔内顶点数"，见 §2.2-1）；删除孔洞后三角形恢复；`ContourInterval` 改变后孔仍在；保存/重开文档孔洞保留；`test_dtm_api.py` 不回归。
6. Spike S1 ✅ 已完成（见 §8.1），方案与结论一致。

### Phase 2 — 裁剪（只保留内部）

1. `DTMClip` 类 + `execute()` + 多边界循环 + 偏移。
2. Python 包装（继承 BasePy）。
3. **验收**：结果三角形全部落在边界内（用 `bcdtmClip_pointInPointArrayPolygon` 逐三角形质心校验）；裁剪后源对象属性字节级不变；偏移 ± 生效；重复 recompute 结果稳定（幂等）。
4. Spike S2/S5 ✅ 已完成（见 §8.1）：保留内部可用、偏移语义确认、**保留外部不可用（不提供该选项）**。

### Phase 3 — 合并

1. `DTMMerge` 类 + **只克隆第 1 个源** + 循环 merge + `Auto` 判定。
2. Python 包装。
3. **验收**：A+B 合并后点数 ≥ 两者之和（缝合点去重后）、三角形数 > max(A,B)、无索引越界（现有 `loadFromTinObject` 会过滤并告警）；除第 1 个源以外的源 `TINPoints` 不变；`IntersectMode` 三档结果合理。
4. Spike S3 ✅ 已完成（见 §8.1）：第 2..N 个源无需克隆。

### Phase 4 — 提取三角网 / 导出

1. Base 上 `triangles([boundary])` / `vertices()` / `extractMesh([boundary])` / `exportTriangles(path, fmt)`。
2. Python 层 `toMeshObject()` / `toShape()`（在 `FeatureDTMBasePyImp.cpp` 里用 `Base::Interpreter` 调 Mesh/Part）。
3. **验收**：导出 OBJ 能被 Mesh 工作台导入且三角面数与 `info()["Triangles"]` 一致；`triangles(boundary)` 是 `triangles()` 的子集且数量随边界缩小而减少。

### Phase 5 — 文档 / 可选增强

- `doc/DEVELOPMENT.md` 新增「DTM 操作类」章节（含不破坏结构的承诺表）。
- 可选：`DTMVolume`（挖填方体积）、`DTMMerge` 支持 Placement 变换、`DTMClip` 支持 Part 草图/面作为边界（需引入 Part 依赖，另议）。

---

## 8. Spike 验证结论（**已实测完成**）

| # | 问题 | 验证方法 | 影响 |
|---|---|---|---|
| **S1** | "新建 DataObject → 存散点 → 存 `DTMF_VOID` → `bcdtmBuild_triangles`" 是否即可让孔内无三角形？参考实现在 store 前调了 `deSortForEdit()`（工具内部函数），需确认在本工程调用顺序下是否必需 | 最小 C++ 程序（复用 `App/DTMTest.cpp` 风格）：100 点网格 + 1 个矩形孔，断言孔内三角形数 = 0 | Phase 1 的可行性根基 |
| **S2** | `bcdtmClip_tinToPointArrayPolygonTinObject` 之后源 TIN 是否仍可再次 clip（多边界循环） | 对同一源连续 clip 两次，比较第二次结果与"只 clip 第二次边界"的结果是否一致 | 多边界实现 |
| **S3** | `bcdtmMerge_tinObjects(tin1, tin2, f)` 是否改写 `tin2`（"Merges Tin2 Into Tin1"，可能给 tin2 打 rollback 标记） | merge 前后对 tin2 提取三角形并比较 | 决定 merge 前是否需要克隆每个源（性能差一个量级） |
| **S4** | `bcdtmLoadNgp_tinMeshFromTinObject` 返回的 `meshPts/meshFaces` 由谁释放、`firstCall/maxMeshSize` 分页语义 | 全量调用 + 分页调用（maxMeshSize=1）对比总数；释放后 `bcdtmObject_getNumberOfTinObjects` 稳定 | Phase 4 |
| **S5** | `bcdtmClip_usingOffsetsTinObject` 的 `horOffset` 正负方向与 `isVertOffset` 效果 | 同一矩形 + offset ±2000，比较结果面积 | 偏移语义文档化 |
| **S6** | TIN 层挖孔（`bcdtmMerge_extractAndInsertHoleTinObject`）是否比 `ClipMode=Outside` 更合适 | 两条路径各做一次，比较孔边三角化质量 | 是否提供第二条挖孔路径 |

### 8.1 实测结论汇总

> 验证程序 `tests/spike_dtm_ops.cpp`（临时，验证后已删除），用 `cl` 直接链接本工程实际使用的
> `dtm_swdtm/lib/swdtm.lib` 运行。数据集：60×60 抖动网格（间距 100）+ 两个孔（1000×1000 / 700×700）、
> 合并用两组重叠网格。

| # | 结论 | 实测数据 |
|---|---|---|
| **S1** | ✅ **DTMF_VOID 挖孔有效** | 内缩孔判据（内缩 10 单位排除边界容差）：孔1 三角形 200 → **0**，孔2 98 → **0**；总三角形 7160 → 7420（孔边插环顶点后重三角化，总数可能增加） |
| **S1b** | ✅ 全新 DataObject 下**无需 deSort** | 加/不加 `deSortDataObject` 结果完全一致（tris 7420 vs 7420） |
| **S2** | ✅ clip(EXTERNAL) 保留内部可用，源只读 | rc=0；结果 2034 个三角形全部在边界内（inside=2034 / outside=0）；源指纹不变 |
| **S2b** | ⚠️ **仅 L1 成立：`clip(INTERNAL)` 保留外部不可用**；**L2（对象层）同语义可用** | L1 两条路径均 rc=1（`Line Before Point Insert Error`）且漏还 TIN 对象；**L2 `bcdtmClip_cloneAndClipToPolygonDtmObject(..., DTM_INTERNAL)` 实测 rc=0、无泄漏、源不变**（`DTM_LIBRARY_NOTES.md` §13.5），现已提供 `clipToPolygon(keepInside=False)` / `cutHole()` |
| **S2c** | ✅ 可对裁剪结果再裁 | 二次裁剪 rc=0，952 个三角形全部在内边界里 |
| **S3** | ✅ **合并只改第 1 个参数** | A 3600→4441 点 / 7160→8825 三角；**B 指纹逐位不变** → 第 2..N 个源无需克隆；`checkTinsIntersect` 自动给出 internalFlag=2 |
| **S4** | ✅ mesh 提取可全量取，`free()` 释放 | faces=1776 == tin->numTriangles=1776；顶点/面数组非空 |
| **S5** | ✅ 偏移语义确认 | hor=+800 → bbox [1000,4000]→[200,4800]（向外）；hor=-800 → [1800,3200]（向内）；vert=+1000 → z 整体上移 |
| **S6** | ❌ **TIN 层插孔无效** | `buildClippingTinFromFencePointsTinObject` rc=0 + `extractAndInsertHoleTinObject` rc=0，但孔内三角形仍为 201（完全无变化）→ 不采用 |
| — | ✅ 按特征类型提取孔洞折线可用 | `bcdtmLoadNgp_dtmFeatureTypeFromTinObject(tin, DTMF_VOID, cb, ...)` → 2 条闭合环、141 点（用于渲染孔边） |

### 8.2 新增的 API 陷阱（写进实现注意事项）

1. `bcdtmLoadNgp_tinTrianglesFromTinObject` 的 `numTrianglesP` 是**索引个数**（3×三角形数）；
   最后一个出参 `tinPtsPP` **不能传 `nullptr`**（库内部 `*tinPtsPP = NULL` → 实测 0xC0000005 崩溃）。
2. `bcdtmClip_pointInPointArrayPolygon` 把**边界上的点**也算"内部" → 判定要用内缩多边形。
3. 孔内原始散点保留在 `pointsP` 但不参与三角化（孤儿点）→ `TINPoints` 会包含孔内点，
   **索引必须保持对齐，不能压缩顶点表**。
4. 失败的 clip 分支会漏还 TIN 对象 → **L1** 绝不调用 INTERNAL（L2 的 `cloneAndClip(..., DTM_INTERNAL)` 已实测安全可用，见 `DTM_LIBRARY_NOTES.md` §13.5）。
5. **所有传给库的 polygon 必须"末点重复首点"显式闭合**：库的 `pointInPointArrayPolygon` 只遍历
   `(p[i-1],p[i])` 边、不补收尾边 → 未闭合会导致挖孔报 `Void Does Not Close`、裁剪结果少约 38%
   （`DTM_LIBRARY_NOTES.md` §13.1）。生产代码已统一用 `toP3DClosed()` 处理。

### 8.3 对后续阶段的影响

| 阶段 | 调整 |
|---|---|
| Phase 1（挖孔） | 方案不变，且**成为唯一的"挖掉一块"手段**（裁剪做不到） |
| Phase 2（裁剪） | `ClipMode` 只保留 `Inside`；`Outside` 从 API 中删除（不给用户一个必然失败的模式） |
| Phase 3（合并） | 只需克隆第 1 个源 → 实现更简单、内存更省 |
| Phase 4（提取） | 全量提取直接用 `tinMeshFromTinObject`；**范围过滤自己用 `pointInPointArrayPolygon` 判质心**，不依赖语义不明的 fence |

---

## 9. 风险与对策

| 风险 | 影响 | 对策 |
|---|---|---|
| 基类抽取引入隐性行为变化 | 破坏 C2/C4 | Phase 0 单独 commit + 纯搬移 diff + 旧文档对比 + `test_dtm_api.py` 全绿；不通过就回滚 |
| 库函数语义与推测不符（S1/S3） | 方案返工 | Spike 先行。预案：S1 失败则挖孔退化为 `DTMClip` 的 `Outside` 模式（纯 TIN 层）；S3 失败则 merge 前克隆每个源（内存 ×N，用 `TinObjectPtr` 及时释放 + 日志提示） |
| 源对象无 TIN 缓存（重开文档后） | clip/merge 报错或读到空 | `ensureTinObject()` 统一入口 + 同步重建；文档写明"首次重算会触发源重建（幂等，结果等价）" |
| 多个源坐标系不一致（Placement / 单位） | 合并结果错乱 | Phase 3 明确约束"所有源须在同一坐标系与单位（mm）"；`info()` 输出各源包围盒供核对；Placement 支持列为 Phase 5 |
| TIN 对象池泄漏 | 内存增长、库内部误删 | 全部经 `TinObjectPtr`；每次重算前后记录 `bcdtmObject_getNumberOfTinObjects`；大模型（8 万点 ×10 次重算）压力测试 |
| 大模型下 clip/merge 阻塞 GUI | 卡顿 | `execute()` 里分阶段计时日志（沿用 `buildTIN` 的 `markMs` 风格）；显示走现有 bulk + touch 抑制，避免逐属性重建 |
| 孔洞边界混进 `Edges` | 破坏 C2 | 孔洞走独立属性 `VoidPoints/VoidLines` + 独立渲染分支；`extractBoundaryEdges` 保持"只取最外环" |
| 裁剪边界自交 / 未闭合 | 库报错或结果异常 | 入库前校验（自动闭合、`bcdtmClip_checkPolygonsIntersect`）、失败给明确错误并保留上次结果 |

---

## 10. 里程碑与交付物

| 里程碑 | 交付物 | 完成标准 |
|---|---|---|
| M0 | 重构后的 Base/派生结构 | `test_dtm_api.py` 全绿 + 旧文档兼容确认 |
| M1 | 挖孔（数据层）+ 孔洞渲染 | 孔内无三角形、可重建、可存档、可 undo |
| M2 | 裁剪 + TIN 层挖孔 | 内/外裁剪正确、偏移生效、源不被修改 |
| M3 | 合并 | 多源合并正确、源只读、`IntersectMode` 三档可用 |
| M4 | 提取三角网 + 导出 + toMesh/toShape | OBJ 导出可回读，`toMeshObject()` 生成可用 `Mesh::Feature` |
| M5 | 测试 + 文档 +（可选）土方量 | `tests/test_dtm_ops.py` 全绿，`doc/DEVELOPMENT.md` 更新 |

---

## 附：需求与本规划的对应关系

- **挖孔** → §4.1（数据层，FeatureDTM 增强）+ §4.2 的 `ClipMode=Outside`（TIN 层）
- **裁剪** → §4.2 `FeatureDTMClip`
- **合并** → §4.3 `FeatureDTMMerge`
- **提取三角网** → §4.4（Base 方法 + 导出 + toMesh/toShape）
- **不破坏现有结构** → §1.1 C1–C7 + §3.2（纯搬移）+ §8（先 spike 再动手）
- **Python API** → §5（含 `.pyi` 生成约束与坑）
