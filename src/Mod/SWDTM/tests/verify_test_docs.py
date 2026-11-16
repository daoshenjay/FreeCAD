r"""验证 tests/data 下的 .FCStd 测试文档真的能让六个命令用起来。

按命令的真实用法逐条走（与 GUI 命令同一批 API）：

  * 重开文档后 TIN 缓存必须为空（缓存不落盘，模块设计如此）
    → `ensureTinCache()` 应能按存档输入自动重建；
  * 两块曲面场景：`volumeToSurface()` / `slopeLinesFrom()` 应出结果；
  * 折线场景：从 SWDWG::DWGLineGroup 读出折线（模拟 C++ 的端点串链）
    → `cutHole()` / `sectionAlong()` 应成功。

改动 `make_test_docs.py` 里的地形/多边形后请重跑本脚本：

    FreeCADCmd.exe <FreeCAD>\Mod\SWDTM\tests\verify_test_docs.py

输出以 `[SUMMARY] docs=OK` 结束表示可用；任何断言失败都会打印 `[VERIFY] 失败`。
"""

import os
import sys

import FreeCAD as App

DATA_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "data")

# ---- 方法接口单位适配 -------------------------------------------------
# SWDTM 的 Python 方法接口按 **米(m)** 收发坐标/长度；属性与内部几何按 mm。
# wire_vertices_mm() 还原出的折线是 mm，调用接口前先换算成 m。
MM_PER_M = 1000.0


def api_len(mm):
    """长度入参：mm -> m。"""
    return mm / MM_PER_M


def api_pts(points):
    """点列表入参：[(x, y, z), ...] mm -> m。"""
    return [(x / MM_PER_M, y / MM_PER_M, z / MM_PER_M) for (x, y, z) in points]


def mm_area(value):
    """面积返回：m^2 -> mm^2。"""
    return value * 1.0e6


def mm_volume(value):
    """体积返回：m^3 -> mm^3。"""
    return value * 1.0e9


def wire_vertices_mm(obj):
    """把 DWGLineGroup 的 OCC 形状按边顺序还原成折线顶点（×1000 换成 mm）。

    与 C++ `collectLayerContourPolylines` 的思路一致：DWG 线对象的每条边端点
    即折线顶点（这里的形状很简单，直接按边顺序取即可）。
    """
    wire = obj.DWGSourceShape.Wires[0]
    pts = [e.Vertexes[0].Point for e in wire.Edges]
    pts.append(wire.Edges[-1].Vertexes[-1].Point)
    return [(p.x * 1000.0, p.y * 1000.0, p.z * 1000.0) for p in pts]


def check_two_surfaces():
    path = os.path.join(DATA_DIR, "SWDTM_Test_TwoSurfaces.FCStd")
    doc = App.openDocument(path)
    try:
        print("[VERIFY] TwoSurfaces 对象 = %s" % sorted(o.Name for o in doc.Objects))
        ground = doc.getObject("DTM_Ground")
        design = doc.getObject("DTM_Design")
        patch = doc.getObject("DTM_Patch_E")

        info = ground.info()
        print("[VERIFY] 重开后 DTM_Ground: Points=%d TINPoints=%d Triangles=%d HasTINCache=%s"
              % (info["Points"], info["TINPoints"], info["Triangles"], info["HasTINCache"]))
        assert not info["HasTINCache"], "缓存不该被保存（模块设计如此）"

        assert ground.ensureTinCache(), "ensureTinCache 应能按存档输入重建"
        print("[VERIFY] ensureTinCache(Ground) -> True, TINPoints=%d Triangles=%d"
              % (ground.info()["TINPoints"], ground.info()["Triangles"]))
        assert ground.ensureTinCache(), "第二次调用应直接命中缓存"

        assert design.ensureTinCache() and patch.ensureTinCache()
        res = ground.volumeToSurface(design)
        print("[VERIFY] volumeToSurface(Design): cut=%.3e fill=%.3e area=%.3e mm^3/mm^2"
              % (mm_volume(res["Cut"]), mm_volume(res["Fill"]), mm_area(res["Area"])))
        assert res["Fill"] > 0 and res["Cut"] <= 1e-6, "设计面抬高 10 m 应全为填方"
        # 间隔入参按 m（= 20 m / 5 m）
        n = ground.slopeLinesFrom(patch, api_len(20000.0), api_len(5000.0))
        print("[VERIFY] slopeLinesFrom(Patch, 20 m/5 m) -> %d 段" % n)
        assert n > 0, "边坡线应有结果"
    finally:
        sys.stdout.flush()
        App.closeDocument(doc.Name)


def check_polygon():
    path = os.path.join(DATA_DIR, "SWDTM_Test_Polygon.FCStd")
    doc = App.openDocument(path)
    try:
        print("[VERIFY] Polygon 对象 = %s" % sorted(o.Name for o in doc.Objects))
        red = doc.getObject("POLY_RedLine")
        sec = doc.getObject("LINE_Section")
        print("[VERIFY] POLY_RedLine: 类型=%s 图层=%s 边=%d"
              % (red.TypeId, red.Layer, len(red.DWGSourceShape.Edges)))
        print("[VERIFY] LINE_Section: 类型=%s 图层=%s 边=%d"
              % (sec.TypeId, sec.Layer, len(sec.DWGSourceShape.Edges)))

        poly = wire_vertices_mm(red)
        xs = [p[0] for p in poly]
        ys = [p[1] for p in poly]
        print("[VERIFY] 红线还原 %d 顶点, 范围 X %.0f..%.0f  Y %.0f..%.0f mm"
              % (len(poly), min(xs), max(xs), min(ys), max(ys)))
        assert len(poly) >= 5, "闭合五边形至少 5 个顶点（含闭合点）"

        ground = doc.getObject("DTM_Ground")
        assert ground.ensureTinCache()
        tri_before = ground.info()["Triangles"]
        assert ground.cutHole(api_pts(poly)), "cutHole 应成功（多边形需是库能处理的形状）"
        info = ground.info()
        print("[VERIFY] cutHole: 三角形 %d -> %d, VoidLines=%d"
              % (tri_before, info["Triangles"], len(ground.VoidLines)))
        assert len(ground.VoidLines) == 1, "应提取到 1 条孔洞边界"

        section = wire_vertices_mm(sec)
        print("[VERIFY] 断面折线还原 %d 顶点" % len(section))
        n = ground.sectionAlong(api_pts(section))
        zs = [p.z for p in ground.SectionPoints]
        print("[VERIFY] sectionAlong -> %d 个采样点, 高程 %.1f..%.1f mm" % (n, min(zs), max(zs)))
        assert n > 0, "断面应有采样点"
    finally:
        sys.stdout.flush()
        App.closeDocument(doc.Name)


def main():
    print("=== 测试文档验证 ===")
    ok = True
    try:
        check_two_surfaces()
        check_polygon()
    except Exception as exc:  # noqa: BLE001 - 失败也要打印汇总
        import traceback

        traceback.print_exc()
        print("[VERIFY] 失败: %r" % (exc,))
        ok = False
    print("[SUMMARY] docs=%s" % ("OK" if ok else "FAILED"))
    return 0 if ok else 1


def _is_script_entry():
    """是否作为命令行脚本执行（FreeCAD 按模块名加载脚本，__name__ 不是 "__main__"）。"""
    if __name__ == "__main__":
        return True
    return os.path.basename(globals().get("__file__", "")).lower() == "verify_test_docs.py"


if _is_script_entry():
    _rc = main()
    try:
        sys.stdout.flush()
        sys.stderr.flush()
    except Exception:  # noqa: BLE001 - 收尾阶段忽略
        pass
    if not App.GuiUp:
        sys.exit(_rc)
