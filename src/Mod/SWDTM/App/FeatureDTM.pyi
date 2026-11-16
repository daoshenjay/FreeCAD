# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Python binding declaration for FeatureDTM.
#
# src/Tools/bindings/generate.py reads this file and generates
# FeatureDTMPy.h / FeatureDTMPy.cpp in the build directory; the method
# bodies are hand written in FeatureDTMPyImp.cpp.
#
# NOTE: this file must stay pure ASCII - the binding generator opens it with
# the system locale codec (e.g. GBK on a Chinese Windows), so any non-ASCII
# character would break the code generation step.
#
# The class name must be the name of the C++ twin class (FeatureDTM); the
# generator appends "Py" to get the C++ wrapper class FeatureDTMPy.

from typing import Any

from Base.Metadata import export

from App.GeoFeature import GeoFeature


@export(
    Include="Mod/SWDTM/App/FeatureDTM.h",
    FatherInclude="App/GeoFeaturePy.h",
    Namespace="SWDTM",
)
class FeatureDTM(GeoFeature):
    """
    DTM (TIN) terrain object - Python wrapper of SWDTM::FeatureDTM.

    Builds a triangulated terrain from scatter points, optionally constrained
    by hard breaklines (contours). Factory defaults: triangle faces are hidden,
    boundary edges and contour lines (2500 mm interval) are shown, textures are
    not rendered, and the triangulation uses "Max Edge Length" with a maximum
    external triangle side of 100000 mm. Importing data (loadXYZ(), or the DWG
    text-layer command) replaces that factory default by a value fitted to the
    imported data unless you already changed it yourself - see
    suggestMaxEdgeLength().

    MaxEdgeLength and ContourInterval are length properties: the property editor
    shows them with a unit (mm, m, ...) following the user unit scheme, and they
    accept any length unit on input (e.g. dtm.MaxEdgeLength = "0.5 m", or a plain
    number which is interpreted as millimetre). Reading them from Python returns a
    Base.Quantity, so get millimetres via
    dtm.MaxEdgeLength.getValueAs("mm").Value (or info()["MaxEdgeLength"], always
    mm); plain arithmetic like dtm.MaxEdgeLength - 100000.0 raises Unit mismatch.

    UNITS OF THE METHOD API (this file documents it): every coordinate, length,
    area and volume passed to or returned from the methods below is expressed in
    SI base units - metre (m), square metre (m^2) and cubic metre (m^3). This is
    different from the properties: the properties (Points, TINPoints, ...) and
    .FCStd files stay in FreeCAD's internal millimetre, and the C++ / DTM library
    layer works in millimetre as well. The binding converts once on the way in
    (argument * 1000) and once on the way out (result / 1000), so scripts can work
    entirely in metres while the stored geometry remains untouched:
        dtm.buildTIN([(100.0, 200.0, 5.0)])   # metres
        z, flag = dtm.drape(100.0, 200.0)     # metres in, metres out
    Angles (degree), ratios, counts, booleans and enumerations are not converted.
    loadXYZ() is the exception: its argument is a file path and the file content
    declares its own unit, so no metre conversion is applied to coordinates there.

    Author: SWDTM (LGPL-2.1-or-later)
    """

    def loadXYZ(self, filePath: str) -> bool:
        """Load scatter points from a text file and build the TIN immediately.

        loadXYZ(filePath) -> bool

        Each line holds three numbers "X Y Z". Blank lines and lines starting
        with '#', '/' or ';' are skipped. The parsed points are also stored in
        the Points property so that later parameter changes can rebuild the TIN.
        Returns success.

        Units: loadXYZ() takes a file path, not coordinates, so it is the one
        method that does NOT go through the metre API conversion. Values are read
        as millimetres (FreeCAD's internal unit) unless a comment line declares
        the unit (convention: "xyz meter", also accepted: "unit: m"); then the
        coordinates are converted to millimetres once, while reading - the stored
        Points/TINPoints are always millimetres and no scale
        property is involved. The two absolute length parameters are NOT scaled
        with the file unit (that used to turn the factory default contour
        interval of 2500 mm into 2500 m for a metre file, which yields no contour
        lines at all). Once the points are loaded they are auto-fitted from the
        data instead, each one only while it is still at its factory default
        (MaxEdgeLength 100000 mm, ContourInterval 2500 mm): see
        suggestMaxEdgeLength() and suggestContourInterval().
        Recognised units: mm/cm/m/km/in/ft/yd.
        """
        ...

    def layerPolylines(self, sources: Any, document: Any = ...) -> Any:
        """Collect contour polyline vertices from the DWG import tree of a reference document.

        layerPolylines(sources[, document]) -> list[list[(x, y, z)]]

        The SWDWG importer organises its result as App::Part containers (not as
        Groups):

            DWG (Part) -> layer Part (label "Layer: <name>")
                       -> kind Part (e.g. LINE, TEXT)
                       -> SWDWG::DWGLineGroup ...

        so every item of sources is either

          * a container object (a FreeCAD document object, e.g. that layer
            Part) - its Group members are walked recursively and the geometry
            of every SWDWG::DWGLineGroup found below it is collected; or
          * a name (str) - treated as a container when it matches an object name
            in the document, otherwise as a layer name, in which case the line
            objects (matched by type name, so SWDTM keeps no compile-time
            dependency on SWDWG) carrying that Layer property are scanned.

        Several items are merged: every item appends its polylines to the same
        result, in the order given (exactly the behaviour of the "Generate DTM
        from DWG layers" command).

        One DWGLineGroup keeps every drawing entity of one layer/style in a
        single raw shape, so its geometry (property DWGSourceShape, an OCC
        shape) is split into edges, sampled and chained end-to-end into
        polylines that restore the original DWG polyline / spline vertex order.
        Closed loops do not repeat the first point; polylines with fewer than 2
        vertices are dropped.

        No unit has to be given: DWGSourceShape holds FreeCAD internal mm (the
        SWDWG importer already scaled every shape into document units), so the
        stored geometry is read as mm and the result is returned in METRE.
        The result can be fed straight to buildTIN() as hard breaklines:

            dtm.layerPolylines(ref_doc.getObject("SWDWG_Layer_0"), ref_doc)
            dtm.layerPolylines(["DGX", "DGX1"], ref_doc)

        document selects which drawing is scanned: pass a document name or a
        FreeCAD document object. This matters because the DWG reference document
        (the .fcstd produced by importing a DWG) is normally NOT the document the
        DTM lives in. When omitted, the document this DTM belongs to is scanned.

        An empty list means nothing usable was found for those sources.
        """
        ...

    def buildTIN(self, points: list = ..., breaklines: list = ...) -> bool:
        """Build or rebuild the TIN triangulation.

        buildTIN()                     -> bool   rebuild from the stored input
        buildTIN(points)               -> bool   store points then rebuild
        buildTIN(points, breaklines)   -> bool   store points + breaklines then rebuild

        points:     optional scatter points; items are Base.Vector or
                    (x, y, z) tuples, in metre.
        breaklines: optional hard-breakline polylines (e.g. contour lines),
                    given as a sequence of point sequences, in metre.

        Omitted arguments keep the input already stored in the properties
        (Points / BreaklinePoints + Breaklines). The triangulation uses the
        current EdgeMethod / MaxEdgeLength and extracts contours with the
        current ContourInterval (2500 mm by default; the properties themselves
        stay in FreeCAD length units and are NOT affected by the metre API).
        """
        ...

    def suggestMaxEdgeLength(self) -> float:
        """Suggest a MaxEdgeLength that fits the current input data.

        suggestMaxEdgeLength() -> float   (metre; 0.0 = cannot estimate)

        Estimation (same scale as the warning buildTIN() emits when the
        threshold is far below the point spacing):

            spacing       = sqrt(XY bbox area / number of vertices)
            MaxEdgeLength = 5 * spacing      (rounded to 2 significant digits)

        The vertex count includes BreaklinePoints and HolePoints, because the
        library inserts every breakline vertex into the triangulation; counting
        only Points overestimates the spacing by orders of magnitude (measured:
        16,255 scatter points -> 54 m, but 1.33 M vertices including contour
        lines -> 6 m, while the real mesh edges are 1.6 m median and 10.7 m at
        the 99th percentile). The factor 5 is chosen so the threshold only
        removes the filler triangles that span data gaps / lie outside the
        hull, never the terrain itself.

        Returns 0.0 when there is too little input (fewer than 16 vertices or a
        degenerate bounding box). Read-only: no property is modified - assign
        the result to MaxEdgeLength yourself to apply it. Note the unit bridge:
        this method returns metre, while MaxEdgeLength is a length property
        whose plain number is interpreted as millimetre, so write
        dtm.MaxEdgeLength = "%g m" % value (or value * 1000.0). The import paths
        (loadXYZ(), and the DWG text-layer command) already adopt this value
        automatically while MaxEdgeLength is still at its factory default of
        100000 mm; a value you set yourself is never overwritten.
        """
        ...

    def isMajorContourLevel(self, z: float) -> bool:
        """Tell whether a contour at elevation z is an index (major) contour.

        isMajorContourLevel(z) -> bool

        Index contours are a display-layer concept (the library only knows one
        interval - see doc/DTM_LIBRARY_NOTES.md section 11.1). A contour line is
        an index contour when its elevation lies within half an intermediate
        interval of a multiple of MajorContourInterval (which resolves to
        5 x EffectiveContourInterval when MajorContourInterval is 0, the
        map-style default of one index contour every 5 intermediate contours).

        z is in metre, like every length in the method API. Returns False when the
        index interval cannot be resolved yet (nothing built) - and also when
        the index interval is not a multiple of the intermediate interval and no
        contour line happens to sit on that level (nothing is labelled in that
        case, instead of labelling a neighbouring line).
        """
        ...

    def suggestContourInterval(self) -> float:
        """Suggest a ContourInterval that fits the current input data.

        suggestContourInterval() -> float   (metre; 0.0 = cannot estimate)

        Uses exactly the rule the automatic contour extraction uses:

            interval = relief / 30, snapped to the 1 / 2 / 5 x 10^k ladder

        measured over the elevation range of Points + BreaklinePoints +
        HolePoints. Examples: relief 342 m -> 10 m (about 34 contour lines),
        relief 4138 m -> 100 m (about 41 lines).

        Why this exists: loadXYZ() used to scale the absolute length parameters
        by the file unit, which turned the 2500 mm factory default into 2500 m
        (2,500,000 mm) for a metre file - on a few hundred metres of relief that
        produces no contour lines at all. The interval must follow the data
        relief, not the coordinate unit.

        Returns 0.0 when there is too little input (< 16 vertices) or no relief
        at all (flat data). Read-only: no property is modified - assign the
        result to ContourInterval yourself to apply it. Note the unit bridge:
        this method returns metre, while ContourInterval is a length property
        whose plain number is interpreted as millimetre, so write
        dtm.ContourInterval = "%g m" % value (or value * 1000.0). Imports adopt
        this value automatically while ContourInterval is still at its factory
        default of 2500 mm; a value you set yourself (including an explicit
        0 = automatic) is never overwritten.
        """
        ...

    def drape(self, x: float, y: float) -> Any:
        """Interpolate the terrain height at (x, y).

        drape(x, y) -> (z, drapeFlag)

        x, y and the returned z are in metre.

        drapeFlag: 0 = outside the TIN, 1 = inside the TIN, 2 = inside a void,
        3 = on an edge or vertex.

        A built TIN is required, but you do not have to build it yourself: the
        TIN cache is memory-only (it is not saved with the document), so right
        after reopening a document this call rebuilds it once from the stored
        input (Points / Breaklines) - the same entry the GUI commands use. Only
        when there is nothing to rebuild from is RuntimeError raised.
        """
        ...

    def queryPoint(self, x: float, y: float) -> Any:
        """Interpolate the height and return slope/aspect attributes.

        queryPoint(x, y) -> dict

        x, y and Z / TriangleHeight are in metre; the angles keep their unit.

        Dictionary keys: Z / DrapeFlag / Slope (degree) / SlopePercent (%)
        / Aspect (degree) / TriangleHeight. The slope attributes are only
        meaningful when the query point lies strictly inside a triangle
        (DrapeFlag == 1).

        A built TIN is required, but it is rebuilt automatically from the
        stored input when the document was just reopened (see drape()).
        """
        ...

    def setHoles(self, holes: list) -> bool:
        """Set the void/hole polylines (areas where no triangles are generated).

        setHoles(holes) -> bool

        holes: a sequence of closed polylines, each given as a sequence of
        Base.Vector or (x, y, z) tuples, in metre. Polylines are closed
        automatically, duplicates and polylines with less than 3 points are
        dropped. Call buildTIN() afterwards to apply them (the hole is a
        data-layer feature, so it only takes effect while triangulating).

        Example: setHoles([[(0,0,0), (10,0,0), (10,10,0), (0,10,0)]])
        """
        ...

    def addHole(self, hole: list) -> bool:
        """Append one void/hole polyline to the existing ones.

        addHole(hole) -> bool

        hole: one closed polyline as a sequence of Base.Vector or (x, y, z)
        tuples. Call buildTIN() afterwards to apply it.
        """
        ...

    def clearHoles(self) -> bool:
        """Remove all void/hole polylines; call buildTIN() to fill them back in.

        clearHoles() -> bool
        """
        ...

    def holes(self) -> Any:
        """Return the configured void/hole polylines as a list of (x, y, z) lists.

        holes() -> list[list[tuple]]

        Coordinates are in metre. This is the input configuration
        (Holes / HolePoints), not the boundary rings extracted from the built
        TIN - use voids() for those.
        """
        ...

    def voids(self) -> Any:
        """Return the void/hole boundary rings extracted from the built TIN.

        voids() -> list[list[tuple]]

        Each item is a closed ring of (x, y, z) tuples, in metre
        (VoidPoints / VoidLines). Empty until buildTIN() has been called with
        holes configured; the ring usually contains more points than the input
        polyline because all TIN points lying on the hole boundary are part of
        the ring.
        """
        ...

    def clipToPolygon(self, polygon: list, keepInside: bool = True) -> bool:
        """Clip the cached TIN against a polygon, without rebuilding it.

        clipToPolygon(polygon, keepInside=True) -> bool

        polygon: a closed boundary given as a sequence of Base.Vector or
        (x, y, z) tuples, in metre; the first point is appended
        automatically when the boundary is not closed. keepInside=True keeps
        the area inside the polygon (library DTM_EXTERNAL); keepInside=False
        keeps the outside and turns the inside into a void (library
        DTM_INTERNAL).

        The clipping runs on a copy, so the source TIN is never modified; on
        success the clipped result replaces the internal cache and every output
        property (TINPoints / Triangles / Edges / VoidPoints / contours) is
        refreshed. Requires a previously built TIN (buildTIN() / loadXYZ()).
        """
        ...

    def cutHole(self, polygon: list) -> bool:
        """Void a polygonal area of the cached TIN (no rebuild needed).

        cutHole(polygon) -> bool

        Same as clipToPolygon(polygon, keepInside=False): the area inside the
        polygon becomes a void (drape() reports drapeFlag == 2 there) while the
        rest of the surface is kept. Handy to add pits, lakes or building
        footprints after the TIN has already been built.
        """
        ...

    def volumeToPlane(
        self, elevation: float, polygon: list = ..., bands: list = ...
    ) -> Any:
        """Cut/fill volume between the cached TIN and a horizontal plane.

        volumeToPlane(elevation[, polygon[, bands]]) -> dict

        Units: elevation / polygon / bands are in metre; the returned Elevation
        is in metre, Cut / Fill / Balance in cubic metre (m^3) and Area in square
        metre (m^2). Dictionary keys: Ok / Elevation / Cut / Fill / Balance /
        Area / Bands, measured as: Cut = volume above the plane (material to
        remove), Fill = volume below the plane, Balance = Cut - Fill. The
        computation is prismoidal (per triangle prisms). Requires a previously
        built TIN.

        polygon optionally limits the calculation (e.g. an excavation outline -
        a foundation pit red line - or a land acquisition boundary); it is closed
        automatically.

        bands optionally classifies the volume by elevation: a list of
        [low, high] pairs (metre), returned as "Bands" =
        [{"Low", "High", "Cut", "Fill"}] with Low/High in metre and Cut/Fill in
        m^3. This is what a staged excavation / layered borrow calculation needs.
        """
        ...

    def pondAt(self, x: float, y: float, falseLowDepth: float = 0.0) -> Any:
        """Pond (water pocket) analysis about a low point.

        pondAt(x, y[, falseLowDepth]) -> dict

        x, y and falseLowDepth are in metre; Elevation / Depth are returned in
        metre, Area in m^2 and Volume in m^3.

        Traces downhill from (x, y) to the low point and reports the pond it
        belongs to. Keys: Ok / Determined / Elevation (water surface) / Depth
        (maximum) / Area / Volume. Built for rain-water pockets in foundation
        pits and along a road subgrade, and for choosing culvert / outlet
        positions. falseLowDepth > 0 also merges "false" low points whose relief
        is smaller than that value (useful for noisy terrain).
        """
        ...

    def toMeshObject(self, name: str = "") -> Any:
        """Create a Mesh::Feature from the TIN of this object.

        toMeshObject([name]) -> Mesh::Feature

        Uses TINPoints / Triangles of the current TIN, so hole (void) regions
        are already excluded. No metre conversion is applied here: the created
        mesh is a document object and must share the document unit (FreeCAD
        internal mm) with the TIN, otherwise it would be 1000x too small. An
        active document is required, and the Mesh module is imported at runtime
        (App keeps no compile-time dependency on Mesh). Returns the new document
        object.
        """
        ...

    def slopeAreas(self, polygon: list = ...) -> Any:
        """Compute the projected area and the unfolded slope area.

        slopeAreas([polygon]) -> dict

        polygon is in metre; "FlatArea" and "SlopeArea" are returned in square
        metre (m^2).

        Sums over every valid triangle: "FlatArea" is the sum of the horizontal
        (projected) triangle areas; "SlopeArea" rotates each triangle to the
        horizontal plane (by aspect around Z, by slope around Y) and sums the
        resulting areas, i.e. the unfolded surface area - always >= FlatArea.
        "Ratio" = SlopeArea / FlatArea.

        polygon optionally limits the calculation (closed automatically); when
        omitted the whole TIN hull is used. "Ok" is False when there is no TIN
        cache (and both areas are then 0).

        Note: this runs through the TIN-level library variant with its polygon
        output disabled, because the object-level variant never reports the
        polygon count it allocated (a library defect) and therefore cannot free
        that array safely.
        """
        ...

    def triangleAttributes(self) -> int:
        """Compute per-triangle slope / slope-percent / aspect and centroid.

        triangleAttributes() -> int

        Runs the library over the cached TIN and writes the read-only properties
        TriangleCentroids (still in mm - it is a FreeCAD property) /
        TriangleSlopes (degrees) / TriangleSlopePercents /
        TriangleAspects (degrees). Void (hole) triangles are skipped. Slope and
        aspect use exactly the same definition as drape()/queryPoint().
        Returns the number of triangles, or -1 on failure (no TIN cache yet).
        """
        ...

    def ensureTinCache(self) -> bool:
        """Make sure this object has a usable in-memory TIN cache.

        ensureTinCache() -> bool

        The TIN cache lives in memory only and is NOT saved with the document, so
        after reopening a document every cache-dependent operation (volume,
        merge, slope lines, clip, hole, section, triangle attributes, drape on a
        cached TIN, ...) needs a rebuild first. This method returns True when a
        cache is already present; otherwise it rebuilds from the stored input
        (Points / Breaklines) and returns the result. It returns False only when
        there is no stored input at all.
        """
        ...

    def sectionAlong(self, polyline: Any) -> int:
        """Sample a cross-section along a polyline on the TIN.

        sectionAlong(polyline) -> int

        polyline is a sequence of (x, y[, z]) points in metre (at least 2
        vertices; the input Z is ignored - samples are draped on the TIN). The
        library densifies the line along the terrain. Results are written to the
        read-only properties SectionPoints, SectionLines (one segment) and
        SectionTypes (library drapeType per sample: 0 = outside the TIN,
        1 = inside a triangle, 2 = on a breakline, 4 = inside a hole, ...).
        Returns the sample count, or -1 on failure (no TIN cache).
        Each call overwrites the previous result.
        """
        ...

    def slopeLinesFrom(
        self, other: Any, majorInterval: float, minorInterval: float = 0.0
    ) -> int:
        """Load slope lines between this surface and another one.

        slopeLinesFrom(other, majorInterval[, minorInterval]) -> int

        other must be another SWDTM.FeatureDTM with a built TIN; it is used
        read-only. majorInterval and minorInterval are in metre. Both surfaces
        must be triangulated. Every resulting segment
        has 2 points; segments at the major interval are the long indicators and
        the ones at the minor interval the short ones. Results are written to the
        read-only properties SlopeLinePoints / SlopeLines.
        Returns the segment count, or -1 on failure.
        """
        ...

    def mergeTIN(self, other: Any, internalFlag: int = 0) -> bool:
        """Merge another DTM surface into this one.

        mergeTIN(other, internalFlag=0) -> bool

        other: another SWDTM.FeatureDTM with a built TIN; it is used read-only
        and is never modified (measured: the library only rewrites its first
        argument). internalFlag: 0 = detect automatically (recommended),
        1 = other lies completely inside this surface, 2 = partly inside.

        The merge runs on a copy of the current TIN, so a failure leaves the
        existing data untouched; on success the merged result replaces the
        internal cache and every output property is refreshed (TINPoints /
        Triangles / Edges / Voids / contours). Both objects need a built TIN.
        """
        ...

    def volumeToSurface(
        self, other: Any, polygon: list = ..., bands: list = ...
    ) -> Any:
        """Cut/fill volume between this TIN and another DTM surface.

        volumeToSurface(other[, polygon[, bands]]) -> dict

        other: another SWDTM.FeatureDTM object used as the reference surface
        (typically the design surface); it must have a built TIN as well. Both
        objects keep their own TIN, nothing is modified.

        Units: polygon / bands are in metre; Cut / Fill / Balance are returned in
        cubic metre (m^3) and Area in square metre (m^2). Dictionary keys:
        Ok / Cut / Fill / Balance / Area / Bands, measured relative to the
        reference surface: Cut = volume of this surface above the reference
        (material to remove), Fill = volume below it, Balance = Cut - Fill,
        Area = XY projected area. Numerically validated: shifting the reference
        surface by 10 m yields volume = area * 10 m.

        polygon optionally limits the calculation and bands optionally classifies
        it by elevation, exactly as in volumeToPlane().
        """
        ...

    def drapeLine(self, points: list) -> Any:
        """Drape a polyline onto the cached TIN (sections / profiles).

        drapeLine(points) -> list[tuple]

        points: polyline vertices (Base.Vector or (x, y, z) tuples, in metre),
        at least two of them. Returns a list of (x, y, z, drapeType) samples
        with x/y/z in metre, where drapeType is the library classification:
        0 = outside the TIN,
        1 = inside a triangle, 2 = on a break line, 3 = on a break triangle
        edge, 4 = inside a void, 5 = on a triangle vertex, 6 = on a triangle
        edge. Requires a previously built TIN.
        """
        ...

    def stats(self) -> Any:
        """Return the statistics reported by the DTM library itself.

        stats() -> dict

        Dictionary keys: Ok / State / Points / Triangles / Features / Breaks /
        Contours / Voids / Islands / Holes / MemSize. Note the counting differs
        from info(): Points includes the scatter points left inside voids and
        Triangles includes the void triangles. Requires a previously built TIN.
        """
        ...

    def info(self) -> Any:
        """Return a snapshot of the geometry statistics and parameters.

        info() -> dict

        The length keys (MaxEdgeLength / SuggestedMaxEdgeLength /
        ContourInterval / SuggestedContourInterval / EffectiveContourInterval /
        MajorContourInterval) are returned in metre; the other keys are counts,
        booleans or strings. Keys: Points / TINPoints / Triangles / Edges /
        BreaklinePoints / ContourPoints / ContourLines / Holes (number of hole
        polylines) / HolePoints (total hole vertices) / VoidLines / VoidPoints /
        HasTINCache / EdgeMethod / MaxEdgeLength / SuggestedMaxEdgeLength
        (computed from the current input, not a property) / ContourInterval /
        SuggestedContourInterval (same) / EffectiveContourInterval (the interval
        the last extraction actually used, 0 before the first build) /
        MajorContourInterval (5 x EffectiveContourInterval, 0 when it cannot be
        resolved yet) / ShowTriangles / ShowEdges / ShowContours / ShowVoids /
        ShowContourLabels / EnableTexture / TextureFile.

        Index (major) contours: the library has no major/minor concept (see
        doc/DTM_LIBRARY_NOTES.md section 11.1), so SWDTM treats it as a display
        concern with **built-in rules** (no extra properties): the index contour
        interval is always 5 x the effective contour interval (one index contour
        per 5 intermediate contours, the map-style convention), index contours
        are always drawn with a wider line, and ShowContourLabels writes the
        elevation of the index contours only. A contour line is an index contour
        when its elevation is within half an intermediate interval of a multiple
        of the index interval - **plus the topmost level of the data**, which is
        always an index contour even when it is not a multiple (otherwise the
        highest part of the map would have neither a bold line nor a label).
        """
        ...
