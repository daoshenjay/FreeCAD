# Bentley DTM 原始库调研笔记（SWDTM 用）

> 目的：在扩充 SWDTM 功能 / 设计 Python API 前，先摸清原始 Bentley `dtm` 库的真实能力边界，
> 避免凭猜测写代码、也避免反复重读同一批文件。
>
> 规则：**每读完一批文件立刻追加到本文件**，并标注 `文件:行号`。未读条目放 §8「待读清单」。

- 原始源码根：`D:\SourceCode Research\SourceCode Research\PowerCivilV8i源码\Civil\bclib\sources\unmanaged\dll\dtm`
  （版本标记：`dtmdefs.h` `$Revision: 1.137 $` / `$Date: 2012/02/24 $`）
- 本工程实际链接的裁剪版：`D:/FreeCadDevelopment/dtm_swdtm`（`include/` + `lib/swdtm.lib`，
  由独立工程编译），见 `src/Mod/SWDTM/App/CMakeLists.txt:4,55-57`
- 编译宏必须与库一致（`App/CMakeLists.txt:61-68`）：`WIN32 BC_NOMDLENV BCIVILDTM_EXPORTS
  BCGEOM_EXPORTS _VISCXX __BENTLEYDTM_BUILD__`

---

## 1. 目录分层地图

| 目录 | 内容 | 说明 |
|---|---|---|
| `Include/*.fdf` / `*.fxx` | 72+72 个接口定义文件（按模块切分：`dtmclip.fdf`、`dtmtrg.fxx`…） | `.fdf` 疑似函数/原型声明源，`.fxx` 疑似同族的 extern 声明；**待读确认**（§8-A） |
| `Include/*.h` | `dtmdefs.h`（常量+结构）、`dtmvars.h`/`dtmevars.h`（全局变量）、`dtmfns.h`、`dtm2dfns.h`、`bcdtm.h`、`IDTM.h`、`DTMProvider.h` 等 | 公开结构定义看 `dtmdefs.h` |
| `2d/*.c` | 两套实现的 C 源：`dtm*.c`（老 API）与 `bcdtm*.c`（新 API），约 130 个文件 | **同一能力常有两份实现**，必须认准 `bcdtm*` |
| `2d/*.cpp` | 少量 C++ 实现：`bcdtmTrg.cpp`、`bcdtmTin.cpp`、`bcdtmMemory.cpp`、`bcdtmStream.cpp`、`bcdtmLoadContours.cpp`、`bcdtmLoadRegions.cpp`、`bcdtmMX.cpp`、`bcdtmcleanup.cpp` | 三角化/内存池/流式 IO 的关键实现在这里 |
| `civilDTMext/` | 44 个 `bcdtmExt*.cpp/h`：面向 Civil 设计的高层操作（Clip/Merge/Insert/Join/SideSlope/Depression/Drainage*/Filter/Mark/List/Data） | `bcdtmExt*` = 在 `bcdtm*` 之上的业务封装，**新功能优先在这里找** |
| `CPPWrappers/` | `bcDTMClass.cpp/.h`、`bcDTM.cpp`、`bcDTMImpl.h`、`BcDTMWrapperClass.h`、`bcDTMFeatureEnumeratorClass.cpp` | C++ 类封装（`bcDTM::`），非 C API |
| `lineargeometry/` | `BcDTMLinearGeometry.cpp`、`bcDTMDrapedLineClass.cpp` | 线性要素贴合（draped line） |
| `CVS/` | 版本控制残留 | 忽略 |

**读代码前先认前缀**：`bcdtm*` = 我们要用的新 API；`dtm*` = 90 年代老 API（同一能力的新旧两代，
参数结构可能不同，别混用）。

---

## 2. 数据模型（已读：`Include/dtmdefs.h:43-52,95-131,282-296,388-513,614-618,662`）

### 2.1 三个核心对象

```mermaid
graph LR
  DAT["DTM_DAT_OBJ<br/>散点&特征(点层)"] -->|bcdtmBuild_triangles| TIN["DTM_TIN_OBJ<br/>三角网(面层)"]
  TIN -->|interpolate| LAT["DTM_LAT_OBJ<br/>格网/栅格"]
  TIN -->|3DModel/Volume| VOL["TAG_POLYGON / VOLTININDEX<br/>体积计算"]
```

池上限：`DTM_MAX_DAT_OBJS 4096`、`DTM_MAX_TIN_OBJS 4096`、`DTM_MAX_LAT_OBJS 256`、
`DTM_MAX_POLYGON_OBJS 256`（`dtmdefs.h:388,431,523,550`）——**这是"池 inUse 计数"问题的来源**：
对象是全局池里的固定槽位，靠 `refCount` 引用计数管理。

### 2.2 `DTM_DAT_OBJ`（散点数据层，`dtmdefs.h:398-421`）

| 字段 | 含义 |
|---|---|
| `dtmFileType/Version` | `DTM_DAT_TYPE 0x47504b45` + `DTM_DAT_FILE_VERSION 502` |
| `numPts, memPts, numFeatPts, incMemPts, iniMemPts` | 点数/容量/特征点数，增量扩容参数 |
| `stateFlag, refCount, userStatus` | 状态、引用计数、脏标记 |
| `xMin..zMax, ppTol, plTol` | 包围盒与容差 |
| `userName[128], dataObjectFileName[128], userMessage[256]` | 名字/文件名/消息（注意 `DTM_FILE_SIZE=128`） |
| `featureCodeP, userTagP, pointsP, guidP` | **并行数组**：点坐标 + 每点的特征码 + 用户标签 + GUID |

要点：**点、特征码、userTag、GUID 是 4 条等长并行数组**（`DTM_DATA_POINT {X,Y,Z}`，
`DTM_USER_TAG = __int64`，`DTM_FEATURE_CODE = long`）。所以"点带属性"靠并行数组而不是结构体数组。

### 2.3 `DTM_TIN_OBJ`（三角网层，`dtmdefs.h:474-513`）

分三段，字段顺序很重要（二进制兼容）：

**(a) 计数段**
`numPts, memPts, iniMemPts, incMemPts, numSortedPts`（点数/容量/排序点数）、
`cListPtr, cListDelPtr, cListLastDelPtr`（环形链表指针——推测是点插入时的活动链表）、
`numFeatureTable/memFeatureTable/...`、`numFeatureList/...`、`numFeatureMap/...`（三套特征容器的计数+容量）、
`numTriangles, numLines, hullPnt, nextHullPnt`（三角形数、线数、凸包起点/下一点）、
`nullPtr, nullPnt, numDecDigits, nullUserTag, nullGuid`。

**(b) 元信息段**：`refCount, userStatus`、`plTol, ppTol, mppTol`（点线/点点/多点容差）、
`xMin..zRange` 包围盒与范围、时间戳、`userName/tinObjectFileName/userMessage`、
保留字段 `SL1-5, SI641-5, SD1-5, SP1-5`。

**(c) 数据数组段**（`dtmdefs.h:507-512`）

| 指针 | 元素类型 | 用途 |
|---|---|---|
| `pointsP` | `DTM_TIN_POINT {X,Y,Z}` | TIN 顶点坐标（**包含被挖孔留下的孤儿点**，见 §4） |
| `nodesP` | `DTM_TIN_NODE` | 每个点一个节点：`PRGN,PCWD,hPtr,cPtr,tPtr,sPtr,fPtr` |
| `cListP` | `DTM_CIR_LIST {pntNum,nextPtr}` | 环形（插入顺序）点链 |
| `fTableP` | `DTM_FEATURE_TABLE {firstPnt,dtmFeatureType,internalToFeature,userTag,userGuid}` | **特征表：一个特征一条** |
| `fListP` | `DTM_FEATURE_LIST_VER200 {nextPnt,dtmFeature,nextPtr}` | 特征点链（点→同特征的下一点） |
| `fMapP` | `DTM_FEATURE_MAP {char fMap}` | 点→特征类型 的位图/映射 |

`DTM_TIN_NODE` 是理解三角网的钥匙（`dtmdefs.h:441-453`）：
`PRGN`（推测=point region/triangle 归属）、`PCWD` 是位域 ——
**bit1 = 点在 void 内（Point In Void）、bit2 = 插入点、bit3 = 插入点与已有 TIN 线相交**；
`hPtr`(hull)、`cPtr`(circular)、`tPtr`(triangle)、`sPtr`(sorted?)、`fPtr`(feature)。

> ❗**待确认（§8-B）**：`DTM_TIN_OBJ` 里**没有独立的 Triangles 数组**，
> 三角形很可能由 `nodesP[].tPtr` + 邻接指针隐式表达（`bcdtmLoadNgp_tinTrianglesFromTriangleObject`
> 之类函数负责"编译"出来）。这解释了库里多处 API 要求 `numTrianglesP` 传索引个数等细节。

### 2.4 其它对象（按需再读）
`DTM_LAT_OBJ`（格网，`NXL/NYL/NOLATPTS`、`LAT` float 数组，`dtmdefs.h:527-538`）、
`DTM_POLYGON_OBJ`（多边形：`DTM_POLYGON_LIST` + `polyPtsP`，`:554-564`）、
`LSTOBJ`（点表对象，`:600-605`）、`TAGOBJ`（`:581-587`）。

---

## 3. 特征类型枚举 `DTMF_*`（`dtmdefs.h:211-278`）——扩充功能的"能力清单"

按用途分组（这些值就是属性里存的特征码）：

| 组 | 常量 | 值 |
|---|---|---|
| 散点 | `DTMF_RANDOM_SPOT` 0、`DTMF_GROUP_SPOT` 1、`DTMF_SPOT`/`DTMF_DAT_POINT` 2、`DTMF_FEATURE_SPOT` 5、`DTMF_FLOW_ARROW` 6、`DTMF_DTM_POINT` 17 | |
| 三角网内部 | `DTMF_TIN_POINT` 15、`DTMF_TIN_LINE` 16、`DTMF_TRIANGLE_INDEX` 3、`DTMF_TRIANGLE_INFO` 4 | |
| **约束线** | `DTMF_HARD_BREAK` **10**、`DTMF_SOFT_BREAK` 11、`DTMF_DRAPE_LINE` 12、`DTMF_GRAPHIC_BREAK` 13、`DTMF_CONTOUR_LINE` 14 | 硬断线/软断线 |
| **挖孔/岛** | `DTMF_VOID` **20**、`DTMF_VOID_LINE` 30、`DTMF_ISLAND` 21、`DTMF_HOLE` 22、`DTMF_HOLE_LINE` 32、`DTMF_BREAK_VOID` 25、`DTMF_DRAPE_VOID` 26 | 挖孔主力 `DTMF_VOID` |
| 凸包 | `DTMF_HULL` 23、`DTMF_HULL_LINE` 24、`DTMF_TIN_HULL` 27、`DTMF_DRAPE_HULL` 28 | |
| 三角网/格网输出 | `DTMF_TRIANGLE` 101、`DTMF_TRIANGLE_EDGE` 102、`DTMF_LATTICE` 103、`DTMF_LATTICE_EDGE` 104、`LATTICE_XLINE/YLINE/POINT` 105-107、`DTMF_CONTOURS` **110** | |
| 坡度/主题 | `DTMF_ZERO_SLOPE_LINE/POLYGON/TRIANGLE` 112-114、`DTMF_ISO_LINE/CELL` 200/201、`DTMF_THEME` 210、`DTMF_SLOPE_TOE` 220、`DTMF_GRADE_SLOPE` 440 | 坡度分析/等值区 |
| 水文分析 | `DTMF_LOW_POINT` 400、`HIGH_POINT` 401、`SUMP_LINE` 402、`RIDGE_LINE` 403、`DESCENT_TRACE` 404、`ASCENT_TRACE` 405、`CATCHMENT` **406**、`LOW_POINT_POND` 408、`POND_ISLAND` 409 | 汇水/山脊/积水盆地 |
| 可见性 | `DTMF_VISIBLE_POINT/LINE` 415/420、`INVISIBLE_POINT/LINE` 416/421、`DTMF_SLOPE_LINE` 422 | 视线分析 |
| 区域 | `DTMF_POLYGON` 430、`DTMF_REGION` 431 | |
| 网格输出 | `DTMF_POLY_MESH_COUNTS` 500、`VERTICES` 501、`FACES` 502、`TRIANGLE_MESH` 503、`LATTICE_MESH` 504、`TRIANGLE_SHADE_MESH` 506、`TRIANGLE_HILL_SHADE_MESH` 508、`INROADS_RECTANGLE` 507 | 渲染/导出用网格 |
| 清理 | `DTMF_CLEANUP_CHANGES` 1、`DTMF_CLEANUP_VOIDSANDISLANDS` 2、`DTMF_CLEANUP_ALL` 3 | 清理选项位 |

结论：库里**远超我们目前用到的**能力至少有：软断线、等值区（主题/ISO）、坡度坡向分析、
水文（汇水/山脊/积水）、可见性/视线、体积、区域、格网(Lattice)。§7 会做取舍。

---

## 4. 常量与容差（`dtmdefs.h:118-130,152-207`）

- 空值哨兵：`DTM_NULL_PNT 2138888888`、`DTM_NULL_PTR 2139999999`、`DTM_NULL_USER_TAG/-FEATURE_ID -9898989898`；
  另有老命名 `TIN_NULL_PNT 888888888`、`TIN_NULL_PTR 999999999`。
  → 遍历点数组时**遇到这些值表示"槽位空/结束"**，不是真实坐标。
- 容差：`DTM_PPTOL 0.0001`、`DTM_PLTOL 0.0001`、`DTM_NUM_DEC_DIGITS 4`、`DTM_TINY 1e-20`、`DTM_INFINITE 1e38`。
- 方向：`DTM_CLOCKWISE 1` / `DTM_ANTICLOCKWISE 2`；`DTM_INSIDE 1 / OVERLAP 2 / OUTSIDE 3 / RECTANGLE 4`；
  `DTM_INTERNAL 1 / DTM_EXTERNAL 2`（clip 用，注意与 `DTM_INSIDE/OUTSIDE` 是两套）；
  `DTM_CREATE 1 / DTM_APPEND 2`；栅栏 `DTM_FENCE_BLOCK 1 / DTM_FENCE_SHAPE 2`；转角 `DTM_MITRE_CORNER 1 / DTM_ROUND_CORNER 2`。
- 内存调优（非 CE 平台，`dtmdefs.h:173-178`）：
  `DTM_INI_MEM_PTS 250000`、`DTM_INC_MEM_PTS 50000`、`INI/INC_MEM_FEATURES_TABLE 1000`、
  `INI/INC_MEM_FEATURES_LIST 50000`。
  → **初次分配就是 25 万个点的量级**，这是"小数据集也占大内存/池计数"的原因之一。

---

## 5. 已确认的集成事实（本工程侧）

- `src/Mod/SWDTM/App/CMakeLists.txt:3-5` 定义 `SWDTM_DTM_LIB_DIR = D:/FreeCadDevelopment/dtm_swdtm`。
- 只有同时满足 `lib/swdtm.lib` 存在才链接，否则编译期警告 "DTM 功能将不可用"（`:55-72`）。
- `FeatureDTM.pyi` + `FeatureDTMPyImp.cpp` 由 `generate_from_py(FeatureDTM)` 生成绑定（`:14-19`）。
- 测试脚本随模块拷贝：`tests/example_dtm_create.py`、`tests/test_dtm_api.py`（`src/Mod/SWDTM/CMakeLists.txt:35-54`）。

## 6. 与库交互时要注意的坑（已知，来自 Spike 与本次阅读）

1. 空槽位哨兵值（§4）必须过滤，否则会把 `DTM_NULL_PNT` 当坐标用。
2. `refCount` + 4096 槽位池 → create/free 必须配对；Spike 观察到 INTERNAL clip 失败后池 `inUse` 从 3 变 4
   （对象泄漏），也印证对象不是 `new/delete` 而是池。
3. `DTM_TIN_OBJ` 无显式 Triangles 数组（§2.3 待确认），点/三角形提取都要经过库函数而不是直接读数组。

---

## 7. 细化待读清单（A–G 是待办编号，不是章节号）

### §8-A `Include/*.fdf` 与 `*.fxx` 的作用与生成关系
- 抽查 `dtmclip.fdf` / `dtmclip.fxx` / `dtmtrg.fdf` / `dtmtrg.fxx` / `bcdtm.h` / `dtm2dfns.h` 开头 60 行。
- 目标：搞清"接口定义 → 声明"的机制，以及**我们能否从这些文件自动枚举库的可用函数**（对设计 Python API 极有价值）。

### §8-B 三角形如何存储与提取（最高优先级）
- `2d/dtmtin.c`、`2d/bcdtmTin.cpp`、`2d/bcdtmTrg.cpp`、`2d/bcdtmNgp.c`
- 目标：`nodesP[].tPtr` 的语义、`numTriangles` 的维护方式、三角形邻接/边表从哪来、
  为什么 `bcdtmLoadNgp_tinTrianglesFromTinObject` 的 `numTrianglesP` 是索引个数且 `tinPtsPP` 不能传 nullptr。

### §8-C 三角化与挖孔路径
- `2d/bcdtmTrg.cpp`、`2d/dtmtrg.c`、`2d/bcdtmNgp.c`、`2d/bcdtmLoadFeatures.c`、`Include/dtmtrg.fxx`
- 目标：`bcdtmBuild_triangles` 全部参数含义；边处理方法（None/Sliver/Max Edge Length）的确切代码分支；
  `DTMF_VOID` 在三角化时被怎样消费（为什么孔内原始散点变成孤儿点、有无压实步骤）。

### §8-D clip / merge / insert / join
- `2d/bcdtmClip.c`、`bcdtmClip1.c`、`dtmclip.c`、`dtmclip1.c`、`bcdtmMerge.c`、`dtmmerge.c`、
  `bcdtmInsert.c`、`bcdtmJoin.c`、`civilDTMext/bcdtmExtClip.cpp`、`bcdtmExtMerge.cpp`
- 目标：`DTM_INTERNAL` 失败的确切代码位置与日志 `Line Before Point Insert Error`；
  polygon 参数的内存布局（是否 x,y 交替 + `DTM_NULL_PNT` 结束）；`usingOffsets` 的偏移结构体与符号约定；
  `extractAndInsertHoleTinObject` 为何 no-op。

### §8-E 贴合 / 等高线 / 坡度 / 体积 / 水文
- `2d/bcdtmDrape.c`、`dtmdrape.c`、`dtmSContour.c`、`bcdtmPolyContour.c`、`bcdtmSlope.c`、`dtmslope.c`、
  `bcdtmLattice*.c`、`bcdtmTinVolume.c`、`bcdtmTheme.c`、`civilDTMext/bcdtmExtSideSlope.cpp`、`bcdtmDepression.cpp`、`bcdtmExtDrainage*.cpp`
- 目标：drape 家族的全部变体与 `drapeFlag` 语义；等高线生成入口与间距语义；坡度/坡向接口；
  体积计算（棱柱法 vs 格网法）；汇水/山脊/积水能否直接给 Python 用。

### §8-F C++ 包装层
- `CPPWrappers/bcDTMClass.cpp`、`bcDTM.cpp`、`bcDTMImpl.h`、`BcDTMWrapperClass.h`、`bcDTMFeatureEnumeratorClass.cpp`
- 目标：是否提供了比 C API 更好用的对象化接口（枚举特征等），决定我们在 App 层是封装 C API 还是 C++ 类。

### §8-G 高层扩展 `civilDTMext/*`
- 逐个看 `bcdtmExt*.h` 的导出函数签名（先看 .h 看能力，再按需下钻 .cpp）。
- 目标：产出"库里现成可用的高层操作"清单，直接映射到 SWDTM 属性/方法。

---

## 8. API 导出机制：`.fdf` / `.fxx` 是怎么来的（已确证）

`.fdf`/`.fxx` 由 `.c` 源**自动生成**（文件头写着 `$InputFile: .\2d\dtmclip.c $`）：

| 文件 | 内容 | 源码里的标记 |
|---|---|---|
| `*.fdf` | `Public`（库内可见）+ `NATDLLEXP`（DLL 导出）函数原型 | `Public int foo(...)` / `NATDLLEXP int foo(...)` |
| `*.fxx` | `Private`（`static`）函数原型 | `Private int foo(...)` |

`bcDTMBaseDef.h:28-60` 定义修饰符：
`DTMPrivate = static`；`DTMPublic = __declspec(dllexport)`（仅 `BCIVILDTM_EXPORTS` 时）；
`NATDLLEXP` 在 `DTMSTATICLIB` 下**展开为空** —— 正好对应我们链接 `swdtm.lib` 静态库的场景。
`dtmfns.h` 是汇总原型头（`bcDTMBaseDef.h:78` 里被 `extern "C"` 包含）。

> ✅ **结论：`.fdf` 就是"库能力索引"。**
> `grep -E '^(NATDLLEXP|Public)\s+\w+\s+\w+' Include/*.fdf` 即可枚举全部可调用函数，
> 这是设计 Python API 的现成目录，不用逐个 `.c` 去翻。

---

## 9. 能力清单（按模块摘录，均来自 `.fdf` 实测行号）

### 9.1 对象与数据层 `dtmobj.fdf`

- 生命周期：`bcdtmObject_createDataObject(**pp)`、`deleteDataObject(**pp)`、`deleteAllDataObjects()`、
  `deleteAllExceptCurrentDataObjects()`、`getNumberOfDataObjects(&inUse,&available)` ←　**Spike 里观察"池 inUse"的正是这个**
- 容差/内存：`bcdtmObject_setTolerancesDataObject(Data,Ndd,Pptol,Pltol)`、
  `setMemoryAllocationParametersDataObject(dataP,inimemPolyPts,incmemPolyPts)`、`resizeMemoryAllDataObjects()`
- 前处理：`processDataObject`、`sortDataObject`、`qsortDataObject`、`deleteDuplicatesDataObject`、
  **`deSortDataObject(dataP)`**（Spike S1b 验证的"不需要调用"的那个）
- 复制/拼接：`copyDataObjectToDataObject`、`appendDataObjectToDataObject(d1,d2)`
- 点查询：`testForPointInDataObject(Data,X,Y,&InFlag,&Z)`
- 存点/存特征：`storePointInDataObject(...)`、`storeDemPointInDataObject(...)`、
  **`storeDtmFeatureInDataObject(...)`**（断线/孔就是靠这个入库）
- 特征编辑：`deleteDtmFeatureUsingTagFromDataObject`、`deleteDtmFeatureUsingGuidFromDataObject`、
  `updateFeatureTypeUsingTagDataObject`、`deleteHullFromDataObject`
- 整体变换：`moveZDataObject(Data,MoveFlag,Z)`、`moveXYZDataObject`、`moveXYZUsingTagDataObject`、`moveZUsingTagDataObject`

### 9.2 装载与等高线 `dtmload.fdf`

- 装载：`bcdtmLoadNgp_storeFeaturePoint(X,Y,Z)`、`bcdtmLoadNgp_writeDtmFeature(dtmFeatureType,userTag)`、
  `bcdtmLoadNgp_removeDuplicateLoadPoints()`、`bcdtmLoadNgp_removeDuplicateContourPoints()`、
  `bcdtmLoadNgp_copyLoadPointsToPointArray(**pointsPP,&numPointsP)`
- 按特征提取（Spike 已用）：`bcdtmLoadNgp_dtmFeatureTypeFromTinObject(tin,DTMF_*,cb,...)`、
  `...FromDataObject/FromTinFile/FromLatticeFile`、`...dtmFeaturesForUsertagFromTinObject`
- 带栅栏装载：`bcdtmLoadNgp_loadDtmFeature(clipTinP,useFence,fenceOption,loadFn,dtmFeatureType,userTag,userGuid,userP)`
- **等高线**：`bcdtmLoad_buildContourIndexTinObject(Tin,cMinZ,cMaxZ,cInt,cReg,char **tinLinePP,DtmContourIndex **idx,long *numIdx)`
  → `cInt` = 间距、`cReg` = 规则/容差，**这就是 `ContourInterval` 属性的后端**
  配套：`getFirstTinLineForContourFromIndex`、`sortContourIndexCompareFunction`
- **两 TIN 之间边坡线**：`bcdtmLoad_slopeLinesBetweenTinObjects(tin1,tin2,majorInterval,minorInterval)`
- 线与栅栏：`bcdtmLoad_truncateRadialAtTinHullTinObject(Tin,Sx,Sy,Ex,Ey,&Hx,&Hy,&Hz)`、`setLineTinObject/testLineTinObject`
- 释放（必须配对）：`bcdtmLoadNgp_freeMemory()`、`freeLoadMemory()`、`freeContourMemory()`、`clearLoadPoints()`

### 9.3 三角化与 TIN 后处理 `dtmtin.fdf`（★最能扩充功能的一组）

- 三角化核心：**`bcdtmTin_triangulateTinObject(Tin,long DtmFeature[100],DTM_DAT_OBJ *DrapeVoid,long EdgeFlag,double MaxSide)`**
- **挖孔/岛/洞处理**：`processVoidsTinObject(Tin)`、`processBreakVoidsTinObject`、`processDrapeVoidsTinObject`、
  `insertDrapeVoidIntoTinObject(Tin,userTag,userGuid,VoidPts,numVoidPts)`、`processIslandsTinObject`、
  `processHolesTinObject`、`processPolygonsTinObject`、`processConnectedLinesTinObject(Tin,GraphicBreak,Contour,Break)`
- **边处理方法（EdgeFlag 分支）**：`precisionRemoveEdgeSliversTinObject(Tin,MessageFlag,Pltol)`、
  `removeExternalSliverTrianglesTinObject(Tin)`、**`removeExternalMaxSideTrianglesTinObject(Tin,MaxSide)`**
  ←　对应我们属性里的 `None / Sliver / Max Edge Length`
- 外部三角形与边界：`determineDirectionAndEliminateExternalTrianglesTinObject(Tin)`、`setConvexHullTinObject(Tin,p1,p2)`、
  `testIfHullLineCanBeRemoved`、`removeNoneFeatureHullLinesTinObject`、**`clipTinToBoundaryPolygonTinObject(tinP)`**
- **压实/压缩（可能解决"孔内孤儿点"）**：`compactCircularListTinObject`、`compactFeatureTableTinObject`、
  `compactFeatureListTinObject`、`compactDataTableTinObject`、`resortTinStructureTinObject`、`qsortTinObject`
- 其它：`markInternalVoidPointsTinObject`、`clipDtmFeaturesToVoidsTinObject`、
  `addLinearFeatureToTinObject(Tin,DtmFeature,userTag,userGuid,Spnt,ClearListFlag)`
- `dtmtrg.fdf` 三角化入口层：
  `bcdtmBuild_triangles(DTM_DAT_OBJ **Data,DTM_TIN_OBJ **Tin,long DeleteFlag,char *TinFile,long SaveFlag,long EdgeFlag,double MaxSide)`
  `bcdtmBuild_trianglesFromDataObject(...,double Upptol,double Upltol,long EdgeFlag,double MaxSide)`（可自定义容差）
  `bcdtmBuild_checkTrianglesTinObject`、`bcdtmBuild_checkTinStructureTinObject`、`bcdtmTin_triangulateDemTinObject`

### 9.4 拓扑查询与遍历 `dtmlist.fdf`（★渲染三角网的正确姿势）

- 遍历：`bcdtmList_nextClockTinObject(Tin,p1,p2)` / `nextAntTinObject(Tin,p1,p2)`
- 判定：`testForValidTriangleTinObject`、**`testForVoidTriangleTinObject(Tin,P1,P2,P3,&VoidFlag)`**、
  `testForBoundaryLineTinObject`、`testForHullPointTinObject`、`testForHullLineTinObject`、
  `testIfPointOnIslandVoidOrHoleHullTinObject`、`testIfPointOnVoidOrHoleHullTinObject`、
  `testIfPointOnTinOrDtmFeatureHullTinObject`、`testForDtmFeatureLineTinObject`、`testIfPointOnDtmFeatureTinObject`
- 取特征（渲染颜色/线型用）：`getDtmFeaturesForPointTinObject(tinP,point,**features,&num)`、
  `getDtmFeaturesForLineTinObject(tinP,p1,p2,**features,&num)`、`getHullFeaturesForPointTinObject`、
  `getDtmFeatureTypeOccurrencesForPointTinObject`
- 改线：`insertLineTinObject`、`addLineTinObject`、`deleteLineTinObject`、`removeLineTinObject`、
  `insertLineBeforePointTinObject`、`insertLineAfterPointTinObject`、`deletePointTinObject`
- 其它：`extractHullTinObject`（Spike 用过，取凸包点数组）、`testForMultipleLineConnectionsTinObject`

### 9.5 裁剪与合并 `dtmclip.fdf` / `dtmmerge.fdf`

`dtmclip.fdf`：
- **`bcdtmClip_tinToPointArrayPolygonTinObject(tin, &clipTin, P3D *pts, long numPts, long clipOption)`**
  文档（`dtmclip.fdf:25-37`）明写：`clipOption, 1 = Clip Internally 2 = Clip Externally`
  ⚠️ 但**库自己的调用一律传 `2`**（`dtmprism.c:295`、`dtmprism2.c:99`、`dtmslope.c:235`），
  且传 2 得到的是"保留多边形内部"。**参数 1 是几乎无人走的路径 → 与 Spike S2b 失败吻合**（详见 §10.3）
- `bcdtmClip_usingOffsetsTinObject(tin,&clipTin,pts,numPts,clipOption,isHorOffset,horOffset,isVertOffset,vertOffset)`
  文档：`horOffset < 0 = 向内、> 0 = 向外`（与 Spike S5 实测一致）
- 其它：`fromPolygonTinObject/FromFileTinObject/fromFileTinFile`、
  `bcdtmClip_fromPolygonTinObjects(tin1,tin2,...,**tin3,**tin4)`（一次切出内/外两份）、
  `bcdtmClip_checkPolygonsIntersect`、`bcdtmClip_intersectPolygonsP3D`、
  `bcdtmClip_getIntersectWithPointArrayPolygon`、
  **`bcdtmClip_pointInPointArrayPolygon(P3D *PolyPts,long NumPolyPts,double Xp,double Yp)`**
  ← 多边形 = **扁平 `P3D` 数组 + 点数，无终止哨兵**；返回 1/0 表示内外
  （Spike 里"边界上的点被判为内部"就是它，S1 判据要内缩的原因）

`dtmmerge.fdf`：`bcdtmMerge_tinObjects(tin1P,tin2P,internalFlag)`（internalFlag：1=tin2 完全在内、
2=内外都有、0=自动判断）、`bcdtmMerge_checkTinsIntersectTinObject(t1,t2,&InternalFlag)`

### 9.6 贴合 `dtmdrape.fdf`（★断面/纵断面/边界交点的现成实现）

- 点：`bcdtmDrape_pointTinObject(Tin,X,Y,&Z,&DrapeFlag)`、
  **`bcdtmDrape_pointWithOffHullToleranceTinObject(Tin,X,Y,OffHullTolerance,&Z,&DrapeFlag)`**（凸包外容差内也插值）、
  `bcdtmDrape_pointCopyParallelTinObject`、`bcdtmDrape_pointTinFile(TinFile,...)`
- 属性版（我们在用）：`bcdtmDrape_pointReturnAttributesTinObject(Tin,X,Y,&Z,&Flag,P3D TinPoints[3],&SlopeDeg,&SlopePct,&Aspect,&Height)`
- 线：`bcdtmDrape_lineTinObject(Tin,FirstCall,Xs,Ys,Xe,Ye,**UserDrapeType,**UserDrapePts,&NumDrapePts)`、
  **`bcdtmDrape_lineStringTinObject(Tin,StringPts,NumStringPts,&UserDrapeLine,&UserDrapeType,&UserDrapePts,&NumDrapePts)`**
  ← 折线贴合 = 断面数据来源
- 螺旋线：`bcdtmDrape_spiralOnTinObject(...R1,R2,SpiralLength,Offset,Xs,Ys,Xe,Ye,Xi,Yi,...)`
- 单步推进：`getNextDrapePointTinObject`、`getNextPointFromTriangle/FromEdge/FromPointTinObject`、`getPointTypeTinObject`
- **交点**：`bcdtmDrape_findClosestLineInterceptWithHullTinObject(tin,sx,sy,ex,ey,&pntType,&p1,&p2,&x,&y,&z)`、
  `findClosestLineInterceptWithVoidHullTinObject`（孔边界交点）
- 释放：`bcdtmDrape_freeDrapeMemory()`、`removeType3DrapeVertices(...)`
- `drapeFlag` 语义（`bcdtm.h:76-79`）：`BC_DTM_POINTOUTSIDE 0`、`BC_DTM_POINTIN 1`、
  `BC_DTM_POINTINVOID 2`、`BC_DTM_POINTINPOINTORLINE 3` ← **与我们文档里写的 0/1/2/3 完全一致**

### 9.7 体积（挖填方）`dtmprism.fdf`（★工程价值最高、目前完全没暴露）

- **两曲面之间**：`bcdtmPrismoidal_surfaceToSurfaceTinObjects(Tin1,Tin2,VOLRANGETAB *ranges,numRanges,P3D *PadPts,numPadPts,&Cut,&Fill,&Balance,&Area)`
  ← 地面 TIN vs 设计 TIN 的挖填方
- **曲面到设计平面**：`bcdtmPrismoidal_surfaceToPlaneTinObject(Tin,ranges,numRanges,PadPts,numPadPts,Elevation,&Cut,&Fill,&Balance,&Area)`
- 土方平衡：`bcdtmPrismoidal_surfaceBalanceTinObjects(Tin1,Tin2,PadPts,numPadPts,&Area1,&Area2,&Balance)`
- 单三角形（可自己遍历累加、支持进度回调）：`bcdtmPrismoidal_prismToFlatPlaneTinObject(Tin,P1,P2,P3,Elevation,&Cut,&Fill,&Area)`、
  `bcdtmPrismoidal_prismToFlatPlane(Elev,x1..z3,&Cut,&Fill,&Area)`、`bcdtmPrismoidal_prismoidalVolume(...&Cut,&Fill)`
- 分层：`VOLRANGETAB {Low,High,Cut,Fill}`（`dtmdefs.h:286`）+ `bcdtmPrismoidal_calculateRangeVolumes(...)`
- 多边形内体积：`bcdtmPrismoidal_calculateVolumeSurfaceToPlaneTinObject(Tin,Poly,IntersectFlag,ranges,numRanges,Elev,&Cut,&Fill,&Balance,&Area)`
- 标记点累计法：`markInternalTptrPolygonPointsTinObject` / `calculateVolumesForMarkedInternalTptrPolygonPointsTinObject`

### 9.8 高层 Civil 扩展 `civilDTMext/*.h`（★比 C API 更贴近业务）

`bcdtmExtMerge.h`：
- `bcdtmExtObject_createTinDtmObject(BC_DTM_OBJ *dtmP, long edgeOption, double maxSide)` ← **edgeOption+maxSide 的高层入口**
- `bcdtmExtObject_processForTriangulationDtmObject(dtmP)`、`removeDuplicatePointOffsetsDtmObject(dtmP)`
- `bcdtmExtMerge_dtmObjects(dtm1P,dtm2P,internalFlag)`、`insertHolesIntoDtmObject(dtm1P,dtm2P,internalFlag)`、
  **`internallyClipDtmObject(dtmP,internalFlag,P3D *clipPtsP,long numClipPts,long *firstPntP)`**、
  `detectAndInsertImpliedVoidsDtmObject(dtm1P,dtm2P)`、`insertImpliedVoidDtmObject(dtmP,point,numPoints)`、
  `copyDtmFeaturesToDtmObject(dtm1P,dtm2P)`

`bcdtmExtClip.h`：
- **`bcdtmExtClip_insertIslandAndVoidBoundariesDtmObject(dtmP,bndyDtmP,horizontalOffset,verticalOffset)`**
  ← "按边界+偏移插入岛/孔边界"，很可能就是我们要的"带偏移挖孔/裁剪"
- `clipPolygonlFeaturesToVoidsAndIslandsDtmObject(dtmP,voidIslandDtmP)`、`toVoidIslandFeaturesDtmObject`
- `determineSurroundFeatureTypeDtmObject(dtmP,&surroundFeatureTypeP)`
- `bcdtmExtPolygon_intersectPolygons(p1,n1,p2,n2,&result,**polyPP)`、`getDifferencePolygonsDtmObject`

> `BC_DTM_OBJ` 是比 `DTM_TIN_OBJ` 更高一层的对象（`civilDTMext` 全用它作参数），
> 结构体定义待读（见 §7-F）。`bcdtm.h:136-137` 另有 `BC_DTMCLIPPINGMETHOD_INTERNAL 0 / EXTERNAL 1`
> ⚠️ **与 `dtmdefs.h:198-199` 的 `DTM_INTERNAL 1 / DTM_EXTERNAL 2` 数值不同，是两套枚举，极易踩坑**（见 §10.3）。

---

## 10. 关键实现细节（已确证，直接影响我们写代码）

### 10.1 三角形没有显式数组，必须"走环形表"恢复（★）

库里到处是这同一段模式（`dtmslope.c:240-252`、`dtmprism.c:301-320`、`dtmprism2.c:129+` 等）：

```c
for (p1 = 0 ; p1 < tin->numPts ; ++p1) {                 // 0. 清 sPtr 后逐点扫描
  if ((clc = (tin->nodesP+p1)->cPtr) != tin->nullPtr) {   // 1. 该点有环形表？
    p2 = bcdtmList_nextAntTinObject(tin, p1, (tin->cListP+clc)->pntNum);
    while (clc != tin->nullPtr) {
      p3 = (tin->cListP+clc)->pntNum;
      clc = (tin->cListP+clc)->nextPtr;                   // 2. 环形表下一项
      if (p2 > p1 && p3 > p1 && (tin->nodesP+p3)->hPtr != p1) {   // 3. 去重 + 排除凸包边
        bcdtmList_testForVoidTriangleTinObject(tin,p1,p2,p3,&voidFlag);
        if (!voidFlag) { /* 这才是有效三角形 (p1,p2,p3) */ }
      }
      p2 = p3;
    }
  }
}
```

要点：
- 三角形 = 点 p1 环形表上的相邻点对 (p2,p3)，**`p2>p1 && p3>p1` 是去重条件**（每个三角形只算一次）；
- `(nodesP+p3)->hPtr != p1`（或 `nodesP+p1)->hPtr != p2`）用来**排除凸包边上的退化组合**；
- 这与 §2.3 推断一致：`nodesP[].tPtr` 不是"三角形数组下标"，真正靠 `cPtr/cListP/hPtr`。
- **对我们的意义**：`bcdtmLoadNgp_tinTrianglesFromTinObject` 之类就是把这套循环包好；若自己提取，必须照抄这段条件，否则会多算/漏算。

### 10.2 挖孔 = 拓扑保留 + 逻辑过滤（解释了 Spike 的"孤儿点"）

`bcdtmList_testForVoidTriangleTinObject` 在**每次用到三角形时**都被调用 —— 说明孔内三角形
**仍然存在于拓扑里**，只是在"判为 void"后被跳过。配合 `DTM_TIN_NODE.PCWD` 的
`Bit1 = Point In Void`（`dtmdefs.h:444-452`）可以确认：**孔内原始散点被标记为 in-void 并保留在 `pointsP`，
没有被立刻删除**。

因此：
- Spike 看到"孔内顶点 148 个"= 这些被标记的原始点还在；
- 有现成的压实出口：`bcdtmTin_compactCircularListTinObject` / `compactFeatureListTinObject` /
  `compactDataTableTinObject` / `resortTinStructureTinObject`（§9.3）—— **待验证能否把孔内点真正删掉**
  （若可行，`DTMF_VOID` 的内存占用与渲染顶点数都能降下来）。

### 10.3 clip 的 `clipOption`：文档与用法/实测互相矛盾（★风险最高）

三处证据：

| 来源 | 说法 |
|---|---|
| 文档注释 `dtmclip.fdf:29` | `1 = Clip Internally, 2 = Clip Externally` |
| 库自身调用 `dtmprism.c:295`、`dtmprism2.c:99`、`dtmslope.c:235` | **全部传 `2`**，且后续面积/体积计算是在多边形**内部**进行 |
| 我们的 Spike | 传 `2` → 保留内部（成功，rc=0）；传 `1`（= `DTM_INTERNAL`）→ rc=1 失败 + 对象泄漏 |

结论（暂定）：**`2` = 保留多边形内部（要用的那个）；`1` 是失败/无人维护路径**。
另需注意 `bcdtm.h:136-137` 的 `BC_DTMCLIPPINGMETHOD_INTERNAL 0 / EXTERNAL 1` 是**另一套 0/1 枚举**，
不要与 `DTM_INTERNAL 1 / DTM_EXTERNAL 2` 混用 —— 这极可能就是"传错枚举导致 rc=1"的根因之一。
→ 待办：在 `2d/bcdtmClip.c` 里核对 `clipOption` 的分支与 `Line Before Point Insert Error` 出处（§7-D）。

### 10.4 多边形/点数组的传参约定

- clip / drape 的 polygon 参数 = **扁平 `P3D` 数组 + 点数**，末尾**不需要**哨兵
  （`bcdtmClip_pointInPointArrayPolygon(P3D*,long,double,double)`、`bcdtmClip_tinToPointArrayPolygonTinObject(...,P3D*,long,...)`）。
- 而 `DTM_POINT_ARRAY` / `DTM_POINT_ARRAY_TILE`（`dtmdefs.h:290-296`）是另一套"带 tile 分页"的数组表达，
  用于超大点集；不要和上面的混用。
- `P3DTAG`（`:377`）可给点挂多个特征标签（`FEATTAG {dtmFeature, userTag}`），是"一个点属于多个特征"的表达。

---

## 11. 结论与对 SWDTM 的初步映射（滚动更新）

| 库能力 | 现状 | SWDTM 侧可做的映射 |
|---|---|---|
| 三角化 + 边处理（None/Sliver/MaxSide） | 已用 | 属性 `EdgeMethod` / `MaxEdgeLength`（本次 4 个默认值之一，已对齐 `EdgeFlag/MaxSide`） |
| `DTMF_VOID` 挖孔 | 已用（Phase 1） | 属性 + `addHole()` 之类方法；**可再暴露压实**降低内存 |
| 点贴合 / 属性查询 | 已用 | Python `drape()` / `queryPoint()` |
| clip 保留内部 | Spike 验证可用 | 可暴露 `clipToPolygon()` |
| 合并 | 未用 | `mergeTIN()` |
| **线/折线贴合（断面）** | 未用 | `drapeLine(points)` → 纵/横断面 |
| **等高线索引生成** | 只用了渲染侧的自算 | `ContourInterval` 真实后端 `bcdtmLoad_buildContourIndexTinObject`，可减少自研代码 |
| **等高线主/次（计曲线/首曲线）区分** | ❌ **库不提供** | 自行按高程判定：详见 §11.1 |
| **挖填方体积** | 未用 | `volumeToPlane(elev)` / `volumeToSurface(tin2)`，工程价值极高 |
| 主题/坡度/等值区、水文（汇水/山脊/积水）、可见性 | 未用 | 后续 phase，按需求排 |
| 压实/压缩 API | 未用 | 大 TIN 内存优化 |

### 11.1 等高线"主/次（计曲线 / 首曲线）"——库**不提供**，自行按高程判定

**结论：库里没有这个维度**（无参数、无标记、无特征码），但**不需要**它：每条等高线的
高程就在回调数据里，主/次是纯算术判定。

证据（2026-09-22 逐处核对）：

| 位置 | 事实 |
|---|---|
| `src/dtmSContour.c:3759` | `Creg` = "Contour Registration. All plotted Contours are a multiple of `Cint` from `Creg`" ⇒ 库只能表达"间距 + 基准（+ 显式高程表）" |
| `src/bcdtmLoadContours.cpp:2129` | 每条等高线回调固定 `DTMF_CONTOURS` + `userTag`；`userTag` 平时 0，**只有洼地等高线才置 1**（`:2106-2107` 走 `bcdtmLoad_checkForDepressionContourDtmObject`） |
| `src/bcdtmLoadContours.cpp:2075` | 等高线高程随点带出：`conPtsP->Z` = 该条等高线值 |
| `src/bcdtmLoadContours.cpp:1248-1261` | `loadValues=1` + `conValuesP/numConValues` 可显式指定高程表 ⇒ **只出计曲线**是能做到的（另一种做法） |
| `include/dtmdefs.h:226,245` | 特征码只有 `DTMF_CONTOUR_LINE 14`（输入）/`DTMF_CONTOURS 110`（生成），无主次之分 |
| `include/dtmdefs.h:771` | `DtmContourIndex { long p1,p2; }` 只是"线指针对"，没有级别字段 |
| `include/bcDTMClass.h:923,1705` | 高层 `browseContours(interval, reg, zMin, zMax, loadRange, …, contourValues[], …, maxSlopeOption, maxSlopeValue, highLowOption, highLowContourInterval, …)` —— **参数表里没有 major/minor/index interval** |
| `include/bcDTMClass.h:118`、`include/dtm2dfns.h:1294` | `majorInterval/minorInterval` 在库里**只属于边坡示坡线**（`slopeLinesBetweenTinObjects`、`PFBrowseSlopeIndicatorCallback(bool major,…)`），与等高线无关 |

⇒ SWDTM 的做法（**已落地**，见 `DEVELOPMENT.md` §4.6.1/§4.7）：**不改库调用**，用"高程
是否为计曲线间距的整数倍"判定 —— `级别 = z / majorInterval`（我们 `conReg` 固定传 0）。
注意：若以后把 `conReg` 暴露给用户，判定必须减掉它。
落地形态（**零属性**，用户口径"不需要添加额外属性"）：计曲线间距**内置**为
`5 × effectiveContourInterval()` + `FeatureDTM::isMajorContourLevel(z)` 判定
（**外加"数据最高一级也算计曲线"**，见 `topContourLevel()`）+ 显示层给计曲线叠一层
**按高程级单色**的加粗线（lineWidth 4.0，首曲线集合仍收全部折线）+ 注记"只标计曲线、
每个计曲线级至少一处、最高一级必标"。有效间距与主间距经 `info()` 暴露，不是属性。
详见 `DEVELOPMENT.md` §4.6.1 / §4.7。

**顺带捡回的信息**：回调的 `userTag = 1` = **洼地等高线**，我们目前直接丢弃
（`FeatureDTM.cpp` 的 `onLoadContourFeature(..., DTM_USER_TAG /*userTag*/, ...)`）；
以后要画示坡线/短齿（洼地内的小齿）就得靠它 ⇒ 建议接上并落成只读标记。

**同类可用但未用的等高线选项**（都在 `contoursFromDtmObject` 的尾巴上，我们现在传 0）：
`depressionOption`、`maxSlopeOption/maxSlopeValue`（剔除陡坎处挤成一团的线）、
以及高层包装才有的 `highLowOption/highLowContourInterval`（高低点局部小圈）。

#### 11.1.1 全树排查（2026-09-22，用户要求查 PowerCivilV8i源码 有没有现成方案）

扫描范围：`D:\SourceCode Research\SourceCode Research\PowerCivilV8i源码\Civil\bclib\sources`
（`unmanaged/` = 原生 C/C++ 1120 文件；`managed/` = 3985 个 C#；`mdl/` = 对话框资源）。

| 层 | 结论 |
|---|---|
| **库层** `unmanaged\dll\dtm` | 仍然**没有**主/次：等高线绘制入口只有 `bcdtmEdit_drawContoursForTriangleTinObject(Tin, DrawMode, P1,P2,P3, **Cint**)`（`Include/dtmefns.fdf:149`）；`MajorContour/MAJOR_CONTOUR/ContourStyle` 在本层 0 命中；`majorInterval/minorInterval` 仍只属于边坡示坡线 |
| **应用/显示层** `managed` | ★ 唯一相关：`Model\Geometry\Presentation\GeometricElements\ObjectHandler\DTMEntityHandler.cs:70-76` 声明了 `m_wantContours` / **`m_majorContourInterval = 10`** / **`m_majorContourColor = 7`** / **`m_majorContourWeight`** / **`m_majorContourStyle`**，并包成属性 `MajorContourInterval / MajorContourColor / MajorContourWeight / MajorContourStyle`（`:172-218`） |
| **同一层的完成度** | ⚠️ 全树（含 `*.resx`）**没有任何消费者**：没有绘制代码、没有设置对话框、没有资源串 ⇒ 在 V8i 这份快照里**只有参数壳、没有落地实现**（遗留 or 计划中） |
| **等高线标注** | `ContourLabel/ContourText/AnnotateContour` 全树 0 命中 ⇒ 标注属 CAD 层职责，库不管 |
| **其它可用开关**（服务层已暴露、我们未用） | `BrowsingCriteria`（`managed\DTM\DTM.h:2922-2950`）：`_interval` / `_baseElevation` / `_contourValues`（"use only contour values"）/ `_maxSlopeOption+_maxSlopeValue` / `_highLowOption + **DepressionContourInterval**`（洼地补充等高线） |

**⇒ 可借鉴的"解决方案"就是这个参数壳本身**：主/次是**显示层概念**，做法是给主曲线
一套**独立参数**（间隔 + 颜色 + 线宽 + 线型），由显示层挑出主曲线再画；库只负责出一整组
等高线。SWDTM 侧对应实现见 `DEVELOPMENT.md` §4.6 与本节 §11.1 的判定式
（`级别 = round((z - conReg) / majorInterval)`）。

### 10.5 `bcdtmBuild_triangles` 全流程（`2d/dtmtrg.c:258-...`）

1. 点数校验：`numPts < 3` → `"Less Than 3 Data Points"`（`:282`）
2. **剥离 drape void**：扫 `featureCodeP`，把 **特征码 15/16**（`DTMF_TIN_POINT`/`DTMF_TIN_LINE`）的点
   复制到独立 `DrapeVoid` DataObject，并从源 Data 中**物理删除**（`:286-328`，含 `resizeMemoryDataObject`）
3. `bcdtmObject_processDataObject(*Data)`（`:342`）
4. 建 TIN 对象并预分配内存：`iniMemPts = numPts + clamp(numPts/10,100,100000)`、
   `incMemPts = clamp(numPts/5,1000,100000)`（`:356-367`）；
   逐个复制 `ppTol/plTol/numDecDigits/xMin..zRange`（`:369-380`）
5. 特征统计：`fc = *dap % 100`；`if (fc>0 && fc<100) ++DtmFeature[fc]`（`:393-396`）→ 见 §10.9
6. 非随机散点计数：`if (*dap % 100 != DTMF_RANDOM_SPOT) ++numTmpFeatureCodes`（`:419`），
   并把非随机散点特征码/tag/guid 拷到临时数组（`:424-444`）
7. → `bcdtmTin_triangulateTinObject(Tin, DtmFeature, DrapeVoid, EdgeFlag, MaxSide)`（`dtmtin.c:25`）

### 10.6 EdgeFlag 语义（`2d/dtmtin.c:160-276`）★★ 属性面板必须提示

先是**无条件**精度去狭长：`if (EdgeFlag != 4) bcdtmTin_precisionRemoveEdgeSliversTinObject(Tin,0,Tin->ppTol)`（`:160-164`）

然后有**强制覆盖**（`:248-249`）：

```c
if (DtmFeature[4] ) EdgeFlag = 4 ;   /* 存在类型 4 的特征 */
if (DtmFeature[20]) EdgeFlag = 5 ;   /* 存在 DTMF_VOID(20) → 强制 5 */
```

最后 `switch (EdgeFlag)`（`:251-276`）：

| EdgeFlag | 动作 |
|---|---|
| `1` | Do Nothing（只做上面的精度去狭长） |
| `2` | `bcdtmTin_removeExternalSliverTrianglesTinObject(Tin)` 删外部狭长三角形 |
| `3` | `bcdtmTin_removeExternalMaxSideTrianglesTinObject(Tin, MaxSide)` 删最长边 > `MaxSide` 的外部三角形 |
| `4` | `bcdtmTin_clipTinToBoundaryPolygonTinObject(Tin)` 按边界多边形裁剪 |
| `5` | `bcdtmTin_clipTinToBoundaryLinesTinObject(Tin, MaxSide)` 按边界线裁剪 |

> ★对 SWDTM 的直接影响：
> - 我们的 `EdgeMethod = None / Sliver / Max Edge Length` 应映射为 `EdgeFlag = 1 / 2 / 3`；
>   **`MaxSide` 只在 EdgeFlag 3 和 5 里被用到**（EdgeFlag 1/2 传什么都无效）。
> - **只要数据里带了 `DTMF_VOID`(20)，EdgeFlag 一律被强制成 5**，用户选的 None/Sliver/MaxEdgeLength 全部失效；
>   此时 `MaxSide` 通过"边界线裁剪"继续起作用。
>   → 属性面板/文档需要说明"挖孔存在时边方法被覆盖为按边界线裁剪"。

### 10.7 挖孔后的收尾（`dtmtin.c:302-340`）

```
markInternalVoidPointsTinObject      /* 标记孔内点 :305-308 */
clipDtmFeaturesToVoidsTinObject      /* 特征裁到孔外 :313 */
compactCircularListTinObject         /* 压实 :319 */
compactFeatureTableTinObject         /* :321 */
compactFeatureListTinObject          /* :323 */
compactDataTableTinObject            /* :325 */
resizeMemoryTinObject                /* :330 */
resortTinStructureTinObject          /* :335 */
Tin->numSortedPts = Tin->numPts      /* 二分查找用 :339 */
```

> ★修正 §10.2 的推断：**库自己已经调用过全套压实**，所以"孔内原始散点残留"不能想当然。
> Spike 里统计到的"孔内 148 个顶点"极可能是**挖孔时沿孔边插入的环顶点**（按坐标判据未内缩所致）。
> → 待办：用"内缩判据 + 只统计被三角形引用的点"重测；若确无孤儿点，则 §10.2 的"压实"结论作废，
> 我们也不需要额外调压实 API。

### 10.8 clip 真实调用链与 INTERNAL 失败机理 ★★

```
bcdtmClip_tinToPointArrayPolygonTinObject(tin1,&tin2,pts,numPts,clipOption)      dtmclip1.c:88
 ├─ bcdtmObject_createTinObject(tin2PP)                                            :102
 ├─ bcdtmObject_copyTinObjectToTinObject(tin1P,*tin2PP)                            :103
 └─ bcdtmClip_tinToPolygonTinObject(*tin2PP,pts,numPts,clipOption)                 :104 → dtmclip1.c:329
     ├─ 保存并临时收紧容差：ppTol/plTol ≤ mppTol*10000                            :386-389
     ├─ bcdtmClean_validatePointArrayPolygon(&clipPts,&numClipPts,1,ppTol)         :399
     ├─ bcdtmList_extractHullTinObject(tin,&hullPts,&nHull)                         :404
     ├─ bcdtmPolygon_intersectPointArrayPolygons(hull,nHull,poly,nPoly,
     │        &intersectFlag,&polyP,ppTol,plTol)                                    :409
     ├─ if (intersectFlag != 1 && != 3) 归还退出（==0 报
     │        "Clip Polygon and Tin Hull Do Not Intersect"）:411
     ├─ 取**面积最大**的相交多边形 polyOffset                                        :426-433
     ├─ bcdtmInsert_internalLineStringIntoTinObject(tin,1,2,clipPts,numClipPts,
     │        &startPnt)          ← ★把裁剪多边形当线串插进已有 TIN              :445
     └─ bcdtmClip_tinToTptrPolygonTinObject(tin,startPnt,clipOption)                :465 → :494
         ├─ DTM_INTERNAL → bcdtmClip_internalToTptrPolygonTinObject(tin,startPnt,1) :552
         └─ DTM_EXTERNAL → bcdtmClip_externalToTptrPolygonTinObject(tin,startPnt)   :560
```

- **`internalToTptrPolygonTinObject(tin,startPnt,fillOption)` 的真实语义**（`dtmclip1.c:603-673`）：
  `fillOption=0` 不填充（merge 用）、`=1` 用 void 三角形填充被裁掉部分（普通裁剪，clip 走的是 1）。
  实现：`bcdtmMark_internalTptrPolygonPointsTinObject(...,mark=-98989898,...)` 给**多边形内部**的点打标
  （标记写进 `nodesP[].tPtr`，同时 `PRGN=1`），然后**删除所有连到这些点的线**并把
  `hPtr/tPtr/sPtr/cPtr/fPtr` 全部置空（`:657-673`）→ **结果是保留多边形外部**。
  ⇒ `DTM_INTERNAL` = 裁掉内部；`DTM_EXTERNAL` = 裁掉外部（保留内部）。
- **`Line Before Point Insert Error` 出处**：`bcdtmList_insertLineBeforePointTinObject`
  （`2d/bcdtmList.c:355`，另有老实现 `2d/dtmlist.c:320`），含义是"在 P1 的环形表里找不到 Bp，插不进去"。
  主要调用点：`dtmclip1.c:2974-2979`（线串插入 TIN 的循环）、`dtmtin.c:538`（Delaunay 合并主循环）、
  `dtmtrg.c:997`、`dtmlat.c:1481`、`dtmSite.c:1782` 等。
  ⇒ 裁剪多边形必须能被**当作新线串插进已有 TIN**，所以当多边形顶点落在已有边/点上、
  与凸包重合、自交或未通过 `validatePointArrayPolygon` 时必然失败。
  ⚠️ 但插入发生在 `INTERNAL/EXTERNAL` 分支**之前**，两种模式共用；而我们实测 EXTERNAL 成功、INTERNAL 失败，
  说明失败更可能发生在 INTERNAL 分支之后的特征裁剪（`bcdtmClip_dtmFeaturesInternalToTptrPolygonTinObject`）。
  → **待验证（重要）**：用"严格位于 TIN 内部、不与任何特征线重合的小多边形"再测一次 INTERNAL。
  若成功，则之前"S2b 失败 = 库不支持保留外部"的结论要改为"该模式其实可用，只是对多边形挑剔"。
- **死代码警告**：`dtmclip1.c:107-239` 那整段旧 clip 实现位于 `goto cleanup`(:105) 之后，**永不执行**；
  同理 `:177-181` 的 `"Invalid Clip Option"` 检查也是死代码。
  真正生效的 `clipOption` 校验只有 `:362` 与 `:506` 两处，且**只接受 1/2**，其它值报 `"Invalid Clip Option"`。

### 10.9 特征码 `% 100` 归一化（`dtmtrg.c:393-419`）★

- `fc = *dap % 100; if (fc > 0 && fc < 100) ++DtmFeature[fc];`
- `if (*dap % 100 != DTMF_RANDOM_SPOT(0))` 才当作"特征点"

⇒ 特征码**百位以上被忽略**：`DTMF_TRIANGLE=101`→1、`DTMF_LATTICE_POINT=107`→7、`DTMF_ISO_LINE=200`→**0（会被当随机散点丢弃特征身份）**。
  `DTMF_VOID=20`、`DTMF_HARD_BREAK=10`、`DTMF_SOFT_BREAK=11` 等 <100 的不受影响。
⇒ **我们往 DataObject 写特征码时只能用 <100 的值**，否则会被归并到意外类别。

### 10.10 DrapeVoid 与 Void 是两套机制（易混淆）★

| | 触发特征码 | 处理时机 | 处理方式 |
|---|---|---|---|
| **DrapeVoid** | `15/16`（`DTMF_TIN_POINT`/`DTMF_TIN_LINE`） | `bcdtmBuild_triangles` 一开始 | 从源 Data **物理剥离**到独立 DataObject，再由 `bcdtmTin_processDrapeVoidsTinObject` 处理（`dtmtin.c:297-301`） |
| **Void（挖孔）** | `20`（`DTMF_VOID`） | 三角化内部 | `DtmFeature[20]` → 强制 `EdgeFlag=5`（按边界线裁剪）+ `markInternalVoidPointsTinObject` |

⇒ 挖孔用 **20**，别误用 15/16。

### 10.11 drape 属性查询的分支与返回码（`2d/dtmdrape.c:390-460`）

函数头自带完整说明（`:393-398`）：

```
DrapeFlag <== 0 点在 TIN 外 | 1 点在 TIN 内 | 2 点在 void 内 | 3 点落在 TIN 线或点上
return    ==> 0 成功 | 1 错误
```

内部流程：

1. `bcdtmFind_triangleForPointTinObject(Tin,X,Y,Z,&Ptype,&P1,&P2,&P3)` 定位（`:420`）
2. `Ptype == 0`（凸包外）：若到最近凸包线的**法向距离 ≤ `Tin->ppTol`** 则按"内部"处理
   （`DrapeFlag=1` 并沿线插值，`:424-433`）；否则直接返回 0（`Z=0, DrapeFlag=0`）
3. `Ptype == 4`（三角形内部）：`bcdtmList_testForVoidTriangleTinObject` 判 void → `DrapeFlag=2`（`:448-452`）
4. `Ptype == 1`（落在 TIN 点上）：用 `bcdtmFlag_testVoidBitPCWD(&nodesP[P1].PCWD)` 判 void（`:442`）
5. `Ptype == 2/3`（落在线上/特征线上）：`bcdtmList_testForVoidLineTinObject` 判 void（`:443-447`）
6. 非 void 且 `Ptype` 在 1..3 → 回填 `TinPoints[0..1]`，`DrapeFlag=3`（`:456-460`）

注意：**`TinPoints[3]` 在入口被清零**（`:414-416`），且只有 Ptype 1..3 时才填 1~2 个点 ——
Python 侧不要假设它总有三点。坡度/坡向仅在 `Ptype==4`（三角形内部）分支有值，与既有文档一致。

---

## 12. 调研进度

| 待办 | 状态 | 已产出 |
|---|---|---|
| A `.fdf/.fxx` 机制 | ✅ 完成 | §8 |
| B 三角形如何存储/提取 | ✅ 完成 | §10.1（环形表遍历模式） |
| C 三角化与挖孔路径 | ✅ 完成 | §10.5–10.7、§10.9–10.10 |
| D clip / merge | ✅ 完成（`civilDTMext` 高层 merge 待细读） | §10.3、§10.8 |
| E drape / 等高线 / 体积 | 🔶 drape 已到实现级（§9.6、§10.11）；等高线、体积只到签名级 | §9.2、§9.7 |
| F C++ 包装层 `bcDTM*` | 🔶 只到类名与回调 typedef（`PFBrowseContourCallback` 等） | — |
| G `civilDTMext/*` 高层操作 | 🔶 只读了两组头文件（Clip/Merge） | §9.8 |

**下一步（按优先级）**：
1. ~~用小实验验证 §10.2 与 §10.8~~ → **已完成，见 §13**（结论：孔内点无害但残留；`DTM_INTERNAL` 不可用且会泄漏）
2. 读等高线（`bcdtmLoadContours.cpp` / `bcdtmLoad_buildContourIndexTinObject`）与体积（`bcdtmPrismoidal_*`）实现；
3. 扫一遍全部 `civilDTMext/*.h` 导出函数，产出"现成可用高层操作"总表；
4. 汇总成 SWDTM 的 Python API 提案（对齐本次 4 个默认值需求）。

---

## 12.1 断点恢复指引（暂停点）

**已完成**：§1–§11 全部（库结构、`.fdf` 能力索引、数据模型、三角化/挖孔、EdgeFlag、clip 调用链、
drape 分支、能力清单与映射）+ §13 两个小实验实测结论。

**恢复后第一件事（二选一，建议按序）**：

1. 继续调研（`todo #9`）：读等高线（`bcdtmLoad_buildContourIndexTinObject`）与体积（`bcdtmPrismoidal_*`）实现，
   并扫 `civilDTMext/*.h` 出"现成可用高层操作"总表；
2. 汇总 Python API 提案（`todo #7`），对齐 4 个默认值需求：不显示三角面 / 等高线 2500mm / 不渲染材质 /
   EdgeMethod=Max Edge Length + 100000mm。

**重跑小实验**（结论已在 §13，需要复现时）：

```
cmd /c "d:\Freecad\FreeCAD\src\Mod\SWDTM\tests\build_spike.bat"
cmd /c "cd /d d:\Freecad\FreeCAD\src\Mod\SWDTM\tests & spike_dtm_verify.exe"
```

注意事项：`build_spike.bat` 里的 `/utf-8` 必须保留（否则中文注释导致 C2001）；
多边形参数必须显式闭合（§13.1）；运行后会生成 `.obj/.exe` 等产物，用完删掉。

**已避开的雷（实现时必须遵守）**：
- 不要调用 `DTM_INTERNAL` 裁剪（失败 + 泄漏 TIN 对象，§13.3）；
- 所有 polygon 参数必须末点重复首点（§13.1）；
- 特征码只能用 <100 的值（§10.9）；
- 挖孔用 `DTMF_VOID`(20)，不要用 15/16（那是 DrapeVoid，§10.10）；
- 挖孔时 EdgeFlag 会被库强制为 5，用户选的 None/Sliver/MaxEdgeLength 失效（§10.6）。

---

## 12.2 「有没有解法」梳理（对 §13 三条结论的定性）

### (1) polygon 必须显式闭合 —— 不是问题，是调用约定
属于"API 契约"，我们只要在封装层统一闭合即可，Python 侧用户永远感知不到。
已解决：`FeatureDTM.cpp:1162` 已在做；今后新增接口照做。
两个便利点：`bcdtmList_extractHullTinObject` 返回的凸包**已闭合**，可直接复用；
若不确定，按 `p[n-1] != p[0]` 判断后补一个末点即可。

### (2) 孔内残留点 —— 不需要解决
它们不参与任何有效三角形，既不产生几何错误也不影响面积/体积/渲染（渲染走三角形索引，
`bcdtmLoadNgp_tinTrianglesFromTinObject` 会过滤 void 三角形）。
唯一的"代价"是顶点表偏大（本例 3600 → 3736，+3.8%）。
不要在代码里假设"顶点表 = 有效顶点集"即可；真需要干净顶点表时，用三角形索引去重得到。

### (3) `DTM_INTERNAL`（TIN 对象层）—— 有替代方案，且还有 2 条没试过的出口

**A. 不需要它也能实现"挖掉一块"**（已实测可用）：
- 数据层挖孔 `DTMF_VOID`（§13.2 验证有效，且这是我们 Phase 1 已实现的路径）；
- 或用 `DTM_EXTERNAL` 先裁出"要挖掉的部分"再做差集运算。

**B. 换成 BC_DTM_OBJ（DTM 对象）层的同名功能 —— ✅ 已实测可用，见 §13.5**：
这一层是**另一份独立实现**，`civilDTMext` 与 `DTMTest.cpp` 走的都是它，很可能"修 bug 只修了一边"：

| DTM 对象层（可用，在本库内） | 对应的 TIN 对象层（已实测失败/受限） |
|---|---|
| `bcdtmClip_toPolygonDtmObject(dtmP,ptsP,numPts,clipOption)`（原地裁剪） | `bcdtmClip_tinToPolygonTinObject` |
| **`bcdtmClip_cloneAndClipToPolygonDtmObject(dtmP,&cloneDtmPP,ptsP,numPts,clipOption)`**（克隆+裁剪） | `bcdtmClip_tinToPointArrayPolygonTinObject`（§13.3 失败那个） |
| `bcdtmClip_usingOffsetsDtmObject(dtmP,&clipDtmPP,ptsP,n,clipOption,isH,hor,isV,vert)` | `bcdtmClip_usingOffsetsTinObject` |
| `bcdtmClip_toPolygonDtmFile(...)` | `bcdtmClip_fromPolygonTinFile` |

- 失败点在 TIN 对象层：`bcdtmClip_scanFeatureListAndDetectAndFixConcaveSpansTinObject`（`dtmclip1.c:2880`）；
  DTM 对象层**另有同名实现** `bcdtmClip_scanFeatureListAndDetectAndFixConcaveSpansDtmObject`（`bcdtmClip.c:3208`）
  → 两套代码并行，必须单独验证。
- 层间互转是现成的：`bcdtmGeopak_copyTinObjectToDtmObject(tinP,dtmP)` /
  `bcdtmGeopak_copyDtmObjectToTinObject(dtmP,&tinPP)`（`dtm2dfns.h:3688-3689`）
  ⇒ 实验只需三步：TIN → DTM 对象 → `clip(...,DTM_INTERNAL)` → 转回 TIN。

**C. 泄漏兜底（无论用哪条路都该加）**：
- `bcdtmObject_deleteAllTinObjects()`（`dtmobj.c:1967`）
- `bcdtmObject_destroyAllDtmObjects()`、`bcdtmObject_reportActiveDtmObjects(option,&numActive,&mem)`（`dtm2dfns.h:2868-2869`）
  ⇒ 可在关键操作前后做对象数对账，异常时清理，避免 4096 槽位被耗尽。

⚠️ **`civilDTMext/*`（`bcdtmExtMerge_*`、`bcdtmExtClip_*`）不在我们这份库里**
（`search_file bcdtmExt*` → 0 结果；`dtm_swdtm/CMakeLists.txt` 只编译 `src/*.c|*.cpp` = 2D 核心层）。
所以"用 `bcdtmExtMerge_internallyClipDtmObject`"这条路要额外把 C++ 层编译进来（依赖 bclib 类，非独立可编译），
**成本高于直接验证上面 B**。

### 待做（约 10 分钟的实验，可直接加进 `spike_dtm_verify.c`）
1. B3：DTM 对象层 `cloneAndClip(..., DTM_INTERNAL)` + 小正方形 → 看 rc / 三角形内外分布 / 对象数；
2. B4：同上 `DTM_EXTERNAL` 作对照；
3. B5：`bcdtmClip_toPolygonDtmObject` 原地裁剪；
4. 全程用 `bcdtmObject_reportActiveDtmObjects` + `getNumberOfTinObjects` 监控泄漏。

---

## 13. 小实验实测结果（`tests/spike_dtm_verify.c`）

程序：`tests/spike_dtm_verify.c` + `tests/build_spike.bat`
（`cl /MD /utf-8` 直接链接 `dtm_swdtm/lib/swdtm.lib`；`/utf-8` 必须加，否则源文件 UTF-8
中文会被按 GBK 解析导致 C2001「常量中有换行符」）。
数据：60×60 抖动网格（间距 100、抖动 ±0.7）= 3600 点；孔 1000×1000（中心 2950,2950）与 700×700（中心 900,900）。

### 13.1 ★最大的坑：多边形必须「显式闭合」（末点重复首点）

`bcdtmClip_pointInPointArrayPolygon` 实现（`dtmclip.c:1044-1089`）**只遍历 `(p[i-1], p[i])` 这些边，
i 从 1 到 N-1，不补收尾边 `p[N-1]→p[0]`**：

```c
for (p3dP = PolyPts + 1 ; p3dP < PolyPts + NumPolyPts ; ++p3dP)
    Int = bcdtmMath_intersectCordLines(p3dP->X,p3dP->Y,(p3dP-1)->X,(p3dP-1)->Y,Xp,Yp,xOut,yOut,&Xc,&Yc) ;
```

后果（三处实测）：

| 传未闭合多边形 | 现象 |
|---|---|
| `storeDtmFeatureInDataObject(DTMF_VOID,…)` | 库打印 **`Void 1 Does Not Close`**，挖孔**完全无效**（void 三角形 = 0，孔内三角形照建） |
| `bcdtmClip_tinToPointArrayPolygonTinObject(…, DTM_EXTERNAL)` | **结果错误**：未闭合只保留 **173** 个三角形，闭合后是 **281** 个（少 38%） |
| `bcdtmClip_pointInPointArrayPolygon` 自测 | 孔外点被判为「孔内」（射线穿过被漏掉的收尾边） |

⇒ **所有传给库的 polygon 参数都必须"末点重复首点"闭合**。
生产代码 `FeatureDTM.cpp:1162` 的孔多边形已闭合 ✓；今后新增 clip/merge/insert 接口务必同样处理。
另一个好消息：`bcdtmList_extractHullTinObject` 返回的凸包**已闭合**（实测 `hull[0]==hull[n-1]`），可直接复用。

### 13.2 实验 A：孔内顶点去向（修正 §10.2 的推断）

建网结果（EdgeFlag=3、MaxSide=100000，与生产默认一致）：

```
TIN numPts        3600 → 3736      （+136 = 挖孔时沿孔边/三角形交点插入的环顶点）
tin->numTriangles      7446        （★ 含 void 三角形）
环表遍历：有效三角形 7016  +  void 三角形 430  =  7446   ← 与库计数完全吻合
```

孔内顶点（判据：`pointInPolygon` 为真 **且** 到孔边距离 > 10，排除环顶点）：

| 孔 | 严格内部顶点 | 被有效三角形引用 | 完全脱离拓扑(`cPtr==nullPtr`) |
|---|---|---|---|
| 孔#1 1000×1000 | **100**（恰为 10×10，与几何吻合） | **0** | **0** |
| 孔#2 700×700 | **49**（恰为 7×7） | **0** | **0** |

样本点（`(2499.756,3000.261)`、`(2500.008,3099.727)` 等）显示 `cPtr` 有效、`hPtr/tPtr = nullPnt`。

**结论（修正 §10.2 / §10.7 的推断）**：
- 孔内原始散点**没有被删除**，**仍挂在环形表上**（`cPtr` 有效），但**只参与 void 三角形**，不参与任何有效三角形；
- 所以它们**不是脏数据、不会造成几何错误**，但会白占顶点表/内存；
- 我们**不需要为它们做额外清理**；但**不能把 TIN 顶点表当作"有效顶点集"**（例如不要用顶点表算范围/包围盒）；
- 库在三角化末尾确实做了全套压实（§10.7），压实**不负责**删除 void 点，这是设计行为而非缺陷。

### 13.3 实验 B：clip 的 `DTM_INTERNAL`（修正 §10.3 / §10.8）

`tin->numTriangles=7174`、有效三角形 7174（纯网格，无特征）；`numPts=3600`。

| 用例 | 裁剪多边形 | 模式 | rc | 结果 |
|---|---|---|---|---|
| B1 | 内部小正方形 2050..3050（闭合 5 点） | `DTM_INTERNAL`(1) | **1** | `out=NULL`；库打印 **`Line Before Point Insert Error`**；**TIN 池 inUse 1→2（泄漏一个对象！）** |
| B1 | 同上 | `DTM_EXTERNAL`(2) | 0 | 保留 **281** 个三角形，质心**全部在内部**（在外 0）✓ |
| B2 | TIN 凸包本身（25 点，已闭合） | `DTM_INTERNAL` | 0 | **完全没变化**：`numPts/三角形` 与源一致 → **no-op** |
| B2 | 凸包 | `DTM_EXTERNAL` | 0 | 同上 no-op |

失败链路（源码定位，闭环）：

```
bcdtmClip_internalToTptrPolygonTinObject            dtmclip1.c:642
 └─ bcdtmClip_dtmFeaturesInternalToTptrPolygonTinObject    :1073
     ├─ bcdtmList_nullOutTptrListTinObject                  :1099
     └─ bcdtmClip_scanFeatureListAndDetectAndFixConcaveSpansTinObject  :1104（定义 :2880）
         └─ bcdtmList_insertLineBeforePointTinObject        → "Line Before Point Insert Error"（bcdtmList.c:355）
```

关键判读：
- **EXTERNAL 分支同样会调用 `scanFeatureListAndDetectAndFixConcaveSpansTinObject`（:2754）却成功**
  ⇒ 触发条件是 **INTERNAL 分支特有的标记集/凹陷修正路径**，而**不是"多边形不合法"**
  （多边形闭合、严格在内部、不与顶点重合，仍然失败）。
- B2 两种模式都 no-op ⇒ 印证 §10.8 的 `intersectFlag ∈ {1,3}` 判定门：用凸包当裁剪多边形时不进裁剪逻辑。
- 泄漏是**可重复**的（本次与前次 Spike 都观察到池计数 +1）。

**结论**：
1. **`DTM_INTERNAL` 在本构建里不可用**：既失败又会泄漏 TIN 对象（4096 个槽位会被耗尽）→ **生产代码必须避免调用**；
2. "保留外部"只能改用：**挖孔 `DTMF_VOID`**（数据层）或 **EXTERNAL 取反**（先裁出"要挖掉的部分"）；
3. 不要依赖"用凸包裁剪"来规范化 TIN——它是 no-op；需要规范化边界请用 `bcdtmTin_clipTinToBoundaryLinesTinObject` / `processVoids` 一路。

### 13.4 附带确认（与生产代码直接相关，均为好消息）

1. `bcdtmLoadNgp_tinTrianglesFromTinObject`（`dtmload.c:10542-10721`）：
   - **会过滤 void 三角形**：先扫 `fTableP` 判断是否存在 `DTMF_VOID/HOLE/ISLAND`（`:10611-10621`），
     再对每个候选三角形调 `bcdtmList_testForVoidTriangleTinObject` 跳过 void（`:10642-10647`）
     → 我们渲染的孔洞不会被画成面 ✓
   - **返回的点索引是 1-based**（`:10683-10688` 写的是 `pnt1 + 1`），`numTrianglesP` 是**索引个数**（3×三角形数）
     → `FeatureDTM.cpp:952` 已做 `-1` 转换 ✓
   - `tinPtsPP` 直接指向 `tin->pointsP`（`:10588`）→ **库内数组，调用方不要 free** ✓
   - 若 Tin 有 void 特征，`numTriangles`（库计数）≠ 返回的三角形数，两者不能互换使用。
2. 三角形遍历判据 `pnt2 > pnt1 && pnt3 > pnt1 && (nodesP+pnt1)->hPtr != pnt2`（`dtmload.c:10637`）
   与笔记 §10.1 写的 `(nodesP+p3)->hPtr != p1` 版本**实测等价**（7016+430 = 7446 = `numTriangles`）✓

### 13.5 ★实验 C：对象层（`BC_DTM_OBJ` / L2）—— 问题彻底解决

**结论：同一需求在 L2 完全正常，L1 的失败是那一层实现的缺陷。**

| 用例 | 调用 | rc | 结果 |
|---|---|---|---|
| C1.5/1.6 | L2 挖孔：`storeDtmFeatureInDtmObject(DTMF_VOID)` + `createTinDtmObject` | 0 | 3600→**3680** 点；孔心 drapeFlag=**2(void内)**、孔外=1 ✓ |
| **C2** | `bcdtmClip_cloneAndClipToPolygonDtmObject(dtm,&clone,small,5,DTM_INTERNAL)` | **0** | **3583** 点；方块内 flag=**2(void内)**、方块外 flag=**1(TIN内)**；**源对象未被改动** |
| C3 | 同函数，`DTM_EXTERNAL` | 0 | **183** 点；方块内 flag=1、方块外 flag=0 ✓（保留内部） |
| C4 | `bcdtmClip_toPolygonDtmObject(dtm,small,5,DTM_INTERNAL)`（原地裁剪） | 0 | 与 C2 相同，但源对象本身被改 |
| C5 | `bcdtmClip_toPolygonDtmObjects(a,b,small,5,&o1,&o2)` | 0 | o1=183 点（保留内部）、o2=83 点（对已被裁过的对象再裁） |

对象计数（`bcdtmObject_reportActiveDtmObjects(0,&n,&mem)`）全程：开始 **0** → 三个对象 **3** → 加 clone **4** → 全部销毁 **0**，**无泄漏**。
对照 §13.3：同一几何、同一 `DTM_INTERNAL`，L1 `rc=1` 且泄漏 1 个 TIN 对象；**L2 `rc=0` 且不泄漏**。

两个额外收获：
1. **L2 的 `DTM_INTERNAL` 语义 = 在现有 TIN 上"按多边形挖一个 void 补丁"**（`fillOption=1`，被挖区域是 void 三角形），
   所以 `drape` 在被挖区域返回 `flag=2` 而不是"点不存在" —— 对渲染与后续查询都更友好。
   ⇒ **新能力：不重建 TIN 就能后置挖孔/裁剪**（施工期加基坑、按红线裁剪等场景直接可用）。
2. **clone 版本不改源对象**（C2 实测），所以"多个方案并行裁剪"很自然，不必反复重建 TIN。

### 13.6 三层接口可用性（符号表实测，见 `tests/dump_symbols.bat`）

| 层 | 代表函数 | 我们的库 | 我们的代码现状 |
|---|---|---|---|
| **L1** `*TinObject` / `*DataObject` | `bcdtmBuild_triangles`、`bcdtmLoadNgp_tinTrianglesFromTinObject`、`bcdtmClip_tinToPointArrayPolygonTinObject` | ✅ 有 | **`FeatureDTM.cpp` 生产路径走这层** |
| **L2** `*DtmObject`（`BC_DTM_OBJ`） | `bcdtmObject_createDtmObject` / `createTinDtmObject`、`bcdtmClip_*DtmObject`、`bcdtmLoad_tinTrianglesFromDtmObject`、`bcdtmLoad_contoursFromDtmObject`、`bcdtmDrape_pointDtmObject`、`bcdtmLoad_buildContourIndexDtmObject` | ✅ 有（已逐个核对符号） | `DTMTest.cpp` 走这层 |
| **L3** 真 C++ 类 `Bentley::DTM::BcDTM` / `IBcDTM`（`CPPWrappers/`） | `bcDTMClass.cpp`、`bcDTM.cpp` | ❌ **不在库里**（只有 `BcDtmFileStream` 一个流类符号） | 未使用 |

⇒ 平时说的"C++ 接口"实际指 **L2（`BC_DTM_OBJ` 对象层）**；L3 那套类封装没编进 `swdtm.lib`
（若要用，需把 `CPPWrappers/` 纳入编译，且依赖 bclib，成本高）。

### 13.8 命名代际：L1 是不是"老式 C 接口"？

**不是"另一种语言的接口"，而是"上一代对象模型"。** 三条证据：

1. **公共 API 全是 `bcdtm*` 前缀**：`include/dtm2dfns.h` 里 `dtmClip_*` / `dtmBuild_*` / `dtmTin_*` / `dtmInsert_*` / `dtmMerge_*`
   这类**老前缀函数数量 = 0**（实测 count=0）。老文件里定义的公共函数也已经是 `bcdtm*` 名字，
   例如 `dtmlist.c:266` 定义的就是 `bcdtmList_insertLineBeforePointTinObject`。
   ⇒ 光看函数名分不出代际。

2. **真正的代际分界是"对象模型"，实现落在不同文件名**：

| | 上一代（L1） | 新一代（L2） |
|---|---|---|
| 对象 | `DTM_DAT_OBJ` / `DTM_TIN_OBJ`（裸结构体 + 全局池） | `BC_DTM_OBJ`（DTM 对象） |
| 代表实现文件 | **`dtm*.c`**（`dtmtrg.c`、`dtmclip.c`、`dtmclip1.c`、`dtmtin.c`…） | **`bcdtm*.c/.cpp`**（`bcdtmClip.c`、`bcdtmTin.cpp`、`bcdtmTrg.cpp`…） |
| 实测例子 | `dtmclip1.c:88` 定义 `bcdtmClip_tinToPointArrayPolygonTinObject` | `bcdtmClip.c:89 / :366` 定义 `bcdtmClip_toPolygonDtmObject` / `cloneAndClipToPolygonDtmObject` |

   ⇒ `FeatureDTM.cpp` 用的 `bcdtmBuild_triangles`（`dtmtrg.c:258`）、`bcdtmLoadNgp_*` 等属于**上一代**；
   `DTMTest.cpp` 的 `bcdtmObject_createTinDtmObject` / `bcdtmDrape_pointDtmObject` 属于**新一代**。

3. **语言层面两者都是 C ABI**（符号无修饰）；但 L2 里有部分辅助函数是 **C++ 编译**的
   （符号表里可见 C++ 修饰名，如 `?bcdtmClean_validateDtmFeaturesDtmObject@@YAHPEAUBC_DTM_OBJ@@JNNHPEAJ@Z`），
   所以 L2 的文件族里混了 `.cpp`。真正的 C++ **类**接口（`Bentley::DTM::BcDTM` / `IBcDTM`）不在我们库里（§13.6）。

> 一句话：**L1 = 上一代对象模型（老 `dtm*.c` 实现，仍是 C 风格自由函数）；L2 = 新一代对象模型
> （`bcdtm*.c/.cpp`）。语言上都是 C ABI，差别在对象模型与代码代际。**

### 13.9 ★权威语义：VOID→INTERNAL，ISLAND→EXTERNAL（库自己的用法）

`bcdtmClip.c:5322-5329`（库内部"把特征应用到曲面上"的逻辑）直接给出了约定：

```c
if (dtmFeatureP->dtmFeatureType == DTMF_VOID)
    bcdtmClip_toPolygonDtmObject(dtmP, featurePtsP, numFeaturePts, DTM_INTERNAL) ;
else if (dtmFeatureP->dtmFeatureType == DTMF_ISLAND)
    bcdtmClip_toPolygonDtmObject(dtmP, featurePtsP, numFeaturePts, DTM_EXTERNAL) ;
```

| 需求 | 库的标准做法（L2） |
|---|---|
| **按多边形挖掉一块**（基坑/湖面） | `DTMF_VOID` 特征，或 `bcdtmClip_toPolygonDtmObject(dtm, poly, n, DTM_INTERNAL)` |
| **只保留多边形范围**（红线/施工区） | `DTMF_ISLAND` 特征，或 `...DTM_EXTERNAL` |
| **在区域内做计算**（体积/差值/格网） | 库里惯例：`cloneAndClipToPolygonDtmObject(dtm,&clone,poly,n,2)` 先裁出区域再算 —— `bcdtmDelta.c:324/442/572`、`bcdtmLatticeVolume.c:263/615` 全是这个模式 |

⇒ 我们（SWDTM）后续 API 直接照这个映射设计即可，不需要自己发明语义。

### 13.7 三条问题的最终结论

| 问题 | 结论 |
|---|---|
| polygon 必须闭合 | 调用约定，封装层统一处理即可（**已解决**） |
| 孔内残留点 | 无害，无需处理；唯一注意：**别把 TIN 顶点表当"有效顶点集"** |
| `DTM_INTERNAL` | **改用 L2**：`bcdtmClip_cloneAndClipToPolygonDtmObject` / `bcdtmClip_toPolygonDtmObject`（实测 rc=0、无泄漏、clone 不改源）；**L1 那个入口永久弃用** |

### 13.10 SWDTM 迁移到 L2 + 迁移用到的 API 冒烟验证（`tests/spike_dtm_verify.c` 实验 D）

迁移后实际用到的 L2 调用逐个实测（网格 3600 点 + 1 条硬断线 + 1 个 1000×1000 孔）：

| 用例 | 结果 |
|---|---|
| D1 `storeDtmFeatureInDtmObject`(RANDOM_SPOT/HARD_BREAK/VOID) + `createTinDtmObject(3, 100000)` | rc=0，3693 点 |
| D2 `bcdtmLoad_tinTrianglesFromDtmObject` | rc=0，21231 个索引（7077 三角形）；索引范围 1..点数 ⇒ **1-based**（与 L1 相同） |
| D3 **孔边界提取（多边形对象路线）** | rc=0，**1 个环 / 84 顶点 / 面积 1,000,000**（正好 1000×1000，几何精确） |
| D4 `bcdtmLoad_contoursFromDtmObject` | rc=0，**77 条等高线 / 7821 顶点** |
| D5 `bcdtmDrape_pointDtmObject` 查孔心 | drapeFlag=**2（void 内）** ✓ |
| D6 只有硬断线、没有散点 | `createTinDtmObject` rc=0（3 点）⇒ 等高线生成地形这条路可行 |
| D7 `bcdtmUtility_getStatisticsDtmObject` | state=3(TIN)、点=3693、三角=7360、特征=10、断线=9、void=1 |

**★ 迁移中发现的两个坑（必须记住）**

1. **`bcdtmList_copyAllDtmFeatureTypePointsToPointArraysDtmObject` 有 bug，会崩**：
   `bcdtmList.c:2950-2956` 只 `malloc` 了"指针数组"，**没有分配元素结构体**就直接写
   `(*(*featuresPPP+n))->pointsP = ...`；随后 `bcdtmMem_freePointerArrayToPointArrayMemory`
   会对这些野指针 `free()` → 实测在释放处崩溃（输出停在 `D3.1`）。
   ⇒ **提取特征改用"多边形对象"路线**（库内标准做法，`dtmprism.c` / `dtmSlope.c` 都用它）：
   `bcdtmPolygon_createPolygonObject` →
   `bcdtmUtility_copyTinDtmFeatureTypeToPolygonObjectDtmObject(dtm, poly, DTMF_VOID, DTM_NULL_USER_TAG)` →
   逐环 `bcdtmPolygon_copyPolygonObjectPolygonToPointArrayPolygon(poly, i, &pts, &n)`（**输出数组用 `free()` 释放**）→
   `bcdtmPolygon_deletePolygonObject(&poly)`。
2. **`bcdtmLoad_contoursFromDtmObject` 的 `loadRange` 必须给 1** 并配合 `conMin/conMax`；
   给 0 会走"指定高程列表（`loadValues`/`conValuesP`）"分支，传空列表 → **一条等高线都不出**（D4 首次实测 0 条）。

**迁移清单（已落到 `FeatureDTM.cpp` / `FeatureDTM.h`）**

| 用途 | 迁移后（对象层） |
|---|---|
| 建对象/存数据 | `bcdtmObject_createDtmObject` + `bcdtmObject_storeDtmFeatureInDtmObject`（散点/硬断线/孔**整批**存入，不再需要逐点 feature code） |
| 三角化 | `bcdtmObject_createTinDtmObject(dtm, edgeOption, maxSide)` |
| 顶点 | `bcdtmObject_getPointByIndexDtmObject` 逐点遍历 |
| 三角形 | `bcdtmLoad_tinTrianglesFromDtmObject` |
| 孔边界 | `bcdtmUtility_copyTinDtmFeatureTypeToPolygonObjectDtmObject` + `bcdtmPolygon_*` |
| 等高线 | `bcdtmLoad_contoursFromDtmObject` |
| 查询 | `bcdtmDrape_pointDtmObject` / `bcdtmDrape_pointReturnAttributesDtmObject` |
| 释放 | `bcdtmObject_destroyDtmObject` |

副产物：对象层把散点/TIN/特征全装在一个 `BC_DTM_OBJ` 里，**少了一个 `DTM_DAT_OBJ` 的生命周期管理**
（原 L1 流程要建 DataObject、把点/特征灌进去、建完 TIN 再删 DataObject）。
方法名 `loadFromTinObject()` → `loadFromDtmObject()`；接口层约定已写入 `doc/DEVELOPMENT.md` §2.2。

### 13.11 L2 迁移在 FreeCAD 内的实测结果（已编译通过并跑完自检）

**大模型（DWG 文字层 + 等高线层生成）**：

```
输入 16255 个高程文字 + 10853 条等高线折线（131 万顶点）
→ store points 1 ms / store breaklines 19 ms
→ createTinDtmObject 2938 ms（1,328,747 点 → 2,656,706 三角形）
→ loadFromDtmObject  506 ms
→ extractContours   1849 ms（3559 条 / 292000 点）
→ 总计 5508 ms
```
⇒ 对象层在百万点量级**性能无回退**（后续注意：顶点表含孔内残留点，属已知设计行为）。

**功能自检**：4 项默认值（不显示三角面 / 显示边界边线 / 显示等高线 / 间距 2500mm /
Max Edge Length / MaxEdgeLength 100000 / 不渲染材质）**全部 PASS**；
`drape`/`queryPoint` 在顶点处高程精确匹配（3970.468110 对 3970.468110）、TIN 外返回 `flag=0`；
等高线间距 2500→500 时 44 条→229 条（可逆）。

**挖孔（L2 `DTMF_VOID`）**：无孔 167 点/315 三角形 → 带孔 189 点/323 三角形，
`void boundaries: 1 lines / 23 points`，且"内缩孔内被三角形引用的顶点 = 0"（与 §13.2 的实验 A 一致）；
两个孔时 `2 lines / 32 points`。清除孔洞后三角形数精确恢复（315 == 315）。

**唯一一处失败是测试断言口径写错，不是功能问题**：
`info()["Holes"]` 按 `Holes` 属性大小返回的是**孔洞条数**（1），而测试按"Holes 属性记录 4 个孔顶点"去断言 4。
已在 `FeatureDTMPyImp.cpp` 的 `info()` 中补 `HolePoints`（孔洞顶点总数，与 `BreaklinePoints` 同口径），
并把测试断言改为 `info["Holes"] == 1 and info["HolePoints"] == 4`。

---

## 14. Python API 扩充（对象层能力落地）

| 新增方法 | 落地调用（L2） | 语义 |
|---|---|---|
| `clipToPolygon(polygon, keepInside=True)` | `bcdtmClip_cloneAndClipToPolygonDtmObject(dtm, &clone, poly, n, clipOption)` | `keepInside=True`→`DTM_EXTERNAL`（保留内部）；`False`→`DTM_INTERNAL`（保留外部，内部成 void）。裁剪在**副本**上做，源不变；成功后副本替换缓存并重提全部属性 |
| `cutHole(polygon)` | 同上 + `DTM_INTERNAL` | 在**已有 TIN** 上按多边形挖孔，**不需要重建三角网**（施工期加基坑/按红线裁剪） |
| `volumeToPlane(elevation)` | `bcdtmTinVolume_surfaceToElevationDtmObject(dtm, nullptr, 0, nullptr, 0, elev, nullptr, nullptr, &cut, &fill, &balance, &area)` | 到设计高程的挖填方（棱柱法，全曲面），返回 `Cut/Fill/Balance/Area` |

配套改动：
- 折线统一经 `toP3DClosed()` **显式闭合**再交给库（§13.1 的坑）；
- `info()` 补 `HolePoints`（孔洞顶点总数），`Holes` 保持"孔洞条数"口径；
- `tests/test_dtm_api.py` 新增 `test_clip_and_volume()`；`tests/example_dtm_create.py` 增加三者用法演示。

### 14.1 关键验证：裁剪产生的 void 会被登记为特征（实验 D8）

这是决定"`cutHole()` 之后孔轮廓能不能画出来"的问题，实测（在原对象已有一个孔的基础上再裁一块）：

```
D8.1 cloneAndClip(INTERNAL): rc=0
D8.2 挖孔中心 drapeFlag=2（期望 2）；void 特征=2   ← 原来 1 个 + 本次裁剪新增 1 个
D8.3 从裁剪结果提取 VOID 环数=2                    ← 原孔 + 新挖的孔都能取到
```

⇒ **裁剪/挖孔产生的 void 会作为 `DTMF_VOID` 特征登记**，所以现有的
`extractVoids()`（多边形对象路线，§13.10）能直接提取到新的孔环，
渲染层（`VoidPoints/VoidLines`）无需任何改动；`drape()` 在该区域返回 `flag=2`。

### 14.2 `volumeToPlane` 的符号约定（FreeCAD 内实测确认，三种设计面互相印证）

| 设计面 | 实测 | 物理判读 |
|---|---|---|
| 取曲面中心高程 24245.634（≈山丘顶部） | `cut=2.858e10` `fill=1.1699e14` `balance=-1.16966e14` `area=9.138e9` | 绝大部分区域低于设计面 → `fill ≫ cut` ✓；`cut` 仅 2.86e7 m³（平均 3 mm 厚，属抖动微凸） |
| 低于最低点 −1000（`z_min-1000 = -29748.9`） | `cut=1.6385e15` `fill=0` | 曲面**全部高于**设计面 → **全为挖方** ✓；`1.6385e15 / 4.9577e10 = 33,049 mm ≈ 33 m`，即平均高出设计面的深度 ✓ |
| 高于最高点 +1000（测试中） | 期望 `fill > 0 且 cut ≈ 0` | 曲面全部低于设计面 → 全为填方 |

⇒ 口径确定为：**`Cut` = 高于设计面的体积（要挖掉的方量）、`Fill` = 低于设计面的体积（要填的）、
`Balance = Cut - Fill`、`Area` = XY 投影面积**；单位是 FreeCAD 内部长度单位的立方/平方（mm³ / mm²）。
已同步写入 `FeatureDTM.h` 注释、`FeatureDTM.pyi` 文档与测试断言（两个极性各有一条断言：
最低点以下要求 `Fill≈0`、最高点以上要求 `Cut≈0`）。

> 踩坑记录：第一版测试把"设计面低于曲面"写成要求 `Cut≈0`（凭直觉反了）。按物理含义
> ——"平面在地形下方 ⇒ 地形全在平面之上 ⇒ 全部要挖掉"——就能立刻自查出来。

### 14.4 两曲面挖填方与折线贴合（实验 E，均已落地为 Python API）

**两曲面挖填方** `bcdtmTinVolume_surfaceToSurfaceDtmObjects(fromDtmP, toDtmP, rangeTable, numRanges, polygonPts, numPolygonPts, loadFunc, userP, &cut, &fill, &balance, &area)`：

```
E1.2 地面 vs 设计面(高 10m): rc=0 cut=0            fill=3.4823e+11  balance=-3.4823e+11
E1.3 地面 vs 设计面(低 10m): rc=0 cut=3.4823e+11   fill=0           balance=+3.4823e+11
```

- 极性同样是 `Cut` = 本方高于对方（挖）、`Fill` = 本方低于对方（填）✓
- **数值自验**：`3.4823e11 / 3.4823e07 = 10,000 mm = 正好 10 m`（面积 × 平移量）✓
- 对象计数回到 0（无泄漏）✓

**折线贴合（断面）** `bcdtmDrape_stringDtmObject(dtmP, stringPtsP, numStringPts, dtmFeatureOption, &drapePtsPP, &numDrapePtsP)`
（定义在 `bcdtmDrape.c:224`）：

- 要求 `*drapePtsPP` 进来时必须为 NULL；返回内存用 `bcdtmDrape_freeDrapePointMemory(&dps, &num)` 释放（实测释放后指针归 NULL）
- `dtmFeatureOption` = 是否同时返回每点的 DTM 特征（我们用 0，不要）
- 输出 `DTM_DRAPE_POINT { drapeLine, drapeType, numDrapeFeatures, drapeX, drapeY, drapeZ, drapeFeaturesP }`
- `drapeType`：0=在 TIN 外、1=三角形内、2=在断线上、3=在断三角形边上、4=在 void 内、
  5=在三角形顶点上、6=在三角形边上
- 实测：3 点折线 → **166 个采样点**，首末点 `type=1` ✓

⇒ 已落地为：`volumeToSurface(other)`（对方须是另一个已建网的 `FeatureDTM`）、
`drapeLine(points)` → `[(x, y, z, drapeType)]`、`stats()`（库侧统计，用于核对特征登记）。

### 14.5 全绿回归（`tests/test_dtm_api.py` + `tests/example_dtm_create.py`）

`test_dtm_api.py`：**全部检查通过**（含新增的 `test_clip_and_volume` 与
`test_volume_surface_and_section`）。关键实测：

| 用例 | 实测 | 判读 |
|---|---|---|
| `volumeToPlane(z_max+1000)` | `cut=0`、`fill=8.7744e14` | 设计面高于曲面 ⇒ 只有填方 ✓ |
| `volumeToPlane(z_min-1000)` | `cut=1.6385e15`、`fill=0` | 只有挖方 ✓ |
| `volumeToSurface(抬高 10 m 的设计面)` | `fill=4.9518e14`，而 `面积×10m=4.9577e14` | 偏差 0.12%（1% 容差内）✓ |
| `volumeToSurface(自身曲面)` | `cut=1.2e-2`、`fill=1.1e-2` mm³ | 仅是棱柱求和的浮点噪声 ✓ |
| `clipToPolygon(keepInside=True)` | 三角形 315→90；区内 `flag=1`、区外 `flag=0` | ✓ |
| `cutHole(poly)` | 孔心 `drapeFlag=2`，孔洞边界 1 条 | ✓ |
| `drapeLine(3 点折线)` | 33 个采样点；中段 z 与 `drape()` 完全一致（19998.414） | ✓ |
| `stats()` | 库侧 315 三角形 = 属性口径 315 | ✓ |

示例脚本端到端：`volumeToSurface(抬高 1 m 的设计面)` → `fill=9.1381e12`，而
`面积=9.1381e09` ⇒ **正好 ×1000**（与 §14.4 的解析解一致）；`cutHole` 后 727 三角形 /
1 条孔边界 / 孔心 `flag=2`；`clipToPolygon(keepInside)` 784→449；最后 `buildTIN()` 还原回 784 ✓。

⚠️ 本轮是在 **GUI 下**运行的，日志里 `[SKIP] 保存/重开文档测试仅在 FreeCADCmd 下运行` ——
持久化用例（`test_persistence`：参数与几何存档、`Holes/HolePoints` 保存、缓存不落盘、
重开后
可重建）**尚未在本轮覆盖**，建议用 `FreeCADCmd.exe` 再跑一次补上。

### 14.6 对象层合并（实验 F）→ `mergeTIN(other)`

对象层入口：`bcdtmMerge_dtmObjects(BC_DTM_OBJ *dtm1P, BC_DTM_OBJ *dtm2P, long internalFlag)`
+ `bcdtmMerge_checkTinsIntersectDtmObject(dtm1P, dtm2P, long *internalFlagP)`
（`dtm2dfns.h:3108-3109`，均在 `swdtm.lib` 内）。

实测（A = 60×60 网格，B = 同一网格沿 X 平移 2000，两者部分重叠）：

```
F1.1 checkTinsIntersect → rc=0, internalFlag=2      ← 2 = 部分内外
F1.2 cloneDtmObject(A) → rc=0, 3600 点
F1.3 merge(dtm1=clone, dtm2=B, flag=2) → rc=0，点数 3600 → 4971，三角形 9911 ✓
F1.4 源 B：点数 3600 → 3600，坐标指纹【逐位不变】  ← 第 2..N 个源可复用、无需克隆
F1.5 不克隆、直接 merge 到原 A → rc=0，3600 → 4971 ← 库【就地改写第 1 个参数】
对象计数：合并后 3 → 销毁后 0                        ← 无泄漏
```

⇒ 已落地为 `FeatureDTM.mergeTIN(other, internalFlag=0)`：

- `internalFlag=0` 时内部先调 `checkTinsIntersect` 自动求值（1 = other 完全在内、2 = 部分内外）；
- **先克隆本对象缓存再合并**（`bcdtmObject_cloneDtmObject`），因此失败不动现有数据、源对象保持只读；
- 成功后合并结果替换缓存并重提全部属性（顶点/三角形/边/孔/等高线）。

> 与 L1 的对应关系：L1 的 `bcdtmMerge_tinObjects` 在 Spike S3 里也是"只改第 1 个参数"，
> 结论一致；两条路径语义对齐，只是对象层不需要自己管 DataObject 生命周期。

### 14.7 `toMeshObject()` 的实现取舍（不碰库，纯工程决策）

规划文档 §1.2 要求"`toMesh`/`toShape` 放 Python 层实现，保持 `App` 不链接 `Part`/`Mesh`"。落地方式：

| 方案 | 结论 |
|---|---|
| `App` 直接链接 `Mesh` 并调 `Mesh::Mesh` / `Mesh::Feature` | ✗ 破坏约束 C5（`App/CMakeLists.txt` 需新增依赖） |
| 单独 Python 模块（`import dtm_utils`） | △ 依赖 `Mod/SWDTM` 在 `sys.path` 上；且方法不在对象上，发现性差 |
| **在 `FeatureDTMPyImp.cpp` 里运行期 `PyImport_ImportModule("Mesh")`** | ✓ 采用：零编译期依赖，API 仍是 `dtm.toMeshObject()` |

实现要点（`App/FeatureDTMPyImp.cpp`）：
- 用 `TINPoints` + `Triangles` 组 `facets = [(v1,v2,v3), ...]`（`Py::Tuple` + `Py::Vector`），
  一次 `Mesh.Mesh.addFacets(facets)`；孔洞区域因为 `Triangles` 已过滤 void 三角形而自然为空；
- 再 `FreeCAD.ActiveDocument.addObject("Mesh::Feature", name)` + `obj.Mesh = mesh` + `recompute()`；
- 出错路径：无三角形 → `ValueError`（提示先 `buildTIN()`）；无活动文档 → `RuntimeError`；
  `Mesh` 不可导入 → 原样抛 `ImportError`；
- 引用计数：`PyImport_*` / `PyObject_Call*` 的返回值全部 `Py_DECREF`，只把新建的对象作为新引用返回。

> 该函数返回的是文档对象（`Mesh::Feature`），后续导出 STL/OBJ 交给 Mesh 工作台即可
> （`Mesh.export([obj], path)`），SWDTM 不重复实现导出。
>
> ✅ **勘误：本构建的 Mesh 模块是可用的**。启动日志里的
> `Ignoring unknown MeshWorkbench workbench found in user preferences` 只是**偏好设置中的
> 陈旧工作台条目**，不代表模块缺失 —— 实测 `import Mesh` 成功并打印
> `Loading Mesh module... done`，`toMeshObject()` 产出 315 facets / 167 顶点 / 面积 5.37e10 mm²。
> （该能力仍保留 `import Mesh` 能力判断，缺失环境下测试与示例自动跳过。）
>
> 🐛 **实现踩坑（记下来避免重犯）**：拿"活动文档"要用
> `getFeatureDTMPtr()->getDocument()->getPyObject()`（对象自身所属文档，脚本/`FreeCADCmd`
> 下最可靠）；**`FreeCAD.ActiveDocument` 是属性而不是可调用对象**，
> 用 `PyObject_CallMethod(mod, "ActiveDocument", ...)` 去"调用"它会抛 TypeError。

### 14.8 坡度分析 / 边坡线 / 等高线平滑（对象层，本轮落地）

**① 更正：等高线其实早就走库侧** —— `FeatureDTM.cpp:445` 调的就是
`bcdtmLoad_contoursFromDtmObject(...)` + `onLoadContourFeature` 回调，
此前"等高线靠自算"的说法不成立。真正的缺口是**库支持的平滑/配准选项没暴露**：

| 参数 | 取值与校验（源码） |
|---|---|
| `smoothOption` | 0=None / 1=Vertex / 2=Spline（带自交检测）/ 3=Spline（不检测）；越界→0（`bcdtmLoadContours.cpp:970`） |
| `smoothFactor` | Vertex 合法 0.1~0.5（非法→0.3）；Spline 0~5（非法→2.5）（`:974-978`）；传 0 用库默认 |
| `smoothDensity` / `smoothLength` | 仅 SPLINE 用，3~10（非法→5）；我们传 0 → 库取 5 |
| `conReg` | 配准基准，`level=(cMinZ-cReg)/cInt`；传 0 |
| `loadRange` | 1 = 按 `conMin..conMax` 出线；0 = 按 `conValuesP` 高程表（空表 ⇒ 一条线都不出） |
| `depressionOption` | 非 0 会额外标出洼地等高线（`bcdtmLoad_contoursCreateDepressionDtmObject`）；未暴露 |

⇒ **已收进内置**：`extractContours()` 固定传 `smoothOption = 1`（Vertex）+ `smoothFactor = 0`
（库取默认 0.3）。曾暴露成属性 `ContourSmooth` / `ContourSmoothFactor`，2026-09-22 按用户
口径删除（"属性去掉，默认传 Vertex"）⇒ 现在没有任何平滑属性。

**② 逐三角形坡度/坡向** —— `bcdtmTheme_loadTriangleAttributesDtmObject(dtmP, cb, useFence, fencePts, nFence, userP)`
（`bcdtmTheme.c:9`）：**逐有效三角形**回调一次，`DTMF_THEME`、固定 2 点：

```
pts[0] = (质心 X, 质心 Y, 质心 Z)
pts[1] = (坡度°, 坡率%, 坡向°)        ← 三个标量塞在 P3D 的 X/Y/Z 里
```

内部用 `bcdtmMath_getTriangleAttributesDtmObject`（`bcdtmTheme.c:137`）⇒ 与
`drape()/queryPoint()` **同一定义**；库自动跳过 void 三角形（`:101-105`）。
⇒ 已落地为 `triangleAttributes()` + 只读属性 `TriangleCentroids/Slopes/SlopePercents/Aspects`，
测试里用"质心处 `queryPoint()` 与三角形属性逐位一致"做交叉验证。

**③ 两曲面边坡线** —— `bcdtmInterruptLoad_slopeLinesBetweenDtmObjects(dtm1, dtm2, cb, major, minor, userP)`
（`bcdtmLoadFeatures.c:4990`）：每段回调一次，`DTMF_SLOPE_LINE`、固定 2 点（H→R），
`userTag 0 = 主间隔 / 1 = 次间隔`（`:5117-5125`）；**两个 DTM 都必须在 TIN 状态**（`:5032`）；
`majorInterval<=0` 报 `Invalid Major Interval Value`（`:5040`）；`minor<=0` 或 `> major` 时库按 major 处理（`:5041`）。
无出参数组、无需调用方释放 ⇒ 已落地为 `slopeLinesFrom(other, major[, minor])`。

> 视图侧（GUI）由 `ViewProviderDTM::updateSlopeLineGeometry()` 渲染为**品红实线**（线宽 2.5），
> 独立开关 `ShowSlopeLines`（App 属性，默认 false：辅助线按需打开），只读属性变化时走 `updateData` 的
> 增量分支（不重建整个场景）。`SlopeLinePoints` 与 `SlopeLines` 长度对不上时**整体不画**并告警
> —— 与逐面着色同一纪律（宁可空，也不要画错位的线）。
> ⚠️ 这两个属性是**快照**，不随本对象重建而自动更新；改完散点/建网参数需重新调用 `slopeLinesFrom()`。
> GUI 侧另有 `SWDTM_SlopeLines` 命令（"Slope Lines Between Two DTMs"）走同一个 `slopeLinesFrom()`。

### 14.13 断面（`drapeLine`）与"多边形从 DWG 图层来"的落地方式

**断面**：`FeatureDTM::sectionAlong(polyline)` 只是 `drapeLine()` 的一层封装 ——
把采样点写进 `SectionPoints`，段数写进 `SectionLines`（一段，值=采样点数），
**每个点的 `drapeType` 单独存进 `SectionTypes`**。存 type 而不是丢掉，是因为
"0 = 在 TIN 外" / "4 = 在 void 内" 是判断**这条断面有没有意义**的关键指标：
GUI 命令会统计这两类点数并在结果框里报出来（断面跑到范围外，是实际作业里最常见的错误）。

**多边形来源**：GUI 侧不另造拾取交互，统一走"参考文档 + 图层 + 折线候选列表"
（`scanDwgRefDocs` / `scanLayerContainers` / `collectContainerContourPolylines`，全部只读）。
候选列表给每条折线算 4 个指标（顶点数 / 是否闭合 / XY 长度 / |XY 面积|），默认选面积最大者；
闭合判据 `首尾距离 ≤ max(1 mm, 1e-4×包围盒对角线)` —— DWG 折线常有微小接缝误差，
按"严格首尾重合"判会几乎全部判成开放。传给库时不需要自行闭合：`clipToPolygon/cutHole`
内部会补首点闭合（`DTM_LIBRARY_NOTES.md` §13.1）。

**库侧约束（本轮实测，做测试文档时撞上的）**：两条裁剪路径的健壮性**不一样** ——

| 路径 | 对应 API | 实测 |
|---|---|---|
| EXTERNAL（保留内部）| `clipToPolygon(poly, True)` | 测试过的**所有**形状均成功（方块 / 五、六、八边形 / 矩形 / 三角形）|
| INTERNAL（内部变 void）| `cutHole(poly)` | **对个别多边形几何失败**，库报 `Line Before Point Insert Error` |

失败与**尺寸无关**（方块 20 / 60 / 100 / 150 / 200 m 全成功），与**顶点相对三角网的插入顺序**有关：
同一个正五边形 r=33.3 m 失败、把它**旋转 90° 就成功**；五边形 r=25 / 30 / 40 m、
六/八边形 r=40 m、三角形 r=40 m、矩形 60×30 m 均成功。

⇒ 因此：`tests/data/` 里的红线特意选了**已验证可用**的五边形 r=30 m；
GUI 的挖孔命令失败时会提示"微调朝向/尺寸，或改用 Clip to Polygon"。
**改测试文档里的多边形前，请重跑一遍验证脚本**（`tests/verify_test_docs.py`）。

### 14.14 尺度陷阱：数据 ×1000 换单位时，绝对长度参数必须一起换

`matterhorn.xyz`（文件头写明 **`xyz meter`**，82,944 点，X/Y 各约 61 km、高差 4138 m）
实测对比（`loadXYZ` 全流程，Cmd 下计时）：

| 场景 | MaxEdgeLength | ContourInterval | 耗时 | 三角形 | 边界边 | 等高线 |
|---|---|---|---|---|---|---|
| A 原样（数字当 mm） | 100000 | 2500 | **0.19 s** | 164,738 | 1,148 | 47 条 / 10,405 点 |
| C ×1000 **+ 参数同步 ×1000** | 1e8 | 2.5e6 | **0.21 s** | 164,738 | 1,148 | 46 条 / 10,511 点 |
| B1 ×1000，仅 MaxEdge 留默认 | 100000 | 2.5e6 | **11.69 s** | **82,957** | **82,929** | 1411 条 / 6,578 点 |
| B2 ×1000，仅 Interval 留默认 | 1e8 | 2500 | 1.74 s | 164,738 | 1,148 | **49,266 条 / 7,755,551 点** |

**结论**：×1000 本身没错（A 与 C **逐项一致** —— 均匀缩放是相似变换，坡度/形状不变）；
错在**绝对长度参数没跟着换算**：

1. `MaxEdgeLength` 默认 **100 m**，而该数据点间距约 **212 m** ⇒ 约束**无解**。
   库不报错，而是交出退化结果：三角形少一半、**边界边 82,929 ≈ 点数 82,944**
   —— 也就是"几乎每个三角形都是边界三角形"，整个曲面**碎成一片片**（正常应是 1,148 条），
   耗时还涨了 62×。这是"结果不对"的根因；
2. `ContourInterval` 默认 **2.5 m**，而高差 4138 m ⇒ **49,266 条 / 775 万点等高线**
   （原 47 条 / 1 万点）。GUI 里这些点要进属性、再进 `SoCoordinate3` ⇒ "特别慢"。

**正确做法**（任一）：
- 数据 ×1000 后同步换算：`MaxEdgeLength` 100000 → **≥ 2.5e5**（本例点间距的 1~2 倍）或
  **0 = 不限**；`ContourInterval` 2500 → **10000~25000**（10~25 m，山地常规）；
- 若不需要 mm 尺度，干脆**不要缩数据**（把数字当"米象空间"用），但此时参数也要按该空间给。

> 另：均匀 ×1000 会让**面积 ×1e6、体积 ×1e9**（土方输出是 mm³），数字变大属正常换算，不是 bug。
> 代码侧已在 `buildTIN()` 里加了"`MaxEdgeLength` 明显小于估算点间距"的 `warning` 守护。

**同源风险**：`CmdSWDTMTextLayerDTM`（DWG 图层建网）同样有单位下拉换算坐标，但**没有**同步
缩放这两个绝对参数 —— 用"米"导入 mm 级 DTM 时会撞同一个坑。

> **2026-09-22 更新（用户要求"导入数据时先算一个合理值"）**：`loadXYZ()` 与
> `CmdSWDTMTextLayerDTM` 现在都会在数据写进属性后调用 `FeatureDTM::autoFitMaxEdgeLength()`
> 与 `autoFitContourInterval()`，各自只在**仍是出厂默认值**时才覆盖：
> - `MaxEdgeLength`（默认 100000）：按 `5 × sqrt(bbox面积 / 顶点数)` 替换（顶点数**含
>   断线/挖孔顶点**；实测用户文档 ⇒ **30 m**，与其网格边长中位 1.6 m / p99 10.7 m 吻合）；
> - `ContourInterval`（默认 2500）：按 `高差/30 → 1/2/5 档` 替换。旧规则"默认值随单位
>   ×1000"会把米制文件的间距变成 **2500 m** —— 高差 342 m 的地形上**一条等高线都不出**
>   （用户实测反馈）；现在用户文档 ⇒ **10 m**（≈34 条）。
>
> ⇒ "阈值比数据小 1000 倍"与"间距被放大 1000 倍"这两条在**导入路径上都不会再发生**；
> 两处都只判"是否仍是出厂默认"，用户自己设过的值永不被覆盖。
> ⛔ 实现时踩到的坑：`App::PropertyVectorList` 未设置时的默认值是"长度 1 的 (0,0,0)"，
> 统计时必须只跳过"长度为 1 且正好在原点"—— 否则 2.5e8 mm 量级的绝对坐标会让包围盒从
> 8.4 × 5.7 km 涨到 2.5e8 × 2.1e8 mm，建议值 **30 m 虚高成 1000 m**（等于不生效）。
> 详见 `DEVELOPMENT.md` §2.4。

**判据：退化与否取决于"阈值 vs 点间距/网格长边"，与数据"是不是 ×1000"无关**（实测，同一台机器）：

| 数据尺度（点间距） | MaxEdgeLength | 耗时 | 三角形 | 边界边 | 结果 |
|---|---|---|---|---|---|
| ×1000（211,000 mm） | **100,000**（0.47×间距） | 11.7 s | 82,957 | 82,929 | ❌ 碎 |
| ×1000（211,000 mm） | **1e8**（与数据同比例换算） | 0.21 s | **164,738** | **1,148** | ✅ 好 |
| ×1000（211,000 mm） | **250,000**（1.2×间距） | 0.07 s | **164,738** | **1,148** | ✅ 好 |
| ×1000（211,000 mm） | **0**（不限） | 0.07 s | **164,738** | **1,148** | ✅ 好 |
| ×1e6（2.11e8 mm） | 2.5e5 / 5e5（≈间距的 1/1000） | 17.4 s | 82,946 | 82,940 | ❌ 碎 |

⇒ 三种稳的做法：① 阈值**与数据同比例换算**（`loadXYZ()` 现在按**文件头声明的单位**
自动做，见下）；② `MaxEdgeLength = 0`（不限）；③ `EdgeMethod = "None"`。
手改阈值时必须**大于网格最长边**（点间距量级即可），别去猜中间值
—— `buildTIN()` 里的守护就是按 `MaxEdgeLength < 0.5 × sqrt(bbox面积/点数)` 提示这件事，
0.5 这个系数与上表吻合（0.47× ⇒ 告警，1.2× ⇒ 不告警）。

**结论（已与用户确认）**：这不是代码缺陷，而是**参数取值**问题。`loadXYZ()` 保持
"文件数值按 mm 读入"、不做单位换算；米制数据请把 `MaxEdgeLength` / `ContourInterval`
按同一比例换算后再建网。

> ⚠️ 试过又回退的写法：在 `loadXYZ()` 里硬编码 `pts.emplace_back(x*1000.0, ...)`，
> 以及临时加的 `SourceScale` 属性 —— 都已回退。教训是"只换坐标、不换参数"等于把
> 两个阈值相对数据缩小 1000 倍，依旧"特别慢 + 结果不对"；
> **单位换算请落在数据侧，并且两个绝对长度参数必须一起换算。**

**最终做法（2026-09-22，用户要求"不要 scale 属性"）**：`loadXYZ()` **读入时按文件头
声明的单位一次性换算**（`parseXyzUnitScale()`：认 `xyz meter` / `unit: m` 等写法，
支持 mm/cm/m/km/in/ft/yd），存进 `Points`/`TINPoints` 的就是 mm 实际数值，
**不引入任何"比例"属性**；同时 `MaxEdgeLength`/`ContourInterval` **仅在仍是出厂默认
（100000 / 2500）时**按同一比例换算（用户手改过就不动 ⇒ 重复载入不会越乘越大）。
实测 `matterhorn.xyz`（文件头 `xyz meter`，82,944 点）：X 跨度 60.98 km、
Z 375~4513 m、`MaxEdgeLength` 1e8 mm、`ContourInterval` 2.5e6 mm、
**三角面 164,738（= 上表"正确"那一档）、0.25 s** —— 而"只换坐标不换参数"会退化成 82,946。

---

## 15. 大模型文档的打开性能与落盘结构（实测 2026-09-22）

样本：用户 `dtm.fcstd`（DWG 等高线建网），**46.9 MB**，其中 `Document.xml` 解压后 **320 MB**。

| 属性 | 数量 | 落盘形态 | 大小（未压缩/压缩后） |
|---|---|---|---|
| `Triangles` | 7,970,118 索引（= **2,656,706 面**） | **Document.xml 内的 XML 文本** | ~320 MB / 18.5 MB（17:1 ⇒ 文本特征） |
| `TINPoints` | **1,328,747** | **二进制独立条目** | 31.9 MB / 15.3 MB（2:1 ⇒ 二进制特征） |
| `BreaklinePoints`（输入） | 1,312,498 | 二进制独立条目 | 31.5 MB / 14.3 MB |
| `Points`（输入） | 16,255 | 独立条目 | 0.39 MB |
| `Edges` / `ContourPoints` / 逐面属性 | 786 / 73,864 / 1（占位） | — | 小 |

实测（`FreeCADCmd`，无 GUI）：`App.openDocument` **8.00 s**；`doc.recompute()` 0.00 s；
`buildTIN()` 重建 **3.76 s**。

**结论**：打开慢 = 反序列化 320 MB XML，**几乎全部来自 `Triangles`**（797 万个整数按
`<Integer value="..."/>` 文本存，约 40 B/索引）。`TINPoints` 便宜是因为 `PropertyVectorList`
走**二进制独立条目**机制（2:1），而整数列表落在 `Document.xml` 里按文本存（17:1）。

**可选处置**（按性价比排序）：
1. **让 `Triangles` 也走二进制独立条目**（与 `TINPoints` 同机制，或自定义列表属性）：
   **已落地**（`SWDTM::PropertyIndexList`，见 §15.1），实测效果：
   `Document.xml` 320.6 MB → **0.5 MB**、文件 49.2 → **42.7 MB（更小）**、
   打开 6.87 s → **0.61 s（约 11×）**。
   **不会产生额外文件**：`.fcstd` 是 zip 归档，这些"独立条目"（`TINPoints`/`BreaklinePoints`/
   `Points`/… 现在已有 5 个）都在**同一个 .fcstd 内部**，磁盘上仍是一个文件；`Document.xml`
   里只留一行引用。唯一影响：只解析 `Document.xml` 的自定义脚本看不到该属性（`TINPoints`
   早已如此）。
2. `TINPoints`/`Triangles`/`Edges`/等高线改 `Prop_Transient`（打开后必须重建一次，3.76 s）：
   文件 → ~13 MB、打开净省约 4 s；**代价**：打开后 `TINPoints`/`Triangles` 为空，凡按属性名
   读它们的消费方（如 `Infra3D_Roadway` 的 `DTMLink`/`GroundDTM`、`GroundLineExtractor`）
   都**必须先触发一次重建**。
3. 不动落盘，把网格做小（放大 `MaxEdgeLength`、或抽稀输入等高线）：立即见效但改变精度。

**附带发现（GUI 侧）**：`ViewProviderDTM::buildDisplay()` **无条件**构建全部三角面的索引数组
（7.97M 索引 + 2.66M 分隔符 ≈ 1060 万 int32 ≈ **42 MB** 临时内存），`ShowTriangles=False` 时只是
用 `SoSwitch` 隐藏 ⇒ 可改为"打开面显示时才构建"，省构建时间与内存（对超大 TIN 有意义）。

### 15.1 落地实现：`SWDTM::PropertyIndexList`（`Triangles` 改用它）

照 `App::PropertyVectorList` 的做法，新建一个只改落盘的列表属性
（`App/PropertyIndexList.h/.cpp`）：

```cpp
// Save：Document.xml 里只写一行引用；数据由 SaveDocFile() 以二进制写进同名 zip 条目
writer.Stream() << "<IntegerList file=\"" << writer.addFile(getName(), this) << "\"/>";
// 条目内容：[uint32 version][uint32 count][索引]   v1=int32（默认） / v2=int64（兜底）
// Restore：hasAttribute("file") ⇒ reader.addFile(...,this) → RestoreDocFile()
//          否则按**旧的内联文本**格式逐项读 —— 两代共存同一个元素名 IntegerList
```

- **为什么 int32 而不是 int64**：797 万个 int64 = 64 MB（压缩后 ~32 MB）会把文档**撑大**；
  int32 = 32 MB（压缩后 ~12 MB）⇒ 新文件比旧的内联 XML 18.5 MB **更小** ✓。
- 实测（用户 2.66M 面的文档）：`Document.xml` 320.6 MB → 0.5 MB、文件 49.2 → 42.7 MB、
  打开 6.87 s → 0.61 s。

**⚠️ 关键坑：改属性类型名 ⇒ 旧文档里该属性会被"静默跳过"**

`PropertyContainer::Restore()` 判断是否读入属性用的是**类型名字符串严格相等**，不是 `isDerivedFrom`：

```cpp
// src/App/PropertyContainer.cpp:350
if (prop && strcmp(prop->getTypeId().getName(), TypeName.c_str()) == 0) { prop->Restore(reader); }
```

所以把 `Triangles` 从 `App::PropertyIntegerList` 改成 `SWDTM::PropertyIndexList` 之后，
旧文档里 `<Property name="Triangles" type="App::PropertyIntegerList">` 那一段（320 MB 内联索引）
**整体被跳过** —— 打开后 `Triangles` 只剩默认占位 1 个元素、视图里没有几何，而且**不报任何错** ✓。
⇒ 必须在对象侧补一条迁移：`FeatureDTM::onDocumentRestored()` 里判"`Triangles` 为空（且输入还在）"
就 `rebuildTINFromProperties()` 重建一次（只判 `Triangles`！`TINPoints`/`BreaklinePoints` 是
`PropertyVectorList`、类型没变、照常恢复），日志会打 `旧格式文档…重建一次几何`。另存即为新格式，
之后不再触发（实测迁移后 `Triangles` 完整恢复为 7,970,118）。
**这条路对任何"改属性类型"的升级都适用，务必先想清楚迁移。**

反向（用更老的 SWDTM 打开新文档）：类型名不匹配 ⇒ 同样被跳过 ⇒ 属性为空、几何缺失（**不崩**），
重建即可恢复。

**④ `bcdtmTheme_loadThemeFromDtmObject` 的 `themeOption` 有 4 档（实测 `bcdtmTheme.c:406-423`）**

```c
case 1: height        >= Low && < High    // 高程分级
case 2: slopePercent  >= Low && < High    // 坡率(%)分级
case 3: slopeDegrees  >= Low && < High    // 坡度(°)分级
case 4: aspect        >= Low && < High    // 坡向(°)分级
```

分级表是 `THMTAB{double Low,High}`（`dtmdefs.h:287`）；回调 `featureId` = **命中的区间索引**，
`pts` 给的是**三角形的 3 个顶点**（`bcdtmTheme.c:430-432`，与 §14.8② 的 `loadTriangleAttributes`
不同——那个给的是"质心 + 三个值"）。
> 📌 更正：本文件早先写过"主题分析只能按高程分级"，那是只读到 `case 1` 的误判 —— 坡度/坡率/坡向分级都可用。

**⑤ 备查：投影面积 / 展开坡面面积**（本轮未实现，下一步候选）——
`bcdtmSlope_calculateSlopeAreaDtmObject(dtmP, poly, nPoly, cb, &flatArea, &slopeArea, &polysPP, &numPolys)`
（`bcdtmSlope.c:65`）语义已确认：

- `flatArea` = 各有效三角形**水平投影面积**之和（`:289`）；
- `slopeArea` = 每个三角形先按坡向绕 Z、按坡度绕 Y 旋转到水平后求面积再累加（`:331-350`）
  ⇒ **展开坡面面积**，恒 ≥ flatArea；
- `slopePolygonsPPP` 是**计算范围与凸包相交后的范围多边形**（不是坡度分级区域）；
- 释放：`bcdtmMem_freePointerArrayToPointArrayMemory(&polysPP, numPolys)`（`dtmmem.c:172`），
  **入参必须初始化为 NULL**（`bcdtmSlope.c:108` 会先 free 再置空）。
- 🐛 **库缺陷：`numSlopePolygonsP` 永远返回 0**（权威源码 `dtm\2d\bcdtmSlope.c:107` 同样如此）——
  初始化成 0 后全文再未写回。而它内部用 `malloc`（**非** calloc）分配"每个相交多边形一项"的
  出参数组：`dtmmem.c:235` 容量按 `inc = polyObjP->numPolygons` 递增、**没有 NULL 哨兵**，
  且已填条数通常恰好等于容量 ⇒ 调用方既拿不到个数，也不能靠"扫到 NULL"回推。
- ✅ **解法（已采用）**：改走 **TIN 层** `bcdtmSlope_calculateSlopeAreaTinObject`。它用
  `loadOption`（"Load Slope Area Polygon"，`dtmslope.c:193-200 / 216-223`）控制多边形输出，
  传 `FALSE` 时**根本不分配该数组**；面积公式与对象层逐行同源
  （`dtmslope.c:333` ↔ `bcdtmSlope.c:350`）；收尾把 hull/polyObj/temp/tin2P 全释放
  （`dtmslope.c:343-354`）。进入 L1 的正规桥是
  `bcdtmGeopak_copyDtmObjectToTinObject(dtmP,&tinP)`（`bcdtmGeopak.c:821`，拷贝
  node/point/cList/fList/fTable，**纯数据拷贝、不重新三角化**；库自己的 L1 clip 包装
  就是这么用的，见 `dtmclip1.c:133-155`），算完用 `bcdtmObject_deleteTinObject` 销毁副本。
  代价 = 每次调用一次 TIN 拷贝（只在用户主动做坡度面积分析时发生）。
- ❌ 排除的方案：① `BC_DTM_OBJ*` 直接强转 `DTM_TIN_OBJ*` —— 两者是**独立结构体**
  （`dtmdefs.h:1384`，字段布局不同：DTM 用 `pointsPP/nodesPP` 二级指针），强转必然读到垃圾；
  ② 自己复现"相交多边形个数"再释放 —— 需复刻 `bcdtmMath_validatePointArrayPolygon` 对多边形的
  改写结果，个数猜多会 `free` 未初始化指针而**崩溃**，风险不可接受。

### 14.9 本轮三项能力的实测数据（`test_slope_analysis` / `test_mesh_export` 全绿）

数据集：67 点网格（间距 20000）+ 23 点硬断线 = 167 点 / 315 三角形。

| 用例 | 实测 | 判读 |
|---|---|---|
| `triangleAttributes()` | 返回 **315**，与 `len(Triangles)/3` 相等 | 逐三角形回调条数正确 |
| 坡度范围 | 0 .. **87.432°**，坡向 0..360° | 值域合法 |
| 质心 `queryPoint()` 交叉验证 | 坡度 `41.374533105` **vs** `41.374533105`；坡向 `267.495809` **vs** `267.495809` | **逐位一致** ⇒ 两条路径确实共用 `bcdtmMath_getTriangleAttributesDtmObject` |
| `slopeLinesFrom(major=20000, minor=5000)` | **176 段 = 44 主 + 132 次** | 1:3 与 `majorSlopeInterval = major/minor = 4` 完全吻合（`bcdtmLoadFeatures.c:5045/5119`），语义闭环 |
| 等高线 Spline 平滑 | 等高线 **44 条不变**，点 **916 → 5276**（≈5.8×） | 沿同一条线加密取样、不增删线 ⇒ 平滑按预期生效 |
| 平滑还原 None | 点回到 **916** | 属性往返可复现 |
| `toMeshObject()` | `Mesh::Feature`，**315 facets** / 167 顶点 / 面积 5.37e10 mm²，高程范围与 TIN 一致 | Mesh 运行期导入成功，孔洞（void 三角形）天然不参与 |

> 结论：三项能力均按文档语义工作，无需再改实现。剩下的自然延伸是
> §14.8⑤ 的 `bcdtmSlope_calculateSlopeAreaDtmObject`（投影面积 / 展开坡面面积），
> 语义已确认、只差落地。

### 14.10 `slopeAreas` 的独立交叉验证（GUI 实测，`checks=129 failures=0`）

换成 TIN 层实现后（§14.8⑤ 的解法），日志里同时出现了两条**互不相干**的面积：

| 来源 | 数值（mm²） | 说明 |
|---|---|---|
| `volumeToPlane().Area` | 49577246664.548 | 棱柱体/体积路径给出的投影面积 |
| `slopeAreas().FlatArea` | 49577246664.548 | 逐三角形水平投影面积之和 → **完全相等** |
| `Mesh::Feature.Area`（Mesh 模块） | 53667807232.000 | Mesh 模块对同一批三角面算的 **3D 面积** |
| `slopeAreas().SlopeArea` | 53667819675.854 | 库按坡向/坡度旋转到水平后累加 → 相对差 **2.3e-8** |

⇒ 三方交叉印证：`FlatArea` = 投影面积（与体积路径逐位一致）、`SlopeArea` = 真实曲面面积
（与 Mesh 模块的 3D 面积一致到浮点噪声级）。这条也顺带证明"TIN 层 vs 对象层"两条实现路线
数值等价 —— 前者只是绕开了库的内存缺陷。

> 注：GUI 下 `checks=129`、`FreeCADCmd` 下 `checks=141`（后续又加到 144），差值正是只在无界面
> 模式运行的持久化用例（`test_persistence`），两个数字都对。

### 14.11 逐面着色依赖的库行为（实测钉住）

`ShadeMode = Slope/Aspect` 的配色靠"面序号 ↔ `TriangleSlopes`/`TriangleAspects` 序号"一一对应，
这依赖一个此前没验证过的库行为：**`bcdtmTheme_loadTriangleAttributesDtmObject` 的回调顺序，
与提取 `Triangles` 的顺序一致**。

两者都按 p1 升序扫环形表、用同样的去重条件 `p2>p1 && p3>p1 && (nodesP+p1)->hPtr != p2`、
并用 `testForVoidTriangle` 跳过 void 三角形
（`bcdtmTheme.c:61-77 / 101-105` ↔ `dtmload.c:10637-10647`），理论上必然一致。

实测（`test_slope_analysis`）：第 0 个面的"自算质心"与 `TriangleCentroids[0]` **逐位相同**
（1e-9 容差内）⇒ 序号可直接对应，逐面着色不会张冠李戴。这条断言已固化在测试里，
将来若库或提取路径变化会立刻报警（Gui 侧也有兜底：索引被防御逻辑剔除导致错位时放弃着色并回退统一材质）。

### 14.12 两个踩过的坑（都靠"实测数字对不上"发现，务必别再犯）

**① 列表属性注册时带的默认值 ⇒ 长度恒 ≥ 1，不能用 `getSize() == 0` 判"没算过"**

`ADD_PROPERTY_TYPE(TriangleSlopes, (0.0), ...)` 这类注册会让列表初始就有 **1 个元素**。
据此写的"按需补算"守卫 `TriangleSlopes.getSize() == 0` **永远不成立**：

```
症状：ShadeMode 从 None 切到 Slope/Aspect 后一片不变色（自动补算没跑）
证据：[PASS] ShadeMode=Slope 后自动补算逐面坡度（1 条）   ← "1" 就是那个默认元素
```

- ✅ 正确判据：`TriangleSlopes.getSize() != Triangles.getSize() / 3`（顺便能自动修复
  重建后三角形数变化导致的过期属性）；
- ✅ Gui 侧同源问题：逐面着色若只做"越界就取白色"，属性长度不足时会**整片刷白**（比不着色更糟）。
  `ViewProviderDTM::buildDisplay()` 现在要求 `faceVals->size() == 面数`，不符即整体回退统一材质并打 warning；
- ✅ 测试断言也必须比"面数"而不是 `> 0` —— 只判非空会放过"根本没补算"的情况（本次就是它掩盖了 bug）。

**② 在 `FreeCADCmd` 下 `Base::Console().log()` **不会**打到 stdout —— 不能用"没看到日志"当证据**

Cmd 模式下只有 `error`/`warning` 会出现在 stdout（例如启动时的
`During initialization the error "DLL load failed while importing SWDWG"`），
`log()` 只进日志/Report 通道。排查时我因此误判过一轮（"没有日志 ⇒ 分支没执行"）。
需要证据时改用 `warning()`、把值写进返回的 dict，或直接看**可观测结果**
（如属性条数、`len()`）——本轮的破案点就是"1 条 vs 315 条"这个数字。

---

## 15. 未使用能力 → 应用点清单（本轮全库扫描，关键签名已逐个核对）

### 15.1 前缀地图：谁在库里、谁能调用

| 前缀 | 用途 | 状态 |
|---|---|---|
| `bcdtmObject/Data/Tin/List/Drape/Clip/Merge/TinVolume` + `bcdtmLoad`(等高线) + `bcdtmTheme`(逐面属性) + `bcdtmSlope`(TIN 层) | 建网/挖孔/裁剪/合并/体积/贴合/等高线/坡度属性 | ✅ 已用（§14） |
| **`bcdtmDrainage`**（注意：**不是** `bcdtmHydro`/`bcdtmWater`，那两个前缀不存在） | 汇水区、积水盆地、流向 | ✅ 可用、未用 |
| **`bcdtmGrade`** | 定坡起坡方向、定坡线追踪 | ✅ 可用、未用 |
| **`bcdtmVisibility`**（实现文件是 `bcdtmLos.c`） | 通视、视距、视域 | ✅ 可用、未用 |
| **`bcdtmLattice` / `bcdtmLatticeVolume`** | 规则格网 DTM、格网法土方 | ✅ 可用、未用 |
| **`bcdtmSite`** | 断线吸附、断线拓扑 | ✅ 可用、未用 |
| **`bcdtmCheck` / `bcdtmClean`** | TIN 质检、数据清理/校验 | ✅ 可用、未用 |
| `bcdtmRead/Write/Geopak/InRoads` | 文件 IO | ⚠️ 部分可用；InRoads 系列依赖老格式 + 5 个 `__int64` 回调且需脱离上下文的全局回调，**不建议** |
| `civilDTMext/*`（`bcdtmExt*`）、`CPPWrappers/*`（`bcDTM::`） | 高层 C++ 封装 | ❌ **没编进 `swdtm.lib`**（`dtm_swdtm/CMakeLists.txt:59-85` 只编译 `src/*.c|*.cpp`），要额外接 bclib 依赖，成本远超收益 |

### 15.2 Top 8 应用点（按 工程价值 ÷ 成本 排序）

| # | 应用点 | 首选函数（对象层，已核对签名） | SWDTM 形态 | 成本 | 工程价值 |
|---|---|---|---|---|---|
| 1 | **单点积水盆地**：水面高程/最大水深/积水面积/积水量 | `bcdtmDrainage_determineLowPointPondAboutPointDtmObject(dtm,x,y,falseLowDepth,cb,drawPond,&determined,&elev,&depth,&area,&volume,userP)`（`dtm2dfns.h:3277`） | 方法 `pondAt(x,y)` → dict | 小 | 涵洞/排水口选址、低洼积水排查、雨洪调蓄量 |
| 2 | **两点通视**（视线被地形遮挡？） | `bcdtmVisibility_determinePointVisibilityDtmObject(dtm,Xe,Ye,Ze,Xp,Yp,Zp,&isVisible)`（`:3478`） | 方法 `isVisibleFrom(eye,target)` | 小 | 停车/会车视距、标志门架视认 |
| 3 | **定坡起坡方向**（沿指定纵坡可行的起始方位 0/2 个） | `bcdtmGrade_getGradeSlopeStartDirectionsDtmObject(dtm,X,Y,Slope,&Zs,&Tp1,&Tp2,&Tp3,&TriangleSlope,StartDirections[],&NumStartDirections)`（`:3427`） | 方法 `gradeStartDirections(x,y,slope)` | 小 | 纵坡起坡、边坡放坡起始方位 |
| 4 | **坡度/坡率/坡向/高程分级**（区间索引） | `bcdtmTheme_loadThemeFromDtmObject(dtm,polyOption,themeOption,ranges,n,cb,useFence,fencePts,nFence,userP)`（`:3199`，`themeOption` 1/2/3/4，见 §14.8④） | 只读属性 `TriangleThemeIndex` | 小-中（复用逐面回调样板） | 分级设色、挖填分区、场地平整分区 |
| 5 | **汇水区追踪**（含汇水线） | `bcdtmDrainage_traceCatchmentAreaDtmObject(dtm,x,y,cb,userP)`（`:3272`，回调收 `DTMF_ASCENT_TRACE`） | 方法 `catchmentAt(x,y)` → 折线 | 小-中 | 桥涵汇水面积、排水分区 |
| 6 | **山影图 hillshade** | `bcdtmTheme_loadHillShadeThemeFromDtmObject(dtm,greyScaleRange,altitudeDeg,azimuthDeg,useFence,fencePts,nFence,cb,userP)`（`:3210`） | 只读属性 + Gui 逐面灰度（与 `TriangleSlopes` 同构） | 小-中 | 方案汇报底图、地形立体感 |
| 7 | **分层土方 / 格网法复核** | ① 给已用的 `bcdtmTinVolume_surfaceToSurfaceDtmObjects` 传 `VOLRANGETAB[]{Low,High,Cut,Fill}`（`dtmdefs.h:286`，现传 0）；② `bcdtmLatticeVolume_surfaceToElevationDtmObject(dtm,numLatticePts,ranges,nRanges,poly,nPoly,elev,cb,userP,&cut,&fill,&balance,&area,&numCells,&cellArea)`（`:3158`） | 方法 `volumeBands(...)` / `volumeGrid(...)` | 小 | 分层挖填统计、与棱柱法交叉对账 |
| 8 | **TIN 质检** | `bcdtmCheck_topologyDtmObject(dtm,writeError)`（`:2334`）、`precisionDtmObject`（`:2335`）、`tinFeatureListsDtmObject`（`:2340`）、`forIntersectingTinHullLinesDtmObject`（`:2345`） | 方法 `validateTIN()` → dict | 小 | 建网后质检、交付前校核 |

### 15.3 低成本高价值（单函数 + 无回调 + 标量/数组出参）

- `bcdtmVisibility_determinePointVisibilityDtmObject`（`:3478`）→ bool
- `bcdtmVisibility_determineLineVisibiltyDtmObject`（`:3480`，回调可 NULL）→ -1/0/1
- `bcdtmGrade_getGradeSlopeStartDirectionsDtmObject`（`:3427`）
- `bcdtmDrainage_determineLowPointPondAboutPointDtmObject`（`:3277`，回调可 NULL、`drawPond=0`）→ 5 个标量
- `bcdtmDrainage_getTriangleDescentAndAscentAnglesDtmObject`（`:3223`）、`getTriangleFlowDirectionDtmObject`（`:3222`）
- `bcdtmLatticeVolume_surfaceToElevationDtmObject`（`:3158`，`loadFunctionP` 可 NULL）→ 标量组
- `bcdtmPrismoidal_prismoidalVolume`（`:1757`）、`prismToFlatPlane`（`:1756`）、`bcdtmPrism_calculateVolumeBalance`（`:1759`）—— 纯数学、零分配
- `bcdtmMath_calculatesSlopeAtGivenAngleFromPointDtmObject(dtm,X,Y,Angle,&z,&flag,&slope)`（`:2842`）—— 任意方位角处的坡度（路线横/纵坡抽样）
- `bcdtmCheck_*DtmObject`（`:2332-2347`）、`bcdtmClean_validateDtmFeatureTypeDtmObject`（`:3665`）
- `bcdtmSite_snapToClosestBreakLineDtmObject`（`:2944`）—— 唯一注意：出参数组由库 `malloc`，需 `free` 且入参先置 NULL

### 15.4 不建议碰（含我们已经踩过的两个缺陷）

| 项 | 原因 |
|---|---|
| `bcdtmInRoads_import*/export*`（`:4998-5001`） | 依赖 InRoads/Geopak 老格式；导入要 5 个 `__int64` 回调 + 全局 `setGeopakCallBackFunctionsP`，无法在 SWDTM 侧闭环 |
| `civilDTMext/*`、`CPPWrappers/*` | **未编进 `swdtm.lib`**，要额外接 bclib 依赖 |
| `bcdtmSlope_calculateSlopeAreaDtmObject`（对象层） | 已知缺陷：`numSlopePolygonsP` 恒 0（`bcdtmSlope.c:107`）→ 已改走 TIN 层（§14.8⑤） |
| `bcdtmList_copyAllDtmFeatureTypePointsToPointArraysDtmObject` | 已知**崩溃 bug**：只 malloc 指针数组未分配元素（`bcdtmList.c:2950-2956`），孔边界提取改走多边形对象路线 |
| `bcdtmVisibility_determineRegionViewShedsDtmObject` 等视域 | 强制要求回调、内部克隆 DTM，偏景观/通信，道路性价比低 |
| `bcdtmLoad_tinEdgesFromDtmObject`（`:3892`） | 返回全部 TIN 边（数量爆炸），我们已从属性侧取边界边 |
| `bcdtmPrismoidal_*TinObject`（L1） | 与已用的对象层 `bcdtmTinVolume_*` 语义重复，且要多一次 TIN 桥接 |

### 15.5 建议的首批（如果要做）

1. **批一（标量小件，三个方法一次做完）**：`pondAt` / `isVisibleFrom` / `gradeStartDirections`
   —— 都是"1 个库函数 + 无回调 + 无内存管理 + 纯标量出参"，各约 60 行，可全部进 Cmd 自检断言；
2. **批二（复用现成样板，性价比最高）**：分级主题 `TriangleThemeIndex` + 山影图
   —— 逐面回调、只读属性、Gui 着色三条链路都已就位，几乎白拿；
3. **批三**：分层土方（`VOLRANGETAB`）+ `validateTIN()` 质检。

---

## 16. 按"道路设计 + 基坑开挖"筛选后的落地记录

用户口径：只先做**与道路设计、基坑开挖**直接相关的应用点。据此重排优先级（其余暂缓）：

| 场景 | 需要的能力 | 状态 |
|---|---|---|
| **基坑开挖** | 按红线范围算量、分层开挖、雨后积水、坑底坡度 | ① ② 已做，④ 可复用 §14.8② |
| **道路设计** | 分层借方/结构层、断面、边坡、涵洞汇水、视距 | ① 已做；断面/边坡已做（§14）；汇水/视距待做 |

### 16.1 本轮已实现（均 Cmd 自检 161 项全过）

**(1) 范围 + 分层土方** —— 扩展现有 `volumeToPlane` / `volumeToSurface` 两个方法（Python 侧只加可选参数，
不破坏既有签名）：

```
volumeToPlane(elevation[, polygon[, bands]])      -> {Ok, Elevation, Cut, Fill, Balance, Area, Bands}
volumeToSurface(other[, polygon[, bands]])        -> {Ok, Cut, Fill, Balance, Area, Bands}
bands = [[low, high], ...]                        -> Bands = [{"Low","High","Cut","Fill"}, ...]
```

> **单位（2026-10 起）**：以上是 **Python 方法接口**，坐标/长度按 **m**、面积按 **m²**、
> 体积按 **m³** 收发（见 `doc/DEVELOPMENT.md` §6.0）。本节下文引用的库实测数值
> （如 `fill=8.7744e14`、`Area=49577246664.548`）仍是**库内部 mm 口径**的记录，不冲突。

- 底层签名（已验证）：`bcdtmTinVolume_surfaceToElevationDtmObject(dtmP, rangeTableP, numRanges,
  polygonPtsP, numPolygonPts, elevation, cb, userP, &cut, &fill, &balance, &area)`（`bcdtmTinVolume.c:284`）、
  `bcdtmTinVolume_surfaceToSurfaceDtmObjects(from, to, rangeTableP, numRanges, polygonPtsP, numPolygonPts,
  cb, userP, &cut, &fill, &balance, &area)`（`dtm2dfns.h:3137`）。
- `VOLRANGETAB{double Low,High,Cut,Fill}`（`dtmdefs.h:286`）；库在 `numRanges>0` 时**先把各层 Cut/Fill 清零**
  （`bcdtmTinVolume.c:358-365`）再逐三角形回填。
- 🧪 **实测关键结论**：给 `bands` 时**总量与分层量都会被累加**（测试断言"分层之和 == 整体"通过），
  所以可以同时拿到总账与分层账；`polygon` 与凸包求交（`:369-370`），范围限定后面积/方量同步变小（已断言）。
- 工程用法：**基坑** —— `polygon` 传红线、`bands` 按标高分段 ⇒ 分层开挖量与出土计划；
  **道路** —— 按设计高程分段统计借方/结构层，或 `volumeToSurface(设计面, 红线, bands)`。

**(2) 积水盆地 `pondAt(x, y[, falseLowDepth])`** —— `bcdtmDrainage_determineLowPointPondAboutPointDtmObject`
（`dtm2dfns.h:3277`）：回调传 `nullptr`、`drawPond=0`（只要数值），返回
`{Ok, Determined, Elevation, Depth, Area, Volume}`。
`falseLowDepth` 是"假低点容差"（`>0` 时把起伏小于它的低洼连通，`:294-295`）。
- 🧪 **实测语义**：凸形山丘 `Determined=False`；凹形碗底 `Determined=True` 且水深/面积/水量均 > 0
  （自检里用"碗形面"做正向用例、用既有山丘做反向用例）。
- 工程用法：**基坑** 雨后积水深度与水量（决定排水泵配置）；**道路** 路基洼地、涵洞/排水口选址。

### 16.2 该场景下排队待做（按价值）

1. **`catchmentAt(x,y)` 汇水区追踪**（`bcdtmDrainage_traceCatchmentAreaDtmObject`，`dtm2dfns.h:3272`）
   —— 回调收 `DTMF_ASCENT_TRACE` 折线；**道路**涵洞汇水面积、**基坑**排水分区；
2. **`isVisibleFrom` / `lineVisibility` 视距**（`bcdtmVisibility_*`，`:3478/:3480`）—— 停车/会车视距校核；
3. **`gradeStartDirections` 定坡起坡**（`bcdtmGrade_getGradeSlopeStartDirectionsDtmObject`，`:3427`）
   —— 纵坡起坡、基坑放坡起始方位；
4. **基坑边界求交**（`bcdtmPolygon_intersectPolygonAndTinHullDtmObject`，`:3098`）—— 红线与地形范围取交，
   避免传进范围外的多边形导致空结果；
5. `validateTIN()` 质检（`bcdtmCheck_*`）—— 成果交付前校核。`

### 14.3 使用注意（示例脚本里踩到的）

`clipToPolygon(poly, keepInside=True)` 要求"保留的区域"**不是 void**：
若先 `cutHole(square)` 再 `clipToPolygon(square, True)`（同一块区域），
保留区域正好是空的 void，结果三角形数为 0。已在 `clipToPolygon()` 里加了
"结果为 0 个三角形"的警告日志，示例脚本也改成"先挖小孔、再保留更大的正方形"。

---

## 17. 验证方法（2026-09-22 实测，做 Gui 侧改动时先看这节）

### 17.1 不打扰用户会话地验证"新编译的模块"

- `C:\...\Mod\SWDTM\SWDTM.pyd` / `SWDTMGui.pyd` 被**正在运行的 FreeCAD 独占锁定**，
  直接 `Copy-Item` 覆盖会失败：`The process cannot access the file ... because it is
  being used by another process`。要装进安装目录必须先让用户关掉 FreeCAD。
- **`FREECAD_USER_HOME=<临时目录>` 的用户目录优先于安装目录** ⇒ 把新编译的
  `*.pyd`（连同 `Init.py`/`InitGui.py`/`Resources`，直接从安装目录复制即可，
  读被锁文件是允许的）放进 `<临时目录>\Mod\SWDTM\`，再用它启动，就能在**用户会话
  照常运行**的情况下验证新模块（实测日志：`module = <临时目录>\Mod\SWDTM\SWDTM.pyd`）。
- 反过来，`FreeCADCmd.exe --module-path <build目录>` **无效**（安装目录仍优先，
  实测新属性 `has_... = False`）—— 别用这条。

### 17.2 Gui 侧验证：本构建没有 Pivy，只能截图

- `import pivy` / `ViewObject.RootNode` / `ActiveView.getSceneGraph()` 都返回
  `No SWIG wrapped library loaded` ⇒ **Python 走不了 Coin 场景图**，没法直接数
  `SoText2`/`SoTranslation` 节点。改用 `ActiveView.saveImage(path, w, h, "White")`
  截图，再看图判断（例如"注记是否落在等高线上、条数是否被上限压住"）。
- ⚠️ **`saveImage()` 抓的是当前帧缓冲**：属性改完不强制重绘，后面几张会全是**纯白
  空帧**。正确姿势：改完属性 → `ActiveView.fitAll()`（强制相机/场景更新）+
  `FreeCADGui.updateGui()` + 少量 `sleep` + 再 `updateGui()`，然后 `saveImage()`。
  实测同一状态：不重绘的图 **~4.5 KB（纯白）**、正常渲染的图 **~15 KB** ⇒
  **截图文件大小本身就是一个可用的快检指标**（预期"有内容"却只有几 KB 就是空帧）。
- 无头（`FreeCADCmd.exe`）下 `import FreeCADGui` 会成功，但
  `FreeCADGui.ActiveDocument` 不存在 ⇒ 探针要按 `hasattr(FreeCADGui, "ActiveDocument")`
  分流，别直接访问。
- Gui 探针要自动结束：脚本写到固定输出文件，宿主轮询该文件出现结束标记后再
  `Stop-Process`（GUI 进程不会自己退出）。

### 17.3 用中文/非 ASCII 字符串前先测编码

`Base::Console().log()` 的**中文在 `FreeCADCmd` 重定向到文件时会显示成乱码**
（控制台代码页），看日志判 PASS/FAIL 时别被吓到 —— 断言结果看 ASCII 标记
（`[PASS]/[FAIL]/checks=N failures=M`）最稳。
