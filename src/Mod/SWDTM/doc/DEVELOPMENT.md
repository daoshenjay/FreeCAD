# SWDTM 模块开发文档

> FreeCAD 地形（DTM/TIN）模块。把散点（可带硬断线/等高线约束）构建成三角网地形，
> 并在 3D 视图渲染三角面 / 边界轮廓 / 等高线 / 贴图，同时支持从 DWG 导入数据生成地形。
> 本文基于当前源码整理，符号/机制以代码为准。

---

## 1. 目录结构

```
Mod/SWDTM/
├── App/                 # 数据模型（无界面依赖）
│   ├── FeatureDTM.h/.cpp       # DTM 特征对象：输入/输出属性、TIN 构建、参数防抖重算
│   ├── FeatureDTM.pyi          # Python 绑定声明（generate.py 读它生成 FeatureDTMPy.h/.cpp）
│   ├── FeatureDTMPyImp.cpp     # Python 方法体实现（buildTIN/loadXYZ/drape/queryPoint/info）
│   ├── DTMTest.h/.cpp          # 测试/诊断入口（导出给命令用）
│   └── CMakeLists.txt          # 生成目标 SWDTM（App 动态库）
├── Gui/                 # 界面与显示
│   ├── Command.cpp          # 命令：示例 DTM、DWG 多图层生成 DTM（合成对话框）
│   ├── ViewProviderDTM.h/.cpp # 3D 场景渲染（三角面/边/等高线/纹理）
│   ├── Workbench.cpp        # SWDTM 工作台
│   └── CMakeLists.txt       # 生成目标 SWDTMGui
├── tests/               # Python API 自检脚本与使用示例（随模块一并安装）
├── doc/                 # 开发文档
├── Init.py / InitGui.py
└── CMakeLists.txt
```

> `App/FeatureDTMPy.h` / `FeatureDTMPy.cpp` 由构建系统根据 `FeatureDTM.pyi`
> 生成到 `${CMAKE_CURRENT_BINARY_DIR}`（不进源码树），因此 IDE 里看不到这两个
> 文件属正常现象；它们参与编译的入口是手写的 `FeatureDTMPyImp.cpp`。

> 注意：`FeatureDTM.cpp` 属于 **App 目标 `SWDTM`**，`ViewProviderDTM.cpp/Command.cpp`
> 属于 **Gui 目标 `SWDTMGui`**。改动哪个模块就重建对应目标（改 App 只编 Gui 不会生效）。

---

## 2. 核心数据对象 `SWDTM::FeatureDTM`

### 2.1 属性分类

| 类别 | 属性 | 默认值 | 说明 |
|---|---|---|---|
| 输入存档 | `Points` (VectorList) | 空 | 散点，构建 TIN 的原始数据，随文档保存 |
| 输入存档 | `BreaklinePoints` (VectorList) / `Breaklines` (IntegerList) | 空 | 硬断线折线（如等高线），三角剖分时作为约束边保留 |
| 输入存档 | `HolePoints` (VectorList) / `Holes` (IntegerList) | 空 | **挖孔折线**（闭合环，建筑/湖泊/基坑），建网时按 `DTMF_VOID` 存入，区域内不生成三角形 |
| 构建参数 | `EdgeMethod` (Enumeration) | `Max Edge Length` | `None` / `Sliver` / `Max Edge Length` |
| 构建参数 | `MaxEdgeLength` (Length) | `100000` mm | Max Edge Length 模式的最长边阈值（0=不限）；削**外围**三角形，导入数据时按数据自动适配，详见 §2.4 |
| 显示参数 | `ContourInterval` (Length) | `2500` mm | 等高线间隔（0=自动）；只影响等高线提取；导入时按数据高差自动适配，详见 §2.4 |
| 显示参数 | `ShowTriangles` (Bool) | `false` | 不显示三角面 |
| 显示参数 | `ShowEdges` (Bool) | `true` | 显示边界边线 |
| 显示参数 | `ShowContours` (Bool) | `true` | 显示等高线 |
| 显示参数 | `MaxContourPoints` (Integer) | `0` | 等高线显示抽稀上限（0=不限，仅显示层） |
| 显示参数 | `ShowContourLabels` (Bool) | `false` | 显示**计曲线**高程注记（每个计曲线级至少一处 + 最高一级必标，Gui 侧 SoText2，仅显示层） |
| 显示参数 | `TextureFile` / `EnableTexture` | `""` / `false` | 贴图路径与开关（默认不渲染材质） |
| 显示参数 | `ShowVoids` (Bool) | `false` | 显示孔洞边界（红色虚线；孔内无三角面，靠它才看得出洞） |
| **输出(推导)** | `TINPoints` / `Triangles` / `Edges` | — | 三角网顶点/索引/外轮廓边，只读、归入 "TIN Output" 分组 |
| **输出(推导)** | `ContourPoints` / `ContourLines` | — | 等高线折点/分线，同上 |
| **输出(推导)** | `VoidPoints` / `VoidLines` | — | 孔洞边界环（从 TIN 的 `DTMF_VOID` 特征提取），同上 |

> 默认值即「打开 DTM 只看到边界边线 + 等高线」，需要看面或贴图时再手动打开开关。

输出属性不能标 `Prop_Output`（本特征 `execute()` 不重算，undo 快照依赖这些属性被正常
记录；`Output` 不参与 undo 会造成几何无法回退），因此用 `Prop_ReadOnly` + 独立分组防误改。

### 2.2 生成与重算入口

- `buildTIN(pts[, breaklines], maxSide)`：跑 Delaunay（对象层：`bcdtmObject_createDtmObject`
  → `bcdtmObject_storeDtmFeatureInDtmObject`（散点/硬断线/挖孔）→ `bcdtmObject_createTinDtmObject`），
  全程在 `BulkWriteGuard` 内成组写输出属性，成功后把 `BC_DTM_OBJ`（DTM 对象）存到内存缓存
  `m_tinCache`（**不落盘**，重开文档后为空）。
- `loadFromDtmObject(dtm)`：从库对象提取顶点/三角形/边界边/孔边界到属性；随后按需 `extractContours`。
- `loadXYZ(file)`：从 XYZ 文件读取散点并 `buildTIN`。**单位**：默认按 mm 读（FreeCAD 内部
  单位）；若注释行里声明了单位（约定 `xyz meter`，也认 `unit: m` 等，见 `parseXyzUnitScale()`），
  则在**读入时一次性换算成 mm** —— 存进 `Points`/`TINPoints` 的就是实际数值，
  **不引入任何"比例"属性**。同时：换算比例 ≠ 1 时，`MaxEdgeLength`/`ContourInterval` 这两个
  **绝对长度参数**若仍是出厂默认（100000 / 2500）会按同一比例一起换算；已被用户改过就保持不动
  （所以重复载入同一文件不会越乘越大）。能用 `#` 注释行声明、大小写不敏感的单位：
  mm/cm/m/km/in/ft/yd。
  ⚠️ 不同步换算这两个参数会让 `Max Edge Length` 的阈值相对数据缩小 scale 倍，库按新阈值
  删掉大量三角形（曲面碎成碎片、
  耗时 ×60）—— 原因与实测见 `doc/DTM_LIBRARY_NOTES.md` §14.14。
- `extractContours(dtm)`：按 `ContourInterval`（0 时自动）生成等高线折线。
- `clipToPolygon(polygon, keepInside)` / `cutHole(polygon)`：对象层裁剪
  （`bcdtmClip_cloneAndClipToPolygonDtmObject`），裁剪在**副本**上进行、源对象不变；
  成功后副本替换缓存并重提全部属性。`keepInside=True` 保留内部（库 `DTM_EXTERNAL`），
  `False` 保留外部并把内部挖成 void（库 `DTM_INTERNAL`，即 `cutHole`）。
- `volumeToPlane(elev)`：到设计高程的挖填方（`bcdtmTinVolume_surfaceToElevationDtmObject`），
  返回 `Cut / Fill / Balance / Area`。
- **等高线平滑：内置 `Vertex`，不再有属性**（用户口径 2026-09-22："ContourSmooth /
  ContourSmoothFactor 属性去掉，默认给等高线传 Vertex"）：`extractContours()` 固定传库
  `smoothOption = 1`（Vertex）、`smoothFactor = 0`（库默认 0.3）。⛔ **不要把这两个旋钮
  加回来**（曾暴露为属性，Spline 那套旋钮一并删除；`test_slope_analysis` 里有一条
  "等高线平滑没有任何属性"的断言钉住）。改 `ContourInterval` 仍只重提等高线、不重建三角网。
- `ShadeMode`（属性）：三角面着色方式 —— `None`（默认，与既有显示完全一致）/
  `Slope`（按坡度 0°绿→30°黄→45°红）/ `Aspect`（按坡向方位色环）。颜色由 **Gui 侧**
  在 `buildDisplay()` 里按 `TriangleSlopes`/`TriangleAspects` **逐面**生成，用
  `SoMaterialBinding::PER_FACE`（节点挂在三角面隔离组 `pcTriGroup` 内，不影响边线/等高线）。
  依赖"面序号 ↔ 属性序号"一致（测试 `test_slope_analysis` 有断言钉住）；若三角形索引越界
  被防御逻辑剔除导致错位，则自动放弃着色并回退统一材质（打 warning）。
- `triangleAttributes()`：逐三角形坡度(°)/坡率(%)/坡向(°) + 质心，写入只读属性
  `TriangleCentroids` / `TriangleSlopes` / `TriangleSlopePercents` / `TriangleAspects`
  （库 `bcdtmTheme_loadTriangleAttributesDtmObject`，自动跳过孔洞三角形；坡度口径与
  `drape()`/`queryPoint()` 完全一致）。返回三角形数，失败返回 -1。
- `slopeAreas([polygon])`：投影面积 / 展开坡面面积（库 `bcdtmSlope_calculateSlopeAreaDtmObject`）。
  逐三角形累加：`FlatArea` = 水平投影面积之和，`SlopeArea` = 把每个三角形按坡向/坡度旋转到
  水平后求得的面积之和（**展开坡面面积**，恒 ≥ FlatArea），`Ratio` = 两者之比。
  可选 polygon 会先补显式闭合（空 = 整个 TIN 凸包）。
  **实现走 TIN 层而非对象层**（为绕开库缺陷）：先用 `bcdtmGeopak_copyDtmObjectToTinObject`
  拷一个 TIN 副本（纯数据拷贝，不重新三角化），再调
  `bcdtmSlope_calculateSlopeAreaTinObject(..., loadOption=FALSE)`，最后 `bcdtmObject_deleteTinObject`
  销毁副本。原因：对象层版本 `*numSlopePolygonsP` 恒为 0（`bcdtmSlope.c:107` 初始化后再未写回，
  权威源码同），但它内部已用 `malloc` 分配了一块"每个相交多边形一项"的出参数组 ⇒ 调用方
  既拿不到个数、也无法安全释放（少释放则残留，按猜测个数释放可能释放未初始化指针而崩溃）。
  L1 版本用 `loadOption` 控制是否输出多边形，传 `FALSE` 时**根本不分配该数组**，面积公式与
  对象层逐行同源（`dtmslope.c:333` ↔ `bcdtmSlope.c:350`），且其收尾会把
  hull/polyObj/temp/tin2P 全部释放（`dtmslope.c:343-354`）⇒ 零残留。代价是一次 TIN 数据拷贝。
- `slopeLinesFrom(other, majorInterval[, minorInterval])`：与另一块已建网曲面之间的
  边坡线（库 `bcdtmInterruptLoad_slopeLinesBetweenDtmObjects`），写入只读属性
  `SlopeLinePoints` / `SlopeLines`（每段 2 点）。`other` 只读。返回段数，失败返回 -1。
  视图侧由 `ViewProviderDTM::updateSlopeLineGeometry()` 画成**品红实线**（线宽 2.5，
  独立开关 `ShowSlopeLines`、默认 false）；点数与各段点数之和不符时整体不画并告警。
  ⚠️ 结果是**快照**：改了散点/建网参数后请重新调用一次，否则视图里仍是按旧 TIN 算出的线
  （`ShowSlopeLines` 默认 false：算完要手动打开才显示，与 `ShowVoids` 一致）。
- `ensureTinCache()`：保证对象有可用的 TIN 缓存 —— 已有缓存直接返回 True；没有但存有输入
  （`Points` / `Breaklines`）就按属性重建一次并返回重建结果；连输入都没有才返回 False。
  **TIN 缓存是内存态、不落盘**，所以重开文档后任何依赖缓存的操作（土方 / 合并 / 边坡线 /
  挖孔 / 裁剪 / 断面 / 逐面坡度 / 在缓存上查询…）都需要它。GUI 命令在动手前会自动调用，
  脚本侧可显式调用（`tests/verify_test_docs.py` 就是这么验证存档文档的）。
- `sectionAlong(polyline)`：沿折线做断面采样（库 `drapeLine`，内部按地形自适应加密），
  写入只读属性 `SectionPoints` / `SectionLines`（一段，值 = 采样点数）/
  `SectionTypes`（每点库 `drapeType`：0 = 在 TIN 外、1 = 三角形内、2 = 断线上、4 = void 内…）。
  返回采样点数，失败返回 -1；输入折线至少 2 点（Z 被忽略）。
  视图侧 `ViewProviderDTM::updateSectionGeometry()` 画成**橙色实线**，开关 `ShowSection`（默认 false）。
  ⚠️ 每次调用**覆盖**上一次结果——要保留多条断面请在调用后取走属性值。
- `toMeshObject([name])`：把当前 TIN 转成 `Mesh::Feature`（孔洞区域已由 `Triangles` 剔除）。
  **Mesh 模块在运行期 import**（`FeatureDTMPyImp.cpp` 里用 Python C API，只依赖 CPython 接口），
  因此 `App` 目标依旧不链接 Mesh —— 满足规划文档 §1.2 / 约束 C5；需要活动文档，返回新对象。
- `mergeTIN(other[, internalFlag])`：把另一个已建网的 `FeatureDTM` 合并进来
  （`bcdtmMerge_dtmObjects`）。库**就地改写第 1 个参数**，故实现先
  `bcdtmObject_cloneDtmObject` 克隆本对象缓存再合并——失败不动现有数据，**源对象保持只读**；
  `internalFlag=0` 时用 `bcdtmMerge_checkTinsIntersectDtmObject` 自动判定。
- `volumeToPlane(elevation[, polygon[, bands]])` / `volumeToSurface(other[, polygon[, bands]])`：
  新增两个可选参数（**基坑开挖与道路分层土方**的核心）：
  - `polygon` 限定计算范围（如**基坑红线**、征地界）；内部补显式闭合；
  - `bands = [[low, high], ...]` 按高程**分层**统计，返回 `Bands = [{"Low","High","Cut","Fill"}]`。
  实测（Cmd 自检）：**分层挖/填之和 == 整体挖/填**（库同时累加总量与分层桶，
  `bcdtmTinVolume.c:358-365` 先清零各层再回填）；范围限定后面积与方量同步变小。
- `pondAt(x, y[, falseLowDepth])`：单点积水盆地分析（库
  `bcdtmDrainage_determineLowPointPondAboutPointDtmObject`），返回
  `{Ok, Determined, Elevation, Depth, Area, Volume}` —— **基坑/路基雨后积水**评估、
  涵洞与排水口选址。实测：凸形山丘 `Determined=False`，凹形碗底 `Determined=True`
  且水深/面积/水量均 > 0。
- `volumeToSurface(other)`：与另一个已建网的 `FeatureDTM`（设计面）之间的挖填方
  （`bcdtmTinVolume_surfaceToSurfaceDtmObjects`）。
- `drapeLine(points)`：折线贴合出断面（`bcdtmDrape_stringDtmObject`），
  返回 `[(x, y, z, drapeType)]`，`drapeType` 0=外 / 1=三角形内 / 2=断线 /
  3=断三角形边 / 4=void / 5=三角形顶点 / 6=三角形边。
- `stats()`：库侧统计（`bcdtmUtility_getStatisticsDtmObject`），用于核对特征登记
  （孔/岛/断线计数）；注意 `Points/Triangles` 含孔内残留点与 void 三角形，与 `info()` 口径不同。

> **接口层约定（重要）**：SWDTM 统一使用 DTM 库的**对象层**（`BC_DTM_OBJ` + `bcdtm*DtmObject`）
> 而非裸 TIN 对象层（`DTM_TIN_OBJ` + `bcdtm*TinObject`）。原因与实测对比见
> `doc/DTM_LIBRARY_NOTES.md` §13：对象层的裁剪 `DTM_INTERNAL/EXTERNAL`、挖孔、等高线、
> 特征提取全部可用，而 TIN 对象层的 `DTM_INTERNAL` 会失败并泄漏对象。新增功能请优先在
> 对象层找对应函数（`bcdtmLoad_*DtmObject` / `bcdtmObject_*DtmObject` / `bcdtmClip_*DtmObject`）。

### 2.3 输入为何必须存档

`m_tinCache` 与内存态都不保存。重开文档后想改参数（间隔/边方法）必须在原输入上重算，
所以 `Points/BreaklinePoints/Breaklines` 必须随文档持久化——这是"改参数→重算→显示"
链路的根。

### 2.4 两个"绝对长度"参数怎么设（`MaxEdgeLength` / `ContourInterval`）

属性面板位置：`MaxEdgeLength` + `EdgeMethod` 在 **`Build`** 组，`ContourInterval` 在
**`Display`** 组（分组是历史原因，语义上它是构建参数）。两者都是 `App::PropertyLength`
⇒ 面板/脚本可写 `100 m`、`2500 mm`，**内部与 `info()` 恒为 mm**；Python 读到的是
`Base::Quantity`（`q - 1.0` 抛 `Unit mismatch`，要 mm 用 `q.getValueAs("mm").Value`）。

#### `MaxEdgeLength` —— 三角网"削外围"阈值，**不是网格加密**

- 传给库的 `bcdtmObject_createTinDtmObject(dtm, edgeOption=3, maxSide=MaxEdgeLength)`，
  落到 `2d/dtmtin.c` 的 `EdgeFlag==3` 分支
  **`removeExternalMaxSideTrianglesTinObject(Tin, MaxSide)`**（笔记 §10.6）。
- 判据是"**该三角形的最长边 > MaxSide**"，对象是**外部三角形**（Delaunay 为填满凸包
  而在数据边界外生成的那些），逐圈从外向内删 ⇒ **只删不加，三角形只会变少**，
  绝不会把大三角形切开（它不是细分/加密参数）。
- `EdgeMethod` 决定走哪个分支：`None`=1 不处理 / `Sliver`=2 删外部**狭长**三角形 /
  `Max Edge Length`=3（默认，`MaxSide` 只在这档生效）。
- ⚠️ **有挖孔（`DTMF_VOID`）时库强制 `EdgeFlag=5`**（按边界线裁剪），用户选的
  边方法失效，`MaxSide` 改从这个途径起作用（笔记 §10.6）。
- **设置判据：阈值必须大于网格的实际长边**，否则会一路往里删、曲面碎成一片
  （matterhorn 实测：0.47× 点间距 ⇒ 耗时 ×60、边界边 82,929 ≈ 点数，见笔记 §14.14）。
  稳的三种取法：① 与数据同比例换算的值（≥ 点间距 1~2 倍）；② `0` = 不限；
  ③ `EdgeMethod = "None"`。`buildTIN()` 里有 `MaxEdgeLength < 0.5×sqrt(bbox面积/点数)`
  的 warning 守护。
- **实测（用户 `dtm.fcstd` 的 `DTM_TextLayer`，2026-09-22）**：输入 `Points` 16,255 个、
  域 8.37 × 5.68 km、估算点间距 54 m，但 TIN 顶点 **133 万**（等高线断线顶点都参与
  三角化）⇒ 真实边长**中位 1.6 m / 90% ≤ 4.2 m / 99% ≤ 10.7 m / 最大 180 m**。
  当前 `MaxEdgeLength = 100 m` ⇒ 只有那几打 >100 m 的外围大三角被删，
  **基本"不生效"**（这就是"改它看不出区别"的原因）。想真的贴着测区外轮廓削，
  可降到 **20~50 m**（会顺带删掉等高线断口之间的大跨填缝三角，通常更好看）；
  **别低于 ~10 m**（99% 的真实边长都在 10.7 m 以内，再低就删到地形本体了）。

#### `ContourInterval` —— 等高线高程间距，只影响等高线提取

- `0` = 自动：`autoContourInterval()` = 高差/30 后取 1/2/5×10ᵏ 档（`FeatureDTM.cpp:266`）。
  上例高差 342 m ⇒ 自动值 = **10 m**。
- 只影响等高线提取，**不重建三角网** ⇒ 有 `m_tinCache` 时走缓存增量重提（§3.1），
  改起来很快（贵的是随后的场景重建：点数与 1/interval 成正比）。
- 点数/条数量级参考：`2500 mm→500 mm` 时 44 条→229 条（测试山丘）；上例 `2500 mm`
  ⇒ 3,567 段折线 / 29.2 万点（137 个高程级 × 碎段），`0`(10 m) 时约 1/4。
- **和注记联动**：注记按"高程排序后每 5 条折线标一条"（`ViewProviderDTM.cpp:805`
  `everyNth = 5`）⇒ 条数 ≈ 折线数/5，所以**放大间距是最省事的降密手段**
  （上例 2.5 m → 10 m 可让 ~700 条注记降到 ~180 条）。
- **共同的坑**：两个参数都是绝对长度，都**不再"随文件单位按比例换算"**，而是走
  下面这条**按数据自动适配**。老规则只看单位、不看数据，两个方向都会出错：
  `MaxEdgeLength` 相对数据缩小 scale 倍 ⇒ 网格删碎；`ContourInterval` 则相反 ——
  米制文件把出厂默认 2500 mm ×1000 变成 **2500 m**，几百米高差的地形上**一条等高线
  都不出**（2026-09-22 用户实测反馈）。判据只能是数据本身。

#### 导入数据时自动适配两个绝对长度参数（2026-09-22，用户要求）

导入路径（`loadXYZ()` 与 `CmdSWDTMTextLayerDTM`）在数据写进属性后调用
**`autoFitMaxEdgeLength()` / `autoFitContourInterval()`**：各自只在**仍是出厂默认值**
（`MaxEdgeLength` = 100000 mm、`ContourInterval` = 2500 mm，即用户没自己设过）时替换
为对应建议值并打日志。用户改过就保持不动（重复导入也不会被覆盖；`ContourInterval`
显式设 0 = 自动也算"用户设过"）。估不出建议值时退回老行为"随单位一起换算"兜底。

##### `MaxEdgeLength`

```
spacing       = sqrt(XY 包围盒面积 / 参与三角化的顶点总数)
MaxEdgeLength = 5 × spacing        （再取 2 位有效数字：30000 而不是 29 873.1）
```

- **顶点总数必须含 `BreaklinePoints` / `HolePoints`**：库会把硬断线（等高线）顶点
  **全部并入三角网**。只数 `Points` 会严重高估间距 —— 实测用户文档：16,255 散点
  ⇒ 54 m，含 131 万断线顶点 ⇒ 6 m，而真实网格边长中位 1.6 m / 99% ≤ 10.7 m。
- **为什么 5×**：内部合法三角形的边长都在局部间距量级（≲2~3×），5× 只削掉跨断口 /
  凸包外的"填缝"三角形，不会动地形本体。实测用户文档 ⇒ **建议 30 m**（网格 p99
  10.7 m、最大 180 m）⇒ 只影响那不到 1% 的外围/填缝三角形。
- ⛔ **坑：`App::PropertyVectorList` 未设置时的默认值是"长度 1、值 (0,0,0)"**。
  照单全收会把大坐标数据的包围盒撑成"整幅图"—— 实测用户文档（坐标 2.5e8 mm）
  建议值从 **30 m 虚高到 1000 m**（等于不生效）。统计时按"长度为 1 且正好在原点"
  跳过（`XYBBoxAccumulator::addList()`）。同类坑在 `TriangleSlopes` 上踩过一次
  （§3.1 的 `ShadeMode` 分支）。
- 数据不足（顶点 < 16 或包围盒退化成线）⇒ 返回 0、不覆盖（不猜）。米制文件在换算
  之后才估算，所以量的是**换算后的实际尺度**。
- Python：`suggestMaxEdgeLength()`（**只计算、不写属性**）与 `info()["SuggestedMaxEdgeLength"]`；
  `tests/test_dtm_api.py::test_auto_fit_max_edge_length` 钉住了公式一致性、只算不写、
  默认值坑（大坐标回归）、以及"按建议值重建不会把网格删碎"。

##### `ContourInterval`

```
间距 = 高差 / 30，再取 1 / 2 / 5 × 10^k 档          （高差取自 Points + 断线 + 挖孔顶点）
```

- 与等高线**自动提取**（`autoContourInterval()`，§2.2 的 `extractContours`）用的是
  **同一条规则**，所以"建议值"和"设 0 自动"给的结果一致：用户数据高差 341,960 mm
  ⇒ **10 m**（≈34 条等高线）；matterhorn 高差 4138 m ⇒ 100 m（≈41 条）。
- 老规则（`loadXYZ` 把默认值随单位 ×1000 ⇒ **2500 m**）在高差 342 m 的地形上：
  2500 m > 高差 ⇒ **一条等高线都不出**（用户报的现象就是它）。
- 数据太少（< 16 顶点）或**纯平面（高差 0）** ⇒ 返回 0、不覆盖（不猜）。
- Python：`suggestContourInterval()` 与 `info()["SuggestedContourInterval"]`；
  `tests/test_dtm_api.py::test_auto_fit_contour_interval` 钉住了规则一致性、只算不写、
  平地返回 0、以及"建议间距下确实出等高线"；`test_load_xyz_units` 里另有一条
  "不再出现 2500 mm × 1000 = 2500 m" 的回归断言。

---

## 3. 参数变更与防抖重算（App 侧）

### 3.1 `onChanged` 路由

- **恢复/撤销抑制**：`inRestoreOrUndo()`（`App::Document::isAnyRestoring()` /
  `isPerformingTransaction()` / `testStatus(Restoring)`）为真时只转基类返回——避免文档
  载入/undo 期间把每个属性写回都当成一次"用户改参数"排队重算。显示合并由 ViewProvider
  负责（见 §4）。
- `EdgeMethod` / `MaxEdgeLength` 变化 → `startDebounce(needTin=true, needContour=false)`。
- `ContourInterval` 变化 → 缓存有效：`startDebounce(false, true)`（增量提等高线）；
  无缓存：`startDebounce(true, false)`（整树重建才能应用间隔）。
- `ShowContours` 打开且数据缺失 → 缓存有效：同步增量提取；无缓存：排防抖整树重建
  （避免阻塞属性面板）。

### 3.2 防抖队列（两项需求可叠加）

用两个独立标志 `m_bNeedTinRebuild` / `m_bNeedContourExtract`，不再用单值类型——
同一防抖窗口内先改 EdgeMethod 再改 ContourInterval 不会被后一次覆盖丢失。

`onDebounceTimeout()` 决策：
1. 先确认已脱离 GUI undo 事务（`hasPendingTransaction()` 时延后 200ms 重试），避免
   事务中对大数组写 undo 快照（性能主因）；
2. **整树重建**条件：EdgeMethod/MaxEdge 与上次不同；或显示需求缺口（ShowContours 开
   且无等高线数据）；或无缓存时需要应用 ContourInterval；
3. 否则走**缓存增量提取**（仅间隔变化、缓存有效且数据已提取）；
4. `rebuildTINFromProperties()`/`extractContours` 全程 `BulkWriteGuard`，析构时
   `Points.touch()` 发出"收尾"信号。

防抖去重依据内存态 `m_lastEdgeMethod` / `m_lastMaxEdgeLength` / `m_lastContourInterval`。

### 3.3 批量写抑制协议（bulk + touch）

```
buildTIN/extractContours 内 BulkWriteGuard:
    setBulkWriting(true) → 逐属性 setValues → ViewProvider 只置 dirty
析构: setBulkWriting(false); Points.touch() → ViewProvider 收尾统一重建一次
```

---

## 4. 显示管线（ViewProviderDTM）

### 4.1 场景结构

三角面与贴图、边界边、等高线分别挂在 `pcTriSwitch / pcEdgeSwitch / pcContourSwitch`
下；等高线材质 `PER_VERTEX` 按高程着色，计曲线的加粗层另挂 `pcIndexContourGroup`
（§4.7）；贴图按 XY 包围盒算 UV。

等高线**高程注记**另挂 `pcContourLabelSwitch → pcContourLabelGroup`（见 §4.6）；
孔洞边界 / 边坡线 / 断面线各有一套独立的开关+坐标+材质，避免状态串味。
⇒ `applyVisibilitySwitches()` 一共切 **7 个** SoSwitch（三角面/边线/等高线/孔洞/边坡/
断面/注记）。

### 4.2 `updateData` 决策顺序（重要）

```
1. ViewProviderGeometryObject::updateData(prop)   // 基类
2. bulk 抑制：m_updatePause>0 或 feature->isBulkWriting()  → 置 dirty，return
3. 恢复/导入期：deferRebuild()（Gui::isRestoring 位 / 对象 isRestoring /
   App::Document::isAnyRestoring()） → 直接跳过
   （重建由 Gui 恢复完成后调用 finishRestoring() 统一执行一次）
4. undo/redo：doc->isPerformingTransaction() → 置 dirty + 0ms 定时器批尾刷新
5. dirty 消费：非恢复期若 dirty 置位 → buildDisplay() 一次，return
6. 精确派发（局部增量刷新）：
   - 几何输出(TINPoints/Triangles/Edges/ContourPoints/ContourLines) → buildDisplay()
   - ShowTriangles/ShowEdges/ShowContours/ShowVoids/ShowSlopeLines/ShowSection
     → applyVisibilitySwitches()（只切 SoSwitch，共 7 个）
   - MaxContourPoints → updateContourDecimation()（只重算等高线 coordIndex）
   - ShowContourLabels → updateContourLabels() + applyVisibilitySwitches()
     （只重建注记子树；打开开关时必须重建内容 —— 关闭态会把注记子树清空）
   - TextureFile/EnableTexture → applyTexture()
   输入属性/参数(Points/Breaklines/EdgeMethod/MaxEdgeLength/ContourInterval)不在此列
   —— 它们变化时新几何尚未算出，影响最终经 bulk+touch 收敛。
```

### 4.3 关键坑位（已修复，勿回退）

**`SoMFInt32::setValues` 不会缩短数组。** `coordIndex`/`coordIndex` 这类多值字段在
网格缩小时（例如 `Edges` 从 Sliver 的 2814 段切回 581 段）会在尾部残留旧索引并被继续
渲染 → 表现为"切回 Max Edge Length 后仍显示部分 Sliver 的边"。修复：每次写入前先
`setNum(0)` 再 `setValues`。三处：三角面/边界/等高线 `coordIndex`。

### 4.4 Edges（边界边）提取语义

`extractBoundaryEdges` 当前语义 = **剩余区域的最外层边界环**：
1. 找出"仅被 1 个三角形使用"的边界边；
2. 按顶点邻接连成闭合环；
3. 保留 XY 投影面积最大的环（丢弃内部孔洞/碎块边界）。

> 演进史：最早输出"所有单次边"（含孔洞，切 EdgeMethod 显示杂乱）；改为外环仍因网格
> 边界本身锯齿（Sliver 下 2814 段）引起"来回切换显示不一致"误解；曾尝试改为凸包后又
> 按需求回退为外环。若以后需要"平滑外框"应显式做凸包/抽稀，而不是改回全边界。
> 渲染环时 ViewProvider 按每条边 `(a,b,-1)` 独立小段绘制，顺序与是否闭合不影响正确性。

### 4.5 文档恢复/撤销合并重建

- Gui 恢复对象期间置 `Gui::isRestoring`，`updateData` 全跳过（不置 dirty）；
- 恢复完成 Gui 调用 `finishRestoring()` → 用最终数据 `buildDisplay()` 一次；
- undo/redo 没有 finishRestoring 收尾 → 用 `isPerformingTransaction` 抑制 + 0ms
  定时器（成员 `m_sceneFlushTimer`）批尾统一重建。ViewProvider 非 QObject，不能用
  `QTimer::singleShot(0, this, ...)`（context 必须是 QObject），因此用成员定时器。
- ★ **视图属性 `Selectable` 固定为 false**（用户口径 2026-09-22："默认把 FeatureDTM 的视图
  属性 Selectable 设为 false，不允许选"）：`attach()` 里设默认值，`finishRestoring()` 里
  **恢复完视图属性后再压一次** —— 老文档存的是当年的默认值 true，只在 attach() 里设会被
  恢复覆盖（attach 在前、属性恢复在后，实测老文档仍是 True）。别只留一处。

### 4.6 等高线高程注记（`ShowContourLabels`）

`updateContourLabels()` 读 `ContourPoints / ContourLines`，按图式**只给计曲线**标注
（每个计曲线级至少一处，最高一级必标），用 **SoText2**（屏幕对齐、固定像素字号）
贴在线上：

```
pcContourLabelSwitch (SoSwitch)
└ pcContourLabelGroup (SoSeparator)          ← 每次重建先 removeAllChildren()
  │                                             renderCaching/boundingBoxCaching = ON
  ├ SoLightModel(BASE_COLOR)                 ← 共用状态节点，重建时重新挂上
  ├ SoMaterial(亮黄 diffuse+emissive)
  ├ SoFont("Helvetica", 18px)                ← 固定像素字号：缩放时大小不变
  ├ SoPickStyle(UNPICKABLE)
  └ SoAnnotation                             ← ★ 关闭深度测试：文字永远画在最上层
    └ SoSeparator{ SoTranslation(落点) , SoText2(高程) } × N
```

⚠️ **`SoAnnotation` 不能省**（用户截图"现在看不见标签"）：注记落在等高线上，但会
被**地表自己挡住** —— 起伏地形里从任何视角看，绝大多数注记都在曲面背面，只有地形
边缘那一圈能看见。`SoAnnotation` 渲染子树时关闭深度测试，整幅图才都能读到高程。
（注记同时也抬高了 `diag*1e-5`，那只是防 z-fighting，挡不住"山体在前面"。）

- **为什么最终用 SoText2**：用户明确要"**屏幕固定字号**"（缩放时大小不变）。
  代价：SoText2 **永远是屏幕正向、无法旋转** ⇒ 注记只能水平排布，做不到图式的
  "沿等高线方向排布、字头朝坡上"。
- **试过又回退的写法（别再走一遍）**：`SoAsciiText`（世界尺寸 3D 文字，
  `SoFont::size` = 模型单位字高，可 `SoRotation(Z)` 沿线旋转、字头朝坡上）——
  实现完整（含用 ±法向抽稀采样判坡上的代码），但字高只能取域对角线的比例，
  实测 0.5%（≈50 m）太大被否、改 0.1%（≈10 m）后用户仍要求回到 SoText2。
- ⚠️ **`SoAnnotation` 反复过一次，最终状态是"要"**：先加过（关深度测试）→ 用户说
  不用 → 去掉后用户截图"**现在看不见标签**"（起伏地形里只有边缘一圈注记可见）⇒
  又加回来。**结论：注记必须关深度测试**，否则"注了等于没注"。
- **文字内容**：`contourLabelText()` 按**用户单位方案**换算（默认 mm 方案 → `3700000 mm`，
  m 方案 → `3700 m`），小数位随量级收敛（≥1000 取整、≥10 保 1 位、否则 2 位）。
  **不用** `Quantity::getUserString()` 的成品字符串：它带本地化小数分隔符与单位名，
  而 Coin 字体只保证 ASCII（单位名被翻译会变乱码）；这里只借它取「系数 + 单位符号」。
- **注在哪些线上、注几次**（口径演进 ⇒ 最终方案）：**只标计曲线**，候选 =
  ① 每个计曲线级**最长**的一条（**不设长度门槛** ⇒ 保证每级至少一处）；
  ② 所有够长的计曲线碎段（≥ 域对角线 0.1%）。按线长降序处理、最高一级排到队首，
  **再做世界尺度空间去重**（已有注记的域对角线 **2%** 半径内不再放），
  ⚠️ 去重**按级生效**：某一级还没标过时不受"附近已有注记"限制（否则整级会被吃掉）。
  落点 = 该碎段的弧长中点，文字写**名义高程**（按**首曲线间距**取整到实际高程级，
  不是按主间距取整、也不是折线实测平均高程 ⇒ 不会出现 "1862.47"，也不会把最高一级
  写成下面那一级的值）。上限 2000（内部常量，长线优先）—— 全部是 Gui 侧内部常量，
  **不做成属性**（用户口径"注记只要一个开关"；`test_contour_labels` 钉住属性表里只有
  `ShowContourLabels` 带 `ContourLabel` 前缀）。
  ⚠️ **为什么必须空间去重**（用户三轮反馈的夹缝，别再走极端）：
  "每个计曲线**级**只标一处" ⇒ 整幅图才几十个，局部放大几乎看不到
  （用户："主等高线标签大部分没有，只有几十条有"）；"每条计曲线**碎段**各标一处"
  ⇒ 实测 385 个、整条走廊糊成一片黄（用户数据一条高程线被切成二十多段、碎段中位
  只有几十米长）。⇒ 按世界尺度控制：2% 对角线 ≈ 200 m，放大到约 1:4 恰好不重叠；
  再叠加"每级至少一处"的兜底，就不会出现"某条计曲线整条没标签"。
  想"全图也不密"必须按相机动态增减注记（另一件事，见下）。
  ⚠️ **判定靠高程，不靠"第几条折线"**：用户数据一条高程线被切成二十多段
  （3,567 段 / 约 148 级），早期"按高程排序后每 5 条**折线**标一条"标出来的是
  "每 5 段里的那一段"，与计曲线无关（产品口径就是这么写错的）。
  ⚠️ **不做间距抑制、不做沿线反复注**：曾经加过的"注记之间最小间距 / 沿线每 step
  一个"都被否掉了；密集处挨得近是用户接受的取舍。
- ★ **每个计曲线级至少标一处**（2026-09-22 用户："**部分主等高线没有标记**"）：
  上面的"长度门槛 + 空间去重"是两道**只认几何、不认高程**的闸门，会把某些级整体吃掉。
  ⇒ 每个计曲线级先取**该级最长的一条**（`bestOfLevel`）放进候选，**不设长度门槛**；
  去重也改成**按级生效**（该级还没标过时不受"附近已有注记"限制，标过之后再按 2% 去重）。
- ★ **最高一级（山顶点）必标**（用户："**最高点等高线也要标记**"）：该级的那条候选
  排到**队首**（去重"先到先得"，排最前才不会被邻居吃掉），文字写该级实际高程
  （例：`702.5 m`，不是按主间距取整的 `700 m`）。
- ★ **判定与加粗共用 `FeatureDTM::isMajorContourLevel()`**：它比"主间距整数倍"多一条
  例外 —— **数据最高一级也算计曲线**（最高一级往往不是主间距整数倍，否则整幅图最高处
  既不加粗也不注记，见 §4.7 与 `FeatureDTM::topContourLevel()`）。
- **字号**：`pcContourLabelFont->size` 的**字面量**（不是属性），2026-09-22 按用户要求
  14 → **18** px；`SoText2` 字号是**像素值** ⇒ 缩放时大小不变（这也是当初选它的原因）。
- **主/次怎么判、怎么画**：见 §4.6.1 与 §4.7 —— **内置行为、零属性**（用户口径：
  "不需要添加额外属性"）：计曲线间距恒为 `5 × 有效间距`、计曲线线宽加宽、注记只标计曲线。
- ⚠️ **演进史（2026-09-22 一天内改了六轮，别再加回被否掉的方案）**：
  ① "按线长分摊 + 最小间距去重"⇒ 14 条，用户"就显示很少的标签"；
  ② "规则网格布点 + 条数/间距两个参数"⇒ 用户"想复杂了，一个开关就够了"；
  ③ "每条折线都标"⇒ 用户"现在一团糊"；
  ④ "太近不画"⇒ 用户"每条线一个标签，一个等高线一个标签"；
  ⑤ 用户"**只标记主等高线标签**"（= 只注计曲线，每 5 级一条）⇒ 定了；
  ⑥ 文字：SoText2（屏幕固定字号）→ SoAsciiText（世界尺寸+沿线旋转+字头朝坡上）→
  用户"还是改成 SoText2 吧" ⇒ **回到 SoText2**。
  **教训：先问清语义（要不要抽稀、注哪些线、字号/朝向）再动手，不要自己加降级规则和旋钮。**
- 落点抬高 `diag*1e-5` 避免与曲面 z-fighting（大坐标下 `SbVec3f` 只有 float32 精度，
  61 km 的域上约 4 mm，抬高值必须能赢深度比较）。
- **注记不跟 `ShowContours` 联动**：两个开关各管各的（关掉线体时仍能只看高程文字），
  避免"开了却没反应"。
- 纯显示层：不写任何属性、不落盘、不参与建网（`tests/test_dtm_api.py::test_contour_labels`
  钉住了"开注记前后几何逐项不变"）。

### 4.6.1 主/次等高线（计曲线 / 首曲线）—— 库不提供，SWDTM 按高程判定

**背景**：BC DTM 库没有主/次概念（等高线只认 `conInt` 间距 + `conReg` 基准 + 显式高程
表；回调 `userTag` 平时 0、只有洼地等高线置 1）。完整证据见
`doc/DTM_LIBRARY_NOTES.md` §11.1（含 PowerCivil 全源码树排查：显示层只留了个
`MajorContourInterval/Color/Weight/Style` 参数壳、无实现）。

SWDTM 的做法（**显示层概念，App 提供判定、Gui 负责画**）：

**⚠️ 零属性（用户口径 2026-09-22："不需要添加额外属性"）** —— 主/次是**内置规则**：

| 项 | 规则 |
|---|---|
| 计曲线间距（内置） | 恒为 `5 × 有效间距`（图式惯例：每 5 条首曲线一根计曲线）。**不是属性** |
| 有效间距（内置） | `FeatureDTM::effectiveContourInterval()`：最近一次提取实际用的间距；未提取过时退回 `ContourInterval`。**不是属性**，经 `info()` 暴露 |
| 判定 | `FeatureDTM::isMajorContourLevel(z)`：`级别 = z / 计曲线间距`（库的 `conReg` 我们固定传 0），`\|级别 - round(级别)\| <= 0.5 × 首间距 / 计曲线间距` ⇒ 是计曲线 |
| 画法 | 计曲线**加粗**（lineWidth 4.0，颜色仍按高程），无开关；见 §4.7 |
| 注记 | **始终**只标计曲线（`ShowContourLabels` 一个开关管显隐，见 §4.6） |

- Python：`isMajorContourLevel(z)` + `info()` 里的 `MajorContourInterval` /
  `EffectiveContourInterval`（都是**现算值、不是属性**）；
  `tests/test_dtm_api.py::test_index_contours` 钉住 5× 规则、容差与"判定不改几何"，
  `test_defaults` 里另有一条"属性表里没有 Index/Major 类旋钮"的断言。
- 曾短暂加过 `MajorContourInterval`（独立主间距）与 `HighlightIndexContours`（加粗开关），
  按用户口径**已删除**：不要为了"可配"再把它们加回来。

### 4.7 计曲线加粗（**按高程级单色材质**；颜色仍按高程，绝不依赖逐顶点取色）

用户口径（2026-09-22）："**只需要主等高线加粗 4**"（不加颜色区分、不加属性）。

```
pcContourSwitch (SoSwitch)        ← 首曲线那套保持"原始正常"的 4 个节点，什么都不插在它后面
├ pcContourBinding (PER_VERTEX)
├ pcContourMaterial / pcContourCoords / pcContourSet  ← ★ **全部**折线（含计曲线）
└ pcIndexContourGroup (SoSeparator)                   ← 加粗**叠加层**（自己带全部状态）
    ├ SoMaterialBinding (OVERALL)                     ← 单色材质按级生效
    ├ SoDrawStyle (lineWidth 4.0, 实线)
    └ SoSeparator{ SoMaterial(该级标称高程色), SoIndexedLineSet(该级的折线索引) } × N
```

- ⚠️ **首曲线集合必须是"连续索引"**：把计曲线**挑出去**会让它的索引变稀疏，真机上逐顶点
  颜色随之错位（高处的线显示成中段的绿 —— 用户："**没加粗的渐变色不对**"）。⇒ 计曲线
  **同时留在首曲线集合里**，加粗只是"再画一遍、更粗"，不做排他分流。
- ⚠️ 加粗分支的 `SoMaterialBinding(OVERALL)` 与 `SoDrawStyle(4.0)` 都放在
  `pcIndexContourGroup` **内部**（每次重建重新挂）⇒ 首曲线之后不插任何状态节点。

- ⛔ **三次踩坑史（都别再犯）**：
  ① 计曲线**固定亮黄** ⇒ 用户否掉（"不要改颜色"）。
  ② 计曲线另拆一条 `SoIndexedLineSet`，**复用首曲线的坐标/颜色数组** ⇒ 真机上渲染成
  **整片偏蓝**（= 该材质颜色数组的**第 1 个**，正是最低高程的蓝）—— 用户："主等高线是
  蓝色，次等高线是绿色"。
  ③ 改成那条集合**自带一份按自身顺序排好的坐标 + 同序颜色数组**（索引 0,1,2…）⇒ 真机上
  仍渲染成**整片浅绿**（= 该数组第 1 个颜色）—— 用户："次等高线丢失了渐变色"。
- ✅ **结论（关键，别再试第 4 种逐顶点写法）**：**同一组里的第二套线集，逐顶点材质在真机
  上不生效，会回落成材质颜色的第 1 个**（首曲线那套 —— 组内**第一套** —— 始终正常渐变）。
  ⇒ 加粗那套改成 **OVERALL 单色材质、一个高程级一个颜色**，从根上不依赖逐顶点取色。
  等高线本来就是"一个高程一条线"，级色 = 该级标称高程（`级 × 主间距`）在同一条色带上的
  颜色，语义上也更准（同一条线不再有沿线的色差）。
- 🧪 **实测核对**（`DTM.FCStd`，292,004 点 / 3,567 段）：
  - 加粗分支 = **28 个高程级分组**，色相 `4,12,21,…,224,233°`（≈ 等间隔 9° = 12.5 m
    一级、跨满 340 m 的色带）⇒ **多色**，不再整片同色；
  - 首曲线仍为逐顶点渐变（低→高 1/4 分位 209°→175°→136°→71°）；
  - 场景线宽 `[边界 2.0, 计曲线 4.0, 孔洞 1.5, 边坡 2.5, 断面 2.0]`；
  - 只为加粗单独渲染（清空首曲线索引）时，走廊呈现完整 绿→黄→橙红 / 青→蓝 渐变 ✓。
- ⚠️ **加粗分组里的坐标仍共用 `pcContourCoords`**（索引进共用数组）：出问题的只是**颜色
  映射**，坐标/索引本身一直是好的 ⇒ 不必再复制一份坐标。
- ⚠️ **首曲线不需要自己的 `SoDrawStyle`**（用默认线宽）：`SoDrawStyle` 是状态节点，只影响
  其后兄弟；`pcEdgeSwitch` 里的 2.0 不跨兄弟节点传播。
- ⚠️ **等高线太密时"加粗"也不显眼**（用户数据 2.5 m 间距 / 148 个高程级）：想看清主/次，
  先把 `ContourInterval` 放大（0 = 自动 10 m）。
- 线宽 4.0 与分组粒度都是 `ViewProviderDTM.cpp` 里的**字面量/派生量**，**不是属性**（用户
  口径："不需要添加额外属性"）。`MaxContourPoints` 抽稀对两套同时生效（同一个 `step`）。
- 判定函数 `FeatureDTM::isMajorContourLevel()` 同时服务**注记**（§4.6，只标计曲线）与这里
  的加粗 ⇒ 两处必须用同一个判定，否则会出现"线加粗了但标签不在它上面"。
- 📌 **教训（方法论）**：**材质数组里的颜色正确 ≠ 画面正确**。这两次我都在数组上核对过
  （最低点 (0,0,1) 蓝、最高点 (1,0,0) 红，数组一直是对的），却连续误判 —— 判定显示问题
  必须**实拍**、而且要把两套**分开单独渲染**看。

---

## 5. 命令与交互

### 5.1 `CmdSWDTMCreateDTM`

示例/诊断命令：加载内置 Matterhorn 点云（含贴图路径）→ `loadXYZ` → 构建并显示。

### 5.2 `CmdSWDTMTextLayerDTM`（DWG 多图层 → DTM）

- 只读取 FreeCAD 文档里的 SWDWG 数据对象（`SWDWG::DWGText` / `SWDWG::DWGLineGroup`），
  不链接 SWDWG 库。
- 数据约定：
  - 文字对象：`Layer` + `Position(x,y)` + `LabelText`（内容需能解析为数字=高程，Z=该值）；
  - 线对象：`DWGSourceShape`（OCC 边）按端点坐标串成折线作为等高线断线。
- **合成对话框 `TextLayerDtmDialog`**：把原来一串窗口合成一个模态对话框，内含
  1) 参考文档下拉；2) 文字图层**多选**；3) 等高线图层**多选**（等高线常分布在多个
  DWG 图层，现支持一次全选）；4) 源长度单位；5) DTM 目标文档（或新建）。切换参考
  文档自动刷新图层列表；文字与等高线至少二选一才允许确定。
- 输出：逐**图层容器**调用 `collectContainerTextPoints` / `collectContainerContourPolylines`
  并合并，再 `buildTIN(pts, contourLines)`；目标对象 Label 与日志记录所选全部图层。
  图层列表来自 `scanLayerContainers()`：沿 Group 成员**递归**下钻，把"子树里只含单一
  图层"的容器（`App::Part` / 旧文件的 `App::DocumentObjectGroup`）识别为一个图层 ——
  图层归属由容器树表达，不再靠"全文档平铺 + `Layer` 属性字符串匹配"。
  折线提取的统一实现在 `App/LayerPolylines.cpp`：`SWDTM::collectContainerPolylines()`
  （沿 **`App::Part` 的 Group 成员递归**收集，对应 SWDWG 现在的容器化导入树 ——
  `DWG` → `图层: <name>` → `<kind>` → 线对象，不再是 Group）与
  `SWDTM::collectLayerPolylines()`（按 `Layer` 属性匹配）；脚本侧可直接用
  `FeatureDTM.layerPolylines()` 拿到同样的结果（见 §6.2），无需打开对话框。
- DTM 目标文档禁止是参考文档本身。

### 5.3 常用操作命令（共用 `DtmOpDialog`）

三个命令的交互形状一致 —— "选目标 DTM + 可选第二块 DTM + 一两个数值" —— 因此共用
`Command.cpp` 里的 `DtmOpDialog`；命令体只做校验与调用，**算法一律走 `FeatureDTM`**，
所以 GUI 与 Python 是同一条路径（不存在第二份实现）。

| 命令 | 菜单文字 | 做什么 | 关键默认值 |
|---|---|---|---|
| `SWDTM_Volume` | Earthwork Volume | `volumeToPlane(z)` 或 `volumeToSurface(other)`；弹框给 挖/填/差/面积（m³ / m²），原始 mm 值写日志 | 设计高程默认取目标 TIN 的**高程中值** |
| `SWDTM_Merge` | Merge Two DTMs | `mergeTIN(other)`；弹框显示合并前后三角形数，并注明源对象未被修改 | 目标 = 当前选中 |
| `SWDTM_SlopeLines` | Slope Lines Between Two DTMs | `slopeLinesFrom(other, major, minor)`；结果即品红边坡线（`ShowSlopeLines` 开关） | 主间隔 20 m / 次间隔 5 m |
| `SWDTM_CutHole` | Cut Hole by Polygon | `cutHole(poly)`：多边形内部变 void（查询 `drapeFlag=2`） | 折线默认选**面积最大**那条 |
| `SWDTM_ClipByPolygon` | Clip to Polygon | `clipToPolygon(poly, keepInside=True)`：只保留内部（红线范围） | 同上 |
| `SWDTM_Section` | Cross Section Along Polyline | `sectionAlong(poly)` → `SectionPoints/SectionLines/SectionTypes`；`ShowSection` 打开后画橙色采样线 | 同 |

**折线/多边形来源（挖孔 / 裁剪 / 断面共用 `PolyPickDialog`）**：从某个 **DWG 导入的参考文档 +
图层容器**里挑一条折线（复用 `scanDwgRefDocs` / `scanLayerContainers`，只读不改；折线提取
`collectContainerContourPolylines()` 委托 `App/LayerPolylines.cpp` 的
`SWDTM::collectContainerPolylines()` —— 本文件只转发，与 Python 接口
`FeatureDTM.layerPolylines()` **共用同一份代码**），一次选好"目标 DTM + 折线"：
下拉里逐条显示 `顶点数 / 闭合或开放 / XY 长度 / |面积|`，默认选**面积最大**者（多半就是外轮廓）；
单位可换算（米/厘米/毫米/千米/英尺/英寸/原样）。闭合判据为首尾距离
≤ `max(1 mm, 1e-4 × 包围盒对角线)`（DWG 折线常有微小接缝误差）。

> 三个命令的结果都是**替换 TIN 缓存的快照**（挖孔/裁剪）或**覆盖式属性**（断面）：
> 想回到原始状态用 Python 调 `buildTIN()` 从存档输入重建（缓存本身不落盘）。

三个命令遵循同一套"不糊弄用户"的约定：

- 目标 DTM 默认 = **当前选中**的 DTM（没选中则取文档里第一个）⇒ 选中对象直接点命令即可；
- 第二块 DTM 默认自动避开目标；同一个对象会被拒绝并提示；
- DTM 少于 2 个、目标 = 源、无 TIN 缓存这三类情况都在**动手之前**弹明确提示
  （尤其"重开文档后缓存不落盘、需先 Build TIN"这条，是用户最容易踩的坑）；
- 结果同时写 `Base::Console().message`（Report 视图可见，便于与脚本输出逐位对照）。

> 注意：本 FreeCAD 分支的选中集头文件是 `<Gui/Selection/Selection.h>`（不是
> `<Gui/Selection.h>`，后者已随目录调整挪位）；`Gui::Selection().getSelection()` 返回的
> `SelectionObject::pObject` 才是 App 侧 `DocumentObject*`。

### 5.4 命令图标（`Gui/Resources/icons/`）

9 个命令各有一枚 64×64 SVG，**文件名 = 命令名**（`SWDTM_Volume.svg` ↔
`sPixmap = "SWDTM_Volume"`）：`BitmapFactory` 的搜索路径含 `:/icons/`，名字即资源路径。
新增图标必须同时登记到 `Resources/SWDTM.qrc` 并**重建 Gui**，否则运行期找不到、退回默认图标。

图标语言：以蓝色三角网"菱形面"为共同母题（土方改用剖面表达），
**配色与 3D 视图语义一一对应** —— 看图标就能对上视图里的颜色：

| 颜色 | 含义 | 用在 |
|---|---|---|
| `#2f5b8f` 蓝 | 三角网 / 表面 | 所有图标的母题；TextLayerDTM 的箭头 |
| `#e0a800` 黄 | 边界 / 裁剪范围 | ClipByPolygon（对应 `ShowEdges` 的亮黄边线）|
| `#d64541` 红（虚线）| 孔洞 void | CutHole（对应视图里 void 的红虚线）|
| `#cc22cc` 品红 | 边坡线 | SlopeLines（对应 `ShowSlopeLines`）|
| `#f08000` 橙 | 断面采样 | Section（对应 `ShowSection`）|
| `#3fae2a` 绿 | 新增 / 填方 / 合并 / 运行 | CreateDTM 的 `+`、Volume 的填方箭头、Merge、Test |

> 设计约束：64×64 画布；只用 SVG 属性、不用 `<style>` 与 `<text>`（避免 Qt SVG 渲染器
> 与字体差异）；描边 1.4~2.6、圆角连接；小尺寸（16/24 px）靠**轮廓 + 颜色**区分
> —— 网格线在 16 px 会自然消失，这是预期行为。

**模块（工作台）图标 `SWDTMWorkbench.svg`**：FreeCAD 按 `<工作台名>Workbench.svg` 查找工作台图标
（与 `PartWorkbench.svg` / `MeshWorkbench.svg` 同一约定）⇒ **文件名不能改**。
徽标是**等轴测地形块**：顶面三角网（4 条辐条 + 四边中点内环）+ 峰点偏置的三圈等高线（棕）
+ 前边界亮黄线 + 两级灰蓝侧壁给体块感 —— 一张图说清"DTM = 三角网 + 等高线 + 边界"。

> ⚠️ 该文件原先是 **FreeCAD logo 的占位拷贝**（9 个命令的 `sPixmap` 都曾指向它，
> 所以工具栏上排开是一模一样的 logo）；本轮已换成上述徽标，9 个命令各用自有图标。
> 峰点**刻意不居中**：同心圆会被看成"眼睛"，偏置后既像真实山头、也让构图有轻重。
> **自检办法**：把 SVG 放进一张 HTML，用 Edge headless 截图
> （`msedge --headless=new --screenshot=out.png --window-size=W,H file:///sheet.html`），
> 一次就能看 64/32/16 px 与深浅底的效果，无需安装任何图形工具。

---

## 6. Python 接口（脚本 API）

### 6.0 方法接口单位约定（2026-10 起）

**Python 方法接口的坐标、长度、面积、体积一律使用米制基本单位**：

| 量 | 接口单位（Python） | 内部 / 属性 / 存档单位（C++） |
|---|---|---|
| 坐标与长度（`x`/`y`/`z`、`elevation`、间距、深度、`TriangleHeight` …） | **m** | mm |
| 面积（`Area`、`FlatArea`、`SlopeArea` …） | **m²** | mm² |
| 体积（`Cut` / `Fill` / `Balance` / `Volume` …） | **m³** | mm³ |
| 角度（坡度/坡向）、比例、计数、布尔、枚举 | 不变（度 / 无量纲 / 个） | 同左 |

- 换算只在 `App/FeatureDTMPyImp.cpp` 里做一次：入参进库前乘系数、出参返回 Python 前除系数
  （辅助函数 `lenIn/lenOut`、`areaIn/areaOut`、`volIn/volOut`、`ptIn/ptOut`）。
  `pyToVector3dMm()` / `pyToPointList()` / `pyToPolylineList()` 是所有坐标入参的唯一入口，
  它们把米一次性换算成毫米。
- **属性与 `.FCStd` 存档不受影响**：`Points`/`TINPoints`/`MaxEdgeLength`/`ContourInterval` 等仍是
  FreeCAD 内部 **mm**；ViewProvider 渲染、以及其它直接读这些属性的 C++ 消费者
  （如 `Infra3D_Roadway` 的 `GroundLineExtractor`）完全不变。
- **`loadXYZ(path)` 是唯一例外**：它接的是文件路径而不是坐标，文件内容有自己的单位约定
  （默认 mm，可在注释行声明 `xyz meter` 等），因此不参与本换算。
- **`toMeshObject()` 也不换算**：它产出的是 **文档对象**（`Mesh::Feature`），其几何必须与文档里的
  TIN 同为 mm，否则网格会比地形小 1000 倍。
- ⚠ 属性单位与方法单位不同，写回属性时要换算：

  ```python
  # 错：前者要 mm（纯数字按 mm 解释），后者返回 m
  dtm.MaxEdgeLength = dtm.suggestMaxEdgeLength()
  # 对：写带单位字符串，或自行 ×1000
  dtm.MaxEdgeLength = "%g m" % dtm.suggestMaxEdgeLength()
  ```
- `info()` 里的长度键（`MaxEdgeLength` / `ContourInterval` / `Suggested*` / `Effective*` /
  `Major*`）同样按 **m** 返回，与其它方法保持一致。

### 6.1 绑定方式

`FeatureDTM` 的 Python 类是**生成**出来的：

```
App/FeatureDTM.pyi   --generate.py-->   ${CMAKE_CURRENT_BINARY_DIR}/FeatureDTMPy.h/.cpp
App/FeatureDTMPyImp.cpp  （手写，实现方法体，被 #include 进生成文件之外的独立 TU）
```

- `CMakeLists.txt` 里用 `generate_from_py(FeatureDTM)` 注册生成规则；`APP/CMakeLists.txt`
  额外补上 `${CMAKE_CURRENT_BINARY_DIR}` / `${CMAKE_SOURCE_DIR}/src` /
  `${CMAKE_BINARY_DIR}/src` 三个 include 目录（生成文件包含
  `<Mod/SWDTM/App/FeatureDTM.h>` 与 `<App/GeoFeaturePy.h>`）。
- `FeatureDTM::getPyObject()` 返回 `FeatureDTMPy`（继承 `App::GeoFeaturePy`），
  因此**属性读写与基类完全一致**，只是多了下面这些方法。
- 新增/修改接口：改 `FeatureDTM.pyi`（声明 + 文档字符串）→ 在
  `FeatureDTMPyImp.cpp` 里实现同名方法 → 重新配置/构建。生成的文件在构建目录，
  不要在源码树里手改。

### 6.2 方法一览

| 方法 | 说明 |
|---|---|
| `loadXYZ(path) -> bool` | 从 XYZ 文本载入散点，写入 `Points` 并立即建网（**文件内容单位见 §6.0，默认 mm**） |
| `layerPolylines(sources[, document]) -> list` | **从 DWG 导入树提取等高线折线**（= GUI「由 DWG 图层生成 DTM」里的"多图层合并提取等高线折线"）。SWDWG 现在按 **`App::Part` 容器**组织导入结果（`DWG` → `图层: <name>` → `<kind>` → `DWGLineGroup`），所以 `sources` 的每一项可以是：**容器对象**（如树上那个"图层: DGX" Part）——沿 Group 成员**递归**取其下全部线对象；或**名字**（是文档对象名时按容器处理，否则按**图层名**匹配 `Layer` 属性，兼容旧文档与手工数据）。多项结果依次追加到同一数组；`document` 指定在哪个文档里找（文档名或 Document 对象，省略 = 本对象所属文档）。`DWGSourceShape` 里就是 FreeCAD 内部 **mm**（DWG 导入时已换算到文档单位），接口按 mm 读并自动换算，**返回 `[[(x, y, z), ...], ...]`，坐标 m**，可直接作为 `buildTIN(points, breaklines)` 的硬断线 |
| `buildTIN([points[, breaklines]]) -> bool` | 建网/重建；散点/断线坐标单位为 **m**；无参 = 用属性里保存的输入重算 |
| `drape(x, y) -> (z, drapeFlag)` | 在已建 TIN 上插值高程；`x`/`y` 与返回 `z` 单位为 **m**（`drapeFlag`：0 外 / 1 内 / 2 void / 3 边或点） |
| `queryPoint(x, y) -> dict` | 插值 + 坡度/坡率/坡向/三角形高度；入参 `x`/`y` 与 `Z`/`TriangleHeight` 为 **m**，角度仍是度（键 `Z`/`DrapeFlag`/`Slope`/`SlopePercent`/`Aspect`/`TriangleHeight`） |
| `setHoles(holes) -> bool` | **挖孔**：写入孔洞闭合折线（`[[(x,y,z), ...], ...]`，坐标 **m**，自动闭合、<3 点忽略），需再 `buildTIN()` |
| `addHole(hole) -> bool` | 追加一条孔洞折线（坐标 **m**） |
| `clearHoles() -> bool` | 清空所有孔洞，需再 `buildTIN()` 把区域填回 |
| `holes() -> list` | 读取已配置的孔洞折线，坐标按 **m** 返回（输入属性 `Holes`/`HolePoints`） |
| `voids() -> list` | 读取从 TIN 提取的孔洞边界环，坐标按 **m** 返回（输出属性 `VoidPoints`/`VoidLines`） |
| `info() -> dict` | 几何统计与参数快照；**长度键按 m 返回**，其余为计数/开关 |

### 6.3 挖孔语义（重要）

- 挖孔是**数据层**特征（`DTMF_VOID`），只在 `buildTIN()` 时生效：孔洞折线随文档保存、可 undo、改 `ContourInterval`/`EdgeMethod` 后重建仍然有效。
- 孔内**原始散点会保留在 `TINPoints` 中但不参与三角化**（孤儿点）。因此：
  - 不能用"孔内顶点数"判断挖孔是否生效，要看**这些点是否被 `Triangles` 引用**；
  - **顶点表不能压缩**（`Triangles` 的索引直接指向 `TINPoints`，压缩会串位）。
- 库在孔边界上会把"落在边界上的 TIN 点"串成一条闭合环，所以 `voids()` 返回的环点数通常**多于**输入的孔多边形顶点数（这是正常的，正好用于画孔边）。
- 孔折线必须闭合：`setHoles/addHole` 会把首点视为末点自动闭合（库要求首尾同点），少于 3 点的折线被忽略。
- ⚠ `DTMF_VOID` 必须存入**全新、未被排序**的 DataObject（`buildTIN` 每次新建 DataObject，所以无需 `deSort`）；若在已排序对象上追加特征，特征码会缺少"点索引×100"前缀导致孔洞/断线全部失效。
- **"按边界挖掉一块"只能靠挖孔**：库的 `bcdtmClip_*` 只有"保留内部"（`DTM_EXTERNAL`）可用，"保留外部"（`DTM_INTERNAL`）两条路径实测均 `rc=1` 失败（详见 `doc/DTM_OPS_API_PLAN.md` §8）。

约束：`drape()`/`queryPoint()` 依赖**内存 TIN 缓存**，重新打开文档后缓存为空，
必须先 `buildTIN()`（此时会抛 `RuntimeError`）。

### 6.4 用法示例

```python
import FreeCAD as App
import SWDTM                      # 只需导入一次，注册 SWDTM::FeatureDTM 类型

doc = App.newDocument("DTM")
dtm = doc.addObject("SWDTM::FeatureDTM", "DTM")

# 1) 直接给散点建网 —— 方法接口的坐标单位是 **米（m）**
dtm.buildTIN([(0, 0, 0), (20.0, 0, 1.2), (0, 20.0, 0.9)])

# 2) 或显式传入散点 + 硬断线（等高线）折线（坐标均为 m）
dtm.buildTIN(points_m, [[(0, 0, 0), (10.0, 0, 0.5), (20.0, 0, 1.2)]])

# 3) 或从 XYZ 文件构建（文件内容单位见 §6.0：默认 mm，可注释声明）
dtm.loadXYZ(r"D:\data\terrain.xyz")

doc.recompute()
print(dtm.info())              # 长度键按 m 返回

# 参数是 FreeCAD 长度属性：赋值仍按 mm（纯数字）或带单位字符串
dtm.EdgeMethod = "Max Edge Length"
dtm.MaxEdgeLength = 100000.0   # = 100 m
dtm.ContourInterval = 2500.0   # = 2.5 m
dtm.buildTIN()

# 查询接口：入参 m，返回 z 也是 m
z, flag = dtm.drape(10.0, 10.0)
attrs = dtm.queryPoint(10.0, 10.0)

# 4) 挖孔（建筑/湖泊/基坑：区域内不生成三角形）—— 坐标 m
dtm.setHoles([
    [(105.0, 105.0, 0), (145.0, 105.0, 0), (145.0, 145.0, 0), (105.0, 145.0, 0)],
])
dtm.buildTIN()                # 孔在数据层生效
print(len(dtm.holes()), len(dtm.voids()))   # 1 条输入孔 / >=1 条 TIN 提取到的孔边界
dtm.clearHoles(); dtm.buildTIN()            # 把区域填回
```

> 注意：属性面板里改参数靠 `QTimer` 防抖（400 ms）触发重算；**脚本里没有事件的
> 环境下（FreeCADCmd）定时器不会跑**，改完参数请显式调用 `buildTIN()`。

### 6.5 测试与示例脚本

`tests/` 随模块一起拷贝到构建目录/安装目录（`Mod/SWDTM/tests`）：

| 脚本 | 用途 |
|---|---|
| `tests/test_dtm_api.py` | 无界面自检：默认值、**接口单位约定（`test_method_units`）**、三种建网调用、**图层折线提取（`test_layer_polylines`）**、`info()`/`drape()`/`queryPoint()`、等高线间距、`loadXYZ()`、裁剪/挖孔/体积/断面/合并/坡度、保存/重开后参数与几何持久化。**几何数据、调用参数与期望值全部按米**，只在读写 FreeCAD 属性处用 `to_m()/to_m_vec()`（属性 mm -> 米）与 `to_mm_vec()/as_mm()`（米 -> 属性 mm）换算。退出码非 0 表示有检查失败 |
| `tests/example_dtm_create.py` | 使用示例：内置山丘散点（或命令行给的 `.xyz`）建 DTM，打开三角面显示，做插值查询，GUI 下自动 ViewFit |
| `tests/test_layer_polylines.py` | `layerPolylines()` 专项自检 / 演练：不带参数时用内置合成数据（含多图层合并、单图层、闭环、错误分支、直接作为硬断线建网）跑完整断言；带一个 `.fcstd` 路径时改为**扫描真实参考文档的图层并逐层提取**，打印每层折线数 / 顶点数 / XY·Z 包围盒（可再跟若干图层名只看指定图层） |
| `tests/example_dtm_autofit_max_edge.py`、`tests/make_test_docs.py`、`tests/verify_test_docs.py` | 同样遵循 §6.0（方法接口用米）：脚本内部数据/期望写成 mm（与属性同口径），在调用方法接口处经各自的 `api_len()/api_pts()/mm_len()` 换算 |

运行方式：

```bat
:: 无界面自检（推荐）
FreeCADCmd.exe %FREECAD%\Mod\SWDTM\tests\test_dtm_api.py

:: 示例（可用自带点云，或换成自己的 xyz）
FreeCADCmd.exe %FREECAD%\Mod\SWDTM\tests\example_dtm_create.py
FreeCADCmd.exe %FREECAD%\Mod\SWDTM\tests\example_dtm_create.py D:\data\terrain.xyz
```

GUI 里也可以直接把 `tests/test_dtm_api.py` 当宏执行（此时会跳过依赖
`App.closeDocument()` 的保存/重开测试，避免弹保存对话框）。

---

## 7. 构建与验证

- App 目标 `SWDTM`，Gui 目标 `SWDTMGui`（VS 工程名即目标名）。
- **命令行 msbuild 构建**（非 VS 里点生成）时，`rcc`/`moc` 来自 pixi 环境，必须先把
  `…\.pixi\envs\default\Library\bin` 加入 `PATH`，否则会失败在与代码无关的地方：
  `MSB8066 … 自定义生成已退出，代码为 -1073741515`（= `0xC0000135` 找不到 DLL，
  `rcc` 起不来，改过 `SWDTM.qrc` 时必现）或 `AUTOMOC for target E57Format:
  Test run of "moc" executable failed`。加 `-p:BuildProjectReferences=false`
  可跳过 `ZERO_CHECK` 的 CMake 重配，只编目标工程。
- ⚠️ **改了属性成员（增删属性 / 改属性类型）必须 App + Gui 一起重编、一起安装**：
  `FeatureDTM` 的属性是**按值内嵌**的成员，类型或数量一变，类布局即变，之后所有成员的
  偏移跟着变。只重编安装 `SWDTM.pyd`（App）而沿用旧 `SWDTMGui.pyd` ⇒ Gui 按**旧偏移**
  读属性 ⇒ 读到错位内存，症状是莫名其妙的异常。实测踩到：
  `<Exception> Cannot get value from invalid enumeration`（Gui 把 `ShadeMode`/`EdgeMethod`
  读成了无效枚举；当时刚把 `MaxEdgeLength`/`ContourInterval` 由 `PropertyFloat` 改成
  `PropertyLength`）。**`FreeCADCmd` 只加载 App，所以自检全绿也不暴露这个问题。**
  实操：编 `SWDTM` 顶层工程（或 App、Gui 两个目标都编），装的时候两个 `.pyd` 一起拷。
- 跨模块依赖：`Infra3D_Roadway` 等只按**属性名**泛型读 `TINPoints`/`Triangles`
  （不 include SWDTM 头、不链接 SWDTM 符号），因此 SWDTM 改布局**不需要**重编它们。

### 7.1 六个操作类命令的测试文档（`tests/data/`）

前三个命令自带数据（内置 Matterhorn 示例点云 / 新建对象 / DWG 导入的 .fcstd），
其余六个需要"两块已建网曲面"或"参考文档里的 DWG 折线"，因此由脚本生成两个 .FCStd：

```
tests/make_test_docs.py                 生成脚本（可重复运行）
tests/verify_test_docs.py               验证脚本：按命令的真实用法逐条走，改完文档请重跑
tests/data/SWDTM_Test_TwoSurfaces.FCStd DTM_Ground / DTM_Design(+10 m) / DTM_Patch_E(+20 m in X)
tests/data/SWDTM_Test_Polygon.FCStd     DTM_Ground + POLY_RedLine(REDLINE) + LINE_Section(SECTION)
```

| 命令 | 打开哪个文档 / 选什么 | 预期结果 |
|---|---|---|
| Earthwork Volume | TwoSurfaces；地面 + 设计面 DTM | cut 0 / fill 4.84e14 mm³（= 投影面积 × 10 m） |
| Earthwork Volume | TwoSurfaces；设计面留"恒定高程"（默认取高程中值） | 挖填均 > 0 |
| Merge Two DTMs | TwoSurfaces；DTM_Ground + DTM_Patch_E | 三角形数增加，源对象不变 |
| Slope Lines | TwoSurfaces；DTM_Ground + DTM_Patch_E | 177 段（主 20 m / 次 5 m） |
| Cut Hole by Polygon | Polygon；图层 REDLINE → 五边形 | 242 → 257 三角形、1 条孔边界 |
| Clip to Polygon | Polygon；图层 REDLINE → 五边形 | 只留内部（约 41 个三角形） |
| Cross Section | Polygon；图层 SECTION → 折线 | 29 个采样点，高程 -1600 .. +18420 mm |

两个文档**保存前已建好 TIN**，打开即可看到地形；但 TIN 缓存不落盘（模块设计如此），
六个命令在动手前会自动按存档输入重建一次（Report 视图会打印
`ensureTinCache(): rebuilding TIN from stored input...`），**因此打开文档后直接点命令即可，
不需要先跑 Python**。

> ⚠️ 折线坐标以**米**存放：对话框里"源长度单位"默认就是"米 -> ×1000 mm"，保持默认即可对上
> （FreeCAD 内部一律 mm）。
> ⚠️ 红线特意选了"库能干净处理"的五边形 r = 30 m：库的 INTERNAL 挖孔对个别多边形几何会报
> `Line Before Point Insert Error`（EXTERNAL 裁剪不挑形状，详见 `DTM_LIBRARY_NOTES.md` §14.13）。
> 改形状/位置前请重跑 `verify_test_docs.py`。
- 修改 `FeatureDTM.cpp` 等 App 侧代码必须重建 `SWDTM`；只看显示/命令改 `SWDTMGui`。
- 改了 `FeatureDTM.pyi` 需要重新运行 CMake 配置（生成规则在配置期会先把
  `FeatureDTMPy.h/.cpp` 生成一次），再重建 `SWDTM`。
- 常见自检日志关键字：
  - `boundary rings=... outer ring edges=...` —— Edges 提取结果；
  - `debounce -> rebuilding TIN` —— 参数重建已触发；
  - `buildDisplay applying texture... done` —— 一次完整场景构建（载入后应只有一次）；
  - `contours decimated` —— 等高线显示抽稀生效。
- 一键自检：`FreeCADCmd <Mod>/SWDTM/tests/test_dtm_api.py`（见 §6.4）。

---

## 8. 边界情况与注意

1. **Sliver 删三角可能把整个网格删成一条细带**（密网格+狭长删除策略），此时
   `Edges` 如实反映剩余域（可能是一条很窄的环），不是显示 bug；请用 `None` 或合理
   阈值下的 `Max Edge Length` 处理常规扫描数据。
2. 显示层改动尽量让**每种数据变更都收敛到确定状态**；局部增量刷新只用于
   开关/抽稀/纹理这类"不改变几何内容"的属性，其余一律 `buildDisplay()` 全量。
3. `Edges/ContourLines` 中的索引与 `TINPoints/ContourPoints` 必须成对更新，任何一方
   单独被脚本改动都会导致渲染越界或错位（VP 已做索引范围防御；属性只读可防误操作）。
4. 内存态（`m_tinCache`、防抖 last 值、恢复窗口标志）不参与 undo/存档，重开后由
   输入存档+参数重建补全。
5. 默认建网参数是 `EdgeMethod="Max Edge Length"` + `MaxEdgeLength=100000`（mm）。
   `MaxEdgeLength` / `ContourInterval` 都是 `App::PropertyLength`（**长度属性，带单位**）：
   属性面板按用户单位方案显示（`2500 mm` / `2.5 m` …）、可直接按任何长度单位输入
   （脚本可写 `dtm.MaxEdgeLength = "0.5 m"`），而**内部取值**与 `.FCStd` 存档始终是 **mm**
   （`PropertyLength` 底层仍是 `PropertyFloat`，存档格式与既有数值语义不变）。
   注意 `info()` 的长度键按方法接口约定返回 **m**（见 §6.0），与属性数值差 1000 倍。
   ⚠️ **Python 侧读到的是 `Base.Quantity`（不是 float）**：`dtm.MaxEdgeLength - 100000.0`
   会抛 `Unit mismatch`；要 mm 数值请用 `dtm.MaxEdgeLength.getValueAs("mm").Value`。
   赋值仍是"纯数字 = mm"或带单位字符串。
   注意 `PropertyLength` 只接受非负值（0 = 不限制/自动），负值会被属性约束拒绝。
   该模式会**删除最长边超过阈值的三角形**，所以：
   - 地形范围远大于 100 m（例如 DWG 等高线数据按 mm 建网）时，边界附近的三角形
     会被裁掉，表现为"外轮廓被切掉一块"——把 `MaxEdgeLength` 调大（或改
     `EdgeMethod="None"`）即可；
   - 该值只作用于"外部三角形"，内部网格不受影响。
