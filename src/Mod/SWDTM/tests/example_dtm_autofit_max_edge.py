# SPDX-License-Identifier: LGPL-2.1-or-later
"""把 DTM 的两个"绝对长度参数"按当前输入数据自动适配（可选重建 / 保存）。

适配对象：
  * `MaxEdgeLength`（三角网"削外围"阈值，见下）；
  * `ContourInterval`（等高线间距：高差 / 30 → 1/2/5 × 10^k 档）。
    米制文件早先会被"出厂默认 ×1000"变成 2500 m —— 几百米高差的地形上**一条
    等高线都不出**；间距必须随数据高差走，而不是随坐标单位走。

背景：`MaxEdgeLength` 是"删掉最长边超过它、且位于外部的三角形"的阈值（**只删不加**）。
它必须**大于网格的实际长边**，否则会一路往里删、把曲面删成碎片；又该明显大于内部
三角形的边长，才只削掉跨断口 / 凸包外的"填缝"三角形。判据只有数据本身：

    spacing       = sqrt(XY 包围盒面积 / 参与三角化的顶点总数)
    MaxEdgeLength = 5 × spacing            （取 2 位有效数字）

顶点总数**含断线（等高线）顶点与挖孔顶点** —— 库会把它们全部并入三角网；只数散点会
把间距估大一个数量级（实测：16,255 散点估 54 m，含 131 万断线顶点估 6 m，而真实网格
边长中位 1.6 m / 99% ≤ 10.7 m）。本脚本优先调用模块自带的
`FeatureDTM::suggestMaxEdgeLength()`（**导入数据时模块也会自动用它**），老版本模块
没有该方法时退化为等价的 Python 实现。

用法
----
命令行（可脱离界面批处理）::

    FreeCADCmd.exe example_dtm_autofit_max_edge.py <文档路径> [选项...]

    ⚠️ FreeCADCmd 会把 `--xxx` 当成**它自己**的开关（然后只打印帮助、不跑脚本），
    所以命令行里选项写成**不带横线**的：all / dry-run / stats / force / save
    例：FreeCADCmd.exe example_dtm_autofit_max_edge.py D:\\dtm.fcstd stats save

GUI（宏 / 拖进 FreeCAD / Python 控制台）::

    exec(open(r"<FreeCAD>\\Mod\\SWDTM\\tests\\example_dtm_autofit_max_edge.py").read())

    无参数时处理**当前活动文档**（只改参数，不保存）。此处 `--dry-run` 与 `dry-run`
    两种写法都可以。

选项（两种写法都认：`--xxx` 与 `xxx`）：
    all       处理文档里所有 DTM 对象（默认只处理第一个）
    dry-run   只给建议值，不修改任何属性
    stats     额外统计网格实际边长分位（p50/p90/p99/max，最多抽样 20 万三角形）
    force     即使当前值不是出厂默认（= 你自己设过的）也覆盖
    save      处理完保存文档（默认**不保存**，可先在界面里看效果）

判据（脚本会打印）：三角形数与边界边数的"前后对比"。三角形数不该掉一半以上；边界边
数不该从千级跳到"接近顶点数"（那就是网格被删碎了，见 DTM_LIBRARY_NOTES.md §14.14）。
"""

import math
import os
import sys
import time

import FreeCAD as App

# Windows 中文控制台常见 GBK 编码：把编不出的字符替换掉，别让一条 print 把脚本打断
try:  # pragma: no cover - 老 Python 没有 reconfigure
    sys.stdout.reconfigure(errors="replace")
    sys.stderr.reconfigure(errors="replace")
except Exception:  # noqa: BLE001
    pass

FACTORY_DEFAULT_MM = 100000.0  # 出厂默认值：模块只在这个值上认为"用户没设过"
SPACING_FACTOR = 5.0           # 建议值 = 5 × 估算点间距（与模块实现一致）
MIN_VERTICES = 16              # 少于这么多顶点估不出间距（与模块实现一致）
EDGE_SAMPLE_TRIANGLES = 200000  # --stats 最多抽样多少三角形


def to_mm(value):
    """长度属性 -> mm 数值（PropertyLength 在 Python 里是 Quantity，不能直接做算术）。"""
    if hasattr(value, "getValueAs"):
        return value.getValueAs("mm").Value
    return float(value)


# ---- 方法接口单位适配 -------------------------------------------------
# SWDTM 的 Python 方法接口按 **米(m)** 收发坐标/长度/面积/体积，而属性与内部
# 几何按 **毫米(mm)**。suggestMaxEdgeLength()/suggestContourInterval() 的返回值
# 是 m，写回属性（mm）前必须先换算，否则会小 1000 倍。
MM_PER_M = 1000.0


def mm_len(value):
    """接口返回的长度（m）-> mm。"""
    return value * MM_PER_M


def real_vertices(prop):
    """VectorList 属性里的真实顶点：跳过"未设置时的默认值"。

    App::PropertyVectorList 注册时带的默认值是"长度 1、值 (0,0,0)"。不跳过的话，250 km
    量级绝对坐标的文档会因为这一个原点把包围盒撑成"整幅图"，建议值虚高到不生效
    （实测同一份数据：30 m -> 1000 m）。
    """
    pts = list(prop)
    if len(pts) == 1 and pts[0].x == 0.0 and pts[0].y == 0.0 and pts[0].z == 0.0:
        return []
    return pts


def round2(value):
    """取 2 位有效数字（与 C++ roundToTwoSignificant 一致）。"""
    if not value > 0.0:
        return 0.0
    step = 10.0 ** (math.floor(math.log10(value)) - 1.0)
    return round(value / step) * step


def suggest_by_python(dtm):
    """`suggestMaxEdgeLength()` 的等价 Python 实现（老模块没有该方法时的兜底）。

    返回 (建议值 mm, 顶点数, 估算间距 mm)；估不出来时 (0.0, 顶点数, 0.0)。
    """
    pts = (
        real_vertices(dtm.Points)
        + real_vertices(dtm.BreaklinePoints)
        + real_vertices(dtm.HolePoints)
    )
    n = len(pts)
    if n < MIN_VERTICES:
        return 0.0, n, 0.0
    xs = [p.x for p in pts]
    ys = [p.y for p in pts]
    area = (max(xs) - min(xs)) * (max(ys) - min(ys))
    if not area > 0.0:
        return 0.0, n, 0.0
    spacing = math.sqrt(area / n)
    return round2(SPACING_FACTOR * spacing), n, spacing


def suggestion(dtm):
    """优先用模块自带的 suggestMaxEdgeLength()；返回 (值 mm, 顶点数, 间距 mm)。"""
    try:
        # 接口按 m 返回 => 先换算成 mm（属性与后续打印都是 mm 口径）
        value = mm_len(float(dtm.suggestMaxEdgeLength()))
    except AttributeError:  # 老版本模块没有这个方法
        print("  （未找到 suggestMaxEdgeLength()，改用等价的 Python 实现）")
        return suggest_by_python(dtm)
    # 该方法只返回建议值；顶点数与间距再算一份用于打印（同一套公式）
    _value, n, spacing = suggest_by_python(dtm)
    return value, n, spacing


CONTOUR_FACTORY_DEFAULT_MM = 2500.0  # ContourInterval 的出厂默认值（2.5 m）


def suggest_contour_interval_by_python(dtm):
    """`suggestContourInterval()` 的等价实现：高差 / 30 → 1/2/5 × 10^k 档。

    与等高线自动提取用的 `autoContourInterval()` 是同一条规则。返回 (建议值 mm, 高差 mm)。
    """
    pts = (
        real_vertices(dtm.Points)
        + real_vertices(dtm.BreaklinePoints)
        + real_vertices(dtm.HolePoints)
    )
    if len(pts) < MIN_VERTICES:
        return 0.0, 0.0
    zs = [p.z for p in pts]
    relief = max(zs) - min(zs)
    if not relief > 0.0:
        return 0.0, 0.0
    c = relief / 30.0
    mag = 10.0 ** math.floor(math.log10(c))
    n = c / mag
    value = (1.0 if n < 1.5 else 2.0 if n < 3.5 else 5.0 if n < 7.5 else 10.0) * mag
    return value, relief


def contour_suggestion(dtm):
    """优先用模块自带的 suggestContourInterval()；返回 (值 mm, 高差 mm)。"""
    value, relief = suggest_contour_interval_by_python(dtm)
    try:
        # 接口按 m 返回 => 换算成 mm
        return mm_len(float(dtm.suggestContourInterval())), relief
    except AttributeError:  # 老版本模块没有这个方法
        print("  （未找到 suggestContourInterval()，改用等价的 Python 实现）")
        return value, relief


def edge_length_stats(dtm, limit=EDGE_SAMPLE_TRIANGLES):
    """网格实际边长的分位（抽样）。返回 (样本数, p50, p90, p99, max) 或 None。"""
    verts = dtm.TINPoints
    tris = dtm.Triangles
    ntri = len(tris) // 3
    if ntri == 0 or len(verts) == 0:
        return None
    step = max(1, ntri // limit)
    lengths = []
    for t in range(0, ntri, step):
        i0, i1, i2 = tris[3 * t], tris[3 * t + 1], tris[3 * t + 2]
        p = (verts[i0], verts[i1], verts[i2])
        for a, b in ((0, 1), (1, 2), (2, 0)):
            dx = p[a].x - p[b].x
            dy = p[a].y - p[b].y
            dz = p[a].z - p[b].z
            lengths.append(math.sqrt(dx * dx + dy * dy + dz * dz))
    lengths.sort()
    n = len(lengths)
    return (n,) + tuple(lengths[min(n - 1, int(f * n))] for f in (0.5, 0.9, 0.99)) + (
        lengths[-1],
    )


def print_stats(dtm, prefix):
    """打印网格实际边长分位（判断阈值是否"只是在削外围"）。"""
    st = edge_length_stats(dtm)
    if not st:
        print("%s: 无三角网" % prefix)
        return
    n, p50, p90, p99, mx = st
    print("%s: 边长样本 %d；p50 %.1f / p90 %.1f / p99 %.1f / max %.1f mm"
          % ((prefix, n) + (p50, p90, p99, mx)))


def process(dtm, dry_run, want_stats, force):
    """处理单个 DTM 对象（MaxEdgeLength + ContourInterval）；返回是否应用了新值。"""
    print("\n==== %s (%s) ====" % (dtm.Name, dtm.Label))
    print("  输入顶点   : %d（散点 %d + 断线 %d + 挖孔 %d）"
          % (len(real_vertices(dtm.Points))
             + len(real_vertices(dtm.BreaklinePoints))
             + len(real_vertices(dtm.HolePoints)),
             len(real_vertices(dtm.Points)),
             len(real_vertices(dtm.BreaklinePoints)),
             len(real_vertices(dtm.HolePoints))))

    edge_value, _n_verts, spacing = suggestion(dtm)
    interval_value, relief = contour_suggestion(dtm)
    edge_current = to_mm(dtm.MaxEdgeLength)
    interval_current = to_mm(dtm.ContourInterval)

    # (属性名, 显示名, 当前值, 建议值, 出厂默认, 依据)
    jobs = [
        ("MaxEdgeLength", "最大边长", edge_current, edge_value, FACTORY_DEFAULT_MM,
         "%g x 估算点间距 %.1f mm" % (SPACING_FACTOR, spacing)),
        ("ContourInterval", "等高线间距", interval_current, interval_value,
         CONTOUR_FACTORY_DEFAULT_MM, "高差 %.1f mm / 30 取 1/2/5 档" % relief),
    ]

    apply_jobs = []
    for name, label, current, suggested, factory, basis in jobs:
        print("  %s: 当前 %.1f mm (%.3f m)" % (label, current, current / 1000.0))
        if not suggested > 0.0:
            print("    -> 估不出建议值（输入太少 / 无高差），跳过")
            continue
        print("    建议 %.1f mm (%.3f m)  [%s]" % (suggested, suggested / 1000.0, basis))
        if abs(current - factory) > 1e-9 and not force:
            print("    -- 当前值不是出厂默认，看起来是你自己设的：不覆盖（要改请加 force）")
            continue
        if dry_run:
            print("    -- dry-run：未修改该属性")
            continue
        apply_jobs.append((name, label, current, suggested))

    if not apply_jobs:
        if want_stats:
            print_stats(dtm, "  当前网格")
        return False

    before_tri = len(dtm.Triangles) // 3
    before_edge = len(dtm.Edges) // 2
    before_lines = len(dtm.ContourLines)
    t0 = time.time()
    for name, _label, _current, suggested in apply_jobs:
        setattr(dtm, name, suggested)  # 直接写数值 = 单位 mm（也可写 "30 m" 字符串）
    ok = bool(dtm.buildTIN())          # 用已存档的输入重建（顺带重提等高线）
    elapsed = time.time() - t0
    for _name, label, current, suggested in apply_jobs:
        print("  已应用 %s: %.1f -> %.1f mm" % (label, current, suggested))
    print("  重建       : %s（%.2f s）" % ("成功" if ok else "失败", elapsed))
    after_tri = len(dtm.Triangles) // 3
    print("  三角面     : %d -> %d" % (before_tri, after_tri))
    print("  边界边     : %d -> %d" % (before_edge, len(dtm.Edges) // 2))
    print("  等高线     : %d -> %d 条" % (before_lines, len(dtm.ContourLines)))
    if after_tri == 0:
        print("  !! 重建后没有三角形：MaxEdgeLength 对当前数据太低（改用 0 = 不限）")
    elif before_tri and after_tri < 0.5 * before_tri:
        print("  !! 三角形少了 50% 以上：MaxEdgeLength 偏低，请检查曲面是否被删碎")
    if not len(dtm.ContourLines):
        print("  !! 没有等高线：检查间距是否大于高差（间距 > 高差时一条都不出）")
    if want_stats:
        print_stats(dtm, "  新网格")
    return ok


def main(argv):
    path = None
    do_all = False
    dry_run = False
    want_stats = False
    do_save = False
    force = False
    for arg in argv:
        # FreeCADCmd 会把**脚本自身的路径**也放进 sys.argv（[exe, 脚本, ...用户参数]），
        # 必须先剔掉，否则会被当成要打开的文档。
        if arg.lower().endswith(".py"):
            continue
        # 选项两种写法都认：FreeCADCmd 会把 `--xxx` 当自己的开关（只打帮助不跑脚本），
        # 所以命令行里得写不带横线的 `xxx`；GUI 控制台里 `--xxx` 更顺手。
        low = arg.lower().lstrip("-")
        if low == "all":
            do_all = True
        elif low == "dry-run":
            dry_run = True
        elif low == "stats":
            want_stats = True
        elif low == "save":
            do_save = True
        elif low == "force":
            force = True
        elif arg.startswith("-"):
            print("忽略未知选项：%s" % arg)  # GUI 启动参数里可能有别的开关
        else:
            path = arg

    if path:
        if not os.path.isfile(path):
            print("找不到文件：%s" % path)
            return 2
        doc = App.openDocument(path)
    else:
        doc = App.ActiveDocument
    if doc is None:
        print("没有可用文档：请先打开一个含 DTM 的文档，或把文档路径作为参数传入")
        return 2

    dtms = [o for o in doc.Objects if o.TypeId == "SWDTM::FeatureDTM"]
    if not dtms:
        print("文档 '%s' 里没有 SWDTM::FeatureDTM 对象" % doc.Name)
        return 1
    if not do_all:
        dtms = dtms[:1]
    print("文档 '%s'：处理 %d 个 DTM 对象%s"
          % (doc.Name, len(dtms), "（--all）" if do_all else "（默认第一个，--all 处理全部）"))

    changed = 0
    for dtm in dtms:
        try:
            if process(dtm, dry_run, want_stats, force):
                changed += 1
        except Exception as exc:  # noqa: BLE001 - 单个对象失败不影响其余
            print("  !! 处理 %s 失败：%s" % (dtm.Name, exc))

    if changed and not dry_run:
        doc.recompute()
        if do_save:
            doc.save()
            print("\n已保存：%s" % doc.FileName)
        else:
            print("\n已修改 %d 个对象（**未保存**）：确认效果后手动保存，或加 --save" % changed)
    return 0


def _is_script_entry():
    """是否作为命令行脚本执行。

    FreeCAD 处理命令行 `*.py` 时走 `loadModule()`（按模块名 import，见
    `src/App/Application.cpp:2839-2849`），此时 `__name__` 是**模块名**而不是
    `"__main__"` —— 只判 `__name__` 会让脚本在 FreeCADCmd 下被**静默跳过**
    （无输出、退出码 0，本目录其它脚本都踩过这个坑）。所以再按文件名识别一次。
    """
    if __name__ == "__main__":
        return True
    return (
        os.path.basename(globals().get("__file__", "")).lower()
        == "example_dtm_autofit_max_edge.py"
    )


if _is_script_entry():
    # GUI 下不调 sys.exit（会打断事件循环），只看输出
    _rc = main(sys.argv[1:])
    try:
        sys.stdout.flush()  # FreeCAD 退出不保证刷出 Python 缓冲
        sys.stderr.flush()
    except Exception:  # noqa: BLE001 - 收尾阶段忽略
        pass
    if not App.GuiUp:
        sys.exit(_rc)
