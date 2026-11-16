# SPDX-License-Identifier: LGPL-2.1-or-later
r"""SWDTM `FeatureDTM.layerPolylines()` 专项测试 / 演练脚本（无界面）。

用法（在 FreeCAD 安装目录的 bin 下）::

    :: 1) 内置合成数据：验证接口行为（不需要任何 DWG 数据）
    FreeCADCmd.exe <FreeCAD>\Mod\SWDTM\tests\test_layer_polylines.py

    :: 2) 真实参考文档（DWG 导入出的 .fcstd）：扫描其图层并逐层提取折线
    FreeCADCmd.exe <FreeCAD>\Mod\SWDTM\tests\test_layer_polylines.py D:\dwg\ref.fcstd

    :: 3) 只提取指定图层（可给多个）
    FreeCADCmd.exe <FreeCAD>\Mod\SWDTM\tests\test_layer_polylines.py D:\dwg\ref.fcstd CONTOUR MINOR

说明：
  * 接口签名 `layerPolylines(layers[, document])`：**不传单位**；
    `DWGSourceShape` 里存的是 FreeCAD 内部 **mm**（SWDWG 导入时已按图纸
    `$INSUNITS` 缩放），接口自动换算，**返回的坐标单位是米**。
  * `document` 可传文档名或 Document 对象；省略时扫描本对象所属文档。
    DWG 参考文档通常不是 DTM 所在文档，所以脚本里显式传参考文档。
  * 退出码 0 = 全部通过（合成数据部分），1 = 有检查项失败。
"""

import os
import sys

import FreeCAD as App

try:
    import SWDTM  # noqa: F401  确保 SWDTM::FeatureDTM 已注册
except ImportError as exc:  # pragma: no cover
    print("无法导入 SWDTM 模块：%s" % exc)
    sys.exit(2)

FAILURES = []
CHECKS = [0]


def check(condition, message):
    """记录并打印一条断言结果。"""
    CHECKS[0] += 1
    print("[%s] %s" % ("PASS" if condition else "FAIL", message))
    if not condition:
        FAILURES.append(message)
    return bool(condition)


# ----------------------------------------------------------------------
# 合成数据：三个图层的 DWG 线对象（几何按 FreeCAD 内部 mm 存放）
# ----------------------------------------------------------------------
def make_synthetic_doc():
    """造一个含 4 个 DWGLineGroup 的参考文档（3 个图层）。"""
    import Part

    doc = App.newDocument("SWDTM_layerpoly_synth")
    # CONTOUR：一条 3 点折线（0 -> 10 m -> 20 m）
    a = doc.addObject("SWDWG::DWGLineGroup", "LG_Contour")
    a.Layer = "CONTOUR"
    a.DWGSourceShape = Part.makePolygon(
        [
            App.Vector(0.0, 0.0, 0.0),
            App.Vector(10000.0, 0.0, 1000.0),
            App.Vector(20000.0, 0.0, 2000.0),
        ]
    )
    # MINOR：一条 3 点折线（偏移 y=5 m）
    b = doc.addObject("SWDWG::DWGLineGroup", "LG_Minor")
    b.Layer = "MINOR"
    b.DWGSourceShape = Part.makePolygon(
        [
            App.Vector(0.0, 5000.0, 500.0),
            App.Vector(15000.0, 5000.0, 1500.0),
            App.Vector(30000.0, 5000.0, 2500.0),
        ]
    )
    # CLOSED：闭合三角形（4 个输入点，串链后应输出 3 点）
    c = doc.addObject("SWDWG::DWGLineGroup", "LG_Closed")
    c.Layer = "CLOSED"
    c.DWGSourceShape = Part.makePolygon(
        [
            App.Vector(0.0, 0.0, 0.0),
            App.Vector(10000.0, 0.0, 0.0),
            App.Vector(5000.0, 8000.0, 0.0),
            App.Vector(0.0, 0.0, 0.0),
        ]
    )
    # CONTOUR 图层再放一个对象：同图层多个对象的结果应合并
    d = doc.addObject("SWDWG::DWGLineGroup", "LG_Contour2")
    d.Layer = "CONTOUR"
    d.DWGSourceShape = Part.makePolygon(
        [
            App.Vector(0.0, 10000.0, 3000.0),
            App.Vector(5000.0, 10000.0, 3500.0),
        ]
    )
    return doc


def run_synthetic(dtm):
    """合成数据上的完整断言。"""
    ref = make_synthetic_doc()
    try:
        print("\n--- 1) 多图层合并（CONTOUR + MINOR）---")
        lines = dtm.layerPolylines(["CONTOUR", "MINOR"], ref)
        # CONTOUR 图层有 2 个对象 => 2 条折线；MINOR 1 条
        check(len(lines) == 3, "多图层合并提取到 %d 条折线（期望 3）" % len(lines))
        counts = [len(ln) for ln in lines]
        check(
            counts == [3, 2, 3],
            "各折线顶点数 %s（期望 [3, 2, 3]：CONTOUR 两条 + MINOR 一条）" % counts,
        )
        if lines:
            head = lines[0][0]
            check(
                abs(head[0]) < 1e-9 and abs(head[1]) < 1e-9 and abs(head[2]) < 1e-9,
                "首点坐标 (%.4f, %.4f, %.4f) m" % head,
            )
            second = lines[0][1]
            check(
                abs(second[0] - 10.0) < 1e-9 and abs(second[2] - 1.0) < 1e-9,
                "内部 mm 自动换算为米：10000 mm -> %.4f m，1000 mm -> %.4f m"
                % (second[0], second[2]),
            )

        print("\n--- 2) 单个图层名（str）与文档名 ---")
        check(
            len(dtm.layerPolylines("CONTOUR", ref)) == 2,
            "CONTOUR 图层 2 个对象 -> 2 条折线（%d）"
            % len(dtm.layerPolylines("CONTOUR", ref)),
        )
        check(
            len(dtm.layerPolylines("CONTOUR", ref.Name)) == 2,
            "document 也可传文档名（%s）" % ref.Name,
        )

        print("\n--- 3) 省略 document（默认扫描 DTM 所在文档）---")
        check(
            dtm.layerPolylines("CONTOUR") == [],
            "DTM 所在文档里没有该图层 -> 返回空列表",
        )

        print("\n--- 4) 闭环不重复首点 ---")
        loop = dtm.layerPolylines("CLOSED", ref)
        check(
            len(loop) == 1 and len(loop[0]) == 3,
            "闭合三角形输入 4 点 -> 输出 %d 条 / %d 点（期望 1 / 3）"
            % (len(loop), len(loop[0]) if loop else -1),
        )

        print("\n--- 5) 边界与错误分支 ---")
        check(dtm.layerPolylines("NO_SUCH_LAYER", ref) == [], "不存在的图层返回空列表")
        check(dtm.layerPolylines([], ref) == [], "空图层列表返回空结果")
        try:
            dtm.layerPolylines("CONTOUR", "NoSuchDocument")
        except ValueError:
            check(True, "未知文档名抛 ValueError")
        else:
            check(False, "未知文档名应抛 ValueError")
        try:
            dtm.layerPolylines([1], ref)
        except TypeError:
            check(True, "layers 序列含非字符串抛 TypeError")
        else:
            check(False, "layers 含非字符串项应抛 TypeError")

        print("\n--- 6) 提取结果直接作为硬断线建网 ---")
        probe = ref.addObject("SWDTM::FeatureDTM", "DTM_probe")
        try:
            pts = [(0.0, 0.0, 0.0), (30.0, 0.0, 3.0), (0.0, 30.0, 1.5), (30.0, 30.0, 4.5)]
            ok = bool(probe.buildTIN(pts, lines))
            check(ok, "buildTIN(points, breaklines) 成功")
            n_bl = probe.info()["BreaklinePoints"]
            check(
                n_bl == sum(counts),
                "硬断线顶点写入属性（%d，期望 %d）" % (n_bl, sum(counts)),
            )
        finally:
            ref.removeObject(probe.Name)
    finally:
        App.closeDocument(ref.Name)


# ----------------------------------------------------------------------
# 真实参考文档：扫描图层 -> 逐层提取 -> 打印统计
# ----------------------------------------------------------------------
def scan_layers(doc):
    """返回 [(图层名, DWGLineGroup 对象数), ...]（按图层名排序）。"""
    counts = {}
    for obj in doc.Objects:
        if obj.TypeId != "SWDWG::DWGLineGroup":
            continue
        layer = getattr(obj, "Layer", "") or "(no layer)"
        counts[layer] = counts.get(layer, 0) + 1
    return sorted(counts.items())


def run_reference(dtm, path, wanted):
    """在真实参考文档上演练：打印图层分布与每层折线的规模/包围盒。"""
    doc = App.openDocument(path)
    try:
        layers = scan_layers(doc)
        print("\n参考文档 '%s'：%d 个对象，%d 个 DWG 线图层" % (doc.Name, len(doc.Objects), len(layers)))
        for name, count in layers:
            print("  图层 %-24s %d 个线对象" % (name, count))
        if not layers:
            print("[WARN] 文档里没有 SWDWG::DWGLineGroup 对象（不是 DWG 导入的 .fcstd？）")
            return

        targets = [n for n, _ in layers] if not wanted else list(wanted)
        if wanted:
            missing = [n for n in wanted if n not in dict(layers)]
            if missing:
                print("[WARN] 文档里没有这些图层：%s" % ", ".join(missing))

        print("\n逐层提取（坐标单位：米）")
        total_lines = 0
        total_verts = 0
        for name in targets:
            lines = dtm.layerPolylines(name, doc)
            total_lines += len(lines)
            verts = sum(len(ln) for ln in lines)
            total_verts += verts
            if not lines:
                print("  图层 %-24s -> 0 条折线" % name)
                continue
            xs = [p[0] for ln in lines for p in ln]
            ys = [p[1] for ln in lines for p in ln]
            zs = [p[2] for ln in lines for p in ln]
            print(
                "  图层 %-24s -> %3d 条折线 / %6d 顶点；"
                "X %.1f..%.1f  Y %.1f..%.1f  Z %.1f..%.1f m"
                % (name, len(lines), verts, min(xs), max(xs), min(ys), max(ys), min(zs), max(zs))
            )
            longest = max(lines, key=len)
            print("      最长一条 %d 顶点，前 3 点：%s" % (len(longest), longest[:3]))
        print("\n合计：%d 条折线 / %d 顶点" % (total_lines, total_verts))
        if total_lines == 0:
            print("[WARN] 没有提取到任何折线：确认图层名，且对象确实带 DWGSourceShape 几何")
    finally:
        App.closeDocument(doc.Name)


def main(argv):
    path = None
    wanted = []
    for arg in argv:
        if arg.lower().endswith(".py"):
            continue  # FreeCADCmd 会把脚本自身路径也放进 sys.argv
        if arg.startswith("-"):
            continue
        if path is None and os.path.isfile(arg):
            path = arg
        elif path is not None:
            wanted.append(arg)
        else:
            print("不是有效文件：%s" % arg)
            return 2

    doc = App.newDocument("SWDTM_layerpoly_test")
    try:
        dtm = doc.addObject("SWDTM::FeatureDTM", "DTM")

        if path:
            print("=== layerPolylines() 真实参考文档演练 ===")
            run_reference(dtm, path, wanted)
            return 0

        print("=== layerPolylines() 合成数据自检 ===")
        try:
            import Part  # noqa: F401
            import SWDWG  # noqa: F401
        except ImportError as exc:
            print("[SKIP] 缺少 SWDWG/Part（%s）：本构建没有 DWG 导入模块" % exc)
            return 0
        run_synthetic(dtm)
    except Exception as exc:  # noqa: BLE001 - 未预期异常也算失败
        import traceback

        traceback.print_exc()
        FAILURES.append("未预期异常：%s" % exc)
    finally:
        try:
            App.closeDocument(doc.Name)
        except Exception:  # noqa: BLE001
            pass

    print("")
    print("[SUMMARY] checks=%d failures=%d" % (CHECKS[0], len(FAILURES)))
    if FAILURES:
        print("共 %d 项检查失败：" % len(FAILURES))
        for message in FAILURES:
            print("  - %s" % message)
        return 1
    print("全部检查通过。提示：带上参考文档路径可演练真实 DWG 数据。")
    return 0


def _is_script_entry():
    """是否作为命令行脚本执行（FreeCAD 按模块名加载脚本，__name__ 不是 __main__）。"""
    if __name__ == "__main__":
        return True
    return os.path.basename(globals().get("__file__", "")).lower() == "test_layer_polylines.py"


if _is_script_entry():
    _rc = main(sys.argv[1:])
    try:
        sys.stdout.flush()  # FreeCAD 退出不保证刷出 Python 缓冲
        sys.stderr.flush()
    except Exception:  # noqa: BLE001 - 收尾阶段忽略
        pass
    if not App.GuiUp:
        sys.exit(_rc)
