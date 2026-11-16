r"""生成 SWDTM 六个"操作类"命令所需的 .FCStd 测试文档（输出到本目录 data/）。

前三个命令自带数据、不需要文档：
  * SWDTM_Test            —— 内置 Matterhorn 示例点云；
  * SWDTM_CreateDTM       —— 直接建新对象；
  * SWDTM_TextLayerDTM    —— 由 DWG 导入的 .fcstd 提供数据。

其余六个命令要么需要"两块已建网曲面"，要么需要"参考文档里的 DWG 折线"，本脚本专门造：

  data/SWDTM_Test_TwoSurfaces.FCStd
      DTM_Ground   地面（12×12 山丘散点，Z 中心约 +20 m）
      DTM_Design   地面整体抬高 10 m 的副本   → Volume(与另一块 DTM) / SlopeLines
      DTM_Patch_E  地面沿 X 平移 20 m 的副本（与地面部分重叠）→ Merge
  data/SWDTM_Test_Polygon.FCStd
      DTM_Ground    同上地面
      POLY_RedLine  SWDWG::DWGLineGroup，图层 REDLINE，闭合五边形（米）→ CutHole / ClipByPolygon
      LINE_Section  SWDWG::DWGLineGroup，图层 SECTION，开放折线（米）→ Section

用法（freecadcmd 或 FreeCADCmd.exe 均可）：

    FreeCADCmd.exe <FreeCAD>\Mod\SWDTM\tests\make_test_docs.py

两种场景都**先把 TIN 建好再保存**，所以文档打开就能看到地形；
但 TIN 缓存本身不落盘（模块设计如此），六个命令在动手前会自动按存档输入重建一次，
因此打开文档后直接点命令即可，不必先跑 Python 的 buildTIN()。

折线坐标以**米**存放：命令对话框里"源长度单位"默认就是"米 -> ×1000 mm"，
保持默认即可对上（FreeCAD 内部一律 mm）。
"""

import math
import os
import sys

import FreeCAD as App

try:
    import Part
except ImportError:  # Part 是 SWDWG 折线形状的载体，必须有
    print("[DOCS] 无法 import Part，无法生成折线场景")
    raise

DATA_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "data")

# ---- 方法接口单位适配 -------------------------------------------------
# SWDTM 的 Python 方法接口按 **米(m)** 收坐标/长度，而属性（Points 等）与内部
# 几何按 **毫米(mm)**。本脚本的数据用 mm 描述，调用 buildTIN() 时换算成 m。
MM_PER_M = 1000.0


def api_pts(points):
    """点列表入参：[(x, y, z), ...] mm -> m。"""
    return [(x / MM_PER_M, y / MM_PER_M, z / MM_PER_M) for (x, y, z) in points]


def hill_points(n=12, spacing=20000.0):
    """12x12 山丘散点（mm）：Z = 20000 - 2e-6*(dx^2+dy^2)，中心约 +20 m，边缘约 -4 m。"""
    points = []
    half = (n - 1) * spacing / 2.0
    for i in range(n):
        for j in range(n):
            x = i * spacing - half
            y = j * spacing - half
            z = 20000.0 - 2.0e-6 * (x * x + y * y)
            points.append((x, y, z))
    return points


def snapshot(path):
    """把文档另存到 path（目录自动创建）。"""
    os.makedirs(os.path.dirname(path), exist_ok=True)
    App.ActiveDocument.saveAs(path)
    print("[DOCS] 已写出 %s  (%d bytes)" % (path, os.path.getsize(path)))


def build_dtm(doc, name, points, label):
    """按散点建 DTM 并建好 TIN（保存前建网，文档打开即有地形）。"""
    obj = doc.addObject("SWDTM::FeatureDTM", name)
    obj.Label = label
    obj.Points = points            # 属性用 mm
    ok = obj.buildTIN(api_pts(points))  # 方法接口用 m
    info = obj.info()
    print(
        "[DOCS]   %-12s %s：%d 点 -> %d 三角面"
        % (name, "建网成功" if ok else "建网失败", info["TINPoints"], info["Triangles"])
    )
    return obj


def make_line_group(doc, name, label, layer, metres):
    """造一个 SWDWG::DWGLineGroup（模拟 DWG 导入的线对象）。

    SWDTM 的三个折线命令读的就是它的 Layer + DWGSourceShape（OCC 形状），
    按端点把边串成折线还原顶点顺序，所以这里用 Part.makePolygon 造多段线即可。
    """
    obj = doc.addObject("SWDWG::DWGLineGroup", name)
    obj.Label = label
    obj.Layer = layer
    obj.DWGSourceShape = Part.makePolygon([App.Vector(x, y, 0.0) for x, y in metres])
    print(
        "[DOCS]   %-12s 图层 %-8s %d 顶点 / %d 边"
        % (name, layer, len(metres), len(obj.DWGSourceShape.Edges))
    )
    return obj


def doc_two_surfaces():
    """两块曲面：Volume(两曲面) / Merge / SlopeLines 用。"""
    doc = App.newDocument("SWDTM_Test_TwoSurfaces")
    pts = hill_points()

    build_dtm(doc, "DTM_Ground", pts, "Ground DTM (12x12 hill, mm)")
    raised = [(x, y, z + 10000.0) for (x, y, z) in pts]
    build_dtm(doc, "DTM_Design", raised, "Design surface (+10 m of ground)")
    shifted = [(x + 20000.0, y, z) for (x, y, z) in pts]
    build_dtm(doc, "DTM_Patch_E", shifted, "East patch (+20 m in X, overlaps ground)")

    snapshot(os.path.join(DATA_DIR, "SWDTM_Test_TwoSurfaces.FCStd"))
    App.closeDocument(doc.Name)


def doc_polygon():
    """折线场景：CutHole / ClipByPolygon / Section 用。坐标单位 = 米（对话框默认单位）。"""
    doc = App.newDocument("SWDTM_Test_Polygon")
    build_dtm(doc, "DTM_Ground", hill_points(), "Ground DTM (12x12 hill, mm)")

    # 闭合五边形（米）：地形范围 ±110 m，这里外接圆半径 30 m，稳稳落在中间。
    # ⚠️ 形状是"验证过库能干净处理"的那一个：库的 INTERNAL 挖孔对个别多边形
    #    几何会报 `Line Before Point Insert Error`（实测：同一个五边形 r=33.3 m
    #    失败、把它旋转 90° 就成功；方块 20~200 m 全部成功）。改这个半径/朝向
    #    前请先用 data 目录跑一遍 tests/_verify_docs.py 之类的验证。
    red_r = 30.0
    redline = [
        (red_r * math.cos(2 * math.pi * i / 5), red_r * math.sin(2 * math.pi * i / 5))
        for i in range(5)
    ]
    redline.append(redline[0])  # 显式闭合（命令内部也会补，双保险）
    make_line_group(doc, "POLY_RedLine", "Red line (closed pentagon, m)", "REDLINE", redline)

    # 开放折线（米）：横穿地形的断面线，4 个折点
    section = [(-100.0, 25.0), (-30.0, 45.0), (30.0, 10.0), (100.0, 25.0)]
    make_line_group(doc, "LINE_Section", "Section line (m)", "SECTION", section)

    snapshot(os.path.join(DATA_DIR, "SWDTM_Test_Polygon.FCStd"))
    App.closeDocument(doc.Name)


def main():
    print("[DOCS] 生成 SWDTM 测试文档到 %s" % DATA_DIR)
    print("[DOCS] 场景 1：两块曲面（Volume / Merge / SlopeLines）")
    doc_two_surfaces()
    print("[DOCS] 场景 2：折线（CutHole / ClipByPolygon / Section）")
    doc_polygon()
    print("[DOCS] 完成。用法见文件头注释；折线场景的单位下拉保持默认“米”即可。")
    return 0


def _is_script_entry():
    """是否作为命令行脚本执行。

    FreeCAD 处理命令行 `*.py` 时走 `loadModule()`（按模块名 import），此时 `__name__`
    是模块名而不是 `"__main__"` —— 只判 `__name__` 会让脚本在 FreeCADCmd 下被**静默跳过**
    （与 `test_dtm_api.py` 同一个坑）。所以再按文件名识别一次。
    """
    if __name__ == "__main__":
        return True
    return os.path.basename(globals().get("__file__", "")).lower() == "make_test_docs.py"


if _is_script_entry():
    _rc = main()
    # FreeCAD 退出时不保证把 Python 缓冲刷出去（test_dtm_api.py 里同样显式 flush）
    try:
        sys.stdout.flush()
        sys.stderr.flush()
    except Exception:  # noqa: BLE001 - 收尾阶段忽略
        pass
    if not App.GuiUp:
        sys.exit(_rc)
