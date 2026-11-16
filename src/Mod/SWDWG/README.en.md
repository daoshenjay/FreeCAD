# SWDWG

A native DWG import module for FreeCAD, built on **LibreDWG + OpenCASCADE**, with a **pure-C++ import pipeline** (no Python geometry wrapping).

## Features

- **Pure-C++ import pipeline**: `dwg_read_file → parse → entity extraction → OCC geometry building → layer aggregation → object creation`. Better performance and control at ten-thousand-entity scale.
- **Mojibake elimination**: multi-candidate decoding (GBK / UTF-8 / Latin-1) with a scoring pick for TEXT / MTEXT throughout.
- **Faithful geometry**: bulge arcs, circle→ellipse, 3-point ARC, SPLINE (quadratic B-spline), degenerate-geometry fallbacks.
- **HATCH restore**: `.pat` infinite line families → boundary intersection clipping → dash phase.
- **Text & dimensions**: TEXT/MTEXT → `SWDWG::DWGText`; DIMENSION → `SWDWG::DWGDimension`. Both SHX (geometric) and TTF (`SoAsciiText`) glyph rendering with shx→TrueType font mapping.
- **Layer aggregation**: entities sharing a layer style (color / lineweight / linetype) are fused into a single `Part::Feature`, dropping the object count from "entities" to "style groups".
- **Complex linetypes**: 3-level mapping L0 name → L1 16-bit quantized pattern → L2 geometric expansion, including SHX shape / TTF text elements inside complex linetypes.
- **Performance work**: zero-copy block geometry reuse, import/restore bulk suppression, render caching with exact invalidation, pure-C++ import, status-bar progress UI, etc.
- **SHX viewer**: the `SWDWG_ViewSHX` ("View SHX Font…") command draws every shape/glyph of a `.shx` file on a grid, handy to verify shape decoding.

## Architecture (overview)

```
DWG binary
  → Parse      App/DWGImporter.cpp::parse()   (LAYER/STYLE/DIMSTYLE/LINETYPE/BLOCK tables)
  → Extract    App/DWGExtract.cpp             (Dwg_Object → Entity, zero FreeCAD dependency)
  → Build      App/DWGShape.cpp / DWGHatch    (Entity → OCC TopoDS_Shape)
  → Expand     App/DWGImporter.cpp::expand()  (block expansion / transforms / style grouping / object creation)
  → FreeCAD    App::Document:
               DWGLineGroup(Part::Feature) · SWDWG::DWGText · SWDWG::DWGDimension
  → GUI        Gui::Document:
               ViewProviderPart · ViewProviderDWGText · ViewProviderDWGDimension
```

Dependency rule: **the App layer never depends on the Gui layer**; the Gui layer only reads App objects through the property system and never touches LibreDWG data directly.

| DLL | Contents | Dependencies |
|---|---|---|
| `SWDWG` (App, Python module) | import pipeline, geometry, text/dimension objects, preview reader | LibreDWG · OpenCASCADE · FreeCAD App/Base · PyCXX |
| `SWDWGGui` (Gui, Python module) | import command & style mapping, text/dimension view providers | SWDWG App · Coin3D · FreeCAD Gui |

## Building

Prerequisites: a FreeCAD source tree (App/Gui/Base), LibreDWG, OpenCASCADE, Coin3D (Qt).

1. Place the module in the FreeCAD source tree at `src/Mod/SWDWG` and build it together with the top-level FreeCAD CMake (the module ships its own `CMakeLists.txt` producing two Python-extension targets: `SWDWG` and `SWDWGGui`).
2. LibreDWG is integrated via `find_package` or as a subdirectory (on MSVC pass the ABI macros required by the module `CMakeLists.txt`).
3. `SWDWGGui` loads only in GUI sessions; pure console use (`FreeCADCmd`) can still import DWG through `SWDWG`.

> Unit tests / tools: `tests/` ships standalone unit tests and glyph probe tools that compile and run without FreeCAD/OCC.

## Usage

SWDWG is a **file-format (library) module**, not a workbench: it adds no entry to the workbench selector, and DWG is reached through the standard File menu in any workbench.

### GUI (FreeCAD graphical session)

1. Menu **File → Import…**, choose the `Autodesk DWG (*.dwg *.DWG)` filter, then pick the `.dwg` file
   (**File → Open** works too — the open dialog lists the same DWG filter; SWDWG is the only
   module claiming `dwg`, so no module-selection dialog appears);
   - If no document is open a new document named after the DWG file is created automatically;
   - Import progress is shown as a **status-bar progress bar** at the bottom of the main window (short tasks never flash any window); when finished the status bar shows elapsed time and object count;
   - Geometry is grouped per layer style; color / lineweight / linetype are mapped back onto the view;
   - Large drawings are not made undoable step-by-step (to avoid memory blow-up); revert by deleting objects/documents.
2. Export: **File → Export…** with format `Autodesk DWG (*.dwg)` (registered by `SWDWG/Init.py` and served by `export_dwg.py`, which writes DWG directly, no DXF step).
3. The diagnostic / developer commands have no menu entry; run them from the Python console:
   ```python
   Gui.runCommand("SWDWG_Import")         # new document + import a DWG
   Gui.runCommand("SWDWG_Export")         # export current / selected objects
   Gui.runCommand("SWDWG_ViewSHX")        # draw every shape/glyph of a .shx on a grid
   Gui.runCommand("SWDWG_MultiInstance")  # SoMultipleInstance demo
   ```

### Command line

```python
# FreeCADCmd
import SWDWG
SWDWG.readDWG("a.dwg")               # preview read (returns a dict)
SWDWG.open("a.dwg")                  # create a uniquely-named document and import
SWDWG.insert("a.dwg", "docName")     # import into the given / active document
```

## Large drawing performance (line group tiling and picking)

<!-- 性能修复 BEGIN (地形图导入后平移/缩放卡死) -->
Survey drawings can put more than a million edges into a single line group. Line
groups degrade automatically according to the preferences below; ordinary
drawings (a few thousand edges per group) are unaffected. The preferences live
under `User parameter:BaseApp/Preferences/Mod/SWDWG`:

| Key | Default | Effect |
| --- | --- | --- |
| `Dir2TileSegments` | 5000 | Above this edge count the geometry is split into spatial tiles around the bounding-box centre; every tile has its own display list and bounding box and is frustum-culled. 0 disables |
| `Dir2TileMax` | 64 | Maximum number of tiles per axis (grid capped at 64×64) |
| `Dir2PickBBoxEdges` | 50000 | Above this edge count the group is picked by its bounding box, so hovering no longer intersects every edge. 0 disables |
| `Dir2DashEdgeCap` | 200000 | Maximum edge count after linetype cutting; above it the raw solid shape is drawn |
| `Dir2DashOutSegCap` | 2000000 | Maximum segment count estimated before cutting (total length / pattern period); above it cutting is skipped |
| `Dir2PerfLog` | false | Print edges/tiles/timings for every rebuilt group to the console |
| `Dir2TextMinPixels` | 3.0 | Text level of detail: glyphs shorter than this many screen pixels are not drawn and come back as soon as the view is zoomed in far enough. 0 disables |
| `Dir2TextLodMinCount` | 2000 | Documents with fewer text objects than this never apply the text LOD, so ordinary drawings always keep every label |

Why: with one `SoIndexedLineSet` spanning the whole map, every mouse move ran a
pre-selection ray test against all edges, the single display list could not be
frustum-culled, and dash cutting could explode a few hundred thousand edges into
millions of segments. Tiling and bounding-box picking bring all three back to
interactive cost; the tiled render is pixel-identical to the single-node render.

Coin's `SoAsciiText` additionally costs about 0.7 ms per text per camera frame:
the survey drawing holds 17438 texts and a single pan took 12 s, independent of
the line groups (hiding all texts brought the same pan down to 0.02 s). Texts are
therefore drawn by screen height: at the full-map view those labels are 0.5 px
tall and are skipped, and they reappear once they reach 3 px, which was verified
to be pixel-identical to the unrestricted render at every zoom level.
<!-- 性能修复 END -->

## Repository layout

```
SWDWG/
├── App/            # SWDWG DLL: pipeline, geometry, text/dimension objects, preview reader
├── Gui/            # SWDWGGui DLL: commands/view providers, import & open progress
├── tests/          # standalone unit tests and glyph probe tools
├── Init.py         # App module Python entry (registers the .dwg import/export)
├── InitGui.py      # GUI module entry (registers commands and view providers, no workbench)
├── CMakeLists.txt  # module build
└── LICENSE         # license
```

## License

See [LICENSE](LICENSE).
