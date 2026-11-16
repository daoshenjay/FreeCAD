/* =============================================================================
 *  临时验证程序（spike）：验证 DTM 库两处待确认行为
 *
 *  A) 挖孔（DTMF_VOID）后，孔内原始散点是否仍留在 TIN 顶点表里？它们是否
 *     "完全脱离拓扑"（nodesP[i].cPtr == nullPtr）还是仍被三角形引用？
 *     —— 决定我们是否要额外做顶点表清理。
 *
 *  B) bcdtmClip_tinToPointArrayPolygonTinObject(..., DTM_INTERNAL) 的失败到底是
 *     "库不支持保留外部"，还是"对裁剪多边形挑剔"？
 *     B1 用一个严格位于 TIN 内部、不穿过任何顶点的正方形；
 *     B2 再用 TIN 自己的凸包（与原 Spike 失败情形类似）作对照。
 *
 *  编译：见 tests/build_spike.bat（cl /MD 链接 dtm_swdtm/lib/swdtm.lib）
 * =============================================================================
 */

#ifndef DTMSTATICLIB
#define DTMSTATICLIB
#endif
#ifdef BCIVILDTM_EXPORTS
#undef BCIVILDTM_EXPORTS
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <bcDTMBaseDef.h>
#include <dtm2dfns.h>

/* ------------------------------------------------------------------ */
/* 测试数据生成：60x60 抖动网格（间距 100），Z 为简单山丘             */
/* ------------------------------------------------------------------ */
#define GRID 60
#define SPACING 100.0
#define NUM_PTS (GRID * GRID)

static unsigned int g_seed = 12345u;
static double rnd(void)
{
    /* 线性同余 + 取高位，输出 [-0.5, 0.5) */
    g_seed = g_seed * 1103515245u + 12345u;
    return (double)(g_seed >> 8) / 16777216.0 - 0.5;
}

static long makeGrid(P3D* outP, long maxPts)
{
    long n = 0;
    int i;
    int j;
    for (i = 0; i < GRID && n < maxPts; ++i) {
        for (j = 0; j < GRID && n < maxPts; ++j) {
            double x = i * SPACING + rnd() * 1.4;
            double y = j * SPACING + rnd() * 1.4;
            double dx = x - 2950.0;
            double dy = y - 2950.0;
            outP[n].X = x;
            outP[n].Y = y;
            outP[n].Z = 50.0 - 0.0005 * (dx * dx + dy * dy);
            ++n;
        }
    }
    return n;
}

/* ------------------------------------------------------------------ */
/* 多边形工具                                                          */
/* ------------------------------------------------------------------ */
static double dist2d(double x1, double y1, double x2, double y2)
{
    double dx = x2 - x1;
    double dy = y2 - y1;
    return sqrt(dx * dx + dy * dy);
}

/* 点到线段距离 */
static double distToSegment(double px, double py, double x1, double y1, double x2, double y2)
{
    double dx = x2 - x1;
    double dy = y2 - y1;
    double len2 = dx * dx + dy * dy;
    double t;
    if (len2 <= 0.0) {
        return dist2d(px, py, x1, y1);
    }
    t = ((px - x1) * dx + (py - y1) * dy) / len2;
    if (t < 0.0) {
        t = 0.0;
    }
    if (t > 1.0) {
        t = 1.0;
    }
    return dist2d(px, py, x1 + t * dx, y1 + t * dy);
}

/* 到闭合多边形各边的最小距离（多边形不重复首点） */
static double distToPolygon(double px, double py, const P3D* poly, long n)
{
    double best = 1.0e30;
    long i;
    for (i = 0; i < n; ++i) {
        long j = (i + 1) % n;
        double d = distToSegment(px, py, poly[i].X, poly[i].Y, poly[j].X, poly[j].Y);
        if (d < best) {
            best = d;
        }
    }
    return best;
}

/* ------------------------------------------------------------------ */
/* 对（X,Y）做"点到多边形"判断：库函数 bcdtmClip_pointInPointArrayPolygon */
/* ------------------------------------------------------------------ */
static const P3D* g_judgePoly = NULL;
static long g_judgeNum = 0;

static int ptInPoly(double x, double y)
{
    return bcdtmClip_pointInPointArrayPolygon((P3D*)g_judgePoly, g_judgeNum, x, y) ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* TIN 三角形遍历（库内部惯用模式，见笔记 §10.1）                       */
/* ------------------------------------------------------------------ */
typedef struct
{
    long numTri;          /* 有效（非 void）三角形数 */
    long numVoidTri;      /* 被判定为 void 的三角形数 */
    long numTriAlt;       /* 换用 hPtr 判据后的数量（交叉验证） */
    char* usedByTri;      /* 被非 void 三角形引用的顶点标记 */
    char* usedByVoidTri;  /* 仅被 void 三角形引用的顶点标记 */
} WalkResult;

static void walkTriangles(DTM_TIN_OBJ* tin, WalkResult* res)
{
    long p1;
    memset(res, 0, sizeof(*res));
    res->usedByTri = (char*)calloc((size_t)tin->numPts, 1);
    res->usedByVoidTri = (char*)calloc((size_t)tin->numPts, 1);
    if (!res->usedByTri || !res->usedByVoidTri) {
        return;
    }

    for (p1 = 0; p1 < tin->numPts; ++p1) {
        long clc = (tin->nodesP + p1)->cPtr;
        long p2;
        if (clc == tin->nullPtr) {
            continue;
        }
        p2 = bcdtmList_nextAntTinObject(tin, p1, (tin->cListP + clc)->pntNum);
        if (p2 < 0) {
            continue;
        }
        while (clc != tin->nullPtr) {
            long p3 = (tin->cListP + clc)->pntNum;
            long voidFlag = 0;
            clc = (tin->cListP + clc)->nextPtr;

            /* 判据 A（dtmprism.c:309 的写法） */
            if (p2 > p1 && p3 > p1 && (tin->nodesP + p3)->hPtr != p1) {
                ++res->numTriAlt;
                if (bcdtmList_testForVoidTriangleTinObject(tin, p1, p2, p3, &voidFlag) == DTM_SUCCESS
                    && !voidFlag) {
                    ++res->numTri;
                    res->usedByTri[p1] = 1;
                    res->usedByTri[p2] = 1;
                    res->usedByTri[p3] = 1;
                }
                else {
                    ++res->numVoidTri;
                    res->usedByVoidTri[p1] = 1;
                    res->usedByVoidTri[p2] = 1;
                    res->usedByVoidTri[p3] = 1;
                }
            }
            p2 = p3;
        }
    }
}

static void freeWalk(WalkResult* res)
{
    if (res->usedByTri) {
        free(res->usedByTri);
        res->usedByTri = NULL;
    }
    if (res->usedByVoidTri) {
        free(res->usedByVoidTri);
        res->usedByVoidTri = NULL;
    }
}

/* ------------------------------------------------------------------ */
/* 建 TIN 的小工具                                                     */
/* ------------------------------------------------------------------ */
static DTM_DAT_OBJ* newDataObject(const P3D* pts, long numPts)
{
    DTM_DAT_OBJ* data = NULL;
    long fsCode = 0;
    long fnCode = 0;
    long fc;
    long i;
    DTM_GUID guid;

    memset(&guid, 0, sizeof(guid));
    if (bcdtmObject_createDataObject(&data) != DTM_SUCCESS) {
        printf("  [ERR] createDataObject 失败\n");
        return NULL;
    }
    if (bcdtmData_getFeatureCodesForDtmFeatureType(DTMF_RANDOM_SPOT, &fsCode, &fnCode) != DTM_SUCCESS) {
        printf("  [ERR] getFeatureCodesForDtmFeatureType 失败\n");
        bcdtmObject_deleteDataObject(&data);
        return NULL;
    }
    fc = fsCode;
    for (i = 0; i < numPts; ++i) {
        if (bcdtmObject_storePointInDataObject(data, fc, (DTM_USER_TAG)0, guid,
                                              pts[i].X, pts[i].Y, pts[i].Z)
            != DTM_SUCCESS) {
            printf("  [ERR] storePointInDataObject 失败 @%ld\n", i);
            bcdtmObject_deleteDataObject(&data);
            return NULL;
        }
        fc = fnCode;
    }
    return data;
}

static int addFeature(DTM_DAT_OBJ* data, long featureType, DTM_USER_TAG tag, P3D* pts, long numPts)
{
    DTM_GUID guid;
    memset(&guid, 0, sizeof(guid));
    if (bcdtmObject_storeDtmFeatureInDataObject(data, featureType, tag, guid, pts, numPts)
        != DTM_SUCCESS) {
        printf("  [ERR] storeDtmFeatureInDataObject(feature=%ld) 失败\n", featureType);
        return 1;
    }
    return 0;
}

/* ================================================================== */
/* 实验 A：挖孔后孔内顶点去向                                          */
/* ================================================================== */
/* 挖孔多边形：必须"显式闭合"（末点重复首点），库里多个函数只遍历
 * p[i-1]→p[i] 这些边，不补收尾边；未闭合会报 "Void Does Not Close"。 */
#define HOLE_NUMPTS 5
static P3D g_hole1[HOLE_NUMPTS]; /* 1000x1000 @ 中心(2950,2950) */
static P3D g_hole2[HOLE_NUMPTS]; /*  700x700  @ 中心( 900, 900) */

static double surfZ(double x, double y)
{
    double dx = x - 2950.0;
    double dy = y - 2950.0;
    return 50.0 - 0.0005 * (dx * dx + dy * dy);
}

/* 生成闭合正方形（5 点，末点=首点），Z 取曲面插值（与挖孔用法一致） */
static void makeHole(P3D* out, double cx, double cy, double side)
{
    double h = side * 0.5;
    out[0].X = cx - h; out[0].Y = cy - h; out[0].Z = surfZ(out[0].X, out[0].Y);
    out[1].X = cx + h; out[1].Y = cy - h; out[1].Z = surfZ(out[1].X, out[1].Y);
    out[2].X = cx + h; out[2].Y = cy + h; out[2].Z = surfZ(out[2].X, out[2].Y);
    out[3].X = cx - h; out[3].Y = cy + h; out[3].Z = surfZ(out[3].X, out[3].Y);
    out[4] = out[0]; /* 闭合 */
}

static int experimentA(P3D* grid, long numGrid)
{
    DTM_DAT_OBJ* data;
    DTM_TIN_OBJ* tin = NULL;
    long rc;
    WalkResult walk;
    long i;
    long detachedInHole = 0;      /* 严格在孔内且 cPtr == nullPtr */
    long attachedInHole = 0;      /* 严格在孔内但仍挂在拓扑上 */
    long referencedInHole = 0;    /* 严格在孔内且被非 void 三角形引用 */
    long inHoleAny = 0;           /* 孔内（含贴边）顶点总数 */
    long shown = 0;

    makeHole(g_hole1, 2950.0, 2950.0, 1000.0);
    makeHole(g_hole2, 900.0, 900.0, 700.0);

    printf("\n================ 实验 A：挖孔后孔内顶点去向 ================\n");
    printf("网格 %ld 点，孔1=1000x1000、孔2=700x700，EdgeFlag=3/MaxSide=100000（与生产默认一致）\n",
           numGrid);

    data = newDataObject(grid, numGrid);
    if (!data) {
        return 1;
    }
    if (addFeature(data, DTMF_VOID, (DTM_USER_TAG)2000, g_hole1, HOLE_NUMPTS)
        || addFeature(data, DTMF_VOID, (DTM_USER_TAG)2001, g_hole2, HOLE_NUMPTS)) {
        bcdtmObject_deleteDataObject(&data);
        return 1;
    }

    rc = bcdtmBuild_triangles(&data, &tin, 0, NULL, 0, 3, 100000.0);
    if (rc != DTM_SUCCESS || !tin) {
        printf("  [ERR] bcdtmBuild_triangles rc=%ld tin=%p\n", rc, (void*)tin);
        bcdtmObject_deleteDataObject(&data);
        return 1;
    }
    printf("  建网完成：TIN numPts=%ld，numTriangles(库计数)=%ld，源点数=%ld\n",
           tin->numPts, tin->numTriangles, numGrid);

    /* 遍历三角形 */
    walkTriangles(tin, &walk);
    printf("  环表遍历：有效三角形=%ld，void 三角形=%ld，numTriAlt(换判据)=%ld\n",
           walk.numTri, walk.numVoidTri, walk.numTriAlt);

    /* 孔内顶点统计：孔 1 与孔 2 分别算，判定用"到孔边距离 > 10"表示严格在孔内 */
    {
        const P3D* holes[2];
        long nholes = 2;
        long h;
        holes[0] = g_hole1;
        holes[1] = g_hole2;
        for (h = 0; h < nholes; ++h) {
            long strict = 0;
            long strictDetached = 0;
            long strictReferenced = 0;
            g_judgePoly = holes[h];
            g_judgeNum = HOLE_NUMPTS;
            for (i = 0; i < tin->numPts; ++i) {
                double x = (tin->pointsP + i)->X;
                double y = (tin->pointsP + i)->Y;
                if (!ptInPoly(x, y)) {
                    continue;
                }
                if (h == 0) {
                    ++inHoleAny;
                }
                if (distToPolygon(x, y, holes[h], HOLE_NUMPTS) <= 10.0) {
                    continue; /* 贴近孔边，可能是环顶点 */
                }
                ++strict;
                if ((tin->nodesP + i)->cPtr == tin->nullPtr) {
                    ++strictDetached; /* 完全脱离拓扑：没有挂在任何环形表上 */
                }
                if (walk.usedByTri && walk.usedByTri[i]) {
                    ++strictReferenced;
                }
                if (strict - strictReferenced <= 6 && shown < 6) {
                    ++shown;
                    printf("    样本点[%ld] (%8.3f,%8.3f,%8.3f) cPtr=%ld hPtr=%ld tPtr=%ld "
                           "被有效三角形引用=%d\n",
                           i, x, y, (tin->pointsP + i)->Z,
                           (tin->nodesP + i)->cPtr, (tin->nodesP + i)->hPtr,
                           (tin->nodesP + i)->tPtr,
                           walk.usedByTri ? (int)walk.usedByTri[i] : -1);
                }
            }
            printf("  孔#%ld：严格内部顶点=%ld，其中被有效三角形引用=%ld，未被引用=%ld，"
                   "完全脱离拓扑(cPtr=nullPtr)=%ld\n",
                   h + 1, strict, strictReferenced, strict - strictReferenced, strictDetached);
            detachedInHole += strictDetached;
            referencedInHole += strictReferenced;
            attachedInHole += strict;
        }
    }
    printf("  >> 判定：孔内（含贴边）顶点总数=%ld；严格内部顶点中被有效三角形引用=%ld\n",
           inHoleAny, referencedInHole);
    printf("  >> 结论：%s\n",
           referencedInHole == 0
               ? "孔内确实没有'被使用的'顶点（残留点不参与建面，属于可清理但无害）"
               : "孔内仍有顶点被有效三角形引用（需进一步追查）");

    freeWalk(&walk);
    bcdtmObject_deleteTinObject(&tin);
    bcdtmObject_deleteDataObject(&data);
    return 0;
}

/* ================================================================== */
/* 实验 B：clip 的 DTM_INTERNAL                                        */
/* ================================================================== */
static int clipAndReport(DTM_TIN_OBJ* tin, const char* name, P3D* poly, long npoly, long clipOption)
{
    DTM_TIN_OBJ* out = NULL;
    long rc;
    WalkResult walk;
    long inside = 0;
    long outside = 0;
    long unknown = 0;
    long i;
    long inUse = 0;
    long avail = 0;

    bcdtmObject_getNumberOfTinObjects(&inUse, &avail);
    rc = bcdtmClip_tinToPointArrayPolygonTinObject(tin, &out, poly, npoly, clipOption);
    printf("  [%s] clipOption=%ld(%s) rc=%ld  out=%s\n",
           name, clipOption, clipOption == DTM_INTERNAL ? "INTERNAL" : "EXTERNAL",
           rc, out ? "非空" : "NULL");

    if (rc == DTM_SUCCESS && out) {
        long inUse2 = 0;
        long avail2 = 0;
        walkTriangles(out, &walk);
        /* 用质心判断每个有效三角形在原裁剪多边形的内/外 */
        for (i = 0; i < out->numPts; ++i) {
            long clc = (out->nodesP + i)->cPtr;
            long p2;
            if (clc == out->nullPtr) {
                continue;
            }
            p2 = bcdtmList_nextAntTinObject(out, i, (out->cListP + clc)->pntNum);
            if (p2 < 0) {
                continue;
            }
            while (clc != out->nullPtr) {
                long p3 = (out->cListP + clc)->pntNum;
                long voidFlag = 0;
                clc = (out->cListP + clc)->nextPtr;
                if (p2 > i && p3 > i && (out->nodesP + p3)->hPtr != i) {
                    if (bcdtmList_testForVoidTriangleTinObject(out, i, p2, p3, &voidFlag) == DTM_SUCCESS
                        && !voidFlag) {
                        double cx = ((out->pointsP + i)->X + (out->pointsP + p2)->X
                                     + (out->pointsP + p3)->X) / 3.0;
                        double cy = ((out->pointsP + i)->Y + (out->pointsP + p2)->Y
                                     + (out->pointsP + p3)->Y) / 3.0;
                        if (distToPolygon(cx, cy, poly, npoly) <= 0.0001) {
                            ++unknown;
                        }
                        else if (ptInPoly(cx, cy)) {
                            ++inside;
                        }
                        else {
                            ++outside;
                        }
                    }
                }
                p2 = p3;
            }
        }
        printf("        结果：numPts=%ld 有效三角形=%ld（质心在内=%ld 在外=%ld 边界上=%ld）\n",
               out->numPts, walk.numTri, inside, outside, unknown);
        freeWalk(&walk);
        bcdtmObject_deleteTinObject(&out);
        bcdtmObject_getNumberOfTinObjects(&inUse2, &avail2);
        printf("        TIN 池：调用前 inUse=%ld/空闲=%ld；调用并释放后 inUse=%ld/空闲=%ld\n",
               inUse, avail, inUse2, avail2);
    }
    else {
        long inUse2 = 0;
        long avail2 = 0;
        if (out) {
            /* 失败时库可能已分配对象 → 观察是否为泄漏（此处故意不释放，先看池计数） */
            printf("        [注意] 失败返回但 out 非空（疑似泄漏对象），暂不释放以观察池计数\n");
        }
        bcdtmObject_getNumberOfTinObjects(&inUse2, &avail2);
        printf("        TIN 池：调用前 inUse=%ld/空闲=%ld；失败后 inUse=%ld/空闲=%ld\n",
               inUse, avail, inUse2, avail2);
    }
    return (int)rc;
}

static int experimentB(P3D* grid, long numGrid)
{
    DTM_DAT_OBJ* data;
    DTM_TIN_OBJ* tin = NULL;
    long rc;
    P3D small[5];
    P3D* hull = NULL;
    long numHull = 0;

    printf("\n================ 实验 B：clip 的 DTM_INTERNAL ================\n");

    data = newDataObject(grid, numGrid);
    if (!data) {
        return 1;
    }
    /* 无任何特征，纯网格建网（避免 EdgeFlag 被强制为 5） */
    rc = bcdtmBuild_triangles(&data, &tin, 0, NULL, 0, 1, 0.0);
    if (rc != DTM_SUCCESS || !tin) {
        printf("  [ERR] bcdtmBuild_triangles rc=%ld\n", rc);
        bcdtmObject_deleteDataObject(&data);
        return 1;
    }
    {
        WalkResult walk;
        walkTriangles(tin, &walk);
        printf("  基准 TIN：numPts=%ld numTriangles=%ld 有效三角形=%ld\n",
               tin->numPts, tin->numTriangles, walk.numTri);
        freeWalk(&walk);
    }

    /* B1：严格位于内部的小正方形（边落在 2050/3050，网格点抖动 ±0.7 不会撞上）
     * 注意：必须显式闭合（末点重复首点），否则 pointInPolygon 会漏掉收尾边 */
    small[0].X = 2050.0; small[0].Y = 2050.0; small[0].Z = 0.0;
    small[1].X = 3050.0; small[1].Y = 2050.0; small[1].Z = 0.0;
    small[2].X = 3050.0; small[2].Y = 3050.0; small[2].Z = 0.0;
    small[3].X = 2050.0; small[3].Y = 3050.0; small[3].Z = 0.0;
    small[4] = small[0]; /* 闭合 */

    printf("\n  --- B1：小正方形 2050..3050（严格在 TIN 内部，闭合 5 点）---\n");
    g_judgePoly = small;
    g_judgeNum = 5;
    clipAndReport(tin, "B1", small, 5, DTM_INTERNAL);
    clipAndReport(tin, "B1", small, 5, DTM_EXTERNAL);

    /* B2：用 TIN 自己的凸包作为裁剪多边形（与之前失败的场景相近） */
    printf("\n  --- B2：裁剪多边形 = TIN 凸包本身 ---\n");
    if (bcdtmList_extractHullTinObject(tin, &hull, &numHull) == DTM_SUCCESS && hull && numHull >= 3) {
        P3D* hullUse = (P3D*)malloc(sizeof(P3D) * (numHull + 1));
        long nUse = numHull;
        int closed = (hull[0].X == hull[numHull - 1].X && hull[0].Y == hull[numHull - 1].Y);
        printf("        凸包顶点数=%ld（首个点 (%.3f,%.3f,%.3f)，库返回是否已闭合=%d）\n",
               numHull, hull[0].X, hull[0].Y, hull[0].Z, closed);
        if (hullUse) {
            memcpy(hullUse, hull, sizeof(P3D) * numHull);
            if (!closed) {
                hullUse[numHull] = hull[0];
                nUse = numHull + 1;
            }
            g_judgePoly = hullUse;
            g_judgeNum = nUse;
            clipAndReport(tin, "B2", hullUse, nUse, DTM_INTERNAL);
            clipAndReport(tin, "B2", hullUse, nUse, DTM_EXTERNAL);
            free(hullUse);
        }
        free(hull);
    }
    else {
        printf("        [ERR] extractHullTinObject 失败\n");
    }

    bcdtmObject_deleteTinObject(&tin);
    bcdtmObject_deleteDataObject(&data);
    return 0;
}

/* ================================================================== */
/* 实验 C：L2 层（BC_DTM_OBJ 对象层）—— 与 L1(TIN/Data 对象层) 对照
 *
 * 判读约定（drapeFlag：0=在 TIN 外，1=在 TIN 内，2=在 void 内，3=在边/点上）：
 *   DTM_EXTERNAL(保留内部)：方块内 -> 1，方块外 -> 0
 *   DTM_INTERNAL(裁掉内部，fillOption=1 用 void 填充)：方块内 -> 2，方块外 -> 1
 */
/* ------------------------------------------------------------------ */
static long countDtmPoints(BC_DTM_OBJ* dtm)
{
    DTM_TIN_POINT tp;
    long n = 0;
    if (!dtm) {
        return -1;
    }
    while (bcdtmObject_getPointByIndexDtmObject(dtm, n, &tp) == DTM_SUCCESS) {
        ++n;
    }
    return n;
}

static void reportActiveObjects(const char* when)
{
    long nActive = 0;
    unsigned long mem = 0;
    bcdtmObject_reportActiveDtmObjects(0, &nActive, &mem);
    printf("      [对象计数 %s] active=%ld, mem=%lu\n", when, nActive, mem);
}

static void probePoint(const char* label, BC_DTM_OBJ* dtm, double x, double y)
{
    double z = 0.0;
    long flag = -1;
    long rc;
    const char* desc;
    if (!dtm) {
        printf("      %s: (对象为空)\n", label);
        return;
    }
    rc = bcdtmDrape_pointDtmObject(dtm, x, y, &z, &flag);
    desc = (flag == 0) ? "TIN外" : (flag == 1) ? "TIN内" : (flag == 2) ? "void内" :
           (flag == 3) ? "边/点上" : "未知";
    printf("      %s (%.0f,%.0f): rc=%ld z=%.3f drapeFlag=%ld(%s)\n",
           label, x, y, rc, z, flag, desc);
}

static int experimentC(P3D* grid, long numGrid)
{
    BC_DTM_OBJ* dtmPlain = NULL;   /* 纯网格 */
    BC_DTM_OBJ* dtmPlain2 = NULL;  /* 第二份，用于 toPolygonDtmObjects */
    BC_DTM_OBJ* dtmVoid = NULL;    /* 网格 + 孔 */
    BC_DTM_OBJ* clone = NULL;
    BC_DTM_OBJ* o1 = NULL;
    BC_DTM_OBJ* o2 = NULL;
    DTM_FEATURE_ID fid;
    long rc;
    P3D small[5];
    double z = 0.0;
    long flag = -1;

    printf("\n================ 实验 C：L2 对象层（BC_DTM_OBJ）================\n");

    makeHole(small, 2550.0, 2550.0, 1000.0); /* 2050..3050，闭合 5 点 */

    /* ---- C1：建对象 + 三角化（无孔 / 有孔各一份） ---- */
    reportActiveObjects("开始");
    fid = DTM_NULL_FEATURE_ID;
    rc = bcdtmObject_createDtmObject(&dtmPlain);
    printf("  C1.1 createDtmObject(plain): rc=%ld\n", rc);
    rc = bcdtmObject_storeDtmFeatureInDtmObject(dtmPlain, DTMF_RANDOM_SPOT,
                                               (DTM_USER_TAG)0, 3, &fid, grid, numGrid);
    printf("  C1.2 storeDtmFeature(RANDOM_SPOT, %ld 点): rc=%ld\n", numGrid, rc);
    rc = bcdtmObject_createTinDtmObject(dtmPlain, 1, 0.0);
    printf("  C1.3 createTinDtmObject(edgeOption=1): rc=%ld 点数=%ld\n", rc, countDtmPoints(dtmPlain));

    rc = bcdtmObject_createDtmObject(&dtmPlain2);
    fid = DTM_NULL_FEATURE_ID;
    bcdtmObject_storeDtmFeatureInDtmObject(dtmPlain2, DTMF_RANDOM_SPOT,
                                           (DTM_USER_TAG)0, 3, &fid, grid, numGrid);
    rc = bcdtmObject_createTinDtmObject(dtmPlain2, 1, 0.0);
    printf("  C1.4 第二份 plain 对象（供 toPolygonDtmObjects 用）: rc=%ld 点数=%ld\n",
           rc, countDtmPoints(dtmPlain2));

    /* ---- C1.5：L2 挖孔（DTMF_VOID）是否有效 ---- */
    rc = bcdtmObject_createDtmObject(&dtmVoid);
    fid = DTM_NULL_FEATURE_ID;
    bcdtmObject_storeDtmFeatureInDtmObject(dtmVoid, DTMF_RANDOM_SPOT,
                                           (DTM_USER_TAG)0, 3, &fid, grid, numGrid);
    rc = bcdtmObject_storeDtmFeatureInDtmObject(dtmVoid, DTMF_VOID, (DTM_USER_TAG)2000, 3,
                                                &fid, g_hole1, HOLE_NUMPTS);
    printf("  C1.5 存入 DTMF_VOID 孔(闭合 %d 点): rc=%ld\n", HOLE_NUMPTS, rc);
    rc = bcdtmObject_createTinDtmObject(dtmVoid, 1, 0.0);
    printf("  C1.6 createTinDtmObject(有孔): rc=%ld 点数=%ld\n", rc, countDtmPoints(dtmVoid));
    probePoint("孔1中心(2950,2950)", dtmVoid, 2950.0, 2950.0);
    probePoint("孔1外(1500,1500)", dtmVoid, 1500.0, 1500.0);

    /* ---- C2：clone + INTERNAL ---- */
    printf("\n  --- C2：bcdtmClip_cloneAndClipToPolygonDtmObject(DTM_INTERNAL) ---\n");
    clone = NULL;
    reportActiveObjects("调用前");
    rc = bcdtmClip_cloneAndClipToPolygonDtmObject(dtmPlain, &clone, small, 5, DTM_INTERNAL);
    printf("      rc=%ld  clone=%s 点数=%ld\n", rc, clone ? "非空" : "NULL", countDtmPoints(clone));
    probePoint("方块内(2550,2550)", clone, 2550.0, 2550.0);
    probePoint("方块外(500,500)  ", clone, 500.0, 500.0);
    reportActiveObjects("调用后");
    printf("      源对象是否被改动：");
    if (bcdtmDrape_pointDtmObject(dtmPlain, 2550.0, 2550.0, &z, &flag) == DTM_SUCCESS) {
        printf("源(2550,2550) drapeFlag=%ld（1=未被裁掉）\n", flag);
    }
    else {
        printf("查询失败\n");
    }
    if (clone) {
        bcdtmObject_destroyDtmObject(&clone);
    }

    /* ---- C3：clone + EXTERNAL ---- */
    printf("\n  --- C3：同函数但 DTM_EXTERNAL（对照组）---\n");
    clone = NULL;
    rc = bcdtmClip_cloneAndClipToPolygonDtmObject(dtmPlain, &clone, small, 5, DTM_EXTERNAL);
    printf("      rc=%ld  clone=%s 点数=%ld\n", rc, clone ? "非空" : "NULL", countDtmPoints(clone));
    probePoint("方块内(2550,2550)", clone, 2550.0, 2550.0);
    probePoint("方块外(500,500)  ", clone, 500.0, 500.0);
    if (clone) {
        bcdtmObject_destroyDtmObject(&clone);
    }

    /* ---- C4：原地裁剪 toPolygonDtmObject(DTM_INTERNAL) ---- */
    printf("\n  --- C4：bcdtmClip_toPolygonDtmObject(原地, DTM_INTERNAL) ---\n");
    rc = bcdtmClip_toPolygonDtmObject(dtmPlain2, small, 5, DTM_INTERNAL);
    printf("      rc=%ld 点数=%ld\n", rc, countDtmPoints(dtmPlain2));
    probePoint("方块内(2550,2550)", dtmPlain2, 2550.0, 2550.0);
    probePoint("方块外(500,500)  ", dtmPlain2, 500.0, 500.0);

    /* ---- C5：一次裁两个曲面 ---- */
    printf("\n  --- C5：bcdtmClip_toPolygonDtmObjects(两个曲面同裁) ---\n");
    o1 = NULL;
    o2 = NULL;
    rc = bcdtmClip_toPolygonDtmObjects(dtmPlain, dtmPlain2, small, 5, &o1, &o2);
    printf("      rc=%ld  out1=%s(%ld 点)  out2=%s(%ld 点)\n",
           rc, o1 ? "非空" : "NULL", countDtmPoints(o1),
           o2 ? "非空" : "NULL", countDtmPoints(o2));
    probePoint("out1 方块内", o1, 2550.0, 2550.0);
    probePoint("out1 方块外", o1, 500.0, 500.0);
    if (o1 && o1 != dtmPlain && o1 != dtmPlain2) {
        bcdtmObject_destroyDtmObject(&o1);
    }
    if (o2 && o2 != dtmPlain && o2 != dtmPlain2) {
        bcdtmObject_destroyDtmObject(&o2);
    }

    reportActiveObjects("实验结束(清理前)");
    bcdtmObject_destroyDtmObject(&dtmVoid);
    bcdtmObject_destroyDtmObject(&dtmPlain);
    bcdtmObject_destroyDtmObject(&dtmPlain2);
    reportActiveObjects("全部销毁后");
    return 0;
}

/* ================================================================== */
/* 实验 D：SWDTM 迁移到对象层后真正用到的函数 —— 链接 + 冒烟验证
 *  覆盖：storeDtmFeature(RANDOM_SPOT/HARD_BREAK/VOID) → createTinDtmObject
 *        → getPointByIndex / tinTrianglesFromDtmObject
 *        → copyAllDtmFeatureTypePointsToPointArraysDtmObject + 释放
 *        → contoursFromDtmObject（参数映射是否正确）
 *        → 只有断线、没有散点的极端输入
 */
static long g_contourLines = 0;
static long g_contourPts = 0;

static int onContour(long dtmFeatureType,
                     DTM_USER_TAG tag,
                     DTM_GUID guid,
                     P3D* pts,
                     long numPts,
                     void* userP)
{
    (void)tag;
    (void)guid;
    (void)userP;
    if (dtmFeatureType == DTMF_CONTOURS && pts && numPts >= 2) {
        ++g_contourLines;
        g_contourPts += numPts;
    }
    return DTM_SUCCESS;
}

static int experimentD(P3D* grid, long numGrid)
{
    BC_DTM_OBJ* dtm = NULL;
    DTM_FEATURE_ID fid;
    long rc;
    long i;
    P3D bl[3];
    long numTri = 0;
    long* triPP = NULL;
    DTM_TIN_POINT** ptsOut = NULL;
    double z1 = 0.0, z2 = 0.0;
    DTM_TIN_POINT tp;

    printf("\n============ 实验 D：对象层迁移用到的 API 冒烟验证 ============\n");

    /* D1：散点 + 硬断线 + 挖孔，三者一起 */
    fid = DTM_NULL_FEATURE_ID;
    rc = bcdtmObject_createDtmObject(&dtm);
    printf("  D1.1 createDtmObject: rc=%ld\n", rc);
    rc = bcdtmObject_storeDtmFeatureInDtmObject(dtm, DTMF_RANDOM_SPOT, (DTM_USER_TAG)0, 3,
                                                &fid, grid, numGrid);
    printf("  D1.2 store(RANDOM_SPOT,%ld): rc=%ld\n", numGrid, rc);
    bl[0].X = 1000.0; bl[0].Y = 1000.0; bl[0].Z = 40.0;
    bl[1].X = 2000.0; bl[1].Y = 2000.0; bl[1].Z = 30.0;
    bl[2].X = 3000.0; bl[2].Y = 2500.0; bl[2].Z = 20.0;
    rc = bcdtmObject_storeDtmFeatureInDtmObject(dtm, DTMF_HARD_BREAK, (DTM_USER_TAG)1000, 3,
                                                &fid, bl, 3);
    printf("  D1.3 store(HARD_BREAK,3 点): rc=%ld\n", rc);
    rc = bcdtmObject_storeDtmFeatureInDtmObject(dtm, DTMF_VOID, (DTM_USER_TAG)2000, 3,
                                                &fid, g_hole1, HOLE_NUMPTS);
    printf("  D1.4 store(VOID,%d 点): rc=%ld\n", HOLE_NUMPTS, rc);
    rc = bcdtmObject_createTinDtmObject(dtm, 3, 100000.0);
    printf("  D1.5 createTinDtmObject(edgeOption=3,maxSide=100000): rc=%ld 点数=%ld\n",
           rc, countDtmPoints(dtm));

    /* D2：三角形 + 索引基准检查 */
    rc = bcdtmLoad_tinTrianglesFromDtmObject(dtm, 0, 0, NULL, 0, &numTri, &triPP, &ptsOut);
    printf("  D2.1 tinTrianglesFromDtmObject: rc=%ld 索引个数=%ld (=%ld 个三角形)\n",
           rc, numTri, numTri / 3);
    if (rc == DTM_SUCCESS && triPP && numTri >= 3) {
        long nPts = countDtmPoints(dtm);
        long mn = triPP[0], mx = triPP[0];
        for (i = 0; i < numTri; ++i) {
            if (triPP[i] < mn) mn = triPP[i];
            if (triPP[i] > mx) mx = triPP[i];
        }
        printf("        索引范围 [%ld..%ld]，点数=%ld ⇒ 索引为 %s 基准\n",
               mn, mx, nPts, (mn >= 1 && mx <= nPts) ? "1-based" : "非 1-based(需核对)");
        free(triPP);
        triPP = NULL;
    }

    /* D3：按特征类型提取孔边界（多边形对象路线，库内标准做法）
     *    不要用 bcdtmList_copyAllDtmFeatureTypePointsToPointArraysDtmObject：
     *    它只 malloc 了"指针数组"、没有分配元素结构体（bcdtmList.c:2950-2956
     *    直接对未初始化指针写 ->pointsP），释放时 free(garbage) 必崩。 */
    {
        DTM_POLYGON_OBJ* poly = NULL;
        long np = 0;
        rc = bcdtmPolygon_createPolygonObject(&poly);
        printf("  D3.1 createPolygonObject: rc=%ld\n", rc);
        rc = bcdtmUtility_copyTinDtmFeatureTypeToPolygonObjectDtmObject(dtm, poly,
                                                                      DTMF_VOID,
                                                                      DTM_NULL_USER_TAG);
        np = poly ? poly->numPolygons : -1;
        printf("  D3.2 copyTinDtmFeatureTypeToPolygonObject(VOID): rc=%ld 环数=%ld\n", rc, np);
        if (poly && np > 0) {
            long ii;
            for (ii = 0; ii < np; ++ii) {
                P3D* pts = NULL;
                long n = 0;
                if (bcdtmPolygon_copyPolygonObjectPolygonToPointArrayPolygon(poly, ii,
                                                                            &pts, &n)
                    == DTM_SUCCESS) {
                    printf("        环[%ld]: 顶点=%ld 面积=%.3f\n", ii, n,
                           poly->polyListP[ii].area);
                    if (pts) {
                        free(pts);
                    }
                }
            }
        }
        rc = bcdtmPolygon_deletePolygonObject(&poly);
        printf("  D3.3 deletePolygonObject: rc=%ld poly=%s\n", rc, poly ? "非空" : "NULL");
    }

    /* D7：统计信息（供 SWDTM info() 使用） */
    {
        long st = 0, nPts = 0, nLines = 0, nTri = 0, cl = 0, fl = 0, nFeat = 0;
        long nBrk = 0, nCont = 0, nVoid = 0, nIsl = 0, nHole = 0, nGrp = 0, mem = 0;
        rc = bcdtmUtility_getStatisticsDtmObject(dtm, &st, &nPts, &nLines, &nTri, &cl, &fl,
                                                 &nFeat, &nBrk, &nCont, &nVoid, &nIsl, &nHole,
                                                 &nGrp, &mem);
        printf("  D7.1 getStatistics: rc=%ld state=%ld 点=%ld 三角=%ld 特征=%ld 断线=%ld "
               "void=%ld 岛=%ld 孔=%ld\n",
               rc, st, nPts, nTri, nFeat, nBrk, nVoid, nIsl, nHole);
    }

    /* D4：等高线（验证对象层参数映射；关键：loadRange=1 才按 conMin..conMax 出线） */
    {
        double zmn = 0.0, zmx = 0.0;
        int cfirst = 1;
        long k = 0;
        while (bcdtmObject_getPointByIndexDtmObject(dtm, k, &tp) == DTM_SUCCESS) {
            if (cfirst) {
                zmn = zmx = tp.Z;
                cfirst = 0;
            }
            else {
                if (tp.Z < zmn) {
                    zmn = tp.Z;
                }
                if (tp.Z > zmx) {
                    zmx = tp.Z;
                }
            }
            ++k;
        }
        g_contourLines = 0;
        g_contourPts = 0;
        rc = bcdtmLoad_contoursFromDtmObject(dtm,
                                             250.0,   /* conInt */
                                             0.0,     /* conReg */
                                             1, zmn, zmx,  /* loadRange=1 + 高程范围 */
                                             0, NULL, 0,   /* loadValues / values / num */
                                             0, 0.0, 0, 0.0, /* smooth */
                                             0, 1, 0, NULL, 0, /* fence */
                                             0, 0, 0.0,        /* depression / maxSlope */
                                             (int (*)())&onContour,
                                             NULL);
        printf("  D4.1 contoursFromDtmObject(range=1, %.2f..%.2f): rc=%ld 等高线=%ld 条 / 顶点=%ld\n",
               zmn, zmx, rc, g_contourLines, g_contourPts);
    }

    /* D8：模拟 SWDTM 的 cutHole（clone + DTM_INTERNAL）——裁剪结果里
     *     void 特征是否登记？能否再取出孔环（决定孔轮廓能否画出来）。*/
    {
        BC_DTM_OBJ* cut = NULL;
        P3D square[5];
        double cz = 0.0;
        long cflag = -1;
        makeHole(square, 900.0, 4200.0, 1000.0); /* 850..950 / 4150..4250，避开已有孔 */
        rc = bcdtmClip_cloneAndClipToPolygonDtmObject(dtm, &cut, square, 5, DTM_INTERNAL);
        printf("  D8.1 cloneAndClip(INTERNAL): rc=%ld\n", rc);
        if (rc == DTM_SUCCESS && cut) {
            long st = 0, nPts = 0, nLines = 0, nTri = 0, cl = 0, fl = 0, nFeat = 0;
            long nBrk = 0, nCont = 0, nVoid = 0, nIsl = 0, nHole = 0, nGrp = 0, mem = 0;
            DTM_POLYGON_OBJ* poly = NULL;
            bcdtmDrape_pointDtmObject(cut, 900.0, 4200.0, &cz, &cflag);
            bcdtmUtility_getStatisticsDtmObject(cut, &st, &nPts, &nLines, &nTri, &cl, &fl,
                                                &nFeat, &nBrk, &nCont, &nVoid, &nIsl, &nHole,
                                                &nGrp, &mem);
            printf("  D8.2 挖孔中心 drapeFlag=%ld（期望 2）；void 特征=%ld 岛=%ld 孔=%ld\n",
                   cflag, nVoid, nIsl, nHole);
            bcdtmPolygon_createPolygonObject(&poly);
            bcdtmUtility_copyTinDtmFeatureTypeToPolygonObjectDtmObject(cut, poly, DTMF_VOID,
                                                                      DTM_NULL_USER_TAG);
            printf("  D8.3 从裁剪结果提取 VOID 环数=%ld（>1 说明原孔也被带过来了）\n",
                   poly ? poly->numPolygons : -1);
            bcdtmPolygon_deletePolygonObject(&poly);
            bcdtmObject_destroyDtmObject(&cut);
        }
    }

    /* D5：drape 复核（挖孔应返回 2） */
    {
        double z = 0.0;
        long flag = -1;
        bcdtmDrape_pointDtmObject(dtm, 2950.0, 2950.0, &z, &flag);
        printf("  D5.1 drape 孔心: flag=%ld z=%.3f（期望 flag=2）\n", flag, z);
    }

    bcdtmObject_destroyDtmObject(&dtm);
    reportActiveObjects("实验 D 销毁后");

    /* D6：极端输入 —— 只有硬断线、没有散点，是否还能建网 */
    {
        BC_DTM_OBJ* d2 = NULL;
        DTM_FEATURE_ID fid2 = DTM_NULL_FEATURE_ID;
        fid2 = DTM_NULL_FEATURE_ID;
        bcdtmObject_createDtmObject(&d2);
        rc = bcdtmObject_storeDtmFeatureInDtmObject(d2, DTMF_HARD_BREAK, (DTM_USER_TAG)1000, 3,
                                                   &fid2, bl, 3);
        rc = bcdtmObject_createTinDtmObject(d2, 1, 0.0);
        printf("  D6.1 仅硬断线(3 点)建网: store rc=%ld createTin rc=%ld 点数=%ld\n",
               rc, rc, countDtmPoints(d2));
        printf("       （SWDTM 里 pts 为空、只有断线时走这条路径）\n");
        bcdtmObject_destroyDtmObject(&d2);
    }

    (void)z1;
    (void)z2;
    return 0;
}

/* ================================================================== */
/* 实验 E：两曲面挖填方（surfaceToSurface）与折线贴合（drapeString）
 *   —— SWDTM 下一步要暴露的两项 L2 能力
 */
static int experimentE(P3D* grid, long numGrid)
{
    BC_DTM_OBJ* ground = NULL;
    BC_DTM_OBJ* designHigh = NULL;
    BC_DTM_OBJ* designLow = NULL;
    DTM_FEATURE_ID fid;
    long rc;
    long i;
    P3D* shifted = NULL;
    double cut = 0.0, fill = 0.0, bal = 0.0, area = 0.0;
    P3D line[3];
    DTM_DRAPE_POINT* dps = NULL;
    long numDps = 0;

    printf("\n============ 实验 E：两曲面挖填方 / 折线贴合 ============\n");

    /* E1：地面 + 两个设计面（整体抬高/降低 10 m） */
    fid = DTM_NULL_FEATURE_ID;
    bcdtmObject_createDtmObject(&ground);
    bcdtmObject_storeDtmFeatureInDtmObject(ground, DTMF_RANDOM_SPOT, 0, 3, &fid, grid, numGrid);
    rc = bcdtmObject_createTinDtmObject(ground, 1, 0.0);
    printf("  E1.1 地面 DTM: rc=%ld 点数=%ld\n", rc, countDtmPoints(ground));

    shifted = (P3D*)malloc(sizeof(P3D) * (size_t)numGrid);
    if (!shifted) {
        return 0;
    }
    for (i = 0; i < numGrid; ++i) {
        shifted[i] = grid[i];
        shifted[i].Z += 10000.0;
    }
    fid = DTM_NULL_FEATURE_ID;
    bcdtmObject_createDtmObject(&designHigh);
    bcdtmObject_storeDtmFeatureInDtmObject(designHigh, DTMF_RANDOM_SPOT, 0, 3, &fid, shifted, numGrid);
    bcdtmObject_createTinDtmObject(designHigh, 1, 0.0);

    for (i = 0; i < numGrid; ++i) {
        shifted[i] = grid[i];
        shifted[i].Z -= 10000.0;
    }
    fid = DTM_NULL_FEATURE_ID;
    bcdtmObject_createDtmObject(&designLow);
    bcdtmObject_storeDtmFeatureInDtmObject(designLow, DTMF_RANDOM_SPOT, 0, 3, &fid, shifted, numGrid);
    bcdtmObject_createTinDtmObject(designLow, 1, 0.0);
    free(shifted);

    rc = bcdtmTinVolume_surfaceToSurfaceDtmObjects(ground, designHigh, NULL, 0, NULL, 0, NULL, NULL,
                                                  &cut, &fill, &bal, &area);
    printf("  E1.2 地面 vs 设计面(高 10m): rc=%ld cut=%.4e fill=%.4e balance=%.4e area=%.4e\n",
           rc, cut, fill, bal, area);
    printf("       预期：地面在设计面之下 -> 只有填方\n");

    cut = fill = bal = area = 0.0;
    rc = bcdtmTinVolume_surfaceToSurfaceDtmObjects(ground, designLow, NULL, 0, NULL, 0, NULL, NULL,
                                                  &cut, &fill, &bal, &area);
    printf("  E1.3 地面 vs 设计面(低 10m): rc=%ld cut=%.4e fill=%.4e balance=%.4e\n",
           rc, cut, fill, bal);
    printf("       预期：只有挖方\n");

    /* E2：折线贴合（断面） */
    line[0].X = 100.0;  line[0].Y = 400.0;  line[0].Z = 0.0;
    line[1].X = 3000.0; line[1].Y = 2500.0; line[1].Z = 0.0;
    line[2].X = 5800.0; line[2].Y = 5000.0; line[2].Z = 0.0;
    rc = bcdtmDrape_stringDtmObject(ground, line, 3, 0, &dps, &numDps);
    printf("  E2.1 drapeString(3 点折线): rc=%ld 输出点数=%ld\n", rc, numDps);
    if (rc == DTM_SUCCESS && dps && numDps > 0) {
        printf("        首点 type=%ld (%.1f, %.1f, %.1f)；末点 type=%ld (z=%.1f)\n",
               dps[0].drapeType, dps[0].drapeX, dps[0].drapeY, dps[0].drapeZ,
               dps[numDps - 1].drapeType, dps[numDps - 1].drapeZ);
        bcdtmDrape_freeDrapePointMemory(&dps, &numDps);
        printf("        已释放 drape 内存（dps=%s）\n", dps ? "非空" : "NULL");
    }
    else if (rc != DTM_SUCCESS) {
        printf("        drapeString 失败（rc=%ld）\n", rc);
    }

    bcdtmObject_destroyDtmObject(&designLow);
    bcdtmObject_destroyDtmObject(&designHigh);
    bcdtmObject_destroyDtmObject(&ground);
    reportActiveObjects("实验 E 销毁后");
    return 0;
}

/* ================================================================== */
/* 实验 F：对象层合并（bcdtmMerge_dtmObjects）
 *   待确认：① checkTinsIntersect 的 internalFlag 语义；② merge 是否改写第 2 个
 *   参数（决定源对象能不能复用）；③ 是否会泄漏；④ clone 后 merge 的可行性。
 */
static double dtmFingerprint(BC_DTM_OBJ* dtm)
{
    DTM_TIN_POINT tp;
    long n = 0;
    double s = 0.0;
    while (bcdtmObject_getPointByIndexDtmObject(dtm, n, &tp) == DTM_SUCCESS) {
        s += tp.X * 0.5 + tp.Y * 0.25 + tp.Z * 0.125;
        ++n;
    }
    return s + (double)n * 1e-6;
}

static int experimentF(P3D* grid, long numGrid)
{
    BC_DTM_OBJ* A = NULL;
    BC_DTM_OBJ* B = NULL;
    BC_DTM_OBJ* clone = NULL;
    DTM_FEATURE_ID fid;
    long rc;
    long i;
    P3D* shifted = NULL;
    long internalFlag = -1;
    double fpB0 = 0.0, fpB1 = 0.0;
    long A0 = 0, A1 = 0, B0 = 0, B1 = 0;

    printf("\n============ 实验 F：对象层合并（merge）============\n");

    /* A = 原网格 */
    fid = DTM_NULL_FEATURE_ID;
    bcdtmObject_createDtmObject(&A);
    bcdtmObject_storeDtmFeatureInDtmObject(A, DTMF_RANDOM_SPOT, 0, 3, &fid, grid, numGrid);
    bcdtmObject_createTinDtmObject(A, 1, 0.0);
    printf("  F0.1 A 建网: 点数=%ld\n", countDtmPoints(A));

    /* B = X 平移 +2000（与 A 部分重叠） */
    shifted = (P3D*)malloc(sizeof(P3D) * (size_t)numGrid);
    if (!shifted) {
        return 0;
    }
    for (i = 0; i < numGrid; ++i) {
        shifted[i] = grid[i];
        shifted[i].X += 2000.0;
    }
    fid = DTM_NULL_FEATURE_ID;
    bcdtmObject_createDtmObject(&B);
    bcdtmObject_storeDtmFeatureInDtmObject(B, DTMF_RANDOM_SPOT, 0, 3, &fid, shifted, numGrid);
    bcdtmObject_createTinDtmObject(B, 1, 0.0);
    free(shifted);
    fpB0 = dtmFingerprint(B);
    B0 = countDtmPoints(B);
    printf("  F0.2 B 建网: 点数=%ld（相对 A 沿 X 平移 2000）\n", B0);

    rc = bcdtmMerge_checkTinsIntersectDtmObject(A, B, &internalFlag);
    printf("  F1.1 checkTinsIntersect: rc=%ld internalFlag=%ld（1=B 完全在 A 内 / 2=部分内外）\n",
           rc, internalFlag);

    /* 先克隆 A（库会就地改第 1 个参数），再合并 B */
    rc = bcdtmObject_cloneDtmObject(A, &clone);
    printf("  F1.2 cloneDtmObject(A): rc=%ld clone=%s 点数=%ld\n",
           rc, clone ? "非空" : "NULL", countDtmPoints(clone));
    A0 = countDtmPoints(clone);
    rc = bcdtmMerge_dtmObjects(clone, B, internalFlag);
    A1 = countDtmPoints(clone);
    printf("  F1.3 merge(dtm1=clone, dtm2=B, flag=%ld): rc=%ld 点数 %ld -> %ld\n",
           internalFlag, rc, A0, A1);
    {
        long numTri = 0;
        long* triPP = NULL;
        DTM_TIN_POINT** ptsOut = NULL;
        if (bcdtmLoad_tinTrianglesFromDtmObject(clone, 0, 0, NULL, 0, &numTri, &triPP, &ptsOut)
            == DTM_SUCCESS) {
            printf("        合并结果三角形=%ld\n", numTri / 3);
            free(triPP);
        }
    }

    fpB1 = dtmFingerprint(B);
    B1 = countDtmPoints(B);
    printf("  F1.4 源 B 是否被改：点数 %ld -> %ld，指纹 %s\n",
           B0, B1, (fpB0 == fpB1) ? "不变（可复用）" : "已变（需克隆）");

    /* 不克隆直接合并到 A，确认"库只改第 1 个参数" */
    {
        long before = countDtmPoints(A);
        rc = bcdtmMerge_dtmObjects(A, B, internalFlag);
        printf("  F1.5 直接 merge 到原 A（不克隆）: rc=%ld 点数 %ld -> %ld\n",
               rc, before, countDtmPoints(A));
    }

    reportActiveObjects("实验 F 合并后");
    bcdtmObject_destroyDtmObject(&clone);
    bcdtmObject_destroyDtmObject(&B);
    bcdtmObject_destroyDtmObject(&A);
    reportActiveObjects("实验 F 销毁后");
    return 0;
}

/* ================================================================== */
int main(void)
{
    P3D* grid;
    long numGrid;

    setvbuf(stdout, NULL, _IONBF, 0);
    printf("=== DTM 库待验证行为 spike ===\n");

    if (bcdtmInitialise() != DTM_SUCCESS) {
        printf("[ERR] bcdtmInitialise 失败\n");
        return 1;
    }

    grid = (P3D*)malloc(sizeof(P3D) * NUM_PTS);
    if (!grid) {
        printf("[ERR] 内存不足\n");
        return 1;
    }
    numGrid = makeGrid(grid, NUM_PTS);
    printf("生成抖动网格：%ld 点（间距 %.0f，抖动 ±0.7）\n", numGrid, SPACING);

    experimentA(grid, numGrid);
    experimentB(grid, numGrid);
    experimentC(grid, numGrid);
    experimentD(grid, numGrid);
    experimentE(grid, numGrid);
    experimentF(grid, numGrid);

    free(grid);
    printf("\n=== spike 结束 ===\n");
    return 0;
}
