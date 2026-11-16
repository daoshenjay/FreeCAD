# SPDX-License-Identifier: LGPL-2.1-or-later
r"""从 DWG 参考文档的指定图层提取等高线折线并生成 DTM。

    FreeCADCmd.exe extract_dtm_from_layers.py [参考文档] [图层名|Part 名 ...]

默认读 %USERPROFILE%\Desktop\DWG.FCStd 的 DGX + DGX1 图层，输出同目录同名的
<名字>_DTM.FCStd（参考文档只读，不改动）。成功后打印输出路径。

每一项可以是图层名（匹配线对象的 Layer 属性），也可以是 SWDWG 导入树里的
Part 名 / 容器对象（沿 Group 成员递归取其下全部线对象）。
"""

import os
import sys

import FreeCAD as App

import SWDTM  # noqa: F401  注册 SWDTM::FeatureDTM

DEFAULT_REF = os.path.join(os.path.expanduser("~"), "Desktop", "DWG.FCStd")
DEFAULT_LAYERS = ["DGX", "DGX1"]


def build_dtm(ref_path, layers):
    """提取各图层的折线（坐标单位 m）作为硬断线建 DTM，存盘并返回输出路径。"""
    ref = App.openDocument(ref_path)
    try:
        doc = App.newDocument("DTM")
        dtm = doc.addObject("SWDTM::FeatureDTM", "DTM")
        lines = [ln for layer in layers for ln in dtm.layerPolylines(layer, ref)]
        if not lines:
            raise RuntimeError("图层里没有可用几何：%s" % ", ".join(layers))
        if not dtm.buildTIN([], lines):
            raise RuntimeError("buildTIN() 失败（折线可能退化或同高程）")

        out_path = os.path.join(
            os.path.dirname(os.path.abspath(ref_path)),
            os.path.splitext(os.path.basename(ref_path))[0] + "_DTM.FCStd",
        )
        doc.saveAs(out_path)
        return out_path
    finally:
        App.closeDocument(ref.Name)


def main(argv):
    # FreeCADCmd 会把脚本路径本身也放进 sys.argv，另有一批 --xxx 是它自己的开关
    args = [a for a in argv if not a.startswith("-") and not a.lower().endswith(".py")]
    ref_path = DEFAULT_REF
    layers = list(DEFAULT_LAYERS)
    if args and os.path.isfile(args[0]):
        ref_path = args[0]
        if len(args) > 1:
            layers = args[1:]
    elif args:
        layers = args

    if not os.path.isfile(ref_path):
        print("找不到参考文档：%s" % ref_path, file=sys.stderr)
        return 1
    try:
        out_path = build_dtm(ref_path, layers)
    except Exception as exc:  # noqa: BLE001 - 命令行工具，失败原因直接报出
        print("生成 DTM 失败：%s" % exc, file=sys.stderr)
        return 1

    print(out_path)
    return 0


_ENTRY = os.path.basename(globals().get("__file__", "")) == os.path.basename(__file__)

# FreeCADCmd 按模块名加载脚本（__name__ 不是 __main__），故用文件名兜底
if __name__ == "__main__" or _ENTRY:
    _rc = main(sys.argv[1:])
    sys.stdout.flush()  # FreeCAD 退出不保证刷出 Python 缓冲
    if not App.GuiUp:
        sys.exit(_rc)
