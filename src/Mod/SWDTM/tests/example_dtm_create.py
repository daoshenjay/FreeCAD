# SPDX-License-Identifier: LGPL-2.1-or-later
"""SWDTM DTM 创建示例（GUI / 命令行均可运行）。

用法::

    命令行:  FreeCADCmd.exe <FreeCAD>\\Mod\\SWDTM\\tests\\example_dtm_create.py [points.xyz]
    GUI:     宏 -> 执行该脚本（或"宏 -> 宏..."里加载运行）

不给参数时用内置生成的山丘散点；给了 .xyz 文件路径则改用文件数据
（每行 "X Y Z"，单位 mm）。

示例要点：
  * 出厂默认只显示边界边线，这里演示如何切到三角面 + 贴图以外的显示组合；
  * 等高线按当前 ContourInterval（默认 2500 mm）提取；
  * buildTIN() 之后可以用 drape()/queryPoint() 做地形插值查询。

★ 单位约定：SWDTM 的 **Python 方法接口** 坐标/长度/面积/体积一律用米制基本
  单位（m / m^2 / m^3）；而 FreeCAD 属性（Points、TINPoints、MaxEdgeLength、
  ContourInterval ...）与 .FCStd 存档仍用内部毫米（mm）。
  本示例的数据与打印统一按 mm 描述（与属性口径一致），只在调用方法接口时用
  api_len()/api_pts() 换算成 m、在读返回值时用 mm_len()/mm_area()/mm_volume()
  换算回 mm。输出面板里的长度属性（如 MaxEdgeLength）则会直接按 m 打印。
"""

import math
import os
import sys

import FreeCAD as App

try:
    import SWDTM  # noqa: F401
except ImportError as exc:  # pragma: no cover
    print("无法导入 SWDTM 模块：%s" % exc)
    sys.exit(2)


# ---- 方法接口单位适配 -------------------------------------------------
# 接口入参/返回用「米」，属性与内部几何用「毫米」，这里做唯一换算出口。
MM_PER_M = 1000.0


def api_len(mm):
    """长度入参：mm -> m。"""
    return mm / MM_PER_M


def api_pts(points):
    """点列表入参：[(x, y, z), ...] mm -> m。"""
    return [(x / MM_PER_M, y / MM_PER_M, z / MM_PER_M) for (x, y, z) in points]


def mm_len(value):
    """长度返回：m -> mm。"""
    return value * MM_PER_M


def mm_area(value):
    """面积返回：m^2 -> mm^2。"""
    return value * 1.0e6


def mm_volume(value):
    """体积返回：m^3 -> mm^3。"""
    return value * 1.0e9


def make_hill_points(n=20, spacing=5000.0):
    """生成 n x n 的高斯山丘散点（单位 mm）：5 m 点距、95 m 见方、中心最高约 25 m。

    Z 由两部分构成：
      * 主体：25000 * exp(-r^2 / (2*sigma^2))，sigma = 半跨 * 0.6（约 28.5 m），
        一个平缓的高斯山丘（中心 25 m，四角约 1 m，落差约 24 m）；
      * 微起伏：±600 mm 的确定性周期扰动，模拟测量噪声/微地形。

    XY 上叠加 ±10% 点距（±500 mm）的确定性抖动：规则正方形网格的四点严格共圆，
    会让 Delaunay 的 in-circle 判定退化（只能任选对角线），抖动后即恢复正常。
    """
    points = []
    half = (n - 1) * spacing / 2.0
    sigma2 = (half * 0.6) ** 2
    seed = 20240920
    for i in range(n):
        for j in range(n):
            seed = (seed * 1103515245 + 12345) % (2**32)
            jx = ((seed / 2**32) - 0.5) * 0.2 * spacing
            seed = (seed * 1103515245 + 12345) % (2**32)
            jy = ((seed / 2**32) - 0.5) * 0.2 * spacing
            x = i * spacing + jx
            y = j * spacing + jy
            dx = x - half
            dy = y - half
            z = 25000.0 * math.exp(-(dx * dx + dy * dy) / (2.0 * sigma2))
            z += 300.0 * ((i * 7 + j * 13) % 5 - 2)
            points.append((x, y, z))
    return points


def document_names():
    """当前所有文档名（兼容 App.listDocuments() 返回 dict / list 的版本差异）。"""
    docs = App.listDocuments()
    if isinstance(docs, dict):
        return set(docs.keys())
    return set(getattr(d, "Name", str(d)) for d in docs)


def unique_doc_name(base):
    """文档名必须唯一；同一会话里反复运行脚本时自动加序号。

    注意：App.getDocument(不存在的名字) 会抛 NameError 而不是返回 None，
    因此这里用 listDocuments() 判断。
    """
    existing = document_names()
    name = base
    index = 1
    while name in existing:
        name = "%s_%d" % (base, index)
        index += 1
    return name


def create_dtm(xyz_path=None):
    doc = App.newDocument(unique_doc_name("DTMExample"))
    dtm = doc.addObject("SWDTM::FeatureDTM", "DTM")

    if xyz_path and os.path.isfile(xyz_path):
        print("从 XYZ 文件建网: %s" % xyz_path)
        if not dtm.loadXYZ(xyz_path):
            print("loadXYZ() 失败")
            return None
    else:
        points = make_hill_points()
        print("用内置山丘散点建网: %d 个点" % len(points))
        # buildTIN(points) 会先把散点写入 Points 属性，再用当前参数建网
        # （本示例的 points 是 mm 数据，接口按 m 收 => api_pts 换算）
        if not dtm.buildTIN(api_pts(points)):
            print("buildTIN() 失败")
            return None

    # 示例：显示三角面（出厂默认只显示边界边线），并给边界线留出对比
    dtm.ShowTriangles = True
    dtm.ShowEdges = True
    dtm.ShowContours = True

    doc.recompute()
    return dtm


def main():
    xyz_path = sys.argv[1] if len(sys.argv) > 1 else None
    dtm = create_dtm(xyz_path)
    if dtm is None:
        return 1

    info = dtm.info()
    print("\n=== DTM 统计 ===")
    for key in (
        "Points",
        "TINPoints",
        "Triangles",
        "Edges",
        "ContourLines",
        "ContourPoints",
        "EdgeMethod",
        "MaxEdgeLength",
        "ContourInterval",
        "ShowTriangles",
        "ShowEdges",
        "ShowContours",
        "EnableTexture",
    ):
        # info() 的长度字段（MaxEdgeLength / ContourInterval ...）按接口约定以 m 返回
        unit = " m" if key in ("MaxEdgeLength", "ContourInterval") else ""
        print("  %-16s = %s%s" % (key, info[key], unit))

    # 地形插值示例：取 DTM 包围盒中心（TINPoints 属性是 mm，接口入参/返回是 m）
    xs = [p.x for p in dtm.TINPoints]
    ys = [p.y for p in dtm.TINPoints]
    cx = (min(xs) + max(xs)) / 2.0
    cy = (min(ys) + max(ys)) / 2.0
    z, flag = dtm.drape(api_len(cx), api_len(cy))
    print("\ndrape(%.1f, %.1f) -> z = %.3f mm, drapeFlag = %d" % (cx, cy, mm_len(z), flag))
    attributes = dtm.queryPoint(api_len(cx), api_len(cy))
    print(
        "queryPoint 坡度 %.3f deg / %.3f %%，坡向 %.3f deg"
        % (attributes["Slope"], attributes["SlopePercent"], attributes["Aspect"])
    )

    # 对象层操作示例（不重建三角网，直接在缓存 TIN 上做）
    #   1) 到设计平面的挖填方（这里用刚才查询到的地面高程当设计面）
    #      z 是 drape() 的返回值 => 已经是米，正好直接作为接口入参
    vol = dtm.volumeToPlane(z)
    print(
        "\nvolumeToPlane(%.1f) -> 挖 %.4e / 填 %.4e / 差 %.4e mm^3；投影面积 %.4e mm^2"
        % (
            vol["Elevation"],
            mm_volume(vol["Cut"]),
            mm_volume(vol["Fill"]),
            mm_volume(vol["Balance"]),
            mm_area(vol["Area"]),
        )
    )

    #   2) 两曲面挖填方：把同一地形整体抬高 1 m 当"设计面"，体积应为 面积 × 1 m
    design = dtm.Document.addObject("SWDTM::FeatureDTM", "DTM_design")
    try:
        raised = [(p.x, p.y, p.z + 1000.0) for p in dtm.TINPoints]
        if design.buildTIN(api_pts(raised)):
            vol2 = dtm.volumeToSurface(design)
            print(
                "volumeToSurface(抬高 1 m 的设计面) -> 挖 %.4e / 填 %.4e mm^3"
                "（面积 %.4e mm^2，填方应 ≈ 面积×1000）"
                % (mm_volume(vol2["Cut"]), mm_volume(vol2["Fill"]), mm_area(vol2["Area"]))
            )
    finally:
        dtm.Document.removeObject(design.Name)

    #   3) 折线贴合出断面
    section = dtm.drapeLine(api_pts([(cx - 30000.0, cy, 0.0), (cx, cy, 0.0), (cx + 30000.0, cy, 0.0)]))
    if section:
        print(
            "drapeLine() -> %d 个采样点；中段 z=%.1f mm，type=%d"
            % (
                len(section),
                mm_len(section[len(section) // 2][2]),
                section[len(section) // 2][3],
            )
        )

    #   4) 按多边形挖孔（孔内变 void，drape 会返回 flag=2）
    r = 20000.0
    hole_square = [
        (cx - r, cy - r, 0.0),
        (cx + r, cy - r, 0.0),
        (cx + r, cy + r, 0.0),
        (cx - r, cy + r, 0.0),
    ]
    if dtm.cutHole(api_pts(hole_square)):
        _zh, flag_hole = dtm.drape(api_len(cx), api_len(cy))
        print(
            "cutHole() -> 孔心 drapeFlag = %d（2 = 在 void 内），孔边界 %d 条"
            % (flag_hole, len(dtm.voids()))
        )

    #   5) 按多边形裁剪（只保留一个大正方形；注意别用"刚被挖掉的那块"，
    #      否则保留下来的区域正好是 void，结果会没有三角形）
    big = 35000.0
    keep_square = [
        (cx - big, cy - big, 0.0),
        (cx + big, cy - big, 0.0),
        (cx + big, cy + big, 0.0),
        (cx - big, cy + big, 0.0),
    ]
    if dtm.clipToPolygon(api_pts(keep_square), True):
        print(
            "clipToPolygon(keepInside=True) -> 三角形 %d 个（裁剪前 %d 个）"
            % (dtm.info()["Triangles"], info["Triangles"])
        )

    #   6) 合并：把沿 X 平移 20 m 的另一块地形并进来（源对象只读）
    #      注意：此时 dtm 已被上一步裁剪过，所以并入的是"裁剪后曲面平移 20 m 的副本"
    merge_src = dtm.Document.addObject("SWDTM::FeatureDTM", "DTM_merge_src")
    try:
        if merge_src.buildTIN(api_pts([(p.x + 20000.0, p.y, p.z) for p in dtm.TINPoints])):
            tris_before_merge = dtm.info()["Triangles"]
            if dtm.mergeTIN(merge_src):
                print(
                    "mergeTIN() -> 三角形 %d 个（合并前 %d 个），源对象未被修改"
                    % (dtm.info()["Triangles"], tris_before_merge)
                )
    finally:
        dtm.Document.removeObject(merge_src.Name)

    # 还原：裁剪/合并会替换缓存，用属性里保存的输入重建即可回到原始状态
    dtm.buildTIN()
    print("已用存档输入重建还原：三角形 %d 个" % dtm.info()["Triangles"])

    #   7) 导出为网格：toMeshObject()（Mesh 在运行期导入，App 不依赖 Mesh 模块）
    try:
        import Mesh  # noqa: F401
    except ImportError:
        print("toMeshObject() 跳过：本构建没有 Mesh 模块")
    else:
        mesh_obj = dtm.toMeshObject("DTM_hill_Mesh")
        if mesh_obj is not None:
            print(
                "toMeshObject() -> %s：%d 点 / %d 面（可用 Mesh 工作台继续导出 STL/OBJ）"
                % (mesh_obj.Name, mesh_obj.Mesh.CountPoints, mesh_obj.Mesh.CountFacets)
            )

    #   8) 坡度/坡向分析：逐三角形属性 + 面积统计 + 两曲面边坡线
    n_tri = dtm.triangleAttributes()
    if n_tri > 0:
        slopes = list(dtm.TriangleSlopes)
        print(
            "triangleAttributes() -> %d 个三角形，坡度 %.3f°..%.3f°（平均 %.3f°）"
            % (n_tri, min(slopes), max(slopes), sum(slopes) / len(slopes))
        )

    areas = dtm.slopeAreas()
    if areas["Ok"]:
        print(
            "slopeAreas() -> 投影面积 %.4e mm^2 / 展开坡面面积 %.4e mm^2（比值 %.4f）"
            % (mm_area(areas["FlatArea"]), mm_area(areas["SlopeArea"]), areas["Ratio"])
        )

    # 分层土方（基坑分层开挖 / 道路分层借方）：按高程分成两层统计
    zs = [p.z for p in dtm.TINPoints]
    z_mid = 0.5 * (min(zs) + max(zs))
    banded = dtm.volumeToPlane(
        api_len(z_mid),
        None,
        [[api_len(min(zs) - 1.0), api_len(z_mid)], [api_len(z_mid), api_len(max(zs) + 1.0)]],
    )
    if banded["Ok"]:
        for band in banded["Bands"]:
            print(
                "  分层 [%.0f, %.0f] mm：挖 %.4e / 填 %.4e mm^3"
                % (
                    mm_len(band["Low"]),
                    mm_len(band["High"]),
                    mm_volume(band["Cut"]),
                    mm_volume(band["Fill"]),
                )
            )

    # 积水盆地（基坑/路基雨后积水）：地形中心点分析
    xs = [p.x for p in dtm.TINPoints]
    ys = [p.y for p in dtm.TINPoints]
    pond = dtm.pondAt(
        api_len(0.5 * (min(xs) + max(xs))), api_len(0.5 * (min(ys) + max(ys)))
    )
    if pond["Ok"]:
        print(
            "pondAt() -> 判定盆地=%s，水面 %.1f mm，水深 %.1f mm，积水面积 %.3e mm^2，积水量 %.3e mm^3"
            % (
                "是" if pond["Determined"] else "否",
                mm_len(pond["Elevation"]),
                mm_len(pond["Depth"]),
                mm_area(pond["Area"]),
                mm_volume(pond["Volume"]),
            )
        )

    # 两曲面边坡线：把同一曲面整体抬高 10 m 当作第二块面（源对象只读）
    line_src = dtm.Document.addObject("SWDTM::FeatureDTM", "DTM_slope_lines_src")
    try:
        if line_src.buildTIN(api_pts([(p.x, p.y, p.z + 10000.0) for p in dtm.TINPoints])):
            # 间隔入参按 m（= 20 m / 5 m）
            n_seg = dtm.slopeLinesFrom(line_src, api_len(20000.0), api_len(5000.0))
            if n_seg >= 0:
                print("slopeLinesFrom() -> %d 段边坡线（主间隔 20 m / 次间隔 5 m）" % n_seg)
    finally:
        dtm.Document.removeObject(line_src.Name)

    # GUI 下把视图对准新建的 DTM
    if App.GuiUp:
        try:
            import FreeCADGui as Gui

            Gui.SendMsgToActiveView("ViewFit")
        except Exception as exc:  # noqa: BLE001 - 无 3D 视图等场景忽略
            print("ViewFit 跳过：%s" % exc)

    print("\n完成。可在属性面板调整 ShowTriangles/ContourInterval/EdgeMethod 等参数。")
    return 0


if __name__ == "__main__":
    # GUI 下不调用 sys.exit，避免 SystemExit 影响 FreeCAD 事件循环
    _rc = main()
    try:
        sys.stdout.flush()  # FreeCAD 退出不保证刷出 Python 缓冲（否则示例输出会丢）
        sys.stderr.flush()
    except Exception:  # noqa: BLE001 - 收尾阶段忽略
        pass
    if not App.GuiUp:
        sys.exit(_rc)
