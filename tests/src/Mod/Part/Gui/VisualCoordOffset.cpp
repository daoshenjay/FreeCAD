// SPDX-License-Identifier: LGPL-2.1-or-later

#include <gtest/gtest.h>

#include <cmath>

#include <BRepPrimAPI_MakeCylinder.hxx>
#include <gp_Ax2.hxx>
#include <gp_Dir.hxx>
#include <gp_Pnt.hxx>

#include <Inventor/SoDB.h>
#include <Inventor/nodes/SoCoordinate3.h>
#include <Inventor/nodes/SoNormal.h>
#include <Inventor/nodes/SoTransform.h>

#include <Mod/Part/Gui/SoBrepEdgeSet.h>
#include <Mod/Part/Gui/SoBrepFaceSet.h>
#include <Mod/Part/Gui/SoBrepPointSet.h>
#include <Mod/Part/Gui/ViewProviderExt.h>


namespace
{
// Rendering of a shape far away from the origin must keep the float32
// vertices small (the float32 ULP at 1e9 mm is 64 mm) and add the
// reference point back through the offset node.
constexpr double largeCoordinate = 1.0e9;
constexpr double cylinderRadius = 100.0;
constexpr double cylinderHeight = 500.0;

struct RenderedShape
{
    SoCoordinate3* coords {nullptr};
    SoTransform* offset {nullptr};

    RenderedShape()
    {
        coords = new SoCoordinate3;
        coords->ref();
        offset = new SoTransform;
        offset->ref();
    }

    ~RenderedShape()
    {
        coords->unref();
        offset->unref();
    }

    void render(const TopoDS_Shape& shape, SoTransform* offsetNode)
    {
        SoNormal* norm = new SoNormal;
        norm->ref();
        PartGui::SoBrepFaceSet* faceset = new PartGui::SoBrepFaceSet;
        faceset->ref();
        PartGui::SoBrepEdgeSet* lineset = new PartGui::SoBrepEdgeSet;
        lineset->ref();
        PartGui::SoBrepPointSet* nodeset = new PartGui::SoBrepPointSet;
        nodeset->ref();
        PartGui::ViewProviderPartExt::setupCoinGeometry(
            shape,
            coords,
            faceset,
            norm,
            lineset,
            nodeset,
            0.5,
            0.5,
            false,
            offsetNode
        );
        norm->unref();
        faceset->unref();
        lineset->unref();
        nodeset->unref();
    }
};

TopoDS_Shape makeCylinder(const gp_Pnt& origin)
{
    const gp_Ax2 axis(origin, gp_Dir(0, 0, 1));
    BRepPrimAPI_MakeCylinder maker(axis, cylinderRadius, cylinderHeight);
    return maker.Shape();
}

double maxAbsCoord(SoCoordinate3* coords)
{
    double maxAbs = 0.0;
    for (int i = 0; i < coords->point.getNum(); ++i) {
        float x = 0.0F, y = 0.0F, z = 0.0F;
        coords->point[i].getValue(x, y, z);
        maxAbs = std::max(maxAbs, static_cast<double>(std::fabs(x)));
        maxAbs = std::max(maxAbs, static_cast<double>(std::fabs(y)));
        maxAbs = std::max(maxAbs, static_cast<double>(std::fabs(z)));
    }
    return maxAbs;
}

// All reconstructed points must lie on the original cylinder, i.e. the
// rendering is rigid and the float32 quantization error stayed tiny.
void expectCylinderPreserved(SoCoordinate3* coords, const SbVec3f& translation)
{
    ASSERT_GT(coords->point.getNum(), 0);
    double maxRadialError = 0.0;
    double minZ = 1.0e30, maxZ = -1.0e30;
    for (int i = 0; i < coords->point.getNum(); ++i) {
        float x = 0.0F, y = 0.0F, z = 0.0F;
        coords->point[i].getValue(x, y, z);
        const double wx = static_cast<double>(x) + translation[0];
        const double wy = static_cast<double>(y) + translation[1];
        const double wz = static_cast<double>(z) + translation[2];
        const double radial = std::hypot(wx - largeCoordinate, wy - largeCoordinate);
        maxRadialError = std::max(maxRadialError, std::fabs(radial - cylinderRadius));
        minZ = std::min(minZ, wz);
        maxZ = std::max(maxZ, wz);
    }
    EXPECT_LT(maxRadialError, 0.5);
    EXPECT_NEAR(minZ, 0.0, 0.5);
    EXPECT_NEAR(maxZ, cylinderHeight, 0.5);
}

}  // namespace

class VisualCoordOffsetTest: public ::testing::Test
{
protected:
    static void SetUpTestSuite()
    {
        SoDB::init();
        if (PartGui::SoBrepFaceSet::getClassTypeId().isBad()) {
            PartGui::SoBrepFaceSet::initClass();
        }
        if (PartGui::SoBrepEdgeSet::getClassTypeId().isBad()) {
            PartGui::SoBrepEdgeSet::initClass();
        }
        if (PartGui::SoBrepPointSet::getClassTypeId().isBad()) {
            PartGui::SoBrepPointSet::initClass();
        }
    }
};

TEST_F(VisualCoordOffsetTest, largeCoordinateShapeIsShiftedToOrigin)
{
    RenderedShape rendered;
    const TopoDS_Shape shape = makeCylinder(gp_Pnt(largeCoordinate, largeCoordinate, 0.0));

    rendered.render(shape, rendered.offset);

    ASSERT_GT(rendered.coords->point.getNum(), 0);
    // The vertices themselves must be small enough for float32 to keep
    // the cylinder round (the historic output was >= 1e9 mm).
    EXPECT_LT(maxAbsCoord(rendered.coords), 1.0e4);

    const SbVec3f translation = rendered.offset->translation.getValue();
    EXPECT_NEAR(translation[0], largeCoordinate, 1.0);
    EXPECT_NEAR(translation[1], largeCoordinate, 1.0);
    EXPECT_NEAR(translation[2], cylinderHeight / 2.0, 1.0);

    expectCylinderPreserved(rendered.coords, translation);
}

TEST_F(VisualCoordOffsetTest, smallShapeKeepsExactCoordinates)
{
    RenderedShape rendered;
    const TopoDS_Shape shape = makeCylinder(gp_Pnt(0.0, 0.0, 0.0));

    rendered.render(shape, rendered.offset);

    ASSERT_GT(rendered.coords->point.getNum(), 0);
    const SbVec3f translation = rendered.offset->translation.getValue();
    EXPECT_EQ(translation[0], 0.0F);
    EXPECT_EQ(translation[1], 0.0F);
    EXPECT_EQ(translation[2], 0.0F);

    // Vertices stay in place, i.e. below the threshold the historic
    // output is produced unchanged.
    float minZ = 1.0e30F, maxZ = -1.0e30F;
    for (int i = 0; i < rendered.coords->point.getNum(); ++i) {
        float x = 0.0F, y = 0.0F, z = 0.0F;
        rendered.coords->point[i].getValue(x, y, z);
        EXPECT_LE(std::hypot(x, y), cylinderRadius + 1.0);
        minZ = std::min(minZ, z);
        maxZ = std::max(maxZ, z);
    }
    EXPECT_NEAR(minZ, 0.0, 1.0);
    EXPECT_NEAR(maxZ, cylinderHeight, 1.0);
}

TEST_F(VisualCoordOffsetTest, withoutOffsetNodeVerticesStayAbsolute)
{
    RenderedShape rendered;
    const TopoDS_Shape shape = makeCylinder(gp_Pnt(largeCoordinate, largeCoordinate, 0.0));

    rendered.render(shape, nullptr);

    // Callers without an offset node (preview, sketch internal shape)
    // keep the historic contract of absolute vertices.
    ASSERT_GT(rendered.coords->point.getNum(), 0);
    EXPECT_GT(maxAbsCoord(rendered.coords), 9.0e8);
}
