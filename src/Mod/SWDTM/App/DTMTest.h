// SPDX-License-Identifier: LGPL-2.1-or-later

#ifndef SWDTM_DTMTEST_H
#define SWDTM_DTMTEST_H

#include "../SWDTMGlobal.h"

namespace SWDTM {

// 运行 DTM 算法库测试：生成散点、构建 TIN、执行插值/属性查询并打印结果。
// 由 GUI 模块的测试命令（CmdSWDTMTest）触发。
SWDTMExport int test();

}  // namespace SWDTM

#endif  // SWDTM_DTMTEST_H
