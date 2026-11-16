#include "PreCompiled.h"

#include "ViewProviderDWGLineGroup.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <vector>

#include <Inventor/nodes/SoBaseColor.h>
#include <Inventor/nodes/SoCoordinate3.h>
#include <Inventor/nodes/SoGroup.h>
#include <Inventor/nodes/SoIndexedFaceSet.h>
#include <Inventor/nodes/SoIndexedLineSet.h>
#include <Inventor/nodes/SoLightModel.h>
#include <Inventor/nodes/SoPickStyle.h>
#include <Inventor/nodes/SoSeparator.h>

#include <App/Application.h>
#include <App/Document.h>

#include <Base/Console.h>
#include <Base/Parameter.h>

#include <Gui/Selection/SoFCSelection.h>

#include <Mod/Part/App/PartFeature.h>

#include "../App/DWGLineGroup.h"
#include "../App/DWGLineType.h"

#include <BRepBndLib.hxx>
#include <BRepMesh_IncrementalMesh.hxx>
#include <BRep_Tool.hxx>
#include <Bnd_Box.hxx>
#include <Geom_Curve.hxx>
#include <Geom_Line.hxx>
#include <Poly_Triangulation.hxx>
#include <Standard_Failure.hxx>
#include <TopExp_Explorer.hxx>
#include <TopLoc_Location.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <gp_Pnt.hxx>

using namespace SWDWG;

// 性能修复 BEGIN (大地形图导入后平移/缩放卡死)
// ---------------------------------------------------------------------------
// A survey drawing (e.g. 地形图.dwg) imports into line groups carrying more
// than a million edges.  Every one of those edges used to live in a *single*
// SoIndexedLineSet below a *single* render cache, which made three things
// scale with the edge count on every mouse move:
//
//   1. picking: Coin's SoShape::rayPick rejects the whole node with one
//      bounding-box test, then intersects *every* segment.  One node covering
//      the whole map therefore tests all edges on each pre-selection pass.
//   2. culling: one display list replaying every segment cannot drop the parts
//      that are outside the view volume.
//   3. dash cutting: Dir2DashEdgeCap only counted *edges* before cutting; a
//      100k-edge group cut against a short pattern can still explode into
//      millions of segments and stall the GUI thread for a minute.
//
// The knobs below are read from User parameter:BaseApp/Preferences/Mod/SWDWG
// and default to behaviour that leaves ordinary drawings untouched (the
// tile/pick limits only trigger past 5000 / 50000 edges, well above what the
// bridge, frame and DXT test drawings reach per group).
namespace
{

struct Dir2PerfConfig {
    //! Above this edge count the group is picked by bounding box only.
    int pickBBoxEdges = 50000;
    //! Above this edge count the geometry is split into spatial tiles.
    int tileSegments = 5000;
    //! Maximum tile count along one axis (grid is tileMax x tileMax).
    int tileMax = 64;
    //! Edge count above which a dashed group is drawn with the raw shape.
    int dashEdgeCap = 200000;
    //! Estimated cut-segment count above which the cut is skipped.
    int dashOutSegCap = 2000000;
    //! Print one line per rebuilt group to the console.
    bool perfLog = false;
};

Dir2PerfConfig dir2PerfConfig()
{
    Dir2PerfConfig c;
    Base::Reference<ParameterGrp> grp =
        App::GetApplication().GetParameterGroupByPath(
            "User parameter:BaseApp/Preferences/Mod/SWDWG");
    if (grp) {
        c.pickBBoxEdges = grp->GetInt("Dir2PickBBoxEdges", c.pickBBoxEdges);
        c.tileSegments = grp->GetInt("Dir2TileSegments", c.tileSegments);
        c.tileMax = grp->GetInt("Dir2TileMax", c.tileMax);
        c.dashEdgeCap = grp->GetInt("Dir2DashEdgeCap", c.dashEdgeCap);
        c.dashOutSegCap = grp->GetInt("Dir2DashOutSegCap", c.dashOutSegCap);
        c.perfLog = grp->GetBool("Dir2PerfLog", c.perfLog);
    }
    if (c.pickBBoxEdges < 0) {
        c.pickBBoxEdges = 0;
    }
    if (c.tileSegments < 0) {
        c.tileSegments = 0;
    }
    if (c.tileMax < 1) {
        c.tileMax = 1;
    }
    if (c.dashEdgeCap < 0) {
        c.dashEdgeCap = 0;
    }
    if (c.dashOutSegCap < 1) {
        c.dashOutSegCap = 1;
    }
    return c;
}

double dir2Seconds(const std::chrono::steady_clock::time_point& since)
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - since)
        .count();
}

//! Cheap arc-length estimate used only to size the dash budget.
//!
//! A line edge is exact; other curves are chorded coarsely (survey contours
//! are polylines, so this is the rare branch) and the chord sum is inflated
//! because arcs are convex and the chords under-estimate the arc length.
double dir2ApproxLength(const Handle(Geom_Curve)& crv, double first, double last)
{
    if (crv.IsNull()) {
        return 0.0;
    }
    gp_Pnt a;
    gp_Pnt b;
    crv->D0(first, a);
    crv->D0(last, b);
    if (crv->IsKind(STANDARD_TYPE(Geom_Line))) {
        return a.Distance(b);
    }
    double len = 0.0;
    gp_Pnt prev = a;
    const int kChords = 4;
    for (int i = 1; i <= kChords; ++i) {
        gp_Pnt p;
        crv->D0(first + (last - first) * i / kChords, p);
        len += prev.Distance(p);
        prev = p;
    }
    return len * 1.2;
}

int dir2Clamp(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

}  // namespace
// 性能修复 END
// ---------------------------------------------------------------------------

PROPERTY_SOURCE(SWDWG::ViewProviderDWGLineGroup,
                Gui::ViewProviderDocumentObject)

ViewProviderDWGLineGroup::ViewProviderDWGLineGroup()
{
    sPixmap = "Tree_Annotation";
}

ViewProviderDWGLineGroup::~ViewProviderDWGLineGroup()
{
    if (pRoot) {
        pRoot->unref();
    }
}

bool ViewProviderDWGLineGroup::restoring() const
{
    if (pcObject && pcObject->isRestoring()) {
        return true;
    }
    return App::Document::isAnyRestoring();
}

bool ViewProviderDWGLineGroup::importing() const
{
    return pcObject && pcObject->getDocument()
        && pcObject->getDocument()->testStatus(App::Document::Status::Importing);
}

void ViewProviderDWGLineGroup::attach(App::DocumentObject* f)
{
    ViewProviderDocumentObject::attach(f);

    auto* sel = new Gui::SoFCSelection();
    sel->objectName = pcObject->getNameInDocument();
    sel->documentName = pcObject->getDocument()->getName();
    sel->subElementName = "Main";

    // Flat shading: the DWG geometry already carries the resolved colour; we
    // do not want Gouraud lighting to wash it out, and flat BASE_COLOR needs
    // no normals on the face set.
    auto* light = new SoLightModel();
    light->model = SoLightModel::BASE_COLOR;
    sel->addChild(light);

    pColor = new SoBaseColor();
    sel->addChild(pColor);

    pGeom = new SoSeparator();
    sel->addChild(pGeom);

    pRoot = new SoSeparator();
    pRoot->ref();
    pRoot->addChild(sel);
    // Static geometry: freeze into display lists so camera moves / selection
    // highlights do not re-tessellate the tens-of-thousands-edge shapes.
    pRoot->renderCaching = SoSeparator::ON;
    pRoot->boundingBoxCaching = SoSeparator::ON;
    addDisplayMaskMode(pRoot, "3D");

    auto* g = dynamic_cast<DWGLineGroup*>(f);
    if (g && pColor) {
        const Base::Color& c = g->DWGColor.getValue();
        pColor->rgb.setValue(c.r, c.g, c.b);
    }
    if (!restoring() && !importing()) {
        rebuildGeometry();
    }
}

void ViewProviderDWGLineGroup::rebuildGeometry()
{
    if (!pGeom || !pColor) {
        return;
    }
    auto* g = dynamic_cast<DWGLineGroup*>(pcObject);
    if (!g) {
        return;
    }
    const Base::Color& c = g->DWGColor.getValue();
    pColor->rgb.setValue(c.r, c.g, c.b);

    while (pGeom->getNumChildren() > 0) {
        pGeom->removeChild(pGeom->getChild(0));
    }

    // Direction-2 display: the group's persisted Shape is the RAW source
    // geometry (Dir2RawShape).  Dashes are produced here on the fly from
    // DWGSourceShape + the linked linetype definition, so the cut geometry is
    // never materialised into Shape / the file / PartGui.
    TopoDS_Shape shape = g->DWGSourceShape.getValue();
    if (shape.IsNull()) {
        shape = g->Shape.getValue();
    }
    const TopoDS_Shape rawShape = shape;
    if (shape.IsNull()) {
        return;
    }

    // 性能修复 BEGIN: count the raw edges once; the tiling decision needs only
    // the count.  The dash budget additionally needs the total length, which is
    // measured in a second pass and only for the groups that actually carry a
    // dashed linetype (most groups have none).
    const Dir2PerfConfig cfg = dir2PerfConfig();
    const auto tCount0 = std::chrono::steady_clock::now();
    int nEdges = 0;
    for (TopExp_Explorer ce(rawShape, TopAbs_EDGE); ce.More(); ce.Next()) {
        ++nEdges;
    }
    const double tCount = dir2Seconds(tCount0);
    // 性能修复 END

    // LOD budget (P2-lite): when a dash pattern explodes into an impractical
    // number of segments (very long edges vs. a short pattern), rendering
    // every dash is slow no matter how the nodes are built, so such groups are
    // drawn with the raw (solid) shape.
    //
    // The budget MUST be checked before cutting, and so must the result: the
    // previous order cut first and discarded afterwards, which meant a group
    // already far past the budget (hundreds of thousands of edges, e.g. a
    // terrain layer) paid for the full, very expensive expansion only for the
    // result to be thrown away again.
    const auto tDash0 = std::chrono::steady_clock::now();
    bool dashCut = false;
    bool dashSkipped = false;
    if (nEdges > 0 && nEdges <= cfg.dashEdgeCap) {
        if (App::DocumentObject* ref = g->DWGLineTypeRef.getValue()) {
            if (auto* lt = dynamic_cast<SWDWG::DWGLineType*>(ref)) {
                if (!lt->dashes().empty()) {
                    // The definition supplies the pattern; the scale belongs to
                    // the line.  DWGLineScale is this group's own import-time
                    // scale (LTSCALE x this entity's linetype scale) and the
                    // definition contributes only a shared multiplier, so
                    // groups sharing a linetype keep their own dash spacing.
                    const double scale = effectiveLineScale(
                        g->DWGLineScale.getValue(),
                        lt->ScaleOverride.getValue());
                    // 性能修复 BEGIN: estimate the cut size BEFORE cutting.
                    // Cutting is O(total length / period) and allocates a new
                    // edge per dash, so a long line against a fine pattern can
                    // freeze the GUI thread for minutes even when the edge
                    // count is modest.  A group that is already past the budget
                    // by edge count alone is rejected without measuring.
                    double rawLen = 0.0;
                    bool skipCut = nEdges > cfg.dashOutSegCap;
                    if (!skipCut) {
                        for (TopExp_Explorer le(rawShape, TopAbs_EDGE); le.More();
                             le.Next()) {
                            const TopoDS_Edge& leEdge = TopoDS::Edge(le.Current());
                            Standard_Real lf = 0.0;
                            Standard_Real ll = 0.0;
                            Handle(Geom_Curve) lcrv = BRep_Tool::Curve(leEdge, lf, ll);
                            if (!lcrv.IsNull()) {
                                rawLen += dir2ApproxLength(lcrv, lf, ll);
                            }
                        }
                    }
                    double period = lt->patternLen() * scale;
                    if (period <= 1e-9) {
                        double sum = 0.0;
                        for (const LineTypeDash& d : lt->dashes()) {
                            sum += std::abs(d.length) * scale;
                        }
                        period = sum;
                    }
                    std::size_t ink = 0;
                    for (const LineTypeDash& d : lt->dashes()) {
                        if (d.length >= 0.0) {
                            ++ink;
                        }
                    }
                    double estimate = static_cast<double>(nEdges);
                    if (period > 1e-9) {
                        estimate += (rawLen / period + 1.0)
                            * static_cast<double>(ink > 0 ? ink : 1);
                    }
                    if (!skipCut && estimate <= static_cast<double>(cfg.dashOutSegCap)) {
                        try {
                            TopoDS_Shape cut = expandShapeByPattern(
                                rawShape, lt->dashes(), scale, lt->patternLen());
                            int cutEdges = 0;
                            bool within = true;
                            if (!cut.IsNull()) {
                                for (TopExp_Explorer ke(cut, TopAbs_EDGE);
                                     ke.More();
                                     ke.Next()) {
                                    if (++cutEdges > cfg.dashEdgeCap) {
                                        within = false;
                                        break;
                                    }
                                }
                            }
                            if (!cut.IsNull() && within) {
                                shape = cut;
                                dashCut = true;
                            }
                        }
                        catch (const Standard_Failure&) {
                            // keep the raw shape on cutter failure
                        }
                    }
                    else {
                        dashSkipped = true;
                    }
                    // 性能修复 END
                }
            }
        }
    }
    const double tDash = dir2Seconds(tDash0);

    // 性能修复 BEGIN: shape bounds (also reused for the face deflection).
    Bnd_Box shapeBox;
    BRepBndLib::Add(shape, shapeBox);
    double diag = 0.0;
    gp_Pnt boxMin;
    gp_Pnt boxMax;
    if (!shapeBox.IsVoid()) {
        boxMin = shapeBox.CornerMin();
        boxMax = shapeBox.CornerMax();
        diag = boxMin.Distance(boxMax);
    }
    // 性能修复 END

    // --- edges as tiled polyline sets -----------------------------------
    // 性能修复 BEGIN
    const bool tiled = cfg.tileSegments > 0 && nEdges > cfg.tileSegments;
    int grid = 1;
    if (tiled) {
        const double want = std::ceil(
            std::sqrt(static_cast<double>(nEdges)
                      / static_cast<double>(cfg.tileSegments)));
        grid = dir2Clamp(static_cast<int>(want), 1, cfg.tileMax);
    }
    const int nTiles = grid * grid;

    // One big display list defeats per-tile frustum culling: the parent cache
    // replays every segment without traversing the children.  In tiled mode
    // the tiles own their caches and pRoot must not.
    pRoot->renderCaching = tiled ? SoSeparator::OFF : SoSeparator::ON;

    // Above the pick limit the group is picked by bounding box: one box test
    // per tile instead of a segment/ray intersection per edge.  The whole
    // group still highlights on pre-selection, which is what the tree/3D view
    // offers for object-level selection anyway.
    const bool pickByBox = cfg.pickBBoxEdges > 0 && nEdges > cfg.pickBBoxEdges;
    if (pickByBox) {
        auto* pickStyle = new SoPickStyle();
        pickStyle->style = SoPickStyle::BOUNDING_BOX;
        pGeom->addChild(pickStyle);
    }

    std::vector<std::vector<SbVec3f>> tilePts(static_cast<std::size_t>(nTiles));
    std::vector<std::vector<int32_t>> tileIdx(static_cast<std::size_t>(nTiles));

    const double spanX = tiled ? std::max(1e-9, boxMax.X() - boxMin.X()) : 1.0;
    const double spanY = tiled ? std::max(1e-9, boxMax.Y() - boxMin.Y()) : 1.0;
    const auto tSample0 = std::chrono::steady_clock::now();
    TopExp_Explorer ex(shape, TopAbs_EDGE);
    for (; ex.More(); ex.Next()) {
        const TopoDS_Edge& edge = TopoDS::Edge(ex.Current());
        Standard_Real first = 0.0;
        Standard_Real last = 0.0;
        Handle(Geom_Curve) crv = BRep_Tool::Curve(edge, first, last);
        if (crv.IsNull()) {
            continue;
        }
        const bool linear = crv->IsKind(STANDARD_TYPE(Geom_Line));
        const int n = linear ? 2 : 25;  // arc / spline samples
        int tile = 0;
        if (tiled) {
            gp_Pnt mid;
            crv->D0(0.5 * (first + last), mid);
            const int ix = dir2Clamp(
                static_cast<int>((mid.X() - boxMin.X()) / spanX * grid),
                0,
                grid - 1);
            const int iy = dir2Clamp(
                static_cast<int>((mid.Y() - boxMin.Y()) / spanY * grid),
                0,
                grid - 1);
            tile = iy * grid + ix;
        }
        std::vector<SbVec3f>& pts = tilePts[static_cast<std::size_t>(tile)];
        std::vector<int32_t>& idx = tileIdx[static_cast<std::size_t>(tile)];
        const int base = static_cast<int>(pts.size());
        for (int i = 0; i < n; ++i) {
            const double t = first + (last - first) * i / (n - 1);
            gp_Pnt p;
            crv->D0(t, p);
            pts.emplace_back(static_cast<float>(p.X()),
                             static_cast<float>(p.Y()),
                             static_cast<float>(p.Z()));
        }
        for (int i = 0; i < n; ++i) {
            idx.push_back(base + i);
        }
        idx.push_back(-1);
    }

    for (int t = 0; t < nTiles; ++t) {
        std::vector<SbVec3f>& pts = tilePts[static_cast<std::size_t>(t)];
        std::vector<int32_t>& idx = tileIdx[static_cast<std::size_t>(t)];
        if (pts.empty() || idx.empty()) {
            continue;
        }
        auto* coords = new SoCoordinate3();
        auto* lines = new SoIndexedLineSet();
        coords->point.setNum(static_cast<int>(pts.size()));
        coords->point.setValues(0, static_cast<int>(pts.size()), pts.data());
        lines->coordIndex.setNum(static_cast<int>(idx.size()));
        lines->coordIndex.setValues(0, static_cast<int>(idx.size()), idx.data());
        if (tiled) {
            // Each tile is its own cache + bounding box, so off-screen tiles
            // are rejected by SoSeparator::GLRenderBelowPath's frustum test and
            // picking only intersects the segments of the tiles it hits.
            auto* tileSep = new SoSeparator();
            tileSep->renderCaching = SoSeparator::ON;
            tileSep->boundingBoxCaching = SoSeparator::ON;
            tileSep->addChild(coords);
            tileSep->addChild(lines);
            pGeom->addChild(tileSep);
        }
        else {
            pGeom->addChild(coords);
            pGeom->addChild(lines);
        }
    }
    const double tSample = dir2Seconds(tSample0);
    // 性能修复 END

    // --- faces (triangulated) when the group contains surfaces ---------
    int faceCount = 0;
    for (TopExp_Explorer fe(shape, TopAbs_FACE); fe.More(); fe.Next()) {
        ++faceCount;
    }
    if (faceCount == 0) {
        // 性能修复 BEGIN
        if (cfg.perfLog) {
            Base::Console().message(
                "[SWDWG] line group '{}': edges={} tiles={}({}x{}) pickBox={} "
                "dash={} count={:.3f}s dash={:.3f}s build={:.3f}s\n",
                pcObject->getFullName(),
                nEdges,
                tiled ? grid * grid : 0,
                grid,
                grid,
                pickByBox ? 1 : 0,
                dashCut ? "cut" : (dashSkipped ? "skipped" : "none"),
                tCount,
                tDash,
                tSample);
        }
        // 性能修复 END
        return;
    }
    const double deflection =
        diag > 0.0 ? std::max(1e-3, diag * 1e-3) : 0.1;
    BRepMesh_IncrementalMesh mesher(shape, deflection);

    std::vector<SbVec3f> fpts;
    std::vector<int32_t> fidx;
    TopExp_Explorer fe2(shape, TopAbs_FACE);
    for (; fe2.More(); fe2.Next()) {
        const TopoDS_Face& face = TopoDS::Face(fe2.Current());
        TopLoc_Location loc;
        Handle(Poly_Triangulation) tri = BRep_Tool::Triangulation(face, loc);
        if (tri.IsNull() || tri->NbNodes() < 3) {
            continue;
        }
        const int offset = static_cast<int>(fpts.size());
        for (Standard_Integer i = 1; i <= tri->NbNodes(); ++i) {
            gp_Pnt p = tri->Node(i);
            p.Transform(loc.Transformation());
            fpts.emplace_back(static_cast<float>(p.X()),
                              static_cast<float>(p.Y()),
                              static_cast<float>(p.Z()));
        }
        for (Standard_Integer t = 1; t <= tri->NbTriangles(); ++t) {
            Standard_Integer n1 = 0, n2 = 0, n3 = 0;
            tri->Triangle(t).Get(n1, n2, n3);
            fidx.push_back(offset + n1 - 1);
            fidx.push_back(offset + n2 - 1);
            fidx.push_back(offset + n3 - 1);
            fidx.push_back(-1);
        }
    }
    if (!fpts.empty() && !fidx.empty()) {
        auto* coords = new SoCoordinate3();
        auto* faces = new SoIndexedFaceSet();
        coords->point.setNum(static_cast<int>(fpts.size()));
        coords->point.setValues(0, static_cast<int>(fpts.size()), fpts.data());
        faces->coordIndex.setNum(static_cast<int>(fidx.size()));
        faces->coordIndex.setValues(0, static_cast<int>(fidx.size()),
                                    fidx.data());
        pGeom->addChild(coords);
        pGeom->addChild(faces);
    }
    // 性能修复 BEGIN
    if (cfg.perfLog) {
        Base::Console().message(
            "[SWDWG] line group '{}': edges={} tiles={}({}x{}) pickBox={} "
            "dash={} faces={} count={:.3f}s dash={:.3f}s build={:.3f}s\n",
            pcObject->getFullName(),
            nEdges,
            tiled ? grid * grid : 0,
            grid,
            grid,
            pickByBox ? 1 : 0,
            dashCut ? "cut" : (dashSkipped ? "skipped" : "none"),
            faceCount,
            tCount,
            tDash,
            tSample);
    }
    // 性能修复 END
}

void ViewProviderDWGLineGroup::updateData(const App::Property* prop)
{
    if (prop && !restoring() && !importing()) {
        const char* n = prop->getName();
        if (n && (std::strcmp(n, "Shape") == 0
                  || std::strcmp(n, "DWGColor") == 0
                  || std::strcmp(n, "DWGSourceShape") == 0
                  || std::strcmp(n, "DWGLineTypeRef") == 0
                  || std::strcmp(n, "DWGLineScale") == 0)) {
            rebuildGeometry();
        }
    }
    if (pRoot) {
        pRoot->touch();
    }
    ViewProviderDocumentObject::updateData(prop);
}

void ViewProviderDWGLineGroup::finishRestoring()
{
    if (!importing()) {
        rebuildGeometry();
    }
    ViewProviderDocumentObject::finishRestoring();
}

void ViewProviderDWGLineGroup::onChanged(const App::Property* prop)
{
    ViewProviderDocumentObject::onChanged(prop);
}

std::vector<std::string> ViewProviderDWGLineGroup::getDisplayModes() const
{
    return {"3D"};
}

void ViewProviderDWGLineGroup::setDisplayMode(const char* ModeName)
{
    if (strcmp(ModeName, "3D") == 0) {
        setDisplayMaskMode("3D");
    }
    ViewProviderDocumentObject::setDisplayMode(ModeName);
}
