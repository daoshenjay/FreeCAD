r"""在 FreeCADCmd 下运行 `test_dtm_api.py` 自检的启动器。

用法（在 FreeCAD 安装目录的 bin 下）::

    FreeCADCmd.exe <FreeCAD>\Mod\SWDTM\tests\run_dtm_api_test.py

为什么需要这个启动器（两个 FreeCAD 行为坑）：

1. **命令行 `.py` 是"被 import"而不是"当主程序跑"**：FreeCAD 在
   `Application::processFiles()` 里对 `.py` 调 `loadModule()`（按模块名 import），
   只有 import 抛异常才回退 `runFile(..., __main__)`
   （`src/App/Application.cpp:2839-2849`）。所以直接
   `FreeCADCmd.exe test_dtm_api.py` 时 `__name__ == "__main__"` 不成立，
   自检被静默跳过（无输出、退出码 0）。
2. **`SystemExit` 不能让它冒泡到 C++ 退出路径**，否则 Python 的 stdout 可能来不及
   落地（实测：直接冒泡时一行输出都没有）。所以这里显式接住 `SystemExit`、
   把退出码记下来，flush 之后再 `sys.exit(rc)`。

`test_dtm_api.py` 自身也用 `_is_script_entry()` 做了兼容，但经 Cmd 运行请用本启动器。
"""

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

_rc = 0
try:
    import test_dtm_api  # noqa: F401  —— 导入即执行自检
except SystemExit as exc:  # 自检自己按结果 sys.exit(0/1)
    _rc = exc.code if isinstance(exc.code, int) else (0 if exc.code is None else 1)
except BaseException:  # noqa: BLE001 - 自检未预期的异常，打印后按失败处理
    import traceback

    traceback.print_exc()
    _rc = 1
finally:
    try:
        sys.stdout.flush()
        sys.stderr.flush()
    except Exception:  # noqa: BLE001 - 收尾阶段忽略
        pass

sys.exit(_rc)
