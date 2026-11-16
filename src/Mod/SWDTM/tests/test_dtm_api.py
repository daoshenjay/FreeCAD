# SPDX-License-Identifier: LGPL-2.1-or-later
r"""SWDTM 模块 Python API 自检脚本（无界面，可直接用 FreeCADCmd 运行）。

用法（在 FreeCAD 安装目录的 bin 下）::

    FreeCADCmd.exe <FreeCAD>\Mod\SWDTM\tests\run_dtm_api_test.py

（**不要**直接跑本文件：FreeCAD 处理命令行 `*.py` 时按模块 import（`loadModule`），
`__name__` 不是 `"__main__"`，自检会被静默跳过；启动器里的解释更详细。
本文件也带了 `_is_script_entry()` 兼容，但推荐用启动器。）

★ 单位约定（2026-10 起）—— 本脚本按"方法与属性各自的天然单位"书写：
  * SWDTM 的 **Python 方法接口**（buildTIN/drape/queryPoint/volumeToPlane/...）
    收发的坐标、长度、面积、体积一律用 **米制基本单位**：m / m^2 / m^3
    —— 所以本脚本的几何数据、调用参数与期望值**全部是米**，调用接口不做任何包装；
  * FreeCAD **属性**（Points/TINPoints/MaxEdgeLength/ContourInterval/...）与
    `.FCStd` 存档仍是内部 **毫米**（mm）—— 只在读写属性的边界处显式换算：
    `to_m()`（长度属性 mm -> m）、`to_m_vec()`（Vector 属性 mm -> m）、
    `to_mm_vec()`（米 -> 写属性用的 mm 坐标）、`as_mm()`（米 -> 属性的 mm 数值）。

脚本覆盖：
  * FeatureDTM 出厂默认值（不显示三角面 / 显示边界边线 / 等高线间距 2.5 m /
    不渲染贴图 / 建网方式 Max Edge Length + 100 m）
  * 方法接口单位约定（test_method_units：直接按米调用并核对属性换算）
  * buildTIN() / buildTIN(points) / buildTIN(points, breaklines) 三种调用形式
  * info() 统计快照、drape() 插值、queryPoint() 坡度属性
  * 等高线间距改变后重建、裁剪/挖孔/土方/断面/合并/坡度分析
  * loadXYZ() 文件载入
  * 保存/重新打开文档后参数与几何持久化（TIN 内存缓存不落盘）

退出码：0 = 全部通过，1 = 有检查项失败。
"""

import math
import os
import sys
import tempfile

import FreeCAD as App

try:
    import SWDTM  # noqa: F401  确保 SWDTM 模块（含 SWDTM::FeatureDTM 类型）已加载
except ImportError as exc:  # pragma: no cover - 环境问题时的兜底提示
    print("无法导入 SWDTM 模块：%s" % exc)
    sys.exit(2)

FAILURES = []
CHECKS = [0]  # 已执行的断言数（只用于最后的机器可读汇总）


def check(condition, message):
    """记录并打印一条断言结果。"""
    CHECKS[0] += 1
    print("[%s] %s" % ("PASS" if condition else "FAIL", message))
    if not condition:
        FAILURES.append(message)
    return bool(condition)


MM_PER_M = 1000.0  # 1 m = 1000 mm（FreeCAD 内部长度单位）


def to_m(value):
    """FreeCAD 长度属性 / 内部毫米值 -> 米（接口口径）。

    MaxEdgeLength / ContourInterval 是 App::PropertyLength（带单位），Python 侧读到的是
    Base::Quantity：`q - 100.0` 这类与纯数字的算术会抛 "Unit mismatch"，必须先取值。
    `getValueAs("mm")` 与用户单位方案无关（即使界面以米显示也得到 mm），再除 1000。
    普通数值属性（如 VectorList 的坐标分量）直接是 float，同样按 mm 解释。
    """
    if hasattr(value, "getValueAs"):
        return value.getValueAs("mm").Value / MM_PER_M
    return float(value) / MM_PER_M


def to_m_vec(v):
    """FreeCAD Vector 属性（mm）-> (x, y, z) 米。"""
    return (v.x / MM_PER_M, v.y / MM_PER_M, v.z / MM_PER_M)


def to_mm_vec(points_m):
    """米制点列表 -> 写 FreeCAD 属性用的 Base.Vector（mm）。"""
    return [App.Vector(x * MM_PER_M, y * MM_PER_M, z * MM_PER_M) for (x, y, z) in points_m]


def as_mm(length_m):
    """米 -> FreeCAD 长度属性的数值（属性赋值写纯数字时按 mm 解释）。"""
    return length_m * MM_PER_M


# ======================================================================
# 单位约定（2026-10 起）
# ----------------------------------------------------------------------
# SWDTM 的 **Python 方法接口**（buildTIN/drape/queryPoint/volumeToPlane/...）
# 收发的坐标、长度、面积、体积一律是 **米制基本单位**：m / m^2 / m^3。
# FreeCAD **属性**（Points、TINPoints、MaxEdgeLength、ContourInterval ...）
# 与 .FCStd 存档仍是内部 **毫米**（mm）。
#
# 所以本测试的"数据、调用参数、期望值"全部直接写**米**，调用接口不做包装；
# 只在读写属性这一侧用 to_m() / to_m_vec() / to_mm_vec() / as_mm() 显式换算。
# ======================================================================


def real_vertices(prop):
    """VectorList 属性里的**真实**顶点，**换算成米**（接口口径）。

    App::PropertyVectorList 注册时带的默认值让它长度恒 >= 1、值为 (0,0,0)。
    ⛔ 实测坑：没挖洞时 HolePoints 就是 1 个 (0,0,0)，照单全收会把大坐标数据的
    包围盒从 8.4 × 5.7 km 撑成 2.5e8 × 2.1e8 mm，建议值从 30 m 虚高到 1000 m。
    """
    pts = [to_m_vec(p) for p in prop]
    if len(pts) == 1 and pts[0] == (0.0, 0.0, 0.0):
        return []
    return pts


def suggest_max_edge(dtm):
    """C++ suggestMaxEdgeLength() 的 Python 镜像：5 × sqrt(bbox面积 / 顶点数)。

    **返回米**（与接口 suggestMaxEdgeLength() 同口径）。
    顶点数必须含 BreaklinePoints / HolePoints —— 库会把硬断线（等高线）顶点全部
    并入三角网，只数 Points 会把间距估大一个数量级（实测用户数据 54 m vs 6 m）；
    同时必须剔掉上面 real_vertices() 说的"属性默认值"。
    返回**未取整**的原始值，断言用区间比较，免得被 C++ std::round 与 Python round
    的进位差异（四舍五入 vs 银行家舍入）咬到。
    """
    pts = real_vertices(dtm.Points) + real_vertices(dtm.BreaklinePoints) + real_vertices(dtm.HolePoints)
    if len(pts) < 16:
        return 0.0
    xs = [p[0] for p in pts]
    ys = [p[1] for p in pts]
    area = (max(xs) - min(xs)) * (max(ys) - min(ys))
    if area <= 0.0:
        return 0.0
    return 5.0 * math.sqrt(area / len(pts))


def suggest_contour_interval(dtm):
    """C++ suggestContourInterval() 的 Python 镜像：高差/30 → 1/2/5 × 10^k 档。

    **返回米**（与接口 suggestContourInterval() 同口径）。
    与 C++ 侧 `autoContourInterval()`（等高线自动提取用的那套）是完全同一条规则；
    高差同样取自散点 + 断线顶点 + 挖孔顶点。
    """
    pts = (
        real_vertices(dtm.Points)
        + real_vertices(dtm.BreaklinePoints)
        + real_vertices(dtm.HolePoints)
    )
    if len(pts) < 16:
        return 0.0
    zs = [p[2] for p in pts]
    span = max(zs) - min(zs)
    if span <= 0.0:
        return 0.0
    c = span / 30.0
    mag = 10.0 ** math.floor(math.log10(c))
    n = c / mag
    return (1.0 if n < 1.5 else 2.0 if n < 3.5 else 5.0 if n < 7.5 else 10.0) * mag


def hill_points(n=12, spacing=20.0):
    """生成一个 12x12 的山丘散点网格，**单位：米**（带随机抖动避免共圆退化）。

    Z = 20 - 2e-3 * (dx^2 + dy^2)（dx/dy 按米），中心最高约 20 m、范围约 -4 m .. 20 m；
    等高线间距 2.5 m 时能得到若干条等高线。
    """
    points = []
    seed = 12345
    half = (n - 1) * spacing / 2.0
    for i in range(n):
        for j in range(n):
            seed = (seed * 1103515245 + 12345) % (2**32)
            jx = ((seed / 2**32) - 0.5) * 0.3 * spacing
            seed = (seed * 1103515245 + 12345) % (2**32)
            jy = ((seed / 2**32) - 0.5) * 0.3 * spacing
            x = i * spacing + jx
            y = j * spacing + jy
            dx = x - half
            dy = y - half
            points.append((x, y, 20.0 - 2.0e-3 * (dx * dx + dy * dy)))
    return points


def test_defaults(doc):
    """1. 出厂默认值。"""
    dtm = doc.addObject("SWDTM::FeatureDTM", "DTM")
    check(not dtm.ShowTriangles, "默认不显示三角面 (ShowTriangles=False)")
    check(bool(dtm.ShowEdges), "默认显示边界边线 (ShowEdges=True)")
    check(bool(dtm.ShowContours), "默认显示等高线 (ShowContours=True)")
    # 长度属性经 to_m() 取米（= 属性 mm / 1000）
    check(
        abs(to_m(dtm.ContourInterval) - 2.5) < 1e-9,
        "默认等高线间距 2.5 m (实际 %.4f m)" % to_m(dtm.ContourInterval),
    )
    check(
        dtm.EdgeMethod == "Max Edge Length",
        "默认 EdgeMethod='Max Edge Length' (实际 '%s')" % dtm.EdgeMethod,
    )
    check(
        abs(to_m(dtm.MaxEdgeLength) - 100.0) < 1e-9,
        "默认 MaxEdgeLength=100 m (实际 %.4f m)" % to_m(dtm.MaxEdgeLength),
    )
    # 还没有任何输入 ⇒ 估不出建议值（不给瞎猜的数），info() 里同样暴露这一项
    check(
        abs(float(dtm.suggestMaxEdgeLength())) < 1e-9
        and abs(float(dtm.info()["SuggestedMaxEdgeLength"])) < 1e-9,
        "无输入数据时建议 MaxEdgeLength = 0（估不出来）",
    )
    check(
        abs(float(dtm.suggestContourInterval())) < 1e-9
        and abs(float(dtm.info()["SuggestedContourInterval"])) < 1e-9,
        "无输入数据时建议 ContourInterval = 0（估不出来）",
    )
    check(not dtm.EnableTexture, "默认不渲染贴图材质 (EnableTexture=False)")
    check(not dtm.ShowSlopeLines, "默认不显示边坡线 (ShowSlopeLines=False)")
    check(not dtm.ShowContourLabels, "默认不显示等高线高程注记 (ShowContourLabels=False)")
    # 主/次等高线是**内置行为，不引入任何新属性**（用户口径 2026-09-22："不需要添加
    # 额外属性"）：计曲线间距恒为 5 × 有效间距、计曲线线宽加宽、注记只标计曲线。
    knob_free = [p for p in dtm.PropertiesList if "Index" in p or "Major" in p]
    check(
        knob_free == [],
        "主/次等高线不引入新属性（属性表里没有 Index/Major 类旋钮：%s）" % knob_free,
    )
    # 未建网时按属性值预告（还没提取过 ⇒ 有效间距 = ContourInterval = 2.5 m，
    # 主间距 = 5 × 2.5 = 12.5 m）；ContourInterval = 0（自动）且未提取时两者都是 0。
    # info() 的长度键按接口约定以 **m** 返回，直接比对。
    check(
        abs(dtm.info()["EffectiveContourInterval"] - 2.5) < 1e-9
        and abs(dtm.info()["MajorContourInterval"] - 12.5) < 1e-9,
        "未建网时按属性间距预告主/有效间距 (%.4g / %.4g m)"
        % (
            dtm.info()["EffectiveContourInterval"],
            dtm.info()["MajorContourInterval"],
        ),
    )
    check(not dtm.info()["HasTINCache"], "新建对象尚无 TIN 缓存")

    # 1b) MaxEdgeLength / ContourInterval 是**长度属性**（App::PropertyLength）：
    #     属性面板按用户单位方案带单位显示（2500 mm / 2.5 m …），也可直接按任何
    #     长度单位输入；**属性本身**始终按 FreeCAD 内部 mm 存放，而接口（含 info()）
    #     按米收发。
    #     ⚠️ Python 侧读到的是 Base.Quantity（不能与纯数字直接做算术），要米用
    #     to_m()（= getValueAs("mm").Value / 1000）或 info()["MaxEdgeLength"]。
    #     这里在"还没有任何 TIN 输入"时检查，改参数不会触发重建（安全）。
    for prop in ("MaxEdgeLength", "ContourInterval"):
        type_id = str(dtm.getTypeIdOfProperty(prop))
        check("Length" in type_id, "%s 是长度属性（带单位显示）: %s" % (prop, type_id))
    check(
        "mm" in str(dtm.MaxEdgeLength) and "mm" in str(dtm.ContourInterval),
        "属性值自带单位 (%s / %s)" % (dtm.MaxEdgeLength, dtm.ContourInterval),
    )
    dtm.MaxEdgeLength = "0.5 m"
    check(
        abs(to_m(dtm.MaxEdgeLength) - 0.5) < 1e-9,
        "MaxEdgeLength 接受带单位字符串 (0.5 m -> %.4f m)" % to_m(dtm.MaxEdgeLength),
    )
    dtm.MaxEdgeLength = as_mm(100.0)
    dtm.ContourInterval = "2.5 m"
    check(
        abs(to_m(dtm.ContourInterval) - 2.5) < 1e-9,
        "ContourInterval 接受带单位字符串 (2.5 m -> %.4f m)" % to_m(dtm.ContourInterval),
    )
    dtm.ContourInterval = as_mm(2.5)
    return dtm


def test_method_units(dtm, points):
    """1c. 方法接口单位约定：入参/返回一律 **m**（m^2 / m^3），属性与内部仍是 mm。

    本脚本的几何数据本来就是米，这里专门核对接口两侧的换算：
      * 米制坐标 -> Points 属性存的是毫米（×1000，读回时再除 1000）；
      * drape(x, y) 入参是米、返回 z 也是米（与 TINPoints 换算出的米一致）；
      * info() 的长度键按米返回，与长度属性换算后一致；
      * volumeToPlane() 的面积按 m^2、体积按 m^3 返回。
    """
    check(bool(dtm.buildTIN(points)), "buildTIN(米制坐标) 成功")
    stored = to_m_vec(dtm.Points[0])  # 属性是 mm -> 米
    check(
        abs(stored[0] - points[0][0]) < 1e-6 and abs(stored[2] - points[0][2]) < 1e-6,
        "米制入参经属性往返一致 (%.3f m -> 属性 %.3f mm -> %.3f m)"
        % (points[0][0], dtm.Points[0].x, stored[0]),
    )

    # drape：入参米、返回米；应与 TINPoints（属性 mm）换算出的米一致
    vertex = to_m_vec(dtm.TINPoints[len(dtm.TINPoints) // 2])
    z, flag = dtm.drape(vertex[0], vertex[1])
    check(flag >= 1, "drape(米制坐标) 命中 (drapeFlag=%d)" % flag)
    check(
        abs(z - vertex[2]) < 1e-3,
        "drape() 返回米（%.6f vs TINPoints %.6f m）" % (z, vertex[2]),
    )

    # info() 的长度键按米返回：与长度属性（用 to_m() 取米）一致。
    # 不写死数值 —— buildTIN() 传散点时会把仍为出厂默认的 MaxEdgeLength
    # 按数据自动适配（见 §2.4），具体值取决于数据。
    info = dtm.info()
    check(
        abs(info["ContourInterval"] - to_m(dtm.ContourInterval)) < 1e-9,
        "info()['ContourInterval'] 按米返回 (%.4g m，属性 %.4f m)"
        % (info["ContourInterval"], to_m(dtm.ContourInterval)),
    )
    check(
        abs(info["MaxEdgeLength"] - to_m(dtm.MaxEdgeLength)) < 1e-9,
        "info()['MaxEdgeLength'] 按米返回 (%.4g m，属性 %.4f m)"
        % (info["MaxEdgeLength"], to_m(dtm.MaxEdgeLength)),
    )

    # volumeToPlane：面积 m^2、体积 m^3
    pts_m = [to_m_vec(p) for p in dtm.TINPoints]
    zs = [p[2] for p in pts_m]
    vol = dtm.volumeToPlane(0.5 * (min(zs) + max(zs)))
    check(bool(vol["Ok"]), "volumeToPlane(米制高程) 成功")
    bbox_m2 = (max(p[0] for p in pts_m) - min(p[0] for p in pts_m)) * (
        max(p[1] for p in pts_m) - min(p[1] for p in pts_m)
    )
    check(
        0.0 < vol["Area"] < bbox_m2,
        "投影面积按 m^2 返回（%.4g < 包围盒 %.4g m^2）" % (vol["Area"], bbox_m2),
    )
    check(
        vol["Cut"] > 0.0 and vol["Fill"] > 0.0,
        "挖填方按 m^3 返回（挖 %.4g / 填 %.4g m^3）" % (vol["Cut"], vol["Fill"]),
    )


def test_build_and_info(dtm, points):
    """2. 写入散点后建网，检查输出属性。"""
    # 写属性：Points 是 FreeCAD 属性 => 毫米；接口调用则直接用米
    dtm.Points = to_mm_vec(points)
    check(bool(dtm.buildTIN()), "buildTIN()（用已保存的 Points 重建）成功")

    info = dtm.info()
    check(
        info["TINPoints"] >= len(points),
        "TIN 顶点数 %d >= 输入点数 %d" % (info["TINPoints"], len(points)),
    )
    check(info["Triangles"] > 0, "三角面数 %d > 0" % info["Triangles"])
    check(info["Edges"] > 0, "边界边数 %d > 0" % info["Edges"])
    check(info["ContourLines"] > 0, "等高线数 %d > 0（间距 2.5 m）" % info["ContourLines"])
    check(bool(info["HasTINCache"]), "建网后有 TIN 内存缓存")
    return info


def test_drape(dtm):
    """3. drape()/queryPoint() 插值查询（接口坐标/高程单位为 m）。"""
    # a) 取一个 TIN 顶点本身：插值结果必须与该顶点高程完全一致
    #    （TINPoints 是属性 => mm，换算成米后再喂给接口）
    vertex = to_m_vec(dtm.TINPoints[len(dtm.TINPoints) // 2])
    z, flag = dtm.drape(vertex[0], vertex[1])
    check(flag >= 1, "drape() 在 TIN 顶点上命中 (drapeFlag=%d)" % flag)
    check(
        abs(z - vertex[2]) < 1e-6,
        "drape() 在顶点处高程精确 (%.6f vs %.6f m)" % (z, vertex[2]),
    )

    # b) 网格中心：插值高程必须落在 TIN 高程范围内
    zs = [to_m_vec(p)[2] for p in dtm.TINPoints]
    zc, flagc = dtm.drape(110.0, 110.0)
    check(flagc >= 1, "drape() 中心点落在 TIN 内 (drapeFlag=%d)" % flagc)
    check(
        min(zs) - 1e-6 <= zc <= max(zs) + 1e-6,
        "drape() 中心高程 %.3f 落在 TIN 高程范围 [%.1f, %.1f] m" % (zc, min(zs), max(zs)),
    )

    # c) TIN 之外（-10000 m）：drapeFlag 应为 0
    _, flag_out = dtm.drape(-1.0e4, -1.0e4)
    check(flag_out == 0, "TIN 外查询 drapeFlag == 0 (实际 %d)" % flag_out)

    # d) queryPoint 与 drape 一致，并带坡度/坡向字段
    q = dtm.queryPoint(110.0, 110.0)
    check(q["DrapeFlag"] >= 1, "queryPoint() 落在 TIN 内 (DrapeFlag=%d)" % q["DrapeFlag"])
    check(
        abs(q["Z"] - zc) < 1e-6,
        "queryPoint().Z 与 drape() 一致 (%.3f m)" % q["Z"],
    )
    check("Slope" in q and "Aspect" in q, "queryPoint() 返回坡度/坡向字段")
    if q["DrapeFlag"] == 1:
        check(q["Slope"] >= 0.0, "三角形内部查询得到坡度 %.3f 度" % q["Slope"])


def test_contour_interval(dtm):
    """4. 修改等高线间距后重建：间距越小等高线越多。"""
    n_before = dtm.info()["ContourLines"]
    dtm.ContourInterval = as_mm(0.5)  # 属性按 mm 存 => 0.5 m
    check(bool(dtm.buildTIN()), "改间距后 buildTIN() 重建成功")
    n_after = dtm.info()["ContourLines"]
    check(
        n_after > n_before,
        "间距 2.5 -> 0.5 m，等高线数 %d -> %d" % (n_before, n_after),
    )
    # 还原默认间距，验证参数生效
    dtm.ContourInterval = as_mm(2.5)
    dtm.buildTIN()
    check(
        abs(dtm.info()["ContourInterval"] - 2.5) < 1e-9,
        "等高线间距可恢复为 2.5 m",
    )


def test_contour_labels(dtm):
    """4b. 等高线高程注记：**只有一个开关**，纯显示层，不改变任何几何。"""
    info0 = dtm.info()
    n_lines = info0["ContourLines"]
    check(n_lines > 0, "已有等高线可供注记 (%d 条)" % n_lines)
    check(not info0["ShowContourLabels"], "info() 报告注记默认关闭")

    # 注记由 Gui 侧的 ViewProviderDTM 用 SoText2 绘制，**只标计曲线**：每个计曲线级
    # **至少一处**（该级最长那条线的弧长中点，长度不设门槛；最高一级排到队首），
    # 文字是该级的名义高程（按首曲线间距取整）。无头 Cmd 下没有 Gui，这里只能验证
    # App 侧语义：开关可读写、info() 可见、且不动几何。
    dtm.ShowContourLabels = True
    info1 = dtm.info()
    check(info1["ShowContourLabels"], "注记开关可读写并经 info() 暴露")
    # 关键纪律：注记是**显示层**开关，不能参与建网、不能改变几何数据。
    check(
        info1["ContourLines"] == n_lines
        and info1["ContourPoints"] == info0["ContourPoints"]
        and info1["TINPoints"] == info0["TINPoints"]
        and info1["Triangles"] == info0["Triangles"],
        "注记开关不影响几何 (等高线 %d 条 / %d 点，三角面 %d)"
        % (info1["ContourLines"], info1["ContourPoints"], info1["Triangles"]),
    )
    check(
        bool(dtm.buildTIN()) and dtm.info()["Triangles"] == info0["Triangles"],
        "开着注记重建 TIN 结果一致（注记不参与建网）",
    )
    # 注记不需要任何额外参数：确认属性表里只有这一个注记属性（防止又长出一堆旋钮）
    label_props = [p for p in dtm.PropertiesList if "ContourLabel" in p]
    check(
        label_props == ["ShowContourLabels"],
        "注记只有 ShowContourLabels 一个属性 (%s)" % label_props,
    )
    dtm.ShowContourLabels = False


def test_index_contours(dtm):
    """4c. 计曲线（主等高线）：库没有主/次概念，SWDTM 按高程判定（笔记 §11.1）。"""
    info = dtm.info()
    n_lines = info["ContourLines"]
    check(n_lines > 0, "已有等高线可供主/次判定 (%d 条)" % n_lines)
    # 提取时用的是哪个间距（只读输出，接口按 m 返回）：ContourInterval 非 0 时等于它
    check(
        abs(info["EffectiveContourInterval"] - to_m(dtm.ContourInterval)) < 1e-9,
        "EffectiveContourInterval = 实际用的间距 (%.4g m)" % info["EffectiveContourInterval"],
    )
    # 主间距默认 = 5 × 有效间距（图式惯例：每 5 条首曲线一根计曲线）—— 全程按米
    minor = info["EffectiveContourInterval"]
    check(
        abs(info["MajorContourInterval"] - 5.0 * minor) < 1e-6,
        "主间距默认 = 5 x 有效间距 (%.4g m)" % info["MajorContourInterval"],
    )
    # isMajorContourLevel(z) 的高程入参单位是 m
    check(
        dtm.isMajorContourLevel(5.0 * minor) and not dtm.isMajorContourLevel(1.0 * minor),
        "5 倍高程是计曲线、1 倍不是",
    )
    # 容差 = 半个首曲线间距：偏半格以内算这一级，超出不算（宁可不标，也不凑邻线）
    check(
        dtm.isMajorContourLevel(5.0 * minor + 0.4 * minor)
        and not dtm.isMajorContourLevel(5.0 * minor + 0.6 * minor),
        "容差 = 半个首曲线间距（+0.4 格算、+0.6 格不算）",
    )

    # 例外：**数据最高一级也算计曲线**（最高一级往往不是主间距整数倍，按整数倍规则
    # 整幅图最高处一条计曲线都没有 —— 用户 2026-09-22："最高处等高线是没有加粗的"）
    zmax = max(to_m_vec(p)[2] for p in dtm.ContourPoints)  # 属性 mm -> 米
    top_level = round(zmax / minor) * minor
    check(
        dtm.isMajorContourLevel(top_level),
        "数据最高一级也算计曲线 (z=%.4g m，主间距 %.4g m)" % (top_level, 5.0 * minor),
    )
    check(
        not dtm.isMajorContourLevel(top_level + 0.6 * minor),
        "只多最高这一级：再往上偏 0.6 格仍不算计曲线",
    )

    # 主/次判定是**现算的**，不改几何、也不需要任何属性（用户口径："不需要添加额外属性"）
    before = (info["ContourLines"], info["ContourPoints"], info["Triangles"])
    check(
        dtm.isMajorContourLevel(5.0 * minor) and dtm.isMajorContourLevel(10.0 * minor),
        "5 倍、10 倍高程都是计曲线（恒 5 倍规则）",
    )
    check(
        (dtm.info()["ContourLines"], dtm.info()["ContourPoints"], dtm.info()["Triangles"])
        == before,
        "主/次判定不改几何（纯计算）",
    )
    check(
        [p for p in dtm.PropertiesList if "Index" in p or "Major" in p or "Highlight" in p] == [],
        "主/次相关没有任何属性开关（加宽与标注都是内置行为）",
    )


def test_breaklines(dtm, points):
    """5. buildTIN(points, breaklines)：散点 + 硬断线（等高线式约束），坐标单位为 m。"""
    line = []
    for i in range(-11, 12):
        x = 110.0 + i * 10.0
        if x < 0.0 or x > 220.0:
            continue
        dx = x - 110.0
        line.append((x, 110.0, 20.0 - 2.0e-3 * dx * dx))

    check(
        bool(dtm.buildTIN(points, [line])),
        "buildTIN(points, breaklines) 成功",
    )
    info = dtm.info()
    check(
        info["BreaklinePoints"] == len(line),
        "硬断线顶点写入属性 (%d == %d)" % (info["BreaklinePoints"], len(line)),
    )
    check(info["Triangles"] > 0, "带硬断线建网后三角面数 %d" % info["Triangles"])


def test_load_xyz(dtm, points, work_dir):
    """6. loadXYZ() 从文本文件载入并建网（文件内容未声明单位 => 按 mm 解释）。"""
    xyz_path = os.path.join(work_dir, "swdtm_hill.xyz")
    with open(xyz_path, "w") as handle:
        handle.write("# SWDTM API test points (x y z, mm)\n")
        for x, y, z in points:
            # 本脚本数据是米，文件默认按 mm 读 => 落盘时换算成 mm
            handle.write("%.6f %.6f %.6f\n" % (x * MM_PER_M, y * MM_PER_M, z * MM_PER_M))
        handle.write("\n; comment line\n")

    check(bool(dtm.loadXYZ(xyz_path)), "loadXYZ() 成功载入 %s" % os.path.basename(xyz_path))
    info = dtm.info()
    check(info["Points"] == len(points), "Points 属性被载入数据覆盖 (%d)" % info["Points"])
    check(info["TINPoints"] > 0, "loadXYZ() 后 TIN 顶点数 %d" % info["TINPoints"])
    z, flag = dtm.drape(110.0, 110.0)
    check(
        flag >= 1,
        "loadXYZ() 后 drape() 可用 (z=%.3f m, drapeFlag=%d)" % (z, flag),
    )


def test_layer_polylines(dtm):
    """1d. layerPolylines()：按图层从 DWG 线对象提取折线（返回坐标单位 m）。

    需要 SWDWG 模块（SWDWG::DWGLineGroup 提供 DWGSourceShape）与 Part；
    精简构建缺少任一者时跳过。
    """
    try:
        import Part  # noqa: F401
        import SWDWG  # noqa: F401
    except ImportError as exc:
        print("[SKIP] 缺少 SWDWG/Part（%s），跳过 layerPolylines() 测试" % exc)
        return

    ref = App.newDocument(unique_doc_name("SWDTM_layer_ref"))
    try:
        contour = ref.addObject("SWDWG::DWGLineGroup", "LG_Contour")
        contour.Layer = "CONTOUR"
        # 几何按 **mm** 存放 —— 与 DWG 导入出的 .fcstd 一致（FreeCAD 内部一律 mm）；
        # 接口按 mm 读，返回的米数 = 这里的数值 / 1000。
        contour.DWGSourceShape = Part.makePolygon(
            [
                App.Vector(0.0, 0.0, 0.0),
                App.Vector(10000.0, 0.0, 1000.0),
                App.Vector(20000.0, 0.0, 2000.0),
            ]
        )
        minor_group = ref.addObject("SWDWG::DWGLineGroup", "LG_Minor")
        minor_group.Layer = "MINOR"
        minor_group.DWGSourceShape = Part.makePolygon(
            [
                App.Vector(0.0, 5000.0, 500.0),
                App.Vector(15000.0, 5000.0, 1500.0),
                App.Vector(30000.0, 5000.0, 2500.0),
            ]
        )
        closed_group = ref.addObject("SWDWG::DWGLineGroup", "LG_Closed")
        closed_group.Layer = "CLOSED"
        closed_group.DWGSourceShape = Part.makePolygon(
            [
                App.Vector(0.0, 0.0, 0.0),
                App.Vector(10000.0, 0.0, 0.0),
                App.Vector(5000.0, 8000.0, 0.0),
                App.Vector(0.0, 0.0, 0.0),  # 显式闭合
            ]
        )

        # 模拟 SWDWG 的导入树 —— 现在用 App::Part 组织（不再是 Group）：
        #   DWG(Part) -> "图层: CONTOUR"(Part) -> LINE(Part) -> {contour, closed_group}
        #   DWG(Part) -> "图层: MINOR"(Part)   -> LINE(Part) -> {minor_group}
        root = ref.addObject("App::Part", "SWDWG_Root")
        root.Label = "DWG"

        def add_layer_part(parent, name, label):
            """建一个"图层: X" Part，其下再挂一个 kind Part，返回后者。"""
            layer_part = ref.addObject("App::Part", name)
            layer_part.Label = label
            parent.addObject(layer_part)
            kind_part = ref.addObject("App::Part", name + "_LINE")
            kind_part.Label = "线"
            layer_part.addObject(kind_part)
            return kind_part

        contour_kind = add_layer_part(root, "SWDWG_Layer_0", "图层: CONTOUR")
        contour_kind.addObject(contour)
        contour_kind.addObject(closed_group)
        minor_kind = add_layer_part(root, "SWDWG_Layer_1", "图层: MINOR")
        minor_kind.addObject(minor_group)

        # ---- 容器对象（SWDWG 现在按 App::Part 组织导入树）----
        # 图层 Part：递归取其下全部线对象（contour + closed_group）
        check(
            len(dtm.layerPolylines(contour_kind, ref)) == 2,
            "layerPolylines(图层 Part) 递归收集该容器下的折线（期望 2 条）",
        )
        check(
            len(dtm.layerPolylines(root, ref)) == 3,
            "layerPolylines(顶层 DWG Part) 收集整棵树（期望 3 条）",
        )
        check(
            len(dtm.layerPolylines("SWDWG_Layer_1", ref)) == 1,
            "container 也可传对象名（str）",
        )
        check(
            len(dtm.layerPolylines([contour_kind, "MINOR"], ref)) == 3,
            "容器对象与图层名可混用（期望 3 条）",
        )

        # 多图层合并：各图层结果追加到同一数组，顺序与入参一致
        # （属性是 mm，接口返回米 => 10000 mm -> 10 m）
        lines = dtm.layerPolylines(["CONTOUR", "MINOR"], ref)
        check(len(lines) == 2, "多图层合并提取到 %d 条折线（期望 2）" % len(lines))
        if len(lines) == 2:
            check(
                len(lines[0]) == 3 and len(lines[1]) == 3,
                "每条折线 3 个顶点（%d / %d）" % (len(lines[0]), len(lines[1])),
            )
            head = lines[0][0]
            check(
                abs(head[0]) < 1e-9 and abs(head[1]) < 1e-9 and abs(head[2]) < 1e-9,
                "坐标按米返回（%.4f, %.4f, %.4f）" % head,
            )
            second = lines[0][1]
            check(
                abs(second[0] - 10.0) < 1e-9 and abs(second[2] - 1.0) < 1e-9,
                "内部 mm 自动换算为米（10000 mm -> %.4f m，1000 mm -> %.4f m）"
                % (second[0], second[2]),
            )
            tail = lines[1][2]
            check(
                abs(tail[0] - 30.0) < 1e-9
                and abs(tail[1] - 5.0) < 1e-9
                and abs(tail[2] - 2.5) < 1e-9,
                "第二条折线末点坐标正确（%.4f, %.4f, %.4f）" % tail,
            )

        # 闭环：串链后不重复首点（4 个输入点 -> 3 点折线）
        loop = dtm.layerPolylines("CLOSED", ref)
        check(
            len(loop) == 1 and len(loop[0]) == 3,
            "闭环不重复首点（%d 条 / %d 点，期望 1 / 3）"
            % (len(loop), len(loop[0]) if loop else -1),
        )

        # layers 传单个图层名；document 传文档名
        check(
            len(dtm.layerPolylines("CONTOUR", ref)) == 1,
            "layers 传单个图层名（str）也支持",
        )
        check(
            len(dtm.layerPolylines("CONTOUR", ref.Name)) == 1,
            "document 也可传文档名（%s）" % ref.Name,
        )
        # 省略 document：默认扫描本对象所在文档（DTM 文档里没有 DWG 线对象 -> 空）
        check(
            dtm.layerPolylines("CONTOUR") == [],
            "省略 document 时扫描 DTM 所在文档（此处无该图层 -> 空）",
        )

        # 空结果与错误分支
        check(dtm.layerPolylines("NO_SUCH_LAYER", ref) == [], "不存在的图层返回空列表")
        try:
            dtm.layerPolylines("CONTOUR", "NoSuchDocument")
        except ValueError:
            check(True, "未知文档抛 ValueError")
        else:
            check(False, "未知文档应抛 ValueError")
        try:
            dtm.layerPolylines([1], ref)
        except TypeError:
            check(True, "layers 序列里含非字符串时抛 TypeError")
        else:
            check(False, "layers 含非字符串项应抛 TypeError")

        # 集成：提取到的折线可直接作为硬断线建网
        probe = ref.addObject("SWDTM::FeatureDTM", "DTM_layer_probe")
        try:
            pts = [(0.0, 0.0, 0.0), (20.0, 0.0, 2.0), (0.0, 20.0, 1.0), (20.0, 20.0, 3.0)]
            check(
                bool(probe.buildTIN(pts, lines)),
                "提取到的折线可作为 buildTIN(points, breaklines) 的硬断线",
            )
            check(
                probe.info()["BreaklinePoints"] == 6,
                "硬断线顶点写入属性（%d，期望 6）" % probe.info()["BreaklinePoints"],
            )
        finally:
            ref.removeObject(probe.Name)
    finally:
        App.closeDocument(ref.Name)


def test_load_xyz_units(dtm, points, work_dir):
    """6b. loadXYZ() 识别文件头声明的单位并在**读入时**换算（不引入 scale 属性）。"""
    # 米制文件：数值就是本脚本的米制数据，文件头按约定声明 "xyz meter"
    meter_path = os.path.join(work_dir, "swdtm_hill_meter.xyz")
    with open(meter_path, "w") as handle:
        handle.write("# SWDTM unit test -> xyz meter, center=(0,0)\n")
        for x, y, z in points:
            handle.write("%.9f %.9f %.9f\n" % (x, y, z))

    # 先回到出厂默认参数，才能验证"导入时自动适配 MaxEdgeLength / 单位换算 Interval"
    dtm.MaxEdgeLength = as_mm(100.0)
    dtm.ContourInterval = as_mm(2.5)
    check(bool(dtm.loadXYZ(meter_path)), "loadXYZ() 载入米制文件（文件头 xyz meter）成功")
    loaded = to_m_vec(dtm.Points[0])  # 属性 mm -> 米
    check(
        abs(loaded[0] - points[0][0]) < 1e-6 and abs(loaded[2] - points[0][2]) < 1e-6,
        "米制坐标读入时 x1000 换算为 mm (文件 %.3f m -> Points 属性 %.3f mm -> %.3f m)"
        % (points[0][0], dtm.Points[0].x, loaded[0]),
    )
    # MaxEdgeLength：出厂默认值不再"×1000"，而是按**换算后的实际数据**自动适配
    # （判据是数据本身，不是比例；这同时补上"单位下拉只换坐标不换参数"的缺口）
    raw = suggest_max_edge(dtm)       # 米（镜像：属性 mm -> 米 后计算）
    fitted = to_m(dtm.MaxEdgeLength)  # 属性 mm -> 米
    check(
        raw > 0.0 and 0.89 * raw <= fitted <= 1.11 * raw,
        "米制导入后 MaxEdgeLength 按数据自动适配 (%.4g m ≈ 5 × 间距 %.4g m)"
        % (fitted, raw / 5.0),
    )
    # ContourInterval：同样是"按数据"而不是"随单位 ×1000"—— 老规则会得到 2500 m，
    # 在几百米高差的地形上一条等高线都不出（用户实测就是这个现象）
    raw_interval = suggest_contour_interval(dtm)
    fitted_interval = to_m(dtm.ContourInterval)
    check(
        raw_interval > 0.0 and abs(fitted_interval - raw_interval) < 1e-9,
        "米制导入后 ContourInterval 按数据高差适配 (%.4g m = 高差/30 取档)"
        % fitted_interval,
    )
    check(
        fitted_interval < 2500.0,
        "不再出现 2.5 m x 1000 = 2500 m 的间距（实际 %.4g m）" % fitted_interval,
    )
    # 用户自己设过（非出厂默认）⇒ 导入既不覆盖、也不再跟着单位缩放
    dtm.MaxEdgeLength = as_mm(12.345)
    dtm.ContourInterval = as_mm(0.777)
    check(bool(dtm.loadXYZ(meter_path)), "重复载入同一米制文件成功")
    check(
        abs(to_m(dtm.MaxEdgeLength) - 12.345) < 1e-6
        and abs(to_m(dtm.ContourInterval) - 0.777) < 1e-6,
        "用户设过的值不被导入覆盖 (MaxEdge=%.4g m, Interval=%.4g m)"
        % (to_m(dtm.MaxEdgeLength), to_m(dtm.ContourInterval)),
    )

    # 没有单位声明（或声明得认不出来）：按 mm 读，不做换算
    plain_path = os.path.join(work_dir, "swdtm_hill_plain.xyz")
    with open(plain_path, "w") as handle:
        handle.write("# no unit declared here\n")
        for x, y, z in points:
            handle.write("%.6f %.6f %.6f\n" % (x * MM_PER_M, y * MM_PER_M, z * MM_PER_M))
    check(bool(dtm.loadXYZ(plain_path)), "loadXYZ() 载入未声明单位的文件成功")
    check(
        abs(to_m_vec(dtm.Points[0])[0] - points[0][0]) < 1e-6,
        "未声明单位时按 mm 读、不换算 (Points[0].x=%.3f mm)" % dtm.Points[0].x,
    )

    # 还原出厂默认 + 重建，避免影响后续用例
    dtm.MaxEdgeLength = as_mm(100.0)
    dtm.ContourInterval = as_mm(2.5)
    dtm.buildTIN()


def test_auto_fit_max_edge_length(dtm, points, work_dir):
    """6c. 按当前输入数据估一个合理的 MaxEdgeLength（导入路径会自动采用）。"""
    del work_dir  # 本用例不需要临时目录
    # 散点 + 硬断线：顶点数必须把**断线顶点**算进去（库会把它们全部并入三角网，
    # 只数 Points 会把间距估大一个数量级 —— 实测用户数据 54 m vs 6 m）。
    dtm.MaxEdgeLength = as_mm(100.0)
    check(
        bool(dtm.buildTIN(points, [[(0, 0, 0), (100.0, 0, 20.0), (200.0, 0, 40.0)]])),
        "带硬断线建网成功（供建议值用例）",
    )
    raw = suggest_max_edge(dtm)              # 米（镜像）
    got = float(dtm.suggestMaxEdgeLength())  # 接口按 m 返回
    check(
        raw > 0.0 and 0.89 * raw <= got <= 1.11 * raw,
        "suggestMaxEdgeLength() = 5 × 估算间距 (%.4g m vs %.4g m)" % (got, raw),
    )
    check(
        abs(float(dtm.info()["SuggestedMaxEdgeLength"]) - got) < 1e-9,
        "info()['SuggestedMaxEdgeLength'] 与 suggestMaxEdgeLength() 一致 (%.4g m)" % got,
    )

    # 只计算、不写属性：调用它不能动 MaxEdgeLength
    before = to_m(dtm.MaxEdgeLength)
    dtm.suggestMaxEdgeLength()
    check(
        abs(to_m(dtm.MaxEdgeLength) - before) < 1e-9,
        "suggestMaxEdgeLength() 只计算、不写属性 (MaxEdgeLength 仍 %.4g m)" % before,
    )

    # 数据不足（< 16 顶点）：返回 0，绝不瞎猜
    small = dtm.Document.addObject("SWDTM::FeatureDTM", "DTM_Small")
    small.Points = to_mm_vec([(0.0, 0.0, 0.0), (1.0, 0.0, 0.0), (0.0, 1.0, 0.0)])
    check(
        abs(float(small.suggestMaxEdgeLength())) < 1e-9,
        "顶点太少时建议值 0（不猜）",
    )
    dtm.Document.removeObject("DTM_Small")

    # ⛔ 回归：没设 HolePoints / BreaklinePoints 时它们是"长度为 1 的 (0,0,0)"默认值，
    #    绝不能被当成顶点参与包围盒 —— 工程数据常带 250 km 量级的绝对坐标，被原点
    #    一撑就会把建议值抬到"等于不生效"（实测用户文档 30 m -> 1000 m）。
    far = dtm.Document.addObject("SWDTM::FeatureDTM", "DTM_Far")
    far.Points = to_mm_vec([(2.4e5 + i, 2.0e5 + (i % 40), 0.1 * i) for i in range(60)])
    far_suggest = float(far.suggestMaxEdgeLength())  # 米
    far_raw = suggest_max_edge(far)                  # 米
    check(
        far_raw > 0.0 and 0.89 * far_raw <= far_suggest <= 1.11 * far_raw,
        "未设孔洞/断线时属性默认值不参与包围盒 (建议 %.4g m / 期望 %.4g m)"
        % (far_suggest, far_raw),
    )
    check(
        far_suggest < 0.01 * 2.0e5,
        "大坐标数据不被默认原点撑大 (建议 %.4g m 远小于坐标量级 %.4g m)"
        % (far_suggest, 2.0e5),
    )
    dtm.Document.removeObject("DTM_Far")

    # 按建议值重建：必须仍能建出网格（阈值不会把三角网删碎）——这是这个功能的关键
    # 风险点：阈值太低会把整个曲面删成碎片（笔记 §14.14 实测）。
    dtm.MaxEdgeLength = as_mm(got)  # got 是米 -> 属性 mm
    check(bool(dtm.buildTIN()), "按建议值重建成功 (MaxEdgeLength=%.4g m)" % got)
    tri_fitted = dtm.info()["Triangles"]
    edge_fitted = dtm.info()["Edges"]
    dtm.MaxEdgeLength = as_mm(100.0)
    dtm.buildTIN()
    tri_default = dtm.info()["Triangles"]
    check(
        tri_fitted > 0 and tri_fitted >= 0.5 * tri_default,
        "建议值下三角面 %d（默认 100 m 下 %d）-> 没有把网格删碎 (边界边 %d)"
        % (tri_fitted, tri_default, edge_fitted),
    )

    # 收尾：必须清掉本用例写入的硬断线并重建 —— 断线会一直留在 BreaklinePoints 里
    # 参与后续用例的三角化（实测后遗症：后续"两曲面体积 = 面积 × 10 m"用例因两侧
    # 三角网不一致而差 2.8%）。同时也把 MaxEdgeLength 还原成出厂默认。
    dtm.BreaklinePoints = []
    dtm.Breaklines = []
    dtm.MaxEdgeLength = as_mm(100.0)
    check(bool(dtm.buildTIN()), "收尾：清掉硬断线并按出厂默认重建成功")


def test_auto_fit_contour_interval(dtm, points, work_dir):
    """6d. 等高线间距随**数据高差**适配（不再随坐标单位 ×1000 变成 2500 m）。"""
    del work_dir  # 本用例不需要临时目录
    dtm.MaxEdgeLength = as_mm(100.0)
    dtm.ContourInterval = as_mm(2.5)
    check(bool(dtm.buildTIN(points)), "重建成功（供间距建议用例）")

    expected = suggest_contour_interval(dtm)  # 米（镜像）
    got = float(dtm.suggestContourInterval())  # 接口按 m 返回
    check(
        expected > 0.0 and abs(got - expected) < 1e-9,
        "suggestContourInterval() = 高差/30 取 1/2/5 档 (%.4g m vs %.4g m)" % (got, expected),
    )
    check(
        abs(float(dtm.info()["SuggestedContourInterval"]) - got) < 1e-9,
        "info()['SuggestedContourInterval'] 与 suggestContourInterval() 一致 (%.4g m)" % got,
    )

    before = to_m(dtm.ContourInterval)
    dtm.suggestContourInterval()
    check(
        abs(to_m(dtm.ContourInterval) - before) < 1e-9,
        "suggestContourInterval() 只计算、不写属性 (ContourInterval 仍 %.4g m)" % before,
    )

    # 纯平面：没有高差 ⇒ 建议值 0（不猜）
    flat = dtm.Document.addObject("SWDTM::FeatureDTM", "DTM_Flat")
    flat.Points = to_mm_vec([(float(i), float(i % 7), 0.0) for i in range(40)])
    check(
        abs(float(flat.suggestContourInterval())) < 1e-9,
        "纯平面（高差 0）建议值 0（不猜）",
    )
    dtm.Document.removeObject("DTM_Flat")

    # 应用建议间距：等高线数应落在合理量级（不是 0 条、也不是几十万条）
    dtm.ContourInterval = as_mm(got)  # got 是米 -> 属性 mm
    check(bool(dtm.buildTIN()), "按建议间距重建成功 (ContourInterval=%.4g m)" % got)
    n_lines = dtm.info()["ContourLines"]
    n_points = dtm.info()["ContourPoints"]
    check(
        n_lines > 0,
        "建议间距下出等高线 %d 条 / %d 点" % (n_lines, n_points),
    )

    # 收尾：还原出厂默认，避免影响后续用例
    dtm.MaxEdgeLength = as_mm(100.0)
    dtm.ContourInterval = as_mm(2.5)
    check(bool(dtm.buildTIN()), "收尾：还原出厂默认并重建成功")


def point_in_polygon(x, y, poly):
    """射线法判断点是否在多边形内（poly 为 [(x, y), ...] 闭合或未闭合序列）。"""
    inside = False
    n = len(poly)
    for i in range(n):
        x1, y1 = poly[i]
        x2, y2 = poly[(i + 1) % n]
        if (y1 > y) != (y2 > y):
            if x < x1 + (y - y1) * (x2 - x1) / (y2 - y1):
                inside = not inside
    return inside


def test_clip_and_volume(dtm, points):
    """8. 对象层裁剪/挖孔/体积：clipToPolygon / cutHole / volumeToPlane。

    这三者都直接在缓存的 TIN 上操作（不重建三角网），因此必须先 buildTIN()。
    几何语义按库内部约定：keepInside=True -> DTM_EXTERNAL（保留内部），
    cutHole -> DTM_INTERNAL（保留外部、内部变 void）。
    接口坐标/高程入参为 m，返回面积 m^2、体积 m^3。
    """
    # 干净起点：清掉此前测试留下的孔洞，用同一批散点重建
    dtm.clearHoles()
    check(bool(dtm.buildTIN(points)), "裁剪/体积测试：buildTIN() 成功")
    base_tris = dtm.info()["Triangles"]
    zs = [to_m_vec(p)[2] for p in dtm.TINPoints]  # TINPoints 属性 mm -> 米
    z_min, z_max = min(zs), max(zs)
    mid_z = (z_min + z_max) / 2.0
    # points 是 (x, y, z) 元组序列（hill_points 的格式，单位米）
    cx = sum(p[0] for p in points) / len(points)
    cy = sum(p[1] for p in points) / len(points)

    # ---- volumeToPlane（设计高程入参 m；返回体积 m^3 / 面积 m^2）
    vol = dtm.volumeToPlane(mid_z)
    check(bool(vol["Ok"]), "volumeToPlane() 成功")
    check(
        vol["Cut"] > 0.0 and vol["Fill"] > 0.0,
        "中位高程处挖填方均 > 0（挖 %.4e / 填 %.4e m^3）" % (vol["Cut"], vol["Fill"]),
    )
    check(vol["Area"] > 0.0, "投影面积 > 0（%.4e m^2）" % vol["Area"])
    check(
        abs(vol["Balance"]) <= vol["Cut"] + vol["Fill"],
        "挖填差在合理范围（%.4e m^3）" % vol["Balance"],
    )
    # 设计面在整个曲面下方 1 m：曲面全部高于设计面 -> 全部是挖方（无填方）
    vol_low = dtm.volumeToPlane(z_min - 1.0)
    check(
        vol_low["Fill"] <= 1e-6 and vol_low["Cut"] > 0.0,
        "设计面低于曲面 -> 只有挖方（挖 %.4e / 填 %.4e m^3）"
        % (vol_low["Cut"], vol_low["Fill"]),
    )
    # 设计面在整个曲面上方 1 m：曲面全部低于设计面 -> 全部是填方（无挖方）
    vol_high = dtm.volumeToPlane(z_max + 1.0)
    check(
        vol_high["Cut"] <= 1e-6 and vol_high["Fill"] > 0.0,
        "设计面高于曲面 -> 只有填方（挖 %.4e / 填 %.4e m^3）"
        % (vol_high["Cut"], vol_high["Fill"]),
    )

    # ---- clipToPolygon(keepInside=True)：只保留中心正方形（40 m × 40 m）
    half = 40.0
    square = [
        (cx - half, cy - half, 0.0),
        (cx + half, cy - half, 0.0),
        (cx + half, cy + half, 0.0),
        (cx - half, cy + half, 0.0),
    ]
    check(bool(dtm.clipToPolygon(square, True)), "clipToPolygon(keepInside=True) 成功")
    tris_in = dtm.info()["Triangles"]
    check(
        0 < tris_in < base_tris,
        "只保留内部后三角形减少（%d -> %d）" % (base_tris, tris_in),
    )
    _z, flag_in = dtm.drape(cx, cy)
    check(flag_in in (1, 3), "保留区域内仍可查询（drapeFlag=%d）" % flag_in)
    _z, flag_out = dtm.drape(cx - half - 20.0, cy)
    check(flag_out == 0, "保留区域外查询返回 0（实际 %d）" % flag_out)

    # ---- cutHole：在保留下来的曲面上再挖掉一块（10 m × 10 m，内部变 void）
    hole_square = [
        (cx - 10.0, cy - 10.0, 0.0),
        (cx + 10.0, cy - 10.0, 0.0),
        (cx + 10.0, cy + 10.0, 0.0),
        (cx - 10.0, cy + 10.0, 0.0),
    ]
    check(bool(dtm.cutHole(hole_square)), "cutHole() 成功")
    _z, flag_hole = dtm.drape(cx, cy)
    check(flag_hole == 2, "挖孔中心 drapeFlag == 2（void 内，实际 %d）" % flag_hole)
    check(
        len(dtm.voids()) >= 1,
        "挖孔后提取到孔洞边界（%d 条）" % len(dtm.voids()),
    )

    # ---- 收尾：恢复干净状态，避免影响后续测试
    dtm.clearHoles()
    check(bool(dtm.buildTIN(points)), "收尾 rebuild 成功")
    check(
        dtm.info()["Triangles"] == base_tris,
        "收尾后三角形数恢复（%d == %d）" % (dtm.info()["Triangles"], base_tris),
    )


def test_volume_surface_and_section(dtm, points):
    """9. 两曲面挖填方 / 折线贴合 / 库侧统计。

    设计面用"同一批点整体抬高 10 m"的第二个 DTM：同一三角网、纯竖向平移，
    因此体积应精确等于 面积 × 10 m，可同时锁定库的极性（地面在下方 ⇒ 全填方）。
    """
    doc = dtm.Document
    dtm.clearHoles()
    check(bool(dtm.buildTIN(points)), "两曲面/断面测试：buildTIN() 成功")
    base_tris = dtm.info()["Triangles"]

    # ---- volumeToSurface：设计面整体抬高 10 m（数据本来就是米）
    design = doc.addObject("SWDTM::FeatureDTM", "DTM_design")
    try:
        raised = [(p[0], p[1], p[2] + 10.0) for p in points]
        check(bool(design.buildTIN(raised)), "设计面 buildTIN() 成功")
        vol = dtm.volumeToSurface(design)
        check(bool(vol["Ok"]), "volumeToSurface() 成功")
        check(
            vol["Fill"] > 0.0 and abs(vol["Cut"]) <= 1e-6,
            "设计面高于地面 -> 全填方（挖 %.4e / 填 %.4e m^3）" % (vol["Cut"], vol["Fill"]),
        )
        # 接口返回面积 m^2、体积 m^3：填方应 = 投影面积 × 10 m
        expect = vol["Area"] * 10.0
        check(
            abs(vol["Fill"] - expect) <= 0.01 * expect,
            "填方 = 面积 × 10 m（%.4e vs %.4e m^3）" % (vol["Fill"], expect),
        )
        check(
            abs(vol["Balance"] - (vol["Cut"] - vol["Fill"])) <= 1e-6 * max(1.0, vol["Fill"]),
            "Balance = Cut - Fill（%.4e m^3）" % vol["Balance"],
        )
    finally:
        doc.removeObject(design.Name)

    # 与自身比 -> 体积为 0（同一曲面）
    vol_same = dtm.volumeToSurface(dtm)
    check(
        bool(vol_same["Ok"])
        and abs(vol_same["Cut"]) + abs(vol_same["Fill"]) <= 1e-6 * max(1.0, vol_same["Area"]),
        "与自身曲面比 -> 体积为 0（挖 %.4e / 填 %.4e m^3）"
        % (vol_same["Cut"], vol_same["Fill"]),
    )

    # ---- drapeLine：沿对角线的断面（TINPoints 属性 mm -> 米后参与构造）
    pts_m = [to_m_vec(p) for p in dtm.TINPoints]
    x0, x1 = min(p[0] for p in pts_m), max(p[0] for p in pts_m)
    y0, y1 = min(p[1] for p in pts_m), max(p[1] for p in pts_m)
    line = [
        (x0 + 0.1 * (x1 - x0), y0 + 0.1 * (y1 - y0), 0.0),
        (x0 + 0.5 * (x1 - x0), y0 + 0.5 * (y1 - y0), 0.0),
        (x0 + 0.9 * (x1 - x0), y0 + 0.9 * (y1 - y0), 0.0),
    ]
    section = dtm.drapeLine(line)
    check(len(section) > 3, "drapeLine() 返回断面采样点（%d 个）" % len(section))
    check(all(len(item) == 4 for item in section), "每个采样点为 (x, y, z, drapeType)")
    inner = [item[2] for item in section if item[3] in (1, 2, 3, 5, 6)]
    if inner:
        check(
            (max(inner) - min(inner)) > 1.0e-3,
            "断面高程有起伏（%.4f .. %.4f m）" % (min(inner), max(inner)),
        )
    else:
        check(False, "断面里没有落在 TIN 上的采样点")
    z_mid, flag_mid = dtm.drape(line[1][0], line[1][1])
    nearest = min(
        section,
        key=lambda it: abs(it[0] - line[1][0]) + abs(it[1] - line[1][1]),
    )
    check(
        abs(nearest[2] - z_mid) < 1.0e-3,
        "断面中段 z 与 drape() 一致（%.6f vs %.6f m）" % (nearest[2], z_mid),
    )

    # ---- stats()：库侧统计
    st = dtm.stats()
    check(
        bool(st["Ok"]) and st["Points"] >= len(points),
        "stats() 库侧点数 %d >= 输入点数 %d" % (st["Points"], len(points)),
    )
    check(
        abs(st["Triangles"] - base_tris) <= 8,
        "stats() 三角形 %d 与属性口径 %d 接近（差异为 void 三角形）"
        % (st["Triangles"], base_tris),
    )

    # 收尾：恢复干净状态
    dtm.clearHoles()
    check(bool(dtm.buildTIN(points)), "两曲面/断面测试收尾 rebuild 成功")


def test_merge(dtm, points):
    """10. 合并：把沿 X 平移 +2000 的第二块 DTM 并进来。

    实测（实验 F）：库只就地改写第 1 个参数，第 2 个源不被修改 →
    本方法内部先克隆本对象缓存再合并，因此源对象可复用、失败也不影响现有数据。
    """
    doc = dtm.Document
    dtm.clearHoles()
    check(bool(dtm.buildTIN(points)), "合并测试：buildTIN() 成功")
    base_pts = dtm.info()["TINPoints"]
    base_tris = dtm.info()["Triangles"]

    other = doc.addObject("SWDTM::FeatureDTM", "DTM_merge_src")
    try:
        shifted = [(p[0] + 2.0, p[1], p[2]) for p in points]  # 沿 X 平移 2 m
        check(bool(other.buildTIN(shifted)), "第二块地形 buildTIN() 成功")
        src_verts = [(v.x, v.y, v.z) for v in other.TINPoints]
        src_tris = len(other.Triangles)

        check(bool(dtm.mergeTIN(other)), "mergeTIN(other) 成功（自动判定 internalFlag）")
        info = dtm.info()
        check(
            info["TINPoints"] > base_pts,
            "合并后顶点数增加（%d -> %d）" % (base_pts, info["TINPoints"]),
        )
        check(
            info["Triangles"] > base_tris,
            "合并后三角形数增加（%d -> %d）" % (base_tris, info["Triangles"]),
        )

        src_verts_after = [(v.x, v.y, v.z) for v in other.TINPoints]
        check(
            src_verts_after == src_verts and len(other.Triangles) == src_tris,
            "源对象（other）的顶点/三角形未被修改",
        )

        # 只在第二块地形覆盖的位置也应能查询到 → 两块确实并起来了
        others_m = [to_m_vec(v) for v in other.TINPoints]
        far_x = max(p[0] for p in others_m) - 1.0  # 内缩 1 m
        mid_y = sum(p[1] for p in others_m) / len(others_m)
        _z, flag_far = dtm.drape(far_x, mid_y)
        check(
            flag_far in (1, 3),
            "只有第二块覆盖的位置也可查询（%.1f,%.1f -> drapeFlag=%d）"
            % (far_x, mid_y, flag_far),
        )
    finally:
        doc.removeObject(other.Name)

    dtm.clearHoles()
    check(bool(dtm.buildTIN(points)), "合并测试收尾 rebuild 成功")
    check(
        dtm.info()["Triangles"] == base_tris,
        "收尾后三角形数恢复（%d == %d）" % (dtm.info()["Triangles"], base_tris),
    )


def test_mesh_export(dtm, points):
    """11. toMeshObject()：把 TIN 转成 Mesh::Feature（Mesh 由 C++ 侧运行期导入）。

    本构建若没有 Mesh 模块（FreeCAD 精简构建常见），自动跳过该用例 ——
    此时 `dtm.toMeshObject()` 会抛 ImportError，属预期行为。
    """
    try:
        import Mesh  # noqa: F401
    except ImportError:
        print("[SKIP] 本构建没有 Mesh 模块，跳过 toMeshObject() 测试")
        return

    doc = dtm.Document
    dtm.clearHoles()
    check(bool(dtm.buildTIN(points)), "网格导出测试：buildTIN() 成功")

    expect_facets = len(dtm.Triangles) // 3
    tin_pts = list(dtm.TINPoints)  # 属性（mm）：与下面 Mesh 对象同口径

    mesh_obj = dtm.toMeshObject("DTM_mesh_test")
    try:
        check(mesh_obj is not None, "toMeshObject() 返回对象")
        check(
            getattr(mesh_obj, "TypeId", "") == "Mesh::Feature",
            "返回对象是 Mesh::Feature（实际 %s）" % getattr(mesh_obj, "TypeId", "?"),
        )
        check(
            doc.getObject(mesh_obj.Name) is mesh_obj,
            "网格对象已加入活动文档（%s）" % mesh_obj.Name,
        )
        mesh = mesh_obj.Mesh
        check(
            mesh.CountFacets == expect_facets,
            "网格面数 == 三角网面数（%d == %d）" % (mesh.CountFacets, expect_facets),
        )
        check(
            0 < mesh.CountPoints <= len(tin_pts),
            "网格顶点数合理（%d，TIN 顶点 %d）" % (mesh.CountPoints, len(tin_pts)),
        )
        check(mesh.Area > 0, "网格面积 > 0（%.3f）" % mesh.Area)
        # toMeshObject() 产出的是**文档对象**，刻意不做 m<->mm 换算：它与 TIN 同为
        # FreeCAD 内部 mm，因此这里直接按 mm 与 TINPoints 属性比对（见 §6.0）。
        bbox = mesh.BoundBox
        z_min = min(v.z for v in tin_pts)
        z_max = max(v.z for v in tin_pts)
        check(
            bbox.ZMin >= z_min - 1.0 and bbox.ZMax <= z_max + 1.0,
            "网格高程落在 TIN 范围内（%.1f..%.1f vs %.1f..%.1f mm）"
            % (bbox.ZMin, bbox.ZMax, z_min, z_max),
        )
    finally:
        doc.removeObject(mesh_obj.Name)

    check(doc.getObject("DTM_mesh_test") is None, "网格对象已清理")
    check(bool(dtm.buildTIN(points)), "网格导出测试收尾 rebuild 成功")


def test_slope_analysis(dtm, points):
    """12. 坡度/坡向分析：逐三角形属性 + 两曲面边坡线 + 等高线平滑。"""
    doc = dtm.Document
    dtm.clearHoles()
    check(bool(dtm.buildTIN(points)), "坡度分析测试：buildTIN() 成功")
    n_tri = len(dtm.Triangles) // 3

    # 0) ShadeMode 打开时应自动补算逐面属性（用户不必先手动调 triangleAttributes()）
    #    ⚠️ 断言必须比对"面数"而不是 "> 0"：这些列表属性注册时自带 1 个默认元素，
    #       只判非空会放过"根本没补算"的情况（实测踩过：1 条也 PASS）。
    check(dtm.ShadeMode == "None", "ShadeMode 默认 None（不影响既有显示）")
    dtm.ShadeMode = "Slope"
    check(
        len(dtm.TriangleSlopes) == len(dtm.Triangles) // 3,
        "ShadeMode=Slope 后自动补算逐面坡度（%d 条 vs 面数 %d）"
        % (len(dtm.TriangleSlopes), len(dtm.Triangles) // 3),
    )
    check(
        len(dtm.TriangleAspects) == len(dtm.Triangles) // 3,
        "自动补算同时写入坡向（%d 条）" % len(dtm.TriangleAspects),
    )
    dtm.ShadeMode = "None"

    # a) 逐三角形坡度/坡率/坡向（库逐三角形回调；孔洞三角形自动跳过）
    num = dtm.triangleAttributes()
    check(num > 0, "triangleAttributes() 返回三角形数（%d）" % num)
    check(num == n_tri, "属性条数 == 三角网面数（%d == %d）" % (num, n_tri))
    if num > 0:
        check(
            len(dtm.TriangleCentroids) == num
            and len(dtm.TriangleSlopes) == num
            and len(dtm.TriangleSlopePercents) == num
            and len(dtm.TriangleAspects) == num,
            "四个只读属性长度一致（质心/坡度/坡率/坡向）",
        )
        slopes = list(dtm.TriangleSlopes)
        check(
            all(0.0 <= s <= 90.0 for s in slopes),
            "坡度均在 [0,90] 度（最大 %.3f）" % max(slopes),
        )
        check(
            all(0.0 <= a <= 360.0 for a in dtm.TriangleAspects),
            "坡向均在 [0,360] 度",
        )
        # 与 queryPoint() 交叉验证：三角形质心处的坡度/坡向应与该三角形属性一致
        # （TriangleCentroids 是属性 => mm，换算成米后喂给接口）
        c = to_m_vec(dtm.TriangleCentroids[0])
        q = dtm.queryPoint(c[0], c[1])
        check(q["DrapeFlag"] == 1, "质心查询落在三角形内部（DrapeFlag=%d）" % q["DrapeFlag"])
        check(
            abs(q["Slope"] - dtm.TriangleSlopes[0]) < 1e-6,
            "质心坡度与逐三角形属性一致（%.9f vs %.9f）" % (q["Slope"], dtm.TriangleSlopes[0]),
        )
        if dtm.TriangleSlopes[0] > 0.1:
            check(
                abs(q["Aspect"] - dtm.TriangleAspects[0]) < 1e-6,
                "质心坡向与逐三角形属性一致（%.6f vs %.6f）"
                % (q["Aspect"], dtm.TriangleAspects[0]),
            )
        # 顺序一致性：第 0 个面的"自算质心"必须等于库回调的第 0 条记录。
        # Gui 侧按"面序号 ↔ TriangleSlopes/Aspects 序号"逐面配色，依赖这个前提。
        t0, t1, t2 = list(dtm.Triangles)[:3]
        p0, p1, p2 = dtm.TINPoints[t0], dtm.TINPoints[t1], dtm.TINPoints[t2]
        own = (
            (p0.x + p1.x + p2.x) / 3.0,
            (p0.y + p1.y + p2.y) / 3.0,
            (p0.z + p1.z + p2.z) / 3.0,
        )
        c0 = dtm.TriangleCentroids[0]
        check(
            abs(c0.x - own[0]) < 1e-9 and abs(c0.y - own[1]) < 1e-9 and abs(c0.z - own[2]) < 1e-9,
            "面顺序与坡度属性顺序一致（面0质心 %.9f,%.9f,%.9f vs %.9f,%.9f,%.9f）"
            % (c0.x, c0.y, c0.z, own[0], own[1], own[2]),
        )

    # b) 投影面积 / 展开坡面面积（库侧逐三角形累加）—— 接口按 m^2 返回
    #    注：库的"范围多边形"出参拿不到个数（bcdtmSlope.c:107 后再未写回），故未暴露。
    areas = dtm.slopeAreas()
    check(areas["Ok"], "slopeAreas() 成功")
    check(areas["FlatArea"] > 0, "投影面积 > 0（%.4e m^2）" % areas["FlatArea"])
    check(
        areas["SlopeArea"] >= areas["FlatArea"],
        "展开坡面面积 >= 投影面积（%.6e vs %.6e m^2，比值 %.6f）"
        % (areas["SlopeArea"], areas["FlatArea"], areas["Ratio"]),
    )
    check(
        1.0 <= areas["Ratio"] < 5.0,
        "坡面/投影比值在合理范围（%.6f）" % areas["Ratio"],
    )
    # 与 volumeToPlane() 的投影面积交叉验证（两者都应是"有效三角形水平投影面积之和"）
    pts_m = [to_m_vec(p) for p in dtm.TINPoints]
    vol = dtm.volumeToPlane(min(p[2] for p in pts_m))
    check(
        abs(vol["Area"] - areas["FlatArea"]) / areas["FlatArea"] < 0.01,
        "与 volumeToPlane() 的投影面积一致（%.6e vs %.6e m^2）"
        % (vol["Area"], areas["FlatArea"]),
    )
    # 限定范围：用一个居中的内部正方形（1/4 边长），投影面积应显著变小
    x0, x1 = min(p[0] for p in pts_m), max(p[0] for p in pts_m)
    y0, y1 = min(p[1] for p in pts_m), max(p[1] for p in pts_m)
    zmin = min(p[2] for p in pts_m)
    cx = 0.5 * (x0 + x1)
    cy = 0.5 * (y0 + y1)
    half = 0.25 * (x1 - x0)
    rect = [
        (cx - half, cy - half, zmin),
        (cx + half, cy - half, zmin),
        (cx + half, cy + half, zmin),
        (cx - half, cy + half, zmin),
    ]
    areas_in = dtm.slopeAreas(rect)
    check(areas_in["Ok"], "slopeAreas(polygon) 成功")
    check(
        0.0 < areas_in["FlatArea"] < areas["FlatArea"] * 0.5,
        "限定为 1/4 边长的正方形后投影面积大幅减小（%.4e < %.4e m^2）"
        % (areas_in["FlatArea"], areas["FlatArea"]),
    )
    check(
        areas_in["SlopeArea"] >= areas_in["FlatArea"],
        "限定范围内展开坡面面积仍 >= 投影面积（比值 %.6f）" % areas_in["Ratio"],
    )

    # c) 两曲面边坡线：把同一曲面整体抬高 10 m 作为第二块曲面
    other = doc.addObject("SWDTM::FeatureDTM", "DTM_slope_lines_src")
    try:
        raised = [(p[0], p[1], p[2] + 10.0) for p in points]
        check(bool(other.buildTIN(raised)), "第二块面 buildTIN() 成功")
        # 两个间隔入参本身就是米（20 m / 5 m）
        n_seg = dtm.slopeLinesFrom(other, 20.0, 5.0)
        check(n_seg >= 0, "slopeLinesFrom() 调用成功（返回 %d 段）" % n_seg)
        check(len(dtm.SlopeLines) == n_seg, "SlopeLines 段数一致（%d）" % len(dtm.SlopeLines))
        check(
            len(dtm.SlopeLinePoints) == 2 * n_seg,
            "SlopeLinePoints = 2 × 段数（%d）" % len(dtm.SlopeLinePoints),
        )
        if n_seg > 0:
            check(all(s == 2 for s in dtm.SlopeLines), "每段恰好 2 个顶点")
    finally:
        doc.removeObject(other.Name)

    # d) 等高线平滑：**内置 Vertex、不再有属性**（用户口径 2026-09-22：
    #    "ContourSmooth / ContourSmoothFactor 属性去掉，默认给等高线传 Vertex"）
    check(
        [p for p in dtm.PropertiesList if "ContourSmooth" in p] == [],
        "等高线平滑没有任何属性（内置 Vertex，参数不给用户调）",
    )
    # 平滑仍在生效：重建一次，结果确定可复现（同一份输入 ⇒ 同样的等高线）
    pts_before = len(dtm.ContourPoints)
    check(bool(dtm.buildTIN(points)), "内置 Vertex 平滑下 buildTIN() 成功")
    check(
        len(dtm.ContourPoints) == pts_before and len(dtm.ContourLines) > 0,
        "内置 Vertex 平滑可复现（等高线 %d 点 / %d 条）"
        % (len(dtm.ContourPoints), len(dtm.ContourLines)),
    )


def test_volume_bands_and_pond(dtm, points):
    """13. 分层/范围土方（基坑开挖）与积水盆地分析。"""
    doc = dtm.Document
    dtm.clearHoles()
    check(bool(dtm.buildTIN(points)), "分层土方测试：buildTIN() 成功")

    pts_m = [to_m_vec(p) for p in dtm.TINPoints]  # 属性 mm -> 米
    zs = [p[2] for p in pts_m]
    zmin, zmax = min(zs), max(zs)
    mid = 0.5 * (zmin + zmax)
    cx = 0.5 * (min(p[0] for p in pts_m) + max(p[0] for p in pts_m))
    cy = 0.5 * (min(p[1] for p in pts_m) + max(p[1] for p in pts_m))

    # a) 分层：两层的挖填方之和应与整体一致（库先清零各层 Cut/Fill 再累加）
    #    elevation 与 bands 的 low/high 直接是米
    whole = dtm.volumeToPlane(mid)
    bands = [[zmin - 1.0, mid], [mid, zmax + 1.0]]
    layered = dtm.volumeToPlane(mid, None, bands)
    check(layered["Ok"], "volumeToPlane(bands=[[low,high],...]) 成功")
    check(len(layered["Bands"]) == 2, "返回 2 个分层区间")
    check(
        all(b["Cut"] >= 0.0 and b["Fill"] >= 0.0 for b in layered["Bands"]),
        "各层挖填方均非负",
    )
    cut_sum = sum(b["Cut"] for b in layered["Bands"])  # m^3
    fill_sum = sum(b["Fill"] for b in layered["Bands"])
    check(
        abs(cut_sum - whole["Cut"]) <= abs(whole["Cut"]) * 1e-6 + 1e-9
        and abs(fill_sum - whole["Fill"]) <= abs(whole["Fill"]) * 1e-6 + 1e-9,
        "分层之和 == 整体（挖 %.6e vs %.6e / 填 %.6e vs %.6e m^3）"
        % (cut_sum, whole["Cut"], fill_sum, whole["Fill"]),
    )

    # b) 范围限定：只算"基坑红线"内的方量应显著变小
    half = 0.2 * (max(p[0] for p in pts_m) - min(p[0] for p in pts_m))
    rect = [
        (cx - half, cy - half, zmin),
        (cx + half, cy - half, zmin),
        (cx + half, cy + half, zmin),
        (cx - half, cy + half, zmin),
    ]
    inside = dtm.volumeToPlane(mid, rect)
    check(inside["Ok"], "volumeToPlane(polygon=...) 成功")
    check(
        0.0 < inside["Area"] < whole["Area"] * 0.5,
        "范围限定后投影面积大幅减小（%.4e < %.4e m^2）" % (inside["Area"], whole["Area"]),
    )
    check(
        inside["Cut"] < whole["Cut"] or inside["Fill"] < whole["Fill"],
        "范围限定后方量小于整体（挖 %.4e / 填 %.4e m^3）" % (inside["Cut"], inside["Fill"]),
    )

    # c) 积水盆地：凸形山丘不应判定出盆地；凹形碗底应判定出盆地
    hill = dtm.pondAt(cx, cy)
    check(hill["Ok"], "pondAt() 成功")
    check(
        not hill["Determined"],
        "凸形山丘不判定为积水盆地（水面 %.4f / 水深 %.4f m）"
        % (hill["Elevation"], hill["Depth"]),
    )
    bowl = doc.addObject("SWDTM::FeatureDTM", "DTM_pond_test")
    try:
        n = 11
        span = 20.0  # 点距 20 m
        bhalf = (n - 1) * span / 2.0
        bpts = []
        for i in range(n):
            for j in range(n):
                x = i * span
                y = j * span
                dx = x - bhalf
                dy = y - bhalf
                bpts.append((x, y, 100.0 + (dx * dx + dy * dy) * 0.1))
        check(bool(bowl.buildTIN(bpts)), "碗形面 buildTIN() 成功")
        pond = bowl.pondAt(bhalf, bhalf)
        check(pond["Ok"], "碗形面 pondAt() 成功")
        check(
            pond["Determined"],
            "凹形碗底判定为积水盆地（水面 %.4f m）" % pond["Elevation"],
        )
        check(pond["Depth"] > 0.0, "积水深度 > 0（%.4f m）" % pond["Depth"])
        check(pond["Area"] > 0.0, "积水面积 > 0（%.4e m^2）" % pond["Area"])
        check(pond["Volume"] > 0.0, "积水量 > 0（%.4e m^3）" % pond["Volume"])
    finally:
        doc.removeObject(bowl.Name)

    dtm.clearHoles()
    check(bool(dtm.buildTIN(points)), "分层土方测试收尾 rebuild 成功")


def test_section(dtm, points):
    """13. 断面采样：沿折线贴地采样 → SectionPoints / SectionLines / SectionTypes。"""
    dtm.clearHoles()
    check(bool(dtm.buildTIN(points)), "断面测试：buildTIN() 成功")

    x0 = min(p[0] for p in points)
    x1 = max(p[0] for p in points)
    ymid = 0.5 * (min(p[1] for p in points) + max(p[1] for p in points))

    # 一条横穿地形中部的两点直线；输入 z 随意（采样一律贴 TIN）；入参是米
    polyline = [(x0, ymid, 0.0), (x1, ymid, 0.0)]
    n = dtm.sectionAlong(polyline)
    check(n > 0, "sectionAlong() 返回采样点数（%d）" % n)
    check(len(dtm.SectionPoints) == n, "SectionPoints 长度 == 采样点数（%d）" % n)
    check(
        len(dtm.SectionLines) == 1 and dtm.SectionLines[0] == n,
        "SectionLines 记录 1 段 / %d 点" % n,
    )
    check(len(dtm.SectionTypes) == n, "SectionTypes 长度 == 采样点数（%d）" % n)

    if n > 0:
        check(
            all(t >= 0 for t in dtm.SectionTypes),
            "drapeType 均有效（最大 %d）" % max(dtm.SectionTypes),
        )
        mid = to_m_vec(dtm.SectionPoints[n // 2])  # 属性 mm -> 米
        z, flag = dtm.drape(mid[0], mid[1])
        check(flag in (1, 2, 3, 5, 6), "断面中点落在地形上（drapeFlag=%d）" % flag)
        check(
            abs(z - mid[2]) < 1e-6,
            "断面中点高程与 drape() 一致（%.6f vs %.6f m）" % (z, mid[2]),
        )
        check(
            abs(dtm.SectionPoints[0].x - as_mm(x0)) < 1e-3
            or abs(dtm.SectionPoints[0].x - as_mm(x1)) < 1e-3,
            "断面起点与输入折线端点一致（x=%.3f mm）" % dtm.SectionPoints[0].x,
        )
        # 断面必须整段贴地：采样点的高程都在 TIN 范围内（两侧都是属性 => mm）
        zs = [p.z for p in dtm.SectionPoints]
        tin_z = [p.z for p in dtm.TINPoints]
        check(
            min(zs) >= min(tin_z) - 1.0 and max(zs) <= max(tin_z) + 1.0,
            "断面高程落在 TIN 范围内（%.1f..%.1f mm）" % (min(zs), max(zs)),
        )

    # 参数校验：少于 2 点应失败并返回 -1
    check(dtm.sectionAlong([(x0, ymid, 0.0)]) == -1, "少于 2 点 -> 返回 -1")

    dtm.clearHoles()
    check(bool(dtm.buildTIN(points)), "断面测试收尾 rebuild 成功")


def test_holes(dtm):
    """8. 挖孔（DTMF_VOID 数据层）：孔内不再生成三角形。

    判定用「内缩孔多边形」+「被三角形引用的顶点」：
    库会把孔内原始散点保留在 TINPoints 里（孤儿点，不参与三角化），
    因此不能用"孔内顶点数"来判断，必须看这些点是否被三角形引用。
    """
    hole = [
        (105.0, 105.0, 0.0),
        (145.0, 105.0, 0.0),
        (145.0, 145.0, 0.0),
        (105.0, 145.0, 0.0),
    ]
    # 内缩 1 m：排除"落在孔边界上"的点带来的容差影响
    shrunk = [(106.0, 106.0), (144.0, 106.0), (144.0, 144.0), (106.0, 144.0)]

    def used_verts_inside():
        pts = [to_m_vec(p) for p in dtm.TINPoints]  # 属性 mm -> 米
        return sum(1 for i in set(dtm.Triangles) if point_in_polygon(pts[i][0], pts[i][1], shrunk))

    # ---- 对照：无孔时该区域内必然有被引用的顶点
    check(bool(dtm.clearHoles()), "clearHoles() 成功")
    check(bool(dtm.buildTIN()), "无孔 buildTIN() 成功")
    base_inside = used_verts_inside()
    base_tris = dtm.info()["Triangles"]
    base_voids = len(dtm.voids())
    check(base_inside > 0, "对照：无孔时孔区域内存在被三角形引用的顶点 (%d)" % base_inside)
    check(base_voids == 0, "对照：无孔时无孔洞边界 (实际 %d 条)" % base_voids)

    # ---- 挖孔
    check(bool(dtm.setHoles([hole])), "setHoles() 成功")
    check(len(dtm.holes()) == 1, "holes() 返回 1 条孔洞折线")
    check(bool(dtm.buildTIN()), "带孔 buildTIN() 成功")

    info = dtm.info()
    # Holes = 孔洞条数；HolePoints = 孔洞顶点总数（两句口径分开断言）
    check(info["Holes"] == 1 and info["HolePoints"] == 4,
          "孔洞属性记录 1 个孔、4 个顶点 (实际 %d 孔 / %d 顶点)"
          % (info["Holes"], info["HolePoints"]))
    check(info["VoidLines"] >= 1, "VoidLines 提取到孔洞边界 (实际 %d 条)" % info["VoidLines"])
    check(len(dtm.voids()) >= 1, "voids() 返回孔洞边界折线")
    check(info["Triangles"] > 0, "带孔后仍有三角形 (%d)" % info["Triangles"])

    after_inside = used_verts_inside()
    check(after_inside == 0, "挖孔后内缩孔内无被三角形引用的顶点 (实际 %d)" % after_inside)

    # ---- 追加第二个孔
    hole2 = [
        (40.0, 40.0, 0.0),
        (60.0, 40.0, 0.0),
        (60.0, 60.0, 0.0),
        (40.0, 60.0, 0.0),
    ]
    check(bool(dtm.addHole(hole2)), "addHole() 成功")
    check(len(dtm.holes()) == 2, "holes() 返回 2 条孔洞折线")
    check(bool(dtm.buildTIN()), "两个孔 buildTIN() 成功")
    check(dtm.info()["VoidLines"] >= 2, "两个孔都提取到边界 (实际 %d 条)" % dtm.info()["VoidLines"])

    # ---- 清除孔洞后恢复
    check(bool(dtm.clearHoles()), "再次 clearHoles() 成功")
    check(bool(dtm.buildTIN()), "清除孔洞后 buildTIN() 成功")
    check(
        dtm.info()["Triangles"] == base_tris,
        "清除孔洞后三角形数恢复 (%d == %d)" % (dtm.info()["Triangles"], base_tris),
    )
    check(len(dtm.voids()) == 0, "清除孔洞后无孔洞边界")

    # 保留一个孔，供持久化用例检查
    dtm.setHoles([hole])
    dtm.buildTIN()


def test_persistence(dtm, work_dir):
    """7. 保存/重新打开：参数与几何持久化，TIN 内存缓存不落盘。"""
    doc = dtm.Document
    path = os.path.join(work_dir, "swdtm_api_test.FCStd")
    # 注记开关也属于要随文档保存的属性（纯显示层开关，不带来几何/落盘增量）
    dtm.ShowContourLabels = True
    try:
        doc.saveAs(path)
    except Exception as exc:  # noqa: BLE001 - 保存失败时给出明确信息
        check(False, "文档保存失败：%s" % exc)
        return
    check(os.path.isfile(path), "文档已保存到 %s" % os.path.basename(path))

    # `Triangles` 是 SWDTM::PropertyIndexList：落盘走**二进制独立条目**
    # （Document.xml 只写 `<IntegerList file="Triangles"/>`）。这样百万级索引不会
    # 以 XML 文本内联 —— 实测 266 万面的文档会因此涨到 320 MB、打开要 8 s。
    # 这里验证：zip 内确实有独立条目，且 Document.xml 里没有内联索引。
    import zipfile

    n_indices = len(dtm.Triangles)
    with zipfile.ZipFile(path) as archive:
        zip_names = archive.namelist()
        document_xml = archive.read("Document.xml").decode("utf-8", "ignore")
        tri_bytes = archive.getinfo("Triangles").file_size if "Triangles" in zip_names else -1
    check(
        "Triangles" in zip_names,
        "Triangles 以独立条目落盘（zip 条目 %d 个）" % len(zip_names),
    )
    check(
        'file="Triangles"' in document_xml,
        "Document.xml 里 Triangles 只留一行引用（%.1f KB）" % (len(document_xml) / 1024.0),
    )
    check(
        tri_bytes == 8 + 4 * n_indices,
        "索引按二进制落盘（%d 字节 = version(4) + count(4) + int32×%d）" % (tri_bytes, n_indices),
    )

    n_points = len(dtm.TINPoints)
    n_triangles = len(dtm.Triangles) // 3
    doc_name = doc.Name
    App.closeDocument(doc_name)

    try:
        reopened = App.openDocument(path)
    except Exception as exc:  # noqa: BLE001 - openDocument 失败会抛异常而不是返回 None
        check(False, "文档重新打开失败：%s" % exc)
        return
    check(reopened is not None, "文档重新打开成功")
    obj = reopened.getObject("DTM")
    check(obj is not None, "重新打开后仍能找到 DTM 对象")
    if obj is None:
        return

    check(not obj.ShowTriangles and bool(obj.ShowEdges), "显示开关随文档保存")
    check(
        abs(to_m(obj.ContourInterval) - 2.5) < 1e-9,
        "等高线间距随文档保存 (%.4f m)" % to_m(obj.ContourInterval),
    )
    check(
        "mm" in str(obj.ContourInterval),
        "长度属性重开后仍带单位 (%s)" % obj.ContourInterval,
    )
    check(obj.EdgeMethod == "Max Edge Length", "EdgeMethod 随文档保存")
    check(len(obj.TINPoints) == n_points, "TIN 顶点随文档保存 (%d)" % len(obj.TINPoints))
    check(
        len(obj.Triangles) // 3 == n_triangles,
        "Triangles 从独立条目读回 (%d 面)" % (len(obj.Triangles) // 3),
    )
    check(
        obj.info()["Holes"] == 1 and obj.info()["HolePoints"] == 4 and len(obj.holes()) == 1,
        "挖孔折线随文档保存 (Holes=%d, HolePoints=%d)"
        % (obj.info()["Holes"], obj.info()["HolePoints"]),
    )
    check(not obj.info()["HasTINCache"], "TIN 内存缓存不落盘（重开后需重建）")
    check(
        bool(obj.ShowContourLabels),
        "等高线注记开关随文档保存 (ShowContourLabels=%s)" % obj.ShowContourLabels,
    )

    # 重开后 TIN 缓存为空（内存缓存不落盘）：drape()/queryPoint() 会按存档输入
    # **自动重建**一次（与 GUI 命令同一入口 FeatureDTM::ensureTinCache()），
    # 不再要求调用者先手工 buildTIN()。
    z, flag = obj.drape(110.0, 110.0)
    check(
        flag >= 1,
        "重开后 drape() 自动重建 TIN 并可用 (z=%.4f m, flag=%d)" % (z, flag),
    )
    check(obj.info()["HasTINCache"], "自动重建后 TIN 缓存已就绪")
    q = obj.queryPoint(110.0, 110.0)
    check(q["DrapeFlag"] >= 1, "重开后 queryPoint() 同样可用 (flag=%d)" % q["DrapeFlag"])

    check(bool(obj.buildTIN()), "重开后仍可显式 buildTIN() 重建")
    z, flag = obj.drape(110.0, 110.0)
    check(flag >= 1, "显式重建后 drape() 正常 (z=%.4f m)" % z)

    App.closeDocument(reopened.Name)


def document_names():
    """当前所有文档名（兼容 App.listDocuments() 返回 dict / list 的版本差异）。"""
    docs = App.listDocuments()
    if isinstance(docs, dict):
        return set(docs.keys())
    return set(getattr(d, "Name", str(d)) for d in docs)


def unique_doc_name(base):
    """文档名必须唯一；同一会话里反复运行脚本时自动加序号。

    注意：App.getDocument(不存在的名字) 会抛 NameError 而不是返回 None，
    因此这里用 listDocuments() 判断，避免误用 getDocument 直接炸掉。
    """
    existing = document_names()
    name = base
    index = 1
    while name in existing:
        name = "%s_%d" % (base, index)
        index += 1
    return name


def main():
    print("=== SWDTM Python API 自检 ===")
    work_dir = tempfile.mkdtemp(prefix="swdtm_api_test_")
    doc = App.newDocument(unique_doc_name("SWDTM_api_test"))
    try:
        dtm = test_defaults(doc)
        points = hill_points()
        test_method_units(dtm, points)
        test_build_and_info(dtm, points)
        test_drape(dtm)
        test_contour_interval(dtm)
        test_contour_labels(dtm)
        test_index_contours(dtm)
        test_breaklines(dtm, points)
        test_load_xyz(dtm, points, work_dir)
        test_layer_polylines(dtm)
        test_load_xyz_units(dtm, points, work_dir)
        test_auto_fit_max_edge_length(dtm, points, work_dir)
        test_auto_fit_contour_interval(dtm, points, work_dir)
        test_clip_and_volume(dtm, points)
        test_volume_surface_and_section(dtm, points)
        test_merge(dtm, points)
        test_mesh_export(dtm, points)
        test_slope_analysis(dtm, points)
        test_volume_bands_and_pond(dtm, points)
        test_section(dtm, points)
        test_holes(dtm)
        doc.recompute()
        # 保存/重开文档需要 App.closeDocument，在 GUI 下会弹保存对话框，
        # 因此这部分只在无界面（FreeCADCmd）运行。
        if not FAILURES and not App.GuiUp:
            test_persistence(dtm, work_dir)
        elif not FAILURES:
            print("[SKIP] 保存/重开文档测试仅在 FreeCADCmd 下运行")
    except Exception as exc:  # noqa: BLE001 - 未预期异常也算失败，避免直接抛栈中断自检
        import traceback

        traceback.print_exc()
        FAILURES.append("未预期异常：%s" % exc)
    finally:
        if not App.GuiUp:
            for name in sorted(document_names()):
                try:
                    App.closeDocument(name)
                except Exception:  # noqa: BLE001 - 清理阶段忽略
                    pass
        try:
            for entry in os.listdir(work_dir):
                os.remove(os.path.join(work_dir, entry))
            os.rmdir(work_dir)
        except OSError:
            pass

    print("")
    # 机器可读汇总（纯 ASCII，便于命令行/CI 过滤，不受控制台编码影响）
    print("[SUMMARY] checks=%d failures=%d" % (CHECKS[0], len(FAILURES)))
    if FAILURES:
        print("共 %d 项检查失败：" % len(FAILURES))
        for message in FAILURES:
            print("  - %s" % message)
        return 1
    print("全部检查通过。")
    return 0


def _is_script_entry():
    """判断是否应执行自检。

    FreeCAD 处理命令行 `*.py` 时走 `loadModule()`（按模块名 import，见
    `src/App/Application.cpp:2839-2849`），此时 `__name__` 是模块名而不是
    `"__main__"` —— 只看 `__name__` 会让脚本在 FreeCADCmd 下被静默跳过
    （只有 import 抛异常时 FreeCAD 才回退到 `runFile(..., True)` 用 `__main__` 跑，
    这也是同一脚本在 GUI 下能跑起来、在 Cmd 下却没输出的原因）。
    所以这里额外识别"本文件被当作命令行脚本加载"的情形。
    """
    if __name__ == "__main__":
        return True
    return os.path.basename(globals().get("__file__", "")).lower() == "test_dtm_api.py"


if _is_script_entry():
    # GUI 下不调用 sys.exit，避免 SystemExit 影响 FreeCAD 事件循环
    _rc = main()
    try:
        sys.stdout.flush()  # FreeCAD 退出不保证刷出 Python 缓冲（否则断言输出会丢）
        sys.stderr.flush()
    except Exception:  # noqa: BLE001 - 收尾阶段忽略
        pass
    if not App.GuiUp:
        sys.exit(_rc)
