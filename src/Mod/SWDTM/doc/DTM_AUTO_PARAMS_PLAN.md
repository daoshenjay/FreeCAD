# DTM 建网参数自动取值方案（`MaxEdgeLength` / `ContourInterval`）

> 目标：**在数据源导入、建网之前**就把 `MaxEdgeLength` 与 `ContourInterval` 算好并写入属性，
> 让"数据换了单位、参数没跟着换"这类问题从根上消失。
> 本文是方案稿（未落地），§7 的默认值与开关语义需先确认。

---

## 1. 为什么必须"导入前"算

- `EdgeMethod = "Max Edge Length"` 的语义是**删除**最长边超过 `MaxEdgeLength` 的三角形
  （不是加密）；`ContourInterval` 决定等高线级别数。**两者都是绝对长度**，与数据尺度强相关。
- 实测（`matterhorn.xyz`，82,944 点，点间距约 211 m）：

| 数据尺度 | `MaxEdgeLength` | 相对点间距 | 耗时 | 三角形 | 边界边 | |
|---|---|---|---|---|---|---|
| ×1000（mm） | 100,000 | 0.47× | 11.7 s | 82,957 | **82,929** | ❌ 碎 |
| ×1000（mm） | 250,000 | 1.2× | 0.07 s | **164,738** | **1,148** | ✅ |
| ×1000（mm） | 1e8 | ≫ 间距 | 0.21 s | **164,738** | **1,148** | ✅ |
| ×1e6 | 2.5e5 / 5e5 | ≈1/1000 | 17.4 s | 82,946 | 82,940 | ❌ 碎 |

⇒ 阈值只要落到"点间距量级以下"就会把曲面删碎；固定默认值不可能适配所有数据。
⇒ 而间距/高差都是**导入时就能算出来的量**，所以取值必须在导入后、建网前完成。

---

## 2. 触发点与时序

三个入口共用同一个纯函数：

| 入口 | 位置 | 说明 |
|---|---|---|
| `FeatureDTM::loadXYZ(path)` | 读文件后、`buildTIN()` 前 | 预扫描已读入的 `pts` |
| `CmdSWDTMTextLayerDTM`（DWG 多图层） | 收集完点、**单位换算之后**、`buildTIN()` 前 | 用换算后的 mm 点，单位陷阱自动消失 |
| Python | `dtm.suggestBuildParams()`（只算）/ `dtm.applySuggestedBuildParams()`（写入） | 脚本/批处理可显式控制 |

```
读入 / 收集散点（已是 mm）
      │
      ├─→ 统计：spacing / relief / extent（O(N)，可采样）
      │
      ├─→ 取值：MaxEdgeLength = k_me × spacing
      │        ContourInterval = nice( max(relief / n_target, diag / 2000) )
      │
      ├─→ 写属性（每次导入打一行日志，含依据）
      │
      └─→ buildTIN()
```

**要点**：统计必须在**单位换算之后**做（拿到最终 mm 坐标），这样即使数据从米换成毫米，
推导出的两个参数会自动同步 1000 倍。

---

## 3. 统计量定义

```cpp
struct DTMParamStats {
    long   n = 0;
    double spacing = 0.0;      // 点间距估计（mm）
    double relief = 0.0;       // Z 高差 max-min（mm）
    double extentX = 0.0, extentY = 0.0, diag = 0.0;   // XY 范围与对角线（mm）
    bool   grid = false;       // 是否规则网格
    const char* spacingSource = "";   // medianNN / gridStep / bboxArea / breakline
};
```

### 3.1 spacing（点间距）

优先级从高到低（任一成功即返回，并在 `spacingSource` 里说明依据）：

1. **`medianNN`：最近邻距离的中位数**（主选）
   - 用均匀网格分桶（bucket ≈ diag/√N）做邻域查询，O(N)，重复点先按 1e-9 容差去重；
   - 稳健：不受稀疏区拉扯，能适应"走廊/双密度"等非均匀数据；
   - 规则网格上它恰好等于网格步长（无需额外判断）。
2. **`gridStep`（规则网格精确解）**：若 ≥90% 的相邻 `dx` 落在中位数的 ±5% 内，直接取
   `min(median_dx, median_dy)`。用于日志把间距报得更准（"规则网格，步长 211.0 m"）。
3. **`bboxArea`：`sqrt(extentX * extentY / N)`** —— 兜底（实测对 matterhorn 给出 210,979 mm，
   与真实 212 m 差 0.5%）。缺陷：对长条形/走廊数据会显著偏大，所以只兜底。
4. **`breakline`：只有断线没有散点时**，取所有折线段长的中位数（等高线建网场景）。
5. 都不成立（N<2 或全重合）→ **保持当前参数不变**，日志提示"数据太少，沿用现有参数"。

**采样**：`N > 200000` 时随机抽 200k 点只用于统计（建网仍用全量），保证统计耗时可控。

### 3.2 relief / extent

- `relief = zMax - zMin`（用全量点，O(N)）；
- `extentX/Y` 取 bbox；`diag = hypot(extentX, extentY)`。

---

## 4. 取值规则

### 4.1 `MaxEdgeLength`

```
maxEdge = k_me × spacing                        // k_me 默认 2.0
maxEdge = clamp(maxEdge, spacing, diag)         // 不小于间距，不超过幅面对角线
```

- **k_me = 2.0 的依据**：实测 0.47× 间距 ⇒ 曲面删碎，1.2× 间距 ⇒ 正常（间距估计误差 0.5%），
  取 2.0 留 1.7× 余量，同时保留"删掉个别超长边（数据空洞、凸包外沿）"的原始用途。
- 若 `maxEdge ≥ diag`（阈值对本数据不会触发）→ 属性写 `0`（不限）并日志说明；
  想彻底不参与边处理则用 `EdgeMethod = "None"`（保留给用户显式选择）。
- 语义提醒（写进日志）：本参数是"**删除**超长边三角形"，所以不能低于点间距。

### 4.2 `ContourInterval`

```
target  = relief / n_target                     // n_target 默认 30
floor   = diag / 2000                           // GIS 经验：等高线间距 ≥ 图幅/2000
interval = nice(max(target, floor))             // nice(): 1 / 2 / 2.5 / 5 × 10^k 取不小于值者
interval = clamp(interval, 1.0, relief / 2.0)   // 至少 1 mm；不超过半个高差
relief == 0 → 写 0（= 自动，保持现状）
```

- `n_target = 30` 的依据：matterhorn 高差 4138 m → 目标 138 m → nice 得 **100 m / 200 m**
  （≈ 41 / 21 级），符合山地地形常规；`diag/2000` = 43 m 不改变结论，只在极小高差的大幅面数据上起作用。

### 4.3 输出规模预估（导入前提示）

- 级别数 ≈ `relief / interval`；
- 等高线点数经验式：`≈ 级别数 × 2.2 × (diag / spacing)`（用实测标定：matterhorn 1.65 级 →
  10,512 点；对照可把系数写进常量表便于以后校准）；
- 超过阈值（如 `2e6` 点）时 `warning` 提示"等高线过密，建议放大间距或关掉 ShowContours"。

---

## 5. 常量与依据

| 常量 | 建议值 | 依据 |
|---|---|---|
| `k_me` | 2.0 | 实测 0.47× 碎 / 1.2× 正常 ⇒ 留 1.7× 余量 |
| `n_target` | 30 | 4.1 km 高差 → 138 m → nice 100/200 m ≈ 41/21 级 |
| `diag/2000` 下限 | — | 61 km 幅面 → 43 m（不改变山地结论） |
| 统计采样上限 | 200k 点 | 统计 O(N)，保证 ≤ 50 ms |
| 重复点容差 | bbox 的 1e-9 | 防重复点把 medianNN 拉成 0 |

> 建议把 `k_me` / `n_target` 以 **属性**（`AutoParamsMaxEdgeFactor` / `AutoParamsContourLevels`）
> 暴露，默认值即上表；高级用户可调，且随文档存档。

---

## 6. 实现落点

### 6.1 新文件 `App/DTMParams.h/.cpp`（纯函数，无库依赖，可单测）

```cpp
namespace SWDTM {
struct DTMParamStats { /* §3 */ };
DTMParamStats analysePoints(const std::vector<Base::Vector3d>& pts);

struct DTMParamSuggest { double maxEdgeLength = 0.0; double contourInterval = 0.0; };
DTMParamSuggest suggestParams(const DTMParamStats& s, double kMe = 2.0, double nTarget = 30.0);
}
```

不依赖 `BC_DTM_*`，可在 `tests/` 里直接对着合成数据断言（无需建网）。

### 6.2 接入点

| 文件 | 改动 |
|---|---|
| `App/FeatureDTM.h/.cpp` | 新增 `App::PropertyBool AutoBuildParams`（默认 **true**，属性只增不减）；`loadXYZ()` 在 `Points.setValues()` 之后、`buildTIN()` 之前调用 apply；`rebuildTINFromProperties()` 不重算（保持可复现） |
| `App/FeatureDTMPyImp.cpp` + `FeatureDTM.pyi` | `suggestBuildParams(points=None) -> dict`（只算不写）、`applySuggestedBuildParams(points=None) -> dict`（写入并回读）；返回 dict 含 `Spacing/Relief/Grid/MaxEdgeLength/ContourInterval/Basis` |
| `Gui/Command.cpp` | DWG 对话框加"自动计算建网参数"勾选框（初值取 `AutoBuildParams`）；命令日志追加推导依据 |
| 日志 | 每次导入必打一行（便于事后复盘）：`[SWDTM] auto params: spacing=211.0 mm (gridStep, n=82944, grid=1) relief=4138.1 -> MaxEdgeLength=422000 mm, ContourInterval=100000 mm` |

### 6.3 与既有实现的关系

- `buildTIN()` 里现有的"`MaxEdgeLength` 远小于估算点间距"的 `warning` **保留**：它现在退化为
  兜底（自动取值正常时不会触发），同时抓住手工改坏的场景；
- 该 warning 目前用 `sqrt(bboxArea/N)`，**建议同步改用 `analysePoints()`**，顺带修掉"走廊数据
  bbox 面积≈0 会误判"的问题。

---

## 7. 默认值与开关语义（需确认）

1. `AutoBuildParams` **默认 true**：导入即自动取值 —— 直接消除单位/尺度陷阱（推荐）。
2. 置 `false`：完全保留手工值，行为与今天一致（回退开关）。
3. 手工修改 `MaxEdgeLength`/`ContourInterval` **不改** `AutoBuildParams`；下次导入仍会重算，
   并在日志里写明"覆盖了手工值 xx"（可审计、不静默）。
4. 两个属性的**默认值不改**（`100000` / `2500`），旧 `.FCStd` 打开行为逐位不变。

---

## 8. 测试用例（合成数据，不依赖库）

| 用例 | 数据 | 期望 |
|---|---|---|
| 规则网格 | 12×12，步长 20000 | `spacing=20000`、`grid=1`；`MaxEdge=40000`；`Interval=nice(relief/30)` |
| 抖动网格 | 复用 `hill_points()` | `spacing ≈ 20000 ±5%` |
| 走廊（近 1D） | 沿 x 线状、宽 0 | 不崩；`spacing` 来自 `medianNN`；bbox 面积兜底不参与 |
| 双密度 | 一半密一半疏 | `spacing` 取中位数（不被稀疏区拉大） |
| 仅断线 | 只有折线 | `spacing` = 折线段长中位数 |
| 单点 / 空 | 1 个点 / 0 个点 | 参数不变 + 日志提示 |
| 平面 | z 全等 | `ContourInterval = 0`（auto） |
| 单位缩放 | 全部 ×1000 | 两个参数同步 ×1000（单位陷阱自动消失） |
| 极端 aspect | 61 km × 60 km，高差 4.1 km | `MaxEdge=422000`、`Interval=100000`（对齐 §1 实测最优值） |

---

## 9. 验收标准

1. `matterhorn.xyz ×1000`（原始米制文件不预乘也可，只要单位换算正确）：
   自动得到 `MaxEdgeLength ≈ 4.2e5`、`ContourInterval = 1e5`；建网 **≤ 0.5 s**、
   三角形 **164,738**、边界边 **1,148**（= 手工最优组合的实测值）。
2. 统计耗时 ≤ **50 ms**（82,944 点）。
3. `tests/test_dtm_api.py` 全绿（现有 175 项）+ §8 全部新用例。
4. 不改任何既有属性默认值 / 方法签名（遵守 `DTM_OPS_API_PLAN.md` 的 C1–C4）。

---

## 10. 风险与回退

| 风险 | 处置 |
|---|---|
| 假密集点（重复点、重复线顶点）把 `medianNN` 拉偏 | 先去重（容差 bbox×1e-9）再算 |
| 数据疏密差 10×（等高线生成的 TIN） | 取中位数，并在日志里附 P10/P90 供判断；必要时调 `k_me` |
| 自动值覆盖了用户精心调过的值 | 只在**导入时**覆盖 + 日志写明；`AutoBuildParams=false` 可完全关闭 |
| 统计拖慢导入 | 采样上限 200k 点 + 网格分桶 O(N)；实测目标 ≤ 50 ms |
| 结论依赖的经验常数（`k_me`/`n_target`/等高线点数系数）不适用 | 全部做成属性/常量表，按实际数据回归校准 |
