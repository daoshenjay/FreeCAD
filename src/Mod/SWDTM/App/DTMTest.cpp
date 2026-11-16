// SPDX-License-Identifier: LGPL-2.1-or-later

/***************************************************************************
 *   Copyright (c) YEAR YOUR NAME <Your e-mail address>                    *
 *                                                                         *
 *   This file is part of the FreeCAD CAx development system.              *
 *                                                                         *
 *   This library is free software; you can redistribute it and/or         *
 *   modify it under the terms of the GNU Library General Public           *
 *   License as published by the Free Software Foundation; either          *
 *   version 2 of the License, or (at your option) any later version.      *
 *                                                                         *
 *   This library  is distributed in the hope that it will be useful,      *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU Library General Public License for more details.                  *
 *                                                                         *
 *   You should have received a copy of the GNU Library General Public     *
 *   License along with this library; see the file COPYING.LIB. If not,    *
 *   write to the Free Software Foundation, Inc., 59 Temple Place,         *
 *   Suite 330, Boston, MA  02111-1307, USA                                *
 *                                                                         *
 ***************************************************************************/

// 与 DTM 算法静态库链接所需的宏设置（必须与库编译时保持一致）。
// DTMSTATICLIB：dtmevars.h 等头文件中的全局变量走 extern 声明分支。
// BCIVILDTM_EXPORTS 由 CMake 在 SWDTM 目标上定义，但本文件包含 DTM
// 头文件前需先撤销，避免生成 __declspec(dllimport)。
#define DTMSTATICLIB
#ifdef BCIVILDTM_EXPORTS
#undef BCIVILDTM_EXPORTS
#endif
#include <bcDTMBaseDef.h>
// dtm2dfns.h 提供 DTM 算法库全部函数的权威声明（extern "C"）。
// partitionarray.h 模板中 bcdtmWrite_message 的前置声明已在该文件
// 内部补充（非依赖名字需在模板定义处可见）。
#include <dtm2dfns.h>

#include <cstdio>
#include <cmath>

#include <Base/Console.h>

#include "DTMTest.h"

namespace SWDTM {

// 生成一个 8x8 网格 + 随机抖动的曲面（Z = 简化山丘函数）
// 返回点数量，数据写入 outPts。
// 注意：这里在规则网格上叠加 ±0.7 的随机抖动，避免 Delaunay 三角化
// 常见的 4 点共圆退化情况（规则网格的正方形对角线共圆会降低
// 库的 in-circle 数值判定的稳健性，真实测量数据也总是带噪声的）。
static long makeHillPoints(P3D outPts[], long maxPts)
{
    long n = 0;
    const int grid = 8;
    unsigned int seed = 12345;
    for (int i = 0; i < grid && n < maxPts; i++) {
        for (int j = 0; j < grid && n < maxPts; j++) {
            double x = i * 10.0 + ((seed = seed * 1103515245u + 12345u) / 4294967296.0 - 0.5) * 1.4;
            double y = j * 10.0 + ((seed = seed * 1103515245u + 12345u) / 4294967296.0 - 0.5) * 1.4;
            // 简单山丘：中心高、四周低
            double dx = x - 35.0, dy = y - 35.0;
            outPts[n].X = x;
            outPts[n].Y = y;
            outPts[n].Z = 20.0 - 0.003 * (dx * dx + dy * dy);
            n++;
        }
    }
    return n;
}

int test()
{
    setvbuf(stdout, NULL, _IONBF, 0);  // 无缓冲，调试时避免 abort 导致输出丢失
    Base::Console().log("=== 示例1：最小 TIN 构建 + 插值查询 ===\n\n");

    // 0. 库初始化：必须最先调用！
    //    它负责初始化全局量（nullPnt、DTM_PYE/DTM_2PYE 等）。
    //    若省略此调用，DTM_2PYE 保持 0，坡度/坡向的弧度转度会除零得到 inf。
    if (bcdtmInitialise() != DTM_SUCCESS) {
        Base::Console().log("错误：bcdtmInitialise 失败\n");
        return 1;
    }

    // 1. 生成散点数据
    P3D pts[128];
    long numPts = makeHillPoints(pts, 128);
    Base::Console().log("[1] 生成散点 %ld 个（范围 0..70，中心高四周低的山丘曲面）\n", numPts);

    // 2. 创建 DTM 对象
    BC_DTM_OBJ* dtmP = NULL;
    long rc = bcdtmObject_createDtmObject(&dtmP);
    if (rc != DTM_SUCCESS || dtmP == NULL) {
        Base::Console().log("错误：bcdtmObject_createDtmObject 失败 rc=%ld\n", rc);
        return 1;
    }

    // 3. 将散点作为一个 RANDOM SPOT 特征存入 DTM 对象
    //    注意：对 DTMF_RANDOM_SPOT 特征，库内部会强制 userFeatureId =
    //    nullFeatureId 且忽略 indexOption（见 bcdtmObj.c 中
    //    bcdtmObject_storeDtmFeatureInDtmObject 的 "Set User Tags And
    //    Feature Ids To Null For DTMF_RANDOM_SPOT" 分支）。
    //    若需要自动分配 featureId，应改用 DTMF_GROUP_SPOT / DTMF_SPOT。
    DTM_FEATURE_ID userFeatureId = DTM_NULL_FEATURE_ID;
    rc = bcdtmObject_storeDtmFeatureInDtmObject(
        dtmP,
        DTMF_RANDOM_SPOT,
        (DTM_USER_TAG)0,
        3,
        &userFeatureId,
        pts,
        numPts
    );
    if (rc != DTM_SUCCESS) {
        Base::Console().log("错误：bcdtmObject_storeDtmFeatureInDtmObject 失败 rc=%ld\n", rc);
        bcdtmObject_destroyDtmObject(&dtmP);
        return 1;
    }
    // 对 RANDOM SPOT，库会忽略 indexOption 并把 featureId 置为 nullFeatureId
    Base::Console().log("[2] 已存入 %ld 个散点（DTMF_RANDOM_SPOT），featureId = %lld（null）\n", numPts, userFeatureId);

    // 4. 三角化构建 TIN。
    //    注意：createTinDtmObject 内部会自动调用
    //    processForTriangulationDtmObject（排序/去重/特征分类），
    //    这里不需要也不应该先手动调用它，否则状态不再是 DATA/TIN，
    //    createTinDtmObject 内部的 process 会报 "DTM Not In A Data or Tin State"。
    //    edgeOption = 1：保留全部三角形（2 = 移除边缘 sliver 三角形）
    //    maxSide    = 0.0：不限制最大边长
    rc = bcdtmObject_createTinDtmObject(dtmP, 1, 0.0);
    if (rc != DTM_SUCCESS) {
        Base::Console().log("错误：bcdtmObject_createTinDtmObject 失败 rc=%ld\n", rc);
        bcdtmObject_destroyDtmObject(&dtmP);
        return 1;
    }
    Base::Console().log("[3] TIN 构建完成\n\n");

    // 6. 枚举 TIN 中实际使用的点（演示 getPointByIndex）
    DTM_TIN_POINT tp;
    long numTinPts = 0;
    while (bcdtmObject_getPointByIndexDtmObject(dtmP, numTinPts, &tp) == DTM_SUCCESS) {
        numTinPts++;
    }
    Base::Console().log("[4] TIN 中实际包含 %ld 个点（前 3 个：）\n", numTinPts);
    for (long k = 0; k < 3 && k < numTinPts; k++) {
        bcdtmObject_getPointByIndexDtmObject(dtmP, k, &tp);
        Base::Console().log("     点[%ld] = (%.3f, %.3f, %.3f)\n", k, tp.X, tp.Y, tp.Z);
    }

    // 7. 插值查询（drape）：给定 (X,Y) 求 Z，同时返回 drapeFlag。
    //    注意：drape 属性（坡度/坡向/三角形顶点）只在点严格落在三角形
    //    内部（fndType=4，drapeFlag=1）时才计算。若查询点恰好落在 TIN 边
    //    或顶点上（fndType=1/2/3），属性值不会被填充。
    //    因此这里选一个不落在任何网格线/对角边上的点 (35.5, 27.5)。
    double qx = 35.5, qy = 27.5, qz = 0.0;
    long drapeFlag = -1;
    rc = bcdtmDrape_pointDtmObject(dtmP, qx, qy, &qz, &drapeFlag);
    Base::Console().log("\n[5] drape 插值查询 (%.1f, %.1f)：\n", qx, qy);
    if (rc == DTM_SUCCESS) {
        // drapeFlag：0=在 TIN 外；1=在 TIN 内；2=在 void 内；3=在 TIN 边/点上
        Base::Console().log("     rc=%ld  Z=%.3f  drapeFlag=%ld（1=在TIN内）\n", rc, qz, drapeFlag);
    }
    else {
        Base::Console().log("     查询失败 rc=%ld\n", rc);
    }

    // 8. 插值 + 属性（坡度/坡向/坡率 + 所在三角形顶点）
    P3D tinPoints[3];
    double slopeDeg = 0.0, slopePct = 0.0, aspect = 0.0, height = 0.0;
    rc = bcdtmDrape_pointReturnAttributesDtmObject(
        dtmP,
        qx,
        qy,
        &qz,
        &drapeFlag,
        tinPoints,
        &slopeDeg,
        &slopePct,
        &aspect,
        &height
    );
    if (rc == DTM_SUCCESS) {
        Base::Console().log(
            "     坡度=%.3f deg / %.3f %%，坡向=%.3f deg，所在三角形高度=%.3f\n",
            slopeDeg,
            slopePct,
            aspect,
            height
        );
        Base::Console().log(
            "     所在三角形顶点：(%g,%g,%g) (%g,%g,%g) (%g,%g,%g)\n",
            tinPoints[0].X,
            tinPoints[0].Y,
            tinPoints[0].Z,
            tinPoints[1].X,
            tinPoints[1].Y,
            tinPoints[1].Z,
            tinPoints[2].X,
            tinPoints[2].Y,
            tinPoints[2].Z
        );
    }

    // 9. 查找点所在三角形（返回三角形 3 个顶点在 TIN 点表中的索引）
    long fndType = -1, p1 = -1, p2 = -1, p3 = -1;
    rc = bcdtmFind_triangleForPointDtmObject(dtmP, qx, qy, &qz, &fndType, &p1, &p2, &p3);
    if (rc == DTM_SUCCESS) {
        // fndType：0=外部；1=与p1重合；2=在边p1-p2上；3=在hull边上；4=在三角形内
        Base::Console().log(
            "\n[6] 三角形查找 (%.1f, %.1f)：fndType=%ld，顶点索引=(%ld,%ld,%ld)\n",
            qx,
            qy,
            fndType,
            p1,
            p2,
            p3
        );
    }

    // 10. 查找最近点
    long cPoint = -1;
    rc = bcdtmFind_closestPointDtmObject(dtmP, qx, qy, &cPoint);
    if (rc == DTM_SUCCESS && cPoint >= 0) {
        bcdtmObject_getPointByIndexDtmObject(dtmP, cPoint, &tp);
        Base::Console().log("[7] 最近点索引=%ld，坐标=(%.3f, %.3f, %.3f)\n", cPoint, tp.X, tp.Y, tp.Z);
    }

    // 11. 统计信息（打印到 stdout）
    Base::Console().log("\n[8] DTM 统计：\n");
    bcdtmObject_reportStatisticsDtmObject(dtmP);

    // 12. 清理
    bcdtmObject_destroyDtmObject(&dtmP);
    Base::Console().log("\n=== 示例1 完成，DTM 对象已销毁 ===\n");
    return 0;
}

}  // namespace SWDTM
